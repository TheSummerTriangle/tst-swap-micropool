// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Swap MicroPool contributors
#pragma once

#include "tst/micropool/block_lifecycle.hpp"
#include "tst/micropool/candidate_admission.hpp"
#include "tst/micropool/daemon_http.hpp"
#include "tst/micropool/daemon_rpc.hpp"
#include "tst/micropool/block_evidence.hpp"
#include "tst/micropool/owner_wake.hpp"
#include "tst/micropool/recovery_types.hpp"

#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace tst::micropool {

#if defined(MP_TEST_HOOKS)
namespace test_support {
struct ControllerProbe;
}
#endif

// ---------------------------------------------------------------------------
// Approved historical mock fixtures (independently pinned, not caller-chosen)
// ---------------------------------------------------------------------------

struct ApprovedMockFixture {
    const char* name = "";
    std::uint64_t height = 0;
    Hash32 canonical_block_hash{};
    Hash32 serialized_block_digest{};
    std::size_t serialized_block_bytes = 0;
    const char* canonical_block_hash_hex = "";
    const char* serialized_block_digest_hex = "";
};

const std::vector<ApprovedMockFixture>& approved_mock_fixtures() noexcept;
const ApprovedMockFixture* find_approved_mock_fixture(
    const Hash32& canonical_block_hash) noexcept;
const ApprovedMockFixture* find_approved_mock_fixture_by_hex(
    std::string_view canonical_hash_hex) noexcept;

// ---------------------------------------------------------------------------
// Isolated mock submission transport (structural mock-only boundary)
// ---------------------------------------------------------------------------

using SubmissionMonotonicClock = std::function<std::uint64_t()>;

enum class SubmissionBoundary : std::uint8_t {
    enqueue,
    dequeue,
    after_connect,
    before_write,
    transmission_started,
};

using SubmissionBoundaryHook = std::function<void(SubmissionBoundary)>;

struct MockSubmissionConfig {
    bool mock_mode = false;
    // MP-008D2: explicit opt-in live-isolated submission. When true the
    // transport targets the operator-run isolated testnet/fakechain daemon on
    // /json_rpc instead of the mock-exclusive fixture route. It cannot be
    // combined with mock_mode or an approved historical fixture.
    bool live_isolated = false;
    std::string host = "127.0.0.1";
    std::uint16_t port = 0;
    // Must select one of the independently pinned approved historical fixtures
    // in mock mode; must be empty in live-isolated mode.
    std::string expected_block_hash_hex;
    // Required in live mode: "testnet" or "fakechain" for live-isolated, or
    // "mainnet" only with explicit mainnet_opt_in.
    std::string expected_nettype;
    // MP-010A explicit mainnet opt-in. False keeps mainnet refused.
    bool mainnet_opt_in = false;
    // Isolated peerless testnet/fakechain single-node opt-in
    // (--daemon-single-node); never valid for mainnet.
    bool isolated_single_node = false;

    std::uint64_t request_timeout_ms = 1000;
    std::uint64_t connect_timeout_ms = 500;
    std::size_t max_request_body_bytes = 4 * 1024 * 1024;
    std::size_t max_response_bytes = 1024 * 1024;
    std::size_t max_http_header_bytes = 16 * 1024;
    std::size_t max_http_header_lines = 128;
    std::size_t max_http_header_line_bytes = 8192;
    std::size_t max_json_arena_bytes = 8 * 1024 * 1024;
    std::size_t max_pending_commands = 8;
    std::size_t max_pending_results = 16;

    // Optional deterministic test seams. Production callers leave these empty.
    SubmissionMonotonicClock clock;
    SubmissionBoundaryHook test_boundary_hook;
};

struct MockSubmissionConfigValidation {
    bool ok = false;
    std::string error;
};

MockSubmissionConfigValidation validate_mock_submission_config(
    const MockSubmissionConfig& config);

// MP-008D2/MP-010A: validates the separate live submission boundary
// (explicit opt-in, literal loopback, non-default or opted-in mainnet daemon
// port, testnet/fakechain or explicit opt-in mainnet, no mock fixture
// selection).
MockSubmissionConfigValidation validate_live_submission_config(
    const MockSubmissionConfig& config);

// Dispatches to the active transport mode's structural isolation validation.
bool submission_transport_isolation_valid(const MockSubmissionConfig& config,
                                          std::string* error = nullptr) noexcept;

// Enforceable structural isolation boundary: explicit mock mode, literal
// loopback IPv4, non-production port and selection of an independently pinned
// approved historical fixture identity. A CLI flag or arbitrary hash alone
// cannot enable submission, and the mock transport uses a dedicated
// mock-exclusive route (never /json_rpc) for write-capable submission.
bool mock_submission_isolation_valid(const MockSubmissionConfig& config,
                                     std::string* error = nullptr) noexcept;

enum class SubmissionRpcKind : std::uint8_t {
    submit_block,
    get_info,
    get_block_header_by_hash,
    get_block_header_by_height,
};

std::string_view describe(SubmissionRpcKind kind) noexcept;

// Immutable per-attempt transmission authorization state. Only the controller
// can create a SubmissionPermit, and only the transport/controller can inspect
// its fields. The shared authorization gate is updated/revoked by the owner
// loop; the worker revalidates at dequeue, after connect and immediately
// before the first request write.
struct SubmissionAttemptAuthorization {
    enum class State : std::uint8_t {
        queued,
        transmission_started,
        cancelled,
        finished,
    };
    std::uint64_t controller_lifetime = 0;
    std::uint64_t transport_lifetime = 0;
    std::uint64_t attempt_generation = 0;
    std::uint64_t candidate_key = 0;
    Hash32 candidate_hash{};
    Hash32 parent_hash{};
    UInt128 network_difficulty{};
    std::uint64_t height = 0;
    std::uint64_t authority_generation = 0;
    std::uint64_t deadline_ms = 0;
    std::uint64_t gate_epoch = 0;
    const ApprovedMockFixture* approved_fixture = nullptr;
    bool live_isolated = false; // MP-008D2 transport mode binding
    State state = State::queued; // protected by SubmissionAuthorizationGate
};

class SubmissionAuthorizationGate {
public:
    explicit SubmissionAuthorizationGate(std::uint64_t controller_lifetime,
                                         bool live_isolated = false);
    ~SubmissionAuthorizationGate();

    std::uint64_t controller_lifetime() const noexcept { return controller_lifetime_; }

    // Owner-loop lease maintenance. A material tip/authority change or
    // withdrawal increments the gate epoch, invalidating queued permits.
    void update_lease(const FreshChainState& chain, std::uint64_t now_ms,
                      bool authoritative);
    void revoke();
    void shutdown();

    // Worker-side checks (thread-safe).
    std::shared_ptr<SubmissionAttemptAuthorization> authorize_attempt(
        const Hash32& candidate_hash, std::uint64_t candidate_key,
        std::uint64_t generation, std::uint64_t transport_lifetime,
        std::uint64_t height, const Hash32& parent_hash,
        const UInt128& difficulty, std::uint64_t authority_generation,
        const ApprovedMockFixture* fixture, std::uint64_t deadline_ms,
        std::uint64_t now_ms);

    bool validate(const std::shared_ptr<SubmissionAttemptAuthorization>& attempt,
                  std::uint64_t now_ms, std::string* reason = nullptr) const noexcept;
    bool try_begin_transmission(
        const std::shared_ptr<SubmissionAttemptAuthorization>& attempt,
        std::uint64_t now_ms, std::string* reason = nullptr) noexcept;

    // Owner-side deadline/revocation classification.
    bool cancel_if_not_started(
        const std::shared_ptr<SubmissionAttemptAuthorization>& attempt) noexcept;
    bool is_transmission_started(
        const std::shared_ptr<SubmissionAttemptAuthorization>& attempt) const noexcept;
    void mark_finished(
        const std::shared_ptr<SubmissionAttemptAuthorization>& attempt) noexcept;
    std::uint64_t current_epoch() const noexcept;

private:
    mutable std::mutex mutex_;
    std::uint64_t controller_lifetime_ = 0;
    bool live_isolated_ = false;
    bool revoked_ = false;
    bool shutdown_ = false;
    bool lease_valid_ = false;
    Hash32 lease_parent_{};
    std::uint64_t lease_height_ = 0;
    UInt128 lease_difficulty_{};
    std::uint64_t lease_authority_generation_ = 0;
    std::uint64_t lease_deadline_ms_ = 0;
    std::uint64_t gate_epoch_ = 0;
};

// Opaque transmission permit. Private constructor; only
// BlockSubmissionController can issue one, and MockSubmissionTransport rejects
// write commands without a valid permit.
class SubmissionPermit {
public:
    SubmissionPermit(const SubmissionPermit&) = default;
    SubmissionPermit& operator=(const SubmissionPermit&) = default;
    SubmissionPermit(SubmissionPermit&&) noexcept = default;
    SubmissionPermit& operator=(SubmissionPermit&&) noexcept = default;

private:
    friend class BlockSubmissionController;
    friend class MockSubmissionTransport;
    SubmissionPermit(std::shared_ptr<SubmissionAuthorizationGate> gate,
                     std::shared_ptr<SubmissionAttemptAuthorization> attempt);
    std::shared_ptr<SubmissionAuthorizationGate> gate_;
    std::shared_ptr<SubmissionAttemptAuthorization> attempt_;
};

struct SubmissionRpcCommand {
    SubmissionRpcKind kind = SubmissionRpcKind::get_info;
    std::uint64_t session_id = 0;          // transport lifetime identity
    std::uint64_t controller_lifetime = 0; // controller lifetime identity
    std::uint64_t generation = 0;          // attempt/command generation
    std::string request_id;
    std::string block_hex;
    Hash32 block_hash{};
    Hash32 candidate_hash{};
    std::uint64_t height = 0;
    std::uint64_t candidate_key = 0;
    std::uint64_t stage = 0;
    std::optional<SubmissionPermit> permit; // required for submit_block
};

struct SubmissionRpcResult {
    std::uint64_t session_id = 0;
    std::uint64_t controller_lifetime = 0;
    std::uint64_t generation = 0;
    std::uint64_t candidate_key = 0;
    std::uint64_t stage = 0;
    SubmissionRpcKind kind = SubmissionRpcKind::get_info;
    Hash32 candidate_hash{};
    RpcError error = RpcError::none;
    std::string detail;
    std::int64_t rpc_error_code = 0;
    bool request_fully_sent = false;
    bool response_received = false;
    bool transmission_started = false;
    std::uint64_t request_bytes_sent = 0;
    std::uint64_t response_bytes = 0;
    std::uint64_t latency_ns = 0;

    SubmissionTransportOutcome submission_outcome =
        SubmissionTransportOutcome::not_submitted;
    std::string submit_status;
    bool untrusted = false;

    std::optional<GetInfoResult> info;
    std::optional<BlockHeaderResult> header;
};

// Deterministic classification of an official submitblock transport/response
// exchange. Only documented unambiguous rejection evidence may establish
// definite rejection; generic/unknown errors, unexpected statuses and
// duplicate/already-known responses are unknown outcomes requiring
// reconciliation, and positive-byte partial transmission failures are
// conservatively unknown.
SubmissionTransportOutcome classify_submit_block_exchange(
    const HttpTransportError transport_error, bool request_fully_sent,
    bool response_received, std::uint64_t request_bytes_sent,
    const RpcParseOutcome& parse_outcome, bool untrusted,
    std::string_view result_status) noexcept;

class MockSubmissionTransport {
public:
    explicit MockSubmissionTransport(MockSubmissionConfig config);
    ~MockSubmissionTransport();
    MockSubmissionTransport(const MockSubmissionTransport&) = delete;
    MockSubmissionTransport& operator=(const MockSubmissionTransport&) = delete;
    MockSubmissionTransport(MockSubmissionTransport&&) = delete;
    MockSubmissionTransport& operator=(MockSubmissionTransport&&) = delete;

    bool enqueue(const SubmissionRpcCommand& command, std::string& error);
    bool drain_results(std::vector<SubmissionRpcResult>& out);
    void request_stop() noexcept;
    std::uint64_t executed_requests() const noexcept;
    std::uint64_t dropped_results() const noexcept;
    std::uint64_t session_id() const noexcept { return session_id_; }
    // P1-A: invoked by the worker after it queues a result.
    void set_owner_wake(std::function<void()> notify) { wake_.set(std::move(notify)); }

private:
    void worker_loop();
    SubmissionRpcResult execute(const SubmissionRpcCommand& command);
    bool validate_submission_command(const SubmissionRpcCommand& command,
                                     std::string& error) const;
    std::uint64_t now_ms() const;

    MockSubmissionConfig config_;
    std::uint64_t session_id_ = 0;
    const ApprovedMockFixture* approved_fixture_ = nullptr;
    mutable std::mutex mutex_;
    std::condition_variable command_ready_;
    std::deque<SubmissionRpcCommand> commands_;
    std::deque<SubmissionRpcResult> results_;
    std::atomic<bool> stop_requested_{false};
    std::thread worker_;
    std::atomic<std::uint64_t> executed_requests_{0};
    std::atomic<std::uint64_t> dropped_results_{0};
    OwnerWakeHook wake_;
};

// ---------------------------------------------------------------------------
// Authoritative candidate ledger, submission lifecycle and reconciliation
// ---------------------------------------------------------------------------

struct BlockLifecycleLimits {
    std::size_t max_candidates = 64;
    std::size_t max_pending_submissions = 4;
    std::size_t max_unknown_outcomes = 16;
    std::size_t max_reconciliation_work = 64;
    std::size_t max_dedup_identities = 256;
    std::size_t max_serialized_block_bytes = 8 * 1024 * 1024;
    std::size_t max_evidence_records_per_candidate = 32;
    std::size_t max_saturated_candidate_evidence = 32;
    std::uint64_t reconciliation_interval_ms = 100;
    std::uint64_t reconciliation_plan_deadline_ms = 1500;
    std::uint64_t eligibility_retry_ms = 100;
    std::uint64_t submission_owner_deadline_ms = 1500;
    // R3 retention. The hot ledger holds at most effective_hot_capacity()
    // candidates (min(max_candidates, max_dedup_identities)). Mining pauses
    // dynamically once fewer than admission_reserve hot slots remain (so
    // shares for already-issued work can still be retained) and resumes when
    // archival frees room. Unresolved candidates are never archived.
    std::size_t admission_reserve = 2;
    // Resolved candidates (matured, orphaned, rejected, not sent) normally
    // leave the hot ledger after this hold time in their state. The hold is
    // soft: when the hot ledger reaches its soft limit, eligible terminal
    // candidates are archived immediately (still through the durable archive
    // transaction) before mining is paused for capacity.
    std::uint64_t archive_hold_ms = 60000;
    // Never-attempted candidates whose height is this many blocks behind the
    // authoritative chain are archived as abandoned_stale.
    std::uint64_t stale_candidate_depth = 16;
    // Archived summaries kept in memory for low-frequency re-reconciliation
    // (maturity is not finality). Durable history is unaffected. Protected
    // canonical confirmed-immature summaries are always retained, raising the
    // effective summary bound to at least their count.
    std::size_t max_archived_summaries = 64;
    std::uint64_t archived_reconcile_interval_ms = 5000;
    std::uint64_t archived_reconcile_window_blocks = 720;
    // Bound on durable writes held for retry while the persistence queue
    // applies backpressure; exceeding it is a critical persistence failure.
    std::size_t max_deferred_persistence_writes = 1024;
};

struct BlockLifecycleCumulativeMetrics {
    std::uint64_t candidates_discovered = 0;
    std::uint64_t candidates_verified = 0;
    std::uint64_t candidates_constructed = 0;
    std::uint64_t candidates_admitted = 0;
    std::uint64_t submission_attempts = 0;
    std::uint64_t submission_not_sent = 0;
    std::uint64_t daemon_accepted = 0;
    std::uint64_t daemon_rejected = 0;
    std::uint64_t unknown_outcomes = 0;
    std::uint64_t confirmed_blocks = 0;
    std::uint64_t matured_blocks = 0;
    std::uint64_t maturity_revocations = 0;
    std::uint64_t orphaned_blocks = 0;
    std::uint64_t restored_blocks = 0;
    std::uint64_t duplicate_candidates = 0;
    std::uint64_t alternative_proofs = 0;
    std::uint64_t eligibility_failures = 0;
    // Evaluations of a candidate's eligibility (diagnostic: distinguishes
    // re-evaluation activity from deduplicated failure episodes).
    std::uint64_t eligibility_evaluations = 0;
    std::uint64_t identity_conflicts = 0;
    std::uint64_t late_acknowledgements = 0;
    std::uint64_t out_of_order_results = 0;
    std::uint64_t reconciliation_queries = 0;
    std::uint64_t reconciliation_absences = 0;
    std::uint64_t reconciliation_timeouts = 0;
    std::uint64_t reconciliation_contradictions = 0;
    std::uint64_t reconciliation_errors = 0;
    std::uint64_t reconciliation_plan_timeouts = 0;
    std::uint64_t stale_reconciliation_observations = 0;
    std::uint64_t storage_saturation_rejections = 0;
    std::uint64_t dedup_capacity_rejections = 0;
    std::uint64_t pending_submission_rejections = 0;
    std::uint64_t unknown_outcome_capacity_rejections = 0;
    std::uint64_t reconciliation_capacity_rejections = 0;
    std::uint64_t shutdown_inflight_unknown = 0;
    std::uint64_t repeated_reconciliation_requests = 0;
    // R3 additions.
    std::uint64_t candidates_archived = 0;
    std::uint64_t durable_duplicates = 0;
    std::uint64_t durable_write_rejections = 0;
    std::uint64_t persistence_deferrals = 0;
    std::uint64_t intention_not_enqueued = 0;
    std::uint64_t intention_rejected = 0;
    std::uint64_t abandoned_after_intention = 0;
    std::uint64_t archived_reconciliations = 0;
    std::uint64_t archived_transitions = 0;
    std::uint64_t evidence_bound_refusals = 0;
    std::uint64_t admission_backpressure_pauses = 0;
};

struct BlockLifecycleCurrentMetrics {
    std::uint64_t discovered = 0;
    std::uint64_t verified = 0;
    std::uint64_t constructed = 0;
    std::uint64_t awaiting_eligibility = 0;
    std::uint64_t admitted = 0;
    std::uint64_t submission_pending = 0;
    std::uint64_t submission_attempted = 0;
    std::uint64_t submission_not_sent = 0;
    std::uint64_t daemon_accepted = 0;
    std::uint64_t daemon_rejected = 0;
    std::uint64_t unknown_outcome = 0;
    std::uint64_t confirmed = 0;
    std::uint64_t matured = 0;
    std::uint64_t orphaned = 0;
    std::uint64_t total_candidates = 0;
    std::uint64_t pending_reconciliation = 0;
    // Aggregate of every inconclusive reconciliation record (transient and
    // genuine); unchanged semantics for existing consumers.
    std::uint64_t unresolved_reconciliation_failures = 0;
    // Subset of the aggregate that is a genuine failure: contradictory chain
    // evidence or an internal reconcile-enqueue failure.
    std::uint64_t genuine_reconciliation_failures = 0;
    // MP-011A-R4D: unresolved hash absence and pending verified
    // canonical-replacement observations (hot and archived records).
    std::uint64_t unresolved_absence_reconciliation = 0;
    std::uint64_t pending_canonical_replacement = 0;
    // Live gauge: candidates currently blocked on an eligibility failure.
    std::uint64_t current_eligibility_failures = 0;
    // Subset of the gauge that is not a normal chain/authority deferral
    // (candidate integrity, fixture/configuration or same-parent difficulty
    // inconsistency). The remainder are pending deferrals.
    std::uint64_t genuine_eligibility_failures = 0;
    std::uint64_t pending_submissions = 0;
    std::uint64_t unknown_outcomes = 0;
    std::uint64_t reconciliation_work = 0;
    std::uint64_t dedup_identities = 0;
    std::uint64_t serialized_block_bytes = 0;
    std::uint64_t storage_saturated = 0;
    std::uint64_t mining_paused = 0;
    std::uint64_t persistence_failed = 0;
    // R3 additions.
    std::uint64_t hot_capacity = 0;
    std::uint64_t archived_summaries = 0;
    std::uint64_t deferred_persistence_writes = 0;
    std::uint64_t persistence_backpressure = 0;
    std::uint64_t abandoned_after_intention = 0;
    // MP-011A-R2: archived lifecycle counts across all retained archived rows.
    // Archived confirmed-immature rows are protected and never in the hot
    // current.confirmed gauge.
    std::uint64_t archived_total = 0;
    std::uint64_t archived_confirmed = 0;
    std::uint64_t archived_matured = 0;
    std::uint64_t archived_orphaned = 0;
    std::uint64_t archived_rejected = 0;
    std::uint64_t archived_not_sent = 0;
    std::uint64_t archived_abandoned_stale = 0;
};

// Authoritative operator-facing model. Cumulative counters are event counters;
// current_* values are live block-state/storage gauges. Always labeled mock.
struct BlockLifecycleMetrics {
    bool mock = true;
    bool mainnet = false;
    BlockLifecycleCumulativeMetrics cumulative{};
    BlockLifecycleCurrentMetrics current{};
};

std::string format_block_lifecycle_metrics(const BlockLifecycleMetrics& metrics);

struct SaturatedCandidateEvidence {
    std::uint64_t sequence = 0;
    std::uint64_t observed_ms = 0;
    Hash32 canonical_block_hash{};
    Hash32 pow_hash{};
    std::uint64_t height = 0;
    Hash32 previous_hash{};
    std::string template_id;
    std::string reason;
};

struct CandidateSnapshot {
    std::uint64_t admission_sequence = 0;
    Hash32 block_hash{};
    Hash32 pow_hash{};
    Hash32 cycle_digest{};
    std::uint64_t height = 0;
    std::uint64_t admitted_wall_ms = 0; // wall clock when admitted; 0 = unknown
    Hash32 previous_hash{};
    std::string template_id;
    std::uint64_t nonce8 = 0;
    std::uint32_t search_nonce = 0;
    SessionId session{};
    std::uint64_t job_generation = 0;
    std::uint64_t miner_tx_unlock_time = 0;
    BlockState state = BlockState::discovered;
    std::uint64_t submission_attempts = 0;
    std::uint64_t confirmations = 0;
    std::uint64_t chain_height = 0;
    bool canonical = false;
    bool matured = false;
    bool eligibility_failed = false;
    std::string last_eligibility_failure;
    ReconciliationObservation last_observation = ReconciliationObservation::none;
    std::vector<SubmissionAttemptEvidence> attempts;
    std::vector<ChainTransitionEvidence> evidence;
    std::uint64_t evidence_dropped = 0;
};

enum class CandidateLedgerStatus : std::uint8_t {
    admitted,
    duplicate,
    // MP-008D1: a second valid proof for the same canonical block identity
    // (same block/template/parent/nonce8 metadata; different search nonce or
    // Cuckaroo proof). The first admitted candidate remains authoritative.
    alternative_proof,
    identity_conflict,
    invalid_receipt,
    capacity_saturated,
    dedup_capacity_saturated,
    serialized_bytes_saturated,
    missing_transport_isolation,
};

std::string_view describe(CandidateLedgerStatus status) noexcept;

struct CandidateLedgerResult {
    CandidateLedgerStatus status = CandidateLedgerStatus::invalid_receipt;
    std::uint64_t admission_sequence = 0;
    std::string error;
};

using SubmissionCommandSink = std::function<bool(const SubmissionRpcCommand&, std::string&)>;
using BlockLifecycleLogSink = std::function<void(const std::string& event,
                                                 const std::string& fields)>;
struct PersistenceCommand; // persistence.hpp

// MP-006-R3 controller persistence boundary. The controller builds every
// durable command itself and submits it through `submit`; `submit` returns
// false when the command was NOT enqueued (explicit backpressure or critical
// failure). Classified completions arrive on the owner loop. A durable write
// the controller depends on is never dropped: when it cannot be enqueued it
// is held in a bounded, ordered deferral queue and retried, and mining is
// paused while anything is deferred.
struct BlockPersistenceHooks {
    std::function<bool(PersistenceCommand&&)> submit;
    std::function<PersistenceCapacity()> capacity;
    std::function<bool()> healthy;
    bool configured() const noexcept { return static_cast<bool>(submit); }
};

// Critical-slot tiers: an operation is started only when at least this many
// critical persistence slots are free, so the operations that resolve
// existing work (outcomes) always find room before new work is admitted.
inline constexpr std::size_t persistence_tier_outcome = 1;
inline constexpr std::size_t persistence_tier_intention = 2;
inline constexpr std::size_t persistence_tier_saturation = 2;
inline constexpr std::size_t persistence_tier_admission = 3;

struct ArchivedCandidateSnapshot {
    std::uint64_t admission_sequence = 0;
    Hash32 block_hash{};
    std::uint64_t height = 0;
    std::uint64_t admitted_wall_ms = 0; // wall clock when admitted; 0 = unknown
    Hash32 previous_hash{};
    std::uint64_t miner_tx_unlock_time = 0;
    BlockState state = BlockState::discovered;
    std::uint64_t confirmations = 0;
    std::uint64_t chain_height = 0;
    bool canonical = false;
    bool matured = false;
    bool had_intention = false;
    std::uint64_t evidence_count = 0;
    std::string archive_reason;
    ReconciliationObservation last_observation = ReconciliationObservation::none;
    InconclusiveCause inconclusive_cause = InconclusiveCause::unclassified;
};

class BlockSubmissionController {
public:
    BlockSubmissionController(const JobRegistry& registry,
                              BlockLifecycleLimits limits,
                              bool submission_enabled,
                              SubmissionCommandSink command_sink,
                              BlockLifecycleLogSink log_sink = {},
                              std::uint64_t transport_lifetime_id = 0,
                              std::string selected_fixture_hash_hex = {},
                              BlockPersistenceHooks persistence = {},
                              std::function<std::uint64_t()> owner_clock = {},
                              bool live_isolated_submission = false,
                              std::string expected_nettype = {},
                              std::function<std::uint64_t()> owner_wall_clock = {},
                              bool isolated_single_node = false);
    ~BlockSubmissionController();
    BlockSubmissionController(const BlockSubmissionController&) = delete;
    BlockSubmissionController& operator=(const BlockSubmissionController&) = delete;

    CandidateLedgerResult admit_candidate(
        const VerificationReceipt& receipt,
        const CandidateBlockResult& constructed,
        const FreshChainState& chain,
        std::uint64_t now_ms,
        const std::optional<Hash32>& expected_block_hash);

    void on_result(const SubmissionRpcResult& result, std::uint64_t now_ms);
    // Owner-side authority update/revocation API. Linearized against
    // SubmissionAuthorizationGate::try_begin_transmission through the shared
    // gate mutex; performs no RPC I/O and schedules no work.
    void apply_owner_authority(const FreshChainState& chain,
                               std::uint64_t now_ms, bool authoritative);
    void tick(std::uint64_t now_ms, const FreshChainState& chain,
              bool allow_submission = true);
    void begin_shutdown(std::uint64_t now_ms);

    // Restore controller state from sealed, validated recovery data. Allowed
    // exactly once, on a freshly constructed controller with no candidates;
    // returns false (and fails closed) otherwise or when the data is not ok.
    // Never fabricates receipts, never restores permits, never replaces the
    // authorization gate and never clears a latched persistence failure.
    // Candidates with a durable intention but no finalized outcome become
    // unknown_outcome (never retransmitted); candidates without an intention
    // re-enter normal eligibility.
    bool restore_from_recovery(const RecoveryData& recovery, std::uint64_t now_ms);

    BlockLifecycleMetrics metrics() const;
    std::vector<CandidateSnapshot> snapshots() const;
    std::vector<ArchivedCandidateSnapshot> archived_snapshots() const;
    std::size_t deferred_persistence_writes() const noexcept { return deferred_.size(); }
    std::vector<SaturatedCandidateEvidence> saturation_evidence() const;
    std::vector<std::shared_ptr<const TemplateSnapshot>> retained_template_refs() const;
    // Owner-loop incremental accounting hook for candidate original-template
    // references retained in the hot candidate ledger.
    void set_template_retention_observer(TemplateRetentionObserver observer) {
        template_observer_ = std::move(observer);
    }
    // Earliest controller deadline (pending submission/reconciliation
    // deadlines, eligibility and reconciliation schedules, archive hold).
    // MP-007B P1-A: no longer capped at now+20 ms; returns UINT64_MAX when
    // nothing is time-driven (the server applies its own idle backstop).
    std::uint64_t next_wake_ms(std::uint64_t now_ms) const;
    bool storage_saturated() const noexcept { return storage_saturated_; }
    bool mining_paused() const noexcept { return mining_paused_; }
    bool persistence_failed() const noexcept { return persistence_failed_; }
    const std::string& persistence_failure_reason() const noexcept {
        return persistence_failure_reason_;
    }
    // Why mining is currently paused (empty when not paused). The pause is
    // dynamic: it clears when the condition clears, except persistence
    // failure, which is latched for the process lifetime.
    const std::string& pause_reason() const noexcept { return pause_reason_; }

    // Critical persistence failure integration (MP-006 Stage F): revoke unsafe
    // queued submission permits, block new transmission authorization and
    // pause mining. Idempotent; already committed records are preserved.
    void on_persistence_failure(const std::string& reason, std::uint64_t now_ms);
    // Thread-safe immediate authority revocation invoked from the persistence
    // worker on critical storage failure. Owner-loop state is finalized by
    // on_persistence_failure()/tick().
    void on_persistence_failure_threadsafe(const std::string& reason) noexcept;
    std::uint64_t controller_lifetime() const noexcept {
        return controller_lifetime_;
    }

    // Generate a new transport session ID (for controller/transport lifetime)
    static std::uint64_t generate_transport_session_id() noexcept;

private:
#if defined(MP_TEST_HOOKS)
    friend struct test_support::ControllerProbe;
#endif
    struct PendingCommand {
        SubmissionRpcKind kind = SubmissionRpcKind::get_info;
        std::uint64_t generation = 0;
        std::uint64_t candidate_key = 0;
        std::uint64_t stage = 0;
        std::uint64_t started_ms = 0;
        std::uint64_t deadline_ms = 0;
        Hash32 candidate_hash{};
        std::shared_ptr<SubmissionAttemptAuthorization> attempt;
    };
    struct ReconcilePlan {
        bool active = false;
        bool archived = false; // target is an archived summary (by sequence)
        std::uint64_t candidate_key = 0;
        std::uint64_t stage = 0; // 0=info, 1=hash, 2=height, 3=final info
        std::uint64_t started_ms = 0;
        std::uint64_t deadline_ms = 0;
        Hash32 candidate_hash{};
        std::uint64_t candidate_height = 0;
        std::uint64_t chain_height = 0;
        Hash32 top_hash{};
        UInt128 next_difficulty{};
        std::string nettype;
        bool header_found = false;
        bool header_orphan = false;
        std::uint64_t header_height = 0;
        std::uint64_t header_depth = 0;
        Hash32 header_hash{};
        bool height_hash_matches = false;
        bool observation_ready = false;
        bool observation_canonical = false;
        bool observation_orphan = false;
        bool observation_absent = false;
        bool replacement_probe = false;
        bool observation_replacement = false;
        Hash32 replacement_hash{};
    };
    struct EligibilityContext {
        bool tip_known = false;
        bool tip_authorized = false;
        bool synchronized = false;
        bool authoritative = false;
        std::uint64_t tip_height = 0;
        Hash32 top_hash{};
        UInt128 next_difficulty{};
        std::uint64_t authority_generation = 0;
        // Deliberately excludes daemon status generations and rolling
        // authority deadlines: an unchanged-tip refresh cannot alter
        // eligibility, and expiry is captured by `authoritative`.
        bool operator==(const EligibilityContext&) const noexcept = default;
    };
    struct ManagedCandidate {
        std::shared_ptr<const AdmittedCandidate> candidate;
        std::uint64_t key = 0;
        BlockLifecycle lifecycle;
        std::uint64_t admitted_ms = 0;
        std::uint64_t admitted_wall_ms = 0;
        std::uint64_t next_eligibility_ms = 0;
        std::uint64_t next_reconcile_ms = 0;
        bool eligibility_failed = false;
        std::string last_eligibility_failure;
        EligibilityContext eligibility_context{};
        bool eligibility_context_valid = false;
        std::uint64_t confirmations = 0;
        std::uint64_t chain_height = 0;
        bool canonical = false;
        bool matured = false;
        ReconciliationObservation last_observation =
            ReconciliationObservation::none;
        InconclusiveCause inconclusive_cause = InconclusiveCause::unclassified;
        std::vector<SubmissionAttemptEvidence> attempts;
        std::vector<ChainTransitionEvidence> evidence;
        std::uint64_t evidence_dropped = 0;
        std::uint64_t last_attempt_generation = 0;
        // R3: wall-independent monotonic start of the current attempt (this
        // controller's clock domain); never the admission time.
        std::uint64_t attempt_started_ms = 0;
        std::uint64_t state_entered_ms = 0;
        bool durable_admitted = false;  // admission committed (or no persistence)
        bool has_intention = false;     // durable intention committed
        bool archive_in_flight = false;
        bool abandoned_after_intention = false;
        std::uint64_t durable_evidence_count = 0;
        bool evidence_bound_reached = false;
        // MP-011A-R4D: in-memory verified canonical-replacement hysteresis.
        // Restart resets the streak by construction (never persisted).
        std::uint32_t replacement_streak = 0;
        Hash32 replacement_hash{};
        bool replacement_transition_in_flight = false;
    };
    struct ArchivedRecord {
        ArchivedCandidateSnapshot snapshot;
        std::uint64_t next_reconcile_ms = 0;
        bool transition_in_flight = false;
        std::uint32_t replacement_streak = 0;
        Hash32 replacement_hash{};
    };

    ManagedCandidate* find_by_key(std::uint64_t key);
    const ManagedCandidate* find_by_key(std::uint64_t key) const;
    void note_candidate_template_retained(const ManagedCandidate& record) const;
    void note_candidate_template_released(const ManagedCandidate& record) const;
    ManagedCandidate* find_by_hash(const Hash32& hash);
    std::uint64_t current_unknown_count() const;
    std::uint64_t current_pending_submission_count() const;
    std::uint64_t current_reconciliation_demand() const;
    bool can_schedule_submission(std::uint64_t now_ms,
                                 const FreshChainState& chain,
                                 std::uint64_t& key, std::string& reason);
    bool schedule_submission(const FreshChainState& chain, std::uint64_t now_ms);
    bool schedule_reconciliation(std::uint64_t now_ms);
    bool reconciliation_due(std::uint64_t now_ms) const;
    bool submission_work_due(std::uint64_t now_ms,
                             const FreshChainState& chain) const;
    EligibilityContext eligibility_context_for(const FreshChainState& chain,
                                              std::uint64_t now_ms) const noexcept;
    bool eligibility_retry_due(const ManagedCandidate& record, std::uint64_t now_ms,
                               const FreshChainState& chain) const noexcept;
    void expire_pending(std::uint64_t now_ms);
    void note_reconcile_timeout(std::uint64_t now_ms);
    void handle_submission_result(const SubmissionRpcResult& result,
                                  std::uint64_t now_ms,
                                  std::uint64_t candidate_key,
                                  std::shared_ptr<SubmissionAttemptAuthorization> attempt,
                                  bool late);
    void handle_reconciliation_result(const SubmissionRpcResult& result,
                                      std::uint64_t now_ms);
    void handle_attempt_cancellation(ManagedCandidate& record,
                                     const SubmissionAttemptEvidence& evidence,
                                     std::uint64_t now_ms);
    void record_saturated_candidate(const AdmittedCandidate& candidate,
                                    std::uint64_t now_ms, std::string reason);
    void add_evidence(ManagedCandidate& record, const ChainTransitionEvidence& evidence);
    void note_log(const std::string& event, const std::string& fields) const;
    void refresh_saturation();
    bool has_reclaimable_terminal_candidate(std::uint64_t now_ms) const;
    void latch_storage_saturation(const std::string& reason, std::uint64_t now_ms);
    // Durable write plumbing.
    bool persistence_configured() const noexcept { return persistence_.configured(); }
    bool persist(PersistenceCommand&& command, std::uint64_t now_ms);
    bool persist_now(PersistenceCommand&& command);
    void drain_deferred(std::uint64_t now_ms);
    std::size_t free_critical_slots() const;
    bool persistence_admission_room(std::string& reason) const;
    void handle_write_failure(const PersistenceWriteResult& result,
                              const std::string& operation, std::uint64_t now_ms);
    void finalize_admission(std::uint64_t key, std::uint64_t now_ms);
    void persist_lifecycle(const ManagedCandidate& record,
                           std::optional<BlockState> expected_state,
                           std::uint64_t now_ms);
    // Retention.
    std::size_t effective_hot_capacity() const noexcept;
    std::size_t hot_soft_limit() const noexcept;
    void run_retention(std::uint64_t now_ms);
    const char* archive_reason_for(const ManagedCandidate& record,
                                   std::uint64_t now_ms,
                                   bool allow_early = false) const;
    void complete_archive(std::uint64_t key, const std::string& reason,
                          std::uint64_t now_ms,
                          const std::vector<std::uint64_t>& pruned_sequences = {});
    void trim_archived_summaries();
    void forget_archived(std::uint64_t sequence);
    void note_archive_capacity_refusal(std::uint64_t now_ms);
    void reset_archive_capacity_backoff();
    void remember_archived_identity(const Hash32& hash);
    ArchivedRecord* find_archived(std::uint64_t sequence);
    void apply_archived_observation(ArchivedRecord& archived, std::uint64_t now_ms,
                                    std::uint64_t chain_height, const Hash32& top_hash,
                                    bool canonical, bool orphan_status,
                                    std::uint64_t depth,
                                    ReconciliationObservation observation,
                                    const Hash32& replacement_hash = {});
    void reset_replacement_pending(ManagedCandidate* record, ArchivedRecord* archived);
    void reset_all_replacement_pending();
    void handle_canonical_replacement(ManagedCandidate* record, ArchivedRecord* archived,
                                      std::uint64_t now_ms, std::uint64_t chain_height,
                                      const Hash32& top_hash,
                                      const Hash32& candidate_hash,
                                      std::uint64_t candidate_height,
                                      const Hash32& replacement_hash,
                                      std::uint64_t replacement_depth);
    void commit_hot_canonical_replacement(ManagedCandidate& record, BlockState before,
                                          std::uint64_t now_ms, std::uint64_t chain_height,
                                          const Hash32& top_hash,
                                          const Hash32& candidate_hash,
                                          std::uint64_t candidate_height,
                                          const Hash32& replacement_hash,
                                          std::uint64_t replacement_depth);
    bool current_eligibility_ok(const ManagedCandidate& record,
                                std::uint64_t now_ms,
                                std::string& reason) const;
    bool storage_healthy() const;
    std::uint64_t current_owner_now_ms() const;
    std::uint64_t current_owner_wall_ms() const;
    std::uint64_t next_generation();
    std::uint64_t next_key();
    bool apply_event(ManagedCandidate& record, BlockEvent event);
    void apply_chain_observation(ManagedCandidate& record, std::uint64_t now_ms,
                                 std::uint64_t chain_height, const Hash32& top_hash,
                                 bool canonical, bool orphan_status,
                                 std::uint64_t header_height, const Hash32& header_hash,
                                 std::uint64_t depth, bool matured_condition,
                                 ReconciliationObservation observation);
    bool attempt_already_finalized(const ManagedCandidate& record,
                                   const SubmissionRpcResult& result) const;
    void note_chain_stale(const SubmissionRpcResult& result, std::uint64_t now_ms);
    bool reconciliation_prerequisite_available(std::uint64_t now_ms) const noexcept;
    void note_reconciliation_diagnostic(const Hash32& candidate_hash,
                                        const char* reason,
                                        bool shared_prerequisite);
    void clear_reconciliation_diagnostics();

    const JobRegistry* registry_;
    CandidateAdmissionGate gate_;
    BlockLifecycleLimits limits_;
    bool submission_enabled_;
    SubmissionCommandSink command_sink_;
    BlockLifecycleLogSink log_sink_;
    std::string selected_fixture_hash_hex_;
    const ApprovedMockFixture* selected_fixture_ = nullptr;
    bool live_isolated_submission_ = false;
    bool isolated_single_node_ = false;
    std::string expected_nettype_;
    std::uint64_t controller_lifetime_ = 0;
    std::uint64_t transport_lifetime_id_ = 0;
    std::shared_ptr<SubmissionAuthorizationGate> authorization_gate_;
    std::uint64_t generation_counter_ = 0;
    std::uint64_t candidate_key_counter_ = 0;

    BlockPersistenceHooks persistence_;
    std::function<std::uint64_t()> owner_clock_;
    std::function<std::uint64_t()> owner_wall_clock_;
    // Ordered deferral queue for durable writes that could not be enqueued.
    // Each entry retries one command (copy-on-retry); bounded, see persist().
    std::deque<std::function<bool()>> deferred_;
    std::vector<ArchivedRecord> archived_;
    std::deque<Hash32> archived_identity_order_;
    std::map<Hash32, std::uint64_t> archived_identities_;
    // Lightweight lifecycle state for every retained archived row (including
    // rows outside the reconciliation-summary budget), keyed by admission
    // sequence. Pruned sequences are removed via forget_archived().
    std::map<std::uint64_t, BlockState> archived_states_;
    bool restored_ = false;
    std::uint64_t retention_retry_after_ms_ = 0;
    bool archive_backoff_active_ = false;
    std::uint64_t archive_backoff_delay_ms_ = 0;
    bool saturation_latch_pending_ = false;
    std::string saturation_latch_reason_;
    bool saturation_latch_in_flight_ = false;
    bool persistence_backpressure_ = false;
    std::string pause_reason_;
    std::size_t largest_block_bytes_ = 0;

    std::vector<ManagedCandidate> candidates_;
    TemplateRetentionObserver template_observer_;
    std::map<Hash32, std::uint64_t> dedup_index_;
    std::map<std::uint64_t, std::uint64_t> attempt_generation_index_;
    std::optional<PendingCommand> pending_;
    ReconcilePlan reconcile_;
    std::uint64_t reconciliation_prerequisite_retry_after_ms_ = 0;
    std::set<std::string> reconciliation_diagnostic_keys_;
    std::uint64_t last_scheduled_kind_ = 0;
    bool storage_saturated_ = false;
    bool mining_paused_ = false;
    bool persistence_failed_ = false;
    std::string persistence_failure_reason_;
    bool suppress_lifecycle_persistence_ = false;
    std::atomic<bool> async_storage_failure_{false};
    mutable std::mutex async_failure_mutex_;
    std::string async_failure_reason_;
    FreshChainState latest_chain_{};
    bool latest_chain_set_ = false;
    bool latest_authority_ = false;
    std::uint64_t owner_now_ms_ = 0;
    std::uint64_t intention_token_counter_ = 0;
    struct IntentionInFlight {
        std::uint64_t generation = 0;
        std::uint64_t token = 0;
        Hash32 candidate_hash{};
    };
    std::map<std::uint64_t, IntentionInFlight> intention_in_flight_;
    bool shutdown_ = false;
    std::vector<SaturatedCandidateEvidence> saturation_evidence_;
    std::uint64_t saturation_evidence_dropped_ = 0;
    BlockLifecycleCumulativeMetrics cumulative_{};
};

} // namespace tst::micropool
