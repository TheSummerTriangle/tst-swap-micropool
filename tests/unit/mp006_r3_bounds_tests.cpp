// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Swap MicroPool contributors
//
// MP-006-R3 / R3-C (AUD-P1-02): every durable storage bound and the queue /
// critical-reserve bounds are tested at N (accepted) and N+1 (refused with a
// classified, non-critical status, transaction rolled back, store healthy),
// and every refusal is followed by a successful recovery under the SAME
// configuration ("never write a state the same configuration would refuse
// to recover"). Genuine candidates come from the three retained historical
// fixtures (16276122/3/4); all writes go through the real worker.
#include "block_submission_test_support.hpp"

#include "tst/micropool/block_submission.hpp"
#include "tst/micropool/candidate_admission.hpp"
#include "tst/micropool/persistence.hpp"
#include "tst/micropool/recovery_data.hpp"
#include "tst/micropool/test_support.hpp"

#include <chrono>
#include <filesystem>
#include <iostream>
#include <memory>
#include <string>
#include <thread>
#include <vector>

namespace fs = std::filesystem;
using namespace tst::micropool;
using namespace mp_block_test;
using WS = PersistenceWriteStatus;

namespace {
int checks = 0;
void check(bool ok, const std::string& why) {
    ++checks;
    if (!ok) throw std::runtime_error("FAIL: " + why);
}

std::string g_fixture_dir;
std::string g_base;

void remove_db(const std::string& path) {
    std::error_code ec;
    fs::remove(path, ec);
    fs::remove(path + "-wal", ec);
    fs::remove(path + "-shm", ec);
}

struct Genuine {
    std::unique_ptr<CandidateSetup> setup;
    std::shared_ptr<const AdmittedCandidate> candidate;
};

Genuine make_genuine(std::uint64_t height, std::uint32_t sequence, std::uint64_t admission_seq) {
    const std::string stem = g_fixture_dir + "/swap-mainnet-" + std::to_string(height);
    const auto fixture = mp_server_test::load_fixture(stem + ".txt", stem + ".block");
    Genuine g;
    g.setup = std::make_unique<CandidateSetup>(fixture, sequence, "r3-bounds-" + std::to_string(height));
    CandidateAdmissionGate gate(*g.setup->registry);
    const auto out = gate.admit(*g.setup->receipt, g.setup->built, g.setup->chain, 1000,
                                admission_seq, g.setup->expected_hash);
    if (!out.ok || !out.candidate)
        throw std::runtime_error("genuine admission failed for " + std::to_string(height) + ": " +
                                 out.error);
    g.candidate = out.candidate;
    return g;
}

std::vector<Genuine>& genuine() {
    static std::vector<Genuine> all;
    if (all.empty()) {
        all.push_back(make_genuine(16276122, 176515, 1));
        all.push_back(make_genuine(16276123, 176518, 2));
        all.push_back(make_genuine(16276124, 176521, 3));
    }
    return all;
}

PersistenceConfig base_config(const std::string& path) {
    PersistenceConfig c;
    c.database_path = path;
    c.integrity_check_on_open = true;
    c.admission_reserve = 1;
    c.max_chain_evidence_per_candidate = MIN_CHAIN_EVIDENCE_PER_CANDIDATE;
    return c;
}

class Store {
public:
    explicit Store(PersistenceConfig cfg) : p_(std::move(cfg)) {
        init_ = p_.initialize();
        if (init_.status != RecoveryStatus::clean_start &&
            init_.status != RecoveryStatus::recovered_from_crash)
            throw std::runtime_error("store init failed: " + init_.error);
    }
    ~Store() { p_.shutdown(); }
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
        for (int i = 0; i < 2000 && !done; ++i) {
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

PersistenceCommand admit_cmd(const Genuine& g) {
    PersistenceCommand c;
    c.type = PersistenceCommandType::admit_candidate;
    c.admitted_candidate = g.candidate;
    c.candidate_admission_sequence = g.candidate->admission_sequence();
    return c;
}

constexpr std::uint64_t kControllerLifetime = 77;
constexpr std::uint64_t kTransportLifetime = 88;

PersistenceCommand intention_cmd(const Genuine& g) {
    const auto& c = *g.candidate;
    PersistenceCommand cmd;
    cmd.type = PersistenceCommandType::record_submission_intention;
    cmd.candidate_admission_sequence = c.admission_sequence();
    cmd.attempt_generation = 1;
    cmd.controller_lifetime = kControllerLifetime;
    cmd.transport_lifetime = kTransportLifetime;
    cmd.height = c.height();
    cmd.parent_hash = c.previous_hash();
    cmd.network_difficulty = c.network_difficulty();
    cmd.authority_generation = c.authority_generation();
    cmd.deadline_ms = 5000;
    cmd.gate_epoch = 1;
    return cmd;
}

PersistenceCommand accepted_outcome_cmd(const Genuine& g) {
    PersistenceCommand cmd;
    cmd.type = PersistenceCommandType::record_submission_outcome;
    cmd.candidate_admission_sequence = g.candidate->admission_sequence();
    cmd.attempt_generation = 1;
    PersistedSubmissionAttempt a;
    a.candidate_admission_sequence = g.candidate->admission_sequence();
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
    a.controller_lifetime = kControllerLifetime;
    a.transport_lifetime = kTransportLifetime;
    cmd.attempt_evidence = a;
    cmd.new_state = BlockState::accepted;
    return cmd;
}

// One evidence row: alternates confirmed <-> orphaned (reorganization churn),
// which is the only way a single candidate accumulates many rows.
PersistenceCommand evidence_cmd(const Genuine& g, BlockState before, BlockState after) {
    const auto& c = *g.candidate;
    PersistenceCommand cmd;
    cmd.type = PersistenceCommandType::record_chain_evidence;
    cmd.candidate_admission_sequence = c.admission_sequence();
    PersistedChainEvidence e;
    e.candidate_admission_sequence = c.admission_sequence();
    e.observed_ms = 1000;
    e.candidate_hash = c.canonical_block_hash();
    e.candidate_height = c.height();
    e.unlock_time = c.miner_tx_unlock_time();
    e.state_before = before;
    e.state_after = after;
    if (after == BlockState::confirmed) {
        e.event = before == BlockState::orphaned ? "block_canonical_restored" : "block_confirmed";
        e.canonical = true;
        e.chain_height = c.height() + 2;
        e.confirmations = 2;
        e.depth = 1;
    } else {
        e.event = "block_reorganized_out";
        e.orphan_status = true;
        e.chain_height = c.height() + 2;
    }
    cmd.chain_evidence = e;
    cmd.new_state = after;
    cmd.canonical = e.canonical;
    cmd.confirmations = e.confirmations;
    cmd.chain_height = e.chain_height;
    return cmd;
}

// Brings a candidate to "accepted" through the real path.
void to_accepted(Store& s, const Genuine& g, const std::string& tag) {
    check(s.write(admit_cmd(g)).status == WS::committed, tag + ": admit committed");
    check(s.write(intention_cmd(g)).status == WS::committed, tag + ": intention committed");
    check(s.write(accepted_outcome_cmd(g)).status == WS::committed, tag + ": outcome committed");
}

// Writes `rows` evidence rows (confirmed, orphaned, confirmed, ...); returns
// the state after the last committed row.
BlockState churn(Store& s, const Genuine& g, std::size_t rows, const std::string& tag,
                 BlockState state = BlockState::accepted) {
    for (std::size_t i = 0; i < rows; ++i) {
        const BlockState next =
            state == BlockState::confirmed ? BlockState::orphaned : BlockState::confirmed;
        const auto r = s.write(evidence_cmd(g, state, next));
        check(r.status == WS::committed,
              tag + ": evidence row " + std::to_string(i + 1) + " committed (" +
                  std::string(describe(r.status)) + " " + r.error + ")");
        state = next;
    }
    return state;
}

void expect_recovers(const PersistenceConfig& cfg, std::size_t candidates, const std::string& tag) {
    Persistence p(cfg);
    const auto r = p.initialize();
    p.shutdown();
    check(r.status == RecoveryStatus::recovered_from_crash,
          tag + ": same configuration recovers (status=" + std::string(describe(r.status)) + " " +
              r.error + ")");
    const RecoveryData rd = build_recovery_data(r);
    check(rd.ok(), tag + ": recovered data validates (" + rd.error() + ")");
    check(rd.candidates().size() + rd.archived().size() == candidates,
          tag + ": recovered candidate count " + std::to_string(candidates));
}

void expect_refused(const PersistenceWriteResult& r, Store& s, const std::string& tag) {
    check(r.status == WS::rejected_storage_bound,
          tag + ": N+1 refused as storage bound (" + std::string(describe(r.status)) + " " +
              r.error + ")");
    check(s.p().healthy(), tag + ": store stays healthy after the refusal");
}

std::string fresh(const std::string& name) {
    const std::string path = g_base + "_" + name + ".db";
    remove_db(path);
    return path;
}

void test_candidate_bound() {
    const std::string path = fresh("candidates");
    PersistenceConfig cfg = base_config(path);
    cfg.max_candidates = 2;
    {
        Store s(cfg);
        check(s.write(admit_cmd(genuine()[0])).status == WS::committed, "candidates: 1 of 2");
        check(s.write(admit_cmd(genuine()[1])).status == WS::committed, "candidates: N=2 accepted");
        check(s.p().capacity().soft_limit_reached, "candidates: soft limit reached at N - reserve");
        expect_refused(s.write(admit_cmd(genuine()[2])), s, "candidates");
    }
    expect_recovers(cfg, 2, "candidates");
}

void test_template_bound() {
    const std::string path = fresh("templates");
    PersistenceConfig cfg = base_config(path);
    cfg.max_templates = 2;
    {
        Store s(cfg);
        check(s.write(admit_cmd(genuine()[0])).status == WS::committed, "templates: 1 of 2");
        check(s.write(admit_cmd(genuine()[1])).status == WS::committed, "templates: N=2 accepted");
        expect_refused(s.write(admit_cmd(genuine()[2])), s, "templates");
    }
    expect_recovers(cfg, 2, "templates");
}

void test_attempt_bound() {
    const std::string path = fresh("attempts");
    PersistenceConfig cfg = base_config(path);
    cfg.max_total_submission_attempts = 2;
    {
        Store s(cfg);
        // Layer 1: one attempt is reserved per admitted identity, so the
        // attempt bound already caps admissions (N=2, N+1 refused).
        check(s.write(admit_cmd(genuine()[0])).status == WS::committed, "attempts: admit 1");
        check(s.write(admit_cmd(genuine()[1])).status == WS::committed, "attempts: admit N=2");
        check(s.p().capacity().candidates_remaining == 0 && s.p().capacity().soft_limit_reached,
              "attempts: reservation exhausts candidate capacity (mining pauses)");
        expect_refused(s.write(admit_cmd(genuine()[2])), s, "attempts (admission N+1 reservation)");
        // Layer 2: intentions for every admitted identity commit; the
        // intention-time check (defense in depth) never refuses a reserved one.
        check(s.write(intention_cmd(genuine()[0])).status == WS::committed, "attempts: intention 1");
        check(s.write(intention_cmd(genuine()[1])).status == WS::committed, "attempts: intention N=2");
        check(s.p().capacity().attempts_remaining == 0, "attempts: N intentions reached");
        // Layer 3: outcomes of committed intentions are never refused.
        check(s.write(accepted_outcome_cmd(genuine()[0])).status == WS::committed,
              "attempts: outcome after exhaustion committed");
        check(s.write(accepted_outcome_cmd(genuine()[1])).status == WS::committed,
              "attempts: second outcome after exhaustion committed");
    }
    expect_recovers(cfg, 2, "attempts");
}

void test_evidence_per_candidate_bound() {
    const std::string path = fresh("evidence_per_candidate");
    PersistenceConfig cfg = base_config(path);
    const std::size_t n = cfg.max_chain_evidence_per_candidate;
    {
        Store s(cfg);
        to_accepted(s, genuine()[0], "per-candidate");
        const BlockState last = churn(s, genuine()[0], n, "per-candidate");
        const BlockState next =
            last == BlockState::confirmed ? BlockState::orphaned : BlockState::confirmed;
        expect_refused(s.write(evidence_cmd(genuine()[0], last, next)), s,
                       "per-candidate evidence (N+1)");
    }
    expect_recovers(cfg, 1, "per-candidate evidence");
}

void test_evidence_total_bound() {
    const std::string path = fresh("evidence_total");
    PersistenceConfig cfg = base_config(path);
    // Smallest accepted total for admission_reserve 1: reserve * 8 + 1.
    cfg.max_total_chain_evidence = PERSISTENCE_EVIDENCE_RESERVE_PER_CANDIDATE + 1;
    check(validate_persistence_config(cfg).empty(), "evidence total: N config valid");
    {
        PersistenceConfig bad = cfg;
        bad.max_total_chain_evidence = PERSISTENCE_EVIDENCE_RESERVE_PER_CANDIDATE;
        check(!validate_persistence_config(bad).empty(),
              "evidence total: a bound that could never admit work is refused at startup");
    }
    {
        Store s(cfg);
        to_accepted(s, genuine()[0], "total");
        to_accepted(s, genuine()[1], "total");
        churn(s, genuine()[0], 8, "total A");
        const BlockState b = churn(s, genuine()[1], 1, "total B");
        check(s.p().capacity().evidence_remaining == 0, "evidence total: N reached");
        expect_refused(s.write(evidence_cmd(genuine()[1], b, BlockState::orphaned)), s,
                       "evidence total (N+1)");
    }
    expect_recovers(cfg, 2, "evidence total");
}

void test_queue_and_critical_reserve() {
    const std::string path = fresh("queue");
    PersistenceConfig cfg = base_config(path);
    cfg.max_pending_commands = 8;
    cfg.max_pending_completions = 8;
    cfg.critical_reserve = 4;
    {
        Store s(cfg);
        test_support::PersistenceProbe::pause_worker(s.p());
        // Park the worker on a first (normal) command so the queue is static.
        int completions = 0;
        auto normal = [&] {
            PersistenceCommand c;
            c.type = PersistenceCommandType::checkpoint;
            c.result_completion = [&](const PersistenceWriteResult&) { ++completions; };
            return c;
        };
        auto critical = [&] {
            PersistenceCommand c;
            c.type = PersistenceCommandType::record_storage_saturation;
            c.storage_saturated = false;
            c.result_completion = [&](const PersistenceWriteResult&) { ++completions; };
            return c;
        };
        std::size_t normal_accepted = 0;
        while (s.p().submit_command(normal())) ++normal_accepted;
        check(normal_accepted == cfg.max_pending_commands - cfg.critical_reserve,
              "queue: normal commands stop at N = bound - critical reserve (" +
                  std::to_string(normal_accepted) + ")");
        std::size_t critical_accepted = 0;
        while (s.p().submit_command(critical())) ++critical_accepted;
        check(critical_accepted == cfg.critical_reserve,
              "queue: critical reserve admits exactly the reserved slots (" +
                  std::to_string(critical_accepted) + ")");
        check(!s.p().submit_command(critical()), "queue: N+1 critical refused (explicit backpressure)");
        test_support::PersistenceProbe::resume_worker(s.p());
        const std::size_t total = normal_accepted + critical_accepted;
        for (int i = 0; i < 4000 && completions < static_cast<int>(total); ++i) {
            s.p().poll_completions();
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        check(completions == static_cast<int>(total), "queue: every accepted command completed");
        check(s.p().healthy(), "queue: store healthy after saturation");
    }
    expect_recovers(cfg, 0, "queue");
}

void test_startup_validation() {
    PersistenceConfig c = base_config(g_base + "_validation.db");
    check(validate_persistence_config(c).empty(), "validation: base config valid");
    auto refused = [&](auto mutate, const std::string& tag) {
        PersistenceConfig b = c;
        mutate(b);
        check(!validate_persistence_config(b).empty(), "validation refuses: " + tag);
    };
    refused([](PersistenceConfig& b) { b.max_chain_evidence_per_candidate = MIN_CHAIN_EVIDENCE_PER_CANDIDATE - 1; },
            "per-candidate evidence below the lifecycle minimum");
    refused([](PersistenceConfig& b) { b.max_candidates = b.admission_reserve; },
            "candidate bound not above the admission reserve");
    refused([](PersistenceConfig& b) { b.max_templates = b.admission_reserve; },
            "template bound not above the admission reserve");
    refused([](PersistenceConfig& b) { b.max_total_submission_attempts = b.admission_reserve; },
            "attempt bound not above the admission reserve");
    refused([](PersistenceConfig& b) { b.admission_reserve = 0; }, "zero admission reserve");
    refused([](PersistenceConfig& b) { b.critical_reserve = 3; }, "critical reserve below 4");
    refused([](PersistenceConfig& b) { b.max_pending_commands = b.critical_reserve; },
            "queue bound not above the critical reserve");
}
} // namespace


PersistenceCommand archive_cmd(const Genuine& g, BlockState expected, const char* reason) {
    PersistenceCommand cmd;
    cmd.type = PersistenceCommandType::archive_candidate;
    cmd.candidate_admission_sequence = g.candidate->admission_sequence();
    cmd.expected_state = expected;
    cmd.archive_reason = reason;
    return cmd;
}




void test_archived_evidence_controller_gate() {
    // R4.1 defect 1 at the owner-loop boundary: archived reconciliation must
    // use its own evidence headroom, not the active evidence gauge.
    RecoveryResult rr;
    rr.status = RecoveryStatus::recovered_from_crash;
    PersistedArchivedCandidate a;
    a.admission_sequence = 2;
    a.canonical_block_hash.fill(0x22);
    a.height = 16276122;
    a.previous_hash.fill(0x11);
    a.nonce8 = (std::uint64_t{5} << 32) | 1;
    a.miner_tx_unlock_time = a.height + 60;
    a.lifecycle_state = BlockState::matured;
    a.confirmations = 2;
    a.chain_height = a.height + 2;
    a.canonical = true;
    a.matured = true;
    a.submission_attempts = 1;
    a.compacted_bytes_remaining = 0;
    a.had_intention = true;
    a.has_attempt = true;
    a.attempt_count = 1;
    a.attempt_outcome = SubmissionTransportOutcome::accepted;
    a.evidence_count = 2;
    a.first_evidence_state_before = BlockState::accepted;
    a.last_evidence_state_after = BlockState::matured;
    a.last_evidence_canonical = true;
    a.archive_reason = "matured";
    a.archived_lifetime = 1;
    rr.archived_candidates.push_back(a);
    rr.max_admission_sequence = 2;
    rr.previous_nonce_epoch = PersistedNonceEpoch{};
    rr.previous_nonce_epoch->epoch = 5;
    rr.nonce_epoch.epoch = 6;
    rr.nonce_epoch.next_sequence = 1;
    const RecoveryData rd = build_recovery_data(rr);
    check(rd.ok(), "archived-gate: recovery validates (" + rd.error() + ")");

    std::vector<PersistenceCommand> writes;
    BlockPersistenceHooks hooks;
    hooks.submit = [&](PersistenceCommand&& cmd) {
        const auto type = cmd.type;
        writes.push_back(std::move(cmd));
        if (writes.back().result_completion)
            writes.back().result_completion(
                PersistenceWriteResult{PersistenceWriteStatus::committed, {}});
        return type == PersistenceCommandType::record_chain_evidence;
    };
    hooks.capacity = [] {
        PersistenceCapacity c;
        c.available = true;
        c.healthy = true;
        c.critical_slots = 16;
        c.normal_slots = 16;
        c.evidence_remaining = 0;             // active capacity is exhausted
        c.archived_evidence_remaining = 100;  // archived headroom remains
        c.evidence_per_candidate_limit = 64;
        return c;
    };
    hooks.healthy = [] { return true; };
    BlockLifecycleLimits limits;
    limits.archived_reconcile_interval_ms = 10;
    limits.max_archived_summaries = 8;
    BlockSubmissionController ctrl(
        *genuine()[0].setup->registry, limits, false,
        [](const SubmissionRpcCommand&, std::string&) { return true; },
        {}, 0, "", hooks);
    check(ctrl.restore_from_recovery(rd, 1000), "archived-gate: restore accepted");
    Hash32 top{};
    top.fill(0x44);
    check(test_support::ControllerProbe::apply_archived_observation(
              ctrl, 2, 1010, a.height + 3, top, false, true, 1,
              ReconciliationObservation::canonical),
          "archived-gate: observation applied");
    check(!writes.empty() &&
              writes.back().type == PersistenceCommandType::record_chain_evidence,
          "archived-gate: archived evidence write submitted while active capacity is full");
    const auto archived = ctrl.archived_snapshots();
    check(archived.size() == 1 && archived[0].state == BlockState::orphaned,
          "archived-gate: archived state transitioned");
}

void test_pruned_archived_memory_cleanup() {
    // R4.1: a pruned durable archived row must disappear from the owner
    // loop's archived summaries and abandon any in-flight reconciliation
    // that still targets it.
    RecoveryResult rr;
    rr.status = RecoveryStatus::recovered_from_crash;
    PersistedArchivedCandidate a;
    a.admission_sequence = 2;
    a.canonical_block_hash.fill(0x22);
    a.height = 16276122;
    a.previous_hash.fill(0x11);
    a.nonce8 = (std::uint64_t{5} << 32) | 1;
    a.miner_tx_unlock_time = a.height + 60;
    a.lifecycle_state = BlockState::matured;
    a.confirmations = 2;
    a.chain_height = a.height + 2;
    a.canonical = true;
    a.matured = true;
    a.submission_attempts = 1;
    a.compacted_bytes_remaining = 0;
    a.had_intention = true;
    a.has_attempt = true;
    a.attempt_count = 1;
    a.attempt_outcome = SubmissionTransportOutcome::accepted;
    a.evidence_count = 2;
    a.first_evidence_state_before = BlockState::accepted;
    a.last_evidence_state_after = BlockState::matured;
    a.last_evidence_canonical = true;
    a.archive_reason = "matured";
    a.archived_lifetime = 1;
    rr.archived_candidates.push_back(a);
    rr.max_admission_sequence = 2;
    rr.previous_nonce_epoch = PersistedNonceEpoch{};
    rr.previous_nonce_epoch->epoch = 5;
    rr.nonce_epoch.epoch = 6;
    rr.nonce_epoch.next_sequence = 1;
    const RecoveryData rd = build_recovery_data(rr);
    check(rd.ok(), "pruned-memory: archived recovery validates (" + rd.error() + ")");

    BlockLifecycleLimits limits;
    limits.archived_reconcile_interval_ms = 10;
    limits.max_archived_summaries = 8;
    limits.archived_reconcile_window_blocks = 100000;
    std::vector<SubmissionRpcCommand> commands;
    BlockSubmissionController ctrl(
        *genuine()[0].setup->registry, limits, false,
        [&](const SubmissionRpcCommand& c, std::string&) {
            commands.push_back(c);
            return true;
        });
    check(ctrl.restore_from_recovery(rd, 1000), "pruned-memory: restore accepted");
    check(ctrl.archived_snapshots().size() == 1,
          "pruned-memory: archived summary restored");

    FreshChainState chain{};
    chain.tip_known = true;
    chain.tip_authorized = true;
    chain.synchronized = true;
    chain.tip_height = a.height + 10;
    chain.top_hash.fill(0x33);
    chain.next_difficulty = UInt128::from_u64(2);
    chain.observed_ms = 1000;
    chain.has_tip_deadline = true;
    chain.tip_deadline_ms = 100000;
    chain.authority_generation = 1;
    chain.daemon_generation = 1;
    ctrl.tick(1020, chain, false);
    check(!commands.empty() && commands.front().kind == SubmissionRpcKind::get_info,
          "pruned-memory: archived reconciliation is in flight");
    check(test_support::ControllerProbe::reconciliation_targets(ctrl, 2),
          "pruned-memory: reconciliation targets the archived row");
    test_support::ControllerProbe::forget_archived(ctrl, 2);
    check(ctrl.archived_snapshots().empty(),
          "pruned-memory: pruned summary removed from the owner loop");
    check(!test_support::ControllerProbe::reconciliation_targets(ctrl, 2),
          "pruned-memory: in-flight reconciliation target cleared");
}

void test_archived_evidence_active_independence() {
    // R4.1 defect 1: archived reconciliation must not consume or be refused
    // by active evidence capacity. Fill the active bound with a hot
    // candidate, then append evidence to an archived candidate.
    const std::string path = fresh("archived_evidence");
    PersistenceConfig cfg = base_config(path);
    cfg.max_total_chain_evidence = 9;  // smallest valid for reserve 1
    cfg.max_chain_evidence_per_candidate = 16;
    cfg.max_archived_candidates = 4;
    cfg.max_candidate_tombstones = 8;
    {
        Store s(cfg);
        const auto& retired = genuine()[0];
        to_accepted(s, retired, "archived-evidence");
        const BlockState archived_state = churn(s, retired, 2, "archived-evidence");
        check(archived_state == BlockState::orphaned, "archived-evidence: candidate orphaned");
        check(s.write(archive_cmd(retired, archived_state, "matured")).status == WS::committed,
              "archived-evidence: candidate archived");
        check(s.p().counters().active_evidence == 0 &&
                  s.p().counters().evidence == 2,
              "archived-evidence: retired evidence is not active");

        const auto& hot = genuine()[1];
        to_accepted(s, hot, "archived-evidence");
        churn(s, hot, 9, "archived-evidence");
        check(s.p().counters().active_evidence == 9,
              "archived-evidence: active evidence reaches its bound");
        check(s.p().capacity().evidence_remaining == 0,
              "archived-evidence: active evidence capacity is exhausted");
        check(s.p().capacity().archived_evidence_remaining > 0,
              "archived-evidence: archived evidence has independent headroom");

        const auto appended = s.write(evidence_cmd(retired, BlockState::orphaned,
                                                   BlockState::confirmed));
        check(appended.status == WS::committed,
              "archived-evidence: archived transition commits while active is full (" +
                  std::string(describe(appended.status)) + " " + appended.error + ")");
        check(s.p().counters().active_evidence == 9,
              "archived-evidence: archived transition did not consume active capacity");
        check(s.p().counters().evidence == 12,
              "archived-evidence: archived transition is durably recorded");
        check(s.p().capacity().evidence_remaining == 0 &&
                  s.p().capacity().archived_evidence_remaining == 4 * 16 - 3,
              "archived-evidence: capacity reports independent active/archived headroom");
    }
    expect_recovers(cfg, 2, "archived-evidence");
}

void test_out_of_order_archive_pruning() {
    // R4.1 defect 2: archive capacity 1, candidate 2 retires before
    // candidate 1. Candidate 1's archive transaction must prune candidate 2,
    // not the row it is currently verifying.
    const std::string path = fresh("out_of_order_archive");
    PersistenceConfig cfg = base_config(path);
    cfg.max_candidates = 2;
    cfg.max_archived_candidates = 1;
    cfg.max_candidate_tombstones = 8;
    const auto& first = genuine()[0];
    const auto& second = genuine()[1];
    {
        Store s(cfg);
        to_accepted(s, second, "out-of-order");
        BlockState state = churn(s, second, 2, "out-of-order");
        check(state == BlockState::orphaned, "out-of-order: candidate 2 orphaned");
        check(s.write(archive_cmd(second, state, "matured")).status == WS::committed,
              "out-of-order: candidate 2 retires first");
        check(s.p().counters().archived_candidates == 1 &&
                  s.p().counters().tombstones == 1,
              "out-of-order: candidate 2 retained with tombstone");

        to_accepted(s, first, "out-of-order");
        state = churn(s, first, 2, "out-of-order");
        check(state == BlockState::orphaned, "out-of-order: candidate 1 orphaned");
        const auto archived = s.write(archive_cmd(first, state, "matured"));
        check(archived.status == WS::committed,
              "out-of-order: candidate 1 retires after candidate 2 (" +
                  std::string(describe(archived.status)) + " " + archived.error + ")");
        check(archived.pruned_archived_sequences == std::vector<std::uint64_t>{2},
              "out-of-order: the older candidate 2 is the prune victim");
        check(s.p().counters().archived_candidates == 1 &&
                  s.p().counters().tombstones == 2,
              "out-of-order: candidate 1 retained and both tombstones preserved");
    }
    std::optional<RecoveryData> recovered;
    {
        Persistence p(cfg);
        const auto r = p.initialize();
        check(r.status == RecoveryStatus::recovered_from_crash,
              "out-of-order: restart recovers (" + std::string(describe(r.status)) + " " +
                  r.error + ")");
        check(r.archived_candidates.size() == 1 &&
                  r.archived_candidates[0].admission_sequence == first.candidate->admission_sequence(),
              "out-of-order: newest archived candidate survives restart");
        check(r.durable_counts.tombstones == 2,
              "out-of-order: both retired identities remain tombstoned");
        check(r.max_admission_sequence == 2,
              "out-of-order: recovered high-water includes the pruned tombstone (got " +
                  std::to_string(r.max_admission_sequence) + ")");
        recovered.emplace(build_recovery_data(r));
        check(recovered->ok(), "out-of-order: recovered data validates");
        p.shutdown();
    }
    {
        // The next admission must continue above the tombstone high-water,
        // not reuse sequence 2 for a different canonical identity.
        BlockLifecycleLimits limits;
        BlockSubmissionController ctrl(
            *genuine()[2].setup->registry, limits, false,
            [](const SubmissionRpcCommand&, std::string&) { return true; });
        check(ctrl.restore_from_recovery(*recovered, 1000),
              "out-of-order: controller restores the recovered high-water");
        const auto next = ctrl.admit_candidate(
            *genuine()[2].setup->receipt, genuine()[2].setup->built,
            genuine()[2].setup->chain, 1001,
            std::optional<Hash32>{genuine()[2].setup->expected_hash});
        check(next.status == CandidateLedgerStatus::admitted,
              "out-of-order: next distinct candidate admitted");
        check(next.admission_sequence == 3,
              "out-of-order: next admission receives sequence 3 (got " +
                  std::to_string(next.admission_sequence) + ")");
    }
    {
        Store s(cfg);
        const auto duplicate = s.write(admit_cmd(second));
        check(duplicate.status == WS::rejected_duplicate,
              "out-of-order: pruned candidate 2 is still a durable duplicate");
        check(s.p().healthy(), "out-of-order: duplicate refusal leaves the store healthy");
    }
}

void test_retired_capacity_separation() {
    // N-02: active capacity is independent of retired history. Three genuine
    // candidates are retired through two archive-prune cycles under an active
    // bound of 2 and an archive bound of 1; the store restarts and a pruned
    // canonical identity is still refused as a durable duplicate.
    const std::string path = fresh("retired_capacity");
    PersistenceConfig cfg = base_config(path);
    cfg.max_candidates = 2;
    cfg.max_archived_candidates = 1;
    cfg.max_candidate_tombstones = 8;
    {
        Store s(cfg);
        for (std::size_t i = 0; i < 3; ++i) {
            const auto& g = genuine()[i];
            to_accepted(s, g, "retired");
            const BlockState last = churn(s, g, 2, "retired");
            check(last == BlockState::orphaned, "retired: candidate is orphaned");
            const auto a = s.write(archive_cmd(g, last, "matured"));
            check(a.status == WS::committed,
                  "retired: archive " + std::to_string(i + 1) + " committed (" +
                      std::string(describe(a.status)) + " " + a.error + ")");
            const auto counters = s.p().counters();
            check(counters.hot_candidates == 0, "retired: active ledger is empty after archive");
            check(counters.archived_candidates == 1, "retired: archive bound keeps one row");
            check(counters.tombstones == i + 1, "retired: tombstone retained for every identity");
            check(counters.active_attempts == 0 && counters.active_evidence == 0,
                  "retired: retired records no longer consume active submission/evidence capacity");
            const auto cap = s.p().capacity();
            check(cap.archived_remaining == 0 && cap.tombstones_remaining == 7 - i,
                  "retired: capacity reports the separate archive/tombstone headroom");
        }
        check(s.p().counters().candidates == 1, "retired: only the newest archived row remains");
        check(s.p().counters().attempts == 1 && s.p().counters().evidence == 2,
              "retired: pruned children are deleted, newest history is retained");
    }
    {
        Persistence p(cfg);
        const auto r = p.initialize();
        check(r.status == RecoveryStatus::recovered_from_crash,
              "retired: restart recovers under the same reduced bounds (" +
                  std::string(describe(r.status)) + " " + r.error + ")");
        check(r.durable_counts.hot_candidates == 0 && r.durable_counts.archived_candidates == 1 &&
                  r.durable_counts.tombstones == 3,
              "retired: restart preserves active/archive/tombstone counts");
        const RecoveryData rd = build_recovery_data(r);
        check(rd.ok(), "retired: recovered data validates (" + rd.error() + ")");
        p.shutdown();
    }
    {
        Store s(cfg);
        const auto duplicate = s.write(admit_cmd(genuine()[0]));
        check(duplicate.status == WS::rejected_duplicate,
              "retired: pruned canonical identity is still a durable duplicate (" +
                  std::string(describe(duplicate.status)) + " " + duplicate.error + ")");
        check(s.p().healthy(), "retired: duplicate refusal leaves the store healthy");
    }

    // Separate tombstone capacity fails closed with an explicit diagnostic;
    // it never silently drops duplicate protection.
    const std::string cap_path = fresh("tombstone_capacity");
    PersistenceConfig cap_cfg = base_config(cap_path);
    cap_cfg.max_candidates = 2;
    cap_cfg.max_archived_candidates = 4;
    cap_cfg.max_candidate_tombstones = 2;
    {
        Store s(cap_cfg);
        for (std::size_t i = 0; i < 2; ++i) {
            const auto& g = genuine()[i];
            to_accepted(s, g, "tombstone-cap");
            const BlockState last = churn(s, g, 2, "tombstone-cap");
            check(s.write(archive_cmd(g, last, "matured")).status == WS::committed,
                  "tombstone-cap: first two identities archived");
        }
        const auto& g = genuine()[2];
        to_accepted(s, g, "tombstone-cap");
        const BlockState last = churn(s, g, 2, "tombstone-cap");
        const auto refused = s.write(archive_cmd(g, last, "matured"));
        check(refused.status == WS::rejected_storage_bound,
              "tombstone-cap: third tombstone refused as a storage bound (" +
                  std::string(describe(refused.status)) + ")");
        check(refused.error.find("tombstone capacity") != std::string::npos,
              "tombstone-cap: diagnostic names the tombstone capacity and remedy");
        check(s.p().healthy(), "tombstone-cap: refusal leaves the store healthy");
        check(s.p().counters().tombstones == 2 && s.p().counters().hot_candidates == 1,
              "tombstone-cap: no tombstone was silently dropped");
    }
    expect_recovers(cap_cfg, 3, "tombstone-cap");
}

int main(int argc, char** argv) {
    try {
        if (argc < 2) throw std::runtime_error("expected fixture directory");
        g_fixture_dir = argv[1];
        g_base = (fs::temp_directory_path() / ("mp006_r3_bounds_" + std::to_string(mp_net::process_id())))
                     .string();
        test_startup_validation();
        test_candidate_bound();
        test_template_bound();
        test_attempt_bound();
        test_evidence_per_candidate_bound();
        test_evidence_total_bound();
        test_queue_and_critical_reserve();
        test_retired_capacity_separation();
        test_archived_evidence_active_independence();
        test_out_of_order_archive_pruning();
        test_archived_evidence_controller_gate();
        test_pruned_archived_memory_cleanup();
        for (const char* n : {"candidates", "templates", "attempts", "evidence_per_candidate",
                              "evidence_total", "queue", "retired_capacity", "tombstone_capacity",
                              "archived_evidence", "out_of_order_archive"})
            remove_db(g_base + "_" + n + ".db");
        std::cout << "mp006-r3-bounds: " << checks << " checks passed\n";
        return 0;
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
