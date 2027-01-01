// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Swap MicroPool contributors
#pragma once

#include "tst/micropool/block_lifecycle.hpp"
#include "tst/micropool/types.hpp"

#include <cstdint>
#include <string>
#include <string_view>

namespace tst::micropool {

enum class SubmissionTransportOutcome : std::uint8_t {
    not_submitted,
    accepted,
    rejected,
    unknown,
};

std::string_view describe(SubmissionTransportOutcome outcome) noexcept;

struct SubmissionAttemptEvidence {
    std::uint64_t generation = 0;
    std::uint64_t started_ms = 0;
    std::uint64_t finished_ms = 0;
    SubmissionTransportOutcome outcome = SubmissionTransportOutcome::not_submitted;
    bool request_fully_sent = false;
    bool response_received = false;
    bool transmission_started = false;
    std::uint64_t request_bytes_sent = 0;
    std::uint64_t response_bytes = 0;
    std::int64_t rpc_error_code = 0;
    std::string status;
    std::string detail;
    bool late = false;
};

enum class ReconciliationObservation : std::uint8_t {
    none,
    not_observable,
    alternative_chain,
    canonical,
    inconclusive_contradictory,
    stale_chain_changed,
    inconclusive_timeout,
    // MP-011A-R4D: coherent canonical-slot replacement evidence. The
    // candidate hash was absent by hash and a different canonical header was
    // observed at the exact candidate height under an unchanged trusted
    // synchronized chain snapshot.
    canonical_replaced,
};

std::string_view describe(ReconciliationObservation observation) noexcept;

// Why an inconclusive reconciliation observation was recorded. In-memory only
// (never persisted): `unclassified` is the default for records recovered from
// storage and is treated as a transient deferral until the next recheck sets
// a concrete cause. Only `contradictory_evidence` and `internal_failure` are
// genuine failures; retryable timeouts, daemon query failures and temporary
// daemon unsynchronization are transient deferrals.
enum class InconclusiveCause : std::uint8_t {
    unclassified,
    transient,
    contradictory_evidence,
    internal_failure,
};

constexpr bool is_genuine_reconciliation_failure(InconclusiveCause cause) noexcept {
    return cause == InconclusiveCause::contradictory_evidence ||
           cause == InconclusiveCause::internal_failure;
}

struct ChainTransitionEvidence {
    std::uint64_t observed_ms = 0;
    std::uint64_t chain_height = 0;
    Hash32 top_hash{};
    Hash32 candidate_hash{};
    std::uint64_t candidate_height = 0;
    // Nonzero only for canonical_replaced evidence: the different canonical
    // block hash observed at candidate_height on the fenced chain snapshot.
    Hash32 replacement_hash{};
    bool orphan_status = false;
    bool canonical = false;
    std::uint64_t confirmations = 0;
    std::uint64_t depth = 0;
    std::uint64_t unlock_time = 0;
    bool matured = false;
    BlockState state_before = BlockState::discovered;
    BlockState state_after = BlockState::discovered;
    std::string event;
    ReconciliationObservation observation = ReconciliationObservation::none;

    friend bool operator==(const ChainTransitionEvidence&,
                           const ChainTransitionEvidence&) = default;
};

} // namespace tst::micropool
