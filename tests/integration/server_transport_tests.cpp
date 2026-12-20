// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Swap MicroPool contributors
#include "server_test_support.hpp"
#include "tst/micropool/block_template.hpp"
#include "tst/micropool/protocol.hpp"
#include "tst/micropool/server.hpp"
#include "test_support.hpp"

#include <array>
#include <cstdint>
#include <functional>
#include <iostream>
#include <memory>
#include <limits>
#include <optional>
#include <string>
#include <thread>
#include <vector>

using namespace tst::micropool;
using namespace mp_server_test;

namespace {

ServerConfig base_config() {
    ServerConfig config;
    config.mock_mode = true;
    config.nonce_epoch = 0;
    config.nonce_first_sequence = 176515;
    config.auth_timeout_ms = 2000;
    config.idle_timeout_ms = 4000;
    config.job_ttl_ms = 0;
    config.log_level = LogLevel::off;
    return config;
}

std::string login_and_read(TcpClient& client, const std::string& login,
                           const std::string& id = "1") {
    client.send_all(login_request(id, login));
    return read_line_required(client);
}

std::string get_job_line(TcpClient& client, const std::string& login,
                         const std::string& request_id = "2") {
    const auto login_line = login_and_read(client, login, "login-" + request_id);
    JsonDoc login_doc(login_line);
    if (jstring(login_doc.root(), "result") != std::optional<std::string>{"ok"})
        throw std::runtime_error("login failed: " + login_line);
    client.send_all(job_request(request_id));
    return read_line_required(client);
}

std::string job_id_from_line(const std::string& line) {
    JsonDoc doc(line);
    auto* result = jfield(doc.root(), "result");
    auto* id = jfield(result, "job_id");
    if (!id) throw std::runtime_error("job_id missing");
    if (yyjson_is_str(id)) return std::string(yyjson_get_str(id), yyjson_get_len(id));
    if (yyjson_is_raw(id)) return std::string(yyjson_get_raw(id), yyjson_get_len(id));
    throw std::runtime_error("job_id wrong type");
}

std::uint64_t height_from_line(const std::string& line) {
    JsonDoc doc(line);
    const auto height = juint(jfield(doc.root(), "result"), "height");
    if (!height) throw std::runtime_error("height missing");
    return *height;
}

Bytes pre_pow_from_line(const std::string& line) {
    JsonDoc doc(line);
    const auto text = jstring(jfield(doc.root(), "result"), "pre_pow");
    if (!text) throw std::runtime_error("pre_pow missing");
    const auto decoded = decode_hex(*text, max_pre_pow_bytes);
    if (!decoded) throw std::runtime_error("pre_pow invalid");
    return *decoded;
}

std::string read_line_bytewise(mp_net::Socket fd, int timeout_ms) {
    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::milliseconds(timeout_ms);
    std::string line;
    while (true) {
        const auto now = std::chrono::steady_clock::now();
        if (now >= deadline) throw std::runtime_error("bytewise read timed out");
        const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(
            deadline - now).count();
        mp_net::PollFd entry{};
        entry.fd = fd;
        entry.events = mp_net::poll_read_event;
        const int ready = mp_net::poll_sockets(
            &entry, 1, static_cast<int>(remaining));
        if (ready <= 0 || !mp_net::poll_readable(entry))
            throw std::runtime_error("bytewise poll failed");
        char c = 0;
        const auto received = mp_net::recv_socket(fd, &c, 1);
        if (received <= 0) throw std::runtime_error("bytewise EOF");
        if (c == '\n') break;
        if (c == '\r') continue;
        line.push_back(c);
    }
    return line;
}

void test_transport_boundaries(mp_test::Runner& test, const FixtureData& fixture) {
    ServerConfig config = base_config();
    config.protocol_error_limit = 3;
    ServerHarness harness(config);
    harness.set_initial_publication(fixture_publication(fixture, "fixture-transport"));
    harness.start();

    // Coalesced requests in one TCP write and exact response ordering.
    {
        TcpClient client = harness.connect_client();
        const std::string combined = login_request("21", "coal.1") + job_request("22");
        client.send_all(combined);
        const auto first = read_line_required(client);
        const auto second = read_line_required(client);
        JsonDoc d1(first);
        JsonDoc d2(second);
        MP_CHECK(test, jstring(d1.root(), "id") == std::optional<std::string>{"21"});
        MP_CHECK(test, jstring(d1.root(), "result") == std::optional<std::string>{"ok"});
        MP_CHECK(test, jstring(d2.root(), "id") == std::optional<std::string>{"22"});
        MP_CHECK(test, jstring(d2.root(), "method") ==
                           std::optional<std::string>{"getjobtemplate"});
    }
    // CRLF framing accepted; bare CR inside payload safety not needed here.
    {
        TcpClient client = harness.connect_client();
        std::string req = login_request("23", "crlf.1");
        req.pop_back();
        req += "\r\n";
        client.send_all(req);
        const auto line = read_line_required(client);
        JsonDoc doc(line);
        MP_CHECK(test, jstring(doc.root(), "id") == std::optional<std::string>{"23"});
        MP_CHECK(test, jstring(doc.root(), "result") == std::optional<std::string>{"ok"});
    }
    // Exact 16384-byte payload accepted.
    {
        TcpClient client = harness.connect_client();
        const std::string prefix =
            "{\"jsonrpc\":\"2.0\",\"id\":\"big\",\"method\":\"login\",\"params\":{\"login\":\"big.1\",\"pass\":\"x\",\"pad\":\"";
        const std::string suffix = "\"}}";
        if (prefix.size() + suffix.size() >= 16384) throw std::runtime_error("bad big frame");
        const std::string payload = prefix + std::string(16384 - prefix.size() - suffix.size(), 'a') +
                                    suffix;
        MP_EQ(test, payload.size(), 16384u);
        client.send_all(payload + "\n");
        const auto line = read_line_required(client);
        JsonDoc doc(line);
        MP_CHECK(test, jstring(doc.root(), "id") == std::optional<std::string>{"big"});
        MP_CHECK(test, jstring(doc.root(), "result") == std::optional<std::string>{"ok"});
    }
    // Oversized frame 16385 bytes is terminal and closes the connection.
    {
        TcpClient client = harness.connect_client();
        client.send_all(std::string(16385, 'a') + "\n");
        MP_CHECK(test, client.wait_eof(1500));
    }
    // Empty frame is terminal and closes the connection.
    {
        TcpClient client = harness.connect_client();
        client.send_all("\n");
        MP_CHECK(test, client.wait_eof(1500));
    }
    // Malformed JSON receives bounded correlated parse error, connection remains
    // usable until protocol_error_limit is exceeded.
    {
        TcpClient client = harness.connect_client();
        for (int i = 0; i < 3; ++i) {
            client.send_all("{broken}\n");
            const auto line = read_line_required(client);
            JsonDoc doc(line);
            MP_CHECK(test, jnull(doc.root(), "id"));
            MP_CHECK(test, jerror_code(doc.root()) == std::optional<std::int64_t>{-32700});
        }
        client.send_all(login_request("24", "after-malformed.1"));
        const auto ok_line = read_line_required(client);
        JsonDoc ok_doc(ok_line);
        MP_CHECK(test, jstring(ok_doc.root(), "result") == std::optional<std::string>{"ok"});

        client.send_all("{broken}\n");
        const auto fourth = client.read_line(400);
        if (fourth.got) {
            JsonDoc doc(fourth.line);
            MP_CHECK(test, jerror_code(doc.root()) == std::optional<std::int64_t>{-32700});
        }
        MP_CHECK(test, client.wait_eof(1500));
    }
    // Client reads a response one byte at a time (partial progress handling).
    {
        TcpClient client = harness.connect_client();
        client.send_all(login_request("25", "bytewise.1"));
        const auto line = read_line_bytewise(client.fd(), 1500);
        JsonDoc doc(line);
        MP_CHECK(test, jstring(doc.root(), "id") == std::optional<std::string>{"25"});
        MP_CHECK(test, jstring(doc.root(), "result") == std::optional<std::string>{"ok"});
    }
    // Half-close after a complete request still receives response then EOF;
    // incomplete frame at EOF is never dispatched.
    {
        TcpClient client = harness.connect_client();
        client.send_all(login_request("26", "half.1"));
        client.half_close_write();
        const auto line = read_line_required(client);
        JsonDoc doc(line);
        MP_CHECK(test, jstring(doc.root(), "id") == std::optional<std::string>{"26"});
        MP_CHECK(test, client.wait_eof(1500));
    }
    {
        TcpClient client = harness.connect_client();
        auto partial = login_request("27", "incomplete.1");
        partial.pop_back();
        client.send_all(partial);
        client.half_close_write();
        MP_CHECK(test, client.wait_eof(1500));
    }
    // Abrupt reset before login and during partial frame does not disturb server.
    {
        TcpClient client = harness.connect_client();
        client.send_all("{\"jsonrpc\":");
        client.reset_abruptly();
    }
    {
        TcpClient client = harness.connect_client();
        client.reset_abruptly();
    }
    {
        TcpClient client = harness.connect_client();
        const auto job_line = get_job_line(client, "alive.1");
        JsonDoc doc(job_line);
        MP_CHECK(test, jstring(doc.root(), "method") ==
                           std::optional<std::string>{"getjobtemplate"});
    }

    harness.stop();
    const auto metrics = harness.metrics();
    MP_CHECK(test, metrics.protocol_errors >= 6u);
        MP_CHECK(test, metrics.connections_total >= 10u);
    MP_CHECK(test, metrics.connections_active == 0u);
    MP_CHECK(test, metrics.authenticated_sessions == 0u);
    MP_CHECK(test, metrics.connections_closed == metrics.connections_total);
}

void test_timeouts_and_expiry(mp_test::Runner& test, const FixtureData& fixture) {
    {
        ServerConfig config = base_config();
        config.auth_timeout_ms = 80;
        config.idle_timeout_ms = 120;
        ServerHarness harness(config);
        harness.set_initial_publication(fixture_publication(fixture, "fixture-timeouts"));
        harness.start();
        // Authentication timeout on idle connected socket.
        TcpClient unauth = harness.connect_client();
        MP_CHECK(test, unauth.wait_eof(1500));
        // Slowloris incomplete login times out without response dispatch.
        TcpClient slowloris = harness.connect_client();
        slowloris.send_all("{\"jsonrpc\":\"2.0\",\"id\":\"99\",");
        std::this_thread::sleep_for(std::chrono::milliseconds(60));
        MP_CHECK(test, slowloris.wait_eof(1500));
        // Idle timeout after authentication.
        TcpClient idle = harness.connect_client();
        (void)login_and_read(idle, "idle.1");
        const auto idle_timeout = std::chrono::steady_clock::now() +
                                  std::chrono::milliseconds(300);
        while (std::chrono::steady_clock::now() < idle_timeout) {
            if (idle.wait_eof(50)) break;
        }
        MP_CHECK(test, idle.eof_seen());
        // Disconnect during a partial frame after authentication.
        TcpClient partial = harness.connect_client();
        (void)login_and_read(partial, "partial.1");
        partial.send_all("{\"jsonrpc\":\"2.0\",\"id\":\"bad\"");
        std::this_thread::sleep_for(std::chrono::milliseconds(60));
        MP_CHECK(test, partial.wait_eof(1500));
        harness.stop();
        const auto metrics = harness.metrics();
        MP_CHECK(test, metrics.auth_timeouts >= 2u);
        MP_CHECK(test, metrics.idle_timeouts >= 2u);
        MP_CHECK(test, metrics.accepted_shares == 0u);
    }
    {
        ServerConfig config = base_config();
        config.auth_timeout_ms = 5000;
        config.idle_timeout_ms = 5000;
        config.job_ttl_ms = 80;
        ServerHarness harness(config);
        harness.set_initial_publication(fixture_publication(fixture, "fixture-jobttl"));
        harness.start();
        TcpClient client = harness.connect_client();
        const auto first_job_line = get_job_line(client, "ttl.1");
        const auto first_job_id = job_id_from_line(first_job_line);
        const auto first_pre_pow = pre_pow_from_line(first_job_line);
        std::this_thread::sleep_for(std::chrono::milliseconds(150));
        client.send_all(submit_request("30", 16276122, "\"" + first_job_id + "\"",
                                       1, ProofEdges{}));
        const auto stale_line = read_line_required(client);
        {
            JsonDoc doc(stale_line);
            MP_CHECK(test, jstring(doc.root(), "result") ==
                               std::optional<std::string>{"stale"});
        }
        client.send_all(job_request("31"));
        const auto second_job_line = read_line_required(client);
        const auto second_job_id = job_id_from_line(second_job_line);
        const auto second_pre_pow = pre_pow_from_line(second_job_line);
        MP_CHECK(test, second_job_id != first_job_id);
        MP_CHECK(test, second_pre_pow != first_pre_pow);
        harness.stop();
        const auto metrics = harness.metrics();
        MP_CHECK(test, metrics.jobs_expired >= 1u);
        MP_CHECK(test, metrics.stale_shares >= 1u);
        MP_CHECK(test, metrics.accepted_shares == 0u);
    }
}

void test_sessions_reconnect_and_limits(mp_test::Runner& test, const FixtureData& fixture) {
    {
        ServerConfig config = base_config();
        config.max_connections = 8;
        config.max_authenticated_sessions = 2;
        config.idle_timeout_ms = 5000;
        ServerHarness harness(config);
        harness.set_initial_publication(fixture_publication(fixture, "fixture-sessions"));
        harness.start();

        // Disconnect before login frees the connection slot.
        {
            TcpClient transient = harness.connect_client();
            transient.reset_abruptly();
        }
        TcpClient a = harness.connect_client();
        const auto a_job_line = get_job_line(a, "worker.1", "a");
        const auto a_job_id = job_id_from_line(a_job_line);
        const auto a_pre_pow = pre_pow_from_line(a_job_line);
        MP_CHECK(test, a_pre_pow == fixture.hashing_blob);
        TcpClient b = harness.connect_client();
        const auto b_job_line = get_job_line(b, "worker.2", "b");
        MP_CHECK(test, pre_pow_from_line(b_job_line) != a_pre_pow);
        MP_CHECK(test, job_id_from_line(b_job_line) != a_job_id);

        TcpClient c = harness.connect_client();
        c.send_all(login_request("c1", "worker.3"));
        const auto c_rejected = read_line_required(c);
        {
            JsonDoc doc(c_rejected);
            MP_CHECK(test, jerror_code(doc.root()) ==
                               std::optional<std::int64_t>{-32508});
        }
        // Closing a session allows a later login with new monotonic identity.
        a.close();
        std::this_thread::sleep_for(std::chrono::milliseconds(80));
        c.send_all(login_request("c2", "worker.3"));
        const auto c_ok = read_line_required(c);
        {
            JsonDoc doc(c_ok);
            MP_CHECK(test, jstring(doc.root(), "result") ==
                               std::optional<std::string>{"ok"});
        }
        c.send_all(job_request("c3"));
        const auto c_job_line = read_line_required(c);
        const auto c_job_id = job_id_from_line(c_job_line);
        const auto c_pre_pow = pre_pow_from_line(c_job_line);
        MP_CHECK(test, c_job_id != a_job_id && c_job_id != job_id_from_line(b_job_line));
        MP_CHECK(test, c_pre_pow != a_pre_pow && c_pre_pow != pre_pow_from_line(b_job_line));

        // Reconnect with same worker name gets fresh session/job identity and
        // cannot resolve the previous session's job.
        b.close();
        std::this_thread::sleep_for(std::chrono::milliseconds(80));
        TcpClient b2 = harness.connect_client();
        const auto b2_job_line = get_job_line(b2, "worker.2", "b2");
        const auto b2_job_id = job_id_from_line(b2_job_line);
        MP_CHECK(test, b2_job_id != job_id_from_line(b_job_line));
        b2.send_all(submit_request("s-old", 16276122, "\"" + job_id_from_line(b_job_line) + "\"",
                                   fixture.nonce, fixture.proof));
        const auto old_on_new = read_line_required(b2);
        {
            JsonDoc doc(old_on_new);
            MP_CHECK(test, jstring(doc.root(), "result") ==
                               std::optional<std::string>{"stale"});
        }
        harness.stop();
        const auto metrics = harness.metrics();
        MP_CHECK(test, metrics.accepted_shares == 0u);
        MP_CHECK(test, metrics.stale_shares + metrics.mismatched_submissions >= 1u);
    }
    {
        // Cross-session replay and numeric/string job_id mismatch.
        ServerConfig config = base_config();
        config.max_authenticated_sessions = 4;
        ServerHarness harness(config);
        harness.set_initial_publication(fixture_publication(fixture, "fixture-cross"));
        harness.start();
        TcpClient a = harness.connect_client();
        const auto a_job_line = get_job_line(a, "cross.1", "a");
        const auto a_job_id = job_id_from_line(a_job_line);
        TcpClient b = harness.connect_client();
        const auto b_job_line = get_job_line(b, "cross.2", "b");
        MP_CHECK(test, job_id_from_line(b_job_line) != a_job_id);
        // Session B submits session A's job id and historical proof.
        b.send_all(submit_request("x1", 16276122, "\"" + a_job_id + "\"",
                                  fixture.nonce, fixture.proof));
        {
            JsonDoc doc(read_line_required(b));
            MP_CHECK(test, jstring(doc.root(), "result") ==
                               std::optional<std::string>{"stale"});
        }
        // Numeric job id text matches but type differs -> mismatch/stale.
        a.send_all(submit_request("x2", 16276122, a_job_id,
                                  fixture.nonce, fixture.proof));
        {
            JsonDoc doc(read_line_required(a));
            MP_CHECK(test, jstring(doc.root(), "result") ==
                               std::optional<std::string>{"stale"});
        }
        harness.stop();
        const auto metrics = harness.metrics();
        MP_CHECK(test, metrics.accepted_shares == 0u);
        MP_CHECK(test, metrics.mismatched_submissions >= 2u);
        MP_CHECK(test, metrics.mock_sink_admissions == 0u);
    }
}

void test_identity_exhaustion(mp_test::Runner& test, const FixtureData& fixture) {
    auto run_exhausted = [&](std::function<void(ServerConfig&)> mutate,
                             const char* kind) {
        ServerConfig config = base_config();
        mutate(config);
        ServerHarness harness(config);
        harness.set_initial_publication(fixture_publication(fixture, "fixture-exhaust"));
        harness.start();
        TcpClient client = harness.connect_client();
        client.send_all(login_request("e1", "exhaust.1"));
        const auto login_line = read_line_required(client);
        JsonDoc login_doc(login_line);
        const bool login_ok =
            jstring(login_doc.root(), "result") == std::optional<std::string>{"ok"};
        if (!login_ok) {
            MP_CHECK(test, jerror_code(login_doc.root()) ==
                               std::optional<std::int64_t>{-32508});
            harness.stop();
            return;
        }
        client.send_all(job_request("e2"));
        const auto job_line = read_line_required(client);
        JsonDoc job_doc(job_line);
        if (job_doc.root() != nullptr && jfield(job_doc.root(), "result") != nullptr &&
            yyjson_is_obj(jfield(job_doc.root(), "result"))) {
            // First nonce allocation succeeded at UINT32_MAX; force issuance of
            // a new job by publishing a same-height replacement template.
            const auto first = jstring(jfield(job_doc.root(), "result"), "job_id");
            if (!first) throw std::runtime_error("missing job id");
            harness.source().publish(
                fixture_publication(fixture, "fixture-exhaust-replace"));
            std::this_thread::sleep_for(std::chrono::milliseconds(80));
            client.send_all(job_request("e3"));
            const auto second = read_line_required(client);
            JsonDoc second_doc(second);
            MP_CHECK(test, jerror_code(second_doc.root()) ==
                               std::optional<std::int64_t>{-32508});
        } else {
            MP_CHECK(test, jerror_code(job_doc.root()) ==
                               std::optional<std::int64_t>{-32508});
        }
        harness.stop();
        (void)kind;
    };
    run_exhausted([](ServerConfig& c) {
        c.nonce_first_sequence = 0xffffffffu;
        c.nonce_epoch = 7;
    }, "nonce");
    run_exhausted([](ServerConfig& c) { c.initial_wire_counter = std::numeric_limits<std::uint64_t>::max(); }, "wire");
    run_exhausted([](ServerConfig& c) { c.initial_generation_counter = std::numeric_limits<std::uint64_t>::max(); }, "gen");
    run_exhausted([](ServerConfig& c) { c.initial_session_counter = std::numeric_limits<std::uint64_t>::max(); }, "session");
}

void test_template_events_and_invalidation(mp_test::Runner& test,
                                           const FixtureData& fixture,
                                           const FixtureData& fixture_next) {
    // Same-height replacement, global invalidation, height advancement, invalid
    // template rejection, stale candidate preservation.
    {
        ServerConfig config = base_config();
        ServerHarness harness(config);
        harness.set_initial_publication(fixture_publication(fixture, "tpl-122"));
        harness.start();
        TcpClient a = harness.connect_client();
        const auto a_job = get_job_line(a, "tpl.1", "a");
        const auto a_id = job_id_from_line(a_job);
        TcpClient b = harness.connect_client();
        const auto b_job = get_job_line(b, "tpl.2", "b");
        const auto b_id = job_id_from_line(b_job);
        MP_CHECK(test, a_id != b_id);

        // Same-height replacement broadcasts new jobs to all active sessions.
        harness.source().publish(fixture_publication(fixture, "tpl-122-same-height"));
        const auto push_a = read_line_required(a);
        const auto push_b = read_line_required(b);
        {
            JsonDoc da(push_a);
            JsonDoc db(push_b);
            MP_CHECK(test, jstring(da.root(), "id") ==
                               std::optional<std::string>{"Stratum"});
            MP_CHECK(test, jstring(da.root(), "method") ==
                               std::optional<std::string>{"getjobtemplate"});
            MP_CHECK(test, jstring(db.root(), "id") ==
                               std::optional<std::string>{"Stratum"});
            MP_CHECK(test, height_from_line(push_a) == 16276122u);
            MP_CHECK(test, height_from_line(push_b) == 16276122u);
            MP_CHECK(test, job_id_from_line(push_a) != a_id);
            MP_CHECK(test, job_id_from_line(push_b) != b_id);
        }
        // Old session A job had the exact historical proof. After replacement it
        // is stale and receives no ordinary share credit; its network candidate
        // may still be constructed/admitted to the mock sink with a canonical
        // chain check requirement.
        a.send_all(submit_request("old-a", 16276122, "\"" + a_id + "\"",
                                  fixture.nonce, fixture.proof));
        {
            JsonDoc doc(read_line_required(a));
            MP_CHECK(test, jstring(doc.root(), "result") ==
                               std::optional<std::string>{"stale"});
        }
        MP_EQ(test, harness.sink().admitted_count(), 1u);
        if (harness.sink().admitted_count() == 1u) {
            const auto records = harness.sink().records();
            MP_CHECK(test, records[0].requires_canonical_chain_check);
            MP_CHECK(test, !records[0].source_job_active);
            MP_CHECK(test, records[0].serialized_block == fixture.block);
        }

        // Height advancement pushes new jobs to both sessions.
        harness.source().publish(fixture_publication(fixture_next, "tpl-123"));
        const auto advance_a = read_line_required(a);
        const auto advance_b = read_line_required(b);
        MP_CHECK(test, height_from_line(advance_a) == 16276123u);
        MP_CHECK(test, height_from_line(advance_b) == 16276123u);
        MP_CHECK(test, jstring(JsonDoc(advance_a).root(), "id") ==
                           std::optional<std::string>{"Stratum"});
        const auto old_advance_id = job_id_from_line(advance_a);

        // Invalid template admission is rejected; current template/jobs remain.
        auto invalid = fixture_publication(fixture_next, "tpl-invalid");
        invalid.block_hashing_blob[0] ^= 0x55;
        harness.source().publish(std::move(invalid));
        std::this_thread::sleep_for(std::chrono::milliseconds(80));
        // No push expected; submit invalid all-zero proof on current job to
        // confirm it is still active (rejected wrong hash, not stale).
        a.send_all(submit_request("still-active", 16276123,
                                  "\"" + job_id_from_line(advance_a) + "\"",
                                  4294967295u, ProofEdges{}));
        {
            JsonDoc doc(read_line_required(a));
            MP_CHECK(test, jerror_code(doc.root()) ==
                               std::optional<std::int64_t>{-32502});
        }
        (void)old_advance_id;
        harness.stop();
        const auto metrics = harness.metrics();
        MP_EQ(test, metrics.template_rejections, 1u);
        MP_CHECK(test, metrics.template_publications >= 2u);
        MP_CHECK(test, metrics.job_broadcasts >= 4u);
        MP_CHECK(test, metrics.jobs_invalidated >= 4u);
    }
    // Reorg with changed previous hash invalidates jobs across sessions before
    // old historical work can receive ordinary credit.
    {
        ServerConfig config = base_config();
        ServerHarness harness(config);
        harness.set_initial_publication(fixture_publication(fixture, "tpl-reorg-base"));
        harness.start();
        TcpClient a = harness.connect_client();
        const auto a_job = get_job_line(a, "reorg.1", "a");
        const auto a_id = job_id_from_line(a_job);
        const auto a_pre = pre_pow_from_line(a_job);
        MP_CHECK(test, a_pre == fixture.hashing_blob);
        TcpClient b = harness.connect_client();
        const auto b_job = get_job_line(b, "reorg.2", "b");
        const auto b_id = job_id_from_line(b_job);
        harness.source().reorg(variant_publication(fixture, "tpl-reorg", 0x42));
        const auto a_push = read_line_required(a);
        const auto b_push = read_line_required(b);
        MP_CHECK(test, jstring(JsonDoc(a_push).root(), "id") ==
                           std::optional<std::string>{"Stratum"});
        MP_CHECK(test, job_id_from_line(a_push) != a_id);
        MP_CHECK(test, job_id_from_line(b_push) != b_id);
        MP_CHECK(test, pre_pow_from_line(a_push) != a_pre);
        a.send_all(submit_request("old-reorg", 16276122, "\"" + a_id + "\"",
                                  fixture.nonce, fixture.proof));
        {
            JsonDoc doc(read_line_required(a));
            MP_CHECK(test, jstring(doc.root(), "result") ==
                               std::optional<std::string>{"stale"});
        }
        harness.stop();
        const auto metrics = harness.metrics();
        MP_EQ(test, metrics.accepted_shares, 0u);
        MP_CHECK(test, metrics.stale_shares >= 1u);
        MP_CHECK(test, metrics.jobs_invalidated >= 2u);
    }
    // Unavailable and expired template states retire jobs; no-job response.
    {
        ServerConfig config = base_config();
        config.job_ttl_ms = 0;
        ServerHarness harness(config);
        harness.set_initial_publication(fixture_publication(fixture, "tpl-unavail"));
        harness.start();
        TcpClient client = harness.connect_client();
        const auto job_line = get_job_line(client, "unavail.1");
        const auto job_id = job_id_from_line(job_line);
        harness.source().unavailable();
        std::this_thread::sleep_for(std::chrono::milliseconds(80));
        client.send_all(submit_request("u1", 16276122, "\"" + job_id + "\"",
                                       1, ProofEdges{}));
        {
            JsonDoc doc(read_line_required(client));
            MP_CHECK(test, jstring(doc.root(), "result") ==
                               std::optional<std::string>{"stale"});
        }
        client.send_all(job_request("u2"));
        {
            JsonDoc doc(read_line_required(client));
            MP_CHECK(test, jerror_code(doc.root()) ==
                               std::optional<std::int64_t>{-32506});
        }
        // Republish allows the still-subscribed session to receive fresh work
        // automatically without issuing getjobtemplate.
        harness.source().publish(fixture_publication(fixture, "tpl-unavail-again"));
        const auto again = read_line_required(client);
        {
            JsonDoc doc(again);
            MP_CHECK(test, jstring(doc.root(), "id") ==
                               std::optional<std::string>{"Stratum"});
        }
        MP_CHECK(test, height_from_line(again) == 16276122u);
        const auto again_id = job_id_from_line(again);
        harness.source().expire();
        std::this_thread::sleep_for(std::chrono::milliseconds(80));
        client.send_all(submit_request("u4", 16276122, "\"" + again_id + "\"",
                                       1, ProofEdges{}));
        {
            JsonDoc doc(read_line_required(client));
            MP_CHECK(test, jstring(doc.root(), "result") ==
                               std::optional<std::string>{"stale"});
        }
        client.send_all(job_request("u5"));
        {
            JsonDoc doc(read_line_required(client));
            MP_CHECK(test, jerror_code(doc.root()) ==
                               std::optional<std::int64_t>{-32506});
        }
        harness.stop();
        const auto metrics = harness.metrics();
        MP_EQ(test, metrics.template_unavailable, 1u);
        MP_EQ(test, metrics.template_expired, 1u);
    }
    // Batch publication in one owner loop iteration drops stale queued push.
    {
        ServerConfig config = base_config();
        ServerHarness harness(config);
        harness.set_initial_publication(fixture_publication(fixture, "tpl-batch-0"));
        harness.start();
        TcpClient client = harness.connect_client();
        const auto initial_job = get_job_line(client, "batch.1");
        const auto initial_id = job_id_from_line(initial_job);
        std::vector<TemplatePublication> batch;
        batch.push_back(fixture_publication(fixture, "tpl-batch-1"));
        batch.push_back(fixture_publication(fixture, "tpl-batch-2"));
        MP_CHECK(test, harness.source().publish_batch(batch));
        const auto push = read_line_required(client);
        const auto pushed_id = job_id_from_line(push);
        MP_CHECK(test, pushed_id != initial_id);
        const auto extra = client.read_line(150);
        MP_CHECK(test, !extra.got);
        harness.stop();
        const auto metrics = harness.metrics();
        MP_CHECK(test, metrics.job_broadcasts == 2u);
        MP_CHECK(test, metrics.stale_job_pushes_dropped == 1u);
        MP_CHECK(test, metrics.mock_template_latency_samples == 2u);
        MP_CHECK(test, metrics.mock_template_latency_last_ns <=
                           metrics.mock_template_latency_total_ns);
        MP_CHECK(test, metrics.mock_template_latency_max_ns <=
                           metrics.mock_template_latency_total_ns);
        std::cerr << "OBSERVATION mock_template_publish_to_queue_latency_ns samples="
                  << metrics.mock_template_latency_samples
                  << " max=" << metrics.mock_template_latency_max_ns
                  << " last=" << metrics.mock_template_latency_last_ns
                  << " total=" << metrics.mock_template_latency_total_ns << '\n';
    }
}

} // namespace

int main(int argc, char** argv) {
    mp_test::Runner test("mp-server-transport-tests");
    try {
        if (argc < 5) throw std::invalid_argument("expected two fixtures txt/block");
        const auto fixture = load_fixture(argv[1], argv[2]);
        const auto fixture_next = load_fixture(argv[3], argv[4]);
        test_transport_boundaries(test, fixture);
        test_timeouts_and_expiry(test, fixture);
        test_sessions_reconnect_and_limits(test, fixture);
        test_identity_exhaustion(test, fixture);
        test_template_events_and_invalidation(test, fixture, fixture_next);
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << error.what() << '\n';
        return 1;
    }
    return test.finish();
}
