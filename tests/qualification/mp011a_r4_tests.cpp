// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Swap MicroPool contributors
//
// MP-011A-R4A: reconciliation fairness, protected-summary budget preservation,
// and bounded archive-capacity retry recovery. Offline, CPU-only, isolated
// temporary SQLite files and mock RPC only.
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

struct Chain {
    std::uint64_t height = 0;  // tip index + 1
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

// Modeled-RPC rig used to reproduce the audit's scheduling/backoff scenarios.
struct ModelRig {
    std::unique_ptr<CandidateSetup> setup;
    std::shared_ptr<const AdmittedCandidate> base;
    CapturedPersistence store;
    std::unique_ptr<BlockSubmissionController> ctl;
    std::optional<SubmissionRpcCommand> inflight;
    std::uint64_t ready = 0;
    std::uint64_t clock = 2000;
    std::uint64_t latency = 0;
    std::uint64_t key = 0;
    std::size_t archive_cap = 0;
    std::uint64_t archive_refusals = 0;
    Chain chain;

    explicit ModelRig(const FixtureData& fixture, BlockLifecycleLimits limits,
                      bool persist = true) {
        setup = std::make_unique<CandidateSetup>(fixture, 176515, "mp011a-r4a");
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

    void seed(std::uint64_t height, BlockState state, const Hash32& hash) {
        Probe::SyntheticCandidate s;
        s.key = ++key;
        s.height = height;
        s.canonical_block_hash = hash;
        s.previous_hash = h32(100000 + height - 1);
        s.state = state;
        s.canonical = state == BlockState::confirmed || state == BlockState::matured;
        s.next_reconcile_ms = clock;
        Probe::seed_candidate(*ctl, *base, s, clock);
    }

    void settle() {
        for (std::size_t i = 0; i < store.entries.size(); ++i) {
            auto completion = store.entries[i].command.result_completion;
            PersistenceWriteResult result{WS::committed, {}};
            if (store.entries[i].command.type == PersistenceCommandType::archive_candidate) {
                if (archive_cap != 0 && count_confirmed(*ctl) >= archive_cap) {
                    result = {WS::rejected_storage_bound, "protected full"};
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
// 1. Fair scheduling under continuously due hot work, 1/5/10/25 ms latency
// ---------------------------------------------------------------------------
void test_fair_reconciliation_all_latencies(const FixtureData& fx) {
    for (std::uint64_t latency : {1ull, 5ull, 10ull, 25ull}) {
        ModelRig rig(fx, BlockLifecycleLimits{});
        rig.latency = latency;
        for (std::uint64_t h = 999; h <= 1001; ++h) rig.chain.put(h);
        rig.seed(1000, BlockState::confirmed, rig.chain.by_height.at(1000));
        for (std::uint64_t i = 0; i < 6; ++i)
            rig.seed(1001, BlockState::unknown_outcome, h32(9000000 + i));
        rig.run(70000);  // hold elapses; archived row is due every 5 s
        check(count_confirmed(*rig.ctl) == 1,
              "latency " + std::to_string(latency) +
                  ": confirmed row archived while immature");
        for (std::uint64_t h = 1002; h <= 1200; ++h) rig.chain.put(h);
        rig.run(600000);
        const auto m = rig.ctl->metrics();
        check(m.cumulative.matured_blocks == 1,
              "latency " + std::to_string(latency) +
                  ": archived block matures alongside continuously due hot work");
        check(m.cumulative.archived_reconciliations > 0,
              "latency " + std::to_string(latency) +
                  ": archived reconciliation gets scheduled turns");
        check(m.cumulative.reconciliation_queries >
                  m.cumulative.archived_reconciliations,
              "latency " + std::to_string(latency) +
                  ": hot reconciliation also makes progress (no inverse starvation)");
    }
}

void test_deterministic_tie_break_prefers_archived(const FixtureData& fx) {
    RecoveryResult rr;
    rr.status = RecoveryStatus::recovered_from_crash;
    rr.previous_nonce_epoch = PersistedNonceEpoch{0, 1};
    rr.nonce_epoch = PersistedNonceEpoch{1, 1};
    rr.max_admission_sequence = 1;
    rr.lifetime_seq = 2;
    PersistedArchivedCandidate a;
    a.admission_sequence = 1;
    a.canonical_block_hash = h32(950001);
    a.height = 1001;
    a.previous_hash = h32(950100);
    a.nonce8 = 1;
    a.miner_tx_unlock_time = a.height + swap_coinbase_unlock_window;
    a.lifecycle_state = BlockState::confirmed;
    a.confirmations = 1;
    a.chain_height = a.height + 1;
    a.canonical = true;
    a.matured = false;
    a.submission_attempts = 1;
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
    const RecoveryData rd = build_recovery_data(rr);
    check(rd.ok(), "deterministic tie bundle validates: " + rd.error());

    CandidateSetup setup(fx, 176515, "mp011a-r4a-tie");
    CapturedPersistence capture;
    capture.capacity.tombstones_remaining = 1000;
    capture.capacity.archived_remaining = 1000;
    capture.capacity.archived_evidence_remaining = 1000;
    BlockLifecycleLimits limits;
    limits.max_archived_summaries = 1;
    limits.reconciliation_interval_ms = 100;
    limits.archived_reconcile_interval_ms = 100;
    std::uint64_t now = 5000;
    std::vector<SubmissionRpcCommand> commands;
    BlockSubmissionController controller(
        *setup.registry, limits, false,
        [&](const SubmissionRpcCommand& c, std::string&) {
            commands.push_back(c);
            return true;
        },
        BlockLifecycleLogSink{}, 7, std::string{}, capture.hooks(),
        [&] { return now; });
    check(controller.restore_from_recovery(rd, now), "tie controller restores");
    CandidateAdmissionGate gate(*setup.registry);
    const auto base = gate.admit(*setup.receipt, setup.built, setup.chain, 1000, 1,
                                 std::optional<Hash32>{setup.expected_hash}).candidate;
    Probe::SyntheticCandidate hot;
    hot.key = 2;
    hot.height = 1002;
    hot.canonical_block_hash = h32(960002);
    hot.previous_hash = h32(960001);
    hot.state = BlockState::unknown_outcome;
    hot.next_reconcile_ms = now + 100;
    Probe::seed_candidate(controller, *base, hot, now);
    FreshChainState chain;
    chain.tip_known = chain.tip_authorized = chain.synchronized = true;
    chain.tip_height = 4999;
    chain.top_hash = h32(990001);
    chain.next_difficulty = UInt128::from_u64(3);
    chain.observed_ms = now;
    chain.has_tip_deadline = true;
    chain.tip_deadline_ms = 1000000000;
    chain.authority_generation = chain.daemon_generation = 1;
    controller.tick(now + 100, chain, false);
    check(commands.size() == 1 && commands.front().kind == SubmissionRpcKind::get_info &&
              commands.front().candidate_key == 1,
          "equal due times deterministically choose the archived target first");
}

// ---------------------------------------------------------------------------
// 2. Protected rows do not displace the unprotected summary budget
// ---------------------------------------------------------------------------
void test_protected_summaries_preserve_unprotected_budget(const FixtureData& fx) {
    RecoveryResult rr;
    rr.status = RecoveryStatus::recovered_from_crash;
    rr.previous_nonce_epoch = PersistedNonceEpoch{0, 1};
    rr.nonce_epoch = PersistedNonceEpoch{1, 1};
    rr.max_admission_sequence = 8;
    rr.lifetime_seq = 2;
    for (std::uint64_t i = 1; i <= 8; ++i) {
        PersistedArchivedCandidate a;
        a.admission_sequence = i;
        a.canonical_block_hash = h32(950000 + i);
        a.height = 1000 + i;
        a.previous_hash = h32(950100 + i);
        a.nonce8 = i;
        a.miner_tx_unlock_time = a.height + swap_coinbase_unlock_window;
        const bool protected_row = i <= 3;
        a.lifecycle_state = protected_row ? BlockState::confirmed : BlockState::matured;
        a.confirmations = 1;
        a.chain_height = a.height + 1;
        a.canonical = true;
        a.matured = !protected_row;
        a.submission_attempts = 1;
        a.had_intention = true;
        a.has_attempt = true;
        a.attempt_count = 1;
        a.attempt_outcome = SubmissionTransportOutcome::accepted;
        a.evidence_count = 1;
        a.first_evidence_state_before = BlockState::accepted;
        a.last_evidence_state_after = a.lifecycle_state;
        a.last_evidence_canonical = true;
        a.archive_reason = protected_row ? "confirmed_immature" : "matured";
        a.archived_lifetime = 1;
        rr.archived_candidates.push_back(a);
    }
    const RecoveryData rd = build_recovery_data(rr);
    check(rd.ok(), "summary budget bundle validates: " + rd.error());
    CandidateSetup setup(fx, 176515, "mp011a-r4a-summary");
    CapturedPersistence capture;
    capture.capacity.tombstones_remaining = 1000;
    capture.capacity.archived_remaining = 1000;
    capture.capacity.archived_evidence_remaining = 1000;
    BlockLifecycleLimits limits;
    limits.max_archived_summaries = 2;
    std::uint64_t now = 5000;
    BlockSubmissionController controller(
        *setup.registry, limits, false,
        [](const SubmissionRpcCommand&, std::string&) { return true; },
        BlockLifecycleLogSink{}, 7, std::string{}, capture.hooks(),
        [&] { return now; });
    check(controller.restore_from_recovery(rd, now), "summary controller restores");
    const auto m = controller.metrics();
    check(m.current.archived_confirmed == 3 && m.current.archived_matured == 5,
          "archived lifecycle telemetry retains all durable rows");
    check(m.current.archived_summaries == 5,
          "3 protected summaries are kept in addition to 2 unprotected summaries");
    check(count_confirmed(controller) == 3 && count_matured(controller) == 2,
          "unprotected summary budget remains fully available to matured rows");

    // Audit H: a matured row stays tracked when protected rows exceed the
    // configured unprotected summary budget.
    BlockLifecycleLimits summary_limits;
    summary_limits.max_archived_summaries = 2;
    ModelRig rig(fx, summary_limits);
    rig.latency = 1;
    for (std::uint64_t h = 999; h <= 1031; ++h) rig.chain.put(h);
    for (std::uint64_t h : {1000ull, 1010ull, 1020ull})
        rig.seed(h, BlockState::confirmed, rig.chain.by_height.at(h));
    rig.run(90000);
    check(rig.ctl->metrics().current.archived_summaries == 3,
          "all protected archived rows are retained beyond the unprotected budget");
    for (std::uint64_t h = 1032; h <= 1061; ++h) rig.chain.put(h);
    rig.run(30000);
    bool matured_present = false;
    for (const auto& a : rig.ctl->archived_snapshots())
        matured_present |= a.height == 1000 && a.state == BlockState::matured;
    check(rig.ctl->metrics().cumulative.matured_blocks == 1,
          "archived row matures under protection");
    check(rig.ctl->metrics().current.archived_summaries == 3 && matured_present,
          "newly matured row is not evicted by protected-summary pressure");
}

// ---------------------------------------------------------------------------
// 3. Bounded archive-capacity refusal backoff (modeled refusal)
// ---------------------------------------------------------------------------
void test_archive_capacity_backoff_is_bounded(const FixtureData& fx) {
    BlockLifecycleLimits limits;
    limits.max_candidates = 12;
    ModelRig rig(fx, limits);
    rig.latency = 1;
    rig.archive_cap = 1;
    for (std::uint64_t h = 999; h <= 1012; ++h) rig.chain.put(h);
    rig.seed(1000, BlockState::confirmed, rig.chain.by_height.at(1000));
    rig.run(70000);
    for (std::uint64_t h = 1001; h <= 1010; ++h)
        rig.seed(h, BlockState::confirmed, rig.chain.by_height.at(h));
    const auto before = rig.archive_refusals;
    rig.run(10000);
    const auto refusals = rig.archive_refusals - before;
    check(rig.ctl->metrics().current.storage_saturated == 1,
          "archive capacity refusal latches saturation metric");
    check(refusals > 0 && refusals <= 40,
          "refused archive retries are bounded over 10 s (got " +
              std::to_string(refusals) + ")");
}

// ---------------------------------------------------------------------------
// 4. Real SQLite saturation, restart, automatic recovery without raising bound
// ---------------------------------------------------------------------------
struct TempDb {
    std::filesystem::path path;
    explicit TempDb(const std::string& name) {
        const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
        path = std::filesystem::temp_directory_path() /
               ("mp011a_r4a_" + name + "_" + std::to_string(stamp) + ".db");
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

PersistenceConfig persistence_config(const std::string& path, std::size_t max_archived) {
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

struct ChainResponder {
    std::map<Hash32, std::uint64_t> hash_heights;
    std::uint64_t chain_height = 0;
    Hash32 top_hash{};

    SubmissionRpcResult operator()(const SubmissionRpcCommand& c) const {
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
            info.height = info.target_height = chain_height;
            info.top_block_hash = top_hash;
            info.top_block_hash_hex = encode_hex(
                std::span<const std::uint8_t>(top_hash.data(), top_hash.size()));
            info.difficulty = UInt128::from_u64(3);
            info.mainnet = true;
            info.nettype = "mainnet";
            info.outgoing_connections_count = 1;
            info.offline = false;
            info.untrusted = false;
            r.info = info;
            return r;
        }
        const auto it = hash_heights.find(c.candidate_hash);
        if (it == hash_heights.end() || it->second >= chain_height) {
            r.error = RpcError::rpc_error;
            r.rpc_error_code = -5;
            return r;
        }
        BlockHeaderResult header;
        header.height = it->second;
        header.hash = c.candidate_hash;
        header.depth = chain_height - it->second - 1;
        header.orphan_status = false;
        header.untrusted = false;
        header.difficulty = UInt128::from_u64(3);
        r.header = header;
        return r;
    }
};

FreshChainState chain_state(std::uint64_t chain_height, const Hash32& top_hash,
                            std::uint64_t now) {
    FreshChainState f;
    f.tip_known = f.tip_authorized = f.synchronized = true;
    f.tip_height = chain_height;
    f.top_hash = top_hash;
    f.next_difficulty = UInt128::from_u64(3);
    f.observed_ms = now;
    f.has_tip_deadline = true;
    f.tip_deadline_ms = 1000000000;
    f.authority_generation = f.daemon_generation = 1;
    return f;
}

struct ControllerRun {
    BlockSubmissionController& ctl;
    RealStore& store;
    ChainResponder responder;
    std::uint64_t& clock;
    std::vector<SubmissionRpcCommand>& commands;
    std::vector<std::string>& events;

    void run_for(std::uint64_t duration_ms) {
        const std::uint64_t end = clock + duration_ms;
        while (clock < end) {
            commands.clear();
            ctl.tick(clock, chain_state(responder.chain_height, responder.top_hash, clock),
                     false);
            poll_until_quiet(store);
            if (!commands.empty()) {
                const auto command = commands.front();
                commands.clear();
                ctl.on_result(responder(command), clock);
                poll_until_quiet(store);
            }
            clock += 10;
        }
    }

    bool run_until(const std::function<bool()>& done, std::uint64_t limit_ms) {
        const std::uint64_t end = clock + limit_ms;
        while (clock < end) {
            if (done()) return true;
            run_for(10);
        }
        return done();
    }

    std::size_t event_count(const std::string& name) const {
        return static_cast<std::size_t>(
            std::count(events.begin(), events.end(), name));
    }
};

void test_real_sqlite_saturation_restart_and_recovery(
    const FixtureData& fixture22, const FixtureData& fixture23,
    const FixtureData& fixture24) {
    TempDb db("saturation_restart");
    CandidateSetup setup22(fixture22, 176515, "mp011a-r4a-pressure22");
    CandidateSetup setup23(fixture23, 176515 + 3, "mp011a-r4a-pressure23");
    CandidateSetup setup24(fixture24, 176515 + 6, "mp011a-r4a-pressure24");
    auto c22 = genuine_candidate(setup22, 1);
    auto c23 = genuine_candidate(setup23, 2);
    auto c24 = genuine_candidate(setup24, 3);
    const auto cfg = persistence_config(db.path.string(), 2);
    std::map<Hash32, std::uint64_t> hash_heights;
    for (const auto& c : {c22, c23, c24})
        hash_heights[c->canonical_block_hash()] = c->height();
    const std::uint64_t max_height =
        std::max({c22->height(), c23->height(), c24->height()});
    const std::uint64_t min_unlock =
        std::min({c22->miner_tx_unlock_time(), c23->miner_tx_unlock_time(),
                  c24->miner_tx_unlock_time()});
    const std::uint64_t immature_chain = max_height + 1;
    const std::uint64_t mature_chain = min_unlock + 5;
    check(immature_chain < min_unlock,
          "fixture heights allow a common immature chain height");

    {
        RealStore store(cfg);
        write_confirmed(store, c22, 1);
        check(store.write(archive_confirmed_cmd(1)).status == WS::committed,
              "protected archive 1 fills slot");
        write_confirmed(store, c23, 2);
        check(store.write(archive_confirmed_cmd(2)).status == WS::committed,
              "protected archive 2 fills bound");
        write_confirmed(store, c24, 3);
        const auto refused = store.write(archive_confirmed_cmd(3));
        check(refused.status == WS::rejected_storage_bound,
              "real SQLite rejects archive when protected bound is full");
    }

    BlockLifecycleLimits limits;
    limits.max_candidates = 2;
    limits.admission_reserve = 1;
    limits.max_archived_summaries = 1;
    limits.archive_hold_ms = 0;
    limits.reconciliation_interval_ms = 10;
    limits.archived_reconcile_interval_ms = 100;
    limits.eligibility_retry_ms = 10;
    const Hash32 immature_top = h32(555000);
    const Hash32 mature_top = h32(555001);
    std::uint64_t clock = 5000;

    // First restored lifetime: saturated archive, bounded retries, no recovery
    // until the chain advances.
    {
        RealStore store(cfg);
        check(store.init().status == RecoveryStatus::recovered_from_crash,
              "saturated database reopens");
        const RecoveryData rd = build_recovery_data(store.init());
        check(rd.ok(), "saturated recovery validates: " + rd.error());
        check(rd.archived().size() == 2 && rd.candidates().size() == 1,
              "saturated restart recovers 2 protected archived + 1 hot row");
        std::vector<SubmissionRpcCommand> commands;
        std::vector<std::string> events;
        BlockSubmissionController controller(
            *setup22.registry, limits, false,
            [&](const SubmissionRpcCommand& c, std::string&) {
                commands.push_back(c);
                return true;
            },
            BlockLifecycleLogSink{[&](const std::string& event, const std::string&) {
                events.push_back(event);
            }},
            7, std::string{}, store.hooks(), [&] { return clock; });
        check(controller.restore_from_recovery(rd, clock),
              "controller restores saturated database");
        check(controller.mining_paused() &&
                  controller.pause_reason() == "hot_ledger_capacity",
              "saturated state pauses mining at hot ledger soft limit");
        check(count_confirmed(controller) == 2 &&
                  controller.metrics().current.confirmed == 1,
              "saturated state exposes 2 protected archived and 1 hot confirmed");

        ControllerRun run{controller, store, ChainResponder{hash_heights, immature_chain,
                                                           immature_top},
                          clock, commands, events};
        run.run_for(3000);
        const auto refusals = controller.metrics().cumulative.durable_write_rejections;
        check(refusals > 0 && refusals <= 20,
              "real SQLite refuses archive with bounded retry frequency (got " +
                  std::to_string(refusals) + ")");
        check(count_confirmed(controller) == 2 &&
                  controller.metrics().current.confirmed == 1 && controller.mining_paused(),
              "immature chain keeps archive saturated and mining paused");
        check(controller.metrics().cumulative.archived_reconciliations > 0,
              "protected archived rows are reconciled even while hot work is due");
    }

    // Restart during the saturated condition: state and pause are preserved.
    {
        RealStore store(cfg);
        check(store.init().status == RecoveryStatus::recovered_from_crash,
              "saturated database reopens again");
        const RecoveryData rd = build_recovery_data(store.init());
        check(rd.ok(), "second saturated recovery validates: " + rd.error());
        check(rd.archived().size() == 2 && rd.candidates().size() == 1,
              "restart during saturation retains all rows");
        std::vector<SubmissionRpcCommand> commands;
        std::vector<std::string> events;
        BlockSubmissionController controller(
            *setup22.registry, limits, false,
            [&](const SubmissionRpcCommand& c, std::string&) {
                commands.push_back(c);
                return true;
            },
            BlockLifecycleLogSink{[&](const std::string& event, const std::string&) {
                events.push_back(event);
            }},
            7, std::string{}, store.hooks(), [&] { return clock; });
        check(controller.restore_from_recovery(rd, clock),
              "controller restores second saturated database");
        check(controller.mining_paused() && count_confirmed(controller) == 2,
              "restart during saturation preserves pause and protected rows");

        ControllerRun run{controller, store, ChainResponder{hash_heights, immature_chain,
                                                           immature_top},
                          clock, commands, events};
        run.run_for(1000);
        check(controller.mining_paused() &&
                  controller.metrics().current.confirmed == 1 &&
                  count_confirmed(controller) == 2,
              "still saturated after restart without chain advancement");

        // Chain advancement makes protected rows eligible for maturity and
        // archival retirement. The archive bound is not raised.
        run.responder.chain_height = mature_chain;
        run.responder.top_hash = mature_top;
        const bool recovered = run.run_until(
            [&] {
                const auto m = controller.metrics();
                return m.current.confirmed == 0 && m.current.total_candidates == 0 &&
                       count_confirmed(controller) == 0 && !controller.mining_paused();
            },
            120000);
        check(recovered,
              "saturation clears automatically after chain advancement without raising bound");
        check(store.p().counters().hot_candidates == 0 &&
                  store.p().counters().archived_candidates <= 2,
              "durable archive recovers within original bound and hot ledger drains");
        check(controller.metrics().cumulative.matured_blocks >= 1,
              "archived maturity progressed during recovery");
        check(run.event_count("mining_resumed") >= 1,
              "mining_resumed emitted after automatic archive saturation recovery");
    }
}


}  // namespace

int main(int argc, char** argv) {
    try {
        if (argc < 2)
            throw std::runtime_error("usage: mp-mp011a-r4-tests <fixtures-dir>");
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
        run("fairness", [&] { test_fair_reconciliation_all_latencies(fixture22); });
        run("tie", [&] { test_deterministic_tie_break_prefers_archived(fixture22); });
        run("summary", [&] { test_protected_summaries_preserve_unprotected_budget(fixture22); });
        run("backoff", [&] { test_archive_capacity_backoff_is_bounded(fixture22); });
        run("saturation", [&] {
            test_real_sqlite_saturation_restart_and_recovery(fixture22, fixture23,
                                                              fixture24);
        });
        std::cout << "mp-mp011a-r4-tests: " << checks << " checks passed\n";
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "mp-mp011a-r4-tests FAIL: " << e.what() << '\n';
        return 1;
    }
}
