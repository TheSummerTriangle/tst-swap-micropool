// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Swap MicroPool contributors
//
// MP-007A baseline: share verification, job distribution, connection
// scalability/fairness and retained-template memory of the single-owner
// server. Author: claude/mp-007a.
//
// CPU-only, in-process Server on an ephemeral 127.0.0.1 listener, historical
// fixture swap-mainnet-16276122 only. Clients are raw non-blocking sockets in
// this process (one client thread); the server owner loop runs on its own
// thread exactly as in the production executable. Process RSS therefore
// includes client buffers (small) and is reported as a delta.
//
// Usage: mp007a-server-bench <fixture.txt> <fixture.block> [section,...]
//   sections: verify,wire,distribution,scaling,fairness,memory (default all)
#include "server_test_support.hpp"
#include "test_support.hpp"
#include "tst/micropool/verification.hpp"

#include <poll.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <arpa/inet.h>
#include <fcntl.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <filesystem>
#include <chrono>
#include <cmath>
#include <fstream>
#include <iostream>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

using namespace tst::micropool;
using namespace mp_server_test;
using Clock = std::chrono::steady_clock;

namespace {

std::uint64_t ns_between(Clock::time_point a, Clock::time_point b) {
    return static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(b - a).count());
}

struct Summary {
    std::size_t n = 0;
    std::uint64_t min = 0, p50 = 0, p95 = 0, p99 = 0, max = 0;
    double mean = 0;
};

Summary summarize(std::vector<std::uint64_t> v) {
    Summary s;
    if (v.empty()) return s;
    std::sort(v.begin(), v.end());
    s.n = v.size();
    s.min = v.front();
    s.max = v.back();
    auto at = [&](double q) {
        std::size_t i = static_cast<std::size_t>(q * static_cast<double>(v.size() - 1) + 0.5);
        return v[std::min(i, v.size() - 1)];
    };
    s.p50 = at(0.50);
    s.p95 = at(0.95);
    s.p99 = at(0.99);
    long double total = 0;
    for (auto x : v) total += x;
    s.mean = static_cast<double>(total / v.size());
    return s;
}

std::string json(const Summary& s) {
    std::ostringstream o;
    o << "{\"samples\":" << s.n << ",\"min_ns\":" << s.min << ",\"p50_ns\":" << s.p50
      << ",\"p95_ns\":" << s.p95 << ",\"p99_ns\":" << s.p99 << ",\"max_ns\":" << s.max
      << ",\"mean_ns\":" << static_cast<std::uint64_t>(s.mean) << "}";
    return o.str();
}

long rss_kb() {
    std::ifstream in("/proc/self/status");
    std::string line;
    while (std::getline(in, line))
        if (line.rfind("VmRSS:", 0) == 0) return std::stol(line.substr(6));
    return -1;
}

// CPU time (ns) of one thread via /proc/self/task/<tid>/schedstat.
std::uint64_t thread_cpu_ns(pid_t tid) {
    std::ifstream in("/proc/self/task/" + std::to_string(tid) + "/schedstat");
    std::uint64_t run = 0;
    in >> run;
    return run;
}

std::uint64_t thread_ctx_switches(pid_t tid) {
    std::ifstream in("/proc/self/task/" + std::to_string(tid) + "/status");
    std::string line;
    std::uint64_t total = 0;
    while (std::getline(in, line)) {
        if (line.rfind("voluntary_ctxt_switches:", 0) == 0 ||
            line.rfind("nonvoluntary_ctxt_switches:", 0) == 0)
            total += std::stoull(line.substr(line.find(':') + 1));
    }
    return total;
}

std::set<pid_t> list_tids() {
    std::set<pid_t> out;
    for (const auto& e : std::filesystem::directory_iterator("/proc/self/task"))
        out.insert(static_cast<pid_t>(std::stol(e.path().filename().string())));
    return out;
}

// Minimal buffered line client (non-blocking after connect).
struct Client {
    int fd = -1;
    std::string in;
    bool eof = false;

    bool open(std::uint16_t port) {
        fd = ::socket(AF_INET, SOCK_STREAM, 0);
        if (fd < 0) return false;
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_port = htons(port);
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        if (::connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) return false;
        int one = 1;
        ::setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
        ::fcntl(fd, F_SETFL, ::fcntl(fd, F_GETFL) | O_NONBLOCK);
        return true;
    }
    void close_fd() {
        if (fd >= 0) ::close(fd);
        fd = -1;
    }
    bool send(const std::string& data) {
        std::size_t off = 0;
        while (off < data.size()) {
            const ssize_t w = ::send(fd, data.data() + off, data.size() - off, MSG_NOSIGNAL);
            if (w > 0) {
                off += static_cast<std::size_t>(w);
                continue;
            }
            if (w < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
                pollfd p{fd, POLLOUT, 0};
                ::poll(&p, 1, 1000);
                continue;
            }
            return false;
        }
        return true;
    }
    // Pull whatever is readable; returns complete lines.
    void drain(std::vector<std::string>& lines) {
        char buf[8192];
        for (;;) {
            const ssize_t r = ::recv(fd, buf, sizeof(buf), 0);
            if (r > 0) {
                in.append(buf, static_cast<std::size_t>(r));
                continue;
            }
            if (r == 0) eof = true;
            break;
        }
        std::size_t pos;
        while ((pos = in.find('\n')) != std::string::npos) {
            lines.push_back(in.substr(0, pos));
            in.erase(0, pos + 1);
        }
    }
    std::string line(int timeout_ms = 3000) {
        const auto deadline = Clock::now() + std::chrono::milliseconds(timeout_ms);
        for (;;) {
            const auto pos = in.find('\n');
            if (pos != std::string::npos) {
                std::string l = in.substr(0, pos);
                in.erase(0, pos + 1);
                return l;
            }
            if (eof) throw std::runtime_error("eof");
            const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(
                deadline - Clock::now()).count();
            if (left <= 0) throw std::runtime_error("line timeout");
            pollfd p{fd, POLLIN, 0};
            ::poll(&p, 1, static_cast<int>(left));
            char buf[8192];
            const ssize_t r = ::recv(fd, buf, sizeof(buf), 0);
            if (r > 0) in.append(buf, static_cast<std::size_t>(r));
            else if (r == 0) eof = true;
        }
    }
};

std::string job_id_of(const std::string& line) {
    JsonDoc doc(line);
    auto* result = jfield(doc.root(), "result");
    if (!result) result = jfield(doc.root(), "params");
    auto* id = jfield(result, "job_id");
    if (!id) throw std::runtime_error("missing job_id in: " + line.substr(0, 200));
    if (yyjson_is_str(id)) return "\"" + std::string(yyjson_get_str(id), yyjson_get_len(id)) + "\"";
    return std::string(yyjson_get_raw(id), yyjson_get_len(id));
}

FixtureData g_fixture;
constexpr std::uint64_t kHeight = 16276122;

ServerConfig base_config() {
    ServerConfig c;
    c.mock_mode = true;
    c.nonce_epoch = 0;
    c.nonce_first_sequence = 176515;
    c.log_level = LogLevel::off;
    return c; // otherwise shipped defaults
}

void login_and_job(Client& c, const std::string& tag, std::string* job_id = nullptr) {
    if (!c.send(login_request("l" + tag, "w" + tag + ".1") + job_request("j" + tag)))
        throw std::runtime_error("send failed");
    const auto login = c.line();
    const auto job = c.line();
    if (login.find("\"ok\"") == std::string::npos) throw std::runtime_error("login: " + login);
    if (job_id) *job_id = job_id_of(job);
}

// Identify the server owner thread: the thread created by harness.start().
pid_t owner_tid(const std::set<pid_t>& before) {
    const auto after = list_tids();
    for (auto t : after)
        if (!before.count(t)) return t;
    return 0;
}

std::string section_verify() {
    std::vector<std::uint64_t> valid, invalid;
    for (int i = 0; i < 2000; ++i) {
        const auto a = Clock::now();
        const auto ev = evaluate_proof(g_fixture.hashing_blob, g_fixture.nonce, g_fixture.proof,
                                       UInt128::from_u64(1), UInt128::from_u64(2));
        valid.push_back(ns_between(a, Clock::now()));
        if (ev.outcome != VerificationOutcome::network_block_candidate)
            throw std::runtime_error("fixture outcome");
    }
    for (int i = 0; i < 2000; ++i) {
        const auto a = Clock::now();
        const auto ev = evaluate_proof(g_fixture.hashing_blob, g_fixture.nonce + 1 + i,
                                       g_fixture.proof, UInt128::from_u64(1), UInt128::from_u64(2));
        invalid.push_back(ns_between(a, Clock::now()));
        if (ev.outcome == VerificationOutcome::network_block_candidate)
            throw std::runtime_error("invalid nonce verified");
    }
    return "\"pure_verification\":{\"valid_fixture_proof\":" + json(summarize(valid)) +
           ",\"invalid_nonce_proof\":" + json(summarize(invalid)) + "}";
}

std::string section_wire() {
    // (a) invalid-nonce submits, one client, sequential RTT (full verify path).
    ServerConfig cfg = base_config();
    cfg.verification_window_ms = 1000000;
    cfg.max_verifications_per_connection_per_window = 1000000;
    cfg.max_verifications_global_per_window = 1000000;
    std::vector<std::uint64_t> rtt;
    std::uint64_t owner_cpu_ns = 0;
    {
        ServerHarness h(cfg);
        h.set_initial_publication(fixture_publication(g_fixture, "wire-0"));
        h.start();
        Client c;
        if (!c.open(h.port())) throw std::runtime_error("connect");
        std::string job;
        login_and_job(c, "wire", &job);
        for (int i = 0; i < 2000; ++i) {
            const auto req = submit_request("s" + std::to_string(i), kHeight, job,
                                            g_fixture.nonce + 1 + static_cast<std::uint32_t>(i),
                                            g_fixture.proof);
            const auto a = Clock::now();
            c.send(req);
            const auto line = c.line();
            rtt.push_back(ns_between(a, Clock::now()));
            if (line.find("\"error\":null") != std::string::npos &&
                line.find("\"ok\"") != std::string::npos)
                throw std::runtime_error("invalid accepted");
        }
        c.close_fd();
        h.stop();
        const auto m = h.metrics();
        owner_cpu_ns = m.rejected_shares;
    }
    // (b) accepted historical share, one per fresh server (first job reproduces
    //     the historical nonce8), 40 samples.
    std::vector<std::uint64_t> accepted;
    for (int i = 0; i < 40; ++i) {
        ServerHarness h(base_config());
        h.set_initial_publication(fixture_publication(g_fixture, "acc-" + std::to_string(i)));
        h.start();
        Client c;
        if (!c.open(h.port())) throw std::runtime_error("connect");
        std::string job;
        login_and_job(c, "acc", &job);
        const auto req = submit_request("acc", kHeight, job, g_fixture.nonce, g_fixture.proof);
        const auto a = Clock::now();
        c.send(req);
        const auto line = c.line();
        accepted.push_back(ns_between(a, Clock::now()));
        if (line.find("\"result\":\"ok\"") == std::string::npos)
            throw std::runtime_error("historical share not accepted: " + line);
        c.close_fd();
        h.stop();
    }
    return "\"wire_submit\":{\"invalid_nonce_rtt\":" + json(summarize(rtt)) +
           ",\"rejected_shares_counted\":" + std::to_string(owner_cpu_ns) +
           ",\"accepted_historical_rtt\":" + json(summarize(accepted)) + "}";
}

// Publication -> per-client push arrival with N subscribed sessions.
std::string section_distribution() {
    std::ostringstream out;
    out << "\"job_distribution\":[";
    bool first = true;
    for (int n : {1, 8, 32, 128, 512}) {
        ServerConfig cfg = base_config();
        cfg.max_connections = static_cast<std::size_t>(n) + 8;
        cfg.max_authenticated_sessions = static_cast<std::size_t>(n) + 8;
        cfg.idle_timeout_ms = 600000;
        ServerHarness h(cfg);
        h.set_initial_publication(fixture_publication(g_fixture, "dist-0"));
        h.start();
        std::vector<Client> clients(static_cast<std::size_t>(n));
        for (int i = 0; i < n; ++i) {
            if (!clients[i].open(h.port())) throw std::runtime_error("connect");
            login_and_job(clients[i], "d" + std::to_string(i));
        }
        const int pubs = n >= 128 ? 30 : 60;
        std::vector<std::uint64_t> first_arrival, last_arrival, all_arrival;
        for (int p = 1; p <= pubs; ++p) {
            // Randomize phase against the 20 ms idle poll.
            std::this_thread::sleep_for(std::chrono::microseconds(3000 + (p * 7919) % 17000));
            const auto a = Clock::now();
            if (!h.source().publish(fixture_publication(g_fixture, "dist-" + std::to_string(p))))
                throw std::runtime_error("publish full");
            std::vector<bool> got(static_cast<std::size_t>(n), false);
            int remaining = n;
            std::vector<pollfd> pfds(static_cast<std::size_t>(n));
            std::uint64_t first_ns = 0, last_ns = 0;
            const auto deadline = a + std::chrono::seconds(5);
            while (remaining > 0) {
                for (int i = 0; i < n; ++i) pfds[i] = {clients[i].fd, POLLIN, 0};
                ::poll(pfds.data(), pfds.size(), 50);
                const auto now = Clock::now();
                if (now > deadline) throw std::runtime_error("push timeout");
                for (int i = 0; i < n; ++i) {
                    if (got[i] || !(pfds[i].revents & POLLIN)) continue;
                    std::vector<std::string> lines;
                    clients[i].drain(lines);
                    for (auto& l : lines) {
                        if (l.find("\"Stratum\"") == std::string::npos) continue;
                        if (!got[i]) {
                            got[i] = true;
                            --remaining;
                            const auto ns = ns_between(a, now);
                            all_arrival.push_back(ns);
                            if (first_ns == 0 || ns < first_ns) first_ns = ns;
                            last_ns = std::max(last_ns, ns);
                        }
                    }
                }
            }
            first_arrival.push_back(first_ns);
            last_arrival.push_back(last_ns);
        }
        for (auto& c : clients) c.close_fd();
        h.stop();
        const auto m = h.metrics();
        if (!first) out << ",";
        first = false;
        out << "{\"subscribed_clients\":" << n << ",\"publications\":" << pubs
            << ",\"publish_to_first_push\":" << json(summarize(first_arrival))
            << ",\"publish_to_last_push\":" << json(summarize(last_arrival))
            << ",\"publish_to_any_push\":" << json(summarize(all_arrival))
            << ",\"server_publish_to_job_queue\":{\"samples\":" << m.mock_template_latency_samples
            << ",\"avg_ns\":"
            << (m.mock_template_latency_samples ? m.mock_template_latency_total_ns / m.mock_template_latency_samples : 0)
            << ",\"max_ns\":" << m.mock_template_latency_max_ns << "}"
            << ",\"job_broadcasts\":" << m.job_broadcasts
            << ",\"stale_job_pushes_dropped\":" << m.stale_job_pushes_dropped
            << ",\"output_queue_high_water_bytes\":" << m.output_queue_high_water_bytes
            << ",\"global_output_high_water_bytes\":" << m.global_output_high_water_bytes
            << ",\"queue_saturation\":" << m.queue_saturation << "}";
        std::cerr << "distribution n=" << n << " done\n";
    }
    out << "]";
    return out.str();
}

// Connection scaling: connect/login/getjob time, RSS per session, idle owner
// CPU and wakeups with N idle sessions, and probe RTT under N idle sessions.
std::string section_scaling() {
    std::ostringstream out;
    out << "\"connection_scaling\":[";
    bool first = true;
    for (int n : {0, 16, 64, 256, 1024, 4000}) {
        ServerConfig cfg = base_config();
        cfg.max_connections = static_cast<std::size_t>(std::min(n + 8, 4096));
        cfg.max_authenticated_sessions = cfg.max_connections;
        cfg.idle_timeout_ms = 600000;
        cfg.job_ttl_ms = 0;
        const auto tids_before = list_tids();
        ServerHarness h(cfg);
        h.set_initial_publication(fixture_publication(g_fixture, "scale-0"));
        h.start();
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        const pid_t owner = owner_tid(tids_before);
        const long rss0 = rss_kb();
        std::vector<Client> clients(static_cast<std::size_t>(n));
        std::vector<std::uint64_t> setup;
        const auto all_start = Clock::now();
        for (int i = 0; i < n; ++i) {
            const auto a = Clock::now();
            if (!clients[i].open(h.port())) throw std::runtime_error("connect");
            login_and_job(clients[i], "s" + std::to_string(i));
            setup.push_back(ns_between(a, Clock::now()));
        }
        const auto all_ns = ns_between(all_start, Clock::now());
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
        const long rss1 = rss_kb();
        // Idle window: clients silent.
        const auto cpu0 = owner ? thread_cpu_ns(owner) : 0;
        const auto ctx0 = owner ? thread_ctx_switches(owner) : 0;
        const auto w0 = Clock::now();
        std::this_thread::sleep_for(std::chrono::seconds(5));
        const auto wns = ns_between(w0, Clock::now());
        const auto cpu1 = owner ? thread_cpu_ns(owner) : 0;
        const auto ctx1 = owner ? thread_ctx_switches(owner) : 0;
        // Probe RTT with N idle sessions attached.
        Client probe;
        std::vector<std::uint64_t> probe_rtt;
        if (!probe.open(h.port())) throw std::runtime_error("probe connect");
        login_and_job(probe, "probe");
        for (int i = 0; i < 300; ++i) {
            const auto a = Clock::now();
            probe.send(job_request("p" + std::to_string(i)));
            (void)probe.line();
            probe_rtt.push_back(ns_between(a, Clock::now()));
        }
        probe.close_fd();
        for (auto& c : clients) c.close_fd();
        h.stop();
        const auto m = h.metrics();
        if (!first) out << ",";
        first = false;
        out << "{\"idle_sessions\":" << n << ",\"connect_login_getjob_each\":" << json(summarize(setup))
            << ",\"connect_all_ns\":" << all_ns << ",\"rss_before_kb\":" << rss0
            << ",\"rss_after_kb\":" << rss1
            << ",\"rss_per_session_bytes\":" << (n ? (rss1 - rss0) * 1024 / n : 0)
            << ",\"owner_tid_found\":" << (owner ? "true" : "false")
            << ",\"idle_owner_cpu_percent_one_core\":"
            << (wns ? 100.0 * static_cast<double>(cpu1 - cpu0) / static_cast<double>(wns) : 0.0)
            << ",\"idle_owner_wakeups_per_s\":"
            << (wns ? static_cast<double>(ctx1 - ctx0) * 1e9 / static_cast<double>(wns) : 0.0)
            << ",\"probe_getjob_rtt\":" << json(summarize(probe_rtt))
            << ",\"login_rejected\":" << m.login_rejected
            << ",\"connections_total\":" << m.connections_total << "}";
        std::cerr << "scaling n=" << n << " done\n";
    }
    out << "]";
    return out.str();
}

// Fairness: K flooders pipelining invalid-nonce submits as fast as they can,
// plus one interactive probe doing getjobtemplate every 5 ms.
std::string fairness_run(int k, bool raised_windows, double seconds, std::size_t verif_per_iter,
                         int window) {
    ServerConfig cfg = base_config();
    cfg.max_connections = static_cast<std::size_t>(k) + 8;
    cfg.max_authenticated_sessions = static_cast<std::size_t>(k) + 8;
    cfg.idle_timeout_ms = 600000;
    cfg.protocol_error_limit = 4096;
    if (raised_windows) {
        cfg.verification_window_ms = 1000000;
        cfg.max_verifications_per_connection_per_window = 1000000;
        cfg.max_verifications_global_per_window = 1000000;
        cfg.max_replay_entries_per_job = 1000000;
    }
    cfg.max_verifications_per_iteration = verif_per_iter;
    const auto tids_before = list_tids();
    ServerHarness h(cfg);
    h.set_initial_publication(fixture_publication(g_fixture, "fair-0"));
    h.start();
    std::vector<Client> fl(static_cast<std::size_t>(k));
    std::vector<std::string> jobs(static_cast<std::size_t>(k));
    for (int i = 0; i < k; ++i) {
        if (!fl[i].open(h.port())) throw std::runtime_error("connect");
        login_and_job(fl[i], "f" + std::to_string(i), &jobs[i]);
    }
    Client probe;
    if (!probe.open(h.port())) throw std::runtime_error("probe");
    login_and_job(probe, "probe");

    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    const pid_t owner = owner_tid(tids_before);
    // Each flooder keeps up to `window` requests in flight (client thread A).
    // The interactive probe runs on its own thread (B): getjobtemplate every
    // 5 ms, blocking wait, so client-side flood work cannot delay it.
    std::vector<std::uint64_t> sent(static_cast<std::size_t>(k), 0), recv(static_cast<std::size_t>(k), 0);
    std::vector<std::uint64_t> probe_rtt;
    std::map<std::string, std::uint64_t> reply_kinds;
    std::uint32_t nonce = g_fixture.nonce + 1;
    std::atomic<bool> stop{false};
    std::thread probe_thread([&] {
        int pid = 0;
        while (!stop.load()) {
            const auto a = Clock::now();
            probe.send(job_request("p" + std::to_string(pid++)));
            try {
                (void)probe.line(5000);
            } catch (...) {
                break;
            }
            probe_rtt.push_back(ns_between(a, Clock::now()));
            std::this_thread::sleep_until(a + std::chrono::milliseconds(5));
        }
    });
    const auto cpu0 = owner ? thread_cpu_ns(owner) : 0;
    const auto start = Clock::now();
    const auto end = start + std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(seconds));
    std::vector<pollfd> pfds(static_cast<std::size_t>(k));
    while (Clock::now() < end) {
        for (int i = 0; i < k; ++i) {
            std::string batch;
            while (sent[i] - recv[i] < static_cast<std::uint64_t>(window)) {
                batch += submit_request("x", kHeight, jobs[i], nonce++, g_fixture.proof);
                ++sent[i];
            }
            if (!batch.empty()) fl[i].send(batch);
        }
        for (int i = 0; i < k; ++i) pfds[i] = {fl[i].fd, POLLIN, 0};
        ::poll(pfds.data(), pfds.size(), 1);
        for (int i = 0; i < k; ++i) {
            if (!(pfds[i].revents & (POLLIN | POLLHUP))) continue;
            std::vector<std::string> lines;
            fl[i].drain(lines);
            for (auto& l : lines) {
                ++recv[i];
                std::string kind = "other";
                const auto m = l.find("\"message\":\"");
                if (m != std::string::npos) kind = l.substr(m + 11, std::min<std::size_t>(40, l.find('"', m + 11) - (m + 11)));
                else if (l.find("\"result\":\"ok\"") != std::string::npos) kind = "ok";
                ++reply_kinds[kind];
            }
            if (fl[i].eof) throw std::runtime_error("flooder disconnected by server");
        }
    }
    const auto owner_cpu = owner ? thread_cpu_ns(owner) - cpu0 : 0;
    stop.store(true);
    probe_thread.join();
    const double elapsed = static_cast<double>(ns_between(start, Clock::now())) / 1e9;
    for (auto& c : fl) c.close_fd();
    probe.close_fd();
    h.stop();
    const auto m = h.metrics();
    // Jain's fairness index over per-flooder served replies.
    double sum = 0, sq = 0;
    std::uint64_t mn = ~0ull, mx = 0;
    for (auto r : recv) {
        sum += static_cast<double>(r);
        sq += static_cast<double>(r) * static_cast<double>(r);
        mn = std::min(mn, r);
        mx = std::max(mx, r);
    }
    const double jain = sq > 0 ? sum * sum / (static_cast<double>(k) * sq) : 0;
    std::ostringstream o;
    o << "{\"flooders\":" << k << ",\"raised_verification_windows\":" << (raised_windows ? "true" : "false")
      << ",\"max_verifications_per_iteration\":" << verif_per_iter
      << ",\"in_flight_per_flooder\":" << window
      << ",\"owner_cpu_percent_one_core\":" << 100.0 * static_cast<double>(owner_cpu) / (elapsed * 1e9)
      << ",\"seconds\":" << elapsed << ",\"replies_total\":" << static_cast<std::uint64_t>(sum)
      << ",\"replies_per_s\":" << sum / elapsed << ",\"replies_min_per_flooder\":" << mn
      << ",\"replies_max_per_flooder\":" << mx << ",\"jain_index\":" << jain
      << ",\"probe_getjob_rtt\":" << json(summarize(probe_rtt))
      << ",\"server_verification_work\":" << m.verification_work
      << ",\"server_verification_limited\":" << m.verification_limited
      << ",\"server_verification_deferred\":" << m.verification_deferred
      << ",\"server_rejected_shares\":" << m.rejected_shares
      << ",\"server_protocol_errors\":" << m.protocol_errors
      << ",\"verifications_per_s\":" << static_cast<double>(m.verification_work) / elapsed
      << ",\"reply_kinds\":{";
    bool f = true;
    for (auto& [kk, v] : reply_kinds) {
        o << (f ? "" : ",") << "\"" << kk << "\":" << v;
        f = false;
    }
    o << "}}";
    return o.str();
}

std::string section_fairness() {
    std::ostringstream out;
    out << "\"fairness\":[";
    bool first = true;
    struct Mode { bool raised; std::size_t vpi; int window; };
    // window=1 is the no-deferral control: one request in flight per client.
    for (Mode mode : {Mode{false, 1, 32}, Mode{true, 1, 32}, Mode{true, 16, 32}, Mode{true, 1, 1}}) {
        for (int k : {1, 4, 16, 48}) {
            if (!first) out << ",";
            first = false;
            out << fairness_run(k, mode.raised, 4.0, mode.vpi, mode.window);
            std::cerr << "fairness k=" << k << " raised=" << mode.raised << " vpi=" << mode.vpi << " window=" << mode.window << " done\n";
        }
    }
    out << "]";
    return out.str();
}

// Retained-template memory: S subscribed sessions; P publications of distinct
// template identities; each session requests a job after every publication so
// retired-job history references older snapshots.
std::string section_memory() {
    std::ostringstream out;
    out << "\"retained_template_memory\":[";
    bool first = true;
    struct MemCase { int s; int p; std::size_t budget; };
    // The last two cases shrink max_aggregate_template_bytes (config only) so
    // every publication must trim retired history: cost of the trim loop.
    for (auto [s, p, budget] : std::vector<MemCase>{{1, 20, 0}, {1, 400, 0}, {8, 200, 0}, {30, 1000, 0},
                                                    {1, 400, 100000}, {1, 400, 20000}}) {
        ServerConfig cfg = base_config();
        if (budget) cfg.max_aggregate_template_bytes = budget;
        cfg.idle_timeout_ms = 600000;
        const long rss0 = rss_kb();
        ServerHarness h(cfg);
        h.set_initial_publication(fixture_publication(g_fixture, "mem-0"));
        h.start();
        std::vector<Client> cl(static_cast<std::size_t>(s));
        for (int i = 0; i < s; ++i) {
            if (!cl[i].open(h.port())) throw std::runtime_error("connect");
            login_and_job(cl[i], "m" + std::to_string(i));
        }
        const long rss1 = rss_kb();
        long rss_peak = rss1;
        for (int k = 1; k <= p; ++k) {
            while (!h.source().publish(fixture_publication(g_fixture, "mem-" + std::to_string(k))))
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            for (int i = 0; i < s; ++i) {
                // Wait for push, then explicitly fetch a job (adds history).
                for (;;) {
                    const auto l = cl[i].line();
                    if (l.find("\"Stratum\"") != std::string::npos) break;
                }
            }
            if (k % 50 == 0) rss_peak = std::max(rss_peak, rss_kb());
        }
        const long rss2 = rss_kb();
        for (auto& c : cl) c.close_fd();
        h.stop();
        const auto m = h.metrics();
        if (!first) out << ",";
        first = false;
        out << "{\"sessions\":" << s << ",\"publications\":" << p
            << ",\"fixture_template_blob_bytes\":" << g_fixture.block.size()
            << ",\"aggregate_template_bytes_final\":" << m.aggregate_template_bytes
            << ",\"aggregate_template_bytes_high_water\":" << m.aggregate_template_bytes_high_water
            << ",\"unique_templates_final\":" << m.unique_templates_accounted
            << ",\"unique_templates_high_water\":" << m.unique_templates_high_water
            << ",\"budget_bytes\":" << cfg.max_aggregate_template_bytes
            << ",\"retained_history_evictions\":" << m.template_retained_history_evictions
            << ",\"memory_budget_rejections\":" << m.template_memory_budget_rejections
            << ",\"jobs_issued\":" << m.jobs_issued
            << ",\"template_rejections\":" << m.template_rejections
            << ",\"publish_to_job_queue\":{\"samples\":" << m.mock_template_latency_samples
            << ",\"avg_ns\":" << (m.mock_template_latency_samples ? m.mock_template_latency_total_ns / m.mock_template_latency_samples : 0)
            << ",\"max_ns\":" << m.mock_template_latency_max_ns << "}"
            << ",\"template_admission\":{\"samples\":" << m.template_admission_latency_samples
            << ",\"avg_ns\":" << (m.template_admission_latency_samples ? m.template_admission_latency_total_ns / m.template_admission_latency_samples : 0)
            << ",\"max_ns\":" << m.template_admission_latency_max_ns << "}"
            << ",\"rss_before_server_kb\":" << rss0 << ",\"rss_after_sessions_kb\":" << rss1
            << ",\"rss_after_publications_kb\":" << rss2 << ",\"rss_peak_sampled_kb\":" << rss_peak << "}";
        std::cerr << "memory s=" << s << " done\n";
    }
    out << "]";
    return out.str();
}

} // namespace

int main(int argc, char** argv) {
    try {
        if (argc < 3) throw std::invalid_argument("usage: <fixture.txt> <fixture.block> [sections]");
        g_fixture = load_fixture(argv[1], argv[2]);
        std::set<std::string> want{"verify", "wire", "distribution", "scaling", "fairness", "memory"};
        if (argc > 3) {
            want.clear();
            std::stringstream ss(argv[3]);
            std::string tok;
            while (std::getline(ss, tok, ',')) want.insert(tok);
        }
        rlimit rl{};
        getrlimit(RLIMIT_NOFILE, &rl);
        std::vector<std::string> parts;
        if (want.count("verify")) parts.push_back(section_verify());
        if (want.count("wire")) parts.push_back(section_wire());
        if (want.count("distribution")) parts.push_back(section_distribution());
        if (want.count("scaling")) parts.push_back(section_scaling());
        if (want.count("fairness")) parts.push_back(section_fairness());
        if (want.count("memory")) parts.push_back(section_memory());
        std::cout << "{\"measurement_type\":\"mp007a_server_baseline\",\"scope\":\"CPU-only in-process "
                     "server, 127.0.0.1 ephemeral port, fixture 16276122; not production "
                     "qualification\",\"nofile_soft_limit\":" << rl.rlim_cur;
        for (auto& p : parts) std::cout << "," << p;
        std::cout << "}\n";
    } catch (const std::exception& e) {
        std::cerr << "bench failure: " << e.what() << "\n";
        return 1;
    }
    return 0;
}
