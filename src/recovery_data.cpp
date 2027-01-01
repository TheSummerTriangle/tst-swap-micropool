// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Swap MicroPool contributors
//
// MP-006-R3 trusted recovery factory. Every persisted record is untrusted
// input. Only RecoveryValidator::validate can construct the sealed recovery
// representation (RecoveryData / RecoveredCandidate /
// RecoveredArchivedCandidate) and, besides CandidateAdmissionGate, an
// AdmittedCandidate.
#include "tst/micropool/recovery_data.hpp"

#include "tst/micropool/block_submission.hpp"
#include "tst/micropool/block_template.hpp"
#include "tst/micropool/chain_rules.hpp"
#include "tst/micropool/candidate_admission.hpp"
#include "tst/micropool/jobs.hpp"
#include "tst/micropool/persistence.hpp"
#include "tst/micropool/verification.hpp"

#include <algorithm>
#include <array>
#include <limits>
#include <map>
#include <set>
#include <utility>

namespace tst::micropool {

RecoveryData::RecoveryData(RecoveryData&& other) noexcept
    : ok_(other.ok_),
      status_(other.status_),
      error_(std::move(other.error_)),
      candidates_(std::move(other.candidates_)),
      archived_(std::move(other.archived_)),
      archived_totals_(other.archived_totals_),
      nonce_epoch_(other.nonce_epoch_),
      storage_saturated_latch_(other.storage_saturated_latch_),
      storage_saturation_reason_(std::move(other.storage_saturation_reason_)),
      recovery_duration_ms_(other.recovery_duration_ms_),
      max_admission_sequence_(other.max_admission_sequence_),
      lifetime_seq_(other.lifetime_seq_) {
    other.ok_ = false;
    other.status_ = RecoveryStatus::database_corrupt;
    other.candidates_.clear();
    other.archived_.clear();
}

RecoveryData& RecoveryData::operator=(RecoveryData&& other) noexcept {
    if (this != &other) {
        ok_ = other.ok_;
        status_ = other.status_;
        error_ = std::move(other.error_);
        candidates_ = std::move(other.candidates_);
        archived_ = std::move(other.archived_);
        archived_totals_ = other.archived_totals_;
        nonce_epoch_ = other.nonce_epoch_;
        storage_saturated_latch_ = other.storage_saturated_latch_;
        storage_saturation_reason_ = std::move(other.storage_saturation_reason_);
        recovery_duration_ms_ = other.recovery_duration_ms_;
        max_admission_sequence_ = other.max_admission_sequence_;
        lifetime_seq_ = other.lifetime_seq_;
        other.ok_ = false;
        other.status_ = RecoveryStatus::database_corrupt;
        other.candidates_.clear();
        other.archived_.clear();
    }
    return *this;
}

namespace {

bool valid_identity_text(std::string_view text, std::size_t limit) {
    if (text.empty() || text.size() > limit) return false;
    for (const char raw : text) {
        const auto c = static_cast<unsigned char>(raw);
        if (c < 0x20 || c == 0x7f) return false;
    }
    return true;
}

bool same_bytes(const Bytes& a, const Bytes& b) noexcept {
    return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin());
}

bool valid_block_state(BlockState state) noexcept {
    const int raw = static_cast<int>(state);
    return raw >= static_cast<int>(BlockState::discovered) &&
           raw <= static_cast<int>(BlockState::matured);
}

bool valid_parent_class(int raw) noexcept {
    return raw >= static_cast<int>(CandidateParentClass::unknown_parent) &&
           raw <= static_cast<int>(CandidateParentClass::incompatible_parent);
}

bool valid_outcome(SubmissionTransportOutcome outcome) noexcept {
    const int raw = static_cast<int>(outcome);
    return raw >= static_cast<int>(SubmissionTransportOutcome::not_submitted) &&
           raw <= static_cast<int>(SubmissionTransportOutcome::unknown);
}

bool valid_observation(ReconciliationObservation observation) noexcept {
    const int raw = static_cast<int>(observation);
    return raw >= static_cast<int>(ReconciliationObservation::none) &&
           raw <= static_cast<int>(ReconciliationObservation::canonical_replaced);
}

bool state_is_chain(BlockState s) noexcept {
    return s == BlockState::confirmed || s == BlockState::matured ||
           s == BlockState::orphaned;
}

bool state_impossible_durable(BlockState s) noexcept {
    return s == BlockState::discovered || s == BlockState::locally_verified ||
           s == BlockState::constructed || s == BlockState::pending_durable_admission ||
           s == BlockState::submission_pending;
}

std::uint32_t nonce8_epoch(std::uint64_t nonce8) noexcept {
    return static_cast<std::uint32_t>(nonce8 >> 32);
}

struct ValidationContext {
    std::string error;
    bool failed = false;
    void fail(std::string message) {
        if (!failed) {
            failed = true;
            error = std::move(message);
        }
    }
};

} // namespace

// ---------------------------------------------------------------------------
// Shared write-path / recovery rules
// ---------------------------------------------------------------------------

bool chain_evidence_transition_valid(std::string_view event, BlockState before,
                                     BlockState after) noexcept {
    if (!valid_block_state(before) || !valid_block_state(after)) return false;
    if (event == "block_confirmed")
        return (before == BlockState::accepted || before == BlockState::unknown_outcome) &&
               after == BlockState::confirmed;
    if (event == "block_matured")
        return before == BlockState::confirmed && after == BlockState::matured;
    if (event == "block_maturity_revoked")
        return before == BlockState::matured && after == BlockState::confirmed;
    if (event == "block_reorganized_out")
        return (before == BlockState::accepted || before == BlockState::unknown_outcome ||
                before == BlockState::confirmed || before == BlockState::matured) &&
               after == BlockState::orphaned;
    if (event == "block_canonical_restored")
        return (before == BlockState::orphaned || before == BlockState::rejected ||
                before == BlockState::submission_not_sent) &&
               after == BlockState::confirmed;
    return false;
}

std::string check_chain_evidence_record(const PersistedChainEvidence& e,
                                        const Hash32& candidate_hash,
                                        std::uint64_t candidate_height,
                                        std::uint64_t unlock_time) {
    if (!valid_block_state(e.state_before) || !valid_block_state(e.state_after) ||
        !valid_observation(e.observation))
        return "invalid enum field value";
    if (e.event.empty() || e.event.size() > 128) return "invalid event name";
    if (e.candidate_hash != candidate_hash || e.candidate_height != candidate_height ||
        e.unlock_time != unlock_time)
        return "candidate identity/height/unlock relation mismatch";
    if (!chain_evidence_transition_valid(e.event, e.state_before, e.state_after))
        return "invalid lifecycle event/state transition";
    if (e.event == "block_confirmed" || e.event == "block_matured" ||
        e.event == "block_maturity_revoked" || e.event == "block_canonical_restored") {
        if (!e.canonical || e.orphan_status) return "canonical transition has contradictory flags";
    }
    if (e.event == "block_matured" && !e.matured) return "block_matured evidence not marked matured";
    if (e.event == "block_maturity_revoked" && e.matured)
        return "maturity revocation evidence marked matured";
    if (e.event == "block_reorganized_out" && e.canonical)
        return "reorganization-out evidence marked canonical";
    if (e.observation == ReconciliationObservation::canonical_replaced) {
        if (e.event != "block_reorganized_out")
            return "canonical-replacement evidence event is not reorganization-out";
        if (e.orphan_status)
            return "canonical-replacement evidence marked orphan_status";
        if (e.replacement_hash == Hash32{} || e.replacement_hash == e.candidate_hash)
            return "canonical-replacement evidence lacks a distinct replacement block identity";
        if (e.chain_height <= e.candidate_height ||
            e.depth > std::numeric_limits<std::uint64_t>::max() - e.candidate_height - 1 ||
            e.depth + e.candidate_height + 1 != e.chain_height)
            return "canonical-replacement depth/height/chain-height relation invalid";
    } else if (e.replacement_hash != Hash32{}) {
        return "replacement block identity present on non-replacement evidence";
    }
    if (e.canonical) {
        if (e.chain_height <= e.candidate_height ||
            e.confirmations != e.chain_height - e.candidate_height)
            return "canonical confirmation count inconsistent with chain height";
        if (e.depth + e.candidate_height + 1 != e.chain_height)
            return "canonical depth/height/chain-height relation invalid";
    } else if (e.confirmations != 0) {
        return "non-canonical evidence has confirmations";
    }
    return {};
}

std::string check_attempt_record(const PersistedSubmissionAttempt& a,
                                 std::uint64_t intention_controller_lifetime,
                                 std::uint64_t intention_transport_lifetime) {
    if (a.attempt_generation == 0) return "zero attempt generation";
    if (!valid_outcome(a.outcome)) return "invalid transport outcome";
    if (a.controller_lifetime != intention_controller_lifetime ||
        a.transport_lifetime != intention_transport_lifetime)
        return "transport/controller lifetime contradicts durable intention";
    if (a.outcome == SubmissionTransportOutcome::accepted ||
        a.outcome == SubmissionTransportOutcome::rejected) {
        if (!a.response_received || !a.transmission_started || a.finished_ms == 0)
            return "finalized authoritative outcome lacks transport evidence";
    }
    if (a.outcome == SubmissionTransportOutcome::not_submitted &&
        (a.request_fully_sent || a.response_received || a.transmission_started ||
         a.request_bytes_sent != 0))
        return "not_submitted outcome has contradictory transmission flags";
    if ((a.request_fully_sent || a.request_bytes_sent != 0 || a.response_received) &&
        !a.transmission_started)
        return "transmitted bytes recorded without transmission_started";
    if (a.status.size() > 4096 || a.detail.size() > 16384) return "attempt text exceeds bound";
    // Monotonic timestamps are compared only inside one known clock domain
    // (the same nonzero process lifetime). Legacy rows (lifetime 0) may mix
    // domains (MP-006-R2 recorded admission time as attempt start) and are
    // informational only.
    if (a.lifetime != 0 && a.started_ms != 0 && a.finished_ms != 0 &&
        a.finished_ms < a.started_ms)
        return "finished_ms before started_ms within one clock domain";
    return {};
}

std::string check_candidate_state_facts(const CandidateStateFacts& f) {
    if (!valid_block_state(f.state)) return "invalid lifecycle state";
    if (state_impossible_durable(f.state))
        return "impossible persisted lifecycle state " + std::string(describe(f.state));
    if (f.matured != (f.state == BlockState::matured))
        return "matured flag contradicts lifecycle state";
    if (f.state == BlockState::confirmed || f.state == BlockState::matured) {
        if (!f.canonical || f.confirmations == 0)
            return "confirmed/matured canonical confirmation identity invalid";
    } else if (f.canonical || f.confirmations != 0) {
        return "non-confirmed candidate has contradictory canonical/confirmation flags";
    }
    if (f.has_intention ? f.submission_attempts != 1 : f.submission_attempts != 0)
        return "durable intention contradicts persisted submission_attempts counter";
    if (f.attempt_count > 1) return "more than one durable attempt for one canonical identity";
    if (f.attempt_count != 0 && !f.has_intention) return "attempt without durable intention";
    if (f.evidence_count != 0) {
        if (!state_is_chain(f.state)) return "chain evidence exists for non-chain lifecycle state";
        if (f.first_evidence_before != BlockState::accepted &&
            f.first_evidence_before != BlockState::unknown_outcome &&
            f.first_evidence_before != BlockState::rejected &&
            f.first_evidence_before != BlockState::submission_not_sent)
            return "first chain evidence starts from invalid state";
    }
    if (state_is_chain(f.state) && !f.has_intention)
        return "chain lifecycle state lacks durable submission intention";
    switch (f.state) {
    case BlockState::admitted:
    case BlockState::awaiting_eligibility:
        if (f.any_accepted || f.any_rejected || f.any_unknown)
            return "lifecycle contradicts submission attempt outcome";
        if (f.has_intention) return "pre-submission lifecycle contradicts durable intention";
        break;
    case BlockState::submission_not_sent:
        if (f.any_accepted || f.any_rejected || f.any_unknown)
            return "lifecycle contradicts submission attempt outcome";
        if (f.attempt_count != 0 && !f.any_not_submitted)
            return "submission_not_sent contradicts attempt evidence";
        break;
    case BlockState::submission_attempted:
        if (!f.has_intention) return "submission_attempted lacks durable intention";
        break;
    case BlockState::accepted:
        if (!f.any_accepted || !f.has_intention)
            return "accepted lifecycle lacks matching accepted attempt";
        break;
    case BlockState::rejected:
        if (!f.any_rejected || !f.has_intention)
            return "rejected lifecycle lacks matching rejected attempt";
        break;
    case BlockState::unknown_outcome:
        if (!f.has_intention) return "unknown_outcome lacks durable intention";
        if (f.attempt_count != 0 && !f.any_unknown)
            return "unknown_outcome contradicts finalized attempt outcome";
        break;
    case BlockState::confirmed:
    case BlockState::matured:
    case BlockState::orphaned:
        if (f.evidence_count == 0) return "chain lifecycle state lacks persisted evidence";
        if (f.last_evidence_after != f.state)
            return "chain lifecycle state contradicts final evidence transition";
        if (f.state != BlockState::orphaned && !f.last_evidence_canonical)
            return "final chain evidence not canonical";
        break;
    default:
        break;
    }
    if (f.archived) {
        const bool chain_or_terminal =
            f.state == BlockState::matured || f.state == BlockState::orphaned ||
            f.state == BlockState::rejected || f.state == BlockState::submission_not_sent ||
            f.state == BlockState::confirmed;
        const bool abandoned =
            f.state == BlockState::admitted || f.state == BlockState::awaiting_eligibility;
        if (f.has_intention ? !chain_or_terminal : !abandoned)
            return "archived candidate is in an unresolved or non-archivable state " +
                   std::string(describe(f.state));
    }
    return {};
}

// ---------------------------------------------------------------------------
// RecoveryValidator
// ---------------------------------------------------------------------------

RecoveryData RecoveryValidator::validate(const RecoveryResult& recovery) {
    RecoveryData data;
    data.status_ = recovery.status;
    data.error_ = recovery.error;
    data.nonce_epoch_ = recovery.nonce_epoch;
    data.recovery_duration_ms_ = recovery.recovery_duration_ms;
    data.storage_saturated_latch_ = recovery.storage_saturated_latch;
    data.storage_saturation_reason_ = recovery.storage_saturation_reason;
    data.max_admission_sequence_ = recovery.max_admission_sequence;
    data.lifetime_seq_ = recovery.lifetime_seq;
    data.ok_ = false;

    // Fatal statuses are propagated without inventing state.
    if (recovery_status_is_fatal(recovery.status)) return data;

    auto failure = [&](const std::string& message) {
        RecoveryData f;
        f.status_ = RecoveryStatus::database_corrupt;
        f.error_ = message.empty() ? std::string("recovery validation failed") : message;
        f.nonce_epoch_ = recovery.nonce_epoch;
        f.recovery_duration_ms_ = recovery.recovery_duration_ms;
        f.ok_ = false;
        return f;
    };

    ValidationContext ctx;

    // Nonce namespace: the new reservation must lie strictly above every
    // persisted candidate epoch, and every candidate must be covered by the
    // previously persisted reservation.
    const bool have_previous = recovery.previous_nonce_epoch.has_value();
    const bool any_rows = !recovery.recovered_candidates.empty() ||
                          !recovery.archived_candidates.empty();
    if (any_rows && !have_previous)
        return failure("persisted candidates exist without a persisted nonce reservation");
    if (recovery.nonce_epoch.epoch > MAX_PERSISTENT_NONCE_EPOCH)
        return failure("new nonce reservation outside the persistent namespace");
    if (have_previous && recovery.nonce_epoch.epoch <= recovery.previous_nonce_epoch->epoch)
        return failure("new nonce reservation does not advance the persisted namespace");
    if (recovery.nonce_epoch.next_sequence == 0)
        return failure("new nonce reservation has first sequence 0");
    auto epoch_ok = [&](std::uint64_t nonce8) {
        const std::uint32_t epoch = nonce8_epoch(nonce8);
        if (epoch >= recovery.nonce_epoch.epoch) return false;
        if (have_previous && epoch > recovery.previous_nonce_epoch->epoch) return false;
        return true;
    };

    // Templates.
    std::map<Hash32, std::shared_ptr<const TemplateSnapshot>> templates;
    for (const auto& pt : recovery.recovered_templates) {
        if (!valid_identity_text(pt.template_id, 128)) { ctx.fail("template record has invalid template_id"); break; }
        if (templates.count(pt.content_digest) != 0) {
            ctx.fail("duplicate persisted template content_digest for template_id=" + pt.template_id);
            break;
        }
        if (pt.network_difficulty.is_zero()) { ctx.fail("template " + pt.template_id + " has zero network difficulty"); break; }
        if (pt.pre_pow_prefix.empty() || pt.pre_pow_prefix.size() > max_pre_pow_prefix_bytes) {
            ctx.fail("template " + pt.template_id + " has invalid pre_pow_prefix size");
            break;
        }
        if (pt.original_blob.empty() || pt.original_blob.size() > max_block_template_bytes) {
            ctx.fail("template " + pt.template_id + " has invalid or unbounded original block template bytes");
            break;
        }
        if (pt.hashing_blob.empty() || pt.hashing_blob.size() > max_pre_pow_bytes) {
            ctx.fail("template " + pt.template_id + " has invalid hashing blob");
            break;
        }
        if (pt.header.major_version != 11) { ctx.fail("template " + pt.template_id + " has unsupported header major version"); break; }
        bool bad_edge = false;
        for (const auto edge : pt.header.proof) bad_edge = bad_edge || edge > swap_edge_mask;
        if (bad_edge) { ctx.fail("template " + pt.template_id + " has out-of-range proof edge"); break; }
        TemplateMetadata metadata;
        metadata.height = pt.height;
        metadata.previous_hash = pt.previous_hash;
        metadata.network_difficulty = pt.network_difficulty;
        auto admitted = admit_block_template(pt.template_id, pt.original_blob, pt.hashing_blob, metadata);
        if (!admitted || !admitted.snapshot) {
            ctx.fail("template " + pt.template_id + " failed independent template admission: " +
                     std::string(describe(admitted.error)));
            break;
        }
        const auto& snapshot = *admitted.snapshot;
        if (!snapshot.validated() || !snapshot.has_full_template()) {
            ctx.fail("template " + pt.template_id + " snapshot failed validation");
            break;
        }
        if (snapshot.content_digest() != pt.content_digest) {
            ctx.fail("template " + pt.template_id + " content digest mismatch with persisted digest");
            break;
        }
        if (snapshot.template_id() != pt.template_id || snapshot.height() != pt.height ||
            snapshot.previous_hash() != pt.previous_hash ||
            !(snapshot.network_difficulty() == pt.network_difficulty) ||
            !same_bytes(snapshot.pre_pow_prefix(), pt.pre_pow_prefix)) {
            ctx.fail("template " + pt.template_id + " normalized metadata mismatch with template snapshot");
            break;
        }
        const ParsedBlockTemplate* parsed = snapshot.full_template();
        if (parsed == nullptr || !(parsed->header == pt.header) ||
            parsed->coinbase_height != pt.coinbase_height ||
            parsed->miner_tx_unlock_time != pt.miner_tx_unlock_time ||
            !same_bytes(parsed->miner_tx, pt.miner_tx) || parsed->miner_tx_hash != pt.miner_tx_hash ||
            parsed->tx_hashes != pt.tx_hashes ||
            parsed->transaction_tree_root != pt.transaction_tree_root ||
            !same_bytes(parsed->original_blob, pt.original_blob) ||
            !same_bytes(parsed->hashing_blob, pt.hashing_blob)) {
            ctx.fail("template " + pt.template_id + " normalized fields mismatch reconstructed template");
            break;
        }
        if (!swap_coinbase_unlock_time_consensus_valid(parsed->coinbase_height,
                                                       parsed->miner_tx_unlock_time)) {
            ctx.fail("template " + pt.template_id + " coinbase unlock time violates consensus");
            break;
        }
        templates.emplace(pt.content_digest, admitted.snapshot);
    }

    // Hot candidates.
    std::map<std::uint64_t, const PersistedCandidate*> candidates_by_seq;
    std::set<Hash32> all_hashes;
    std::set<std::uint64_t> all_sequences;
    std::map<std::uint64_t, std::shared_ptr<const TemplateSnapshot>> snapshot_by_seq;
    if (!ctx.failed) {
        for (const auto& pc : recovery.recovered_candidates) {
            const std::string label = "candidate admission_sequence=" + std::to_string(pc.admission_sequence);
            if (pc.admission_sequence == 0) { ctx.fail(label + " has zero admission sequence"); break; }
            if (pc.admission_sequence > recovery.max_admission_sequence) {
                ctx.fail(label + " exceeds the durable maximum admission sequence");
                break;
            }
            if (!all_sequences.insert(pc.admission_sequence).second) {
                ctx.fail("duplicate candidate admission_sequence=" + std::to_string(pc.admission_sequence));
                break;
            }
            if (!all_hashes.insert(pc.canonical_block_hash).second) {
                ctx.fail(label + " duplicate canonical block identity");
                break;
            }
            if (!valid_block_state(pc.lifecycle_state) ||
                !valid_parent_class(static_cast<int>(pc.admission_parent_class)) ||
                !valid_observation(pc.last_observation)) {
                ctx.fail(label + " has invalid enum field value");
                break;
            }
            if (!epoch_ok(pc.nonce8)) {
                ctx.fail(label + " nonce8 epoch " + std::to_string(nonce8_epoch(pc.nonce8)) +
                         " is not covered by the persisted nonce reservation");
                break;
            }
            if (pc.job_generation == 0 || pc.session.value == 0 ||
                !valid_identity_text(pc.wire_id.text, 256) || !valid_identity_text(pc.template_id, 128)) {
                ctx.fail(label + " has invalid candidate/attempt identity metadata");
                break;
            }
            if (pc.share_difficulty.is_zero() || pc.network_difficulty.is_zero() ||
                pc.share_difficulty > pc.network_difficulty) {
                ctx.fail(label + " has invalid share/network difficulty binding");
                break;
            }
            if (pc.pre_pow.empty() || pc.pre_pow.size() > max_pre_pow_bytes || pc.hashing_blob.empty() ||
                pc.hashing_blob.size() > max_pre_pow_bytes) {
                ctx.fail(label + " has invalid pre_pow/hashing_blob length");
                break;
            }
            if (pc.serialized_block.empty() || pc.serialized_block.size() > max_block_template_bytes) {
                ctx.fail(label + " has invalid serialized_block length");
                break;
            }
            bool bad_edge = false;
            for (const auto edge : pc.proof) bad_edge = bad_edge || edge > swap_edge_mask;
            if (bad_edge) { ctx.fail(label + " has out-of-range proof edge"); break; }
            const auto template_it = templates.find(pc.template_content_digest);
            if (template_it == templates.end() || !template_it->second) {
                ctx.fail(label + " references missing immutable template digest");
                break;
            }
            const auto& snapshot = *template_it->second;
            if (snapshot.template_id() != pc.template_id) { ctx.fail(label + " template identity mismatch"); break; }
            if (snapshot.height() != pc.height || snapshot.previous_hash() != pc.previous_hash ||
                !(snapshot.network_difficulty() == pc.network_difficulty)) {
                ctx.fail(label + " parent/height/network-difficulty template metadata mismatch");
                break;
            }
            const ParsedBlockTemplate* original = snapshot.full_template();
            if (original == nullptr || original->header.major_version != 11 ||
                original->coinbase_height != pc.height ||
                original->header.previous_hash != pc.previous_hash ||
                original->miner_tx_unlock_time != pc.miner_tx_unlock_time) {
                ctx.fail(label + " template consensus fields mismatch candidate");
                break;
            }
            if (!swap_coinbase_unlock_time_consensus_valid(pc.height, pc.miner_tx_unlock_time)) {
                ctx.fail(label + " coinbase unlock semantics not consensus valid");
                break;
            }
            Bytes expected_pre_pow = snapshot.pre_pow_prefix();
            const auto nonce_bytes = encode_nonce8_le(pc.nonce8);
            expected_pre_pow.insert(expected_pre_pow.end(), nonce_bytes.begin(), nonce_bytes.end());
            if (!same_bytes(expected_pre_pow, pc.pre_pow)) {
                ctx.fail(label + " stored pre_pow does not match nonce8 insertion semantics");
                break;
            }
            if (!same_bytes(expected_pre_pow, pc.hashing_blob)) {
                ctx.fail(label + " stored hashing_blob does not match assigned nonce8 hashing blob");
                break;
            }
            const auto rebuilt = build_block_candidate(*original, pc.nonce8, pc.search_nonce, pc.proof, pc.pre_pow);
            if (!rebuilt) {
                ctx.fail(label + " independent block reconstruction failed: " + std::string(describe(rebuilt.error)));
                break;
            }
            if (!same_bytes(rebuilt.value.serialized_block, pc.serialized_block) ||
                !same_bytes(rebuilt.value.hashing_blob, pc.hashing_blob) ||
                rebuilt.value.block_hash != pc.canonical_block_hash ||
                rebuilt.value.pow_hash != pc.pow_hash || rebuilt.value.cycle_digest != pc.cycle_digest) {
                ctx.fail(label + " serialized block/hash/pow/cycle mismatch");
                break;
            }
            if (compute_canonical_block_hash(pc.hashing_blob) != pc.canonical_block_hash) {
                ctx.fail(label + " canonical block hash mismatch");
                break;
            }
            const auto parsed = parse_block_template(pc.serialized_block);
            if (!parsed) {
                ctx.fail(label + " serialized block parse failed: " + std::string(describe(parsed.error)));
                break;
            }
            const auto& block = parsed.value;
            if (!same_bytes(block.original_blob, pc.serialized_block) || block.header.major_version != 11 ||
                block.header.minor_version != original->header.minor_version ||
                block.header.timestamp != original->header.timestamp ||
                block.header.previous_hash != original->header.previous_hash ||
                block.header.nonce8 != pc.nonce8 || block.header.search_nonce != pc.search_nonce ||
                !(block.header.proof == pc.proof) || block.coinbase_height != pc.height ||
                block.miner_tx_unlock_time != pc.miner_tx_unlock_time ||
                !same_bytes(block.body, original->body) || !same_bytes(block.miner_tx, original->miner_tx) ||
                block.miner_tx_hash != original->miner_tx_hash || block.tx_hashes != original->tx_hashes ||
                block.transaction_tree_root != original->transaction_tree_root ||
                !same_bytes(block.hashing_blob, pc.hashing_blob)) {
                ctx.fail(label + " serialized block consensus bindings mismatch original template");
                break;
            }
            const auto evaluation = evaluate_proof(pc.pre_pow, pc.search_nonce, pc.proof,
                                                   pc.share_difficulty, pc.network_difficulty);
            if (evaluation.outcome != VerificationOutcome::network_block_candidate ||
                !evaluation.cycle_valid || !evaluation.network_valid || !evaluation.share_valid ||
                evaluation.cycle_digest != pc.cycle_digest || evaluation.pow_hash != pc.pow_hash) {
                ctx.fail(label + " C29s proof/cycle/pow/target verification failed");
                break;
            }
            candidates_by_seq.emplace(pc.admission_sequence, &pc);
            snapshot_by_seq.emplace(pc.admission_sequence, template_it->second);
        }
    }

    // Intentions.
    std::map<std::uint64_t, const PersistedSubmissionIntention*> intention_by_seq;
    std::set<Hash32> intention_hashes;
    if (!ctx.failed) {
        for (const auto& pi : recovery.recovered_intentions) {
            const std::string label = "submission intention candidate_admission_sequence=" +
                                      std::to_string(pi.candidate_admission_sequence) +
                                      " attempt_generation=" + std::to_string(pi.attempt_generation);
            const auto cit = candidates_by_seq.find(pi.candidate_admission_sequence);
            if (cit == candidates_by_seq.end()) { ctx.fail(label + " references missing candidate record"); break; }
            const PersistedCandidate& pc = *cit->second;
            if (pi.attempt_generation == 0) { ctx.fail(label + " has zero attempt generation"); break; }
            if (pi.canonical_block_hash != pc.canonical_block_hash) { ctx.fail(label + " canonical block identity mismatch"); break; }
            if (pi.height != pc.height || pi.parent_hash != pc.previous_hash ||
                !(pi.network_difficulty == pc.network_difficulty) || pi.deadline_ms == 0 || pi.created_ms == 0) {
                ctx.fail(label + " eligibility metadata contradicts candidate/template binding");
                break;
            }
            if (intention_by_seq.count(pi.candidate_admission_sequence) != 0 ||
                !intention_hashes.insert(pi.canonical_block_hash).second) {
                ctx.fail(label + " duplicate durable intention for canonical block identity");
                break;
            }
            intention_by_seq.emplace(pi.candidate_admission_sequence, &pi);
        }
    }

    // Attempts.
    std::map<std::uint64_t, std::vector<const PersistedSubmissionAttempt*>> attempts_by_seq;
    if (!ctx.failed) {
        for (const auto& pa : recovery.recovered_attempts) {
            const std::string label = "submission attempt candidate_admission_sequence=" +
                                      std::to_string(pa.candidate_admission_sequence) +
                                      " attempt_generation=" + std::to_string(pa.attempt_generation);
            if (candidates_by_seq.count(pa.candidate_admission_sequence) == 0) {
                ctx.fail(label + " references missing candidate record");
                break;
            }
            const auto iit = intention_by_seq.find(pa.candidate_admission_sequence);
            if (iit == intention_by_seq.end() || iit->second->attempt_generation != pa.attempt_generation) {
                ctx.fail(label + " has no matching durable submission intention");
                break;
            }
            if (const std::string why = check_attempt_record(pa, iit->second->controller_lifetime,
                                                             iit->second->transport_lifetime);
                !why.empty()) {
                ctx.fail(label + " " + why);
                break;
            }
            auto& list = attempts_by_seq[pa.candidate_admission_sequence];
            if (!list.empty()) { ctx.fail(label + " duplicate attempt identity"); break; }
            list.push_back(&pa);
        }
    }

    // Evidence (already in durable evidence_index order; never re-sorted by
    // any timestamp).
    std::map<std::uint64_t, std::vector<const PersistedChainEvidence*>> evidence_by_seq;
    if (!ctx.failed) {
        for (const auto& pe : recovery.recovered_evidence) {
            const std::string label = "chain evidence candidate_admission_sequence=" +
                                      std::to_string(pe.candidate_admission_sequence) +
                                      " evidence_index=" + std::to_string(pe.evidence_index);
            const auto cit = candidates_by_seq.find(pe.candidate_admission_sequence);
            if (cit == candidates_by_seq.end()) { ctx.fail(label + " references missing candidate record"); break; }
            const PersistedCandidate& pc = *cit->second;
            if (const std::string why = check_chain_evidence_record(pe, pc.canonical_block_hash, pc.height,
                                                                    pc.miner_tx_unlock_time);
                !why.empty()) {
                ctx.fail(label + " " + why);
                break;
            }
            auto& list = evidence_by_seq[pe.candidate_admission_sequence];
            if (pe.evidence_index != list.size() + 1) {
                ctx.fail(label + " durable evidence order is not contiguous");
                break;
            }
            if (!list.empty() && pe.row_id <= list.back()->row_id) {
                ctx.fail(label + " durable evidence order disagrees with insertion order");
                break;
            }
            if (!list.empty() && pe.state_before != list.back()->state_after) {
                ctx.fail(label + " chain evidence transitions are discontinuous");
                break;
            }
            list.push_back(&pe);
        }
    }

    // Relational state facts of hot candidates.
    if (!ctx.failed) {
        for (const auto& pc : recovery.recovered_candidates) {
            CandidateStateFacts f;
            f.state = pc.lifecycle_state;
            f.canonical = pc.canonical;
            f.confirmations = pc.confirmations;
            f.matured = pc.matured;
            f.submission_attempts = pc.submission_attempts;
            f.archived = false;
            f.has_intention = intention_by_seq.count(pc.admission_sequence) != 0;
            for (const auto* pa : attempts_by_seq[pc.admission_sequence]) {
                ++f.attempt_count;
                f.any_accepted |= pa->outcome == SubmissionTransportOutcome::accepted;
                f.any_rejected |= pa->outcome == SubmissionTransportOutcome::rejected;
                f.any_unknown |= pa->outcome == SubmissionTransportOutcome::unknown;
                f.any_not_submitted |= pa->outcome == SubmissionTransportOutcome::not_submitted;
            }
            const auto& ev = evidence_by_seq[pc.admission_sequence];
            f.evidence_count = ev.size();
            if (!ev.empty()) {
                f.first_evidence_before = ev.front()->state_before;
                f.last_evidence_after = ev.back()->state_after;
                f.last_evidence_canonical = ev.back()->canonical;
            }
            if (const std::string why = check_candidate_state_facts(f); !why.empty()) {
                ctx.fail("candidate admission_sequence=" + std::to_string(pc.admission_sequence) + " " + why);
                break;
            }
        }
    }

    // Archived (retired) candidates: compact validation. Their block bytes
    // were compacted away, so no authority can ever be derived from them.
    ArchivedTotals totals;
    if (!ctx.failed) {
        for (const auto& a : recovery.archived_candidates) {
            const std::string label = "archived candidate admission_sequence=" + std::to_string(a.admission_sequence);
            if (a.admission_sequence == 0 || a.admission_sequence > recovery.max_admission_sequence ||
                !all_sequences.insert(a.admission_sequence).second) {
                ctx.fail(label + " has invalid or duplicate admission sequence");
                break;
            }
            if (!all_hashes.insert(a.canonical_block_hash).second) {
                ctx.fail(label + " duplicate canonical block identity");
                break;
            }
            if (!epoch_ok(a.nonce8)) {
                ctx.fail(label + " nonce8 epoch is not covered by the persisted nonce reservation");
                break;
            }
            if (a.compacted_bytes_remaining != 0) { ctx.fail(label + " retains uncompacted block bytes"); break; }
            if (!valid_identity_text(a.archive_reason, 64)) { ctx.fail(label + " has invalid archive reason"); break; }
            if (!swap_coinbase_unlock_time_consensus_valid(a.height, a.miner_tx_unlock_time)) {
                ctx.fail(label + " coinbase unlock semantics not consensus valid");
                break;
            }
            CandidateStateFacts f;
            f.state = a.lifecycle_state;
            f.canonical = a.canonical;
            f.confirmations = a.confirmations;
            f.matured = a.matured;
            f.submission_attempts = a.submission_attempts;
            f.archived = true;
            f.has_intention = a.had_intention;
            f.attempt_count = a.attempt_count;
            if (a.has_attempt) {
                f.any_accepted = a.attempt_outcome == SubmissionTransportOutcome::accepted;
                f.any_rejected = a.attempt_outcome == SubmissionTransportOutcome::rejected;
                f.any_unknown = a.attempt_outcome == SubmissionTransportOutcome::unknown;
                f.any_not_submitted = a.attempt_outcome == SubmissionTransportOutcome::not_submitted;
            }
            f.evidence_count = a.evidence_count;
            f.first_evidence_before = a.first_evidence_state_before;
            f.last_evidence_after = a.last_evidence_state_after;
            f.last_evidence_canonical = a.last_evidence_canonical;
            if (const std::string why = check_candidate_state_facts(f); !why.empty()) {
                ctx.fail(label + " " + why);
                break;
            }
            ++totals.total;
            switch (a.lifecycle_state) {
            case BlockState::matured: ++totals.matured; break;
            case BlockState::confirmed: ++totals.confirmed; break;
            case BlockState::orphaned: ++totals.orphaned; break;
            case BlockState::rejected: ++totals.rejected; break;
            case BlockState::submission_not_sent: ++totals.not_sent; break;
            default: ++totals.abandoned_stale; break;
            }
        }
    }

    if (ctx.failed) return failure(ctx.error);

    // Build the sealed representation.
    std::vector<RecoveredCandidate> sealed;
    sealed.reserve(recovery.recovered_candidates.size());
    for (const auto& pc : recovery.recovered_candidates) {
        auto admitted = std::shared_ptr<AdmittedCandidate>(new AdmittedCandidate());
        AdmittedCandidate& c = *admitted;
        c.admission_sequence_ = pc.admission_sequence;
        c.block_hash_ = pc.canonical_block_hash;
        c.pow_hash_ = pc.pow_hash;
        c.cycle_digest_ = pc.cycle_digest;
        c.height_ = pc.height;
        c.previous_hash_ = pc.previous_hash;
        c.template_id_ = pc.template_id;
        c.template_content_digest_ = pc.template_content_digest;
        c.nonce8_ = pc.nonce8;
        c.search_nonce_ = pc.search_nonce;
        c.proof_ = pc.proof;
        c.share_difficulty_ = pc.share_difficulty;
        c.network_difficulty_ = pc.network_difficulty;
        c.pre_pow_ = pc.pre_pow;
        c.serialized_block_ = pc.serialized_block;
        c.hashing_blob_ = pc.hashing_blob;
        c.miner_tx_unlock_time_ = pc.miner_tx_unlock_time;
        c.session_ = pc.session;
        c.job_generation_ = pc.job_generation;
        c.wire_id_ = pc.wire_id;
        c.original_template_ = snapshot_by_seq[pc.admission_sequence];
        c.admission_parent_class_ = pc.admission_parent_class;
        c.authority_generation_ = pc.authority_generation;
        c.daemon_generation_ = pc.daemon_generation;
        // Informational admission time from a previous clock domain; never
        // compared with this lifetime's monotonic clock.
        c.admitted_ms_ = pc.admitted_ms;
        // Final defence: the same qualified revalidation the live write path
        // uses must accept the reconstructed candidate.
        std::string why;
        if (!revalidate_admitted_candidate(c, why))
            return failure("candidate admission_sequence=" + std::to_string(pc.admission_sequence) +
                           " failed reconstructed revalidation: " + why);

        RecoveredCandidate rc;
        rc.candidate_ = std::move(admitted);
        rc.admitted_wall_ms_ = pc.admitted_wall_ms;
        rc.lifecycle_state_ = pc.lifecycle_state;
        rc.submission_attempts_ = pc.submission_attempts;
        rc.confirmations_ = pc.confirmations;
        rc.chain_height_ = pc.chain_height;
        rc.canonical_ = pc.canonical;
        rc.matured_ = pc.matured;
        rc.eligibility_failed_ = pc.eligibility_failed;
        rc.last_eligibility_failure_ = pc.last_eligibility_failure;
        rc.last_observation_ = pc.last_observation;
        const auto iit = intention_by_seq.find(pc.admission_sequence);
        rc.has_intention_ = iit != intention_by_seq.end();
        bool finalized = false;
        for (const auto* pa : attempts_by_seq[pc.admission_sequence]) {
            SubmissionAttemptEvidence ev;
            ev.generation = pa->attempt_generation;
            ev.started_ms = pa->started_ms;
            ev.finished_ms = pa->finished_ms;
            ev.outcome = pa->outcome;
            ev.request_fully_sent = pa->request_fully_sent;
            ev.response_received = pa->response_received;
            ev.transmission_started = pa->transmission_started;
            ev.request_bytes_sent = pa->request_bytes_sent;
            ev.response_bytes = pa->response_bytes;
            ev.rpc_error_code = pa->rpc_error_code;
            ev.status = pa->status;
            ev.detail = pa->detail;
            ev.late = pa->late;
            if (pa->finished_ms != 0 && (pa->outcome == SubmissionTransportOutcome::accepted ||
                                         pa->outcome == SubmissionTransportOutcome::rejected))
                finalized = true;
            rc.attempts_.push_back(std::move(ev));
        }
        if (rc.has_intention_ && !finalized) rc.unresolved_intentions_.push_back(*iit->second);
        for (const auto* pe : evidence_by_seq[pc.admission_sequence]) {
            ChainTransitionEvidence ev;
            ev.observed_ms = pe->observed_ms;
            ev.chain_height = pe->chain_height;
            ev.top_hash = pe->top_hash;
            ev.candidate_hash = pe->candidate_hash;
            ev.candidate_height = pe->candidate_height;
            ev.replacement_hash = pe->replacement_hash;
            ev.orphan_status = pe->orphan_status;
            ev.canonical = pe->canonical;
            ev.confirmations = pe->confirmations;
            ev.depth = pe->depth;
            ev.unlock_time = pe->unlock_time;
            ev.matured = pe->matured;
            ev.state_before = pe->state_before;
            ev.state_after = pe->state_after;
            ev.event = pe->event;
            ev.observation = pe->observation;
            rc.evidence_.push_back(std::move(ev)); // durable order preserved
        }
        sealed.push_back(std::move(rc));
    }
    std::sort(sealed.begin(), sealed.end(), [](const RecoveredCandidate& a, const RecoveredCandidate& b) {
        return a.admission_sequence() < b.admission_sequence();
    });

    std::vector<RecoveredArchivedCandidate> archived;
    archived.reserve(recovery.archived_candidates.size());
    for (const auto& a : recovery.archived_candidates) {
        RecoveredArchivedCandidate r;
        r.admission_sequence_ = a.admission_sequence;
        r.canonical_block_hash_ = a.canonical_block_hash;
        r.height_ = a.height;
        r.previous_hash_ = a.previous_hash;
        r.nonce8_ = a.nonce8;
        r.miner_tx_unlock_time_ = a.miner_tx_unlock_time;
        r.lifecycle_state_ = a.lifecycle_state;
        r.confirmations_ = a.confirmations;
        r.chain_height_ = a.chain_height;
        r.canonical_ = a.canonical;
        r.matured_ = a.matured;
        r.had_intention_ = a.had_intention;
        r.evidence_count_ = a.evidence_count;
        r.archive_reason_ = a.archive_reason;
        archived.push_back(std::move(r));
    }
    std::sort(archived.begin(), archived.end(),
              [](const RecoveredArchivedCandidate& a, const RecoveredArchivedCandidate& b) {
                  return a.admission_sequence() < b.admission_sequence();
              });

    data.candidates_ = std::move(sealed);
    data.archived_ = std::move(archived);
    data.archived_totals_ = totals;
    data.ok_ = true;
    return data;
}

RecoveryData validate_recovery_result(const RecoveryResult& recovery) {
    return RecoveryValidator::validate(recovery);
}

RecoveryData build_recovery_data(const RecoveryResult& recovery) {
    return RecoveryValidator::validate(recovery);
}

} // namespace tst::micropool
