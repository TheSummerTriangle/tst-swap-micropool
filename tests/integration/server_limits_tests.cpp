// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Swap MicroPool contributors
#include "server_test_support.hpp"
#include "tst/micropool/block_template.hpp"
#include "tst/micropool/protocol.hpp"
#include "tst/micropool/server.hpp"
#include "test_support.hpp"

#include <chrono>
#include <cstdint>
#include <iostream>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <vector>

using namespace tst::micropool;
using namespace mp_server_test;

namespace {

ServerConfig limits_config() {
    ServerConfig config;
    config.mock_mode = true;
    config.nonce_epoch = 0;
    config.nonce_first_sequence = 176515;
    config.auth_timeout_ms = 5000;
    config.idle_timeout_ms = 10000;
    config.job_ttl_ms = 0;
    config.log_level = LogLevel::off;
    config.max_connections = 8;
    config.max_authenticated_sessions = 8;
    config.max_replay_entries_per_job = 8;
    config.max_history = 64;
    config.max_requests_per_iteration = 16;
    config.max_requests_per_connection_per_iteration = 8;
    config.max_pending_frames_per_connection = 512;
    config.max_pending_output_bytes = 4096;
    config.max_global_output_bytes = 16384;
    config.verification_window_ms = 10000;
    config.max_verifications_per_connection_per_window = 8;
    config.max_verifications_global_per_window = 32;
    config.max_verifications_per_iteration = 8;
    config.protocol_error_limit = 32;
    return config;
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

std::string job_id_of(const std::string& line) {
    JsonDoc doc(line);
    auto* id = jfield(jfield(doc.root(), "result"), "job_id");
    if (!id) throw std::runtime_error("missing job id");
    if (yyjson_is_str(id)) return std::string(yyjson_get_str(id), yyjson_get_len(id));
    return std::string(yyjson_get_raw(id), yyjson_get_len(id));
}

Bytes pre_pow_of(const std::string& line) {
    JsonDoc doc(line);
    const auto text = jstring(jfield(doc.root(), "result"), "pre_pow");
    if (!text) throw std::runtime_error("missing pre_pow");
    const auto decoded = decode_hex(*text, max_pre_pow_bytes);
    if (!decoded) throw std::runtime_error("bad pre_pow");
    return *decoded;
}

std::uint64_t height_of(const std::string& line) {
    JsonDoc doc(line);
    const auto height = juint(jfield(doc.root(), "result"), "height");
    if (!height) throw std::runtime_error("missing height");
    return *height;
}

void test_per_connection_flood_isolation(mp_test::Runner& test,
                                         const FixtureData& fixture) {
    ServerConfig config = limits_config();
    config.max_verifications_per_connection_per_window = 2;
    config.max_verifications_global_per_window = 12;
    ServerHarness harness(config);
    harness.set_initial_publication(fixture_publication(fixture, "tpl-flood"));
    harness.start();

    // Responsive client first receives the historical nonce8 so its known
    // proof remains valid after the other client floods invalid submissions.
    TcpClient good = harness.connect_client();
    const auto good_job_line = login_and_job(good, "good.1", "g");
    const auto good_job_id = job_id_of(good_job_line);
    MP_CHECK(test, pre_pow_of(good_job_line) == fixture.hashing_blob);

    TcpClient flood = harness.connect_client();
    const auto flood_job_line = login_and_job(flood, "flood.1", "f");
    const auto flood_job_id = job_id_of(flood_job_line);
    const auto flood_height = height_of(flood_job_line);
    MP_CHECK(test, flood_job_id != good_job_id);

    std::string burst;
    for (std::uint32_t nonce = 1; nonce <= 6; ++nonce) {
        burst += submit_request("fl" + std::to_string(nonce), flood_height,
                                "\"" + flood_job_id + "\"", nonce, ProofEdges{});
    }
    flood.send_all(burst);
    // Submit known valid proof from the healthy client while invalid flood is
    // queued/processed; must still be accepted promptly.
    good.send_all(submit_request("good-submit", height_of(good_job_line),
                                 "\"" + good_job_id + "\"", fixture.nonce,
                                 fixture.proof));
    int wrong_hash = 0;
    int limited = 0;
    for (int i = 1; i <= 6; ++i) {
        JsonDoc doc(read_line_required(flood));
        MP_CHECK(test, jstring(doc.root(), "id") ==
                           std::optional<std::string>{"fl" + std::to_string(i)});
        if (jerror_code(doc.root()) == std::optional<std::int64_t>{-32502})
            ++wrong_hash;
        else if (jerror_code(doc.root()) == std::optional<std::int64_t>{-32507})
            ++limited;
    }
    MP_EQ(test, wrong_hash, 2);
    MP_EQ(test, limited, 4);
    {
        JsonDoc doc(read_line_required(good));
        MP_CHECK(test, jstring(doc.root(), "result") ==
                           std::optional<std::string>{"ok"});
    }
    // Duplicate protection for the healthy client remains intact after flood.
    good.send_all(submit_request("good-dup", height_of(good_job_line),
                                 "\"" + good_job_id + "\"", fixture.nonce,
                                 fixture.proof));
    {
        JsonDoc doc(read_line_required(good));
        MP_CHECK(test, jerror_code(doc.root()) == std::optional<std::int64_t>{-32503});
    }
    harness.stop();
    const auto metrics = harness.metrics();
    MP_EQ(test, metrics.accepted_shares, 1u);
    MP_EQ(test, metrics.rejected_shares, 2u);
    MP_EQ(test, metrics.duplicate_submissions, 1u);
    MP_EQ(test, metrics.verification_limited, 4u);
    MP_EQ(test, metrics.mock_sink_capacity_rejections, 0u);
    MP_EQ(test, metrics.mock_sink_admissions, 1u);
    MP_CHECK(test, metrics.verification_work >= 4u);
    MP_CHECK(test, metrics.verification_work <= 5u);
}

void test_iteration_deferral_backpressure(mp_test::Runner& test,
                                          const FixtureData& fixture) {
    ServerConfig config = limits_config();
    config.max_verifications_per_iteration = 1;
    config.max_verifications_per_connection_per_window = 8;
    config.max_verifications_global_per_window = 8;
    config.max_requests_per_connection_per_iteration = 8;
    ServerHarness harness(config);
    harness.set_initial_publication(fixture_publication(fixture, "tpl-defer"));
    harness.start();
    TcpClient client = harness.connect_client();
    const auto job_line = login_and_job(client, "defer.1", "d");
    const auto job_id = job_id_of(job_line);
    const auto height = height_of(job_line);
    std::string burst;
    burst += submit_request("d1", height, "\"" + job_id + "\"", 1, ProofEdges{});
    burst += submit_request("d2", height, "\"" + job_id + "\"", 2, ProofEdges{});
    client.send_all(burst);
    for (int i = 1; i <= 2; ++i) {
        JsonDoc doc(read_line_required(client));
        MP_CHECK(test, jstring(doc.root(), "id") ==
                           std::optional<std::string>{"d" + std::to_string(i)});
        MP_CHECK(test, jerror_code(doc.root()) ==
                           std::optional<std::int64_t>{-32502});
    }
    harness.stop();
    const auto metrics = harness.metrics();
    MP_EQ(test, metrics.rejected_shares, 2u);
    MP_EQ(test, metrics.verification_limited, 0u);
    MP_CHECK(test, metrics.verification_deferred >= 1u);
    MP_EQ(test, metrics.accepted_shares, 0u);
}

void test_global_verification_limit_recovery(mp_test::Runner& test,
                                             const FixtureData& fixture) {
    ServerConfig config = limits_config();
    config.verification_window_ms = 80;
    config.max_verifications_per_connection_per_window = 5;
    config.max_verifications_global_per_window = 2;
    ServerHarness harness(config);
    harness.set_initial_publication(fixture_publication(fixture, "tpl-global-limit"));
    harness.start();
    TcpClient good = harness.connect_client();
    const auto good_job_line = login_and_job(good, "globalgood.1", "g");
    const auto good_job_id = job_id_of(good_job_line);
    TcpClient a = harness.connect_client();
    const auto a_job_line = login_and_job(a, "globalflood.1", "a");
    const auto a_job_id = job_id_of(a_job_line);
    const auto a_height = height_of(a_job_line);

    a.send_all(submit_request("a1", a_height, "\"" + a_job_id + "\"", 1, ProofEdges{}));
    {
        JsonDoc doc(read_line_required(a));
        MP_CHECK(test, jerror_code(doc.root()) == std::optional<std::int64_t>{-32502});
    }
    a.send_all(submit_request("a2", a_height, "\"" + a_job_id + "\"", 2, ProofEdges{}));
    {
        JsonDoc doc(read_line_required(a));
        MP_CHECK(test, jerror_code(doc.root()) == std::optional<std::int64_t>{-32502});
    }
    // Global window saturated: valid proof is explicitly rejected and NOT
    // reserved, then succeeds after the monotonic window recovers.
    good.send_all(submit_request("g1", height_of(good_job_line),
                                 "\"" + good_job_id + "\"", fixture.nonce,
                                 fixture.proof));
    {
        JsonDoc doc(read_line_required(good));
        MP_CHECK(test, jerror_code(doc.root()) == std::optional<std::int64_t>{-32507});
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(120));
    good.send_all(submit_request("g2", height_of(good_job_line),
                                 "\"" + good_job_id + "\"", fixture.nonce,
                                 fixture.proof));
    {
        JsonDoc doc(read_line_required(good));
        MP_CHECK(test, jstring(doc.root(), "result") ==
                           std::optional<std::string>{"ok"});
    }
    harness.stop();
    const auto metrics = harness.metrics();
    MP_EQ(test, metrics.accepted_shares, 1u);
    MP_EQ(test, metrics.verification_limited, 1u);
    MP_EQ(test, metrics.mock_sink_admissions, 1u);
}

void test_replay_saturation_and_stale_flood(mp_test::Runner& test,
                                            const FixtureData& fixture) {
    // Per-job replay saturation retires the job fail-closed and reissues fresh work.
    {
        ServerConfig config = limits_config();
        config.max_replay_entries_per_job = 2;
        ServerHarness harness(config);
        harness.set_initial_publication(fixture_publication(fixture, "tpl-replay"));
        harness.start();
        TcpClient client = harness.connect_client();
        const auto job_line = login_and_job(client, "replay.1", "r");
        const auto old_job_id = job_id_of(job_line);
        const auto old_pre = pre_pow_of(job_line);
        const auto height = height_of(job_line);
        for (std::uint32_t nonce = 1; nonce <= 2; ++nonce) {
            client.send_all(submit_request("r" + std::to_string(nonce), height,
                                           "\"" + old_job_id + "\"", nonce,
                                           ProofEdges{}));
            JsonDoc doc(read_line_required(client));
            MP_CHECK(test, jerror_code(doc.root()) ==
                               std::optional<std::int64_t>{-32502});
        }
        // Third distinct proof saturates replay table; server responds stale
        // and pushes fresh work with a new monotonic job id/nonce8.
        client.send_all(submit_request("r3", height, "\"" + old_job_id + "\"", 3,
                                       ProofEdges{}));
        {
            JsonDoc doc(read_line_required(client));
            MP_CHECK(test, jstring(doc.root(), "id") ==
                               std::optional<std::string>{"r3"});
            MP_CHECK(test, jstring(doc.root(), "result") ==
                               std::optional<std::string>{"stale"});
        }
        const auto new_job_line = read_line_required(client);
        {
            JsonDoc doc(new_job_line);
            MP_CHECK(test, jstring(doc.root(), "id") ==
                               std::optional<std::string>{"Stratum"});
            MP_CHECK(test, job_id_of(new_job_line) != old_job_id);
            MP_CHECK(test, pre_pow_of(new_job_line) != old_pre);
            MP_CHECK(test, height_of(new_job_line) == height);
        }
        // Retired job never regains credit eligibility.
        client.send_all(submit_request("r4", height, "\"" + old_job_id + "\"", 4,
                                       ProofEdges{}));
        {
            JsonDoc doc(read_line_required(client));
            MP_CHECK(test, jstring(doc.root(), "result") ==
                               std::optional<std::string>{"stale"});
        }
        harness.stop();
        const auto metrics = harness.metrics();
        MP_CHECK(test, metrics.stale_shares >= 2u);
        MP_CHECK(test, metrics.accepted_shares == 0u);
        MP_CHECK(test, metrics.jobs_issued >= 2u);
    }
    // Stale proof flooding is bounded; a verified stale network candidate is
    // still constructed and mock-admitted (no silent loss) with canonical-check
    // requirement and no ordinary share credit.
    {
        ServerConfig config = limits_config();
        config.max_verifications_per_connection_per_window = 3;
        config.max_verifications_global_per_window = 8;
        ServerHarness harness(config);
        harness.set_initial_publication(fixture_publication(fixture, "tpl-stale-base"));
        harness.start();
        TcpClient client = harness.connect_client();
        const auto initial_job = login_and_job(client, "stale.1", "s");
        const auto old_job_id = job_id_of(initial_job);
        MP_CHECK(test, pre_pow_of(initial_job) == fixture.hashing_blob);
        harness.source().publish(fixture_publication(fixture, "tpl-stale-new"));
        const auto push = read_line_required(client);
        MP_CHECK(test, job_id_of(push) != old_job_id);

        // Two identical stale network candidates: both evaluate (bounded by
        // admission limits) and mock sink deduplicates the second candidate.
        client.send_all(submit_request("s1", 16276122, "\"" + old_job_id + "\"",
                                       fixture.nonce, fixture.proof));
        {
            JsonDoc doc(read_line_required(client));
            MP_CHECK(test, jstring(doc.root(), "result") ==
                               std::optional<std::string>{"stale"});
        }
        client.send_all(submit_request("s2", 16276122, "\"" + old_job_id + "\"",
                                       fixture.nonce, fixture.proof));
        {
            JsonDoc doc(read_line_required(client));
            MP_CHECK(test, jstring(doc.root(), "result") ==
                               std::optional<std::string>{"stale"});
        }
        // Distinct invalid stale proof still evaluates as stale (not duplicate).
        client.send_all(submit_request("s3", 16276122, "\"" + old_job_id + "\"",
                                       2, ProofEdges{}));
        {
            JsonDoc doc(read_line_required(client));
            MP_CHECK(test, jstring(doc.root(), "result") ==
                               std::optional<std::string>{"stale"});
        }
        // Fourth stale verification exceeds per-connection admission limit.
        client.send_all(submit_request("s4", 16276122, "\"" + old_job_id + "\"",
                                       3, ProofEdges{}));
        {
            JsonDoc doc(read_line_required(client));
            MP_CHECK(test, jerror_code(doc.root()) ==
                               std::optional<std::int64_t>{-32507});
        }
        harness.stop();
        const auto metrics = harness.metrics();
        MP_CHECK(test, metrics.accepted_shares == 0u);
        MP_CHECK(test, metrics.stale_shares == 3u);
        MP_CHECK(test, metrics.verification_limited == 1u);
        MP_EQ(test, metrics.candidate_discoveries, 2u);
        MP_EQ(test, metrics.candidate_verified, 2u);
        MP_EQ(test, metrics.candidate_constructed, 2u);
        MP_EQ(test, metrics.mock_sink_admissions, 1u);
        MP_EQ(test, metrics.mock_sink_duplicates, 1u);
        MP_EQ(test, harness.sink().admitted_count(), 1u);
        MP_EQ(test, harness.sink().duplicate_count(), 1u);
        if (harness.sink().admitted_count() == 1u) {
            const auto records = harness.sink().records();
            MP_CHECK(test, records[0].requires_canonical_chain_check);
            MP_CHECK(test, !records[0].source_job_active);
            MP_CHECK(test, records[0].serialized_block == fixture.block);
        }
    }
}

void drain_until_eof(TcpClient& client, int timeout_ms, int& lines) {
    lines = 0;
    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::milliseconds(timeout_ms);
    while (std::chrono::steady_clock::now() < deadline) {
        auto result = client.read_line(50);
        if (result.got) {
            ++lines;
            continue;
        }
        if (result.eof) return;
    }
}

void test_slow_client_isolation_and_shutdown(mp_test::Runner& test,
                                             const FixtureData& fixture) {
    // Slow reader with bounded output queue is isolated; healthy client still
    // receives jobs and accepted share/candidate; abrupt disconnect is safe.
    {
        ServerConfig config = limits_config();
        config.max_pending_output_bytes = 2048;
        config.max_global_output_bytes = 8192;
        config.max_pending_frames_per_connection = 512;
        config.max_requests_per_iteration = 32;
        config.max_requests_per_connection_per_iteration = 8;
        config.verification_window_ms = 10000;
        ServerHarness harness(config);
        harness.set_initial_publication(fixture_publication(fixture, "tpl-slow"));
        harness.start();

        TcpClient good = harness.connect_client();
        const auto good_job_line = login_and_job(good, "healthy.1", "h");
        const auto good_job_id = job_id_of(good_job_line);
        MP_CHECK(test, pre_pow_of(good_job_line) == fixture.hashing_blob);

        TcpClient slow = harness.connect_client(1024);
        slow.send_all(login_request("slow-login", "slow.1"));
        JsonDoc login_doc(read_line_required(slow));
        MP_CHECK(test, jstring(login_doc.root(), "result") ==
                           std::optional<std::string>{"ok"});
        // Slow client issues a large coalesced burst and never reads.
        std::string burst;
        for (int i = 0; i < 200; ++i)
            burst += job_request("s" + std::to_string(i));
        slow.send_all(burst);
        std::this_thread::sleep_for(std::chrono::milliseconds(300));

        // Healthy client still receives a valid submission response and becomes
        // a candidate while slow client's output queue saturation closes it.
        good.send_all(submit_request("h-submit", height_of(good_job_line),
                                     "\"" + good_job_id + "\"", fixture.nonce,
                                     fixture.proof));
        {
            JsonDoc doc(read_line_required(good));
            MP_CHECK(test, jstring(doc.root(), "result") ==
                               std::optional<std::string>{"ok"});
        }
        harness.source().publish(fixture_publication(fixture, "tpl-slow-next"));
        const auto push = read_line_required(good);
        MP_CHECK(test, jstring(JsonDoc(push).root(), "id") ==
                           std::optional<std::string>{"Stratum"});

        int drained = 0;
        drain_until_eof(slow, 500, drained);
        MP_CHECK(test, slow.eof_seen());
        MP_CHECK(test, drained >= 0);

        // Abrupt reset with pending output does not harm server or healthy client.
        TcpClient abrupt = harness.connect_client();
        abrupt.send_all(login_request("ab1", "abrupt.1") + job_request("ab2") );
        abrupt.reset_abruptly();
        std::this_thread::sleep_for(std::chrono::milliseconds(80));
        good.send_all(job_request("healthy-job"));
        const auto healthy_again = read_line_required(good);
        MP_CHECK(test, job_id_of(healthy_again).size() > 0);

        harness.stop();
        const auto metrics = harness.metrics();
        MP_CHECK(test, metrics.accepted_shares == 1u);
        MP_CHECK(test, metrics.mock_sink_admissions == 1u);
        MP_CHECK(test, metrics.queue_saturation >= 1u);
        MP_CHECK(test, metrics.connections_closed == metrics.connections_total);
        MP_CHECK(test, metrics.connections_active == 0u);
    }
    // Graceful shutdown with active sessions closes clients and retires state.
    {
        ServerConfig config = limits_config();
        ServerHarness harness(config);
        harness.set_initial_publication(fixture_publication(fixture, "tpl-shutdown"));
        harness.start();
        TcpClient one = harness.connect_client();
        TcpClient two = harness.connect_client();
        (void)login_and_job(one, "shut.1", "o");
        (void)login_and_job(two, "shut.2", "t");
        harness.stop();
        MP_CHECK(test, one.wait_eof(1500));
        MP_CHECK(test, two.wait_eof(1500));
        const auto metrics = harness.metrics();
        MP_CHECK(test, !harness.server().listening());
        MP_CHECK(test, metrics.connections_active == 0u);
        MP_CHECK(test, metrics.authenticated_sessions == 0u);
        MP_CHECK(test, metrics.connections_closed == metrics.connections_total);
        MP_CHECK(test, metrics.connections_total == 2u);
        MP_CHECK(test, metrics.login_ok == 2u);
    }
}

} // namespace

int main(int argc, char** argv) {
    mp_test::Runner test("mp-server-limits-tests");
    try {
        if (argc < 3) throw std::invalid_argument("expected fixture txt and block");
        const auto fixture = load_fixture(argv[1], argv[2]);
        test_per_connection_flood_isolation(test, fixture);
        test_iteration_deferral_backpressure(test, fixture);
        test_global_verification_limit_recovery(test, fixture);
        test_replay_saturation_and_stale_flood(test, fixture);
        test_slow_client_isolation_and_shutdown(test, fixture);
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << error.what() << '\n';
        return 1;
    }
    return test.finish();
}
