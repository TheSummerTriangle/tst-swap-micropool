// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Swap MicroPool contributors
#pragma once

#include "tst/micropool/block_template.hpp"
#include "tst/micropool/owner_wake.hpp"
#include "tst/micropool/types.hpp"

#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace tst::micropool {

class TemplateSnapshot;

enum class TemplateTransition : std::uint8_t {
    none,
    initial_publication,
    identical_template,
    same_parent_new_template,
    height_advance,
    same_height_parent_change,
    lower_height_chain_transition,
    unknown_parent_ancestry,
    explicit_reorganization,
    template_unavailable,
};

std::string_view describe(TemplateTransition transition) noexcept;

// One template publication from a template source. Admission and all state
// transitions happen on the server owner event loop.
struct TemplatePublication {
    std::string template_id;
    Bytes block_template_blob;
    Bytes block_hashing_blob;
    TemplateMetadata metadata;
    // Authoritative getblocktemplate expected_reward in atomic units when the
    // publication came from a daemon/bridge path; absent for fixture sources.
    std::optional<std::uint64_t> expected_reward;
    bool reorg = false;
    std::uint64_t fork_height = 0;
    // Optional pre-admitted sealed immutable snapshot from the daemon bridge
    // worker. When present, Server validates identity/metadata and uses it
    // without reparsing the full template; mock/raw sources leave this empty
    // and use admit_block_template on the owner loop.
    std::shared_ptr<const TemplateSnapshot> admitted_snapshot;
    std::uint64_t validation_ns = 0;
    std::uint64_t source_generation = 0;
};

// Exact identity of the immutable template content a work lease authorizes.
// template_id is the content-derived identifier from the RPC admission path;
// content_digest covers every immutable field compared by
// TemplateSnapshot::same_content().
struct TemplateLeaseIdentity {
    std::string template_id;
    Hash32 content_digest{};

    friend bool operator==(const TemplateLeaseIdentity&,
                           const TemplateLeaseIdentity&) = default;
};

struct ChainTipObservation {
    std::uint64_t height = 0; // next block height (get_info.height semantics)
    Hash32 top_hash{};
    UInt128 next_difficulty{};
    std::string nettype;
    std::string version;
    std::uint64_t generation = 0;
};

enum class TemplateSourceEventKind {
    publish,
    unavailable,
    expire,
    refresh,
    tip_changed,
    rejected,
    tip_withdrawn,
    authority_state,
};

struct TemplateSourceEvent {
    TemplateSourceEventKind kind = TemplateSourceEventKind::publish;
    TemplatePublication publication;
    std::optional<ChainTipObservation> tip;
    TemplateTransition transition = TemplateTransition::none;
    std::string reason;
    // Explicit bridge authority/deadline snapshot. Legacy mock sources leave
    // has_authority=false; the daemon bridge always populates it on authority
    // or template events so the server owner loop can enforce independent tip
    // and hard work deadlines even between event drains.
    bool has_authority = false;
    bool tip_authorized = false;
    std::optional<std::uint64_t> tip_authority_deadline_ms;
    std::optional<std::uint64_t> work_deadline_ms;
    // Exact template content authorized by work_deadline_ms. Status/control
    // events carry the bridge's current template identity; the owner loop
    // applies the lease only to the matching admitted current template.
    std::optional<TemplateLeaseIdentity> work_template;
    bool invalidate_work = false;
};

// Clean template-source abstraction. MP-003 implements only an isolated
// deterministic mock/fixture source; no daemon/RPC source exists.
class TemplateSource {
public:
    virtual ~TemplateSource() = default;
    // Returns false when no event is pending. Poll runs on the owner loop.
    virtual bool poll(TemplateSourceEvent& event) = 0;
    // Called on the owner loop when the server begins shutdown so a daemon
    // bridge can fence in-flight responses and stop its worker promptly.
    virtual void begin_shutdown() {}
    // Optional machine-readable bridge telemetry (empty for mock sources).
    virtual std::string telemetry_json() const { return {}; }
    // Snapshot bytes pending in the source/worker handoff queues, included in
    // the server's aggregate template memory budget.
    virtual std::size_t pending_template_bytes() const noexcept { return 0; }

    // MP-007B P1-A event-driven owner wakeup. The server installs `notify`
    // before run(); a source that returns true promises to invoke it (from
    // any thread, after its queue lock is released) whenever poll() would
    // return a new event, and to report every internal timer through
    // next_wake_delay_ms(). A source that returns false (the default) keeps
    // the legacy bounded owner poll period, so custom sources need no change.
    virtual bool set_owner_wake(std::function<void()> notify) {
        (void)notify;
        return false;
    }
    // Milliseconds until poll() has time-driven work (request deadline, poll
    // schedule, freshness expiry), measured in the source's own clock domain;
    // 0 when already due; nullopt when nothing is time-driven. Owner loop only.
    virtual std::optional<std::uint64_t> next_wake_delay_ms() const {
        return std::nullopt;
    }
};

// Thread-safe bounded event queue used by tests and the mock executable. The
// queue only carries publications/commands; all channel/template/job state is
// owned and mutated exclusively by the server event loop when it polls.
class MockTemplateSource final : public TemplateSource {
public:
    explicit MockTemplateSource(std::size_t capacity = 64);

    bool enqueue(TemplateSourceEvent event);
    bool publish(TemplatePublication publication);
    bool publish_batch(const std::vector<TemplatePublication>& publications);
    bool reorg(TemplatePublication publication);
    bool unavailable();
    bool expire();

    bool poll(TemplateSourceEvent& event) override;
    bool set_owner_wake(std::function<void()> notify) override;
    std::size_t pending() const;

private:
    std::size_t capacity_;
    mutable std::mutex mutex_;
    std::deque<TemplateSourceEvent> queue_;
    OwnerWakeHook wake_;
};

struct FixtureTemplateLoad {
    bool ok = false;
    TemplatePublication publication;
    std::string error;
};

// Loads one retained MP-002 seven-line fixture and full block fixture into a
// deterministic mock publication. No network or daemon access is performed.
FixtureTemplateLoad load_fixture_template(
    const std::string& fixture_txt_path, const std::string& block_path,
    std::string template_id,
    std::optional<UInt128> network_difficulty_override = std::nullopt);

} // namespace tst::micropool
