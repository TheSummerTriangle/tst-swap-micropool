// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Swap MicroPool contributors
//
// MP-007B (P1-B, P1-C) dispatch regressions. Author: claude/mp-007b.
//
// P1-B: a submit deferred by the per-iteration verification budget is parsed
// once and keeps its place at the head of its connection queue.
// P1-C: verification grants rotate one connection at a time among contending
// connections, including across connection arrivals and departures.
//
// Contention is staged deterministically: the owner loop is held in the
// before_frame_dispatch hook while every client writes its burst, so all
// bursts are read in the same loop pass and contend from the first grant.
// A global verification window of G grants then freezes the per-connection
// share: every later submit is answered `verification limited`.
#include "server_test_support.hpp"
#include "tst/micropool/protocol.hpp"
#include "tst/micropool/server.hpp"
#include "test_support.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <iostream>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

using namespace tst::micropool;
using namespace mp_server_test;

namespace {

constexpr std::int64_t kWrongHash = -32502;
constexpr std::int64_t kLimited = -32507;
constexpr std::int64_t kParseErrorCode = -32700;

// Owner-loop gate on ServerTestHooks::before_frame_dispatch. Calls are
// counted from arm(); the call numbered `block_at` holds the owner loop until
// release(). `on_call` runs on the owner thread for every armed call.
class DispatchGate {
public:
    void hook() {
        std::unique_lock<std::mutex> lock(mutex_);
        if (!armed_) return;
        ++calls_;
        if (on_call_) on_call_(calls_);
        if (calls_ != block_at_) return;
        blocked_ = true;
        cv_.notify_all();
        cv_.wait(lock, [this] { return released_; });
        released_ = false;
    }

    void arm(int block_at, std::function<void(int)> on_call = {}) {
        std::lock_guard<std::mutex> lock(mutex_);
        armed_ = true;
        calls_ = 0;
        block_at_ = block_at;
        released_ = false;
        on_call_ = std::move(on_call);
    }

    void disarm() {
        std::lock_guard<std::mutex> lock(mutex_);
        armed_ = false;
        block_at_ = -1;
        on_call_ = {};
    }

    bool wait_blocked(int timeout_ms = 3000) {
        std::unique_lock<std::mutex> lock(mutex_);
        return cv_.wait_for(lock, std::chrono::milliseconds(timeout_ms),
                            [this] { return blocked_; });
    }

    void release() {
        std::lock_guard<std::mutex> lock(mutex_);
        released_ = true;
        blocked_ = false;
        cv_.notify_all();
    }

    // Releases the held call and, atomically, re-arms so that the
    // `block_at`-th later call holds again (no owner pass can slip between).
    void release_and_arm(int block_at) {
        std::lock_guard<std::mutex> lock(mutex_);
        released_ = true;
        blocked_ = false;
        calls_ = 0;
        block_at_ = block_at;
        cv_.notify_all();
    }

    ServerTestHooks hooks() {
        ServerTestHooks hooks;
        hooks.before_frame_dispatch = [this] { hook(); };
        return hooks;
    }

private:
    std::mutex mutex_;
    std::condition_variable cv_;
    bool armed_ = false;
    int calls_ = 0;
    int block_at_ = -1;
    bool blocked_ = false;
    bool released_ = false;
    std::function<void(int)> on_call_;
};

ServerConfig dispatch_config(std::size_t connections) {
    ServerConfig config;
    config.mock_mode = true;
    config.nonce_epoch = 0;
    config.nonce_first_sequence = 176515;
    config.auth_timeout_ms = 5000;
    config.idle_timeout_ms = 60000;
    config.job_ttl_ms = 0;
    config.log_level = LogLevel::off;
    config.max_connections = connections;
    config.max_authenticated_sessions = connections;
    config.max_replay_entries_per_job = 4096;
    config.max_history = 64;
    config.max_requests_per_iteration = 64;
    config.max_requests_per_connection_per_iteration = 8;
    config.max_pending_frames_per_connection = 512;
    config.max_pending_output_bytes = 1 << 20;
    config.max_global_output_bytes = 1 << 22;
    config.verification_window_ms = 600000;
    config.max_verifications_per_connection_per_window = 100000;
    config.max_verifications_global_per_window = 100000;
    config.max_verifications_per_iteration = 1;
    config.max_limited_replies_per_connection_per_window = 100000;
    config.protocol_error_limit = 64;
    return config;
}

struct Worker {
    explicit Worker(TcpClient connected) : client(std::move(connected)) {}
    TcpClient client;
    std::string job_id;
    std::uint64_t height = 0;
    std::size_t frames_sent = 0;
};

std::string job_id_of(const std::string& line) {
    JsonDoc doc(line);
    auto* id = jfield(jfield(doc.root(), "result"), "job_id");
    if (!id) throw std::runtime_error("missing job id: " + line);
    if (yyjson_is_str(id)) return std::string(yyjson_get_str(id), yyjson_get_len(id));
    return std::string(yyjson_get_raw(id), yyjson_get_len(id));
}

std::uint64_t height_of(const std::string& line) {
    JsonDoc doc(line);
    const auto height = juint(jfield(doc.root(), "result"), "height");
    if (!height) throw std::runtime_error("missing height");
    return *height;
}

bool is_job_push(const std::string& line) {
    return line.find("\"method\":\"job\"") != std::string::npos;
}

// Next response line, skipping unsolicited job pushes.
std::string read_reply(TcpClient& client, int timeout_ms = 5000) {
    for (;;) {
        auto line = read_line_required(client, timeout_ms);
        if (!is_job_push(line)) return line;
    }
}

void login_worker(Worker& worker, const std::string& name) {
    worker.client.send_all(login_request("l-" + name, name));
    JsonDoc login(read_reply(worker.client));
    if (jstring(login.root(), "result") != std::optional<std::string>{"ok"})
        throw std::runtime_error("login failed for " + name);
    worker.client.send_all(job_request("j-" + name));
    const auto job = read_reply(worker.client);
    worker.job_id = job_id_of(job);
    worker.height = height_of(job);
    worker.frames_sent += 2;
}

std::string invalid_submit(Worker& worker, const std::string& id, std::uint32_t nonce) {
    ++worker.frames_sent;
    return submit_request(id, worker.height, "\"" + worker.job_id + "\"", nonce,
                          ProofEdges{});
}

// Reads `count` submit replies in request order and returns how many received
// a verification grant (anything but `verification limited`).
std::size_t read_granted(mp_test::Runner& test, Worker& worker, const std::string& prefix,
                         std::size_t count) {
    std::size_t granted = 0;
    for (std::size_t i = 0; i < count; ++i) {
        JsonDoc doc(read_reply(worker.client));
        MP_CHECK(test, jstring(doc.root(), "id") ==
                           std::optional<std::string>{prefix + std::to_string(i)});
        const auto code = jerror_code(doc.root());
        MP_CHECK(test, code == std::optional<std::int64_t>{kWrongHash} ||
                           code == std::optional<std::int64_t>{kLimited});
        if (code != std::optional<std::int64_t>{kLimited}) ++granted;
    }
    return granted;
}

double jain(const std::vector<std::size_t>& shares) {
    double sum = 0, squares = 0;
    for (auto share : shares) {
        sum += static_cast<double>(share);
        squares += static_cast<double>(share) * static_cast<double>(share);
    }
    return squares > 0 ? sum * sum / (static_cast<double>(shares.size()) * squares) : 0;
}

// The idle connection is the oldest (lowest id), the position that gave its
// successor a 2.00x share under the per-pass index rotation (MP-007A §4).
void test_contention_fair_share(mp_test::Runner& test, const FixtureData& fixture,
                                std::size_t k, std::size_t grants_per_worker,
                                std::size_t burst) {
    const std::size_t global = k * grants_per_worker;
    ServerConfig config = dispatch_config(k + 4);
    config.max_verifications_global_per_window = global;
    DispatchGate gate;
    ServerHarness harness(config, {}, gate.hooks());
    harness.set_initial_publication(fixture_publication(fixture, "tpl-fair"));
    harness.start();

    Worker idle{harness.connect_client()};
    login_worker(idle, "idle.1");
    std::vector<Worker> workers;
    workers.reserve(k);
    for (std::size_t i = 0; i < k; ++i) {
        workers.push_back(Worker{harness.connect_client()});
        login_worker(workers[i], "w" + std::to_string(i) + ".1");
    }

    gate.arm(1);
    idle.client.send_all(job_request("trigger"));
    ++idle.frames_sent;
    MP_CHECK(test, gate.wait_blocked());
    for (std::size_t i = 0; i < k; ++i) {
        std::string data;
        for (std::size_t s = 0; s < burst; ++s)
            data += invalid_submit(workers[i], "s" + std::to_string(s),
                                   static_cast<std::uint32_t>(1000 * (i + 1) + s));
        workers[i].client.send_all(data);
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    gate.release();
    gate.disarm();
    (void)read_reply(idle.client);

    std::vector<std::size_t> shares;
    for (std::size_t i = 0; i < k; ++i)
        shares.push_back(read_granted(test, workers[i], "s", burst));
    harness.stop();
    const auto metrics = harness.metrics();

    const auto [lo, hi] = std::minmax_element(shares.begin(), shares.end());
    std::cout << "contention k=" << k << " global=" << global << " min=" << *lo
              << " max=" << *hi << " jain=" << jain(shares)
              << " deferred=" << metrics.verification_deferred
              << " parses=" << metrics.request_parses << '\n';
    // P1-C: exact rotation gives every contender the same share.
    for (std::size_t i = 0; i < k; ++i) MP_EQ(test, shares[i], grants_per_worker);
    MP_CHECK(test, jain(shares) >= 0.99);
    MP_EQ(test, metrics.verification_work, static_cast<std::uint64_t>(global));
    MP_EQ(test, metrics.verification_limited,
          static_cast<std::uint64_t>(k * burst - global));
    // P1-B: every frame parsed exactly once even though deferrals far
    // outnumber frames.
    std::size_t frames = idle.frames_sent;
    for (const auto& worker : workers) frames += worker.frames_sent;
    MP_EQ(test, metrics.request_parses, static_cast<std::uint64_t>(frames));
    MP_CHECK(test, metrics.verification_deferred > metrics.request_parses);
}

// Request ordering and protocol validation behind a deferred submit: replies
// follow request order exactly; a malformed frame queued behind a deferred
// submit is rejected in place (once) and does not overtake it.
void test_ordering_and_validation(mp_test::Runner& test, const FixtureData& fixture) {
    constexpr std::size_t k = 3;
    ServerConfig config = dispatch_config(k + 4);
    DispatchGate gate;
    ServerHarness harness(config, {}, gate.hooks());
    harness.set_initial_publication(fixture_publication(fixture, "tpl-order"));
    harness.start();
    Worker idle{harness.connect_client()};
    login_worker(idle, "idle.1");
    std::vector<Worker> workers;
    workers.reserve(k);
    for (std::size_t i = 0; i < k; ++i) {
        workers.push_back(Worker{harness.connect_client()});
        login_worker(workers[i], "o" + std::to_string(i) + ".1");
    }
    gate.arm(1);
    idle.client.send_all(job_request("trigger"));
    ++idle.frames_sent;
    MP_CHECK(test, gate.wait_blocked());
    for (std::size_t i = 0; i < k; ++i) {
        auto& w = workers[i];
        const auto base = static_cast<std::uint32_t>(100 * (i + 1));
        std::string data;
        data += invalid_submit(w, "a", base + 1);
        data += invalid_submit(w, "b", base + 2);
        data += "{not json\n";
        ++w.frames_sent;
        data += "{\"jsonrpc\":\"2.0\",\"id\":\"u\",\"method\":\"nosuch\",\"params\":{}}\n";
        ++w.frames_sent;
        data += invalid_submit(w, "c", base + 3);
        data += job_request("g");
        ++w.frames_sent;
        data += invalid_submit(w, "d", base + 4);
        w.client.send_all(data);
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    gate.release();
    gate.disarm();
    (void)read_reply(idle.client);

    for (auto& w : workers) {
        const auto expect_submit = [&](const std::string& id) {
            JsonDoc doc(read_reply(w.client));
            MP_CHECK(test, jstring(doc.root(), "id") == std::optional<std::string>{id});
            MP_CHECK(test, jerror_code(doc.root()) == std::optional<std::int64_t>{kWrongHash});
        };
        expect_submit("a");
        expect_submit("b");
        {
            JsonDoc doc(read_reply(w.client));
            MP_CHECK(test, jnull(doc.root(), "id"));
            MP_CHECK(test, jerror_code(doc.root()) ==
                               std::optional<std::int64_t>{kParseErrorCode});
        }
        {
            JsonDoc doc(read_reply(w.client));
            MP_CHECK(test, jnull(doc.root(), "id"));
            MP_CHECK(test, jerror_code(doc.root()).has_value());
        }
        expect_submit("c");
        {
            const auto line = read_reply(w.client);
            JsonDoc doc(line);
            MP_CHECK(test, jstring(doc.root(), "id") == std::optional<std::string>{"g"});
            MP_CHECK(test, job_id_of(line) == w.job_id);
        }
        expect_submit("d");
    }
    harness.stop();
    const auto metrics = harness.metrics();
    std::size_t frames = idle.frames_sent;
    for (const auto& w : workers) frames += w.frames_sent;
    MP_EQ(test, metrics.request_parses, static_cast<std::uint64_t>(frames));
    MP_EQ(test, metrics.protocol_errors, static_cast<std::uint64_t>(2 * k));
    MP_EQ(test, metrics.verification_work, static_cast<std::uint64_t>(4 * k));
    MP_CHECK(test, metrics.verification_deferred >= 1u);
}

// Arrival: a connection that connects while others contend joins the
// rotation and receives one grant per rotation from then on.
void test_arrival_joins_rotation(mp_test::Runner& test, const FixtureData& fixture) {
    constexpr std::size_t k = 4;
    constexpr std::size_t global = 60;
    constexpr int hold_pass = 9;
    constexpr std::size_t burst = 40;
    ServerConfig config = dispatch_config(k + 4);
    config.max_verifications_global_per_window = global;
    DispatchGate gate;
    ServerHarness harness(config, {}, gate.hooks());
    harness.set_initial_publication(fixture_publication(fixture, "tpl-arrive"));
    harness.start();
    Worker idle{harness.connect_client()};
    login_worker(idle, "idle.1");
    std::vector<Worker> workers;
    workers.reserve(k);
    for (std::size_t i = 0; i < k; ++i) {
        workers.push_back(Worker{harness.connect_client()});
        login_worker(workers[i], "a" + std::to_string(i) + ".1");
    }
    gate.arm(1);
    idle.client.send_all(job_request("trigger"));
    MP_CHECK(test, gate.wait_blocked());
    for (std::size_t i = 0; i < k; ++i) {
        std::string data;
        for (std::size_t s = 0; s < burst; ++s)
            data += invalid_submit(workers[i], "s" + std::to_string(s),
                                   static_cast<std::uint32_t>(1000 * (i + 1) + s));
        workers[i].client.send_all(data);
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    // Hold again before dispatch of the hold_pass-th contended pass.
    gate.release_and_arm(hold_pass);
    MP_CHECK(test, gate.wait_blocked());
    // Arrival: connect, log in and queue a burst without a job (unknown job
    // ids still pass verification admission, as any submit does).
    Worker late{harness.connect_client()};
    std::string data = login_request("l-late", "late.1");
    for (std::size_t s = 0; s < burst; ++s)
        data += submit_request("s" + std::to_string(s), 1, "\"unknown\"",
                               static_cast<std::uint32_t>(9000 + s), ProofEdges{});
    late.client.send_all(data);
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    gate.release();
    gate.disarm();
    (void)read_reply(idle.client);

    std::vector<std::size_t> shares;
    for (std::size_t i = 0; i < k; ++i)
        shares.push_back(read_granted(test, workers[i], "s", burst));
    {
        JsonDoc login(read_reply(late.client));
        MP_CHECK(test, jstring(login.root(), "result") == std::optional<std::string>{"ok"});
    }
    std::size_t late_granted = 0;
    for (std::size_t s = 0; s < burst; ++s) {
        JsonDoc doc(read_reply(late.client));
        MP_CHECK(test, jstring(doc.root(), "id") ==
                           std::optional<std::string>{"s" + std::to_string(s)});
        if (jerror_code(doc.root()) != std::optional<std::int64_t>{kLimited}) ++late_granted;
    }
    harness.stop();
    const auto metrics = harness.metrics();
    const auto [lo, hi] = std::minmax_element(shares.begin(), shares.end());
    // Grants before the newcomer can contend: hold_pass - 1 before the hold,
    // then the held pass and the accept pass (the newcomer is read on the
    // pass after it is accepted): hold_pass + 1, plus one pass of slack.
    const std::size_t before = static_cast<std::size_t>(hold_pass) + 2;
    const std::size_t fair_after = (global - before) / (k + 1);
    std::cout << "arrival existing min=" << *lo << " max=" << *hi
              << " newcomer=" << late_granted << " fair_after~" << fair_after << '\n';
    MP_CHECK(test, *hi - *lo <= 1);
    MP_CHECK(test, late_granted + 1 >= fair_after);
    MP_CHECK(test, late_granted <= fair_after + 1);
    MP_CHECK(test, late_granted <= *lo);
    MP_EQ(test, metrics.verification_work, static_cast<std::uint64_t>(global));
}

// Departure: a contending connection resets while holding a deferred submit
// (and possibly the rotation cursor). The remaining contenders keep strict
// rotation; nothing is dispatched for the departed connection afterwards.
void test_departure_keeps_rotation(mp_test::Runner& test, const FixtureData& fixture,
                                   int hold_pass, bool graceful) {
    constexpr std::size_t k = 4;
    constexpr std::size_t global = 48;
    constexpr std::size_t burst = 30;
    constexpr std::size_t leaver = 1;
    ServerConfig config = dispatch_config(k + 4);
    config.max_verifications_global_per_window = global;
    DispatchGate gate;
    ServerHarness harness(config, {}, gate.hooks());
    harness.set_initial_publication(fixture_publication(fixture, "tpl-depart"));
    harness.start();
    Worker idle{harness.connect_client()};
    login_worker(idle, "idle.1");
    std::vector<Worker> workers;
    workers.reserve(k);
    for (std::size_t i = 0; i < k; ++i) {
        workers.push_back(Worker{harness.connect_client()});
        login_worker(workers[i], "d" + std::to_string(i) + ".1");
    }
    gate.arm(1);
    idle.client.send_all(job_request("trigger"));
    MP_CHECK(test, gate.wait_blocked());
    for (std::size_t i = 0; i < k; ++i) {
        std::string data;
        for (std::size_t s = 0; s < burst; ++s)
            data += invalid_submit(workers[i], "s" + std::to_string(s),
                                   static_cast<std::uint32_t>(1000 * (i + 1) + s));
        workers[i].client.send_all(data);
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    gate.release_and_arm(hold_pass);
    MP_CHECK(test, gate.wait_blocked());
    if (graceful)
        workers[leaver].client.half_close_write();
    else
        workers[leaver].client.reset_abruptly();
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    gate.release();
    gate.disarm();
    (void)read_reply(idle.client);

    std::vector<std::size_t> shares;
    for (std::size_t i = 0; i < k; ++i) {
        if (i == leaver) continue;
        shares.push_back(read_granted(test, workers[i], "s", burst));
    }
    std::size_t leaver_granted = 0;
    if (graceful) {
        // A half-closed peer still drains its queue in order, then is closed.
        leaver_granted = read_granted(test, workers[leaver], "s", burst);
        MP_CHECK(test, workers[leaver].client.wait_eof(3000));
    }
    harness.stop();
    const auto metrics = harness.metrics();
    const auto [lo, hi] = std::minmax_element(shares.begin(), shares.end());
    std::cout << "departure hold=" << hold_pass << " graceful=" << graceful
              << " remaining min=" << *lo << " max=" << *hi
              << " leaver=" << leaver_granted << " work=" << metrics.verification_work
              << '\n';
    MP_CHECK(test, *hi - *lo <= 1);
    MP_EQ(test, metrics.verification_work, static_cast<std::uint64_t>(global));
    if (graceful) {
        // Still a contender until its queue drains: same rotation share.
        MP_CHECK(test, leaver_granted + 1 >= *lo);
        MP_CHECK(test, leaver_granted <= *hi + 1);
    }
    MP_EQ(test, metrics.connections_active, 0u);
    MP_EQ(test, metrics.connections_closed, metrics.connections_total);
}

// Deadline and submission authority across a deferral: a valid network
// candidate share deferred by the budget is evaluated against deadlines at
// the moment it is granted. If its job expired while it waited, it is stale
// and constructs no admitted candidate; otherwise it is accepted once.
void test_deferred_submit_deadline(mp_test::Runner& test, const FixtureData& fixture,
                                   bool expire_while_deferred) {
    std::atomic<std::uint64_t> clock{1000000};
    ServerConfig config = dispatch_config(4);
    config.job_ttl_ms = 1000;
    DispatchGate gate;
    ServerHarness harness(config, [&clock] { return clock.load(); }, gate.hooks());
    harness.set_initial_publication(fixture_publication(fixture, "tpl-deadline"));
    harness.start();
    Worker v{harness.connect_client()};
    login_worker(v, "valid.1");

    // Call 1: trigger pass (held). Call 2: v1 granted, v2 deferred (cached).
    // Call 3: before v2 is granted, optionally advance past the job TTL.
    gate.arm(1, [&clock, expire_while_deferred](int call) {
        if (call == 3 && expire_while_deferred) clock.fetch_add(1500);
    });
    v.client.send_all(job_request("trigger"));
    MP_CHECK(test, gate.wait_blocked());
    std::string data;
    data += submit_request("v1", v.height, "\"" + v.job_id + "\"", fixture.nonce + 1,
                           fixture.proof);
    data += submit_request("v2", v.height, "\"" + v.job_id + "\"", fixture.nonce,
                           fixture.proof);
    v.client.send_all(data);
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    gate.release();
    (void)read_reply(v.client);
    {
        JsonDoc doc(read_reply(v.client));
        MP_CHECK(test, jstring(doc.root(), "id") == std::optional<std::string>{"v1"});
        MP_CHECK(test, jerror_code(doc.root()).has_value());
    }
    JsonDoc v2(read_reply(v.client));
    gate.disarm();
    harness.stop();
    const auto metrics = harness.metrics();
    MP_CHECK(test, jstring(v2.root(), "id") == std::optional<std::string>{"v2"});
    MP_CHECK(test, metrics.verification_deferred >= 1u);
    MP_EQ(test, metrics.request_parses, 5u);
    std::cout << "deadline expire=" << expire_while_deferred
              << " accepted=" << metrics.accepted_shares << " stale=" << metrics.stale_shares
              << " expired=" << metrics.jobs_expired
              << " sink_admissions=" << metrics.mock_sink_admissions
              << " candidates=" << metrics.candidate_constructed << '\n';
    if (expire_while_deferred) {
        MP_CHECK(test, jstring(v2.root(), "result") == std::optional<std::string>{"stale"});
        MP_EQ(test, metrics.accepted_shares, 0u);
        MP_EQ(test, metrics.stale_shares, 1u);
        MP_CHECK(test, metrics.jobs_expired >= 1u);
        // Same as 705cb23: the stale network candidate is still recorded
        // for the block lifecycle; it earns no share credit.
        MP_EQ(test, metrics.mock_sink_admissions, 1u);
    } else {
        MP_CHECK(test, jstring(v2.root(), "result") == std::optional<std::string>{"ok"});
        MP_EQ(test, metrics.accepted_shares, 1u);
        MP_EQ(test, metrics.jobs_expired, 0u);
        MP_EQ(test, metrics.mock_sink_admissions, 1u);
    }
}

} // namespace

int main(int argc, char** argv) {
    mp_test::Runner test("mp-server-dispatch-fairness-tests");
    try {
        if (argc < 3) throw std::invalid_argument("expected fixture txt and block");
        const auto fixture = load_fixture(argv[1], argv[2]);
        test_contention_fair_share(test, fixture, 4, 10, 20);
        test_contention_fair_share(test, fixture, 16, 4, 8);
        test_contention_fair_share(test, fixture, 48, 3, 6);
        test_ordering_and_validation(test, fixture);
        test_arrival_joins_rotation(test, fixture);
        for (int hold = 3; hold <= 6; ++hold) {
            test_departure_keeps_rotation(test, fixture, hold, false);
            test_departure_keeps_rotation(test, fixture, hold, true);
        }
        test_deferred_submit_deadline(test, fixture, false);
        test_deferred_submit_deadline(test, fixture, true);
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << error.what() << '\n';
        return 1;
    }
    return test.finish();
}
