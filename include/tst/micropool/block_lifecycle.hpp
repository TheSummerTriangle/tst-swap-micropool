// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Swap MicroPool contributors
#pragma once

#include <cstdint>
#include <string_view>

namespace tst::micropool {

// Explicit block-submission lifecycle. Node acceptance is not chain
// confirmation, and a lost acknowledgment becomes unknown_outcome rather than
// permission to resubmit blindly. MP-005 extends the MP-001 primitive with
// explicit construction/admission/submission stages and recoverable
// reorganization transitions while preserving all legacy event semantics.
enum class BlockState {
    discovered,
    locally_verified,
    constructed,
    pending_durable_admission,
    awaiting_eligibility,
    admitted,
    submission_pending,
    submission_attempted,
    submission_not_sent,
    accepted,
    rejected,
    unknown_outcome,
    confirmed,
    orphaned,
    matured,
};

enum class BlockEvent {
    locally_verified,
    constructed,
    pending_durable_admission,
    awaiting_eligibility,
    admitted,
    submission_pending,
    submission_attempted,
    submission_not_sent,
    submission_accepted,
    submission_rejected,
    submission_outcome_unknown,
    block_confirmed,
    block_orphaned,
    block_reorganized_out,
    block_canonical_restored,
    block_matured,
    block_maturity_revoked,
};

class BlockLifecycle {
public:
    BlockState state() const noexcept { return state_; }
    std::uint64_t submission_attempts() const noexcept { return attempts_; }
    // Conservative at-most-once submission policy: the lifecycle primitive
    // never authorizes a blind retry of an attempted submission.
    bool can_retry_submission() const noexcept { return false; }
    bool reconcile_required() const noexcept { return state_ == BlockState::unknown_outcome; }
    bool apply(BlockEvent event) noexcept;

private:
    BlockState state_ = BlockState::discovered;
    std::uint64_t attempts_ = 0;
};

std::string_view describe(BlockState state) noexcept;
std::string_view describe(BlockEvent event) noexcept;

} // namespace tst::micropool
