// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Swap MicroPool contributors
#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "tst/micropool/chain_rules.hpp"

namespace tst::micropool {

// Shared read-only telemetry model consumed by the headless server snapshot
// writer and the optional Mocha terminal monitor. It is presentation data
// only: every proof, job, share and block authority decision remains on the
// server owner loop and existing receipts/metrics structures.
inline constexpr std::uint64_t kPoolTelemetrySchemaVersion = 2;
inline constexpr std::uint64_t kPoolTelemetryLegacySchemaVersion = 1;
// Recent-window capacity for server-side share processing latency samples.
// The window is bounded so latency telemetry adds fixed, tiny overhead.
inline constexpr std::size_t kShareLatencySampleCapacity = 256;

// Display-only counters by stale response reason. These never affect share
// credit, settlement, job expiry, or proof acceptance.
struct StaleReasonTelemetry {
    std::uint64_t expired = 0;
    std::uint64_t superseded_same_height = 0;
    std::uint64_t height_advanced = 0;
    std::uint64_t reorg = 0;
    std::uint64_t replay_saturated = 0;
    std::uint64_t session_closed = 0;
    std::uint64_t mining_paused = 0;
    std::uint64_t settlement_failed = 0;
    std::uint64_t mismatched = 0;
};

// Server process resource telemetry. Every field is optional: a platform or
// failed measurement reports null, never an invented zero.
struct ProcessTelemetry {
    // Process CPU time / elapsed wall time since the previous sample
    // (100% = one core). Null until a second sample is available.
    std::optional<double> cpu_percent;
    std::optional<std::uint64_t> cpu_user_ms;
    std::optional<std::uint64_t> cpu_system_ms;
    std::optional<std::uint64_t> resident_bytes;
};

// Server worker capacity gauges from the active server configuration.
struct CapacityTelemetry {
    std::uint64_t max_connections = 0;
    std::uint64_t connections_active = 0;
    std::uint64_t max_authenticated_sessions = 0;
    std::uint64_t authenticated_sessions = 0;
};

struct PoolStatusTelemetry {
    std::uint64_t uptime_ms = 0;
    std::uint64_t connections_total = 0;
    std::uint64_t connections_active = 0;
    std::uint64_t authenticated_sessions = 0;
    std::uint64_t login_ok = 0;
    std::uint64_t login_rejected = 0;
    std::uint64_t auth_timeouts = 0;
    std::uint64_t idle_timeouts = 0;
    std::uint64_t jobs_issued = 0;
    std::uint64_t job_broadcasts = 0;
    std::uint64_t jobs_expired = 0;
    std::uint64_t jobs_invalidated = 0;
    std::uint64_t accepted_shares = 0;
    std::uint64_t rejected_shares = 0;
    std::uint64_t stale_shares = 0;
    std::uint64_t timestamp_predecessor_credits = 0;
    std::uint64_t duplicate_submissions = 0;
    std::uint64_t mismatched_submissions = 0;
    std::uint64_t verification_limited = 0;
    std::uint64_t verification_deferred = 0;
    std::uint64_t transport_errors = 0;
    std::uint64_t protocol_errors = 0;
    std::uint64_t queue_saturation = 0;
    std::uint64_t template_admissions = 0;
    std::uint64_t template_rejections = 0;
    std::uint64_t template_publications = 0;
    std::uint64_t template_refreshes = 0;
    std::uint64_t template_reorganizations = 0;
    std::uint64_t template_unavailable = 0;
    std::uint64_t template_expired = 0;
    std::uint64_t authoritative_tip_changes = 0;
    // Display-only estimate basis: sum of uniquely settled accepted share
    // difficulties. Never used for proof validation or accounting authority.
    // Stale shares are represented only by the counters above/below.
    double accepted_work_total = 0.0;
    StaleReasonTelemetry stale_reasons;
    bool mining_paused = false;
    std::string mining_pause_reason;
    std::uint64_t mining_pause_events = 0;
    std::uint64_t mining_resume_events = 0;
    std::uint64_t mining_paused_total_ms = 0;
    std::uint64_t current_pause_ms = 0;
    std::uint64_t resume_job_broadcasts = 0;
    // Server-side submit processing latency (verification + settlement +
    // response queueing on the owner loop) over a bounded recent window of
    // kShareLatencySampleCapacity completed submissions. This is not network
    // round-trip latency.
    std::uint64_t share_latency_samples = 0;
    std::uint64_t share_latency_last_ns = 0;
    std::uint64_t share_latency_avg_ns = 0;
    std::uint64_t share_latency_p95_ns = 0;
    std::uint64_t share_latency_max_ns = 0;
};

struct WorkerTelemetry {
    std::uint64_t session_id = 0;
    std::string login;
    bool connected = true;
    std::string fixed_difficulty = "1";
    std::uint64_t connected_ms = 0;
    std::uint64_t jobs_issued = 0;
    std::uint64_t accepted_shares = 0;
    std::uint64_t rejected_shares = 0;
    std::uint64_t stale_shares = 0;
    std::uint64_t duplicate_submissions = 0;
    std::uint64_t mismatched_submissions = 0;
    double accepted_work = 0.0;
    // Compatibility alias for the estimated effective rate computed from
    // uniquely settled accepted work over the worker's elapsed connection time.
    double credited_graphrate_average = 0.0;
    double estimated_graphrate_average = 0.0;
    StaleReasonTelemetry stale_reasons;
    // Age of the last connection read/write/dispatch activity; null when the
    // session's connection activity is unavailable.
    std::optional<std::uint64_t> last_activity_age_ms;
};

struct BlockTelemetryRecord {
    std::uint64_t admission_sequence = 0;
    std::string block_hash;
    std::uint64_t height = 0;
    std::optional<std::uint64_t> discovered_unix_ms;
    std::string state;
    std::uint64_t confirmations = 0;
    std::uint64_t chain_height = 0;
    bool canonical = false;
    bool matured = false;
    std::uint64_t submission_attempts = 0;
    std::string template_id;
    bool eligibility_failed = false;
    std::string last_eligibility_failure;
    bool archived = false;
};

struct BlockTelemetry {
    bool mock = true;
    bool mainnet = false;
    std::uint64_t candidates_discovered = 0;
    std::uint64_t candidates_admitted = 0;
    std::uint64_t submission_attempts = 0;
    std::uint64_t daemon_accepted = 0;
    std::uint64_t daemon_rejected = 0;
    std::uint64_t unknown_outcomes = 0;
    std::uint64_t confirmed_blocks = 0;
    std::uint64_t matured_blocks = 0;
    std::uint64_t orphaned_blocks = 0;
    std::uint64_t duplicate_candidates = 0;
    std::uint64_t alternative_proofs = 0;
    std::uint64_t eligibility_failures = 0;
    // Live count of candidates currently blocked on eligibility; absent in
    // older snapshots, which retain the cumulative red fallback.
    std::optional<std::uint64_t> current_eligibility_failures;
    // Subset of the live gauge that is a genuine failure (integrity,
    // fixture/configuration or difficulty inconsistency); the remainder are
    // normal pending deferrals. Absent in older snapshots.
    std::optional<std::uint64_t> genuine_eligibility_failures;
    std::uint64_t reconciliation_errors = 0;
    std::optional<std::uint64_t> unresolved_reconciliation_failures;
    // Subset of the unresolved gauge that is a genuine failure (contradictory
    // chain evidence or internal enqueue failure). Absent in older snapshots,
    // in which case every unresolved record is presented as a pending recheck.
    std::optional<std::uint64_t> genuine_reconciliation_failures;
    // Additive MP-011A-R4D gauges: unresolved hash absence and pending
    // verified canonical-replacement observations. Absent in older snapshots.
    std::optional<std::uint64_t> unresolved_absence_reconciliation;
    std::optional<std::uint64_t> pending_canonical_replacement;
    // Authoritative expected block reward in atomic XWP units (1e12/XWP)
    // from the current template path; absent when unavailable.
    std::optional<std::uint64_t> block_reward_atomic;
    // Display-only block effort ratios (1.0 = 100%) normalized per accepted
    // share by its job network difficulty. Current is null when unknown after
    // restart or before reliable pool-round tracking; average is null until a
    // pool round completes in this process.
    std::optional<double> current_effort_ratio;
    std::optional<double> average_effort_ratio;
    std::uint64_t completed_effort_rounds = 0;
    std::uint64_t total_candidates = 0;
    std::uint64_t current_admitted = 0;
    std::uint64_t current_submission_pending = 0;
    std::uint64_t current_confirmed = 0;
    std::uint64_t current_matured = 0;
    std::uint64_t current_orphaned = 0;
    std::uint64_t current_rejected = 0;
    // Additive archived lifecycle counts across retained archived rows.
    // Absent in older snapshots; explicit zero is preserved when present.
    std::optional<std::uint64_t> archived_total;
    std::optional<std::uint64_t> archived_confirmed;
    std::optional<std::uint64_t> archived_matured;
    std::optional<std::uint64_t> archived_orphaned;
    std::optional<std::uint64_t> archived_rejected;
    std::optional<std::uint64_t> archived_not_sent;
    std::optional<std::uint64_t> archived_abandoned_stale;
    std::vector<BlockTelemetryRecord> candidates;
};

struct DaemonTelemetry {
    bool present = false;
    std::string state = "fixture";
    bool connected = false;
    bool synchronized = false;
    bool status_fresh = false;
    bool template_available = false;
    bool template_fresh = false;
    bool tip_authorized = false;
    bool reconnecting = false;
    bool daemon_offline = false;
    std::optional<std::uint64_t> observed_height;
    std::optional<std::uint64_t> target_height;
    std::string top_block_hash;
    std::string template_id;
    std::string expected_nettype;
    std::string observed_nettype;
    std::string last_error;
    std::uint64_t template_publishes = 0;
    std::uint64_t template_refreshes = 0;
    std::uint64_t reconnects = 0;
    std::uint64_t timeouts = 0;
    std::uint64_t connect_errors = 0;
    std::uint64_t rpc_errors = 0;
    std::uint64_t tip_changes = 0;
    std::uint64_t reorganizations = 0;
    std::uint64_t nettype_mismatches = 0;
    std::uint64_t rpc_latency_last_ns = 0;
    // Additive MP-011B status detail: distinguishes unavailable daemon,
    // missing peers and active synchronization. Empty in older snapshots.
    std::string sync_reason;
    std::uint64_t outgoing_connections = 0;
    std::uint64_t incoming_connections = 0;
};

struct PersistenceTelemetry {
    bool enabled = false;
    bool healthy = true;
    int schema_version = 0;
    std::uint64_t persisted_candidates = 0;
    std::uint64_t persisted_templates = 0;
    std::uint64_t persisted_submission_intentions = 0;
    std::uint64_t persisted_attempts = 0;
    std::uint64_t persisted_evidence = 0;
    std::uint64_t archived_candidates = 0;
    std::uint64_t commit_errors = 0;
    std::uint64_t commit_latency_p99_ns = 0;
    std::uint64_t database_size_bytes = 0;
    std::uint64_t wal_size_bytes = 0;
    std::uint64_t recovery_status = 0;
    std::uint32_t current_nonce_epoch = 0;
    std::uint32_t allocation_high_water_mark = 0;
    std::uint64_t command_queue_depth = 0;
    std::uint64_t completion_queue_depth = 0;
    bool storage_saturated_latch = false;
    bool last_integrity_check_ok = false;
    std::string mining_pause_reason;
};

struct NetworkTelemetry {
    std::string difficulty;
    std::optional<std::uint64_t> height;
    std::string template_id;
    std::string top_block_hash;
    std::string nettype;
    std::optional<std::uint64_t> template_age_ms;
};

struct PoolTelemetrySnapshot {
    std::uint64_t schema_version = kPoolTelemetrySchemaVersion;
    std::string source = "pool";
    std::uint64_t generated_unix_ms = 0;
    bool process_active = true;
    std::string status = "running";
    std::string mode = "mock";
    bool mock = true;
    bool live_isolated = false;
    bool mainnet = false;
    std::string daemon_submission = "false";
    std::string bind_address = "127.0.0.1";
    std::uint16_t port = 0;
    std::string template_source = "fixture";
    std::uint64_t uptime_ms = 0;
    // Configured snapshot writer interval; 0 when unknown.
    std::uint64_t snapshot_interval_ms = 0;
    double estimated_graphrate_average = 0.0;
    // Compatibility alias; equals estimated_graphrate_average because only
    // uniquely settled accepted work contributes to the effective rate.
    double credited_graphrate_average = 0.0;
    std::optional<double> rolling_graphrate_average;
    std::uint64_t graphrate_elapsed_ms = 0;
    std::uint64_t graphrate_rolling_window_ms = swap_graphrate_rolling_window_ms;
    std::string graphrate_units = "graphs_per_second";
    std::uint64_t graphrate_cycle_yield_denominator =
        swap_cuckaroo29s_expected_cycle_yield_denominator;
    std::string graphrate_source = "pool_settled_accepted_share_estimate";
    std::string graphrate_basis =
        "estimated effective: 32 * settled accepted share difficulty / elapsed time (includes pauses)";
    ProcessTelemetry process;
    CapacityTelemetry capacity;
    PoolStatusTelemetry pool;
    std::vector<WorkerTelemetry> workers;
    BlockTelemetry blocks;
    DaemonTelemetry daemon;
    PersistenceTelemetry persistence;
    NetworkTelemetry network;
};

// Deterministic compact JSON (no NaN/Infinity; missing values omitted/null
// according to the documented schema) for the local read-only snapshot file.
std::string format_pool_telemetry_json(const PoolTelemetrySnapshot& snapshot);

// Strict schema-v2 parser for the monitor and tests; legacy schema-v1
// snapshots are accepted and converted to physical graph/s with explicit
// legacy basis. Unknown optional fields are tolerated; wrong types, missing
// required objects or an unsupported schema fail.
bool parse_pool_telemetry_json(std::string_view json,
                               PoolTelemetrySnapshot& snapshot,
                               std::string& error);

// Parses the existing DaemonTemplateSource telemetry JSON (format_bridge_telem)
// into the shared daemon section without coupling the renderer to the bridge.
bool parse_daemon_telemetry_json(std::string_view json,
                                 DaemonTelemetry& daemon,
                                 std::string& error);

} // namespace tst::micropool
