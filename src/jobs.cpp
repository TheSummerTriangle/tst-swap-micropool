// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Swap MicroPool contributors
#include "tst/micropool/jobs.hpp"

#include "tst/micropool/consensus/cuckaroo29s.hpp"
#include "tst/micropool/consensus/keccak.hpp"
#include "tst/micropool/protocol.hpp"

#include <algorithm>
#include <limits>
#include <set>
#include <stdexcept>
#include <utility>
#include <vector>

namespace tst::micropool {
namespace {

bool valid_identity_text(std::string_view text, std::size_t limit) {
    if (text.empty() || text.size() > limit) return false;
    for (const char raw : text) {
        const auto c = static_cast<unsigned char>(raw);
        if (c < 0x20 || c == 0x7f) return false;
    }
    return true;
}

bool valid_full_template_parts(const Hash32& previous_hash, std::uint64_t height,
                               const Bytes& pre_pow_prefix,
                               const std::optional<ParsedBlockTemplate>& full_template) {
    if (!full_template.has_value()) return true;
    const auto& parsed = *full_template;
    if (parsed.header.major_version != 11) return false;
    if (parsed.header.previous_hash != previous_hash) return false;
    if (parsed.coinbase_height != height) return false;
    if (parsed.original_blob.empty() ||
        parsed.original_blob.size() > max_block_template_bytes)
        return false;
    if (parsed.transaction_count() != parsed.tx_hashes.size() + 1U) return false;
    if (pre_pow_prefix.size() + nonce8_bytes != parsed.hashing_blob.size())
        return false;
    if (!std::equal(pre_pow_prefix.begin(), pre_pow_prefix.end(),
                    parsed.hashing_blob.begin()))
        return false;
    const auto template_nonce_bytes = encode_nonce8_le(parsed.header.nonce8);
    if (!std::equal(template_nonce_bytes.begin(), template_nonce_bytes.end(),
                    parsed.hashing_blob.begin() + static_cast<std::ptrdiff_t>(
                        pre_pow_prefix.size())))
        return false;
    const auto reparsed = parse_block_template(parsed.original_blob);
    if (!reparsed) return false;
    const auto& canonical = reparsed.value;
    if (!(canonical.header == parsed.header) ||
        canonical.coinbase_height != parsed.coinbase_height ||
        canonical.original_blob != parsed.original_blob ||
        canonical.body != parsed.body ||
        canonical.miner_tx != parsed.miner_tx ||
        canonical.miner_tx_hash != parsed.miner_tx_hash ||
        canonical.tx_hashes != parsed.tx_hashes ||
        canonical.transaction_tree_root != parsed.transaction_tree_root ||
        canonical.hashing_blob != parsed.hashing_blob)
        return false;
    try {
        tst::c29s::Header header{};
        header.major = parsed.header.major_version;
        header.minor = parsed.header.minor_version;
        header.timestamp = parsed.header.timestamp;
        header.previous = parsed.header.previous_hash;
        header.nonce8 = parsed.header.nonce8;
        const auto expected_hashing_blob = tst::c29s::hashing_blob(
            header, parsed.transaction_tree_root, parsed.transaction_count());
        if (expected_hashing_blob != parsed.hashing_blob) return false;
    } catch (const std::exception&) {
        return false;
    }
    return true;
}

void append_u64(Bytes& out, std::uint64_t value) {
    for (unsigned shift = 0; shift < 64; shift += 8)
        out.push_back(static_cast<std::uint8_t>((value >> shift) & 0xffu));
}

void append_u32(Bytes& out, std::uint32_t value) {
    for (unsigned shift = 0; shift < 32; shift += 8)
        out.push_back(static_cast<std::uint8_t>((value >> shift) & 0xffu));
}

void append_field(Bytes& out, std::span<const std::uint8_t> bytes) {
    append_u64(out, static_cast<std::uint64_t>(bytes.size()));
    out.insert(out.end(), bytes.begin(), bytes.end());
}

void append_hash(Bytes& out, const Hash32& hash) {
    out.insert(out.end(), hash.begin(), hash.end());
}

std::string make_job_fields_prefix(std::uint64_t height) {
    std::string out;
    out.reserve(32);
    out += ",\"height\":";
    out += std::to_string(height);
    out += ",\"job_id\":";
    return out;
}

Hash32 compute_template_content_digest(const TemplateSnapshot::Spec& spec) {
    Bytes input;
    append_field(input, std::span<const std::uint8_t>(
                            reinterpret_cast<const std::uint8_t*>(spec.template_id.data()),
                            spec.template_id.size()));
    append_u64(input, spec.height);
    append_hash(input, spec.previous_hash);
    for (const auto word : spec.network_difficulty.words) append_u32(input, word);
    append_field(input, spec.pre_pow_prefix);
    append_u64(input, spec.full_template.has_value() ? 1u : 0u);
    if (spec.full_template) {
        const auto& parsed = *spec.full_template;
        append_u32(input, parsed.header.major_version);
        append_u32(input, parsed.header.minor_version);
        append_u64(input, parsed.header.timestamp);
        append_hash(input, parsed.header.previous_hash);
        append_u64(input, parsed.header.nonce8);
        append_u32(input, parsed.header.search_nonce);
        append_u64(input, static_cast<std::uint64_t>(parsed.header.proof.size()));
        for (const auto edge : parsed.header.proof) append_u32(input, edge);
        append_u64(input, parsed.coinbase_height);
        append_field(input, parsed.original_blob);
        append_field(input, parsed.body);
        append_field(input, parsed.miner_tx);
        append_hash(input, parsed.miner_tx_hash);
        append_u64(input, static_cast<std::uint64_t>(parsed.tx_hashes.size()));
        for (const auto& hash : parsed.tx_hashes) append_hash(input, hash);
        append_hash(input, parsed.transaction_tree_root);
        append_field(input, parsed.hashing_blob);
    }
    return consensus::keccak256(input);
}

bool valid_spec(const TemplateSnapshot::Spec& spec) {
    if (!valid_identity_text(spec.template_id, 128)) return false;
    if (spec.network_difficulty.is_zero()) return false;
    if (spec.pre_pow_prefix.empty() ||
        spec.pre_pow_prefix.size() > max_pre_pow_prefix_bytes)
        return false;
    return valid_full_template_parts(spec.previous_hash, spec.height,
                                     spec.pre_pow_prefix, spec.full_template);
}

bool same_full_template(const TemplateSnapshot& old_template,
                        const TemplateSnapshot& new_template) {
    const auto* old_data = old_template.full_template();
    const auto* new_data = new_template.full_template();
    if (old_data == nullptr || new_data == nullptr)
        return old_data == new_data;
    return old_data->header == new_data->header &&
           old_data->coinbase_height == new_data->coinbase_height &&
           old_data->original_blob == new_data->original_blob &&
           old_data->body == new_data->body &&
           old_data->miner_tx == new_data->miner_tx &&
           old_data->miner_tx_hash == new_data->miner_tx_hash &&
           old_data->tx_hashes == new_data->tx_hashes &&
           old_data->transaction_tree_root == new_data->transaction_tree_root &&
           old_data->hashing_blob == new_data->hashing_blob;
}

// MP-008D1: exact timestamp-only refresh equivalence. Every consensus and
// template field is identical except the header timestamp, which must be
// strictly newer. The successor therefore has the same parent/height/target
// and transaction set; only the daemon's template timestamp advanced.
bool timestamp_equivalent_templates(const TemplateSnapshot& old_template,
                                    const TemplateSnapshot& new_template) {
    if (old_template.height() != new_template.height() ||
        old_template.previous_hash() != new_template.previous_hash() ||
        !(old_template.network_difficulty() == new_template.network_difficulty()))
        return false;
    const auto* old_data = old_template.full_template();
    const auto* new_data = new_template.full_template();
    if (old_data == nullptr || new_data == nullptr) return false;
    const auto& a = old_data->header;
    const auto& b = new_data->header;
    if (b.timestamp <= a.timestamp) return false;
    if (a.major_version != b.major_version ||
        a.minor_version != b.minor_version ||
        a.previous_hash != b.previous_hash ||
        a.nonce8 != b.nonce8 ||
        a.search_nonce != b.search_nonce ||
        a.proof != b.proof)
        return false;
    return old_data->coinbase_height == new_data->coinbase_height &&
           old_data->miner_tx_unlock_time == new_data->miner_tx_unlock_time &&
           old_data->miner_tx == new_data->miner_tx &&
           old_data->miner_tx_hash == new_data->miner_tx_hash &&
           old_data->tx_hashes == new_data->tx_hashes &&
           old_data->transaction_tree_root == new_data->transaction_tree_root &&
           old_data->body == new_data->body;
}

bool valid_request(const IssueJobRequest& request) {
    if (!request.template_ref) return false;
    // Validation was performed once when the immutable snapshot was frozen or
    // admitted. Reusing the sealed result avoids reparsing the full template
    // on every job issuance while still rejecting caller-built invalid specs.
    if (!request.template_ref->validated()) return false;
    if (request.share_difficulty.is_zero()) return false;
    return true;
}

bool same_job_content(const Job& existing, const IssueJobRequest& request,
                      std::string_view login) {
    if (!existing.template_ref || !request.template_ref) return false;
    const TemplateSnapshot& old_template = *existing.template_ref;
    const TemplateSnapshot& new_template = *request.template_ref;
    if (existing.owner.session != request.session ||
        existing.owner.login != login ||
        existing.share_difficulty != request.share_difficulty ||
        existing.height != new_template.height() ||
        existing.previous_hash != new_template.previous_hash() ||
        existing.network_difficulty != new_template.network_difficulty())
        return false;
    if (&old_template == &new_template) return true;
    return old_template.template_id() == new_template.template_id() &&
           old_template.height() == new_template.height() &&
           old_template.previous_hash() == new_template.previous_hash() &&
           old_template.network_difficulty() == new_template.network_difficulty() &&
           old_template.pre_pow_prefix() == new_template.pre_pow_prefix() &&
           same_full_template(old_template, new_template);
}

JobState replacement_state(const Job& old_job, const TemplateSnapshot& new_template) {
    if (new_template.height() > old_job.height) return JobState::superseded_height_advanced;
    if (new_template.height() < old_job.height) return JobState::orphaned_reorg;
    if (new_template.previous_hash() != old_job.previous_hash) return JobState::orphaned_reorg;
    return JobState::superseded_same_height;
}

SubmissionDisposition disposition_for_state(JobState state) {
    switch (state) {
    case JobState::active: return SubmissionDisposition::reserved;
    case JobState::superseded_same_height:
        return SubmissionDisposition::stale_superseded_same_height;
    case JobState::superseded_height_advanced:
        return SubmissionDisposition::stale_height_advanced;
    case JobState::orphaned_reorg: return SubmissionDisposition::stale_reorg;
    case JobState::expired: return SubmissionDisposition::stale_expired;
    case JobState::replay_saturated:
        return SubmissionDisposition::stale_replay_saturated;
    case JobState::session_closed: return SubmissionDisposition::stale_session_closed;
    }
    return SubmissionDisposition::unknown_job;
}

std::uint64_t add_deadline_saturating(std::uint64_t now_ms,
                                      std::uint64_t delta_ms) noexcept {
    if (now_ms > std::numeric_limits<std::uint64_t>::max() - delta_ms)
        return std::numeric_limits<std::uint64_t>::max();
    return now_ms + delta_ms;
}

} // namespace

std::size_t TemplateSnapshot::retained_bytes() const noexcept {
    std::size_t bytes = sizeof(TemplateSnapshot);
    bytes += template_id_.capacity();
    bytes += pre_pow_prefix_.capacity();
    bytes += pre_pow_prefix_hex_.capacity();
    bytes += job_fields_prefix_.capacity();
    if (full_template_) {
        const auto& parsed = *full_template_;
        bytes += sizeof(ParsedBlockTemplate);
        bytes += parsed.original_blob.capacity();
        bytes += parsed.body.capacity();
        bytes += parsed.miner_tx.capacity();
        bytes += parsed.tx_hashes.capacity() * sizeof(Hash32);
        bytes += parsed.hashing_blob.capacity();
    }
    return bytes;
}

bool TemplateSnapshot::same_content(const TemplateSnapshot& other) const noexcept {
    if (template_id_ != other.template_id_ || height_ != other.height_ ||
        previous_hash_ != other.previous_hash_ ||
        network_difficulty_ != other.network_difficulty_ ||
        pre_pow_prefix_ != other.pre_pow_prefix_)
        return false;
    const bool has_a = full_template_.has_value();
    const bool has_b = other.full_template_.has_value();
    if (has_a != has_b) return false;
    if (!has_a) return true;
    const auto& a = *full_template_;
    const auto& b = *other.full_template_;
    return a.header == b.header &&
           a.coinbase_height == b.coinbase_height &&
           a.original_blob == b.original_blob && a.body == b.body &&
           a.miner_tx == b.miner_tx && a.miner_tx_hash == b.miner_tx_hash &&
           a.tx_hashes == b.tx_hashes &&
           a.transaction_tree_root == b.transaction_tree_root &&
           a.hashing_blob == b.hashing_blob;
}

std::shared_ptr<const TemplateSnapshot> TemplateSnapshot::freeze(const Spec& spec) {
    return std::shared_ptr<const TemplateSnapshot>(new const TemplateSnapshot(spec));
}

TemplateSnapshot::TemplateSnapshot(const Spec& spec)
    : template_id_(spec.template_id),
      content_digest_(compute_template_content_digest(spec)),
      height_(spec.height),
      previous_hash_(spec.previous_hash),
      network_difficulty_(spec.network_difficulty),
      pre_pow_prefix_(spec.pre_pow_prefix),
      pre_pow_prefix_hex_(spec.pre_pow_prefix.size() <= max_pre_pow_prefix_bytes
                              ? encode_hex(spec.pre_pow_prefix)
                              : std::string{}),
      job_fields_prefix_(make_job_fields_prefix(spec.height)),
      full_template_(spec.full_template),
      validated_(valid_spec(spec)) {}

UInt128 clamp_advertised_share_difficulty(const UInt128& requested,
                                          const UInt128& network_difficulty) noexcept {
    if (requested > network_difficulty) return network_difficulty;
    return requested;
}

TemplateAdmissionResult admit_block_template(
    std::string template_id, std::span<const std::uint8_t> block_template_blob,
    std::span<const std::uint8_t> block_hashing_blob,
    const TemplateMetadata& metadata) {
    if (!valid_identity_text(template_id, 128))
        return {TemplateError::invalid_template_id, {}};
    auto parsed = parse_block_template(block_template_blob);
    if (!parsed) return {parsed.error, {}};
    auto binding = bind_template_consistency(parsed.value, block_hashing_blob, metadata);
    if (!binding) return {binding.error, {}};

    TemplateSnapshot::Spec spec;
    spec.template_id = std::move(template_id);
    spec.height = metadata.height;
    spec.previous_hash = metadata.previous_hash;
    spec.network_difficulty = metadata.network_difficulty;
    spec.pre_pow_prefix = std::move(binding.value.pre_pow_prefix);
    spec.full_template = std::move(parsed.value);
    auto snapshot = TemplateSnapshot::freeze(spec);
    if (!snapshot->validated())
        return {TemplateError::invalid_template_content, {}};
    return {TemplateError::none, std::move(snapshot)};
}

std::array<std::uint8_t, nonce8_bytes> encode_nonce8_le(std::uint64_t value) noexcept {
    std::array<std::uint8_t, nonce8_bytes> bytes{};
    for (std::size_t i = 0; i < nonce8_bytes; ++i)
        bytes[i] = static_cast<std::uint8_t>((value >> (8 * i)) & 0xffu);
    return bytes;
}

std::uint64_t decode_nonce8_le(const std::array<std::uint8_t, nonce8_bytes>& bytes) noexcept {
    std::uint64_t value = 0;
    for (std::size_t i = 0; i < nonce8_bytes; ++i)
        value |= static_cast<std::uint64_t>(bytes[i]) << (8 * i);
    return value;
}

Nonce8Allocator::Nonce8Allocator(std::uint32_t epoch, std::uint32_t first_sequence) noexcept
    : epoch_(epoch), next_(first_sequence) {}

std::optional<std::uint64_t> Nonce8Allocator::allocate() noexcept {
    if (next_ > std::numeric_limits<std::uint32_t>::max()) return std::nullopt;
    const auto sequence = static_cast<std::uint32_t>(next_);
    ++next_;
    ++allocated_;
    return (static_cast<std::uint64_t>(epoch_) << 32) | static_cast<std::uint64_t>(sequence);
}

std::optional<std::uint32_t> Nonce8Allocator::next_sequence() const noexcept {
    if (next_ > std::numeric_limits<std::uint32_t>::max()) return std::nullopt;
    return static_cast<std::uint32_t>(next_);
}

bool JobRegistry::IdentityLess::operator()(const IdentityKey& a,
                                           const IdentityKey& b) const noexcept {
    if (a.session.value != b.session.value) return a.session.value < b.session.value;
    return a.wire_id < b.wire_id;
}

bool JobRegistry::ProofKeyLess::operator()(const ProofKey& a,
                                           const ProofKey& b) const noexcept {
    if (a.generation != b.generation) return a.generation < b.generation;
    if (a.nonce != b.nonce) return a.nonce < b.nonce;
    return a.proof < b.proof;
}

JobRegistry::JobRegistry(Nonce8Allocator& allocator, JobRegistryConfig config)
    : allocator_(allocator),
      config_(config),
      authority_(std::shared_ptr<const RegistryAuthority>(new RegistryAuthority())),
      session_counter_(config.initial_session_counter),
      generation_counter_(config.initial_generation_counter),
      wire_counter_(config.initial_wire_counter) {
    if (config_.max_history == 0 || config_.max_sessions == 0 ||
        config_.max_replay_entries_per_job == 0)
        throw std::invalid_argument("job registry bounds must be positive");
}

std::shared_ptr<Job> JobRegistry::find_identity(const IdentityKey& key) const {
    const auto iterator = identity_index_.find(key);
    if (iterator == identity_index_.end()) return {};
    const auto job = jobs_.find(iterator->second);
    if (job == jobs_.end()) return {};
    return job->second;
}

void JobRegistry::note_template_retained(const TemplateSnapshot* snapshot) const {
    if (template_observer_ && snapshot) template_observer_(snapshot, true);
}

void JobRegistry::note_template_released(const TemplateSnapshot* snapshot) const {
    if (template_observer_ && snapshot) template_observer_(snapshot, false);
}

void JobRegistry::clear_predecessor(std::uint64_t session_value) {
    const auto iterator = predecessors_.find(session_value);
    if (iterator == predecessors_.end()) return;
    const auto generation = iterator->second.generation;
    predecessors_.erase(iterator);
    const auto active = active_.find(session_value);
    if (active == active_.end() || active->second != generation)
        replay_.erase(generation);
}

void JobRegistry::clear_predecessor_for_generation(std::uint64_t generation) {
    for (auto iterator = predecessors_.begin(); iterator != predecessors_.end();) {
        if (iterator->second.generation == generation ||
            iterator->second.successor_generation == generation) {
            replay_.erase(iterator->second.generation);
            iterator = predecessors_.erase(iterator);
        } else {
            ++iterator;
        }
    }
}

void JobRegistry::retire(const std::shared_ptr<Job>& job, JobState state,
                         bool keep_replay) {
    const bool was_active = job->state == JobState::active;
    job->state = state;
    if (!keep_replay) replay_.erase(job->generation);
    // Any active job retirement ends the session's predecessor-credit
    // authority: the successor chain/parent is gone and old work must not be
    // credited longer. Otherwise a stale/removed predecessor slot is cleared.
    if (was_active) clear_predecessor(job->owner.session.value);
    clear_predecessor_for_generation(job->generation);
    const auto active = active_.find(job->owner.session.value);
    if (active != active_.end() && active->second == job->generation) active_.erase(active);
    history_.push_back(job->generation);
    while (history_.size() > config_.max_history) {
        const auto old_generation = history_.front();
        history_.pop_front();
        clear_predecessor_for_generation(old_generation);
        replay_.erase(old_generation);
        const auto iterator = jobs_.find(old_generation);
        if (iterator == jobs_.end()) continue;
        note_template_released(iterator->second->template_ref.get());
        identity_index_.erase(IdentityKey{iterator->second->owner.session,
                                          iterator->second->wire_id});
        jobs_.erase(iterator);
    }
}

SessionOpenResult JobRegistry::open_session(std::string login) {
    if (!valid_identity_text(login, max_login_bytes))
        return {SessionOpenStatus::invalid_login, {}};
    if (session_logins_.size() >= config_.max_sessions)
        return {SessionOpenStatus::session_limit, {}};
    if (session_counter_ == std::numeric_limits<std::uint64_t>::max())
        return {SessionOpenStatus::session_id_exhausted, {}};
    ++session_counter_;
    const SessionId session{session_counter_};
    session_logins_.emplace(session.value, std::move(login));
    return {SessionOpenStatus::opened, session};
}

IssueResult JobRegistry::issue(IssueJobRequest request) {
    if (!valid_request(request)) return {IssueStatus::invalid_request, 0, {}};

    const auto session_iterator = session_logins_.find(request.session.value);
    if (session_iterator == session_logins_.end())
        return {IssueStatus::session_inactive, 0, {}};
    const std::string& login = session_iterator->second;

    request.share_difficulty = clamp_advertised_share_difficulty(
        request.share_difficulty, request.template_ref->network_difficulty());

    const auto active_iterator = active_.find(request.session.value);
    std::shared_ptr<Job> active_job;
    if (active_iterator != active_.end()) {
        const auto found = jobs_.find(active_iterator->second);
        if (found != jobs_.end()) active_job = found->second;
    }
    if (active_job && same_job_content(*active_job, request, login))
        return {IssueStatus::duplicate_active, active_job->generation, active_job};

    if (generation_counter_ == std::numeric_limits<std::uint64_t>::max())
        return {IssueStatus::generation_exhausted, 0, {}};
    if (wire_counter_ == std::numeric_limits<std::uint64_t>::max())
        return {IssueStatus::wire_id_exhausted, 0, {}};

    const auto nonce = allocator_.allocate();
    if (!nonce) return {IssueStatus::nonce_exhausted, 0, {}};

    bool timestamp_predecessor = false;
    std::uint64_t predecessor_deadline_ms = 0;
    if (active_job && config_.timestamp_refresh_grace_ms > 0 &&
        active_job->state == JobState::active &&
        active_job->owner.session == request.session &&
        active_job->owner.login == login &&
        active_job->share_difficulty == request.share_difficulty &&
        active_job->template_ref &&
        replacement_state(*active_job, *request.template_ref) ==
            JobState::superseded_same_height &&
        timestamp_equivalent_templates(*active_job->template_ref,
                                       *request.template_ref)) {
        timestamp_predecessor = true;
        predecessor_deadline_ms =
            add_deadline_saturating(request.issued_monotonic_ms,
                                    config_.timestamp_refresh_grace_ms);
        if (config_.predecessor_job_ttl_ms > 0 &&
            active_job->issued_monotonic_ms > 0) {
            const auto original_deadline = add_deadline_saturating(
                active_job->issued_monotonic_ms, config_.predecessor_job_ttl_ms);
            predecessor_deadline_ms =
                std::min(predecessor_deadline_ms, original_deadline);
        }
        if (predecessor_deadline_ms == 0 || predecessor_deadline_ms <=
                                                request.issued_monotonic_ms)
            timestamp_predecessor = false;
    }

    if (active_job) {
        const auto old_generation = active_job->generation;
        retire(active_job, replacement_state(*active_job, *request.template_ref),
               timestamp_predecessor);
        if (timestamp_predecessor &&
            jobs_.find(old_generation) != jobs_.end()) {
            // retire() cleared any older predecessor slot for this session;
            // keep only this immediately preceding job within its bounded grace.
            PredecessorState state;
            state.generation = old_generation;
            state.successor_generation = generation_counter_ + 1;
            state.expires_monotonic_ms = predecessor_deadline_ms;
            predecessors_[request.session.value] = state;
        }
    }

    ++generation_counter_;
    ++wire_counter_;
    auto job = std::make_shared<Job>();
    job->generation = generation_counter_;
    // Generated monotonically as a decimal string, matching the legacy
    // MicroPool job_id representation while never reusing an identity.
    job->wire_id = WireId{false, std::to_string(wire_counter_)};
    job->owner = WorkerIdentity{request.session, login};
    job->template_ref = request.template_ref;
    const auto& prefix = request.template_ref->pre_pow_prefix();
    job->pre_pow.reserve(prefix.size() + nonce8_bytes);
    job->pre_pow.assign(prefix.begin(), prefix.end());
    const auto nonce_bytes = encode_nonce8_le(*nonce);
    job->pre_pow.insert(job->pre_pow.end(), nonce_bytes.begin(), nonce_bytes.end());
    job->nonce8 = *nonce;
    job->share_difficulty = request.share_difficulty;
    job->network_difficulty = request.template_ref->network_difficulty();
    job->height = request.template_ref->height();
    job->previous_hash = request.template_ref->previous_hash();
    job->issued_unix_ms = request.issued_unix_ms;
    job->issued_monotonic_ms = request.issued_monotonic_ms;
    job->state = JobState::active;

    const auto generation = job->generation;
    jobs_.emplace(generation, job);
    note_template_retained(job->template_ref.get());
    identity_index_.emplace(IdentityKey{request.session, job->wire_id}, generation);
    active_[request.session.value] = generation;
    return {IssueStatus::issued, generation, job};
}

std::shared_ptr<const Job> JobRegistry::active_job(SessionId session) const {
    const auto active = active_.find(session.value);
    if (active == active_.end()) return {};
    const auto job = jobs_.find(active->second);
    if (job == jobs_.end()) return {};
    return job->second;
}

std::shared_ptr<const Job> JobRegistry::find_job(std::uint64_t generation) const {
    const auto job = jobs_.find(generation);
    if (job == jobs_.end()) return {};
    return job->second;
}

std::shared_ptr<const Job> JobRegistry::find_job(SessionId session,
                                                  const WireId& wire_id) const {
    return find_identity(IdentityKey{session, wire_id});
}

std::vector<std::shared_ptr<const TemplateSnapshot>> JobRegistry::retained_templates() const {
    std::vector<std::shared_ptr<const TemplateSnapshot>> out;
    std::set<const TemplateSnapshot*> seen;
    for (const auto& [generation, job] : jobs_) {
        (void)generation;
        if (job && job->template_ref && seen.insert(job->template_ref.get()).second)
            out.push_back(job->template_ref);
    }
    return out;
}

bool JobRegistry::end_session(SessionId session) {
    const auto session_iterator = session_logins_.find(session.value);
    if (session_iterator == session_logins_.end()) return false;
    const auto active = active_.find(session.value);
    if (active != active_.end()) {
        const auto job = jobs_.find(active->second);
        if (job != jobs_.end()) retire(job->second, JobState::session_closed);
    }
    clear_predecessor(session.value);
    session_logins_.erase(session_iterator);
    return true;
}

std::size_t JobRegistry::mark_reorg(std::uint64_t fork_height) {
    std::vector<std::shared_ptr<Job>> affected;
    for (const auto& [session, generation] : active_) {
        (void)session;
        const auto job = jobs_.find(generation);
        if (job != jobs_.end() && job->second->height >= fork_height)
            affected.push_back(job->second);
    }
    for (const auto& job : affected) retire(job, JobState::orphaned_reorg);
    return affected.size();
}

std::size_t JobRegistry::expire(std::uint64_t now_unix_ms) {
    if (config_.job_ttl_ms == 0) return 0;
    std::vector<std::shared_ptr<Job>> affected;
    for (const auto& [session, generation] : active_) {
        (void)session;
        const auto job = jobs_.find(generation);
        if (job == jobs_.end()) continue;
        const auto& issued = job->second->issued_unix_ms;
        if (now_unix_ms >= issued && now_unix_ms - issued >= config_.job_ttl_ms)
            affected.push_back(job->second);
    }
    for (const auto& job : affected) retire(job, JobState::expired);
    return affected.size();
}

bool JobRegistry::expire_active_job(SessionId session) {
    const auto active = active_.find(session.value);
    if (active == active_.end()) return false;
    const auto job = jobs_.find(active->second);
    if (job == jobs_.end()) return false;
    retire(job->second, JobState::expired);
    return true;
}

std::size_t JobRegistry::expire_all_active_jobs() {
    return retire_active_jobs(JobState::expired);
}

bool JobRegistry::evict_oldest_retired_job() {
    if (history_.empty()) return false;
    const auto generation = history_.front();
    history_.pop_front();
    clear_predecessor_for_generation(generation);
    replay_.erase(generation);
    const auto iterator = jobs_.find(generation);
    if (iterator == jobs_.end()) return true;
    note_template_released(iterator->second->template_ref.get());
    identity_index_.erase(IdentityKey{iterator->second->owner.session,
                                      iterator->second->wire_id});
    jobs_.erase(iterator);
    return true;
}

std::size_t JobRegistry::retire_active_jobs(JobState state) {
    if (state == JobState::active) return 0;
    std::vector<std::shared_ptr<Job>> affected;
    for (const auto& [session, generation] : active_) {
        (void)session;
        const auto job = jobs_.find(generation);
        if (job != jobs_.end()) affected.push_back(job->second);
    }
    for (const auto& job : affected) retire(job, state);
    return affected.size();
}

SubmissionResolution JobRegistry::begin_submission(const SubmissionRequest& request) {
    auto reserve_on = [&](const std::shared_ptr<Job>& job,
                          SubmissionDisposition reserved_disposition,
                          bool predecessor) -> SubmissionResolution {
        const ProofKey proof{job->generation, request.nonce, request.proof};
        auto replay_iterator = replay_.find(job->generation);
        if (replay_iterator == replay_.end())
            replay_iterator = replay_.emplace(job->generation, ReplayMap{}).first;
        auto& entries = replay_iterator->second;
        if (entries.contains(proof))
            return {SubmissionDisposition::duplicate, job->generation, job};
        if (entries.size() >= config_.max_replay_entries_per_job) {
            const auto generation = job->generation;
            if (predecessor) {
                // Fail closed: stop crediting the predecessor instead of
                // evicting any reserved/settled proof identity.
                clear_predecessor(request.session.value);
                return {SubmissionDisposition::stale_replay_saturated,
                        generation, job};
            }
            retire(job, JobState::replay_saturated);
            return {SubmissionDisposition::stale_replay_saturated,
                    generation, job};
        }
        entries.emplace(proof, std::nullopt);
        return {reserved_disposition, job->generation, job};
    };

    const auto active_iterator = active_.find(request.session.value);
    std::shared_ptr<Job> active_job;
    if (active_iterator != active_.end()) {
        const auto job = jobs_.find(active_iterator->second);
        if (job != jobs_.end()) active_job = job->second;
    }

    if (active_job) {
        if (active_job->wire_id == request.wire_id) {
            if (active_job->height != request.height)
                return {SubmissionDisposition::height_mismatch,
                        active_job->generation, active_job};
            return reserve_on(active_job, SubmissionDisposition::reserved, false);
        }
        if (active_job->wire_id.text == request.wire_id.text &&
            active_job->wire_id.numeric != request.wire_id.numeric)
            return {SubmissionDisposition::job_id_mismatch,
                    active_job->generation, active_job};
        if (const auto historical = find_identity(IdentityKey{request.session, request.wire_id})) {
            if (historical->height != request.height)
                return {SubmissionDisposition::height_mismatch,
                        historical->generation, historical};
            if (is_creditable_predecessor(request.session, historical->generation))
                return reserve_on(historical,
                                  SubmissionDisposition::reserved_timestamp_predecessor,
                                  true);
            return {disposition_for_state(historical->state),
                    historical->generation, historical};
        }
        return {SubmissionDisposition::unknown_job, std::nullopt, {}};
    }

    if (const auto historical = find_identity(IdentityKey{request.session, request.wire_id})) {
        if (historical->height != request.height)
            return {SubmissionDisposition::height_mismatch,
                    historical->generation, historical};
        return {disposition_for_state(historical->state),
                historical->generation, historical};
    }
    if (session_logins_.contains(request.session.value))
        return {SubmissionDisposition::unknown_job, std::nullopt, {}};
    return {SubmissionDisposition::unknown_session, std::nullopt, {}};
}

SettleStatus JobRegistry::settle_submission(SessionId session, std::uint64_t generation,
                                            const SubmissionRequest& request,
                                            SubmissionVerdict verdict) {
    if (request.session != session) return SettleStatus::job_not_active;
    const auto active = active_.find(session.value);
    const bool active_match = active != active_.end() && active->second == generation;
    if (!active_match &&
        !is_creditable_predecessor(session, generation))
        return SettleStatus::job_not_active;
    const auto job = jobs_.find(generation);
    if (job == jobs_.end()) return SettleStatus::job_not_active;
    if (active_match) {
        if (job->second->state != JobState::active)
            return SettleStatus::job_not_active;
    } else if (job->second->state != JobState::superseded_same_height) {
        return SettleStatus::job_not_active;
    }
    if (job->second->wire_id != request.wire_id || job->second->height != request.height)
        return SettleStatus::unknown_reservation;
    const auto replay = replay_.find(generation);
    if (replay == replay_.end()) return SettleStatus::unknown_reservation;
    const ProofKey key{generation, request.nonce, request.proof};
    const auto entry = replay->second.find(key);
    if (entry == replay->second.end()) return SettleStatus::unknown_reservation;
    if (entry->second.has_value()) return SettleStatus::already_settled;
    entry->second = verdict;
    return SettleStatus::recorded;
}

std::optional<SubmissionVerdict> JobRegistry::settlement_verdict(
    SessionId session, std::uint64_t generation,
    const SubmissionRequest& request) const {
    const auto job = jobs_.find(generation);
    if (job == jobs_.end()) return std::nullopt;
    if (job->second->owner.session != session ||
        job->second->wire_id != request.wire_id ||
        job->second->height != request.height)
        return std::nullopt;
    const auto replay = replay_.find(generation);
    if (replay == replay_.end()) return std::nullopt;
    const ProofKey key{generation, request.nonce, request.proof};
    const auto entry = replay->second.find(key);
    if (entry == replay->second.end()) return std::nullopt;
    return entry->second;
}

std::size_t JobRegistry::replay_entries(SessionId session) const noexcept {
    const auto active = active_.find(session.value);
    if (active == active_.end()) return 0;
    const auto replay = replay_.find(active->second);
    if (replay == replay_.end()) return 0;
    return replay->second.size();
}

bool JobRegistry::is_creditable_predecessor(SessionId session,
                                            std::uint64_t generation) const noexcept {
    const auto predecessor = predecessors_.find(session.value);
    if (predecessor == predecessors_.end() ||
        predecessor->second.generation != generation)
        return false;
    const auto active = active_.find(session.value);
    if (active == active_.end() ||
        active->second != predecessor->second.successor_generation)
        return false;
    const auto pred_job = jobs_.find(generation);
    const auto succ_job = jobs_.find(predecessor->second.successor_generation);
    if (pred_job == jobs_.end() || succ_job == jobs_.end()) return false;
    const Job& old_job = *pred_job->second;
    const Job& new_job = *succ_job->second;
    if (old_job.state != JobState::superseded_same_height ||
        new_job.state != JobState::active)
        return false;
    if (old_job.owner.session != session || new_job.owner.session != session ||
        old_job.height != new_job.height ||
        old_job.previous_hash != new_job.previous_hash ||
        !(old_job.network_difficulty == new_job.network_difficulty) ||
        old_job.share_difficulty != new_job.share_difficulty)
        return false;
    if (!old_job.template_ref || !new_job.template_ref) return false;
    return timestamp_equivalent_templates(*old_job.template_ref,
                                          *new_job.template_ref);
}

std::size_t JobRegistry::expire_predecessors(std::uint64_t now_ms) {
    std::size_t removed = 0;
    for (auto iterator = predecessors_.begin(); iterator != predecessors_.end();) {
        const auto& state = iterator->second;
        bool invalid = now_ms >= state.expires_monotonic_ms ||
                       !is_creditable_predecessor(SessionId{iterator->first},
                                                  state.generation);
        if (invalid) {
            replay_.erase(state.generation);
            iterator = predecessors_.erase(iterator);
            ++removed;
        } else {
            ++iterator;
        }
    }
    return removed;
}

std::optional<std::uint64_t>
JobRegistry::next_predecessor_deadline_ms() const noexcept {
    if (predecessors_.empty()) return std::nullopt;
    std::uint64_t earliest = std::numeric_limits<std::uint64_t>::max();
    for (const auto& [session, state] : predecessors_) {
        (void)session;
        earliest = std::min(earliest, state.expires_monotonic_ms);
    }
    return earliest;
}

std::size_t JobRegistry::predecessor_replay_entries(SessionId session) const noexcept {
    const auto predecessor = predecessors_.find(session.value);
    if (predecessor == predecessors_.end()) return 0;
    const auto replay = replay_.find(predecessor->second.generation);
    if (replay == replay_.end()) return 0;
    return replay->second.size();
}

std::string_view describe(JobState state) noexcept {
    switch (state) {
    case JobState::active: return "active";
    case JobState::superseded_same_height: return "superseded_same_height";
    case JobState::superseded_height_advanced: return "superseded_height_advanced";
    case JobState::orphaned_reorg: return "orphaned_reorg";
    case JobState::expired: return "expired";
    case JobState::replay_saturated: return "replay_saturated";
    case JobState::session_closed: return "session_closed";
    }
    return "unknown job state";
}

std::string_view describe(SessionOpenStatus status) noexcept {
    switch (status) {
    case SessionOpenStatus::opened: return "opened";
    case SessionOpenStatus::invalid_login: return "invalid_login";
    case SessionOpenStatus::session_limit: return "session_limit";
    case SessionOpenStatus::session_id_exhausted: return "session_id_exhausted";
    }
    return "unknown session status";
}

std::string_view describe(IssueStatus status) noexcept {
    switch (status) {
    case IssueStatus::issued: return "issued";
    case IssueStatus::duplicate_active: return "duplicate_active";
    case IssueStatus::nonce_exhausted: return "nonce_exhausted";
    case IssueStatus::invalid_request: return "invalid_request";
    case IssueStatus::session_inactive: return "session_inactive";
    case IssueStatus::generation_exhausted: return "generation_exhausted";
    case IssueStatus::wire_id_exhausted: return "wire_id_exhausted";
    }
    return "unknown issue status";
}

std::string_view describe(SubmissionDisposition disposition) noexcept {
    switch (disposition) {
    case SubmissionDisposition::reserved: return "reserved";
    case SubmissionDisposition::reserved_timestamp_predecessor:
        return "reserved_timestamp_predecessor";
    case SubmissionDisposition::duplicate: return "duplicate";
    case SubmissionDisposition::stale_superseded_same_height:
        return "stale_superseded_same_height";
    case SubmissionDisposition::stale_height_advanced: return "stale_height_advanced";
    case SubmissionDisposition::stale_reorg: return "stale_reorg";
    case SubmissionDisposition::stale_expired: return "stale_expired";
    case SubmissionDisposition::stale_replay_saturated:
        return "stale_replay_saturated";
    case SubmissionDisposition::stale_session_closed: return "stale_session_closed";
    case SubmissionDisposition::job_id_mismatch: return "job_id_mismatch";
    case SubmissionDisposition::height_mismatch: return "height_mismatch";
    case SubmissionDisposition::unknown_job: return "unknown_job";
    case SubmissionDisposition::unknown_session: return "unknown_session";
    }
    return "unknown submission disposition";
}

std::string_view describe(SettleStatus status) noexcept {
    switch (status) {
    case SettleStatus::recorded: return "recorded";
    case SettleStatus::unknown_reservation: return "unknown_reservation";
    case SettleStatus::already_settled: return "already_settled";
    case SettleStatus::job_not_active: return "job_not_active";
    case SettleStatus::foreign_registry: return "foreign_registry";
    case SettleStatus::not_reserved_for_credit: return "not_reserved_for_credit";
    }
    return "unknown settle status";
}

} // namespace tst::micropool
