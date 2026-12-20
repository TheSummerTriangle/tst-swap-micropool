// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Swap MicroPool contributors
#include "tst/micropool/verification.hpp"

#include <algorithm>
#include <array>
#include <stdexcept>

namespace tst::micropool {
namespace {

tst::c29s::Difficulty to_consensus_difficulty(const UInt128& value) {
    tst::c29s::Difficulty out{};
    for (std::size_t i = 0; i < out.words.size(); ++i) out.words[i] = value.words[i];
    return out;
}

Hash32 to_hash32(const tst::c29s::Hash& value) {
    Hash32 out{};
    std::copy(value.begin(), value.end(), out.begin());
    return out;
}

bool is_stale_disposition(SubmissionDisposition disposition) noexcept {
    switch (disposition) {
    case SubmissionDisposition::stale_superseded_same_height:
    case SubmissionDisposition::stale_height_advanced:
    case SubmissionDisposition::stale_reorg:
    case SubmissionDisposition::stale_expired:
    case SubmissionDisposition::stale_replay_saturated:
    case SubmissionDisposition::stale_session_closed:
        return true;
    default:
        return false;
    }
}

bool job_binding_valid(const Job& job) {
    if (!job.template_ref) return false;
    const TemplateSnapshot& snapshot = *job.template_ref;
    if (job.previous_hash != snapshot.previous_hash() ||
        job.height != snapshot.height() ||
        job.network_difficulty != snapshot.network_difficulty())
        return false;
    if (job.share_difficulty.is_zero() || job.network_difficulty.is_zero() ||
        job.share_difficulty > job.network_difficulty)
        return false;
    if (job.pre_pow.size() != snapshot.pre_pow_prefix().size() + nonce8_bytes)
        return false;
    if (!std::equal(snapshot.pre_pow_prefix().begin(), snapshot.pre_pow_prefix().end(),
                    job.pre_pow.begin()))
        return false;
    const auto nonce_bytes = encode_nonce8_le(job.nonce8);
    if (!std::equal(nonce_bytes.begin(), nonce_bytes.end(),
                    job.pre_pow.begin() +
                        static_cast<std::ptrdiff_t>(snapshot.pre_pow_prefix().size())))
        return false;

    const auto* parsed = snapshot.full_template();
    if (parsed == nullptr) return true;
    if (parsed->header.major_version != 11 ||
        parsed->header.previous_hash != job.previous_hash ||
        parsed->coinbase_height != job.height ||
        parsed->transaction_count() != parsed->tx_hashes.size() + 1U)
        return false;
    if (snapshot.pre_pow_prefix().size() + nonce8_bytes != parsed->hashing_blob.size() ||
        !std::equal(snapshot.pre_pow_prefix().begin(), snapshot.pre_pow_prefix().end(),
                    parsed->hashing_blob.begin()))
        return false;
    const auto template_nonce_bytes = encode_nonce8_le(parsed->header.nonce8);
    if (!std::equal(template_nonce_bytes.begin(), template_nonce_bytes.end(),
                    parsed->hashing_blob.begin() + static_cast<std::ptrdiff_t>(
                        snapshot.pre_pow_prefix().size())))
        return false;

    tst::c29s::Header header{};
    header.major = parsed->header.major_version;
    header.minor = parsed->header.minor_version;
    header.timestamp = parsed->header.timestamp;
    header.previous = parsed->header.previous_hash;
    header.nonce8 = job.nonce8;
    try {
        const auto expected = tst::c29s::hashing_blob(
            header, parsed->transaction_tree_root, parsed->transaction_count());
        if (expected.size() != job.pre_pow.size() ||
            !std::equal(expected.begin(), expected.end(), job.pre_pow.begin()))
            return false;
    } catch (const std::exception&) {
        return false;
    }
    return true;
}

} // namespace

ProofEvaluation evaluate_proof(std::span<const std::uint8_t> pre_pow,
                               std::uint32_t nonce, const ProofEdges& proof,
                               const UInt128& share_difficulty,
                               const UInt128& network_difficulty) {
    ProofEvaluation evaluation;
    evaluation.share_difficulty = share_difficulty;
    evaluation.network_difficulty = network_difficulty;
    if (pre_pow.size() > max_pre_pow_bytes) {
        evaluation.outcome = VerificationOutcome::invalid_binding;
        evaluation.consensus_error = tst::c29s::Error::header_length;
        return evaluation;
    }
    if (share_difficulty.is_zero() || network_difficulty.is_zero()) {
        evaluation.outcome = VerificationOutcome::invalid_binding;
        evaluation.consensus_error = tst::c29s::Error::zero_difficulty;
        return evaluation;
    }

    tst::c29s::Keys keys{};
    try {
        keys = tst::c29s::derive_keys(pre_pow, nonce);
    } catch (const std::invalid_argument&) {
        evaluation.outcome = VerificationOutcome::invalid_binding;
        evaluation.consensus_error = tst::c29s::Error::header_length;
        return evaluation;
    }
    const auto error = tst::c29s::validate_cycle(
        keys, std::span<const std::uint32_t>(proof.data(), proof.size()));
    evaluation.consensus_error = error;
    if (error != tst::c29s::Error::ok) {
        if (error == tst::c29s::Error::proof_size ||
            error == tst::c29s::Error::edge_range ||
            error == tst::c29s::Error::edge_order) {
            evaluation.outcome = VerificationOutcome::structurally_invalid_proof;
        } else {
            evaluation.outcome = VerificationOutcome::invalid_cycle;
        }
        return evaluation;
    }

    evaluation.cycle_valid = true;
    evaluation.cycle_digest = to_hash32(tst::c29s::cycle_hash(
        std::span<const std::uint32_t>(proof.data(), proof.size())));
    evaluation.pow_hash = to_hash32(tst::c29s::node_hash([&] {
        tst::c29s::Hash digest{};
        std::copy(evaluation.cycle_digest.begin(), evaluation.cycle_digest.end(),
                  digest.begin());
        return digest;
    }()));

    tst::c29s::Hash digest{};
    std::copy(evaluation.cycle_digest.begin(), evaluation.cycle_digest.end(),
              digest.begin());
    evaluation.share_valid = tst::c29s::meets_difficulty(
        digest, to_consensus_difficulty(share_difficulty));
    evaluation.network_valid = tst::c29s::meets_difficulty(
        digest, to_consensus_difficulty(network_difficulty));

    if (evaluation.network_valid)
        evaluation.outcome = VerificationOutcome::network_block_candidate;
    else if (evaluation.share_valid)
        evaluation.outcome = VerificationOutcome::valid_share;
    else
        evaluation.outcome = VerificationOutcome::below_share_target;
    return evaluation;
}

ProofEvaluation evaluate_job_proof(const Job& job, std::uint32_t nonce,
                                   const ProofEdges& proof) {
    if (!job.template_ref) {
        ProofEvaluation evaluation;
        evaluation.outcome = VerificationOutcome::invalid_binding;
        evaluation.job_generation = job.generation;
        return evaluation;
    }
    if (!job_binding_valid(job)) {
        ProofEvaluation evaluation;
        evaluation.outcome = VerificationOutcome::invalid_binding;
        evaluation.job_generation = job.generation;
        evaluation.share_difficulty = job.share_difficulty;
        evaluation.network_difficulty = job.network_difficulty;
        return evaluation;
    }
    auto evaluation = evaluate_proof(job.pre_pow, nonce, proof,
                                     job.share_difficulty, job.network_difficulty);
    evaluation.job_generation = job.generation;
    return evaluation;
}

bool VerificationReceipt::binding_connected() const noexcept {
    if (!job_ || !template_ref_) return false;
    const Job& job = *job_;
    return job.generation == generation_ &&
           job.owner.session == session_ &&
           job.wire_id == wire_id_ &&
           job.height == height_ &&
           job.template_ref.get() == template_ref_.get() &&
           job.share_difficulty == share_difficulty_ &&
           job.network_difficulty == network_difficulty_ &&
           job.pre_pow == pre_pow_ &&
           job.nonce8 == nonce8_ &&
           proof_.job_generation == generation_ &&
           proof_.share_difficulty == share_difficulty_ &&
           proof_.network_difficulty == network_difficulty_;
}

VerificationReceipt begin_and_evaluate_submission(JobRegistry& registry,
                                                  const SubmissionRequest& request) {
    const auto resolution = registry.begin_submission(request);
    VerificationReceipt receipt;
    receipt.authority_ = registry.authority_;
    receipt.disposition_ = resolution.disposition;
    receipt.job_ = resolution.job;
    receipt.generation_ = resolution.generation.value_or(0);
    receipt.session_ = request.session;
    receipt.wire_id_ = request.wire_id;
    receipt.height_ = request.height;
    receipt.submitted_nonce_ = request.nonce;
    receipt.submitted_proof_ = request.proof;
    if (resolution.job) {
        const Job& job = *resolution.job;
        receipt.template_ref_ = job.template_ref;
        receipt.share_difficulty_ = job.share_difficulty;
        receipt.network_difficulty_ = job.network_difficulty;
        receipt.pre_pow_ = job.pre_pow;
        receipt.nonce8_ = job.nonce8;
        receipt.exact_binding_ =
            job.generation == receipt.generation_ &&
            job.wire_id == request.wire_id &&
            job.height == request.height &&
            job.owner.session == request.session;
        receipt.block_construction_available_ =
            job.template_ref && job.template_ref->has_full_template();
    }

    if (receipt.exact_binding_ &&
        (resolution.disposition == SubmissionDisposition::reserved ||
         resolution.disposition ==
             SubmissionDisposition::reserved_timestamp_predecessor ||
         is_stale_disposition(resolution.disposition))) {
        receipt.proof_ = evaluate_job_proof(*resolution.job, request.nonce, request.proof);
        receipt.proof_evaluated_ = true;
        receipt.reserved_for_credit_ =
            resolution.disposition == SubmissionDisposition::reserved ||
            resolution.disposition ==
                SubmissionDisposition::reserved_timestamp_predecessor;
        receipt.network_candidate_ =
            receipt.proof_.outcome == VerificationOutcome::network_block_candidate;
        if (receipt.reserved_for_credit_) {
            receipt.share_credit_eligible_ =
                receipt.proof_.outcome == VerificationOutcome::valid_share ||
                receipt.network_candidate_;
        } else {
            receipt.stale_network_candidate_ = receipt.network_candidate_;
            receipt.requires_canonical_chain_check_ = receipt.network_candidate_;
        }
    } else {
        receipt.proof_.outcome = VerificationOutcome::invalid_binding;
        receipt.proof_.job_generation = receipt.exact_binding_ ? receipt.generation_ : 0;
        receipt.proof_.share_difficulty = receipt.share_difficulty_;
        receipt.proof_.network_difficulty = receipt.network_difficulty_;
    }
    return receipt;
}

SettleStatus settle_verification_receipt(JobRegistry& registry,
                                         const VerificationReceipt& receipt) {
    if (!receipt.authority_ || !registry.authority_ ||
        receipt.authority_.get() != registry.authority_.get())
        return SettleStatus::foreign_registry;
    if ((receipt.disposition_ != SubmissionDisposition::reserved &&
         receipt.disposition_ !=
             SubmissionDisposition::reserved_timestamp_predecessor) ||
        !receipt.reserved_for_credit_ || !receipt.exact_binding_ ||
        !receipt.proof_evaluated_)
        return SettleStatus::not_reserved_for_credit;
    if (!receipt.binding_connected()) return SettleStatus::unknown_reservation;
    if (receipt.disposition_ ==
        SubmissionDisposition::reserved_timestamp_predecessor) {
        if (!registry.is_creditable_predecessor(receipt.session_,
                                                receipt.generation_) ||
            !receipt.job_ ||
            receipt.job_->state != JobState::superseded_same_height)
            return SettleStatus::job_not_active;
    } else {
        const auto active = registry.active_job(receipt.session_);
        if (!active || active.get() != receipt.job_.get() ||
            active->state != JobState::active)
            return SettleStatus::job_not_active;
    }
    if (receipt.share_difficulty_.is_zero() ||
        receipt.network_difficulty_.is_zero() ||
        receipt.share_difficulty_ > receipt.network_difficulty_)
        return SettleStatus::unknown_reservation;
    const bool computed_credit_eligible =
        receipt.proof_.outcome == VerificationOutcome::valid_share ||
        receipt.proof_.outcome == VerificationOutcome::network_block_candidate;
    if (computed_credit_eligible != receipt.share_credit_eligible_ ||
        receipt.network_candidate_ !=
            (receipt.proof_.outcome == VerificationOutcome::network_block_candidate))
        return SettleStatus::unknown_reservation;

    SubmissionRequest bound_request;
    bound_request.session = receipt.session_;
    bound_request.wire_id = receipt.wire_id_;
    bound_request.height = receipt.height_;
    bound_request.nonce = receipt.submitted_nonce_;
    bound_request.proof = receipt.submitted_proof_;
    const bool accepted = receipt.share_credit_eligible_ ||
                          receipt.proof_.outcome ==
                              VerificationOutcome::network_block_candidate;
    return registry.settle_submission(
        receipt.session_, receipt.generation_, bound_request,
        accepted ? SubmissionVerdict::accepted : SubmissionVerdict::rejected);
}

CandidateBlockResult construct_block_from_receipt(
    const JobRegistry& registry, const VerificationReceipt& receipt) {
    if (!receipt.authority_ || !registry.authority_ ||
        receipt.authority_.get() != registry.authority_.get())
        return {TemplateError::binding_mismatch, {}, false, false};
    if (!receipt.exact_binding_ || !receipt.proof_evaluated_ ||
        receipt.proof_.outcome != VerificationOutcome::network_block_candidate ||
        !receipt.proof_.cycle_valid || !receipt.proof_.network_valid ||
        !receipt.proof_.share_valid || !receipt.network_candidate_ ||
        !receipt.job_ || !receipt.template_ref_ ||
        !receipt.template_ref_->has_full_template())
        return {TemplateError::binding_mismatch, {}, false, false};
    if (!receipt.binding_connected())
        return {TemplateError::binding_mismatch, {}, false, false};
    if (receipt.job_->state == JobState::active) {
        const auto active = registry.active_job(receipt.session_);
        if (!active || active.get() != receipt.job_.get())
            return {TemplateError::binding_mismatch, {}, false, false};
    }
    if (receipt.share_difficulty_.is_zero() ||
        receipt.network_difficulty_.is_zero() ||
        receipt.share_difficulty_ > receipt.network_difficulty_)
        return {TemplateError::binding_mismatch, {}, false, false};

    tst::c29s::Hash digest{};
    std::copy(receipt.proof_.cycle_digest.begin(),
              receipt.proof_.cycle_digest.end(), digest.begin());
    if (!tst::c29s::meets_difficulty(
            digest, to_consensus_difficulty(receipt.network_difficulty_)))
        return {TemplateError::binding_mismatch, {}, false, false};

    const auto* parsed = receipt.template_ref_->full_template();
    if (parsed == nullptr)
        return {TemplateError::invalid_template_content, {}, false, false};

    auto built = build_block_candidate(*parsed, receipt.nonce8_,
                                       receipt.submitted_nonce_,
                                       receipt.submitted_proof_, receipt.pre_pow_);
    if (!built) return {built.error, {}, false, false};
    if (built.value.pow_hash != receipt.proof_.pow_hash ||
        built.value.cycle_digest != receipt.proof_.cycle_digest)
        return {TemplateError::binding_mismatch, {}, false, false};

    CandidateBlockResult result;
    result.error = TemplateError::none;
    result.value = std::move(built.value);
    result.source_job_active = receipt.job_->state == JobState::active;
    result.requires_canonical_chain_check =
        receipt.requires_canonical_chain_check_ || !result.source_job_active;
    return result;
}

std::string_view describe(VerificationOutcome outcome) noexcept {
    switch (outcome) {
    case VerificationOutcome::invalid_binding:
        return "invalid or inconsistent job/template binding";
    case VerificationOutcome::structurally_invalid_proof:
        return "structurally invalid proof";
    case VerificationOutcome::invalid_cycle:
        return "invalid cycle";
    case VerificationOutcome::below_share_target:
        return "valid cycle below share target";
    case VerificationOutcome::valid_share:
        return "valid share";
    case VerificationOutcome::network_block_candidate:
        return "network-difficulty block candidate";
    }
    return "unknown verification outcome";
}

} // namespace tst::micropool
