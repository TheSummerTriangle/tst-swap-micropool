// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Swap MicroPool contributors
#include "daemon_test_support.hpp"
#include "tst/micropool/daemon_bridge.hpp"
#include "tst/micropool/server.hpp"
#include "test_support.hpp"

#include <chrono>
#include <cstdint>
#include <iostream>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

using namespace tst::micropool;
using namespace mp_daemon_test;

namespace {

class DaemonServerHarness {
public:
    DaemonServerHarness(ServerConfig server_config, DaemonBridgeConfig bridge_config)
        : server_config_(std::move(server_config)),
          bridge_config_(std::move(bridge_config)) {}

    ~DaemonServerHarness() { stop(); }

    void start() {
        auto source = std::make_unique<DaemonTemplateSource>(bridge_config_);
        source_raw_ = source.get();
        sink_ = new MockCandidateSink(server_config_.max_candidate_sink_capacity);
        std::unique_ptr<CandidateSink> sink_owner(sink_);
        server_ = std::make_unique<Server>(
            server_config_, std::move(source), std::move(sink_owner),
            [this](LogLevel level, std::string_view line) {
                std::lock_guard<std::mutex> lock(log_mutex_);
                logs_.push_back(LogEntry{level, std::string(line)});
            });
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
                    if (entry.line.find(needle) != std::string::npos)
                        return true;
                }
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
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
    MockCandidateSink& sink() { return *sink_; }
    DaemonTemplateSource& source() { return *source_raw_; }
    ServerMetrics metrics() { return server_->metrics(); }
    std::string bridge_telemetry() { return server_->bridge_telemetry_json(); }

    struct LogEntry {
        LogLevel level;
        std::string line;
    };

private:
    ServerConfig server_config_;
    DaemonBridgeConfig bridge_config_;
    std::unique_ptr<Server> server_;
    DaemonTemplateSource* source_raw_ = nullptr;
    MockCandidateSink* sink_ = nullptr;
    std::thread thread_;
    std::uint16_t port_ = 0;
    mutable std::mutex log_mutex_;
    std::vector<LogEntry> logs_;
};

ServerConfig pipeline_server_config() {
    ServerConfig config;
    config.mock_mode = true;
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
    // MP-008D1: timestamp-only variants stand in for different templates in
    // these MP-004/MP-008B republish/stale tests; disable predecessor credit.
    config.timestamp_refresh_grace_ms = 0;
    return config;
}

DaemonBridgeConfig pipeline_bridge_config(std::uint16_t port) {
    DaemonBridgeConfig config;
    config.host = "127.0.0.1";
    config.port = port;
    config.wallet_address = "mock-wallet-address";
    config.tip_poll_interval_ms = 20;
    config.template_poll_interval_ms = 20;
    config.request_timeout_ms = 150;
    config.connect_timeout_ms = 50;
    config.status_stale_ms = 100;
    config.template_freshness_ms = 2000;
    config.outage_invalidate_ms = 400;
    // MP-008B: these tests force a same-parent republish with a timestamp-only
    // variant, so they pin the tolerance to 0 (MP-004 behaviour). The default
    // refresh behaviour is covered by test_timestamp_only_refresh.
    config.template_timestamp_tolerance_ms = 0;
    config.retry_initial_ms = 10;
    config.retry_max_ms = 80;
    config.max_pending_template_bytes = 8 * 1024 * 1024;
    return config;
}

struct JobWire {
    std::string id;
    std::uint64_t height = 0;
    Bytes pre_pow;
    UInt128 difficulty{};
};

JobWire parse_job_wire(const std::string& line) {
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
    auto* difficulty = jfield(result, "difficulty");
    if (!difficulty) throw std::runtime_error("missing difficulty");
    std::string_view diff_raw;
    if (yyjson_is_raw(difficulty))
        diff_raw = {yyjson_get_raw(difficulty), yyjson_get_len(difficulty)};
    else if (yyjson_is_str(difficulty))
        diff_raw = {yyjson_get_str(difficulty), yyjson_get_len(difficulty)};
    else
        throw std::runtime_error("bad difficulty");
    const auto parsed_diff = parse_uint128_decimal(diff_raw);
    if (!parsed_diff) throw std::runtime_error("bad difficulty value");
    job.difficulty = parsed_diff.value;
    return job;
}

void login(TcpClient& client, const std::string& label) {
    client.send_all(login_request("login-1", label));
    JsonDoc doc(read_line_required(client));
    if (jstring(doc.root(), "result") != std::optional<std::string>{"ok"})
        throw std::runtime_error("login failed");
}

JobWire request_job(TcpClient& client, const std::string& request_id) {
    client.send_all(job_request(request_id));
    return parse_job_wire(read_line_required(client, 3000));
}

JobWire read_job_push(TcpClient& client, int timeout_ms = 4000) {
    const auto line = read_line_required(client, timeout_ms);
    JsonDoc doc(line);
    if (jstring(doc.root(), "id") != std::optional<std::string>{"Stratum"} ||
        jstring(doc.root(), "method") != std::optional<std::string>{"getjobtemplate"})
        throw std::runtime_error("expected push, got: " + line);
    return parse_job_wire(line);
}

void expect_submit(TcpClient& client, const std::string& id, std::uint64_t height,
                   const std::string& job_id, std::uint32_t nonce,
                   const ProofEdges& proof, std::string_view expected_result) {
    client.send_all(submit_request(id, height, "\"" + job_id + "\"", nonce, proof));
    const auto line = read_line_required(client, 3000);
    JsonDoc doc(line);
    if (jstring(doc.root(), "id") != std::optional<std::string>{id} ||
        jstring(doc.root(), "result") != std::optional<std::string>{expected_result} ||
        !jnull(doc.root(), "error")) {
        throw std::runtime_error("unexpected submit response: " + line);
    }
}

void expect_submit_error(TcpClient& client, const std::string& id,
                         std::uint64_t height, const std::string& job_id,
                         std::uint32_t nonce, const ProofEdges& proof,
                         std::int64_t code) {
    client.send_all(submit_request(id, height, "\"" + job_id + "\"", nonce, proof));
    const auto line = read_line_required(client, 3000);
    JsonDoc doc(line);
    if (jstring(doc.root(), "id") != std::optional<std::string>{id} ||
        jerror_code(doc.root()) != std::optional<std::int64_t>{code}) {
        throw std::runtime_error("unexpected submit error response: " + line);
    }
}

void test_normal_pipeline_and_candidate(mp_test::Runner& test,
                                        const FixtureData& fixture) {
    auto node = std::make_shared<MockSwapNode>(make_template_fixture(fixture));
    MockSwapRpcServer rpc_server([node](const MockRpcRequest& request) {
        return node->handle(request);
    });
    DaemonServerHarness harness(pipeline_server_config(),
                                pipeline_bridge_config(rpc_server.port()));
    harness.start();
    MP_CHECK(test, harness.wait_for_log("template_published"));
    TcpClient client = harness.connect_client();
    login(client, "pipeline.100");
    const auto job = request_job(client, "job-1");
    MP_EQ(test, job.height, 16276122u);
    MP_CHECK(test, job.pre_pow == fixture.hashing_blob);
    // Advertised share difficulty is clamped to the exact daemon network
    // difficulty parsed from the wide difficulty fields.
    MP_CHECK(test, job.difficulty == UInt128::from_u64(2));

    expect_submit(client, "submit-1", job.height, job.id, fixture.nonce,
                  fixture.proof, "ok");
    MP_CHECK(test, harness.wait_until([&] {
        return harness.sink().admitted_count() == 1u;
    }));
    const auto records = harness.sink().records();
    MP_EQ(test, records.size(), 1u);
    if (records.size() == 1) {
        const auto& record = records.front();
        MP_CHECK(test, record.serialized_block == fixture.block);
        MP_CHECK(test, record.hashing_blob == fixture.hashing_blob);
        MP_CHECK(test, record.independently_verified);
        MP_CHECK(test, record.correctly_constructed);
        MP_CHECK(test, record.mock_admitted);
        MP_CHECK(test, record.source_job_active);
        MP_CHECK(test, record.parent_eligibility ==
                           ParentEligibility::current_parent_eligible);
        MP_CHECK(test, !record.requires_canonical_chain_check);
        MP_CHECK(test, record.original_template != nullptr);
        MP_CHECK(test, record.template_id ==
                           (record.original_template
                                ? record.original_template->template_id()
                                : std::string{}));
    }
    harness.stop();
    const auto bridge = harness.bridge_telemetry();
    const auto metrics = harness.metrics();
    MP_EQ(test, metrics.accepted_shares, 1u);
    MP_EQ(test, metrics.candidate_discoveries, 1u);
    MP_EQ(test, metrics.candidate_verified, 1u);
    MP_EQ(test, metrics.candidate_constructed, 1u);
    MP_EQ(test, metrics.mock_sink_admissions, 1u);
    MP_EQ(test, metrics.candidate_parent_current_eligible, 1u);
    MP_EQ(test, metrics.candidate_parent_same_parent_superseded, 0u);
    MP_EQ(test, metrics.candidate_parent_incompatible, 0u);
    MP_EQ(test, metrics.candidate_parent_unknown, 0u);
    MP_CHECK(test, metrics.template_admissions >= 1u);
    MP_CHECK(test, metrics.template_initial_publications >= 1u);
    MP_CHECK(test, metrics.aggregate_template_bytes_high_water > 0u);
    MP_CHECK(test, metrics.unique_templates_accounted >= 1u);
    MP_CHECK(test, bridge.find("\"state\":\"stopping\"") != std::string::npos);
    MP_CHECK(test, bridge.find("\"observed_height\":16276122") != std::string::npos);
    MP_CHECK(test, bridge.find("\"template_available\":true") != std::string::npos);
    MP_CHECK(test, bridge.find("\"template_publishes\":1") != std::string::npos);
    MP_CHECK(test, bridge.find("\"rpc_latency_samples\":") != std::string::npos);
    MP_CHECK(test, bridge.find("\"tip_to_template_samples\":") != std::string::npos);
    MP_CHECK(test, bridge.find("mock-wallet-address") == std::string::npos);
}

void test_rapid_replacement_stale_candidate_and_recovery(
    mp_test::Runner& test, const FixtureData& fixture22,
    const FixtureData& fixture23) {
    auto node = std::make_shared<MockSwapNode>(make_template_fixture(fixture22));
    auto rpc_server = std::make_unique<MockSwapRpcServer>(
        [node](const MockRpcRequest& request) { return node->handle(request); });
    const auto rpc_port = rpc_server->port();
    DaemonServerHarness harness(pipeline_server_config(),
                                pipeline_bridge_config(rpc_port));
    harness.start();
    MP_CHECK(test, harness.wait_for_log("template_published"));
    TcpClient a = harness.connect_client();
    TcpClient b = harness.connect_client();
    login(a, "rapid-a.1");
    login(b, "rapid-b.1");
    const auto old_a = request_job(a, "job-a");
    const auto old_b = request_job(b, "job-b");
    MP_CHECK(test, old_a.id != old_b.id);
    MP_CHECK(test, old_a.pre_pow == fixture22.hashing_blob);

    // Same-parent template update: both subscribed workers receive fresh work
    // without polling. Old work is superseded but its original-template
    // network candidate remains constructible in the mock sink.
    const auto same_parent = make_same_parent_variant(
        make_template_fixture(fixture22), 1);
    node->set_template_preserve_status(same_parent);
    const auto new_a = read_job_push(a);
    const auto new_b = read_job_push(b);
    MP_CHECK(test, new_a.id != old_a.id && new_b.id != old_b.id);
    MP_CHECK(test, new_a.height == 16276122u && new_b.height == 16276122u);
    MP_CHECK(test, new_a.pre_pow != old_a.pre_pow);
    expect_submit(a, "stale-old-a", old_a.height, old_a.id, fixture22.nonce,
                  fixture22.proof, "stale");
    MP_CHECK(test, harness.wait_until([&] {
        return harness.sink().admitted_count() == 1u;
    }));
    const auto stale_records = harness.sink().records();
    MP_EQ(test, stale_records.size(), 1u);
    if (stale_records.size() == 1) {
        const auto& record = stale_records.front();
        MP_CHECK(test, record.serialized_block == fixture22.block);
        MP_CHECK(test, !record.source_job_active);
        MP_CHECK(test, record.parent_eligibility ==
                           ParentEligibility::same_parent_superseded);
        MP_CHECK(test, record.requires_canonical_chain_check);
        MP_CHECK(test, record.original_template != nullptr);
        MP_CHECK(test, record.mock_admitted);
    }

    // Rapid height advancement: old jobs become stale, fresh jobs are pushed.
    node->set_template(make_template_fixture(fixture23));
    const auto advance_a = read_job_push(a);
    const auto advance_b = read_job_push(b);
    MP_EQ(test, advance_a.height, 16276123u);
    MP_EQ(test, advance_b.height, 16276123u);
    MP_CHECK(test, advance_a.id != new_a.id);
    MP_CHECK(test, advance_b.id != new_b.id);
    // Current work is active; old work is stale.
    expect_submit_error(a, "active-check", advance_a.height, advance_a.id,
                        4294967295u, ProofEdges{}, -32502);
    expect_submit(a, "old-b-stale", new_b.height, new_b.id, 4294967295u,
                  ProofEdges{}, "stale");

    // Invalid template response is rejected while current work stays active.
    node->set_mode("bad_hashing");
    MP_CHECK(test, harness.wait_for_log("template_rejected", 4000));
    expect_submit_error(a, "still-active", advance_a.height, advance_a.id,
                        1, ProofEdges{}, -32502);
    node->set_mode("none");

    // Daemon disappearance invalidates work; daemon recovery on a lower-height
    // chain is verified, rebuilds work and pushes it to both subscribed workers.
    rpc_server->stop();
    rpc_server.reset();
    MP_CHECK(test, harness.wait_for_log("template_unavailable", 4000));
    expect_submit(a, "outage-stale", advance_a.height, advance_a.id, 1,
                  ProofEdges{}, "stale");
    node->set_template(make_template_fixture(fixture22));
    auto recovered_rpc = std::make_unique<MockSwapRpcServer>(
        [node](const MockRpcRequest& request) { return node->handle(request); },
        rpc_port);
    // Reads observe the newest push after bridge recovery publication.
    const auto recovery_a = read_job_push(a);
    const auto recovery_b = read_job_push(b);
    MP_EQ(test, recovery_a.height, 16276122u);
    MP_EQ(test, recovery_b.height, 16276122u);
    MP_CHECK(test, recovery_a.id != advance_a.id);
    MP_CHECK(test, recovery_b.id != advance_b.id);

    harness.stop();
    const auto metrics = harness.metrics();
    MP_CHECK(test, metrics.candidate_parent_same_parent_superseded >= 1u);
    MP_CHECK(test, metrics.stale_shares >= 2u);
    MP_CHECK(test, metrics.template_rejections >= 1u);
    MP_CHECK(test, metrics.template_unavailable >= 1u);
    MP_CHECK(test, metrics.template_reorganizations >= 1u);
    MP_CHECK(test, metrics.template_lower_height_transitions >= 1u);
    MP_CHECK(test, metrics.job_broadcasts >= 6u);
    const auto bridge = harness.bridge_telemetry();
    MP_CHECK(test, bridge.find("\"outage_invalidations\":1") != std::string::npos);
    MP_CHECK(test, bridge.find("\"invalid_templates\":") != std::string::npos);
    MP_CHECK(test, bridge.find("\"reconnects\":") != std::string::npos);
}

void test_miner_responsiveness_during_delayed_rpc(mp_test::Runner& test,
                                                  const FixtureData& fixture) {
    auto node = std::make_shared<MockSwapNode>(make_template_fixture(fixture));
    MockSwapRpcServer rpc_server([node](const MockRpcRequest& request) {
        return node->handle(request);
    });
    auto server_config = pipeline_server_config();
    auto bridge_config = pipeline_bridge_config(rpc_server.port());
    bridge_config.request_timeout_ms = 1000;
    bridge_config.status_stale_ms = 2000;
    bridge_config.outage_invalidate_ms = 3000;
    bridge_config.template_freshness_ms = 5000;
    DaemonServerHarness harness(server_config, bridge_config);
    harness.start();
    MP_CHECK(test, harness.wait_for_log("template_published"));
    TcpClient client = harness.connect_client();
    login(client, "responsive.1");
    const auto job = request_job(client, "job-1");
    MP_CHECK(test, job.pre_pow == fixture.hashing_blob);

    node->set_status_delay_ms(300);
    const auto requests_before = node->info_requests();
    // The mock node increments its request counter before sleeping for the
    // delayed status response, so this proves an RPC is in flight.
    MP_CHECK(test, harness.wait_until([&] {
        return node->info_requests() > requests_before;
    }, 2000));
    const auto start = std::chrono::steady_clock::now();
    expect_submit_error(client, "fast-invalid", job.height, job.id, 1,
                        ProofEdges{}, -32502);
    client.send_all(job_request("fast-job"));
    const auto job_line = read_line_required(client, 3000);
    JsonDoc doc(job_line);
    MP_CHECK(test, jstring(doc.root(), "id") == std::optional<std::string>{"fast-job"});
    const auto elapsed_ms =
        std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - start).count();
    MP_CHECK(test, elapsed_ms < 150);
    node->set_status_delay_ms(0);
    const auto delayed_count = node->info_requests();
    MP_CHECK(test, harness.wait_until([&] {
        return node->info_requests() > delayed_count;
    }, 4000));
    harness.stop();
    const auto metrics = harness.metrics();
    MP_CHECK(test, metrics.accepted_shares == 0u);
    MP_CHECK(test, metrics.rejected_shares >= 1u);
    MP_CHECK(test, metrics.template_admission_latency_samples >= 1u);
}

} // namespace

int main(int argc, char** argv) {
    mp_test::Runner test("mp-daemon-bridge-pipeline-tests");
    try {
        if (argc < 5) throw std::invalid_argument("expected two fixture txt/block pairs");
        const auto fixture22 = load_fixture(argv[1], argv[2]);
        const auto fixture23 = load_fixture(argv[3], argv[4]);
        test_normal_pipeline_and_candidate(test, fixture22);
        test_rapid_replacement_stale_candidate_and_recovery(test, fixture22,
                                                            fixture23);
        test_miner_responsiveness_during_delayed_rpc(test, fixture22);
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << error.what() << '\n';
        return 1;
    }
    return test.finish();
}
