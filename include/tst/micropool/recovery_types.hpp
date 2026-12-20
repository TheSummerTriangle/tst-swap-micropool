// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Swap MicroPool contributors
#pragma once

#include "tst/micropool/block_lifecycle.hpp"
#include "tst/micropool/candidate_admission.hpp"
#include "tst/micropool/types.hpp"
#include "tst/micropool/recovery_shared.hpp"
#include "tst/micropool/block_evidence.hpp"

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace tst::micropool {

struct RecoveryResult;
class RecoveryValidator;

// ---------------------------------------------------------------------------
// Sealed, immutable recovery representation (MP-006-R3 / AUD-P1-03).
//
// None of the types below has a public constructor, a public mutator or a
// caller-settable "validated" flag. They are produced exclusively by
// RecoveryValidator (validate_recovery_result / build_recovery_data in
// src/recovery_data.cpp) after independent untrusted-input validation of the
// persisted rows. Possessing a RecoveryData whose ok() is true therefore
// proves validation succeeded; there is no other construction path. No
// verification receipt, gate lease or submission permit is carried through
// persistence or recovery.
// ---------------------------------------------------------------------------

class RecoveredCandidate {
public:
    RecoveredCandidate(RecoveredCandidate&&) noexcept = default;
    RecoveredCandidate& operator=(RecoveredCandidate&&) noexcept = default;
    RecoveredCandidate(const RecoveredCandidate&) = delete;
    RecoveredCandidate& operator=(const RecoveredCandidate&) = delete;
    ~RecoveredCandidate() = default;

    // Reconstructed opaque candidate (shared, immutable).
    const std::shared_ptr<const AdmittedCandidate>& candidate() const noexcept {
        return candidate_;
    }
    std::uint64_t admission_sequence() const noexcept {
        return candidate_->admission_sequence();
    }
    std::uint64_t admitted_wall_ms() const noexcept { return admitted_wall_ms_; }
    BlockState lifecycle_state() const noexcept { return lifecycle_state_; }
    std::uint64_t submission_attempts() const noexcept { return submission_attempts_; }
    std::uint64_t confirmations() const noexcept { return confirmations_; }
    std::uint64_t chain_height() const noexcept { return chain_height_; }
    bool canonical() const noexcept { return canonical_; }
    bool matured() const noexcept { return matured_; }
    bool eligibility_failed() const noexcept { return eligibility_failed_; }
    const std::string& last_eligibility_failure() const noexcept {
        return last_eligibility_failure_;
    }
    ReconciliationObservation last_observation() const noexcept {
        return last_observation_;
    }
    // True when a durable submission intention exists for this candidate.
    bool has_intention() const noexcept { return has_intention_; }
    const std::vector<SubmissionAttemptEvidence>& attempts() const noexcept {
        return attempts_;
    }
    // Chain evidence in durable insertion order (evidence_index), never in
    // timestamp order.
    const std::vector<ChainTransitionEvidence>& evidence() const noexcept {
        return evidence_;
    }
    const std::vector<PersistedSubmissionIntention>& unresolved_intentions() const noexcept {
        return unresolved_intentions_;
    }

private:
    friend class RecoveryValidator;
    RecoveredCandidate() = default;

    std::shared_ptr<const AdmittedCandidate> candidate_;
    std::uint64_t admitted_wall_ms_ = 0; // wall clock when originally admitted; 0 = unknown
    BlockState lifecycle_state_ = BlockState::discovered;
    std::uint64_t submission_attempts_ = 0;
    std::uint64_t confirmations_ = 0;
    std::uint64_t chain_height_ = 0;
    bool canonical_ = false;
    bool matured_ = false;
    bool eligibility_failed_ = false;
    std::string last_eligibility_failure_;
    ReconciliationObservation last_observation_ = ReconciliationObservation::none;
    bool has_intention_ = false;
    std::vector<SubmissionAttemptEvidence> attempts_;
    std::vector<ChainTransitionEvidence> evidence_;
    std::vector<PersistedSubmissionIntention> unresolved_intentions_;
};

// Compact retired (archived) candidate: identity and reconciliation state
// only. It carries no block bytes and can never regain submission authority.
class RecoveredArchivedCandidate {
public:
    RecoveredArchivedCandidate(RecoveredArchivedCandidate&&) noexcept = default;
    RecoveredArchivedCandidate& operator=(RecoveredArchivedCandidate&&) noexcept = default;
    RecoveredArchivedCandidate(const RecoveredArchivedCandidate&) = delete;
    RecoveredArchivedCandidate& operator=(const RecoveredArchivedCandidate&) = delete;
    ~RecoveredArchivedCandidate() = default;

    std::uint64_t admission_sequence() const noexcept { return admission_sequence_; }
    const Hash32& canonical_block_hash() const noexcept { return canonical_block_hash_; }
    std::uint64_t height() const noexcept { return height_; }
    const Hash32& previous_hash() const noexcept { return previous_hash_; }
    std::uint64_t nonce8() const noexcept { return nonce8_; }
    std::uint64_t miner_tx_unlock_time() const noexcept { return miner_tx_unlock_time_; }
    BlockState lifecycle_state() const noexcept { return lifecycle_state_; }
    std::uint64_t confirmations() const noexcept { return confirmations_; }
    std::uint64_t chain_height() const noexcept { return chain_height_; }
    bool canonical() const noexcept { return canonical_; }
    bool matured() const noexcept { return matured_; }
    bool had_intention() const noexcept { return had_intention_; }
    std::uint64_t evidence_count() const noexcept { return evidence_count_; }
    const std::string& archive_reason() const noexcept { return archive_reason_; }

private:
    friend class RecoveryValidator;
    RecoveredArchivedCandidate() = default;

    std::uint64_t admission_sequence_ = 0;
    Hash32 canonical_block_hash_{};
    std::uint64_t height_ = 0;
    Hash32 previous_hash_{};
    std::uint64_t nonce8_ = 0;
    std::uint64_t miner_tx_unlock_time_ = 0;
    BlockState lifecycle_state_ = BlockState::matured;
    std::uint64_t confirmations_ = 0;
    std::uint64_t chain_height_ = 0;
    bool canonical_ = false;
    bool matured_ = false;
    bool had_intention_ = false;
    std::uint64_t evidence_count_ = 0;
    std::string archive_reason_;
};

class RecoveryData {
public:
    RecoveryData(RecoveryData&& other) noexcept;
    RecoveryData& operator=(RecoveryData&& other) noexcept;
    RecoveryData(const RecoveryData&) = delete;
    RecoveryData& operator=(const RecoveryData&) = delete;
    ~RecoveryData() = default;

    // True only for data produced by successful independent validation of a
    // clean, interrupted or recovered database. A moved-from object is never ok.
    bool ok() const noexcept { return ok_; }
    RecoveryStatus status() const noexcept { return status_; }
    const std::string& error() const noexcept { return error_; }
    const std::vector<RecoveredCandidate>& candidates() const noexcept {
        return candidates_;
    }
    const std::vector<RecoveredArchivedCandidate>& archived() const noexcept {
        return archived_;
    }
    const ArchivedTotals& archived_totals() const noexcept { return archived_totals_; }
    const PersistedNonceEpoch& nonce_epoch() const noexcept { return nonce_epoch_; }
    bool storage_saturated_latch() const noexcept { return storage_saturated_latch_; }
    const std::string& storage_saturation_reason() const noexcept {
        return storage_saturation_reason_;
    }
    std::uint64_t recovery_duration_ms() const noexcept { return recovery_duration_ms_; }
    // Highest admission sequence over all durable candidates (hot and
    // archived); new admissions continue strictly after it.
    std::uint64_t max_admission_sequence() const noexcept { return max_admission_sequence_; }
    // Process lifetime (clock domain) number of the restoring process.
    std::uint64_t lifetime_seq() const noexcept { return lifetime_seq_; }

private:
    friend class RecoveryValidator;
    RecoveryData() = default;

    bool ok_ = false;
    RecoveryStatus status_ = RecoveryStatus::database_corrupt;
    std::string error_;
    std::vector<RecoveredCandidate> candidates_;
    std::vector<RecoveredArchivedCandidate> archived_;
    ArchivedTotals archived_totals_{};
    PersistedNonceEpoch nonce_epoch_{};
    bool storage_saturated_latch_ = false;
    std::string storage_saturation_reason_;
    std::uint64_t recovery_duration_ms_ = 0;
    std::uint64_t max_admission_sequence_ = 0;
    std::uint64_t lifetime_seq_ = 0;
};

} // namespace tst::micropool
