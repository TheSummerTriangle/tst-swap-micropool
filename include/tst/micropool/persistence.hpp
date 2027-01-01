// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Swap MicroPool contributors
#pragma once

#include "tst/micropool/block_lifecycle.hpp"
#include "tst/micropool/block_submission.hpp"
#include "tst/micropool/candidate_admission.hpp"
#include "tst/micropool/jobs.hpp"
#include "tst/micropool/types.hpp"
#include "tst/micropool/recovery_shared.hpp"

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace tst::micropool {

namespace test_support {
struct PersistenceProbe;
}

enum class PersistenceOpenMode : std::uint8_t {
    open_or_create,
    create_new,
    open_existing,
};

// Highest nonce epoch a persistent database may reserve. Epochs at or above
// 2^31 are reserved for volatile (non-persistent) mode, whose lifetimes draw a
// random epoch from the upper half so that a volatile run can never collide
// with a persistent namespace (docs/NONCE-EPOCHS.md).
constexpr std::uint32_t MAX_PERSISTENT_NONCE_EPOCH = 0x7fffffffU;

struct PersistenceConfig {
    std::string database_path = "micropool.db";
    PersistenceOpenMode open_mode = PersistenceOpenMode::open_or_create;
    // WAL + synchronous=FULL are mandatory. Setting either to false is
    // rejected by initialize() (they are not toggles; see docs/PERSISTENCE.md).
    bool wal_mode = true;
    bool synchronous_full = true;
    std::size_t wal_autocheckpoint_pages = 1000;

    // Queue bounds. max_pending_commands bounds queued commands;
    // max_pending_completions bounds every outstanding command (queued, in
    // progress or with an uncollected completion). critical_reserve slots of
    // both are reserved for critical commands (submission intention, outcome,
    // safety latch); ordinary commands are refused with explicit backpressure
    // when only the reserve remains. Completions are never discarded.
    std::size_t max_pending_commands = 256;
    std::size_t max_pending_completions = 256;
    std::size_t critical_reserve = 16;

    // Durable storage bounds, enforced inside the write transaction. A write
    // that would exceed a bound is rolled back and reported as
    // rejected_storage_bound (non-critical); nothing past a bound is ever
    // committed, so the same configuration always recovers what it wrote.
    std::size_t max_candidates = 10000;
    std::size_t max_templates = 10000;
    std::size_t max_submission_attempts_per_candidate = 32;
    std::size_t max_chain_evidence_per_candidate = 64;
    std::size_t max_total_submission_attempts = 100000;
    std::size_t max_total_chain_evidence = 200000;
    // Retired (archived) candidate rows retained for reconciliation and
    // history. Active candidate/attempt/evidence bounds above count only
    // unarchived work. When the archive bound is exceeded the oldest retired
    // rows are pruned in the archive transaction; their canonical identity
    // remains in candidate_tombstones for durable duplicate protection.
    std::size_t max_archived_candidates = 4096;
    // Durable canonical-identity tombstones (hash + nonce8 epoch). This is a
    // separate lifetime capacity limit: when it is reached, archival fails
    // closed with explicit diagnostics. The operator raises the bound (or
    // migrates to a new database with a higher nonce floor); tombstones are
    // never silently discarded.
    std::size_t max_candidate_tombstones = 1000000;
    // Soft reserve: storage_soft_limit_reached is reported (and mining is
    // paused by the server) once fewer than this many candidate/template rows
    // remain, so in-flight found blocks can still be preserved.
    std::size_t admission_reserve = 2;

    // Durable process lifetime (clock domain) records retained; older rows are
    // pruned in the reservation transaction (informational history only).
    std::size_t max_lifetime_records = 4096;

    // Clear a durable storage-saturation latch at open (explicit operator
    // acknowledgement after raising bounds). Never deletes records and never
    // touches the nonce namespace.
    bool acknowledge_storage_saturation = false;

    bool integrity_check_on_open = true;
    std::uint64_t busy_timeout_ms = 5000;
    // 0 = SQLite default; positive values bound database pages (SQLITE_FULL
    // is then reported as rejected_storage_bound, never as corruption).
    std::uint64_t max_page_count = 0;

    // Archived (retired) candidate summaries loaded at recovery for continued
    // low-frequency reconciliation (newest first).
    std::size_t max_archived_summaries = 64;

    // Nonce namespace reservation (R3-A). A fresh database reserves
    // nonce_epoch_floor; recovery reserves max(floor, persisted + 1). Every
    // lifetime's allocator starts at nonce_first_sequence within its own
    // newly reserved epoch.
    std::uint32_t nonce_epoch_floor = 0;
    std::uint32_t nonce_first_sequence = 1;

    // R4 migration provenance (N-01). A pre-R4 database (schema v1/v2, or a
    // v3 database without the R4 provenance marker) has no trustworthy record
    // of the nonce epochs R2/R3 may have issued. Such a database is refused
    // unless the operator both acknowledges the legacy history and supplies a
    // floor strictly above every epoch ever used by it. The floor is folded
    // into the same recovery transaction as max(floor, persisted + 1).
    bool legacy_migration_acknowledged = false;
    std::optional<std::uint32_t> legacy_migration_nonce_floor;
};

struct PersistenceMetrics {
    bool healthy = true;
    int schema_version = 0;
    std::uint64_t database_size_bytes = 0;
    std::uint64_t wal_size_bytes = 0;
    std::uint64_t persisted_candidates = 0;
    std::uint64_t hot_candidates = 0;
    std::uint64_t archived_candidates = 0;
    std::uint64_t persisted_tombstones = 0;
    std::uint64_t persisted_submission_intentions = 0;
    std::uint64_t active_submission_intentions = 0;
    std::uint64_t persisted_attempts = 0;
    std::uint64_t active_attempts = 0;
    std::uint64_t persisted_evidence = 0;
    std::uint64_t active_evidence = 0;
    std::uint64_t unknown_outcomes = 0;
    std::uint64_t recovery_status = 0;
    std::uint32_t current_nonce_epoch = 0;
    std::uint32_t nonce_first_sequence = 1;
    std::uint64_t lifetime_seq = 0;
    std::uint32_t allocation_high_water_mark = 0;
    std::size_t command_queue_depth = 0;
    std::size_t completion_queue_depth = 0;
    std::size_t outstanding_commands = 0;
    std::uint64_t backpressure_refusals = 0;
    std::uint64_t rejected_writes = 0;
    std::uint64_t commit_latency_p50_ns = 0;
    std::uint64_t commit_latency_p95_ns = 0;
    std::uint64_t commit_latency_p99_ns = 0;
    std::uint64_t intention_commit_latency_p50_ns = 0;
    std::uint64_t intention_commit_latency_p95_ns = 0;
    std::uint64_t intention_commit_latency_p99_ns = 0;
    std::uint64_t recovery_latency_ms = 0;
    std::uint64_t startup_latency_ms = 0;
    std::uint64_t commit_errors = 0;
    std::uint64_t last_successful_commit_ms = 0;
    std::uint64_t persisted_templates = 0;
    std::uint64_t page_count = 0;
    bool storage_saturated_latch = false;
    bool storage_soft_limit_reached = false;
    bool last_integrity_check_ok = false;
    std::string mining_pause_reason;
};

// Owner-readable durable counters, published by the worker after each commit.
struct PersistenceCounters {
    std::uint64_t candidates = 0;      // all candidate rows (hot + archived)
    std::uint64_t hot_candidates = 0;  // unarchived (active) rows
    std::uint64_t archived_candidates = 0;
    std::uint64_t tombstones = 0;
    std::uint64_t templates = 0;
    std::uint64_t attempts = 0;        // all attempt rows
    std::uint64_t active_attempts = 0; // attempts attached to hot candidates
    std::uint64_t evidence = 0;        // all evidence rows
    std::uint64_t active_evidence = 0; // evidence attached to hot candidates
    std::uint64_t page_count = 0;
    bool soft_limit_reached = false;
    std::string soft_limit_reason;
};

// ---------------------------------------------------------------------------
// Schema version and metadata
// ---------------------------------------------------------------------------

// v6 (MP-011A-R4D): additive chain_evidence.replacement_hash for explicit
// verified canonical-replacement evidence.
// v5 (MP-007B P1-D): unique candidate_tombstones(admission_sequence) index.
// v4 (MP-006-R4): database provenance marker, canonical-identity tombstones,
// separate active/retired capacity. v1/v2/v3 databases are migrated
// transactionally on open only when their nonce provenance is established.
constexpr int CURRENT_SCHEMA_VERSION = 6;

// R3-C bound arithmetic shared by the store, the server configuration and
// the tests. Every admitted-but-unfinished block may need this many durable
// chain-evidence rows; the evidence soft limit keeps admission_reserve such
// lifecycles available before mining pauses.
constexpr std::uint64_t PERSISTENCE_EVIDENCE_RESERVE_PER_CANDIDATE = 8;
constexpr std::uint64_t MIN_CHAIN_EVIDENCE_PER_CANDIDATE = 8;
constexpr std::string_view SCHEMA_VERSION_KEY = "schema_version";
constexpr std::string_view NONCE_EPOCH_KEY = "nonce_epoch";
constexpr std::string_view NONCE_SEQUENCE_KEY = "nonce_sequence";

// ---------------------------------------------------------------------------
// Persistent records (untrusted on read; validated by recovery)
// ---------------------------------------------------------------------------

struct PersistedTemplate {
    std::string template_id;
    Hash32 content_digest{};
    std::uint64_t height = 0;
    Hash32 previous_hash{};
    UInt128 network_difficulty{};
    Bytes pre_pow_prefix;
    Bytes original_blob;
    Bytes hashing_blob;
    BlockHeaderFields header{};
    std::uint64_t coinbase_height = 0;
    std::uint64_t miner_tx_unlock_time = 0;
    Bytes miner_tx;
    Hash32 miner_tx_hash{};
    std::vector<Hash32> tx_hashes;
    Hash32 transaction_tree_root{};
};

struct PersistedCandidate {
    std::uint64_t admission_sequence = 0;
    Hash32 canonical_block_hash{};
    Hash32 pow_hash{};
    Hash32 cycle_digest{};
    std::uint64_t height = 0;
    Hash32 previous_hash{};
    std::string template_id;
    Hash32 template_content_digest{};
    std::uint64_t nonce8 = 0;
    std::uint32_t search_nonce = 0;
    ProofEdges proof{};
    UInt128 share_difficulty{};
    UInt128 network_difficulty{};
    Bytes pre_pow;
    Bytes serialized_block;
    Bytes hashing_blob;
    std::uint64_t miner_tx_unlock_time = 0;
    SessionId session{};
    std::uint64_t job_generation = 0;
    WireId wire_id;
    CandidateParentClass admission_parent_class = CandidateParentClass::unknown_parent;
    std::uint64_t authority_generation = 0;
    std::uint64_t daemon_generation = 0;
    // Informational monotonic time in the admitting lifetime's clock domain.
    std::uint64_t admitted_ms = 0;
    std::uint64_t admitted_lifetime = 0;
    std::uint64_t admitted_wall_ms = 0;
    BlockState lifecycle_state = BlockState::admitted;
    std::uint64_t submission_attempts = 0;
    std::uint64_t confirmations = 0;
    std::uint64_t chain_height = 0;
    bool canonical = false;
    bool matured = false;
    bool eligibility_failed = false;
    std::string last_eligibility_failure;
    ReconciliationObservation last_observation = ReconciliationObservation::none;
};

struct PersistedSubmissionAttempt {
    std::uint64_t candidate_admission_sequence = 0;
    std::uint64_t attempt_generation = 0;
    // Monotonic, in the clock domain of `lifetime` (informational only).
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
    std::uint64_t controller_lifetime = 0;
    std::uint64_t transport_lifetime = 0;
    std::uint64_t lifetime = 0;      // process lifetime (clock domain); 0 = legacy
    std::uint64_t finished_wall_ms = 0;
};

struct PersistedChainEvidence {
    std::uint64_t candidate_admission_sequence = 0;
    // Durable insertion row id (AUTOINCREMENT); recovery requires it to agree
    // with evidence_index order. Informational for writers (assigned by SQLite).
    std::uint64_t row_id = 0;
    // Durable ordering key: 1-based, contiguous per candidate, allocated in
    // the same transaction as the row. Timestamps never order evidence.
    std::uint64_t evidence_index = 0;
    std::uint64_t observed_ms = 0;      // monotonic, informational, clock domain = lifetime
    std::uint64_t lifetime = 0;         // 0 = legacy (pre-v3)
    std::uint64_t observed_wall_ms = 0; // wall clock for display only
    std::uint64_t chain_height = 0;
    Hash32 top_hash{};
    Hash32 candidate_hash{};
    std::uint64_t candidate_height = 0;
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
};

// Compact summary of a retired (archived) candidate. Archived rows keep their
// canonical identity, nonce8, proof identity, intention, attempt and evidence
// rows; only the bulky serialized block/pre_pow/hashing blobs are compacted.
struct PersistedArchivedCandidate {
    std::uint64_t admission_sequence = 0;
    Hash32 canonical_block_hash{};
    std::uint64_t height = 0;
    Hash32 previous_hash{};
    std::uint64_t nonce8 = 0;
    std::uint64_t miner_tx_unlock_time = 0;
    BlockState lifecycle_state = BlockState::matured;
    std::uint64_t confirmations = 0;
    std::uint64_t chain_height = 0;
    bool canonical = false;
    bool matured = false;
    std::uint64_t submission_attempts = 0;
    std::uint64_t compacted_bytes_remaining = 0; // must be 0 for archived rows
    bool had_intention = false;
    bool has_attempt = false;
    std::uint64_t attempt_count = 0;
    SubmissionTransportOutcome attempt_outcome = SubmissionTransportOutcome::not_submitted;
    std::uint64_t evidence_count = 0;
    BlockState first_evidence_state_before = BlockState::discovered;
    BlockState last_evidence_state_after = BlockState::discovered;
    bool last_evidence_canonical = false;
    std::string archive_reason;
    std::uint64_t archived_lifetime = 0;
};


// ---------------------------------------------------------------------------
// Recovery result (untrusted rows; never authoritative until validated)
// ---------------------------------------------------------------------------

struct RecoveryResult {
    RecoveryStatus status = RecoveryStatus::clean_start;
    std::string error;
    std::vector<PersistedTemplate> recovered_templates;
    std::vector<PersistedCandidate> recovered_candidates;      // hot (archived=0)
    std::vector<PersistedSubmissionAttempt> recovered_attempts;
    std::vector<PersistedChainEvidence> recovered_evidence;
    std::vector<PersistedSubmissionIntention> recovered_intentions;
    std::vector<PersistedArchivedCandidate> archived_candidates; // newest summaries
    ArchivedTotals archived_totals;
    PersistenceCounters durable_counts;
    // Highest admission sequence over ALL durable candidates (hot and
    // archived); the controller continues strictly after it.
    std::uint64_t max_admission_sequence = 0;
    std::uint64_t lifetime_seq = 0;
    bool storage_saturation_acknowledged = false;
    // Reservation committed for THIS lifetime (the only namespace the
    // allocator may use).
    PersistedNonceEpoch nonce_epoch;
    // Reservation found on disk before this lifetime's reservation.
    std::optional<PersistedNonceEpoch> previous_nonce_epoch;
    std::uint32_t max_candidate_epoch = 0;
    bool any_candidate = false;
    bool nonce_floor_superseded = false; // persisted+1 > configured floor
    bool storage_saturated_latch = false;
    std::string storage_saturation_reason;
    std::uint64_t recovery_duration_ms = 0;
};

// ---------------------------------------------------------------------------
// Persistence worker commands
// ---------------------------------------------------------------------------

enum class PersistenceCommandType : std::uint8_t {
    admit_candidate,
    record_submission_intention,
    record_submission_outcome,
    record_chain_evidence,
    update_candidate_lifecycle,
    reserve_nonce_epoch, // monotonic advance only (never used to re-enter a namespace)
    record_storage_saturation,
    archive_candidate,
    checkpoint,
    integrity_check,
    shutdown
};

// Commands that must never be refused while the reserve has capacity.
bool persistence_command_is_critical(PersistenceCommandType type) noexcept;

struct PersistenceConfig;
// Empty when the configuration is acceptable; otherwise the reason it is
// refused at startup (R3-C: bounds that could never record one block
// lifecycle, or that would pause on an empty database, are refused).
std::string validate_persistence_config(const PersistenceConfig& config);

struct PersistenceCommand {
    PersistenceCommandType type = PersistenceCommandType::shutdown;
    std::shared_ptr<const AdmittedCandidate> admitted_candidate;
    std::uint64_t candidate_admission_sequence = 0;
    std::uint64_t attempt_generation = 0;
    std::uint64_t controller_lifetime = 0;
    std::uint64_t transport_lifetime = 0;
    std::uint64_t height = 0;
    Hash32 parent_hash{};
    UInt128 network_difficulty{};
    std::uint64_t authority_generation = 0;
    std::uint64_t deadline_ms = 0;
    std::uint64_t gate_epoch = 0;
    std::optional<PersistedSubmissionAttempt> attempt_evidence;
    std::optional<PersistedChainEvidence> chain_evidence;
    BlockState new_state = BlockState::discovered;
    // For update_candidate_lifecycle: the state the durable row must hold
    // before the update (precondition), when set.
    std::optional<BlockState> expected_state;
    std::uint64_t confirmations = 0;
    std::uint64_t chain_height = 0;
    bool canonical = false;
    bool matured = false;
    std::uint32_t new_epoch = 0;
    std::uint32_t first_sequence = 1;
    bool storage_saturated = false;
    std::string storage_saturation_reason;
    std::string archive_reason;
    // Legacy completion (success flag + diagnostic); invoked on the owner loop.
    std::function<void(bool success, std::string error)> completion;
    // Classified completion; invoked on the owner loop. Preferred.
    PersistenceCompletion result_completion;
    // Worker-thread completion for synchronous internal calls.
    std::function<void(bool success, std::string error)> sync_completion;
};

// ---------------------------------------------------------------------------
// Public persistence interface (owner-loop facing)
// ---------------------------------------------------------------------------

class Persistence {
public:
    explicit Persistence(PersistenceConfig config);
    ~Persistence();

    Persistence(const Persistence&) = delete;
    Persistence& operator=(const Persistence&) = delete;
    Persistence(Persistence&&) = delete;
    Persistence& operator=(Persistence&&) = delete;

    // Acquire the exclusive lock, verify pragmas, run integrity check and
    // recovery, durably reserve this lifetime's nonce namespace and start the
    // worker. Must be called before any other method.
    RecoveryResult initialize();

    // Non-blocking bounded submit. Returns false when the command was NOT
    // enqueued (explicit backpressure or critical failure); the command is
    // then positively not committed and its completion is not invoked.
    bool submit_command(PersistenceCommand&& command);

    // Free queue slots available to a command of the given priority. The
    // owner loop is the only producer, so a positive answer guarantees the
    // next submit of that priority is accepted (barring a critical failure).
    std::size_t available_slots(PersistencePriority priority) const noexcept;

    std::size_t poll_completions();

    bool checkpoint(std::uint64_t timeout_ms = 5000);

    // Asynchronous durable latch: queued as a critical command; completion
    // (owner loop) reports the classified result. Never blocks the caller.
    bool set_storage_saturation_async(bool storage_saturated,
                                      const std::string& reason,
                                      PersistenceCompletion completion);

    bool integrity_check(std::string& error);

    PersistenceMetrics metrics() const;
    PersistenceCounters counters() const;
    PersistenceCapacity capacity() const;

    void set_critical_failure_handler(std::function<void(const std::string&)> handler);

    // MP-007B P1-A: invoked from the worker after every command finishes
    // (completion queued or slot released) and after a critical failure
    // latches, so the owner loop wakes instead of polling. Non-blocking.
    void set_owner_wake(std::function<void()> notify);

    void shutdown();

    bool healthy() const noexcept;

    // The committed reservation for this lifetime.
    std::uint32_t current_nonce_epoch() const noexcept;
    std::uint32_t next_nonce_sequence() const noexcept;
    std::uint64_t current_lifetime() const noexcept;

private:
    friend struct test_support::PersistenceProbe;
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

std::string_view describe(PersistenceWriteStatus status) noexcept;

} // namespace tst::micropool
