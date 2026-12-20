// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Swap MicroPool contributors
#pragma once

#include "tst/micropool/block_lifecycle.hpp"
#include "tst/micropool/candidate_admission.hpp"
#include "tst/micropool/types.hpp"

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace tst::micropool {

// Shared types used by both persistence and recovery modules.

enum class RecoveryStatus : std::uint8_t {
    clean_start,
    interrupted_initialization,
    recovered_from_crash,
    database_corrupt,
    schema_mismatch,
    unsupported_schema_version,
    lock_contention,
    permission_denied,
    disk_full,
    io_error,
    open_mode_mismatch,
    // A durable count exceeds the configured bound (bound lowered by the
    // operator). Fail closed without modifying the database; raising the
    // bound is the remedy (never deleting the database).
    storage_bound_exceeded,
    // The persistent nonce namespace cannot advance (epoch would exceed
    // MAX_PERSISTENT_NONCE_EPOCH).
    nonce_namespace_exhausted,
    // A persisted candidate's nonce epoch is not covered by the persisted
    // reservation (rollback, cloning or forgery suspected).
    nonce_namespace_inconsistent,
    // The persistence configuration is unsafe (e.g. WAL or synchronous=FULL
    // disabled, zero bounds, first sequence 0).
    configuration_invalid,
    // A legacy (pre-R4) database was presented without trustworthy nonce
    // provenance (explicit acknowledgement and nonce floor). Fail closed
    // before reserving an epoch or issuing work.
    unsafe_migration_refused,
};

std::string_view describe(RecoveryStatus status) noexcept;

// True for statuses after which the server must refuse to start.
bool recovery_status_is_fatal(RecoveryStatus status) noexcept;

struct PersistedNonceEpoch {
    std::uint32_t epoch = 0;
    std::uint32_t next_sequence = 1; // first sequence of this lifetime's epoch
    std::uint64_t allocated_count = 0;
    std::uint64_t reserved_at_ms = 0; // informational (lifetime clock domain)
    std::uint64_t process_start_ms = 0; // wall clock, informational
    std::uint64_t lifetime_seq = 0;
};

struct PersistedSubmissionIntention {
    std::uint64_t candidate_admission_sequence = 0;
    Hash32 canonical_block_hash{};
    std::uint64_t attempt_generation = 0;
    std::uint64_t controller_lifetime = 0;
    std::uint64_t transport_lifetime = 0;
    std::uint64_t height = 0;
    Hash32 parent_hash{};
    UInt128 network_difficulty{};
    std::uint64_t authority_generation = 0;
    std::uint64_t deadline_ms = 0; // monotonic, lifetime clock domain
    std::uint64_t gate_epoch = 0;
    std::uint64_t created_ms = 0;  // monotonic, lifetime clock domain
    std::uint64_t lifetime = 0;    // 0 = legacy (pre-v3)
    std::uint64_t created_wall_ms = 0;
};

// Lifetime totals of retired (archived) candidates by final state; durable
// reward accounting survives archival.
struct ArchivedTotals {
    std::uint64_t total = 0;
    std::uint64_t matured = 0;
    std::uint64_t confirmed = 0;
    std::uint64_t orphaned = 0;
    std::uint64_t rejected = 0;
    std::uint64_t not_sent = 0;
    std::uint64_t abandoned_stale = 0;
};

// Classified result of a durable write. Only `committed` means the record is
// durable. Every other status means the transaction was rolled back (or never
// started): the record is positively NOT durable.
enum class PersistenceWriteStatus : std::uint8_t {
    committed,
    // Not enqueued: explicit bounded backpressure. Retry later.
    not_enqueued_backpressure,
    // Rolled back: canonical identity already durable (historical duplicate).
    rejected_duplicate,
    // Rolled back: a configured durable storage bound (or the page limit /
    // SQLITE_FULL) would be exceeded. Latch saturation; do not retry blindly.
    rejected_storage_bound,
    // Rolled back: the durable write path's independent validation refused
    // the candidate (invalid proof/target/binding/namespace).
    rejected_invalid_candidate,
    // Rolled back: the durable row did not satisfy the command precondition
    // (e.g. archive of a candidate that is no longer archivable).
    rejected_precondition,
    // Storage/integrity failure: persistence is latched unhealthy.
    critical_failure,
};

struct PersistenceWriteResult {
    PersistenceWriteStatus status = PersistenceWriteStatus::critical_failure;
    std::string error;
    // Archive completions: admission sequences whose durable archived rows
    // (and children) were pruned by this transaction. The owner loop removes
    // them from in-memory reconciliation.
    std::vector<std::uint64_t> pruned_archived_sequences;
    PersistenceWriteResult() = default;
    PersistenceWriteResult(PersistenceWriteStatus s, std::string e)
        : status(s), error(std::move(e)) {}
    bool committed() const noexcept {
        return status == PersistenceWriteStatus::committed;
    }
};

using PersistenceCompletion = std::function<void(const PersistenceWriteResult&)>;

enum class PersistencePriority : std::uint8_t {
    normal,
    critical,
};

// Owner-loop view of durable capacity. Remaining counts already subtract
// writes that are queued but not yet committed, so a positive value is a
// guarantee for the owner loop (the only producer).
struct PersistenceCapacity {
    bool available = false; // false when no persistence is configured
    bool healthy = true;
    std::size_t critical_slots = 0;
    std::size_t normal_slots = 0;
    std::uint64_t candidates_remaining = 0;
    std::uint64_t templates_remaining = 0;
    std::uint64_t evidence_remaining = 0;
    std::uint64_t attempts_remaining = 0;
    std::uint64_t archived_remaining = 0;
    std::uint64_t tombstones_remaining = 0;
    std::uint64_t archived_evidence_remaining = 0;
    std::uint64_t evidence_per_candidate_limit = 0;
    bool soft_limit_reached = false;
    std::string soft_limit_reason;
};

} // namespace tst::micropool
