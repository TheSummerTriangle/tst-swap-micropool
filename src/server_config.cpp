// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Swap MicroPool contributors
#include "tst/micropool/server_config.hpp"
#include "tst/micropool/config_file.hpp"
#include "tst/micropool/persistence.hpp"

#include "tst/micropool/block_submission.hpp"
#include "tst/micropool/daemon_bridge.hpp"

#include <charconv>
#include <cstdint>
#include <limits>
#include <string_view>

namespace tst::micropool {
namespace {

bool parse_u64(std::string_view text, std::uint64_t& value) {
    if (text.empty()) return false;
    for (const char c : text) {
        if (c < '0' || c > '9') return false;
    }
    value = 0;
    const auto result = std::from_chars(text.data(), text.data() + text.size(), value, 10);
    return result.ec == std::errc{} && result.ptr == text.data() + text.size();
}

bool parse_size(std::string_view text, std::size_t& value) {
    std::uint64_t parsed = 0;
    if (!parse_u64(text, parsed) || parsed > std::numeric_limits<std::size_t>::max())
        return false;
    value = static_cast<std::size_t>(parsed);
    return true;
}

bool parse_u32(std::string_view text, std::uint32_t& value) {
    std::uint64_t parsed = 0;
    if (!parse_u64(text, parsed) || parsed > std::numeric_limits<std::uint32_t>::max())
        return false;
    value = static_cast<std::uint32_t>(parsed);
    return true;
}

bool parse_port(std::string_view text, std::uint16_t& value) {
    std::uint64_t parsed = 0;
    if (!parse_u64(text, parsed) || parsed > std::numeric_limits<std::uint16_t>::max())
        return false;
    value = static_cast<std::uint16_t>(parsed);
    return true;
}

bool parse_log_level(std::string_view text, LogLevel& value) {
    if (text == "off") value = LogLevel::off;
    else if (text == "error") value = LogLevel::error;
    else if (text == "warn") value = LogLevel::warn;
    else if (text == "info") value = LogLevel::info;
    else if (text == "debug") value = LogLevel::debug;
    else return false;
    return true;
}

struct FlagValue {
    std::string_view name;
    std::string_view value;
    bool has_value = false;
};

bool take_value(int argc, char** argv, int& index, FlagValue& flag, std::string& error) {
    if (index + 1 >= argc) {
        error = "missing value for " + std::string(flag.name);
        return false;
    }
    ++index;
    flag.value = argv[index];
    flag.has_value = true;
    return true;
}

} // namespace

namespace {

bool parse_literal_ipv4(const std::string& address, unsigned (&octets)[4]) noexcept {
    if (address.empty() || address.size() > 15) return false;
    unsigned count = 0;
    std::size_t start = 0;
    while (start <= address.size()) {
        const auto dot = address.find('.', start);
        const auto end = dot == std::string::npos ? address.size() : dot;
        if (end == start || end - start > 3) return false;
        unsigned value = 0;
        for (std::size_t i = start; i < end; ++i) {
            const char c = address[i];
            if (c < '0' || c > '9') return false;
            value = value * 10u + static_cast<unsigned>(c - '0');
        }
        if (value > 255u || count >= 4) return false;
        octets[count++] = value;
        if (dot == std::string::npos) break;
        start = dot + 1;
    }
    return count == 4;
}

} // namespace

bool is_loopback_ipv4(const std::string& address) noexcept {
    unsigned octets[4]{};
    return parse_literal_ipv4(address, octets) && octets[0] == 127u;
}

bool is_private_lan_ipv4(const std::string& address) noexcept {
    unsigned octets[4]{};
    if (!parse_literal_ipv4(address, octets)) return false;
    if (octets[0] == 10u) return true;
    if (octets[0] == 172u && octets[1] >= 16u && octets[1] <= 31u) return true;
    if (octets[0] == 192u && octets[1] == 168u) return true;
    return false;
}

std::string_view describe(LogLevel level) noexcept {
    switch (level) {
    case LogLevel::off: return "off";
    case LogLevel::error: return "error";
    case LogLevel::warn: return "warn";
    case LogLevel::info: return "info";
    case LogLevel::debug: return "debug";
    }
    return "unknown";
}

bool make_daemon_bridge_config(const ServerConfig& config,
                               DaemonBridgeConfig& bridge) {
    if (config.live_isolated || config.mainnet) {
        bridge.host = config.daemon_rpc_host;
        bridge.port = config.daemon_rpc_port;
        bridge.wallet_address = config.daemon_wallet_address;
        bridge.expected_nettype = config.daemon_expected_nettype;
        bridge.mainnet_opt_in = config.mainnet;
        bridge.isolated_single_node = config.daemon_single_node;
    } else if (config.mock_rpc_port != 0) {
        bridge.host = config.mock_rpc_host;
        bridge.port = config.mock_rpc_port;
        bridge.wallet_address = config.mock_rpc_wallet_address;
    } else {
        return false;
    }
    bridge.tip_poll_interval_ms = config.tip_poll_interval_ms;
    bridge.template_poll_interval_ms = config.template_poll_interval_ms;
    bridge.request_timeout_ms = config.rpc_timeout_ms;
    bridge.connect_timeout_ms = config.rpc_connect_timeout_ms;
    bridge.status_stale_ms = config.status_stale_ms;
    bridge.template_freshness_ms = config.template_freshness_ms;
    bridge.outage_invalidate_ms = config.outage_invalidate_ms;
    bridge.template_timestamp_tolerance_ms = config.template_timestamp_tolerance_ms;
    bridge.retry_initial_ms = config.retry_initial_ms;
    bridge.retry_max_ms = config.retry_max_ms;
    bridge.max_rpc_response_bytes = config.max_rpc_response_bytes;
    bridge.max_json_arena_bytes = config.max_json_arena_bytes;
    bridge.max_http_header_bytes = config.max_http_header_bytes;
    bridge.max_http_header_lines = config.max_http_header_lines;
    bridge.max_http_header_line_bytes = config.max_http_header_line_bytes;
    bridge.max_pending_events = config.max_pending_bridge_events;
    bridge.max_pending_template_bytes = config.max_pending_template_bytes;
    return true;
}

ConfigValidation validate_server_config(const ServerConfig& config) {
    auto fail = [](std::string message) {
        return ConfigValidation{false, std::move(message)};
    };
    const int mode_count = (config.mock_mode ? 1 : 0) +
                           (config.live_isolated ? 1 : 0) +
                           (config.mainnet ? 1 : 0);
    if (mode_count > 1)
        return fail("--mock-mode, --live-isolated and --mainnet are mutually exclusive");
    if (mode_count == 0)
        return fail("explicit --mock-mode or --live-isolated (or --mainnet) is required");
    if (config.allow_private_lan && !config.mainnet)
        return fail("--allow-private-lan requires explicit --mainnet");
    if (!config.live_isolated && !config.mainnet && config.live_submit_blocks)
        return fail("--live-submit-blocks requires --live-isolated or --mainnet");
    if (config.live_isolated) {
        if (config.mock_rpc_port != 0 || !config.mock_rpc_wallet_address.empty() ||
            config.mock_rpc_host != "127.0.0.1")
            return fail("--mock-rpc-* options are not valid with --live-isolated");
        if (config.mock_submit_blocks || config.volatile_mock_submission ||
            !config.mock_submission_expected_block_hash.empty())
            return fail("mock submission is not available with --live-isolated");
        if (config.daemon_rpc_port == 0)
            return fail("--live-isolated requires an explicit --daemon-rpc-port");
        if (config.daemon_expected_nettype.empty())
            return fail("--live-isolated requires --daemon-expected-nettype "
                        "(testnet or fakechain)");
        if (config.daemon_expected_nettype != "testnet" &&
            config.daemon_expected_nettype != "fakechain")
            return fail("--live-isolated accepts only expected_nettype testnet or "
                        "fakechain via --daemon-expected-nettype; mainnet and stagenet "
                        "are never accepted");
        if (config.daemon_wallet_address.empty())
            return fail("--live-isolated requires --daemon-wallet-address");
        if (config.live_submit_blocks) {
            if (!config.persistence_enabled)
                return fail("--live-submit-blocks requires --persistence-enabled for "
                            "durable at-most-once submission and duplicate suppression");
            MockSubmissionConfig submission;
            submission.live_isolated = true;
            submission.isolated_single_node = config.daemon_single_node;
            submission.host = config.daemon_rpc_host;
            submission.port = config.daemon_rpc_port;
            submission.expected_nettype = config.daemon_expected_nettype;
            submission.request_timeout_ms = config.rpc_timeout_ms;
            submission.connect_timeout_ms = config.rpc_connect_timeout_ms;
            submission.max_request_body_bytes =
                config.max_submission_request_body_bytes;
            submission.max_response_bytes = config.max_submission_response_bytes;
            submission.max_json_arena_bytes = config.max_json_arena_bytes;
            submission.max_http_header_bytes = config.max_http_header_bytes;
            submission.max_http_header_lines = config.max_http_header_lines;
            submission.max_http_header_line_bytes =
                config.max_http_header_line_bytes;
            const auto validation = validate_live_submission_config(submission);
            if (!validation.ok) return fail(validation.error);
        }
    } else if (config.mainnet) {
        if (config.mock_rpc_port != 0 || !config.mock_rpc_wallet_address.empty() ||
            config.mock_rpc_host != "127.0.0.1")
            return fail("--mock-rpc-* options are not valid with --mainnet");
        if (config.mock_submit_blocks || config.volatile_mock_submission ||
            !config.mock_submission_expected_block_hash.empty())
            return fail("mock submission is not available with --mainnet");
        if (config.daemon_rpc_port == 0)
            return fail("--mainnet requires an explicit --daemon-rpc-port");
        if (config.daemon_expected_nettype != "mainnet")
            return fail("--mainnet requires explicit --daemon-expected-nettype mainnet "
                        "for daemon network identity validation");
        if (config.daemon_wallet_address.empty())
            return fail("--mainnet requires --daemon-wallet-address");
        if (config.daemon_single_node)
            return fail("--daemon-single-node is only valid in isolated testnet/fakechain mode");
        if (!config.persistence_enabled)
            return fail("--mainnet requires --persistence-enabled for durable block "
                        "receipts, reconciliation and restart-safe nonce epochs");
        if (config.live_submit_blocks) {
            MockSubmissionConfig submission;
            submission.live_isolated = true;
            submission.mainnet_opt_in = true;
            submission.host = config.daemon_rpc_host;
            submission.port = config.daemon_rpc_port;
            submission.expected_nettype = config.daemon_expected_nettype;
            submission.request_timeout_ms = config.rpc_timeout_ms;
            submission.connect_timeout_ms = config.rpc_connect_timeout_ms;
            submission.max_request_body_bytes =
                config.max_submission_request_body_bytes;
            submission.max_response_bytes = config.max_submission_response_bytes;
            submission.max_json_arena_bytes = config.max_json_arena_bytes;
            submission.max_http_header_bytes = config.max_http_header_bytes;
            submission.max_http_header_lines = config.max_http_header_lines;
            submission.max_http_header_line_bytes =
                config.max_http_header_line_bytes;
            const auto validation = validate_live_submission_config(submission);
            if (!validation.ok) return fail(validation.error);
        }
    } else if (config.daemon_rpc_port != 0 || !config.daemon_wallet_address.empty() ||
               !config.daemon_expected_nettype.empty() || config.daemon_single_node ||
               config.daemon_rpc_host != "127.0.0.1") {
        return fail("--daemon-* options require --live-isolated or --mainnet");
    }
    if (config.mainnet) {
        if (!is_loopback_ipv4(config.bind_address) &&
            !(config.allow_private_lan &&
              is_private_lan_ipv4(config.bind_address)))
            return fail("mainnet bind address must be literal IPv4 loopback (default "
                        "127.0.0.1) or an explicit private LAN address (RFC1918) with "
                        "--allow-private-lan");
        if (config.port == 0)
            return fail("--mainnet requires an explicit nonzero persistent --port");
    } else {
        if (!is_loopback_ipv4(config.bind_address))
            return fail("bind address must be a literal IPv4 loopback address (127.0.0.0/8)");
        if (config.port != 0)
            return fail("MP-003 accepts only port 0 (ephemeral test listener); "
                        "mainnet mode is required for persistent listening ports");
    }
    if (config.max_connections == 0 || config.max_connections > 4096)
        return fail("max_connections must be between 1 and 4096");
    if (config.max_authenticated_sessions == 0 || config.max_authenticated_sessions > 4096)
        return fail("max_authenticated_sessions must be between 1 and 4096");
    if (config.max_frame_bytes == 0 || config.max_frame_bytes > 16384)
        return fail("max_frame_bytes must be between 1 and 16384");
    if (config.max_read_chunk_bytes == 0 || config.max_read_chunk_bytes > 65536)
        return fail("max_read_chunk_bytes must be between 1 and 65536");
    if (config.max_pending_frames_per_connection == 0 ||
        config.max_pending_frames_per_connection > 4096)
        return fail("max_pending_frames_per_connection must be between 1 and 4096");
    if (config.max_pending_output_bytes == 0 || config.max_pending_output_bytes > 64 * 1024 * 1024)
        return fail("max_pending_output_bytes must be between 1 and 64 MiB");
    if (config.max_global_output_bytes < config.max_pending_output_bytes ||
        config.max_global_output_bytes > 256 * 1024 * 1024)
        return fail("max_global_output_bytes must be >= max_pending_output_bytes and <= 256 MiB");
    if (config.max_requests_per_iteration == 0 || config.max_requests_per_iteration > 4096)
        return fail("max_requests_per_iteration must be between 1 and 4096");
    if (config.max_requests_per_connection_per_iteration == 0 ||
        config.max_requests_per_connection_per_iteration > config.max_requests_per_iteration)
        return fail("max_requests_per_connection_per_iteration must be between 1 and max_requests_per_iteration");
    if (config.max_template_events_per_iteration == 0 ||
        config.max_template_events_per_iteration > 256)
        return fail("max_template_events_per_iteration must be between 1 and 256");
    if (config.auth_timeout_ms == 0)
        return fail("auth_timeout_ms must be positive");
    if (config.idle_timeout_ms == 0)
        return fail("idle_timeout_ms must be positive");
    if (config.job_ttl_ms > 365ull * 24ull * 60ull * 60ull * 1000ull)
        return fail("job_ttl_ms exceeds bounded maximum");
    if (config.template_ttl_ms > 365ull * 24ull * 60ull * 60ull * 1000ull)
        return fail("template_ttl_ms exceeds bounded maximum");
    if (config.timestamp_refresh_grace_ms > 600000)
        return fail("timestamp_refresh_grace_ms exceeds bounded maximum (600000)");
    if (config.max_replay_entries_per_job == 0 || config.max_replay_entries_per_job > 1'000'000)
        return fail("max_replay_entries_per_job must be between 1 and 1000000");
    if (config.max_history == 0 || config.max_history > 1'000'000)
        return fail("max_history must be between 1 and 1000000");
    if (config.max_retained_templates == 0 || config.max_retained_templates > 1024)
        return fail("max_retained_templates must be between 1 and 1024");
    if (config.max_aggregate_template_bytes == 0 ||
        config.max_aggregate_template_bytes > 1024ull * 1024ull * 1024ull)
        return fail("max_aggregate_template_bytes must be between 1 and 1 GiB");
    if (config.max_candidate_sink_capacity == 0 || config.max_candidate_sink_capacity > 1'000'000)
        return fail("max_candidate_sink_capacity must be between 1 and 1000000");
    if (config.max_outstanding_receipts == 0 || config.max_outstanding_receipts > 4096)
        return fail("max_outstanding_receipts must be between 1 and 4096");
    if (config.verification_window_ms == 0 || config.verification_window_ms > 3'600'000)
        return fail("verification_window_ms must be between 1 and 3600000");
    if (config.max_verifications_per_connection_per_window == 0 ||
        config.max_verifications_per_connection_per_window > 1'000'000)
        return fail("max_verifications_per_connection_per_window must be positive and bounded");
    if (config.max_verifications_global_per_window == 0 ||
        config.max_verifications_global_per_window > 1'000'000)
        return fail("max_verifications_global_per_window must be positive and bounded");
    if (config.max_verifications_per_iteration == 0 ||
        config.max_verifications_per_iteration > config.max_requests_per_iteration)
        return fail("max_verifications_per_iteration must be between 1 and max_requests_per_iteration");
    if (config.max_limited_replies_per_connection_per_window == 0 ||
        config.max_limited_replies_per_connection_per_window > 1'000'000)
        return fail("max_limited_replies_per_connection_per_window must be positive and bounded");
    if (config.protocol_error_limit == 0 || config.protocol_error_limit > 4096)
        return fail("protocol_error_limit must be between 1 and 4096");
    if (config.fixture_height == 0)
        return fail("fixture_height must be positive");
    if (config.fixture_dir.empty() || config.fixture_dir.size() > 1024)
        return fail("fixture_dir must be a bounded nonempty path");
    if (config.max_block_candidates == 0 || config.max_block_candidates > 1'000'000)
        return fail("max_block_candidates must be between 1 and 1000000");
    if (config.max_pending_submissions == 0 || config.max_pending_submissions > 4096)
        return fail("max_pending_submissions must be between 1 and 4096");
    if (config.max_unknown_outcomes == 0 || config.max_unknown_outcomes > 1'000'000)
        return fail("max_unknown_outcomes must be between 1 and 1000000");
    if (config.max_reconciliation_work == 0 || config.max_reconciliation_work > 1'000'000)
        return fail("max_reconciliation_work must be between 1 and 1000000");
    if (config.max_dedup_identities == 0 || config.max_dedup_identities > 10'000'000)
        return fail("max_dedup_identities must be between 1 and 10000000");
    if (config.max_candidate_serialized_block_bytes == 0 ||
        config.max_candidate_serialized_block_bytes > 1024ull * 1024ull * 1024ull)
        return fail("max_candidate_serialized_block_bytes must be between 1 and 1 GiB");
    if (config.max_evidence_records_per_candidate == 0 ||
        config.max_evidence_records_per_candidate > 1024)
        return fail("max_evidence_records_per_candidate must be between 1 and 1024");
    if (config.max_saturation_evidence == 0 || config.max_saturation_evidence > 1024)
        return fail("max_saturation_evidence must be between 1 and 1024");
    if (config.reconciliation_interval_ms == 0 ||
        config.reconciliation_interval_ms > 3'600'000)
        return fail("reconciliation_interval_ms must be between 1 and 3600000");
    if (config.eligibility_retry_ms == 0 || config.eligibility_retry_ms > 3'600'000)
        return fail("eligibility_retry_ms must be between 1 and 3600000");
    if (config.submission_owner_deadline_ms < config.rpc_timeout_ms ||
        config.submission_owner_deadline_ms > 600'000)
        return fail("submission_owner_deadline_ms must be >= rpc_timeout_ms and <= 600000");
    if (config.max_submission_request_body_bytes < 1024 ||
        config.max_submission_request_body_bytes > 8 * 1024 * 1024)
        return fail("max_submission_request_body_bytes must be between 1 KiB and 8 MiB");
    if (config.max_submission_response_bytes < 1024 ||
        config.max_submission_response_bytes > 16 * 1024 * 1024)
        return fail("max_submission_response_bytes must be between 1 KiB and 16 MiB");
    if (config.mock_submit_blocks) {
        if (config.mock_rpc_port == 0)
            return fail("--mock-submit-blocks requires loopback --mock-rpc-port");
        MockSubmissionConfig submission;
        submission.mock_mode = config.mock_mode;
        submission.host = config.mock_rpc_host;
        submission.port = config.mock_rpc_port;
        submission.expected_block_hash_hex = config.mock_submission_expected_block_hash;
        submission.request_timeout_ms = config.rpc_timeout_ms;
        submission.connect_timeout_ms = config.rpc_connect_timeout_ms;
        submission.max_request_body_bytes = config.max_submission_request_body_bytes;
        submission.max_response_bytes = config.max_submission_response_bytes;
        submission.max_json_arena_bytes = config.max_json_arena_bytes;
        submission.max_http_header_bytes = config.max_http_header_bytes;
        submission.max_http_header_lines = config.max_http_header_lines;
        submission.max_http_header_line_bytes = config.max_http_header_line_bytes;
        const auto validation = validate_mock_submission_config(submission);
        if (!validation.ok) return fail(validation.error);
        if (!config.persistence_enabled && !config.volatile_mock_submission)
            return fail("--mock-submit-blocks requires --persistence-enabled; volatile "
                        "submission (no restart-safe nonce or at-most-once guarantee) "
                        "must be authorized explicitly with --volatile-mock-submission");
        if (config.persistence_enabled && config.volatile_mock_submission)
            return fail("--volatile-mock-submission contradicts --persistence-enabled");
    } else if (!config.mock_submission_expected_block_hash.empty()) {
        return fail("mock submission expected block hash requires --mock-submit-blocks");
    }
    if (config.volatile_mock_submission && !config.mock_submit_blocks)
        return fail("--volatile-mock-submission requires --mock-submit-blocks");
    if (config.persistence_enabled) {
        if (!config.persistence_wal_mode || !config.persistence_synchronous_full)
            return fail("persistence requires WAL and synchronous=FULL (not configurable)");
        if (config.nonce_epoch && *config.nonce_epoch > 0x7fffffffu)
            return fail("persistent nonce_epoch floor must be <= 2147483647 "
                        "(epochs >= 2^31 are reserved for volatile runs)");
        if (config.nonce_first_sequence == 0)
            return fail("nonce_first_sequence must be >= 1");
        if (config.persistence_critical_reserve < 4 ||
            config.persistence_critical_reserve >= config.persistence_max_pending_commands ||
            config.persistence_critical_reserve >= config.persistence_max_pending_completions)
            return fail("persistence_critical_reserve must be >= 4 and below both queue bounds");
        // R3-C: a configuration that would pause on an empty database, or that
        // could not record one block lifecycle, is refused here.
        if (config.persistence_admission_reserve == 0)
            return fail("persistence_admission_reserve must be >= 1");
        if (config.persistence_max_chain_evidence_per_candidate < MIN_CHAIN_EVIDENCE_PER_CANDIDATE)
            return fail("persistence_max_chain_evidence_per_candidate must be >= " +
                        std::to_string(MIN_CHAIN_EVIDENCE_PER_CANDIDATE) +
                        " (confirm/mature evidence plus reorganization headroom)");
        if (config.persistence_max_submission_attempts_per_candidate == 0)
            return fail("persistence_max_submission_attempts_per_candidate must be >= 1");
        if (config.persistence_max_candidates <= config.persistence_admission_reserve ||
            config.persistence_max_templates <= config.persistence_admission_reserve ||
            config.persistence_max_total_submission_attempts <= config.persistence_admission_reserve)
            return fail("persistence candidate/template/attempt bounds must exceed "
                        "persistence_admission_reserve (otherwise mining could never start)");
        if (config.persistence_max_total_chain_evidence <=
            config.persistence_admission_reserve * PERSISTENCE_EVIDENCE_RESERVE_PER_CANDIDATE)
            return fail("persistence_max_total_chain_evidence must exceed "
                        "persistence_admission_reserve * " +
                        std::to_string(PERSISTENCE_EVIDENCE_RESERVE_PER_CANDIDATE) +
                        " (otherwise mining could never start)");
        if (config.persistence_max_archived_candidates == 0 ||
            config.persistence_max_archived_candidates > 1'000'000)
            return fail("persistence_max_archived_candidates must be between 1 and 1000000");
        if (config.persistence_max_candidate_tombstones == 0 ||
            config.persistence_max_candidate_tombstones > 100'000'000)
            return fail("persistence_max_candidate_tombstones must be between 1 and 100000000");
        if (config.persistence_legacy_migration_acknowledged &&
            !config.persistence_legacy_migration_nonce_floor)
            return fail("--persistence-acknowledge-legacy-migration requires "
                        "--persistence-legacy-migration-nonce-floor");
        if (!config.persistence_legacy_migration_acknowledged &&
            config.persistence_legacy_migration_nonce_floor)
            return fail("--persistence-legacy-migration-nonce-floor requires "
                        "--persistence-acknowledge-legacy-migration");
        if (config.persistence_legacy_migration_nonce_floor &&
            *config.persistence_legacy_migration_nonce_floor > 0x7fffffffu)
            return fail("legacy migration nonce floor must be <= 2147483647");
    } else if (config.persistence_acknowledge_saturation) {
        return fail("--persistence-acknowledge-saturation requires --persistence-enabled");
    }
    if (!config.persistence_enabled &&
        (config.persistence_legacy_migration_acknowledged ||
         config.persistence_legacy_migration_nonce_floor))
        return fail("legacy migration provenance options require --persistence-enabled");
    if (config.max_archived_summaries > 4096)
        return fail("max_archived_summaries must be <= 4096");
    if (config.archived_reconcile_interval_ms < 10 ||
        config.archived_reconcile_interval_ms > 3'600'000)
        return fail("archived_reconcile_interval_ms must be between 10 and 3600000");
    if (config.archived_reconcile_window_blocks == 0 ||
        config.archived_reconcile_window_blocks > 100'000)
        return fail("archived_reconcile_window_blocks must be between 1 and 100000");
    if (config.candidate_admission_reserve >= config.max_block_candidates &&
        config.max_block_candidates > 1)
        return fail("candidate_admission_reserve must be below max_block_candidates");
    if (config.persistence_max_candidates == 0 ||
        config.persistence_max_candidates > 1'000'000)
        return fail("persistence_max_candidates must be between 1 and 1000000");
    if (config.persistence_max_templates == 0 ||
        config.persistence_max_templates > 1'000'000)
        return fail("persistence_max_templates must be between 1 and 1000000");
    if (config.persistence_enabled &&
        (config.persistence_database_path.empty() ||
         config.persistence_database_path.size() > 4096))
        return fail("persistence_database_path must be bounded and nonempty");
    if (config.telemetry_snapshot_interval_ms < 100 ||
        config.telemetry_snapshot_interval_ms > 3600000)
        return fail("telemetry_snapshot_interval_ms must be between 100 and 3600000");
    if (!config.telemetry_snapshot_path.empty()) {
        if (config.telemetry_snapshot_path.size() > 4096)
            return fail("telemetry_snapshot_path must be bounded and nonempty");
        for (const char raw : config.telemetry_snapshot_path) {
            const auto c = static_cast<unsigned char>(raw);
            if (c < 0x20 || c == 0x7f)
                return fail("telemetry_snapshot_path contains control characters");
        }
    }
    {
        DaemonBridgeConfig bridge;
        if (make_daemon_bridge_config(config, bridge)) {
            const auto validation = validate_daemon_bridge_config(bridge);
            if (!validation.ok) return fail(validation.error);
        }
    }
    return ConfigValidation{true, {}};
}

bool parse_server_config(int argc, char** argv, ServerConfig& config,
                         bool& help, std::string& error) {
    help = false;
    error.clear();
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg = argv[i];
        if (arg == "--help" || arg == "-h") {
            help = true;
            return true;
        }
        if (arg == "--mock-mode") {
            config.mock_mode = true;
            continue;
        }
        if (arg == "--live-isolated") {
            config.live_isolated = true;
            continue;
        }
        if (arg == "--mainnet") {
            config.mainnet = true;
            continue;
        }
        if (arg == "--allow-private-lan") {
            config.allow_private_lan = true;
            continue;
        }
        if (arg == "--live-submit-blocks") {
            config.live_submit_blocks = true;
            continue;
        }
        if (arg == "--daemon-single-node") {
            config.daemon_single_node = true;
            continue;
        }
        if (arg == "--mock-submit-blocks") {
            config.mock_submit_blocks = true;
            continue;
        }
        if (arg == "--volatile-mock-submission") {
            config.volatile_mock_submission = true;
            continue;
        }
        if (arg == "--persistence-acknowledge-saturation") {
            config.persistence_acknowledge_saturation = true;
            continue;
        }
        if (arg == "--persistence-acknowledge-legacy-migration") {
            config.persistence_legacy_migration_acknowledged = true;
            continue;
        }
        if (arg == "--config") {
            FlagValue flag;
            flag.name = arg;
            if (!take_value(argc, argv, i, flag, error)) return false;
            if (!load_server_config_file(std::string(flag.value), config, error)) return false;
            continue;
        }
        // Boolean persistence options (no value)
        if (arg == "--persistence-enabled") {
            config.persistence_enabled = true;
            continue;
        }
        if (arg == "--persistence-wal-mode") {
            config.persistence_wal_mode = true;
            continue;
        }
        if (arg == "--persistence-synchronous-full") {
            config.persistence_synchronous_full = true;
            continue;
        }
        if (arg == "--persistence-integrity-check-on-open") {
            config.persistence_integrity_check_on_open = true;
            continue;
        }
        if (arg == "--persistence-create-new") {
            config.persistence_database_mode = PersistenceDatabaseMode::create_new;
            continue;
        }
        if (arg == "--persistence-open-existing") {
            config.persistence_database_mode = PersistenceDatabaseMode::open_existing;
            continue;
        }
        if (arg == "--persistence-open-or-create") {
            config.persistence_database_mode = PersistenceDatabaseMode::open_or_create;
            continue;
        }
        FlagValue flag;
        flag.name = arg;
        if (!take_value(argc, argv, i, flag, error)) return false;
        bool parsed = true;
        if (arg == "--bind") config.bind_address = std::string(flag.value);
        else if (arg == "--port") parsed = parse_port(flag.value, config.port);
        else if (arg == "--max-connections") parsed = parse_size(flag.value, config.max_connections);
        else if (arg == "--max-authenticated-sessions")
            parsed = parse_size(flag.value, config.max_authenticated_sessions);
        else if (arg == "--max-frame-bytes") parsed = parse_size(flag.value, config.max_frame_bytes);
        else if (arg == "--max-read-chunk-bytes")
            parsed = parse_size(flag.value, config.max_read_chunk_bytes);
        else if (arg == "--max-pending-frames")
            parsed = parse_size(flag.value, config.max_pending_frames_per_connection);
        else if (arg == "--max-pending-output-bytes")
            parsed = parse_size(flag.value, config.max_pending_output_bytes);
        else if (arg == "--max-global-output-bytes")
            parsed = parse_size(flag.value, config.max_global_output_bytes);
        else if (arg == "--max-requests-per-iteration")
            parsed = parse_size(flag.value, config.max_requests_per_iteration);
        else if (arg == "--max-requests-per-connection")
            parsed = parse_size(flag.value, config.max_requests_per_connection_per_iteration);
        else if (arg == "--max-template-events")
            parsed = parse_size(flag.value, config.max_template_events_per_iteration);
        else if (arg == "--auth-timeout-ms") parsed = parse_u64(flag.value, config.auth_timeout_ms);
        else if (arg == "--idle-timeout-ms") parsed = parse_u64(flag.value, config.idle_timeout_ms);
        else if (arg == "--job-ttl-ms") parsed = parse_u64(flag.value, config.job_ttl_ms);
        else if (arg == "--template-ttl-ms") parsed = parse_u64(flag.value, config.template_ttl_ms);
        else if (arg == "--max-replay-entries")
            parsed = parse_size(flag.value, config.max_replay_entries_per_job);
        else if (arg == "--max-history") parsed = parse_size(flag.value, config.max_history);
        else if (arg == "--max-retained-templates")
            parsed = parse_size(flag.value, config.max_retained_templates);
        else if (arg == "--candidate-sink-capacity")
            parsed = parse_size(flag.value, config.max_candidate_sink_capacity);
        else if (arg == "--max-outstanding-receipts")
            parsed = parse_size(flag.value, config.max_outstanding_receipts);
        else if (arg == "--verification-window-ms")
            parsed = parse_u64(flag.value, config.verification_window_ms);
        else if (arg == "--max-verifications-per-connection")
            parsed = parse_size(flag.value, config.max_verifications_per_connection_per_window);
        else if (arg == "--max-verifications-global")
            parsed = parse_size(flag.value, config.max_verifications_global_per_window);
        else if (arg == "--max-verifications-per-iteration")
            parsed = parse_size(flag.value, config.max_verifications_per_iteration);
        else if (arg == "--max-limited-replies-per-connection")
            parsed = parse_size(flag.value, config.max_limited_replies_per_connection_per_window);
        else if (arg == "--protocol-error-limit")
            parsed = parse_size(flag.value, config.protocol_error_limit);
        else if (arg == "--nonce-epoch") {
            std::uint32_t epoch = 0;
            parsed = parse_u32(flag.value, epoch);
            if (parsed) config.nonce_epoch = epoch;
        }
        else if (arg == "--nonce-first-sequence")
            parsed = parse_u32(flag.value, config.nonce_first_sequence);
        else if (arg == "--fixture-dir") config.fixture_dir = std::string(flag.value);
        else if (arg == "--fixture-height") parsed = parse_u64(flag.value, config.fixture_height);
        else if (arg == "--max-aggregate-template-bytes")
            parsed = parse_size(flag.value, config.max_aggregate_template_bytes);
        else if (arg == "--daemon-rpc-port") parsed = parse_port(flag.value, config.daemon_rpc_port);
        else if (arg == "--daemon-rpc-host") config.daemon_rpc_host = std::string(flag.value);
        else if (arg == "--daemon-wallet-address")
            config.daemon_wallet_address = std::string(flag.value);
        else if (arg == "--daemon-expected-nettype")
            config.daemon_expected_nettype = std::string(flag.value);
        else if (arg == "--mock-rpc-port") parsed = parse_port(flag.value, config.mock_rpc_port);
        else if (arg == "--mock-rpc-host") config.mock_rpc_host = std::string(flag.value);
        else if (arg == "--mock-rpc-wallet-address")
            config.mock_rpc_wallet_address = std::string(flag.value);
        else if (arg == "--mock-submission-expected-block-hash")
            config.mock_submission_expected_block_hash = std::string(flag.value);
        else if (arg == "--reconciliation-interval-ms")
            parsed = parse_u64(flag.value, config.reconciliation_interval_ms);
        else if (arg == "--eligibility-retry-ms")
            parsed = parse_u64(flag.value, config.eligibility_retry_ms);
        else if (arg == "--submission-owner-deadline-ms")
            parsed = parse_u64(flag.value, config.submission_owner_deadline_ms);
        else if (arg == "--max-block-candidates")
            parsed = parse_size(flag.value, config.max_block_candidates);
        else if (arg == "--max-pending-submissions")
            parsed = parse_size(flag.value, config.max_pending_submissions);
        else if (arg == "--max-unknown-outcomes")
            parsed = parse_size(flag.value, config.max_unknown_outcomes);
        else if (arg == "--max-reconciliation-work")
            parsed = parse_size(flag.value, config.max_reconciliation_work);
        else if (arg == "--max-dedup-identities")
            parsed = parse_size(flag.value, config.max_dedup_identities);
        else if (arg == "--max-candidate-serialized-block-bytes")
            parsed = parse_size(flag.value, config.max_candidate_serialized_block_bytes);
        else if (arg == "--max-evidence-records")
            parsed = parse_size(flag.value, config.max_evidence_records_per_candidate);
        else if (arg == "--candidate-admission-reserve")
            parsed = parse_size(flag.value, config.candidate_admission_reserve);
        else if (arg == "--archive-hold-ms")
            parsed = parse_u64(flag.value, config.archive_hold_ms);
        else if (arg == "--stale-candidate-depth")
            parsed = parse_u64(flag.value, config.stale_candidate_depth);
        else if (arg == "--archived-reconcile-interval-ms")
            parsed = parse_u64(flag.value, config.archived_reconcile_interval_ms);
        else if (arg == "--archived-reconcile-window-blocks")
            parsed = parse_u64(flag.value, config.archived_reconcile_window_blocks);
        else if (arg == "--max-archived-summaries")
            parsed = parse_size(flag.value, config.max_archived_summaries);
        else if (arg == "--persistence-critical-reserve")
            parsed = parse_size(flag.value, config.persistence_critical_reserve);
        else if (arg == "--persistence-admission-reserve")
            parsed = parse_size(flag.value, config.persistence_admission_reserve);
        else if (arg == "--max-saturation-evidence")
            parsed = parse_size(flag.value, config.max_saturation_evidence);
        else if (arg == "--max-submission-request-body-bytes")
            parsed = parse_size(flag.value, config.max_submission_request_body_bytes);
        else if (arg == "--max-submission-response-bytes")
            parsed = parse_size(flag.value, config.max_submission_response_bytes);
        else if (arg == "--tip-poll-interval-ms")
            parsed = parse_u64(flag.value, config.tip_poll_interval_ms);
        else if (arg == "--template-poll-interval-ms")
            parsed = parse_u64(flag.value, config.template_poll_interval_ms);
        else if (arg == "--rpc-timeout-ms") parsed = parse_u64(flag.value, config.rpc_timeout_ms);
        else if (arg == "--rpc-connect-timeout-ms")
            parsed = parse_u64(flag.value, config.rpc_connect_timeout_ms);
        else if (arg == "--status-stale-ms") parsed = parse_u64(flag.value, config.status_stale_ms);
        else if (arg == "--template-freshness-ms")
            parsed = parse_u64(flag.value, config.template_freshness_ms);
        else if (arg == "--outage-invalidate-ms")
            parsed = parse_u64(flag.value, config.outage_invalidate_ms);
        else if (arg == "--template-timestamp-tolerance-ms")
            parsed = parse_u64(flag.value, config.template_timestamp_tolerance_ms);
        else if (arg == "--timestamp-refresh-grace-ms")
            parsed = parse_u64(flag.value, config.timestamp_refresh_grace_ms);
        else if (arg == "--retry-initial-ms")
            parsed = parse_u64(flag.value, config.retry_initial_ms);
        else if (arg == "--retry-max-ms") parsed = parse_u64(flag.value, config.retry_max_ms);
        else if (arg == "--max-rpc-response-bytes")
            parsed = parse_size(flag.value, config.max_rpc_response_bytes);
        else if (arg == "--max-json-arena-bytes")
            parsed = parse_size(flag.value, config.max_json_arena_bytes);
        else if (arg == "--max-http-header-bytes")
            parsed = parse_size(flag.value, config.max_http_header_bytes);
        else if (arg == "--max-http-header-lines")
            parsed = parse_size(flag.value, config.max_http_header_lines);
        else if (arg == "--max-http-header-line-bytes")
            parsed = parse_size(flag.value, config.max_http_header_line_bytes);
        else if (arg == "--max-pending-bridge-events")
            parsed = parse_size(flag.value, config.max_pending_bridge_events);
        else if (arg == "--max-pending-template-bytes")
            parsed = parse_size(flag.value, config.max_pending_template_bytes);
        else if (arg == "--log-level") parsed = parse_log_level(flag.value, config.log_level);
        else if (arg == "--telemetry-snapshot")
            config.telemetry_snapshot_path = std::string(flag.value);
        else if (arg == "--telemetry-snapshot-interval-ms")
            parsed = parse_u64(flag.value, config.telemetry_snapshot_interval_ms);
        else if (arg == "--initial-session-counter")
            parsed = parse_u64(flag.value, config.initial_session_counter);
        else if (arg == "--initial-generation-counter")
            parsed = parse_u64(flag.value, config.initial_generation_counter);
        else if (arg == "--initial-wire-counter")
            parsed = parse_u64(flag.value, config.initial_wire_counter);
        else if (arg == "--persistence-database-path")
            config.persistence_database_path = std::string(flag.value);
        else if (arg == "--persistence-wal-autocheckpoint-pages")
            parsed = parse_size(flag.value, config.persistence_wal_autocheckpoint_pages);
        else if (arg == "--persistence-max-pending-commands")
            parsed = parse_size(flag.value, config.persistence_max_pending_commands);
        else if (arg == "--persistence-max-pending-completions")
            parsed = parse_size(flag.value, config.persistence_max_pending_completions);
        else if (arg == "--persistence-max-candidates")
            parsed = parse_size(flag.value, config.persistence_max_candidates);
        else if (arg == "--persistence-max-templates")
            parsed = parse_size(flag.value, config.persistence_max_templates);
        else if (arg == "--persistence-max-submission-attempts-per-candidate")
            parsed = parse_size(flag.value, config.persistence_max_submission_attempts_per_candidate);
        else if (arg == "--persistence-max-chain-evidence-per-candidate")
            parsed = parse_size(flag.value, config.persistence_max_chain_evidence_per_candidate);
        else if (arg == "--persistence-max-total-submission-attempts")
            parsed = parse_size(flag.value, config.persistence_max_total_submission_attempts);
        else if (arg == "--persistence-max-total-chain-evidence")
            parsed = parse_size(flag.value, config.persistence_max_total_chain_evidence);
        else if (arg == "--persistence-max-archived-candidates")
            parsed = parse_size(flag.value, config.persistence_max_archived_candidates);
        else if (arg == "--persistence-max-candidate-tombstones")
            parsed = parse_size(flag.value, config.persistence_max_candidate_tombstones);
        else if (arg == "--persistence-legacy-migration-nonce-floor") {
            std::uint32_t floor = 0;
            parsed = parse_u32(flag.value, floor);
            if (parsed) config.persistence_legacy_migration_nonce_floor = floor;
        }
        else if (arg == "--persistence-busy-timeout-ms")
            parsed = parse_u64(flag.value, config.persistence_busy_timeout_ms);
        else if (arg == "--persistence-max-page-count")
            parsed = parse_u64(flag.value, config.persistence_max_page_count);
        else {
            error = "unknown option: " + std::string(arg);
            return false;
        }
        if (!parsed) {
            error = "invalid numeric value for " + std::string(arg);
            return false;
        }
    }
    return true;
}

} // namespace tst::micropool
