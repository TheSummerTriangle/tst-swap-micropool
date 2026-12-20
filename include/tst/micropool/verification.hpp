// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Swap MicroPool contributors
#pragma once

#include "tst/micropool/block_template.hpp"
#include "tst/micropool/consensus/cuckaroo29s.hpp"
#include "tst/micropool/jobs.hpp"

#include <cstdint>
#include <memory>
#include <span>
#include <string_view>

namespace tst::micropool {

enum class VerificationOutcome {
    invalid_binding,
    structurally_invalid_proof,
    invalid_cycle,
    below_share_target,
    valid_share,
    network_block_candidate,
};

// Informational proof evaluation only. This mutable public value can report
// diagnostics but cannot authorize share credit, settlement or block candidate
// construction. Authoritative operations consume VerificationReceipt.
struct ProofEvaluation {
    VerificationOutcome outcome = VerificationOutcome::invalid_binding;
    tst::c29s::Error consensus_error = tst::c29s::Error::ok;
    Hash32 cycle_digest{};
    Hash32 pow_hash{};
    UInt128 share_difficulty{};
    UInt128 network_difficulty{};
    bool cycle_valid = false;
    bool share_valid = false;
    bool network_valid = false;
    std::uint64_t job_generation = 0;
};

// Evaluates the cycle once and compares the single verified cycle digest
// against share and network targets independently using exact arithmetic.
// The returned value is informational and not an authorization receipt.
ProofEvaluation evaluate_proof(std::span<const std::uint8_t> pre_pow,
                               std::uint32_t nonce, const ProofEdges& proof,
                               const UInt128& share_difficulty,
                               const UInt128& network_difficulty);

// Evaluates a proof against an exact immutable job/template binding.
// The returned value is informational and not an authorization receipt.
ProofEvaluation evaluate_job_proof(const Job& job, std::uint32_t nonce,
                                   const ProofEdges& proof);

struct CandidateBlockResult;

// Opaque verifier-issued authoritative verification receipt. It can only be
// created by begin_and_evaluate_submission, is immutable after issuance
// (copy/move assignment deleted, no mutable accessors) and binds the exact
// registry authority, session, job generation, wire identity, height, nonce,
// 32-edge proof, immutable template and share/network difficulties. Settlement
// and candidate construction accept only this receipt, never a separately
// reconstructed request or mutable evaluation object.
class VerificationReceipt {
public:
    VerificationReceipt(const VerificationReceipt&) = default;
    VerificationReceipt(VerificationReceipt&&) = default;
    VerificationReceipt& operator=(const VerificationReceipt&) = delete;
    VerificationReceipt& operator=(VerificationReceipt&&) = delete;
    ~VerificationReceipt() = default;

    SubmissionDisposition disposition() const noexcept { return disposition_; }
    const ProofEvaluation& proof() const noexcept { return proof_; }
    const std::shared_ptr<const Job>& job() const noexcept { return job_; }
    const std::shared_ptr<const TemplateSnapshot>& template_ref() const noexcept {
        return template_ref_;
    }
    std::uint64_t generation() const noexcept { return generation_; }
    SessionId session() const noexcept { return session_; }
    const WireId& wire_id() const noexcept { return wire_id_; }
    std::uint64_t height() const noexcept { return height_; }
    std::uint32_t nonce() const noexcept { return submitted_nonce_; }
    const ProofEdges& proof_edges() const noexcept { return submitted_proof_; }
    const UInt128& share_difficulty() const noexcept { return share_difficulty_; }
    const UInt128& network_difficulty() const noexcept { return network_difficulty_; }
    const Bytes& pre_pow() const noexcept { return pre_pow_; }
    std::uint64_t nonce8() const noexcept { return nonce8_; }
    bool proof_evaluated() const noexcept { return proof_evaluated_; }
    bool exact_binding() const noexcept { return exact_binding_; }
    bool reserved_for_credit() const noexcept { return reserved_for_credit_; }
    bool share_credit_eligible() const noexcept { return share_credit_eligible_; }
    bool network_candidate() const noexcept { return network_candidate_; }
    bool stale_network_candidate() const noexcept { return stale_network_candidate_; }
    bool requires_canonical_chain_check() const noexcept {
        return requires_canonical_chain_check_;
    }
    bool block_construction_available() const noexcept {
        return block_construction_available_;
    }

private:
    VerificationReceipt() = default;
    bool binding_connected() const noexcept;

    friend VerificationReceipt begin_and_evaluate_submission(
        JobRegistry& registry, const SubmissionRequest& request);
    friend SettleStatus settle_verification_receipt(
        JobRegistry& registry, const VerificationReceipt& receipt);
    friend CandidateBlockResult construct_block_from_receipt(
        const JobRegistry& registry, const VerificationReceipt& receipt);

    std::shared_ptr<const RegistryAuthority> authority_;
    SubmissionDisposition disposition_ = SubmissionDisposition::unknown_session;
    ProofEvaluation proof_{};
    std::shared_ptr<const Job> job_;
    std::shared_ptr<const TemplateSnapshot> template_ref_;
    std::uint64_t generation_ = 0;
    SessionId session_{};
    WireId wire_id_;
    std::uint64_t height_ = 0;
    std::uint32_t submitted_nonce_ = 0;
    ProofEdges submitted_proof_{};
    UInt128 share_difficulty_{};
    UInt128 network_difficulty_{};
    Bytes pre_pow_;
    std::uint64_t nonce8_ = 0;
    bool proof_evaluated_ = false;
    bool exact_binding_ = false;
    bool reserved_for_credit_ = false;
    bool share_credit_eligible_ = false;
    bool network_candidate_ = false;
    bool stale_network_candidate_ = false;
    bool requires_canonical_chain_check_ = false;
    bool block_construction_available_ = false;
};

// Combines JobRegistry reservation with independent proof evaluation and issues
// an immutable authoritative receipt. Stale/saturated exact-bound submissions
// may still produce a receipt carrying a stale network candidate, but that
// receipt is never ordinary share-credit eligible. Live chain reconciliation
// and block admission are outside MP-002.
VerificationReceipt begin_and_evaluate_submission(JobRegistry& registry,
                                                  const SubmissionRequest& request);

// Settles the exact reservation bound into an authoritative receipt. Foreign
// registry receipts, stale/non-credit receipts and mismatched lifecycle states
// fail without consuming or modifying any reservation.
SettleStatus settle_verification_receipt(JobRegistry& registry,
                                         const VerificationReceipt& receipt);

struct CandidateBlockResult {
    TemplateError error = TemplateError::none;
    BlockCandidate value{};
    bool source_job_active = false;
    bool requires_canonical_chain_check = false;

    explicit operator bool() const noexcept { return error == TemplateError::none; }
};

// Constructs an exact full block candidate only from an authoritative receipt
// whose genuine verification outcome is network_block_candidate for the exact
// original proof and immutable template. It does not submit or admit a block.
CandidateBlockResult construct_block_from_receipt(
    const JobRegistry& registry, const VerificationReceipt& receipt);

std::string_view describe(VerificationOutcome outcome) noexcept;

} // namespace tst::micropool
