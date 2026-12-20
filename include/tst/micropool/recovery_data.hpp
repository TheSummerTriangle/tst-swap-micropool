// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Swap MicroPool contributors
#pragma once

#include "tst/micropool/recovery_types.hpp"

#include <string>
#include <string_view>

namespace tst::micropool {

struct RecoveryResult;
struct PersistedChainEvidence;
struct PersistedSubmissionAttempt;

// The single trusted recovery factory (MP-006-R3). It validates every
// untrusted persisted record independently and is the only code that can
// construct RecoveryData, RecoveredCandidate, RecoveredArchivedCandidate or
// (besides CandidateAdmissionGate) an AdmittedCandidate. On failure the
// returned data has ok() == false, status database_corrupt (or the input
// fatal status) and no candidates.
class RecoveryValidator {
public:
    static RecoveryData validate(const RecoveryResult& recovery);
};

RecoveryData validate_recovery_result(const RecoveryResult& recovery);
RecoveryData build_recovery_data(const RecoveryResult& recovery);

// Shared write-path / recovery-path chain evidence rules, so the writer can
// never commit evidence that recovery would refuse.
bool chain_evidence_transition_valid(std::string_view event, BlockState before,
                                     BlockState after) noexcept;
// Returns an empty string when the record is internally consistent for a
// candidate with the given identity; otherwise a diagnostic.
std::string check_chain_evidence_record(const PersistedChainEvidence& evidence,
                                        const Hash32& candidate_hash,
                                        std::uint64_t candidate_height,
                                        std::uint64_t unlock_time);


// Relational facts about one durable candidate row. The write path computes
// them inside the transaction after its update; recovery computes them from
// the loaded rows. Both apply check_candidate_state_facts, so the writer can
// never commit a row state that recovery would refuse.
struct CandidateStateFacts {
    BlockState state = BlockState::admitted;
    bool canonical = false;
    std::uint64_t confirmations = 0;
    bool matured = false;
    std::uint64_t submission_attempts = 0;
    bool archived = false;
    bool has_intention = false;
    bool any_accepted = false;
    bool any_rejected = false;
    bool any_unknown = false;
    bool any_not_submitted = false;
    std::uint64_t attempt_count = 0;
    std::uint64_t evidence_count = 0;
    BlockState first_evidence_before = BlockState::discovered;
    BlockState last_evidence_after = BlockState::discovered;
    bool last_evidence_canonical = false;
};

// Empty string when consistent; otherwise a diagnostic.
std::string check_candidate_state_facts(const CandidateStateFacts& facts);

// Empty string when the attempt record is internally consistent and bound to
// the durable intention's lifetimes; otherwise a diagnostic. Timestamps are
// compared only within one clock domain (same nonzero process lifetime).
std::string check_attempt_record(const PersistedSubmissionAttempt& attempt,
                                 std::uint64_t intention_controller_lifetime,
                                 std::uint64_t intention_transport_lifetime);

} // namespace tst::micropool
