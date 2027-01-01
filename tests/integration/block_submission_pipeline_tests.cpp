// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Swap MicroPool contributors
#include "block_submission_test_support.hpp"
#include "alternative_proof_fixture.hpp"
#include "daemon_test_support.hpp"
#include "test_support.hpp"

#include "tst/micropool/block_submission.hpp"
#include "tst/micropool/console.hpp"
#include "tst/micropool/daemon_bridge.hpp"
#include "tst/micropool/mock_chain.hpp"
#include "tst/micropool/protocol.hpp"
#include "tst/micropool/server.hpp"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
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

bool parse_snapshot_file(const std::filesystem::path& path,
                         PoolTelemetrySnapshot& snapshot) {
    std::ifstream input(path, std::ios::binary);
    if (!input) return false;
    std::string text((std::istreambuf_iterator<char>(input)),
                     std::istreambuf_iterator<char>());
    if (text.empty()) return false;
    std::string error;
    return parse_pool_telemetry_json(text, snapshot, error);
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
        source_raw_ = source_.get();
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
    DaemonTemplateSource& source() { return *source_raw_; }

private:
    struct LogEntry {
        LogLevel level;
        std::string line;
    };
    ServerConfig config_;
    ServerTestHooks hooks_;
    std::unique_ptr<DaemonTemplateSource> source_;
    DaemonTemplateSource* source_raw_ = nullptr;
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

std::string pushed_job_id(const std::string& line) {
    JsonDoc doc(line);
    auto* result = jfield(doc.root(), "result");
    if (!result) result = jfield(doc.root(), "params");
    auto* id = jfield(result, "job_id");
    if (!id) return {};
    if (yyjson_is_str(id)) return std::string(yyjson_get_str(id), yyjson_get_len(id));
    return std::string(yyjson_get_raw(id), yyjson_get_len(id));
}

struct PushedJob {
    std::string id;
    std::uint64_t height = 0;
    Bytes pre_pow;
};

PushedJob parse_pushed_job(const std::string& line) {
    JsonDoc doc(line);
    auto* result = jfield(doc.root(), "result");
    if (!result) result = jfield(doc.root(), "params");
    auto* id = jfield(result, "job_id");
    if (!id || !result) throw std::runtime_error("missing pushed job id");
    PushedJob job;
    if (yyjson_is_str(id)) job.id.assign(yyjson_get_str(id), yyjson_get_len(id));
    else job.id.assign(yyjson_get_raw(id), yyjson_get_len(id));
    const auto height = juint(result, "height");
    if (!height) throw std::runtime_error("missing pushed job height");
    job.height = *height;
    const auto pre = jstring(result, "pre_pow");
    if (!pre) throw std::runtime_error("missing pushed job pre_pow");
    const auto decoded = decode_hex(*pre, max_pre_pow_bytes);
    if (!decoded) throw std::runtime_error("bad pushed job pre_pow");
    job.pre_pow = *decoded;
    return job;
}

void test_pause_resume_immediate_work_and_stale_work(
    mp_test::Runner& test, const FixtureData& fixture) {
    // MP-BETA-002R3 / MP-011A-R6: confirmed-immature archival under pressure
    // frees capacity without a long pause; resumption immediately broadcasts
    // the validated current job without waiting for another template
    // publication or maturity. Only uniquely settled accepted work contributes
    // to the estimated effective graphrate; stale shares remain visible in
    // stale counts/reasons only.
    auto node = std::make_shared<MockChainRpcNode>(make_template_fixture(fixture));
    const auto expected = compute_canonical_block_hash(fixture.hashing_blob);
    // Hold controller confirmation/reconciliation until the stale submissions
    // have been checked. Earlier confirmed-immature recovery can otherwise
    // broadcast the resumed job while a stale submit response is being read.
    std::mutex confirmation_gate_mutex;
    std::condition_variable confirmation_gate_cv;
    bool release_confirmation = false;
    auto rpc = std::make_unique<MockSwapRpcServer>(
        [node, &confirmation_gate_mutex, &confirmation_gate_cv,
         &release_confirmation](const MockRpcRequest& req) {
            if (req.method == "get_info" &&
                req.id_json.find("mp005-") != std::string::npos) {
                std::unique_lock<std::mutex> lock(confirmation_gate_mutex);
                (void)confirmation_gate_cv.wait_for(
                    lock, std::chrono::seconds(2),
                    [&release_confirmation] { return release_confirmation; });
            }
            return node->handle(req);
        });
    ServerConfig server_config = base_server_config(expected);
    server_config.mock_rpc_port = rpc->port();
    server_config.max_block_candidates = 2;
    server_config.candidate_admission_reserve = 1; // soft limit 1
    server_config.archive_hold_ms = 60000;
    // Keep the bridge from publishing another template during this focused
    // pause/resume check; the server must resume from its validated current
    // template immediately.
    server_config.tip_poll_interval_ms = 60000;
    server_config.template_poll_interval_ms = 60000;
    server_config.status_stale_ms = 60000;
    server_config.template_freshness_ms = 60000;
    server_config.outage_invalidate_ms = 60000;
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    const auto snapshot_path =
        std::filesystem::temp_directory_path() /
        ("mp-beta-002-pause-" + std::to_string(stamp) + ".json");
    server_config.telemetry_snapshot_path = snapshot_path.string();
    server_config.telemetry_snapshot_interval_ms = 100;
    SubmitServerHarness harness(server_config);
    harness.start();
    MP_CHECK(test, harness.wait_for_log("template_published"));
    TcpClient client = harness.connect_client();
    login(client, "mp005-resume.1");
    const JobWire job = request_job(client);
    expect_submit_ok(client, "s1", job.height, job.id, fixture.nonce, fixture.proof);
    MP_CHECK(test, harness.wait_for_log("daemon_accepted", 5000));
    MP_CHECK(test, harness.wait_for_log(
        "mining_paused_block_storage_saturation", 5000));
    // A newly connected authenticated worker requesting work during the pause
    // receives the temporary capacity error and is subscribed before the
    // response, so recovery pushes fresh work to it as well as to the existing
    // connection.
    TcpClient late = harness.connect_client();
    login(late, "mp005-resume-late.1");
    late.send_all(job_request("job-late"));
    {
        const auto line = read_correlated_line(late, "job-late");
        JsonDoc doc(line);
        MP_CHECK(test, jerror_code(doc.root()) == std::optional<std::int64_t>{-32508});
        MP_CHECK(test, jnull(doc.root(), "result"));
    }
    // Exact duplicate proof resubmission on the expired job gets a stale
    // response and must not add effective work.
    expect_submit_result(client, "s2", job.height, job.id,
                         fixture.nonce, fixture.proof, "stale");
    // An invalid proof on the same expired job remains a stale diagnostic.
    ProofEdges invalid_proof{};
    expect_submit_result(client, "s3", job.height, job.id,
                         fixture.nonce, invalid_proof, "stale");
    // A distinct valid stale proof and its replay stay stale and must not
    // contribute to the accepted-work graphrate estimate either.
    expect_submit_result(client, "s4", job.height, job.id,
                         mp_test::fixture22_alternative_nonce,
                         mp_test::fixture22_alternative_proof, "stale");
    expect_submit_result(client, "s5", job.height, job.id,
                         mp_test::fixture22_alternative_nonce,
                         mp_test::fixture22_alternative_proof, "stale");
    {
        std::lock_guard<std::mutex> lock(confirmation_gate_mutex);
        release_confirmation = true;
    }
    confirmation_gate_cv.notify_all();
    MP_CHECK(test, harness.wait_for_log("block_confirmed", 5000));
    // Pressure retention archives the confirmed-immature candidate before the
    // 60 s hold and clears the pause without waiting for maturity.
    MP_CHECK(test, harness.wait_for_log("candidate_archived", 5000));
    MP_CHECK(test, harness.wait_for_log_count("mining_resumed", 2, 5000));
    MP_CHECK(test, !harness.has_log("\"event\":\"block_matured\""));
    // Immediate validated work is pushed without a new template publication or
    // a miner job request.
    std::string pushed;
    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::seconds(4);
    while (std::chrono::steady_clock::now() < deadline) {
        const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(
            deadline - std::chrono::steady_clock::now()).count();
        if (remaining <= 0) break;
        auto read = client.read_line(static_cast<int>(remaining));
        if (!read.got) break;
        if (read.line.find("\"id\":\"Stratum\"") != std::string::npos) {
            pushed = read.line;
            break;
        }
    }
    MP_CHECK(test, !pushed.empty());
    if (!pushed.empty()) {
        const std::string new_job_id = pushed_job_id(pushed);
        MP_CHECK(test, !new_job_id.empty() && new_job_id != job.id);
    }
    std::string late_pushed;
    const auto late_deadline =
        std::chrono::steady_clock::now() + std::chrono::seconds(4);
    while (std::chrono::steady_clock::now() < late_deadline) {
        const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(
            late_deadline - std::chrono::steady_clock::now()).count();
        if (remaining <= 0) break;
        auto read = late.read_line(static_cast<int>(remaining));
        if (!read.got) break;
        if (read.line.find("\"id\":\"Stratum\"") != std::string::npos) {
            late_pushed = read.line;
            break;
        }
    }
    MP_CHECK(test, !late_pushed.empty());
    if (!late_pushed.empty()) {
        const std::string new_job_id = pushed_job_id(late_pushed);
        MP_CHECK(test, !new_job_id.empty() && new_job_id != job.id);
    }
    late.close();
    // Keep the existing archived maturity coverage after the early resume.
    node->advance_synthetic(59, 7);
    MP_CHECK(test, harness.wait_for_log("block_matured", 6000));
    MP_EQ(test, harness.count_log("\"event\":\"template_published\""), 1u);
    MP_EQ(test, harness.count_log(
                     "\"event\":\"template_broadcast_skipped_mining_paused\""), 0u);
    // Read a live snapshot while the worker session is still present.
    PoolTelemetrySnapshot snapshot;
    {
        const auto snap_deadline =
            std::chrono::steady_clock::now() + std::chrono::seconds(4);
        bool parsed_ok = false;
        while (std::chrono::steady_clock::now() < snap_deadline) {
            std::ifstream input(snapshot_path, std::ios::binary);
            std::string text((std::istreambuf_iterator<char>(input)),
                             std::istreambuf_iterator<char>());
            if (!text.empty()) {
                PoolTelemetrySnapshot candidate;
                std::string parse_error;
                if (parse_pool_telemetry_json(text, candidate, parse_error) &&
                    candidate.graphrate_elapsed_ms > 0u &&
                    !candidate.workers.empty() &&
                    candidate.pool.accepted_work_total >= 1.0 &&
                    candidate.pool.stale_reasons.expired >= 4u &&
                    candidate.pool.mining_resume_events >= 1u &&
                    candidate.pool.resume_job_broadcasts >= 1u) {
                    snapshot = std::move(candidate);
                    parsed_ok = true;
                    break;
                }
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
        MP_CHECK(test, parsed_ok);
    }
    MP_CHECK(test, snapshot.graphrate_elapsed_ms > 0u);
    MP_CHECK(test, snapshot.graphrate_elapsed_ms == snapshot.uptime_ms);
    MP_CHECK(test, std::fabs(snapshot.pool.accepted_work_total - 1.0) < 1e-9);
    const double elapsed_s =
        static_cast<double>(snapshot.graphrate_elapsed_ms) / 1000.0;
    MP_CHECK(test, std::fabs(snapshot.credited_graphrate_average -
                             32.0 * 1.0 / elapsed_s) < 1e-6);
    MP_CHECK(test, std::fabs(snapshot.estimated_graphrate_average -
                             32.0 * 1.0 / elapsed_s) < 1e-6);
    MP_CHECK(test, std::fabs(snapshot.credited_graphrate_average -
                             snapshot.estimated_graphrate_average) < 1e-9);
    MP_CHECK(test, snapshot.pool.stale_reasons.expired >= 4u);
    MP_CHECK(test, snapshot.blocks.block_reward_atomic ==
                       std::optional<std::uint64_t>{100000000u});
    // One accepted share at difficulty 1 bound to network difficulty 2
    // completed the pool round at the admitted block candidate; the new round
    // is empty and the completed average retains that 50% effort.
    MP_CHECK(test, snapshot.blocks.current_effort_ratio.has_value());
    MP_CHECK(test, std::fabs(*snapshot.blocks.current_effort_ratio) < 1e-9);
    MP_CHECK(test, snapshot.blocks.average_effort_ratio.has_value());
    MP_CHECK(test, std::fabs(*snapshot.blocks.average_effort_ratio - 0.5) < 1e-9);
    MP_EQ(test, snapshot.blocks.completed_effort_rounds, 1u);
    MP_CHECK(test, snapshot.pool.mining_pause_events >= 1u);
    MP_CHECK(test, snapshot.pool.mining_resume_events >= 1u);
    MP_CHECK(test, snapshot.pool.resume_job_broadcasts >= 1u);
    MP_EQ(test, snapshot.workers.size(), 1u);
    if (!snapshot.workers.empty()) {
        const auto& w = snapshot.workers[0];
        MP_CHECK(test, w.connected_ms > 0u);
        MP_CHECK(test, std::fabs(w.accepted_work - 1.0) < 1e-9);
        const double connected_s = static_cast<double>(w.connected_ms) / 1000.0;
        MP_CHECK(test, std::fabs(w.credited_graphrate_average -
                                 32.0 * 1.0 / connected_s) < 1e-6);
        MP_CHECK(test, std::fabs(w.estimated_graphrate_average -
                                 32.0 * 1.0 / connected_s) < 1e-6);
        MP_CHECK(test, std::fabs(w.credited_graphrate_average -
                                 w.estimated_graphrate_average) < 1e-9);
    }
    harness.stop();
    const auto metrics = harness.metrics();
    MP_EQ(test, metrics.accepted_shares, 1u);
    MP_CHECK(test, metrics.stale_shares >= 4u);
    MP_CHECK(test, metrics.stale_reasons.expired >= 4u);
    MP_CHECK(test, metrics.mining_pause_events >= 1u);
    MP_CHECK(test, metrics.mining_resume_events >= 1u);
    MP_CHECK(test, metrics.resume_job_broadcasts >= 1u);
    std::error_code remove_error;
    std::filesystem::remove(snapshot_path, remove_error);
    rpc->stop();
    rpc.reset();
}

void test_valid_proof_after_job_resumption(mp_test::Runner& test,
                                           const FixtureData& fixture,
                                           const FixtureData& fixture23) {
    // After a capacity pause, the confirmed-immature candidate is archived
    // under pressure and mining resumes before maturity. The server immediately
    // broadcasts the current validated template job, and a valid proof matching
    // that resumed job is accepted normally.
    auto node = std::make_shared<MockChainRpcNode>(make_template_fixture(fixture));
    const auto expected = compute_canonical_block_hash(fixture.hashing_blob);
    // Hold the controller's reconciliation status query (id prefix mp005-)
    // until the bridge has published fixture23 while mining is paused. The
    // daemon submission and bridge polls still run on their own connections.
    std::mutex confirmation_gate_mutex;
    std::condition_variable confirmation_gate_cv;
    bool release_confirmation = false;
    auto rpc = std::make_unique<MockSwapRpcServer>(
        [node, &confirmation_gate_mutex, &confirmation_gate_cv,
         &release_confirmation](const MockRpcRequest& req) {
            if (req.method == "get_info" &&
                req.id_json.find("mp005-") != std::string::npos) {
                std::unique_lock<std::mutex> lock(confirmation_gate_mutex);
                (void)confirmation_gate_cv.wait_for(
                    lock, std::chrono::seconds(2),
                    [&release_confirmation] { return release_confirmation; });
            }
            return node->handle(req);
        });
    ServerConfig server_config = base_server_config(expected);
    server_config.mock_rpc_port = rpc->port();
    server_config.max_block_candidates = 2;
    server_config.candidate_admission_reserve = 1;
    server_config.archive_hold_ms = 60000;
    server_config.tip_poll_interval_ms = 20;
    server_config.template_poll_interval_ms = 20;
    server_config.status_stale_ms = 60000;
    server_config.template_freshness_ms = 60000;
    server_config.outage_invalidate_ms = 60000;
    SubmitServerHarness harness(server_config);
    harness.start();
    MP_CHECK(test, harness.wait_for_log("template_published"));
    TcpClient a = harness.connect_client();
    login(a, "mp005-valid-a.1");
    const JobWire job_a = request_job(a);
    TcpClient b = harness.connect_client();
    login(b, "mp005-valid-b.1");
    const JobWire job_b = request_job(b);
    TcpClient c = harness.connect_client();
    login(c, "mp005-valid-c.1");
    const JobWire job_c = request_job(c);
    (void)job_b;
    (void)job_c;
    // A finds the fixture22 block; candidate admission reaches the soft limit
    // and pauses. B and C jobs were allocated next (176516/176517).
    expect_submit_ok(a, "s1", job_a.height, job_a.id,
                     fixture.nonce, fixture.proof);
    MP_CHECK(test, harness.wait_for_log(
        "mining_paused_block_storage_saturation", 3000));
    MP_CHECK(test, harness.wait_for_log("daemon_accepted", 5000));
    // Publish fixture23 on the template bridge while paused; the broadcast is
    // skipped and current template advances to height 16276123. Then stop
    // bridge polling so the current validated template survives the archive
    // and resumption below.
    node->set_bridge_template(make_template_fixture(fixture23));
    MP_CHECK(test, harness.wait_for_log(
        "template_broadcast_skipped_mining_paused", 5000));
    harness.source().begin_shutdown();
    {
        std::lock_guard<std::mutex> lock(confirmation_gate_mutex);
        release_confirmation = true;
    }
    confirmation_gate_cv.notify_all();
    MP_CHECK(test, harness.wait_for_log("block_confirmed", 5000));
    MP_CHECK(test, harness.wait_for_log("candidate_archived", 5000));
    MP_CHECK(test, harness.wait_for_log_count("mining_resumed", 2, 5000));
    MP_CHECK(test, !harness.has_log("\"event\":\"block_matured\""));
    // Read the immediate resumed push on A (connections ordered A, B, C:
    // next allocated nonce8 is 176518, matching fixture23).
    std::string pushed;
    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::seconds(4);
    while (std::chrono::steady_clock::now() < deadline) {
        const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(
            deadline - std::chrono::steady_clock::now()).count();
        if (remaining <= 0) break;
        auto read = a.read_line(static_cast<int>(remaining));
        if (!read.got) break;
        if (read.line.find("\"id\":\"Stratum\"") != std::string::npos) {
            pushed = read.line;
            break;
        }
    }
    MP_CHECK(test, !pushed.empty());
    if (!pushed.empty()) {
        const PushedJob resumed = parse_pushed_job(pushed);
        MP_EQ(test, resumed.height, 16276123u);
        MP_CHECK(test, resumed.pre_pow == fixture23.hashing_blob);
        MP_CHECK(test, resumed.id != job_a.id);
        expect_submit_ok(a, "s-valid-resumed", resumed.height, resumed.id,
                         fixture23.nonce, fixture23.proof);
    }
    // B/C also received resumed jobs; drain/ignore them and stop cleanly.
    harness.stop();
    const auto metrics = harness.metrics();
    MP_CHECK(test, metrics.accepted_shares >= 2u);
    MP_EQ(test, metrics.rejected_shares, 0u);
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
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    const auto snapshot_path =
        std::filesystem::temp_directory_path() /
        ("mp-rel-002-eligibility-" + std::to_string(stamp) + ".json");
    server_config.telemetry_snapshot_path = snapshot_path.string();
    server_config.telemetry_snapshot_interval_ms = 100;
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
    MP_EQ(test, lifecycle.cumulative.eligibility_failures, 1u);
    MP_EQ(test, lifecycle.current.current_eligibility_failures, 1u);
    MP_EQ(test, lifecycle.current.genuine_eligibility_failures, 0u);
    // Unchanged-tip daemon status refreshes (rolling generation/deadline) must
    // not re-evaluate the failed candidate; one evaluation, plus at most one
    // for a genuine authority-lease transition, is expected.
    MP_CHECK(test, lifecycle.cumulative.eligibility_evaluations >= 1u &&
                       lifecycle.cumulative.eligibility_evaluations <= 2u);
    MP_EQ(test, harness.count_log("\"event\":\"candidate_eligibility_failed\""), 1u);
    MP_EQ(test, lifecycle.cumulative.submission_attempts, 0u);
    PoolTelemetrySnapshot snapshot;
    {
        std::ifstream input(snapshot_path, std::ios::binary);
        std::string text((std::istreambuf_iterator<char>(input)),
                         std::istreambuf_iterator<char>());
        std::string parse_error;
        MP_CHECK(test, !text.empty() &&
                           parse_pool_telemetry_json(text, snapshot, parse_error));
    }
    MP_CHECK(test, snapshot.blocks.current_eligibility_failures ==
                       std::optional<std::uint64_t>{1u});
    MP_EQ(test, snapshot.blocks.eligibility_failures, 1u);
    MP_EQ(test, lifecycle.cumulative.daemon_accepted, 0u);
    auto snaps = harness.snapshots();
    MP_EQ(test, snaps.size(), 1u);
    if (!snaps.empty()) {
        MP_CHECK(test, snaps[0].state == BlockState::awaiting_eligibility);
        MP_CHECK(test, snaps[0].eligibility_failed);
        MP_CHECK(test, snaps[0].last_eligibility_failure == "incompatible_parent");
    }
    std::error_code remove_error;
    std::filesystem::remove(snapshot_path, remove_error);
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

void test_unresolved_reconciliation_telemetry_clears_after_recovery(
    mp_test::Runner& test, const FixtureData& fixture) {
    auto node = std::make_shared<MockChainRpcNode>(make_template_fixture(fixture));
    const auto expected = compute_canonical_block_hash(fixture.hashing_blob);
    auto rpc = std::make_unique<MockSwapRpcServer>(
        [node](const MockRpcRequest& req) { return node->handle(req); });
    const auto rpc_port = rpc->port();
    ServerConfig server_config = base_server_config(expected);
    server_config.mock_rpc_port = rpc_port;
    // Leave ample quiet time after the confirmation plan so the abrupt daemon
    // stop does not race an already in-flight per-record plan. The outage then
    // exercises the shared status-prerequisite diagnostic exactly once.
    server_config.reconciliation_interval_ms = 1000;
    const auto snapshot_path =
        std::filesystem::temp_directory_path() /
        ("mp-reconcile-gauge-" + std::to_string(
            std::chrono::steady_clock::now().time_since_epoch().count()) + ".json");
    server_config.telemetry_snapshot_path = snapshot_path.string();
    server_config.telemetry_snapshot_interval_ms = 100;
    SubmitServerHarness harness(server_config);
    harness.start();
    MP_CHECK(test, harness.wait_for_log("template_published"));
    TcpClient client = harness.connect_client();
    login(client, "mp-reconcile-gauge.1");
    const JobWire job = request_job(client);
    expect_submit_ok(client, "s1", job.height, job.id, fixture.nonce, fixture.proof);
    MP_CHECK(test, harness.wait_for_log("daemon_accepted", 5000));
    MP_CHECK(test, harness.wait_for_log("block_confirmed", 5000));

    const auto wait_snapshot = [&](auto&& predicate, int timeout_ms) {
        const auto deadline = std::chrono::steady_clock::now() +
                              std::chrono::milliseconds(timeout_ms);
        PoolTelemetrySnapshot snapshot;
        while (std::chrono::steady_clock::now() < deadline) {
            if (parse_snapshot_file(snapshot_path, snapshot) && predicate(snapshot))
                return std::optional<PoolTelemetrySnapshot>(std::move(snapshot));
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        return std::optional<PoolTelemetrySnapshot>{};
    };

    const auto baseline = wait_snapshot([](const PoolTelemetrySnapshot& s) {
        return s.blocks.reconciliation_errors == 0 &&
               s.blocks.unresolved_reconciliation_failures.has_value() &&
               *s.blocks.unresolved_reconciliation_failures == 0 &&
               s.blocks.confirmed_blocks == 1;
    }, 5000);
    MP_CHECK(test, baseline.has_value());

    rpc->stop();
    rpc.reset();
    const auto failed = wait_snapshot([](const PoolTelemetrySnapshot& s) {
        return s.blocks.reconciliation_errors > 0 &&
               s.blocks.unresolved_reconciliation_failures.has_value() &&
               *s.blocks.unresolved_reconciliation_failures > 0 &&
               s.blocks.confirmed_blocks == 1;
    }, 8000);
    MP_CHECK(test, failed.has_value());
    if (failed) {
        tst::micropool::console::Options options;
        options.width = 80;
        options.color = false;
        options.unicode = false;
        const auto rendered =
            tst::micropool::console::render_summary(*failed, options);
        MP_CHECK(test, rendered.find("Reconciliation") != std::string::npos);
        MP_CHECK(test, rendered.find("pending rechecks") != std::string::npos);
        // Shared-prerequisite failure is rate-limited and diagnostics are
        // deduplicated per failure episode, not per pending record/recheck.
        const auto errors_at_failure = failed->blocks.reconciliation_errors;
        std::this_thread::sleep_for(std::chrono::milliseconds(150));
        const auto during_outage = wait_snapshot(
            [&](const PoolTelemetrySnapshot& s) {
                return s.blocks.reconciliation_errors >= errors_at_failure;
            },
            1000);
        MP_CHECK(test, during_outage.has_value());
        if (during_outage)
            MP_CHECK(test, during_outage->blocks.reconciliation_errors <=
                               errors_at_failure + 20u);
        MP_EQ(test, harness.count_log(
                        "\"event\":\"reconciliation_inconclusive\""), 1u);
    }

    auto restored_rpc = std::make_unique<MockSwapRpcServer>(
        [node](const MockRpcRequest& req) { return node->handle(req); }, rpc_port);
    const auto recovered = wait_snapshot([](const PoolTelemetrySnapshot& s) {
        return s.blocks.reconciliation_errors > 0 &&
               s.blocks.unresolved_reconciliation_failures.has_value() &&
               *s.blocks.unresolved_reconciliation_failures == 0 &&
               s.blocks.confirmed_blocks == 1;
    }, 8000);
    MP_CHECK(test, recovered.has_value());
    if (recovered) {
        tst::micropool::console::Options options;
        options.width = 80;
        options.color = false;
        options.unicode = false;
        const auto rendered =
            tst::micropool::console::render_summary(*recovered, options);
        MP_CHECK(test, rendered.find("pending rechecks") ==
                           std::string::npos);
        MP_CHECK(test, rendered.find("unresolved reconciliation errors") ==
                           std::string::npos);
        MP_CHECK(test, recovered->blocks.reconciliation_errors > 0);
    }
    harness.stop();
    const auto lifecycle = harness.lifecycle();
    MP_CHECK(test, lifecycle.cumulative.reconciliation_errors > 0);
    MP_EQ(test, lifecycle.cumulative.submission_attempts, 1u);
    MP_EQ(test, lifecycle.cumulative.daemon_accepted, 1u);
    MP_EQ(test, lifecycle.cumulative.confirmed_blocks, 1u);
    MP_EQ(test, lifecycle.current.unresolved_reconciliation_failures, 0u);
    MP_EQ(test, node->submit_requests(), 1u);
    restored_rpc->stop();
    restored_rpc.reset();
    std::error_code remove_error;
    std::filesystem::remove(snapshot_path, remove_error);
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

template <typename Predicate>
std::optional<PoolTelemetrySnapshot> wait_pool_snapshot(
    const std::filesystem::path& path, Predicate&& predicate, int timeout_ms) {
    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::milliseconds(timeout_ms);
    PoolTelemetrySnapshot snapshot;
    while (std::chrono::steady_clock::now() < deadline) {
        if (parse_snapshot_file(path, snapshot) && predicate(snapshot))
            return std::optional<PoolTelemetrySnapshot>(std::move(snapshot));
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return std::nullopt;
}

// MP-UI-013R1: a pool block completes the display-only effort round and its
// completed effort survives both external network tip changes and the pool
// block later being orphaned (completion happens at candidate admission).
void test_effort_survives_external_tips_and_orphaning(
    mp_test::Runner& test, const FixtureData& fixture) {
    auto node = std::make_shared<MockChainRpcNode>(make_template_fixture(fixture));
    const auto expected = compute_canonical_block_hash(fixture.hashing_blob);
    auto rpc = std::make_unique<MockSwapRpcServer>(
        [node](const MockRpcRequest& req) { return node->handle(req); });
    ServerConfig server_config = base_server_config(expected);
    server_config.mock_rpc_port = rpc->port();
    const auto snapshot_path =
        std::filesystem::temp_directory_path() /
        ("mp-ui-013r1-effort-" + std::to_string(
            std::chrono::steady_clock::now().time_since_epoch().count()) + ".json");
    server_config.telemetry_snapshot_path = snapshot_path.string();
    server_config.telemetry_snapshot_interval_ms = 100;
    SubmitServerHarness harness(server_config);
    harness.start();
    MP_CHECK(test, harness.wait_for_log("template_published"));
    TcpClient client = harness.connect_client();
    login(client, "mp-ui-013r1-effort.1");
    const JobWire job = request_job(client);
    expect_submit_ok(client, "s1", job.height, job.id, fixture.nonce, fixture.proof);
    MP_CHECK(test, harness.wait_for_log("block_confirmed", 5000));

    const auto completed = [](const PoolTelemetrySnapshot& s) {
        return s.blocks.completed_effort_rounds == 1u &&
               s.blocks.average_effort_ratio.has_value() &&
               std::fabs(*s.blocks.average_effort_ratio - 0.5) < 1e-9 &&
               s.blocks.current_effort_ratio.has_value() &&
               std::fabs(*s.blocks.current_effort_ratio) < 1e-9;
    };
    MP_CHECK(test, wait_pool_snapshot(snapshot_path, completed, 5000).has_value());

    // External network blocks change the tip and difficulty context but are
    // never pool candidates: no reset, no new round, no unknown current round.
    node->advance_synthetic(5, 9);
    std::this_thread::sleep_for(std::chrono::milliseconds(400));
    MP_CHECK(test, wait_pool_snapshot(snapshot_path, completed, 5000).has_value());
    MP_EQ(test, harness.lifecycle().cumulative.candidates_admitted, 1u);

    // Orphaning the pool block keeps its completed effort (no rewrite, no
    // second round).
    Hash32 alt{};
    alt.fill(0x55);
    node->reorganize_from(fixture_height(fixture), {alt});
    MP_CHECK(test, harness.wait_for_log("block_reorganized_out", 5000));
    MP_CHECK(test, wait_pool_snapshot(snapshot_path, [&](const PoolTelemetrySnapshot& s) {
        return completed(s) && s.blocks.orphaned_blocks >= 1u;
    }, 5000).has_value());
    harness.stop();
    MP_EQ(test, harness.lifecycle().current.orphaned, 1u);
    rpc->stop();
    rpc.reset();
    std::error_code remove_error;
    std::filesystem::remove(snapshot_path, remove_error);
}

// MP-UI-013R1: effort state is process-local. A fresh database starts a known
// 0% current round; restarting on the persisted database must report unknown
// current effort and must not fabricate a completed-round average.
void test_effort_restart_accounting(mp_test::Runner& test,
                                    const FixtureData& fixture) {
    auto node = std::make_shared<MockChainRpcNode>(make_template_fixture(fixture));
    const auto expected = compute_canonical_block_hash(fixture.hashing_blob);
    auto rpc = std::make_unique<MockSwapRpcServer>(
        [node](const MockRpcRequest& req) { return node->handle(req); });
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    const auto base = std::filesystem::temp_directory_path() /
                      ("mp-ui-013r1-restart-" + std::to_string(stamp));
    const auto db_path = base.string() + ".db";
    const auto snapshot_path = base.string() + ".json";
    const auto cleanup = [&] {
        std::error_code ec;
        for (const char* suffix : {"", "-wal", "-shm", "-journal"})
            std::filesystem::remove(db_path + suffix, ec);
        std::filesystem::remove(snapshot_path, ec);
    };
    cleanup();
    const auto configure = [&](PersistenceDatabaseMode mode) {
        ServerConfig config = base_server_config(expected);
        config.mock_rpc_port = rpc->port();
        config.persistence_enabled = true;
        config.volatile_mock_submission = false;
        config.persistence_database_path = db_path;
        config.persistence_database_mode = mode;
        config.telemetry_snapshot_path = snapshot_path;
        config.telemetry_snapshot_interval_ms = 100;
        return config;
    };

    {
        SubmitServerHarness harness(configure(PersistenceDatabaseMode::create_new));
        harness.start();
        MP_CHECK(test, harness.wait_for_log("template_published"));
        // Fresh database: current round is known and exactly 0; no average.
        const auto fresh = wait_pool_snapshot(snapshot_path,
            [](const PoolTelemetrySnapshot& s) {
                return s.blocks.current_effort_ratio.has_value() &&
                       std::fabs(*s.blocks.current_effort_ratio) < 1e-9 &&
                       !s.blocks.average_effort_ratio.has_value() &&
                       s.blocks.completed_effort_rounds == 0u;
            }, 5000);
        MP_CHECK(test, fresh.has_value());
        TcpClient client = harness.connect_client();
        login(client, "mp-ui-013r1-restart.1");
        const JobWire job = request_job(client);
        expect_submit_ok(client, "s1", job.height, job.id, fixture.nonce, fixture.proof);
        MP_CHECK(test, harness.wait_for_log("block_confirmed", 5000));
        const auto after_block = wait_pool_snapshot(snapshot_path,
            [](const PoolTelemetrySnapshot& s) {
                return s.blocks.completed_effort_rounds == 1u &&
                       s.blocks.average_effort_ratio.has_value() &&
                       std::fabs(*s.blocks.average_effort_ratio - 0.5) < 1e-9;
            }, 5000);
        MP_CHECK(test, after_block.has_value());
        harness.stop();
    }
    std::filesystem::remove(snapshot_path);
    {
        SubmitServerHarness harness(configure(PersistenceDatabaseMode::open_existing));
        harness.start();
        // Recovered prior state: unknown current effort, no reconstructed
        // history. Wait for a snapshot that is demonstrably from this process.
        const auto restarted = wait_pool_snapshot(snapshot_path,
            [](const PoolTelemetrySnapshot& s) { return s.uptime_ms > 0u; }, 5000);
        MP_CHECK(test, restarted.has_value());
        if (restarted) {
            MP_CHECK(test, !restarted->blocks.current_effort_ratio.has_value());
            MP_CHECK(test, !restarted->blocks.average_effort_ratio.has_value());
            MP_EQ(test, restarted->blocks.completed_effort_rounds, 0u);
            tst::micropool::console::Options options;
            options.width = 80;
            options.color = false;
            options.unicode = false;
            const auto rendered =
                tst::micropool::console::render_summary(*restarted, options);
            const auto at = rendered.find("Block effort");
            MP_CHECK(test, at != std::string::npos);
            if (at != std::string::npos) {
                const auto line = rendered.substr(at, rendered.find('\n', at) - at);
                MP_CHECK(test, line.find("N/A") != std::string::npos);
                MP_CHECK(test, line.find('%') == std::string::npos);
            }
        }
        harness.stop();
    }
    rpc->stop();
    rpc.reset();
    cleanup();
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
        if (argc < 5) throw std::invalid_argument("expected two fixture txt/block pairs");
        const auto fixture = load_fixture(argv[1], argv[2]);
        const auto fixture23 = load_fixture(argv[3], argv[4]);
        test_normal_end_to_end_qualification(test, fixture);
        test_pause_resume_immediate_work_and_stale_work(test, fixture);
        test_valid_proof_after_job_resumption(test, fixture, fixture23);
        test_lost_acknowledgment_reconciliation(test, fixture);
        test_duplicate_and_same_parent_superseded(test, fixture);
        test_parent_invalidation_between_verification_and_submission(test, fixture);
        test_daemon_outage_recovery_without_duplicate_submission(test, fixture);
        test_unresolved_reconciliation_telemetry_clears_after_recovery(test, fixture);
        test_reorganizations_and_matured_reorg(test, fixture);
        test_effort_survives_external_tips_and_orphaning(test, fixture);
        test_effort_restart_accounting(test, fixture);
        test_shutdown_during_submission(test, fixture);
        test_transport_fault_injection_classes(test, fixture);
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << error.what() << '\n';
        return 1;
    }
    return test.finish();
}
