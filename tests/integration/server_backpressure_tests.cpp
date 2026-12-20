// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Swap MicroPool contributors
//
// MP-007B P2-A: bounded cost of sustained rate-limited submission floods.
// A connection that exceeds its finite burst of limited replies in a
// verification window stops being read until the limiting window rolls.
// Already-read frames keep their order and job delivery, deadlines, verification
// limits and legitimate bursts remain intact; the connection is not closed.
#include "server_test_support.hpp"
#include "tst/micropool/protocol.hpp"
#include "tst/micropool/server.hpp"
#include "test_support.hpp"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <iostream>
#include <optional>
#include <string>
#include <thread>
#include <vector>

using namespace tst::micropool;
using namespace mp_server_test;

namespace {

constexpr std::int64_t kWrongHash = -32502;
constexpr std::int64_t kLimited = -32507;

ServerConfig backpressure_config() {
    ServerConfig config;
    config.mock_mode = true;
    config.nonce_epoch = 0;
    config.nonce_first_sequence = 176515;
    config.auth_timeout_ms = 5000;
    config.idle_timeout_ms = 60000;
    config.job_ttl_ms = 0;
    config.log_level = LogLevel::off;
    config.max_connections = 16;
    config.max_authenticated_sessions = 16;
    config.max_replay_entries_per_job = 4096;
    config.max_history = 64;
    config.max_requests_per_iteration = 16;
    config.max_requests_per_connection_per_iteration = 8;
    config.max_pending_frames_per_connection = 64;
    config.max_read_chunk_bytes = 65536;
    config.max_pending_output_bytes = 1 << 20;
    config.max_global_output_bytes = 1 << 22;
    config.verification_window_ms = 1000;
    config.max_verifications_per_connection_per_window = 2;
    config.max_verifications_global_per_window = 8;
    config.max_verifications_per_iteration = 8;
    config.max_limited_replies_per_connection_per_window = 3;
    config.protocol_error_limit = 32;
    return config;
}

std::string job_id_of(const std::string& line) {
    JsonDoc doc(line);
    auto* result = jfield(doc.root(), "result");
    if (!result) result = jfield(doc.root(), "params");
    auto* id = jfield(result, "job_id");
    if (!id) throw std::runtime_error("missing job_id in: " + line);
    if (yyjson_is_str(id)) return std::string(yyjson_get_str(id), yyjson_get_len(id));
    return std::string(yyjson_get_raw(id), yyjson_get_len(id));
}

std::uint64_t height_of(const std::string& line) {
    JsonDoc doc(line);
    auto* result = jfield(doc.root(), "result");
    if (!result) result = jfield(doc.root(), "params");
    const auto height = juint(result, "height");
    if (!height) throw std::runtime_error("missing height");
    return *height;
}

std::string login_and_job(TcpClient& client, const std::string& login,
                          const std::string& prefix = "l") {
    client.send_all(login_request(prefix + "1", login));
    JsonDoc login_doc(read_line_required(client));
    if (jstring(login_doc.root(), "result") != std::optional<std::string>{"ok"})
        throw std::runtime_error("login failed");
    client.send_all(job_request(prefix + "2"));
    return read_line_required(client);
}

std::string invalid_submit(const std::string& id, std::uint64_t height,
                           const std::string& job_id, std::uint32_t nonce) {
    return submit_request(id, height, "\"" + job_id + "\"", nonce, ProofEdges{});
}

// Stages a burst so every byte is already queued in the server's socket when
// the owner loop reads it: the owner is held in before_frame_dispatch while
// clients write, then released to read the whole burst into pending_frames.
void queue_burst_while_owner_held(HookGate& gate, TcpClient& trigger,
                                  const std::string& trigger_line,
                                  const std::function<void()>& send_burst) {
    gate.arm();
    trigger.send_all(trigger_line);
    if (!gate.wait_reached(2000)) throw std::runtime_error("dispatch gate not reached");
    send_burst();
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    gate.release();
}

void test_bounded_limited_burst_ordering_and_resume(mp_test::Runner& test,
                                                    const FixtureData& fixture) {
    std::atomic<std::uint64_t> clock{1000000};
    HookGate gate;
    ServerTestHooks hooks;
    hooks.before_frame_dispatch = [&gate] { gate.hook(); };
    ServerHarness harness(backpressure_config(),
                          [&clock] { return clock.load(); }, hooks);
    harness.set_initial_publication(fixture_publication(fixture, "tpl-bp"));
    harness.start();

    TcpClient flood = harness.connect_client();
    const auto job_line = login_and_job(flood, "flood.1", "f");
    const auto job_id = job_id_of(job_line);
    const auto height = height_of(job_line);

    // Eight already-read frames drain in exact order: two verified, one job
    // reply, then limited replies. The fourth limited reply exceeds the burst
    // allowance and starts per-connection read backpressure.
    queue_burst_while_owner_held(gate, flood, job_request("trigger"), [&] {
        std::string burst;
        burst += invalid_submit("b0", height, job_id, 1);
        burst += invalid_submit("b1", height, job_id, 2);
        burst += invalid_submit("b2", height, job_id, 3);
        burst += job_request("g");
        burst += invalid_submit("b3", height, job_id, 4);
        burst += invalid_submit("b4", height, job_id, 5);
        burst += invalid_submit("b5", height, job_id, 6);
        burst += invalid_submit("b6", height, job_id, 7);
        flood.send_all(burst);
    });

    {
        JsonDoc doc(read_line_required(flood));
        MP_CHECK(test, jstring(doc.root(), "id") == std::optional<std::string>{"trigger"});
    }
    const std::vector<std::string> expect_ids{"b0", "b1", "b2", "g",
                                              "b3", "b4", "b5"};
    for (std::size_t i = 0; i < expect_ids.size(); ++i) {
        const auto line = read_line_required(flood);
        JsonDoc doc(line);
        MP_CHECK(test, jstring(doc.root(), "id") ==
                           std::optional<std::string>{expect_ids[i]});
        if (i == 0 || i == 1) {
            MP_CHECK(test, jerror_code(doc.root()) ==
                               std::optional<std::int64_t>{kWrongHash});
        } else if (i == 3) {
            MP_CHECK(test, job_id_of(line) == job_id);
        } else {
            MP_CHECK(test, jerror_code(doc.root()) ==
                               std::optional<std::int64_t>{kLimited});
        }
    }

    // A frame sent after the queued burst is not read while backpressure holds.
    flood.send_all(invalid_submit("b8", height, job_id, 8));
    {
        auto held = flood.read_line(150);
        MP_CHECK(test, held.timeout && !held.got);
    }

    // Another connection is not backpressured: it still submits and gets a job
    // promptly while the flooder's reads are paused.
    TcpClient healthy = harness.connect_client();
    const auto healthy_job = login_and_job(healthy, "healthy.1", "h");
    healthy.send_all(invalid_submit("h1", height_of(healthy_job),
                                    job_id_of(healthy_job), 200));
    {
        JsonDoc doc(read_line_required(healthy));
        MP_CHECK(test, jstring(doc.root(), "id") == std::optional<std::string>{"h1"});
        MP_CHECK(test, jerror_code(doc.root()) ==
                           std::optional<std::int64_t>{kWrongHash});
    }
    healthy.send_all(job_request("h2"));
    {
        JsonDoc doc(read_line_required(healthy));
        MP_CHECK(test, jstring(doc.root(), "id") == std::optional<std::string>{"h2"});
    }

    // Job pushes still reach the read-paused flooder.
    harness.source().publish(fixture_publication(fixture, "tpl-bp-next"));
    const auto push = read_line_required(flood);
    MP_CHECK(test, push.find("\"id\":\"Stratum\"") != std::string::npos);
    const auto next_job_id = job_id_of(push);

    // Advance past the verification window: queued b6 drains before the
    // socket is read again for b8, preserving request order. Both old-job
    // frames are stale after the template change; a submit for the new job is
    // admitted under the fresh window.
    clock.fetch_add(1000);
    {
        JsonDoc doc(read_line_required(flood));
        MP_CHECK(test, jstring(doc.root(), "id") == std::optional<std::string>{"b6"});
        MP_CHECK(test, jstring(doc.root(), "result") == std::optional<std::string>{"stale"});
    }
    {
        JsonDoc doc(read_line_required(flood));
        MP_CHECK(test, jstring(doc.root(), "id") == std::optional<std::string>{"b8"});
        MP_CHECK(test, jstring(doc.root(), "result") == std::optional<std::string>{"stale"});
    }
    flood.send_all(invalid_submit("b9", height, next_job_id, 9));
    {
        JsonDoc doc(read_line_required(flood));
        MP_CHECK(test, jstring(doc.root(), "id") == std::optional<std::string>{"b9"});
        MP_CHECK(test, jerror_code(doc.root()) ==
                           std::optional<std::int64_t>{kLimited});
    }

    harness.stop();
    const auto metrics = harness.metrics();
    MP_EQ(test, metrics.verification_limited, 5u);
    MP_CHECK(test, metrics.verification_backpressured >= 1u);
    MP_EQ(test, metrics.verification_work, 5u); // b0, b1, h1, stale b6/b8
    MP_EQ(test, metrics.stale_shares, 2u);
    MP_EQ(test, metrics.protocol_errors, 0u);
    MP_EQ(test, metrics.idle_timeouts, 0u);
}

void test_backpressure_preserves_job_deadline(mp_test::Runner& test,
                                              const FixtureData& fixture) {
    std::atomic<std::uint64_t> clock{1000000};
    HookGate gate;
    ServerTestHooks hooks;
    hooks.before_frame_dispatch = [&gate] { gate.hook(); };
    ServerConfig config = backpressure_config();
    config.job_ttl_ms = 600;
    config.max_verifications_per_connection_per_window = 1;
    config.max_verifications_global_per_window = 4;
    config.max_limited_replies_per_connection_per_window = 1;
    ServerHarness harness(config, [&clock] { return clock.load(); }, hooks);
    harness.set_initial_publication(fixture_publication(fixture, "tpl-bp-ttl"));
    harness.start();

    TcpClient client = harness.connect_client();
    const auto job_line = login_and_job(client, "ttl.1", "t");
    const auto job_id = job_id_of(job_line);
    const auto height = height_of(job_line);
    queue_burst_while_owner_held(gate, client, job_request("trigger"), [&] {
        std::string burst;
        burst += invalid_submit("t0", height, job_id, 1);
        burst += invalid_submit("t1", height, job_id, 2);
        burst += invalid_submit("t2", height, job_id, 3);
        burst += invalid_submit("t3", height, job_id, 4);
        client.send_all(burst);
    });
    {
        JsonDoc doc(read_line_required(client));
        MP_CHECK(test, jstring(doc.root(), "id") == std::optional<std::string>{"trigger"});
    }
    for (std::size_t i = 0; i < 3; ++i) {
        JsonDoc doc(read_line_required(client));
        MP_CHECK(test, jstring(doc.root(), "id") ==
                           std::optional<std::string>{"t" + std::to_string(i)});
        if (i == 0)
            MP_CHECK(test, jerror_code(doc.root()) ==
                               std::optional<std::int64_t>{kWrongHash});
        else
            MP_CHECK(test, jerror_code(doc.root()) ==
                               std::optional<std::int64_t>{kLimited});
    }
    client.send_all(invalid_submit("t4", height, job_id, 5));
    clock.fetch_add(700); // past job TTL, still inside verification window
    {
        auto held = client.read_line(120);
        MP_CHECK(test, held.timeout && !held.got);
    }
    clock.fetch_add(400); // window rolls; queued frames see expired job
    {
        JsonDoc doc(read_line_required(client));
        MP_CHECK(test, jstring(doc.root(), "id") == std::optional<std::string>{"t3"});
        MP_CHECK(test, jstring(doc.root(), "result") == std::optional<std::string>{"stale"});
    }
    {
        JsonDoc doc(read_line_required(client));
        MP_CHECK(test, jstring(doc.root(), "id") == std::optional<std::string>{"t4"});
        MP_CHECK(test, jerror_code(doc.root()) ==
                           std::optional<std::int64_t>{kLimited});
    }
    harness.stop();
    const auto metrics = harness.metrics();
    MP_EQ(test, metrics.verification_limited, 3u);
    MP_CHECK(test, metrics.verification_backpressured >= 1u);
    MP_CHECK(test, metrics.jobs_expired >= 1u);
    MP_EQ(test, metrics.stale_shares, 1u);
    MP_EQ(test, metrics.accepted_shares, 0u);
    MP_EQ(test, metrics.protocol_errors, 0u);
}

void test_backpressure_preserves_idle_deadline(mp_test::Runner& test,
                                               const FixtureData& fixture) {
    std::atomic<std::uint64_t> clock{1000000};
    HookGate gate;
    ServerTestHooks hooks;
    hooks.before_frame_dispatch = [&gate] { gate.hook(); };
    ServerConfig config = backpressure_config();
    config.idle_timeout_ms = 300;
    config.max_verifications_per_connection_per_window = 1;
    config.max_verifications_global_per_window = 4;
    config.max_limited_replies_per_connection_per_window = 1;
    ServerHarness harness(config, [&clock] { return clock.load(); }, hooks);
    harness.set_initial_publication(fixture_publication(fixture, "tpl-bp-idle"));
    harness.start();

    TcpClient client = harness.connect_client();
    const auto job_line = login_and_job(client, "idle.1", "i");
    const auto job_id = job_id_of(job_line);
    const auto height = height_of(job_line);
    queue_burst_while_owner_held(gate, client, job_request("trigger"), [&] {
        std::string burst;
        burst += invalid_submit("i0", height, job_id, 1);
        burst += invalid_submit("i1", height, job_id, 2);
        burst += invalid_submit("i2", height, job_id, 3);
        client.send_all(burst);
    });
    {
        JsonDoc doc(read_line_required(client));
        MP_CHECK(test, jstring(doc.root(), "id") == std::optional<std::string>{"trigger"});
    }
    for (std::size_t i = 0; i < 3; ++i) {
        JsonDoc doc(read_line_required(client));
        MP_CHECK(test, jstring(doc.root(), "id") ==
                           std::optional<std::string>{"i" + std::to_string(i)});
    }
    client.send_all(invalid_submit("i3", height, job_id, 4));
    clock.fetch_add(400); // idle deadline expires while reads are paused
    MP_CHECK(test, client.wait_eof(1500));
    harness.stop();
    const auto metrics = harness.metrics();
    MP_CHECK(test, metrics.verification_backpressured >= 1u);
    MP_CHECK(test, metrics.idle_timeouts >= 1u);
    MP_EQ(test, metrics.protocol_errors, 0u);
}

void test_backpressure_abrupt_disconnect_and_healthy(mp_test::Runner& test,
                                                      const FixtureData& fixture,
                                                      bool half_close_first = false) {
    std::atomic<std::uint64_t> clock{1000000};
    HookGate gate;
    ServerTestHooks hooks;
    hooks.before_frame_dispatch = [&gate] { gate.hook(); };
    ServerConfig config = backpressure_config();
    config.max_connections = 1;
    config.max_authenticated_sessions = 1;
    config.verification_window_ms = 60000;
    ServerHarness harness(config, [&clock] { return clock.load(); }, hooks);
    harness.set_initial_publication(fixture_publication(fixture, "tpl-bp-rst"));
    harness.start();

    TcpClient flood = harness.connect_client();
    const auto job_line = login_and_job(flood, "flood.1", "f");
    const auto job_id = job_id_of(job_line);
    const auto height = height_of(job_line);
    queue_burst_while_owner_held(gate, flood, job_request("trigger"), [&] {
        std::string burst;
        burst += invalid_submit("b0", height, job_id, 1);
        burst += invalid_submit("b1", height, job_id, 2);
        burst += invalid_submit("b2", height, job_id, 3);
        burst += invalid_submit("b3", height, job_id, 4);
        burst += invalid_submit("b4", height, job_id, 5);
        burst += invalid_submit("b5", height, job_id, 6);
        burst += invalid_submit("b6", height, job_id, 7);
        flood.send_all(burst);
    });
    {
        JsonDoc doc(read_line_required(flood));
        MP_CHECK(test, jstring(doc.root(), "id") == std::optional<std::string>{"trigger"});
    }
    for (const char* id : {"b0", "b1", "b2", "b3", "b4", "b5"}) {
        JsonDoc doc(read_line_required(flood));
        MP_CHECK(test, jstring(doc.root(), "id") == std::optional<std::string>{id});
    }

    if (half_close_first) {
        // A client can finish sending, then lose its connection before the
        // remaining queued response is ready. The slot must still be freed.
        flood.half_close_write();
        const auto held = flood.read_line(200);
        MP_CHECK(test, held.timeout && !held.got && !held.eof);
    }

    // Abrupt reset while the connection is read-backpressured must be closed
    // promptly without poll spinning, freeing the single connection slot.
    flood.reset_abruptly();
    std::this_thread::sleep_for(std::chrono::milliseconds(200));

    TcpClient healthy;
    bool healthy_ok = false;
    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::milliseconds(2000);
    while (std::chrono::steady_clock::now() < deadline) {
        if (healthy.connect(harness.port(), 200)) {
            healthy.send_all(login_request("hl", "healthy.1"));
            auto response = healthy.read_line(250);
            if (response.got) {
                JsonDoc doc(response.line);
                if (jstring(doc.root(), "result") == std::optional<std::string>{"ok"}) {
                    healthy_ok = true;
                    break;
                }
            }
        }
        healthy.close();
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    MP_CHECK(test, healthy_ok);
    if (healthy_ok) {
        healthy.send_all(job_request("hj"));
        const auto healthy_job = read_line_required(healthy);
        healthy.send_all(invalid_submit("h1", height_of(healthy_job),
                                        job_id_of(healthy_job), 999));
        JsonDoc doc(read_line_required(healthy));
        MP_CHECK(test, jstring(doc.root(), "id") == std::optional<std::string>{"h1"});
        MP_CHECK(test, jerror_code(doc.root()) ==
                           std::optional<std::int64_t>{kWrongHash});
    }
    healthy.close();
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    harness.stop();
    const auto metrics = harness.metrics();
    MP_CHECK(test, metrics.verification_backpressured >= 1u);
    MP_CHECK(test, metrics.transport_errors >= 1u);
    MP_EQ(test, metrics.protocol_errors, 0u);
    MP_EQ(test, metrics.connections_active, 0u);
    MP_EQ(test, metrics.connections_closed, metrics.connections_total);
    MP_CHECK(test, metrics.owner_poll_wakeups < 2000u);
}

void test_backpressure_half_close_preserves_queued_order(mp_test::Runner& test,
                                                         const FixtureData& fixture) {
    std::atomic<std::uint64_t> clock{1000000};
    HookGate gate;
    ServerTestHooks hooks;
    hooks.before_frame_dispatch = [&gate] { gate.hook(); };
    ServerConfig config = backpressure_config();
    config.max_connections = 2;
    config.max_authenticated_sessions = 2;
    ServerHarness harness(config, [&clock] { return clock.load(); }, hooks);
    harness.set_initial_publication(fixture_publication(fixture, "tpl-bp-half"));
    harness.start();

    TcpClient client = harness.connect_client();
    const auto job_line = login_and_job(client, "half.1", "h");
    const auto job_id = job_id_of(job_line);
    const auto height = height_of(job_line);
    queue_burst_while_owner_held(gate, client, job_request("trigger"), [&] {
        std::string burst;
        burst += invalid_submit("b0", height, job_id, 1);
        burst += invalid_submit("b1", height, job_id, 2);
        burst += invalid_submit("b2", height, job_id, 3);
        burst += job_request("g");
        burst += invalid_submit("b3", height, job_id, 4);
        burst += invalid_submit("b4", height, job_id, 5);
        burst += invalid_submit("b5", height, job_id, 6);
        burst += invalid_submit("b6", height, job_id, 7);
        client.send_all(burst);
    });
    {
        JsonDoc doc(read_line_required(client));
        MP_CHECK(test, jstring(doc.root(), "id") == std::optional<std::string>{"trigger"});
    }
    for (const char* id : {"b0", "b1", "b2", "g", "b3", "b4", "b5"}) {
        JsonDoc doc(read_line_required(client));
        MP_CHECK(test, jstring(doc.root(), "id") == std::optional<std::string>{id});
    }

    // Unread b7 precedes FIN. Half-close must not bypass backpressure, hard
    // close, or spin; b6 and b7 drain in request order after the window rolls.
    client.send_all(invalid_submit("b7", height, job_id, 8));
    client.half_close_write();
    {
        auto held = client.read_line(200);
        MP_CHECK(test, held.timeout && !held.got && !held.eof);
    }
    clock.fetch_add(1000);
    {
        JsonDoc doc(read_line_required(client));
        MP_CHECK(test, jstring(doc.root(), "id") == std::optional<std::string>{"b6"});
        MP_CHECK(test, jerror_code(doc.root()) ==
                           std::optional<std::int64_t>{kWrongHash});
    }
    {
        JsonDoc doc(read_line_required(client));
        MP_CHECK(test, jstring(doc.root(), "id") == std::optional<std::string>{"b7"});
        MP_CHECK(test, jerror_code(doc.root()) ==
                           std::optional<std::int64_t>{kWrongHash});
    }
    MP_CHECK(test, client.wait_eof(1500));

    // Subsequent healthy connection works after the half-closed peer drains.
    TcpClient healthy = harness.connect_client();
    const auto healthy_job = login_and_job(healthy, "healthy.2", "k");
    healthy.send_all(invalid_submit("h2", height_of(healthy_job),
                                    job_id_of(healthy_job), 1001));
    {
        JsonDoc doc(read_line_required(healthy));
        MP_CHECK(test, jstring(doc.root(), "id") == std::optional<std::string>{"h2"});
        MP_CHECK(test, jerror_code(doc.root()) ==
                           std::optional<std::int64_t>{kWrongHash});
    }
    healthy.close();
    harness.stop();
    const auto metrics = harness.metrics();
    MP_EQ(test, metrics.verification_limited, 4u);
    MP_EQ(test, metrics.verification_work, 5u);
    MP_CHECK(test, metrics.verification_backpressured >= 1u);
    MP_EQ(test, metrics.protocol_errors, 0u);
    MP_EQ(test, metrics.connections_active, 0u);
    MP_EQ(test, metrics.connections_closed, metrics.connections_total);
    MP_CHECK(test, metrics.owner_poll_wakeups < 2000u);
}

void test_backpressure_half_close_no_queued_closes_promptly(mp_test::Runner& test,
                                                            const FixtureData& fixture) {
    std::atomic<std::uint64_t> clock{1000000};
    HookGate gate;
    ServerTestHooks hooks;
    hooks.before_frame_dispatch = [&gate] { gate.hook(); };
    ServerConfig config = backpressure_config();
    config.max_connections = 1;
    config.max_authenticated_sessions = 1;
    config.verification_window_ms = 60000;
    ServerHarness harness(config, [&clock] { return clock.load(); }, hooks);
    harness.set_initial_publication(fixture_publication(fixture, "tpl-bp-half-empty"));
    harness.start();

    TcpClient client = harness.connect_client();
    const auto job_line = login_and_job(client, "halfempty.1", "e");
    const auto job_id = job_id_of(job_line);
    const auto height = height_of(job_line);
    queue_burst_while_owner_held(gate, client, job_request("trigger"), [&] {
        std::string burst;
        burst += invalid_submit("e0", height, job_id, 1);
        burst += invalid_submit("e1", height, job_id, 2);
        burst += invalid_submit("e2", height, job_id, 3);
        burst += invalid_submit("e3", height, job_id, 4);
        burst += invalid_submit("e4", height, job_id, 5);
        burst += invalid_submit("e5", height, job_id, 6);
        client.send_all(burst);
    });
    {
        JsonDoc doc(read_line_required(client));
        MP_CHECK(test, jstring(doc.root(), "id") == std::optional<std::string>{"trigger"});
    }
    for (const char* id : {"e0", "e1", "e2", "e3", "e4", "e5"}) {
        JsonDoc doc(read_line_required(client));
        MP_CHECK(test, jstring(doc.root(), "id") == std::optional<std::string>{id});
    }
    // All six responses are delivered (and the sixth limited reply triggers
    // backpressure); no queued frames or unread bytes remain before FIN.
    client.half_close_write();
    MP_CHECK(test, client.wait_eof(1000));
    harness.stop();
    const auto metrics = harness.metrics();
    MP_CHECK(test, metrics.verification_backpressured >= 1u);
    MP_EQ(test, metrics.protocol_errors, 0u);
    MP_EQ(test, metrics.connections_active, 0u);
    MP_EQ(test, metrics.connections_closed, metrics.connections_total);
    MP_CHECK(test, metrics.owner_poll_wakeups < 2000u);
}

} // namespace

int main(int argc, char** argv) {
    mp_test::Runner test("mp-server-backpressure-tests");
    try {
        if (argc < 3) throw std::invalid_argument("expected fixture txt and block");
        const auto fixture = load_fixture(argv[1], argv[2]);
        test_bounded_limited_burst_ordering_and_resume(test, fixture);
        test_backpressure_preserves_job_deadline(test, fixture);
        test_backpressure_preserves_idle_deadline(test, fixture);
        test_backpressure_abrupt_disconnect_and_healthy(test, fixture);
        test_backpressure_abrupt_disconnect_and_healthy(test, fixture, true);
        test_backpressure_half_close_preserves_queued_order(test, fixture);
        test_backpressure_half_close_no_queued_closes_promptly(test, fixture);
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << error.what() << '\n';
        return 1;
    }
    return test.finish();
}
