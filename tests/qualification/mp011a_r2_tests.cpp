// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Swap MicroPool contributors
//
// MP-011A-R2: guarded archival of confirmed-immature canonical candidates.
// Focused deterministic qualification: CPU-only, isolated mock RPC/persistence
// temp files. No live daemon, production port, live database or production
// behavior outside the guarded archival design is exercised.
#include "test_support.hpp"
#include "block_submission_test_support.hpp"
#include "persistence_capture_rig.hpp"

#include "tst/micropool/block_submission.hpp"
#include "tst/micropool/candidate_admission.hpp"
#include "tst/micropool/chain_rules.hpp"
#include "tst/micropool/persistence.hpp"
#include "tst/micropool/recovery_data.hpp"
#include "tst/micropool/test_support.hpp"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <iostream>
#include <map>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

using namespace tst::micropool;
using namespace mp_block_test;
using namespace mp_persistence_rig;
using namespace mp_server_test;
using WS = PersistenceWriteStatus;

namespace {

int checks = 0;
void check(bool ok, const std::string& why) {
    ++checks;
    if (!ok) throw std::runtime_error("FAIL: " + why);
}

Hash32 synthetic_hash(std::uint64_t seed) {
    Hash32 out{};
    for (std::size_t i = 0; i < 8; ++i)
        out[i] = static_cast<std::uint8_t>((seed >> (8 * i)) & 0xffu);
    for (std::size_t i = 8; i < out.size(); ++i)
        out[i] = static_cast<std::uint8_t>((seed * 131u + i * 17u + 7u) & 0xffu);
    return out;
}

std::string hash_hex32(const Hash32& hash) {
    return encode_hex(std::span<const std::uint8_t>(hash.data(), hash.size()));
}

struct TestChain {
    std::uint64_t chain_height = 0;
    Hash32 top_hash{};
    UInt128 difficulty = UInt128::from_u64(3);
    std::map<Hash32, std::uint64_t> by_hash;
    std::map<std::uint64_t, Hash32> by_height;

    void put(std::uint64_t height, const Hash32& hash) {
        by_height[height] = hash;
        by_hash[hash] = height;
    }
};

SubmissionRpcResult base_result_for(const SubmissionRpcCommand& command) {
    SubmissionRpcResult result;
    result.session_id = command.session_id;
    result.controller_lifetime = command.controller_lifetime;
    result.generation = command.generation;
    result.candidate_key = command.candidate_key;
    result.stage = command.stage;
    result.kind = command.kind;
    result.candidate_hash = command.candidate_hash;
    result.request_fully_sent = true;
    result.response_received = true;
    result.transmission_started = true;
    return result;
}

SubmissionRpcResult respond_to_query(const SubmissionRpcCommand& command,
                                     const TestChain& chain) {
    SubmissionRpcResult result = base_result_for(command);
    if (command.kind == SubmissionRpcKind::get_info) {
        GetInfoResult info;
        info.height = chain.chain_height;
        info.target_height = chain.chain_height;
        info.top_block_hash = chain.top_hash;
        info.top_block_hash_hex = hash_hex32(chain.top_hash);
        info.difficulty = chain.difficulty;
        info.mainnet = true;
        info.nettype = "mainnet";
        info.outgoing_connections_count = 1;
        info.offline = false;
        info.untrusted = false;
        result.info = info;
        return result;
    }
    Hash32 found_hash{};
    std::uint64_t found_height = 0;
    bool found = false;
    if (command.kind == SubmissionRpcKind::get_block_header_by_hash) {
        const auto it = chain.by_hash.find(command.block_hash);
        if (it != chain.by_hash.end()) {
            found = true;
            found_hash = command.block_hash;
            found_height = it->second;
        }
    } else if (command.kind == SubmissionRpcKind::get_block_header_by_height) {
        const auto it = chain.by_height.find(command.height);
        if (it != chain.by_height.end()) {
            found = true;
            found_hash = it->second;
            found_height = command.height;
        }
    } else {
        result.submission_outcome = SubmissionTransportOutcome::not_submitted;
        result.request_fully_sent = false;
        result.response_received = false;
        result.transmission_started = false;
        return result;
    }
    if (!found) {
        result.error = RpcError::rpc_error;
        result.rpc_error_code = -5;
        result.header.reset();
        return result;
    }
    BlockHeaderResult header;
    header.height = found_height;
    header.hash = found_hash;
    header.hash_hex = hash_hex32(found_hash);
    header.prev_hash = found_height == 0 ? Hash32{} : chain.by_height.at(found_height - 1);
    header.prev_hash_hex = hash_hex32(header.prev_hash);
    header.depth = chain.chain_height > found_height + 1
                       ? chain.chain_height - found_height - 1
                       : 0;
    header.orphan_status = false;
    header.untrusted = false;
    header.difficulty = chain.difficulty;
    result.header = header;
    return result;
}

struct QualificationRig {
    std::vector<SubmissionRpcCommand> commands;
    std::vector<std::string> log_events;
    std::vector<std::string> log_fields;
    CapturedPersistence store;
    std::unique_ptr<BlockSubmissionController> controller;
    std::unique_ptr<CandidateSetup> setup;
    std::shared_ptr<const AdmittedCandidate> base_candidate;
    BlockLifecycleLimits limits;
    std::uint64_t clock = 2000;

    QualificationRig(const FixtureData& fixture, BlockLifecycleLimits lim,
                     bool with_persistence = true) : limits(lim) {
        setup = std::make_unique<CandidateSetup>(fixture, 176515, "mp011a-r2");
        CandidateAdmissionGate gate(*setup->registry);
        const auto admitted = gate.admit(*setup->receipt, setup->built,
                                         setup->chain, 1000, 1,
                                         std::optional<Hash32>{setup->expected_hash});
        check(admitted.ok && admitted.candidate != nullptr,
              "base genuine candidate admission for qualification scaffolding");
        base_candidate = admitted.candidate;
        store.capacity.tombstones_remaining = 10000;
        store.capacity.archived_remaining = 10000;
        store.capacity.archived_evidence_remaining = 10000;
        BlockPersistenceHooks hooks;
        if (with_persistence) hooks = store.hooks();
        controller = std::make_unique<BlockSubmissionController>(
            *setup->registry, limits, true,
            [this](const SubmissionRpcCommand& command, std::string&) {
                commands.push_back(command);
                return true;
            },
            BlockLifecycleLogSink{[this](const std::string& event, const std::string& fields) {
                log_events.push_back(event);
                log_fields.push_back(fields);
            }},
            7, std::string{}, hooks,
            [this] { return clock; });
    }

    void seed(const test_support::ControllerProbe::SyntheticCandidate& spec) {
        test_support::ControllerProbe::seed_candidate(
            *controller, *base_candidate, spec, clock);
    }

    std::size_t log_count(const std::string& event) const {
        return static_cast<std::size_t>(
            std::count(log_events.begin(), log_events.end(), event));
    }

    bool has_log_field(const std::string& event, const std::string& needle) const {
        for (std::size_t i = 0; i < log_events.size(); ++i)
            if (log_events[i] == event && log_fields[i].find(needle) != std::string::npos)
                return true;
        return false;
    }
};

FreshChainState fresh_chain_from(const TestChain& chain, std::uint64_t now) {
    FreshChainState state;
    state.tip_known = true;
    state.tip_authorized = true;
    state.synchronized = true;
    state.tip_height = chain.chain_height;
    state.top_hash = chain.top_hash;
    state.next_difficulty = chain.difficulty;
    state.observed_ms = now;
    state.has_tip_deadline = true;
    state.tip_deadline_ms = 1000000000;
    state.authority_generation = 1;
    state.daemon_generation = 1;
    return state;
}

void seed_immature_chain(QualificationRig& rig, TestChain& chain,
                         std::uint64_t count, std::uint64_t tip_height,
                         std::uint64_t next_reconcile_ms) {
    chain.by_hash.clear();
    chain.by_height.clear();
    const std::uint64_t first = tip_height - count + 1;
    for (std::uint64_t h = first - 1; h <= tip_height; ++h) {
        const Hash32 hash = synthetic_hash(100000 + h);
        chain.put(h, hash);
    }
    chain.chain_height = tip_height + 1;
    chain.top_hash = chain.by_height.at(tip_height);
    std::uint64_t key = 0;
    for (std::uint64_t h = first; h <= tip_height; ++h) {
        test_support::ControllerProbe::SyntheticCandidate spec;
        spec.key = ++key;
        spec.height = h;
        spec.canonical_block_hash = chain.by_height.at(h);
        spec.previous_hash = chain.by_height.at(h - 1);
        spec.state = BlockState::confirmed;
        spec.canonical = true;
        spec.confirmations = chain.chain_height - h;
        spec.has_intention = true;
        spec.next_reconcile_ms = next_reconcile_ms;
        rig.seed(spec);
    }
}

void pump_queries(QualificationRig& rig, const TestChain& chain,
                  std::size_t max_commands) {
    std::size_t processed = 0;
    while (processed < max_commands) {
        rig.commands.clear();
        rig.controller->tick(rig.clock, fresh_chain_from(chain, rig.clock), false);
        rig.store.commit_all();
        if (rig.commands.empty()) {
            rig.clock += 1;
            ++processed;
            continue;
        }
        const auto command = rig.commands.front();
        rig.commands.erase(rig.commands.begin());
        if (command.kind == SubmissionRpcKind::submit_block) {
            ++processed;
            continue;
        }
        rig.controller->on_result(respond_to_query(command, chain), rig.clock);
        rig.store.commit_all();
        rig.clock += 1;
        ++processed;
    }
}

// ---------------------------------------------------------------------------
// 1. Reproduced 62-slot starvation recovers without chain advancement
// ---------------------------------------------------------------------------
void test_starvation_reclaims_without_chain_advancement(const FixtureData& fixture) {
    QualificationRig rig(fixture, BlockLifecycleLimits{});
    rig.clock = 2000;
    const std::uint64_t far = 10000000;
    TestChain chain;
    seed_immature_chain(rig, chain, 59, 1059, far);

    test_support::ControllerProbe::SyntheticCandidate accepted;
    accepted.key = 60;
    accepted.height = 1060;
    accepted.canonical_block_hash = synthetic_hash(900060);
    accepted.previous_hash = chain.top_hash;
    accepted.state = BlockState::accepted;
    accepted.has_intention = true;
    accepted.next_reconcile_ms = far;
    rig.seed(accepted);
    test_support::ControllerProbe::SyntheticCandidate unknown = accepted;
    unknown.key = 61;
    unknown.canonical_block_hash = synthetic_hash(900061);
    unknown.state = BlockState::unknown_outcome;
    rig.seed(unknown);
    test_support::ControllerProbe::SyntheticCandidate awaiting = accepted;
    awaiting.key = 62;
    awaiting.height = 1061;
    awaiting.canonical_block_hash = synthetic_hash(900062);
    awaiting.previous_hash = synthetic_hash(900060);
    awaiting.state = BlockState::awaiting_eligibility;
    awaiting.has_intention = false;
    rig.seed(awaiting);

    check(rig.controller->mining_paused() &&
              rig.controller->pause_reason() == "hot_ledger_capacity",
          "default 62-slot hot ledger reproduces hot_ledger_capacity pause");
    check(rig.controller->metrics().current.total_candidates == 62,
          "reproduced scenario starts with 62 hot records");

    // No chain advancement: the same stalled chain is ticked, and retention
    // must retire the 59 canonical confirmed-immature records safely.
    rig.controller->tick(rig.clock, fresh_chain_from(chain, rig.clock), false);
    rig.store.commit_all();
    ++rig.clock;

    const std::size_t archive_commands =
        rig.store.count(PersistenceCommandType::archive_candidate);
    check(archive_commands == 59,
          "all 59 confirmed-immature candidates submit confirmed_immature archival");
    for (const auto& entry : rig.store.entries) {
        if (entry.command.type != PersistenceCommandType::archive_candidate) continue;
        check(entry.command.archive_reason == "confirmed_immature",
              "confirmed-immature archive reason is confirmed_immature");
        check(entry.command.expected_state == BlockState::confirmed,
              "confirmed-immature archive pins the durable confirmed state");
    }
    const auto m = rig.controller->metrics();
    check(m.current.total_candidates == 3,
          "confirmed-immature hot slots are reclaimed with no chain advancement");
    check(m.current.confirmed == 0,
          "hot confirmed gauge excludes archived confirmed records");
    check(m.current.archived_total == 59 && m.current.archived_confirmed == 59,
          "archived lifecycle telemetry accounts all 59 confirmed-immature records");
    check(m.current.archived_summaries == 59,
          "all protected confirmed-immature rows retain reconciliation summaries");
    check(!rig.controller->mining_paused() && rig.controller->pause_reason().empty(),
          "pause clears after durable confirmed-immature archival without chain work");
    check(rig.log_count("mining_resumed") >= 1,
          "mining_resumed is emitted after hot slots are reclaimed");
    check(rig.has_log_field("candidate_archived", "\"reason\":\"confirmed_immature\""),
          "candidate_archived records the confirmed_immature reason");
    check(rig.store.count(PersistenceCommandType::admit_candidate) == 0,
          "confirmed-immature archival does not re-admit or retransmit anything");

    // Stalled-chain archived reconciliation: all 59 remain protected canonical
    // confirmed records while the same chain height stays below every unlock.
    for (const auto& snap : rig.controller->archived_snapshots())
        check(snap.state == BlockState::confirmed, "archived row starts confirmed");
    rig.clock = 10000; // archived due, hot accepted/unknown scheduled far away
    pump_queries(rig, chain, 2000);
    check(rig.controller->metrics().current.archived_confirmed == 59 &&
              rig.controller->metrics().current.archived_matured == 0,
          "stalled-chain reconciliation retains all 59 archived candidates as immature");
    check(rig.controller->archived_snapshots().size() == 59,
          "no protected archived summary is evicted under stalled reconciliation");

    // External advancement is no longer needed to reclaim slots, and once the
    // chain does advance every archived protected row remains reconcilable.
    for (std::uint64_t h = 1060; h < 1120; ++h)
        chain.put(h, synthetic_hash(200000 + h));
    chain.chain_height = 1120;
    chain.top_hash = chain.by_height.at(1119);
    pump_queries(rig, chain, 4000);
    const auto matured = rig.controller->metrics();
    check(matured.current.archived_confirmed == 0 &&
              matured.current.archived_matured == 59,
          "all 59 archived confirmed-immature rows mature through reconciliation");
    check(matured.cumulative.matured_blocks >= 59,
          "archived maturity counts remain cumulative");
}

// ---------------------------------------------------------------------------
// 2. Durable archive pressure, premature-pruning prevention and low limits
// ---------------------------------------------------------------------------
struct TempDb {
    std::filesystem::path path;
    explicit TempDb(const std::string& name) {
        const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
        path = std::filesystem::temp_directory_path() /
               ("mp011a_r2_" + name + "_" + std::to_string(stamp) + ".db");
        cleanup();
    }
    ~TempDb() { cleanup(); }
    void cleanup() {
        std::error_code ec;
        std::filesystem::remove(path, ec);
        std::filesystem::remove(path.string() + "-wal", ec);
        std::filesystem::remove(path.string() + "-shm", ec);
    }
};

PersistenceConfig persistence_config(const std::string& path,
                                     std::size_t max_archived) {
    PersistenceConfig c;
    c.database_path = path;
    c.integrity_check_on_open = false;
    c.admission_reserve = 1;
    c.max_chain_evidence_per_candidate = MIN_CHAIN_EVIDENCE_PER_CANDIDATE;
    c.max_archived_candidates = max_archived;
    c.max_candidate_tombstones = 16;
    return c;
}

class RealStore {
public:
    explicit RealStore(PersistenceConfig cfg) : p_(std::move(cfg)) {
        init_ = p_.initialize();
        if (init_.status != RecoveryStatus::clean_start &&
            init_.status != RecoveryStatus::recovered_from_crash)
            throw std::runtime_error("store init failed: " + init_.error);
    }
    ~RealStore() { p_.shutdown(); }
    Persistence& p() { return p_; }
    const RecoveryResult& init() const { return init_; }

    BlockPersistenceHooks hooks() {
        BlockPersistenceHooks h;
        h.submit = [this](PersistenceCommand&& command) {
            return p_.submit_command(std::move(command));
        };
        h.capacity = [this] { return p_.capacity(); };
        h.healthy = [this] { return p_.healthy(); };
        return h;
    }

    void poll() { (void)p_.poll_completions(); }

    PersistenceWriteResult write(PersistenceCommand cmd) {
        PersistenceWriteResult out;
        out.status = WS::critical_failure;
        bool done = false;
        cmd.result_completion = [&](const PersistenceWriteResult& r) {
            out = r;
            done = true;
        };
        if (!p_.submit_command(std::move(cmd))) {
            out.status = WS::not_enqueued_backpressure;
            return out;
        }
        for (int i = 0; i < 4000 && !done; ++i) {
            p_.poll_completions();
            if (!done) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        if (!done) throw std::runtime_error("write completion timeout");
        return out;
    }

private:
    Persistence p_;
    RecoveryResult init_;
};

void poll_until_quiet(RealStore& store, int timeout_ms = 4000) {
    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    while (std::chrono::steady_clock::now() < deadline) {
        store.poll();
        if (store.p().metrics().outstanding_commands == 0) return;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    throw std::runtime_error("persistence completion timeout");
}

constexpr std::uint64_t kLifetime = 77;
constexpr std::uint64_t kTransport = 88;
constexpr std::uint32_t kFirstSequence = 176515;

std::shared_ptr<const AdmittedCandidate> genuine_candidate(CandidateSetup& setup,
                                                           std::uint64_t seq) {
    CandidateAdmissionGate gate(*setup.registry);
    const auto admitted = gate.admit(*setup.receipt, setup.built, setup.chain,
                                     1000, seq,
                                     std::optional<Hash32>{setup.expected_hash});
    if (!admitted.ok || !admitted.candidate)
        throw std::runtime_error("genuine candidate admission failed: " + admitted.error);
    return admitted.candidate;
}

PersistenceCommand admit_cmd(const std::shared_ptr<const AdmittedCandidate>& c) {
    PersistenceCommand cmd;
    cmd.type = PersistenceCommandType::admit_candidate;
    cmd.admitted_candidate = c;
    cmd.candidate_admission_sequence = c->admission_sequence();
    return cmd;
}

PersistenceCommand intention_cmd(const std::shared_ptr<const AdmittedCandidate>& c,
                                 std::uint64_t seq) {
    PersistenceCommand cmd;
    cmd.type = PersistenceCommandType::record_submission_intention;
    cmd.candidate_admission_sequence = seq;
    cmd.attempt_generation = 1;
    cmd.controller_lifetime = kLifetime;
    cmd.transport_lifetime = kTransport;
    cmd.height = c->height();
    cmd.parent_hash = c->previous_hash();
    cmd.network_difficulty = c->network_difficulty();
    cmd.authority_generation = c->authority_generation();
    cmd.deadline_ms = 5000;
    cmd.gate_epoch = 1;
    return cmd;
}

PersistenceCommand accepted_cmd(const std::shared_ptr<const AdmittedCandidate>& c,
                                std::uint64_t seq) {
    PersistenceCommand cmd;
    cmd.type = PersistenceCommandType::record_submission_outcome;
    cmd.candidate_admission_sequence = seq;
    cmd.attempt_generation = 1;
    PersistedSubmissionAttempt a;
    a.candidate_admission_sequence = seq;
    a.attempt_generation = 1;
    a.started_ms = 100;
    a.finished_ms = 110;
    a.outcome = SubmissionTransportOutcome::accepted;
    a.request_fully_sent = true;
    a.response_received = true;
    a.transmission_started = true;
    a.request_bytes_sent = 700;
    a.response_bytes = 40;
    a.status = "OK";
    a.controller_lifetime = kLifetime;
    a.transport_lifetime = kTransport;
    cmd.attempt_evidence = a;
    cmd.new_state = BlockState::accepted;
    (void)c;
    return cmd;
}

PersistenceCommand confirmed_cmd(const std::shared_ptr<const AdmittedCandidate>& c,
                                 std::uint64_t seq) {
    PersistenceCommand cmd;
    cmd.type = PersistenceCommandType::record_chain_evidence;
    cmd.candidate_admission_sequence = seq;
    PersistedChainEvidence e;
    e.candidate_admission_sequence = seq;
    e.observed_ms = 1000;
    e.candidate_hash = c->canonical_block_hash();
    e.candidate_height = c->height();
    e.unlock_time = c->miner_tx_unlock_time();
    e.state_before = BlockState::accepted;
    e.state_after = BlockState::confirmed;
    e.event = "block_confirmed";
    e.observation = ReconciliationObservation::canonical;
    e.canonical = true;
    e.chain_height = c->height() + 1;
    e.confirmations = 1;
    e.depth = 0;
    cmd.chain_evidence = e;
    cmd.new_state = BlockState::confirmed;
    cmd.canonical = true;
    cmd.confirmations = 1;
    cmd.chain_height = e.chain_height;
    return cmd;
}

PersistenceCommand archived_matured_cmd(const std::shared_ptr<const AdmittedCandidate>& c,
                                        std::uint64_t seq) {
    PersistenceCommand cmd;
    cmd.type = PersistenceCommandType::record_chain_evidence;
    cmd.candidate_admission_sequence = seq;
    PersistedChainEvidence e;
    e.candidate_admission_sequence = seq;
    e.observed_ms = 2000;
    e.candidate_hash = c->canonical_block_hash();
    e.candidate_height = c->height();
    e.unlock_time = c->miner_tx_unlock_time();
    e.state_before = BlockState::confirmed;
    e.state_after = BlockState::matured;
    e.event = "block_matured";
    e.observation = ReconciliationObservation::canonical;
    e.canonical = true;
    e.chain_height = c->height() + swap_coinbase_unlock_window;
    e.confirmations = swap_coinbase_unlock_window;
    e.depth = swap_coinbase_unlock_window - 1;
    e.matured = true;
    cmd.chain_evidence = e;
    cmd.new_state = BlockState::matured;
    cmd.canonical = true;
    cmd.confirmations = e.confirmations;
    cmd.chain_height = e.chain_height;
    cmd.matured = true;
    return cmd;
}

PersistenceCommand archive_confirmed_cmd(std::uint64_t seq) {
    PersistenceCommand cmd;
    cmd.type = PersistenceCommandType::archive_candidate;
    cmd.candidate_admission_sequence = seq;
    cmd.archive_reason = "confirmed_immature";
    cmd.expected_state = BlockState::confirmed;
    return cmd;
}

void write_confirmed(RealStore& store,
                     const std::shared_ptr<const AdmittedCandidate>& c,
                     std::uint64_t seq) {
    check(store.write(admit_cmd(c)).status == WS::committed, "admit committed");
    check(store.write(intention_cmd(c, seq)).status == WS::committed,
          "intention committed");
    check(store.write(accepted_cmd(c, seq)).status == WS::committed,
          "accepted outcome committed");
    check(store.write(confirmed_cmd(c, seq)).status == WS::committed,
          "confirmed evidence committed");
}

RecoveryResult archived_confirmed_bundle(std::size_t count) {
    RecoveryResult rr;
    rr.status = RecoveryStatus::recovered_from_crash;
    rr.previous_nonce_epoch = PersistedNonceEpoch{0, 1};
    rr.nonce_epoch = PersistedNonceEpoch{1, 1};
    rr.max_admission_sequence = count;
    rr.lifetime_seq = 2;
    for (std::size_t i = 1; i <= count; ++i) {
        PersistedArchivedCandidate a;
        a.admission_sequence = i;
        a.canonical_block_hash = synthetic_hash(950000 + i);
        a.height = 1000 + i;
        a.previous_hash = synthetic_hash(950100 + i);
        a.nonce8 = i;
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

void test_archive_pressure_and_low_summary_limits(
    const FixtureData& fixture22, const FixtureData& fixture23,
    const FixtureData& fixture24) {
    TempDb db("protected_capacity");
    CandidateSetup setup22(fixture22, kFirstSequence, "mp011a-r2-pressure22");
    CandidateSetup setup23(fixture23, kFirstSequence + 3, "mp011a-r2-pressure23");
    CandidateSetup setup24(fixture24, kFirstSequence + 6, "mp011a-r2-pressure24");
    auto c22 = genuine_candidate(setup22, 1);
    auto c23 = genuine_candidate(setup23, 2);
    auto c24 = genuine_candidate(setup24, 3);
    {
        RealStore store(persistence_config(db.path.string(), 2));
        write_confirmed(store, c22, 1);
        check(store.write(archive_confirmed_cmd(1)).status == WS::committed,
              "first protected confirmed-immature archive commits");
        write_confirmed(store, c23, 2);
        check(store.write(archive_confirmed_cmd(2)).status == WS::committed,
              "second protected confirmed-immature archive commits");
        write_confirmed(store, c24, 3);
        const auto refused = store.write(archive_confirmed_cmd(3));
        check(refused.status == WS::rejected_storage_bound,
              "protected archive capacity fails closed at the configured bound");
        check(refused.error.find("protected confirmed-immature archive capacity exhausted") !=
                  std::string::npos,
              "protected capacity diagnostic names the protected archive capacity");
        check(refused.error.find("--persistence-max-archived-candidates") !=
                  std::string::npos,
              "protected capacity diagnostic names the operator remedy");
        check(store.p().healthy(), "protected capacity refusal leaves store healthy");
        const auto counters = store.p().counters();
        check(counters.archived_candidates == 2 && counters.hot_candidates == 1,
              "protected refusal rolls back the new archive and keeps the hot row");
        check(counters.tombstones == 2,
              "protected refusal does not consume a tombstone for the rolled-back archive");

        check(store.write(archived_matured_cmd(c23, 2)).status == WS::committed,
              "archived confirmed row can transition to matured");
        const auto committed = store.write(archive_confirmed_cmd(3));
        check(committed.status == WS::committed,
              "archive succeeds once an unprotected terminal victim exists: " +
                  committed.error);
        check(committed.pruned_archived_sequences == std::vector<std::uint64_t>{2},
              "the matured unprotected row is the prune victim, never a protected row");
        const auto after = store.p().counters();
        check(after.archived_candidates == 2 && after.hot_candidates == 0 &&
                  after.tombstones == 3,
              "protected rows survive while bounded archive capacity is reclaimed");
    }
    {
        Persistence p(persistence_config(db.path.string(), 2));
        const auto result = p.initialize();
        check(result.status == RecoveryStatus::recovered_from_crash,
              "restart after protected capacity pressure succeeds: " + result.error);
        const RecoveryData rd = build_recovery_data(result);
        check(rd.ok(), "protected capacity recovery validates: " + rd.error());
        check(rd.archived().size() == 2,
              "both retained archived rows survive restart");
        bool saw1 = false, saw3 = false;
        for (const auto& a : rd.archived()) {
            if (a.admission_sequence() == 1) saw1 = a.lifecycle_state() == BlockState::confirmed;
            if (a.admission_sequence() == 3) saw3 = a.lifecycle_state() == BlockState::confirmed;
        }
        check(saw1 && saw3,
              "restart retains the two protected confirmed-immature rows (seq 1 and 3)");
        check(rd.archived_totals().confirmed == 2 &&
                  p.counters().tombstones == 3,
              "recovered lifecycle and tombstone totals remain accurate");
        p.shutdown();
    }

    // Low configured summary limit: protected confirmed-immature rows are
    // never evicted from reconciliation coverage.
    const RecoveryResult bundle = archived_confirmed_bundle(3);
    const RecoveryData rd = build_recovery_data(bundle);
    check(rd.ok(), "3-row archived confirmed bundle validates: " + rd.error());
    CapturedPersistence capture;
    capture.capacity.tombstones_remaining = 1000;
    capture.capacity.archived_remaining = 1000;
    capture.capacity.archived_evidence_remaining = 1000;
    BlockLifecycleLimits limits;
    limits.max_archived_summaries = 1;
    limits.archived_reconcile_interval_ms = 10;
    limits.archived_reconcile_window_blocks = 1;
    CandidateSetup controller_setup(fixture22, kFirstSequence, "mp011a-r2-summary");
    std::uint64_t now = 5000;
    BlockSubmissionController controller(
        *controller_setup.registry, limits, false,
        [](const SubmissionRpcCommand&, std::string&) { return true; },
        BlockLifecycleLogSink{}, 7, std::string{}, capture.hooks(),
        [&] { return now; });
    check(controller.restore_from_recovery(rd, now),
          "controller restores archived confirmed bundle with low summary limit");
    const auto metrics = controller.metrics();
    check(metrics.current.archived_summaries == 3,
          "low summary limit raises effective coverage for all 3 protected rows");
    check(metrics.current.archived_total == 3 &&
              metrics.current.archived_confirmed == 3,
          "archived lifecycle telemetry counts all protected rows");
    check(metrics.current.dedup_identities == 3,
          "dedup identities cover all archived rows");
    check(metrics.current.confirmed == 0 && metrics.current.total_candidates == 0,
          "archived confirmed rows do not consume hot confirmed capacity");
    for (std::uint64_t seq = 1; seq <= 3; ++seq) {
        check(test_support::ControllerProbe::apply_archived_observation(
                  controller, seq, now, 1002 + seq, synthetic_hash(960000 + seq),
                  true, false, 0, ReconciliationObservation::canonical),
              "every protected archived row remains a reconciliation target");
    }
    const auto snaps = controller.archived_snapshots();
    bool all_present = snaps.size() == 3;
    for (std::uint64_t seq = 1; seq <= 3; ++seq) {
        all_present = all_present &&
                      std::any_of(snaps.begin(), snaps.end(),
                                  [seq](const ArchivedCandidateSnapshot& s) {
                                      return s.admission_sequence == seq;
                                  });
    }
    check(all_present, "all protected sequences are present in archived snapshots");

    // Scheduling ignores the low reconcile window for protected rows.
    std::vector<SubmissionRpcCommand> commands;
    BlockSubmissionController scheduler(
        *controller_setup.registry, limits, false,
        [&](const SubmissionRpcCommand& c, std::string&) {
            commands.push_back(c);
            return true;
        },
        BlockLifecycleLogSink{}, 7, std::string{}, capture.hooks(),
        [&] { return now; });
    check(scheduler.restore_from_recovery(rd, now), "scheduler restores bundle");
    FreshChainState far_chain{};
    far_chain.tip_known = true;
    far_chain.tip_authorized = true;
    far_chain.synchronized = true;
    far_chain.tip_height = 5000;
    far_chain.top_hash = synthetic_hash(990001);
    far_chain.next_difficulty = UInt128::from_u64(2);
    far_chain.observed_ms = now;
    far_chain.has_tip_deadline = true;
    far_chain.tip_deadline_ms = 1000000000;
    far_chain.authority_generation = 1;
    far_chain.daemon_generation = 1;
    scheduler.tick(now + 100, far_chain, false);
    check(commands.size() == 1 && commands.front().kind == SubmissionRpcKind::get_info,
          "protected archived row is scheduled beyond the configured reconcile window");
    check(commands.front().candidate_key == 1,
          "reconciliation targets the oldest protected archived sequence");

    // max_archived_summaries = 0 preserves protected coverage too.
    BlockLifecycleLimits zero_limits = limits;
    zero_limits.max_archived_summaries = 0;
    const RecoveryData rd2 = build_recovery_data(archived_confirmed_bundle(2));
    BlockSubmissionController zero(
        *controller_setup.registry, zero_limits, false,
        [](const SubmissionRpcCommand&, std::string&) { return true; },
        BlockLifecycleLogSink{}, 7, std::string{}, capture.hooks(),
        [&] { return now; });
    check(zero.restore_from_recovery(rd2, now),
          "restore with zero configured summary limit succeeds");
    check(zero.metrics().current.archived_summaries == 2 &&
              zero.metrics().current.archived_confirmed == 2,
          "protected confirmed rows remain covered even at summary limit zero");
}

// ---------------------------------------------------------------------------
// 3. Maturity, reorganization and maturity rollback on archived confirmed rows
// ---------------------------------------------------------------------------
void test_archived_lifecycle_transitions_and_rollback(const FixtureData& fixture) {
    const RecoveryData rd = build_recovery_data(archived_confirmed_bundle(1));
    check(rd.ok(), "1-row archived confirmed bundle validates: " + rd.error());
    CapturedPersistence capture;
    capture.capacity.tombstones_remaining = 1000;
    capture.capacity.archived_remaining = 1000;
    capture.capacity.archived_evidence_remaining = 1000;
    BlockLifecycleLimits limits;
    limits.max_archived_summaries = 1;
    CandidateSetup setup(fixture, kFirstSequence, "mp011a-r2-transitions");
    std::uint64_t now = 5000;
    BlockSubmissionController controller(
        *setup.registry, limits, false,
        [](const SubmissionRpcCommand&, std::string&) { return true; },
        BlockLifecycleLogSink{}, 7, std::string{}, capture.hooks(),
        [&] { return now; });
    check(controller.restore_from_recovery(rd, now), "controller restores archived row");
    const std::uint64_t seq = 1;
    const std::uint64_t height = 1001;
    const std::uint64_t unlock = height + swap_coinbase_unlock_window;
    const Hash32 top = synthetic_hash(975001);

    check(test_support::ControllerProbe::apply_archived_observation(
              controller, seq, now, unlock, top, true, false, 59,
              ReconciliationObservation::canonical),
          "archived confirmed row reconciles to maturity");
    capture.commit_all();
    auto m = controller.metrics();
    check(m.current.archived_confirmed == 0 && m.current.archived_matured == 1 &&
              m.current.archived_orphaned == 0,
          "archived telemetry tracks confirmed -> matured");
    check(m.current.confirmed == 0 && m.current.matured == 0,
          "archived lifecycle counts do not pollute hot state gauges");
    check(controller.archived_snapshots().at(0).state == BlockState::matured,
          "archived snapshot state is matured");

    check(test_support::ControllerProbe::apply_archived_observation(
              controller, seq, now + 1, height + 10, top, true, false, 9,
              ReconciliationObservation::canonical),
          "archived matured row reconciles on a shorter canonical chain");
    capture.commit_all();
    m = controller.metrics();
    check(m.current.archived_confirmed == 1 && m.current.archived_matured == 0,
          "archived telemetry tracks maturity rollback matured -> confirmed");
    check(m.cumulative.maturity_revocations == 1,
          "maturity rollback increments maturity_revocations");
    check(controller.archived_snapshots().at(0).state == BlockState::confirmed,
          "archived snapshot state rolls back to confirmed");

    check(test_support::ControllerProbe::apply_archived_observation(
              controller, seq, now + 2, height + 10, synthetic_hash(975002),
              false, true, 9, ReconciliationObservation::alternative_chain),
          "archived confirmed row reconciles through reorganization");
    capture.commit_all();
    m = controller.metrics();
    check(m.current.archived_confirmed == 0 && m.current.archived_orphaned == 1,
          "archived telemetry tracks confirmed -> orphaned");
    check(m.cumulative.orphaned_blocks == 1,
          "archived reorganization increments orphaned_blocks");
    check(controller.archived_snapshots().at(0).state == BlockState::orphaned,
          "archived snapshot state is orphaned");

    check(test_support::ControllerProbe::apply_archived_observation(
              controller, seq, now + 3, height + 5, top, true, false, 4,
              ReconciliationObservation::canonical),
          "archived orphaned row reconciles back to canonical");
    capture.commit_all();
    m = controller.metrics();
    check(m.current.archived_confirmed == 1 && m.current.archived_orphaned == 0,
          "archived telemetry tracks orphaned -> confirmed restoration");
    check(capture.count(PersistenceCommandType::record_chain_evidence) == 4,
          "every archived transition writes durable chain evidence");
}

// ---------------------------------------------------------------------------
// 4. Normal controller + real durable persistence regression through restart
// ---------------------------------------------------------------------------
void answer_controller_reconciliation(
    BlockSubmissionController& controller, RealStore& store,
    std::uint64_t& clock, const FreshChainState& tick_chain,
    std::uint64_t candidate_height, const Hash32& candidate_hash,
    const Hash32& candidate_prev_hash, std::uint64_t chain_height,
    const Hash32& top_hash, bool orphan,
    std::vector<SubmissionRpcCommand>& commands) {
    for (int guard = 0; guard < 8; ++guard) {
        SubmissionRpcCommand chosen;
        bool found = false;
        for (int attempt = 0; attempt < 30 && !found; ++attempt) {
            commands.clear();
            controller.tick(clock, tick_chain, false);
            poll_until_quiet(store);
            ++clock;
            if (!commands.empty()) {
                chosen = commands.front();
                found = true;
            }
        }
        if (!found) {
            const auto dbg = controller.metrics();
            throw std::runtime_error(
                "expected reconciliation command at clock=" + std::to_string(clock) +
                " hot=" + std::to_string(dbg.current.total_candidates) +
                " archived=" + std::to_string(dbg.current.archived_total) +
                " summaries=" + std::to_string(dbg.current.archived_summaries) +
                " snaps=" + std::to_string(controller.archived_snapshots().size()) +
                " persisted=" + std::to_string(store.p().counters().hot_candidates));
        }
        SubmissionRpcResult result = base_result_for(chosen);
        if (chosen.kind == SubmissionRpcKind::get_info) {
            result = info_result_for(chosen, chain_height, top_hash);
        } else if (chosen.kind == SubmissionRpcKind::get_block_header_by_hash ||
                   chosen.kind == SubmissionRpcKind::get_block_header_by_height) {
            const std::uint64_t depth =
                chain_height > candidate_height ? chain_height - candidate_height - 1 : 0;
            result = header_result_for(chosen, candidate_height, candidate_hash,
                                       candidate_prev_hash, depth, orphan);
        } else {
            throw std::runtime_error("unexpected reconciliation command kind");
        }
        controller.on_result(result, clock);
        poll_until_quiet(store);
        ++clock;
        if (chosen.stage == 3) return;
    }
    throw std::runtime_error("reconciliation did not complete");
}

void test_normal_controller_durable_persistence_regression(const FixtureData& fixture) {
    TempDb db("normal_controller");
    PersistenceConfig cfg = persistence_config(db.path.string(), 8);
    CandidateSetup setup(fixture, kFirstSequence, "mp011a-r2-normal");
    auto candidate = genuine_candidate(setup, 1);
    BlockLifecycleLimits limits;
    limits.max_candidates = 2;
    limits.max_dedup_identities = 4;
    limits.admission_reserve = 1; // soft limit 1
    limits.archive_hold_ms = 60000;
    limits.max_archived_summaries = 1;
    limits.reconciliation_interval_ms = 10;
    limits.eligibility_retry_ms = 10;
    limits.archived_reconcile_interval_ms = 10;
    limits.archived_reconcile_window_blocks = 1;
    std::uint64_t clock = 1000;
    const std::uint64_t height = candidate->height();
    const Hash32 hash = candidate->canonical_block_hash();
    const Hash32 prev = candidate->previous_hash();

    {
        RealStore store(cfg);
        std::vector<SubmissionRpcCommand> commands;
        std::vector<std::string> log_events;
        std::vector<std::string> log_fields;
        BlockSubmissionController controller(
            *setup.registry, limits, true,
            [&](const SubmissionRpcCommand& command, std::string&) {
                commands.push_back(command);
                return true;
            },
            BlockLifecycleLogSink{[&](const std::string& event, const std::string& fields) {
                log_events.push_back(event);
                log_fields.push_back(fields);
            }},
            7, std::string{}, store.hooks(), [&] { return clock; });

        const auto admitted = controller.admit_candidate(
            *setup.receipt, setup.built, setup.chain, clock,
            std::optional<Hash32>{setup.expected_hash});
        check(admitted.status == CandidateLedgerStatus::admitted,
              "normal controller admits genuine candidate");
        poll_until_quiet(store);
        ++clock;

        // Normal controller submission path (durable intention -> submit command).
        SubmissionRpcCommand submit;
        bool submitted = false;
        for (int i = 0; i < 50 && !submitted; ++i) {
            commands.clear();
            controller.tick(clock, setup.chain, true);
            poll_until_quiet(store);
            ++clock;
            for (const auto& command : commands) {
                if (command.kind == SubmissionRpcKind::submit_block) {
                    submit = command;
                    submitted = true;
                    break;
                }
            }
        }
        check(submitted, "normal controller emits exactly one submit_block after intention");
        controller.on_result(accepted_result_for(submit), clock);
        poll_until_quiet(store);
        ++clock;

        // Reconcile to confirmed but immature at chain height + 1.
        answer_controller_reconciliation(
            controller, store, clock, setup.chain, height, hash, prev,
            height + 1, hash, false, commands);
        auto m = controller.metrics();
        check(m.current.total_candidates == 1 && m.current.confirmed == 1 &&
                  m.current.archived_total == 0,
              "normal controller holds the confirmed-immature candidate hot before pressure tick");
        check(store.p().counters().hot_candidates == 1,
              "confirmed evidence is durable before archival");

        // The same soft limit is now reached: pressure retention archives the
        // confirmed-immature row through the durable archive transaction.
        commands.clear();
        controller.tick(clock, setup.chain, false);
        poll_until_quiet(store);
        ++clock;
        m = controller.metrics();
        check(m.current.total_candidates == 0 && m.current.confirmed == 0,
              "normal controller retires confirmed-immature row from hot capacity");
        check(m.current.archived_total == 1 && m.current.archived_confirmed == 1 &&
                  m.current.archived_summaries == 1,
              "normal controller exposes accurate archived confirmed telemetry");
        bool saw_archive_log = false;
        for (std::size_t i = 0; i < log_events.size(); ++i)
            if (log_events[i] == "candidate_archived" &&
                log_fields[i].find("\"reason\":\"confirmed_immature\"") != std::string::npos)
                saw_archive_log = true;
        check(saw_archive_log, "normal controller logs confirmed_immature archival");
        const auto counters = store.p().counters();
        check(counters.hot_candidates == 0 && counters.archived_candidates == 1 &&
                  counters.tombstones == 1,
              "durable store reflects confirmed-immature archival and tombstone");

        // Duplicate rejection while live.
        const auto dup = controller.admit_candidate(
            *setup.receipt, setup.built, setup.chain, clock,
            std::optional<Hash32>{setup.expected_hash});
        check(dup.status == CandidateLedgerStatus::duplicate,
              "archived confirmed identity still rejects duplicate re-admission");
        check(controller.metrics().current.total_candidates == 0,
              "duplicate rejection does not re-enter hot capacity");
    }

    // Reopen real database: restart recovery and durable duplicate rejection.
    {
        RealStore store(cfg);
        check(store.init().status == RecoveryStatus::recovered_from_crash,
              "normal regression database reopens as recovered_from_crash");
        const auto durable_dup = store.write(admit_cmd(candidate));
        check(durable_dup.status == WS::rejected_duplicate,
              "durable tombstone rejects duplicate re-admission after restart");
        check(store.p().healthy(), "durable duplicate refusal leaves store healthy");
        const RecoveryData rd = build_recovery_data(store.init());
        check(rd.ok(), "recovered normal regression data validates: " + rd.error());
        check(rd.archived().size() == 1 &&
                  rd.archived().front().lifecycle_state() == BlockState::confirmed,
              "restart recovers archived confirmed-immature state");

        std::vector<SubmissionRpcCommand> commands;
        std::uint64_t now = clock + 100;
        BlockSubmissionController controller(
            *setup.registry, limits, false,
            [&](const SubmissionRpcCommand& command, std::string&) {
                commands.push_back(command);
                return true;
            },
            BlockLifecycleLogSink{}, 7, std::string{}, store.hooks(),
            [&] { return now; });
        check(controller.restore_from_recovery(rd, now),
              "controller restores normal regression recovery state");
        auto m = controller.metrics();
        check(m.current.total_candidates == 0 && m.current.confirmed == 0,
              "recovered archived confirmed row stays out of hot capacity");
        check(m.current.archived_total == 1 && m.current.archived_confirmed == 1 &&
                  m.current.archived_summaries == 1 && m.current.dedup_identities == 1,
              "restart retains protected summary, archived count and dedup identity");
        const auto dup = controller.admit_candidate(
            *setup.receipt, setup.built, setup.chain, now,
            std::optional<Hash32>{setup.expected_hash});
        check(dup.status == CandidateLedgerStatus::duplicate,
              "restored controller rejects duplicate re-admission");
        check(controller.metrics().current.total_candidates == 0,
              "restored duplicate does not re-enter hot capacity");

        // Protected row reconciles past the low depth window after restart.
        FreshChainState far_chain = setup.chain;
        far_chain.tip_height = height + 500;
        far_chain.top_hash = synthetic_hash(970001);
        far_chain.observed_ms = now;
        far_chain.tip_deadline_ms = 1000000000;
        answer_controller_reconciliation(
            controller, store, now, far_chain, height, hash, prev,
            height + swap_coinbase_unlock_window, hash, false, commands);
        m = controller.metrics();
        check(m.current.archived_confirmed == 0 && m.current.archived_matured == 1 &&
                  m.current.archived_total == 1,
              "restarted protected row matures through normal controller reconciliation");
        check(store.p().counters().archived_candidates == 1 &&
                  store.p().counters().hot_candidates == 0,
              "archived maturity transition leaves durable archive count unchanged");

        // Maturity rollback on a shorter canonical chain. The row is matured
        // (unprotected), so use a tick chain within the configured window.
        FreshChainState near_chain = far_chain;
        near_chain.tip_height = height + 1;
        near_chain.top_hash = hash;
        answer_controller_reconciliation(
            controller, store, now, near_chain, height, hash, prev,
            height + 10, hash, false, commands);
        m = controller.metrics();
        check(m.current.archived_confirmed == 1 && m.current.archived_matured == 0 &&
                  m.cumulative.maturity_revocations == 1,
              "restarted row supports durable maturity rollback to confirmed");

        // Reorganization out of the canonical chain. Rollback made the row
        // protected confirmed again, so it is still covered beyond the window.
        answer_controller_reconciliation(
            controller, store, now, far_chain, height, hash, prev,
            height + 10, synthetic_hash(970002), true, commands);
        m = controller.metrics();
        check(m.current.archived_confirmed == 0 && m.current.archived_orphaned == 1 &&
                  m.current.archived_matured == 0,
              "restarted row supports durable reorganization handling");
    }

    // Final reopen verifies the last durable lifecycle state survives restart.
    {
        Persistence p(cfg);
        const auto result = p.initialize();
        check(result.status == RecoveryStatus::recovered_from_crash,
              "final normal regression reopen succeeds: " + result.error);
        const RecoveryData rd = build_recovery_data(result);
        check(rd.ok(), "final recovery validates: " + rd.error());
        check(rd.archived().size() == 1 &&
                  rd.archived().front().lifecycle_state() == BlockState::orphaned,
              "final durable archived lifecycle state is orphaned");
        const auto final_counts = p.counters();
        check(final_counts.hot_candidates == 0 &&
                  final_counts.archived_candidates == 1 &&
                  final_counts.tombstones == 1,
              "final durable counts remain bounded and accurate");
        p.shutdown();
    }
}


} // namespace

int main(int argc, char** argv) {
    try {
        if (argc < 2)
            throw std::runtime_error("usage: mp-mp011a-r2-tests <fixtures-dir>");
        const std::string dir = argv[1];
        const auto fixture22 = load_fixture(dir + "/swap-mainnet-16276122.txt",
                                            dir + "/swap-mainnet-16276122.block");
        const auto fixture23 = load_fixture(dir + "/swap-mainnet-16276123.txt",
                                            dir + "/swap-mainnet-16276123.block");
        const auto fixture24 = load_fixture(dir + "/swap-mainnet-16276124.txt",
                                            dir + "/swap-mainnet-16276124.block");
        auto run = [](const char* name, auto&& fn) {
            try {
                fn();
            } catch (const std::exception& e) {
                throw std::runtime_error(std::string(name) + ": " + e.what());
            }
        };
        run("starvation", [&] { test_starvation_reclaims_without_chain_advancement(fixture22); });
        run("pressure", [&] { test_archive_pressure_and_low_summary_limits(fixture22, fixture23, fixture24); });
        run("transitions", [&] { test_archived_lifecycle_transitions_and_rollback(fixture22); });
        run("normal", [&] { test_normal_controller_durable_persistence_regression(fixture22); });
        std::cout << "mp-mp011a-r2-tests: " << checks << " checks passed\n";
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "mp-mp011a-r2-tests FAIL: " << e.what() << '\n';
        return 1;
    }
}
