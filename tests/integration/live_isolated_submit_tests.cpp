// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Swap MicroPool contributors
//
// MP-008D2: controlled live-isolated block submission boundary and transport.
#include "block_submission_test_support.hpp"

#include "tst/micropool/block_submission.hpp"
#include "tst/micropool/daemon_bridge.hpp"
#include "tst/micropool/server.hpp"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <filesystem>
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

using Clock = std::chrono::steady_clock;
namespace fs = std::filesystem;

std::string hex32(const Hash32& hash) {
    return encode_hex(std::span<const std::uint8_t>(hash.data(), hash.size()));
}

std::uint64_t fixture_height_value(const FixtureData& fixture) {
    const auto parsed = parse_block_template(fixture.block);
    if (!parsed) throw std::runtime_error("fixture parse failed");
    return parsed.value.coinbase_height;
}

struct JobWire {
    std::string id;
    std::uint64_t height = 0;
    Bytes pre_pow;
};

MockSubmissionConfig live_submission_config(std::uint16_t port) {
    MockSubmissionConfig config;
    config.live_isolated = true;
    config.host = "127.0.0.1";
    config.port = port;
    config.expected_nettype = "fakechain";
    config.request_timeout_ms = 500;
    config.connect_timeout_ms = 100;
    config.max_request_body_bytes = 4 * 1024 * 1024;
    return config;
}

void test_live_transport_validation(mp_test::Runner& test) {
    auto valid = live_submission_config(23456);
    MP_CHECK(test, validate_live_submission_config(valid).ok);
    MP_CHECK(test, submission_transport_isolation_valid(valid));
    MP_CHECK(test, !validate_mock_submission_config(valid).ok);
    auto expect_bad = [&](auto mutate, const char* why) {
        auto config = valid;
        mutate(config);
        const auto result = validate_live_submission_config(config);
        if (result.ok) {
            std::cerr << "expected live transport rejection: " << why << '\n';
            MP_CHECK(test, false);
        } else {
            MP_CHECK(test, !result.error.empty());
            MP_CHECK(test, !submission_transport_isolation_valid(config));
        }
    };
    expect_bad([](MockSubmissionConfig& c) { c.live_isolated = false; }, "not live");
    expect_bad([](MockSubmissionConfig& c) { c.mock_mode = true; }, "mock mode");
    expect_bad([](MockSubmissionConfig& c) { c.host = "0.0.0.0"; }, "nonloopback");
    expect_bad([](MockSubmissionConfig& c) { c.host = "localhost"; }, "hostname");
    expect_bad([](MockSubmissionConfig& c) { c.port = 0; }, "zero port");
    expect_bad([](MockSubmissionConfig& c) { c.port = 19950; }, "default port");
    expect_bad([](MockSubmissionConfig& c) { c.port = 18960; }, "wallet port");
    expect_bad([](MockSubmissionConfig& c) { c.expected_nettype = "mainnet"; }, "mainnet");
    expect_bad([](MockSubmissionConfig& c) { c.expected_nettype = "stagenet"; }, "stagenet");
    expect_bad([](MockSubmissionConfig& c) { c.expected_nettype = "regtest"; }, "regtest");
    expect_bad([](MockSubmissionConfig& c) { c.expected_nettype.clear(); }, "missing nettype");
    expect_bad([](MockSubmissionConfig& c) {
        c.expected_block_hash_hex = std::string(64, 'a');
    }, "mock fixture selection in live");
    auto testnet = valid;
    testnet.expected_nettype = "testnet";
    MP_CHECK(test, validate_live_submission_config(testnet).ok);
    // MP-010A mainnet requires explicit opt-in and allows the standard
    // mainnet daemon RPC port only in that opt-in scope.
    auto mainnet = live_submission_config(19950);
    mainnet.expected_nettype = "mainnet";
    MP_CHECK(test, !validate_live_submission_config(mainnet).ok);
    mainnet.mainnet_opt_in = true;
    MP_CHECK(test, validate_live_submission_config(mainnet).ok);
    mainnet.port = 14650;
    MP_CHECK(test, !validate_live_submission_config(mainnet).ok);
    mainnet.port = 18960;
    MP_CHECK(test, !validate_live_submission_config(mainnet).ok);
    mainnet.port = 19950;
    mainnet.expected_nettype = "stagenet";
    MP_CHECK(test, !validate_live_submission_config(mainnet).ok);
    auto mock = live_submission_config(23456);
    mock.live_isolated = false;
    mock.mock_mode = true;
    mock.expected_nettype.clear();
    mock.expected_block_hash_hex =
        "20e4418abdcfe8fbd23f161fda472625ad9e060b5a51cdf7885480e1a59ddd0e";
    MP_CHECK(test, validate_mock_submission_config(mock).ok);
    MP_CHECK(test, !validate_live_submission_config(mock).ok);
}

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

void expect_ok(TcpClient& client, const std::string& id, const JobWire& job,
               const FixtureData& fixture) {
    client.send_all(submit_request(id, job.height, "\"" + job.id + "\"",
                                   fixture.nonce, fixture.proof));
    JsonDoc doc(correlated(client, id));
    if (jstring(doc.root(), "result") != std::optional<std::string>{"ok"})
        throw std::runtime_error("share not accepted: " + id);
}

class LiveServerHarness {
public:
    LiveServerHarness(ServerConfig config, DaemonBridgeConfig bridge)
        : config_(std::move(config)), bridge_(std::move(bridge)) {}
    ~LiveServerHarness() { stop(); }

    void start() {
        auto source = std::make_unique<DaemonTemplateSource>(bridge_);
        sink_ = new MockCandidateSink(config_.max_candidate_sink_capacity);
        std::unique_ptr<CandidateSink> sink_owner(sink_);
        server_ = std::make_unique<Server>(
            config_, std::move(source), std::move(sink_owner),
            [this](LogLevel, std::string_view line) {
                std::lock_guard<std::mutex> lock(log_mutex_);
                logs_.emplace_back(line);
            });
        std::string error;
        if (!server_->start(error))
            throw std::runtime_error("live server start failed: " + error);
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
            throw std::runtime_error("live client connect failed");
        return client;
    }
    bool wait_for_log(std::string_view needle, int timeout_ms = 5000) {
        const auto deadline = Clock::now() + std::chrono::milliseconds(timeout_ms);
        while (Clock::now() < deadline) {
            {
                std::lock_guard<std::mutex> lock(log_mutex_);
                for (const auto& line : logs_)
                    if (line.find(needle) != std::string::npos) return true;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        return false;
    }
    Server& server() { return *server_; }

private:
    ServerConfig config_;
    DaemonBridgeConfig bridge_;
    std::unique_ptr<Server> server_;
    MockCandidateSink* sink_ = nullptr;
    std::thread thread_;
    std::uint16_t port_ = 0;
    mutable std::mutex log_mutex_;
    std::vector<std::string> logs_;
};

void remove_database_files(const std::string& path) {
    std::error_code ec;
    fs::remove(path, ec);
    fs::remove(path + "-wal", ec);
    fs::remove(path + "-shm", ec);
}

std::uint16_t pick_free_loopback_port() {
    const auto fd = mp_net::open_tcp();
    if (fd == mp_net::invalid_socket)
        throw std::runtime_error("socket failed for free port");
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = 0;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (mp_net::bind_socket(fd, reinterpret_cast<const sockaddr*>(&addr),
                            sizeof(addr)) != 0) {
        mp_net::close_socket(fd);
        throw std::runtime_error("bind failed for free port");
    }
    std::size_t len = sizeof(addr);
    if (mp_net::getsockname_socket(
            fd, reinterpret_cast<sockaddr*>(&addr), &len) != 0) {
        mp_net::close_socket(fd);
        throw std::runtime_error("getsockname failed for free port");
    }
    const std::uint16_t port = ntohs(addr.sin_port);
    mp_net::close_socket(fd);
    if (port == 0) throw std::runtime_error("free port was zero");
    return port;
}

void test_live_submission_end_to_end(mp_test::Runner& test,
                                     const FixtureData& fixture) {
    auto node = std::make_shared<MockChainRpcNode>(make_template_fixture(fixture));
    node->set_nettype("fakechain");
    node->set_allow_json_rpc_submit(true);
    node->set_isolated_single_node_status(true);
    auto rpc = std::make_unique<MockSwapRpcServer>(
        [node](const MockRpcRequest& req) { return node->handle(req); });

    const std::string db_path =
        (fs::temp_directory_path() /
         ("mp008d2_live_" + std::to_string(mp_net::process_id()) + ".db")).string();
    remove_database_files(db_path);

    ServerConfig config;
    config.live_isolated = true;
    config.live_submit_blocks = true;
    config.daemon_rpc_host = "127.0.0.1";
    config.daemon_rpc_port = rpc->port();
    config.daemon_wallet_address = "throwaway-public-address-for-tests";
    config.daemon_expected_nettype = "fakechain";
    config.daemon_single_node = true;
    config.persistence_enabled = true;
    config.persistence_database_path = db_path;
    config.persistence_database_mode = PersistenceDatabaseMode::create_new;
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
    config.template_timestamp_tolerance_ms = 0;
    config.timestamp_refresh_grace_ms = 0;
    config.retry_initial_ms = 10;
    config.retry_max_ms = 80;
    config.reconciliation_interval_ms = 30;
    config.eligibility_retry_ms = 30;
    config.submission_owner_deadline_ms = 3000;
    config.max_pending_template_bytes = 8 * 1024 * 1024;
    MP_CHECK(test, validate_server_config(config).ok);
    DaemonBridgeConfig bridge;
    MP_CHECK(test, make_daemon_bridge_config(config, bridge));

    LiveServerHarness harness(std::move(config), std::move(bridge));
    harness.start();
    try {
        MP_CHECK(test, harness.wait_for_log("template_published"));
        TcpClient client = harness.connect_client();
        client.send_all(login_request("l1", "mp008d2-live.1"));
        JsonDoc login(correlated(client, "l1"));
        MP_CHECK(test, jstring(login.root(), "result") ==
                           std::optional<std::string>{"ok"});
        client.send_all(job_request("j1"));
        JsonDoc job_doc(correlated(client, "j1"));
        auto* result = jfield(job_doc.root(), "result");
        auto* id_val = jfield(result, "job_id");
        auto height = juint(result, "height");
        auto pre_pow = jstring(result, "pre_pow");
        MP_CHECK(test, id_val != nullptr && height.has_value() && pre_pow.has_value());
        std::string job_id;
        if (id_val) {
            if (yyjson_is_str(id_val))
                job_id.assign(yyjson_get_str(id_val), yyjson_get_len(id_val));
            else
                job_id.assign(yyjson_get_raw(id_val), yyjson_get_len(id_val));
        }
        JobWire job{job_id, height.value_or(0), {}};
        MP_CHECK(test, job.height == fixture_height_value(fixture));
        const auto expected_hash = compute_canonical_block_hash(fixture.hashing_blob);
        expect_ok(client, "s1", job, fixture);
        MP_CHECK(test, harness.wait_for_log("daemon_accepted"));
        MP_CHECK(test, harness.wait_for_log("block_confirmed"));
        MP_EQ(test, node->submit_requests(), 1u);
        auto ledger = node->submit_ledger();
        MP_EQ(test, ledger.size(), 1u);
        if (!ledger.empty()) {
            MP_EQ_STRING(test, ledger[0].path, "/json_rpc");
            MP_EQ_STRING(test, ledger[0].outcome, "accepted");
            MP_EQ(test, ledger[0].block_hash_hex, hex32(expected_hash));
        }
        const auto methods = node->method_ledger();
        MP_CHECK(test, std::find(methods.begin(), methods.end(), "submitblock") !=
                           methods.end());
        MP_EQ(test, node->chain_height(), fixture_height_value(fixture) + 1u);
        // Duplicate miner share must not trigger a second submitblock RPC.
        client.send_all(submit_request("s2", job.height, "\"" + job.id + "\"",
                                       fixture.nonce, fixture.proof));
        JsonDoc dup(correlated(client, "s2"));
        const auto dup_result = jstring(dup.root(), "result");
        const auto dup_error = jerror_code(dup.root());
        MP_CHECK(test, dup_result == std::optional<std::string>{"duplicate"} ||
                           dup_result == std::optional<std::string>{"stale"} ||
                           dup_error == std::optional<std::int64_t>{-32503});
        std::this_thread::sleep_for(std::chrono::milliseconds(120));
        MP_EQ(test, node->submit_requests(), 1u);
        harness.stop();
        const auto lifecycle = harness.server().block_lifecycle_metrics();
        MP_CHECK(test, !lifecycle.mock);
        MP_EQ(test, lifecycle.cumulative.submission_attempts, 1u);
        MP_EQ(test, lifecycle.cumulative.daemon_accepted, 1u);
        MP_EQ(test, lifecycle.cumulative.confirmed_blocks, 1u);
        const auto json = harness.server().block_lifecycle_metrics_json();
        MP_CHECK(test, json.find("\"measurement\":\"live_isolated_block_lifecycle\"") !=
                           std::string::npos);
        MP_CHECK(test, json.find("\"mock\":false") != std::string::npos);
    } catch (...) {
        harness.stop();
        rpc->stop();
        remove_database_files(db_path);
        throw;
    }
    rpc->stop();
    rpc.reset();
    remove_database_files(db_path);
}

void test_mainnet_submission_end_to_end(mp_test::Runner& test,
                                        const FixtureData& fixture) {
    auto node = std::make_shared<MockChainRpcNode>(make_template_fixture(fixture));
    node->set_nettype("mainnet");
    node->set_allow_json_rpc_submit(true);
    // MP-REL-003 measured startup shape: synchronized mainnet daemon with a
    // live peer, offline=false, untrusted=false and target_height=0.
    node->set_target_height_exact(0);
    node->set_connected_peers(1, 0);
    auto rpc = std::make_unique<MockSwapRpcServer>(
        [node](const MockRpcRequest& req) { return node->handle(req); });

    const std::string db_path =
        (fs::temp_directory_path() /
         ("mp010a_mainnet_" + std::to_string(mp_net::process_id()) + ".db")).string();
    remove_database_files(db_path);

    ServerConfig config;
    config.mainnet = true;
    config.live_submit_blocks = true;
    config.daemon_rpc_host = "127.0.0.1";
    config.daemon_rpc_port = rpc->port();
    config.daemon_wallet_address = "public-mainnet-address-for-tests";
    config.daemon_expected_nettype = "mainnet";
    config.bind_address = "127.0.0.1";
    config.port = pick_free_loopback_port();
    config.persistence_enabled = true;
    config.persistence_database_path = db_path;
    config.persistence_database_mode = PersistenceDatabaseMode::create_new;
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
    config.template_timestamp_tolerance_ms = 0;
    config.timestamp_refresh_grace_ms = 0;
    config.retry_initial_ms = 10;
    config.retry_max_ms = 80;
    config.reconciliation_interval_ms = 30;
    config.eligibility_retry_ms = 30;
    config.submission_owner_deadline_ms = 3000;
    config.max_pending_template_bytes = 8 * 1024 * 1024;
    MP_CHECK(test, validate_server_config(config).ok);
    DaemonBridgeConfig bridge;
    MP_CHECK(test, make_daemon_bridge_config(config, bridge));

    LiveServerHarness harness(std::move(config), std::move(bridge));
    harness.start();
    try {
        MP_CHECK(test, harness.wait_for_log("template_published"));
        TcpClient client = harness.connect_client();
        client.send_all(login_request("l1", "mp010a-mainnet.1"));
        JsonDoc login(correlated(client, "l1"));
        MP_CHECK(test, jstring(login.root(), "result") ==
                           std::optional<std::string>{"ok"});
        client.send_all(job_request("j1"));
        JsonDoc job_doc(correlated(client, "j1"));
        auto* result = jfield(job_doc.root(), "result");
        auto* id_val = jfield(result, "job_id");
        auto height = juint(result, "height");
        auto pre_pow = jstring(result, "pre_pow");
        MP_CHECK(test, id_val != nullptr && height.has_value() && pre_pow.has_value());
        std::string job_id;
        if (id_val) {
            if (yyjson_is_str(id_val))
                job_id.assign(yyjson_get_str(id_val), yyjson_get_len(id_val));
            else
                job_id.assign(yyjson_get_raw(id_val), yyjson_get_len(id_val));
        }
        JobWire job{job_id, height.value_or(0), {}};
        MP_CHECK(test, job.height == fixture_height_value(fixture));
        const auto expected_hash = compute_canonical_block_hash(fixture.hashing_blob);
        expect_ok(client, "s1", job, fixture);
        MP_CHECK(test, harness.wait_for_log("daemon_accepted"));
        MP_CHECK(test, harness.wait_for_log("block_confirmed"));
        MP_EQ(test, node->submit_requests(), 1u);
        auto ledger = node->submit_ledger();
        MP_EQ(test, ledger.size(), 1u);
        if (!ledger.empty()) {
            MP_EQ_STRING(test, ledger[0].path, "/json_rpc");
            MP_EQ_STRING(test, ledger[0].outcome, "accepted");
            MP_EQ(test, ledger[0].block_hash_hex, hex32(expected_hash));
        }
        MP_EQ(test, node->chain_height(), fixture_height_value(fixture) + 1u);
        harness.stop();
        const auto lifecycle = harness.server().block_lifecycle_metrics();
        MP_CHECK(test, !lifecycle.mock);
        MP_CHECK(test, lifecycle.mainnet);
        MP_EQ(test, lifecycle.cumulative.submission_attempts, 1u);
        MP_EQ(test, lifecycle.cumulative.daemon_accepted, 1u);
        MP_EQ(test, lifecycle.cumulative.confirmed_blocks, 1u);
        const auto json = harness.server().block_lifecycle_metrics_json();
        MP_CHECK(test, json.find("\"measurement\":\"mainnet_block_lifecycle\"") !=
                           std::string::npos);
        MP_CHECK(test, json.find("\"mainnet\":true") != std::string::npos);
    } catch (...) {
        harness.stop();
        rpc->stop();
        remove_database_files(db_path);
        throw;
    }
    rpc->stop();
    rpc.reset();
    remove_database_files(db_path);
}

class LiveControllerRig {
public:
    LiveControllerRig(CandidateSetup& setup, MockSubmissionConfig config)
        : setup_(setup),
          transport_(std::make_unique<MockSubmissionTransport>(std::move(config))),
          controller_(std::make_unique<BlockSubmissionController>(
              *setup.registry, limits_, true,
              [this](const SubmissionRpcCommand& command, std::string& error) {
                  return transport_->enqueue(command, error);
              },
              BlockLifecycleLogSink{}, transport_->session_id(), std::string{},
              BlockPersistenceHooks{}, std::function<std::uint64_t()>{}, true,
              "fakechain")) {}

    CandidateSetup& setup() { return setup_; }
    MockSubmissionTransport& transport() { return *transport_; }
    BlockSubmissionController& controller() { return *controller_; }

    SubmissionRpcResult run_one(std::uint64_t now_ms) {
        controller_->admit_candidate(*setup_.receipt, setup_.built, setup_.chain,
                                     now_ms, std::nullopt);
        controller_->tick(now_ms, setup_.chain, true);
        const auto deadline = Clock::now() + std::chrono::seconds(3);
        while (Clock::now() < deadline) {
            std::vector<SubmissionRpcResult> results;
            if (transport_->drain_results(results) && !results.empty())
                return results.front();
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        throw std::runtime_error("live transport result timeout");
    }

private:
    CandidateSetup& setup_;
    BlockLifecycleLimits limits_{};
    std::unique_ptr<MockSubmissionTransport> transport_;
    std::unique_ptr<BlockSubmissionController> controller_;
};

void test_live_preflight_rejects_stale_parent_or_wrong_nettype(
    mp_test::Runner& test, const FixtureData& fixture) {
    for (int scenario = 0; scenario < 3; ++scenario) {
        auto node = std::make_shared<MockChainRpcNode>(make_template_fixture(fixture));
        node->set_nettype("fakechain");
        node->set_allow_json_rpc_submit(true);
        auto rpc = std::make_unique<MockSwapRpcServer>(
            [node](const MockRpcRequest& req) { return node->handle(req); });
        CandidateSetup setup(fixture);
        auto config = live_submission_config(rpc->port());
        config.clock = [] { return std::uint64_t{1000}; };
        SubmissionBoundaryBarrier barrier(SubmissionBoundary::dequeue);
        config.test_boundary_hook = barrier.hook();
        LiveControllerRig rig(setup, std::move(config));
        barrier.arm();
        // The worker blocks at dequeue before execute(); the controller also
        // needs a tick, which happens inside run_one before the worker result.
        rig.controller().admit_candidate(*setup.receipt, setup.built, setup.chain,
                                         1000, std::nullopt);
        rig.controller().tick(1000, setup.chain, true);
        MP_CHECK(test, barrier.wait_reached(2000));
        if (scenario == 0) {
            Hash32 bad_top{};
            bad_top.fill(0x7a);
            node->set_status(setup.height, hex32(bad_top), setup.height, false);
        } else if (scenario == 1) {
            node->set_nettype("mainnet");
        } else {
            // Zero target without a connected peer is not proof of sync.
            node->set_target_height_exact(0);
            node->set_connected_peers(0, 0);
        }
        barrier.release();
        SubmissionRpcResult result;
        const auto deadline = Clock::now() + std::chrono::seconds(3);
        bool got = false;
        while (Clock::now() < deadline) {
            std::vector<SubmissionRpcResult> results;
            if (rig.transport().drain_results(results) && !results.empty()) {
                result = results.front();
                got = true;
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        MP_CHECK(test, got);
        if (got) {
            MP_EQ(test, static_cast<int>(result.submission_outcome),
                  static_cast<int>(SubmissionTransportOutcome::not_submitted));
            MP_CHECK(test, result.detail.find("live_preflight_rejected") !=
                               std::string::npos);
            if (scenario == 2)
                MP_CHECK(test, result.detail.find("daemon_not_synchronized") !=
                                   std::string::npos);
            rig.controller().on_result(result, 1001);
        }
        MP_EQ(test, node->submit_requests(), 0u);
        const auto metrics = rig.controller().metrics();
        MP_CHECK(test, !metrics.mock);
        MP_EQ(test, metrics.cumulative.submission_attempts, 1u);
        MP_EQ(test, metrics.cumulative.submission_not_sent, 1u);
        MP_EQ(test, metrics.cumulative.daemon_accepted, 0u);
        rpc->stop();
        rpc.reset();
    }
}

} // namespace

int main(int argc, char** argv) {
    mp_test::Runner test("mp-live-isolated-submit-tests");
    try {
        if (argc < 3) throw std::invalid_argument("expected fixture txt and block paths");
        const auto fixture = mp_server_test::load_fixture(argv[1], argv[2]);
        test_live_transport_validation(test);
        test_live_submission_end_to_end(test, fixture);
        test_mainnet_submission_end_to_end(test, fixture);
        test_live_preflight_rejects_stale_parent_or_wrong_nettype(test, fixture);
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << error.what() << '\n';
        return 1;
    }
    return test.finish();
}
