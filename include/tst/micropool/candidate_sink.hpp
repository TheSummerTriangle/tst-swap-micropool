// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Swap MicroPool contributors
#pragma once

#include "tst/micropool/block_template.hpp"
#include "tst/micropool/jobs.hpp"
#include "tst/micropool/types.hpp"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <vector>

namespace tst::micropool {

// Mock/read-side canonical-parent eligibility classification for a locally
// verified and correctly constructed candidate. A valid proof is never by
// itself permission to submit a block; live submitblock remains unimplemented.
enum class ParentEligibility : std::uint8_t {
    unknown_parent,
    current_parent_eligible,
    same_parent_superseded,
    incompatible_parent,
};

std::string_view describe(ParentEligibility eligibility) noexcept;

// Exact locally verified and constructed candidate metadata. A candidate at
// this boundary is discovered/verified/constructed, not submitted, accepted by
// a daemon, or confirmed on chain.
struct CandidateRecord {
    std::uint64_t height = 0;
    Hash32 previous_hash{};
    std::uint64_t nonce8 = 0;
    std::uint32_t nonce = 0;
    ProofEdges proof{};
    Hash32 cycle_digest{};
    Hash32 pow_hash{};
    Hash32 block_hash{};
    Bytes serialized_block;
    Bytes hashing_blob;
    std::uint64_t job_generation = 0;
    SessionId session{};
    bool source_job_active = false;
    bool requires_canonical_chain_check = false;
    std::shared_ptr<const TemplateSnapshot> original_template;
    std::string template_id;
    bool independently_verified = false;
    bool correctly_constructed = false;
    ParentEligibility parent_eligibility = ParentEligibility::unknown_parent;
    bool mock_admitted = false;
};

enum class CandidateAdmissionStatus {
    admitted,
    duplicate,
    capacity_exhausted,
};

struct CandidateAdmissionResult {
    CandidateAdmissionStatus status = CandidateAdmissionStatus::capacity_exhausted;
    std::uint64_t admission_sequence = 0;
};

// Isolated candidate sink abstraction. The only MP-003 implementation is a
// deterministic mock/fixture sink; no submitblock or daemon RPC path exists.
class CandidateSink {
public:
    virtual ~CandidateSink() = default;
    virtual CandidateAdmissionResult admit(const CandidateRecord& candidate) = 0;
    virtual std::size_t admitted_count() const noexcept = 0;
    virtual std::size_t capacity() const noexcept = 0;
    virtual std::vector<std::shared_ptr<const TemplateSnapshot>>
    retained_template_refs() const {
        return {};
    }
    // Reclassify retained candidate parent eligibility when authoritative
    // chain evidence changes/expires; never discards original-template records.
    virtual void reclassify_after_authority_change(bool tip_known,
                                                   const Hash32* top_hash,
                                                   std::uint64_t tip_height) {
        (void)tip_known;
        (void)top_hash;
        (void)tip_height;
    }
};

// Bounded in-process mock sink with deduplication keyed by the constructed
// candidate's canonical block hash (MP-008D1: alternative proofs of one block
// identity do not create a second mock record). Deduplication is deliberately
// process-local and is not durable/canonical qualification.
class MockCandidateSink final : public CandidateSink {
public:
    explicit MockCandidateSink(std::size_t capacity = 64);

    CandidateAdmissionResult admit(const CandidateRecord& candidate) override;
    std::size_t admitted_count() const noexcept override;
    std::size_t capacity() const noexcept override;

    std::vector<CandidateRecord> records() const;
    std::size_t duplicate_count() const;
    std::size_t capacity_rejection_count() const;
    std::vector<std::shared_ptr<const TemplateSnapshot>> retained_template_refs()
        const override;
    void reclassify_after_authority_change(bool tip_known,
                                           const Hash32* top_hash,
                                           std::uint64_t tip_height) override;

private:
    using Key = Hash32;

    std::size_t capacity_;
    mutable std::mutex mutex_;
    std::vector<CandidateRecord> records_;
    std::set<Key> seen_;
    std::size_t duplicates_ = 0;
    std::size_t capacity_rejections_ = 0;
};

} // namespace tst::micropool
