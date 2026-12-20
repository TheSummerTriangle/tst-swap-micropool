// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Swap MicroPool contributors
#include "tst/micropool/block_lifecycle.hpp"

namespace tst::micropool {

bool BlockLifecycle::apply(BlockEvent event) noexcept {
    switch (event) {
    case BlockEvent::locally_verified:
        if (state_ != BlockState::discovered) return false;
        state_ = BlockState::locally_verified;
        return true;
    case BlockEvent::constructed:
        if (state_ != BlockState::locally_verified) return false;
        state_ = BlockState::constructed;
        return true;
    case BlockEvent::pending_durable_admission:
        if (state_ != BlockState::constructed) return false;
        state_ = BlockState::pending_durable_admission;
        return true;
    case BlockEvent::admitted:
        if (state_ != BlockState::pending_durable_admission &&
            state_ != BlockState::awaiting_eligibility)
            return false;
        state_ = BlockState::admitted;
        return true;
    case BlockEvent::awaiting_eligibility:
        if (state_ != BlockState::admitted)
            return false;
        state_ = BlockState::awaiting_eligibility;
        return true;
    case BlockEvent::submission_pending:
        if (state_ != BlockState::admitted) return false;
        state_ = BlockState::submission_pending;
        return true;
    case BlockEvent::submission_attempted:
        if (state_ != BlockState::locally_verified &&
            state_ != BlockState::admitted &&
            state_ != BlockState::submission_pending)
            return false;
        state_ = BlockState::submission_attempted;
        ++attempts_;
        return true;
    case BlockEvent::submission_not_sent:
        if (state_ != BlockState::submission_attempted) return false;
        state_ = BlockState::submission_not_sent;
        return true;
    case BlockEvent::submission_accepted:
        if (state_ != BlockState::submission_attempted &&
            state_ != BlockState::unknown_outcome)
            return false;
        state_ = BlockState::accepted;
        return true;
    case BlockEvent::submission_rejected:
        if (state_ != BlockState::submission_attempted &&
            state_ != BlockState::unknown_outcome)
            return false;
        state_ = BlockState::rejected;
        return true;
    case BlockEvent::submission_outcome_unknown:
        if (state_ != BlockState::submission_attempted) return false;
        state_ = BlockState::unknown_outcome;
        return true;
    case BlockEvent::block_confirmed:
        if (state_ != BlockState::accepted && state_ != BlockState::unknown_outcome)
            return false;
        state_ = BlockState::confirmed;
        return true;
    case BlockEvent::block_orphaned:
        if (state_ != BlockState::accepted && state_ != BlockState::unknown_outcome &&
            state_ != BlockState::confirmed)
            return false;
        state_ = BlockState::orphaned;
        return true;
    case BlockEvent::block_reorganized_out:
        if (state_ != BlockState::accepted && state_ != BlockState::unknown_outcome &&
            state_ != BlockState::confirmed && state_ != BlockState::matured)
            return false;
        state_ = BlockState::orphaned;
        return true;
    case BlockEvent::block_canonical_restored:
        if (state_ != BlockState::orphaned && state_ != BlockState::rejected &&
            state_ != BlockState::submission_not_sent)
            return false;
        state_ = BlockState::confirmed;
        return true;
    case BlockEvent::block_matured:
        if (state_ != BlockState::confirmed) return false;
        state_ = BlockState::matured;
        return true;
    case BlockEvent::block_maturity_revoked:
        if (state_ != BlockState::matured) return false;
        state_ = BlockState::confirmed;
        return true;
    }
    return false;
}

std::string_view describe(BlockState state) noexcept {
    switch (state) {
    case BlockState::discovered: return "discovered";
    case BlockState::locally_verified: return "locally_verified";
    case BlockState::constructed: return "constructed";
    case BlockState::pending_durable_admission: return "pending_durable_admission";
    case BlockState::awaiting_eligibility: return "awaiting_eligibility";
    case BlockState::admitted: return "admitted";
    case BlockState::submission_pending: return "submission_pending";
    case BlockState::submission_attempted: return "submission_attempted";
    case BlockState::submission_not_sent: return "submission_not_sent";
    case BlockState::accepted: return "accepted";
    case BlockState::rejected: return "rejected";
    case BlockState::unknown_outcome: return "unknown_outcome";
    case BlockState::confirmed: return "confirmed";
    case BlockState::orphaned: return "orphaned";
    case BlockState::matured: return "matured";
    }
    return "unknown block state";
}

std::string_view describe(BlockEvent event) noexcept {
    switch (event) {
    case BlockEvent::locally_verified: return "locally_verified";
    case BlockEvent::constructed: return "constructed";
    case BlockEvent::pending_durable_admission: return "pending_durable_admission";
    case BlockEvent::awaiting_eligibility: return "awaiting_eligibility";
    case BlockEvent::admitted: return "admitted";
    case BlockEvent::submission_pending: return "submission_pending";
    case BlockEvent::submission_attempted: return "submission_attempted";
    case BlockEvent::submission_not_sent: return "submission_not_sent";
    case BlockEvent::submission_accepted: return "submission_accepted";
    case BlockEvent::submission_rejected: return "submission_rejected";
    case BlockEvent::submission_outcome_unknown: return "submission_outcome_unknown";
    case BlockEvent::block_confirmed: return "block_confirmed";
    case BlockEvent::block_orphaned: return "block_orphaned";
    case BlockEvent::block_reorganized_out: return "block_reorganized_out";
    case BlockEvent::block_canonical_restored: return "block_canonical_restored";
    case BlockEvent::block_matured: return "block_matured";
    case BlockEvent::block_maturity_revoked: return "block_maturity_revoked";
    }
    return "unknown block event";
}

} // namespace tst::micropool
