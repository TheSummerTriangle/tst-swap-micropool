// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Swap MicroPool contributors
//
// MP-011A-R1: deterministic hot-ledger starvation qualification and archival
// design checks. CPU-only, isolated mock RPC/persistence temp files. No live
// daemon, production port or production behavior change is involved.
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
    std::uint64_t chain_height = 0; // get_info.height (top height + 1)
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
    std::vector<std::string> logs;
    CapturedPersistence store;
    std::unique_ptr<BlockSubmissionController> controller;
    std::unique_ptr<CandidateSetup> setup;
    std::shared_ptr<const AdmittedCandidate> base_candidate;
    BlockLifecycleLimits limits;
    std::uint64_t clock = 2000;

    QualificationRig(const FixtureData& fixture, BlockLifecycleLimits lim,
                     bool with_persistence = true) : limits(lim) {
        setup = std::make_unique<CandidateSetup>(fixture, 176515, "mp011a-r1");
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
            BlockLifecycleLogSink{[this](const std::string& event, const std::string&) {
                logs.push_back(event);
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
            std::count(logs.begin(), logs.end(), event));
    }
};

struct Composition {
    std::uint64_t confirmed_immature = 0;
    std::uint64_t accepted_unconfirmed = 0;
    std::uint64_t unknown_outcomes = 0;
    std::uint64_t pending_admission_or_submission = 0;
    std::uint64_t terminal_awaiting_archival = 0;
    std::uint64_t other = 0;
};

Composition composition_of(BlockSubmissionController& controller) {
    Composition c;
    for (const auto& snap : controller.snapshots()) {
        switch (snap.state) {
        case BlockState::confirmed:
            if (!snap.matured) ++c.confirmed_immature;
            else ++c.other;
            break;
        case BlockState::accepted: ++c.accepted_unconfirmed; break;
        case BlockState::unknown_outcome: ++c.unknown_outcomes; break;
        case BlockState::pending_durable_admission:
        case BlockState::awaiting_eligibility:
        case BlockState::admitted:
        case BlockState::submission_pending:
        case BlockState::submission_attempted:
            ++c.pending_admission_or_submission;
            break;
        case BlockState::matured:
        case BlockState::orphaned:
        case BlockState::rejected:
        case BlockState::submission_not_sent:
            ++c.terminal_awaiting_archival;
            break;
        default:
            ++c.other;
            break;
        }
    }
    return c;
}

void print_composition(const std::string& label, BlockSubmissionController& controller) {
    const auto m = controller.metrics();
    const auto c = composition_of(controller);
    std::cout << "{\"scenario\":\"" << label
              << "\",\"hot_total\":" << m.current.total_candidates
              << ",\"confirmed_immature\":" << c.confirmed_immature
              << ",\"accepted_unconfirmed\":" << c.accepted_unconfirmed
              << ",\"unknown_outcomes\":" << c.unknown_outcomes
              << ",\"pending_admission_or_submission\":"
              << c.pending_admission_or_submission
              << ",\"terminal_awaiting_archival\":"
              << c.terminal_awaiting_archival
              << ",\"other\":" << c.other
              << ",\"mining_paused\":" << (controller.mining_paused() ? 1 : 0)
              << ",\"pause_reason\":\"" << controller.pause_reason()
              << "\",\"hot_capacity\":" << m.current.hot_capacity
              << ",\"archived_summaries\":" << m.current.archived_summaries
              << "}\n";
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
                  std::size_t max_commands, bool allow_submission) {
    std::size_t processed = 0;
    while (processed < max_commands) {
        rig.commands.clear();
        rig.controller->tick(rig.clock, [&] {
            FreshChainState state;
            state.tip_known = true;
            state.tip_authorized = true;
            state.synchronized = true;
            state.tip_height = chain.chain_height;
            state.top_hash = chain.top_hash;
            state.next_difficulty = chain.difficulty;
            state.observed_ms = rig.clock;
            state.has_tip_deadline = true;
            state.tip_deadline_ms = 1000000000;
            state.authority_generation = 1;
            state.daemon_generation = 1;
            return state;
        }(), allow_submission);
        rig.store.commit_all();
        if (rig.commands.empty()) {
            rig.clock += 1;
            ++processed;
            if (processed > 20 && rig.controller->snapshots().empty()) break;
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

// ---------------------------------------------------------------------------
// Phase 1: default 64/2 saturation, composition, dominant-miner stall, resume
// ---------------------------------------------------------------------------
void test_default_saturation_stall_and_recovery(const FixtureData& fixture) {
    TestChain chain;
    QualificationRig rig(fixture, BlockLifecycleLimits{});
    rig.clock = 2000;
    const std::uint64_t far = 10000000;
    // 59 is the maximum number of distinct-height canonical confirmed blocks
    // inside the 60-confirmation immature window at one candidate per height.
    seed_immature_chain(rig, chain, 59, 1059, far);
    // Three non-archivable states fill the remaining default soft-limit slots.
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

    check(rig.controller->mining_paused(), "default capacity pauses at 62 hot candidates");
    check(rig.controller->pause_reason() == "hot_ledger_capacity",
          "default pause reason is hot_ledger_capacity");
    const auto c = composition_of(*rig.controller);
    check(c.confirmed_immature == 59, "composition: 59 confirmed immature canonical");
    check(c.accepted_unconfirmed == 1, "composition: 1 accepted unconfirmed");
    check(c.unknown_outcomes == 1, "composition: 1 unknown outcome");
    check(c.pending_admission_or_submission == 1,
          "composition: 1 pending admission/submission");
    check(rig.store.count(PersistenceCommandType::archive_candidate) == 0,
          "no archive is emitted before the retention tick");
    print_composition("default_62_mixed", *rig.controller);

    // Advance the clock to the scheduled reconciliation boundary, then run a
    // stalled chain: no height advancement. Confirmed candidates remain
    // immature and accepted/unknown remain unresolved/absent.
    rig.clock = far;
    pump_queries(rig, chain, 120, false);
    // MP-011A-R2 remediation: confirmed-immature canonical candidates are
    // archived under pressure without chain advancement and remain protected
    // reconciliation summaries instead of saturating the hot ledger.
    check(!rig.controller->mining_paused(),
          "confirmed-immature archival clears the stall without chain advancement");
    check(rig.controller->metrics().current.confirmed == 0,
          "stalled chain retires all 59 confirmed-immature hot candidates");
    check(rig.controller->metrics().current.archived_confirmed == 59,
          "stalled chain retains all 59 archived confirmed-immature candidates");
    check(rig.controller->metrics().current.daemon_accepted == 1,
          "stalled chain leaves accepted candidate unconfirmed");
    check(rig.store.count(PersistenceCommandType::archive_candidate) == 59,
          "stalled chain archive commands use the guarded confirmed-immature path");
    print_composition("default_stalled_chain", *rig.controller);

    // External chain advancement resumes: canonical chain advances past every
    // unlock height and the accepted block becomes canonical at height 1060.
    const std::uint64_t new_chain_height = 1120;
    for (std::uint64_t h = 1060; h < new_chain_height; ++h) {
        if (h == 1060)
            chain.put(h, accepted.canonical_block_hash);
        else
            chain.put(h, synthetic_hash(200000 + h));
    }
    chain.chain_height = new_chain_height;
    chain.top_hash = chain.by_height.at(new_chain_height - 1);
    // Ensure the still-unresolved unknown and awaiting records are due for the
    // recovery pass too.
    pump_queries(rig, chain, 20000, false);
    check(!rig.controller->mining_paused(),
          "automatic recovery clears pause when external chain advancement resumes");
    check(rig.controller->pause_reason().empty(),
          "recovery leaves no pause reason");
    check(rig.log_count("mining_resumed") >= 1,
          "recovery emits mining_resumed");
    const auto after = composition_of(*rig.controller);
    check(after.confirmed_immature == 0,
          "recovery reconciles all confirmed-immature candidates to maturity");
    print_composition("default_after_external_advance", *rig.controller);
    // Once below the soft limit, default archive_hold_ms applies to the
    // remaining matured terminal records unless hot pressure rises again.
    rig.clock += 61000;
    pump_queries(rig, chain, 1200, false);
    check(rig.store.count(PersistenceCommandType::archive_candidate) >= 61,
          "held terminal candidates archive after archive_hold_ms");
    check(rig.controller->metrics().current.total_candidates == 1,
          "only the unresolved unknown-outcome candidate remains hot");
    print_composition("default_after_hold_archival", *rig.controller);
}

void test_terminal_awaiting_archival_composition(const FixtureData& fixture) {
    QualificationRig rig(fixture, BlockLifecycleLimits{});
    rig.store.accept = false; // hold durable archival behind explicit backpressure
    TestChain chain;
    const std::uint64_t far = 10000000;
    seed_immature_chain(rig, chain, 58, 1059, far);
    chain.put(999, synthetic_hash(940099));
    chain.put(1000, synthetic_hash(940100));
    test_support::ControllerProbe::SyntheticCandidate accepted;
    accepted.key = 59;
    accepted.height = 1060;
    accepted.canonical_block_hash = synthetic_hash(940059);
    accepted.previous_hash = chain.top_hash;
    accepted.state = BlockState::accepted;
    accepted.has_intention = true;
    accepted.next_reconcile_ms = far;
    rig.seed(accepted);
    test_support::ControllerProbe::SyntheticCandidate unknown = accepted;
    unknown.key = 60;
    unknown.canonical_block_hash = synthetic_hash(940060);
    unknown.state = BlockState::unknown_outcome;
    rig.seed(unknown);
    test_support::ControllerProbe::SyntheticCandidate awaiting = accepted;
    awaiting.key = 61;
    awaiting.height = 1061;
    awaiting.canonical_block_hash = synthetic_hash(940061);
    awaiting.previous_hash = synthetic_hash(940059);
    awaiting.state = BlockState::awaiting_eligibility;
    awaiting.has_intention = false;
    rig.seed(awaiting);
    test_support::ControllerProbe::SyntheticCandidate terminal = accepted;
    terminal.key = 62;
    terminal.height = 1000;
    terminal.canonical_block_hash = chain.by_height.at(1000);
    terminal.previous_hash = chain.by_height.at(999);
    terminal.state = BlockState::matured;
    terminal.canonical = true;
    terminal.confirmations = 60;
    terminal.has_intention = true;
    rig.seed(terminal);
    check(rig.controller->mining_paused(), "mixed 62-slot scenario pauses");
    rig.controller->tick(rig.clock, fresh_chain_from(chain, rig.clock), false);
    rig.store.commit_all();
    const auto c = composition_of(*rig.controller);
    check(c.confirmed_immature == 58 && c.accepted_unconfirmed == 1 &&
              c.unknown_outcomes == 1 && c.pending_admission_or_submission == 1 &&
              c.terminal_awaiting_archival == 1,
          "composition records all five requested hot-ledger categories");
    check(rig.store.count(PersistenceCommandType::archive_candidate) == 0,
          "archive backpressure leaves terminal candidate awaiting archival");
    print_composition("default_62_all_categories_backpressure", *rig.controller);
}

void test_mitigation_threshold_comparison(const FixtureData& fixture) {
    BlockLifecycleLimits limits;
    limits.max_candidates = 256;
    limits.max_reconciliation_work = 256;
    limits.max_dedup_identities = 512;
    QualificationRig rig(fixture, limits);
    TestChain chain;
    const std::uint64_t far = 10000000;
    seed_immature_chain(rig, chain, 59, 1059, far);
    for (std::uint64_t i = 0; i < 3; ++i) {
        test_support::ControllerProbe::SyntheticCandidate spec;
        spec.key = 60 + i;
        spec.height = 1060 + i;
        spec.canonical_block_hash = synthetic_hash(910000 + i);
        spec.previous_hash = synthetic_hash(910100 + i);
        spec.state = i == 0 ? BlockState::accepted : BlockState::unknown_outcome;
        spec.has_intention = true;
        spec.next_reconcile_ms = far;
        rig.seed(spec);
    }
    check(!rig.controller->mining_paused(),
          "mitigation removes the default 62 soft-limit pause for the same workload");
    check(rig.controller->metrics().current.hot_capacity == 256,
          "mitigation effective hot capacity is 256");
    // Fill the remaining capacity with accepted-but-unreconciled records at
    // distinct heights (a reconciliation-backlog shape).
    for (std::uint64_t i = 3; i < 194; ++i) {
        test_support::ControllerProbe::SyntheticCandidate spec;
        spec.key = 60 + i;
        spec.height = 1060 + i;
        spec.canonical_block_hash = synthetic_hash(920000 + i);
        spec.previous_hash = synthetic_hash(920100 + i);
        spec.state = BlockState::accepted;
        spec.has_intention = true;
        spec.next_reconcile_ms = far;
        rig.seed(spec);
    }
    check(rig.controller->metrics().current.total_candidates == 253,
          "mitigation scenario reaches 253 hot candidates without pausing");
    check(!rig.controller->mining_paused(),
          "mitigation remains unpaused below soft limit 254");
    test_support::ControllerProbe::SyntheticCandidate last;
    last.key = 254;
    last.height = 1313;
    last.canonical_block_hash = synthetic_hash(929999);
    last.previous_hash = synthetic_hash(929998);
    last.state = BlockState::accepted;
    last.has_intention = true;
    last.next_reconcile_ms = far;
    rig.seed(last);
    check(rig.controller->metrics().current.total_candidates == 254,
          "mitigation scenario reaches 254 hot candidates");
    check(rig.controller->mining_paused() &&
              rig.controller->pause_reason() == "hot_ledger_capacity",
          "mitigation still pauses at its raised soft limit 254");
    print_composition("mitigation_254_threshold", *rig.controller);
}

// ---------------------------------------------------------------------------
// Phase 3: paused admission reserve consumption / in-flight submission
// ---------------------------------------------------------------------------
void test_paused_admission_and_inflight_submission(const FixtureData& fixture) {
    QualificationRig rig(fixture, BlockLifecycleLimits{});
    TestChain chain;
    const std::uint64_t far = 10000000;
    seed_immature_chain(rig, chain, 59, 1059, far);
    for (std::uint64_t i = 0; i < 3; ++i) {
        test_support::ControllerProbe::SyntheticCandidate spec;
        spec.key = 60 + i;
        spec.height = 1060 + i;
        spec.canonical_block_hash = synthetic_hash(930000 + i);
        spec.previous_hash = synthetic_hash(930100 + i);
        spec.state = BlockState::accepted;
        spec.has_intention = true;
        spec.next_reconcile_ms = far;
        rig.seed(spec);
    }
    check(rig.controller->mining_paused(), "paused before late admission");
    rig.clock = 3000;
    const auto admitted = rig.controller->admit_candidate(
        *rig.setup->receipt, rig.setup->built, rig.setup->chain, rig.clock,
        std::optional<Hash32>{rig.setup->expected_hash});
    check(admitted.status == CandidateLedgerStatus::admitted,
          "paused controller still admits a genuine late network candidate");
    rig.store.commit_all();
    check(rig.controller->metrics().current.total_candidates == 63,
          "late admission consumes one reserve slot while paused");
    check(rig.controller->mining_paused(),
          "late admission leaves pause active");
    // Already-admitted candidate submission is not blocked by mining_paused.
    bool submit_seen = false;
    for (int i = 0; i < 40 && !submit_seen; ++i) {
        rig.commands.clear();
        rig.controller->tick(rig.clock, rig.setup->chain, true);
        rig.store.commit_all();
        for (const auto& command : rig.commands) {
            if (command.kind == SubmissionRpcKind::submit_block) submit_seen = true;
        }
        ++rig.clock;
    }
    check(submit_seen,
          "already-admitted genuine candidate still schedules submission while new work is paused");
}

// ---------------------------------------------------------------------------
// Phase 2: confirmed-immature archival design qualification (real SQLite temp)
// ---------------------------------------------------------------------------
struct TempDb {
    std::filesystem::path path;
    explicit TempDb(const std::string& name) {
        const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
        path = std::filesystem::temp_directory_path() /
               ("mp011a_r1_" + name + "_" + std::to_string(stamp) + ".db");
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
                                     std::size_t max_archived = 4096) {
    PersistenceConfig c;
    c.database_path = path;
    c.integrity_check_on_open = false;
    c.admission_reserve = 1;
    c.max_chain_evidence_per_candidate = 8;
    c.max_archived_candidates = max_archived;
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

constexpr std::uint64_t kLifetime = 77;
constexpr std::uint64_t kTransport = 88;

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
    e.chain_height = c->height() + 5;
    e.confirmations = 5;
    e.depth = 4;
    cmd.chain_evidence = e;
    cmd.new_state = BlockState::confirmed;
    cmd.canonical = true;
    cmd.confirmations = 5;
    cmd.chain_height = e.chain_height;
    return cmd;
}

PersistenceCommand archive_confirmed_cmd(const std::shared_ptr<const AdmittedCandidate>& c,
                                         std::uint64_t seq) {
    PersistenceCommand cmd;
    cmd.type = PersistenceCommandType::archive_candidate;
    cmd.candidate_admission_sequence = seq;
    cmd.archive_reason = "confirmed_immature";
    cmd.expected_state = BlockState::confirmed;
    (void)c;
    return cmd;
}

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

void write_confirmed_archived(RealStore& store,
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

void test_confirmed_archival_design_capabilities(const FixtureData& fixture) {
    TempDb db("confirmed_archive");
    CandidateSetup setup(fixture, 176515, "mp011a-r1-phase2");
    auto candidate = genuine_candidate(setup, 1);

    std::optional<RecoveryData> recovered;
    {
        RealStore store(persistence_config(db.path.string()));
        write_confirmed_archived(store, candidate, 1);
        const auto archived = store.write(archive_confirmed_cmd(candidate, 1));
        check(archived.status == WS::committed,
              "persistence accepts archiving a canonical confirmed-immature row: " +
                  archived.error);
        const auto metrics = store.p().metrics();
        check(metrics.archived_candidates == 1 && metrics.hot_candidates == 0,
              "archive transaction moves confirmed row out of active hot capacity");
        check(metrics.persisted_tombstones == 1,
              "archive transaction writes durable dedup tombstone");
    }
    {
        Persistence p(persistence_config(db.path.string()));
        const auto result = p.initialize();
        check(result.status == RecoveryStatus::recovered_from_crash,
              "reopen recovers archived confirmed row: " + result.error);
        recovered.emplace(build_recovery_data(result));
        check(recovered->ok(), "recovery validates archived confirmed state: " +
                                   recovered->error());
        check(recovered->archived().size() == 1,
              "recovery restores archived confirmed summary");
        if (!recovered->archived().empty()) {
            check(recovered->archived()[0].lifecycle_state() == BlockState::confirmed,
                  "recovered archived state is confirmed");
            check(recovered->archived()[0].had_intention(),
                  "recovered archived confirmed row retains intention marker");
        }
        check(recovered->archived_totals().confirmed == 1,
              "archived totals count confirmed row");
        p.shutdown();
    }

    CapturedPersistence store;
    store.capacity.tombstones_remaining = 10000;
    store.capacity.archived_remaining = 10000;
    store.capacity.archived_evidence_remaining = 10000;
    BlockLifecycleLimits limits;
    limits.max_archived_summaries = 8;
    std::uint64_t now = 5000;
    BlockSubmissionController controller(
        *setup.registry, limits, true,
        [](const SubmissionRpcCommand&, std::string&) { return true; },
        BlockLifecycleLogSink{}, 7, std::string{}, store.hooks(),
        [&] { return now; });
    check(controller.restore_from_recovery(*recovered, now),
          "controller restores archived confirmed summary");
    check(controller.metrics().current.total_candidates == 0,
          "archived confirmed candidate does not consume hot capacity");
    check(controller.metrics().current.confirmed == 0,
          "telemetry does not count archived confirmed in current.confirmed");
    check(controller.metrics().current.archived_summaries == 1,
          "archive summary gauge reflects archived confirmed summary");
    const auto snaps = controller.archived_snapshots();
    check(snaps.size() == 1 && snaps[0].state == BlockState::confirmed,
          "archived snapshot exposes confirmed canonical state");
    // Durable/in-memory archived identity still deduplicates the same block.
    const auto duplicate = controller.admit_candidate(
        *setup.receipt, setup.built, setup.chain, now,
        std::optional<Hash32>{setup.expected_hash});
    check(duplicate.status == CandidateLedgerStatus::duplicate,
          "archived confirmed identity deduplicates a re-found block");
    check(controller.metrics().current.total_candidates == 0,
          "duplicate does not re-enter hot capacity");

    // Existing archived reconciliation handles maturity, maturity rollback and
    // reorganization on the restored confirmed summary.
    const std::uint64_t seq = 1;
    const std::uint64_t height = candidate->height();
    check(test_support::ControllerProbe::apply_archived_observation(
              controller, seq, now, height + 60, setup.expected_hash, true, false,
              59, ReconciliationObservation::canonical),
          "archived confirmed summary is a reconciliation target");
    store.commit_all();
    check(controller.archived_snapshots().at(0).state == BlockState::matured,
          "archived confirmed -> matured via canonical observation");
    check(test_support::ControllerProbe::apply_archived_observation(
              controller, seq, now + 1, height + 10, setup.expected_hash, true, false,
              9, ReconciliationObservation::canonical),
          "archived matured summary reconciled on shorter canonical chain");
    store.commit_all();
    check(controller.archived_snapshots().at(0).state == BlockState::confirmed,
          "archived maturity rollback matured -> confirmed");
    check(test_support::ControllerProbe::apply_archived_observation(
              controller, seq, now + 2, height + 10, setup.expected_hash, false, true,
              9, ReconciliationObservation::alternative_chain),
          "archived confirmed summary reconciled on reorganization");
    store.commit_all();
    check(controller.archived_snapshots().at(0).state == BlockState::orphaned,
          "archived confirmed -> orphaned through reorganization");
    check(store.count(PersistenceCommandType::record_chain_evidence) == 3,
          "archived lifecycle transitions persist evidence commands");

    // MP-011A-R2 remediation: controller retention selects confirmed-immature
    // candidates for guarded archival under hot pressure.
    BlockLifecycleLimits gap_limits;
    gap_limits.max_candidates = 2;
    gap_limits.admission_reserve = 1; // soft limit 1
    QualificationRig gap(fixture, gap_limits);
    TestChain chain;
    seed_immature_chain(gap, chain, 1, 1059, 10000000);
    check(gap.controller->mining_paused(), "single confirmed candidate at soft limit 1");
    gap.controller->tick(gap.clock, fresh_chain_from(chain, gap.clock), false);
    gap.store.commit_all();
    check(gap.store.count(PersistenceCommandType::archive_candidate) == 1,
          "controller archives confirmed-immature under hot pressure");
    const auto* gap_cmd = gap.store.last(PersistenceCommandType::archive_candidate);
    check(gap_cmd != nullptr && gap_cmd->archive_reason == "confirmed_immature",
          "controller archive reason is confirmed_immature");
    check(gap.controller->metrics().current.archived_confirmed == 1 &&
              gap.controller->metrics().current.confirmed == 0,
          "confirmed-immature archival updates hot and archived telemetry");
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

void test_archived_summary_limit_and_immature_pruning(const FixtureData& fixture,
                                                      const FixtureData& fixture23) {
    const RecoveryData rd = build_recovery_data(archived_confirmed_bundle(3));
    check(rd.ok(), "3-row archived confirmed recovery bundle validates: " + rd.error());
    CapturedPersistence store;
    store.capacity.tombstones_remaining = 10000;
    store.capacity.archived_remaining = 10000;
    store.capacity.archived_evidence_remaining = 10000;
    BlockLifecycleLimits limits;
    limits.max_archived_summaries = 2;
    CandidateSetup setup(fixture, 176515, "mp011a-r1-summary");
    std::uint64_t now = 5000;
    BlockSubmissionController controller(
        *setup.registry, limits, false,
        [](const SubmissionRpcCommand&, std::string&) { return true; },
        BlockLifecycleLogSink{}, 7, std::string{}, store.hooks(),
        [&] { return now; });
    check(controller.restore_from_recovery(rd, now),
          "restore archived confirmed bundle with summary limit 2");
    check(controller.metrics().current.archived_summaries == 3,
          "protected confirmed rows raise effective summary coverage to three");
    check(controller.metrics().current.dedup_identities == 3,
          "dedup identities cover all archived rows, not only summaries");
    check(test_support::ControllerProbe::apply_archived_observation(
              controller, 1, now, 1061, synthetic_hash(950001), true, false, 0,
              ReconciliationObservation::canonical),
          "oldest archived confirmed row remains reconcilable under a low limit");
    check(test_support::ControllerProbe::apply_archived_observation(
              controller, 3, now, 1063, synthetic_hash(950003), true, false, 0,
              ReconciliationObservation::canonical),
          "newest archived confirmed row remains reconcilable");

    // Premature pruning: archive bound 1 keeps only newest archived row even
    // when the older archived confirmed row is still immature.
    TempDb db("prune_immature");
    CandidateSetup setup22(fixture, 176515, "mp011a-r1-prune22");
    CandidateSetup setup23(fixture23, 176518, "mp011a-r1-prune23");
    auto c22 = genuine_candidate(setup22, 1);
    auto c23 = genuine_candidate(setup23, 2);
    {
        RealStore store(persistence_config(db.path.string(), 1));
        write_confirmed_archived(store, c22, 1);
        check(store.write(archive_confirmed_cmd(c22, 1)).status == WS::committed,
              "first confirmed-immature archive committed");
        write_confirmed_archived(store, c23, 2);
        const auto refused = store.write(archive_confirmed_cmd(c23, 2));
        check(refused.status == WS::rejected_storage_bound,
              "protected confirmed-immature archive fails closed at bound 1");
        check(refused.error.find("protected confirmed-immature archive capacity exhausted") !=
                  std::string::npos,
              "refusal names the protected confirmed-immature capacity");
        const auto metrics = store.p().metrics();
        check(metrics.archived_candidates == 1,
              "protected archive bound keeps the first immature row");
        check(metrics.hot_candidates == 1,
              "refused second archive remains a hot unarchived row");
        check(metrics.persisted_tombstones == 1,
              "the rolled-back archive does not consume a tombstone");
    }
    {
        Persistence p(persistence_config(db.path.string(), 1));
        const auto result = p.initialize();
        check(result.status == RecoveryStatus::recovered_from_crash,
              "reopen under protected archive pressure succeeds: " + result.error);
        const RecoveryData after = build_recovery_data(result);
        check(after.ok(), "protected archive recovery validates: " + after.error());
        check(after.archived().size() == 1 &&
                  after.archived()[0].admission_sequence() == 1 &&
                  after.archived()[0].lifecycle_state() == BlockState::confirmed,
              "oldest still-immature archived confirmed row was not prematurely pruned");
        check(after.candidates().size() == 1,
              "refused second candidate remains recovered as hot state");
        p.shutdown();
    }
}

} // namespace

int main(int argc, char** argv) {
    try {
        if (argc < 2)
            throw std::runtime_error("usage: mp-mp011a-r1-tests <fixtures-dir>");
        const std::string dir = argv[1];
        const auto fixture22 = load_fixture(dir + "/swap-mainnet-16276122.txt",
                                            dir + "/swap-mainnet-16276122.block");
        const auto fixture23 = load_fixture(dir + "/swap-mainnet-16276123.txt",
                                            dir + "/swap-mainnet-16276123.block");
        test_default_saturation_stall_and_recovery(fixture22);
        test_terminal_awaiting_archival_composition(fixture22);
        test_mitigation_threshold_comparison(fixture22);
        test_paused_admission_and_inflight_submission(fixture22);
        test_confirmed_archival_design_capabilities(fixture22);
        test_archived_summary_limit_and_immature_pruning(fixture22, fixture23);
        std::cout << "mp-mp011a-r1-tests: " << checks << " checks passed\n";
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "mp-mp011a-r1-tests FAIL: " << e.what() << '\n';
        return 1;
    }
}
