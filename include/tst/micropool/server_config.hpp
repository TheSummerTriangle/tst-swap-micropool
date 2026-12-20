// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Swap MicroPool contributors
#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>

namespace tst::micropool {

enum class PersistenceDatabaseMode : std::uint8_t {
    open_or_create,
    create_new,
    open_existing,
};

enum class LogLevel : std::uint8_t {
    off = 0,
    error = 1,
    warn = 2,
    info = 3,
    debug = 4,
};

// Explicit isolated MP-003 server configuration. Every bound has a default;
// validate_server_config rejects unsafe or contradictory combinations.
struct ServerConfig {
    std::string bind_address = "127.0.0.1";
    // Loopback default. Mainnet requires an explicit persistent nonzero port;
    // mock/live-isolated testing retain ephemeral port 0 only.
    std::uint16_t port = 0;
    bool mock_mode = false;
    // MP-008A explicit live-isolated mode (mutually exclusive with mock_mode
    // and mainnet). Read-side template bridge to an operator-run isolated Swap
    // daemon (testnet or regtest/fakechain only) on loopback.
    bool live_isolated = false;
    // MP-010A explicit opt-in mainnet mode for personal self-hosted solo
    // mining. Mutually exclusive with mock_mode/live_isolated; requires
    // daemon_expected_nettype=mainnet, durable persistence and a persistent
    // nonzero listening port. Loopback is the default bind; a literal RFC1918
    // private LAN bind additionally requires allow_private_lan.
    bool mainnet = false;
    // Deliberate private LAN listener opt-in, valid only with mainnet. Never
    // permits wildcard or public binds.
    bool allow_private_lan = false;
    // Explicit opt-in for live daemon block submission. Valid with
    // live_isolated (testnet/fakechain) or mainnet; always requires durable
    // persistence and fresh transmission-time network identity checks.
    bool live_submit_blocks = false;
    std::string daemon_rpc_host = "127.0.0.1";
    std::uint16_t daemon_rpc_port = 0;
    std::string daemon_wallet_address; // public address only; never logged
    std::string daemon_expected_nettype; // "testnet" | "fakechain" | "mainnet" (opt-in)
    bool daemon_single_node = false;

    std::size_t max_connections = 64;
    std::size_t max_authenticated_sessions = 32;
    std::size_t max_frame_bytes = 16384;
    std::size_t max_read_chunk_bytes = 4096;
    std::size_t max_pending_frames_per_connection = 64;
    std::size_t max_pending_output_bytes = 64 * 1024;
    std::size_t max_global_output_bytes = 1024 * 1024;
    std::size_t max_requests_per_iteration = 64;
    std::size_t max_requests_per_connection_per_iteration = 4;
    std::size_t max_template_events_per_iteration = 8;

    std::uint64_t auth_timeout_ms = 5000;
    // MP-008C: the legacy Swap MicroPool protocol has no application
    // keepalive, and a miner is silent between shares (a CPU or large-graph
    // miner for minutes). 30 s closed a working miner whenever the pool had
    // not pushed a job in the meantime; see docs/LIVE-ISOLATED.md section 8.
    std::uint64_t idle_timeout_ms = 600000;
    std::uint64_t job_ttl_ms = 120000; // 0 disables local job expiry
    std::uint64_t template_ttl_ms = 0; // 0 disables local template expiry

    std::size_t max_replay_entries_per_job = 4096;
    std::size_t max_history = 256;
    std::size_t max_retained_templates = 4;
    std::size_t max_aggregate_template_bytes = 32 * 1024 * 1024;
    std::size_t max_candidate_sink_capacity = 64;
    std::size_t max_outstanding_receipts = 4;

    std::uint64_t verification_window_ms = 1000;
    std::size_t max_verifications_per_connection_per_window = 16;
    std::size_t max_verifications_global_per_window = 64;
    std::size_t max_verifications_per_iteration = 1;
    std::size_t max_limited_replies_per_connection_per_window = 8;
    std::size_t protocol_error_limit = 16;

    // Nonce8 namespace (MP-006-R3). With persistence the allocator ALWAYS
    // comes from the durably committed reservation: nonce_epoch is only the
    // floor for a fresh database (default 1, so persistent namespaces never
    // overlap legacy epoch-0 volatile runs) and is superseded by recovery.
    // Without persistence an unset epoch selects a random epoch in
    // [2^31, 2^32-1), disjoint from every persistent namespace.
    std::optional<std::uint32_t> nonce_epoch;
    std::uint32_t nonce_first_sequence = 1;

    std::string fixture_dir = "tests/fixtures";
    std::uint64_t fixture_height = 16276122;
    LogLevel log_level = LogLevel::warn;

    // MP-009 optional local read-only telemetry snapshot. Empty disables the
    // writer; the headless server never depends on a terminal or monitor.
    std::string telemetry_snapshot_path;
    std::uint64_t telemetry_snapshot_interval_ms = 1000;

    // MP-004 isolated mock daemon bridge configuration. A nonzero
    // mock_rpc_port selects the loopback mock Swap RPC source instead of the
    // retained fixture template source; daemon submission is never enabled.
    std::uint16_t mock_rpc_port = 0;
    std::string mock_rpc_host = "127.0.0.1";
    std::string mock_rpc_wallet_address;
    std::uint64_t tip_poll_interval_ms = 500;
    std::uint64_t template_poll_interval_ms = 500;
    std::uint64_t rpc_timeout_ms = 1000;
    std::uint64_t rpc_connect_timeout_ms = 500;
    std::uint64_t status_stale_ms = 2000;
    std::uint64_t template_freshness_ms = 5000;
    std::uint64_t outage_invalidate_ms = 3000;
    // MP-008B: see DaemonBridgeConfig::template_timestamp_tolerance_ms. 0 disables.
    std::uint64_t template_timestamp_tolerance_ms = 15000;
    // MP-008D1: bounded grace during which the immediately preceding job
    // superseded by a timestamp-only template refresh remains share-creditable
    // for its owning session. 0 disables predecessor credit.
    std::uint64_t timestamp_refresh_grace_ms = 30000;
    std::uint64_t retry_initial_ms = 100;
    std::uint64_t retry_max_ms = 2000;
    std::size_t max_rpc_response_bytes = 4 * 1024 * 1024;
    std::size_t max_json_arena_bytes = 8 * 1024 * 1024;
    std::size_t max_http_header_bytes = 16 * 1024;
    std::size_t max_http_header_lines = 128;
    std::size_t max_http_header_line_bytes = 8192;
    std::size_t max_pending_bridge_events = 32;
    std::size_t max_pending_template_bytes = 8 * 1024 * 1024;

    // MP-005 isolated mock block submission + authoritative lifecycle bounds.
    bool mock_submit_blocks = false;
    // Mock submission without durable persistence must be authorized
    // explicitly: restart-safe nonce uniqueness and at-most-once submission
    // are then NOT guaranteed across process lifetimes.
    bool volatile_mock_submission = false;
    std::string mock_submission_expected_block_hash;
    std::uint64_t reconciliation_interval_ms = 100;
    std::uint64_t eligibility_retry_ms = 100;
    std::uint64_t submission_owner_deadline_ms = 1500;
    std::size_t max_block_candidates = 64;
    std::size_t max_pending_submissions = 4;
    std::size_t max_unknown_outcomes = 16;
    std::size_t max_reconciliation_work = 64;
    std::size_t max_dedup_identities = 256;
    std::size_t max_candidate_serialized_block_bytes = 8 * 1024 * 1024;
    std::size_t max_evidence_records_per_candidate = 32;
    std::size_t max_saturation_evidence = 32;
    std::size_t max_submission_request_body_bytes = 4 * 1024 * 1024;
    std::size_t max_submission_response_bytes = 1024 * 1024;
    // R3 retention (hot ledger -> durable history).
    std::size_t candidate_admission_reserve = 2;
    std::uint64_t archive_hold_ms = 60000;
    std::uint64_t stale_candidate_depth = 16;
    // Archived (retired) candidates stay reconcilable: maturity is not
    // finality. Interval between archived re-reconciliation passes and the
    // depth window (blocks below the tip) they cover.
    std::uint64_t archived_reconcile_interval_ms = 5000;
    std::uint64_t archived_reconcile_window_blocks = 720;
    std::size_t max_archived_summaries = 64;

    // Diagnostic/exhaustion-test starting counters (defaults preserve normal
    // operation; persistent restart-safe identity state remains MP-006).
    std::uint64_t initial_session_counter = 0;
    std::uint64_t initial_generation_counter = 0;
    std::uint64_t initial_wire_counter = 0;

    // MP-006 durable persistence configuration
    bool persistence_enabled = false;
    std::string persistence_database_path = "micropool.db";
    PersistenceDatabaseMode persistence_database_mode =
        PersistenceDatabaseMode::open_or_create;
    bool persistence_wal_mode = true;
    bool persistence_synchronous_full = true;
    std::size_t persistence_wal_autocheckpoint_pages = 1000;
    std::size_t persistence_max_pending_commands = 256;
    std::size_t persistence_max_pending_completions = 256;
    std::size_t persistence_max_candidates = 10000;
    std::size_t persistence_max_templates = 10000;
    std::size_t persistence_max_submission_attempts_per_candidate = 32;
    std::size_t persistence_max_chain_evidence_per_candidate = 64;
    std::size_t persistence_max_total_submission_attempts = 100000;
    std::size_t persistence_max_total_chain_evidence = 200000;
    std::size_t persistence_max_archived_candidates = 4096;
    std::size_t persistence_max_candidate_tombstones = 1000000;
    bool persistence_integrity_check_on_open = true;
    std::uint64_t persistence_busy_timeout_ms = 5000;
    std::uint64_t persistence_max_page_count = 0;
    std::size_t persistence_critical_reserve = 16;
    std::size_t persistence_admission_reserve = 2;
    // Explicit operator acknowledgement clearing a durable saturation latch
    // at open (after raising bounds). Never deletes data or resets nonces.
    bool persistence_acknowledge_saturation = false;
    // R4 legacy migration provenance (N-01).
    bool persistence_legacy_migration_acknowledged = false;
    std::optional<std::uint32_t> persistence_legacy_migration_nonce_floor;
};

struct ConfigValidation {
    bool ok = false;
    std::string error;
};

ConfigValidation validate_server_config(const ServerConfig& config);

// Parses explicit command-line flags into config. Returns false on error or
// --help (set help=true and no error for help). Unknown flags are rejected.
bool parse_server_config(int argc, char** argv, ServerConfig& config,
                         bool& help, std::string& error);

bool is_loopback_ipv4(const std::string& address) noexcept;
bool is_private_lan_ipv4(const std::string& address) noexcept;

// Builds the bridge configuration the server will use: the mock RPC source
// (mock_rpc_*) or, in live-isolated mode, the daemon_* settings. Returns
// false if neither source is configured.
struct DaemonBridgeConfig;
bool make_daemon_bridge_config(const ServerConfig& config,
                               DaemonBridgeConfig& out);
std::string_view describe(LogLevel level) noexcept;

} // namespace tst::micropool
