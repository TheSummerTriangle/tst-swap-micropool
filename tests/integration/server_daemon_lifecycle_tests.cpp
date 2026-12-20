// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Swap MicroPool contributors
#include "daemon_test_support.hpp"
#include "tst/micropool/daemon_bridge.hpp"
#include "tst/micropool/server.hpp"
#include "test_support.hpp"

#include <algorithm>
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
    DaemonServerHarness(ServerConfig server_config, DaemonBridgeConfig bridge_config,
                        ServerMonotonicClock monotonic_clock = {},
                        ServerTestHooks hooks = {})
        : server_config_(std::move(server_config)),
          bridge_config_(std::move(bridge_config)),
          monotonic_clock_(std::move(monotonic_clock)),
          hooks_(std::move(hooks)) {}
    ~DaemonServerHarness() { stop(); }

    void start() {
        auto source = std::make_unique<DaemonTemplateSource>(
            bridge_config_, monotonic_clock_);
        sink_ = new MockCandidateSink(server_config_.max_candidate_sink_capacity);
        std::unique_ptr<CandidateSink> sink_owner(sink_);
        server_ = std::make_unique<Server>(
            server_config_, std::move(source), std::move(sink_owner),
            [this](LogLevel, std::string_view line) {
                std::lock_guard<std::mutex> lock(log_mutex_);
                logs_.emplace_back(line);
            },
            monotonic_clock_, hooks_);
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
        if (!client.connect(port_, 1500)) throw std::runtime_error("connect failed");
        return client;
    }
    bool wait_for_log(std::string_view needle, int timeout_ms = 5000) {
        return wait_until([&] { return log_count(needle) > 0; }, timeout_ms);
    }
    template <typename Predicate>
    bool wait_until(Predicate&& predicate, int timeout_ms = 5000) {
        const auto deadline = std::chrono::steady_clock::now() +
                              std::chrono::milliseconds(timeout_ms);
        while (std::chrono::steady_clock::now() < deadline) {
            if (predicate()) return true;
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        return predicate();
    }
    MockCandidateSink& sink() { return *sink_; }
    ServerMetrics metrics() { return server_->metrics(); }
    std::string bridge_telemetry() { return server_->bridge_telemetry_json(); }
    std::size_t log_count(std::string_view needle) {
        std::lock_guard<std::mutex> lock(log_mutex_);
        std::size_t count = 0;
        for (const auto& line : logs_)
            if (line.find(needle) != std::string::npos) ++count;
        return count;
    }

private:
    ServerConfig server_config_;
    DaemonBridgeConfig bridge_config_;
    ServerMonotonicClock monotonic_clock_;
    ServerTestHooks hooks_;
    std::unique_ptr<Server> server_;
    MockCandidateSink* sink_ = nullptr;
    std::thread thread_;
    std::uint16_t port_ = 0;
    mutable std::mutex log_mutex_;
    std::vector<std::string> logs_;
};

ServerConfig server_config() {
    ServerConfig config;
    config.mock_mode = true;
    config.nonce_epoch = 0; // historical fixture namespace (explicit volatile epoch)
    config.nonce_first_sequence = 176515;
    config.job_ttl_ms = 0;
    config.log_level = LogLevel::info;
    config.max_connections = 16;
    config.max_authenticated_sessions = 16;
    config.max_history = 64;
    // MP-008B/MP-008D1: these tests use timestamp-only variants as "a
    // different template", so disable predecessor credit and keep the
    // MP-004 stale-on-republish expectation. Dedicated predecessor-credit
    // coverage lives in mp-server-authority-deadline.
    config.timestamp_refresh_grace_ms = 0;
    return config;
}

DaemonBridgeConfig bridge_config(std::uint16_t port) {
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
    // MP-008B: this test uses timestamp-only variants as 'a different
    // template', so it pins the refresh tolerance to 0 (MP-004 behaviour).
    config.template_timestamp_tolerance_ms = 0;
    config.retry_initial_ms = 10;
    config.retry_max_ms = 80;
    return config;
}

struct JobWire {
    std::string id;
    std::uint64_t height = 0;
    Bytes pre_pow;
};

JobWire parse_job_wire(const std::string& line) {
    JsonDoc doc(line);
    auto* result = jfield(doc.root(), "result");
    if (!result || !yyjson_is_obj(result))
        throw std::runtime_error("missing job result");
    JobWire job;
    auto* id = jfield(result, "job_id");
    if (!id) throw std::runtime_error("missing job id");
    if (yyjson_is_str(id)) job.id.assign(yyjson_get_str(id), yyjson_get_len(id));
    else job.id.assign(yyjson_get_raw(id), yyjson_get_len(id));
    const auto height = juint(result, "height");
    if (!height) throw std::runtime_error("missing height");
    job.height = *height;
    const auto pre = jstring(result, "pre_pow");
    const auto decoded = pre ? decode_hex(*pre, max_pre_pow_bytes) : std::nullopt;
    if (!decoded) throw std::runtime_error("bad pre_pow");
    job.pre_pow = *decoded;
    return job;
}

JobWire login_and_get_job(TcpClient& client, const std::string& label) {
    client.send_all(login_request("login", label));
    JsonDoc login_doc(read_line_required(client));
    if (jstring(login_doc.root(), "result") != std::optional<std::string>{"ok"})
        throw std::runtime_error("login failed");
    client.send_all(job_request("job"));
    return parse_job_wire(read_line_required(client, 3000));
}

JobWire read_job_push(TcpClient& client) {
    const auto line = read_line_required(client, 4000);
    JsonDoc doc(line);
    if (jstring(doc.root(), "id") != std::optional<std::string>{"Stratum"})
        throw std::runtime_error("expected job push");
    return parse_job_wire(line);
}

void expect_submit_stale(TcpClient& client, std::uint64_t height,
                         const std::string& job_id, std::uint32_t nonce,
                         const ProofEdges& proof) {
    client.send_all(submit_request("submit-stale", height, "\"" + job_id + "\"",
                                   nonce, proof));
    JsonDoc doc(read_line_required(client, 3000));
    if (jstring(doc.root(), "result") != std::optional<std::string>{"stale"})
        throw std::runtime_error("expected stale submit result");
}

void expect_submit_error(TcpClient& client, std::uint64_t height,
                         const std::string& job_id, std::uint32_t nonce,
                         const ProofEdges& proof, std::int64_t code) {
    client.send_all(submit_request("submit-err", height, "\"" + job_id + "\"",
                                   nonce, proof));
    JsonDoc doc(read_line_required(client, 3000));
    if (jerror_code(doc.root()) != std::optional<std::int64_t>{code})
        throw std::runtime_error("expected submit error");
}

void test_unknown_and_incompatible_parent_candidates(
    mp_test::Runner& test, const FixtureData& fixture22,
    const FixtureData& fixture23) {
    // Unknown parent: daemon becomes unsynchronized and clears authoritative
    // tip; a late historical network candidate remains preserved with
    // unknown-parent classification.
    {
        auto node = std::make_shared<MockSwapNode>(make_template_fixture(fixture22));
        MockSwapRpcServer rpc([node](const MockRpcRequest& request) {
            return node->handle(request);
        });
        DaemonServerHarness harness(server_config(), bridge_config(rpc.port()));
        harness.start();
        MP_CHECK(test, harness.wait_for_log("template_published"));
        TcpClient client = harness.connect_client();
        const auto job = login_and_get_job(client, "unknown.1");
        MP_CHECK(test, job.pre_pow == fixture22.hashing_blob);
        node->set_mode("unsync");
        MP_CHECK(test, harness.wait_for_log("template_unavailable", 4000));
        expect_submit_stale(client, job.height, job.id, fixture22.nonce,
                            fixture22.proof);
        MP_CHECK(test, mp_server_test::wait_until([&] {
            return harness.sink().admitted_count() == 1u;
        }));
        const auto records = harness.sink().records();
        MP_EQ(test, records.size(), 1u);
        if (records.size() == 1) {
            const auto& record = records.front();
            MP_CHECK(test, record.serialized_block == fixture22.block);
            MP_CHECK(test, record.original_template != nullptr);
            MP_CHECK(test, record.parent_eligibility ==
                               ParentEligibility::unknown_parent);
            MP_CHECK(test, record.requires_canonical_chain_check);
            MP_CHECK(test, record.independently_verified);
        }
        harness.stop();
        const auto metrics = harness.metrics();
        MP_EQ(test, metrics.accepted_shares, 0u);
        MP_CHECK(test, metrics.candidate_parent_unknown >= 1u);
        MP_EQ(test, metrics.candidate_parent_incompatible, 0u);
        MP_EQ(test, metrics.candidate_parent_current_eligible, 0u);
    }
    // Incompatible parent: tip advances, then a late network candidate from an
    // old height is stale and classified incompatible-parent.
    {
        auto node = std::make_shared<MockSwapNode>(make_template_fixture(fixture22));
        MockSwapRpcServer rpc([node](const MockRpcRequest& request) {
            return node->handle(request);
        });
        DaemonServerHarness harness(server_config(), bridge_config(rpc.port()));
        harness.start();
        MP_CHECK(test, harness.wait_for_log("template_published"));
        TcpClient client = harness.connect_client();
        const auto job = login_and_get_job(client, "incompat.1");
        node->set_template(make_template_fixture(fixture23));
        const auto pushed = read_job_push(client);
        MP_EQ(test, pushed.height, 16276123u);
        expect_submit_stale(client, job.height, job.id, fixture22.nonce,
                            fixture22.proof);
        MP_CHECK(test, mp_server_test::wait_until([&] {
            return harness.sink().admitted_count() == 1u;
        }));
        const auto records = harness.sink().records();
        MP_EQ(test, records.size(), 1u);
        if (records.size() == 1) {
            const auto& record = records.front();
            MP_CHECK(test, record.serialized_block == fixture22.block);
            MP_CHECK(test, record.parent_eligibility ==
                               ParentEligibility::incompatible_parent);
            MP_CHECK(test, record.requires_canonical_chain_check);
            MP_CHECK(test, !record.source_job_active);
            MP_CHECK(test, record.original_template != nullptr);
        }
        harness.stop();
        const auto metrics = harness.metrics();
        MP_EQ(test, metrics.accepted_shares, 0u);
        MP_CHECK(test, metrics.candidate_parent_incompatible >= 1u);
        MP_CHECK(test, metrics.stale_shares >= 1u);
    }
}

void test_incompatible_tip_invalidates_before_template(
    mp_test::Runner& test, const FixtureData& fixture) {
    auto node = std::make_shared<MockSwapNode>(make_template_fixture(fixture));
    MockSwapRpcServer rpc([node](const MockRpcRequest& request) {
        return node->handle(request);
    });
    DaemonServerHarness harness(server_config(), bridge_config(rpc.port()));
    harness.start();
    MP_CHECK(test, harness.wait_for_log("template_published"));
    TcpClient client = harness.connect_client();
    const auto job = login_and_get_job(client, "tiptest.1");
    MP_CHECK(test, job.pre_pow == fixture.hashing_blob);

    // Same-height parent change with an unverifiable parent header: old work is
    // invalidated immediately while replacement work remains unavailable.
    auto base = make_template_fixture(fixture);
    const auto variant = make_parent_variant(base, 0x42);
    node->set_template_preserve_status(variant);
    node->set_status(base.height, variant.prev_hash_hex, base.height);
    node->set_header_override(std::string(64, 'e'));
    MP_CHECK(test, harness.wait_for_log("template_invalidated_on_tip", 4000));
    expect_submit_stale(client, job.height, job.id, fixture.nonce, fixture.proof);
    MP_CHECK(test, harness.wait_for_log("template_unavailable", 4000));
    MP_CHECK(test, mp_server_test::wait_until([&] {
        return harness.sink().admitted_count() == 1u;
    }));
    const auto records = harness.sink().records();
    MP_EQ(test, records.size(), 1u);
    if (records.size() == 1) {
        MP_CHECK(test, records.front().parent_eligibility ==
                           ParentEligibility::unknown_parent);
        MP_CHECK(test, records.front().serialized_block == fixture.block);
    }
    // A fresh job request during the fail-closed window returns no job.
    const auto line = [&]() {
        client.send_all(job_request("no-job"));
        return read_line_required(client, 3000);
    }();
    JsonDoc doc(line);
    MP_CHECK(test, jerror_code(doc.root()) == std::optional<std::int64_t>{-32506});

    // Fixing the canonical parent header recovers verified template work and
    // pushes a fresh job to the still-subscribed worker without polling.
    node->set_header_override(variant.prev_hash_hex);
    const auto pushed = read_job_push(client);
    MP_EQ(test, pushed.height, base.height);
    MP_CHECK(test, pushed.id != job.id);
    expect_submit_stale(client, job.height, job.id, 2, ProofEdges{});
    expect_submit_error(client, pushed.height, pushed.id, 1, ProofEdges{}, -32502);
    harness.stop();
    const auto metrics = harness.metrics();
    MP_CHECK(test, metrics.tip_incompatible_invalidations >= 1u);
    MP_CHECK(test, metrics.template_reorganizations >= 1u);
    MP_CHECK(test, metrics.template_unavailable >= 1u);
    MP_CHECK(test, metrics.job_broadcasts >= 1u);
    MP_EQ(test, metrics.accepted_shares, 0u);
}

void test_aggregate_template_memory_budget(mp_test::Runner& test,
                                           const FixtureData& fixture) {
    // Config validation rejects zero budget.
    {
        auto config = server_config();
        config.max_aggregate_template_bytes = 0;
        MP_CHECK(test, !validate_server_config(config).ok);
    }
    const auto bytes = [&] {
        auto parsed = parse_block_template(fixture.block);
        if (!parsed) throw std::runtime_error("fixture parse failed");
        TemplateMetadata metadata;
        metadata.height = parsed.value.coinbase_height;
        metadata.previous_hash = parsed.value.header.previous_hash;
        metadata.network_difficulty = fixture.difficulty;
        auto admitted = admit_block_template("mem-a", fixture.block,
                                             fixture.hashing_blob, metadata);
        if (!admitted) throw std::runtime_error("admit fixture failed");
        return admitted.snapshot->retained_bytes();
    }();
    MP_CHECK(test, bytes > 0u);

    // Rejection preserves current work; then retired history eviction under
    // memory pressure allows a fresh template without touching active replay.
    {
        auto config = server_config();
        config.max_aggregate_template_bytes = bytes * 2 - 1;
        config.log_level = LogLevel::info;
        ServerHarness harness(config);
        harness.set_initial_publication(fixture_publication(fixture, "mem-a"));
        harness.start();
        TcpClient client = harness.connect_client();
        const auto job = login_and_get_job(client, "mem.1");
        MP_CHECK(test, job.pre_pow == fixture.hashing_blob);

        // New template does not fit alongside active work/template -> reject.
        harness.source().publish(fixture_publication(fixture, "mem-b"));
        MP_CHECK(test, harness.wait_for_log("template_rejected"));
        // Old template/job remains active (invalid proof is wrong-hash, not stale).
        expect_submit_error(client, job.height, job.id, 1, ProofEdges{}, -32502);

        // Clear current template -> retired job history holds old template.
        harness.source().unavailable();
        MP_CHECK(test, harness.wait_for_log("template_unavailable"));
        // New template admission trims retained cache and oldest retired history
        // (never active replay/candidate refs) and succeeds.
        harness.source().publish(fixture_publication(fixture, "mem-b"));
        const auto new_job = read_job_push(client);
        MP_CHECK(test, new_job.id != job.id);
        // Old evicted job is unknown/fail-closed (stale response, no credit);
        // new active job remains eligible for ordinary verification.
        expect_submit_stale(client, job.height, job.id, fixture.nonce,
                            fixture.proof);
        expect_submit_error(client, new_job.height, new_job.id, 2, ProofEdges{},
                            -32502);
        harness.stop();
        const auto metrics = harness.metrics();
        MP_CHECK(test, metrics.template_retained_history_evictions >= 1u);
        MP_CHECK(test, metrics.aggregate_template_bytes > 0u);
        MP_CHECK(test, metrics.aggregate_template_bytes <=
                           config.max_aggregate_template_bytes);
        MP_CHECK(test, metrics.aggregate_template_bytes_high_water >= bytes);
        MP_CHECK(test, metrics.unique_templates_accounted >= 1u);
        MP_CHECK(test, metrics.template_publications >= 2u);
        MP_EQ(test, metrics.template_memory_budget_rejections, 1u);
        MP_CHECK(test, metrics.template_rejections >= 1u);
        MP_EQ(test, metrics.accepted_shares, 0u);
        MP_CHECK(test, metrics.mismatched_submissions >= 1u);
    }

    // Incremental accounting counts shared snapshots once by identity and
    // preserves retained-cache-before-retired-history eviction order.
    {
        auto config = server_config();
        config.max_aggregate_template_bytes = bytes * 2;
        config.log_level = LogLevel::info;
        ServerHarness harness(config);
        harness.set_initial_publication(fixture_publication(fixture, "mem-inc-a"));
        harness.start();
        TcpClient client = harness.connect_client();
        const auto job_a = login_and_get_job(client, "meminc.1");
        // current + retained deque + active job all share one snapshot.
        harness.source().publish(fixture_publication(fixture, "mem-inc-b"));
        const auto job_b = read_job_push(client);
        MP_CHECK(test, job_b.id != job_a.id);
        // Admitting C under a two-snapshot budget must pop retained cache
        // entries (still referenced elsewhere) and then evict retired history.
        harness.source().publish(fixture_publication(fixture, "mem-inc-c"));
        const auto job_c = read_job_push(client);
        MP_CHECK(test, job_c.id != job_b.id);
        harness.stop();
        const auto metrics = harness.metrics();
        MP_EQ(test, metrics.template_memory_budget_rejections, 0u);
        MP_CHECK(test, metrics.template_retained_history_evictions >= 1u);
        MP_EQ(test, metrics.aggregate_template_bytes, bytes * 2);
        MP_EQ(test, metrics.unique_templates_accounted, 2u);
        MP_EQ(test, metrics.aggregate_template_bytes_high_water, bytes * 2);
    }

    // Candidate records retain their original-template snapshot; the budget
    // never evicts candidate templates to admit a new template.
    {
        auto config = server_config();
        config.max_aggregate_template_bytes = bytes * 2 - 1;
        ServerHarness harness(config);
        harness.set_initial_publication(fixture_publication(fixture, "mem-cand-a"));
        harness.start();
        TcpClient client = harness.connect_client();
        const auto job = login_and_get_job(client, "memcand.1");
        client.send_all(submit_request("cand", job.height, "\"" + job.id + "\"",
                                       fixture.nonce, fixture.proof));
        JsonDoc doc(read_line_required(client, 3000));
        MP_CHECK(test, jstring(doc.root(), "result") ==
                           std::optional<std::string>{"ok"});
        MP_CHECK(test, mp_server_test::wait_until([&] {
            return harness.sink().admitted_count() == 1u;
        }));
        harness.source().unavailable();
        MP_CHECK(test, harness.wait_for_log("template_unavailable"));
        harness.source().publish(fixture_publication(fixture, "mem-cand-b"));
        MP_CHECK(test, harness.wait_for_log("template_rejected"));
        const auto records = harness.sink().records();
        MP_EQ(test, records.size(), 1u);
        if (records.size() == 1) {
            MP_CHECK(test, records.front().original_template != nullptr);
            MP_CHECK(test, records.front().serialized_block == fixture.block);
        }
        harness.stop();
        const auto metrics = harness.metrics();
        MP_CHECK(test, metrics.template_memory_budget_rejections >= 1u);
        MP_CHECK(test, metrics.candidate_parent_unknown >= 1u);
        // Only candidate refs retain A; shared sink/controller identity counts once.
        MP_EQ(test, metrics.aggregate_template_bytes, bytes);
        MP_EQ(test, metrics.unique_templates_accounted, 1u);
    }
}

void test_minimal_event_queue_and_rapid_recovery(
    mp_test::Runner& test, const FixtureData& fixture) {
    auto node = std::make_shared<MockSwapNode>(make_template_fixture(fixture));
    MockSwapRpcServer rpc([node](const MockRpcRequest& request) {
        return node->handle(request);
    });
    auto bconfig = bridge_config(rpc.port());
    auto parsed = parse_block_template(fixture.block);
    if (!parsed) throw std::runtime_error("fixture parse failed");
    TemplateMetadata metadata;
    metadata.height = parsed.value.coinbase_height;
    metadata.previous_hash = parsed.value.header.previous_hash;
    metadata.network_difficulty = fixture.difficulty;
    auto probe = admit_block_template("swapd-" + std::string(64, 'a'),
                                      fixture.block, fixture.hashing_blob, metadata);
    if (!probe) throw std::runtime_error("probe admission failed");
    bconfig.max_pending_events = 1;
    bconfig.max_pending_template_bytes = probe.snapshot->retained_bytes();
    DaemonServerHarness harness(server_config(), bconfig);
    harness.start();
    MP_CHECK(test, harness.wait_for_log("template_published"));
    TcpClient client = harness.connect_client();
    const auto job = login_and_get_job(client, "minq.1");
    MP_CHECK(test, job.pre_pow == fixture.hashing_blob);

    std::string last_id = job.id;
    for (int cycle = 1; cycle <= 2; ++cycle) {
        node->set_mode("unsync");
        MP_CHECK(test, harness.wait_until([&] {
            return harness.log_count("template_unavailable") >=
                   static_cast<std::size_t>(cycle);
        }, 5000));
        expect_submit_stale(client, job.height, last_id,
                            static_cast<std::uint32_t>(cycle + 10),
                            ProofEdges{});
        node->set_mode("none");
        const auto pushed = read_job_push(client);
        MP_CHECK(test, pushed.id != last_id);
        MP_EQ(test, pushed.height, job.height);
        last_id = pushed.id;
    }
    expect_submit_error(client, job.height, last_id, 2, ProofEdges{}, -32502);
    harness.stop();
    const auto metrics = harness.metrics();
    MP_CHECK(test, metrics.template_unavailable >= 2u);
    MP_CHECK(test, metrics.job_broadcasts >= 2u);
    MP_CHECK(test, metrics.stale_shares >= 2u);
    MP_EQ(test, metrics.accepted_shares, 0u);
    const auto bridge = harness.bridge_telemetry();
    MP_CHECK(test, bridge.find("\"pending_event_overflows\":") != std::string::npos);
}

TemplateFixture make_same_parent_timestamp_variant(const TemplateFixture& base,
                                                   std::uint64_t timestamp) {
    auto parsed = parse_block_template(base.block);
    if (!parsed) throw std::runtime_error("timestamp variant parse failed");
    parsed.value.header.timestamp = timestamp;
    tst::c29s::Header header{};
    header.major = parsed.value.header.major_version;
    header.minor = parsed.value.header.minor_version;
    header.timestamp = parsed.value.header.timestamp;
    header.previous = parsed.value.header.previous_hash;
    header.nonce8 = parsed.value.header.nonce8;
    const auto hashing = tst::c29s::hashing_blob(
        header, parsed.value.transaction_tree_root,
        parsed.value.transaction_count());
    const auto built = build_block_candidate(
        parsed.value, parsed.value.header.nonce8,
        parsed.value.header.search_nonce, parsed.value.header.proof, hashing);
    if (!built) throw std::runtime_error("timestamp variant build failed");
    TemplateFixture out = base;
    out.block = built.value.serialized_block;
    out.hashing_blob = built.value.hashing_blob;
    return out;
}

std::size_t snapshot_bytes_for(const TemplateFixture& templ,
                               const std::string& id) {
    auto parsed = parse_block_template(templ.block);
    if (!parsed) throw std::runtime_error("bytes probe parse failed");
    TemplateMetadata metadata;
    metadata.height = parsed.value.coinbase_height;
    metadata.previous_hash = parsed.value.header.previous_hash;
    metadata.network_difficulty = templ.difficulty;
    auto admitted = admit_block_template(id, templ.block, templ.hashing_blob,
                                         metadata);
    if (!admitted) throw std::runtime_error("bytes probe admission failed");
    return admitted.snapshot->retained_bytes();
}

void test_template_lease_binding_rejected_refresh_and_recovery(
    mp_test::Runner& test, const FixtureData& fixture) {
    auto node = std::make_shared<MockSwapNode>(make_template_fixture(fixture));
    MockSwapRpcServer rpc([node](const MockRpcRequest& request) {
        return node->handle(request);
    });
    const TemplateFixture base = make_template_fixture(fixture);
    const TemplateFixture variant = make_same_parent_variant(base, 1);
    const TemplateFixture smaller = make_same_parent_timestamp_variant(base, 1'000'000);
    // Match the production content-derived RPC template-id length so probe
    // retained_bytes() values reflect the bridge-admitted snapshots.
    const std::string probe_id(70, 'a');
    const auto bytes_a = snapshot_bytes_for(base, probe_id);
    const auto bytes_b = snapshot_bytes_for(variant, probe_id);
    const auto bytes_c = snapshot_bytes_for(smaller, probe_id);
    MP_CHECK(test, bytes_b > 0u);
    MP_CHECK(test, bytes_c < bytes_b);
    // Allows A alone, rejects B while A remains retained, and later allows
    // smaller replacement C after stale candidate A retains its template.
    const auto budget = bytes_a + bytes_b - 1;

    auto sconfig = server_config();
    sconfig.max_aggregate_template_bytes = budget;
    sconfig.template_ttl_ms = 0;
    sconfig.job_ttl_ms = 0;
    auto bconfig = bridge_config(rpc.port());
    bconfig.tip_poll_interval_ms = 20;
    bconfig.template_poll_interval_ms = 1500;
    bconfig.request_timeout_ms = 60000;
    bconfig.connect_timeout_ms = 60000;
    bconfig.status_stale_ms = 5000;
    bconfig.template_freshness_ms = 2000;
    bconfig.outage_invalidate_ms = 10000;
    bconfig.retry_initial_ms = 10;
    bconfig.retry_max_ms = 80;

    constexpr std::uint64_t t0 = 3'000'000;
    FakeClock clock(t0);
    DaemonServerHarness harness(sconfig, bconfig, clock.function());
    harness.start();
    MP_CHECK(test, harness.wait_for_log("template_published"));

    TcpClient client = harness.connect_client();
    const auto job = login_and_get_job(client, "lease.1");
    MP_CHECK(test, job.pre_pow == fixture.hashing_blob);
    const auto job_id = job.id;

    // Template B has the same parent but different immutable content. The
    // bridge validates it at t0+1500 and its freshness would extend to
    // t0+3500; the server must reject it under the retained budget.
    node->set_template_preserve_status(variant);
    clock.set(t0 + 1500);
    MP_CHECK(test, harness.wait_for_log("template_rejected"));

    // Fresh status-only authority events carrying B's lease identity/deadline
    // arrive while template polling is not due (next template poll t0+3000).
    const auto info_before = node->info_requests();
    clock.set(t0 + 1700);
    MP_CHECK(test, harness.wait_until([&] {
        return node->info_requests() > info_before &&
               harness.log_count("work_lease_ignored") >= 1u;
    }, 5000));
    const auto info_before_second = node->info_requests();
    clock.set(t0 + 1900);
    MP_CHECK(test, harness.wait_until([&] {
        return node->info_requests() > info_before_second &&
               harness.log_count("work_lease_ignored") >= 2u;
    }, 5000));
    // A is still active before its original hard deadline.
    expect_submit_error(client, job.height, job_id, 2, ProofEdges{}, -32502);

    // Advance exactly to A's original hard deadline (t0+2000). B's later
    // freshness must not keep A alive or permit ordinary share credit.
    clock.set(t0 + 2000);
    MP_CHECK(test, harness.wait_for_log("bridge_work_deadline_expired"));
    expect_submit_stale(client, job.height, job_id, fixture.nonce, fixture.proof);
    MP_CHECK(test, mp_server_test::wait_until([&] {
        return harness.sink().admitted_count() == 1u;
    }));
    {
        const auto records = harness.sink().records();
        MP_EQ(test, records.size(), 1u);
        if (records.size() == 1) {
            MP_CHECK(test, records[0].serialized_block == fixture.block);
            MP_CHECK(test, records[0].independently_verified);
            MP_CHECK(test, records[0].original_template != nullptr);
            MP_CHECK(test, records[0].parent_eligibility ==
                               ParentEligibility::same_parent_superseded);
            MP_CHECK(test, records[0].requires_canonical_chain_check);
            MP_CHECK(test, !records[0].source_job_active);
        }
    }
    // Old work is not pushed or reissued while no replacement is eligible.
    auto absent = client.read_line(200);
    MP_CHECK(test, !absent.got);

    // Admit an eligible smaller replacement template; the subscribed worker
    // recovers automatically without polling.
    const auto published_before = harness.log_count("template_published");
    node->set_template_preserve_status(smaller);
    clock.set(t0 + 3000);
    MP_CHECK(test, harness.wait_until([&] {
        return harness.log_count("template_published") > published_before;
    }, 5000));
    const auto recovered = read_job_push(client);
    MP_CHECK(test, recovered.id != job_id);
    MP_EQ(test, recovered.height, job.height);
    MP_CHECK(test, recovered.pre_pow.size() == smaller.hashing_blob.size());
    MP_CHECK(test, std::equal(recovered.pre_pow.begin(),
                              recovered.pre_pow.size() >= nonce8_bytes
                                  ? recovered.pre_pow.end() - nonce8_bytes
                                  : recovered.pre_pow.end(),
                              smaller.hashing_blob.begin()));
    expect_submit_error(client, recovered.height, recovered.id, 2, ProofEdges{},
                        -32502);
    harness.stop();
    const auto metrics = harness.metrics();
    MP_CHECK(test, metrics.template_memory_budget_rejections >= 1u);
    MP_CHECK(test, metrics.work_lease_identity_mismatches >= 1u);
    MP_CHECK(test, metrics.bridge_work_deadline_expirations >= 1u);
    MP_CHECK(test, metrics.jobs_expired >= 1u);
    MP_CHECK(test, metrics.stale_shares >= 1u);
    MP_EQ(test, metrics.accepted_shares, 0u);
    MP_CHECK(test, metrics.template_publications >= 2u);
    MP_CHECK(test, metrics.job_broadcasts >= 1u);
    MP_CHECK(test, metrics.aggregate_template_bytes <= budget);
}

void test_combined_small_budget_refresh_reject_recover(
    mp_test::Runner& test, const FixtureData& fixture) {
    auto node = std::make_shared<MockSwapNode>(make_template_fixture(fixture));
    MockSwapRpcServer rpc([node](const MockRpcRequest& request) {
        return node->handle(request);
    });
    auto parsed = parse_block_template(fixture.block);
    if (!parsed) throw std::runtime_error("fixture parse failed");
    TemplateMetadata metadata;
    metadata.height = parsed.value.coinbase_height;
    metadata.previous_hash = parsed.value.header.previous_hash;
    metadata.network_difficulty = fixture.difficulty;
    auto probe = admit_block_template("swapd-" + std::string(64, 'a'),
                                      fixture.block, fixture.hashing_blob, metadata);
    if (!probe) throw std::runtime_error("probe admission failed");
    const auto budget = probe.snapshot->retained_bytes();
    auto sconfig = server_config();
    sconfig.max_aggregate_template_bytes = budget;
    auto bconfig = bridge_config(rpc.port());
    bconfig.max_pending_template_bytes = budget;
    bconfig.max_pending_events = 2;
    DaemonServerHarness harness(sconfig, bconfig);
    harness.start();
    MP_CHECK(test, harness.wait_for_log("template_published"));
    TcpClient client = harness.connect_client();
    const auto job = login_and_get_job(client, "smallbudget.1");
    MP_CHECK(test, job.pre_pow == fixture.hashing_blob);
    MP_CHECK(test, harness.wait_until([&] {
        return harness.log_count("template_refreshed") >= 3u;
    }, 5000));

    // New template does not fit retained budget while old current/job hold it.
    const auto variant = make_same_parent_variant(make_template_fixture(fixture), 1);
    node->set_template_preserve_status(variant);
    MP_CHECK(test, harness.wait_for_log("template_rejected", 4000));
    expect_submit_error(client, job.height, job.id, 1, ProofEdges{}, -32502);

    // Invalidate old work -> retired history + retained cache can be trimmed
    // under bridge recovery without evicting candidate/active state.
    node->set_mode("unsync");
    MP_CHECK(test, harness.wait_until([&] {
        return harness.log_count("template_unavailable") >= 1u;
    }, 5000));
    node->set_mode("none");
    const auto recovered_job = read_job_push(client);
    MP_CHECK(test, recovered_job.id != job.id);
    MP_EQ(test, recovered_job.height, job.height);
    expect_submit_stale(client, job.height, job.id, fixture.nonce, fixture.proof);
    expect_submit_error(client, recovered_job.height, recovered_job.id, 2,
                        ProofEdges{}, -32502);
    harness.stop();
    const auto metrics = harness.metrics();
    MP_CHECK(test, metrics.template_refreshes >= 3u);
    MP_CHECK(test, metrics.template_rejections >= 1u);
    MP_CHECK(test, metrics.template_memory_budget_rejections >= 1u);
    MP_CHECK(test, metrics.template_retained_history_evictions >= 1u);
    MP_CHECK(test, metrics.aggregate_template_bytes > 0u);
    MP_CHECK(test, metrics.aggregate_template_bytes <= budget);
    MP_CHECK(test, metrics.aggregate_template_bytes_high_water <= budget);
    MP_EQ(test, metrics.accepted_shares, 0u);
    MP_CHECK(test, metrics.mismatched_submissions >= 1u);
}

} // namespace

int main(int argc, char** argv) {
    mp_test::Runner test("mp-server-daemon-lifecycle-tests");
    try {
        if (argc < 5) throw std::invalid_argument("expected two fixture txt/block pairs");
        const auto fixture22 = load_fixture(argv[1], argv[2]);
        const auto fixture23 = load_fixture(argv[3], argv[4]);
        test_unknown_and_incompatible_parent_candidates(test, fixture22, fixture23);
        test_incompatible_tip_invalidates_before_template(test, fixture22);
        test_aggregate_template_memory_budget(test, fixture22);
        test_minimal_event_queue_and_rapid_recovery(test, fixture22);
        test_template_lease_binding_rejected_refresh_and_recovery(test, fixture22);
        test_combined_small_budget_refresh_reject_recover(test, fixture22);
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << error.what() << '\n';
        return 1;
    }
    return test.finish();
}
