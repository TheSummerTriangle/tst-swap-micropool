// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Swap MicroPool contributors
#pragma once

#include "tst/micropool/block_lifecycle.hpp"
#include "tst/micropool/block_template.hpp"
#include "tst/micropool/jobs.hpp"
#include "tst/micropool/template_source.hpp"
#include "tst/micropool/types.hpp"
#include "tst/micropool/verification.hpp"

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

namespace tst::micropool {

// Fresh authoritative chain context sampled at the exact admission or
// submission boundary. A candidate's earlier parent classification is never
// trusted without re-evaluating it against this context.
struct FreshChainState {
    bool tip_known = false;
    bool tip_authorized = false;
    bool synchronized = false;
    std::uint64_t tip_height = 0; // next block height (get_info.height)
    Hash32 top_hash{};
    UInt128 next_difficulty{};
    std::uint64_t observed_ms = 0;
    bool has_tip_deadline = false;
    std::uint64_t tip_deadline_ms = 0;
    std::uint64_t authority_generation = 0;
    std::uint64_t daemon_generation = 0;
    std::optional<TemplateLeaseIdentity> current_template;
};

enum class CandidateParentClass : std::uint8_t {
    unknown_parent,
    current_parent_eligible,
    same_parent_superseded,
    incompatible_parent,
};

std::string_view describe(CandidateParentClass value) noexcept;

enum class SubmissionEligibility : std::uint8_t {
    eligible_current_parent,
    eligible_same_parent_superseded,
    ineligible_tip_unknown,
    ineligible_tip_stale,
    ineligible_parent_mismatch,
    ineligible_candidate_integrity,
};

std::string_view describe(SubmissionEligibility value) noexcept;

bool fresh_chain_is_authoritative(const FreshChainState& chain,
                                  std::uint64_t now_ms,
                                  std::string* reason = nullptr) noexcept;

class AdmittedCandidate;

CandidateParentClass classify_parent(const AdmittedCandidate& candidate,
                                     const FreshChainState& chain,
                                     std::uint64_t now_ms) noexcept;

class RecoveryValidator;
namespace test_support {
struct CandidateForge;
}

// Opaque authoritative admission identity (MP-005 boundary, restored in
// MP-006-R3 / AUD-P1-03). It has no public constructor and no mutators.
// Exactly two producers exist:
//   * CandidateAdmissionGate::admit (live admission from an opaque
//     VerificationReceipt), and
//   * RecoveryValidator (src/recovery_data.cpp), which reconstructs a
//     candidate only after independent untrusted-input validation of the
//     persisted rows (template re-admission, exact block reconstruction,
//     C29s proof and network-target re-verification).
// Instances are immutable after construction and are shared only as
// std::shared_ptr<const AdmittedCandidate>. Public CandidateRecord /
// ProofEvaluation fields or caller-built bytes can never produce one.
class AdmittedCandidate {
public:
    AdmittedCandidate(const AdmittedCandidate&) = delete;
    AdmittedCandidate& operator=(const AdmittedCandidate&) = delete;
    AdmittedCandidate(AdmittedCandidate&&) = delete;
    AdmittedCandidate& operator=(AdmittedCandidate&&) = delete;
    ~AdmittedCandidate() = default;

    std::uint64_t admission_sequence() const noexcept { return admission_sequence_; }
    const Hash32& canonical_block_hash() const noexcept { return block_hash_; }
    const Hash32& pow_hash() const noexcept { return pow_hash_; }
    const Hash32& cycle_digest() const noexcept { return cycle_digest_; }
    std::uint64_t height() const noexcept { return height_; }
    const Hash32& previous_hash() const noexcept { return previous_hash_; }
    const std::string& template_id() const noexcept { return template_id_; }
    const Hash32& template_content_digest() const noexcept { return template_content_digest_; }
    std::uint64_t nonce8() const noexcept { return nonce8_; }
    std::uint32_t search_nonce() const noexcept { return search_nonce_; }
    const ProofEdges& proof() const noexcept { return proof_; }
    const UInt128& share_difficulty() const noexcept { return share_difficulty_; }
    const UInt128& network_difficulty() const noexcept { return network_difficulty_; }
    const Bytes& pre_pow() const noexcept { return pre_pow_; }
    const Bytes& serialized_block() const noexcept { return serialized_block_; }
    const Bytes& hashing_blob() const noexcept { return hashing_blob_; }
    std::uint64_t miner_tx_unlock_time() const noexcept { return miner_tx_unlock_time_; }
    SessionId session() const noexcept { return session_; }
    std::uint64_t job_generation() const noexcept { return job_generation_; }
    const WireId& wire_id() const noexcept { return wire_id_; }
    const std::shared_ptr<const TemplateSnapshot>& original_template() const noexcept {
        return original_template_;
    }
    CandidateParentClass admission_parent_class() const noexcept {
        return admission_parent_class_;
    }
    std::uint64_t authority_generation() const noexcept { return authority_generation_; }
    std::uint64_t daemon_generation() const noexcept { return daemon_generation_; }
    // Informational monotonic admission time (clock domain of the admitting
    // process lifetime). Never used for ordering across lifetimes.
    std::uint64_t admitted_ms() const noexcept { return admitted_ms_; }

private:
    AdmittedCandidate() = default;
    friend class CandidateAdmissionGate;
    friend class RecoveryValidator;
#if defined(MP_TEST_HOOKS)
    // Instrumented test build only: forges deliberately invalid candidates
    // to prove the durable write path rejects them (src/test_support.cpp).
    friend struct test_support::CandidateForge;
#endif

    std::uint64_t admission_sequence_ = 0;
    Hash32 block_hash_{};
    Hash32 pow_hash_{};
    Hash32 cycle_digest_{};
    std::uint64_t height_ = 0;
    Hash32 previous_hash_{};
    std::string template_id_;
    Hash32 template_content_digest_{};
    std::uint64_t nonce8_ = 0;
    std::uint32_t search_nonce_ = 0;
    ProofEdges proof_{};
    UInt128 share_difficulty_{};
    UInt128 network_difficulty_{};
    Bytes pre_pow_;
    Bytes serialized_block_;
    Bytes hashing_blob_;
    std::uint64_t miner_tx_unlock_time_ = 0;
    SessionId session_{};
    std::uint64_t job_generation_ = 0;
    WireId wire_id_;
    std::shared_ptr<const TemplateSnapshot> original_template_;
    CandidateParentClass admission_parent_class_ = CandidateParentClass::unknown_parent;
    std::uint64_t authority_generation_ = 0;
    std::uint64_t daemon_generation_ = 0;
    std::uint64_t admitted_ms_ = 0;
};

struct CandidateAdmissionOutcome {
    bool ok = false;
    std::string error;
    std::shared_ptr<const AdmittedCandidate> candidate;
};

// Authoritative admission boundary. It consumes only an opaque
// VerificationReceipt and a constructed result, re-verifies registry/session/
// job/wire/template/nonce/proof/network-target/block-byte bindings, and emits
// an opaque AdmittedCandidate. It rejects foreign-registry receipts, mismatched
// metadata, forged/modified bytes and disallowed fixture identities.
class CandidateAdmissionGate {
public:
    explicit CandidateAdmissionGate(const JobRegistry& registry);

    CandidateAdmissionOutcome admit(
        const VerificationReceipt& receipt,
        const CandidateBlockResult& constructed,
        const FreshChainState& chain,
        std::uint64_t now_ms,
        std::uint64_t admission_sequence,
        const std::optional<Hash32>& expected_block_hash = std::nullopt) const;

private:
    const JobRegistry* registry_;
};

// Re-validates proof/network target, original template binding and exact block
// bytes for an already admitted candidate at a later submission boundary.
bool revalidate_admitted_candidate(const AdmittedCandidate& candidate,
                                   std::string& error);

// Computes canonical Swap block hash from the hashing blob:
// Keccak-256(varint(hashing_blob_length) || hashing_blob).
Hash32 compute_canonical_block_hash(const Bytes& hashing_blob);

} // namespace tst::micropool
