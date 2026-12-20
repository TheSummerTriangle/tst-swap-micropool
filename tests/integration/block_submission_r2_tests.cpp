// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Swap MicroPool contributors
#include "block_submission_test_support.hpp"
#include "test_support.hpp"

#include "tst/micropool/block_submission.hpp"
#include "tst/micropool/daemon_bridge.hpp"
#include "tst/micropool/mock_chain.hpp"
#include "tst/micropool/server.hpp"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <iostream>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

using namespace tst::micropool;
using namespace mp_block_test;

namespace {

using Clock = std::chrono::steady_clock;

ServerConfig r2_server_config(const Hash32& expected_hash,
                              std::uint16_t rpc_port) {
    ServerConfig config;
    config.mock_mode = true;
    config.mock_rpc_host = "127.0.0.1";
    config.mock_rpc_port = rpc_port;
    config.mock_rpc_wallet_address = "mock-wallet-address";
    config.mock_submit_blocks = true;
    config.volatile_mock_submission = !config.persistence_enabled;
    config.mock_submission_expected_block_hash = hash_hex(expected_hash);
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
    config.rpc_timeout_ms = 1000;
    config.rpc_connect_timeout_ms = 200;
    config.status_stale_ms = 1200;
    config.template_freshness_ms = 5000;
    config.outage_invalidate_ms = 1500;
    config.retry_initial_ms = 10;
    config.retry_max_ms = 80;
    config.reconciliation_interval_ms = 30;
    config.eligibility_retry_ms = 30;
    config.submission_owner_deadline_ms = 3000;
    config.max_pending_template_bytes = 8 * 1024 * 1024;
    return config;
}

class R2ServerHarness {
public:
    R2ServerHarness(ServerConfig config, ServerTestHooks hooks)
        : config_(std::move(config)), hooks_(std::move(hooks)) {}
    ~R2ServerHarness() { stop(); }

    void start() {
        auto source = std::make_unique<DaemonTemplateSource>(
            [&] {
                DaemonBridgeConfig bridge;
                bridge.host = config_.mock_rpc_host;
                bridge.port = config_.mock_rpc_port;
                bridge.wallet_address = config_.mock_rpc_wallet_address;
                bridge.tip_poll_interval_ms = config_.tip_poll_interval_ms;
                bridge.template_poll_interval_ms = config_.template_poll_interval_ms;
                bridge.request_timeout_ms = config_.rpc_timeout_ms;
                bridge.connect_timeout_ms = config_.rpc_connect_timeout_ms;
                bridge.status_stale_ms = config_.status_stale_ms;
                bridge.template_freshness_ms = config_.template_freshness_ms;
                bridge.outage_invalidate_ms = config_.outage_invalidate_ms;
                bridge.retry_initial_ms = config_.retry_initial_ms;
                bridge.retry_max_ms = config_.retry_max_ms;
                bridge.max_pending_template_bytes =
                    config_.max_pending_template_bytes;
                return bridge;
            }());
        sink_ = new MockCandidateSink(config_.max_candidate_sink_capacity);
        std::unique_ptr<CandidateSink> sink_owner(sink_);
        server_ = std::make_unique<Server>(
            config_, std::move(source), std::move(sink_owner),
            [this](LogLevel, std::string_view line) {
                std::lock_guard<std::mutex> lock(log_mutex_);
                logs_.push_back(std::string(line));
            },
            ServerMonotonicClock{}, hooks_);
        std::string error;
        if (!server_->start(error))
            throw std::runtime_error("r2 server start failed: " + error);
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
            throw std::runtime_error("r2 client connect failed");
        return client;
    }

    bool wait_for_log(std::string_view needle, int timeout_ms = 5000) {
        const auto deadline = Clock::now() + std::chrono::milliseconds(timeout_ms);
        while (Clock::now() < deadline) {
            {
                std::lock_guard<std::mutex> lock(log_mutex_);
                for (const auto& line : logs_) {
                    if (line.find(needle) != std::string::npos) return true;
                }
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        return false;
    }

    Server& server() { return *server_; }
    ServerMetrics metrics() { return server_->metrics(); }
    BlockLifecycleMetrics lifecycle() { return server_->block_lifecycle_metrics(); }
    std::vector<CandidateSnapshot> snapshots() {
        return server_->block_candidate_snapshots();
    }

private:
    ServerConfig config_;
    ServerTestHooks hooks_;
    std::unique_ptr<Server> server_;
    MockCandidateSink* sink_ = nullptr;
    std::thread thread_;
    std::uint16_t port_ = 0;
    mutable std::mutex log_mutex_;
    std::vector<std::string> logs_;
};

std::string correlated(TcpClient& client, const std::string& id) {
    const auto deadline = Clock::now() + std::chrono::seconds(4);
    while (Clock::now() < deadline) {
        const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(
            deadline - Clock::now()).count();
        if (remaining <= 0) break;
        auto read = client.read_line(static_cast<int>(remaining));
        if (!read.got) break;
        JsonDoc doc(read.line);
        const auto response_id = jstring(doc.root(), "id");
        if (response_id == std::optional<std::string>{id}) return read.line;
        if (response_id == std::optional<std::string>{"Stratum"}) continue;
    }
    throw std::runtime_error("timeout waiting for response: " + id);
}

struct ServerJob {
    std::string id;
    std::uint64_t height = 0;
};

void login_and_job(TcpClient& client, const std::string& label,
                   ServerJob& job) {
    client.send_all(login_request("l1", label));
    JsonDoc login(correlated(client, "l1"));
    if (jstring(login.root(), "result") != std::optional<std::string>{"ok"})
        throw std::runtime_error("r2 login failed");
    client.send_all(job_request("j1"));
    JsonDoc doc(correlated(client, "j1"));
    auto* result = jfield(doc.root(), "result");
    auto* id = jfield(result, "job_id");
    if (!id) throw std::runtime_error("r2 job missing id");
    if (yyjson_is_str(id)) job.id.assign(yyjson_get_str(id), yyjson_get_len(id));
    else job.id.assign(yyjson_get_raw(id), yyjson_get_len(id));
    const auto height = juint(result, "height");
    if (!height) throw std::runtime_error("r2 job missing height");
    job.height = *height;
}

void submit_ok(TcpClient& client, const ServerJob& job,
               const FixtureData& fixture) {
    client.send_all(submit_request("s1", job.height, "\"" + job.id + "\"",
                                   fixture.nonce, fixture.proof));
    JsonDoc doc(correlated(client, "s1"));
    if (jstring(doc.root(), "result") != std::optional<std::string>{"ok"})
        throw std::runtime_error("r2 submit failed");
}

bool settle(AuthorizedTransportRig& rig, std::uint64_t now_ms,
            int duration_ms = 180) {
    bool got = false;
    const auto deadline = Clock::now() + std::chrono::milliseconds(duration_ms);
    while (Clock::now() < deadline) {
        auto results = rig.drain_raw();
        if (!results.empty()) {
            got = true;
            for (const auto& result : results)
                rig.controller().on_result(result, now_ms);
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    return got;
}

struct RigEnv {
    std::atomic<std::uint64_t> clock_ms{1000};
    std::shared_ptr<MockChainRpcNode> node;
    std::unique_ptr<MockSwapRpcServer> rpc;
    SubmissionBoundaryBarrier barrier;
    CandidateSetup setup;
    MockSubmissionConfig config;
    std::unique_ptr<AuthorizedTransportRig> rig;

    RigEnv(const FixtureData& fixture, SubmissionBoundary target,
           const char* mode = "normal")
        : node(std::make_shared<MockChainRpcNode>(make_template_fixture(fixture))),
          rpc(std::make_unique<MockSwapRpcServer>(
              [this](const MockRpcRequest& request) {
                  return node->handle(request);
              })),
          barrier(target),
          setup(fixture) {
        node->set_mode(mode);
        config = mock_config_for(rpc->port(), setup.expected_hash,
                                 [this] { return clock_ms.load(); });
        config.test_boundary_hook = barrier.hook();
        rig = std::make_unique<AuthorizedTransportRig>(setup, config);
    }
    ~RigEnv() {
        if (rig) rig->transport().request_stop();
        rig.reset();
        if (rpc) rpc->stop();
    }
};

bool has_mock_submission_request(const MockSwapRpcServer& rpc) {
    for (const auto& request : rpc.requests()) {
        if (request.path == "/mock_submitblock" ||
            request.method == "submitblock" ||
            request.method == "submit_block")
            return true;
    }
    return false;
}

void test_actual_server_owner_worker_authority_revocation(
    mp_test::Runner& test, const FixtureData& fixture) {
    auto node = std::make_shared<MockChainRpcNode>(make_template_fixture(fixture));
    const Hash32 expected = compute_canonical_block_hash(fixture.hashing_blob);
    auto rpc = std::make_unique<MockSwapRpcServer>(
        [node](const MockRpcRequest& req) { return node->handle(req); });
    SubmissionBoundaryBarrier worker_barrier(SubmissionBoundary::before_write);
    HookGate authority_hold;
    ServerTestHooks hooks;
    hooks.submission_boundary_hook = worker_barrier.hook();
    hooks.after_authority_update = [&] { authority_hold.hook(); };
    R2ServerHarness harness(r2_server_config(expected, rpc->port()), hooks);
    harness.start();
    MP_CHECK(test, harness.wait_for_log("template_published"));
    TcpClient client = harness.connect_client();
    ServerJob job;
    login_and_job(client, "r2-server.1", job);
    worker_barrier.arm();
    submit_ok(client, job, fixture);
    MP_CHECK(test, worker_barrier.wait_reached(3000));
    MP_EQ(test, node->submit_requests(), 0u);
    MP_CHECK(test, !has_mock_submission_request(*rpc));
    // Deliver an incompatible tip/height to the actual server. Authority
    // transition revokes queued permits and invokes the owner hook before any
    // sink/log/template callbacks or controller tick.
    authority_hold.arm();
    Hash32 alt_top{};
    alt_top.fill(0x77);
    node->set_status(job.height + 1, hash_hex(alt_top), job.height + 1, false);
    MP_CHECK(test, authority_hold.wait_reached(3000));
    worker_barrier.release();
    std::this_thread::sleep_for(std::chrono::milliseconds(120));
    // Worker was released while owner is still held before controller tick;
    // obsolete permit cannot begin transmission.
    MP_EQ(test, node->submit_requests(), 0u);
    MP_CHECK(test, !has_mock_submission_request(*rpc));
    authority_hold.release();
    MP_CHECK(test, harness.wait_for_log("submission_not_sent", 3000));
    harness.stop();
    const auto lifecycle = harness.lifecycle();
    const auto snaps = harness.snapshots();
    MP_EQ(test, lifecycle.cumulative.submission_attempts, 1u);
    MP_EQ(test, lifecycle.cumulative.submission_not_sent, 1u);
    MP_EQ(test, lifecycle.cumulative.daemon_accepted, 0u);
    MP_EQ(test, lifecycle.cumulative.unknown_outcomes, 0u);
    MP_EQ(test, node->submit_requests(), 0u);
    MP_CHECK(test, node->submit_ledger().empty());
    MP_CHECK(test, !has_mock_submission_request(*rpc));
    MP_EQ(test, snaps.size(), 1u);
    if (!snaps.empty()) {
        MP_CHECK(test, snaps[0].state == BlockState::submission_not_sent);
        MP_EQ(test, snaps[0].submission_attempts, 1u);
    }
    const auto metrics = harness.metrics();
    MP_EQ(test, metrics.accepted_shares, 1u); // proof share accepted, no block submit
}

void test_owner_side_authority_refresh_and_revocation_cases(
    mp_test::Runner& test, const FixtureData& fixture) {
    // Same-tip freshness refresh preserves valid authorization.
    {
        RigEnv env(fixture, SubmissionBoundary::before_write);
        env.rig->admit(1000);
        env.barrier.arm();
        env.rig->tick(1000, env.setup.chain);
        MP_CHECK(test, env.barrier.wait_reached());
        auto refreshed = env.setup.chain;
        refreshed.observed_ms = 1001;
        refreshed.tip_deadline_ms = env.setup.chain.tip_deadline_ms + 5000;
        env.clock_ms.store(1001);
        env.rig->controller().apply_owner_authority(refreshed, 1001, true);
        env.barrier.release();
        MP_CHECK(test, settle(*env.rig, 1001, 180));
        MP_EQ(test, env.node->submit_requests(), 1u);
        MP_CHECK(test, env.rig->controller().snapshots()[0].state ==
                           BlockState::accepted);
    }
    // Network difficulty change revokes queued authorization.
    {
        RigEnv env(fixture, SubmissionBoundary::before_write);
        env.rig->admit(1000);
        env.barrier.arm();
        env.rig->tick(1000, env.setup.chain);
        MP_CHECK(test, env.barrier.wait_reached());
        auto changed = env.setup.chain;
        changed.next_difficulty = UInt128::from_u64(3);
        env.clock_ms.store(1001);
        env.rig->controller().apply_owner_authority(changed, 1001, true);
        env.barrier.release();
        MP_CHECK(test, settle(*env.rig, 1001, 180));
        MP_EQ(test, env.node->submit_requests(), 0u);
        MP_CHECK(test, env.rpc->requests().empty());
        MP_CHECK(test, env.rig->controller().snapshots()[0].state ==
                           BlockState::submission_not_sent);
    }
    // Authority withdrawal followed by restoration cannot revive old permit.
    {
        RigEnv env(fixture, SubmissionBoundary::before_write);
        env.rig->admit(1000);
        env.barrier.arm();
        env.rig->tick(1000, env.setup.chain);
        MP_CHECK(test, env.barrier.wait_reached());
        auto withdrawn = env.setup.chain;
        withdrawn.tip_authorized = false;
        withdrawn.synchronized = false;
        env.rig->controller().apply_owner_authority(withdrawn, 1001, false);
        env.rig->controller().apply_owner_authority(env.setup.chain, 1002, true);
        env.clock_ms.store(1002);
        env.barrier.release();
        MP_CHECK(test, settle(*env.rig, 1002, 180));
        MP_EQ(test, env.node->submit_requests(), 0u);
        MP_CHECK(test, env.rpc->requests().empty());
        MP_CHECK(test, env.rig->controller().snapshots()[0].state ==
                           BlockState::submission_not_sent);
    }
    // Authority withdrawal/expiry cannot authorize new transmission: a fresh
    // permit attempt after withdrawal cannot be created, and old permit stays
    // dead.
    {
        RigEnv env(fixture, SubmissionBoundary::before_write);
        env.rig->admit(1000);
        auto withdrawn = env.setup.chain;
        withdrawn.tip_authorized = false;
        withdrawn.synchronized = false;
        env.rig->controller().apply_owner_authority(withdrawn, 1000, false);
        env.rig->tick(1000, withdrawn);
        MP_EQ(test, env.node->submit_requests(), 0u);
        MP_CHECK(test, env.rig->controller().snapshots()[0].state ==
                           BlockState::awaiting_eligibility);
        MP_CHECK(test, env.rig->controller().metrics().cumulative.submission_attempts == 0u);
    }
    // Already-started transmission retains conservative unknown semantics
    // across owner authority withdrawal.
    {
        RigEnv env(fixture, SubmissionBoundary::transmission_started,
                   "lost_ack");
        env.rig->admit(1000);
        env.barrier.arm();
        env.rig->tick(1000, env.setup.chain);
        MP_CHECK(test, env.barrier.wait_reached());
        auto withdrawn = env.setup.chain;
        withdrawn.tip_authorized = false;
        withdrawn.synchronized = false;
        env.rig->controller().apply_owner_authority(withdrawn, 1001, false);
        env.barrier.release();
        MP_CHECK(test, settle(*env.rig, 1001, 220));
        MP_EQ(test, env.node->submit_requests(), 1u);
        MP_CHECK(test, env.rig->controller().snapshots()[0].state ==
                           BlockState::unknown_outcome);
        MP_EQ(test, env.rig->controller().metrics().cumulative.submission_attempts, 1u);
        env.rig->tick(1200, withdrawn);
        MP_EQ(test, env.node->submit_requests(), 1u);
    }
    // Late acknowledgment with incorrect submission stage is rejected.
    {
        RigEnv env(fixture, SubmissionBoundary::dequeue, "lost_ack");
        env.rig->admit(1000);
        env.rig->tick(1000, env.setup.chain);
        SubmissionRpcResult unknown;
        const auto deadline = Clock::now() + std::chrono::seconds(3);
        while (Clock::now() < deadline) {
            auto results = env.rig->drain_raw();
            if (!results.empty()) {
                unknown = results.front();
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        MP_CHECK(test, unknown.submission_outcome ==
                           SubmissionTransportOutcome::unknown);
        env.rig->controller().on_result(unknown, 1001);
        MP_CHECK(test, env.rig->controller().snapshots()[0].state ==
                           BlockState::unknown_outcome);
        auto wrong_stage = unknown;
        wrong_stage.submission_outcome = SubmissionTransportOutcome::accepted;
        wrong_stage.submit_status = "OK";
        wrong_stage.response_received = true;
        wrong_stage.error = RpcError::none;
        wrong_stage.detail.clear();
        wrong_stage.stage = 1;
        env.rig->controller().on_result(wrong_stage, 1002);
        MP_CHECK(test, env.rig->controller().snapshots()[0].state ==
                           BlockState::unknown_outcome);
        auto correct_stage = wrong_stage;
        correct_stage.stage = 0;
        env.rig->controller().on_result(correct_stage, 1003);
        MP_CHECK(test, env.rig->controller().snapshots()[0].state ==
                           BlockState::accepted);
        MP_EQ(test, env.rig->controller().metrics().cumulative.late_acknowledgements, 1u);
    }
}

} // namespace

int main(int argc, char** argv) {
    mp_test::Runner test("mp-block-submission-r2-tests");
    try {
        if (argc < 3)
            throw std::invalid_argument("expected fixture txt/block");
        const auto fixture = load_fixture(argv[1], argv[2]);
        test_actual_server_owner_worker_authority_revocation(test, fixture);
        test_owner_side_authority_refresh_and_revocation_cases(test, fixture);
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << error.what() << '\n';
        return 1;
    }
    return test.finish();
}
