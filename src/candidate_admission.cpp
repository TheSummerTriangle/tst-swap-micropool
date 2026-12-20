// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Swap MicroPool contributors
#include "tst/micropool/candidate_admission.hpp"

#include "tst/micropool/chain_rules.hpp"
#include "tst/micropool/consensus/keccak.hpp"
#include "tst/micropool/protocol.hpp"

#include <algorithm>
#include <array>
#include <span>

namespace tst::micropool {
namespace {

void append_varint(Bytes& out, std::uint64_t value) {
    do {
        auto byte = static_cast<std::uint8_t>(value & 0x7fu);
        value >>= 7;
        out.push_back(static_cast<std::uint8_t>(byte | (value ? 0x80u : 0u)));
    } while (value != 0);
}

bool same_bytes(const Bytes& a, const Bytes& b) noexcept {
    return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin());
}

bool same_constructed(const BlockCandidate& a, const BlockCandidate& b) noexcept {
    return same_bytes(a.serialized_block, b.serialized_block) &&
           same_bytes(a.hashing_blob, b.hashing_blob) &&
           a.cycle_digest == b.cycle_digest && a.pow_hash == b.pow_hash &&
           a.block_hash == b.block_hash;
}

bool fail(CandidateAdmissionOutcome& out, std::string error) {
    out.ok = false;
    out.error = std::move(error);
    out.candidate.reset();
    return false;
}

} // namespace

std::string_view describe(CandidateParentClass value) noexcept {
    switch (value) {
    case CandidateParentClass::unknown_parent: return "unknown_parent";
    case CandidateParentClass::current_parent_eligible: return "current_parent_eligible";
    case CandidateParentClass::same_parent_superseded: return "same_parent_superseded";
    case CandidateParentClass::incompatible_parent: return "incompatible_parent";
    }
    return "unknown_parent";
}

std::string_view describe(SubmissionEligibility value) noexcept {
    switch (value) {
    case SubmissionEligibility::eligible_current_parent:
        return "eligible_current_parent";
    case SubmissionEligibility::eligible_same_parent_superseded:
        return "eligible_same_parent_superseded";
    case SubmissionEligibility::ineligible_tip_unknown:
        return "ineligible_tip_unknown";
    case SubmissionEligibility::ineligible_tip_stale:
        return "ineligible_tip_stale";
    case SubmissionEligibility::ineligible_parent_mismatch:
        return "ineligible_parent_mismatch";
    case SubmissionEligibility::ineligible_candidate_integrity:
        return "ineligible_candidate_integrity";
    }
    return "ineligible_tip_unknown";
}

bool fresh_chain_is_authoritative(const FreshChainState& chain,
                                  std::uint64_t now_ms,
                                  std::string* reason) noexcept {
    if (!chain.tip_known) {
        if (reason) *reason = "tip_unknown";
        return false;
    }
    if (!chain.tip_authorized || !chain.synchronized) {
        if (reason) *reason = "tip_not_authorized";
        return false;
    }
    if (chain.has_tip_deadline && now_ms >= chain.tip_deadline_ms) {
        if (reason) *reason = "tip_authority_expired";
        return false;
    }
    if (chain.tip_height == 0) {
        if (reason) *reason = "tip_height_zero";
        return false;
    }
    return true;
}

Hash32 compute_canonical_block_hash(const Bytes& hashing_blob) {
    Bytes input;
    input.reserve(10 + hashing_blob.size());
    append_varint(input, static_cast<std::uint64_t>(hashing_blob.size()));
    input.insert(input.end(), hashing_blob.begin(), hashing_blob.end());
    return consensus::keccak256(input);
}

CandidateParentClass classify_parent(const AdmittedCandidate& candidate,
                                     const FreshChainState& chain,
                                     std::uint64_t now_ms) noexcept {
    if (!fresh_chain_is_authoritative(chain, now_ms)) return CandidateParentClass::unknown_parent;
    if (candidate.height() != chain.tip_height ||
        candidate.previous_hash() != chain.top_hash)
        return CandidateParentClass::incompatible_parent;
    if (chain.current_template &&
        chain.current_template->template_id == candidate.template_id() &&
        chain.current_template->content_digest == candidate.template_content_digest())
        return CandidateParentClass::current_parent_eligible;
    return CandidateParentClass::same_parent_superseded;
}

CandidateAdmissionGate::CandidateAdmissionGate(const JobRegistry& registry)
    : registry_(&registry) {}

CandidateAdmissionOutcome CandidateAdmissionGate::admit(
    const VerificationReceipt& receipt,
    const CandidateBlockResult& constructed,
    const FreshChainState& chain,
    std::uint64_t now_ms,
    std::uint64_t admission_sequence,
    const std::optional<Hash32>& expected_block_hash) const {
    CandidateAdmissionOutcome out;
    if (registry_ == nullptr) {
        fail(out, "missing_registry_authority");
        return out;
    }
    if (!receipt.network_candidate() || !receipt.proof_evaluated() ||
        !receipt.exact_binding() || !receipt.block_construction_available() ||
        !receipt.proof().cycle_valid || !receipt.proof().network_valid ||
        !receipt.proof().share_valid) {
        fail(out, "receipt_not_authoritative_network_candidate");
        return out;
    }
    if (!constructed || !constructed.value.serialized_block.size() ||
        constructed.value.hashing_blob.empty()) {
        fail(out, "constructed_candidate_invalid");
        return out;
    }
    if (!receipt.job() || !receipt.template_ref()) {
        fail(out, "receipt_missing_job_or_template");
        return out;
    }
    const Job& job = *receipt.job();
    const auto template_ref = receipt.template_ref();
    if (!template_ref) { fail(out, "receipt_missing_template_snapshot"); return out; }
    const TemplateSnapshot& snapshot = *template_ref;
    if (job.template_ref.get() != &snapshot || !snapshot.validated() ||
        !snapshot.has_full_template() || snapshot.full_template() == nullptr) {
        fail(out, "template_snapshot_not_validated");
        return out;
    }
    if (job.generation != receipt.generation() ||
        job.owner.session != receipt.session() ||
        job.wire_id != receipt.wire_id() ||
        job.height != receipt.height() ||
        job.nonce8 != receipt.nonce8() ||
        job.previous_hash != snapshot.previous_hash() ||
        job.height != snapshot.height() ||
        job.network_difficulty != snapshot.network_difficulty() ||
        job.network_difficulty != receipt.network_difficulty() ||
        job.share_difficulty != receipt.share_difficulty() ||
        job.pre_pow != receipt.pre_pow()) {
        fail(out, "receipt_job_binding_mismatch");
        return out;
    }
    if (receipt.share_difficulty().is_zero() ||
        receipt.network_difficulty().is_zero() ||
        receipt.share_difficulty() > receipt.network_difficulty()) {
        fail(out, "invalid_difficulty_binding");
        return out;
    }

    auto rebuilt = construct_block_from_receipt(*registry_, receipt);
    if (!rebuilt) {
        fail(out, "registry_authority_or_construction_binding_mismatch");
        return out;
    }
    if (!same_constructed(rebuilt.value, constructed.value)) {
        fail(out, "constructed_block_bytes_mismatch");
        return out;
    }

    const auto evaluation = evaluate_proof(
        receipt.pre_pow(), receipt.nonce(), receipt.proof_edges(),
        receipt.share_difficulty(), receipt.network_difficulty());
    if (evaluation.outcome != VerificationOutcome::network_block_candidate ||
        !evaluation.cycle_valid || !evaluation.network_valid ||
        !evaluation.share_valid ||
        evaluation.cycle_digest != receipt.proof().cycle_digest ||
        evaluation.pow_hash != receipt.proof().pow_hash ||
        evaluation.cycle_digest != rebuilt.value.cycle_digest ||
        evaluation.pow_hash != rebuilt.value.pow_hash) {
        fail(out, "independent_network_target_reverification_failed");
        return out;
    }

    const auto parsed = parse_block_template(rebuilt.value.serialized_block);
    if (!parsed) {
        fail(out, std::string("constructed_block_parse_failed:") +
                       std::string(describe(parsed.error)));
        return out;
    }
    const ParsedBlockTemplate* original = snapshot.full_template();
    if (original == nullptr ||
        !same_bytes(parsed.value.original_blob, rebuilt.value.serialized_block) ||
        parsed.value.header.major_version != 11 ||
        parsed.value.header.previous_hash != original->header.previous_hash ||
        parsed.value.header.timestamp != original->header.timestamp ||
        parsed.value.header.minor_version != original->header.minor_version ||
        parsed.value.header.nonce8 != receipt.nonce8() ||
        parsed.value.header.search_nonce != receipt.nonce() ||
        parsed.value.header.proof != receipt.proof_edges() ||
        parsed.value.coinbase_height != receipt.height() ||
        parsed.value.transaction_tree_root != original->transaction_tree_root ||
        parsed.value.miner_tx_hash != original->miner_tx_hash ||
        parsed.value.miner_tx != original->miner_tx ||
        parsed.value.tx_hashes != original->tx_hashes ||
        !same_bytes(parsed.value.body, original->body) ||
        !same_bytes(parsed.value.hashing_blob, rebuilt.value.hashing_blob) ||
        !same_bytes(parsed.value.original_blob, constructed.value.serialized_block) ||
        !same_bytes(rebuilt.value.hashing_blob, constructed.value.hashing_blob)) {
        fail(out, "exact_constructed_block_binding_mismatch");
        return out;
    }
    if (!swap_coinbase_unlock_time_consensus_valid(
            parsed.value.coinbase_height, parsed.value.miner_tx_unlock_time)) {
        fail(out, "coinbase_unlock_time_not_consensus_valid");
        return out;
    }
    const Hash32 canonical =
        compute_canonical_block_hash(rebuilt.value.hashing_blob);
    if (canonical != rebuilt.value.block_hash ||
        canonical != constructed.value.block_hash) {
        fail(out, "canonical_block_hash_mismatch");
        return out;
    }
    if (expected_block_hash && canonical != *expected_block_hash) {
        fail(out, "expected_mock_fixture_block_hash_mismatch");
        return out;
    }

    auto admitted = std::shared_ptr<AdmittedCandidate>(new AdmittedCandidate());
    admitted->admission_sequence_ = admission_sequence;
    admitted->block_hash_ = canonical;
    admitted->pow_hash_ = evaluation.pow_hash;
    admitted->cycle_digest_ = evaluation.cycle_digest;
    admitted->height_ = receipt.height();
    admitted->previous_hash_ = job.previous_hash;
    admitted->template_id_ = snapshot.template_id();
    admitted->template_content_digest_ = snapshot.content_digest();
    admitted->nonce8_ = receipt.nonce8();
    admitted->search_nonce_ = receipt.nonce();
    admitted->proof_ = receipt.proof_edges();
    admitted->share_difficulty_ = receipt.share_difficulty();
    admitted->network_difficulty_ = receipt.network_difficulty();
    admitted->pre_pow_ = receipt.pre_pow();
    admitted->serialized_block_ = rebuilt.value.serialized_block;
    admitted->hashing_blob_ = rebuilt.value.hashing_blob;
    admitted->miner_tx_unlock_time_ = parsed.value.miner_tx_unlock_time;
    admitted->session_ = receipt.session();
    admitted->job_generation_ = receipt.generation();
    admitted->wire_id_ = receipt.wire_id();
    admitted->original_template_ = receipt.template_ref();
    admitted->authority_generation_ = chain.authority_generation;
    admitted->daemon_generation_ = chain.daemon_generation;
    admitted->admitted_ms_ = now_ms;
    admitted->admission_parent_class_ =
        classify_parent(*admitted, chain, now_ms);

    out.ok = true;
    out.candidate = std::move(admitted);
    return out;
}

bool revalidate_admitted_candidate(const AdmittedCandidate& candidate,
                                   std::string& error) {
    if (candidate.original_template() == nullptr ||
        !candidate.original_template()->validated() ||
        !candidate.original_template()->has_full_template()) {
        error = "original_template_unavailable";
        return false;
    }
    if (candidate.share_difficulty().is_zero() ||
        candidate.network_difficulty().is_zero() ||
        candidate.share_difficulty() > candidate.network_difficulty()) {
        error = "invalid_network_target";
        return false;
    }
    const TemplateSnapshot& snapshot = *candidate.original_template();
    if (snapshot.template_id() != candidate.template_id() ||
        snapshot.content_digest() != candidate.template_content_digest() ||
        snapshot.height() != candidate.height() ||
        snapshot.previous_hash() != candidate.previous_hash() ||
        !(snapshot.network_difficulty() == candidate.network_difficulty())) {
        error = "template_binding_mismatch";
        return false;
    }
    // Exact nonce8 insertion semantics: pre_pow is the template prefix
    // followed by the little-endian assigned nonce8, and the hashing blob is
    // exactly that pre_pow.
    {
        Bytes expected_pre_pow = snapshot.pre_pow_prefix();
        const auto nonce_bytes = encode_nonce8_le(candidate.nonce8());
        expected_pre_pow.insert(expected_pre_pow.end(), nonce_bytes.begin(),
                                nonce_bytes.end());
        if (!same_bytes(expected_pre_pow, candidate.pre_pow()) ||
            !same_bytes(expected_pre_pow, candidate.hashing_blob())) {
            error = "nonce8_insertion_mismatch";
            return false;
        }
    }
    const auto evaluation = evaluate_proof(
        candidate.pre_pow(), candidate.search_nonce(), candidate.proof(),
        candidate.share_difficulty(), candidate.network_difficulty());
    if (evaluation.outcome != VerificationOutcome::network_block_candidate ||
        !evaluation.cycle_valid || !evaluation.network_valid ||
        !evaluation.share_valid ||
        evaluation.cycle_digest != candidate.cycle_digest() ||
        evaluation.pow_hash != candidate.pow_hash()) {
        error = "network_target_reverification_failed";
        return false;
    }
    const ParsedBlockTemplate* parsed = candidate.original_template()->full_template();
    if (parsed == nullptr) {
        error = "original_template_unavailable";
        return false;
    }
    const auto rebuilt = build_block_candidate(
        *parsed, candidate.nonce8(), candidate.search_nonce(),
        candidate.proof(), candidate.pre_pow());
    if (!rebuilt) {
        error = "block_reconstruction_failed";
        return false;
    }
    if (!same_bytes(rebuilt.value.serialized_block, candidate.serialized_block()) ||
        !same_bytes(rebuilt.value.hashing_blob, candidate.hashing_blob()) ||
        rebuilt.value.block_hash != candidate.canonical_block_hash() ||
        rebuilt.value.pow_hash != candidate.pow_hash() ||
        rebuilt.value.cycle_digest != candidate.cycle_digest()) {
        error = "block_integrity_mismatch";
        return false;
    }
    const Hash32 canonical = compute_canonical_block_hash(candidate.hashing_blob());
    if (canonical != candidate.canonical_block_hash()) {
        error = "canonical_block_hash_mismatch";
        return false;
    }
    if (parsed->coinbase_height != candidate.height() ||
        parsed->header.previous_hash != candidate.previous_hash() ||
        parsed->miner_tx_unlock_time != candidate.miner_tx_unlock_time() ||
        !swap_coinbase_unlock_time_consensus_valid(
            parsed->coinbase_height, parsed->miner_tx_unlock_time)) {
        error = "template_or_unlock_integrity_mismatch";
        return false;
    }
    return true;
}

} // namespace tst::micropool
