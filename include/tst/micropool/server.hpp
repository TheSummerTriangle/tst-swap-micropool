// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Swap MicroPool contributors
#pragma once

#include "tst/micropool/block_submission.hpp"
#include "tst/micropool/candidate_sink.hpp"
#include "tst/micropool/server_config.hpp"
#include "tst/micropool/template_source.hpp"
#include "tst/micropool/telemetry.hpp"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>

namespace tst::micropool {

enum class ConnectionState : std::uint8_t {
    connected,
    unauthenticated,
    authenticated,
    active,
    closing,
    closed,
};

std::string_view describe(ConnectionState state) noexcept;

// Minimal headless diagnostics. Counters remain semantically distinct:
// candidate admissions here are mock-only and are never mined/confirmed blocks.
struct ServerMetrics {
    std::uint64_t uptime_ms = 0;
    std::uint64_t connections_total = 0;
    std::size_t connections_active = 0;
    std::size_t authenticated_sessions = 0;
    std::size_t max_connections_seen = 0;

    std::uint64_t login_ok = 0;
    std::uint64_t login_rejected = 0;
    std::uint64_t auth_timeouts = 0;
    std::uint64_t idle_timeouts = 0;
    std::uint64_t connections_closed = 0;
    std::uint64_t transport_errors = 0;
    std::uint64_t protocol_errors = 0;

    std::uint64_t jobs_issued = 0;
    std::uint64_t job_broadcasts = 0;
    std::uint64_t jobs_expired = 0;
    std::uint64_t jobs_invalidated = 0;
    std::uint64_t stale_job_pushes_dropped = 0;

    std::uint64_t accepted_shares = 0;
    std::uint64_t rejected_shares = 0;
    std::uint64_t stale_shares = 0;
    // Display-only counters by stale response reason. Never used for share
    // credit, settlement or consensus authority.
    StaleReasonTelemetry stale_reasons;
    std::uint64_t mining_pause_events = 0;
    std::uint64_t mining_resume_events = 0;
    std::uint64_t mining_paused_total_ms = 0;
    std::uint64_t resume_job_broadcasts = 0;
    // MP-008D1: accepted shares credited on a timestamp-refresh predecessor
    // job within its bounded grace and expired predecessor slots cleaned up.
    std::uint64_t timestamp_predecessor_credits = 0;
    std::uint64_t timestamp_predecessor_expirations = 0;
    std::uint64_t duplicate_submissions = 0;
    std::uint64_t mismatched_submissions = 0;
    std::uint64_t verification_work = 0;
    std::uint64_t verification_limited = 0;
    std::uint64_t verification_deferred = 0;
    // MP-007B P2-A: transitions into per-connection read backpressure after a
    // connection exceeds its bounded burst of limited submit replies in one
    // verification window.
    std::uint64_t verification_backpressured = 0;
    // MP-007B: parse_request() calls on the owner loop. A deferred submit is
    // parsed once, so this tracks frames dispatched, not loop passes.
    std::uint64_t request_parses = 0;
    // MP-007B P1-A: owner poll returns (all), returns caused by the wake
    // handle (template/bridge/persistence/transport/stop signals) and pure
    // timeouts (deadlines or the idle backstop).
    std::uint64_t owner_poll_wakeups = 0;
    std::uint64_t owner_signal_wakeups = 0;
    std::uint64_t owner_timeout_wakeups = 0;

    std::uint64_t queue_saturation = 0;
    std::size_t pending_frames_high_water = 0;
    std::size_t output_queue_high_water_bytes = 0;
    std::size_t global_output_high_water_bytes = 0;

    std::uint64_t template_admissions = 0;
    std::uint64_t template_rejections = 0;
    std::uint64_t template_publications = 0;
    std::uint64_t template_refreshes = 0;
    std::uint64_t template_unavailable = 0;
    std::uint64_t template_expired = 0;
    std::uint64_t template_memory_budget_rejections = 0;
    std::uint64_t template_retained_history_evictions = 0;
    std::uint64_t template_initial_publications = 0;
    std::uint64_t template_same_parent_updates = 0;
    std::uint64_t template_height_advances = 0;
    std::uint64_t template_same_height_parent_changes = 0;
    std::uint64_t template_lower_height_transitions = 0;
    std::uint64_t template_unknown_ancestry_rejections = 0;
    std::uint64_t template_reorganizations = 0;
    std::uint64_t authoritative_tip_changes = 0;
    std::uint64_t tip_incompatible_invalidations = 0;
    std::uint64_t authority_tip_withdrawals = 0;
    std::uint64_t tip_authority_expirations = 0;
    std::uint64_t bridge_work_deadline_expirations = 0;
    std::uint64_t work_lease_identity_mismatches = 0;

    std::uint64_t template_admission_latency_samples = 0;
    std::uint64_t template_admission_latency_total_ns = 0;
    std::uint64_t template_admission_latency_max_ns = 0;
    std::uint64_t template_admission_latency_last_ns = 0;

    std::uint64_t candidate_discoveries = 0;
    std::uint64_t candidate_verified = 0;
    std::uint64_t candidate_constructed = 0;
    std::uint64_t mock_sink_admissions = 0;
    std::uint64_t mock_sink_duplicates = 0;
    std::uint64_t mock_sink_capacity_rejections = 0;
    std::uint64_t candidate_parent_current_eligible = 0;
    std::uint64_t candidate_parent_same_parent_superseded = 0;
    std::uint64_t candidate_parent_incompatible = 0;
    std::uint64_t candidate_parent_unknown = 0;
    std::uint64_t candidate_record_bytes = 0;
    std::uint64_t candidate_record_bytes_high_water = 0;

    std::uint64_t mock_template_latency_samples = 0;
    std::uint64_t mock_template_latency_total_ns = 0;
    std::uint64_t mock_template_latency_max_ns = 0;
    std::uint64_t mock_template_latency_last_ns = 0;

    std::uint64_t aggregate_template_bytes = 0;
    std::uint64_t aggregate_template_bytes_high_water = 0;
    std::uint64_t unique_templates_accounted = 0;
    std::uint64_t unique_templates_high_water = 0;
};

std::string format_server_metrics(const ServerMetrics& metrics);

// Optional deterministic owner-loop clock/test seam. Production callers use
// the default steady_clock; tests can inject a monotonic millisecond clock and
// synchronization hooks without changing deadline semantics or weakening
// receipt/job authority. Hooks run only on the single owner loop.
using ServerMonotonicClock = std::function<std::uint64_t()>;
struct ServerTestHooks {
    // Invoked immediately before processing a queued frame (after the owner
    // loop has read it) so tests can pause at the dispatch deadline boundary.
    std::function<void()> before_frame_dispatch;
    // Invoked after a mock template publication has queued replacement jobs
    // (before the owner loop's next deadline/write boundary).
    std::function<void()> after_template_dispatch;
    // Invoked on the owner loop after an authoritative MP-005 candidate has
    // been admitted into the bounded candidate ledger.
    std::function<void()> after_candidate_admitted;
    // Optional owner-loop gate: while it returns false, new candidate
    // submissions are not scheduled (reconciliation/results still proceed).
    std::function<bool()> allow_submission_scheduling;
    // Invoked on the owner loop immediately after an authoritative
    // authority transition has updated/revoked submission permits and before
    // subsequent authority callbacks/expensive event processing.
    std::function<void()> after_authority_update;
    // Optional deterministic worker barrier hook for the isolated mock
    // submission transport (test-only; never used in production callers).
    std::function<void(SubmissionBoundary)> submission_boundary_hook;
    // Optional crash boundary hook for MP-006 crash injection tests.
    // Invoked at specific durability boundaries; if the hook returns true,
    // the process should terminate immediately (SIGKILL equivalent).
    std::function<bool()> crash_boundary_hook;
    // Test-only deterministic allocator alignment for restart interoperability
    // tests against fixed historical fixtures whose nonce8 epoch is 0. When
    // empty (all production callers) recovered allocators strictly use the
    // persisted fresh epoch/sequence reservation.
    std::function<std::optional<std::pair<std::uint32_t, std::uint32_t>>()>
        recovered_nonce_allocator_override;
    // Optional owner-loop timing hooks for broadcast job issuance and pushes:
    // (session value or job generation, monotonic nanoseconds).
    std::function<void(std::uint64_t, std::uint64_t)> job_issue_begin;
    std::function<void(std::uint64_t, std::uint64_t)> job_issue_end;
    std::function<void(std::uint64_t, std::uint64_t)> job_push_encode_begin;
    std::function<void(std::uint64_t, std::uint64_t)> job_push_queued;
    std::function<void(std::uint64_t, std::uint64_t)> job_push_send_begin;
    std::function<void(std::uint64_t, std::uint64_t)> job_push_written;
};

// Single-owner event-loop headless protocol server. All connection, template,
// job registry, nonce allocator, verification and candidate state is mutated
// only on run()'s owner thread. MP-003 has no worker threads and no live daemon
// submission path; only mock template sources and mock candidate sinks exist.
class Server {
public:
    using LogSink = std::function<void(LogLevel, std::string_view)>;

    Server(ServerConfig config,
           std::unique_ptr<TemplateSource> template_source,
           std::unique_ptr<CandidateSink> candidate_sink,
           LogSink log_sink = {},
           ServerMonotonicClock monotonic_clock = {},
           ServerTestHooks test_hooks = {});
    ~Server();
    Server(const Server&) = delete;
    Server& operator=(const Server&) = delete;
    Server(Server&&) = delete;
    Server& operator=(Server&&) = delete;

    // Validates configuration and binds a literal-loopback ephemeral listener.
    // Refuses non-loopback binds, non-ephemeral ports, missing mock mode and
    // any activation of a live submission path.
    bool start(std::string& error);
    std::uint16_t bound_port() const noexcept;
    bool listening() const noexcept;

    // Blocks until request_stop(), external_stop() or a fatal listener error.
    // An external_stop predicate is re-evaluated whenever the owner wakes;
    // a caller that flips it asynchronously calls wake() for a prompt exit
    // (otherwise it is noticed within the idle backstop, 1 s).
    void run(const std::function<bool()>& external_stop = {});
    void request_stop() noexcept;
    // MP-007B P1-A: wakes run() so it re-evaluates stop conditions and
    // queues. Thread-safe and async-signal-safe; a no-op before start().
    void wake() noexcept;

    // Safe after run() has returned (intended for owner/test threads). The
    // state is owned by the event loop; concurrent calls during run are not
    // part of the MP-003 contract.
    ServerMetrics metrics() const;
    // Optional machine-readable daemon-bridge telemetry JSON (empty when the
    // template source is not a daemon bridge). Intended for future Observatory
    // / MP-009 CLI consumption without coupling the bridge to a renderer.
    std::string bridge_telemetry_json() const;
    // MP-005 authoritative mock block lifecycle metrics/model (safe after
    // run() returns, like metrics()). Always labeled as mock.
    BlockLifecycleMetrics block_lifecycle_metrics() const;
    std::string block_lifecycle_metrics_json() const;
    std::vector<CandidateSnapshot> block_candidate_snapshots() const;
    std::vector<SaturatedCandidateEvidence> block_saturation_evidence() const;
    // MP-006 operator diagnostics for durable persistence health.
    bool persistence_healthy() const;
    std::string persistence_diagnostics_json() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace tst::micropool
