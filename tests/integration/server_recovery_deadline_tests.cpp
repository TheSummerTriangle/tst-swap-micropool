// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Swap MicroPool contributors
#include "server_test_support.hpp"
#include "tst/micropool/block_template.hpp"
#include "tst/micropool/protocol.hpp"
#include "tst/micropool/server.hpp"
#include "test_support.hpp"

#include <cstdint>
#include <iostream>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

using namespace tst::micropool;
using namespace mp_server_test;

namespace {

ServerConfig recovery_config() {
    ServerConfig config;
    config.mock_mode = true;
    config.nonce_epoch = 0;
    config.nonce_first_sequence = 176515;
    config.auth_timeout_ms = 5000;
    config.idle_timeout_ms = 10000;
    config.job_ttl_ms = 0;
    config.template_ttl_ms = 0;
    config.log_level = LogLevel::info;
    config.max_connections = 16;
    config.max_authenticated_sessions = 16;
    config.max_history = 64;
    return config;
}

struct JobInfo {
    std::string id;
    Bytes pre_pow;
    std::uint64_t height = 0;
    UInt128 difficulty{};
};

JobInfo parse_job_info(const std::string& line) {
    JsonDoc doc(line);
    auto* result = jfield(doc.root(), "result");
    if (!result || !yyjson_is_obj(result)) throw std::runtime_error("job result missing");
    JobInfo info;
    auto* id = jfield(result, "job_id");
    if (!id) throw std::runtime_error("job_id missing");
    if (yyjson_is_str(id)) info.id.assign(yyjson_get_str(id), yyjson_get_len(id));
    else info.id.assign(yyjson_get_raw(id), yyjson_get_len(id));
    auto* pre = jfield(result, "pre_pow");
    if (!pre || !yyjson_is_str(pre)) throw std::runtime_error("pre_pow missing");
    const auto decoded = decode_hex(std::string_view(yyjson_get_str(pre), yyjson_get_len(pre)),
                                    max_pre_pow_bytes);
    if (!decoded) throw std::runtime_error("pre_pow invalid");
    info.pre_pow = *decoded;
    const auto height = juint(result, "height");
    if (!height) throw std::runtime_error("height missing");
    info.height = *height;
    auto* difficulty = jfield(result, "difficulty");
    if (!difficulty || !yyjson_is_raw(difficulty)) throw std::runtime_error("difficulty missing");
    const auto parsed = parse_uint128_decimal(
        std::string_view(yyjson_get_raw(difficulty), yyjson_get_len(difficulty)));
    if (!parsed) throw std::runtime_error("difficulty invalid");
    info.difficulty = parsed.value;
    return info;
}

std::uint64_t nonce8_of(const Bytes& pre_pow) {
    if (pre_pow.size() < nonce8_bytes) throw std::runtime_error("pre_pow too short");
    std::array<std::uint8_t, nonce8_bytes> bytes{};
    std::copy(pre_pow.end() - static_cast<std::ptrdiff_t>(nonce8_bytes), pre_pow.end(),
              bytes.begin());
    return decode_nonce8_le(bytes);
}

bool pre_pow_prefix_equals(const Bytes& pre_pow, const Bytes& expected_prefix) {
    if (pre_pow.size() != expected_prefix.size() + nonce8_bytes) return false;
    return std::equal(expected_prefix.begin(), expected_prefix.end(), pre_pow.begin());
}

JobInfo login_get_job(TcpClient& client, const std::string& login,
                      const std::string& prefix) {
    client.send_all(login_request(prefix + "-login", login));
    JsonDoc login_doc(read_line_required(client));
    if (jstring(login_doc.root(), "result") != std::optional<std::string>{"ok"})
        throw std::runtime_error("login failed: " + login);
    client.send_all(job_request(prefix + "-job"));
    return parse_job_info(read_line_required(client));
}

JobInfo read_push_job(TcpClient& client, int timeout_ms = 2500) {
    const auto line = read_line_required(client, timeout_ms);
    JsonDoc doc(line);
    if (jstring(doc.root(), "id") != std::optional<std::string>{"Stratum"} ||
        jstring(doc.root(), "method") != std::optional<std::string>{"getjobtemplate"})
        throw std::runtime_error("expected Stratum job push, got: " + line);
    return parse_job_info(line);
}

void expect_submit_result(mp_test::Runner& test, TcpClient& client, const std::string& id,
                          std::uint64_t height, const std::string& job_id_json,
                          std::uint32_t nonce, const ProofEdges& proof,
                          std::string_view expected_result) {
    client.send_all(submit_request(id, height, job_id_json, nonce, proof));
    JsonDoc doc(read_line_required(client));
    if (jstring(doc.root(), "id") != std::optional<std::string>{id} ||
        jstring(doc.root(), "result") != std::optional<std::string>{expected_result} ||
        !jnull(doc.root(), "error")) {
        std::cerr << "unexpected submit response for " << id << '\n';
        MP_CHECK(test, false);
    } else {
        MP_CHECK(test, true);
    }
}

void test_unavailable_recovery_multiworker(mp_test::Runner& test,
                                            const FixtureData& fixture) {
    ServerHarness harness(recovery_config());
    harness.set_initial_publication(fixture_publication(fixture, "tpl-unavail-base"));
    harness.start();
    TcpClient a = harness.connect_client();
    TcpClient b = harness.connect_client();
    const auto old_a = login_get_job(a, "recover.1", "a");
    const auto old_b = login_get_job(b, "recover.2", "b");
    MP_CHECK(test, old_a.pre_pow == fixture.hashing_blob);
    MP_CHECK(test, old_a.id != old_b.id);
    MP_CHECK(test, nonce8_of(old_a.pre_pow) != nonce8_of(old_b.pre_pow));

    harness.source().unavailable();
    MP_CHECK(test, harness.wait_for_log("template_unavailable"));

    // Affected old jobs become ineligible: no ordinary share credit.
    expect_submit_result(test, a, "old-a", old_a.height, "\"" + old_a.id + "\"",
                         fixture.nonce, fixture.proof, "stale");
    ProofEdges zeros{};
    expect_submit_result(test, b, "old-b", old_b.height, "\"" + old_b.id + "\"",
                         2, zeros, "stale");

    // Valid replacement arrives: both previously subscribed workers receive
    // fresh jobs without issuing getjobtemplate.
    harness.source().publish(variant_publication(fixture, "tpl-unavail-recovered", 0x42));
    const auto new_a = read_push_job(a);
    const auto new_b = read_push_job(b);
    MP_CHECK(test, new_a.id != old_a.id && new_a.id != old_b.id);
    MP_CHECK(test, new_b.id != old_b.id && new_b.id != new_a.id);
    MP_CHECK(test, new_a.height == old_a.height && new_b.height == old_b.height);
    MP_CHECK(test, new_a.pre_pow != old_a.pre_pow);
    MP_CHECK(test, new_b.pre_pow != old_b.pre_pow);
    MP_CHECK(test, nonce8_of(new_a.pre_pow) != nonce8_of(new_b.pre_pow));
    MP_CHECK(test, nonce8_of(new_a.pre_pow) != nonce8_of(old_a.pre_pow));
    MP_CHECK(test, !pre_pow_prefix_equals(new_a.pre_pow,
                                          Bytes(fixture.hashing_blob.begin(),
                                                fixture.hashing_blob.end() - 8)));

    harness.stop();
    const auto metrics = harness.metrics();
    MP_CHECK(test, metrics.template_unavailable >= 1u);
    MP_CHECK(test, metrics.job_broadcasts >= 2u);
    MP_CHECK(test, metrics.accepted_shares == 0u);
    MP_CHECK(test, metrics.stale_shares >= 2u);
}

void test_template_expiry_recovery_multiworker(mp_test::Runner& test,
                                               const FixtureData& fixture) {
    constexpr std::uint64_t t0 = 3'000'000;
    FakeClock clock(t0);
    auto config = recovery_config();
    config.template_ttl_ms = 1000;
    ServerHarness harness(config, clock.function());
    harness.set_initial_publication(fixture_publication(fixture, "tpl-expiry-base"));
    harness.start();
    TcpClient a = harness.connect_client();
    TcpClient b = harness.connect_client();
    const auto old_a = login_get_job(a, "expire.1", "a");
    const auto old_b = login_get_job(b, "expire.2", "b");

    clock.set(t0 + 1000);
    MP_CHECK(test, harness.wait_for_log("template_expired"));
    expect_submit_result(test, a, "exp-old-a", old_a.height, "\"" + old_a.id + "\"",
                         fixture.nonce, fixture.proof, "stale");
    expect_submit_result(test, b, "exp-old-b", old_b.height, "\"" + old_b.id + "\"",
                         2, ProofEdges{}, "stale");

    harness.source().publish(variant_publication(fixture, "tpl-expiry-recovered", 0x43));
    const auto new_a = read_push_job(a);
    const auto new_b = read_push_job(b);
    MP_CHECK(test, new_a.id != old_a.id && new_b.id != old_b.id);
    MP_CHECK(test, new_a.id != new_b.id);
    MP_CHECK(test, new_a.pre_pow != old_a.pre_pow && new_b.pre_pow != old_b.pre_pow);
    MP_CHECK(test, nonce8_of(new_a.pre_pow) != nonce8_of(new_b.pre_pow));
    MP_CHECK(test, nonce8_of(new_a.pre_pow) != nonce8_of(old_a.pre_pow));
    MP_CHECK(test, new_a.height == old_a.height && new_b.height == old_b.height);

    harness.stop();
    const auto metrics = harness.metrics();
    MP_CHECK(test, metrics.template_expired >= 1u);
    MP_CHECK(test, metrics.accepted_shares == 0u);
    MP_CHECK(test, metrics.stale_shares >= 2u);
}

void test_job_expiry_new_template_recovery_multiworker(mp_test::Runner& test,
                                                        const FixtureData& fixture) {
    constexpr std::uint64_t t0 = 4'000'000;
    FakeClock clock(t0);
    auto config = recovery_config();
    config.job_ttl_ms = 1000;
    ServerHarness harness(config, clock.function());
    harness.set_initial_publication(fixture_publication(fixture, "tpl-jobexp-base"));
    harness.start();
    TcpClient a = harness.connect_client();
    TcpClient b = harness.connect_client();
    const auto old_a = login_get_job(a, "jobexp.1", "a");
    const auto old_b = login_get_job(b, "jobexp.2", "b");

    clock.set(t0 + 1000);
    harness.source().publish(variant_publication(fixture, "tpl-jobexp-recovered", 0x44));
    const auto new_a = read_push_job(a);
    const auto new_b = read_push_job(b);
    MP_CHECK(test, new_a.id != old_a.id && new_b.id != old_b.id);
    MP_CHECK(test, new_a.id != new_b.id);
    MP_CHECK(test, new_a.pre_pow != old_a.pre_pow && new_b.pre_pow != old_b.pre_pow);
    MP_CHECK(test, nonce8_of(new_a.pre_pow) != nonce8_of(new_b.pre_pow));
    MP_CHECK(test, nonce8_of(new_a.pre_pow) != nonce8_of(old_a.pre_pow));
    expect_submit_result(test, a, "expired-old-a", old_a.height, "\"" + old_a.id + "\"",
                         fixture.nonce, fixture.proof, "stale");
    expect_submit_result(test, b, "expired-old-b", old_b.height, "\"" + old_b.id + "\"",
                         2, ProofEdges{}, "stale");

    harness.stop();
    const auto metrics = harness.metrics();
    MP_CHECK(test, metrics.jobs_expired >= 2u);
    MP_CHECK(test, metrics.job_broadcasts >= 2u);
    MP_CHECK(test, metrics.accepted_shares == 0u);
}

void test_initial_unavailability_and_temporary_failure_recovery(
    mp_test::Runner& test, const FixtureData& fixture) {
    ServerHarness harness(recovery_config());
    harness.start(); // no initial template
    TcpClient worker = harness.connect_client();
    worker.send_all(login_request("init-1", "initworker.1"));
    {
        JsonDoc login_doc(read_line_required(worker));
        MP_CHECK(test, jstring(login_doc.root(), "result") ==
                           std::optional<std::string>{"ok"});
    }
    // Worker asks for work before any valid template exists and becomes
    // subscribed; it must receive automatic push once a valid template arrives.
    worker.send_all(job_request("init-job"));
    {
        JsonDoc doc(read_line_required(worker));
        MP_CHECK(test, jerror_code(doc.root()) == std::optional<std::int64_t>{-32506});
    }
    // Invalid template rejection is a temporary publication failure: no push.
    auto invalid = fixture_publication(fixture, "tpl-init-invalid");
    invalid.block_hashing_blob[0] ^= 0x55;
    harness.source().publish(std::move(invalid));
    MP_CHECK(test, harness.wait_for_log("template_rejected"));
    auto none = worker.read_line(150);
    MP_CHECK(test, !none.got);

    // Unauthenticated connection must never receive unsolicited job pushes.
    TcpClient unauthenticated = harness.connect_client();
    harness.source().publish(fixture_publication(fixture, "tpl-init-recovered"));
    const auto pushed = read_push_job(worker);
    MP_CHECK(test, pushed.height == 16276122u);
    MP_CHECK(test, pushed.pre_pow == fixture.hashing_blob);
    auto unauth_read = unauthenticated.read_line(150);
    MP_CHECK(test, !unauth_read.got);

    harness.stop();
    const auto metrics = harness.metrics();
    MP_CHECK(test, metrics.template_rejections == 1u);
    MP_CHECK(test, metrics.job_broadcasts >= 1u);
    MP_CHECK(test, metrics.accepted_shares == 0u);
}

void test_deadline_repeated_polling_no_extension(mp_test::Runner& test,
                                                  const FixtureData& fixture) {
    constexpr std::uint64_t t0 = 5'000'000;
    FakeClock clock(t0);
    auto config = recovery_config();
    config.job_ttl_ms = 1000;
    ServerHarness harness(config, clock.function());
    harness.set_initial_publication(fixture_publication(fixture, "tpl-dead-reuse"));
    harness.start();
    TcpClient client = harness.connect_client();
    const auto job = login_get_job(client, "deadline.1", "reuse");
    MP_CHECK(test, job.pre_pow == fixture.hashing_blob);

    clock.set(t0 + 900);
    for (int i = 1; i <= 5; ++i) {
        const std::string id = "poll" + std::to_string(i);
        client.send_all(job_request(id));
        const auto line = read_line_required(client);
        JsonDoc doc(line);
        MP_CHECK(test, jstring(doc.root(), "id") == std::optional<std::string>{id});
        const auto polled = parse_job_info(line);
        MP_CHECK(test, polled.id == job.id);
        MP_CHECK(test, polled.pre_pow == job.pre_pow);
    }
    // At original deadline, polling must not have extended the TTL.
    clock.set(t0 + 1000);
    expect_submit_result(test, client, "expired-submit", job.height,
                         "\"" + job.id + "\"", fixture.nonce, fixture.proof, "stale");
    // Fresh job issuance after expiration gets a genuinely new identity/deadline.
    client.send_all(job_request("fresh-job"));
    const auto fresh_line = read_line_required(client);
    const auto fresh = parse_job_info(fresh_line);
    MP_CHECK(test, fresh.id != job.id);
    MP_CHECK(test, fresh.pre_pow != job.pre_pow);

    harness.stop();
    const auto metrics = harness.metrics();
    MP_CHECK(test, metrics.accepted_shares == 0u);
    MP_CHECK(test, metrics.stale_shares >= 1u);
    MP_CHECK(test, metrics.jobs_expired >= 1u);
    MP_CHECK(test, metrics.jobs_issued >= 2u);
}

void test_deadline_exact_boundaries(mp_test::Runner& test, const FixtureData& fixture) {
    // Submission one millisecond before expiration: accepted with existing
    // active-job candidate semantics.
    {
        constexpr std::uint64_t t0 = 6'000'000;
        FakeClock clock(t0);
        auto config = recovery_config();
        config.job_ttl_ms = 1000;
        ServerHarness harness(config, clock.function());
        harness.set_initial_publication(fixture_publication(fixture, "tpl-dead-before"));
        harness.start();
        TcpClient client = harness.connect_client();
        const auto job = login_get_job(client, "before.1", "before");
        clock.set(t0 + 999);
        expect_submit_result(test, client, "before-submit", job.height,
                             "\"" + job.id + "\"", fixture.nonce, fixture.proof, "ok");
        harness.stop();
        const auto metrics = harness.metrics();
        MP_EQ(test, metrics.accepted_shares, 1u);
        MP_EQ(test, metrics.mock_sink_admissions, 1u);
        if (harness.sink().admitted_count() == 1u) {
            const auto records = harness.sink().records();
            MP_CHECK(test, records[0].source_job_active);
            MP_CHECK(test, records[0].requires_canonical_chain_check);
            MP_CHECK(test, records[0].serialized_block == fixture.block);
        }
    }
    // Exactly at expiration and one millisecond after: stale, no ordinary
    // credit, late network candidate still constructible/mock-admitted with
    // canonical-chain-check requirement.
    for (const std::uint64_t offset : {1000u, 1001u}) {
        constexpr std::uint64_t t0 = 7'000'000;
        FakeClock clock(t0);
        auto config = recovery_config();
        config.job_ttl_ms = 1000;
        ServerHarness harness(config, clock.function());
        harness.set_initial_publication(fixture_publication(fixture, "tpl-dead-boundary"));
        harness.start();
        TcpClient client = harness.connect_client();
        const auto job = login_get_job(client, "boundary.1", "boundary");
        clock.set(t0 + offset);
        expect_submit_result(test, client, "boundary-submit", job.height,
                             "\"" + job.id + "\"", fixture.nonce, fixture.proof, "stale");
        harness.stop();
        const auto metrics = harness.metrics();
        MP_CHECK(test, metrics.accepted_shares == 0u);
        MP_CHECK(test, metrics.stale_shares >= 1u);
        MP_EQ(test, metrics.candidate_discoveries, 1u);
        MP_EQ(test, metrics.mock_sink_admissions, 1u);
        if (harness.sink().admitted_count() == 1u) {
            const auto records = harness.sink().records();
            MP_CHECK(test, records[0].requires_canonical_chain_check);
            MP_CHECK(test, !records[0].source_job_active);
            MP_CHECK(test, records[0].serialized_block == fixture.block);
        }
    }
}

void test_queued_before_expiry_processed_after(mp_test::Runner& test,
                                               const FixtureData& fixture) {
    constexpr std::uint64_t t0 = 8'000'000;
    FakeClock clock(t0);
    HookGate gate;
    ServerTestHooks hooks;
    hooks.before_frame_dispatch = [&gate] { gate.hook(); };
    auto config = recovery_config();
    config.job_ttl_ms = 1000;
    ServerHarness harness(config, clock.function(), hooks);
    harness.set_initial_publication(fixture_publication(fixture, "tpl-queued-deadline"));
    harness.start();
    TcpClient client = harness.connect_client();
    const auto job = login_get_job(client, "queued.1", "queued");
    MP_CHECK(test, job.pre_pow == fixture.hashing_blob);

    gate.arm();
    clock.set(t0 + 999);
    client.send_all(submit_request("queued-submit", job.height, "\"" + job.id + "\"",
                                   fixture.nonce, fixture.proof));
    MP_CHECK(test, gate.wait_reached(2000));
    // Request was read/queued while before expiry; dispatch happens at exact
    // deadline after clock advance.
    clock.set(t0 + 1000);
    gate.release();
    {
        JsonDoc doc(read_line_required(client));
        MP_CHECK(test, jstring(doc.root(), "id") ==
                           std::optional<std::string>{"queued-submit"});
        MP_CHECK(test, jstring(doc.root(), "result") ==
                           std::optional<std::string>{"stale"});
    }
    harness.stop();
    const auto metrics = harness.metrics();
    MP_CHECK(test, metrics.accepted_shares == 0u);
    MP_CHECK(test, metrics.stale_shares >= 1u);
    MP_EQ(test, metrics.mock_sink_admissions, 1u);
    if (harness.sink().admitted_count() == 1u)
        MP_CHECK(test, harness.sink().records()[0].requires_canonical_chain_check);
}

void test_template_expiry_during_pending_work_and_recovery(
    mp_test::Runner& test, const FixtureData& fixture) {
    constexpr std::uint64_t t0 = 9'000'000;
    FakeClock clock(t0);
    HookGate gate;
    ServerTestHooks hooks;
    hooks.before_frame_dispatch = [&gate] { gate.hook(); };
    auto config = recovery_config();
    config.template_ttl_ms = 1000;
    ServerHarness harness(config, clock.function(), hooks);
    harness.set_initial_publication(fixture_publication(fixture, "tpl-expire-pending"));
    harness.start();
    TcpClient client = harness.connect_client();
    const auto job = login_get_job(client, "tpending.1", "tpending");
    MP_CHECK(test, job.pre_pow == fixture.hashing_blob);

    gate.arm();
    clock.set(t0 + 999);
    client.send_all(submit_request("tpending-submit", job.height, "\"" + job.id + "\"",
                                   fixture.nonce, fixture.proof));
    MP_CHECK(test, gate.wait_reached(2000));
    clock.set(t0 + 1000);
    gate.release();
    {
        JsonDoc doc(read_line_required(client));
        MP_CHECK(test, jstring(doc.root(), "id") ==
                           std::optional<std::string>{"tpending-submit"});
        MP_CHECK(test, jstring(doc.root(), "result") ==
                           std::optional<std::string>{"stale"});
    }
    MP_CHECK(test, harness.wait_for_log("template_expired"));

    // Recovery without miner polling: valid publication auto-pushes fresh work.
    harness.source().publish(variant_publication(fixture, "tpl-expire-pending-recovered", 0x45));
    const auto fresh = read_push_job(client);
    MP_CHECK(test, fresh.id != job.id);
    MP_CHECK(test, fresh.pre_pow != job.pre_pow);
    MP_CHECK(test, fresh.height == job.height);
    expect_submit_result(test, client, "tpending-old-again", job.height,
                         "\"" + job.id + "\"", 2, ProofEdges{}, "stale");

    harness.stop();
    const auto metrics = harness.metrics();
    MP_CHECK(test, metrics.template_expired >= 1u);
    MP_CHECK(test, metrics.accepted_shares == 0u);
    MP_CHECK(test, metrics.stale_shares >= 2u);
    MP_CHECK(test, metrics.job_broadcasts >= 1u);
}

void test_expired_unsent_job_push_removed(mp_test::Runner& test,
                                          const FixtureData& fixture) {
    constexpr std::uint64_t t0 = 10'000'000;
    FakeClock clock(t0);
    HookGate gate;
    ServerTestHooks hooks;
    hooks.after_template_dispatch = [&gate] { gate.hook(); };
    auto config = recovery_config();
    config.job_ttl_ms = 1000;
    ServerHarness harness(config, clock.function(), hooks);
    harness.set_initial_publication(fixture_publication(fixture, "tpl-push-original"));
    harness.start();
    TcpClient client = harness.connect_client();
    const auto original = login_get_job(client, "pushdrop.1", "pushdrop");
    MP_CHECK(test, original.pre_pow == fixture.hashing_blob);

    gate.arm();
    // New publication queues a replacement job push in the same owner-loop
    // turn; hook pauses before the deadline/write boundary.
    harness.source().publish(fixture_publication(fixture, "tpl-push-expired"));
    MP_CHECK(test, gate.wait_reached(2000));
    clock.set(t0 + 2000); // past the replacement job deadline
    gate.release();
    MP_CHECK(test, harness.wait_for_log("job_expired"));

    // The expired unsent push must not reach the client.
    auto absent = client.read_line(150);
    MP_CHECK(test, !absent.got);

    // Subscription persists across expiry: next template auto-pushes fresh job.
    harness.source().publish(fixture_publication(fixture, "tpl-push-recovered"));
    const auto recovered = read_push_job(client);
    MP_CHECK(test, recovered.id != original.id);
    MP_CHECK(test, recovered.pre_pow != original.pre_pow);
    MP_CHECK(test, recovered.height == original.height);
    expect_submit_result(test, client, "pushdrop-old", original.height,
                         "\"" + original.id + "\"", fixture.nonce, fixture.proof, "stale");

    harness.stop();
    const auto metrics = harness.metrics();
    MP_CHECK(test, metrics.stale_job_pushes_dropped >= 1u);
    MP_CHECK(test, metrics.jobs_expired >= 1u);
    MP_CHECK(test, metrics.job_broadcasts >= 2u);
    MP_CHECK(test, metrics.accepted_shares == 0u);
}

} // namespace

int main(int argc, char** argv) {
    mp_test::Runner test("mp-server-recovery-deadline-tests");
    try {
        if (argc < 3) throw std::invalid_argument("expected fixture txt and block");
        const auto fixture = load_fixture(argv[1], argv[2]);
        test_unavailable_recovery_multiworker(test, fixture);
        test_template_expiry_recovery_multiworker(test, fixture);
        test_job_expiry_new_template_recovery_multiworker(test, fixture);
        test_initial_unavailability_and_temporary_failure_recovery(test, fixture);
        test_deadline_repeated_polling_no_extension(test, fixture);
        test_deadline_exact_boundaries(test, fixture);
        test_queued_before_expiry_processed_after(test, fixture);
        test_template_expiry_during_pending_work_and_recovery(test, fixture);
        test_expired_unsent_job_push_removed(test, fixture);
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << error.what() << '\n';
        return 1;
    }
    return test.finish();
}
