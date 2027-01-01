// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Swap MicroPool contributors
//
// MP-011A-R4B: archived lifecycle telemetry, confirmation progress,
// bounded volatile archival state, archived evidence rejection consistency
// and retention/latch side-effect fixes. Offline, CPU-only, mock RPC and
// isolated temporary SQLite only.
#include "test_support.hpp"
#include "block_submission_test_support.hpp"
#include "persistence_capture_rig.hpp"

#include "tst/micropool/block_submission.hpp"
#include "tst/micropool/candidate_admission.hpp"
#include "tst/micropool/chain_rules.hpp"
#include "tst/micropool/console.hpp"
#include "tst/micropool/persistence.hpp"
#include "tst/micropool/recovery_data.hpp"
#include "tst/micropool/telemetry.hpp"
#include "tst/micropool/test_support.hpp"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <iterator>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

using namespace tst::micropool;
using namespace mp_block_test;
using namespace mp_persistence_rig;
using Probe = test_support::ControllerProbe;
using WS = PersistenceWriteStatus;

namespace {

int checks = 0;
void check(bool ok, const std::string& why) {
    ++checks;
    if (!ok) throw std::runtime_error("FAIL: " + why);
}

Hash32 h32(std::uint64_t seed) {
    Hash32 out{};
    for (std::size_t i = 0; i < 8; ++i) out[i] = static_cast<std::uint8_t>(seed >> (8 * i));
    for (std::size_t i = 8; i < out.size(); ++i)
        out[i] = static_cast<std::uint8_t>(seed * 131u + i * 17u + 7u);
    return out;
}

std::uint64_t count_confirmed(const BlockSubmissionController& c) {
    std::uint64_t n = 0;
    for (const auto& a : c.archived_snapshots()) n += a.state == BlockState::confirmed;
    return n;
}

std::uint64_t count_matured(const BlockSubmissionController& c) {
    std::uint64_t n = 0;
    for (const auto& a : c.archived_snapshots()) n += a.state == BlockState::matured;
    return n;
}

RecoveryResult archived_confirmed_bundle(std::size_t count,
                                         std::uint64_t seq_offset = 0) {
    RecoveryResult rr;
    rr.status = RecoveryStatus::recovered_from_crash;
    rr.previous_nonce_epoch = PersistedNonceEpoch{0, 1};
    rr.nonce_epoch = PersistedNonceEpoch{1, 1};
    rr.max_admission_sequence = seq_offset + count;
    rr.lifetime_seq = 2;
    for (std::size_t i = 1; i <= count; ++i) {
        const std::uint64_t seq = seq_offset + i;
        PersistedArchivedCandidate a;
        a.admission_sequence = seq;
        a.canonical_block_hash = h32(950000 + seq);
        a.height = 1000 + seq;
        a.previous_hash = h32(950100 + seq);
        a.nonce8 = seq;
        a.miner_tx_unlock_time = a.height + swap_coinbase_unlock_window;
        a.lifecycle_state = BlockState::confirmed;
        a.confirmations = 1;
        a.chain_height = a.height + 1;
        a.canonical = true;
        a.matured = false;
        a.submission_attempts = 1;
        a.compacted_bytes_remaining = 0;
        a.had_intention = true;
        a.has_attempt = true;
        a.attempt_count = 1;
        a.attempt_outcome = SubmissionTransportOutcome::accepted;
        a.evidence_count = 1;
        a.first_evidence_state_before = BlockState::accepted;
        a.last_evidence_state_after = BlockState::confirmed;
        a.last_evidence_canonical = true;
        a.archive_reason = "confirmed_immature";
        a.archived_lifetime = 1;
        rr.archived_candidates.push_back(a);
    }
    return rr;
}

// ---------------------------------------------------------------------------
// 1. Server telemetry serialization/parsing and console presentation.
// ---------------------------------------------------------------------------
void test_telemetry_and_console_archived_lifecycle() {
    PoolTelemetrySnapshot snapshot;
    snapshot.blocks.mock = true;
    snapshot.blocks.archived_total = 7;
    snapshot.blocks.archived_confirmed = 2;
    snapshot.blocks.archived_matured = 1;
    snapshot.blocks.archived_orphaned = 1;
    snapshot.blocks.archived_rejected = 1;
    snapshot.blocks.archived_not_sent = 1;
    snapshot.blocks.archived_abandoned_stale = 1;
    BlockTelemetryRecord archived;
    archived.admission_sequence = 9;
    archived.block_hash = "archived-hash";
    archived.height = 1000;
    archived.state = "confirmed";
    archived.confirmations = 5;
    archived.chain_height = 1005;
    archived.canonical = true;
    archived.matured = false;
    archived.archived = true;
    snapshot.blocks.candidates.push_back(archived);

    const std::string json = format_pool_telemetry_json(snapshot);
    check(json.find("\"archived_total\":7") != std::string::npos &&
              json.find("\"archived_confirmed\":2") != std::string::npos &&
              json.find("\"archived_matured\":1") != std::string::npos &&
              json.find("\"archived_orphaned\":1") != std::string::npos &&
              json.find("\"archived_rejected\":1") != std::string::npos &&
              json.find("\"archived_not_sent\":1") != std::string::npos &&
              json.find("\"archived_abandoned_stale\":1") != std::string::npos,
          "telemetry serialization includes all archived lifecycle counts");
    PoolTelemetrySnapshot parsed;
    std::string error;
    check(parse_pool_telemetry_json(json, parsed, error),
          "telemetry round-trip parses: " + error);
    check(parsed.blocks.archived_total == std::optional<std::uint64_t>{7} &&
              parsed.blocks.archived_confirmed == std::optional<std::uint64_t>{2} &&
              parsed.blocks.archived_matured == std::optional<std::uint64_t>{1} &&
              parsed.blocks.archived_orphaned == std::optional<std::uint64_t>{1} &&
              parsed.blocks.archived_rejected == std::optional<std::uint64_t>{1} &&
              parsed.blocks.archived_not_sent == std::optional<std::uint64_t>{1} &&
              parsed.blocks.archived_abandoned_stale == std::optional<std::uint64_t>{1},
          "telemetry round-trip preserves archived lifecycle counts");
    check(parsed.blocks.candidates.size() == 1 &&
              parsed.blocks.candidates.front().confirmations == 5 &&
              parsed.blocks.candidates.front().archived,
          "telemetry round-trip preserves archived confirmation progress");

    // Explicit zero remains distinguishable from a legacy snapshot that
    // omits the additive fields.
    PoolTelemetrySnapshot zero = snapshot;
    zero.blocks.archived_total = 0;
    zero.blocks.archived_confirmed = 0;
    zero.blocks.archived_matured = 0;
    zero.blocks.archived_orphaned = 0;
    zero.blocks.archived_rejected = 0;
    zero.blocks.archived_not_sent = 0;
    zero.blocks.archived_abandoned_stale = 0;
    PoolTelemetrySnapshot parsed_zero;
    check(parse_pool_telemetry_json(format_pool_telemetry_json(zero), parsed_zero, error),
          "explicit-zero archived telemetry parses");
    check(parsed_zero.blocks.archived_total == std::optional<std::uint64_t>{0} &&
              parsed_zero.blocks.archived_confirmed == std::optional<std::uint64_t>{0},
          "explicit zero archived counts are preserved");

    PoolTelemetrySnapshot legacy = snapshot;
    legacy.blocks.archived_total.reset();
    legacy.blocks.archived_confirmed.reset();
    legacy.blocks.archived_matured.reset();
    legacy.blocks.archived_orphaned.reset();
    legacy.blocks.archived_rejected.reset();
    legacy.blocks.archived_not_sent.reset();
    legacy.blocks.archived_abandoned_stale.reset();
    PoolTelemetrySnapshot parsed_legacy;
    check(parse_pool_telemetry_json(format_pool_telemetry_json(legacy), parsed_legacy, error),
          "legacy snapshot without archived counts parses");
    check(!parsed_legacy.blocks.archived_total.has_value() &&
              !parsed_legacy.blocks.archived_confirmed.has_value(),
          "legacy snapshot archived counts stay absent");

    console::Options options;
    options.width = 100;
    options.color = false;
    options.unicode = false;
    const auto blocks = console::strip_ansi(console::render_panel('B', snapshot, options));
    check(blocks.find("Archived") != std::string::npos &&
              blocks.find("7 total") == std::string::npos,
          "compact blocks panel presents a concise archived total");
    check(blocks.find("5 arch") != std::string::npos,
          "compact block history shows archived confirmation progress");
    const auto overview = console::strip_ansi(console::render_panel('H', snapshot, options));
    check(overview.find("Archived") != std::string::npos &&
              overview.find("7 total") == std::string::npos,
          "compact overview presents a concise archived total");

    console::Options detailed = options;
    detailed.compact = false;
    detailed.verbosity = 2;
    const auto detailed_blocks =
        console::strip_ansi(console::render_panel('B', snapshot, detailed));
    check(detailed_blocks.find("7 total") != std::string::npos &&
              detailed_blocks.find("2 confirmed") != std::string::npos &&
              detailed_blocks.find("1 matured") != std::string::npos &&
              detailed_blocks.find("1 orphaned") != std::string::npos &&
              detailed_blocks.find("1 rejected") != std::string::npos &&
              detailed_blocks.find("1 not sent") != std::string::npos &&
              detailed_blocks.find("1 stale") != std::string::npos,
          "detailed blocks panel presents archived lifecycle counts");
    check(detailed_blocks.find("archived 5 (chain 1005)") != std::string::npos,
          "detailed block history shows archived confirmation progress");

    const auto legacy_blocks = console::strip_ansi(console::render_panel('B', legacy, options));
    check(legacy_blocks.find("Archived") == std::string::npos,
          "legacy snapshot renders without inventing archived lifecycle counts");

    // Narrow compact archived marker stays within its field.
    console::Options narrow = options;
    narrow.width = 40;
    const auto narrow_blocks =
        console::strip_ansi(console::render_panel('B', snapshot, narrow));
    check(narrow_blocks.find("5a") != std::string::npos,
          "narrow compact archived confirmations carry a bounded marker");
}

// ---------------------------------------------------------------------------
// 1b. Actual Server telemetry snapshot copies archived lifecycle counts.
// ---------------------------------------------------------------------------
void test_actual_server_telemetry_snapshot(const FixtureData& fx) {
    const Hash32 expected = compute_canonical_block_hash(fx.hashing_blob);
    auto node = std::make_shared<MockChainRpcNode>(make_template_fixture(fx));
    auto rpc = std::make_unique<MockSwapRpcServer>(
        [node](const MockRpcRequest& req) { return node->handle(req); });
    ServerConfig config;
    config.mock_mode = true;
    config.mock_rpc_host = "127.0.0.1";
    config.mock_rpc_port = rpc->port();
    config.mock_rpc_wallet_address = "mock-wallet-address";
    config.mock_submit_blocks = true;
    config.volatile_mock_submission = true;
    config.mock_submission_expected_block_hash = hash_hex(expected);
    config.nonce_epoch = 0;
    config.nonce_first_sequence = 176515;
    config.auth_timeout_ms = 5000;
    config.idle_timeout_ms = 30000;
    config.job_ttl_ms = 0;
    config.template_ttl_ms = 0;
    config.log_level = LogLevel::info;
    config.max_connections = 8;
    config.max_authenticated_sessions = 8;
    config.max_history = 64;
    config.tip_poll_interval_ms = 20;
    config.template_poll_interval_ms = 20;
    config.rpc_timeout_ms = 120;
    config.rpc_connect_timeout_ms = 50;
    config.status_stale_ms = 1200;
    config.template_freshness_ms = 5000;
    config.outage_invalidate_ms = 1500;
    config.retry_initial_ms = 10;
    config.retry_max_ms = 80;
    config.reconciliation_interval_ms = 20;
    config.eligibility_retry_ms = 20;
    config.submission_owner_deadline_ms = 500;
    config.max_pending_template_bytes = 8 * 1024 * 1024;
    config.max_block_candidates = 2;
    config.candidate_admission_reserve = 1;
    config.archive_hold_ms = 60000;
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    const auto snapshot_path = std::filesystem::temp_directory_path() /
                               ("mp011a_r4b_server_" + std::to_string(stamp) + ".json");
    config.telemetry_snapshot_path = snapshot_path.string();
    config.telemetry_snapshot_interval_ms = 100;

    DaemonBridgeConfig bridge;
    bridge.host = config.mock_rpc_host;
    bridge.port = config.mock_rpc_port;
    bridge.wallet_address = config.mock_rpc_wallet_address;
    bridge.tip_poll_interval_ms = config.tip_poll_interval_ms;
    bridge.template_poll_interval_ms = config.template_poll_interval_ms;
    bridge.request_timeout_ms = config.rpc_timeout_ms;
    bridge.connect_timeout_ms = config.rpc_connect_timeout_ms;
    bridge.status_stale_ms = config.status_stale_ms;
    bridge.template_freshness_ms = config.template_freshness_ms;
    bridge.outage_invalidate_ms = config.outage_invalidate_ms;
    bridge.retry_initial_ms = config.retry_initial_ms;
    bridge.retry_max_ms = config.retry_max_ms;
    bridge.template_timestamp_tolerance_ms = 0;
    bridge.max_pending_template_bytes = config.max_pending_template_bytes;

    auto source = std::make_unique<DaemonTemplateSource>(bridge);
    auto* sink = new MockCandidateSink(config.max_candidate_sink_capacity);
    std::unique_ptr<CandidateSink> sink_owner(sink);
    std::vector<std::string> logs;
    std::mutex logs_mutex;
    Server server(config, std::move(source), std::move(sink_owner),
                  [&](LogLevel, std::string_view line) {
                      std::lock_guard<std::mutex> lock(logs_mutex);
                      logs.emplace_back(line);
                  });
    std::string error;
    const bool started = server.start(error);
    check(started, "server snapshot test start: " + error);
    std::thread thread([&] { server.run(); });
    auto stop = [&] {
        server.request_stop();
        if (thread.joinable()) thread.join();
        rpc->stop();
        std::error_code ec;
        std::filesystem::directory_entry entry(snapshot_path, ec);
        if (!ec) std::filesystem::remove(snapshot_path, ec);
    };
    try {
        const auto template_deadline =
            std::chrono::steady_clock::now() + std::chrono::seconds(5);
        bool template_published = false;
        while (std::chrono::steady_clock::now() < template_deadline) {
            {
                std::lock_guard<std::mutex> lock(logs_mutex);
                for (const auto& line : logs)
                    if (line.find("\"event\":\"template_published\"") !=
                        std::string::npos)
                        template_published = true;
            }
            if (template_published) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        check(template_published, "server snapshot template published");
        TcpClient client;
        check(client.connect(server.bound_port(), 1500), "server snapshot client connects");
        auto correlated = [&](const std::string& id) {
            std::string line;
            for (int guard = 0; guard < 16; ++guard) {
                line = read_line_required(client, 4000);
                JsonDoc doc(line);
                if (jstring(doc.root(), "id") == std::optional<std::string>{id})
                    return line;
            }
            throw std::runtime_error("server snapshot response timeout: " + id);
        };
        client.send_all(login_request("l1", "r4b-server.1"));
        JsonDoc login(correlated("l1"));
        check(jstring(login.root(), "result") == std::optional<std::string>{"ok"},
              "server snapshot client login");
        client.send_all(job_request("j1"));
        JsonDoc job_doc(correlated("j1"));
        auto* job_result = jfield(job_doc.root(), "result");
        auto* job_id_field = jfield(job_result, "job_id");
        const auto job_height = juint(job_result, "height");
        check(job_id_field && job_height.has_value(), "server snapshot job received");
        std::string job_id;
        if (yyjson_is_str(job_id_field))
            job_id.assign(yyjson_get_str(job_id_field), yyjson_get_len(job_id_field));
        else
            job_id.assign(yyjson_get_raw(job_id_field), yyjson_get_len(job_id_field));
        client.send_all(submit_request("s1", *job_height, "\"" + job_id + "\"",
                                       fx.nonce, fx.proof));
        JsonDoc submit(correlated("s1"));
        check(jstring(submit.root(), "result") == std::optional<std::string>{"ok"},
              "server snapshot fixture submit accepted");

        auto wait_snapshot = [&](const std::function<bool(const PoolTelemetrySnapshot&)>& pred,
                                 int timeout_ms) -> std::optional<PoolTelemetrySnapshot> {
            const auto deadline = std::chrono::steady_clock::now() +
                                  std::chrono::milliseconds(timeout_ms);
            while (std::chrono::steady_clock::now() < deadline) {
                std::ifstream input(snapshot_path, std::ios::binary);
                if (input) {
                    std::string text((std::istreambuf_iterator<char>(input)),
                                     std::istreambuf_iterator<char>());
                    PoolTelemetrySnapshot parsed;
                    std::string parse_error;
                    if (!text.empty() &&
                        parse_pool_telemetry_json(text, parsed, parse_error) &&
                        pred(parsed))
                        return parsed;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(20));
            }
            return std::nullopt;
        };
        const auto archived_confirmed = wait_snapshot(
            [](const PoolTelemetrySnapshot& s) {
                return s.blocks.archived_total == std::optional<std::uint64_t>{1} &&
                       s.blocks.archived_confirmed == std::optional<std::uint64_t>{1};
            }, 6000);
        check(archived_confirmed.has_value(),
              "actual server snapshot exposes archived confirmed lifecycle count");
        node->advance_synthetic(59, 7);
        const auto archived_matured = wait_snapshot(
            [](const PoolTelemetrySnapshot& s) {
                return s.blocks.archived_total == std::optional<std::uint64_t>{1} &&
                       s.blocks.archived_matured == std::optional<std::uint64_t>{1} &&
                       s.blocks.archived_confirmed == std::optional<std::uint64_t>{0};
            }, 8000);
        check(archived_matured.has_value(),
              "actual server snapshot exposes committed archived maturity");
        if (archived_matured) {
            check(archived_matured->blocks.archived_orphaned ==
                      std::optional<std::uint64_t>{0} &&
                      archived_matured->blocks.archived_rejected ==
                      std::optional<std::uint64_t>{0} &&
                      archived_matured->blocks.archived_not_sent ==
                      std::optional<std::uint64_t>{0} &&
                      archived_matured->blocks.archived_abandoned_stale ==
                      std::optional<std::uint64_t>{0},
                  "actual server snapshot serializes every archived lifecycle field");
        }
    } catch (...) {
        stop();
        throw;
    }
    stop();
}

// ---------------------------------------------------------------------------
// 2. Archived confirmation progress without a lifecycle transition.
// ---------------------------------------------------------------------------
void test_archived_confirmation_progress_without_transition(const FixtureData& fx) {
    const RecoveryData rd = build_recovery_data(archived_confirmed_bundle(1));
    check(rd.ok(), "progress bundle validates: " + rd.error());
    CapturedPersistence capture;
    capture.capacity.tombstones_remaining = 1000;
    capture.capacity.archived_remaining = 1000;
    capture.capacity.archived_evidence_remaining = 1000;
    BlockLifecycleLimits limits;
    limits.max_archived_summaries = 1;
    CandidateSetup setup(fx, 176515, "mp011a-r4b-progress");
    std::uint64_t now = 5000;
    BlockSubmissionController controller(
        *setup.registry, limits, false,
        [](const SubmissionRpcCommand&, std::string&) { return true; },
        BlockLifecycleLogSink{}, 7, std::string{}, capture.hooks(),
        [&] { return now; });
    check(controller.restore_from_recovery(rd, now), "progress controller restores");
    const std::uint64_t seq = 1;
    const std::uint64_t height = 1001;
    const std::uint64_t unlock = height + swap_coinbase_unlock_window;
    const Hash32 top = h32(975001);

    // Coherent canonical observation that is still immature: no lifecycle
    // transition, but confirmation progress must advance.
    check(Probe::apply_archived_observation(
              controller, seq, now, height + 10, top, true, false, 9,
              ReconciliationObservation::canonical),
          "immature canonical observation applies");
    auto snap = controller.archived_snapshots().at(0);
    check(snap.state == BlockState::confirmed && snap.canonical &&
              snap.confirmations == 10 && snap.chain_height == height + 10 &&
              !snap.matured,
          "confirmation progress refreshes without a lifecycle transition");
    check(capture.count(PersistenceCommandType::record_chain_evidence) == 0,
          "progress-only observation does not write a transition evidence row");
    check(controller.metrics().current.archived_confirmed == 1 &&
              controller.metrics().current.archived_matured == 0,
          "progress-only observation preserves archived lifecycle counts");

    // Maturity transition and then maturity rollback must both report the
    // current confirmation progress and canonical status.
    check(Probe::apply_archived_observation(
              controller, seq, now + 1, unlock, top, true, false,
              unlock - height - 1, ReconciliationObservation::canonical),
          "maturity observation applies");
    capture.commit_all();
    snap = controller.archived_snapshots().at(0);
    check(snap.state == BlockState::matured && snap.canonical &&
              snap.confirmations == unlock - height && snap.matured &&
              snap.chain_height == unlock,
          "archived maturity records current progress and matured flag");
    check(Probe::apply_archived_observation(
              controller, seq, now + 2, height + 20, top, true, false, 19,
              ReconciliationObservation::canonical),
          "maturity rollback observation applies");
    capture.commit_all();
    snap = controller.archived_snapshots().at(0);
    check(snap.state == BlockState::confirmed && snap.canonical &&
              snap.confirmations == 20 && snap.chain_height == height + 20 &&
              !snap.matured,
          "maturity rollback restores confirmed progress and canonical status");
    check(controller.metrics().current.archived_confirmed == 1 &&
              controller.metrics().cumulative.maturity_revocations == 1,
          "maturity rollback updates archived telemetry");

    // Reorganization clears canonical status and confirmations; canonical
    // restoration reports coherent progress again.
    check(Probe::apply_archived_observation(
              controller, seq, now + 3, height + 20, h32(975002), false, true,
              19, ReconciliationObservation::alternative_chain),
          "reorganization observation applies");
    capture.commit_all();
    snap = controller.archived_snapshots().at(0);
    check(snap.state == BlockState::orphaned && !snap.canonical &&
              snap.confirmations == 0 && snap.chain_height == height + 20,
          "reorganization clears canonical status and confirmations");
    check(Probe::apply_archived_observation(
              controller, seq, now + 4, height + 6, top, true, false, 5,
              ReconciliationObservation::canonical),
          "canonical restoration observation applies");
    capture.commit_all();
    snap = controller.archived_snapshots().at(0);
    check(snap.state == BlockState::confirmed && snap.canonical &&
              snap.confirmations == 6 && snap.chain_height == height + 6,
          "canonical restoration reports current confirmation progress");
}

// ---------------------------------------------------------------------------
// Shared modeled-RPC rig for volatile archival and durable retry scenarios.
// ---------------------------------------------------------------------------
struct Chain {
    std::uint64_t height = 0;
    std::map<Hash32, std::uint64_t> by_hash;
    std::map<std::uint64_t, Hash32> by_height;
    std::map<Hash32, std::uint64_t> orphans;

    void put(std::uint64_t h) {
        by_height[h] = h32(100000 + h);
        by_hash[by_height[h]] = h;
        height = h + 1;
    }
};

SubmissionRpcResult respond(const SubmissionRpcCommand& c, const Chain& chain) {
    SubmissionRpcResult r;
    r.session_id = c.session_id;
    r.controller_lifetime = c.controller_lifetime;
    r.generation = c.generation;
    r.candidate_key = c.candidate_key;
    r.stage = c.stage;
    r.kind = c.kind;
    r.candidate_hash = c.candidate_hash;
    r.request_fully_sent = r.response_received = r.transmission_started = true;
    if (c.kind == SubmissionRpcKind::get_info) {
        GetInfoResult info;
        info.height = info.target_height = chain.height;
        info.top_block_hash = chain.by_height.at(chain.height - 1);
        info.difficulty = UInt128::from_u64(3);
        info.mainnet = true;
        info.nettype = "mainnet";
        info.outgoing_connections_count = 1;
        r.info = info;
        return r;
    }
    BlockHeaderResult header;
    bool found = false;
    if (c.kind == SubmissionRpcKind::get_block_header_by_hash) {
        if (auto it = chain.by_hash.find(c.block_hash); it != chain.by_hash.end()) {
            header.hash = c.block_hash;
            header.height = it->second;
            found = true;
        } else if (auto o = chain.orphans.find(c.block_hash); o != chain.orphans.end()) {
            header.hash = c.block_hash;
            header.height = o->second;
            header.orphan_status = true;
            found = true;
        }
    } else if (auto it = chain.by_height.find(c.height); it != chain.by_height.end()) {
        header.hash = it->second;
        header.height = c.height;
        found = true;
    }
    if (!found) {
        r.error = RpcError::rpc_error;
        r.rpc_error_code = -5;
        return r;
    }
    header.depth = chain.height > header.height + 1 ? chain.height - header.height - 1 : 0;
    header.difficulty = UInt128::from_u64(3);
    r.header = header;
    return r;
}

struct ModelRig {
    std::unique_ptr<CandidateSetup> setup;
    std::shared_ptr<const AdmittedCandidate> base;
    CapturedPersistence store;
    std::unique_ptr<BlockSubmissionController> ctl;
    std::optional<SubmissionRpcCommand> inflight;
    std::uint64_t ready = 0;
    std::uint64_t clock = 2000;
    std::uint64_t latency = 1;
    std::uint64_t key = 0;
    Chain chain;
    int refuse_precondition = 0;
    int refuse_storage_bound = 0;
    std::uint64_t evidence_writes = 0;
    std::uint64_t evidence_committed = 0;
    std::uint64_t saturation_commands = 0;
    std::uint64_t archive_writes = 0;
    std::uint64_t archive_refusals = 0;
    std::size_t archive_cap = 0;

    explicit ModelRig(const FixtureData& fixture, BlockLifecycleLimits limits,
                      bool persist = true) {
        setup = std::make_unique<CandidateSetup>(fixture, 176515, "mp011a-r4b");
        CandidateAdmissionGate gate(*setup->registry);
        base = gate.admit(*setup->receipt, setup->built, setup->chain, 1000, 1,
                          std::optional<Hash32>{setup->expected_hash}).candidate;
        store.capacity.tombstones_remaining = 1000000;
        store.capacity.archived_remaining = 1000000;
        store.capacity.archived_evidence_remaining = 1000000;
        store.capacity.evidence_remaining = 1000000;
        BlockPersistenceHooks hooks;
        if (persist) hooks = store.hooks();
        ctl = std::make_unique<BlockSubmissionController>(
            *setup->registry, limits, true,
            [this](const SubmissionRpcCommand& c, std::string&) {
                inflight = c;
                ready = clock + latency;
                return true;
            },
            BlockLifecycleLogSink{}, 7, std::string{}, hooks, [this] { return clock; });
    }

    void seed(std::uint64_t height, BlockState state, const Hash32& hash,
              std::uint64_t next_reconcile = 0) {
        Probe::SyntheticCandidate s;
        s.key = ++key;
        s.height = height;
        s.canonical_block_hash = hash;
        s.previous_hash = h32(100000 + height - 1);
        s.state = state;
        s.canonical = state == BlockState::confirmed || state == BlockState::matured;
        s.next_reconcile_ms = next_reconcile == 0 ? clock : next_reconcile;
        Probe::seed_candidate(*ctl, *base, s, clock);
    }

    void settle() {
        for (std::size_t i = 0; i < store.entries.size(); ++i) {
            auto completion = store.entries[i].command.result_completion;
            PersistenceWriteResult result{WS::committed, {}};
            const auto type = store.entries[i].command.type;
            if (type == PersistenceCommandType::record_storage_saturation)
                ++saturation_commands;
            if (type == PersistenceCommandType::record_chain_evidence) {
                ++evidence_writes;
                if (refuse_precondition > 0) {
                    --refuse_precondition;
                    result = {WS::rejected_precondition, "injected precondition refusal"};
                } else if (refuse_storage_bound > 0) {
                    --refuse_storage_bound;
                    result = {WS::rejected_storage_bound, "injected evidence bound refusal"};
                } else {
                    ++evidence_committed;
                }
            }
            if (type == PersistenceCommandType::archive_candidate) {
                ++archive_writes;
                if (archive_cap != 0 && count_confirmed(*ctl) >= archive_cap) {
                    result = {WS::rejected_storage_bound, "archive capacity full"};
                    ++archive_refusals;
                }
            }
            if (completion) completion(result);
        }
        store.entries.clear();
    }

    void run(std::uint64_t duration_ms) {
        const std::uint64_t end = clock + duration_ms;
        while (clock < end) {
            if (inflight && clock >= ready) {
                const auto c = *inflight;
                inflight.reset();
                ctl->on_result(respond(c, chain), clock);
                settle();
            }
            FreshChainState f;
            f.tip_known = f.tip_authorized = f.synchronized = true;
            f.tip_height = chain.height;
            f.top_hash = chain.by_height.at(chain.height - 1);
            f.next_difficulty = UInt128::from_u64(3);
            f.observed_ms = clock;
            f.has_tip_deadline = true;
            f.tip_deadline_ms = ~0ull >> 1;
            f.authority_generation = f.daemon_generation = 1;
            ctl->tick(clock, f, false);
            settle();
            if (inflight)
                clock += std::max<std::uint64_t>(1, ready > clock ? ready - clock : 1);
            else
                clock += 5;
        }
    }
};

// ---------------------------------------------------------------------------
// 3. Extended simulated volatile archival stays bounded.
// ---------------------------------------------------------------------------
void test_volatile_archival_bounded_memory(const FixtureData& fx) {
    BlockLifecycleLimits limits;
    limits.max_archived_summaries = 8;
    ModelRig rig(fx, limits, false);
    rig.latency = 1;
    for (std::uint64_t h = 999; h <= 1001; ++h) rig.chain.put(h);
    for (int batch = 1; batch <= 5; ++batch) {
        for (int i = 0; i < 1000; ++i) {
            rig.seed(1000, BlockState::matured, h32(7000000 + rig.key));
            rig.clock += 60001;
            FreshChainState f;
            f.tip_known = f.tip_authorized = f.synchronized = true;
            f.tip_height = rig.chain.height;
            f.top_hash = rig.chain.by_height.at(rig.chain.height - 1);
            f.next_difficulty = UInt128::from_u64(3);
            f.observed_ms = rig.clock;
            f.has_tip_deadline = true;
            f.tip_deadline_ms = ~0ull >> 1;
            f.authority_generation = f.daemon_generation = 1;
            rig.ctl->tick(rig.clock, f, false);
        }
        const auto m = rig.ctl->metrics();
        check(m.current.archived_summaries <= 8 &&
                  m.current.archived_total == m.current.archived_summaries,
              "batch " + std::to_string(batch) +
                  ": volatile archived lifecycle telemetry matches bounded summaries");
        check(rig.ctl->archived_snapshots().size() <= 8,
              "batch " + std::to_string(batch) + ": archived summaries remain bounded");
    }
    const auto final = rig.ctl->metrics();
    check(final.cumulative.candidates_archived == 5000 &&
              final.current.archived_total <= 8 &&
              final.current.archived_matured <= 8,
          "5000 volatile archivals keep bounded lifecycle state and accurate tally");
}

// ---------------------------------------------------------------------------
// 4. Archived evidence rejection: no divergence, retry, recovery and restart.
// ---------------------------------------------------------------------------
void test_archived_evidence_rejection_retry_and_restart(const FixtureData& fx) {
    // Modeled scheduling retry: the first two durable evidence attempts are
    // refused (precondition and storage bound); memory must remain confirmed
    // and the next archived reconciliation retries and commits.
    {
        ModelRig rig(fx, BlockLifecycleLimits{});
        rig.latency = 1;
        for (std::uint64_t h = 999; h <= 1001; ++h) rig.chain.put(h);
        rig.seed(1000, BlockState::confirmed, rig.chain.by_height.at(1000));
        rig.run(70000);
        check(count_confirmed(*rig.ctl) == 1,
              "confirmed row archived before evidence refusal test");
        rig.refuse_precondition = 1;
        rig.refuse_storage_bound = 1;
        for (std::uint64_t h = 1002; h <= 1100; ++h) rig.chain.put(h);
        rig.run(300000);
        const auto m = rig.ctl->metrics();
        const auto snap = rig.ctl->archived_snapshots().at(0);
        check(snap.state == BlockState::matured && snap.canonical &&
                  snap.confirmations == rig.chain.height - 1000 &&
                  snap.chain_height == rig.chain.height,
              "refused archived evidence leaves lifecycle consistent until retry commits");
        check(count_matured(*rig.ctl) == 1 && count_confirmed(*rig.ctl) == 0,
              "archived summary converges to matured after retry");
        check(m.current.archived_matured == 1 &&
                  m.current.archived_confirmed == 0 &&
                  m.cumulative.archived_transitions == 1 &&
                  m.cumulative.matured_blocks == 1,
              "archived telemetry counts only the committed transition");
        check(rig.evidence_writes >= 3 && rig.evidence_committed == 1,
              "rejected evidence writes are retried and only one commits (writes=" +
                  std::to_string(rig.evidence_writes) + ", committed=" +
                  std::to_string(rig.evidence_committed) + ")");
        check(m.current.storage_saturated == 0 && rig.saturation_commands == 0,
              "archived evidence bound refusal does not latch durable saturation");
    }

    // Real SQLite: the first durable archived evidence write is refused before
    // reaching the store; memory stays equal to the durable confirmed row. The
    // retry commits, and a reopen recovers the matured state.
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    const auto path = std::filesystem::temp_directory_path() /
                      ("mp011a_r4b_evidence_" + std::to_string(stamp) + ".db");
    auto cleanup = [&] {
        std::error_code ec;
        std::filesystem::remove(path, ec);
        std::filesystem::remove(path.string() + "-wal", ec);
        std::filesystem::remove(path.string() + "-shm", ec);
    };
    cleanup();
    PersistenceConfig cfg;
    cfg.database_path = path.string();
    cfg.integrity_check_on_open = false;
    cfg.admission_reserve = 1;
    cfg.max_chain_evidence_per_candidate = MIN_CHAIN_EVIDENCE_PER_CANDIDATE;
    cfg.max_archived_candidates = 4;
    cfg.max_candidate_tombstones = 16;
    CandidateSetup setup(fx, 176515, "mp011a-r4b-durable");
    CandidateAdmissionGate gate(*setup.registry);
    const auto candidate = gate.admit(*setup.receipt, setup.built, setup.chain,
                                      1000, 1,
                                      std::optional<Hash32>{setup.expected_hash}).candidate;
    const std::uint64_t height = candidate->height();
    const std::uint64_t unlock = candidate->miner_tx_unlock_time();
    const Hash32 hash = candidate->canonical_block_hash();

    {
        Persistence p(cfg);
        const auto init = p.initialize();
        check(init.status == RecoveryStatus::clean_start, "durable test store opens");
        auto write = [&](PersistenceCommand cmd) {
            PersistenceWriteResult out;
            bool done = false;
            cmd.result_completion = [&](const PersistenceWriteResult& r) {
                out = r;
                done = true;
            };
            check(p.submit_command(std::move(cmd)), "durable write enqueued");
            for (int i = 0; i < 4000 && !done; ++i) {
                (void)p.poll_completions();
                if (!done) std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            check(done, "durable write completed");
            return out;
        };
        PersistenceCommand admit;
        admit.type = PersistenceCommandType::admit_candidate;
        admit.admitted_candidate = candidate;
        admit.candidate_admission_sequence = 1;
        check(write(std::move(admit)).status == WS::committed, "admit committed");
        PersistenceCommand intention;
        intention.type = PersistenceCommandType::record_submission_intention;
        intention.candidate_admission_sequence = 1;
        intention.attempt_generation = 1;
        intention.controller_lifetime = 77;
        intention.transport_lifetime = 88;
        intention.height = candidate->height();
        intention.parent_hash = candidate->previous_hash();
        intention.network_difficulty = candidate->network_difficulty();
        intention.authority_generation = candidate->authority_generation();
        intention.deadline_ms = 5000;
        intention.gate_epoch = 1;
        check(write(std::move(intention)).status == WS::committed,
              "intention committed");
        PersistenceCommand accepted;
        accepted.type = PersistenceCommandType::record_submission_outcome;
        accepted.candidate_admission_sequence = 1;
        accepted.attempt_generation = 1;
        PersistedSubmissionAttempt attempt;
        attempt.candidate_admission_sequence = 1;
        attempt.attempt_generation = 1;
        attempt.started_ms = 100;
        attempt.finished_ms = 110;
        attempt.outcome = SubmissionTransportOutcome::accepted;
        attempt.request_fully_sent = true;
        attempt.response_received = true;
        attempt.transmission_started = true;
        attempt.request_bytes_sent = 700;
        attempt.response_bytes = 40;
        attempt.status = "OK";
        attempt.controller_lifetime = 77;
        attempt.transport_lifetime = 88;
        accepted.attempt_evidence = attempt;
        accepted.new_state = BlockState::accepted;
        check(write(std::move(accepted)).status == WS::committed,
              "accepted outcome committed");
        PersistenceCommand confirmed;
        confirmed.type = PersistenceCommandType::record_chain_evidence;
        confirmed.candidate_admission_sequence = 1;
        PersistedChainEvidence e;
        e.candidate_admission_sequence = 1;
        e.observed_ms = 1000;
        e.candidate_hash = hash;
        e.candidate_height = height;
        e.unlock_time = unlock;
        e.state_before = BlockState::accepted;
        e.state_after = BlockState::confirmed;
        e.event = "block_confirmed";
        e.observation = ReconciliationObservation::canonical;
        e.canonical = true;
        e.chain_height = height + 1;
        e.confirmations = 1;
        e.depth = 0;
        confirmed.chain_evidence = e;
        confirmed.new_state = BlockState::confirmed;
        confirmed.canonical = true;
        confirmed.confirmations = 1;
        confirmed.chain_height = e.chain_height;
        check(write(std::move(confirmed)).status == WS::committed,
              "confirmed evidence committed");
        PersistenceCommand archive;
        archive.type = PersistenceCommandType::archive_candidate;
        archive.candidate_admission_sequence = 1;
        archive.archive_reason = "confirmed_immature";
        archive.expected_state = BlockState::confirmed;
        check(write(std::move(archive)).status == WS::committed,
              "archived confirmed committed");
        p.shutdown();
    }

    std::uint64_t clock = 5000;
    {
        Persistence p(cfg);
        const auto init = p.initialize();
        check(init.status == RecoveryStatus::recovered_from_crash,
              "durable rejection store reopens: " + init.error);
        const RecoveryData rd = build_recovery_data(init);
        check(rd.ok(), "durable recovery validates: " + rd.error());
        bool reject_once = true;
        BlockPersistenceHooks hooks;
        hooks.submit = [&](PersistenceCommand&& command) {
            if (reject_once &&
                command.type == PersistenceCommandType::record_chain_evidence) {
                reject_once = false;
                const auto completion = command.result_completion;
                if (completion)
                    completion(PersistenceWriteResult{WS::rejected_precondition,
                                                      "injected durable refusal"});
                return true;
            }
            return p.submit_command(std::move(command));
        };
        hooks.capacity = [&] { return p.capacity(); };
        hooks.healthy = [&] { return p.healthy(); };
        BlockLifecycleLimits limits;
        limits.archived_reconcile_interval_ms = 10;
        BlockSubmissionController controller(
            *setup.registry, limits, false,
            [](const SubmissionRpcCommand&, std::string&) { return true; },
            BlockLifecycleLogSink{}, 7, std::string{}, hooks,
            [&] { return clock; });
        check(controller.restore_from_recovery(rd, clock),
              "controller restores durable archived row");
        Hash32 top = h32(975001);
        check(Probe::apply_archived_observation(
                  controller, 1, clock, unlock, top, true, false, 59,
                  ReconciliationObservation::canonical),
              "first archived maturity observation applies");
        auto snap = controller.archived_snapshots().at(0);
        check(snap.state == BlockState::confirmed && snap.canonical &&
                  count_confirmed(controller) == 1 &&
                  controller.metrics().current.archived_matured == 0,
              "durable refusal leaves in-memory lifecycle confirmed");
        check(controller.metrics().cumulative.archived_transitions == 0 &&
                  controller.metrics().cumulative.matured_blocks == 0,
              "durable refusal does not count an uncommitted transition");
        check(p.counters().archived_candidates == 1 &&
                  p.counters().evidence == 1 &&
                  p.metrics().healthy,
              "durable refusal leaves the store healthy with no extra evidence row");

        check(Probe::apply_archived_observation(
                  controller, 1, clock + 1, unlock, top, true, false, 59,
                  ReconciliationObservation::canonical),
              "retry archived maturity observation applies");
        for (int i = 0; i < 4000; ++i) {
            (void)p.poll_completions();
            if (p.metrics().outstanding_commands == 0) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        snap = controller.archived_snapshots().at(0);
        check(snap.state == BlockState::matured && snap.canonical &&
                  count_matured(controller) == 1 &&
                  controller.metrics().current.archived_matured == 1,
              "retry commits and converges in-memory archived state to matured");
        check(controller.metrics().cumulative.archived_transitions == 1 &&
                  controller.metrics().cumulative.matured_blocks == 1,
              "retry commit counts one archived transition");
        check(p.counters().evidence == 2 &&
                  p.counters().archived_candidates == 1,
              "retry commit adds exactly one durable archived evidence row");
        p.shutdown();
    }
    {
        Persistence p(cfg);
        const auto init = p.initialize();
        check(init.status == RecoveryStatus::recovered_from_crash,
              "durable retry store reopens: " + init.error);
        const RecoveryData rd = build_recovery_data(init);
        check(rd.ok(), "post-retry recovery validates: " + rd.error());
        check(rd.archived().size() == 1 &&
                  rd.archived().front().lifecycle_state() == BlockState::matured &&
                  rd.archived().front().confirmations() == unlock - height &&
                  rd.archived().front().canonical(),
              "restart recovers the committed matured archived lifecycle");
        BlockLifecycleLimits limits;
        BlockSubmissionController controller(
            *setup.registry, limits, false,
            [](const SubmissionRpcCommand&, std::string&) { return true; },
            BlockLifecycleLogSink{}, 7, std::string{});
        check(controller.restore_from_recovery(rd, clock),
              "controller restores post-retry recovery");
        check(controller.metrics().current.archived_matured == 1 &&
                  controller.metrics().current.archived_confirmed == 0,
              "restart exposes matured archived telemetry");
        p.shutdown();
    }
    cleanup();
}

// ---------------------------------------------------------------------------
// 5. Prune-before-summary-trim ordering and archive-capacity latch scope.
// ---------------------------------------------------------------------------
struct CompletionStore {
    std::vector<PersistenceCommand> commands;
    std::size_t completed = 0;
    BlockPersistenceHooks hooks() {
        BlockPersistenceHooks h;
        h.submit = [this](PersistenceCommand&& command) {
            commands.push_back(std::move(command));
            return true;
        };
        h.capacity = [] {
            PersistenceCapacity c;
            c.available = true;
            c.healthy = true;
            c.critical_slots = 16;
            c.normal_slots = 16;
            c.candidates_remaining = 1000;
            c.templates_remaining = 1000;
            c.evidence_remaining = 1000;
            c.archived_remaining = 1000;
            c.archived_evidence_remaining = 1000;
            c.tombstones_remaining = 1000;
            c.evidence_per_candidate_limit = 64;
            return c;
        };
        h.healthy = [] { return true; };
        return h;
    }
    bool complete_archive(const std::vector<std::uint64_t>& pruned) {
        for (std::size_t i = completed; i < commands.size(); ++i) {
            if (commands[i].type != PersistenceCommandType::archive_candidate) continue;
            completed = i + 1;
            PersistenceWriteResult result;
            result.status = WS::committed;
            result.pruned_archived_sequences = pruned;
            const auto completion = commands[i].result_completion;
            if (completion) completion(result);
            return true;
        }
        return false;
    }
};

bool has_archived_sequence(const BlockSubmissionController& c, std::uint64_t seq) {
    for (const auto& a : c.archived_snapshots())
        if (a.admission_sequence == seq) return true;
    return false;
}

void test_prune_before_summary_trim_ordering(const FixtureData& fx) {
    CandidateSetup setup(fx, 176515, "mp011a-r4b-order");
    CandidateAdmissionGate gate(*setup.registry);
    const auto base = gate.admit(*setup.receipt, setup.built, setup.chain,
                                 1000, 1,
                                 std::optional<Hash32>{setup.expected_hash}).candidate;
    CompletionStore store;
    BlockLifecycleLimits limits;
    limits.max_candidates = 8;
    limits.max_archived_summaries = 2;
    limits.archive_hold_ms = 0;
    limits.archived_reconcile_interval_ms = 1000000;
    std::uint64_t now = 5000;
    std::vector<SubmissionRpcCommand> commands;
    BlockSubmissionController controller(
        *setup.registry, limits, false,
        [&](const SubmissionRpcCommand& c, std::string&) {
            commands.push_back(c);
            return true;
        },
        BlockLifecycleLogSink{}, 7, std::string{}, store.hooks(),
        [&] { return now; });

    auto seed = [&](std::uint64_t seq, std::uint64_t height, BlockState state) {
        Probe::SyntheticCandidate s;
        s.key = seq;
        s.height = height;
        s.canonical_block_hash = h32(880000 + seq);
        s.previous_hash = h32(880100 + seq);
        s.state = state;
        s.canonical = state == BlockState::confirmed || state == BlockState::matured;
        s.next_reconcile_ms = now + 1000000;
        Probe::seed_candidate(controller, *base, s, now);
    };
    auto tick_archive = [&](std::uint64_t seq) {
        FreshChainState chain = setup.chain;
        chain.observed_ms = now;
        chain.tip_deadline_ms = now + 1000000;
        controller.tick(now, chain, false);
        check(store.complete_archive({}),
              "archive command submitted for sequence " + std::to_string(seq));
        ++now;
    };

    // Archive sequence 2, then older sequence 1, then sequence 3 whose durable
    // completion prunes sequence 1. In-memory order is [2, 1] before 3; the
    // dead summary 1 must be forgotten before trimming so live summary 2 stays.
    seed(2, 1002, BlockState::matured);
    tick_archive(2);
    check(controller.archived_snapshots().size() == 1 &&
              has_archived_sequence(controller, 2),
          "sequence 2 archived first");
    seed(1, 1001, BlockState::matured);
    tick_archive(1);
    check(controller.archived_snapshots().size() == 2 &&
              has_archived_sequence(controller, 2) &&
              has_archived_sequence(controller, 1),
          "sequence 1 archived after sequence 2");
    seed(3, 1003, BlockState::matured);
    FreshChainState chain = setup.chain;
    chain.observed_ms = now;
    chain.tip_deadline_ms = now + 1000000;
    controller.tick(now, chain, false);
    check(store.complete_archive({1}),
          "archive command for sequence 3 submitted");
    const auto snaps = controller.archived_snapshots();
    check(snaps.size() == 2 && has_archived_sequence(controller, 2) &&
              has_archived_sequence(controller, 3) &&
              !has_archived_sequence(controller, 1),
          "pruned summary is forgotten before trim; live summary 2 is retained");
    const auto m = controller.metrics();
    check(m.current.archived_total == 2 && m.current.archived_matured == 2,
          "archived lifecycle telemetry matches the live summary set");
}

void test_trim_preserves_archived_restoration_in_flight(const FixtureData& fx) {
    CandidateSetup setup(fx, 176515, "mp011a-r4b-trim-in-flight");
    CandidateAdmissionGate gate(*setup.registry);
    const auto base = gate.admit(*setup.receipt, setup.built, setup.chain,
                                 1000, 1,
                                 std::optional<Hash32>{setup.expected_hash}).candidate;
    CapturedPersistence store;
    store.capacity.tombstones_remaining = 1000;
    store.capacity.archived_remaining = 1000;
    store.capacity.archived_evidence_remaining = 1000;
    store.capacity.evidence_remaining = 1000;
    BlockLifecycleLimits limits;
    limits.max_candidates = 8;
    limits.max_archived_summaries = 1;
    std::uint64_t now = 1000;
    BlockSubmissionController controller(
        *setup.registry, limits, false,
        [](const SubmissionRpcCommand&, std::string& error) {
            error = "idle";
            return false;
        },
        BlockLifecycleLogSink{}, 7, std::string{}, store.hooks(),
        [&] { return now; });
    auto seed = [&](std::uint64_t seq, std::uint64_t height, BlockState state) {
        Probe::SyntheticCandidate s;
        s.key = seq;
        s.height = height;
        s.canonical_block_hash = h32(890000 + seq);
        s.previous_hash = h32(890100 + seq);
        s.state = state;
        s.canonical = state == BlockState::matured;
        s.next_reconcile_ms = ~0ull >> 2;
        Probe::seed_candidate(controller, *base, s, now);
    };
    FreshChainState none;

    seed(1, 1000, BlockState::orphaned);  // unprotected archived row O
    now += 60001;
    controller.tick(now, none, false);
    store.commit_all();
    store.entries.clear();
    check(controller.archived_snapshots().size() == 1 &&
              has_archived_sequence(controller, 1),
          "orphaned row archived before restoration race");

    seed(2, 1001, BlockState::matured);   // summary-trim competitor M
    now += 60001;
    controller.tick(now, none, false);
    check(store.pending(PersistenceCommandType::archive_candidate) == 1,
          "archive of competing row queued but not yet committed");
    check(Probe::apply_archived_observation(
              controller, 1, now, 1020, h32(890999), true, false, 19,
              ReconciliationObservation::canonical),
          "restoration observation queues durable evidence");
    check(store.pending(PersistenceCommandType::record_chain_evidence) == 1,
          "restoration evidence is committing while trim runs");
    store.commit_all();

    bool tracked = false;
    BlockState state = BlockState::discovered;
    for (const auto& a : controller.archived_snapshots()) {
        if (a.admission_sequence == 1) {
            tracked = true;
            state = a.state;
        }
    }
    const auto m = controller.metrics();
    check(tracked && state == BlockState::confirmed &&
              m.current.archived_confirmed == 1 &&
              m.current.archived_orphaned == 0 &&
              m.cumulative.restored_blocks == 1,
          "summary trim skips an archived row whose restoration evidence is in flight");
}

}  // namespace

int main(int argc, char** argv) {
    try {
        if (argc < 2)
            throw std::runtime_error("usage: mp-mp011a-r4b-tests <fixtures-dir>");
        const std::string dir = argv[1];
        const auto fx = load_fixture(dir + "/swap-mainnet-16276122.txt",
                                     dir + "/swap-mainnet-16276122.block");
        auto run = [](const char* name, auto&& fn) {
            try {
                fn();
            } catch (const std::exception& e) {
                throw std::runtime_error(std::string(name) + ": " + e.what());
            }
        };
        run("telemetry-console", [&] { test_telemetry_and_console_archived_lifecycle(); });
        run("server-snapshot", [&] { test_actual_server_telemetry_snapshot(fx); });
        run("progress", [&] { test_archived_confirmation_progress_without_transition(fx); });
        run("volatile", [&] { test_volatile_archival_bounded_memory(fx); });
        run("evidence", [&] { test_archived_evidence_rejection_retry_and_restart(fx); });
        run("ordering", [&] { test_prune_before_summary_trim_ordering(fx); });
        run("trim-in-flight", [&] { test_trim_preserves_archived_restoration_in_flight(fx); });
        std::cout << "mp-mp011a-r4b-tests: " << checks << " checks passed\n";
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "mp-mp011a-r4b-tests FAIL: " << e.what() << '\n';
        return 1;
    }
}
