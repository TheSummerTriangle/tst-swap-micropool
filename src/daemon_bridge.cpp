// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Swap MicroPool contributors
#include "tst/micropool/daemon_bridge.hpp"

#include "tst/micropool/block_template.hpp"
#include "tst/micropool/jobs.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <limits>
#include <sstream>
#include <string>
#include <utility>

namespace tst::micropool {
namespace {

using Clock = std::chrono::steady_clock;

std::uint64_t steady_now_ms() noexcept {
    return static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(
            Clock::now().time_since_epoch())
            .count());
}

std::uint64_t steady_now_ns() noexcept {
    return static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(
            Clock::now().time_since_epoch())
            .count());
}

std::uint64_t add_ms(std::uint64_t now, std::uint64_t delta) noexcept {
    if (delta > std::numeric_limits<std::uint64_t>::max() - now)
        return std::numeric_limits<std::uint64_t>::max();
    return now + delta;
}

std::uint64_t elapsed_ms(std::uint64_t now, std::uint64_t then) noexcept {
    return now >= then ? now - then : 0;
}

bool is_plain_bounded(std::string_view text, std::size_t max_len,
                      bool allow_empty) noexcept {
    if ((!allow_empty && text.empty()) || text.size() > max_len) return false;
    for (const char raw : text) {
        const auto c = static_cast<unsigned char>(raw);
        if (c < 0x20 || c == 0x7f) return false;
    }
    return true;
}

std::string hex_hash(const Hash32& hash) {
    static constexpr char digits[] = "0123456789abcdef";
    std::string out;
    out.reserve(64);
    for (const auto byte : hash) {
        out.push_back(digits[byte >> 4]);
        out.push_back(digits[byte & 0x0f]);
    }
    return out;
}

std::string json_quote(std::string_view text) {
    static constexpr char digits[] = "0123456789abcdef";
    std::string out;
    out.reserve(text.size() + 2);
    out.push_back('"');
    for (const char raw : text) {
        const auto c = static_cast<unsigned char>(raw);
        switch (c) {
        case '"': out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\b': out += "\\b"; break;
        case '\f': out += "\\f"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        default:
            if (c < 0x20 || c == 0x7f) {
                out += "\\u00";
                out.push_back(digits[c >> 4]);
                out.push_back(digits[c & 0x0f]);
            } else {
                out.push_back(static_cast<char>(c));
            }
            break;
        }
    }
    out.push_back('"');
    return out;
}

bool fingerprint_equal(const std::string& lh, const Hash32& ldigest,
                       std::uint64_t lheight, const Hash32& lprev,
                       const UInt128& ldiff, const std::string& rh,
                       const Hash32& rdigest, std::uint64_t rheight,
                       const Hash32& rprev, const UInt128& rdiff) noexcept {
    return lh == rh && ldigest == rdigest && lheight == rheight &&
           lprev == rprev && ldiff == rdiff;
}

RpcError map_transport_error(HttpTransportError error) noexcept {
    switch (error) {
    case HttpTransportError::none: return RpcError::none;
    case HttpTransportError::invalid_endpoint: return RpcError::invalid_endpoint;
    case HttpTransportError::connect_refused: return RpcError::connect_refused;
    case HttpTransportError::connect_timeout: return RpcError::connect_timeout;
    case HttpTransportError::connection_reset: return RpcError::connection_reset;
    case HttpTransportError::timeout: return RpcError::timeout;
    case HttpTransportError::io_error: return RpcError::transport_io;
    case HttpTransportError::cancelled: return RpcError::cancelled;
    case HttpTransportError::authorization_denied:
        return RpcError::authorization_denied;
    case HttpTransportError::unsupported_encoding:
        return RpcError::http_unsupported_encoding;
    case HttpTransportError::status_not_200: return RpcError::http_status;
    case HttpTransportError::malformed_response: return RpcError::http_malformed;
    case HttpTransportError::body_too_large: return RpcError::http_body_too_large;
    case HttpTransportError::truncated_body: return RpcError::http_truncated;
    case HttpTransportError::header_too_large: return RpcError::http_header_bounds;
    case HttpTransportError::malformed_headers: return RpcError::http_malformed;
    }
    return RpcError::http_malformed;
}

bool is_transport_grace_error(RpcError error) noexcept {
    switch (error) {
    case RpcError::connect_refused:
    case RpcError::connect_timeout:
    case RpcError::connection_reset:
    case RpcError::timeout:
    case RpcError::transport_io:
    case RpcError::cancelled:
    case RpcError::http_truncated:
        return true;
    default:
        return false;
    }
}

bool is_template_invalid_error(RpcError error) noexcept {
    switch (error) {
    case RpcError::template_validation_failed:
    case RpcError::invalid_blob_hex:
    case RpcError::invalid_hash_hex:
    case RpcError::blob_too_large:
    case RpcError::difficulty_zero:
    case RpcError::difficulty_overflow:
    case RpcError::difficulty_inconsistent:
    case RpcError::untrusted_response:
    case RpcError::status_not_ok:
    case RpcError::json_malformed:
    case RpcError::json_bounds:
    case RpcError::json_duplicate_key:
    case RpcError::json_root_not_object:
    case RpcError::jsonrpc_invalid:
    case RpcError::response_id_mismatch:
    case RpcError::response_unexpected_structure:
    case RpcError::response_missing_field:
    case RpcError::response_field_type:
    case RpcError::response_field_bounds:
    case RpcError::rpc_error:
    case RpcError::http_status:
    case RpcError::http_header_bounds:
    case RpcError::http_malformed:
    case RpcError::http_unsupported_encoding:
    case RpcError::http_unsupported_content_type:
    case RpcError::http_body_too_large:
        return true;
    default:
        return false;
    }
}

} // namespace

DaemonBridgeConfigValidation validate_daemon_bridge_config(
    const DaemonBridgeConfig& config) {
    auto fail = [](std::string message) {
        return DaemonBridgeConfigValidation{false, std::move(message)};
    };
    if (!is_loopback_ipv4_literal(config.host))
        return fail("daemon RPC host must be a literal IPv4 loopback address");
    if (config.port == 0)
        return fail("daemon RPC port must be nonzero");
    const bool mainnet_default_rpc =
        config.mainnet_opt_in && config.expected_nettype == "mainnet" &&
        config.port == 19950;
    if (!mainnet_default_rpc &&
        (config.port == 14650 || config.port == 14651 || config.port == 19950 ||
         config.port == 29950 || config.port == 39950))
        return fail("daemon RPC port must not be a production/default service port (14650, 14651, 19950, 29950, 39950)");
    if (!is_plain_bounded(config.wallet_address, 256, false))
        return fail("daemon RPC wallet address must be a bounded printable string");
    if (config.reserve_size > 255)
        return fail("getblocktemplate reserve_size must be <= 255");
    if (config.tip_poll_interval_ms == 0 || config.template_poll_interval_ms == 0)
        return fail("poll intervals must be positive");
    if (config.request_timeout_ms == 0 || config.connect_timeout_ms == 0)
        return fail("RPC timeouts must be positive");
    if (config.request_timeout_ms > 300000 || config.connect_timeout_ms > 300000)
        return fail("RPC timeouts exceed bounded maximum");
    if (config.status_stale_ms == 0 || config.template_freshness_ms == 0 ||
        config.outage_invalidate_ms == 0)
        return fail("freshness windows must be positive");
    if (config.retry_initial_ms == 0 || config.retry_max_ms == 0 ||
        config.retry_initial_ms > config.retry_max_ms)
        return fail("retry backoff bounds must satisfy 1 <= initial <= max");
    if (config.retry_max_ms > 3600000)
        return fail("retry_max_ms exceeds bounded maximum");
    if (config.template_timestamp_tolerance_ms > 120000)
        return fail("template_timestamp_tolerance_ms exceeds bounded maximum (120000)");
    if (config.max_rpc_response_bytes < 1024 ||
        config.max_rpc_response_bytes > 16 * 1024 * 1024)
        return fail("max_rpc_response_bytes must be between 1 KiB and 16 MiB");
    if (config.max_json_arena_bytes < config.max_rpc_response_bytes ||
        config.max_json_arena_bytes > 64 * 1024 * 1024)
        return fail("max_json_arena_bytes must be >= response bound and <= 64 MiB");
    if (config.max_http_header_bytes < 256 || config.max_http_header_bytes > 1024 * 1024)
        return fail("max_http_header_bytes must be between 256 and 1 MiB");
    if (config.max_http_header_lines == 0 || config.max_http_header_lines > 4096)
        return fail("max_http_header_lines out of bounds");
    if (config.max_http_header_line_bytes < 64 ||
        config.max_http_header_line_bytes > config.max_http_header_bytes)
        return fail("max_http_header_line_bytes out of bounds");
    if (config.max_json_depth == 0 || config.max_json_depth > 64)
        return fail("max_json_depth must be between 1 and 64");
    if (config.max_json_tokens == 0 || config.max_json_tokens > 100000)
        return fail("max_json_tokens out of bounds");
    if (config.max_json_fields == 0 || config.max_json_fields > 512)
        return fail("max_json_fields out of bounds");
    if (config.max_pending_events == 0 || config.max_pending_events > 1024)
        return fail("max_pending_events out of bounds");
    if (config.max_pending_template_bytes == 0 ||
        config.max_pending_template_bytes > 256 * 1024 * 1024)
        return fail("max_pending_template_bytes out of bounds");
    if (!config.expected_nettype.empty() && config.expected_nettype != "testnet" &&
        config.expected_nettype != "fakechain") {
        if (config.expected_nettype == "mainnet") {
            if (!config.mainnet_opt_in)
                return fail("expected_nettype mainnet requires explicit --mainnet opt-in; "
                            "mainnet is never accepted for isolated use");
        } else {
            return fail("expected_nettype must be \"testnet\", \"fakechain\" or an "
                        "explicitly opted-in \"mainnet\"; stagenet is never accepted");
        }
    }
    if (config.isolated_single_node && config.expected_nettype.empty())
        return fail("isolated_single_node requires an explicit expected_nettype");
    return DaemonBridgeConfigValidation{true, {}};
}

std::string_view describe(DaemonSyncState state) noexcept {
    switch (state) {
    case DaemonSyncState::disconnected: return "disconnected";
    case DaemonSyncState::connecting: return "connecting";
    case DaemonSyncState::unavailable: return "unavailable";
    case DaemonSyncState::unsynchronized: return "unsynchronized";
    case DaemonSyncState::synchronizing: return "synchronizing";
    case DaemonSyncState::ready: return "ready";
    case DaemonSyncState::degraded: return "degraded";
    case DaemonSyncState::stopping: return "stopping";
    }
    return "unknown";
}

std::string format_bridge_telemetry(const DaemonBridgeTelemetry& t) {
    std::ostringstream out;
    out << "{\"state\":" << json_quote(describe(t.state))
        << ",\"connected\":" << (t.connected ? "true" : "false")
        << ",\"synchronized\":" << (t.synchronized ? "true" : "false")
        << ",\"status_trusted\":" << (t.status_trusted ? "true" : "false")
        << ",\"status_fresh\":" << (t.status_fresh ? "true" : "false")
        << ",\"template_available\":" << (t.template_available ? "true" : "false")
        << ",\"template_fresh\":" << (t.template_fresh ? "true" : "false")
        << ",\"tip_authorized\":" << (t.tip_authorized ? "true" : "false")
        << ",\"request_inflight\":" << (t.request_inflight ? "true" : "false")
        << ",\"chain_verification_pending\":"
        << (t.chain_verification_pending ? "true" : "false")
        << ",\"reconnecting\":" << (t.reconnecting ? "true" : "false");
    auto optional_number = [&](const char* name,
                               const std::optional<std::uint64_t>& value) {
        out << ",\"" << name << "\":";
        if (value) out << *value;
        else out << "null";
    };
    optional_number("observed_height", t.observed_height);
    optional_number("target_height", t.target_height);
    out << ",\"top_block_hash\":" << json_quote(t.top_block_hash)
        << ",\"parent_hash\":" << json_quote(t.parent_hash)
        << ",\"template_id\":" << json_quote(t.template_id);
    optional_number("template_age_ms", t.template_age_ms);
    optional_number("status_age_ms", t.status_age_ms);
    optional_number("tip_age_ms", t.tip_age_ms);
    optional_number("tip_authority_deadline_ms", t.tip_authority_deadline_ms);
    optional_number("work_deadline_ms", t.work_deadline_ms);
    optional_number("inflight_age_ms", t.inflight_age_ms);
    out << ",\"status_polls\":" << t.status_polls
        << ",\"template_polls\":" << t.template_polls
        << ",\"header_polls\":" << t.header_polls
        << ",\"request_retries\":" << t.request_retries
        << ",\"timeouts\":" << t.timeouts
        << ",\"connect_errors\":" << t.connect_errors
        << ",\"transport_errors\":" << t.transport_errors
        << ",\"reset_errors\":" << t.reset_errors
        << ",\"http_errors\":" << t.http_errors
        << ",\"json_errors\":" << t.json_errors
        << ",\"protocol_errors\":" << t.protocol_errors
        << ",\"rpc_errors\":" << t.rpc_errors
        << ",\"difficulty_errors\":" << t.difficulty_errors
        << ",\"invalid_templates\":" << t.invalid_templates
        << ",\"template_publishes\":" << t.template_publishes
        << ",\"template_refreshes\":" << t.template_refreshes
        << ",\"template_timestamp_refreshes\":" << t.template_timestamp_refreshes
        << ",\"stale_responses\":" << t.stale_responses
        << ",\"late_responses\":" << t.late_responses
        << ",\"superseded_instance_responses\":"
        << t.superseded_instance_responses
        << ",\"shutdown_discarded_responses\":"
        << t.shutdown_discarded_responses
        << ",\"reconnects\":" << t.reconnects
        << ",\"unsynchronized_observations\":" << t.unsynchronized_observations
        << ",\"chain_verification_failures\":" << t.chain_verification_failures
        << ",\"unknown_ancestry_failures\":" << t.unknown_ancestry_failures
        << ",\"tip_changes\":" << t.tip_changes
        << ",\"reorganizations\":" << t.reorganizations
        << ",\"template_transitions\":" << t.template_transitions
        << ",\"freshness_expirations\":" << t.freshness_expirations
        << ",\"outage_invalidations\":" << t.outage_invalidations
        << ",\"pending_event_rejections\":" << t.pending_event_rejections
        << ",\"pending_event_superseded\":" << t.pending_event_superseded
        << ",\"pending_event_overflows\":" << t.pending_event_overflows
        << ",\"max_rpc_response_bytes_seen\":" << t.max_rpc_response_bytes_seen
        << ",\"rpc_response_buffer_bound_bytes\":"
        << t.rpc_response_buffer_bound_bytes
        << ",\"json_arena_bound_bytes\":" << t.json_arena_bound_bytes
        << ",\"worker_transient_bound_bytes\":" << t.worker_transient_bound_bytes
        << ",\"consecutive_failures\":" << t.consecutive_failures
        << ",\"next_retry_backoff_ms\":" << t.next_retry_backoff_ms
        << ",\"expected_nettype\":" << json_quote(t.expected_nettype)
        << ",\"observed_nettype\":" << json_quote(t.observed_nettype)
        << ",\"nettype_mismatches\":" << t.nettype_mismatches
        << ",\"daemon_offline\":" << (t.daemon_offline ? "true" : "false")
        << ",\"sync_reason\":" << json_quote(t.sync_reason)
        << ",\"outgoing_connections\":" << t.outgoing_connections
        << ",\"incoming_connections\":" << t.incoming_connections
        << ",\"last_error\":" << json_quote(t.last_error)
        << ",\"rpc_latency_samples\":" << t.rpc_latency_samples
        << ",\"rpc_latency_total_ns\":" << t.rpc_latency_total_ns
        << ",\"rpc_latency_max_ns\":" << t.rpc_latency_max_ns
        << ",\"rpc_latency_last_ns\":" << t.rpc_latency_last_ns
        << ",\"tip_to_template_samples\":" << t.tip_to_template_samples
        << ",\"tip_to_template_total_ns\":" << t.tip_to_template_total_ns
        << ",\"tip_to_template_max_ns\":" << t.tip_to_template_max_ns
        << ",\"tip_to_template_last_ns\":" << t.tip_to_template_last_ns
        << ",\"pending_template_bytes\":" << t.pending_template_bytes
        << ",\"pending_template_bytes_high_water\":"
        << t.pending_template_bytes_high_water << '}';
    return out.str();
}

DaemonBridgeState::DaemonBridgeState(DaemonBridgeConfig config,
                                     std::optional<std::uint64_t> session_id_override)
    : config_(std::move(config)), state_(DaemonSyncState::connecting) {
    static std::atomic<std::uint64_t> session_counter{0};
    session_id_ = session_id_override.value_or(++session_counter);
    if (session_id_ == 0) session_id_ = ++session_counter;
    counters_ = DaemonBridgeTelemetry{};
}

bool DaemonBridgeState::status_is_fresh(std::uint64_t now_ms) const noexcept {
    return status_trusted_ && has_status_ && now_ms >= status_observed_ms_ &&
           now_ms - status_observed_ms_ < config_.status_stale_ms;
}

bool DaemonBridgeState::template_is_fresh(std::uint64_t now_ms) const noexcept {
    return template_available_ && now_ms >= template_observed_ms_ &&
           now_ms - template_observed_ms_ < config_.template_freshness_ms;
}

std::optional<std::uint64_t>
DaemonBridgeState::tip_authority_deadline() const noexcept {
    if (!has_tip_ || !status_trusted_) return std::nullopt;
    return add_ms(status_observed_ms_, config_.status_stale_ms);
}

std::optional<std::uint64_t>
DaemonBridgeState::work_deadline() const noexcept {
    if (!template_published_ || !template_available_) return std::nullopt;
    const auto template_deadline =
        add_ms(template_observed_ms_, config_.template_freshness_ms);
    const auto outage_deadline =
        add_ms(status_observed_ms_, config_.outage_invalidate_ms);
    return std::min(template_deadline, outage_deadline);
}

bool DaemonBridgeState::state_is_synchronized() const noexcept {
    if (!status_trusted_ || !has_status_) return false;
    const bool single_node = config_.isolated_single_node &&
                             config_.expected_nettype != "mainnet";
    return daemon_status_synchronized(status_, single_node);
}

bool DaemonBridgeState::template_matches_status() const noexcept {
    if (!last_template_ || !has_status_ || !status_trusted_) return false;
    return last_template_->height == status_.height &&
           last_template_->prev_hash == status_.top_block_hash &&
           last_template_->difficulty == status_.difficulty;
}

void DaemonBridgeState::record_latency(std::uint64_t latency_ns) noexcept {
    ++counters_.rpc_latency_samples;
    counters_.rpc_latency_total_ns += latency_ns;
    counters_.rpc_latency_last_ns = latency_ns;
    if (latency_ns > counters_.rpc_latency_max_ns)
        counters_.rpc_latency_max_ns = latency_ns;
}

void DaemonBridgeState::note_pending_bytes(std::uint64_t bytes) noexcept {
    counters_.pending_template_bytes = bytes;
    if (bytes > counters_.pending_template_bytes_high_water)
        counters_.pending_template_bytes_high_water = bytes;
}

void DaemonBridgeState::note_pending_event_rejected() noexcept {
    ++counters_.pending_event_rejections;
}

void DaemonBridgeState::note_pending_event_superseded() noexcept {
    ++counters_.pending_event_superseded;
}

void DaemonBridgeState::note_pending_event_overflow() noexcept {
    ++counters_.pending_event_overflows;
}

void DaemonBridgeState::classify_tip_change(
    const std::optional<TemplateFingerprint>& previous, const GetInfoResult& info,
    TemplateTransition& transition, bool& needs_ancestry_check,
    bool& is_reorganization) const {
    needs_ancestry_check = false;
    is_reorganization = false;
    if (!previous) {
        transition = TemplateTransition::initial_publication;
        return;
    }
    if (info.height > previous->height) {
        transition = TemplateTransition::height_advance;
        return;
    }
    if (info.height < previous->height) {
        transition = TemplateTransition::lower_height_chain_transition;
        needs_ancestry_check = true;
        is_reorganization = true;
        return;
    }
    if (info.top_block_hash == previous->prev_hash) {
        transition = TemplateTransition::same_parent_new_template;
        return;
    }
    transition = TemplateTransition::same_height_parent_change;
    needs_ancestry_check = true;
    is_reorganization = true;
}

void DaemonBridgeState::fill_authority(BridgeEvent& event, std::uint64_t now_ms,
                                       bool tip_authorized,
                                       bool invalidate_work) const {
    (void)now_ms;
    event.has_authority = true;
    event.tip_authorized = tip_authorized;
    event.invalidate_work = event.invalidate_work || invalidate_work;
    if (tip_authorized) {
        event.tip_authority_deadline_ms = tip_authority_deadline();
        event.work_deadline_ms = invalidate_work ? std::nullopt : work_deadline();
    } else {
        event.tip_authority_deadline_ms.reset();
        event.work_deadline_ms = invalidate_work ? std::nullopt : work_deadline();
        event.tip.reset();
    }
    if (event.work_deadline_ms && !invalidate_work && last_template_ &&
        template_available_ && template_published_) {
        event.work_template =
            TemplateLeaseIdentity{last_template_->template_id,
                                  last_template_->content_digest};
    } else {
        event.work_template.reset();
    }
}

void DaemonBridgeState::emit_tip_observation(std::uint64_t now_ms,
                                             std::vector<BridgeEvent>& events,
                                             TemplateTransition transition,
                                             std::string reason) {
    if (!has_status_) return;
    ChainTipObservation tip;
    tip.height = status_.height;
    tip.top_hash = status_.top_block_hash;
    tip.next_difficulty = status_.difficulty;
    tip.nettype = status_.nettype;
    tip.version = status_.version;
    tip.generation = status_generation_;
    tip_authorized_ = true;
    BridgeEvent event;
    event.kind = BridgeEventKind::tip_changed;
    event.transition = transition;
    event.reason = std::move(reason);
    event.tip = tip;
    event.source_generation = status_generation_;
    fill_authority(event, now_ms, true, false);
    events.push_back(std::move(event));
    server_tip_known_ = true;
    tip_withdrawn_ = false;
    last_emitted_tip_deadline_ = tip_authority_deadline();
    last_emitted_work_deadline_ = work_deadline();
}

void DaemonBridgeState::withdraw_tip_authority(
    std::uint64_t now_ms, std::vector<BridgeEvent>& events, std::string reason,
    bool invalidate_work) {
    tip_authorized_ = false;
    if (invalidate_work) {
        invalidate_template(now_ms, events, std::move(reason), false);
        return;
    }
    if (server_tip_known_) {
        BridgeEvent event;
        event.kind = BridgeEventKind::tip_withdrawn;
        event.transition = TemplateTransition::none;
        event.reason = std::move(reason);
        event.source_generation = status_generation_;
        fill_authority(event, now_ms, false, false);
        events.push_back(std::move(event));
        server_tip_known_ = false;
        tip_withdrawn_ = true;
        last_emitted_tip_deadline_.reset();
        last_emitted_work_deadline_ = work_deadline();
    }
}

void DaemonBridgeState::invalidate_template(std::uint64_t now_ms,
                                            std::vector<BridgeEvent>& events,
                                            std::string reason, bool keep_tip) {
    const bool had_published = template_published_ || template_available_;
    const bool keep_tip_effective =
        keep_tip && status_is_fresh(now_ms) && has_status_ && status_trusted_ &&
        tip_authorized_ && !chain_verification_pending_ && chain_verified_;
    const bool had_server_tip = server_tip_known_;
    if (!keep_tip_effective) tip_authorized_ = false;
    template_available_ = false;
    template_published_ = false;
    if (had_published || (!keep_tip_effective && had_server_tip)) {
        BridgeEvent event;
        event.kind = BridgeEventKind::unavailable;
        event.transition = TemplateTransition::template_unavailable;
        event.reason = std::move(reason);
        event.source_generation = status_generation_;
        if (keep_tip_effective) {
            ChainTipObservation tip;
            tip.height = status_.height;
            tip.top_hash = status_.top_block_hash;
            tip.next_difficulty = status_.difficulty;
            tip.nettype = status_.nettype;
            tip.version = status_.version;
            tip.generation = status_generation_;
            event.tip = tip;
            tip_authorized_ = true;
            fill_authority(event, now_ms, true, true);
            server_tip_known_ = true;
            tip_withdrawn_ = false;
        } else {
            server_tip_known_ = false;
            tip_withdrawn_ = true;
            fill_authority(event, now_ms, false, true);
        }
        events.push_back(std::move(event));
        last_emitted_tip_deadline_ = keep_tip_effective ? tip_authority_deadline()
                                                         : std::nullopt;
        last_emitted_work_deadline_.reset();
    } else {
        if (!keep_tip_effective) {
            server_tip_known_ = false;
            last_emitted_tip_deadline_.reset();
        }
        last_emitted_work_deadline_.reset();
    }
}

void DaemonBridgeState::handle_status_success(
    const GetInfoResult& info, std::uint64_t now_ms,
    std::uint64_t request_generation, std::vector<BridgeEvent>& events) {
    has_status_ = true;
    status_ = info;
    status_observed_ms_ = now_ms;
    status_trusted_ = false;
    connected_ = true;
    next_status_due_ms_ = add_ms(now_ms, config_.tip_poll_interval_ms);

    counters_.observed_nettype = info.nettype;
    counters_.daemon_offline = info.offline;
    // The official daemon derives nettype and the mainnet/testnet/stagenet
    // flags from one net_type value (core_rpc_server.cpp on_get_info), so a
    // response where they disagree is not from an official daemon.
    const bool nettype_flags_consistent =
        info.nettype == "mainnet"
            ? (info.mainnet && !info.testnet && !info.stagenet)
            : info.nettype == "testnet"
                  ? (info.testnet && !info.mainnet && !info.stagenet)
                  : info.nettype == "fakechain"
                        ? (!info.testnet && !info.mainnet && !info.stagenet)
                        : info.nettype == "stagenet"
                              ? (info.stagenet && !info.mainnet && !info.testnet)
                              : false;
    if (!config_.expected_nettype.empty() &&
        (info.nettype != config_.expected_nettype || !nettype_flags_consistent)) {
        // Live-isolated policy: the daemon is not the network the operator
        // declared. Fail closed on every poll; never authorize a tip.
        ++counters_.nettype_mismatches;
        state_ = DaemonSyncState::unavailable;
        tip_authorized_ = false;
        counters_.last_error =
            nettype_flags_consistent
                ? "get_info: nettype_mismatch (daemon reports '" +
                      info.nettype.substr(0, 16) + "', expected '" +
                      config_.expected_nettype + "')"
                : "get_info: nettype_mismatch (nettype/flag fields inconsistent)";
        invalidate_template(now_ms, events, "nettype_mismatch", false);
        // Reachable but unusable: poll at the configured cadence, never hot.
        retry_not_before_ms_ = next_status_due_ms_;
        return;
    }
    const bool single_node = config_.isolated_single_node &&
                             config_.expected_nettype != "mainnet";
    const bool offline = info.offline && !single_node;
    const bool behind = info.target_height != 0 &&
                        info.height < info.target_height;
    if (!daemon_status_synchronized(info, single_node)) {
        if (offline) {
            state_ = DaemonSyncState::unavailable;
        } else if (behind) {
            ++counters_.unsynchronized_observations;
            if (previous_sync_height_ && info.height > *previous_sync_height_)
                state_ = DaemonSyncState::synchronizing;
            else
                state_ = DaemonSyncState::unsynchronized;
            previous_sync_height_ = info.height;
        } else {
            ++counters_.unsynchronized_observations;
            state_ = DaemonSyncState::unsynchronized;
        }
        tip_authorized_ = false;
        invalidate_template(now_ms, events,
                            offline ? "daemon_offline" : "daemon_unsynchronized",
                            false);
        // A reachable but offline/unsynchronized daemon is polled at the
        // configured cadence; without this the untrusted status re-polled
        // on every owner-loop iteration (one TCP connection each).
        retry_not_before_ms_ = next_status_due_ms_;
        return;
    }

    previous_sync_height_.reset();
    status_trusted_ = true;
    tip_observed_ms_ = now_ms;
    outage_active_ = false;
    if (chain_verification_pending_ && has_tip_ &&
        info.height == last_tip_.height &&
        info.top_block_hash == last_tip_.top_block_hash &&
        info.difficulty == last_tip_.difficulty) {
        next_status_due_ms_ = add_ms(now_ms, config_.tip_poll_interval_ms);
        state_ = DaemonSyncState::degraded;
        return;
    }
    ++status_generation_;

    auto current_tip = [&]() {
        ChainTipObservation tip;
        tip.height = info.height;
        tip.top_hash = info.top_block_hash;
        tip.next_difficulty = info.difficulty;
        tip.nettype = info.nettype;
        tip.version = info.version;
        tip.generation = status_generation_;
        return tip;
    };

    const bool had_old_tip = has_tip_;
    const GetInfoResult old_tip = last_tip_;
    bool needs_ancestry_check = false;
    bool is_reorganization = false;
    TemplateTransition transition = TemplateTransition::none;

    const bool last_compatible =
        last_template_ && last_template_->height == info.height &&
        last_template_->prev_hash == info.top_block_hash &&
        last_template_->difficulty == info.difficulty;
    const bool tip_changed = !had_old_tip || info.height != old_tip.height ||
                             info.top_block_hash != old_tip.top_block_hash ||
                             info.difficulty != old_tip.difficulty;
    if (had_old_tip) {
        if (info.height < old_tip.height) {
            needs_ancestry_check = true;
            is_reorganization = true;
            transition = TemplateTransition::lower_height_chain_transition;
        } else if (info.height == old_tip.height &&
                   info.top_block_hash != old_tip.top_block_hash) {
            needs_ancestry_check = true;
            is_reorganization = true;
            transition = TemplateTransition::same_height_parent_change;
        } else if (info.height > old_tip.height) {
            transition = last_template_ ? TemplateTransition::height_advance
                                        : TemplateTransition::none;
        } else if (info.height == old_tip.height &&
                   info.top_block_hash == old_tip.top_block_hash &&
                   info.difficulty != old_tip.difficulty) {
            transition = TemplateTransition::same_parent_new_template;
        }
    }
    if (last_template_ && info.height == last_template_->height &&
        info.top_block_hash != last_template_->prev_hash)
        needs_ancestry_check = true;

    const bool data_changed =
        tip_changed || !last_compatible || !template_available_;
    if (tip_changed) {
        ++counters_.tip_changes;
        if (is_reorganization) ++counters_.reorganizations;
        last_tip_ = info;
        has_tip_ = true;
        if (last_template_ && !last_compatible) {
            template_available_ = false;
            template_published_ = false;
        }
        if (!last_template_ || !last_compatible) tip_changed_ms_ = now_ms;
        if (needs_ancestry_check) {
            chain_verification_pending_ = true;
            chain_verified_ = false;
            tip_authorized_ = false;
            pending_transition_ = transition;
            pending_header_height_ = info.height - 1;
            pending_header_hash_ = info.top_block_hash;
            pending_header_status_generation_ = status_generation_;
            next_header_due_ms_ = now_ms;
            tip_withdrawn_ = true;
            server_tip_known_ = false;
            BridgeEvent event;
            event.kind = BridgeEventKind::tip_changed;
            event.transition = transition;
            event.reason = "requires_ancestry_verification";
            event.source_generation = status_generation_;
            event.request_generation = request_generation;
            fill_authority(event, now_ms, false, true);
            events.push_back(std::move(event));
            last_emitted_tip_deadline_.reset();
            last_emitted_work_deadline_.reset();
        } else {
            chain_verification_pending_ = false;
            chain_verified_ = true;
            tip_authorized_ = true;
            BridgeEvent event;
            event.kind = BridgeEventKind::tip_changed;
            event.transition = transition;
            event.reason = "tip_observed";
            event.tip = current_tip();
            event.source_generation = status_generation_;
            event.request_generation = request_generation;
            fill_authority(event, now_ms, true, false);
            events.push_back(std::move(event));
            server_tip_known_ = true;
            tip_withdrawn_ = false;
            last_emitted_tip_deadline_ = tip_authority_deadline();
            last_emitted_work_deadline_ = work_deadline();
        }
    } else if (!needs_ancestry_check) {
        if (!tip_authorized_ || !server_tip_known_) {
            emit_tip_observation(now_ms, events, TemplateTransition::none,
                                 "tip_restored");
        } else {
            BridgeEvent event;
            event.kind = BridgeEventKind::authority_state;
            event.transition = TemplateTransition::none;
            event.reason = "status_refresh";
            event.tip = current_tip();
            event.source_generation = status_generation_;
            event.request_generation = request_generation;
            fill_authority(event, now_ms, true, false);
            events.push_back(std::move(event));
            last_emitted_tip_deadline_ = tip_authority_deadline();
            last_emitted_work_deadline_ = work_deadline();
        }
    }

    if (!needs_ancestry_check) {
        chain_verification_pending_ = false;
        chain_verified_ = true;
        if (data_changed || !template_published_ || !template_matches_status())
            next_template_due_ms_ = now_ms;
        else if (next_template_due_ms_ == 0)
            next_template_due_ms_ = add_ms(now_ms, config_.template_poll_interval_ms);
        if (template_available_ && template_matches_status() &&
            template_is_fresh(now_ms))
            state_ = DaemonSyncState::ready;
        else if (template_available_)
            state_ = DaemonSyncState::degraded;
        else
            state_ = DaemonSyncState::unavailable;
    } else {
        state_ = DaemonSyncState::degraded;
    }
}

namespace {

// MP-008B: true when `fresh` differs from `published` only by a header
// timestamp that is not older than, and at most `tolerance_s` seconds ahead
// of, the published one. Every other consensus-relevant field (height,
// parent, difficulty, version, nonce8, coinbase, transaction set and tree
// root) must be identical; anything else is genuinely new work.
bool timestamp_only_refresh(const TemplateSnapshot& published,
                            const TemplateSnapshot& fresh,
                            std::uint64_t tolerance_s) {
    if (tolerance_s == 0) return false;
    const auto* a = published.full_template();
    const auto* b = fresh.full_template();
    if (a == nullptr || b == nullptr) return false;
    if (published.height() != fresh.height() ||
        published.previous_hash() != fresh.previous_hash() ||
        !(published.network_difficulty() == fresh.network_difficulty()))
        return false;
    if (b->header.timestamp < a->header.timestamp ||
        b->header.timestamp - a->header.timestamp > tolerance_s)
        return false;
    return a->header.major_version == b->header.major_version &&
           a->header.minor_version == b->header.minor_version &&
           a->header.previous_hash == b->header.previous_hash &&
           a->header.nonce8 == b->header.nonce8 &&
           a->header.search_nonce == b->header.search_nonce &&
           a->header.proof == b->header.proof &&
           a->coinbase_height == b->coinbase_height &&
           a->miner_tx_unlock_time == b->miner_tx_unlock_time &&
           a->miner_tx == b->miner_tx && a->miner_tx_hash == b->miner_tx_hash &&
           a->tx_hashes == b->tx_hashes &&
           a->transaction_tree_root == b->transaction_tree_root;
}

} // namespace

void DaemonBridgeState::handle_template_success(
    const GetBlockTemplateResult& templ, std::uint64_t now_ms,
    std::uint64_t request_generation, std::vector<BridgeEvent>& events) {
    if (!templ.snapshot || !templ.snapshot->validated()) {
        handle_failure(RpcError::template_validation_failed,
                       RpcOperation::get_block_template, now_ms, events);
        return;
    }
    if (!status_trusted_ || !status_is_fresh(now_ms) ||
        !state_is_synchronized() || chain_verification_pending_ ||
        !chain_verified_) {
        ++counters_.stale_responses;
        next_status_due_ms_ = now_ms;
        next_template_due_ms_ = now_ms;
        state_ = template_available_ ? DaemonSyncState::degraded
                                     : DaemonSyncState::unavailable;
        return;
    }
    const TemplateSnapshot& snapshot = *templ.snapshot;
    const bool matches_status =
        snapshot.height() == status_.height &&
        snapshot.previous_hash() == status_.top_block_hash &&
        snapshot.network_difficulty() == status_.difficulty;
    if (!matches_status) {
        // Valid but conflicting template evidence: promptly withdraw
        // incompatible/uncertain authority, invalidate old work, and require a
        // fresh status inquiry before any restoration.
        ++counters_.unknown_ancestry_failures;
        ++counters_.stale_responses;
        tip_authorized_ = false;
        server_tip_known_ = false;
        status_trusted_ = false;
        template_available_ = false;
        template_published_ = false;
        tip_withdrawn_ = true;
        BridgeEvent event;
        event.kind = BridgeEventKind::template_invalid;
        event.transition = TemplateTransition::unknown_parent_ancestry;
        event.reason = "template_parent_or_height_or_difficulty_mismatch";
        event.source_generation = status_generation_;
        event.request_generation = request_generation;
        fill_authority(event, now_ms, false, true);
        events.push_back(std::move(event));
        state_ = DaemonSyncState::unavailable;
        retry_backoff_ms_ = retry_backoff_ms_ == 0
                                ? config_.retry_initial_ms
                                : std::min(config_.retry_max_ms,
                                           retry_backoff_ms_ > config_.retry_max_ms / 2
                                               ? config_.retry_max_ms
                                               : retry_backoff_ms_ * 2);
        counters_.next_retry_backoff_ms = retry_backoff_ms_;
        retry_not_before_ms_ = add_ms(now_ms, retry_backoff_ms_);
        next_status_due_ms_ = retry_not_before_ms_;
        next_template_due_ms_ = retry_not_before_ms_;
        last_emitted_tip_deadline_.reset();
        last_emitted_work_deadline_.reset();
        return;
    }
    const std::size_t snapshot_bytes = snapshot.retained_bytes();
    if (snapshot_bytes > config_.max_pending_template_bytes) {
        ++counters_.pending_event_rejections;
        ++counters_.invalid_templates;
        BridgeEvent event;
        event.kind = BridgeEventKind::template_invalid;
        event.reason = "pending_template_budget_rejected";
        event.source_generation = status_generation_;
        event.request_generation = request_generation;
        events.push_back(std::move(event));
        state_ = template_available_ ? DaemonSyncState::degraded
                                     : DaemonSyncState::unavailable;
        schedule_retry(RpcOperation::get_block_template, now_ms);
        next_template_due_ms_ = retry_not_before_ms_;
        return;
    }

    const bool same_fingerprint =
        last_template_ &&
        fingerprint_equal(last_template_->template_id,
                          last_template_->content_digest, last_template_->height,
                          last_template_->prev_hash, last_template_->difficulty,
                          snapshot.template_id(), snapshot.content_digest(),
                          snapshot.height(), snapshot.previous_hash(),
                          snapshot.network_difficulty());
    const bool timestamp_refresh =
        !same_fingerprint && template_published_ && template_available_ &&
        last_template_ && published_snapshot_ &&
        timestamp_only_refresh(*published_snapshot_, snapshot,
                               config_.template_timestamp_tolerance_ms / 1000);
    const bool refresh = (same_fingerprint && template_published_) || timestamp_refresh;
    TemplateTransition transition = TemplateTransition::none;
    if (timestamp_refresh) {
        transition = TemplateTransition::identical_template;
    } else if (!last_template_) {
        transition = TemplateTransition::initial_publication;
    } else if (same_fingerprint) {
        transition = TemplateTransition::identical_template;
    } else if (snapshot.height() > last_template_->height) {
        transition = TemplateTransition::height_advance;
    } else if (snapshot.height() < last_template_->height) {
        transition = TemplateTransition::lower_height_chain_transition;
    } else if (snapshot.previous_hash() == last_template_->prev_hash) {
        transition = TemplateTransition::same_parent_new_template;
    } else {
        transition = TemplateTransition::same_height_parent_change;
    }

    if (!timestamp_refresh) {
        TemplateFingerprint fingerprint;
        fingerprint.template_id = snapshot.template_id();
        fingerprint.content_digest = snapshot.content_digest();
        fingerprint.height = snapshot.height();
        fingerprint.prev_hash = snapshot.previous_hash();
        fingerprint.difficulty = snapshot.network_difficulty();
        last_template_ = std::move(fingerprint);
        published_snapshot_ = templ.snapshot;
    } else {
        ++counters_.template_timestamp_refreshes;
    }
    // A timestamp-only refresh re-confirms the already published work.
    const std::shared_ptr<const TemplateSnapshot>& effective =
        timestamp_refresh ? published_snapshot_ : templ.snapshot;
    template_available_ = true;
    template_published_ = true;
    template_observed_ms_ = now_ms;
    tip_authorized_ = true;
    server_tip_known_ = true;
    tip_withdrawn_ = false;
    retry_backoff_ms_ = 0;
    counters_.next_retry_backoff_ms = 0;
    retry_not_before_ms_ = 0;
    next_template_due_ms_ = add_ms(now_ms, config_.template_poll_interval_ms);
    state_ = DaemonSyncState::ready;
    if (!refresh && transition != TemplateTransition::identical_template)
        ++counters_.template_transitions;
    if (refresh) ++counters_.template_refreshes;
    else ++counters_.template_publishes;
    if (tip_changed_ms_ && now_ms >= *tip_changed_ms_) {
        const auto latency = now_ms - *tip_changed_ms_;
        ++counters_.tip_to_template_samples;
        counters_.tip_to_template_total_ns += latency * 1'000'000ull;
        counters_.tip_to_template_last_ns = latency * 1'000'000ull;
        if (latency * 1'000'000ull > counters_.tip_to_template_max_ns)
            counters_.tip_to_template_max_ns = latency * 1'000'000ull;
        tip_changed_ms_.reset();
    }
    BridgeEvent event;
    event.kind = refresh ? BridgeEventKind::template_refresh
                         : BridgeEventKind::template_publish;
    event.transition = transition;
    event.reason = refresh ? "authoritative_template_refresh"
                           : "authoritative_template_update";
    ChainTipObservation tip;
    tip.height = status_.height;
    tip.top_hash = status_.top_block_hash;
    tip.next_difficulty = status_.difficulty;
    tip.nettype = status_.nettype;
    tip.version = status_.version;
    tip.generation = status_generation_;
    event.tip = tip;
    event.snapshot = effective;
    event.template_id = effective->template_id();
    event.expected_reward = templ.expected_reward;
    event.validation_ns = templ.validation_ns;
    event.source_generation = status_generation_;
    event.request_generation = request_generation;
    fill_authority(event, now_ms, true, false);
    events.push_back(std::move(event));
    last_emitted_tip_deadline_ = tip_authority_deadline();
    last_emitted_work_deadline_ = work_deadline();
}

void DaemonBridgeState::handle_header_success(
    const BlockHeaderResult& header, std::uint64_t now_ms,
    std::vector<BridgeEvent>& events) {
    if (!chain_verification_pending_) return;
    if (pending_header_status_generation_ != status_generation_ ||
        !status_trusted_) {
        ++counters_.stale_responses;
        return;
    }
    if (!status_is_fresh(now_ms)) {
        // Matching request generation is insufficient when the supporting
        // node status lease has expired. Do not restore authority; require a
        // fresh status response first while keeping pending verification.
        ++counters_.stale_responses;
        chain_verified_ = false;
        tip_authorized_ = false;
        if (server_tip_known_)
            withdraw_tip_authority(now_ms, events,
                                   "status_expired_before_ancestry_verification",
                                   false);
        next_status_due_ms_ = now_ms;
        next_header_due_ms_ = now_ms;
        state_ = DaemonSyncState::degraded;
        return;
    }
    const bool matches =
        header.height == pending_header_height_ &&
        header.hash == pending_header_hash_ && !header.orphan_status &&
        !header.untrusted;
    if (!matches) {
        ++counters_.chain_verification_failures;
        ++counters_.unknown_ancestry_failures;
        ++counters_.consecutive_failures;
        retry_backoff_ms_ = retry_backoff_ms_ == 0
                                ? config_.retry_initial_ms
                                : std::min(config_.retry_max_ms,
                                           retry_backoff_ms_ > config_.retry_max_ms / 2
                                               ? config_.retry_max_ms
                                               : retry_backoff_ms_ * 2);
        counters_.next_retry_backoff_ms = retry_backoff_ms_;
        retry_not_before_ms_ = add_ms(now_ms, retry_backoff_ms_);
        next_header_due_ms_ = retry_not_before_ms_;
        chain_verified_ = false;
        tip_authorized_ = false;
        state_ = DaemonSyncState::unavailable;
        const bool had_work = template_available_ || template_published_;
        const bool had_tip = server_tip_known_ || tip_authorized_;
        template_available_ = false;
        template_published_ = false;
        server_tip_known_ = false;
        tip_authorized_ = false;
        BridgeEvent event;
        event.kind = BridgeEventKind::unavailable;
        event.transition = TemplateTransition::unknown_parent_ancestry;
        event.reason = "chain_verification_failed";
        event.source_generation = status_generation_;
        fill_authority(event, now_ms, false, true);
        events.push_back(std::move(event));
        tip_withdrawn_ = true;
        last_emitted_tip_deadline_.reset();
        last_emitted_work_deadline_.reset();
        (void)had_work;
        (void)had_tip;
        return;
    }
    chain_verification_pending_ = false;
    chain_verified_ = true;
    tip_authorized_ = true;
    retry_backoff_ms_ = 0;
    counters_.next_retry_backoff_ms = 0;
    retry_not_before_ms_ = 0;
    next_header_due_ms_ = 0;
    next_template_due_ms_ = now_ms;
    state_ = template_available_ ? DaemonSyncState::degraded
                                 : DaemonSyncState::unavailable;
    ChainTipObservation tip;
    tip.height = status_.height;
    tip.top_hash = status_.top_block_hash;
    tip.next_difficulty = status_.difficulty;
    tip.nettype = status_.nettype;
    tip.version = status_.version;
    tip.generation = status_generation_;
    BridgeEvent event;
    event.kind = BridgeEventKind::tip_changed;
    event.transition = pending_transition_;
    event.reason = "ancestry_verified";
    event.tip = tip;
    event.source_generation = status_generation_;
    fill_authority(event, now_ms, true, false);
    events.push_back(std::move(event));
    server_tip_known_ = true;
    tip_withdrawn_ = false;
    last_emitted_tip_deadline_ = tip_authority_deadline();
    last_emitted_work_deadline_ = work_deadline();
}

void DaemonBridgeState::schedule_retry(RpcOperation operation,
                                       std::uint64_t now_ms) {
    (void)now_ms;
    const std::uint64_t due =
        std::max(retry_not_before_ms_, add_ms(now_ms, 0));
    switch (operation) {
    case RpcOperation::get_info: next_status_due_ms_ = due; break;
    case RpcOperation::get_block_template: next_template_due_ms_ = due; break;
    case RpcOperation::get_block_header_by_height:
    case RpcOperation::get_block_header_by_hash: next_header_due_ms_ = due; break;
    case RpcOperation::submit_block: next_template_due_ms_ = due; break;
    }
}

void DaemonBridgeState::record_last_error(RpcError error, RpcOperation operation,
                                          std::string_view detail) {
    std::string text(describe(operation));
    text += ": ";
    text += describe(error);
    if (!detail.empty()) {
        text += " (";
        text.append(detail.substr(0, 120));
        text += ')';
    }
    counters_.last_error = std::move(text);
}

void DaemonBridgeState::handle_failure(RpcError error, RpcOperation operation,
                                       std::uint64_t now_ms,
                                       std::vector<BridgeEvent>& events,
                                       std::string_view detail) {
    record_last_error(error, operation, detail);
    ++counters_.consecutive_failures;
    if (error == RpcError::timeout || error == RpcError::connect_timeout)
        ++counters_.timeouts;
    if (error == RpcError::connect_refused || error == RpcError::connect_timeout)
        ++counters_.connect_errors;
    if (error == RpcError::connection_reset) ++counters_.reset_errors;
    if (error == RpcError::transport_io || error == RpcError::invalid_endpoint ||
        error == RpcError::cancelled)
        ++counters_.transport_errors;
    if (rpc_error_is_http(error)) ++counters_.http_errors;
    if (rpc_error_is_json(error)) ++counters_.json_errors;
    if (error == RpcError::rpc_error) ++counters_.rpc_errors;
    if (error == RpcError::difficulty_zero ||
        error == RpcError::difficulty_overflow ||
        error == RpcError::difficulty_inconsistent) {
        ++counters_.difficulty_errors;
        ++counters_.protocol_errors;
    }
    if (rpc_error_is_protocol(error) && error != RpcError::rpc_error &&
        error != RpcError::difficulty_zero &&
        error != RpcError::difficulty_overflow &&
        error != RpcError::difficulty_inconsistent)
        ++counters_.protocol_errors;

    reconnecting_ = is_transport_grace_error(error);
    if (retry_backoff_ms_ == 0) {
        retry_backoff_ms_ = config_.retry_initial_ms;
    } else if (retry_backoff_ms_ <= config_.retry_max_ms / 2) {
        retry_backoff_ms_ *= 2;
    } else {
        retry_backoff_ms_ = config_.retry_max_ms;
    }
    counters_.next_retry_backoff_ms = retry_backoff_ms_;
    retry_not_before_ms_ = add_ms(now_ms, retry_backoff_ms_);
    ++counters_.request_retries;

    if (operation == RpcOperation::get_block_template) {
        if (error == RpcError::node_busy) {
            ++counters_.unsynchronized_observations;
            status_trusted_ = false;
            invalidate_template(now_ms, events, "template_core_busy", false);
            state_ = DaemonSyncState::unsynchronized;
            next_status_due_ms_ = retry_not_before_ms_;
            next_template_due_ms_ = retry_not_before_ms_;
            return;
        }
        if (is_transport_grace_error(error)) {
            state_ = template_available_ ? DaemonSyncState::degraded
                                         : DaemonSyncState::disconnected;
            schedule_retry(operation, now_ms);
            return;
        }
        if (is_template_invalid_error(error)) {
            ++counters_.invalid_templates;
            BridgeEvent event;
            event.kind = BridgeEventKind::template_invalid;
            event.reason = std::string(describe(error));
            event.source_generation = status_generation_;
            events.push_back(std::move(event));
            state_ = template_available_ ? DaemonSyncState::degraded
                                         : DaemonSyncState::unavailable;
            schedule_retry(operation, now_ms);
            return;
        }
        schedule_retry(operation, now_ms);
        state_ = template_available_ ? DaemonSyncState::degraded
                                     : DaemonSyncState::unavailable;
        return;
    }

    if (operation == RpcOperation::get_block_header_by_height ||
        operation == RpcOperation::get_block_header_by_hash) {
        state_ = DaemonSyncState::unavailable;
        schedule_retry(operation, now_ms);
        return;
    }

    // Status poll failure.
    if (is_transport_grace_error(error)) {
        state_ = template_available_ ? DaemonSyncState::degraded
                                     : DaemonSyncState::disconnected;
        next_status_due_ms_ = retry_not_before_ms_;
        next_template_due_ms_ = std::max(next_template_due_ms_, retry_not_before_ms_);
        return;
    }
    // Invalid, erroring or untrusted status response fails closed immediately.
    status_trusted_ = false;
    state_ = DaemonSyncState::unavailable;
    invalidate_template(now_ms, events, std::string(describe(error)), false);
    next_status_due_ms_ = retry_not_before_ms_;
    next_template_due_ms_ = retry_not_before_ms_;
}

void DaemonBridgeState::expire_freshness(std::uint64_t now_ms,
                                         std::vector<BridgeEvent>& events) {
    if (!has_status_) return;
    const auto status_age = elapsed_ms(now_ms, status_observed_ms_);

    // Sustained outage/hard authority deadline is independent of whether a
    // mining template is currently available or published.
    if (status_age >= config_.outage_invalidate_ms) {
        if (!outage_active_) {
            outage_active_ = true;
            ++counters_.outage_invalidations;
            status_trusted_ = false;
            tip_authorized_ = false;
            state_ = DaemonSyncState::disconnected;
            invalidate_template(now_ms, events, "daemon_outage", false);
        }
        return;
    }

    // Authoritative tip identity has its own lease tied to fresh trusted node
    // status, independent of template availability. Degraded-grace mining work
    // may remain authorized only until its separate hard work deadline.
    if (tip_authorized_ &&
        now_ms >= add_ms(status_observed_ms_, config_.status_stale_ms)) {
        withdraw_tip_authority(now_ms, events, "status_stale", false);
        if (state_ == DaemonSyncState::ready) state_ = DaemonSyncState::degraded;
    }
    if (status_age >= config_.status_stale_ms &&
        template_available_ && state_ == DaemonSyncState::ready)
        state_ = DaemonSyncState::degraded;

    if (template_available_ && template_published_ &&
        now_ms >= add_ms(template_observed_ms_, config_.template_freshness_ms)) {
        ++counters_.freshness_expirations;
        const bool keep_tip = status_is_fresh(now_ms) && tip_authorized_ &&
                              !chain_verification_pending_ && chain_verified_;
        invalidate_template(now_ms, events, "template_freshness_expired", keep_tip);
        state_ = keep_tip ? DaemonSyncState::unavailable
                          : DaemonSyncState::disconnected;
        if (keep_tip) next_template_due_ms_ = now_ms;
    }
}

void DaemonBridgeState::advance(std::uint64_t now_ms,
                                std::vector<BridgeEvent>& events) {
    if (state_ == DaemonSyncState::stopping) return;
    expire_freshness(now_ms, events);
    if (inflight_ && now_ms >= inflight_->deadline_ms)
        handle_timeout(now_ms, events);
}

void DaemonBridgeState::handle_timeout(std::uint64_t now_ms,
                                       std::vector<BridgeEvent>& events) {
    if (!inflight_) return;
    const auto operation = inflight_->operation;
    inflight_.reset();
    ++counters_.timeouts;
    ++counters_.consecutive_failures;
    reconnecting_ = true;
    if (retry_backoff_ms_ == 0) {
        retry_backoff_ms_ = config_.retry_initial_ms;
    } else if (retry_backoff_ms_ <= config_.retry_max_ms / 2) {
        retry_backoff_ms_ *= 2;
    } else {
        retry_backoff_ms_ = config_.retry_max_ms;
    }
    counters_.next_retry_backoff_ms = retry_backoff_ms_;
    retry_not_before_ms_ = add_ms(now_ms, retry_backoff_ms_);
    ++counters_.request_retries;
    if (operation == RpcOperation::get_info) {
        state_ = template_available_ ? DaemonSyncState::degraded
                                     : DaemonSyncState::disconnected;
        next_status_due_ms_ = retry_not_before_ms_;
        next_template_due_ms_ = std::max(next_template_due_ms_, retry_not_before_ms_);
    } else if (operation == RpcOperation::get_block_template) {
        state_ = template_available_ ? DaemonSyncState::degraded
                                     : DaemonSyncState::disconnected;
        next_template_due_ms_ = retry_not_before_ms_;
    } else {
        state_ = DaemonSyncState::unavailable;
        next_header_due_ms_ = retry_not_before_ms_;
    }
    (void)events;
}

void DaemonBridgeState::on_command_not_sent(std::uint64_t generation,
                                            std::uint64_t now_ms,
                                            std::vector<BridgeEvent>& events) {
    (void)events;
    if (!inflight_ || inflight_->generation != generation) return;
    const auto operation = inflight_->operation;
    inflight_.reset();
    ++counters_.request_retries;
    const auto delay = std::max<std::uint64_t>(1, config_.retry_initial_ms);
    retry_not_before_ms_ = add_ms(now_ms, delay);
    schedule_retry(operation, now_ms);
    state_ = template_available_ ? DaemonSyncState::degraded
                                 : DaemonSyncState::connecting;
}

void DaemonBridgeState::on_result(const RpcResponseEnvelope& envelope,
                                  std::uint64_t now_ms,
                                  std::vector<BridgeEvent>& events) {
    if (state_ == DaemonSyncState::stopping) {
        ++counters_.shutdown_discarded_responses;
        return;
    }
    if (envelope.response_bytes > counters_.max_rpc_response_bytes_seen)
        counters_.max_rpc_response_bytes_seen = envelope.response_bytes;
    advance(now_ms, events);
    if (envelope.session_id != session_id_) {
        ++counters_.superseded_instance_responses;
        return;
    }
    if (!inflight_) {
        ++counters_.late_responses;
        return;
    }
    if (envelope.generation != inflight_->generation ||
        envelope.operation != inflight_->operation) {
        ++counters_.stale_responses;
        return;
    }
    if (now_ms >= inflight_->deadline_ms) {
        handle_timeout(now_ms, events);
        return;
    }
    const Inflight finished = *inflight_;
    inflight_.reset();
    if (envelope.latency_ns > 0) record_latency(envelope.latency_ns);
    if (envelope.error != RpcError::none) {
        handle_failure(envelope.error, envelope.operation, now_ms, events,
                       envelope.detail);
        return;
    }
    // Successful response: reset failure/backoff state.
    if (reconnecting_) {
        ++counters_.reconnects;
        reconnecting_ = false;
    }
    counters_.consecutive_failures = 0;
    retry_backoff_ms_ = 0;
    counters_.next_retry_backoff_ms = 0;
    retry_not_before_ms_ = 0;
    connected_ = true;
    if (envelope.operation == RpcOperation::get_info) {
        if (!envelope.info) {
            handle_failure(RpcError::response_unexpected_structure,
                           envelope.operation, now_ms, events);
            return;
        }
        handle_status_success(*envelope.info, now_ms, envelope.generation, events);
    } else if (envelope.operation == RpcOperation::get_block_template) {
        if (finished.status_generation != status_generation_) {
            ++counters_.stale_responses;
            next_status_due_ms_ = now_ms;
            next_template_due_ms_ = now_ms;
            state_ = template_available_ ? DaemonSyncState::degraded
                                         : DaemonSyncState::unavailable;
            return;
        }
        if (!envelope.templ) {
            handle_failure(RpcError::response_unexpected_structure,
                           envelope.operation, now_ms, events);
            return;
        }
        handle_template_success(*envelope.templ, now_ms, envelope.generation, events);
    } else {
        if (!envelope.header) {
            handle_failure(RpcError::response_unexpected_structure,
                           envelope.operation, now_ms, events);
            return;
        }
        handle_header_success(*envelope.header, now_ms, events);
    }
}

std::optional<RpcRequestCommand> DaemonBridgeState::next_command(
    std::uint64_t now_ms, std::vector<BridgeEvent>& events) {
    if (state_ == DaemonSyncState::stopping) return std::nullopt;
    advance(now_ms, events);
    if (inflight_) return std::nullopt;
    if (now_ms < retry_not_before_ms_) return std::nullopt;

    auto make_command = [&](RpcOperation operation) -> std::optional<RpcRequestCommand> {
        if (next_request_generation_ == std::numeric_limits<std::uint64_t>::max()) {
            state_ = DaemonSyncState::unavailable;
            return std::optional<RpcRequestCommand>{};
        }
        RpcRequestCommand command;
        command.session_id = session_id_;
        command.generation = ++next_request_generation_;
        command.operation = operation;
        command.request_id = make_rpc_request_id(session_id_, command.generation,
                                                 operation);
        if (operation == RpcOperation::get_block_template) {
            command.wallet_address = config_.wallet_address;
            command.reserve_size = config_.reserve_size;
            command.status_generation = status_generation_;
        } else if (operation == RpcOperation::get_block_header_by_height) {
            command.header_height = pending_header_height_;
        }
        return command;
    };
    auto start_command = [&](RpcOperation operation, RpcRequestCommand command) {
        Inflight inflight;
        inflight.generation = command.generation;
        inflight.operation = operation;
        inflight.started_ms = now_ms;
        inflight.deadline_ms = add_ms(now_ms, config_.request_timeout_ms);
        inflight.status_generation = command.status_generation;
        if (operation == RpcOperation::get_block_header_by_height) {
            inflight.header_target_height = pending_header_height_;
            inflight.header_target_hash = pending_header_hash_;
        }
        inflight_ = inflight;
        if (operation == RpcOperation::get_info) {
            ++counters_.status_polls;
            if (state_ == DaemonSyncState::disconnected)
                state_ = DaemonSyncState::connecting;
            next_status_due_ms_ = add_ms(now_ms, config_.tip_poll_interval_ms);
        } else if (operation == RpcOperation::get_block_template) {
            ++counters_.template_polls;
            next_template_due_ms_ = add_ms(now_ms, config_.template_poll_interval_ms);
        } else {
            ++counters_.header_polls;
            next_header_due_ms_ = add_ms(now_ms, config_.request_timeout_ms);
        }
        return command;
    };

    const bool status_ready = status_trusted_ && status_is_fresh(now_ms);
    if (chain_verification_pending_) {
        if (status_ready && now_ms >= next_header_due_ms_) {
            auto command = make_command(RpcOperation::get_block_header_by_height);
            if (command) return start_command(command->operation, std::move(*command));
            return std::nullopt;
        }
        if (!status_ready || now_ms >= next_status_due_ms_) {
            auto command = make_command(RpcOperation::get_info);
            if (command) return start_command(command->operation, std::move(*command));
            return std::nullopt;
        }
        return std::nullopt;
    }
    if (!status_ready || now_ms >= next_status_due_ms_) {
        auto command = make_command(RpcOperation::get_info);
        if (command) return start_command(command->operation, std::move(*command));
        return std::nullopt;
    }
    if (state_is_synchronized() && chain_verified_ &&
        now_ms >= next_template_due_ms_) {
        auto command = make_command(RpcOperation::get_block_template);
        if (command) return start_command(command->operation, std::move(*command));
    }
    return std::nullopt;
}

void DaemonBridgeState::begin_shutdown(std::uint64_t now_ms,
                                       std::vector<BridgeEvent>& events) {
    (void)now_ms;
    (void)events;
    state_ = DaemonSyncState::stopping;
    inflight_.reset();
}

std::optional<std::uint64_t> DaemonBridgeState::next_wake_ms() const noexcept {
    if (state_ == DaemonSyncState::stopping) return std::nullopt;
    std::optional<std::uint64_t> next;
    auto consider = [&](std::uint64_t at) {
        if (!next || at < *next) next = at;
    };
    if (inflight_) {
        // No new command is issued while a request is in flight; its result
        // is signalled by the worker and its deadline is enforced here.
        consider(inflight_->deadline_ms);
    } else {
        // Mirrors next_command(): the status poll is always a candidate; the
        // header poll only while chain verification is pending; the template
        // poll only once synchronized and verified. Retry backoff gates all.
        std::uint64_t due = next_status_due_ms_;
        if (chain_verification_pending_)
            due = std::min(due, next_header_due_ms_);
        else if (state_is_synchronized() && chain_verified_)
            due = std::min(due, next_template_due_ms_);
        consider(std::max(due, retry_not_before_ms_));
    }
    // Mirrors expire_freshness().
    if (has_status_) {
        if (!outage_active_)
            consider(add_ms(status_observed_ms_, config_.outage_invalidate_ms));
        if (tip_authorized_ ||
            (template_available_ && state_ == DaemonSyncState::ready))
            consider(add_ms(status_observed_ms_, config_.status_stale_ms));
        if (template_available_ && template_published_)
            consider(add_ms(template_observed_ms_, config_.template_freshness_ms));
    }
    return next;
}

DaemonBridgeTelemetry DaemonBridgeState::telemetry(std::uint64_t now_ms) const {
    DaemonBridgeTelemetry out = counters_;
    out.state = state_;
    out.connected = connected_ &&
                    state_ != DaemonSyncState::disconnected &&
                    state_ != DaemonSyncState::stopping;
    out.synchronized = state_is_synchronized();
    out.status_trusted = status_trusted_;
    out.status_fresh = status_is_fresh(now_ms);
    out.template_available = template_available_;
    out.template_fresh = template_is_fresh(now_ms);
    out.tip_authorized = tip_authorized_ && status_is_fresh(now_ms);
    out.tip_authority_deadline_ms =
        out.tip_authorized ? tip_authority_deadline() : std::nullopt;
    out.work_deadline_ms = work_deadline();
    out.rpc_response_buffer_bound_bytes =
        static_cast<std::uint64_t>(config_.max_rpc_response_bytes);
    out.json_arena_bound_bytes =
        static_cast<std::uint64_t>(config_.max_json_arena_bytes);
    out.worker_transient_bound_bytes =
        out.rpc_response_buffer_bound_bytes + out.json_arena_bound_bytes +
        32ull * static_cast<std::uint64_t>(max_block_template_bytes);
    out.request_inflight = inflight_.has_value();
    out.chain_verification_pending = chain_verification_pending_;
    out.reconnecting = reconnecting_;
    if (has_status_) {
        out.observed_height = status_.height;
        out.target_height = status_.target_height;
        out.top_block_hash = status_.top_block_hash_hex;
        out.status_age_ms = elapsed_ms(now_ms, status_observed_ms_);
    }
    if (has_tip_)
        out.tip_age_ms = elapsed_ms(now_ms, tip_observed_ms_);
    if (last_template_) {
        out.parent_hash = hex_hash(last_template_->prev_hash);
        out.template_id = last_template_->template_id;
    }
    if (template_available_)
        out.template_age_ms = elapsed_ms(now_ms, template_observed_ms_);
    if (inflight_)
        out.inflight_age_ms = elapsed_ms(now_ms, inflight_->started_ms);
    out.consecutive_failures = counters_.consecutive_failures;
    out.next_retry_backoff_ms = retry_backoff_ms_;
    out.expected_nettype = config_.expected_nettype;
    if (has_status_) {
        out.outgoing_connections = status_.outgoing_connections_count;
        out.incoming_connections = status_.incoming_connections_count;
    }
    const bool single_node = config_.isolated_single_node &&
                             config_.expected_nettype != "mainnet";
    if (state_ == DaemonSyncState::stopping) {
        out.sync_reason = "stopping";
    } else if (state_ == DaemonSyncState::disconnected ||
               state_ == DaemonSyncState::connecting || !has_status_) {
        out.sync_reason = "daemon_unavailable";
    } else if (status_.offline && !single_node) {
        out.sync_reason = "daemon_offline";
    } else {
        switch (classify_daemon_status(status_, single_node)) {
        case DaemonStatusCategory::missing_peers:
            out.sync_reason = "missing_peers";
            break;
        case DaemonStatusCategory::synchronizing:
            out.sync_reason = "synchronizing";
            break;
        case DaemonStatusCategory::daemon_unavailable:
            out.sync_reason = "daemon_unavailable";
            break;
        case DaemonStatusCategory::unsynchronized:
            out.sync_reason = "unsynchronized";
            break;
        case DaemonStatusCategory::synchronized:
            out.sync_reason = state_ == DaemonSyncState::degraded
                                  ? "degraded"
                                  : "synchronized";
            break;
        }
    }
    return out;
}

DaemonBridge::DaemonBridge(DaemonBridgeConfig config)
    : config_(std::move(config)),
      worker_([this] { worker_loop(); }) {}

DaemonBridge::~DaemonBridge() {
    request_stop();
    if (worker_.joinable()) worker_.join();
}

void DaemonBridge::request_stop() noexcept {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        stop_requested_.store(true, std::memory_order_relaxed);
        commands_.clear();
    }
    command_ready_.notify_all();
}

bool DaemonBridge::enqueue(const RpcRequestCommand& command, std::string& error) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (stop_requested_.load(std::memory_order_relaxed)) {
            error = "bridge stopping";
            return false;
        }
        if (commands_.size() >= 1) {
            error = "RPC worker command queue full";
            return false;
        }
        commands_.push_back(command);
    }
    command_ready_.notify_one();
    return true;
}

bool DaemonBridge::drain_results(std::vector<RpcResponseEnvelope>& out) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (results_.empty()) return false;
    while (!results_.empty()) {
        out.push_back(std::move(results_.front()));
        results_.pop_front();
    }
    return true;
}

std::size_t DaemonBridge::pending_result_template_bytes() const {
    std::lock_guard<std::mutex> lock(mutex_);
    std::size_t bytes = 0;
    for (const auto& result : results_) {
        if (result.templ && result.templ->snapshot)
            bytes += result.templ->snapshot->retained_bytes();
    }
    return bytes;
}

std::uint64_t DaemonBridge::executed_requests() const noexcept {
    return executed_requests_.load(std::memory_order_relaxed);
}

void DaemonBridge::worker_loop() {
    while (true) {
        RpcRequestCommand command;
        {
            std::unique_lock<std::mutex> lock(mutex_);
            command_ready_.wait(lock, [this] {
                return stop_requested_.load(std::memory_order_relaxed) ||
                       !commands_.empty();
            });
            if (stop_requested_.load(std::memory_order_relaxed)) break;
            command = std::move(commands_.front());
            commands_.pop_front();
        }
        auto result = execute(command);
        executed_requests_.fetch_add(1, std::memory_order_relaxed);
        bool queued = false;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (stop_requested_.load(std::memory_order_relaxed)) break;
            if (results_.size() < 4) {
                results_.push_back(std::move(result));
                queued = true;
            }
        }
        // P1-A: wake the owner loop once the result is visible.
        if (queued) wake_.notify();
    }
}

RpcResponseEnvelope DaemonBridge::execute(const RpcRequestCommand& command) {
    const auto started = steady_now_ns();
    RpcResponseEnvelope envelope;
    envelope.session_id = command.session_id;
    envelope.generation = command.generation;
    envelope.operation = command.operation;
    if (stop_requested_.load(std::memory_order_relaxed)) {
        envelope.error = RpcError::stop_requested;
        envelope.detail = "bridge stopping";
        return envelope;
    }
    std::string request_body;
    switch (command.operation) {
    case RpcOperation::get_info:
        request_body = build_get_info_request(command.request_id);
        break;
    case RpcOperation::get_block_template: {
        GetBlockTemplateRequestParams params;
        params.reserve_size = command.reserve_size;
        params.wallet_address = command.wallet_address;
        request_body = build_get_block_template_request(command.request_id, params);
        break;
    }
    case RpcOperation::get_block_header_by_height:
        request_body = build_get_block_header_by_height_request(
            command.request_id, command.header_height);
        break;
    case RpcOperation::get_block_header_by_hash:
        request_body = build_get_block_header_by_hash_request(
            command.request_id, command.header_hash_hex);
        break;
    case RpcOperation::submit_block: {
        envelope.error = RpcError::invalid_endpoint;
        envelope.detail = "submitblock is not available in the read-side bridge";
        envelope.latency_ns = steady_now_ns() - started;
        return envelope;
    }
    }

    HttpRequestOptions http;
    http.host = config_.host;
    http.port = config_.port;
    http.path = "/json_rpc";
    http.body = request_body;
    http.limits.max_header_bytes = config_.max_http_header_bytes;
    http.limits.max_header_lines = config_.max_http_header_lines;
    http.limits.max_header_line_bytes = config_.max_http_header_line_bytes;
    http.limits.max_body_bytes = config_.max_rpc_response_bytes;
    http.connect_timeout_ms = config_.connect_timeout_ms;
    http.request_timeout_ms = config_.request_timeout_ms;
    http.cancel_flag = &stop_requested_;

    auto transport = http_post_once(http);
    envelope.response_bytes = transport.response_bytes;
    if (!transport) {
        envelope.error = map_transport_error(transport.error);
        envelope.detail = transport.detail.empty()
                              ? std::string(describe(envelope.error))
                              : transport.detail;
        envelope.latency_ns = steady_now_ns() - started;
        return envelope;
    }
    DaemonRpcLimits limits;
    limits.max_response_bytes = config_.max_rpc_response_bytes;
    limits.max_json_arena_bytes = config_.max_json_arena_bytes;
    limits.max_json_depth = config_.max_json_depth;
    limits.max_json_tokens = config_.max_json_tokens;
    limits.max_json_fields = config_.max_json_fields;
    limits.max_string_bytes = std::max<std::size_t>(
        config_.max_rpc_response_bytes, 2 * max_block_template_bytes);
    const std::string_view body(reinterpret_cast<const char*>(transport.body.data()),
                                transport.body.size());
    if (command.operation == RpcOperation::get_info) {
        GetInfoResult result;
        auto parsed = parse_get_info_response(body, command.request_id, limits,
                                              result);
        if (!parsed) {
            envelope.error = parsed.error;
            envelope.detail = parsed.detail;
            envelope.rpc_error_code = parsed.rpc_error_code;
        } else {
            envelope.info = std::move(result);
        }
    } else if (command.operation == RpcOperation::get_block_template) {
        GetBlockTemplateRequestParams params;
        params.reserve_size = command.reserve_size;
        params.wallet_address = command.wallet_address;
        GetBlockTemplateResult result;
        auto parsed = parse_get_block_template_response(body, command.request_id,
                                                        params, limits, result);
        if (!parsed) {
            envelope.error = parsed.error;
            envelope.detail = parsed.detail;
            envelope.rpc_error_code = parsed.rpc_error_code;
        } else {
            envelope.templ = std::move(result);
        }
    } else {
        BlockHeaderResult result;
        auto parsed = parse_get_block_header_response(body, command.request_id,
                                                      limits, result);
        if (!parsed) {
            envelope.error = parsed.error;
            envelope.detail = parsed.detail;
            envelope.rpc_error_code = parsed.rpc_error_code;
        } else {
            envelope.header = std::move(result);
        }
    }
    envelope.latency_ns = steady_now_ns() - started;
    return envelope;
}

DaemonTemplateSource::DaemonTemplateSource(DaemonBridgeConfig config,
                                           BridgeMonotonicClock clock)
    : clock_(std::move(clock)),
      state_(config),
      bridge_(std::move(config)),
      event_queue_(state_.config().max_pending_events,
                   state_.config().max_pending_template_bytes) {
    const auto validation = validate_daemon_bridge_config(state_.config());
    if (!validation.ok) throw std::invalid_argument(validation.error);
}

DaemonTemplateSource::~DaemonTemplateSource() {
    bridge_.request_stop();
}

std::uint64_t DaemonTemplateSource::now_ms() const {
    return clock_ ? clock_() : steady_now_ms();
}

BridgeEventQueue::BridgeEventQueue(std::size_t max_events, std::size_t max_bytes)
    : max_events_(max_events == 0 ? 1 : max_events), max_bytes_(max_bytes) {}

bool BridgeEventQueue::is_authority_control(const BridgeEvent& event) {
    if (!event.has_authority) return false;
    if (event.kind == BridgeEventKind::template_publish ||
        event.kind == BridgeEventKind::template_refresh)
        return false;
    if (event.kind == BridgeEventKind::template_invalid)
        return event.invalidate_work || !event.tip_authorized;
    return true;
}

void BridgeEventQueue::merge_authority(BridgeEvent& pending,
                                       BridgeEvent&& incoming) {
    const bool old_invalidate = pending.invalidate_work;
    if (incoming.has_authority) {
        pending.has_authority = true;
        pending.tip_authorized = incoming.tip_authorized;
        pending.tip = incoming.tip;
        pending.tip_authority_deadline_ms = incoming.tip_authority_deadline_ms;
        pending.work_deadline_ms = incoming.work_deadline_ms;
        pending.work_template = std::move(incoming.work_template);
    }
    pending.invalidate_work = old_invalidate || incoming.invalidate_work;
    pending.kind = incoming.kind;
    pending.transition = incoming.transition;
    pending.reason = incoming.reason;
    pending.source_generation = incoming.source_generation;
    pending.request_generation = incoming.request_generation;
    pending.template_id = incoming.template_id;
    pending.expected_reward = incoming.expected_reward;
    pending.validation_ns = incoming.validation_ns;
    pending.snapshot = incoming.snapshot;
}

void BridgeEventQueue::drop_work(bool count_superseded) {
    if (count_superseded)
        superseded_ += static_cast<std::uint64_t>(work_.size());
    work_.clear();
    pending_bytes_ = 0;
}

bool BridgeEventQueue::push(BridgeEvent event) {
    if (is_authority_control(event)) {
        drop_work(true);
        if (authority_) {
            merge_authority(authority_->event, std::move(event));
            authority_->template_bytes = 0;
            ++overflows_;
        } else {
            PendingEvent item;
            item.event = std::move(event);
            item.template_bytes = 0;
            authority_ = std::move(item);
        }
        return true;
    }

    const std::size_t bytes =
        event.snapshot ? event.snapshot->retained_bytes() : 0;
    const bool snapshot_event =
        event.kind == BridgeEventKind::template_publish ||
        event.kind == BridgeEventKind::template_refresh;
    if (!snapshot_event) {
        const std::size_t total =
            (authority_ ? 1u : 0u) + static_cast<std::size_t>(work_.size());
        if (total >= max_events_ || pending_bytes_ + bytes > max_bytes_) {
            ++rejections_;
            return false;
        }
        work_.push_back(PendingEvent{std::move(event), bytes});
        return true;
    }
    while (true) {
        const std::size_t total =
            (authority_ ? 1u : 0u) + static_cast<std::size_t>(work_.size());
        const bool over_count = total >= max_events_;
        const bool over_bytes = pending_bytes_ + bytes > max_bytes_;
        if (!over_count && !over_bytes) break;
        if (work_.empty()) {
            ++rejections_;
            return false;
        }
        if (work_.front().template_bytes > 0)
            pending_bytes_ -= work_.front().template_bytes;
        work_.pop_front();
        ++superseded_;
    }
    if (bytes > 0) pending_bytes_ += bytes;
    work_.push_back(PendingEvent{std::move(event), bytes});
    return true;
}

bool BridgeEventQueue::pop(TemplateSourceEvent& event) {
    PendingEvent item;
    bool have = false;
    if (authority_) {
        item = std::move(*authority_);
        authority_.reset();
        have = true;
    } else if (!work_.empty()) {
        item = std::move(work_.front());
        work_.pop_front();
        have = true;
    }
    if (!have) return false;
    if (item.template_bytes > 0) {
        if (pending_bytes_ >= item.template_bytes)
            pending_bytes_ -= item.template_bytes;
        else
            pending_bytes_ = 0;
    }
    BridgeEvent& bridge_event = item.event;
    event = TemplateSourceEvent{};
    event.reason = bridge_event.reason;
    event.transition = bridge_event.transition;
    event.tip = bridge_event.tip;
    event.has_authority = bridge_event.has_authority;
    event.tip_authorized = bridge_event.tip_authorized;
    event.tip_authority_deadline_ms = bridge_event.tip_authority_deadline_ms;
    event.work_deadline_ms = bridge_event.work_deadline_ms;
    event.work_template = std::move(bridge_event.work_template);
    event.invalidate_work = bridge_event.invalidate_work;
    switch (bridge_event.kind) {
    case BridgeEventKind::template_publish:
        event.kind = TemplateSourceEventKind::publish;
        break;
    case BridgeEventKind::template_refresh:
        event.kind = TemplateSourceEventKind::refresh;
        break;
    case BridgeEventKind::template_invalid:
        event.kind = TemplateSourceEventKind::rejected;
        break;
    case BridgeEventKind::tip_changed:
        event.kind = TemplateSourceEventKind::tip_changed;
        break;
    case BridgeEventKind::tip_withdrawn:
        event.kind = TemplateSourceEventKind::tip_withdrawn;
        break;
    case BridgeEventKind::unavailable:
        event.kind = TemplateSourceEventKind::unavailable;
        break;
    case BridgeEventKind::authority_state:
        event.kind = TemplateSourceEventKind::authority_state;
        break;
    }
    if (bridge_event.snapshot) {
        event.publication.template_id = bridge_event.template_id;
        event.publication.metadata.height = bridge_event.snapshot->height();
        event.publication.metadata.previous_hash =
            bridge_event.snapshot->previous_hash();
        event.publication.metadata.network_difficulty =
            bridge_event.snapshot->network_difficulty();
        event.publication.expected_reward = bridge_event.expected_reward;
        event.publication.admitted_snapshot = bridge_event.snapshot;
        event.publication.validation_ns = bridge_event.validation_ns;
        event.publication.source_generation = bridge_event.source_generation;
    }
    return true;
}

void BridgeEventQueue::clear() {
    authority_.reset();
    work_.clear();
    pending_bytes_ = 0;
}

std::size_t BridgeEventQueue::pending_count() const noexcept {
    return (authority_ ? 1u : 0u) + work_.size();
}

void DaemonTemplateSource::enqueue_event(BridgeEvent event) {
    if (event_queue_.push(std::move(event)))
        state_.note_pending_bytes(event_queue_.pending_bytes());
}

void DaemonTemplateSource::append_events(std::vector<BridgeEvent>& events) {
    for (auto& event : events)
        enqueue_event(std::move(event));
    events.clear();
}

bool DaemonTemplateSource::poll(TemplateSourceEvent& event) {
    const auto now = now_ms();
    std::vector<BridgeEvent> events;
    // Time-based authority/work deadlines advance on every poll, even while
    // events are pending.
    state_.advance(now, events);
    append_events(events);
    std::vector<RpcResponseEnvelope> results;
    bridge_.drain_results(results);
    for (const auto& result : results) {
        std::vector<BridgeEvent> result_events;
        state_.on_result(result, now, result_events);
        append_events(result_events);
    }
    events.clear();
    auto command = state_.next_command(now, events);
    append_events(events);
    if (command) {
        std::string error;
        if (!bridge_.enqueue(*command, error)) {
            std::vector<BridgeEvent> failure_events;
            state_.on_command_not_sent(command->generation, now, failure_events);
            append_events(failure_events);
        }
    }
    if (event_queue_.pop(event)) {
        state_.note_pending_bytes(event_queue_.pending_bytes());
        return true;
    }
    state_.note_pending_bytes(event_queue_.pending_bytes());
    return false;
}

void DaemonTemplateSource::begin_shutdown() {
    const auto now = now_ms();
    std::vector<BridgeEvent> events;
    state_.begin_shutdown(now, events);
    event_queue_.clear();
    state_.note_pending_bytes(0);
    bridge_.request_stop();
}

std::string DaemonTemplateSource::telemetry_json() const {
    auto telemetry = state_.telemetry(now_ms());
    telemetry.pending_template_bytes =
        event_queue_.pending_bytes() + bridge_.pending_result_template_bytes();
    if (telemetry.pending_template_bytes >
        telemetry.pending_template_bytes_high_water)
        telemetry.pending_template_bytes_high_water =
            telemetry.pending_template_bytes;
    telemetry.pending_event_rejections += event_queue_.rejections();
    telemetry.pending_event_superseded += event_queue_.superseded();
    telemetry.pending_event_overflows += event_queue_.overflows();
    return format_bridge_telemetry(telemetry);
}

bool DaemonTemplateSource::set_owner_wake(std::function<void()> notify) {
    bridge_.set_owner_wake(std::move(notify));
    return true;
}

std::optional<std::uint64_t> DaemonTemplateSource::next_wake_delay_ms() const {
    // An injected bridge clock (tests) may jump without any signal, so keep
    // the legacy 20 ms cadence there; the steady clock is event/deadline
    // driven.
    constexpr std::uint64_t injected_clock_cadence_ms = 20;
    const auto at = state_.next_wake_ms();
    std::optional<std::uint64_t> delay;
    if (at) {
        const auto now = now_ms();
        delay = *at > now ? *at - now : 0;
    }
    if (clock_ && (!delay || *delay > injected_clock_cadence_ms))
        delay = injected_clock_cadence_ms;
    return delay;
}

std::size_t DaemonTemplateSource::pending_template_bytes() const noexcept {
    return event_queue_.pending_bytes() +
           bridge_.pending_result_template_bytes();
}

} // namespace tst::micropool
