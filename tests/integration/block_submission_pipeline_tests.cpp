// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Swap MicroPool contributors
#include "block_submission_test_support.hpp"
#include "daemon_test_support.hpp"
#include "test_support.hpp"

#include "tst/micropool/block_submission.hpp"
#include "tst/micropool/daemon_bridge.hpp"
#include "tst/micropool/mock_chain.hpp"
#include "tst/micropool/protocol.hpp"
#include "tst/micropool/server.hpp"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <iostream>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

using namespace tst::micropool;
using namespace mp_daemon_test;
using namespace mp_server_test;
using namespace mp_block_test;

namespace {

ServerConfig base_server_config(const Hash32& expected_hash) {
    ServerConfig config;
    config.mock_mode = true;
    config.mock_rpc_host = "127.0.0.1";
    config.mock_rpc_wallet_address = "mock-wallet-address";
    config.mock_submit_blocks = true;
    config.volatile_mock_submission = !config.persistence_enabled;
    config.mock_submission_expected_block_hash = encode_hex(
        std::span<const std::uint8_t>(expected_hash.data(), expected_hash.size()));
    config.nonce_epoch = 0;
    config.nonce_first_sequence = 176515;
    config.auth_timeout_ms = 5000;
    config.idle_timeout_ms = 30000;
    config.job_ttl_ms = 0;
    config.template_ttl_ms = 0;
    config.log_level = LogLevel::info;
    config.max_connections = 16;
    config.max_authenticated_sessions = 16;
    config.max_history = 64;
    config.tip_poll_interval_ms = 20;
    config.template_poll_interval_ms = 20;
    config.rpc_timeout_ms = 120;
    config.rpc_connect_timeout_ms = 50;
    config.status_stale_ms = 1200;
    config.template_freshness_ms = 5000;
    config.outage_invalidate_ms = 1500;
    // MP-008B: this test uses timestamp-only variants as 'a different
    // template', so it pins the refresh tolerance to 0 (MP-004 behaviour).
    config.template_timestamp_tolerance_ms = 0;
    // MP-008D1: also disable timestamp-refresh predecessor credit so the old
    // job intentionally remains stale in these submission tests.
    config.timestamp_refresh_grace_ms = 0;
    config.retry_initial_ms = 10;
    config.retry_max_ms = 80;
    config.reconciliation_interval_ms = 30;
    config.eligibility_retry_ms = 30;
    config.submission_owner_deadline_ms = 500;
    config.max_pending_template_bytes = 8 * 1024 * 1024;
    return config;
}

DaemonBridgeConfig bridge_config_from(const ServerConfig& c) {
    DaemonBridgeConfig bridge;
    bridge.host = c.mock_rpc_host;
    bridge.port = c.mock_rpc_port;
    bridge.wallet_address = c.mock_rpc_wallet_address;
    bridge.tip_poll_interval_ms = c.tip_poll_interval_ms;
    bridge.template_poll_interval_ms = c.template_poll_interval_ms;
    bridge.request_timeout_ms = c.rpc_timeout_ms;
    bridge.connect_timeout_ms = c.rpc_connect_timeout_ms;
    bridge.status_stale_ms = c.status_stale_ms;
    bridge.template_freshness_ms = c.template_freshness_ms;
    bridge.outage_invalidate_ms = c.outage_invalidate_ms;
    bridge.template_timestamp_tolerance_ms = c.template_timestamp_tolerance_ms;
    bridge.retry_initial_ms = c.retry_initial_ms;
    bridge.retry_max_ms = c.retry_max_ms;
    bridge.max_rpc_response_bytes = c.max_rpc_response_bytes;
    bridge.max_json_arena_bytes = c.max_json_arena_bytes;
    bridge.max_http_header_bytes = c.max_http_header_bytes;
    bridge.max_http_header_lines = c.max_http_header_lines;
    bridge.max_http_header_line_bytes = c.max_http_header_line_bytes;
    bridge.max_pending_events = c.max_pending_bridge_events;
    bridge.max_pending_template_bytes = c.max_pending_template_bytes;
    return bridge;
}

class SubmitServerHarness {
public:
    SubmitServerHarness(ServerConfig config, ServerTestHooks hooks = {})
        : config_(std::move(config)), hooks_(std::move(hooks)) {}

    ~SubmitServerHarness() { stop(); }

    void start() {
        source_ = std::make_unique<DaemonTemplateSource>(bridge_config_from(config_));
        sink_ = new MockCandidateSink(config_.max_candidate_sink_capacity);
        std::unique_ptr<CandidateSink> sink_owner(sink_);
        server_ = std::make_unique<Server>(
            config_, std::move(source_), std::move(sink_owner),
            [this](LogLevel level, std::string_view line) {
                std::lock_guard<std::mutex> lock(log_mutex_);
                logs_.push_back(LogEntry{level, std::string(line)});
            },
            ServerMonotonicClock{}, hooks_);
        std::string error;
        if (!server_->start(error))
            throw std::runtime_error("server start failed: " + error);
        port_ = server_->bound_port();
        thread_ = std::thread([this] { server_->run(); });
    }

    void stop() {
        if (server_) server_->request_stop();
        if (thread_.joinable()) thread_.join();
    }

    TcpClient connect_client() {
        TcpClient client;
        if (!client.connect(port_, 1500))
            throw std::runtime_error("client connect failed");
        return client;
    }

    bool wait_for_log(std::string_view needle, int timeout_ms = 5000) {
        const auto deadline = std::chrono::steady_clock::now() +
                              std::chrono::milliseconds(timeout_ms);
        while (std::chrono::steady_clock::now() < deadline) {
            {
                std::lock_guard<std::mutex> lock(log_mutex_);
                for (const auto& entry : logs_) {
                    if (entry.line.find(needle) != std::string::npos) return true;
                }
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        return false;
    }

    bool has_log(std::string_view needle) const {
        std::lock_guard<std::mutex> lock(log_mutex_);
        for (const auto& entry : logs_) {
            if (entry.line.find(needle) != std::string::npos) return true;
        }
        return false;
    }

    template <typename Predicate>
    bool wait_until(Predicate&& predicate, int timeout_ms = 4000) {
        const auto deadline = std::chrono::steady_clock::now() +
                              std::chrono::milliseconds(timeout_ms);
        while (std::chrono::steady_clock::now() < deadline) {
            if (predicate()) return true;
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        return predicate();
    }

    Server& server() { return *server_; }
    ServerMetrics metrics() { return server_->metrics(); }
    BlockLifecycleMetrics lifecycle() { return server_->block_lifecycle_metrics(); }
    std::string lifecycle_json() { return server_->block_lifecycle_metrics_json(); }
    std::vector<CandidateSnapshot> snapshots() {
        return server_->block_candidate_snapshots();
    }
    std::size_t count_log(std::string_view needle) const {
        std::lock_guard<std::mutex> lock(log_mutex_);
        std::size_t count = 0;
        for (const auto& entry : logs_) {
            if (entry.line.find(needle) != std::string::npos) ++count;
        }
        return count;
    }

    bool wait_for_log_count(std::string_view needle, std::size_t count,
                            int timeout_ms = 5000) {
        return wait_until([&] { return count_log(needle) >= count; }, timeout_ms);
    }
    std::uint32_t port() const { return port_; }

private:
    struct LogEntry {
        LogLevel level;
        std::string line;
    };
    ServerConfig config_;
    ServerTestHooks hooks_;
    std::unique_ptr<DaemonTemplateSource> source_;
    MockCandidateSink* sink_ = nullptr;
    std::unique_ptr<Server> server_;
    std::thread thread_;
    std::uint16_t port_ = 0;
    mutable std::mutex log_mutex_;
    std::vector<LogEntry> logs_;
};

struct JobWire {
    std::string id;
    std::uint64_t height = 0;
    Bytes pre_pow;
};

JobWire parse_job(const std::string& line) {
    JsonDoc doc(line);
    auto* result = jfield(doc.root(), "result");
    if (!result || !yyjson_is_obj(result))
        throw std::runtime_error("missing job result: " + line);
    JobWire job;
    auto* id = jfield(result, "job_id");
    if (!id) throw std::runtime_error("missing job_id");
    if (yyjson_is_str(id))
        job.id.assign(yyjson_get_str(id), yyjson_get_len(id));
    else
        job.id.assign(yyjson_get_raw(id), yyjson_get_len(id));
    const auto height = juint(result, "height");
    if (!height) throw std::runtime_error("missing height");
    job.height = *height;
    const auto pre = jstring(result, "pre_pow");
    if (!pre) throw std::runtime_error("missing pre_pow");
    const auto decoded = decode_hex(*pre, max_pre_pow_bytes);
    if (!decoded) throw std::runtime_error("bad pre_pow");
    job.pre_pow = *decoded;
    return job;
}

void login(TcpClient& client, const std::string& label) {
    client.send_all(login_request("login-1", label));
    JsonDoc doc(read_line_required(client));
    if (jstring(doc.root(), "result") != std::optional<std::string>{"ok"})
        throw std::runtime_error("login failed");
}

JobWire request_job(TcpClient& client, const std::string& id = "job-1") {
    client.send_all(job_request(id));
    const auto line = [] (TcpClient& c, const std::string& want) {
        const auto deadline = std::chrono::steady_clock::now() +
                              std::chrono::milliseconds(4000);
        while (true) {
            const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(
                deadline - std::chrono::steady_clock::now()).count();
            if (remaining <= 0) throw std::runtime_error("timeout waiting for job");
            const auto text = read_line_required(c, static_cast<int>(remaining));
            JsonDoc doc(text);
            if (jstring(doc.root(), "id") == std::optional<std::string>{want})
                return text;
        }
    }(client, id);
    return parse_job(line);
}

std::string read_correlated_line(TcpClient& client, const std::string& id,
                                 int timeout_ms = 4000) {
    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::milliseconds(timeout_ms);
    while (true) {
        const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(
            deadline - std::chrono::steady_clock::now()).count();
        if (remaining <= 0) throw std::runtime_error("timeout waiting for response");
        const auto line = read_line_required(client, static_cast<int>(remaining));
        JsonDoc doc(line);
        const auto response_id = jstring(doc.root(), "id");
        if (response_id == std::optional<std::string>{id}) return line;
        if (response_id == std::optional<std::string>{"Stratum"}) continue;
    }
}

std::string submit_and_get_line(TcpClient& client, const std::string& id,
                                std::uint64_t height, const std::string& job_id,
                                std::uint32_t nonce, const ProofEdges& proof) {
    client.send_all(submit_request(id, height, "\"" + job_id + "\"", nonce, proof));
    return read_correlated_line(client, id);
}

void expect_submit_ok(TcpClient& client, const std::string& id, std::uint64_t height,
                      const std::string& job_id, std::uint32_t nonce,
                      const ProofEdges& proof) {
    const auto line = submit_and_get_line(client, id, height, job_id, nonce, proof);
    JsonDoc doc(line);
    if (jstring(doc.root(), "result") != std::optional<std::string>{"ok"} ||
        !jnull(doc.root(), "error"))
        throw std::runtime_error("expected ok submit, got: " + line);
}

void expect_submit_result(TcpClient& client, const std::string& id,
                          std::uint64_t height, const std::string& job_id,
                          std::uint32_t nonce, const ProofEdges& proof,
                          std::string_view expected) {
    const auto line = submit_and_get_line(client, id, height, job_id, nonce, proof);
    JsonDoc doc(line);
    if (jstring(doc.root(), "result") != std::optional<std::string>{std::string(expected)})
        throw std::runtime_error("unexpected submit result: " + line);
}


std::uint64_t fixture_height(const FixtureData& fixture) {
    const auto parsed = parse_block_template(fixture.block);
    if (!parsed) throw std::runtime_error("fixture parse failed");
    return parsed.value.coinbase_height;
}

void test_normal_end_to_end_qualification(mp_test::Runner& test,
                                          const FixtureData& fixture) {
    const auto chain_template = make_template_fixture(fixture);
    auto node = std::make_shared<MockChainRpcNode>(chain_template);
    const auto expected = compute_canonical_block_hash(fixture.hashing_blob);
    auto rpc = std::make_unique<MockSwapRpcServer>(
        [node](const MockRpcRequest& req) { return node->handle(req); });
    ServerConfig server_config = base_server_config(expected);
    server_config.mock_rpc_port = rpc->port();
    SubmitServerHarness harness(server_config);
    harness.start();
    MP_CHECK(test, harness.wait_for_log("template_published"));
    TcpClient client = harness.connect_client();
    login(client, "mp005-e2e.1");
    const JobWire job = request_job(client);
    MP_EQ(test, job.height, fixture_height(fixture));
    MP_CHECK(test, job.pre_pow == fixture.hashing_blob);
    expect_submit_ok(client, "s1", job.height, job.id, fixture.nonce, fixture.proof);
    MP_CHECK(test, harness.wait_for_log("daemon_accepted"));
    auto ledger = node->submit_ledger();
    MP_EQ(test, ledger.size(), 1u);
    if (!ledger.empty()) {
        MP_EQ_STRING(test, ledger[0].outcome, "accepted");
        MP_EQ(test, ledger[0].block_hash_hex,
              encode_hex(std::span<const std::uint8_t>(expected.data(), expected.size())));
    }
    MP_EQ(test, node->submit_requests(), 1u);
    MP_EQ(test, node->chain_height(), fixture_height(fixture) + 1);
    MP_CHECK(test, node->chain_view().is_canonical(expected, fixture_height(fixture)));
    // Repeat miner submission must not trigger an ordinary duplicate share
    // credit or a second daemon submission.
    {
        const auto line = submit_and_get_line(client, "s2", job.height, job.id,
                                              fixture.nonce, fixture.proof);
        JsonDoc doc(line);
        const auto result = jstring(doc.root(), "result");
        const auto error_code = jerror_code(doc.root());
        MP_CHECK(test, result == std::optional<std::string>{"duplicate"} ||
                           result == std::optional<std::string>{"stale"} ||
                           error_code == std::optional<std::int64_t>{-32503});
    }
    MP_CHECK(test, harness.wait_for_log("block_confirmed"));
    MP_EQ(test, node->submit_requests(), 1u);
    // Advance synthetic mock blocks to exact coinbase unlock height.
    node->advance_synthetic(59, 7);
    MP_CHECK(test, harness.wait_for_log("block_matured"));
    harness.stop();
    const auto metrics = harness.metrics();
    const auto lifecycle = harness.lifecycle();
    MP_EQ(test, metrics.accepted_shares, 1u);
    MP_CHECK(test, lifecycle.cumulative.candidates_discovered >= 1u);
    MP_EQ(test, lifecycle.cumulative.candidates_verified, 1u);
    MP_EQ(test, lifecycle.cumulative.candidates_constructed, 1u);
    MP_EQ(test, lifecycle.cumulative.candidates_admitted, 1u);
    MP_EQ(test, lifecycle.cumulative.submission_attempts, 1u);
    MP_EQ(test, lifecycle.cumulative.daemon_accepted, 1u);
    MP_EQ(test, lifecycle.cumulative.confirmed_blocks, 1u);
    MP_EQ(test, lifecycle.cumulative.matured_blocks, 1u);
    MP_EQ(test, lifecycle.current.matured, 1u);
    const auto snaps = harness.snapshots();
    MP_EQ(test, snaps.size(), 1u);
    if (!snaps.empty()) {
        MP_CHECK(test, snaps[0].block_hash == expected);
        MP_CHECK(test, snaps[0].state == BlockState::matured);
        MP_EQ(test, snaps[0].confirmations, 60u);
        MP_CHECK(test, snaps[0].canonical && snaps[0].matured);
        MP_CHECK(test, !snaps[0].evidence.empty());
    }
    const std::string json = harness.lifecycle_json();
    MP_CHECK(test, json.find("\"measurement\":\"mock_block_lifecycle\"") != std::string::npos);
    MP_CHECK(test, json.find("\"mock\":true") != std::string::npos);
    MP_CHECK(test, json.find("\"matured_blocks\":1") != std::string::npos);
    MP_CHECK(test, json.find("\"submission_attempts\":1") != std::string::npos);
    MP_CHECK(test, json.find("\"storage_saturated\":0") != std::string::npos);
    rpc->stop();
    rpc.reset();
}

void test_lost_acknowledgment_reconciliation(mp_test::Runner& test,
                                             const FixtureData& fixture) {
    auto node = std::make_shared<MockChainRpcNode>(make_template_fixture(fixture));
    node->set_mode("lost_ack");
    const auto expected = compute_canonical_block_hash(fixture.hashing_blob);
    auto rpc = std::make_unique<MockSwapRpcServer>(
        [node](const MockRpcRequest& req) { return node->handle(req); });
    ServerConfig server_config = base_server_config(expected);
    server_config.mock_rpc_port = rpc->port();
    SubmitServerHarness harness(server_config);
    harness.start();
    MP_CHECK(test, harness.wait_for_log("template_published"));
    TcpClient client = harness.connect_client();
    login(client, "mp005-lost.1");
    const JobWire job = request_job(client);
    expect_submit_ok(client, "s1", job.height, job.id, fixture.nonce, fixture.proof);
    MP_CHECK(test, harness.wait_for_log("submission_outcome_unknown"));
    MP_CHECK(test, harness.wait_for_log("block_confirmed"));
    node->advance_synthetic(59, 9);
    MP_CHECK(test, harness.wait_for_log("block_matured"));
    harness.stop();
    const auto metrics = harness.metrics();
    const auto lifecycle = harness.lifecycle();
    MP_EQ(test, metrics.accepted_shares, 1u);
    MP_EQ(test, lifecycle.cumulative.submission_attempts, 1u);
    MP_EQ(test, lifecycle.cumulative.unknown_outcomes, 1u);
    MP_EQ(test, lifecycle.cumulative.daemon_accepted, 0u);
    MP_EQ(test, lifecycle.cumulative.confirmed_blocks, 1u);
    MP_EQ(test, lifecycle.cumulative.matured_blocks, 1u);
    MP_EQ(test, node->submit_requests(), 1u);
    auto ledger = node->submit_ledger();
    MP_EQ(test, ledger.size(), 1u);
    if (!ledger.empty()) MP_EQ_STRING(test, ledger[0].outcome, "accepted");
    rpc->stop();
    rpc.reset();
}

void test_duplicate_and_same_parent_superseded(mp_test::Runner& test,
                                               const FixtureData& fixture) {
    auto node = std::make_shared<MockChainRpcNode>(make_template_fixture(fixture));
    const auto expected = compute_canonical_block_hash(fixture.hashing_blob);
    auto rpc = std::make_unique<MockSwapRpcServer>(
        [node](const MockRpcRequest& req) { return node->handle(req); });
    ServerConfig server_config = base_server_config(expected);
    server_config.mock_rpc_port = rpc->port();
    SubmitServerHarness harness(server_config);
    harness.start();
    MP_CHECK(test, harness.wait_for_log("template_published"));
    TcpClient client = harness.connect_client();
    login(client, "mp005-dup.1");
    const JobWire old_job = request_job(client);
    const auto same_parent = make_same_parent_variant(
        make_template_fixture(fixture), 1);
    node->set_bridge_template(same_parent);
    MP_CHECK(test, harness.wait_for_log("same_parent_new_template", 5000));
    expect_submit_result(client, "s1", old_job.height, old_job.id,
                         fixture.nonce, fixture.proof, "stale");
    MP_CHECK(test, harness.wait_for_log("daemon_accepted"));
    MP_CHECK(test, harness.wait_for_log("block_confirmed"));
    // Replay the same stale candidate through another stale receipt: no
    // second submission attempt and still no ordinary share credit.
    expect_submit_result(client, "s2", old_job.height, old_job.id,
                         fixture.nonce, fixture.proof, "stale");
    std::this_thread::sleep_for(std::chrono::milliseconds(120));
    harness.stop();
    const auto metrics = harness.metrics();
    const auto lifecycle = harness.lifecycle();
    MP_EQ(test, metrics.accepted_shares, 0u);
    MP_CHECK(test, metrics.stale_shares >= 1u);
    MP_EQ(test, lifecycle.cumulative.submission_attempts, 1u);
    MP_CHECK(test, lifecycle.cumulative.duplicate_candidates >= 1u);
    MP_EQ(test, node->submit_requests(), 1u);
    MP_EQ(test, node->chain_height(), fixture_height(fixture) + 1);
    auto ledger = node->submit_ledger();
    MP_EQ(test, ledger.size(), 1u);
    if (!ledger.empty()) {
        MP_EQ_STRING(test, ledger[0].outcome, "accepted");
    }
    rpc->stop();
    rpc.reset();
}

void test_parent_invalidation_between_verification_and_submission(
    mp_test::Runner& test, const FixtureData& fixture) {
    auto node = std::make_shared<MockChainRpcNode>(make_template_fixture(fixture));
    const auto expected = compute_canonical_block_hash(fixture.hashing_blob);
    auto rpc = std::make_unique<MockSwapRpcServer>(
        [node](const MockRpcRequest& req) { return node->handle(req); });
    ServerConfig server_config = base_server_config(expected);
    server_config.mock_rpc_port = rpc->port();
    std::atomic<bool> allow_submission{false};
    ServerTestHooks hooks;
    hooks.allow_submission_scheduling = [&allow_submission] {
        return allow_submission.load();
    };
    SubmitServerHarness harness(server_config, hooks);
    harness.start();
    MP_CHECK(test, harness.wait_for_log("template_published"));
    TcpClient client = harness.connect_client();
    login(client, "mp005-parent.1");
    const JobWire job = request_job(client);
    expect_submit_ok(client, "s1", job.height, job.id, fixture.nonce, fixture.proof);
    MP_CHECK(test, harness.wait_for_log("candidate_admitted"));
    MP_EQ(test, node->submit_requests(), 0u);
    // Parent changes before submission is allowed: same-height new top hash,
    // ancestry verified by the bridge, replacement template published.
    const auto parent_variant = make_parent_variant(
        make_template_fixture(fixture), 0x5a);
    node->set_bridge_template(parent_variant);
    node->set_tip(fixture_height(fixture), parent_variant.prev_hash_hex);
    MP_CHECK(test, harness.wait_for_log("same_height_parent_change", 6000));
    allow_submission.store(true);
    MP_CHECK(test, harness.wait_for_log("candidate_eligibility_failed", 5000));
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    harness.stop();
    const auto lifecycle = harness.lifecycle();
    MP_EQ(test, node->submit_requests(), 0u);
    MP_CHECK(test, lifecycle.cumulative.eligibility_failures >= 1u);
    MP_EQ(test, lifecycle.cumulative.submission_attempts, 0u);
    MP_EQ(test, lifecycle.cumulative.daemon_accepted, 0u);
    auto snaps = harness.snapshots();
    MP_EQ(test, snaps.size(), 1u);
    if (!snaps.empty()) {
        MP_CHECK(test, snaps[0].state == BlockState::awaiting_eligibility);
        MP_CHECK(test, snaps[0].eligibility_failed);
        MP_CHECK(test, snaps[0].last_eligibility_failure == "incompatible_parent");
    }
    rpc->stop();
    rpc.reset();
}

void test_daemon_outage_recovery_without_duplicate_submission(
    mp_test::Runner& test, const FixtureData& fixture) {
    auto node = std::make_shared<MockChainRpcNode>(make_template_fixture(fixture));
    const auto expected = compute_canonical_block_hash(fixture.hashing_blob);
    auto rpc = std::make_unique<MockSwapRpcServer>(
        [node](const MockRpcRequest& req) { return node->handle(req); });
    const auto rpc_port = rpc->port();
    ServerConfig server_config = base_server_config(expected);
    server_config.mock_rpc_port = rpc_port;
    std::atomic<bool> allow_submission{false};
    ServerTestHooks hooks;
    hooks.allow_submission_scheduling = [&allow_submission] {
        return allow_submission.load();
    };
    SubmitServerHarness harness(server_config, hooks);
    harness.start();
    MP_CHECK(test, harness.wait_for_log("template_published"));
    TcpClient client = harness.connect_client();
    login(client, "mp005-outage.1");
    const JobWire job = request_job(client);
    expect_submit_ok(client, "s1", job.height, job.id, fixture.nonce, fixture.proof);
    MP_CHECK(test, harness.wait_for_log("candidate_admitted"));
    // Daemon disappears before candidate submission is allowed.
    rpc->stop();
    rpc.reset();
    MP_CHECK(test, harness.wait_for_log("template_unavailable", 5000));
    allow_submission.store(true);
    MP_CHECK(test, harness.wait_for_log("candidate_eligibility_failed", 5000));
    MP_EQ(test, node->submit_requests(), 0u);
    // Daemon returns; subscribed work and candidate eligibility recover without
    // duplicate submission or lost candidate.
    auto restored_rpc = std::make_unique<MockSwapRpcServer>(
        [node](const MockRpcRequest& req) { return node->handle(req); }, rpc_port);
    MP_CHECK(test, harness.wait_for_log("template_published", 6000));
    MP_CHECK(test, harness.wait_for_log("daemon_accepted", 6000));
    MP_CHECK(test, harness.wait_for_log("block_confirmed", 6000));
    std::this_thread::sleep_for(std::chrono::milliseconds(150));
    harness.stop();
    const auto lifecycle = harness.lifecycle();
    MP_EQ(test, node->submit_requests(), 1u);
    MP_EQ(test, lifecycle.cumulative.submission_attempts, 1u);
    MP_EQ(test, lifecycle.cumulative.daemon_accepted, 1u);
    MP_EQ(test, lifecycle.cumulative.confirmed_blocks, 1u);
    restored_rpc->stop();
    restored_rpc.reset();
}

void test_reorganizations_and_matured_reorg(mp_test::Runner& test,
                                            const FixtureData& fixture) {
    auto node = std::make_shared<MockChainRpcNode>(make_template_fixture(fixture));
    const auto expected = compute_canonical_block_hash(fixture.hashing_blob);
    auto rpc = std::make_unique<MockSwapRpcServer>(
        [node](const MockRpcRequest& req) { return node->handle(req); });
    ServerConfig server_config = base_server_config(expected);
    server_config.mock_rpc_port = rpc->port();
    SubmitServerHarness harness(server_config);
    harness.start();
    MP_CHECK(test, harness.wait_for_log("template_published"));
    TcpClient client = harness.connect_client();
    login(client, "mp005-reorg.1");
    const JobWire job = request_job(client);
    expect_submit_ok(client, "s1", job.height, job.id, fixture.nonce, fixture.proof);
    MP_CHECK(test, harness.wait_for_log("block_confirmed"));
    const std::uint64_t height = fixture_height(fixture);
    Hash32 alt1{};
    alt1.fill(0x33);
    node->reorganize_from(height, {alt1});
    MP_CHECK(test, harness.wait_for_log("block_reorganized_out", 5000));
    MP_CHECK(test, node->restore_alternative(expected));
    MP_CHECK(test, harness.wait_for_log("block_canonical_restored", 5000));
    node->advance_synthetic(59, 11);
    MP_CHECK(test, harness.wait_for_log("block_matured", 5000));
    Hash32 alt2{};
    alt2.fill(0x44);
    node->reorganize_from(height, {alt2});
    MP_CHECK(test, harness.wait_for_log_count("block_reorganized_out", 2, 5000));
    harness.stop();
    const auto lifecycle = harness.lifecycle();
    MP_EQ(test, lifecycle.cumulative.submission_attempts, 1u);
    MP_CHECK(test, lifecycle.cumulative.confirmed_blocks >= 2u);
    MP_CHECK(test, lifecycle.cumulative.restored_blocks >= 1u);
    MP_CHECK(test, lifecycle.cumulative.matured_blocks >= 1u);
    MP_CHECK(test, lifecycle.cumulative.orphaned_blocks >= 2u);
    MP_CHECK(test, lifecycle.current.orphaned == 1u);
    rpc->stop();
    rpc.reset();
}

void test_shutdown_during_submission(mp_test::Runner& test,
                                     const FixtureData& fixture) {
    auto node = std::make_shared<MockChainRpcNode>(make_template_fixture(fixture));
    node->set_mode("delayed_accept");
    node->set_delay_ms(700);
    const auto expected = compute_canonical_block_hash(fixture.hashing_blob);
    auto rpc = std::make_unique<MockSwapRpcServer>(
        [node](const MockRpcRequest& req) { return node->handle(req); });
    ServerConfig server_config = base_server_config(expected);
    server_config.mock_rpc_port = rpc->port();
    server_config.rpc_timeout_ms = 1000;
    server_config.submission_owner_deadline_ms = 1500;
    SubmitServerHarness harness(server_config);
    harness.start();
    MP_CHECK(test, harness.wait_for_log("template_published"));
    TcpClient client = harness.connect_client();
    login(client, "mp005-shutdown.1");
    const JobWire job = request_job(client);
    expect_submit_ok(client, "s1", job.height, job.id, fixture.nonce, fixture.proof);
    MP_CHECK(test, harness.wait_for_log("submission_attempted"));
    MP_CHECK(test, harness.wait_until([&] { return node->submit_requests() >= 1u; }, 2000));
    harness.stop();
    const auto lifecycle = harness.lifecycle();
    MP_EQ(test, lifecycle.cumulative.submission_attempts, 1u);
    MP_EQ(test, lifecycle.cumulative.shutdown_inflight_unknown, 1u);
    MP_CHECK(test, lifecycle.cumulative.unknown_outcomes == 1u);
    auto snaps = harness.snapshots();
    MP_EQ(test, snaps.size(), 1u);
    if (!snaps.empty()) MP_CHECK(test, snaps[0].state == BlockState::unknown_outcome);
    MP_EQ(test, node->submit_requests(), 1u);
    rpc->stop();
    rpc.reset();
}

SubmissionRpcResult run_transport_submit(
    const FixtureData& fixture, MockSubmissionConfig config) {
    CandidateSetup setup(fixture);
    AuthorizedTransportRig rig(setup, std::move(config));
    if (rig.admit(1000) !=
        static_cast<unsigned>(CandidateLedgerStatus::admitted))
        throw std::runtime_error("authorized transport rig admit failed");
    rig.tick(1000, setup.chain);
    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::seconds(3);
    while (std::chrono::steady_clock::now() < deadline) {
        auto results = rig.drain_raw();
        if (!results.empty()) return results.front();
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    throw std::runtime_error("transport result timeout");
}

void test_transport_fault_injection_classes(mp_test::Runner& test,
                                            const FixtureData& fixture) {
    const auto expected = compute_canonical_block_hash(fixture.hashing_blob);
    const std::string block_hex = encode_hex(fixture.block);
    auto make_config = [&](std::uint16_t port) {
        MockSubmissionConfig config;
        config.mock_mode = true;
        config.host = "127.0.0.1";
        config.port = port;
        config.expected_block_hash_hex = encode_hex(
            std::span<const std::uint8_t>(expected.data(), expected.size()));
        config.request_timeout_ms = 80;
        config.connect_timeout_ms = 50;
        config.max_request_body_bytes = 4 * 1024 * 1024;
        config.clock = [] { return std::uint64_t{1000}; };
        return config;
    };
    struct Scenario {
        const char* mode;
        SubmissionTransportOutcome expected_outcome;
        bool chain_accepts;
    };
    const Scenario scenarios[] = {
        {"normal", SubmissionTransportOutcome::accepted, true},
        {"reject_consensus", SubmissionTransportOutcome::rejected, false},
        {"duplicate_response", SubmissionTransportOutcome::unknown, false},
        {"already_known_response", SubmissionTransportOutcome::unknown, false},
        {"unexpected_status", SubmissionTransportOutcome::unknown, false},
        {"unknown_rpc_error", SubmissionTransportOutcome::unknown, false},
        {"lost_ack", SubmissionTransportOutcome::unknown, true},
        {"reset_after_receipt", SubmissionTransportOutcome::unknown, true},
        {"wrong_id", SubmissionTransportOutcome::unknown, true},
        {"malformed_json", SubmissionTransportOutcome::unknown, true},
        {"malformed_http", SubmissionTransportOutcome::unknown, true},
        {"timeout", SubmissionTransportOutcome::unknown, true},
        {"delayed_accept", SubmissionTransportOutcome::accepted, true},
        {"alternative_chain", SubmissionTransportOutcome::accepted, false},
    };
    for (const auto& scenario : scenarios) {
        auto node = std::make_shared<MockChainRpcNode>(make_template_fixture(fixture));
        node->set_mode(scenario.mode);
        if (std::string_view(scenario.mode) == "delayed_accept") {
            node->set_delay_ms(20);
        } else if (std::string_view(scenario.mode) == "timeout") {
            node->set_delay_ms(350);
        }
        MockSwapRpcServer rpc([node](const MockRpcRequest& req) {
            return node->handle(req);
        });
        auto config = make_config(rpc.port());
        const auto result = run_transport_submit(fixture, config);
        MP_CHECK(test, result.submission_outcome == scenario.expected_outcome);
        MP_EQ(test, result.request_fully_sent, true);
        MP_EQ(test, node->submit_requests(), 1u);
        auto ledger = node->submit_ledger();
        MP_EQ(test, ledger.size(), 1u);
        if (scenario.chain_accepts) {
            MP_EQ(test, node->chain_height(), fixture_height(fixture) + 1);
            MP_CHECK(test, node->chain_view().is_canonical(
                               expected, fixture_height(fixture)));
        } else {
            MP_EQ(test, node->chain_height(), fixture_height(fixture));
        }
        if (std::string_view(scenario.mode) == "alternative_chain") {
            auto alt = node->chain_view().find_header_by_hash(expected);
            MP_CHECK(test, alt.found && alt.orphan_status);
        }
        if (std::string_view(scenario.mode) == "reject_consensus") {
            MP_EQ(test, result.rpc_error_code, static_cast<std::int64_t>(-7));
        }
        if (std::string_view(scenario.mode) == "unknown_rpc_error") {
            MP_EQ(test, result.rpc_error_code, static_cast<std::int64_t>(-5));
        }
        if (std::string_view(scenario.mode) == "duplicate_response") {
            MP_EQ_STRING(test, result.submit_status, "DUPLICATE");
        }
        if (std::string_view(scenario.mode) == "unexpected_status") {
            MP_EQ_STRING(test, result.submit_status, "UNEXPECTED");
        }
        if (std::string_view(scenario.mode) == "already_known_response") {
            MP_EQ_STRING(test, result.submit_status, "Already known");
        }
        const auto requests = rpc.requests();
        MP_EQ(test, requests.size(), 1u);
        if (!requests.empty()) {
            MP_CHECK(test, requests[0].method == "submitblock");
            MP_CHECK(test, requests[0].path == "/mock_submitblock");
            MP_CHECK(test, requests[0].body.find(
                "\"method\":\"submitblock\",\"params\":[\"" + block_hex +
                "\"]") != std::string::npos);
        }
    }
    // Partial request transmission: daemon never dispatches a complete
    // request; client must not classify it as accepted or rejected.
    {
        auto node = std::make_shared<MockChainRpcNode>(make_template_fixture(fixture));
        MockSwapRpcServer rpc([node](const MockRpcRequest& req) {
            return node->handle(req);
        });
        rpc.set_connection_fault(MockSwapRpcServer::ConnectionFault::partial_request_close);
        auto config = make_config(rpc.port());
        const auto result = run_transport_submit(fixture, config);
        MP_CHECK(test, result.submission_outcome == SubmissionTransportOutcome::unknown ||
                           result.submission_outcome ==
                               SubmissionTransportOutcome::not_submitted);
        MP_CHECK(test, rpc.partial_request_count() >= 1u);
        MP_EQ(test, node->submit_requests(), 0u);
        MP_EQ(test, node->chain_height(), fixture_height(fixture));
    }
    // Connection refused before any request bytes => definitely not submitted.
    {
        // Pick an ephemeral port, close its listener, then connect to it.
        std::uint16_t closed_port = 0;
        {
            MockSwapRpcServer probe([node = std::make_shared<MockChainRpcNode>(
                                         make_template_fixture(fixture))](
                                        const MockRpcRequest& req) {
                return node->handle(req);
            });
            closed_port = probe.port();
        }
        auto config = make_config(closed_port);
        const auto result = run_transport_submit(fixture, config);
        MP_CHECK(test, result.submission_outcome ==
                           SubmissionTransportOutcome::not_submitted);
        MP_EQ(test, result.request_fully_sent, false);
    }
    // Isolation validation rejects non-mock / non-loopback / production ports.
    {
        MockSubmissionConfig config = make_config(12345);
        config.mock_mode = false;
        MP_CHECK(test, !validate_mock_submission_config(config).ok);
        config = make_config(12345);
        config.host = "0.0.0.0";
        MP_CHECK(test, !validate_mock_submission_config(config).ok);
        config = make_config(14650);
        MP_CHECK(test, !validate_mock_submission_config(config).ok);
        config = make_config(12345);
        config.expected_block_hash_hex.clear();
        MP_CHECK(test, !validate_mock_submission_config(config).ok);
    }
}

} // namespace

int main(int argc, char** argv) {
    mp_test::Runner test("mp-block-submission-pipeline-tests");
    try {
        if (argc < 3) throw std::invalid_argument("expected fixture txt/block");
        const auto fixture = load_fixture(argv[1], argv[2]);
        test_normal_end_to_end_qualification(test, fixture);
        test_lost_acknowledgment_reconciliation(test, fixture);
        test_duplicate_and_same_parent_superseded(test, fixture);
        test_parent_invalidation_between_verification_and_submission(test, fixture);
        test_daemon_outage_recovery_without_duplicate_submission(test, fixture);
        test_reorganizations_and_matured_reorg(test, fixture);
        test_shutdown_during_submission(test, fixture);
        test_transport_fault_injection_classes(test, fixture);
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << error.what() << '\n';
        return 1;
    }
    return test.finish();
}
