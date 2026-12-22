// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Swap MicroPool contributors
// MP-006-R2 targeted regressions for recovery integrity, fresh post-commit
// authorization, transport lifetime binding, saturation durability and atomic
// lifecycle evidence.
#include "block_submission_test_support.hpp"

#include "tst/micropool/candidate_admission.hpp"
#include "tst/micropool/persistence.hpp"
#include "tst/micropool/daemon_bridge.hpp"
#include "tst/micropool/mock_chain.hpp"
#include "tst/micropool/recovery_data.hpp"

#include <atomic>
#include <chrono>
#include <filesystem>
#include <functional>
#include <iostream>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

using namespace mp_block_test;

namespace {

int checks = 0;
void check(bool ok, const std::string& why) {
    ++checks;
    if (!ok) throw std::runtime_error("FAIL: " + why);
}

template <typename Predicate>
bool wait_for_test(Predicate&& predicate, int timeout_ms) {
    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::milliseconds(timeout_ms);
    while (std::chrono::steady_clock::now() < deadline) {
        if (predicate()) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    return predicate();
}

PersistedTemplate make_persisted_template(
    const std::shared_ptr<const TemplateSnapshot>& snapshot) {
    const auto* parsed = snapshot->full_template();
    if (parsed == nullptr) throw std::runtime_error("missing parsed template");
    PersistedTemplate pt;
    pt.template_id = snapshot->template_id();
    pt.content_digest = snapshot->content_digest();
    pt.height = snapshot->height();
    pt.previous_hash = snapshot->previous_hash();
    pt.network_difficulty = snapshot->network_difficulty();
    pt.pre_pow_prefix = snapshot->pre_pow_prefix();
    pt.original_blob = parsed->original_blob;
    pt.hashing_blob = parsed->hashing_blob;
    pt.header = parsed->header;
    pt.coinbase_height = parsed->coinbase_height;
    pt.miner_tx_unlock_time = parsed->miner_tx_unlock_time;
    pt.miner_tx = parsed->miner_tx;
    pt.miner_tx_hash = parsed->miner_tx_hash;
    pt.tx_hashes = parsed->tx_hashes;
    pt.transaction_tree_root = parsed->transaction_tree_root;
    return pt;
}

PersistedCandidate make_candidate(CandidateSetup& setup, BlockState state) {
    const auto* parsed = setup.snapshot->full_template();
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
    pc.miner_tx_unlock_time = parsed->miner_tx_unlock_time;
    pc.session = setup.receipt->session();
    pc.job_generation = setup.receipt->generation();
    pc.wire_id = setup.receipt->wire_id();
    pc.admission_parent_class = CandidateParentClass::current_parent_eligible;
    pc.authority_generation = setup.chain.authority_generation;
    pc.daemon_generation = setup.chain.daemon_generation;
    pc.admitted_ms = 1000;
    pc.lifecycle_state = state;
    if (state == BlockState::confirmed || state == BlockState::matured) {
        pc.canonical = true;
        pc.confirmations = 5;
        pc.chain_height = setup.height + 5;
        pc.matured = state == BlockState::matured;
    }
    return pc;
}

RecoveryResult make_submitted_bundle(CandidateSetup& setup) {
    RecoveryResult rr;
    rr.status = RecoveryStatus::recovered_from_crash;
    rr.recovered_templates.push_back(
        make_persisted_template(setup.snapshot));
    PersistedCandidate pc = make_candidate(setup, BlockState::submission_attempted);
    pc.admission_sequence = 55;
    pc.submission_attempts = 1;
    rr.recovered_candidates.push_back(pc);
    PersistedSubmissionIntention pi;
    pi.candidate_admission_sequence = 55;
    pi.canonical_block_hash = setup.expected_hash;
    pi.attempt_generation = 3;
    pi.controller_lifetime = 1;
    pi.transport_lifetime = 2;
    pi.height = setup.height;
    pi.parent_hash = setup.previous_hash;
    pi.network_difficulty = setup.receipt->network_difficulty();
    pi.authority_generation = setup.chain.authority_generation;
    pi.deadline_ms = 9000;
    pi.gate_epoch = 1;
    pi.created_ms = 1000;
    rr.recovered_intentions.push_back(pi);
    PersistedSubmissionAttempt pa;
    pa.candidate_admission_sequence = 55;
    pa.attempt_generation = 3;
    pa.started_ms = 1000;
    pa.finished_ms = 0;
    pa.outcome = SubmissionTransportOutcome::unknown;
    pa.transmission_started = true;
    pa.controller_lifetime = 1;
    pa.transport_lifetime = 2;
    rr.recovered_attempts.push_back(pa);
    rr.nonce_epoch.epoch = 7;
    rr.nonce_epoch.next_sequence = 1;
    // R3: candidates must lie inside the previously persisted reservation and
    // strictly below the new one.
    rr.previous_nonce_epoch = PersistedNonceEpoch{};
    rr.previous_nonce_epoch->epoch = 6;
    rr.max_admission_sequence = 55;
    return rr;
}

RecoveryResult make_admitted_bundle(CandidateSetup& setup) {
    RecoveryResult rr;
    rr.status = RecoveryStatus::recovered_from_crash;
    rr.recovered_templates.push_back(
        make_persisted_template(setup.snapshot));
    PersistedCandidate pc = make_candidate(setup, BlockState::admitted);
    rr.recovered_candidates.push_back(pc);
    rr.nonce_epoch.epoch = 7;
    rr.nonce_epoch.next_sequence = 1;
    // R3: candidates must lie inside the previously persisted reservation and
    // strictly below the new one.
    rr.previous_nonce_epoch = PersistedNonceEpoch{};
    rr.previous_nonce_epoch->epoch = 6;
    rr.max_admission_sequence = 55;
    return rr;
}

RecoveryResult make_confirmed_bundle(CandidateSetup& setup) {
    RecoveryResult rr = make_submitted_bundle(setup);
    PersistedCandidate& pc = rr.recovered_candidates[0];
    pc.lifecycle_state = BlockState::confirmed;
    pc.canonical = true;
    pc.confirmations = 5;
    pc.chain_height = setup.height + 5;
    pc.matured = false;
    rr.recovered_attempts[0].finished_ms = 2000;
    rr.recovered_attempts[0].outcome = SubmissionTransportOutcome::accepted;
    rr.recovered_attempts[0].request_fully_sent = true;
    rr.recovered_attempts[0].response_received = true;
    rr.recovered_attempts[0].transmission_started = true;
    rr.recovered_attempts[0].status = "OK";
    PersistedChainEvidence pe;
    pe.candidate_admission_sequence = 55;
    pe.observed_ms = 2500;
    pe.chain_height = setup.height + 5;
    pe.top_hash = setup.expected_hash;
    pe.candidate_hash = setup.expected_hash;
    pe.candidate_height = setup.height;
    pe.orphan_status = false;
    pe.canonical = true;
    pe.confirmations = 5;
    pe.depth = 4;
    pe.unlock_time = rr.recovered_candidates[0].miner_tx_unlock_time;
    pe.matured = false;
    pe.state_before = BlockState::accepted;
    pe.state_after = BlockState::confirmed;
    pe.event = "block_confirmed";
    pe.observation = ReconciliationObservation::canonical;
    pe.row_id = 1;          // R3: durable insertion order
    pe.evidence_index = 1;  // R3: durable per-candidate evidence order
    rr.recovered_evidence.push_back(pe);
    return rr;
}

void expect_corrupt(const RecoveryResult& rr, const std::string& why) {
    const RecoveryData rd = validate_recovery_result(rr);
    check(!rd.ok() && rd.status() == RecoveryStatus::database_corrupt &&
              !rd.error().empty(),
          std::string("validation fails closed: ") + why);
    check(rd.candidates().empty(),
          std::string("validation exposes no candidates: ") + why);
}

struct OutcomeCall {
    SubmissionAttemptEvidence evidence;
    BlockState state = BlockState::discovered;
    std::uint64_t confirmations = 0;
    std::uint64_t chain_height = 0;
    bool canonical = false;
    bool matured = false;
};

struct EvidenceCall {
    ChainTransitionEvidence evidence;
    BlockState state = BlockState::discovered;
    std::uint64_t confirmations = 0;
    std::uint64_t chain_height = 0;
    bool canonical = false;
    bool matured = false;
};

struct ControllerRig {
    CandidateSetup& setup;
    BlockLifecycleLimits limits;
    std::vector<SubmissionRpcCommand> commands;
    std::function<void(bool, std::string)> admit_completion;
    std::function<void(bool, std::string)> intention_completion;
    std::vector<OutcomeCall> outcomes;
    std::vector<EvidenceCall> evidence_calls;
    std::vector<BlockState> lifecycle_states;
    std::vector<std::pair<bool, std::string>> saturation_calls;
    bool storage_ok = true;
    std::vector<PersistenceCommandType> captured_types;
    std::uint64_t clock = 2000;
    std::uint64_t transport_lifetime = 777;
    std::unique_ptr<BlockSubmissionController> controller;

    ControllerRig(CandidateSetup& s, std::uint64_t transport_id = 777,
                  bool enable_persistence = true,
                  BlockLifecycleLimits custom_limits = {})
        : setup(s),
          limits(custom_limits),
          transport_lifetime(transport_id) {
        BlockLifecycleLogSink log;
        // R3: the controller builds every durable command itself and submits
        // it through BlockPersistenceHooks; this rig captures commands into
        // the R2-era observation vectors. Outcome/evidence/lifecycle writes
        // are treated as committed (their committed completion is a no-op);
        // admission and intention completions are driven by the test.
        BlockPersistenceHooks hooks;
        if (enable_persistence) {
            hooks.submit = [this](PersistenceCommand&& cmd) {
                if (!storage_ok) return false; // unhealthy store refuses
                captured_types.push_back(cmd.type);
                auto completion = cmd.result_completion;
                auto wrap = [completion](bool ok, std::string error) {
                    if (completion)
                        completion(PersistenceWriteResult{
                            ok ? PersistenceWriteStatus::committed
                               : PersistenceWriteStatus::rejected_precondition,
                            std::move(error)});
                };
                switch (cmd.type) {
                case PersistenceCommandType::admit_candidate:
                    admit_completion = wrap;
                    break;
                case PersistenceCommandType::record_submission_intention:
                    intention_completion = wrap;
                    break;
                case PersistenceCommandType::record_submission_outcome: {
                    SubmissionAttemptEvidence ev;
                    if (cmd.attempt_evidence) {
                        ev.generation = cmd.attempt_evidence->attempt_generation;
                        ev.started_ms = cmd.attempt_evidence->started_ms;
                        ev.finished_ms = cmd.attempt_evidence->finished_ms;
                        ev.outcome = cmd.attempt_evidence->outcome;
                        ev.request_fully_sent = cmd.attempt_evidence->request_fully_sent;
                        ev.response_received = cmd.attempt_evidence->response_received;
                        ev.transmission_started = cmd.attempt_evidence->transmission_started;
                        ev.request_bytes_sent = cmd.attempt_evidence->request_bytes_sent;
                        ev.status = cmd.attempt_evidence->status;
                        ev.detail = cmd.attempt_evidence->detail;
                    }
                    outcomes.push_back(OutcomeCall{ev, cmd.new_state, cmd.confirmations,
                                                   cmd.chain_height, cmd.canonical,
                                                   cmd.matured});
                    break;
                }
                case PersistenceCommandType::record_chain_evidence: {
                    ChainTransitionEvidence ev;
                    if (cmd.chain_evidence) {
                        ev.state_before = cmd.chain_evidence->state_before;
                        ev.state_after = cmd.chain_evidence->state_after;
                        ev.event = cmd.chain_evidence->event;
                        ev.canonical = cmd.chain_evidence->canonical;
                        ev.confirmations = cmd.chain_evidence->confirmations;
                        ev.chain_height = cmd.chain_evidence->chain_height;
                        ev.matured = cmd.chain_evidence->matured;
                    }
                    evidence_calls.push_back(EvidenceCall{ev, cmd.new_state, cmd.confirmations,
                                                          cmd.chain_height, cmd.canonical,
                                                          cmd.matured});
                    break;
                }
                case PersistenceCommandType::update_candidate_lifecycle:
                    lifecycle_states.push_back(cmd.new_state);
                    break;
                case PersistenceCommandType::record_storage_saturation:
                    saturation_calls.emplace_back(cmd.storage_saturated,
                                                  cmd.storage_saturation_reason);
                    break;
                default:
                    break;
                }
                return true;
            };
            hooks.capacity = [this] {
                PersistenceCapacity c;
                c.available = true;
                c.healthy = storage_ok;
                c.critical_slots = 16;
                c.normal_slots = 16;
                c.candidates_remaining = 1000;
                c.templates_remaining = 1000;
                c.evidence_remaining = 1000;
                c.evidence_per_candidate_limit = 64;
                return c;
            };
            hooks.healthy = [this] { return storage_ok; };
        }
        controller = std::make_unique<BlockSubmissionController>(
            *setup.registry, limits, true,
            [this](const SubmissionRpcCommand& command, std::string&) {
                commands.push_back(command);
                return true;
            },
            log, transport_lifetime, hash_hex(setup.expected_hash),
            std::move(hooks), [this] { return clock; });
    }

    CandidateLedgerResult admit() {
        auto r = controller->admit_candidate(
            *setup.receipt, setup.built, setup.chain, 2000,
            std::optional<Hash32>{setup.expected_hash});
        check(r.status == CandidateLedgerStatus::admitted, "rig admit accepted");
        if (admit_completion) {
            auto cb = admit_completion;
            cb(true, "");
        }
        return r;
    }

    void tick(std::uint64_t now, const FreshChainState& chain,
              bool allow = true) {
        clock = now;
        controller->tick(now, chain, allow);
    }

    void schedule_intention() {
        check(controller->snapshots().size() == 1, "rig candidate exists");
        check(controller->snapshots()[0].state == BlockState::awaiting_eligibility ||
                  controller->snapshots()[0].state == BlockState::admitted,
              "rig candidate admitted/awaiting");
        tick(2000, setup.chain);
        check(static_cast<bool>(intention_completion),
              "rig intention completion captured");
        check(commands.empty(), "rig no command before intention completion");
    }
};

void test_recovery_validation_corruptions(const FixtureData& fixture) {
    CandidateSetup setup(fixture);
    const RecoveryResult valid_submitted = make_submitted_bundle(setup);
    {
        const RecoveryData rd = validate_recovery_result(valid_submitted);
        check(rd.ok() && rd.status() == RecoveryStatus::recovered_from_crash,
              "valid submitted recovery bundle validates: " + rd.error());
        check(rd.candidates().size() == 1 && rd.candidates()[0].candidate() &&
                  rd.candidates()[0].candidate()->original_template(),
              "validated candidate carries reconstructed immutable template");
    }
    const RecoveryResult valid_confirmed = make_confirmed_bundle(setup);
    {
        const RecoveryData rd = validate_recovery_result(valid_confirmed);
        check(rd.ok(), "valid confirmed recovery bundle validates: " + rd.error());
    }

    // Template field corruptions.
    auto mutate_template = [&](const std::string& why,
                               const std::function<void(PersistedTemplate&)>& fn) {
        RecoveryResult rr = valid_submitted;
        fn(rr.recovered_templates[0]);
        expect_corrupt(rr, "template: " + why);
    };
    mutate_template("template_id", [](auto& t) { t.template_id += "-bad"; });
    mutate_template("content_digest", [](auto& t) { t.content_digest[0] ^= 1; });
    mutate_template("height", [](auto& t) { t.height += 1; });
    mutate_template("previous_hash", [](auto& t) { t.previous_hash[0] ^= 1; });
    mutate_template("network_difficulty", [](auto& t) { t.network_difficulty = UInt128::from_u64(3); });
    mutate_template("pre_pow_prefix", [](auto& t) { t.pre_pow_prefix.pop_back(); });
    mutate_template("original_blob", [](auto& t) { t.original_blob[3] ^= 1; });
    mutate_template("hashing_blob", [](auto& t) { t.hashing_blob[3] ^= 1; });
    mutate_template("header_timestamp", [](auto& t) { t.header.timestamp += 1; });
    mutate_template("header_nonce8", [](auto& t) { t.header.nonce8 += 1; });
    mutate_template("header_search_nonce", [](auto& t) { t.header.search_nonce += 1; });
    mutate_template("header_proof", [](auto& t) { t.header.proof[0] ^= 1; });
    mutate_template("coinbase_height", [](auto& t) { t.coinbase_height += 1; });
    mutate_template("miner_tx_unlock_time", [](auto& t) { t.miner_tx_unlock_time += 1; });
    mutate_template("miner_tx", [](auto& t) { t.miner_tx[0] ^= 1; });
    mutate_template("miner_tx_hash", [](auto& t) { t.miner_tx_hash[0] ^= 1; });
    mutate_template("tx_hashes", [](auto& t) { if (t.tx_hashes.empty()) t.tx_hashes.push_back(Hash32{}); else t.tx_hashes[0][0] ^= 1; });
    mutate_template("transaction_tree_root", [](auto& t) { t.transaction_tree_root[0] ^= 1; });

    // Candidate field corruptions.
    auto mutate_candidate = [&](const std::string& why,
                                const std::function<void(PersistedCandidate&)>& fn) {
        RecoveryResult rr = valid_submitted;
        fn(rr.recovered_candidates[0]);
        expect_corrupt(rr, "candidate: " + why);
    };
    mutate_candidate("canonical_block_hash", [](auto& c) { c.canonical_block_hash[0] ^= 1; });
    mutate_candidate("pow_hash", [](auto& c) { c.pow_hash[0] ^= 1; });
    mutate_candidate("cycle_digest", [](auto& c) { c.cycle_digest[0] ^= 1; });
    mutate_candidate("height", [](auto& c) { c.height += 1; });
    mutate_candidate("previous_hash", [](auto& c) { c.previous_hash[0] ^= 1; });
    mutate_candidate("template_id", [](auto& c) { c.template_id += "-bad"; });
    mutate_candidate("template_content_digest", [](auto& c) { c.template_content_digest[0] ^= 1; });
    mutate_candidate("nonce8", [](auto& c) { c.nonce8 += 1; });
    mutate_candidate("search_nonce", [](auto& c) { c.search_nonce += 1; });
    mutate_candidate("proof", [](auto& c) { c.proof[0] ^= 1; });
    mutate_candidate("share_difficulty", [](auto& c) { c.share_difficulty = c.network_difficulty; c.share_difficulty.words[1] += 1; });
    mutate_candidate("network_difficulty", [](auto& c) { c.network_difficulty = UInt128::from_u64(3); });
    mutate_candidate("pre_pow", [](auto& c) { c.pre_pow[0] ^= 1; });
    mutate_candidate("serialized_block", [](auto& c) { c.serialized_block[5] ^= 1; });
    mutate_candidate("hashing_blob", [](auto& c) { c.hashing_blob[5] ^= 1; });
    mutate_candidate("miner_tx_unlock_time", [](auto& c) { c.miner_tx_unlock_time += 1; });
    mutate_candidate("session", [](auto& c) { c.session.value = 0; });
    mutate_candidate("job_generation", [](auto& c) { c.job_generation = 0; });
    mutate_candidate("wire_id", [](auto& c) { c.wire_id.text.clear(); });
    mutate_candidate("admission_sequence", [](auto& c) { c.admission_sequence = 0; });
    mutate_candidate("invalid_parent_class", [](auto& c) { c.admission_parent_class = static_cast<CandidateParentClass>(9); });
    mutate_candidate("invalid_lifecycle", [](auto& c) { c.lifecycle_state = static_cast<BlockState>(99); });
    mutate_candidate("invalid_observation", [](auto& c) { c.last_observation = static_cast<ReconciliationObservation>(99); });
    mutate_candidate("canonical_flag", [](auto& c) { c.canonical = true; });
    mutate_candidate("matured_flag", [](auto& c) { c.matured = true; });
    mutate_candidate("confirmations", [](auto& c) { c.confirmations = 1; });
    mutate_candidate("confirmed_without_evidence", [](auto& c) {
        c.lifecycle_state = BlockState::confirmed;
        c.canonical = true;
        c.confirmations = 5;
    });

    // Missing template reference and duplicate template/candidate identity.
    {
        RecoveryResult rr = valid_submitted;
        rr.recovered_templates.clear();
        expect_corrupt(rr, "missing immutable template table row");
    }
    {
        RecoveryResult rr = valid_submitted;
        rr.recovered_templates.push_back(rr.recovered_templates[0]);
        expect_corrupt(rr, "duplicate template content digest");
    }
    {
        RecoveryResult rr = valid_submitted;
        PersistedCandidate dup = rr.recovered_candidates[0];
        dup.admission_sequence = 56;
        rr.recovered_candidates.push_back(dup);
        expect_corrupt(rr, "duplicate candidate canonical block identity");
    }

    // Intention corruptions and relational invariants.
    auto mutate_intention = [&](const std::string& why,
                                const std::function<void(PersistedSubmissionIntention&)>& fn) {
        RecoveryResult rr = valid_submitted;
        fn(rr.recovered_intentions[0]);
        expect_corrupt(rr, "intention: " + why);
    };
    mutate_intention("canonical_hash", [](auto& i) { i.canonical_block_hash[0] ^= 1; });
    mutate_intention("height", [](auto& i) { i.height += 1; });
    mutate_intention("parent_hash", [](auto& i) { i.parent_hash[0] ^= 1; });
    mutate_intention("network_difficulty", [](auto& i) { i.network_difficulty = UInt128::from_u64(3); });
    mutate_intention("deadline", [](auto& i) { i.deadline_ms = 0; });
    mutate_intention("created", [](auto& i) { i.created_ms = 0; });
    mutate_intention("generation", [](auto& i) { i.attempt_generation = 0; });
    {
        RecoveryResult rr = valid_submitted;
        rr.recovered_intentions[0].candidate_admission_sequence = 99;
        expect_corrupt(rr, "intention references missing candidate");
    }
    {
        RecoveryResult rr = valid_submitted;
        PersistedSubmissionIntention dup = rr.recovered_intentions[0];
        dup.attempt_generation = 4;
        rr.recovered_intentions.push_back(dup);
        expect_corrupt(rr, "duplicate canonical intention across attempt generations");
    }

    // Attempt corruptions and relational invariants.
    auto mutate_attempt = [&](const std::string& why,
                              const std::function<void(PersistedSubmissionAttempt&)>& fn) {
        RecoveryResult rr = valid_submitted;
        fn(rr.recovered_attempts[0]);
        expect_corrupt(rr, "attempt: " + why);
    };
    mutate_attempt("generation", [](auto& a) { a.attempt_generation = 0; });
    mutate_attempt("invalid_outcome", [](auto& a) { a.outcome = static_cast<SubmissionTransportOutcome>(9); });
    // R3-B: monotonic timestamps are compared only inside one clock domain
    // (the same nonzero process lifetime).
    mutate_attempt("finished_before_started_same_lifetime",
                   [](auto& a) { a.lifetime = 3; a.started_ms = 2000; a.finished_ms = 1000; });
    {
        RecoveryResult rr = valid_submitted;
        rr.recovered_attempts[0].lifetime = 0; // legacy R2 row: mixed domains
        rr.recovered_attempts[0].started_ms = 2000;
        rr.recovered_attempts[0].finished_ms = 1000;
        check(validate_recovery_result(rr).ok(),
              "legacy cross-domain attempt timestamps are informational, not ordering");
    }
    mutate_attempt("accepted_without_transport", [](auto& a) { a.outcome = SubmissionTransportOutcome::accepted; a.finished_ms = 2000; });
    mutate_attempt("not_submitted_with_transmission", [](auto& a) { a.outcome = SubmissionTransportOutcome::not_submitted; });
    {
        RecoveryResult rr = valid_submitted;
        rr.recovered_intentions.clear();
        expect_corrupt(rr, "attempt without durable intention");
    }
    {
        RecoveryResult rr = valid_submitted;
        rr.recovered_attempts[0].candidate_admission_sequence = 99;
        expect_corrupt(rr, "attempt references missing candidate");
    }
    {
        RecoveryResult rr = valid_submitted;
        rr.recovered_attempts.push_back(rr.recovered_attempts[0]);
        expect_corrupt(rr, "duplicate attempt identity");
    }
    {
        RecoveryResult rr = valid_submitted;
        rr.recovered_attempts[0].outcome = SubmissionTransportOutcome::accepted;
        expect_corrupt(rr, "accepted attempt contradicts submission_attempted lifecycle");
    }

    // Evidence corruptions and relational lifecycle evidence.
    auto mutate_evidence = [&](const std::string& why,
                               const std::function<void(PersistedChainEvidence&)>& fn) {
        RecoveryResult rr = valid_confirmed;
        fn(rr.recovered_evidence[0]);
        expect_corrupt(rr, "evidence: " + why);
    };
    mutate_evidence("candidate_hash", [](auto& e) { e.candidate_hash[0] ^= 1; });
    mutate_evidence("candidate_height", [](auto& e) { e.candidate_height += 1; });
    mutate_evidence("unlock_time", [](auto& e) { e.unlock_time += 1; });
    mutate_evidence("invalid_before_state", [](auto& e) { e.state_before = static_cast<BlockState>(99); });
    mutate_evidence("invalid_after_state", [](auto& e) { e.state_after = static_cast<BlockState>(99); });
    mutate_evidence("invalid_event", [](auto& e) { e.event = "bogus_event"; });
    mutate_evidence("invalid_transition", [](auto& e) { e.state_before = BlockState::confirmed; });
    mutate_evidence("canonical_flags", [](auto& e) { e.orphan_status = true; });
    mutate_evidence("matured_flag", [](auto& e) { e.event = "block_matured"; e.state_after = BlockState::matured; });
    mutate_evidence("observation", [](auto& e) { e.observation = static_cast<ReconciliationObservation>(99); });
    {
        RecoveryResult rr = valid_confirmed;
        rr.recovered_evidence[0].candidate_admission_sequence = 99;
        expect_corrupt(rr, "evidence references missing candidate");
    }
    {
        RecoveryResult rr = valid_confirmed;
        rr.recovered_evidence[0].state_after = BlockState::matured;
        expect_corrupt(rr, "evidence final state contradicts candidate lifecycle");
    }
}

void test_post_commit_fresh_authorization(const FixtureData& fixture) {
    CandidateSetup setup(fixture);

    // R3-J: committed-but-unauthorized is an explicit abandonment. When the
    // store is still healthy the abandonment is persisted (with a durable
    // state precondition); after a storage failure nothing further can be
    // written, so the durable row stays submission_attempted and recovery
    // treats it as an uncertain submission (reconciled, never retransmitted).
    auto expect_aborted = [&](ControllerRig& rig, const std::string& why,
                              bool store_healthy = true) {
        check(rig.commands.empty(), why + ": zero commands/permits");
        const auto snaps = rig.controller->snapshots();
        check(snaps.size() == 1 && snaps[0].state == BlockState::submission_not_sent,
              why + ": candidate transitions to submission_not_sent");
        bool lifecycle_not_sent = false;
        for (const auto state : rig.lifecycle_states)
            if (state == BlockState::submission_not_sent) lifecycle_not_sent = true;
        if (store_healthy) {
            check(lifecycle_not_sent, why + ": not_sent abandonment persisted");
        } else {
            check(!lifecycle_not_sent && rig.controller->persistence_failed(),
                  why + ": failed store receives no write; fail-closed latched");
        }
        check(rig.controller->metrics().cumulative.abandoned_after_intention == 1,
              why + ": abandonment exposed");
    };

    // Tip change during commit.
    {
        ControllerRig rig(setup);
        rig.admit();
        rig.schedule_intention();
        FreshChainState moved = setup.chain;
        moved.tip_height += 1;
        moved.top_hash[0] ^= 0x31;
        moved.authority_generation += 1;
        rig.tick(2001, moved);
        rig.intention_completion(true, "");
        expect_aborted(rig, "tip change during commit");
    }
    // Difficulty change during commit.
    {
        ControllerRig rig(setup);
        rig.admit();
        rig.schedule_intention();
        FreshChainState changed = setup.chain;
        changed.next_difficulty = UInt128::from_u64(3);
        rig.tick(2001, changed);
        rig.intention_completion(true, "");
        expect_aborted(rig, "difficulty change during commit");
    }
    // Authority withdrawal during commit (fresh owner state, no tick).
    {
        ControllerRig rig(setup);
        rig.admit();
        rig.schedule_intention();
        FreshChainState withdrawn = setup.chain;
        withdrawn.tip_authorized = false;
        withdrawn.synchronized = false;
        rig.controller->apply_owner_authority(withdrawn, 2001, false);
        rig.intention_completion(true, "");
        expect_aborted(rig, "authority withdrawal during commit");
    }
    // Authority/intention expiration at current owner time.
    {
        ControllerRig rig(setup);
        rig.admit();
        FreshChainState expiring = setup.chain;
        expiring.tip_deadline_ms = 2600;
        rig.tick(2000, expiring);
        check(static_cast<bool>(rig.intention_completion), "expiry intention cb");
        check(rig.commands.empty(), "expiry no command before completion");
        rig.clock = 3000;
        rig.intention_completion(true, "");
        expect_aborted(rig, "authority expiration during commit");
    }
    // Delayed completion past owner deadline.
    {
        ControllerRig rig(setup);
        rig.admit();
        rig.schedule_intention();
        rig.clock = 9000;
        rig.intention_completion(true, "");
        expect_aborted(rig, "delayed completion past deadline");
    }
    // Storage failure after commit (owner failure path).
    {
        ControllerRig rig(setup);
        rig.admit();
        rig.schedule_intention();
        rig.controller->on_persistence_failure("sqlite_io_error", 2001);
        rig.intention_completion(true, "");
        expect_aborted(rig, "storage failure after intention commit", false);
    }
    // Storage health provider failure discovered at completion.
    {
        ControllerRig rig(setup);
        rig.admit();
        rig.schedule_intention();
        rig.storage_ok = false;
        rig.intention_completion(true, "");
        expect_aborted(rig, "storage health check failed after commit", false);
    }
    // Shutdown after commit.
    {
        ControllerRig rig(setup);
        rig.admit();
        rig.schedule_intention();
        rig.controller->begin_shutdown(2001);
        rig.intention_completion(true, "");
        expect_aborted(rig, "shutdown after commit");
    }
    // Successful fresh completion creates exactly one permit/command with the
    // actual transport lifetime; duplicate completion is ignored.
    {
        ControllerRig rig(setup, 777);
        rig.admit();
        rig.schedule_intention();
        check(rig.commands.empty(), "success: none before completion");
        rig.intention_completion(true, "");
        check(rig.commands.size() == 1, "success: exactly one command");
        check(rig.commands[0].kind == SubmissionRpcKind::submit_block &&
                  rig.commands[0].permit.has_value(),
              "success: one-shot permit attached");
        check(rig.commands[0].session_id == 777,
              "success: actual transport session identity used");
        check(rig.commands[0].controller_lifetime ==
                  rig.controller->controller_lifetime(),
              "success: current controller lifetime used");
        rig.intention_completion(true, "");
        check(rig.commands.size() == 1, "duplicate completion ignored");
        rig.tick(2001, setup.chain);
        check(rig.commands.size() == 1, "no duplicate attempt after completion");
    }
    // Restoring into a controller that already holds state is refused and
    // fails closed (R3-I); a completion arriving afterwards never transmits.
    {
        ControllerRig rig(setup);
        rig.admit();
        rig.schedule_intention();
        auto stale_completion = rig.intention_completion;
        RecoveryData rd = build_recovery_data(make_admitted_bundle(setup));
        check(rd.ok(), "restore bundle validates");
        check(!rig.controller->restore_from_recovery(rd, 5000),
              "restore into a non-fresh controller refused");
        check(rig.controller->persistence_failed() && rig.controller->mining_paused(),
              "refused restore fails closed");
        rig.commands.clear();
        stale_completion(true, "");
        check(rig.commands.empty(), "completion after refused restore never transmits");
    }
}

void test_transport_lifetime_and_restart_positive(
    const FixtureData& fixture22, const FixtureData& fixture23) {
    // Reconciliation of a recovered unknown-outcome candidate uses the real
    // transport session and accepts actual RPC responses; old-process
    // acknowledgements are rejected.
    {
        CandidateSetup setup22(fixture22);
        RecoveryResult rr = make_submitted_bundle(setup22);
        RecoveryData rd = build_recovery_data(rr);
        check(rd.ok(), "recovered unknown-outcome data validates");
        ControllerRig rig(setup22, 4242, false);
        // R3-I: a restarted process constructs a fresh controller (fresh
        // lifetime); restore never replaces the lifetime or the gate. The
        // previous process's controller lifetime is the one recorded in the
        // durable intention.
        const std::uint64_t old_lifetime = rr.recovered_intentions[0].controller_lifetime;
        const std::uint64_t constructed_lifetime = rig.controller->controller_lifetime();
        check(rig.controller->restore_from_recovery(rd, 5000), "restore accepted");
        check(rig.controller->controller_lifetime() == constructed_lifetime &&
                  constructed_lifetime != old_lifetime,
              "restored controller keeps its fresh construction lifetime");
        auto snaps = rig.controller->snapshots();
        check(snaps.size() == 1 &&
                  snaps[0].state == BlockState::unknown_outcome,
              "recovered in-flight candidate becomes unknown_outcome");

        const std::uint64_t height = setup22.height;
        const Hash32 candidate_hash = setup22.expected_hash;
        const Hash32 top_hash = candidate_hash;
        rig.clock = 5000;
        rig.tick(5000, setup22.chain);
        check(rig.commands.size() == 1 &&
                  rig.commands[0].kind == SubmissionRpcKind::get_info,
              "recovered candidate issues reconciliation status query");
        check(rig.commands[0].session_id == 4242,
              "reconciliation query uses actual transport lifetime");
        check(rig.commands[0].controller_lifetime ==
                  rig.controller->controller_lifetime(),
              "reconciliation query uses fresh controller lifetime");
        auto query = rig.commands[0];
        auto stale = info_result_for(query, height + 5, top_hash);
        stale.controller_lifetime = old_lifetime;
        rig.controller->on_result(stale, 5001);
        check(rig.controller->snapshots()[0].state ==
                  BlockState::unknown_outcome,
              "old-process controller acknowledgment rejected");
        check(rig.controller->metrics().cumulative.out_of_order_results >= 1,
              "old-process acknowledgment counted out of order");
        rig.controller->on_result(info_result_for(query, height + 5, top_hash),
                                  5002);

        rig.commands.clear();
        rig.tick(5003, setup22.chain);
        check(rig.commands.size() == 1 &&
                  rig.commands[0].kind ==
                      SubmissionRpcKind::get_block_header_by_hash,
              "reconciliation header-by-hash query issued");
        check(rig.commands[0].session_id == 4242,
              "header-by-hash query uses actual transport lifetime");
        auto hash_query = rig.commands[0];
        rig.controller->on_result(
            header_result_for(hash_query, height, candidate_hash,
                              setup22.previous_hash, 4, false),
            5004);

        rig.commands.clear();
        rig.tick(5005, setup22.chain);
        check(rig.commands.size() == 1 &&
                  rig.commands[0].kind ==
                      SubmissionRpcKind::get_block_header_by_height,
              "reconciliation header-by-height query issued");
        auto height_query = rig.commands[0];
        rig.controller->on_result(
            header_result_for(height_query, height, candidate_hash,
                              setup22.previous_hash, 4, false),
            5006);

        rig.commands.clear();
        rig.tick(5007, setup22.chain);
        check(rig.commands.size() == 1 &&
                  rig.commands[0].kind == SubmissionRpcKind::get_info,
              "reconciliation final status query issued");
        auto final_query = rig.commands[0];
        rig.controller->on_result(info_result_for(final_query, height + 5, top_hash),
                                  5008);
        snaps = rig.controller->snapshots();
        check(snaps[0].state == BlockState::confirmed && snaps[0].canonical &&
                  snaps[0].confirmations == 5,
              "actual reconciliation responses reach intended controller and confirm block");
    }

    // Positive full transport round-trip after restart: recovered controller
    // admits and submits a new valid candidate over the real isolated
    // transport/mock RPC, with actual response binding and rejection of an
    // old-process acknowledgment. Recovered previously-unattempted candidate
    // remains non-retransmittable.
    {
        CandidateSetup setup22(fixture22);
        RecoveryData admitted_rd =
            build_recovery_data(make_admitted_bundle(setup22));
        check(admitted_rd.ok(), "admitted recovery bundle validates");

        CandidateSetup setup23(fixture23, 176518, "r2-fixture23");
        auto node = std::make_shared<MockChainRpcNode>(
            make_template_fixture(fixture23));
        MockSwapRpcServer rpc([node](const MockRpcRequest& req) {
            return node->handle(req);
        });
        std::atomic<std::uint64_t> clock{6000};
        auto config = mock_config_for(rpc.port(), setup23.expected_hash,
                                      [&] { return clock.load(); });
        MockSubmissionTransport transport(config);
        std::vector<SubmissionRpcCommand> captured;
        BlockSubmissionController controller(
            *setup23.registry, BlockLifecycleLimits{}, true,
            [&](const SubmissionRpcCommand& command, std::string& error) {
                captured.push_back(command);
                return transport.enqueue(command, error);
            },
            BlockLifecycleLogSink{}, transport.session_id(),
            hash_hex(setup23.expected_hash));
        // The previous process's controller lifetime: any value other than
        // this freshly constructed controller's lifetime.
        const std::uint64_t old_lifetime = controller.controller_lifetime() ^ 0x5a5aull;
        const std::uint64_t constructed_lifetime = controller.controller_lifetime();
        check(controller.restore_from_recovery(admitted_rd, 6000),
              "positive restart: restore accepted");
        check(controller.controller_lifetime() == constructed_lifetime,
              "positive restart: restore keeps the fresh construction lifetime");

        const auto admitted = controller.admit_candidate(
            *setup23.receipt, setup23.built, setup23.chain, 6000,
            std::optional<Hash32>{setup23.expected_hash});
        check(admitted.status == CandidateLedgerStatus::admitted,
              "positive restart: newly admitted valid candidate accepted");
        controller.tick(6000, setup23.chain, true);
        check(captured.size() == 1 &&
                  captured[0].kind == SubmissionRpcKind::submit_block &&
                  captured[0].permit.has_value(),
              "positive restart: fresh candidate command with permit");
        check(captured[0].session_id == transport.session_id(),
              "positive restart: actual transport lifetime binding");
        check(captured[0].controller_lifetime == controller.controller_lifetime(),
              "positive restart: current controller lifetime binding");

        SubmissionRpcResult actual;
        const auto deadline =
            std::chrono::steady_clock::now() + std::chrono::seconds(3);
        while (std::chrono::steady_clock::now() < deadline) {
            std::vector<SubmissionRpcResult> results;
            if (transport.drain_results(results) && !results.empty()) {
                actual = results.front();
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        check(actual.submission_outcome == SubmissionTransportOutcome::accepted &&
                  actual.controller_lifetime == controller.controller_lifetime() &&
                  actual.session_id == transport.session_id(),
              "positive restart: actual transport response reaches controller");
        auto stale = actual;
        stale.controller_lifetime = old_lifetime;
        controller.on_result(stale, 6001);
        bool new_candidate_accepted = false;
        for (const auto& snap : controller.snapshots()) {
            if (snap.block_hash == setup23.expected_hash &&
                snap.state == BlockState::accepted)
                new_candidate_accepted = true;
        }
        check(!new_candidate_accepted,
              "positive restart: old-process acknowledgment rejected");
        controller.on_result(actual, 6002);
        bool accepted = false;
        bool restored_blocked = false;
        for (const auto& snap : controller.snapshots()) {
            if (snap.block_hash == setup23.expected_hash &&
                snap.state == BlockState::accepted)
                accepted = true;
            // R3-J: a recovered candidate with no durable intention re-enters
            // normal eligibility; it is not transmitted here only because it
            // is not the selected approved fixture.
            if (snap.block_hash == setup22.expected_hash &&
                (snap.state == BlockState::admitted ||
                 snap.state == BlockState::awaiting_eligibility) &&
                snap.attempts.empty() && snap.submission_attempts == 0)
                restored_blocked = true;
        }
        check(accepted, "positive restart: current response accepted by controller");
        check(restored_blocked,
              "positive restart: recovered no-intention candidate preserved, eligible, not transmitted");
        check(node->submit_requests() == 1,
              "positive restart: exactly one real mock submission request");
        check(rpc.requests().size() >= 1 &&
                  rpc.requests().back().path == "/mock_submitblock",
              "positive restart: mock submission used isolated route");
    }

    // Real transport reconciliation of a recovered candidate against a mock
    // daemon whose canonical chain contains the block. Responses flow through
    // the actual HTTP/RPC path and the controller confirms the candidate with
    // no duplicate submission request.
    {
        CandidateSetup setup22(fixture22);
        auto node = std::make_shared<MockChainRpcNode>(
            make_template_fixture(fixture22));
        MockRpcRequest seed;
        seed.method = "submitblock";
        seed.id_json = "\"seed\"";
        seed.path = "/mock_submitblock";
        seed.body = "{\"jsonrpc\":\"2.0\",\"id\":\"seed\","
                    "\"method\":\"submitblock\",\"params\":[\"" +
                    encode_hex(setup22.built.value.serialized_block) + "\"]}";
        node->handle(seed);
        check(node->submit_requests() == 1, "reconcile seed submitted once");
        MockSwapRpcServer rpc([node](const MockRpcRequest& req) {
            return node->handle(req);
        });
        std::atomic<std::uint64_t> clock{7000};
        auto config = mock_config_for(rpc.port(), setup22.expected_hash,
                                      [&] { return clock.load(); });
        MockSubmissionTransport transport(config);
        BlockSubmissionController controller(
            *setup22.registry, BlockLifecycleLimits{}, true,
            [&](const SubmissionRpcCommand& command, std::string& error) {
                return transport.enqueue(command, error);
            },
            BlockLifecycleLogSink{}, transport.session_id(),
            hash_hex(setup22.expected_hash));
        RecoveryData rd = build_recovery_data(make_submitted_bundle(setup22));
        check(rd.ok(), "real reconciliation recovery data validates");
        controller.restore_from_recovery(rd, 7000);
        bool confirmed = false;
        std::uint64_t now = 7000;
        const auto deadline =
            std::chrono::steady_clock::now() + std::chrono::seconds(4);
        while (std::chrono::steady_clock::now() < deadline) {
            std::vector<SubmissionRpcResult> results;
            if (transport.drain_results(results)) {
                for (const auto& result : results)
                    controller.on_result(result, now);
            }
            clock.store(now);
            controller.tick(now, setup22.chain, true);
            const auto snaps = controller.snapshots();
            if (!snaps.empty() && snaps[0].state == BlockState::confirmed) {
                confirmed = true;
                break;
            }
            ++now;
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        check(confirmed,
              "real transport reconciliation confirms recovered candidate");
        check(node->submit_requests() == 1,
              "real transport reconciliation does not retransmit block");
        check(node->info_requests() >= 2 &&
                  node->header_by_hash_requests() >= 1 &&
                  node->header_by_height_requests() >= 1,
              "actual reconciliation RPC queries reached mock daemon");
    }
}

void test_saturation_and_storage_failure_boundary(
    const FixtureData& fixture) {
    CandidateSetup setup(fixture);
    // Durable saturation latch is persisted via callback and pauses mining.
    {
        BlockLifecycleLimits limits;
        limits.max_dedup_identities = 0;
        ControllerRig rig(setup, 777, true, limits);
        const auto result = rig.controller->admit_candidate(
            *setup.receipt, setup.built, setup.chain, 2000,
            std::optional<Hash32>{setup.expected_hash});
        check(result.status == CandidateLedgerStatus::dedup_capacity_saturated,
              "saturation capacity rejection");
        check(rig.saturation_calls.size() == 1 &&
                  rig.saturation_calls[0].first &&
                  rig.saturation_calls[0].second ==
                      "dedup_identity_capacity_exhausted",
              "saturation latch persisted via callback");
        rig.tick(2001, setup.chain);
        check(rig.controller->storage_saturated() &&
                  rig.controller->mining_paused(),
              "saturation latch persists; zero hot capacity keeps mining paused");
    }
    // R3-E: the restored durable latch is an operator alarm (metrics/logs)
    // until acknowledged at open; the mining pause itself is dynamic and
    // follows current capacity (AUD-P1-04: no permanent pause).
    {
        RecoveryResult rr = make_admitted_bundle(setup);
        rr.storage_saturated_latch = true;
        rr.storage_saturation_reason = "serialized_block_storage_capacity_exhausted";
        RecoveryData rd = build_recovery_data(rr);
        check(rd.ok() && rd.storage_saturated_latch(),
              "validated recovery carries durable saturation latch");
        ControllerRig rig(setup, 888, false);
        check(rig.controller->restore_from_recovery(rd, 5000), "restore accepted");
        check(rig.controller->storage_saturated() &&
                  rig.controller->metrics().current.storage_saturated == 1,
              "restored saturation latch visible as alarm");
        check(!rig.controller->mining_paused(),
              "restored latch alone does not pause mining (capacity available)");
        rig.tick(5100, setup.chain);
        check(rig.controller->storage_saturated(),
              "restored saturation latch not cleared by ticks");
    }
    // Capacity exhaustion reconstructed from recovered records pauses mining
    // dynamically (hot ledger at its bound).
    {
        RecoveryData rd = build_recovery_data(make_admitted_bundle(setup));
        BlockLifecycleLimits limits;
        limits.max_candidates = 1;
        ControllerRig rig(setup, 888, false, limits);
        check(rig.controller->restore_from_recovery(rd, 5000), "restore accepted");
        check(rig.controller->mining_paused() &&
                  rig.controller->pause_reason() == "hot_ledger_capacity",
              "recovered hot-ledger exhaustion pauses mining dynamically");
    }
    // Storage failure while transport worker is held immediately before
    // transmission: immediate thread-safe revocation yields zero requests.
    {
        auto node = std::make_shared<MockChainRpcNode>(
            make_template_fixture(fixture));
        MockSwapRpcServer rpc([node](const MockRpcRequest& req) {
            return node->handle(req);
        });
        SubmissionBoundaryBarrier barrier(SubmissionBoundary::before_write);
        std::atomic<std::uint64_t> clock{8000};
        auto config = mock_config_for(rpc.port(), setup.expected_hash,
                                      [&] { return clock.load(); });
        config.test_boundary_hook = barrier.hook();
        MockSubmissionTransport transport(config);
        BlockSubmissionController controller(
            *setup.registry, BlockLifecycleLimits{}, true,
            [&](const SubmissionRpcCommand& command, std::string& error) {
                return transport.enqueue(command, error);
            },
            BlockLifecycleLogSink{}, transport.session_id(),
            hash_hex(setup.expected_hash));
        check(controller.admit_candidate(
                  *setup.receipt, setup.built, setup.chain, 8000,
                  std::optional<Hash32>{setup.expected_hash})
                  .status == CandidateLedgerStatus::admitted,
              "boundary failure candidate admitted");
        barrier.arm();
        controller.tick(8000, setup.chain, true);
        check(barrier.wait_reached(3000),
              "transport worker held immediately before write");
        check(node->submit_requests() == 0,
              "no request before transmission boundary release");
        controller.on_persistence_failure_threadsafe("storage_failure_at_boundary");
        barrier.release();
        std::this_thread::sleep_for(std::chrono::milliseconds(120));
        check(node->submit_requests() == 0,
              "storage failure before write yields zero mock submissions");
        bool submit_request = false;
        for (const auto& req : rpc.requests())
            if (req.path == "/mock_submitblock" ||
                req.method == "submitblock")
                submit_request = true;
        check(!submit_request,
              "storage failure before write yields zero mock submit requests");
        controller.tick(8001, setup.chain, true);
        check(controller.persistence_failed() && controller.mining_paused(),
              "owner loop observes async storage failure and pauses mining");
    }
}

ServerConfig r2_server_config(const Hash32& expected_hash,
                              std::uint16_t rpc_port,
                              const std::string& db_path) {
    ServerConfig config;
    config.mock_mode = true;
    config.mock_rpc_host = "127.0.0.1";
    config.mock_rpc_port = rpc_port;
    config.mock_rpc_wallet_address = "mock-wallet-address";
    config.mock_submit_blocks = true; // persistent (below): no volatile flag
    config.mock_submission_expected_block_hash = hash_hex(expected_hash);
    config.nonce_epoch = 0; // floor for a fresh database (historical fixture namespace)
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
    config.persistence_enabled = true;
    config.persistence_database_path = db_path;
    config.persistence_wal_mode = true;
    config.persistence_synchronous_full = true;
    config.persistence_integrity_check_on_open = true;
    return config;
}

std::string correlated_line_r2(TcpClient& client, const std::string& id) {
    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::seconds(4);
    while (std::chrono::steady_clock::now() < deadline) {
        const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(
            deadline - std::chrono::steady_clock::now()).count();
        if (remaining <= 0) break;
        auto read = client.read_line(static_cast<int>(remaining));
        if (!read.got) break;
        JsonDoc doc(read.line);
        if (jstring(doc.root(), "id") == std::optional<std::string>{id})
            return read.line;
        if (jstring(doc.root(), "id") == std::optional<std::string>{"Stratum"})
            continue;
    }
    throw std::runtime_error("timeout waiting for response: " + id);
}

struct R2ServerRig {
    ServerConfig config;
    ServerTestHooks hooks;
    std::unique_ptr<Server> server;
    std::thread thread;
    std::uint16_t port = 0;
    std::mutex log_mutex;
    std::vector<std::string> logs;

    R2ServerRig(ServerConfig cfg, ServerTestHooks h)
        : config(std::move(cfg)), hooks(std::move(h)) {}

    ~R2ServerRig() { stop(); }

    void start() {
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
        bridge.max_pending_template_bytes = config.max_pending_template_bytes;
        auto source = std::make_unique<DaemonTemplateSource>(bridge);
        auto sink = std::make_unique<MockCandidateSink>(
            config.max_candidate_sink_capacity);
        server = std::make_unique<Server>(
            config, std::move(source), std::move(sink),
            [this](LogLevel, std::string_view line) {
                std::lock_guard<std::mutex> lock(log_mutex);
                logs.emplace_back(line);
            },
            ServerMonotonicClock{}, hooks);
        std::string error;
        if (!server->start(error))
            throw std::runtime_error("r2 server start failed: " + error);
        port = server->bound_port();
        thread = std::thread([this] { server->run(); });
    }

    void stop() {
        if (server) server->request_stop();
        if (thread.joinable()) thread.join();
        server.reset();
    }

    bool wait_log(std::string_view needle, int timeout_ms = 5000) {
        const auto deadline = std::chrono::steady_clock::now() +
                              std::chrono::milliseconds(timeout_ms);
        while (std::chrono::steady_clock::now() < deadline) {
            {
                std::lock_guard<std::mutex> lock(log_mutex);
                for (const auto& line : logs)
                    if (line.find(needle) != std::string::npos) return true;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        return false;
    }

    void drive_fixture_submission(const FixtureData& fx) {
        TcpClient client;
        if (!client.connect(port, 1500))
            throw std::runtime_error("r2 server connect failed");
        client.send_all(login_request("l1", "r2-restart.1"));
        JsonDoc login(correlated_line_r2(client, "l1"));
        if (jstring(login.root(), "result") != std::optional<std::string>{"ok"})
            throw std::runtime_error("r2 restart login failed");
        std::string job_id_json;
        std::uint64_t height = 0;
        const auto deadline = std::chrono::steady_clock::now() +
                              std::chrono::seconds(4);
        int idx = 0;
        while (std::chrono::steady_clock::now() < deadline) {
            const std::string id = "j" + std::to_string(++idx);
            client.send_all(job_request(id));
            JsonDoc doc(correlated_line_r2(client, id));
            auto* result = jfield(doc.root(), "result");
            auto* id_field = jfield(result, "job_id");
            if (!result || !id_field) continue;
            if (yyjson_is_str(id_field)) {
                job_id_json = "\"";
                job_id_json.append(yyjson_get_str(id_field), yyjson_get_len(id_field));
                job_id_json += "\"";
            } else {
                job_id_json.assign(yyjson_get_raw(id_field), yyjson_get_len(id_field));
            }
            const auto parsed_height = juint(result, "height");
            if (parsed_height) height = *parsed_height;
            break;
        }
        if (job_id_json.empty()) throw std::runtime_error("r2 restart no job");
        client.send_all(submit_request("s1", height, job_id_json,
                                       fx.nonce, fx.proof));
        const std::string submit_line = correlated_line_r2(client, "s1");
        JsonDoc submit(submit_line);
        if (jstring(submit.root(), "result") != std::optional<std::string>{"ok"})
            throw std::runtime_error("r2 restart submit rejected: " + submit_line);
    }
};

void test_full_server_restart_positive_submission(const FixtureData& fixture22,
                                                  const FixtureData& fixture23) {
    const std::string db_path =
        (std::filesystem::temp_directory_path() /
         "mp006_r2_server_restart_positive.db").string();
    std::error_code ec;
    std::filesystem::remove(db_path, ec);
    std::filesystem::remove(db_path + "-wal", ec);
    std::filesystem::remove(db_path + "-shm", ec);
    {
        auto node22 = std::make_shared<MockChainRpcNode>(
            make_template_fixture(fixture22));
        MockSwapRpcServer rpc22([node22](const MockRpcRequest& req) {
            return node22->handle(req);
        });
        const Hash32 hash22 = compute_canonical_block_hash(fixture22.hashing_blob);
        R2ServerRig first(r2_server_config(hash22, rpc22.port(), db_path),
                          ServerTestHooks{});
        first.start();
        check(first.wait_log("template_published"), "server restart: first template");
        first.drive_fixture_submission(fixture22);
        check(wait_for_test([&] { return node22->submit_requests() == 1; }, 4000),
              "server restart: first candidate submitted once");
        check(first.wait_log("daemon_accepted"), "server restart: first accepted");
        first.stop();
        check(node22->submit_requests() == 1, "server restart: first ledger one");
    }
    {
        auto node23 = std::make_shared<MockChainRpcNode>(
            make_template_fixture(fixture23));
        MockSwapRpcServer rpc23([node23](const MockRpcRequest& req) {
            return node23->handle(req);
        });
        const Hash32 hash23 = compute_canonical_block_hash(fixture23.hashing_blob);
        ServerTestHooks hooks;
        hooks.recovered_nonce_allocator_override = [] {
            return std::optional<std::pair<std::uint32_t, std::uint32_t>>{
                std::pair<std::uint32_t, std::uint32_t>{0, 176518}};
        };
        R2ServerRig second(r2_server_config(hash23, rpc23.port(), db_path), hooks);
        second.start();
        check(second.wait_log("controller_restored"),
              "server restart: recovered controller restored from persisted data");
        check(second.wait_log("template_published"),
              "server restart: second template published");
        second.drive_fixture_submission(fixture23);
        check(wait_for_test([&] { return node23->submit_requests() == 1; }, 4000),
              "server restart: newly admitted candidate submitted once after restart");
        check(second.wait_log("daemon_accepted"),
              "server restart: actual transport response reached recovered controller");
        const auto snaps = second.server->block_candidate_snapshots();
        bool old_preserved = false;
        bool new_accepted = false;
        for (const auto& snap : snaps) {
            const Hash32 h22 = compute_canonical_block_hash(fixture22.hashing_blob);
            if (snap.block_hash == h22) old_preserved = true;
            if (snap.block_hash != hash23) continue;
            // `accepted` is a transient state: acceptance schedules an
            // immediate reconcile (next_reconcile_ms = now) and the running
            // server legitimately advances the candidate to `confirmed`
            // before this thread takes its snapshot. Asserting
            // state == accepted therefore raced the server. The stable fact
            // is the recorded transport evidence: exactly one attempt whose
            // outcome was accepted with a received response. `confirmed`
            // alone is not sufficient (it is also reachable from
            // unknown_outcome), so the evidence is required as well as a
            // state at or beyond acceptance on the accepted path.
            std::size_t accepted_attempts = 0;
            for (const auto& attempt : snap.attempts)
                if (attempt.outcome == SubmissionTransportOutcome::accepted &&
                    attempt.response_received)
                    ++accepted_attempts;
            const bool state_at_or_after_acceptance =
                snap.state == BlockState::accepted ||
                snap.state == BlockState::confirmed ||
                snap.state == BlockState::matured;
            if (state_at_or_after_acceptance && accepted_attempts == 1 &&
                snap.attempts.size() == 1 && snap.submission_attempts == 1)
                new_accepted = true;
        }
        check(old_preserved, "server restart: recovered candidate identity preserved");
        check(new_accepted, "server restart: new candidate accepted over real transport");
        check(node23->submit_requests() == 1,
              "server restart: exactly one new mock submission request");
        second.stop();
    }
    std::filesystem::remove(db_path, ec);
    std::filesystem::remove(db_path + "-wal", ec);
    std::filesystem::remove(db_path + "-shm", ec);
}

void test_atomic_lifecycle_evidence_callbacks(const FixtureData& fixture) {
    CandidateSetup setup(fixture);
    ControllerRig rig(setup);
    rig.admit();
    rig.schedule_intention();
    rig.intention_completion(true, "");
    check(rig.commands.size() == 1, "atomic evidence: command scheduled");
    const auto cmd = rig.commands[0];
    rig.controller->on_result(accepted_result_for(cmd), 2001);
    check(rig.outcomes.size() == 1 &&
              rig.outcomes[0].state == BlockState::accepted &&
              rig.outcomes[0].evidence.outcome ==
                  SubmissionTransportOutcome::accepted,
          "accepted outcome commits evidence with matching lifecycle state");
    bool lifecycle_accepted = false;
    for (const auto state : rig.lifecycle_states)
        if (state == BlockState::accepted) lifecycle_accepted = true;
    check(!lifecycle_accepted,
          "accepted outcome does not emit separate non-atomic lifecycle write");

    // Confirm via reconciliation; chain evidence and lifecycle state are one
    // callback transaction.
    const std::uint64_t height = setup.height;
    const Hash32 hash = setup.expected_hash;
    const Hash32 top_hash = hash;
    rig.commands.clear();
    rig.tick(2002, setup.chain);
    check(rig.commands.size() == 1 &&
              rig.commands[0].kind == SubmissionRpcKind::get_info,
          "atomic evidence: status query");
    rig.controller->on_result(info_result_for(rig.commands[0], height + 5, top_hash), 2003);
    rig.commands.clear(); rig.tick(2004, setup.chain);
    check(rig.commands.size() == 1 &&
              rig.commands[0].kind ==
                  SubmissionRpcKind::get_block_header_by_hash,
          "atomic evidence: hash query");
    rig.controller->on_result(header_result_for(rig.commands[0], height, hash,
                                                setup.previous_hash, 4, false), 2005);
    rig.commands.clear(); rig.tick(2006, setup.chain);
    check(rig.commands.size() == 1 &&
              rig.commands[0].kind ==
                  SubmissionRpcKind::get_block_header_by_height,
          "atomic evidence: height query");
    rig.controller->on_result(header_result_for(rig.commands[0], height, hash,
                                                setup.previous_hash, 4, false), 2007);
    rig.commands.clear(); rig.tick(2008, setup.chain);
    check(rig.commands.size() == 1 &&
              rig.commands[0].kind == SubmissionRpcKind::get_info,
          "atomic evidence: final status query");
    rig.controller->on_result(info_result_for(rig.commands[0], height + 5, top_hash), 2009);
    check(!rig.evidence_calls.empty() &&
              rig.evidence_calls.back().state == BlockState::confirmed &&
              rig.evidence_calls.back().evidence.state_after ==
                  BlockState::confirmed &&
              rig.evidence_calls.back().canonical,
          "chain evidence commits with matching lifecycle state/canonical flags");
    bool lifecycle_confirmed = false;
    for (const auto state : rig.lifecycle_states)
        if (state == BlockState::confirmed || state == BlockState::matured)
            lifecycle_confirmed = true;
    check(!lifecycle_confirmed,
          "chain transition does not emit separate non-atomic lifecycle write");
}

} // namespace

// MP-REL-002R1 (A4): a durable candidate persisted while blocked on an
// eligibility failure is recovered, shown as an immediate pending (or genuine)
// gauge, re-evaluated exactly once after restart, then kept deduplicated and
// still submitted (never lost, never duplicated) once its parent is eligible.
void test_failed_candidate_recovery(const FixtureData& fixture) {
    CandidateSetup setup(fixture);
    FreshChainState stale = setup.chain;
    stale.tip_height = setup.height + 1;
    stale.top_hash.fill(0x11);

    {
        RecoveryResult rr = make_admitted_bundle(setup);
        rr.recovered_candidates[0].lifecycle_state = BlockState::awaiting_eligibility;
        rr.recovered_candidates[0].eligibility_failed = true;
        rr.recovered_candidates[0].last_eligibility_failure = "incompatible_parent";
        RecoveryData rd = build_recovery_data(rr);
        check(rd.ok(), "failed-candidate recovery data validates");
        ControllerRig rig(setup, 888, true);
        check(rig.controller->restore_from_recovery(rd, 5000), "failed restore accepted");
        auto metrics = rig.controller->metrics();
        check(metrics.current.current_eligibility_failures == 1 &&
                  metrics.current.genuine_eligibility_failures == 0,
              "restored failed candidate is a pending deferral gauge");
        check(metrics.cumulative.eligibility_failures == 0 &&
                  metrics.cumulative.eligibility_evaluations == 0,
              "restore does not count a failure episode");

        // First tick: re-evaluated exactly once (context is not yet known).
        rig.tick(5001, stale);
        metrics = rig.controller->metrics();
        check(metrics.cumulative.eligibility_evaluations == 1 &&
                  metrics.cumulative.eligibility_failures == 1,
              "restart re-evaluates once and counts one episode");
        check(!rig.intention_completion && rig.commands.empty(),
              "recovered ineligible candidate is not submitted");
        // Unchanged-tip refreshes and repeated polls do not re-evaluate.
        FreshChainState refreshed = stale;
        for (std::uint64_t i = 1; i <= 4; ++i) {
            refreshed.daemon_generation = stale.daemon_generation + i;
            refreshed.tip_deadline_ms = stale.tip_deadline_ms + i;
            rig.tick(5001 + 100 * i, refreshed);
        }
        metrics = rig.controller->metrics();
        check(metrics.cumulative.eligibility_evaluations == 1 &&
                  metrics.cumulative.eligibility_failures == 1,
              "no re-evaluation or episode growth after the first restart pass");
        check(rig.controller->snapshots().size() == 1 &&
                  rig.controller->snapshots()[0].eligibility_failed,
              "recovered candidate retained while ineligible");

        // Parent becomes eligible again: exactly one durable intention, then
        // exactly one submission.
        rig.tick(5600, setup.chain);
        check(static_cast<bool>(rig.intention_completion),
              "recovered candidate receives its first intention");
        rig.intention_completion(true, "");
        check(rig.commands.size() == 1 &&
                  rig.commands[0].kind == SubmissionRpcKind::submit_block,
              "recovered candidate submitted once after recovery");
        rig.tick(5700, setup.chain);
        check(rig.commands.size() == 1, "no duplicate submission after recovery");
        check(rig.controller->metrics().current.current_eligibility_failures == 0,
              "gauge clears once the recovered candidate is eligible");
    }
    // A persisted genuine (non-deferral) reason is red immediately.
    {
        RecoveryResult rr = make_admitted_bundle(setup);
        rr.recovered_candidates[0].lifecycle_state = BlockState::awaiting_eligibility;
        rr.recovered_candidates[0].eligibility_failed = true;
        rr.recovered_candidates[0].last_eligibility_failure =
            "approved_fixture_height_mismatch";
        RecoveryData rd = build_recovery_data(rr);
        check(rd.ok(), "genuine failed-candidate recovery data validates");
        ControllerRig rig(setup, 888, true);
        check(rig.controller->restore_from_recovery(rd, 5000), "genuine restore accepted");
        const auto metrics = rig.controller->metrics();
        check(metrics.current.current_eligibility_failures == 1 &&
                  metrics.current.genuine_eligibility_failures == 1,
              "restored genuine reason is a genuine gauge");
    }
}

int main(int argc, char** argv) {
    try {
        if (argc < 5) throw std::runtime_error("expected two fixture txt/block pairs");
        const auto fixture22 = load_fixture(argv[1], argv[2]);
        const auto fixture23 = load_fixture(argv[3], argv[4]);
        test_recovery_validation_corruptions(fixture22);
        test_post_commit_fresh_authorization(fixture22);
        test_transport_lifetime_and_restart_positive(fixture22, fixture23);
        test_saturation_and_storage_failure_boundary(fixture22);
        test_atomic_lifecycle_evidence_callbacks(fixture22);
        test_full_server_restart_positive_submission(fixture22, fixture23);
        test_failed_candidate_recovery(fixture22);
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
    std::cout << "mp006-r2: " << checks << " checks passed\n";
    return 0;
}
