// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Swap MicroPool contributors
// MP-006-R1 targeted regression tests for durable authority boundaries.
#include "block_submission_test_support.hpp"

#include "tst/micropool/persistence.hpp"
#include "tst/micropool/recovery_data.hpp"
#include "persistence_capture_rig.hpp"

#include <functional>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

using namespace mp_block_test;

namespace {
int checks = 0;
void check(bool ok, const std::string& why) {
    ++checks;
    if (!ok) throw std::runtime_error("FAIL: " + why);
}
} // namespace

int main(int argc, char** argv) {
    try {
        if (argc < 3) throw std::runtime_error("expected fixture txt/block");
        const auto fixture = load_fixture(argv[1], argv[2]);
        CandidateSetup setup(fixture);

        using mp_persistence_rig::CapturedPersistence;
        using PT = PersistenceCommandType;
        using WS = PersistenceWriteStatus;
        auto sink_into = [](std::vector<SubmissionRpcCommand>& out) {
            return [&out](const SubmissionRpcCommand& c, std::string&) {
                out.push_back(c);
                return true;
            };
        };

        // 1. Authoritative asynchronous candidate admission ordering.
        {
            std::vector<SubmissionRpcCommand> commands;
            CapturedPersistence store;
            BlockSubmissionController ctrl(*setup.registry, BlockLifecycleLimits{}, true,
                                           sink_into(commands), {}, 7, std::string{},
                                           store.hooks());
            const auto r = ctrl.admit_candidate(
                *setup.receipt, setup.built, setup.chain, 2000,
                std::optional<Hash32>{setup.expected_hash});
            check(r.status == CandidateLedgerStatus::admitted, "admit accepted");
            const auto snaps = ctrl.snapshots();
            check(snaps.size() == 1 &&
                      snaps[0].state == BlockState::pending_durable_admission,
                  "candidate pending durable admission");
            check(ctrl.metrics().cumulative.candidates_admitted == 0,
                  "not counted admitted before durable completion");
            ctrl.tick(2000, setup.chain, true);
            check(commands.empty(), "no submission command before durable admission");
            check(store.pending(PT::admit_candidate) == 1, "admission command captured");
            check(store.pending(PT::record_submission_intention) == 0,
                  "no intention before durable admission");
            store.complete(PT::admit_candidate, WS::rejected_precondition, "refused");
            check(ctrl.snapshots().empty(), "non-committed durable admission removes candidate");
            check(ctrl.metrics().current.total_candidates == 0, "failed admission not in ledger");
            check(!ctrl.persistence_failed(), "classified rejection is not a critical failure");
        }

        // 1b. Critical durable admission failure latches persistence failure.
        {
            std::vector<SubmissionRpcCommand> commands;
            CapturedPersistence store;
            BlockSubmissionController ctrl(*setup.registry, BlockLifecycleLimits{}, true,
                                           sink_into(commands), {}, 7, std::string{},
                                           store.hooks());
            (void)ctrl.admit_candidate(*setup.receipt, setup.built, setup.chain, 2000,
                                       std::optional<Hash32>{setup.expected_hash});
            store.complete(PT::admit_candidate, WS::critical_failure, "disk_failure");
            check(ctrl.persistence_failed() && ctrl.mining_paused(),
                  "critical admission failure latches failure and pauses mining");
        }

        // 1c. Backpressure never drops an admission: it is deferred, mining
        // pauses, and the write is retried in order on the next tick.
        {
            std::vector<SubmissionRpcCommand> commands;
            CapturedPersistence store;
            BlockSubmissionController ctrl(*setup.registry, BlockLifecycleLimits{}, true,
                                           sink_into(commands), {}, 7, std::string{},
                                           store.hooks());
            store.accept = false;
            (void)ctrl.admit_candidate(*setup.receipt, setup.built, setup.chain, 2000,
                                       std::optional<Hash32>{setup.expected_hash});
            check(store.entries.empty() && store.refused == 1, "admission refused by queue");
            check(ctrl.deferred_persistence_writes() == 1, "admission deferred, not dropped");
            check(ctrl.mining_paused() && ctrl.pause_reason() == "persistence_writes_deferred",
                  "mining paused while writes are deferred");
            check(ctrl.snapshots().size() == 1 &&
                      ctrl.snapshots()[0].state == BlockState::pending_durable_admission,
                  "deferred candidate retained without submission authority");
            store.accept = true;
            ctrl.tick(2001, setup.chain, true);
            check(ctrl.deferred_persistence_writes() == 0 &&
                      store.pending(PT::admit_candidate) == 1,
                  "deferred admission retried once capacity returns");
            store.complete(PT::admit_candidate);
            ctrl.tick(2002, setup.chain, false);
            check(!ctrl.mining_paused(), "pause is dynamic: cleared after the write drains");
        }

        // 2. Durable submission intention ordering: no permit/command before
        // commit; the in-memory state stays admitted until commit (R3-J).
        {
            std::vector<SubmissionRpcCommand> commands;
            CapturedPersistence store;
            BlockSubmissionController ctrl(*setup.registry, BlockLifecycleLimits{}, true,
                                           sink_into(commands), {}, 7, std::string{},
                                           store.hooks());
            check(ctrl.admit_candidate(*setup.receipt, setup.built, setup.chain, 2000,
                                       std::optional<Hash32>{setup.expected_hash})
                          .status == CandidateLedgerStatus::admitted,
                  "admit accepted");
            store.complete(PT::admit_candidate);
            check(ctrl.snapshots().size() == 1 &&
                      (ctrl.snapshots()[0].state == BlockState::admitted ||
                       ctrl.snapshots()[0].state == BlockState::awaiting_eligibility),
                  "candidate durably admitted");
            ctrl.tick(2000, setup.chain, true);
            check(store.pending(PT::record_submission_intention) == 1,
                  "intention command captured");
            check(commands.empty(), "no submission command before durable intention commit");
            check(ctrl.snapshots()[0].state == BlockState::admitted &&
                      ctrl.snapshots()[0].submission_attempts == 0,
                  "in-memory state stays admitted until the intention commits");
            ctrl.tick(2000, setup.chain, true);
            check(store.count(PT::record_submission_intention) == 1,
                  "intention in flight is never duplicated");
            store.complete(PT::record_submission_intention);
            check(commands.size() == 1, "exactly one submission command after durable intention");
            check(commands[0].kind == SubmissionRpcKind::submit_block &&
                      commands[0].permit.has_value(),
                  "submit_block command carries one-shot permit");
            check(ctrl.snapshots()[0].state == BlockState::submission_attempted &&
                      ctrl.snapshots()[0].submission_attempts == 1,
                  "memory mirrors durable submission_attempted after commit");
            store.replay_last(PT::record_submission_intention);
            check(commands.size() == 1, "duplicate completion ignored conservatively");
            ctrl.tick(2001, setup.chain, true);
            check(commands.size() == 1 &&
                      store.count(PT::record_submission_intention) == 1,
                  "no duplicate attempt or intention scheduled");
        }

        // 3. Non-committed intention: zero transmissions; no durable
        // intention exists, so the candidate keeps its pre-submission state
        // and may receive a fresh FIRST intention later (R3-J case 1).
        {
            std::vector<SubmissionRpcCommand> commands;
            CapturedPersistence store;
            BlockLifecycleLimits limits;
            limits.eligibility_retry_ms = 10;
            BlockSubmissionController ctrl(*setup.registry, limits, true, sink_into(commands),
                                           {}, 7, std::string{}, store.hooks());
            (void)ctrl.admit_candidate(*setup.receipt, setup.built, setup.chain, 2000,
                                       std::optional<Hash32>{setup.expected_hash});
            store.complete(PT::admit_candidate);
            ctrl.tick(2000, setup.chain, true);
            store.complete(PT::record_submission_intention, WS::rejected_storage_bound,
                           "bound");
            check(commands.empty(), "zero commands after non-committed intention");
            const auto snaps = ctrl.snapshots();
            check(snaps.size() == 1 &&
                      (snaps[0].state == BlockState::admitted ||
                       snaps[0].state == BlockState::awaiting_eligibility) &&
                      snaps[0].submission_attempts == 0,
                  "non-committed intention leaves the candidate pre-submission");
            ctrl.tick(2005, setup.chain, true);
            check(store.count(PT::record_submission_intention) == 1,
                  "fresh intention waits for the eligibility retry interval");
            ctrl.tick(2011, setup.chain, true);
            check(store.count(PT::record_submission_intention) == 2,
                  "fresh first intention issued for a candidate with no intention");
            check(commands.empty(), "still zero transmissions before a committed intention");
        }

        // 3b. Committed but unauthorized: explicit, persisted abandonment;
        // never retried (R3-J case 2).
        {
            std::vector<SubmissionRpcCommand> commands;
            CapturedPersistence store;
            BlockSubmissionController ctrl(*setup.registry, BlockLifecycleLimits{}, true,
                                           sink_into(commands), {}, 7, std::string{},
                                           store.hooks());
            (void)ctrl.admit_candidate(*setup.receipt, setup.built, setup.chain, 2000,
                                       std::optional<Hash32>{setup.expected_hash});
            store.complete(PT::admit_candidate);
            ctrl.tick(2000, setup.chain, true);
            ctrl.begin_shutdown(2001);
            store.complete(PT::record_submission_intention);
            check(commands.empty(), "no transmission for committed-but-unauthorized intention");
            check(ctrl.snapshots()[0].state == BlockState::submission_not_sent,
                  "committed-but-unauthorized becomes submission_not_sent");
            const auto* lc = store.last(PT::update_candidate_lifecycle);
            check(lc != nullptr && lc->new_state == BlockState::submission_not_sent &&
                      lc->expected_state &&
                      *lc->expected_state == BlockState::submission_attempted,
                  "abandonment persisted with durable-state precondition");
            check(ctrl.metrics().cumulative.abandoned_after_intention == 1 &&
                      ctrl.metrics().current.abandoned_after_intention == 1,
                  "abandonment exposed in metrics");
        }

        // 3c. Critical intention failure: fail closed, no retry.
        {
            std::vector<SubmissionRpcCommand> commands;
            CapturedPersistence store;
            BlockLifecycleLimits limits;
            limits.eligibility_retry_ms = 1;
            BlockSubmissionController ctrl(*setup.registry, limits, true, sink_into(commands),
                                           {}, 7, std::string{}, store.hooks());
            (void)ctrl.admit_candidate(*setup.receipt, setup.built, setup.chain, 2000,
                                       std::optional<Hash32>{setup.expected_hash});
            store.complete(PT::admit_candidate);
            ctrl.tick(2000, setup.chain, true);
            store.complete(PT::record_submission_intention, WS::critical_failure, "io");
            ctrl.tick(2010, setup.chain, true);
            check(commands.empty() && store.count(PT::record_submission_intention) == 1 &&
                      ctrl.persistence_failed(),
                  "critical intention failure: no transmission, no retry");
        }

        // 4. Storage failure integration (Stage F).
        {
            std::vector<SubmissionRpcCommand> commands;
            BlockSubmissionController ctrl(
                *setup.registry, BlockLifecycleLimits{}, true,
                [&](const SubmissionRpcCommand& c, std::string&) {
                    commands.push_back(c);
                    return true;
                },
                {}, 7);
            check(ctrl.admit_candidate(
                      *setup.receipt, setup.built, setup.chain, 2000,
                      std::optional<Hash32>{setup.expected_hash})
                      .status == CandidateLedgerStatus::admitted,
                  "admit accepted");
            // Without persistence callbacks admission completes immediately.
            ctrl.tick(2000, setup.chain, true);
            check(commands.size() == 1 &&
                      commands[0].kind == SubmissionRpcKind::submit_block,
                  "queued submission before failure");
            commands.clear();
            ctrl.on_persistence_failure("sqlite_io_error", 2010);
            check(ctrl.persistence_failed(), "persistence_failed latch set");
            check(ctrl.mining_paused(), "mining paused on persistence failure");
            const auto snaps = ctrl.snapshots();
            check(snaps.size() == 1 &&
                      snaps[0].state == BlockState::submission_not_sent,
                  "unsafe queued permit revoked/not_submitted");
            const auto metrics = ctrl.metrics();
            check(metrics.current.persistence_failed == 1,
                  "persistence_failed gauge exposed");
            check(metrics.current.mining_paused == 1,
                  "mining_paused gauge exposed");
            check(format_block_lifecycle_metrics(metrics)
                      .find("\"persistence_failed\":1") != std::string::npos,
                  "diagnostics JSON reports persistence_failed");
            ctrl.tick(2011, setup.chain, true);
            bool submit_seen = false;
            for (const auto& c : commands)
                if (c.kind == SubmissionRpcKind::submit_block) submit_seen = true;
            check(!submit_seen,
                  "no new transmission authorization after persistence failure");
        }

        // 5. Recovery reconstruction: immutable recovery data, conservative
        // unknown-outcome for unresolved intention, preserved dedup identity,
        // no stale permits, no fabricated templates.
        {
            const auto parsed = parse_block_template(setup.built.value.serialized_block);
            check(static_cast<bool>(parsed), "fixture parse");

            PersistedTemplate pt;
            pt.template_id = setup.snapshot->template_id();
            pt.content_digest = setup.snapshot->content_digest();
            pt.height = setup.snapshot->height();
            pt.previous_hash = setup.snapshot->previous_hash();
            pt.network_difficulty = setup.snapshot->network_difficulty();
            pt.pre_pow_prefix = setup.snapshot->pre_pow_prefix();
            pt.original_blob = parsed.value.original_blob;
            pt.hashing_blob = parsed.value.hashing_blob;
            pt.header = parsed.value.header;
            pt.coinbase_height = parsed.value.coinbase_height;
            pt.miner_tx_unlock_time = parsed.value.miner_tx_unlock_time;
            pt.miner_tx = parsed.value.miner_tx;
            pt.miner_tx_hash = parsed.value.miner_tx_hash;
            pt.tx_hashes = parsed.value.tx_hashes;
            pt.transaction_tree_root = parsed.value.transaction_tree_root;

            PersistedCandidate pc;
            pc.admission_sequence = 55;
            pc.canonical_block_hash = setup.expected_hash;
            pc.pow_hash = setup.built.value.pow_hash;
            pc.cycle_digest = setup.built.value.cycle_digest;
            pc.height = setup.height;
            pc.previous_hash = setup.previous_hash;
            pc.template_id = setup.snapshot->template_id();
            pc.template_content_digest = setup.snapshot->content_digest();
            pc.nonce8 = setup.receipt->nonce8();
            pc.search_nonce = setup.receipt->nonce();
            pc.proof = setup.receipt->proof_edges();
            pc.share_difficulty = setup.receipt->share_difficulty();
            pc.network_difficulty = setup.receipt->network_difficulty();
            pc.pre_pow = setup.receipt->pre_pow();
            pc.serialized_block = setup.built.value.serialized_block;
            pc.hashing_blob = setup.built.value.hashing_blob;
            pc.miner_tx_unlock_time = parsed.value.miner_tx_unlock_time;
            pc.session = setup.receipt->session();
            pc.job_generation = setup.receipt->generation();
            pc.wire_id = setup.receipt->wire_id();
            pc.admission_parent_class = CandidateParentClass::current_parent_eligible;
            pc.authority_generation = setup.chain.authority_generation;
            pc.daemon_generation = setup.chain.daemon_generation;
            pc.admitted_ms = 1000;
            pc.lifecycle_state = BlockState::submission_attempted;
            pc.submission_attempts = 1;

            PersistedSubmissionIntention pi;
            pi.candidate_admission_sequence = 55;
            pi.canonical_block_hash = setup.expected_hash;
            pi.attempt_generation = 3;
            pi.height = setup.height;
            pi.parent_hash = setup.previous_hash;
            pi.network_difficulty = setup.receipt->network_difficulty();
            pi.authority_generation = setup.chain.authority_generation;
            pi.deadline_ms = 5000;
            pi.gate_epoch = 1;
            pi.created_ms = 1000;

            PersistedSubmissionAttempt pa;
            pa.candidate_admission_sequence = 55;
            pa.attempt_generation = 3;
            pa.started_ms = 1000;
            pa.finished_ms = 0; // unresolved
            pa.outcome = SubmissionTransportOutcome::unknown;
            pa.transmission_started = true;

            RecoveryResult rr;
            rr.status = RecoveryStatus::recovered_from_crash;
            rr.recovered_templates.push_back(pt);
            rr.recovered_candidates.push_back(pc);
            rr.recovered_intentions.push_back(pi);
            rr.recovered_attempts.push_back(pa);
            const std::uint32_t candidate_epoch =
                static_cast<std::uint32_t>(pc.nonce8 >> 32);
            rr.previous_nonce_epoch = PersistedNonceEpoch{};
            rr.previous_nonce_epoch->epoch = candidate_epoch;
            rr.nonce_epoch.epoch = candidate_epoch + 1;
            rr.nonce_epoch.next_sequence = 1;
            rr.max_admission_sequence = 55;

            const RecoveryData rd = build_recovery_data(rr);
            check(rd.ok(), "recovery data validated: " + rd.error());
            check(rd.candidates().size() == 1, "recovery data has one candidate");
            check(rd.candidates()[0].unresolved_intentions().size() == 1,
                  "unresolved intention retained in immutable recovery data");
            check(rd.candidates()[0].attempts().size() == 1,
                  "attempt evidence retained");

            // The new reservation must lie strictly above the candidate epoch.
            {
                RecoveryResult stale = rr;
                stale.nonce_epoch.epoch = candidate_epoch;
                check(!build_recovery_data(stale).ok(),
                      "reservation not above candidate epoch is rejected");
                RecoveryResult uncovered = rr;
                uncovered.previous_nonce_epoch.reset();
                check(!build_recovery_data(uncovered).ok(),
                      "candidates without a persisted reservation are rejected");
            }

            std::vector<SubmissionRpcCommand> commands;
            BlockSubmissionController ctrl(
                *setup.registry, BlockLifecycleLimits{}, true,
                [&](const SubmissionRpcCommand& c, std::string&) {
                    commands.push_back(c);
                    return true;
                },
                {}, 7);
            const std::uint64_t lifetime_before = ctrl.controller_lifetime();
            check(ctrl.restore_from_recovery(rd, 5000), "restore accepted once");
            check(ctrl.controller_lifetime() == lifetime_before,
                  "restore never replaces the controller lifetime/gate");
            auto snaps = ctrl.snapshots();
            check(snaps.size() == 1 && snaps[0].admission_sequence == 55,
                  "candidate reconstructed with persistent identity");
            check(snaps[0].state == BlockState::unknown_outcome,
                  "unresolved in-flight submission recovers unknown_outcome");
            check(snaps[0].attempts.size() == 1,
                  "submission attempt evidence preserved");
            check(ctrl.controller_lifetime() != 0, "fresh controller lifetime");

            commands.clear();
            ctrl.tick(5000, setup.chain, true);
            bool submit_seen = false;
            for (const auto& c : commands)
                if (c.kind == SubmissionRpcKind::submit_block) submit_seen = true;
            check(!submit_seen,
                  "restored candidate never retransmitted/repermitted");

            // Persistent duplicate suppression across restart: same canonical
            // identity is still duplicate, not a new admission.
            const auto dup = ctrl.admit_candidate(
                *setup.receipt, setup.built, setup.chain, 5001,
                std::optional<Hash32>{setup.expected_hash});
            check(dup.status == CandidateLedgerStatus::duplicate,
                  "canonical dedup identity preserved across recovery");
            check(dup.admission_sequence == 55,
                  "duplicate resolves to restored persistent identity");
            check(!ctrl.restore_from_recovery(rd, 5002) && ctrl.persistence_failed(),
                  "second restore refused and fails closed");

        }
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
    std::cout << "mp006-r1: " << checks << " checks passed\n";
    return 0;
}
