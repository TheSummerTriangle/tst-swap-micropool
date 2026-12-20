// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Swap MicroPool contributors
#include "server_test_support.hpp"
#include "tst/micropool/block_template.hpp"
#include "tst/micropool/consensus/keccak.hpp"
#include "tst/micropool/protocol.hpp"
#include "tst/micropool/server.hpp"
#include "test_support.hpp"

#include <cstdint>
#include <fstream>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <vector>

using namespace tst::micropool;
using namespace mp_server_test;

namespace {

struct JobWire {
    std::string wire_id_json;
    std::string wire_id_text;
    bool wire_id_numeric = false;
    UInt128 difficulty{};
    std::uint64_t height = 0;
    Bytes pre_pow;
};

JobWire parse_job_result(const std::string& line) {
    JsonDoc doc(line);
    auto* root = doc.root();
    auto* result = jfield(root, "result");
    if (!result || !yyjson_is_obj(result)) throw std::runtime_error("job result missing");
    JobWire out;
    auto* id = jfield(result, "job_id");
    if (!id) throw std::runtime_error("job_id missing");
    if (yyjson_is_str(id)) {
        out.wire_id_numeric = false;
        out.wire_id_text.assign(yyjson_get_str(id), yyjson_get_len(id));
        out.wire_id_json = "\"" + out.wire_id_text + "\"";
    } else if (yyjson_is_raw(id)) {
        out.wire_id_numeric = true;
        out.wire_id_text.assign(yyjson_get_raw(id), yyjson_get_len(id));
        out.wire_id_json = out.wire_id_text;
    } else {
        throw std::runtime_error("job_id wrong type");
    }
    auto* difficulty = jfield(result, "difficulty");
    if (!difficulty) throw std::runtime_error("difficulty missing");
    std::string_view raw;
    if (yyjson_is_raw(difficulty))
        raw = {yyjson_get_raw(difficulty), yyjson_get_len(difficulty)};
    else if (yyjson_is_str(difficulty))
        raw = {yyjson_get_str(difficulty), yyjson_get_len(difficulty)};
    else
        throw std::runtime_error("difficulty wrong type");
    const auto parsed = parse_uint128_decimal(raw);
    if (!parsed) throw std::runtime_error("difficulty malformed");
    out.difficulty = parsed.value;
    const auto height = juint(result, "height");
    if (!height) throw std::runtime_error("height missing");
    out.height = *height;
    const auto pre_pow = jstring(result, "pre_pow");
    if (!pre_pow) throw std::runtime_error("pre_pow missing");
    const auto decoded = decode_hex(*pre_pow, max_pre_pow_bytes);
    if (!decoded) throw std::runtime_error("pre_pow invalid");
    out.pre_pow = *decoded;
    return out;
}

std::string login_and_get_job(TcpClient& client, const std::string& login,
                              const std::string& expected_job_id_suffix = {}) {
    (void)expected_job_id_suffix;
    client.send_all(login_request("1", login));
    const auto login_line = read_line_required(client);
    JsonDoc login_doc(login_line);
    if (jstring(login_doc.root(), "result") != std::optional<std::string>{"ok"})
        throw std::runtime_error("login failed: " + login_line);
    client.send_all(job_request("2"));
    return read_line_required(client);
}

void test_historical_wire_positive(mp_test::Runner& test, const FixtureData& fixture,
                                   const std::string& reject_fixture_path) {
    ServerConfig config;
    config.mock_mode = true;
    config.nonce_epoch = 0;
    config.nonce_first_sequence = 176515;
    config.auth_timeout_ms = 5000;
    config.idle_timeout_ms = 10000;
    config.job_ttl_ms = 0;
    config.log_level = LogLevel::off;
    ServerHarness harness(config);
    harness.set_initial_publication(fixture_publication(fixture, "fixture-16276122"));
    harness.start();

    const auto parsed = parse_block_template(fixture.block);
    MP_CHECK(test, bool(parsed));
    if (!parsed) return;

    TcpClient client = harness.connect_client();
    // Fragmented login request across TCP reads (byte stream).
    client.send_bytewise(login_request("1", "tst-wire-fixture.1", "x", "TST-Miner/Swap"));
    const auto login_line = read_line_required(client);
    MP_EQ_STRING(test, login_line,
                 "{\"id\":\"1\",\"jsonrpc\":\"2.0\",\"method\":\"login\",\"result\":\"ok\",\"error\":null}");

    client.send_all(job_request("2"));
    const auto job_line = read_line_required(client);
    {
        JsonDoc doc(job_line);
        auto* root = doc.root();
        MP_EQ_STRING(test, jstring(root, "id").value_or(""), "2");
        MP_CHECK(test, yyjson_is_str(jfield(root, "id")));
        MP_EQ_STRING(test, jstring(root, "method").value_or(""), "getjobtemplate");
        MP_CHECK(test, jnull(root, "error"));
        auto* result = jfield(root, "result");
        MP_CHECK(test, result != nullptr && yyjson_is_obj(result));
        MP_EQ_STRING(test, jstring(result, "algo").value_or(""), "cuckaroo");
        MP_EQ(test, juint(result, "edgebits").value_or(0), 29u);
        MP_EQ(test, juint(result, "proofsize").value_or(0), 32u);
        MP_EQ(test, juint(result, "noncebytes").value_or(0), 4u);
        MP_EQ_STRING(test, jstring(result, "pre_pow").value_or(""),
                     encode_hex(fixture.hashing_blob));
    }
    const auto job = parse_job_result(job_line);
    MP_CHECK(test, !job.wire_id_numeric);
    MP_EQ_STRING(test, job.wire_id_text, "1");
    MP_CHECK(test, job.difficulty == UInt128::from_u64(1));
    MP_EQ(test, job.height, parsed.value.coinbase_height);
    MP_CHECK(test, job.pre_pow == fixture.hashing_blob);

    // Submit the known historical proof at wire level.
    client.send_all(submit_request("3", job.height, job.wire_id_json,
                                   fixture.nonce, fixture.proof));
    const auto submit_line = read_line_required(client);
    {
        JsonDoc doc(submit_line);
        MP_CHECK(test, jstring(doc.root(), "id") == std::optional<std::string>{"3"});
        MP_CHECK(test, jstring(doc.root(), "result") == std::optional<std::string>{"ok"});
        MP_CHECK(test, jnull(doc.root(), "error"));
    }
    MP_EQ(test, harness.sink().admitted_count(), 1u);
    const auto records = harness.sink().records();
    MP_EQ(test, records.size(), 1u);
    if (records.size() == 1) {
        const auto& record = records.front();
        MP_EQ(test, record.height, parsed.value.coinbase_height);
        MP_CHECK(test, record.previous_hash == parsed.value.header.previous_hash);
        MP_EQ(test, record.nonce8, 176515u);
        MP_EQ(test, record.nonce, fixture.nonce);
        MP_CHECK(test, record.proof == fixture.proof);
        MP_CHECK(test, record.hashing_blob == fixture.hashing_blob);
        MP_CHECK(test, record.serialized_block == fixture.block);
        MP_CHECK(test, record.cycle_digest == tst::c29s::cycle_hash(fixture.proof));
        Hash32 expected_pow{};
        std::copy(fixture.pow_hash.begin(), fixture.pow_hash.end(), expected_pow.begin());
        MP_CHECK(test, record.pow_hash == expected_pow);
        MP_CHECK(test, record.source_job_active);
        // Legacy fixture source has no authoritative tip event -> unknown parent requires canonical check.
        MP_CHECK(test, record.requires_canonical_chain_check);
        MP_EQ(test, record.job_generation, 1u);
        MP_EQ(test, record.session.value, 1u);
        const auto expected_block_hash = consensus::keccak256([&] {
            Bytes input;
            // varint(83) = 0x53
            input.push_back(0x53);
            input.insert(input.end(), fixture.hashing_blob.begin(), fixture.hashing_blob.end());
            return input;
        }());
        MP_CHECK(test, record.block_hash == expected_block_hash);
    }

    // Duplicate submission: no duplicate share credit or candidate admission.
    client.send_all(submit_request("4", job.height, job.wire_id_json,
                                   fixture.nonce, fixture.proof));
    const auto dup_line = read_line_required(client);
    {
        JsonDoc doc(dup_line);
        MP_CHECK(test, jstring(doc.root(), "id") == std::optional<std::string>{"4"});
        MP_CHECK(test, jnull(doc.root(), "result"));
        MP_CHECK(test, jerror_code(doc.root()) == std::optional<std::int64_t>{-32503});
        MP_CHECK(test, jerror_message(doc.root()) ==
                           std::optional<std::string>{"duplicate"});
    }
    MP_EQ(test, harness.sink().admitted_count(), 1u);

    // Negative proof cases: invalid nonce and invalid proof.
    client.send_all(submit_request("5", job.height, job.wire_id_json,
                                   fixture.nonce ^ 1u, fixture.proof));
    const auto invalid_nonce_line = read_line_required(client);
    {
        JsonDoc doc(invalid_nonce_line);
        MP_CHECK(test, jerror_code(doc.root()) == std::optional<std::int64_t>{-32502});
        MP_CHECK(test, jerror_message(doc.root()) ==
                           std::optional<std::string>{"wrong hash"});
    }
    ProofEdges zero_proof{};
    client.send_all(submit_request("6", job.height, job.wire_id_json, 4294967295u,
                                   zero_proof));
    const auto zero_line = read_line_required(client);
    MP_EQ_STRING(test, zero_line,
                 "{\"id\":\"6\",\"jsonrpc\":\"2.0\",\"method\":\"submit\",\"result\":null,\"error\":{\"code\":-32502,\"message\":\"wrong hash\"}}");

    // Wrong height, unknown job, and numeric/string ID mismatch -> compatible stale.
    client.send_all(submit_request("7", job.height + 1, job.wire_id_json,
                                   fixture.nonce, fixture.proof));
    {
        JsonDoc doc(read_line_required(client));
        MP_CHECK(test, jstring(doc.root(), "result") == std::optional<std::string>{"stale"});
        MP_CHECK(test, jnull(doc.root(), "error"));
    }
    client.send_all(submit_request("8", job.height, "\"999\"", fixture.nonce, fixture.proof));
    {
        JsonDoc doc(read_line_required(client));
        MP_CHECK(test, jstring(doc.root(), "result") == std::optional<std::string>{"stale"});
        MP_CHECK(test, jnull(doc.root(), "error"));
    }
    client.send_all(submit_request("9", job.height, job.wire_id_text, fixture.nonce,
                                   fixture.proof));
    {
        JsonDoc doc(read_line_required(client));
        MP_CHECK(test, jstring(doc.root(), "result") == std::optional<std::string>{"stale"});
        MP_CHECK(test, jnull(doc.root(), "error"));
    }

    // Captured legacy fixture request/response compatibility (MP-001 capture).
    {
        std::ifstream capture(reject_fixture_path);
        MP_CHECK(test, capture.good());
        std::vector<std::string> wire_lines;
        std::string line;
        while (std::getline(capture, line)) wire_lines.push_back(line);
        MP_EQ(test, wire_lines.size(), 6u);
        if (wire_lines.size() == 6) {
            TcpClient fixture_client = harness.connect_client();
            fixture_client.send_all(wire_lines[0] + "\n");
            const auto reply = read_line_required(fixture_client);
            MP_EQ_STRING(test, reply, wire_lines[1]);
            fixture_client.send_all(wire_lines[2] + "\n");
            const auto job_reply = read_line_required(fixture_client);
            JsonDoc doc(job_reply);
            MP_CHECK(test, jstring(doc.root(), "method") ==
                               std::optional<std::string>{"getjobtemplate"});
            MP_CHECK(test, jfield(doc.root(), "result") != nullptr);
            // All-zero proof rejection shape matches captured line 6 exactly.
            const auto job2 = parse_job_result(job_reply);
            fixture_client.send_all(submit_request(
                "3", job2.height, job2.wire_id_json, 4294967295u, ProofEdges{}));
            const auto reject_reply = read_line_required(fixture_client);
            MP_EQ_STRING(test, reject_reply, wire_lines[5]);
        }
    }

    // Numeric and string request IDs are distinct and preserved exactly.
    {
        TcpClient id_client = harness.connect_client();
        id_client.send_all("{\"jsonrpc\":\"2.0\",\"id\":5,\"method\":\"login\",\"params\":{\"login\":\"id.1\",\"pass\":\"x\"}}\n");
        const auto numeric_reply = read_line_required(id_client);
        JsonDoc doc(numeric_reply);
        MP_CHECK(test, yyjson_is_raw(jfield(doc.root(), "id")));
        MP_EQ_STRING(test, numeric_reply,
                     "{\"id\":5,\"jsonrpc\":\"2.0\",\"method\":\"login\",\"result\":\"ok\",\"error\":null}");
        id_client.send_all("{\"id\":\"5\",\"method\":\"getjobtemplate\"}\n");
        const auto string_reply = read_line_required(id_client);
        JsonDoc string_doc(string_reply);
        MP_CHECK(test, yyjson_is_str(jfield(string_doc.root(), "id")));
        MP_CHECK(test, jstring(string_doc.root(), "id") == std::optional<std::string>{"5"});
    }

    harness.stop();
    const auto metrics = harness.metrics();
    MP_EQ(test, metrics.accepted_shares, 1u);
    MP_EQ(test, metrics.duplicate_submissions, 1u);
    MP_EQ(test, metrics.rejected_shares, 3u);
    MP_EQ(test, metrics.candidate_discoveries, 1u);
    MP_EQ(test, metrics.candidate_verified, 1u);
    MP_EQ(test, metrics.candidate_constructed, 1u);
    MP_EQ(test, metrics.mock_sink_admissions, 1u);
    MP_EQ(test, metrics.stale_job_pushes_dropped, 0u);
}

void test_half_close_submit_completion(mp_test::Runner& test,
                                        const FixtureData& fixture) {
    ServerConfig config;
    config.mock_mode = true;
    config.nonce_epoch = 0;
    config.nonce_first_sequence = 176515;
    config.job_ttl_ms = 0;
    config.log_level = LogLevel::off;
    ServerHarness harness(config);
    harness.set_initial_publication(fixture_publication(fixture, "fixture-halfsubmit"));
    harness.start();
    TcpClient client = harness.connect_client();
    const auto job_line = login_and_get_job(client, "halfsubmit.1");
    const auto job = parse_job_result(job_line);
    client.send_all(submit_request("3", job.height, job.wire_id_json,
                                   fixture.nonce, fixture.proof));
    client.half_close_write();
    const auto response = read_line_required(client);
    {
        JsonDoc doc(response);
        MP_CHECK(test, jstring(doc.root(), "result") == std::optional<std::string>{"ok"});
    }
    MP_CHECK(test, client.wait_eof(1500));
    harness.stop();
    const auto metrics = harness.metrics();
    MP_EQ(test, metrics.accepted_shares, 1u);
    MP_EQ(test, metrics.mock_sink_admissions, 1u);
    MP_EQ(test, metrics.connections_active, 0u);
    MP_EQ(test, metrics.authenticated_sessions, 0u);
}

void test_low_difficulty_and_clamps(mp_test::Runner& test, const FixtureData& fixture) {
    // Insufficient difficulty: network difficulty 3, fixed login difficulty 3,
    // historical proof only meets difficulty 2 -> -32501 low diff, no candidate.
    {
        ServerConfig config;
        config.mock_mode = true;
        config.nonce_epoch = 0;
        config.nonce_first_sequence = 176515;
        config.job_ttl_ms = 0;
        config.log_level = LogLevel::off;
        ServerHarness harness(config);
        harness.set_initial_publication(fixture_publication(
            fixture, "fixture-net3", UInt128::from_u64(3)));
        harness.start();
        TcpClient client = harness.connect_client();
        const auto job_line = login_and_get_job(client, "worker.3");
        const auto job = parse_job_result(job_line);
        MP_CHECK(test, job.difficulty == UInt128::from_u64(3));
        MP_CHECK(test, job.pre_pow == fixture.hashing_blob);
        client.send_all(submit_request("3", job.height, job.wire_id_json,
                                       fixture.nonce, fixture.proof));
        JsonDoc doc(read_line_required(client));
        MP_CHECK(test, jerror_code(doc.root()) == std::optional<std::int64_t>{-32501});
        MP_CHECK(test, jerror_message(doc.root()) ==
                           std::optional<std::string>{"low diff"});
        MP_EQ(test, harness.sink().admitted_count(), 0u);
        harness.stop();
        const auto metrics = harness.metrics();
        MP_EQ(test, metrics.accepted_shares, 0u);
        MP_EQ(test, metrics.rejected_shares, 1u);
        MP_EQ(test, metrics.candidate_discoveries, 0u);
    }
    // Network-target clamp: login fixed difficulty 100 on network difficulty 2
    // advertises 2 exactly (never exceeds network difficulty).
    {
        ServerConfig config;
        config.mock_mode = true;
        config.nonce_epoch = 0;
        config.nonce_first_sequence = 176515;
        config.job_ttl_ms = 0;
        config.log_level = LogLevel::off;
        ServerHarness harness(config);
        harness.set_initial_publication(fixture_publication(fixture, "fixture-net2"));
        harness.start();
        TcpClient client = harness.connect_client();
        const auto job = parse_job_result(login_and_get_job(client, "worker.100"));
        MP_CHECK(test, job.difficulty == UInt128::from_u64(2));
        client.send_all(submit_request("3", job.height, job.wire_id_json,
                                       fixture.nonce, fixture.proof));
        JsonDoc doc(read_line_required(client));
        MP_CHECK(test, jstring(doc.root(), "result") == std::optional<std::string>{"ok"});
        harness.stop();
        MP_EQ(test, harness.sink().admitted_count(), 1u);
    }
    // Exact difficulty above 2^53 and 2^64; no floating-point loss.
    {
        ServerConfig config;
        config.mock_mode = true;
        config.nonce_epoch = 0;
        config.nonce_first_sequence = 176515;
        config.job_ttl_ms = 0;
        config.log_level = LogLevel::off;
        const UInt128 max128{{0xffffffffu, 0xffffffffu, 0xffffffffu, 0xffffffffu}};
        ServerHarness harness(config);
        harness.set_initial_publication(fixture_publication(
            fixture, "fixture-netmax", max128));
        harness.start();
        const std::string login = "worker.18446744073709551617"; // 2^64 + 1
        TcpClient client = harness.connect_client();
        const auto job_line = login_and_get_job(client, login);
        const auto job = parse_job_result(job_line);
        MP_EQ_STRING(test, format_uint128_decimal(job.difficulty), "18446744073709551617");
        MP_CHECK(test, job_line.find("\"difficulty\":18446744073709551617,") !=
                           std::string::npos);

        TcpClient client2 = harness.connect_client();
        const auto job_line2 = login_and_get_job(client2, "worker.9007199254740993");
        const auto job2 = parse_job_result(job_line2);
        MP_EQ_STRING(test, format_uint128_decimal(job2.difficulty), "9007199254740993");
        MP_CHECK(test, job_line2.find("\"difficulty\":9007199254740993,") !=
                           std::string::npos);
        // Max-128 fixed difficulty clamps to network max-128 exactly.
        TcpClient client3 = harness.connect_client();
        const auto job3 = parse_job_result(login_and_get_job(
            client3, "worker.340282366920938463463374607431768211455"));
        MP_EQ_STRING(test, format_uint128_decimal(job3.difficulty),
                     "340282366920938463463374607431768211455");
        harness.stop();
    }
}

void test_login_and_getjob_errors(mp_test::Runner& test, const FixtureData& fixture) {
    ServerConfig config;
    config.mock_mode = true;
    config.nonce_epoch = 0;
    config.nonce_first_sequence = 176515;
    config.job_ttl_ms = 0;
    config.log_level = LogLevel::off;
    ServerHarness harness(config);
    harness.set_initial_publication(fixture_publication(fixture, "fixture-errors"));
    harness.start();
    TcpClient client = harness.connect_client();

    // Unauthenticated operations rejected explicitly.
    client.send_all(job_request("10"));
    {
        JsonDoc doc(read_line_required(client));
        MP_CHECK(test, jerror_code(doc.root()) == std::optional<std::int64_t>{-32505});
        MP_CHECK(test, jstring(doc.root(), "method") ==
                           std::optional<std::string>{"getjobtemplate"});
    }
    client.send_all(submit_request("11", 16276122, "\"1\"", 1, ProofEdges{}));
    {
        JsonDoc doc(read_line_required(client));
        MP_CHECK(test, jerror_code(doc.root()) == std::optional<std::int64_t>{-32505});
    }

    // Invalid login suffix rejected by strict parser with generic correlated error.
    client.send_all(login_request("12", "worker.0"));
    {
        auto line = read_line_required(client);
        JsonDoc doc(line);
        MP_CHECK(test, jnull(doc.root(), "id"));
        MP_CHECK(test, jerror_code(doc.root()) == std::optional<std::int64_t>{-32700});
        MP_CHECK(test, doc.root() != nullptr);
    }
    client.send_all(login_request("13", "worker.-5"));
    {
        auto line = read_line_required(client);
        JsonDoc doc(line);
        MP_CHECK(test, jerror_code(doc.root()) == std::optional<std::int64_t>{-32700});
    }
    // Valid login and defined repeated-login rejection.
    client.send_all(login_request("14", "worker.1"));
    {
        JsonDoc doc(read_line_required(client));
        MP_CHECK(test, jstring(doc.root(), "result") == std::optional<std::string>{"ok"});
    }
    client.send_all(login_request("15", "worker.1"));
    {
        JsonDoc doc(read_line_required(client));
        MP_CHECK(test, jerror_code(doc.root()) == std::optional<std::int64_t>{-32504});
        MP_CHECK(test, jerror_message(doc.root()) ==
                           std::optional<std::string>{"already authenticated"});
    }
    harness.stop();
    const auto metrics = harness.metrics();
    MP_EQ(test, metrics.login_ok, 1u);
    MP_EQ(test, metrics.login_rejected, 1u);
    MP_EQ(test, metrics.protocol_errors, 2u);
}

void test_broadcast_shared_encoding_and_identity(mp_test::Runner& test,
                                                 const FixtureData& fixture) {
    ServerConfig config;
    config.mock_mode = true;
    config.nonce_epoch = 0;
    config.nonce_first_sequence = 176515;
    config.auth_timeout_ms = 5000;
    config.idle_timeout_ms = 10000;
    config.job_ttl_ms = 0;
    config.log_level = LogLevel::off;
    config.max_connections = 16;
    config.max_authenticated_sessions = 16;
    config.max_history = 256;
    ServerHarness harness(config);
    harness.set_initial_publication(fixture_publication(fixture, "fanout-0"));
    harness.start();
    const auto parsed = parse_block_template(fixture.block);
    MP_CHECK(test, bool(parsed));
    if (!parsed) return;
    const Bytes prefix(fixture.hashing_blob.begin(), fixture.hashing_blob.end() - 8);
    constexpr int kClients = 8;
    std::vector<TcpClient> clients;
    std::vector<JobWire> initial_jobs;
    for (int i = 0; i < kClients; ++i) {
        clients.push_back(harness.connect_client());
        const auto line = login_and_get_job(
            clients.back(), "fanout" + std::to_string(i) + ".1");
        initial_jobs.push_back(parse_job_result(line));
    }
    std::set<std::string> all_ids;
    std::set<Bytes> all_pre_pow;
    for (const auto& job : initial_jobs) {
        all_ids.insert(job.wire_id_text);
        all_pre_pow.insert(job.pre_pow);
    }
    std::vector<JobWire> previous = initial_jobs;
    for (int p = 1; p <= 2; ++p) {
        MP_CHECK(test, harness.source().publish(
            fixture_publication(fixture, "fanout-" + std::to_string(p))));
        std::vector<JobWire> current;
        current.reserve(kClients);
        for (int i = 0; i < kClients; ++i) {
            const auto line = read_line_required(clients[static_cast<std::size_t>(i)], 2000);
            MP_CHECK(test, line.rfind("{\"id\":\"Stratum\",\"jsonrpc\":\"2.0\","
                                       "\"method\":\"getjobtemplate\",\"result\":{",
                                      0) == 0);
            {
                JsonDoc push_doc(line);
                MP_CHECK(test, push_doc.root() != nullptr);
                MP_EQ_STRING(test, jstring(push_doc.root(), "id").value_or(""),
                             "Stratum");
                MP_EQ_STRING(test, jstring(push_doc.root(), "method").value_or(""),
                             "getjobtemplate");
                MP_CHECK(test, jnull(push_doc.root(), "error"));
                MP_CHECK(test, jfield(push_doc.root(), "result") != nullptr);
            }
            const auto job = parse_job_result(line);
            MP_EQ(test, job.height, parsed.value.coinbase_height);
            MP_CHECK(test, job.difficulty == UInt128::from_u64(1));
            MP_EQ(test, job.pre_pow.size(), fixture.hashing_blob.size());
            MP_CHECK(test, std::equal(prefix.begin(), prefix.end(), job.pre_pow.begin()));
            MP_CHECK(test, all_ids.insert(job.wire_id_text).second);
            MP_CHECK(test, all_pre_pow.insert(job.pre_pow).second);
            const auto previous_id = parse_uint64_decimal(
                previous[static_cast<std::size_t>(i)].wire_id_text);
            const auto current_id = parse_uint64_decimal(job.wire_id_text);
            MP_CHECK(test, previous_id && current_id && current_id.value > previous_id.value);
            current.push_back(job);
        }
        previous = std::move(current);
    }
    // Repeated getjobtemplate returns the exact active identity and pre_pow
    // (duplicate reuse) without allocating a new job or nonce.
    clients[0].send_all(job_request("repeat"));
    const auto repeated = parse_job_result(read_line_required(clients[0]));
    MP_EQ_STRING(test, repeated.wire_id_text, previous[0].wire_id_text);
    MP_CHECK(test, repeated.pre_pow == previous[0].pre_pow);
    harness.stop();
    const auto metrics = harness.metrics();
    MP_EQ(test, metrics.job_broadcasts,
          static_cast<std::uint64_t>(kClients * 2));
    MP_EQ(test, metrics.jobs_issued,
          static_cast<std::uint64_t>(kClients * 3));
}

} // namespace

int main(int argc, char** argv) {
    mp_test::Runner test("mp-server-wire-tests");
    try {
        if (argc < 4) throw std::invalid_argument("expected fixture txt/block and reject jsonl");
        const auto fixture = load_fixture(argv[1], argv[2]);
        test_historical_wire_positive(test, fixture, argv[3]);
        test_half_close_submit_completion(test, fixture);
        test_low_difficulty_and_clamps(test, fixture);
        test_login_and_getjob_errors(test, fixture);
        test_broadcast_shared_encoding_and_identity(test, fixture);
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << error.what() << '\n';
        return 1;
    }
    return test.finish();
}
