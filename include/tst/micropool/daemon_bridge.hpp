// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Swap MicroPool contributors
#pragma once

#include "tst/micropool/daemon_http.hpp"
#include "tst/micropool/daemon_rpc.hpp"
#include "tst/micropool/owner_wake.hpp"
#include "tst/micropool/template_source.hpp"

#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace tst::micropool {

struct DaemonBridgeConfig {
    std::string host = "127.0.0.1";
    std::uint16_t port = 0; // nonzero endpoint required
    std::string wallet_address; // operator-supplied public address (mock placeholder in tests)
    std::uint32_t reserve_size = 0; // getblocktemplate reserve_size, 0..255

    std::uint64_t tip_poll_interval_ms = 500;
    std::uint64_t template_poll_interval_ms = 500;
    std::uint64_t request_timeout_ms = 1000;
    std::uint64_t connect_timeout_ms = 500;
    std::uint64_t status_stale_ms = 2000;
    std::uint64_t template_freshness_ms = 5000;
    std::uint64_t outage_invalidate_ms = 3000;
    std::uint64_t retry_initial_ms = 100;
    std::uint64_t retry_max_ms = 2000;

    // MP-008B: the official daemon rebuilds the template on every
    // getblocktemplate call and stamps the current wall-clock second into the
    // header, so two polls of an unchanged chain tip and transaction pool
    // differ only by timestamp. A fresh template whose height, parent,
    // difficulty, coinbase and transaction set equal the PUBLISHED template's
    // and whose header timestamp is at most this far ahead of it is treated
    // as a refresh of the published work (no new job). 0 disables the rule
    // (every timestamp change republishes, the MP-004 behaviour). The default
    // equals the network's 15 s block-time target (get_info "target").
    std::uint64_t template_timestamp_tolerance_ms = 15000;

    std::size_t max_rpc_response_bytes = 4 * 1024 * 1024;
    std::size_t max_json_arena_bytes = 8 * 1024 * 1024;
    std::size_t max_http_header_bytes = 16 * 1024;
    std::size_t max_http_header_lines = 128;
    std::size_t max_http_header_line_bytes = 8192;
    std::size_t max_json_depth = 16;
    std::size_t max_json_tokens = 2048;
    std::size_t max_json_fields = 96;

    std::size_t max_pending_events = 32;
    std::size_t max_pending_template_bytes = 8 * 1024 * 1024;

    // MP-008A live-isolated policy. An empty expected_nettype keeps the
    // MP-004 mock behaviour unchanged. When set, it must be "testnet" or
    // "fakechain" (the official daemon's --regtest net type); mainnet and
    // stagenet are rejected at validation, and any get_info whose reported
    // nettype differs fails closed (no tip authority, no work).
    std::string expected_nettype;
    // MP-010A explicit opt-in required before expected_nettype "mainnet" is
    // accepted. False preserves the isolated-only testnet/fakechain guard.
    bool mainnet_opt_in = false;
    // Single-node isolated daemon (for example --regtest --offline): it has
    // no peers, so get_info reports target_height 0 and, with --offline,
    // offline true even though the daemon's own getblocktemplate readiness
    // gate (check_core_ready) is satisfied. Requires expected_nettype.
    // getblocktemplate BUSY still fails closed; a nonzero target_height
    // greater than height is still "behind".
    bool isolated_single_node = false;
};

struct DaemonBridgeConfigValidation {
    bool ok = false;
    std::string error;
};

DaemonBridgeConfigValidation validate_daemon_bridge_config(
    const DaemonBridgeConfig& config);

enum class DaemonSyncState : std::uint8_t {
    disconnected,
    connecting,
    unavailable,
    unsynchronized,
    synchronizing,
    ready,
    degraded,
    stopping,
};

std::string_view describe(DaemonSyncState state) noexcept;

struct RpcRequestCommand {
    std::uint64_t session_id = 0;
    std::uint64_t generation = 0;
    RpcOperation operation = RpcOperation::get_info;
    std::string request_id;
    std::uint64_t status_generation = 0;
    std::uint64_t header_height = 0;
    std::string header_hash_hex;
    std::string wallet_address;
    std::uint32_t reserve_size = 0;
};

struct RpcResponseEnvelope {
    std::uint64_t session_id = 0;
    std::uint64_t generation = 0;
    RpcOperation operation = RpcOperation::get_info;
    RpcError error = RpcError::none;
    std::string detail;
    std::int64_t rpc_error_code = 0;
    std::optional<GetInfoResult> info;
    std::optional<GetBlockTemplateResult> templ;
    std::optional<BlockHeaderResult> header;
    std::uint64_t latency_ns = 0;
    std::uint64_t response_bytes = 0;
};

enum class BridgeEventKind : std::uint8_t {
    template_publish,
    template_refresh,
    template_invalid,
    tip_changed,
    tip_withdrawn,
    unavailable,
    authority_state,
};

struct BridgeEvent {
    BridgeEventKind kind = BridgeEventKind::template_publish;
    TemplateTransition transition = TemplateTransition::none;
    std::string reason;
    std::optional<ChainTipObservation> tip;
    std::shared_ptr<const TemplateSnapshot> snapshot;
    std::string template_id;
    std::optional<std::uint64_t> expected_reward;
    std::uint64_t validation_ns = 0;
    std::uint64_t source_generation = 0;
    std::uint64_t request_generation = 0;
    bool has_authority = false;
    bool tip_authorized = false;
    std::optional<std::uint64_t> tip_authority_deadline_ms;
    std::optional<std::uint64_t> work_deadline_ms;
    std::optional<TemplateLeaseIdentity> work_template;
    bool invalidate_work = false;
};

struct DaemonBridgeTelemetry {
    DaemonSyncState state = DaemonSyncState::disconnected;
    bool connected = false;
    bool synchronized = false;
    bool status_trusted = false;
    bool status_fresh = false;
    bool template_available = false;
    bool template_fresh = false;
    bool request_inflight = false;
    bool chain_verification_pending = false;
    bool reconnecting = false;
    std::optional<std::uint64_t> observed_height;
    std::optional<std::uint64_t> target_height;
    std::string top_block_hash;
    std::string parent_hash;
    std::string template_id;
    std::optional<std::uint64_t> template_age_ms;
    std::optional<std::uint64_t> status_age_ms;
    std::optional<std::uint64_t> tip_age_ms;
    std::optional<std::uint64_t> inflight_age_ms;
    bool tip_authorized = false;
    std::optional<std::uint64_t> tip_authority_deadline_ms;
    std::optional<std::uint64_t> work_deadline_ms;
    std::uint64_t max_rpc_response_bytes_seen = 0;
    std::uint64_t rpc_response_buffer_bound_bytes = 0;
    std::uint64_t json_arena_bound_bytes = 0;
    std::uint64_t worker_transient_bound_bytes = 0;

    std::uint64_t status_polls = 0;
    std::uint64_t template_polls = 0;
    std::uint64_t header_polls = 0;
    std::uint64_t request_retries = 0;
    std::uint64_t timeouts = 0;
    std::uint64_t connect_errors = 0;
    std::uint64_t transport_errors = 0;
    std::uint64_t reset_errors = 0;
    std::uint64_t http_errors = 0;
    std::uint64_t json_errors = 0;
    std::uint64_t protocol_errors = 0;
    std::uint64_t rpc_errors = 0;
    std::uint64_t difficulty_errors = 0;
    std::uint64_t invalid_templates = 0;
    std::uint64_t template_publishes = 0;
    std::uint64_t template_refreshes = 0;
    std::uint64_t template_timestamp_refreshes = 0;
    std::uint64_t stale_responses = 0;
    std::uint64_t late_responses = 0;
    std::uint64_t superseded_instance_responses = 0;
    std::uint64_t shutdown_discarded_responses = 0;
    std::uint64_t reconnects = 0;
    std::uint64_t unsynchronized_observations = 0;
    std::uint64_t chain_verification_failures = 0;
    std::uint64_t unknown_ancestry_failures = 0;
    std::uint64_t tip_changes = 0;
    std::uint64_t reorganizations = 0;
    std::uint64_t template_transitions = 0;
    std::uint64_t freshness_expirations = 0;
    std::uint64_t outage_invalidations = 0;
    std::uint64_t pending_event_rejections = 0;
    std::uint64_t pending_event_superseded = 0;
    std::uint64_t pending_event_overflows = 0;
    std::uint64_t consecutive_failures = 0;
    std::uint64_t next_retry_backoff_ms = 0;

    // MP-008A read-only live-isolated diagnostics. last_error is a bounded
    // category/detail string; it never carries response bodies, wallet
    // addresses or credentials.
    std::uint64_t nettype_mismatches = 0;
    std::string expected_nettype;
    std::string observed_nettype;
    bool daemon_offline = false;
    // Presentation/status classification derived from the last status and
    // current bridge state: synchronized, synchronizing, missing_peers,
    // daemon_unavailable, daemon_offline, degraded, disabled, stopping, etc.
    std::string sync_reason;
    std::uint64_t outgoing_connections = 0;
    std::uint64_t incoming_connections = 0;
    std::string last_error;

    std::uint64_t rpc_latency_samples = 0;
    std::uint64_t rpc_latency_total_ns = 0;
    std::uint64_t rpc_latency_max_ns = 0;
    std::uint64_t rpc_latency_last_ns = 0;
    std::uint64_t tip_to_template_samples = 0;
    std::uint64_t tip_to_template_total_ns = 0;
    std::uint64_t tip_to_template_max_ns = 0;
    std::uint64_t tip_to_template_last_ns = 0;
    std::uint64_t pending_template_bytes = 0;
    std::uint64_t pending_template_bytes_high_water = 0;
};

std::string format_bridge_telemetry(const DaemonBridgeTelemetry& telemetry);

// Single-owner deterministic bridge state machine. All methods and state
// mutation occur on the server owner loop. Worker responses are fenced by
// bridge instance session id, request generation, operation identity and
// monotonic deadline before they can affect authoritative state.
class DaemonBridgeState {
public:
    explicit DaemonBridgeState(
        DaemonBridgeConfig config,
        std::optional<std::uint64_t> session_id_override = std::nullopt);

    std::uint64_t session_id() const noexcept { return session_id_; }
    const DaemonBridgeConfig& config() const noexcept { return config_; }

    std::optional<RpcRequestCommand> next_command(
        std::uint64_t now_ms, std::vector<BridgeEvent>& events);

    void on_result(const RpcResponseEnvelope& envelope, std::uint64_t now_ms,
                   std::vector<BridgeEvent>& events);

    void on_command_not_sent(std::uint64_t generation, std::uint64_t now_ms,
                             std::vector<BridgeEvent>& events);

    void begin_shutdown(std::uint64_t now_ms,
                        std::vector<BridgeEvent>& events);

    void note_pending_bytes(std::uint64_t bytes) noexcept;
    void note_pending_event_rejected() noexcept;
    void note_pending_event_superseded() noexcept;
    void note_pending_event_overflow() noexcept;
    void advance(std::uint64_t now_ms, std::vector<BridgeEvent>& events);

    // MP-007B P1-A: earliest time at which advance()/next_command() has
    // time-driven work (in-flight request deadline, status/template/header
    // poll schedule bounded by retry backoff, outage/tip/template freshness
    // expiry). nullopt while stopping. Never mutates state.
    std::optional<std::uint64_t> next_wake_ms() const noexcept;

    DaemonBridgeTelemetry telemetry(std::uint64_t now_ms) const;

private:
    struct Inflight {
        std::uint64_t generation = 0;
        RpcOperation operation = RpcOperation::get_info;
        std::uint64_t started_ms = 0;
        std::uint64_t deadline_ms = 0;
        std::uint64_t status_generation = 0;
        std::uint64_t header_target_height = 0;
        Hash32 header_target_hash{};
    };
    struct TemplateFingerprint {
        std::string template_id;
        Hash32 content_digest{};
        std::uint64_t height = 0;
        Hash32 prev_hash{};
        UInt128 difficulty{};
    };

    void handle_status_success(const GetInfoResult& info, std::uint64_t now_ms,
                               std::uint64_t request_generation,
                               std::vector<BridgeEvent>& events);
    void handle_template_success(const GetBlockTemplateResult& templ,
                                 std::uint64_t now_ms, std::uint64_t request_generation,
                                 std::vector<BridgeEvent>& events);
    void handle_header_success(const BlockHeaderResult& header,
                               std::uint64_t now_ms,
                               std::vector<BridgeEvent>& events);
    void record_last_error(RpcError error, RpcOperation operation,
                           std::string_view detail);
    void handle_failure(RpcError error, RpcOperation operation, std::uint64_t now_ms,
                        std::vector<BridgeEvent>& events,
                        std::string_view detail = {});
    void handle_timeout(std::uint64_t now_ms, std::vector<BridgeEvent>& events);
    void expire_freshness(std::uint64_t now_ms, std::vector<BridgeEvent>& events);
    void schedule_retry(RpcOperation operation, std::uint64_t now_ms);
    void enter_degraded_or_unavailable(std::uint64_t now_ms,
                                       std::vector<BridgeEvent>& events,
                                       bool immediate_invalidate,
                                       std::string_view reason);
    void invalidate_template(std::uint64_t now_ms,
                             std::vector<BridgeEvent>& events,
                             std::string reason, bool keep_tip);
    void emit_tip_observation(std::uint64_t now_ms,
                              std::vector<BridgeEvent>& events,
                              TemplateTransition transition,
                              std::string reason);
    void record_latency(std::uint64_t latency_ns) noexcept;
    std::optional<std::uint64_t> tip_authority_deadline() const noexcept;
    std::optional<std::uint64_t> work_deadline() const noexcept;
    void fill_authority(BridgeEvent& event, std::uint64_t now_ms,
                        bool tip_authorized, bool invalidate_work) const;
    void withdraw_tip_authority(std::uint64_t now_ms,
                                std::vector<BridgeEvent>& events,
                                std::string reason, bool invalidate_work);
    bool state_is_synchronized() const noexcept;
    bool status_is_fresh(std::uint64_t now_ms) const noexcept;
    bool template_is_fresh(std::uint64_t now_ms) const noexcept;
    bool template_matches_status() const noexcept;
    void classify_tip_change(const std::optional<TemplateFingerprint>& previous,
                             const GetInfoResult& info,
                             TemplateTransition& transition, bool& needs_ancestry_check,
                             bool& is_reorganization) const;

    DaemonBridgeConfig config_;
    std::uint64_t session_id_ = 0;
    std::uint64_t next_request_generation_ = 0;
    std::uint64_t status_generation_ = 0;
    DaemonSyncState state_ = DaemonSyncState::connecting;
    bool reconnecting_ = false;
    std::optional<Inflight> inflight_;

    bool has_status_ = false;
    bool status_trusted_ = false;
    std::uint64_t status_observed_ms_ = 0;
    std::uint64_t tip_observed_ms_ = 0;
    GetInfoResult status_{};
    bool has_tip_ = false;
    bool tip_authorized_ = false;
    bool outage_active_ = false;
    GetInfoResult last_tip_{};
    std::optional<TemplateFingerprint> last_template_;
    // The snapshot most recently PUBLISHED to the server; timestamp-only
    // refreshes (MP-008B) re-confirm this object, never the fresh poll.
    std::shared_ptr<const TemplateSnapshot> published_snapshot_;
    bool template_published_ = false;
    bool template_available_ = false;
    std::uint64_t template_observed_ms_ = 0;
    std::optional<std::uint64_t> tip_changed_ms_;
    std::optional<std::uint64_t> previous_sync_height_;
    bool chain_verification_pending_ = false;
    bool chain_verified_ = true;
    TemplateTransition pending_transition_ = TemplateTransition::none;
    bool tip_withdrawn_ = false;
    bool server_tip_known_ = false;
    bool connected_ = false;
    std::optional<std::uint64_t> last_emitted_tip_deadline_;
    std::optional<std::uint64_t> last_emitted_work_deadline_;
    std::uint64_t pending_header_height_ = 0;
    Hash32 pending_header_hash_{};
    std::uint64_t pending_header_status_generation_ = 0;

    std::uint64_t next_status_due_ms_ = 0;
    std::uint64_t next_template_due_ms_ = 0;
    std::uint64_t next_header_due_ms_ = 0;
    std::uint64_t retry_backoff_ms_ = 0;
    std::uint64_t retry_not_before_ms_ = 0;

    DaemonBridgeTelemetry counters_{};
};

// Dedicated bounded RPC transport worker. It performs network I/O and strict
// HTTP/JSON/template validation off the server owner loop. It never mutates
// registry, job, template admission or settlement state.
class DaemonBridge {
public:
    explicit DaemonBridge(DaemonBridgeConfig config);
    ~DaemonBridge();
    DaemonBridge(const DaemonBridge&) = delete;
    DaemonBridge& operator=(const DaemonBridge&) = delete;
    DaemonBridge(DaemonBridge&&) = delete;
    DaemonBridge& operator=(DaemonBridge&&) = delete;

    bool enqueue(const RpcRequestCommand& command, std::string& error);
    bool drain_results(std::vector<RpcResponseEnvelope>& out);
    void request_stop() noexcept;
    std::size_t pending_result_template_bytes() const;
    std::uint64_t executed_requests() const noexcept;
    // P1-A: invoked by the worker after it queues a result.
    void set_owner_wake(std::function<void()> notify) { wake_.set(std::move(notify)); }

private:
    void worker_loop();
    RpcResponseEnvelope execute(const RpcRequestCommand& command);

    DaemonBridgeConfig config_;
    mutable std::mutex mutex_;
    std::condition_variable command_ready_;
    std::deque<RpcRequestCommand> commands_;
    std::deque<RpcResponseEnvelope> results_;
    std::atomic<bool> stop_requested_{false};
    std::thread worker_;
    std::atomic<std::uint64_t> executed_requests_{0};
    OwnerWakeHook wake_;
};

// Bounded authoritative-handoff queue. Critical authority/control events are
// coalesced in priority order and never dropped because template publish/refresh
// events fill the queue; obsolete template events are superseded by newer
// authority control events.
class BridgeEventQueue {
public:
    BridgeEventQueue(std::size_t max_events, std::size_t max_bytes);

    bool push(BridgeEvent event);
    bool pop(TemplateSourceEvent& event);
    void clear();
    std::size_t pending_count() const noexcept;
    std::size_t pending_bytes() const noexcept { return pending_bytes_; }
    std::uint64_t rejections() const noexcept { return rejections_; }
    std::uint64_t superseded() const noexcept { return superseded_; }
    std::uint64_t overflows() const noexcept { return overflows_; }

private:
    struct PendingEvent {
        BridgeEvent event;
        std::size_t template_bytes = 0;
    };
    static bool is_authority_control(const BridgeEvent& event);
    static void merge_authority(BridgeEvent& pending, BridgeEvent&& incoming);
    void drop_work(bool count_superseded);

    std::size_t max_events_ = 1;
    std::size_t max_bytes_ = 0;
    std::optional<PendingEvent> authority_;
    std::deque<PendingEvent> work_;
    std::size_t pending_bytes_ = 0;
    std::uint64_t rejections_ = 0;
    std::uint64_t superseded_ = 0;
    std::uint64_t overflows_ = 0;
};

using BridgeMonotonicClock = std::function<std::uint64_t()>;

// TemplateSource adapter integrating DaemonBridgeState + bounded worker
// handoff into the existing Server owner loop without blocking it on RPC.
class DaemonTemplateSource final : public TemplateSource {
public:
    explicit DaemonTemplateSource(DaemonBridgeConfig config,
                                  BridgeMonotonicClock clock = {});
    ~DaemonTemplateSource() override;

    bool poll(TemplateSourceEvent& event) override;
    void begin_shutdown() override;
    std::string telemetry_json() const override;
    std::size_t pending_template_bytes() const noexcept override;
    bool set_owner_wake(std::function<void()> notify) override;
    std::optional<std::uint64_t> next_wake_delay_ms() const override;

    DaemonBridgeState& state() noexcept { return state_; }
    const DaemonBridgeState& state() const noexcept { return state_; }
    const DaemonBridge& bridge() const noexcept { return bridge_; }

private:
    std::uint64_t now_ms() const;
    void enqueue_event(BridgeEvent event);
    void append_events(std::vector<BridgeEvent>& events);

    BridgeMonotonicClock clock_;
    DaemonBridgeState state_;
    DaemonBridge bridge_;
    BridgeEventQueue event_queue_;
};

} // namespace tst::micropool
