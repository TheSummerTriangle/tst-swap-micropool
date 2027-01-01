// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Swap MicroPool contributors
#include "tst/micropool/telemetry.hpp"

#include "yyjson.h"

#include <cmath>
#include <cstdint>
#include <iomanip>
#include <sstream>
#include <string>
#include <string_view>

namespace tst::micropool {
namespace {

std::string quote(std::string_view text) {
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

std::string real_text(double value) {
    if (!std::isfinite(value)) return "0";
    std::ostringstream out;
    out << std::setprecision(12) << value;
    return out.str();
}

void write_optional_u64(std::ostringstream& out, const char* key,
                        const std::optional<std::uint64_t>& value) {
    out << ",\"" << key << "\":";
    if (value) out << *value;
    else out << "null";
}

void write_optional_real(std::ostringstream& out, const char* key,
                         const std::optional<double>& value) {
    out << ",\"" << key << "\":";
    if (value && std::isfinite(*value)) out << real_text(*value);
    else out << "null";
}

std::optional<double> read_optional_real(yyjson_val* object, const char* key,
                                         bool& ok, std::string& error) {
    yyjson_val* value = object && yyjson_is_obj(object) ? yyjson_obj_get(object, key) : nullptr;
    if (!value || yyjson_is_null(value)) return std::nullopt;
    double out = 0.0;
    if (yyjson_is_real(value)) out = yyjson_get_real(value);
    else if (yyjson_is_int(value)) out = static_cast<double>(yyjson_get_uint(value));
    else {
        if (ok) error = std::string("expected number field: ") + key;
        ok = false;
        return std::nullopt;
    }
    if (!std::isfinite(out)) {
        if (ok) error = std::string("non-finite number field: ") + key;
        ok = false;
        return std::nullopt;
    }
    return out;
}

std::optional<std::uint64_t> read_optional_u64(yyjson_val* object, const char* key,
                                               bool& ok, std::string& error) {
    yyjson_val* value = object && yyjson_is_obj(object) ? yyjson_obj_get(object, key) : nullptr;
    if (!value || yyjson_is_null(value)) return std::nullopt;
    if (!yyjson_is_int(value)) {
        if (ok) error = std::string("expected integer field: ") + key;
        ok = false;
        return std::nullopt;
    }
    if (yyjson_is_sint(value) && yyjson_get_sint(value) < 0) {
        if (ok) error = std::string("negative integer field: ") + key;
        ok = false;
        return std::nullopt;
    }
    return yyjson_get_uint(value);
}

void write_stale_reasons(std::ostringstream& out, const StaleReasonTelemetry& r) {
    out << "{\"expired\":" << r.expired
        << ",\"superseded_same_height\":" << r.superseded_same_height
        << ",\"height_advanced\":" << r.height_advanced
        << ",\"reorg\":" << r.reorg
        << ",\"replay_saturated\":" << r.replay_saturated
        << ",\"session_closed\":" << r.session_closed
        << ",\"mining_paused\":" << r.mining_paused
        << ",\"settlement_failed\":" << r.settlement_failed
        << ",\"mismatched\":" << r.mismatched << '}';
}

void write_block_record(std::ostringstream& out, const BlockTelemetryRecord& record) {
    out << "{\"admission_sequence\":" << record.admission_sequence
        << ",\"block_hash\":" << quote(record.block_hash)
        << ",\"height\":" << record.height
        << ",\"state\":" << quote(record.state)
        << ",\"confirmations\":" << record.confirmations
        << ",\"chain_height\":" << record.chain_height
        << ",\"canonical\":" << (record.canonical ? "true" : "false")
        << ",\"matured\":" << (record.matured ? "true" : "false")
        << ",\"submission_attempts\":" << record.submission_attempts
        << ",\"template_id\":" << quote(record.template_id)
        << ",\"eligibility_failed\":" << (record.eligibility_failed ? "true" : "false")
        << ",\"last_eligibility_failure\":" << quote(record.last_eligibility_failure)
        << ",\"archived\":" << (record.archived ? "true" : "false");
    write_optional_u64(out, "discovered_unix_ms", record.discovered_unix_ms);
    out << '}';
}

struct JsonReader {
    std::string& error;
    bool ok = true;

    yyjson_val* value(yyjson_val* object, const char* key) const {
        if (!object || !yyjson_is_obj(object)) return nullptr;
        return yyjson_obj_get(object, key);
    }

    void fail(std::string message) {
        if (ok) error = std::move(message);
        ok = false;
    }

    std::uint64_t u64(yyjson_val* object, const char* key, std::uint64_t fallback = 0) {
        yyjson_val* value = this->value(object, key);
        if (!value || yyjson_is_null(value)) return fallback;
        if (!yyjson_is_int(value)) {
            fail(std::string("expected integer field: ") + key);
            return fallback;
        }
        return yyjson_get_uint(value);
    }

    std::optional<std::uint64_t> opt_u64(yyjson_val* object, const char* key) {
        yyjson_val* value = this->value(object, key);
        if (!value || yyjson_is_null(value)) return std::nullopt;
        if (!yyjson_is_int(value)) {
            fail(std::string("expected integer field: ") + key);
            return std::nullopt;
        }
        return yyjson_get_uint(value);
    }

    bool boolean(yyjson_val* object, const char* key, bool fallback = false) {
        yyjson_val* value = this->value(object, key);
        if (!value || yyjson_is_null(value)) return fallback;
        if (!yyjson_is_bool(value)) {
            fail(std::string("expected boolean field: ") + key);
            return fallback;
        }
        return yyjson_get_bool(value);
    }

    double real(yyjson_val* object, const char* key, double fallback = 0.0) {
        yyjson_val* value = this->value(object, key);
        if (!value || yyjson_is_null(value)) return fallback;
        if (yyjson_is_real(value)) return yyjson_get_real(value);
        if (yyjson_is_int(value)) return static_cast<double>(yyjson_get_uint(value));
        fail(std::string("expected number field: ") + key);
        return fallback;
    }

    std::string text(yyjson_val* object, const char* key, std::string fallback = {}) {
        yyjson_val* value = this->value(object, key);
        if (!value || yyjson_is_null(value)) return fallback;
        if (!yyjson_is_str(value)) {
            fail(std::string("expected string field: ") + key);
            return fallback;
        }
        const char* data = yyjson_get_str(value);
        return data ? std::string(data) : std::string{};
    }

    yyjson_val* object(yyjson_val* parent, const char* key, bool required = true) {
        yyjson_val* value = this->value(parent, key);
        if (!value || yyjson_is_null(value)) {
            if (required) fail(std::string("missing object field: ") + key);
            return nullptr;
        }
        if (!yyjson_is_obj(value)) {
            fail(std::string("expected object field: ") + key);
            return nullptr;
        }
        return value;
    }
    void stale_reasons(yyjson_val* parent, StaleReasonTelemetry& out) {
        auto* object = this->object(parent, "stale_reasons", false);
        if (!object) return;
        out.expired = u64(object, "expired", out.expired);
        out.superseded_same_height = u64(object, "superseded_same_height", out.superseded_same_height);
        out.height_advanced = u64(object, "height_advanced", out.height_advanced);
        out.reorg = u64(object, "reorg", out.reorg);
        out.replay_saturated = u64(object, "replay_saturated", out.replay_saturated);
        out.session_closed = u64(object, "session_closed", out.session_closed);
        out.mining_paused = u64(object, "mining_paused", out.mining_paused);
        out.settlement_failed = u64(object, "settlement_failed", out.settlement_failed);
        out.mismatched = u64(object, "mismatched", out.mismatched);
    }
};

} // namespace

std::string format_pool_telemetry_json(const PoolTelemetrySnapshot& s) {
    std::ostringstream out;
    out << "{\"schema_version\":" << s.schema_version
        << ",\"source\":" << quote(s.source)
        << ",\"generated_unix_ms\":" << s.generated_unix_ms
        << ",\"snapshot_interval_ms\":" << s.snapshot_interval_ms
        << ",\"process_active\":" << (s.process_active ? "true" : "false")
        << ",\"status\":" << quote(s.status)
        << ",\"mode\":" << quote(s.mode)
        << ",\"mock\":" << (s.mock ? "true" : "false")
        << ",\"live_isolated\":" << (s.live_isolated ? "true" : "false")
        << ",\"mainnet\":" << (s.mainnet ? "true" : "false")
        << ",\"daemon_submission\":" << quote(s.daemon_submission)
        << ",\"bind_address\":" << quote(s.bind_address)
        << ",\"port\":" << s.port
        << ",\"template_source\":" << quote(s.template_source)
        << ",\"uptime_ms\":" << s.uptime_ms
        << ",\"graphrate\":{\"estimated_average\":" << real_text(s.estimated_graphrate_average)
        << ",\"credited_average\":" << real_text(s.credited_graphrate_average)
        << ",\"rolling_average\":";
    if (s.rolling_graphrate_average && std::isfinite(*s.rolling_graphrate_average))
        out << real_text(*s.rolling_graphrate_average);
    else
        out << "null";
    out << ",\"rolling_window_ms\":" << s.graphrate_rolling_window_ms
        << ",\"elapsed_ms\":" << s.graphrate_elapsed_ms
        << ",\"units\":" << quote(s.graphrate_units)
        << ",\"cycle_yield_denominator\":"
        << s.graphrate_cycle_yield_denominator
        << ",\"source\":" << quote(s.graphrate_source)
        << ",\"basis\":" << quote(s.graphrate_basis) << "}";
    out << ",\"process\":{\"cpu_percent\":";
    if (s.process.cpu_percent && std::isfinite(*s.process.cpu_percent))
        out << real_text(*s.process.cpu_percent);
    else
        out << "null";
    write_optional_u64(out, "cpu_user_ms", s.process.cpu_user_ms);
    write_optional_u64(out, "cpu_system_ms", s.process.cpu_system_ms);
    write_optional_u64(out, "resident_bytes", s.process.resident_bytes);
    out << '}';
    out << ",\"capacity\":{\"max_connections\":" << s.capacity.max_connections
        << ",\"connections_active\":" << s.capacity.connections_active
        << ",\"max_authenticated_sessions\":" << s.capacity.max_authenticated_sessions
        << ",\"authenticated_sessions\":" << s.capacity.authenticated_sessions << '}';
    out << ",\"pool\":{\"uptime_ms\":" << s.pool.uptime_ms
        << ",\"connections_total\":" << s.pool.connections_total
        << ",\"connections_active\":" << s.pool.connections_active
        << ",\"authenticated_sessions\":" << s.pool.authenticated_sessions
        << ",\"login_ok\":" << s.pool.login_ok
        << ",\"login_rejected\":" << s.pool.login_rejected
        << ",\"auth_timeouts\":" << s.pool.auth_timeouts
        << ",\"idle_timeouts\":" << s.pool.idle_timeouts
        << ",\"jobs_issued\":" << s.pool.jobs_issued
        << ",\"job_broadcasts\":" << s.pool.job_broadcasts
        << ",\"jobs_expired\":" << s.pool.jobs_expired
        << ",\"jobs_invalidated\":" << s.pool.jobs_invalidated
        << ",\"accepted_shares\":" << s.pool.accepted_shares
        << ",\"rejected_shares\":" << s.pool.rejected_shares
        << ",\"stale_shares\":" << s.pool.stale_shares
        << ",\"timestamp_predecessor_credits\":" << s.pool.timestamp_predecessor_credits
        << ",\"duplicate_submissions\":" << s.pool.duplicate_submissions
        << ",\"mismatched_submissions\":" << s.pool.mismatched_submissions
        << ",\"verification_limited\":" << s.pool.verification_limited
        << ",\"verification_deferred\":" << s.pool.verification_deferred
        << ",\"transport_errors\":" << s.pool.transport_errors
        << ",\"protocol_errors\":" << s.pool.protocol_errors
        << ",\"queue_saturation\":" << s.pool.queue_saturation
        << ",\"template_admissions\":" << s.pool.template_admissions
        << ",\"template_rejections\":" << s.pool.template_rejections
        << ",\"template_publications\":" << s.pool.template_publications
        << ",\"template_refreshes\":" << s.pool.template_refreshes
        << ",\"template_reorganizations\":" << s.pool.template_reorganizations
        << ",\"template_unavailable\":" << s.pool.template_unavailable
        << ",\"template_expired\":" << s.pool.template_expired
        << ",\"authoritative_tip_changes\":" << s.pool.authoritative_tip_changes
        << ",\"accepted_work_total\":" << real_text(s.pool.accepted_work_total)
        << ",\"stale_reasons\":";
    write_stale_reasons(out, s.pool.stale_reasons);
    out << ",\"mining_paused\":" << (s.pool.mining_paused ? "true" : "false")
        << ",\"mining_pause_reason\":" << quote(s.pool.mining_pause_reason)
        << ",\"mining_pause_events\":" << s.pool.mining_pause_events
        << ",\"mining_resume_events\":" << s.pool.mining_resume_events
        << ",\"mining_paused_total_ms\":" << s.pool.mining_paused_total_ms
        << ",\"current_pause_ms\":" << s.pool.current_pause_ms
        << ",\"resume_job_broadcasts\":" << s.pool.resume_job_broadcasts
        << ",\"share_latency_samples\":" << s.pool.share_latency_samples
        << ",\"share_latency_last_ns\":" << s.pool.share_latency_last_ns
        << ",\"share_latency_avg_ns\":" << s.pool.share_latency_avg_ns
        << ",\"share_latency_p95_ns\":" << s.pool.share_latency_p95_ns
        << ",\"share_latency_max_ns\":" << s.pool.share_latency_max_ns << '}';

    out << ",\"workers\":[";
    for (std::size_t i = 0; i < s.workers.size(); ++i) {
        const auto& w = s.workers[i];
        if (i) out << ',';
        out << "{\"session_id\":" << w.session_id
            << ",\"login\":" << quote(w.login)
            << ",\"connected\":" << (w.connected ? "true" : "false")
            << ",\"fixed_difficulty\":" << quote(w.fixed_difficulty)
            << ",\"connected_ms\":" << w.connected_ms
            << ",\"jobs_issued\":" << w.jobs_issued
            << ",\"accepted_shares\":" << w.accepted_shares
            << ",\"rejected_shares\":" << w.rejected_shares
            << ",\"stale_shares\":" << w.stale_shares
            << ",\"duplicate_submissions\":" << w.duplicate_submissions
            << ",\"mismatched_submissions\":" << w.mismatched_submissions
            << ",\"accepted_work\":" << real_text(w.accepted_work)
            << ",\"credited_graphrate_average\":"
            << real_text(w.credited_graphrate_average)
            << ",\"estimated_graphrate_average\":"
            << real_text(w.estimated_graphrate_average)
            << ",\"stale_reasons\":";
        write_stale_reasons(out, w.stale_reasons);
        out << "";
        write_optional_u64(out, "last_activity_age_ms", w.last_activity_age_ms);
        out << '}';
    }
    out << ']';

    out << ",\"blocks\":{\"mock\":" << (s.blocks.mock ? "true" : "false")
        << ",\"mainnet\":" << (s.blocks.mainnet ? "true" : "false")
        << ",\"candidates_discovered\":" << s.blocks.candidates_discovered
        << ",\"candidates_admitted\":" << s.blocks.candidates_admitted
        << ",\"submission_attempts\":" << s.blocks.submission_attempts
        << ",\"daemon_accepted\":" << s.blocks.daemon_accepted
        << ",\"daemon_rejected\":" << s.blocks.daemon_rejected
        << ",\"unknown_outcomes\":" << s.blocks.unknown_outcomes
        << ",\"confirmed_blocks\":" << s.blocks.confirmed_blocks
        << ",\"matured_blocks\":" << s.blocks.matured_blocks
        << ",\"orphaned_blocks\":" << s.blocks.orphaned_blocks
        << ",\"duplicate_candidates\":" << s.blocks.duplicate_candidates
        << ",\"alternative_proofs\":" << s.blocks.alternative_proofs
        << ",\"eligibility_failures\":" << s.blocks.eligibility_failures;
    write_optional_u64(out, "current_eligibility_failures",
                       s.blocks.current_eligibility_failures);
    write_optional_u64(out, "genuine_eligibility_failures",
                       s.blocks.genuine_eligibility_failures);
    out << ",\"reconciliation_errors\":" << s.blocks.reconciliation_errors;
    write_optional_u64(out, "unresolved_reconciliation_failures",
                       s.blocks.unresolved_reconciliation_failures);
    write_optional_u64(out, "genuine_reconciliation_failures",
                       s.blocks.genuine_reconciliation_failures);
    write_optional_u64(out, "unresolved_absence_reconciliation",
                       s.blocks.unresolved_absence_reconciliation);
    write_optional_u64(out, "pending_canonical_replacement",
                       s.blocks.pending_canonical_replacement);
    write_optional_u64(out, "block_reward_atomic",
                       s.blocks.block_reward_atomic);
    write_optional_real(out, "current_effort_ratio",
                        s.blocks.current_effort_ratio);
    write_optional_real(out, "average_effort_ratio",
                        s.blocks.average_effort_ratio);
    out << ",\"completed_effort_rounds\":" << s.blocks.completed_effort_rounds
        << ",\"total_candidates\":" << s.blocks.total_candidates
        << ",\"current_admitted\":" << s.blocks.current_admitted
        << ",\"current_submission_pending\":" << s.blocks.current_submission_pending
        << ",\"current_confirmed\":" << s.blocks.current_confirmed
        << ",\"current_matured\":" << s.blocks.current_matured
        << ",\"current_orphaned\":" << s.blocks.current_orphaned
        << ",\"current_rejected\":" << s.blocks.current_rejected;
    write_optional_u64(out, "archived_total", s.blocks.archived_total);
    write_optional_u64(out, "archived_confirmed", s.blocks.archived_confirmed);
    write_optional_u64(out, "archived_matured", s.blocks.archived_matured);
    write_optional_u64(out, "archived_orphaned", s.blocks.archived_orphaned);
    write_optional_u64(out, "archived_rejected", s.blocks.archived_rejected);
    write_optional_u64(out, "archived_not_sent", s.blocks.archived_not_sent);
    write_optional_u64(out, "archived_abandoned_stale",
                       s.blocks.archived_abandoned_stale);
    out << ",\"candidates\":[";
    for (std::size_t i = 0; i < s.blocks.candidates.size(); ++i) {
        if (i) out << ',';
        write_block_record(out, s.blocks.candidates[i]);
    }
    out << "]}";

    if (!s.daemon.present) {
        out << ",\"daemon\":null";
    } else {
        const auto& d = s.daemon;
        out << ",\"daemon\":{\"state\":" << quote(d.state)
            << ",\"connected\":" << (d.connected ? "true" : "false")
            << ",\"synchronized\":" << (d.synchronized ? "true" : "false")
            << ",\"status_fresh\":" << (d.status_fresh ? "true" : "false")
            << ",\"template_available\":" << (d.template_available ? "true" : "false")
            << ",\"template_fresh\":" << (d.template_fresh ? "true" : "false")
            << ",\"tip_authorized\":" << (d.tip_authorized ? "true" : "false")
            << ",\"reconnecting\":" << (d.reconnecting ? "true" : "false")
            << ",\"daemon_offline\":" << (d.daemon_offline ? "true" : "false");
        write_optional_u64(out, "observed_height", d.observed_height);
        write_optional_u64(out, "target_height", d.target_height);
        out << ",\"top_block_hash\":" << quote(d.top_block_hash)
            << ",\"template_id\":" << quote(d.template_id)
            << ",\"expected_nettype\":" << quote(d.expected_nettype)
            << ",\"observed_nettype\":" << quote(d.observed_nettype)
            << ",\"last_error\":" << quote(d.last_error)
            << ",\"template_publishes\":" << d.template_publishes
            << ",\"template_refreshes\":" << d.template_refreshes
            << ",\"reconnects\":" << d.reconnects
            << ",\"timeouts\":" << d.timeouts
            << ",\"connect_errors\":" << d.connect_errors
            << ",\"rpc_errors\":" << d.rpc_errors
            << ",\"tip_changes\":" << d.tip_changes
            << ",\"reorganizations\":" << d.reorganizations
            << ",\"nettype_mismatches\":" << d.nettype_mismatches
            << ",\"rpc_latency_last_ns\":" << d.rpc_latency_last_ns
            << ",\"sync_reason\":" << quote(d.sync_reason)
            << ",\"outgoing_connections\":" << d.outgoing_connections
            << ",\"incoming_connections\":" << d.incoming_connections << '}';
    }

    const auto& p = s.persistence;
    out << ",\"persistence\":{\"enabled\":" << (p.enabled ? "true" : "false")
        << ",\"healthy\":" << (p.healthy ? "true" : "false")
        << ",\"schema_version\":" << p.schema_version
        << ",\"persisted_candidates\":" << p.persisted_candidates
        << ",\"persisted_templates\":" << p.persisted_templates
        << ",\"persisted_submission_intentions\":" << p.persisted_submission_intentions
        << ",\"persisted_attempts\":" << p.persisted_attempts
        << ",\"persisted_evidence\":" << p.persisted_evidence
        << ",\"archived_candidates\":" << p.archived_candidates
        << ",\"commit_errors\":" << p.commit_errors
        << ",\"commit_latency_p99_ns\":" << p.commit_latency_p99_ns
        << ",\"database_size_bytes\":" << p.database_size_bytes
        << ",\"wal_size_bytes\":" << p.wal_size_bytes
        << ",\"recovery_status\":" << p.recovery_status
        << ",\"current_nonce_epoch\":" << p.current_nonce_epoch
        << ",\"allocation_high_water_mark\":" << p.allocation_high_water_mark
        << ",\"command_queue_depth\":" << p.command_queue_depth
        << ",\"completion_queue_depth\":" << p.completion_queue_depth
        << ",\"storage_saturated_latch\":"
        << (p.storage_saturated_latch ? "true" : "false")
        << ",\"last_integrity_check_ok\":"
        << (p.last_integrity_check_ok ? "true" : "false")
        << ",\"mining_pause_reason\":" << quote(p.mining_pause_reason) << '}';

    out << ",\"network\":{\"difficulty\":" << quote(s.network.difficulty);
    write_optional_u64(out, "height", s.network.height);
    write_optional_u64(out, "template_age_ms", s.network.template_age_ms);
    out << ",\"template_id\":" << quote(s.network.template_id)
        << ",\"top_block_hash\":" << quote(s.network.top_block_hash)
        << ",\"nettype\":" << quote(s.network.nettype) << "}}";
    return out.str();
}

bool parse_daemon_telemetry_json(std::string_view json,
                                 DaemonTelemetry& d,
                                 std::string& error) {
    error.clear();
    yyjson_doc* doc = yyjson_read(json.data(), json.size(), 0);
    if (!doc) {
        error = "invalid daemon telemetry JSON";
        return false;
    }
    yyjson_val* root = yyjson_doc_get_root(doc);
    JsonReader r{error};
    if (!root || !yyjson_is_obj(root)) {
        yyjson_doc_free(doc);
        error = "daemon telemetry root is not an object";
        return false;
    }
    DaemonTelemetry parsed;
    parsed.present = true;
    parsed.state = r.text(root, "state", "unknown");
    parsed.connected = r.boolean(root, "connected");
    parsed.synchronized = r.boolean(root, "synchronized");
    parsed.status_fresh = r.boolean(root, "status_fresh");
    parsed.template_available = r.boolean(root, "template_available");
    parsed.template_fresh = r.boolean(root, "template_fresh");
    parsed.tip_authorized = r.boolean(root, "tip_authorized");
    parsed.reconnecting = r.boolean(root, "reconnecting");
    parsed.daemon_offline = r.boolean(root, "daemon_offline");
    parsed.observed_height = r.opt_u64(root, "observed_height");
    parsed.target_height = r.opt_u64(root, "target_height");
    parsed.top_block_hash = r.text(root, "top_block_hash");
    parsed.template_id = r.text(root, "template_id");
    parsed.expected_nettype = r.text(root, "expected_nettype");
    parsed.observed_nettype = r.text(root, "observed_nettype");
    parsed.last_error = r.text(root, "last_error");
    parsed.template_publishes = r.u64(root, "template_publishes");
    parsed.template_refreshes = r.u64(root, "template_refreshes");
    parsed.reconnects = r.u64(root, "reconnects");
    parsed.timeouts = r.u64(root, "timeouts");
    parsed.connect_errors = r.u64(root, "connect_errors");
    parsed.rpc_errors = r.u64(root, "rpc_errors");
    parsed.tip_changes = r.u64(root, "tip_changes");
    parsed.reorganizations = r.u64(root, "reorganizations");
    parsed.nettype_mismatches = r.u64(root, "nettype_mismatches");
    parsed.rpc_latency_last_ns = r.u64(root, "rpc_latency_last_ns");
    parsed.sync_reason = r.text(root, "sync_reason");
    parsed.outgoing_connections = r.u64(root, "outgoing_connections");
    parsed.incoming_connections = r.u64(root, "incoming_connections");
    yyjson_doc_free(doc);
    if (!r.ok) return false;
    d = std::move(parsed);
    return true;
}

bool parse_pool_telemetry_json(std::string_view json,
                               PoolTelemetrySnapshot& snapshot,
                               std::string& error) {
    error.clear();
    yyjson_doc* doc = yyjson_read(json.data(), json.size(), 0);
    if (!doc) {
        error = "invalid pool telemetry JSON";
        return false;
    }
    yyjson_val* root = yyjson_doc_get_root(doc);
    JsonReader r{error};
    if (!root || !yyjson_is_obj(root)) {
        yyjson_doc_free(doc);
        error = "pool telemetry root is not an object";
        return false;
    }
    PoolTelemetrySnapshot parsed;
    const auto version = r.u64(root, "schema_version", 0);
    if (version != kPoolTelemetrySchemaVersion &&
        version != kPoolTelemetryLegacySchemaVersion) {
        yyjson_doc_free(doc);
        error = "unsupported pool telemetry schema version";
        return false;
    }
    const bool legacy_v1 = version == kPoolTelemetryLegacySchemaVersion;
    parsed.schema_version = kPoolTelemetrySchemaVersion;
    parsed.source = r.text(root, "source", "pool");
    parsed.generated_unix_ms = r.u64(root, "generated_unix_ms");
    parsed.snapshot_interval_ms = r.u64(root, "snapshot_interval_ms", 0);
    parsed.process_active = r.boolean(root, "process_active", true);
    parsed.status = r.text(root, "status", "running");
    parsed.mode = r.text(root, "mode", "mock");
    parsed.mock = r.boolean(root, "mock", true);
    parsed.live_isolated = r.boolean(root, "live_isolated");
    parsed.mainnet = r.boolean(root, "mainnet", parsed.mode == "mainnet");
    parsed.daemon_submission = r.text(root, "daemon_submission", "false");
    parsed.bind_address = r.text(root, "bind_address", "127.0.0.1");
    const auto port = r.u64(root, "port", 0);
    parsed.port = static_cast<std::uint16_t>(port > 65535 ? 0 : port);
    parsed.template_source = r.text(root, "template_source", "fixture");
    parsed.uptime_ms = r.u64(root, "uptime_ms");

    if (auto* graph = r.object(root, "graphrate", false)) {
        if (legacy_v1) {
            const double legacy_rate = r.real(graph, "estimated_average");
            const double legacy_cycles = static_cast<double>(
                swap_cuckaroo29s_expected_cycle_yield_denominator);
            parsed.estimated_graphrate_average =
                std::isfinite(legacy_rate) ? legacy_rate * legacy_cycles : 0.0;
            parsed.credited_graphrate_average =
                parsed.estimated_graphrate_average;
            parsed.graphrate_source = r.text(graph, "source", parsed.graphrate_source);
            parsed.graphrate_units = "graphs_per_second";
            parsed.graphrate_cycle_yield_denominator =
                swap_cuckaroo29s_expected_cycle_yield_denominator;
            parsed.graphrate_basis =
                "legacy schema v1 converted: 32 * (accepted share difficulty / process uptime)";
        } else {
            parsed.estimated_graphrate_average = r.real(graph, "estimated_average");
            parsed.credited_graphrate_average =
                r.real(graph, "credited_average", parsed.estimated_graphrate_average);
            parsed.rolling_graphrate_average =
                read_optional_real(graph, "rolling_average", r.ok, error);
            parsed.graphrate_rolling_window_ms =
                r.u64(graph, "rolling_window_ms", swap_graphrate_rolling_window_ms);
            const std::uint64_t elapsed_ms = r.u64(graph, "elapsed_ms", 0);
            // Read old schema-v2 active_ms only as a fallback so snapshots
            // written by MP-BETA-002R1 remain parseable after the R3 change.
            parsed.graphrate_elapsed_ms =
                elapsed_ms > 0 ? elapsed_ms : r.u64(graph, "active_ms", 0);
            parsed.graphrate_units =
                r.text(graph, "units", parsed.graphrate_units);
            parsed.graphrate_cycle_yield_denominator =
                r.u64(graph, "cycle_yield_denominator",
                      swap_cuckaroo29s_expected_cycle_yield_denominator);
            if (parsed.graphrate_units != "graphs_per_second")
                r.fail("graphrate units must be graphs_per_second");
            if (parsed.graphrate_cycle_yield_denominator == 0 ||
                parsed.graphrate_cycle_yield_denominator !=
                    swap_cuckaroo29s_expected_cycle_yield_denominator)
                r.fail("unsupported graphrate cycle_yield_denominator");
            parsed.graphrate_source = r.text(graph, "source", parsed.graphrate_source);
            parsed.graphrate_basis = r.text(graph, "basis", parsed.graphrate_basis);
        }
    }

    if (auto* process = r.object(root, "process", false)) {
        parsed.process.cpu_percent =
            read_optional_real(process, "cpu_percent", r.ok, error);
        parsed.process.cpu_user_ms =
            read_optional_u64(process, "cpu_user_ms", r.ok, error);
        parsed.process.cpu_system_ms =
            read_optional_u64(process, "cpu_system_ms", r.ok, error);
        parsed.process.resident_bytes =
            read_optional_u64(process, "resident_bytes", r.ok, error);
    }

    if (auto* capacity = r.object(root, "capacity", false)) {
        parsed.capacity.max_connections = r.u64(capacity, "max_connections");
        parsed.capacity.connections_active = r.u64(capacity, "connections_active");
        parsed.capacity.max_authenticated_sessions =
            r.u64(capacity, "max_authenticated_sessions");
        parsed.capacity.authenticated_sessions =
            r.u64(capacity, "authenticated_sessions");
    }

    if (auto* pool = r.object(root, "pool", true)) {
        auto& p = parsed.pool;
        p.uptime_ms = r.u64(pool, "uptime_ms");
        p.connections_total = r.u64(pool, "connections_total");
        p.connections_active = r.u64(pool, "connections_active");
        p.authenticated_sessions = r.u64(pool, "authenticated_sessions");
        p.login_ok = r.u64(pool, "login_ok");
        p.login_rejected = r.u64(pool, "login_rejected");
        p.auth_timeouts = r.u64(pool, "auth_timeouts");
        p.idle_timeouts = r.u64(pool, "idle_timeouts");
        p.jobs_issued = r.u64(pool, "jobs_issued");
        p.job_broadcasts = r.u64(pool, "job_broadcasts");
        p.jobs_expired = r.u64(pool, "jobs_expired");
        p.jobs_invalidated = r.u64(pool, "jobs_invalidated");
        p.accepted_shares = r.u64(pool, "accepted_shares");
        p.rejected_shares = r.u64(pool, "rejected_shares");
        p.stale_shares = r.u64(pool, "stale_shares");
        p.timestamp_predecessor_credits = r.u64(pool, "timestamp_predecessor_credits");
        p.duplicate_submissions = r.u64(pool, "duplicate_submissions");
        p.mismatched_submissions = r.u64(pool, "mismatched_submissions");
        p.verification_limited = r.u64(pool, "verification_limited");
        p.verification_deferred = r.u64(pool, "verification_deferred");
        p.transport_errors = r.u64(pool, "transport_errors");
        p.protocol_errors = r.u64(pool, "protocol_errors");
        p.queue_saturation = r.u64(pool, "queue_saturation");
        p.template_admissions = r.u64(pool, "template_admissions");
        p.template_rejections = r.u64(pool, "template_rejections");
        p.template_publications = r.u64(pool, "template_publications");
        p.template_refreshes = r.u64(pool, "template_refreshes");
        p.template_reorganizations = r.u64(pool, "template_reorganizations");
        p.template_unavailable = r.u64(pool, "template_unavailable");
        p.template_expired = r.u64(pool, "template_expired");
        p.authoritative_tip_changes = r.u64(pool, "authoritative_tip_changes");
        p.accepted_work_total = r.real(pool, "accepted_work_total");
        r.stale_reasons(pool, p.stale_reasons);
        p.mining_paused = r.boolean(pool, "mining_paused", false);
        p.mining_pause_reason = r.text(pool, "mining_pause_reason");
        p.mining_pause_events = r.u64(pool, "mining_pause_events");
        p.mining_resume_events = r.u64(pool, "mining_resume_events");
        p.mining_paused_total_ms = r.u64(pool, "mining_paused_total_ms");
        p.current_pause_ms = r.u64(pool, "current_pause_ms");
        p.resume_job_broadcasts = r.u64(pool, "resume_job_broadcasts");
        p.share_latency_samples = r.u64(pool, "share_latency_samples");
        p.share_latency_last_ns = r.u64(pool, "share_latency_last_ns");
        p.share_latency_avg_ns = r.u64(pool, "share_latency_avg_ns");
        p.share_latency_p95_ns = r.u64(pool, "share_latency_p95_ns");
        p.share_latency_max_ns = r.u64(pool, "share_latency_max_ns");
    }

    if (yyjson_val* workers = r.value(root, "workers")) {
        if (!yyjson_is_arr(workers)) {
            r.fail("expected array field: workers");
        } else {
            const std::size_t count = yyjson_arr_size(workers);
            parsed.workers.reserve(count);
            for (std::size_t i = 0; i < count && r.ok; ++i) {
                yyjson_val* item = yyjson_arr_get(workers, i);
                if (!item || !yyjson_is_obj(item)) {
                    r.fail("worker entry is not an object");
                    break;
                }
                WorkerTelemetry w;
                w.session_id = r.u64(item, "session_id");
                w.login = r.text(item, "login");
                w.connected = r.boolean(item, "connected", true);
                w.fixed_difficulty = r.text(item, "fixed_difficulty", "1");
                w.connected_ms = r.u64(item, "connected_ms");
                w.jobs_issued = r.u64(item, "jobs_issued");
                w.accepted_shares = r.u64(item, "accepted_shares");
                w.rejected_shares = r.u64(item, "rejected_shares");
                w.stale_shares = r.u64(item, "stale_shares");
                w.duplicate_submissions = r.u64(item, "duplicate_submissions");
                w.mismatched_submissions = r.u64(item, "mismatched_submissions");
                if (legacy_v1) {
                    const double raw =
                        r.real(item, "estimated_graphrate_average");
                    const double cycles = static_cast<double>(
                        swap_cuckaroo29s_expected_cycle_yield_denominator);
                    w.accepted_work = r.real(item, "accepted_work");
                    w.estimated_graphrate_average =
                        std::isfinite(raw) ? raw * cycles : 0.0;
                    w.credited_graphrate_average = w.estimated_graphrate_average;
                } else {
                    w.accepted_work = r.real(item, "accepted_work");
                    w.estimated_graphrate_average =
                        r.real(item, "estimated_graphrate_average");
                    w.credited_graphrate_average =
                        r.real(item, "credited_graphrate_average",
                               w.estimated_graphrate_average);
                    r.stale_reasons(item, w.stale_reasons);
                }
                w.last_activity_age_ms =
                    read_optional_u64(item, "last_activity_age_ms", r.ok, error);
                parsed.workers.push_back(std::move(w));
            }
        }
    }

    if (auto* blocks = r.object(root, "blocks", true)) {
        auto& b = parsed.blocks;
        b.mock = r.boolean(blocks, "mock", true);
        b.mainnet = r.boolean(blocks, "mainnet", false);
        b.candidates_discovered = r.u64(blocks, "candidates_discovered");
        b.candidates_admitted = r.u64(blocks, "candidates_admitted");
        b.submission_attempts = r.u64(blocks, "submission_attempts");
        b.daemon_accepted = r.u64(blocks, "daemon_accepted");
        b.daemon_rejected = r.u64(blocks, "daemon_rejected");
        b.unknown_outcomes = r.u64(blocks, "unknown_outcomes");
        b.confirmed_blocks = r.u64(blocks, "confirmed_blocks");
        b.matured_blocks = r.u64(blocks, "matured_blocks");
        b.orphaned_blocks = r.u64(blocks, "orphaned_blocks");
        b.duplicate_candidates = r.u64(blocks, "duplicate_candidates");
        b.alternative_proofs = r.u64(blocks, "alternative_proofs");
        b.eligibility_failures = r.u64(blocks, "eligibility_failures");
        b.current_eligibility_failures = read_optional_u64(
            blocks, "current_eligibility_failures", r.ok, error);
        b.genuine_eligibility_failures = read_optional_u64(
            blocks, "genuine_eligibility_failures", r.ok, error);
        b.reconciliation_errors = r.u64(blocks, "reconciliation_errors");
        b.unresolved_reconciliation_failures = read_optional_u64(
            blocks, "unresolved_reconciliation_failures", r.ok, error);
        b.genuine_reconciliation_failures = read_optional_u64(
            blocks, "genuine_reconciliation_failures", r.ok, error);
        b.unresolved_absence_reconciliation = read_optional_u64(
            blocks, "unresolved_absence_reconciliation", r.ok, error);
        b.pending_canonical_replacement = read_optional_u64(
            blocks, "pending_canonical_replacement", r.ok, error);
        b.block_reward_atomic =
            read_optional_u64(blocks, "block_reward_atomic", r.ok, error);
        b.current_effort_ratio =
            read_optional_real(blocks, "current_effort_ratio", r.ok, error);
        b.average_effort_ratio =
            read_optional_real(blocks, "average_effort_ratio", r.ok, error);
        b.completed_effort_rounds = r.u64(blocks, "completed_effort_rounds");
        b.total_candidates = r.u64(blocks, "total_candidates");
        b.current_admitted = r.u64(blocks, "current_admitted");
        b.current_submission_pending = r.u64(blocks, "current_submission_pending");
        b.current_confirmed = r.u64(blocks, "current_confirmed");
        b.current_matured = r.u64(blocks, "current_matured");
        b.current_orphaned = r.u64(blocks, "current_orphaned");
        b.current_rejected = r.u64(blocks, "current_rejected");
        b.archived_total =
            read_optional_u64(blocks, "archived_total", r.ok, error);
        b.archived_confirmed =
            read_optional_u64(blocks, "archived_confirmed", r.ok, error);
        b.archived_matured =
            read_optional_u64(blocks, "archived_matured", r.ok, error);
        b.archived_orphaned =
            read_optional_u64(blocks, "archived_orphaned", r.ok, error);
        b.archived_rejected =
            read_optional_u64(blocks, "archived_rejected", r.ok, error);
        b.archived_not_sent =
            read_optional_u64(blocks, "archived_not_sent", r.ok, error);
        b.archived_abandoned_stale =
            read_optional_u64(blocks, "archived_abandoned_stale", r.ok, error);
        if (yyjson_val* candidates = r.value(blocks, "candidates")) {
            if (!yyjson_is_arr(candidates)) {
                r.fail("expected array field: blocks.candidates");
            } else {
                const std::size_t count = yyjson_arr_size(candidates);
                b.candidates.reserve(count);
                for (std::size_t i = 0; i < count && r.ok; ++i) {
                    yyjson_val* item = yyjson_arr_get(candidates, i);
                    if (!item || !yyjson_is_obj(item)) {
                        r.fail("block candidate entry is not an object");
                        break;
                    }
                    BlockTelemetryRecord record;
                    record.admission_sequence = r.u64(item, "admission_sequence");
                    record.block_hash = r.text(item, "block_hash");
                    record.height = r.u64(item, "height");
                    record.state = r.text(item, "state");
                    record.confirmations = r.u64(item, "confirmations");
                    record.chain_height = r.u64(item, "chain_height");
                    record.canonical = r.boolean(item, "canonical");
                    record.matured = r.boolean(item, "matured");
                    record.submission_attempts = r.u64(item, "submission_attempts");
                    record.template_id = r.text(item, "template_id");
                    record.eligibility_failed = r.boolean(item, "eligibility_failed");
                    record.last_eligibility_failure = r.text(item, "last_eligibility_failure");
                    record.archived = r.boolean(item, "archived");
                    record.discovered_unix_ms =
                        read_optional_u64(item, "discovered_unix_ms", r.ok, error);
                    b.candidates.push_back(std::move(record));
                }
            }
        }
    }

    if (yyjson_val* daemon = r.value(root, "daemon")) {
        if (!daemon || yyjson_is_null(daemon)) {
            parsed.daemon.present = false;
        } else if (!yyjson_is_obj(daemon)) {
            r.fail("expected object field: daemon");
        } else {
            auto& d = parsed.daemon;
            d.present = true;
            d.state = r.text(daemon, "state", "unknown");
            d.connected = r.boolean(daemon, "connected");
            d.synchronized = r.boolean(daemon, "synchronized");
            d.status_fresh = r.boolean(daemon, "status_fresh");
            d.template_available = r.boolean(daemon, "template_available");
            d.template_fresh = r.boolean(daemon, "template_fresh");
            d.tip_authorized = r.boolean(daemon, "tip_authorized");
            d.reconnecting = r.boolean(daemon, "reconnecting");
            d.daemon_offline = r.boolean(daemon, "daemon_offline");
            d.observed_height = r.opt_u64(daemon, "observed_height");
            d.target_height = r.opt_u64(daemon, "target_height");
            d.top_block_hash = r.text(daemon, "top_block_hash");
            d.template_id = r.text(daemon, "template_id");
            d.expected_nettype = r.text(daemon, "expected_nettype");
            d.observed_nettype = r.text(daemon, "observed_nettype");
            d.last_error = r.text(daemon, "last_error");
            d.template_publishes = r.u64(daemon, "template_publishes");
            d.template_refreshes = r.u64(daemon, "template_refreshes");
            d.reconnects = r.u64(daemon, "reconnects");
            d.timeouts = r.u64(daemon, "timeouts");
            d.connect_errors = r.u64(daemon, "connect_errors");
            d.rpc_errors = r.u64(daemon, "rpc_errors");
            d.tip_changes = r.u64(daemon, "tip_changes");
            d.reorganizations = r.u64(daemon, "reorganizations");
            d.nettype_mismatches = r.u64(daemon, "nettype_mismatches");
            d.rpc_latency_last_ns = r.u64(daemon, "rpc_latency_last_ns");
            d.sync_reason = r.text(daemon, "sync_reason");
            d.outgoing_connections = r.u64(daemon, "outgoing_connections");
            d.incoming_connections = r.u64(daemon, "incoming_connections");
        }
    }

    if (auto* persistence = r.object(root, "persistence", true)) {
        auto& p = parsed.persistence;
        p.enabled = r.boolean(persistence, "enabled");
        p.healthy = r.boolean(persistence, "healthy", true);
        const auto schema = r.u64(persistence, "schema_version", 0);
        p.schema_version = static_cast<int>(schema > 1000000 ? 0 : schema);
        p.persisted_candidates = r.u64(persistence, "persisted_candidates");
        p.persisted_templates = r.u64(persistence, "persisted_templates");
        p.persisted_submission_intentions = r.u64(persistence, "persisted_submission_intentions");
        p.persisted_attempts = r.u64(persistence, "persisted_attempts");
        p.persisted_evidence = r.u64(persistence, "persisted_evidence");
        p.archived_candidates = r.u64(persistence, "archived_candidates");
        p.commit_errors = r.u64(persistence, "commit_errors");
        p.commit_latency_p99_ns = r.u64(persistence, "commit_latency_p99_ns");
        p.database_size_bytes = r.u64(persistence, "database_size_bytes");
        p.wal_size_bytes = r.u64(persistence, "wal_size_bytes");
        p.recovery_status = r.u64(persistence, "recovery_status");
        const auto epoch = r.u64(persistence, "current_nonce_epoch", 0);
        p.current_nonce_epoch = static_cast<std::uint32_t>(epoch > 0xffffffffu ? 0 : epoch);
        const auto high = r.u64(persistence, "allocation_high_water_mark", 0);
        p.allocation_high_water_mark = static_cast<std::uint32_t>(high > 0xffffffffu ? 0 : high);
        p.command_queue_depth = r.u64(persistence, "command_queue_depth");
        p.completion_queue_depth = r.u64(persistence, "completion_queue_depth");
        p.storage_saturated_latch = r.boolean(persistence, "storage_saturated_latch");
        p.last_integrity_check_ok = r.boolean(persistence, "last_integrity_check_ok");
        p.mining_pause_reason = r.text(persistence, "mining_pause_reason");
    }

    if (auto* network = r.object(root, "network", true)) {
        auto& n = parsed.network;
        n.difficulty = r.text(network, "difficulty");
        n.height = r.opt_u64(network, "height");
        n.template_age_ms = r.opt_u64(network, "template_age_ms");
        n.template_id = r.text(network, "template_id");
        n.top_block_hash = r.text(network, "top_block_hash");
        n.nettype = r.text(network, "nettype");
    }

    yyjson_doc_free(doc);
    if (!r.ok) return false;
    snapshot = std::move(parsed);
    return true;
}

} // namespace tst::micropool
