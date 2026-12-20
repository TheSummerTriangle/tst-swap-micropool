// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Swap MicroPool contributors
#pragma once

#include "tst/micropool/block_template.hpp"
#include "tst/micropool/integer.hpp"
#include "tst/micropool/limits.hpp"
#include "tst/micropool/types.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>

namespace tst::micropool {

// Truly immutable template snapshot shared by jobs derived from one template.
// Callers build a mutable Spec, freeze it into a deep-copied const object, and
// pass only shared_ptr<const TemplateSnapshot>. freeze always copies dynamic
// storage from a const Spec& even when called with an rvalue, so retained
// source spans/pointers do not alias the immutable snapshot. The private
// constructor and const members prevent late mutation through mutable aliases.
class TemplateSnapshot {
public:
    struct Spec {
        std::string template_id;
        std::uint64_t height = 0;
        Hash32 previous_hash{};
        UInt128 network_difficulty{};
        Bytes pre_pow_prefix;
        // Optional full parsed template binding required for block construction.
        std::optional<ParsedBlockTemplate> full_template;
    };

    static std::shared_ptr<const TemplateSnapshot> freeze(const Spec& spec);

    const std::string& template_id() const noexcept { return template_id_; }
    // Exact digest of every immutable field compared by same_content(). Used
    // to bind bridge work leases to the exact template content they authorize.
    const Hash32& content_digest() const noexcept { return content_digest_; }
    std::uint64_t height() const noexcept { return height_; }
    const Hash32& previous_hash() const noexcept { return previous_hash_; }
    const UInt128& network_difficulty() const noexcept { return network_difficulty_; }
    const Bytes& pre_pow_prefix() const noexcept { return pre_pow_prefix_; }
    const std::string& pre_pow_prefix_hex() const noexcept { return pre_pow_prefix_hex_; }
    const std::string& job_fields_prefix() const noexcept { return job_fields_prefix_; }
    // True only when this immutable snapshot passed all admission/validation
    // checks at freeze/admission time. Immutability means this result can be
    // shared across jobs without reparsing the full template per issuance.
    bool validated() const noexcept { return validated_; }
    bool has_full_template() const noexcept { return full_template_.has_value(); }
    const ParsedBlockTemplate* full_template() const noexcept {
        return full_template_ ? &*full_template_ : nullptr;
    }
    // Approximate retained heap/object bytes owned by this immutable snapshot.
    // Used for bounded aggregate template memory accounting; unique snapshots
    // are counted once across all holders by the server owner.
    std::size_t retained_bytes() const noexcept;
    // Exact content/identity equality including template_id and full template.
    bool same_content(const TemplateSnapshot& other) const noexcept;

    TemplateSnapshot(const TemplateSnapshot&) = delete;
    TemplateSnapshot& operator=(const TemplateSnapshot&) = delete;

private:
    explicit TemplateSnapshot(const Spec& spec);

    const std::string template_id_;
    const Hash32 content_digest_;
    const std::uint64_t height_;
    const Hash32 previous_hash_;
    const UInt128 network_difficulty_;
    const Bytes pre_pow_prefix_;
    const std::string pre_pow_prefix_hex_;
    const std::string job_fields_prefix_;
    const std::optional<ParsedBlockTemplate> full_template_;
    const bool validated_;
};

// Synchronous owner-loop notification when a holder acquires (`retained ==
// true`) or releases (`retained == false`) a retained reference to an
// immutable snapshot. The raw pointer is valid for the duration of the call.
using TemplateRetentionObserver =
    std::function<void(const TemplateSnapshot* snapshot, bool retained)>;

struct TemplateAdmissionResult {
    TemplateError error = TemplateError::none;
    std::shared_ptr<const TemplateSnapshot> snapshot;

    explicit operator bool() const noexcept {
        return error == TemplateError::none && snapshot != nullptr;
    }
};

// Bounded template admission: parses the full serialized template, validates
// the daemon hashing blob, transaction tree root, transaction count, metadata
// and exact pre_pow prefix, then deep-freezes the immutable snapshot.
TemplateAdmissionResult admit_block_template(
    std::string template_id, std::span<const std::uint8_t> block_template_blob,
    std::span<const std::uint8_t> block_hashing_blob,
    const TemplateMetadata& metadata);

// Hard advertised-difficulty gate: share_difficulty is clamped to the exact
// network difficulty so a miner cannot locally discard a legitimate
// network-target proof by filtering against a harder advertised share target.
UInt128 clamp_advertised_share_difficulty(const UInt128& requested,
                                          const UInt128& network_difficulty) noexcept;

enum class JobState {
    active,
    superseded_same_height,
    superseded_height_advanced,
    orphaned_reorg,
    expired,
    replay_saturated,
    session_closed,
};

struct Job {
    std::uint64_t generation = 0;
    WireId wire_id;
    WorkerIdentity owner;
    std::shared_ptr<const TemplateSnapshot> template_ref;
    Bytes pre_pow;
    std::uint64_t nonce8 = 0;
    UInt128 share_difficulty{};
    UInt128 network_difficulty{};
    std::uint64_t height = 0;
    Hash32 previous_hash{};
    std::uint64_t issued_unix_ms = 0;
    // MP-008D1: monotonic issuance time in the server owner clock domain.
    // Used to cap timestamp-refresh predecessor credit by the original job TTL
    // without extending its lifetime. 0 means not supplied (offline caller).
    std::uint64_t issued_monotonic_ms = 0;
    JobState state = JobState::active;
};

std::array<std::uint8_t, nonce8_bytes> encode_nonce8_le(std::uint64_t value) noexcept;
std::uint64_t decode_nonce8_le(const std::array<std::uint8_t, nonce8_bytes>& bytes) noexcept;

// Disjoint 8-byte nonce allocation. A value is (epoch << 32) | sequence,
// encoded little-endian into the version-11 hashing blob. Within one epoch
// every allocation is unique and the 32-bit sequence never wraps. Callers
// persisting allocation state must supply a new epoch after a process restart.
// Allocation state is unique-owner and cannot be copied or moved.
class Nonce8Allocator {
public:
    explicit Nonce8Allocator(std::uint32_t epoch, std::uint32_t first_sequence = 1) noexcept;
    Nonce8Allocator(const Nonce8Allocator&) = delete;
    Nonce8Allocator& operator=(const Nonce8Allocator&) = delete;
    Nonce8Allocator(Nonce8Allocator&&) = delete;
    Nonce8Allocator& operator=(Nonce8Allocator&&) = delete;

    std::optional<std::uint64_t> allocate() noexcept;
    std::uint32_t epoch() const noexcept { return epoch_; }
    std::optional<std::uint32_t> next_sequence() const noexcept;
    std::uint64_t allocated() const noexcept { return allocated_; }

private:
    std::uint32_t epoch_ = 0;
    std::uint64_t next_ = 0;
    std::uint64_t allocated_ = 0;
};

struct JobRegistryConfig {
    std::size_t max_history = 256;
    std::size_t max_sessions = 1024;
    std::uint64_t job_ttl_ms = 0;
    // Maximum distinct proof identities retained per eligible active job.
    // Entries are never evicted while the job is eligible; saturation retires
    // the job fail-closed so no old work can be credited later.
    std::size_t max_replay_entries_per_job = 4096;
    // MP-008D1: after a timestamp-only template refresh supersedes the
    // session's active job, keep exactly that immediately preceding job
    // creditable for at most this many monotonic milliseconds. 0 disables the
    // predecessor grace (legacy stale-everything behaviour).
    std::uint64_t timestamp_refresh_grace_ms = 0;
    // Optional original-job TTL cap for predecessor credit. When >0 and the
    // predecessor has a monotonic issuance time, predecessor credit ends no
    // later than issued_monotonic_ms + predecessor_job_ttl_ms as well.
    std::uint64_t predecessor_job_ttl_ms = 0;
    // Optional diagnostic/exhaustion-test starting values for monotonic
    // counters. Defaults preserve normal behavior. Persistent restart epochs
    // remain an MP-006 gate; these are not restart recovery.
    std::uint64_t initial_session_counter = 0;
    std::uint64_t initial_generation_counter = 0;
    std::uint64_t initial_wire_counter = 0;
};

enum class SessionOpenStatus {
    opened,
    invalid_login,
    session_limit,
    session_id_exhausted,
};

struct SessionOpenResult {
    SessionOpenStatus status = SessionOpenStatus::invalid_login;
    SessionId session{};
};

// The registry is the server authority for session and wire job identities.
// Callers choose only the worker login, template, share difficulty and
// issuance timestamp; wire identity is generated monotonically per registry.
struct IssueJobRequest {
    SessionId session{};
    std::shared_ptr<const TemplateSnapshot> template_ref;
    UInt128 share_difficulty{};
    std::uint64_t issued_unix_ms = 0;
    // MP-008D1: owner monotonic issuance time; used only to bound optional
    // timestamp-refresh predecessor credit. 0 when caller supplies no clock.
    std::uint64_t issued_monotonic_ms = 0;
};

enum class IssueStatus {
    issued,
    duplicate_active,
    nonce_exhausted,
    invalid_request,
    session_inactive,
    generation_exhausted,
    wire_id_exhausted,
};

struct IssueResult {
    IssueStatus status = IssueStatus::invalid_request;
    std::uint64_t generation = 0;
    std::shared_ptr<const Job> job;
};

struct SubmissionRequest {
    SessionId session{};
    WireId wire_id;
    std::uint64_t height = 0;
    std::uint32_t nonce = 0;
    ProofEdges proof{};
};

enum class SubmissionDisposition {
    reserved,
    // MP-008D1: reserved on the session's immediately preceding
    // timestamp-equivalent job during its bounded grace; ordinary share credit
    // is allowed only while the successor job/template remains active and its
    // parent remains current.
    reserved_timestamp_predecessor,
    duplicate,
    stale_superseded_same_height,
    stale_height_advanced,
    stale_reorg,
    stale_expired,
    stale_replay_saturated,
    stale_session_closed,
    job_id_mismatch,
    height_mismatch,
    unknown_job,
    unknown_session,
};

struct SubmissionResolution {
    SubmissionDisposition disposition = SubmissionDisposition::unknown_session;
    std::optional<std::uint64_t> generation;
    std::shared_ptr<const Job> job;
};

enum class SubmissionVerdict {
    accepted,
    rejected,
};

enum class SettleStatus {
    recorded,
    unknown_reservation,
    already_settled,
    job_not_active,
    foreign_registry,
    not_reserved_for_credit,
};

// Opaque non-reusable registry-instance lifetime authority. Each JobRegistry
// creates and owns one private marker; VerificationReceipt retains the marker
// (shared ownership, no back-reference to the registry and no reference
// cycle). Marker identity is therefore not reusable while any receipt retains
// it, even if a destroyed registry's address is reused by a new instance.
class RegistryAuthority {
public:
    RegistryAuthority(const RegistryAuthority&) = delete;
    RegistryAuthority& operator=(const RegistryAuthority&) = delete;
    RegistryAuthority(RegistryAuthority&&) = delete;
    RegistryAuthority& operator=(RegistryAuthority&&) = delete;
    ~RegistryAuthority() = default;

private:
    friend class JobRegistry;
    RegistryAuthority() = default;
};

class VerificationReceipt;
struct CandidateBlockResult;

// Single-owner, serialized execution contract: all registry methods and
// allocator use run on one owner event loop/thread. Future asynchronous
// verification returns results to that owner for settlement; it must not
// mutate registry or job state concurrently. Outstanding verification
// receipts retain an opaque authority marker (not the registry) and must be
// bounded by the future asynchronous verification queue/lifecycle.
//
// settle_submission is a trusted low-level primitive on this single-owner
// registry and is NOT a network-facing or production accounting authorization
// entry point. Protocol handlers and verification pipelines must settle
// through the authoritative receipt boundary (settle_verification_receipt).
class JobRegistry {
public:
    JobRegistry(Nonce8Allocator& allocator, JobRegistryConfig config = {});
    JobRegistry(const JobRegistry&) = delete;
    JobRegistry& operator=(const JobRegistry&) = delete;
    JobRegistry(JobRegistry&&) = delete;
    JobRegistry& operator=(JobRegistry&&) = delete;

    SessionOpenResult open_session(std::string login);

    IssueResult issue(IssueJobRequest request);

    std::shared_ptr<const Job> active_job(SessionId session) const;
    std::shared_ptr<const Job> find_job(std::uint64_t generation) const;
    // Unique immutable template snapshots retained by live/retired jobs.
    std::vector<std::shared_ptr<const TemplateSnapshot>> retained_templates() const;
    // Owner-loop incremental accounting hook; invoked when a job acquires or
    // releases its template reference in the retained jobs_ map.
    void set_template_retention_observer(TemplateRetentionObserver observer) {
        template_observer_ = std::move(observer);
    }
    std::shared_ptr<const Job> find_job(SessionId session, const WireId& wire_id) const;

    bool end_session(SessionId session);
    std::size_t mark_reorg(std::uint64_t fork_height);
    std::size_t expire(std::uint64_t now_unix_ms);
    // Monotonic-clock server integration helpers: retire one/all active jobs
    // as expired without changing session authentication state. Closed/retired
    // jobs never regain ordinary share-credit eligibility.
    bool expire_active_job(SessionId session);
    std::size_t expire_all_active_jobs();
    // Retire all active jobs into an explicit incompatible state (for example
    // superseded_height_advanced or orphaned_reorg) driven by authoritative
    // daemon tip changes. Active is not a valid target state.
    std::size_t retire_active_jobs(JobState state);
    // Evicts the oldest retired (never active) job history entry. Used only
    // under explicit aggregate-template-memory admission pressure; active
    // replay state and candidate snapshots are untouched.
    bool evict_oldest_retired_job();

    // Reserves a proof identity on the exact active job (or classifies it as
    // stale/unknown/duplicate). A `reserved` disposition is admission to
    // verification, not proof acceptance or share credit.
    SubmissionResolution begin_submission(const SubmissionRequest& request);

    // Trusted low-level single-owner reservation primitive. It does not
    // authenticate verifier receipts and must not be exposed as a
    // network-facing or production accounting authorization entry point;
    // future protocol handlers must settle through the authoritative receipt
    // boundary (settle_verification_receipt). Late outcomes for retired jobs
    // or unknown/already-settled reservations fail explicitly and never credit
    // old work.
    SettleStatus settle_submission(SessionId session, std::uint64_t generation,
                                   const SubmissionRequest& request,
                                   SubmissionVerdict verdict);

    // Read-only inspection of a recorded verdict for an exact active/reserved
    // identity. Returns nullopt for unknown, unsettled or retired identities.
    std::optional<SubmissionVerdict> settlement_verdict(
        SessionId session, std::uint64_t generation,
        const SubmissionRequest& request) const;

    std::size_t active_sessions() const noexcept { return session_logins_.size(); }
    std::size_t retained_jobs() const noexcept { return jobs_.size(); }
    std::size_t history_size() const noexcept { return history_.size(); }
    // Number of distinct proof identities retained for the session's active
    // job; 0 when no active job or after job retirement.
    std::size_t replay_entries(SessionId session) const noexcept;

    // MP-008D1 timestamp-refresh predecessor credit. A session owns at most
    // one creditable predecessor (the job it was solving when a timestamp-only
    // refresh superseded it). The slot is bounded by a monotonic deadline, is
    // erased when its successor retires/changes/session closes, and keeps its
    // own replay map bounded by max_replay_entries_per_job. Callers advance
    // expiry on the owner loop with expire_predecessors(now_ms).
    bool is_creditable_predecessor(SessionId session,
                                   std::uint64_t generation) const noexcept;
    std::size_t expire_predecessors(std::uint64_t now_ms);
    std::optional<std::uint64_t> next_predecessor_deadline_ms() const noexcept;
    std::size_t retained_predecessors() const noexcept { return predecessors_.size(); }
    std::size_t predecessor_replay_entries(SessionId session) const noexcept;

private:
    struct IdentityKey {
        SessionId session;
        WireId wire_id;
    };
    struct IdentityLess {
        bool operator()(const IdentityKey& a, const IdentityKey& b) const noexcept;
    };
    struct ProofKey {
        std::uint64_t generation = 0;
        std::uint32_t nonce = 0;
        ProofEdges proof{};
    };
    struct ProofKeyLess {
        bool operator()(const ProofKey& a, const ProofKey& b) const noexcept;
    };
    struct PredecessorState {
        std::uint64_t generation = 0;
        std::uint64_t successor_generation = 0;
        std::uint64_t expires_monotonic_ms = 0;
    };
    using ReplayMap = std::map<ProofKey, std::optional<SubmissionVerdict>, ProofKeyLess>;

    friend VerificationReceipt begin_and_evaluate_submission(
        JobRegistry& registry, const SubmissionRequest& request);
    friend SettleStatus settle_verification_receipt(
        JobRegistry& registry, const VerificationReceipt& receipt);
    friend CandidateBlockResult construct_block_from_receipt(
        const JobRegistry& registry, const VerificationReceipt& receipt);

    void retire(const std::shared_ptr<Job>& job, JobState state,
                bool keep_replay = false);
    void clear_predecessor(std::uint64_t session_value);
    void clear_predecessor_for_generation(std::uint64_t generation);
    std::shared_ptr<Job> find_identity(const IdentityKey& key) const;
    void note_template_retained(const TemplateSnapshot* snapshot) const;
    void note_template_released(const TemplateSnapshot* snapshot) const;

    Nonce8Allocator& allocator_;
    JobRegistryConfig config_;
    std::shared_ptr<const RegistryAuthority> authority_;
    std::map<std::uint64_t, std::string> session_logins_; // active sessions only
    std::map<std::uint64_t, std::uint64_t> active_;        // session value -> generation
    std::map<std::uint64_t, std::shared_ptr<Job>> jobs_;
    std::map<IdentityKey, std::uint64_t, IdentityLess> identity_index_;
    std::map<std::uint64_t, ReplayMap> replay_; // active job + creditable predecessor generations
    std::map<std::uint64_t, PredecessorState> predecessors_; // session value -> bounded credit slot
    std::deque<std::uint64_t> history_;
    std::uint64_t session_counter_ = 0;
    std::uint64_t generation_counter_ = 0;
    std::uint64_t wire_counter_ = 0;
    TemplateRetentionObserver template_observer_;
};

std::string_view describe(JobState state) noexcept;
std::string_view describe(SessionOpenStatus status) noexcept;
std::string_view describe(IssueStatus status) noexcept;
std::string_view describe(SubmissionDisposition disposition) noexcept;
std::string_view describe(SettleStatus status) noexcept;

} // namespace tst::micropool
