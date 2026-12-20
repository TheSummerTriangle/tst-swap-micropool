// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Swap MicroPool contributors
#include "server_test_support.hpp"

#include <fcntl.h>
#include <netinet/tcp.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

using namespace tst::micropool;
using namespace mp_server_test;
using Clock = std::chrono::steady_clock;

namespace {

std::uint64_t now_ns() {
    return static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(
            Clock::now().time_since_epoch()).count());
}

struct Summary {
    std::size_t n = 0;
    std::uint64_t min = 0, p50 = 0, p95 = 0, p99 = 0, max = 0, mean = 0;
};

Summary summarize(std::vector<std::uint64_t> v) {
    Summary s;
    if (v.empty()) return s;
    std::sort(v.begin(), v.end());
    s.n = v.size();
    s.min = v.front();
    s.max = v.back();
    auto at = [&](double q) {
        return v[std::min(v.size() - 1,
                          static_cast<std::size_t>(q * (v.size() - 1) + 0.5))];
    };
    s.p50 = at(0.50);
    s.p95 = at(0.95);
    s.p99 = at(0.99);
    unsigned __int128 total = 0;
    for (auto x : v) total += x;
    s.mean = static_cast<std::uint64_t>(total / v.size());
    return s;
}

std::string json(const Summary& s) {
    std::ostringstream o;
    o << "{\"samples\":" << s.n << ",\"min_ns\":" << s.min
      << ",\"p50_ns\":" << s.p50 << ",\"p95_ns\":" << s.p95
      << ",\"p99_ns\":" << s.p99 << ",\"max_ns\":" << s.max
      << ",\"mean_ns\":" << s.mean << "}";
    return o.str();
}

std::string job_id_text(const std::string& line) {
    const auto pos = line.find("\"job_id\":");
    if (pos == std::string::npos) throw std::runtime_error("push missing job_id");
    std::size_t begin = pos + 9;
    if (line[begin] == '"') {
        const auto end = line.find('"', begin + 1);
        return line.substr(begin + 1, end - begin - 1);
    }
    const auto end = line.find_first_of(",}", begin);
    return line.substr(begin, end - begin);
}

struct Client {
    int fd = -1;
    std::string in;

    bool open(std::uint16_t port) {
        fd = ::socket(AF_INET, SOCK_STREAM, 0);
        if (fd < 0) return false;
        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_port = htons(port);
        address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        if (::connect(fd, reinterpret_cast<sockaddr*>(&address), sizeof(address)) != 0)
            return false;
        const int one = 1;
        ::setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
        ::fcntl(fd, F_SETFL, ::fcntl(fd, F_GETFL) | O_NONBLOCK);
        return true;
    }
    bool send(const std::string& data) {
        return ::send(fd, data.data(), data.size(), MSG_NOSIGNAL) ==
               static_cast<ssize_t>(data.size());
    }
    std::string line(int timeout_ms = 3000) {
        const auto deadline = Clock::now() + std::chrono::milliseconds(timeout_ms);
        for (;;) {
            const auto pos = in.find('\n');
            if (pos != std::string::npos) {
                std::string out = in.substr(0, pos);
                in.erase(0, pos + 1);
                return out;
            }
            if (Clock::now() > deadline) throw std::runtime_error("line timeout");
            pollfd p{fd, POLLIN, 0};
            ::poll(&p, 1, 100);
            char buffer[8192];
            const auto got = ::recv(fd, buffer, sizeof(buffer), 0);
            if (got > 0) in.append(buffer, static_cast<std::size_t>(got));
            else if (got == 0) throw std::runtime_error("eof");
        }
    }
    void drain() {
        char buffer[8192];
        for (;;) {
            const auto got = ::recv(fd, buffer, sizeof(buffer), 0);
            if (got > 0) in.append(buffer, static_cast<std::size_t>(got));
            else break;
        }
    }
    void close_fd() {
        if (fd >= 0) ::close(fd);
        fd = -1;
    }
};

struct PhaseResult {
    int clients = 0;
    int publications = 0;
    std::vector<std::uint64_t> issue_begin_to_end;
    std::vector<std::uint64_t> encode_begin_to_queued;
    std::vector<std::uint64_t> queued_to_send_begin;
    std::vector<std::uint64_t> socket_write_completion;
    std::vector<std::uint64_t> client_observation;
    std::vector<std::uint64_t> publish_to_first_issue;
    std::vector<std::uint64_t> publish_to_last_queued;
    std::vector<std::uint64_t> publish_to_last_written;
    std::vector<std::uint64_t> publish_to_first_observed;
    std::vector<std::uint64_t> publish_to_last_observed;
    std::vector<std::uint64_t> queued_last_to_first_send;
    std::vector<std::uint64_t> send_phase;
    std::uint64_t job_broadcasts = 0;
    std::uint64_t jobs_issued = 0;
};

PhaseResult run_phases(const FixtureData& fixture, int clients) {
    constexpr int kPublications = 60;
    constexpr std::size_t kMaxGenerations = 8192;
    constexpr std::size_t kMaxIssueEvents = 8192;
    struct Rec {
        std::vector<std::atomic<std::uint64_t>> issue_begin;
        std::vector<std::atomic<std::uint64_t>> issue_end;
        std::vector<std::atomic<std::uint64_t>> encode_begin;
        std::vector<std::atomic<std::uint64_t>> queued;
        std::vector<std::atomic<std::uint64_t>> send_begin;
        std::vector<std::atomic<std::uint64_t>> written;
        std::atomic<std::uint64_t> issue_begin_total{0};
        std::atomic<std::uint64_t> issue_end_total{0};
        std::atomic<std::uint64_t> written_total{0};
        Rec()
            : issue_begin(kMaxIssueEvents), issue_end(kMaxIssueEvents),
              encode_begin(kMaxGenerations), queued(kMaxGenerations),
              send_begin(kMaxGenerations), written(kMaxGenerations) {}
    } rec;
    ServerTestHooks hooks;
    hooks.job_issue_begin = [&](std::uint64_t, std::uint64_t ns) {
        const auto index =
            rec.issue_begin_total.fetch_add(1, std::memory_order_relaxed);
        if (index < kMaxIssueEvents)
            rec.issue_begin[index].store(ns, std::memory_order_relaxed);
    };
    hooks.job_issue_end = [&](std::uint64_t, std::uint64_t ns) {
        const auto index =
            rec.issue_end_total.fetch_add(1, std::memory_order_relaxed);
        if (index < kMaxIssueEvents)
            rec.issue_end[index].store(ns, std::memory_order_relaxed);
    };
    hooks.job_push_encode_begin = [&](std::uint64_t generation, std::uint64_t ns) {
        if (generation < kMaxGenerations)
            rec.encode_begin[generation].store(ns, std::memory_order_relaxed);
    };
    hooks.job_push_queued = [&](std::uint64_t generation, std::uint64_t ns) {
        if (generation < kMaxGenerations)
            rec.queued[generation].store(ns, std::memory_order_relaxed);
    };
    hooks.job_push_send_begin = [&](std::uint64_t generation, std::uint64_t ns) {
        if (generation < kMaxGenerations)
            rec.send_begin[generation].store(ns, std::memory_order_relaxed);
    };
    hooks.job_push_written = [&](std::uint64_t generation, std::uint64_t ns) {
        if (generation < kMaxGenerations)
            rec.written[generation].store(ns, std::memory_order_relaxed);
        rec.written_total.fetch_add(1, std::memory_order_release);
    };

    ServerConfig config;
    config.mock_mode = true;
    config.nonce_epoch = 0;
    config.nonce_first_sequence = 176515;
    config.log_level = LogLevel::off;
    config.idle_timeout_ms = 600000;
    config.max_connections = static_cast<std::size_t>(clients) + 8;
    config.max_authenticated_sessions = static_cast<std::size_t>(clients) + 8;
    ServerHarness harness(config, {}, hooks);
    harness.set_initial_publication(fixture_publication(fixture, "phase-0"));
    harness.start();
    std::vector<Client> sockets(static_cast<std::size_t>(clients));
    for (int i = 0; i < clients; ++i) {
        if (!sockets[static_cast<std::size_t>(i)].open(harness.port()))
            throw std::runtime_error("connect failed");
        auto& socket = sockets[static_cast<std::size_t>(i)];
        if (!socket.send(login_request("l" + std::to_string(i),
                                       "w" + std::to_string(i) + ".1") +
                         job_request("j" + std::to_string(i))))
            throw std::runtime_error("setup send failed");
        (void)socket.line();
        (void)socket.line();
    }
    PhaseResult result;
    result.clients = clients;
    result.publications = kPublications;
    for (int p = 1; p <= kPublications; ++p) {
        std::this_thread::sleep_for(
            std::chrono::microseconds(3000 + (p * 7919) % 17000));
        const auto issue_begin_start =
            rec.issue_begin_total.load(std::memory_order_relaxed);
        const auto written_start =
            rec.written_total.load(std::memory_order_acquire);
        const auto published = now_ns();
        if (!harness.source().publish(
                fixture_publication(fixture, "phase-" + std::to_string(p))))
            throw std::runtime_error("publish failed");
        std::vector<bool> got(static_cast<std::size_t>(clients), false);
        std::vector<std::uint64_t> observed(static_cast<std::size_t>(clients));
        std::vector<std::uint64_t> generations(static_cast<std::size_t>(clients));
        int remaining = clients;
        std::vector<pollfd> poll_fds(static_cast<std::size_t>(clients));
        const auto deadline = Clock::now() + std::chrono::seconds(5);
        while (remaining > 0) {
            for (int i = 0; i < clients; ++i)
                poll_fds[static_cast<std::size_t>(i)] = {
                    sockets[static_cast<std::size_t>(i)].fd, POLLIN, 0};
            ::poll(poll_fds.data(), poll_fds.size(), 50);
            if (Clock::now() > deadline)
                throw std::runtime_error("push timeout");
            for (int i = 0; i < clients; ++i) {
                const auto index = static_cast<std::size_t>(i);
                if (got[index] ||
                    !(poll_fds[index].revents & POLLIN))
                    continue;
                auto& socket = sockets[index];
                socket.drain();
                for (;;) {
                    const auto pos = socket.in.find('\n');
                    if (pos == std::string::npos) break;
                    const auto line = socket.in.substr(0, pos);
                    socket.in.erase(0, pos + 1);
                    if (line.find("\"Stratum\"") == std::string::npos) continue;
                    got[index] = true;
                    --remaining;
                    observed[index] = now_ns();
                    const auto id_text = job_id_text(line);
                    const auto parsed = parse_uint64_decimal(id_text);
                    if (!parsed)
                        throw std::runtime_error("non-numeric job_id");
                    generations[index] = parsed.value;
                    break;
                }
            }
        }
        for (int spin = 0; spin < 100000; ++spin) {
            if (rec.written_total.load(std::memory_order_acquire) >=
                written_start + static_cast<std::uint64_t>(clients))
                break;
            std::this_thread::yield();
        }
        if (rec.written_total.load(std::memory_order_acquire) <
            written_start + static_cast<std::uint64_t>(clients))
            throw std::runtime_error("write hook timeout");
        std::vector<std::uint64_t> issue_begin(static_cast<std::size_t>(clients));
        std::vector<std::uint64_t> issue_end(static_cast<std::size_t>(clients));
        for (int i = 0; i < clients; ++i) {
            const auto index = issue_begin_start +
                               static_cast<std::uint64_t>(i);
            if (index >= kMaxIssueEvents)
                throw std::runtime_error("issue event overflow");
            issue_begin[static_cast<std::size_t>(i)] =
                rec.issue_begin[static_cast<std::size_t>(index)].load(
                    std::memory_order_relaxed);
            issue_end[static_cast<std::size_t>(i)] =
                rec.issue_end[static_cast<std::size_t>(index)].load(
                    std::memory_order_relaxed);
            if (issue_begin[static_cast<std::size_t>(i)] == 0 ||
                issue_end[static_cast<std::size_t>(i)] == 0)
                throw std::runtime_error("missing issue timestamps");
        }
        std::uint64_t first_issue = ~0ull, last_queued = 0, first_send = ~0ull,
                      last_written = 0, first_observed = ~0ull,
                      last_observed = 0;
        for (int i = 0; i < clients; ++i) {
            const auto index = static_cast<std::size_t>(i);
            const auto gen = generations[index];
            if (gen >= kMaxGenerations)
                throw std::runtime_error("generation bound");
            const auto encode_begin =
                rec.encode_begin[gen].load(std::memory_order_relaxed);
            const auto queued =
                rec.queued[gen].load(std::memory_order_relaxed);
            const auto send_begin =
                rec.send_begin[gen].load(std::memory_order_relaxed);
            const auto written =
                rec.written[gen].load(std::memory_order_relaxed);
            if (encode_begin == 0 || queued == 0 || send_begin == 0 ||
                written == 0)
                throw std::runtime_error("missing push timestamps");
            first_issue = std::min(first_issue, issue_begin[index]);
            last_queued = std::max(last_queued, queued);
            first_send = std::min(first_send, send_begin);
            last_written = std::max(last_written, written);
            first_observed = std::min(first_observed, observed[index]);
            last_observed = std::max(last_observed, observed[index]);
            result.issue_begin_to_end.push_back(
                issue_end[index] - issue_begin[index]);
            result.encode_begin_to_queued.push_back(queued - encode_begin);
            result.queued_to_send_begin.push_back(send_begin - queued);
            result.socket_write_completion.push_back(written - send_begin);
            result.client_observation.push_back(
                observed[index] >= send_begin ? observed[index] - send_begin
                                              : 0);
        }
        result.publish_to_first_issue.push_back(first_issue - published);
        result.publish_to_last_queued.push_back(last_queued - published);
        result.publish_to_last_written.push_back(last_written - published);
        result.publish_to_first_observed.push_back(first_observed - published);
        result.publish_to_last_observed.push_back(last_observed - published);
        result.queued_last_to_first_send.push_back(first_send - last_queued);
        result.send_phase.push_back(last_written - first_send);
    }
    for (auto& socket : sockets) socket.close_fd();
    harness.stop();
    const auto metrics = harness.metrics();
    result.job_broadcasts = metrics.job_broadcasts;
    result.jobs_issued = metrics.jobs_issued;
    return result;
}

std::string result_json(const PhaseResult& r) {
    std::ostringstream o;
    o << "{\"clients\":" << r.clients
      << ",\"publications\":" << r.publications
      << ",\"job_broadcasts\":" << r.job_broadcasts
      << ",\"jobs_issued\":" << r.jobs_issued
      << ",\"publish_to_first_issue\":" << json(summarize(r.publish_to_first_issue))
      << ",\"publish_to_last_queued\":" << json(summarize(r.publish_to_last_queued))
      << ",\"publish_to_last_written\":" << json(summarize(r.publish_to_last_written))
      << ",\"publish_to_first_observed\":" << json(summarize(r.publish_to_first_observed))
      << ",\"publish_to_last_observed\":" << json(summarize(r.publish_to_last_observed))
      << ",\"per_session_job_construction\":"
      << json(summarize(r.issue_begin_to_end))
      << ",\"json_encode_and_queue\":" << json(summarize(r.encode_begin_to_queued))
      << ",\"queued_to_send_begin\":" << json(summarize(r.queued_to_send_begin))
      << ",\"socket_write_completion\":"
      << json(summarize(r.socket_write_completion))
      << ",\"client_observation_from_send_begin\":"
      << json(summarize(r.client_observation))
      << ",\"queued_last_to_first_send\":"
      << json(summarize(r.queued_last_to_first_send))
      << ",\"send_phase\":" << json(summarize(r.send_phase)) << "}";
    return o.str();
}

} // namespace

int main(int argc, char** argv) {
    try {
        if (argc < 3) {
            std::cerr << "usage: mp007b-p2c-phases <fixture.txt> <fixture.block>\n";
            return 2;
        }
        const FixtureData fixture = load_fixture(argv[1], argv[2]);
        std::cout << "{\"measurement_type\":\"mp007b_p2c_phases\""
                  << ",\"scope\":\"CPU-only in-process server, 127.0.0.1 "
                     "ephemeral, fixture 16276122; timing hooks enabled\""
                  << ",\"runs\":[";
        bool first = true;
        for (int clients : {1, 8, 32}) {
            const auto result = run_phases(fixture, clients);
            if (!first) std::cout << ',';
            first = false;
            std::cout << result_json(result);
        }
        std::cout << "]}\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "phases failure: " << error.what() << '\n';
        return 1;
    }
}
