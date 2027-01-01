// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Swap MicroPool contributors
//
// MP-011A-R4D: verified canonical-replacement recovery policy, durable
// evidence, telemetry, restart/refusal behavior and persistence compatibility.
// Offline, CPU-only, mock RPC, bounded modeled persistence and isolated
// temporary SQLite only.
#include "test_support.hpp"
#include "block_submission_test_support.hpp"
#include "persistence_capture_rig.hpp"

#include "tst/micropool/block_submission.hpp"
#include "tst/micropool/candidate_admission.hpp"
#include "tst/micropool/chain_rules.hpp"
#include "tst/micropool/persistence.hpp"
#include "tst/micropool/recovery_data.hpp"
#include "tst/micropool/telemetry.hpp"
#include "tst/micropool/test_support.hpp"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <iostream>
#include <map>
#include <memory>
#include <optional>
#include <sqlite3.h>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

using namespace tst::micropool;
using namespace mp_block_test;
using namespace mp_persistence_rig;
using Probe = test_support::ControllerProbe;
using WS = PersistenceWriteStatus;

namespace {

int checks = 0;
void check(bool ok, const std::string& why) {
    ++checks;
    if (!ok) throw std::runtime_error("FAIL: " + why);
}

Hash32 h32(std::uint64_t seed) {
    Hash32 out{};
    for (std::size_t i = 0; i < 8; ++i) out[i] = static_cast<std::uint8_t>(seed >> (8 * i));
    for (std::size_t i = 8; i < out.size(); ++i)
        out[i] = static_cast<std::uint8_t>(seed * 131u + i * 17u + 7u);
    return out;
}

std::string hex_of(const Hash32& hash) {
    return encode_hex(std::span<const std::uint8_t>(hash.data(), hash.size()));
}

std::uint64_t count_confirmed(const BlockSubmissionController& c) {
    std::uint64_t n = 0;
    for (const auto& a : c.archived_snapshots()) n += a.state == BlockState::confirmed;
    return n;
}

std::uint64_t count_orphaned(const BlockSubmissionController& c) {
    std::uint64_t n = 0;
    for (const auto& a : c.archived_snapshots()) n += a.state == BlockState::orphaned;
    return n;
}

struct Chain {
    std::uint64_t height = 0;  // tip index + 1
    std::map<Hash32, std::uint64_t> by_hash;
    std::map<std::uint64_t, Hash32> by_height;
    std::map<Hash32, std::uint64_t> orphans;

    void put(std::uint64_t h, const Hash32& hash = Hash32{}) {
        const Hash32 value = hash == Hash32{} ? h32(100000 + h) : hash;
        if (auto old = by_height.find(h); old != by_height.end())
            by_hash.erase(old->second);
        by_height[h] = value;
        by_hash[value] = h;
        height = std::max(height, h + 1);
    }

    void replace_at(std::uint64_t h, const Hash32& replacement) {
        if (auto old = by_height.find(h); old != by_height.end())
            by_hash.erase(old->second);
        by_height[h] = replacement;
        by_hash[replacement] = h;
    }

    void erase_hash(const Hash32& hash) { by_hash.erase(hash); }

    void limit_height(std::uint64_t new_height) {
        height = new_height;
        for (auto it = by_height.begin(); it != by_height.end();) {
            if (it->first >= new_height) {
                by_hash.erase(it->second);
                it = by_height.erase(it);
            } else {
                ++it;
            }
        }
    }
};

SubmissionRpcResult error_result(const SubmissionRpcCommand& c, RpcError error,
                                 std::int64_t rpc_code = 0) {
    SubmissionRpcResult r;
    r.session_id = c.session_id;
    r.controller_lifetime = c.controller_lifetime;
    r.generation = c.generation;
    r.candidate_key = c.candidate_key;
    r.stage = c.stage;
    r.kind = c.kind;
    r.candidate_hash = c.candidate_hash;
    r.error = error;
    r.rpc_error_code = rpc_code;
    return r;
}

SubmissionRpcResult respond_normal(const SubmissionRpcCommand& c, const Chain& chain) {
    SubmissionRpcResult r;
    r.session_id = c.session_id;
    r.controller_lifetime = c.controller_lifetime;
    r.generation = c.generation;
    r.candidate_key = c.candidate_key;
    r.stage = c.stage;
    r.kind = c.kind;
    r.candidate_hash = c.candidate_hash;
    r.request_fully_sent = r.response_received = r.transmission_started = true;
    if (c.kind == SubmissionRpcKind::get_info) {
        GetInfoResult info;
        info.height = info.target_height = chain.height;
        info.top_block_hash = chain.height == 0 ? Hash32{} : chain.by_height.at(chain.height - 1);
        info.difficulty = UInt128::from_u64(3);
        info.mainnet = true;
        info.nettype = "mainnet";
        info.outgoing_connections_count = 1;
        r.info = info;
        return r;
    }
    if (c.kind == SubmissionRpcKind::get_block_header_by_height &&
        c.height >= chain.height) {
        r.error = RpcError::rpc_error;
        r.rpc_error_code = -2;
        return r;
    }
    BlockHeaderResult header;
    bool found = false;
    if (c.kind == SubmissionRpcKind::get_block_header_by_hash) {
        if (auto it = chain.by_hash.find(c.block_hash); it != chain.by_hash.end()) {
            header.hash = c.block_hash;
            header.height = it->second;
            found = true;
        } else if (auto o = chain.orphans.find(c.block_hash); o != chain.orphans.end()) {
            header.hash = c.block_hash;
            header.height = o->second;
            header.orphan_status = true;
            found = true;
        }
    } else if (auto it = chain.by_height.find(c.height); it != chain.by_height.end()) {
        header.hash = it->second;
        header.height = c.height;
        found = true;
    }
    if (!found) {
        r.error = RpcError::rpc_error;
        r.rpc_error_code = -5;
        return r;
    }
    header.depth = chain.height > header.height + 1 ? chain.height - header.height - 1 : 0;
    header.difficulty = UInt128::from_u64(3);
    r.header = header;
    return r;
}

struct RecordedEvidence {
    std::uint64_t sequence = 0;
    std::uint64_t chain_height = 0;
    Hash32 top_hash{};
    Hash32 candidate_hash{};
    std::uint64_t candidate_height = 0;
    Hash32 replacement_hash{};
    bool orphan_status = false;
    bool canonical = false;
    std::uint64_t confirmations = 0;
    std::uint64_t depth = 0;
    bool matured = false;
    BlockState before = BlockState::discovered;
    BlockState after = BlockState::discovered;
    std::string event;
    ReconciliationObservation observation = ReconciliationObservation::none;
};

struct ModelRig {
    std::unique_ptr<CandidateSetup> setup;
    std::shared_ptr<const AdmittedCandidate> base;
    CapturedPersistence store;
    std::unique_ptr<BlockSubmissionController> ctl;
    std::optional<SubmissionRpcCommand> inflight;
    std::uint64_t ready = 0;
    std::uint64_t clock = 2000;
    std::uint64_t latency = 1;
    std::uint64_t key = 0;
    Chain chain;
    int refuse_precondition = 0;
    int refuse_storage_bound = 0;
    std::uint64_t evidence_writes = 0;
    std::uint64_t evidence_committed = 0;
    std::size_t archive_cap = 0;
    std::uint64_t archive_writes = 0;
    std::uint64_t archive_refusals = 0;
    std::uint64_t submit_commands = 0;
    std::uint64_t submit_requests = 0;
    std::uint64_t plan_terminations = 0;
    bool last_plan_active = false;
    std::vector<RecordedEvidence> evidence_records;
    std::function<SubmissionRpcResult(const SubmissionRpcCommand&, const Chain&)> responder;

    explicit ModelRig(const FixtureData& fixture, BlockLifecycleLimits limits,
                      bool persist = true)
        : responder(&respond_normal) {
        setup = std::make_unique<CandidateSetup>(fixture, 176515, "mp011a-r4d");
        CandidateAdmissionGate gate(*setup->registry);
        base = gate.admit(*setup->receipt, setup->built, setup->chain, 1000, 1,
                          std::optional<Hash32>{setup->expected_hash}).candidate;
        store.capacity.tombstones_remaining = 1000000;
        store.capacity.archived_remaining = 1000000;
        store.capacity.archived_evidence_remaining = 1000000;
        store.capacity.evidence_remaining = 1000000;
        BlockPersistenceHooks hooks;
        if (persist) hooks = store.hooks();
        ctl = std::make_unique<BlockSubmissionController>(
            *setup->registry, limits, true,
            [this](const SubmissionRpcCommand& c, std::string&) {
                inflight = c;
                if (c.kind == SubmissionRpcKind::submit_block) ++submit_requests;
                ready = clock + latency;
                return true;
            },
            BlockLifecycleLogSink{}, 7, std::string{}, hooks, [this] { return clock; });
    }

    void seed(std::uint64_t height, BlockState state, const Hash32& hash,
              std::uint64_t next_reconcile = 0) {
        Probe::SyntheticCandidate s;
        s.key = ++key;
        s.height = height;
        s.canonical_block_hash = hash;
        s.previous_hash = h32(100000 + height - 1);
        s.state = state;
        s.canonical = state == BlockState::confirmed || state == BlockState::matured;
        s.confirmations = s.canonical ? 1 : 0;
        s.next_reconcile_ms = next_reconcile == 0 ? clock : next_reconcile;
        Probe::seed_candidate(*ctl, *base, s, clock);
    }

    void settle() {
        for (std::size_t i = 0; i < store.entries.size(); ++i) {
            auto completion = store.entries[i].command.result_completion;
            const auto& command = store.entries[i].command;
            PersistenceWriteResult result{WS::committed, {}};
            if (command.type == PersistenceCommandType::record_chain_evidence) {
                ++evidence_writes;
                if (command.chain_evidence) {
                    const auto& e = *command.chain_evidence;
                    RecordedEvidence rec;
                    rec.sequence = e.candidate_admission_sequence;
                    rec.chain_height = e.chain_height;
                    rec.top_hash = e.top_hash;
                    rec.candidate_hash = e.candidate_hash;
                    rec.candidate_height = e.candidate_height;
                    rec.replacement_hash = e.replacement_hash;
                    rec.orphan_status = e.orphan_status;
                    rec.canonical = e.canonical;
                    rec.confirmations = e.confirmations;
                    rec.depth = e.depth;
                    rec.matured = e.matured;
                    rec.before = e.state_before;
                    rec.after = e.state_after;
                    rec.event = e.event;
                    rec.observation = e.observation;
                    evidence_records.push_back(std::move(rec));
                }
                if (refuse_precondition > 0) {
                    --refuse_precondition;
                    result = {WS::rejected_precondition, "injected precondition refusal"};
                } else if (refuse_storage_bound > 0) {
                    --refuse_storage_bound;
                    result = {WS::rejected_storage_bound, "injected evidence bound refusal"};
                } else {
                    ++evidence_committed;
                }
            } else if (command.type == PersistenceCommandType::archive_candidate) {
                ++archive_writes;
                if (archive_cap != 0 && count_confirmed(*ctl) >= archive_cap) {
                    result = {WS::rejected_storage_bound, "archive capacity full"};
                    ++archive_refusals;
                }
            } else if (command.type == PersistenceCommandType::record_submission_intention ||
                       command.type == PersistenceCommandType::admit_candidate) {
                // Counted only for no-resubmission assertions elsewhere.
            }
            if (command.type == PersistenceCommandType::record_submission_outcome)
                ++submit_commands;
            if (completion) completion(result);
        }
        store.entries.clear();
    }

    void note_plan_state() {
        const bool active = Probe::reconciliation_active(*ctl);
        if (last_plan_active && !active) ++plan_terminations;
        last_plan_active = active;
    }

    void run(std::uint64_t duration_ms) {
        const std::uint64_t end = clock + duration_ms;
        while (clock < end) {
            if (inflight && clock >= ready) {
                const auto c = *inflight;
                inflight.reset();
                ctl->on_result(responder(c, chain), clock);
                note_plan_state();
                settle();
            }
            FreshChainState f;
            f.tip_known = f.tip_authorized = f.synchronized = true;
            f.tip_height = chain.height;
            f.top_hash = chain.height == 0 ? Hash32{} : chain.by_height.at(chain.height - 1);
            f.next_difficulty = UInt128::from_u64(3);
            f.observed_ms = clock;
            f.has_tip_deadline = true;
            f.tip_deadline_ms = ~0ull >> 1;
            f.authority_generation = f.daemon_generation = 1;
            ctl->tick(clock, f, false);
            note_plan_state();
            settle();
            if (inflight)
                clock += std::max<std::uint64_t>(1, ready > clock ? ready - clock : 1);
            else
                clock += 5;
        }
    }

    void run_one_plan() {
        const std::uint64_t target = plan_terminations + 1;
        const std::uint64_t deadline = clock + 30000;
        while (plan_terminations < target && clock < deadline)
            run(20);
        check(plan_terminations >= target,
              "expected one reconciliation plan termination");
    }
};

void prepare_archived_confirmed(ModelRig& rig,
                                std::uint64_t height, Hash32& candidate_hash) {
    for (std::uint64_t h = height - 1; h <= height; ++h) rig.chain.put(h);
    candidate_hash = rig.chain.by_height.at(height);
    rig.seed(height, BlockState::confirmed, candidate_hash);
    rig.run(70000);
    check(rig.ctl->snapshots().empty() && count_confirmed(*rig.ctl) == 1,
          "confirmed row archived after hold under stable canonical chain");
}

// MP-011A-R6 R5-01: leave one archived and one hot confirmed row each with a
// pending first canonical-replacement observation.
void prepare_two_pending_replacement_streaks(ModelRig& rig) {
    const std::uint64_t height = 1000;
    Hash32 old_archived{};
    prepare_archived_confirmed(rig, height, old_archived);
    for (std::uint64_t h = 1001; h <= 1020; ++h) rig.chain.put(h);
    const Hash32 old_hot = rig.chain.by_height.at(1001);
    rig.seed(1001, BlockState::confirmed, old_hot, rig.clock);
    const Hash32 replacement_archived = h32(960001);
    const Hash32 replacement_hot = h32(960002);
    rig.chain.erase_hash(old_archived);
    rig.chain.replace_at(height, replacement_archived);
    rig.chain.replace_at(1001, replacement_hot);
    const Hash32 top = rig.chain.by_height.at(1020);
    check(Probe::apply_archived_canonical_replacement(
              *rig.ctl, 1, rig.clock, 1021, top, old_archived, height,
              replacement_archived, 20),
          "archived first replacement observation applies");
    check(rig.ctl->metrics().current.pending_canonical_replacement == 1,
          "archived row has one pending replacement observation");
    const std::uint64_t deadline = rig.clock + 5000;
    while (rig.ctl->metrics().current.pending_canonical_replacement < 2 &&
           rig.clock < deadline)
        rig.run(10);
    check(rig.ctl->metrics().current.pending_canonical_replacement == 2 &&
              count_confirmed(*rig.ctl) == 1 &&
              rig.ctl->snapshots().size() == 1 &&
              rig.ctl->snapshots().front().state == BlockState::confirmed &&
              rig.evidence_writes == 0,
          "archived and hot rows both have pending replacement observations");
}

// ---------------------------------------------------------------------------
// 1. Unknown hash followed by verified replacement (archived and hot).
// ---------------------------------------------------------------------------
void test_unknown_hash_verified_replacement_archived(const FixtureData& fx) {
    BlockLifecycleLimits limits;
    limits.archived_reconcile_interval_ms = 5000;
    ModelRig rig(fx, limits);
    const std::uint64_t height = 1000;
    Hash32 old_hash{};
    prepare_archived_confirmed(rig, height, old_hash);
    const Hash32 replacement = h32(424242);
    rig.chain.erase_hash(old_hash);
    rig.chain.replace_at(height, replacement);
    for (std::uint64_t h = 1001; h <= 1020; ++h) rig.chain.put(h);
    const std::uint64_t unchanged_height = rig.chain.height;
    rig.run_one_plan();
    check(count_confirmed(*rig.ctl) == 1 &&
              rig.ctl->metrics().current.pending_canonical_replacement == 1 &&
              rig.evidence_writes == 0,
          "first coherent replacement observation is pending only");
    rig.run_one_plan();
    check(rig.chain.height == unchanged_height,
          "two replacement observations complete without another chain block");

    const auto snaps = rig.ctl->archived_snapshots();
    const auto m = rig.ctl->metrics();
    check(snaps.size() == 1 && snaps.front().state == BlockState::orphaned &&
              !snaps.front().canonical && snaps.front().confirmations == 0,
          "archived confirmed row orphans only after two coherent replacement plans");
    check(m.cumulative.orphaned_blocks == 1 &&
              m.current.archived_orphaned == 1 &&
              m.current.archived_confirmed == 0,
          "archived telemetry reflects the committed orphan transition");
    check(m.current.pending_canonical_replacement == 0 &&
              m.current.unresolved_absence_reconciliation == 0,
          "pending replacement clears after transition");
    check(rig.evidence_writes == 1 && rig.evidence_committed == 1 &&
              rig.evidence_records.size() == 1,
          "only the second coherent observation writes evidence");
    const auto& ev = rig.evidence_records.front();
    check(ev.sequence == 1 && ev.observation == ReconciliationObservation::canonical_replaced &&
              ev.event == "block_reorganized_out" &&
              ev.before == BlockState::confirmed && ev.after == BlockState::orphaned &&
              !ev.canonical && !ev.orphan_status && ev.confirmations == 0,
          "persisted evidence records the explicit orphan transition");
    check(ev.candidate_hash == old_hash && ev.replacement_hash == replacement &&
              ev.candidate_height == height && ev.chain_height == 1021 &&
              ev.depth == 20,
          "persisted evidence has candidate and replacement block identities plus fenced depth");
}

void test_unknown_hash_verified_replacement_hot(const FixtureData& fx) {
    BlockLifecycleLimits limits;
    limits.reconciliation_interval_ms = 5000;
    ModelRig rig(fx, limits);
    const std::uint64_t height = 1000;
    for (std::uint64_t h = height - 1; h <= height; ++h) rig.chain.put(h);
    const Hash32 old_hash = rig.chain.by_height.at(height);
    rig.seed(height, BlockState::confirmed, old_hash);
    const Hash32 replacement = h32(515151);
    rig.chain.erase_hash(old_hash);
    rig.chain.replace_at(height, replacement);
    for (std::uint64_t h = 1001; h <= 1020; ++h) rig.chain.put(h);
    const std::uint64_t unchanged_height = rig.chain.height;
    rig.run_one_plan();
    check(rig.ctl->snapshots().front().state == BlockState::confirmed &&
              rig.ctl->metrics().current.pending_canonical_replacement == 1,
          "hot row first replacement observation is pending only");
    rig.run_one_plan();
    check(rig.chain.height == unchanged_height,
          "hot two observations complete without another chain block");

    const auto snaps = rig.ctl->snapshots();
    const auto m = rig.ctl->metrics();
    check(snaps.size() == 1 && snaps.front().state == BlockState::orphaned &&
              snaps.front().last_observation == ReconciliationObservation::canonical_replaced,
          "hot confirmed row resolves through the same verified replacement path");
    check(m.cumulative.orphaned_blocks == 1 && m.current.orphaned == 1 &&
              m.current.confirmed == 0 &&
              m.current.pending_canonical_replacement == 0,
          "hot telemetry reflects the committed orphan transition");
    check(rig.evidence_writes == 1 && rig.evidence_committed == 1 &&
              rig.evidence_records.front().replacement_hash == replacement &&
              rig.evidence_records.front().observation ==
                  ReconciliationObservation::canonical_replaced,
          "hot orphan transition persisted canonical replacement evidence");
    check(rig.submit_requests == 0 &&
              rig.ctl->snapshots().front().submission_attempts == 1,
          "verified replacement never authorizes another submission attempt");
}

// ---------------------------------------------------------------------------
// 1b. MP-011A-R8: production height units — advancing chains preserve a
//     pending streak, while outages/rollbacks/same-height reorgs reset all.
// ---------------------------------------------------------------------------
void test_replacement_completes_while_chain_advances(const FixtureData& fx) {
    BlockLifecycleLimits limits;
    limits.archived_reconcile_interval_ms = 5000;
    ModelRig rig(fx, limits);
    const std::uint64_t height = 1000;
    Hash32 old_hash{};
    prepare_archived_confirmed(rig, height, old_hash);
    const Hash32 replacement = h32(961001);
    rig.chain.erase_hash(old_hash);
    rig.chain.replace_at(height, replacement);
    for (std::uint64_t h = 1001; h <= 1020; ++h) rig.chain.put(h);
    rig.run_one_plan();
    check(rig.ctl->metrics().current.pending_canonical_replacement == 1 &&
              count_confirmed(*rig.ctl) == 1,
          "first replacement observation pending before chain advance");
    rig.chain.put(1021);  // normal block advance: next height 1022
    rig.run(1);
    check(rig.ctl->metrics().current.pending_canonical_replacement == 1 &&
              rig.evidence_writes == 0 &&
              count_confirmed(*rig.ctl) == 1,
          "normal chain advance preserves the pending replacement streak");
    rig.run_one_plan();
    const auto snaps = rig.ctl->archived_snapshots();
    const auto m = rig.ctl->metrics();
    check(snaps.size() == 1 && snaps.front().state == BlockState::orphaned &&
              rig.evidence_writes == 1 && m.cumulative.orphaned_blocks == 1,
          "second coherent replacement observation completes after chain advance");
    const auto& ev = rig.evidence_records.front();
    check(ev.chain_height == 1022 && ev.depth == 21 &&
              ev.replacement_hash == replacement,
          "advancing-chain replacement evidence uses the current fenced depth");
}

void test_unsynchronized_status_invalidates_all_pending_streaks(
    const FixtureData& fx) {
    BlockLifecycleLimits limits;
    limits.reconciliation_interval_ms = 5000;
    limits.archived_reconcile_interval_ms = 5000;
    ModelRig rig(fx, limits);
    prepare_two_pending_replacement_streaks(rig);
    const auto healthy = rig.responder;
    rig.responder = [healthy](const SubmissionRpcCommand& c, const Chain& chain) {
        auto r = healthy(c, chain);
        if (c.kind == SubmissionRpcKind::get_info && r.info) {
            r.info->target_height = r.info->height + 10;
        }
        return r;
    };
    rig.run(6000);
    check(rig.ctl->metrics().current.pending_canonical_replacement == 0 &&
              count_confirmed(*rig.ctl) == 1 &&
              rig.ctl->snapshots().size() == 1 &&
              rig.ctl->snapshots().front().state == BlockState::confirmed &&
              rig.evidence_writes == 0 &&
              rig.ctl->metrics().cumulative.orphaned_blocks == 0,
          "unsynchronized daemon status invalidates every pending replacement streak");
    rig.responder = healthy;
    const std::uint64_t pending_deadline = rig.clock + 12000;
    while (rig.ctl->metrics().current.pending_canonical_replacement == 0 &&
           rig.clock < pending_deadline)
        rig.run(1);
    check(rig.ctl->metrics().current.pending_canonical_replacement >= 1 &&
              rig.evidence_writes == 0 &&
              count_confirmed(*rig.ctl) == 1,
          "post-unsync first observation only repends reset records");
}

void test_same_height_reorg_invalidates_all_pending_streaks(
    const FixtureData& fx) {
    BlockLifecycleLimits limits;
    limits.reconciliation_interval_ms = 5000;
    limits.archived_reconcile_interval_ms = 5000;
    ModelRig rig(fx, limits);
    prepare_two_pending_replacement_streaks(rig);
    FreshChainState reorged;
    reorged.tip_known = reorged.tip_authorized = reorged.synchronized = true;
    reorged.tip_height = rig.chain.height;  // same next height, different branch
    reorged.top_hash = h32(962001);
    reorged.next_difficulty = UInt128::from_u64(3);
    reorged.observed_ms = rig.clock;
    reorged.has_tip_deadline = true;
    reorged.tip_deadline_ms = ~0ull >> 1;
    reorged.authority_generation = reorged.daemon_generation = 1;
    rig.ctl->tick(rig.clock, reorged, false);
    check(rig.ctl->metrics().current.pending_canonical_replacement == 0 &&
              count_confirmed(*rig.ctl) == 1 &&
              rig.ctl->snapshots().size() == 1 &&
              rig.ctl->snapshots().front().state == BlockState::confirmed &&
              rig.evidence_writes == 0 &&
              rig.ctl->metrics().cumulative.orphaned_blocks == 0,
          "same-height branch change invalidates every pending replacement streak");
    const std::uint64_t pending_deadline = rig.clock + 12000;
    while (rig.ctl->metrics().current.pending_canonical_replacement == 0 &&
           rig.clock < pending_deadline)
        rig.run(1);
    check(rig.ctl->metrics().current.pending_canonical_replacement >= 1 &&
              rig.evidence_writes == 0 &&
              count_confirmed(*rig.ctl) == 1,
          "post-reorg first observation only repends reset records");
}

// ---------------------------------------------------------------------------
// 2. Hysteresis, changing hash and contradictory observations reset.
// ---------------------------------------------------------------------------
void test_changing_replacement_hash_resets_streak(const FixtureData& fx) {
    BlockLifecycleLimits limits;
    limits.archived_reconcile_interval_ms = 5000;
    ModelRig rig(fx, limits);
    const std::uint64_t height = 1000;
    Hash32 old_hash{};
    prepare_archived_confirmed(rig, height, old_hash);
    const Hash32 first = h32(600001);
    const Hash32 second = h32(600002);
    rig.chain.erase_hash(old_hash);
    rig.chain.replace_at(height, first);
    for (std::uint64_t h = 1001; h <= 1020; ++h) rig.chain.put(h);
    rig.run_one_plan();
    check(rig.ctl->metrics().current.pending_canonical_replacement == 1 &&
              count_confirmed(*rig.ctl) == 1,
          "first coherent replacement observation creates pending state only");
    rig.chain.replace_at(height, second);
    rig.run_one_plan();
    auto m = rig.ctl->metrics();
    auto snap = rig.ctl->archived_snapshots().front();
    check(snap.state == BlockState::confirmed && snap.canonical &&
              m.current.pending_canonical_replacement == 0 &&
              m.cumulative.reconciliation_contradictions >= 1 &&
              rig.evidence_writes == 0,
          "changed replacement hash resets streak with no orphan transition");
    check(snap.last_observation == ReconciliationObservation::inconclusive_contradictory,
          "changed replacement hash records contradictory observation");
    rig.run_one_plan();
    check(rig.ctl->metrics().current.pending_canonical_replacement == 1 &&
              count_confirmed(*rig.ctl) == 1,
          "new replacement hash starts at pending streak one");
    rig.run_one_plan();
    snap = rig.ctl->archived_snapshots().front();
    check(snap.state == BlockState::orphaned && snap.last_observation ==
              ReconciliationObservation::canonical_replaced &&
              rig.evidence_records.back().replacement_hash == second,
          "two coherent observations of the new replacement hash orphan");
}

void test_contradictory_replacement_replies_never_orphan(const FixtureData& fx) {
    BlockLifecycleLimits limits;
    limits.archived_reconcile_interval_ms = 5000;
    ModelRig rig(fx, limits);
    const std::uint64_t height = 1000;
    Hash32 old_hash{};
    prepare_archived_confirmed(rig, height, old_hash);
    for (std::uint64_t h = 1001; h <= 1020; ++h) rig.chain.put(h);

    // By-hash -5 but by-height returns the candidate's own hash.
    rig.chain.erase_hash(old_hash);
    rig.chain.replace_at(height, old_hash);
    rig.chain.erase_hash(old_hash);
    rig.run_one_plan();
    auto snap = rig.ctl->archived_snapshots().front();
    check(snap.state == BlockState::confirmed &&
              snap.last_observation == ReconciliationObservation::inconclusive_contradictory &&
              rig.ctl->metrics().current.pending_canonical_replacement == 0 &&
              rig.evidence_writes == 0,
          "candidate hash returned by height after -5 is contradictory, not replacement");

    // By-height returns a different header but with wrong height/untrusted/
    // orphan_status/bad depth; each must remain inconclusive.
    rig.chain.replace_at(height, h32(700001));
    auto base_responder = rig.responder;
    struct Case {
        const char* name;
        std::function<void(BlockHeaderResult&)> mutate;
        ReconciliationObservation expected;
        bool counts_contradiction;
    };
    std::vector<Case> cases = {
        {"wrong height", [](BlockHeaderResult& h) { h.height += 1; },
         ReconciliationObservation::inconclusive_contradictory, true},
        {"untrusted", [](BlockHeaderResult& h) { h.untrusted = true; },
         ReconciliationObservation::inconclusive_contradictory, true},
        {"orphan flag", [](BlockHeaderResult& h) { h.orphan_status = true; },
         ReconciliationObservation::inconclusive_contradictory, true},
        {"bad depth", [](BlockHeaderResult& h) { h.depth += 1; },
         ReconciliationObservation::stale_chain_changed, false},
    };
    for (const auto& c : cases) {
        int before_contradictions = static_cast<int>(
            rig.ctl->metrics().cumulative.reconciliation_contradictions);
        rig.responder = [base_responder, mutate = c.mutate](
                            const SubmissionRpcCommand& cmd, const Chain& chain) {
            auto r = base_responder(cmd, chain);
            if (cmd.kind == SubmissionRpcKind::get_block_header_by_height &&
                r.header) {
                mutate(*r.header);
            }
            return r;
        };
        rig.run_one_plan();
        snap = rig.ctl->archived_snapshots().front();
        const auto m = rig.ctl->metrics();
        const bool contradiction_ok =
            !c.counts_contradiction ||
            static_cast<int>(m.cumulative.reconciliation_contradictions) >
                before_contradictions;
        check(snap.state == BlockState::confirmed &&
                  snap.last_observation == c.expected &&
                  m.current.pending_canonical_replacement == 0 &&
                  contradiction_ok &&
                  rig.evidence_writes == 0,
              std::string("by-height ") + c.name +
                  " contradiction does not orphan or keep a pending streak");
    }
}

// ---------------------------------------------------------------------------
// 3. Daemon disconnection, unsynchronized status and chain rollback.
// ---------------------------------------------------------------------------
void test_disconnection_and_unsync_reset_streak(const FixtureData& fx) {
    BlockLifecycleLimits limits;
    limits.archived_reconcile_interval_ms = 5000;
    ModelRig rig(fx, limits);
    const std::uint64_t height = 1000;
    Hash32 old_hash{};
    prepare_archived_confirmed(rig, height, old_hash);
    rig.chain.erase_hash(old_hash);
    rig.chain.replace_at(height, h32(800001));
    for (std::uint64_t h = 1001; h <= 1020; ++h) rig.chain.put(h);
    rig.run_one_plan();
    check(rig.ctl->metrics().current.pending_canonical_replacement == 1 &&
              count_confirmed(*rig.ctl) == 1,
          "pending replacement observed before daemon fault");

    auto healthy = rig.responder;
    rig.responder = [](const SubmissionRpcCommand& c, const Chain&) {
        return error_result(c, RpcError::connect_refused);
    };
    rig.run_one_plan();
    auto m = rig.ctl->metrics();
    check(rig.ctl->archived_snapshots().front().state == BlockState::confirmed &&
              m.current.pending_canonical_replacement == 0 &&
              rig.evidence_writes == 0,
          "daemon disconnection resets pending streak without orphaning");
    check(m.current.unresolved_reconciliation_failures >= 1,
          "daemon disconnection is visible as unresolved reconciliation");

    rig.responder = [healthy](const SubmissionRpcCommand& c, const Chain& chain) {
        auto r = healthy(c, chain);
        if (c.kind == SubmissionRpcKind::get_info && r.info) {
            r.info->target_height = r.info->height + 10;
        }
        return r;
    };
    rig.run_one_plan();
    m = rig.ctl->metrics();
    check(rig.ctl->archived_snapshots().front().state == BlockState::confirmed &&
              m.current.pending_canonical_replacement == 0 &&
              rig.evidence_writes == 0,
          "unsynchronized daemon status prevents replacement progress");
}

void test_chain_rollback_never_orphans(const FixtureData& fx) {
    BlockLifecycleLimits limits;
    limits.archived_reconcile_interval_ms = 5000;
    ModelRig rig(fx, limits);
    const std::uint64_t height = 1000;
    Hash32 old_hash{};
    prepare_archived_confirmed(rig, height, old_hash);
    const Hash32 replacement = h32(810001);
    rig.chain.erase_hash(old_hash);
    rig.chain.replace_at(height, replacement);
    for (std::uint64_t h = 1001; h <= 1020; ++h) rig.chain.put(h);
    rig.run_one_plan();
    check(rig.ctl->metrics().current.pending_canonical_replacement == 1,
          "one replacement observation pending before rollback");

    // Roll the daemon below candidate height; by-height returns -2.
    rig.chain.limit_height(height);
    rig.run_one_plan();
    auto m = rig.ctl->metrics();
    auto snap = rig.ctl->archived_snapshots().front();
    check(snap.state == BlockState::confirmed && snap.canonical &&
              m.current.pending_canonical_replacement == 0 &&
              rig.evidence_writes == 0 && m.cumulative.orphaned_blocks == 0,
          "chain rollback/below-candidate height resets streak and never orphans");
    check(snap.last_observation == ReconciliationObservation::stale_chain_changed,
          "rollback is classified as stale chain change");

    // Restoring the replacement chain requires two fresh coherent observations.
    for (std::uint64_t h = height; h <= 1020; ++h)
        rig.chain.put(h, h == height ? replacement : Hash32{});
    rig.run_one_plan();
    check(rig.ctl->metrics().current.pending_canonical_replacement == 1 &&
              count_confirmed(*rig.ctl) == 1,
          "rollback reset requires a new first observation");
    rig.run_one_plan();
    snap = rig.ctl->archived_snapshots().front();
    check(snap.state == BlockState::orphaned && rig.evidence_writes == 1,
          "two coherent post-rollback observations resolve the replacement");
}

// ---------------------------------------------------------------------------
// 3b. MP-011A-R6 R5-01: loss of chain authority or chain rollback invalidates
//     every pending replacement streak, not only the observed record.
// ---------------------------------------------------------------------------
void test_authority_loss_invalidates_all_pending_streaks(const FixtureData& fx) {
    BlockLifecycleLimits limits;
    limits.reconciliation_interval_ms = 5000;
    limits.archived_reconcile_interval_ms = 5000;
    ModelRig rig(fx, limits);
    prepare_two_pending_replacement_streaks(rig);
    const auto healthy = rig.responder;

    // One record's plan observes a disconnected daemon; the other pending row
    // is not scheduled during the outage and must still lose its streak.
    rig.responder = [](const SubmissionRpcCommand& c, const Chain&) {
        return error_result(c, RpcError::connect_refused);
    };
    rig.run(6000);
    check(rig.ctl->metrics().current.pending_canonical_replacement == 0 &&
              count_confirmed(*rig.ctl) == 1 &&
              rig.ctl->snapshots().size() == 1 &&
              rig.ctl->snapshots().front().state == BlockState::confirmed &&
              rig.evidence_writes == 0 &&
              rig.ctl->metrics().cumulative.orphaned_blocks == 0,
          "disconnection invalidates every pending replacement streak");

    // After authority returns, the first observation only repends; a second
    // fresh coherent observation is required before any orphan transition.
    rig.responder = healthy;
    const std::uint64_t pending_deadline = rig.clock + 12000;
    while (rig.ctl->metrics().current.pending_canonical_replacement == 0 &&
           rig.clock < pending_deadline)
        rig.run(1);
    check(rig.ctl->metrics().current.pending_canonical_replacement >= 1 &&
              rig.evidence_writes == 0 &&
              count_confirmed(*rig.ctl) == 1 &&
              rig.ctl->snapshots().size() == 1 &&
              rig.ctl->snapshots().front().state == BlockState::confirmed,
          "post-outage first observation only repends every reset record");
    const std::uint64_t orphan_deadline = rig.clock + 12000;
    while (rig.evidence_writes == 0 && rig.clock < orphan_deadline)
        rig.run(10);
    check(rig.evidence_writes >= 1 &&
              rig.ctl->metrics().cumulative.orphaned_blocks >= 1,
          "two fresh post-outage observations resolve a replacement");
}

void test_unsynchronized_tick_invalidates_all_pending_streaks(
    const FixtureData& fx) {
    BlockLifecycleLimits limits;
    limits.reconciliation_interval_ms = 5000;
    limits.archived_reconcile_interval_ms = 5000;
    ModelRig rig(fx, limits);
    prepare_two_pending_replacement_streaks(rig);
    FreshChainState lost;
    lost.tip_known = false;
    lost.tip_authorized = false;
    lost.synchronized = false;
    lost.observed_ms = rig.clock;
    lost.has_tip_deadline = true;
    lost.tip_deadline_ms = ~0ull >> 1;
    lost.authority_generation = lost.daemon_generation = 1;
    rig.ctl->tick(rig.clock, lost, false);
    check(rig.ctl->metrics().current.pending_canonical_replacement == 0 &&
              count_confirmed(*rig.ctl) == 1 &&
              rig.ctl->snapshots().size() == 1 &&
              rig.ctl->snapshots().front().state == BlockState::confirmed &&
              rig.evidence_writes == 0,
          "owner-loop authority loss invalidates every pending replacement streak");
}

void test_rollback_invalidates_all_pending_streaks(const FixtureData& fx) {
    BlockLifecycleLimits limits;
    limits.reconciliation_interval_ms = 5000;
    limits.archived_reconcile_interval_ms = 5000;
    ModelRig rig(fx, limits);
    prepare_two_pending_replacement_streaks(rig);
    FreshChainState rolled;
    rolled.tip_known = rolled.tip_authorized = rolled.synchronized = true;
    rolled.tip_height = 1000;  // regressed from prior next-height 1021
    rolled.top_hash = h32(100000 + 999);
    rolled.next_difficulty = UInt128::from_u64(3);
    rolled.observed_ms = rig.clock;
    rolled.has_tip_deadline = true;
    rolled.tip_deadline_ms = ~0ull >> 1;
    rolled.authority_generation = rolled.daemon_generation = 1;
    rig.ctl->tick(rig.clock, rolled, false);
    check(rig.ctl->metrics().current.pending_canonical_replacement == 0 &&
              count_confirmed(*rig.ctl) == 1 &&
              rig.ctl->snapshots().size() == 1 &&
              rig.ctl->snapshots().front().state == BlockState::confirmed &&
              rig.evidence_writes == 0,
          "chain rollback invalidates every pending replacement streak");

    const std::uint64_t pending_deadline = rig.clock + 12000;
    while (rig.ctl->metrics().current.pending_canonical_replacement == 0 &&
           rig.clock < pending_deadline)
        rig.run(1);
    check(rig.ctl->metrics().current.pending_canonical_replacement >= 1 &&
              rig.evidence_writes == 0 &&
              count_confirmed(*rig.ctl) == 1,
          "post-rollback first observation only repends reset records");
}

// ---------------------------------------------------------------------------
// 4. Evidence refusal and retry (hot and archived).
// ---------------------------------------------------------------------------
void test_evidence_refusal_retry_hot_and_archived(const FixtureData& fx) {
    // Hot confirmed row.
    {
        BlockLifecycleLimits limits;
        limits.reconciliation_interval_ms = 5000;
        ModelRig rig(fx, limits);
        const std::uint64_t height = 1000;
        for (std::uint64_t h = height - 1; h <= height; ++h) rig.chain.put(h);
        const Hash32 old_hash = rig.chain.by_height.at(height);
        rig.seed(height, BlockState::confirmed, old_hash);
        rig.chain.erase_hash(old_hash);
        rig.chain.replace_at(height, h32(900001));
        for (std::uint64_t h = 1001; h <= 1020; ++h) rig.chain.put(h);
        rig.refuse_precondition = 1;
        rig.run_one_plan();  // pending observation
        rig.run_one_plan();  // second observation -> evidence refused
        check(rig.evidence_writes == 1 && rig.evidence_committed == 0 &&
                  rig.ctl->snapshots().front().state == BlockState::confirmed,
              "hot evidence refusal leaves confirmed row unchanged");
        check(rig.ctl->metrics().cumulative.orphaned_blocks == 0 &&
                  rig.ctl->metrics().current.pending_canonical_replacement == 1,
              "refused hot transition does not count or clear pending state");
        rig.run_one_plan();  // retry -> commits
        check(rig.ctl->snapshots().front().state == BlockState::orphaned &&
                  rig.evidence_writes >= 2 && rig.evidence_committed == 1 &&
                  rig.ctl->metrics().cumulative.orphaned_blocks == 1,
              "hot evidence refusal retries and commits exactly one orphan transition");
    }
    // Archived confirmed row.
    {
        BlockLifecycleLimits limits;
        limits.archived_reconcile_interval_ms = 5000;
        ModelRig rig(fx, limits);
        const std::uint64_t height = 1000;
        Hash32 old_hash{};
        prepare_archived_confirmed(rig, height, old_hash);
        rig.chain.erase_hash(old_hash);
        rig.chain.replace_at(height, h32(900002));
        for (std::uint64_t h = 1001; h <= 1020; ++h) rig.chain.put(h);
        rig.refuse_storage_bound = 1;
        rig.run_one_plan();  // pending observation
        rig.run_one_plan();  // second observation -> evidence refused
        check(rig.evidence_writes == 1 && rig.evidence_committed == 0 &&
                  count_confirmed(*rig.ctl) == 1 &&
                  rig.ctl->metrics().current.archived_confirmed == 1,
              "archived evidence refusal keeps protection and confirmed state");
        check(rig.ctl->metrics().current.pending_canonical_replacement == 1 &&
                  rig.ctl->metrics().cumulative.orphaned_blocks == 0,
              "refused archived transition records no orphan and no uncommitted count");
        rig.run_one_plan();  // retry -> commits
        check(count_orphaned(*rig.ctl) == 1 && count_confirmed(*rig.ctl) == 0 &&
                  rig.evidence_writes >= 2 && rig.evidence_committed == 1 &&
                  rig.ctl->metrics().current.archived_orphaned == 1,
              "archived evidence refusal retries and commits exactly one orphan transition");
    }
}

// ---------------------------------------------------------------------------
// 5. Canonical restoration after verified replacement orphaning.
// ---------------------------------------------------------------------------
void test_canonical_restoration_after_replacement(const FixtureData& fx) {
    BlockLifecycleLimits limits;
    limits.archived_reconcile_interval_ms = 5000;
    ModelRig rig(fx, limits);
    const std::uint64_t height = 1000;
    Hash32 old_hash{};
    prepare_archived_confirmed(rig, height, old_hash);
    const Hash32 replacement = h32(910001);
    rig.chain.erase_hash(old_hash);
    rig.chain.replace_at(height, replacement);
    for (std::uint64_t h = 1001; h <= 1020; ++h) rig.chain.put(h);
    rig.run_one_plan();
    rig.run_one_plan();
    check(count_orphaned(*rig.ctl) == 1 &&
              rig.ctl->archived_snapshots().front().state == BlockState::orphaned,
          "archived row orphaned via verified replacement before restoration");

    // Return the original candidate as canonical at an immature chain height.
    Chain restored;
    restored.put(999);
    restored.put(height, old_hash);
    for (std::uint64_t h = 1001; h <= 1020; ++h) restored.put(h);
    rig.chain = restored;
    rig.run_one_plan();
    const auto snap = rig.ctl->archived_snapshots().front();
    const auto m = rig.ctl->metrics();
    check(snap.state == BlockState::confirmed && snap.canonical &&
              snap.confirmations == 21 &&
              m.current.archived_confirmed == 1 &&
              m.current.pending_canonical_replacement == 0 &&
              m.cumulative.restored_blocks == 1,
          "canonical restoration returns the orphaned row to confirmed immature state");
    check(rig.evidence_records.size() >= 2 &&
              rig.evidence_records.back().event == "block_canonical_restored" &&
              rig.evidence_records.back().observation == ReconciliationObservation::canonical,
          "canonical restoration persists explicit canonical evidence");
}

// ---------------------------------------------------------------------------
// 6. Archive saturation/refusal protection and recovery.
// ---------------------------------------------------------------------------
void test_archive_saturation_recovery(const FixtureData& fx) {
    BlockLifecycleLimits limits;
    limits.max_candidates = 4;
    limits.max_archived_summaries = 1;
    limits.archive_hold_ms = 1000;
    limits.archived_reconcile_interval_ms = 5000;
    ModelRig rig(fx, limits);
    const std::uint64_t height = 1000;
    Hash32 old_hash{};
    prepare_archived_confirmed(rig, height, old_hash);
    rig.archive_cap = 1;

    // A second confirmed row cannot be archived while the protected row holds
    // the modeled archive capacity.
    for (std::uint64_t h = 1001; h <= 1002; ++h) rig.chain.put(h);
    const Hash32 second_hash = rig.chain.by_height.at(1001);
    rig.seed(1001, BlockState::confirmed, second_hash, rig.clock + 1000000);
    rig.run(2000);
    const auto before = rig.ctl->metrics();
    check(before.current.archived_confirmed == 1 &&
              rig.archive_refusals >= 1 &&
              rig.ctl->snapshots().size() == 1 &&
              rig.archive_writes >= 1,
          "protected confirmed replacement-pending row is retained under archive refusal");

    // Resolve the protected row to orphaned; capacity is released and the
    // waiting hot confirmed row archives cleanly on retry.
    const Hash32 replacement = h32(920001);
    rig.chain.erase_hash(old_hash);
    rig.chain.replace_at(height, replacement);
    rig.run_one_plan();
    rig.run_one_plan();
    check(count_orphaned(*rig.ctl) == 1,
          "saturated protected row resolves to orphaned");
    rig.run_one_plan();
    check(rig.ctl->snapshots().empty() &&
              rig.ctl->metrics().current.archived_confirmed == 1,
          "orphan transition releases protected capacity and waiting row archives");
}

// ---------------------------------------------------------------------------
// 7. Normal paths remain intact and telemetry exposes new gauges.
// ---------------------------------------------------------------------------
void test_normal_paths_and_telemetry(const FixtureData& fx) {
    BlockLifecycleLimits limits;
    limits.reconciliation_interval_ms = 5000;
    ModelRig rig(fx, limits);
    const std::uint64_t height = 1000;
    for (std::uint64_t h = height - 1; h <= height; ++h) rig.chain.put(h);
    const Hash32 hash = rig.chain.by_height.at(height);
    rig.seed(height, BlockState::confirmed, hash);
    // Normal canonical progression to maturity.
    for (std::uint64_t h = 1001; h <= height + 60; ++h) rig.chain.put(h);
    rig.run_one_plan();
    check(rig.ctl->snapshots().front().state == BlockState::matured &&
              rig.ctl->metrics().cumulative.matured_blocks == 1 &&
              rig.evidence_records.back().event == "block_matured",
          "normal canonical confirmation/maturity path is preserved");

    // Accepted/unknown absence remains not_observable with no orphan.
    ModelRig absent(fx, limits);
    for (std::uint64_t h = height - 1; h <= height + 2; ++h) absent.chain.put(h);
    const Hash32 missing = h32(930001);
    absent.seed(height, BlockState::accepted, missing, absent.clock);
    absent.run_one_plan();
    const auto m = absent.ctl->metrics();
    check(absent.ctl->snapshots().front().state == BlockState::accepted &&
              absent.ctl->snapshots().front().last_observation ==
                  ReconciliationObservation::not_observable &&
              m.current.unresolved_absence_reconciliation == 1 &&
              m.cumulative.orphaned_blocks == 0,
          "absence for non-confirmed accepted record stays not_observable and visible");

    // Telemetry format and round-trip preserve the additive gauges.
    BlockLifecycleMetrics metrics = m;
    metrics.current.unresolved_absence_reconciliation = 3;
    metrics.current.pending_canonical_replacement = 2;
    const std::string text = format_block_lifecycle_metrics(metrics);
    check(text.find("\"unresolved_absence_reconciliation\":3") != std::string::npos &&
              text.find("\"pending_canonical_replacement\":2") != std::string::npos,
          "lifecycle metrics JSON exposes absence and pending replacement gauges");

    PoolTelemetrySnapshot snapshot;
    snapshot.blocks.unresolved_absence_reconciliation = 3;
    snapshot.blocks.pending_canonical_replacement = 2;
    PoolTelemetrySnapshot parsed;
    std::string error;
    check(parse_pool_telemetry_json(format_pool_telemetry_json(snapshot), parsed, error),
          "telemetry with new gauges parses: " + error);
    check(parsed.blocks.unresolved_absence_reconciliation == std::optional<std::uint64_t>{3} &&
              parsed.blocks.pending_canonical_replacement == std::optional<std::uint64_t>{2},
          "telemetry round-trip preserves additive gauges");
    snapshot.blocks.unresolved_absence_reconciliation = 0;
    snapshot.blocks.pending_canonical_replacement = 0;
    PoolTelemetrySnapshot zero;
    check(parse_pool_telemetry_json(format_pool_telemetry_json(snapshot), zero, error) &&
              zero.blocks.unresolved_absence_reconciliation ==
                  std::optional<std::uint64_t>{0} &&
              zero.blocks.pending_canonical_replacement ==
                  std::optional<std::uint64_t>{0},
          "explicit zero gauges remain distinguishable from legacy absence");
    snapshot.blocks.unresolved_absence_reconciliation.reset();
    snapshot.blocks.pending_canonical_replacement.reset();
    PoolTelemetrySnapshot legacy;
    check(parse_pool_telemetry_json(format_pool_telemetry_json(snapshot), legacy, error) &&
              !legacy.blocks.unresolved_absence_reconciliation.has_value() &&
              !legacy.blocks.pending_canonical_replacement.has_value(),
          "legacy snapshots without new gauges stay absent");
}

// ---------------------------------------------------------------------------
// 8. Real SQLite: restart resets streak, evidence persists, protection waits
//    for durable commit, schema v5 migration and downgrade restriction.
// ---------------------------------------------------------------------------
std::string sql_text(const std::string& path, const char* sql) {
    sqlite3* db = nullptr;
    if (sqlite3_open_v2(path.c_str(), &db, SQLITE_OPEN_READWRITE, nullptr) != SQLITE_OK) {
        if (db) sqlite3_close(db);
        throw std::runtime_error("sqlite open failed");
    }
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(db, sql, -1, &stmt, nullptr) != SQLITE_OK) {
        const std::string err = sqlite3_errmsg(db);
        sqlite3_close(db);
        throw std::runtime_error("sqlite prepare failed: " + err);
    }
    std::string out;
    if (sqlite3_step(stmt) == SQLITE_ROW) {
        const unsigned char* text = sqlite3_column_text(stmt, 0);
        out = text ? reinterpret_cast<const char*>(text) : "";
    }
    sqlite3_finalize(stmt);
    sqlite3_close(db);
    return out;
}

void sql_exec_file(const std::string& path, const std::string& sql) {
    sqlite3* db = nullptr;
    if (sqlite3_open_v2(path.c_str(), &db, SQLITE_OPEN_READWRITE, nullptr) != SQLITE_OK) {
        if (db) sqlite3_close(db);
        throw std::runtime_error("sqlite open failed");
    }
    char* error = nullptr;
    const int rc = sqlite3_exec(db, sql.c_str(), nullptr, nullptr, &error);
    if (rc != SQLITE_OK) {
        const std::string err = error ? error : "unknown";
        sqlite3_free(error);
        sqlite3_close(db);
        throw std::runtime_error("sqlite exec failed: " + err);
    }
    sqlite3_close(db);
}

PersistenceConfig db_config(const std::string& path) {
    PersistenceConfig cfg;
    cfg.database_path = path;
    cfg.integrity_check_on_open = false;
    cfg.admission_reserve = 1;
    cfg.max_chain_evidence_per_candidate = MIN_CHAIN_EVIDENCE_PER_CANDIDATE;
    cfg.max_archived_candidates = 4;
    cfg.max_candidate_tombstones = 16;
    return cfg;
}

PersistenceWriteResult write_cmd(Persistence& p, PersistenceCommand cmd) {
    PersistenceWriteResult out;
    bool done = false;
    cmd.result_completion = [&](const PersistenceWriteResult& r) {
        out = r;
        done = true;
    };
    check(p.submit_command(std::move(cmd)), "durable write enqueued");
    for (int i = 0; i < 4000 && !done; ++i) {
        (void)p.poll_completions();
        if (!done) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    check(done, "durable write completed");
    return out;
}

struct ConfirmedDurable {
    std::uint64_t height = 0;
    std::uint64_t unlock = 0;
    Hash32 hash{};
};

ConfirmedDurable create_archived_confirmed_db(
    const std::string& path, const FixtureData& fx,
    std::unique_ptr<CandidateSetup>& setup) {
    PersistenceConfig cfg = db_config(path);
    setup = std::make_unique<CandidateSetup>(fx, 176515, "mp011a-r4d-durable");
    CandidateAdmissionGate gate(*setup->registry);
    const auto candidate = gate.admit(*setup->receipt, setup->built, setup->chain,
                                      1000, 1,
                                      std::optional<Hash32>{setup->expected_hash}).candidate;
    ConfirmedDurable cd;
    cd.height = candidate->height();
    cd.unlock = candidate->miner_tx_unlock_time();
    cd.hash = candidate->canonical_block_hash();
    {
        Persistence p(cfg);
        check(p.initialize().status == RecoveryStatus::clean_start, "durable store opens");
        PersistenceCommand admit;
        admit.type = PersistenceCommandType::admit_candidate;
        admit.admitted_candidate = candidate;
        admit.candidate_admission_sequence = 1;
        check(write_cmd(p, std::move(admit)).status == WS::committed, "admit committed");
        PersistenceCommand intention;
        intention.type = PersistenceCommandType::record_submission_intention;
        intention.candidate_admission_sequence = 1;
        intention.attempt_generation = 1;
        intention.controller_lifetime = 77;
        intention.transport_lifetime = 88;
        intention.height = candidate->height();
        intention.parent_hash = candidate->previous_hash();
        intention.network_difficulty = candidate->network_difficulty();
        intention.authority_generation = candidate->authority_generation();
        intention.deadline_ms = 5000;
        intention.gate_epoch = 1;
        check(write_cmd(p, std::move(intention)).status == WS::committed,
              "intention committed");
        PersistenceCommand accepted;
        accepted.type = PersistenceCommandType::record_submission_outcome;
        accepted.candidate_admission_sequence = 1;
        accepted.attempt_generation = 1;
        PersistedSubmissionAttempt attempt;
        attempt.candidate_admission_sequence = 1;
        attempt.attempt_generation = 1;
        attempt.started_ms = 100;
        attempt.finished_ms = 110;
        attempt.outcome = SubmissionTransportOutcome::accepted;
        attempt.request_fully_sent = true;
        attempt.response_received = true;
        attempt.transmission_started = true;
        attempt.request_bytes_sent = 700;
        attempt.response_bytes = 40;
        attempt.status = "OK";
        attempt.controller_lifetime = 77;
        attempt.transport_lifetime = 88;
        accepted.attempt_evidence = attempt;
        accepted.new_state = BlockState::accepted;
        check(write_cmd(p, std::move(accepted)).status == WS::committed,
              "accepted outcome committed");
        PersistenceCommand confirmed;
        confirmed.type = PersistenceCommandType::record_chain_evidence;
        confirmed.candidate_admission_sequence = 1;
        PersistedChainEvidence e;
        e.candidate_admission_sequence = 1;
        e.observed_ms = 1000;
        e.candidate_hash = cd.hash;
        e.candidate_height = cd.height;
        e.unlock_time = cd.unlock;
        e.state_before = BlockState::accepted;
        e.state_after = BlockState::confirmed;
        e.event = "block_confirmed";
        e.observation = ReconciliationObservation::canonical;
        e.canonical = true;
        e.chain_height = cd.height + 1;
        e.confirmations = 1;
        e.depth = 0;
        confirmed.chain_evidence = e;
        confirmed.new_state = BlockState::confirmed;
        confirmed.canonical = true;
        confirmed.confirmations = 1;
        confirmed.chain_height = e.chain_height;
        check(write_cmd(p, std::move(confirmed)).status == WS::committed,
              "confirmed evidence committed");
        PersistenceCommand archive;
        archive.type = PersistenceCommandType::archive_candidate;
        archive.candidate_admission_sequence = 1;
        archive.archive_reason = "confirmed_immature";
        archive.expected_state = BlockState::confirmed;
        check(write_cmd(p, std::move(archive)).status == WS::committed,
              "archived confirmed committed");
        p.shutdown();
    }
    return cd;
}

void test_durable_restart_and_evidence_persistence(const FixtureData& fx) {
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    const auto path = std::filesystem::temp_directory_path() /
                      ("mp011a_r4d_restart_" + std::to_string(stamp) + ".db");
    auto cleanup = [&] {
        std::error_code ec;
        std::filesystem::remove(path, ec);
        std::filesystem::remove(path.string() + "-wal", ec);
        std::filesystem::remove(path.string() + "-shm", ec);
    };
    cleanup();
    std::unique_ptr<CandidateSetup> setup;
    const ConfirmedDurable cd = create_archived_confirmed_db(path.string(), fx, setup);
    const Hash32 replacement = h32(940001);
    const Hash32 top = h32(940999);
    const std::uint64_t chain_height = cd.height + 20;
    const std::uint64_t depth = chain_height - cd.height - 1;
    std::uint64_t clock = 5000;

    // First process: one coherent replacement observation is pending only.
    {
        Persistence p(db_config(path.string()));
        const auto init = p.initialize();
        check(init.status == RecoveryStatus::recovered_from_crash,
              "restart store opens: " + init.error);
        const RecoveryData rd = build_recovery_data(init);
        check(rd.ok(), "restart recovery validates: " + rd.error());
        BlockLifecycleLimits limits;
        limits.archived_reconcile_interval_ms = 5000;
        BlockPersistenceHooks hooks;
        hooks.submit = [&](PersistenceCommand&& c) { return p.submit_command(std::move(c)); };
        hooks.capacity = [&] { return p.capacity(); };
        hooks.healthy = [&] { return p.healthy(); };
        BlockSubmissionController controller(
            *setup->registry, limits, false,
            [](const SubmissionRpcCommand&, std::string&) { return true; },
            BlockLifecycleLogSink{}, 7, std::string{}, hooks, [&] { return clock; });
        check(controller.restore_from_recovery(rd, clock), "restart controller restores");
        check(Probe::apply_archived_canonical_replacement(
                  controller, 1, clock, chain_height, top, cd.hash, cd.height,
                  replacement, depth),
              "first replacement observation applies");
        const auto snap = controller.archived_snapshots().at(0);
        check(snap.state == BlockState::confirmed && snap.canonical &&
                  controller.metrics().current.pending_canonical_replacement == 1 &&
                  p.counters().evidence == 1,
              "first observation persists no transition and no evidence");
        p.shutdown();
    }
    // Second process: restart resets the in-memory streak.
    {
        Persistence p(db_config(path.string()));
        const auto init = p.initialize();
        check(init.status == RecoveryStatus::recovered_from_crash,
              "second restart opens: " + init.error);
        const RecoveryData rd = build_recovery_data(init);
        check(rd.ok(), "second restart recovery validates: " + rd.error());
        BlockLifecycleLimits limits;
        limits.archived_reconcile_interval_ms = 5000;
        BlockPersistenceHooks hooks;
        hooks.submit = [&](PersistenceCommand&& c) { return p.submit_command(std::move(c)); };
        hooks.capacity = [&] { return p.capacity(); };
        hooks.healthy = [&] { return p.healthy(); };
        BlockSubmissionController controller(
            *setup->registry, limits, false,
            [](const SubmissionRpcCommand&, std::string&) { return true; },
            BlockLifecycleLogSink{}, 7, std::string{}, hooks, [&] { return clock; });
        check(controller.restore_from_recovery(rd, clock), "second controller restores");
        check(controller.metrics().current.pending_canonical_replacement == 0,
              "restart resets pending replacement gauge");
        check(Probe::apply_archived_canonical_replacement(
                  controller, 1, clock + 1, chain_height, top, cd.hash, cd.height,
                  replacement, depth),
              "post-restart first replacement observation applies");
        auto snap = controller.archived_snapshots().at(0);
        check(snap.state == BlockState::confirmed &&
                  controller.metrics().current.pending_canonical_replacement == 1 &&
                  p.counters().evidence == 1,
              "restart reset requires two fresh observations, not one");
        // Inject one durable evidence refusal, then retry and commit.
        bool reject_once = true;
        hooks.submit = [&](PersistenceCommand&& c) {
            if (reject_once &&
                c.type == PersistenceCommandType::record_chain_evidence) {
                reject_once = false;
                const auto completion = c.result_completion;
                if (completion)
                    completion(PersistenceWriteResult{WS::rejected_precondition,
                                                      "injected durable refusal"});
                return true;
            }
            return p.submit_command(std::move(c));
        };
        BlockSubmissionController refused(
            *setup->registry, limits, false,
            [](const SubmissionRpcCommand&, std::string&) { return true; },
            BlockLifecycleLogSink{}, 7, std::string{}, hooks, [&] { return clock; });
        check(refused.restore_from_recovery(rd, clock), "refusal controller restores");
        check(Probe::apply_archived_canonical_replacement(
                  refused, 1, clock + 2, chain_height, top, cd.hash, cd.height,
                  replacement, depth),
              "first observation for refusal path");
        check(Probe::apply_archived_canonical_replacement(
                  refused, 1, clock + 3, chain_height, top, cd.hash, cd.height,
                  replacement, depth),
              "second observation hits injected durable refusal");
        snap = refused.archived_snapshots().at(0);
        check(snap.state == BlockState::confirmed && snap.canonical &&
                  refused.metrics().current.archived_confirmed == 1 &&
                  refused.metrics().cumulative.archived_transitions == 0 &&
                  p.counters().evidence == 1 && p.metrics().healthy,
              "durable evidence refusal leaves row protected and store unchanged");
        check(Probe::apply_archived_canonical_replacement(
                  refused, 1, clock + 4, chain_height, top, cd.hash, cd.height,
                  replacement, depth),
              "retry observation after refusal");
        for (int i = 0; i < 4000; ++i) {
            (void)p.poll_completions();
            if (p.metrics().outstanding_commands == 0) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        snap = refused.archived_snapshots().at(0);
        check(snap.state == BlockState::orphaned && !snap.canonical &&
                  snap.confirmations == 0 &&
                  refused.metrics().current.archived_orphaned == 1 &&
                  refused.metrics().cumulative.orphaned_blocks == 1 &&
                  p.counters().evidence == 2,
              "retry commits the orphan transition exactly once");
        (void)controller;
        p.shutdown();
    }
    // Reopen and inspect durable records and compatibility.
    {
        Persistence p(db_config(path.string()));
        const auto init = p.initialize();
        check(init.status == RecoveryStatus::recovered_from_crash,
              "final reopen recovers: " + init.error);
        const RecoveryData rd = build_recovery_data(init);
        check(rd.ok(), "final recovery validates: " + rd.error());
        check(rd.archived().size() == 1 &&
                  rd.archived().front().lifecycle_state() == BlockState::orphaned &&
                  !rd.archived().front().canonical() &&
                  rd.archived().front().confirmations() == 0,
              "restart recovers the durable orphan transition");
        check(p.counters().evidence == 2, "durable evidence row count remains two");
        p.shutdown();
    }
    check(sql_text(path.string(),
                   "SELECT value FROM metadata WHERE key='schema_version';") == "6",
          "fresh/current database is schema v6");
    check(sql_text(path.string(),
                   "SELECT event FROM chain_evidence ORDER BY id DESC LIMIT 1;") ==
              "block_reorganized_out",
          "durable evidence event is reorganization-out");
    check(sql_text(path.string(),
                   "SELECT observation FROM chain_evidence ORDER BY id DESC LIMIT 1;") == "7",
          "durable evidence observation is canonical_replaced");
    check(sql_text(path.string(),
                   "SELECT lower(hex(replacement_hash)) FROM chain_evidence ORDER BY id DESC LIMIT 1;") ==
              hex_of(replacement),
          "durable evidence persists the exact replacement block hash");
    check(sql_text(path.string(),
                   "SELECT lower(hex(canonical_block_hash)) FROM candidates WHERE admission_sequence=1;") ==
              hex_of(cd.hash),
          "candidate canonical identity and dedup row remain intact");
    cleanup();
}

void test_schema_v5_to_v6_and_old_evidence(const FixtureData& fx) {
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    const auto path = std::filesystem::temp_directory_path() /
                      ("mp011a_r4d_migrate_" + std::to_string(stamp) + ".db");
    auto cleanup = [&] {
        std::error_code ec;
        std::filesystem::remove(path, ec);
        std::filesystem::remove(path.string() + "-wal", ec);
        std::filesystem::remove(path.string() + "-shm", ec);
    };
    cleanup();
    std::unique_ptr<CandidateSetup> setup;
    const ConfirmedDurable cd = create_archived_confirmed_db(path.string(), fx, setup);

    // Simulate a schema v5 database: remove the additive v6 column and mark v5.
    sql_exec_file(path.string(),
                  "ALTER TABLE chain_evidence DROP COLUMN replacement_hash; "
                  "UPDATE metadata SET value='5' WHERE key='schema_version';");
    {
        Persistence db(db_config(path.string()));
        const auto init = db.initialize();
        check(init.status == RecoveryStatus::recovered_from_crash,
              "v5 database migrates to v6: " + init.error);
        const RecoveryData rd = build_recovery_data(init);
        check(rd.ok(), "migrated v5 recovery validates: " + rd.error());
        check(db.metrics().schema_version == CURRENT_SCHEMA_VERSION &&
                  CURRENT_SCHEMA_VERSION == 6,
              "runtime reports current schema v6");
        db.shutdown();
    }
    check(sql_text(path.string(),
                   "SELECT value FROM metadata WHERE key='schema_version';") == "6",
          "schema marker updated to v6");
    check(sql_text(path.string(),
                   "SELECT lower(hex(replacement_hash)) FROM chain_evidence ORDER BY id LIMIT 1;") ==
              std::string(64, '0'),
          "legacy evidence row receives the zero replacement identity");

    // Invalid replacement evidence is refused before it can be stored.
    {
        Persistence invalid(db_config(path.string()));
        const auto init2 = invalid.initialize();
        check(init2.status == RecoveryStatus::recovered_from_crash,
              "invalid-evidence test store opens");
        const RecoveryData rd2 = build_recovery_data(init2);
        check(rd2.ok(), "invalid-evidence recovery validates");
        (void)rd2;
        auto attempt_invalid = [&](const Hash32& replacement_hash) {
            PersistenceCommand cmd;
            cmd.type = PersistenceCommandType::record_chain_evidence;
            cmd.candidate_admission_sequence = 1;
            cmd.new_state = BlockState::orphaned;
            cmd.canonical = false;
            cmd.confirmations = 0;
            cmd.chain_height = cd.height + 20;
            PersistedChainEvidence e;
            e.candidate_admission_sequence = 1;
            e.observed_ms = 2000;
            e.candidate_hash = cd.hash;
            e.candidate_height = cd.height;
            e.unlock_time = cd.unlock;
            e.replacement_hash = replacement_hash;
            e.state_before = BlockState::confirmed;
            e.state_after = BlockState::orphaned;
            e.event = "block_reorganized_out";
            e.observation = ReconciliationObservation::canonical_replaced;
            e.canonical = false;
            e.confirmations = 0;
            e.chain_height = cd.height + 20;
            e.depth = 19;
            cmd.chain_evidence = e;
            return write_cmd(invalid, std::move(cmd));
        };
        const auto zero_result = attempt_invalid(Hash32{});
        check(zero_result.status == WS::rejected_precondition &&
                  zero_result.error.find("distinct replacement") != std::string::npos,
              "canonical replacement evidence without replacement identity is refused");
        const auto same_result = attempt_invalid(cd.hash);
        check(same_result.status == WS::rejected_precondition &&
                  same_result.error.find("distinct replacement") != std::string::npos,
              "canonical replacement evidence with candidate as replacement is refused");
        check(invalid.counters().evidence == 1 && invalid.metrics().healthy,
              "refused invalid evidence writes leave storage unchanged");
        invalid.shutdown();
    }
    cleanup();
}

}  // namespace

int main(int argc, char** argv) {
    try {
        if (argc < 2)
            throw std::runtime_error("usage: mp-mp011a-r4d-tests <fixtures-dir>");
        const std::string dir = argv[1];
        const auto fx = load_fixture(dir + "/swap-mainnet-16276122.txt",
                                     dir + "/swap-mainnet-16276122.block");
        auto run = [](const char* name, auto&& fn) {
            try {
                fn();
            } catch (const std::exception& e) {
                throw std::runtime_error(std::string(name) + ": " + e.what());
            }
        };
        run("replacement-archived", [&] { test_unknown_hash_verified_replacement_archived(fx); });
        run("replacement-hot", [&] { test_unknown_hash_verified_replacement_hot(fx); });
        run("changing-hash", [&] { test_changing_replacement_hash_resets_streak(fx); });
        run("contradictions", [&] { test_contradictory_replacement_replies_never_orphan(fx); });
        run("disconnect-unsync", [&] { test_disconnection_and_unsync_reset_streak(fx); });
        run("rollback", [&] { test_chain_rollback_never_orphans(fx); });
        run("replacement-advance", [&] { test_replacement_completes_while_chain_advances(fx); });
        run("authority-loss-all", [&] { test_authority_loss_invalidates_all_pending_streaks(fx); });
        run("unsync-tick-all", [&] { test_unsynchronized_tick_invalidates_all_pending_streaks(fx); });
        run("unsync-status-all", [&] { test_unsynchronized_status_invalidates_all_pending_streaks(fx); });
        run("rollback-all", [&] { test_rollback_invalidates_all_pending_streaks(fx); });
        run("same-height-reorg-all", [&] { test_same_height_reorg_invalidates_all_pending_streaks(fx); });
        run("evidence-refusal", [&] { test_evidence_refusal_retry_hot_and_archived(fx); });
        run("restoration", [&] { test_canonical_restoration_after_replacement(fx); });
        run("saturation-recovery", [&] { test_archive_saturation_recovery(fx); });
        run("normal-telemetry", [&] { test_normal_paths_and_telemetry(fx); });
        run("durable-restart", [&] { test_durable_restart_and_evidence_persistence(fx); });
        run("schema-migration", [&] { test_schema_v5_to_v6_and_old_evidence(fx); });
        std::cout << "mp-mp011a-r4d-tests: " << checks << " checks passed\n";
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "mp-mp011a-r4d-tests FAIL: " << e.what() << '\n';
        return 1;
    }
}
