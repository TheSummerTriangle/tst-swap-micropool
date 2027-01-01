// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Swap MicroPool contributors
#include "test_support.hpp"
#include "server_test_support.hpp"
#include "alternative_proof_fixture.hpp"
#include "persistence_capture_rig.hpp"
#include "tst/micropool/block_lifecycle.hpp"
#include "tst/micropool/block_submission.hpp"
#include "tst/micropool/candidate_admission.hpp"
#include "tst/micropool/chain_rules.hpp"
#include "tst/micropool/daemon_rpc.hpp"
#include "tst/micropool/mock_chain.hpp"
#include "tst/micropool/protocol.hpp"
#include "tst/micropool/verification.hpp"

#include <deque>
#include <iostream>
#include <memory>
#include <optional>
#include <string>
#include <vector>

using namespace tst::micropool;
using namespace mp_server_test;

namespace {

constexpr std::uint64_t kFixtureHeight = 16276122;

struct ReceiptEnv {
    Nonce8Allocator allocator{0, 176515};
    JobRegistry registry{allocator, JobRegistryConfig{}};
    std::shared_ptr<const TemplateSnapshot> snapshot;
    SessionId session{};
    std::shared_ptr<const Job> job;
};


struct SubmitSetup {
    std::unique_ptr<Nonce8Allocator> allocator;
    std::unique_ptr<JobRegistry> registry;
    std::shared_ptr<const TemplateSnapshot> snapshot;
    std::optional<VerificationReceipt> receipt;
    CandidateBlockResult built;
    SessionId session{};
    Job job{};
    FreshChainState chain;
    Hash32 expected_hash{};
    std::uint64_t height = 0;
    Hash32 previous_hash{};

    explicit SubmitSetup(const FixtureData& fixture,
                         std::uint32_t first_sequence = 176515,
                         bool expire_job_before_verification = false) {
        allocator = std::make_unique<Nonce8Allocator>(0, first_sequence);
        registry = std::make_unique<JobRegistry>(*allocator);
        const auto parsed = parse_block_template(fixture.block);
        if (!parsed) throw std::runtime_error("fixture block parse failed");
        height = parsed.value.coinbase_height;
        previous_hash = parsed.value.header.previous_hash;
        TemplatePublication pub = fixture_publication(fixture, "fixture-mp005");
        const auto admitted = admit_block_template(
            pub.template_id, pub.block_template_blob, pub.block_hashing_blob,
            pub.metadata);
        if (!admitted) throw std::runtime_error("fixture template admission failed");
        snapshot = admitted.snapshot;
        auto opened = registry->open_session("mp005-worker.1");
        if (opened.status != SessionOpenStatus::opened)
            throw std::runtime_error("open_session failed");
        session = opened.session;
        IssueJobRequest issue;
        issue.session = session;
        issue.template_ref = snapshot;
        issue.share_difficulty = fixture.difficulty;
        issue.issued_unix_ms = 1;
        auto issued = registry->issue(issue);
        if (issued.status != IssueStatus::issued || !issued.job)
            throw std::runtime_error("issue failed");
        job = *issued.job;
        if (expire_job_before_verification)
            (void)registry->expire_active_job(session);
        SubmissionRequest submit;
        submit.session = session;
        submit.wire_id = job.wire_id;
        submit.height = job.height;
        submit.nonce = fixture.nonce;
        submit.proof = fixture.proof;
        receipt.emplace(begin_and_evaluate_submission(*registry, submit));
        if (!receipt->network_candidate())
            throw std::runtime_error("fixture proof did not yield network candidate");
        built = construct_block_from_receipt(*registry, *receipt);
        if (!built) throw std::runtime_error("fixture candidate construction failed");
        expected_hash = built.value.block_hash;
        chain.tip_known = true;
        chain.tip_authorized = true;
        chain.synchronized = true;
        chain.tip_height = height;
        chain.top_hash = previous_hash;
        chain.next_difficulty = fixture.difficulty;
        chain.observed_ms = 1000;
        chain.has_tip_deadline = true;
        chain.tip_deadline_ms = 1000000;
        chain.authority_generation = 1;
        chain.daemon_generation = 1;
        chain.current_template = TemplateLeaseIdentity{
            snapshot->template_id(), snapshot->content_digest()};
    }
};

SubmissionRpcResult accepted_result(const SubmissionRpcCommand& command) {
    SubmissionRpcResult result;
    result.session_id = command.session_id;
    result.controller_lifetime = command.controller_lifetime;
    result.generation = command.generation;
    result.candidate_key = command.candidate_key;
    result.stage = command.stage;
    result.kind = command.kind;
    result.candidate_hash = command.candidate_hash;
    result.request_fully_sent = true;
    result.response_received = true;
    result.submission_outcome = SubmissionTransportOutcome::accepted;
    result.submit_status = "OK";
    return result;
}

SubmissionRpcResult rejected_result(const SubmissionRpcCommand& command,
                                    std::int64_t code) {
    SubmissionRpcResult result;
    result.session_id = command.session_id;
    result.controller_lifetime = command.controller_lifetime;
    result.generation = command.generation;
    result.candidate_key = command.candidate_key;
    result.stage = command.stage;
    result.kind = command.kind;
    result.candidate_hash = command.candidate_hash;
    result.request_fully_sent = true;
    result.response_received = true;
    result.error = RpcError::rpc_error;
    result.rpc_error_code = code;
    result.submission_outcome = SubmissionTransportOutcome::rejected;
    return result;
}

SubmissionRpcResult failed_status_result(const SubmissionRpcCommand& command,
                                          RpcError error) {
    SubmissionRpcResult result;
    result.session_id = command.session_id;
    result.controller_lifetime = command.controller_lifetime;
    result.generation = command.generation;
    result.candidate_key = command.candidate_key;
    result.stage = command.stage;
    result.kind = command.kind;
    result.candidate_hash = command.candidate_hash;
    result.request_fully_sent = true;
    result.response_received = false;
    result.error = error;
    result.detail = "synthetic_status_failure";
    return result;
}

SubmissionRpcResult unknown_result(const SubmissionRpcCommand& command) {
    SubmissionRpcResult result;
    result.session_id = command.session_id;
    result.controller_lifetime = command.controller_lifetime;
    result.generation = command.generation;
    result.candidate_key = command.candidate_key;
    result.stage = command.stage;
    result.kind = command.kind;
    result.candidate_hash = command.candidate_hash;
    result.request_fully_sent = true;
    result.response_received = false;
    result.error = RpcError::timeout;
    result.detail = "synthetic_unknown";
    result.transmission_started = true;
    result.submission_outcome = SubmissionTransportOutcome::unknown;
    return result;
}

SubmissionRpcResult not_sent_result(const SubmissionRpcCommand& command) {
    SubmissionRpcResult result;
    result.session_id = command.session_id;
    result.controller_lifetime = command.controller_lifetime;
    result.generation = command.generation;
    result.candidate_key = command.candidate_key;
    result.stage = command.stage;
    result.kind = command.kind;
    result.candidate_hash = command.candidate_hash;
    result.request_fully_sent = false;
    result.response_received = false;
    result.error = RpcError::connect_refused;
    result.submission_outcome = SubmissionTransportOutcome::not_submitted;
    return result;
}

SubmissionRpcResult info_result(const SubmissionRpcCommand& command,
                                std::uint64_t chain_height,
                                const Hash32& top_hash) {
    SubmissionRpcResult result;
    result.session_id = command.session_id;
    result.controller_lifetime = command.controller_lifetime;
    result.generation = command.generation;
    result.candidate_key = command.candidate_key;
    result.stage = command.stage;
    result.kind = command.kind;
    result.candidate_hash = command.candidate_hash;
    result.request_fully_sent = true;
    result.response_received = true;
    GetInfoResult info;
    info.height = chain_height;
    info.target_height = chain_height;
    info.top_block_hash = top_hash;
    info.top_block_hash_hex = encode_hex(
        std::span<const std::uint8_t>(top_hash.data(), top_hash.size()));
    info.difficulty = UInt128::from_u64(2);
    info.outgoing_connections_count = 1;
    info.offline = false;
    info.untrusted = false;
    result.info = info;
    return result;
}

SubmissionRpcResult header_result(const SubmissionRpcCommand& command,
                                  std::uint64_t height, const Hash32& hash,
                                  const Hash32& prev_hash,
                                  std::uint64_t depth, bool orphan) {
    SubmissionRpcResult result;
    result.session_id = command.session_id;
    result.controller_lifetime = command.controller_lifetime;
    result.generation = command.generation;
    result.candidate_key = command.candidate_key;
    result.stage = command.stage;
    result.kind = command.kind;
    result.candidate_hash = command.candidate_hash;
    result.request_fully_sent = true;
    result.response_received = true;
    BlockHeaderResult header;
    header.height = height;
    header.hash = hash;
    header.prev_hash = prev_hash;
    header.depth = depth;
    header.orphan_status = orphan;
    header.untrusted = false;
    header.difficulty = UInt128::from_u64(2);
    result.header = header;
    return result;
}

struct ControllerRig {
    std::vector<SubmissionRpcCommand> commands;
    std::vector<std::string> log_events;
    std::unique_ptr<BlockSubmissionController> controller;
    bool fail_sink = false;

    void init(const JobRegistry& registry, bool submission_enabled = true,
              BlockLifecycleLimits limits = {}, std::uint64_t session_id = 7) {
        commands.clear();
        log_events.clear();
        controller = std::make_unique<BlockSubmissionController>(
            registry, limits, submission_enabled,
            [this](const SubmissionRpcCommand& command, std::string& error) {
                if (fail_sink) {
                    error = "synthetic_sink_failure";
                    return false;
                }
                commands.push_back(command);
                return true;
            },
            BlockLifecycleLogSink{
                [this](const std::string& event, const std::string&) {
                    log_events.push_back(event);
                }},
            session_id);
    }

    std::size_t count_logs(const std::string& event) const {
        std::size_t count = 0;
        for (const auto& entry : log_events)
            if (entry == event) ++count;
        return count;
    }
};

void pump_once(ControllerRig& rig, std::uint64_t now,
               const FreshChainState& chain, bool allow_submission = true) {
    rig.commands.clear();
    rig.controller->tick(now, chain, allow_submission);
}

void pump_until_command(ControllerRig& rig, std::uint64_t& now,
                        const FreshChainState& chain,
                        SubmissionRpcKind kind, int max_iterations = 8) {
    for (int i = 0; i < max_iterations; ++i) {
        pump_once(rig, now, chain);
        if (!rig.commands.empty() && rig.commands.front().kind == kind) return;
        now += 1;
    }
    throw std::runtime_error("expected controller command not emitted");
}

void complete_reconciliation_to_canonical(
    ControllerRig& rig, std::uint64_t& now, const FreshChainState& chain,
    std::uint64_t candidate_height, const Hash32& candidate_hash,
    std::uint64_t chain_height, const Hash32& top_hash, bool matured_expected) {
    // get_info
    pump_until_command(rig, now, chain, SubmissionRpcKind::get_info);
    auto cmd = rig.commands.front();
    rig.controller->on_result(info_result(cmd, chain_height, top_hash), now);
    // header by hash
    ++now;
    pump_until_command(rig, now, chain, SubmissionRpcKind::get_block_header_by_hash);
    cmd = rig.commands.front();
    const std::uint64_t depth = chain_height > candidate_height
                                    ? chain_height - candidate_height - 1
                                    : 0;
    rig.controller->on_result(
        header_result(cmd, candidate_height, candidate_hash, Hash32{}, depth, false),
        now);
    // header by height
    ++now;
    pump_until_command(rig, now, chain, SubmissionRpcKind::get_block_header_by_height);
    cmd = rig.commands.front();
    rig.controller->on_result(
        header_result(cmd, candidate_height, candidate_hash, Hash32{}, depth, false),
        now);
    // final fresh status consistency check
    ++now;
    pump_until_command(rig, now, chain, SubmissionRpcKind::get_info);
    cmd = rig.commands.front();
    rig.controller->on_result(info_result(cmd, chain_height, top_hash), now);
    (void)matured_expected;
}

void test_lifecycle_extended(mp_test::Runner& test) {
    {
        BlockLifecycle lifecycle;
        MP_CHECK(test, lifecycle.apply(BlockEvent::locally_verified));
        MP_CHECK(test, lifecycle.apply(BlockEvent::constructed));
        MP_CHECK(test, lifecycle.state() == BlockState::constructed);
        MP_CHECK(test, lifecycle.apply(BlockEvent::pending_durable_admission));
        MP_CHECK(test, lifecycle.state() == BlockState::pending_durable_admission);
        MP_CHECK(test, lifecycle.apply(BlockEvent::admitted));
        MP_CHECK(test, lifecycle.state() == BlockState::admitted);
        // submission_pending must come from admitted (not awaiting_eligibility)
        MP_CHECK(test, lifecycle.apply(BlockEvent::submission_pending));
        MP_CHECK(test, lifecycle.state() == BlockState::submission_pending);
        MP_CHECK(test, lifecycle.apply(BlockEvent::submission_attempted));
        MP_EQ(test, lifecycle.submission_attempts(), 1u);
        MP_CHECK(test, lifecycle.apply(BlockEvent::submission_not_sent));
        MP_CHECK(test, lifecycle.state() == BlockState::submission_not_sent);
        MP_CHECK(test, !lifecycle.can_retry_submission());
    }
    {
        BlockLifecycle lifecycle;
        MP_CHECK(test, lifecycle.apply(BlockEvent::locally_verified));
        MP_CHECK(test, lifecycle.apply(BlockEvent::submission_attempted));
        MP_CHECK(test, lifecycle.apply(BlockEvent::submission_accepted));
        MP_CHECK(test, lifecycle.apply(BlockEvent::block_confirmed));
        MP_CHECK(test, lifecycle.apply(BlockEvent::block_matured));
        MP_CHECK(test, lifecycle.state() == BlockState::matured);
        // Official chain behavior permits matured-block reorganization.
        MP_CHECK(test, lifecycle.apply(BlockEvent::block_reorganized_out));
        MP_CHECK(test, lifecycle.state() == BlockState::orphaned);
        MP_CHECK(test, lifecycle.apply(BlockEvent::block_canonical_restored));
        MP_CHECK(test, lifecycle.state() == BlockState::confirmed);
        MP_CHECK(test, lifecycle.apply(BlockEvent::block_matured));
        MP_CHECK(test, lifecycle.state() == BlockState::matured);
        // Legacy old-event behavior remains terminal for compatibility.
        MP_CHECK(test, !lifecycle.apply(BlockEvent::block_orphaned));
    }
    {
        BlockLifecycle lifecycle;
        MP_CHECK(test, lifecycle.apply(BlockEvent::locally_verified));
        MP_CHECK(test, lifecycle.apply(BlockEvent::submission_attempted));
        MP_CHECK(test, lifecycle.apply(BlockEvent::submission_outcome_unknown));
        MP_CHECK(test, lifecycle.apply(BlockEvent::block_reorganized_out));
        MP_CHECK(test, lifecycle.state() == BlockState::orphaned);
        MP_CHECK(test, lifecycle.apply(BlockEvent::block_canonical_restored));
        MP_CHECK(test, lifecycle.state() == BlockState::confirmed);
    }
}

void test_candidate_authority_and_duplicates(mp_test::Runner& test,
                                             const FixtureData& fixture) {
    SubmitSetup setup(fixture);
    CandidateAdmissionGate gate(*setup.registry);
    CandidateAdmissionOutcome ok = gate.admit(
        *setup.receipt, setup.built, setup.chain, 2000, 11,
        std::optional<Hash32>{setup.expected_hash});
    MP_CHECK(test, ok.ok && ok.candidate != nullptr);
    MP_CHECK(test, ok.candidate->canonical_block_hash() == setup.expected_hash);
    MP_CHECK(test, ok.candidate->serialized_block() == fixture.block);
    MP_CHECK(test, ok.candidate->miner_tx_unlock_time() ==
                       setup.height + swap_coinbase_unlock_window);
    MP_CHECK(test, ok.candidate->admission_parent_class() ==
                       CandidateParentClass::current_parent_eligible);

    // Wrong expected fixture hash is rejected explicitly.
    auto bad_expected = setup.expected_hash;
    bad_expected[0] ^= 0x5a;
    auto rejected = gate.admit(*setup.receipt, setup.built, setup.chain, 2000, 12,
                               std::optional<Hash32>{bad_expected});
    MP_CHECK(test, !rejected.ok);

    // Modified serialized bytes are rejected.
    CandidateBlockResult tampered = setup.built;
    tampered.value.serialized_block.back() ^= 0xff;
    auto tampered_out = gate.admit(*setup.receipt, tampered, setup.chain, 2000, 13,
                                   std::optional<Hash32>{});
    MP_CHECK(test, !tampered_out.ok);

    // Foreign registry receipt is rejected.
    Nonce8Allocator other_allocator(0, 176515);
    JobRegistry other_registry(other_allocator);
    CandidateAdmissionGate other_gate(other_registry);
    auto foreign_result = CandidateAdmissionGate(*setup.registry).admit(
        *setup.receipt, setup.built, setup.chain, 2000, 14, std::nullopt);
    MP_CHECK(test, foreign_result.ok); // local gate accepts own registry
    auto crossed = other_gate.admit(*setup.receipt, setup.built, setup.chain,
                                    2000, 15, std::nullopt);
    MP_CHECK(test, !crossed.ok);

    // Public CandidateRecord fields alone cannot authorize submission: only
    // the gate's opaque admitted candidate is accepted by the controller.
    ControllerRig rig;
    rig.init(*setup.registry);
    const auto admitted = rig.controller->admit_candidate(
        *setup.receipt, setup.built, setup.chain, 2000,
        std::optional<Hash32>{setup.expected_hash});
    MP_CHECK(test, admitted.status == CandidateLedgerStatus::admitted);
    const auto duplicate = rig.controller->admit_candidate(
        *setup.receipt, setup.built, setup.chain, 2000,
        std::optional<Hash32>{setup.expected_hash});
    MP_CHECK(test, duplicate.status == CandidateLedgerStatus::duplicate);
    MP_EQ(test, rig.controller->metrics().cumulative.duplicate_candidates, 1u);
    MP_EQ(test, rig.controller->metrics().current.total_candidates, 1u);
    // Duplicate must not create a second submission attempt.
    pump_once(rig, 2000, setup.chain);
    MP_EQ(test, rig.commands.size(), 1u);
    MP_CHECK(test, rig.commands.front().kind == SubmissionRpcKind::submit_block);
    MP_EQ(test, rig.commands.front().block_hex, encode_hex(fixture.block));
    const auto accepted = accepted_result(rig.commands.front());
    rig.controller->on_result(accepted, 2001);
    // Re-admit the same candidate after acceptance; still no resubmission.
    const auto duplicate2 = rig.controller->admit_candidate(
        *setup.receipt, setup.built, setup.chain, 2002,
        std::optional<Hash32>{setup.expected_hash});
    MP_CHECK(test, duplicate2.status == CandidateLedgerStatus::duplicate);
    rig.commands.clear();
    rig.controller->tick(2003, setup.chain, false);
    for (const auto& cmd : rig.commands)
        MP_CHECK(test, cmd.kind != SubmissionRpcKind::submit_block);
}

void test_alternative_proofs_share_block_identity(mp_test::Runner& test,
                                                  const FixtureData& fixture) {
    // MP-008D1 O-2: canonical block identity covers the hashing blob, not the
    // search nonce or proof. A second valid proof on the same job/template is
    // an alternative solution of the first block identity: recognized,
    // counted, never replacing the first candidate and never scheduling a
    // second submission. Both fixture proofs meet network difficulty 2.
    SubmitSetup setup(fixture);
    SubmissionRequest alt_request;
    alt_request.session = setup.receipt->session();
    alt_request.wire_id = setup.receipt->wire_id();
    alt_request.height = setup.receipt->height();
    alt_request.nonce = mp_test::fixture22_alternative_nonce;
    alt_request.proof = mp_test::fixture22_alternative_proof;
    const auto alt_receipt =
        begin_and_evaluate_submission(*setup.registry, alt_request);
    MP_CHECK(test, alt_receipt.disposition() == SubmissionDisposition::reserved);
    MP_CHECK(test, alt_receipt.exact_binding());
    MP_CHECK(test, alt_receipt.network_candidate());
    MP_CHECK(test, alt_receipt.proof().outcome ==
                       VerificationOutcome::network_block_candidate);
    const auto alt_built = construct_block_from_receipt(*setup.registry, alt_receipt);
    MP_CHECK(test, bool(alt_built));
    if (!alt_built) return;
    MP_CHECK(test, alt_built.value.block_hash == setup.built.value.block_hash);
    MP_CHECK(test, alt_built.value.hashing_blob == setup.built.value.hashing_blob);
    MP_CHECK(test, alt_built.value.pow_hash != setup.built.value.pow_hash);
    MP_CHECK(test, alt_built.value.cycle_digest != setup.built.value.cycle_digest);
    MP_CHECK(test, alt_built.value.serialized_block !=
                       setup.built.value.serialized_block);

    ControllerRig rig;
    rig.init(*setup.registry, true);
    const auto first = rig.controller->admit_candidate(
        *setup.receipt, setup.built, setup.chain, 2000,
        std::optional<Hash32>{setup.expected_hash});
    MP_CHECK(test, first.status == CandidateLedgerStatus::admitted);
    const auto alternative = rig.controller->admit_candidate(
        alt_receipt, alt_built, setup.chain, 2000,
        std::optional<Hash32>{setup.expected_hash});
    MP_CHECK(test, alternative.status == CandidateLedgerStatus::alternative_proof);
    MP_EQ(test, alternative.admission_sequence, first.admission_sequence);
    auto metrics = rig.controller->metrics();
    MP_EQ(test, metrics.cumulative.alternative_proofs, 1u);
    MP_EQ(test, metrics.cumulative.identity_conflicts, 0u);
    MP_EQ(test, metrics.cumulative.duplicate_candidates, 0u);
    MP_EQ(test, metrics.cumulative.candidates_admitted, 1u);
    MP_EQ(test, metrics.current.total_candidates, 1u);
    MP_EQ(test, metrics.current.dedup_identities, 1u);
    auto snaps = rig.controller->snapshots();
    MP_EQ(test, snaps.size(), 1u);
    if (snaps.size() == 1) {
        MP_CHECK(test, snaps[0].block_hash == setup.expected_hash);
        MP_CHECK(test, snaps[0].pow_hash == setup.built.value.pow_hash);
        MP_EQ(test, snaps[0].search_nonce, fixture.nonce);
    }

    // Exactly one submission command for the first candidate; the alternative
    // creates no second attempt, even after completion and further ticks.
    pump_once(rig, 2000, setup.chain);
    MP_EQ(test, rig.commands.size(), 1u);
    if (!rig.commands.empty()) {
        MP_CHECK(test, rig.commands.front().kind == SubmissionRpcKind::submit_block);
        MP_EQ_STRING(test, rig.commands.front().block_hex, encode_hex(fixture.block));
        rig.controller->on_result(accepted_result(rig.commands.front()), 2001);
    }
    rig.commands.clear();
    rig.controller->tick(2002, setup.chain, true);
    for (const auto& command : rig.commands)
        MP_CHECK(test, command.kind != SubmissionRpcKind::submit_block);
    MP_EQ(test, rig.controller->metrics().cumulative.submission_attempts, 1u);

    // Repeated delivery of the alternative remains non-admitting; exact repeat
    // of the first proof remains a duplicate; the first candidate is intact.
    const auto alternative_again = rig.controller->admit_candidate(
        alt_receipt, alt_built, setup.chain, 2003,
        std::optional<Hash32>{setup.expected_hash});
    MP_CHECK(test, alternative_again.status ==
                       CandidateLedgerStatus::alternative_proof);
    const auto duplicate = rig.controller->admit_candidate(
        *setup.receipt, setup.built, setup.chain, 2004,
        std::optional<Hash32>{setup.expected_hash});
    MP_CHECK(test, duplicate.status == CandidateLedgerStatus::duplicate);
    metrics = rig.controller->metrics();
    MP_EQ(test, metrics.current.total_candidates, 1u);
    MP_EQ(test, metrics.cumulative.submission_attempts, 1u);
    snaps = rig.controller->snapshots();
    MP_EQ(test, snaps.size(), 1u);
    if (snaps.size() == 1)
        MP_CHECK(test, snaps[0].pow_hash == setup.built.value.pow_hash);
}

void test_eligibility_parent_invalidation_and_same_parent(mp_test::Runner& test,
                                                          const FixtureData& fixture) {
    SubmitSetup setup(fixture);
    ControllerRig rig;
    rig.init(*setup.registry);
    MP_CHECK(test, rig.controller->admit_candidate(
        *setup.receipt, setup.built, setup.chain, 2000,
        std::optional<Hash32>{setup.expected_hash}).status ==
        CandidateLedgerStatus::admitted);
    // Tip changed between verification/admission and attempted submission.
    FreshChainState moved = setup.chain;
    moved.tip_height = setup.height + 1;
    moved.top_hash = Hash32{};
    moved.top_hash.fill(0x11);
    pump_once(rig, 2001, moved);
    for (const auto& cmd : rig.commands)
        MP_CHECK(test, cmd.kind != SubmissionRpcKind::submit_block);
    auto metrics = rig.controller->metrics();
    MP_CHECK(test, metrics.cumulative.eligibility_failures >= 1u);
    MP_CHECK(test, metrics.current.awaiting_eligibility == 1u);
    // Incompatible parent never authorizes submission.
    pump_once(rig, 2102, moved);
    for (const auto& cmd : rig.commands)
        MP_CHECK(test, cmd.kind != SubmissionRpcKind::submit_block);
    // Unknown parent never authorizes submission.
    FreshChainState unknown = setup.chain;
    unknown.tip_known = false;
    unknown.tip_authorized = false;
    pump_once(rig, 2500, unknown);
    for (const auto& cmd : rig.commands)
        MP_CHECK(test, cmd.kind != SubmissionRpcKind::submit_block);
    // Same-parent superseded template remains eligible for mock submission.
    FreshChainState same_parent = setup.chain;
    same_parent.current_template = TemplateLeaseIdentity{
        "different-same-parent-template", Hash32{}};
    pump_once(rig, 3000, same_parent);
    MP_EQ(test, rig.commands.size(), 1u);
    MP_CHECK(test, rig.commands.front().kind == SubmissionRpcKind::submit_block);
}

void test_eligibility_retry_context_and_deduplication(mp_test::Runner& test,
                                                       const FixtureData& fixture) {
    SubmitSetup setup(fixture);
    BlockLifecycleLimits limits;
    limits.eligibility_retry_ms = 10;
    ControllerRig rig;
    rig.init(*setup.registry, true, limits);
    MP_CHECK(test, rig.controller->admit_candidate(
        *setup.receipt, setup.built, setup.chain, 2000,
        std::optional<Hash32>{setup.expected_hash}).status ==
        CandidateLedgerStatus::admitted);

    FreshChainState stale = setup.chain;
    stale.tip_height = setup.height + 1;
    stale.top_hash.fill(0x11);
    pump_once(rig, 2001, stale);
    auto metrics = rig.controller->metrics();
    MP_EQ(test, metrics.cumulative.eligibility_failures, 1u);
    MP_EQ(test, metrics.current.current_eligibility_failures, 1u);
    MP_CHECK(test, format_block_lifecycle_metrics(metrics).find(
                       "\"current_eligibility_failures\":1") != std::string::npos);
    MP_EQ(test, rig.count_logs("candidate_eligibility_failed"), 1u);
    // Failed candidates wake on chain/authority changes, not the retry timer.
    MP_CHECK(test, rig.controller->next_wake_ms(2001) > 2011u);

    // Repeated polls under the same context are suppressed entirely.
    for (std::uint64_t now = 2011; now <= 2201; now += 10) {
        pump_once(rig, now, stale);
        MP_CHECK(test, rig.commands.empty());
        MP_EQ(test, rig.controller->metrics().cumulative.eligibility_failures, 1u);
        MP_EQ(test, rig.count_logs("candidate_eligibility_failed"), 1u);
    }

    // A changed chain context is re-evaluated once, but the same failure
    // reason stays part of the same episode (no counter or log growth).
    FreshChainState stale2 = stale;
    stale2.tip_height = setup.height + 2;
    stale2.top_hash.fill(0x22);
    pump_once(rig, 2300, stale2);
    MP_CHECK(test, rig.commands.empty());
    metrics = rig.controller->metrics();
    MP_EQ(test, metrics.cumulative.eligibility_failures, 1u);
    MP_EQ(test, rig.count_logs("candidate_eligibility_failed"), 1u);
    MP_CHECK(test, rig.controller->snapshots()[0].last_eligibility_failure ==
                       "incompatible_parent");
    MP_CHECK(test, rig.controller->next_wake_ms(2300) > 2310u);

    // A different failure reason starts a new counted/logged episode.
    FreshChainState unknown = setup.chain;
    unknown.tip_known = false;
    unknown.tip_authorized = false;
    pump_once(rig, 2400, unknown);
    MP_CHECK(test, rig.commands.empty());
    metrics = rig.controller->metrics();
    MP_EQ(test, metrics.cumulative.eligibility_failures, 2u);
    MP_EQ(test, rig.count_logs("candidate_eligibility_failed"), 2u);
    MP_CHECK(test, rig.controller->snapshots()[0].last_eligibility_failure ==
                       "tip_unknown");
    pump_once(rig, 2500, unknown);
    MP_EQ(test, rig.controller->metrics().cumulative.eligibility_failures, 2u);
    MP_EQ(test, rig.count_logs("candidate_eligibility_failed"), 2u);

    // Recovering to the original parent submits the retained candidate.
    pump_once(rig, 2600, setup.chain);
    MP_EQ(test, rig.commands.size(), 1u);
    MP_CHECK(test, rig.commands.front().kind == SubmissionRpcKind::submit_block);
    MP_EQ(test, rig.controller->metrics().current.current_eligibility_failures, 0u);
}

// MP-REL-002R1 (A1): daemon status generations and rolling authority
// deadlines refresh on every poll of an unchanged tip. They must not trigger
// eligibility re-evaluation, while authority expiry and renewal still do.
void test_eligibility_unchanged_tip_refresh_and_authority_expiry(
    mp_test::Runner& test, const FixtureData& fixture) {
    SubmitSetup setup(fixture);
    BlockLifecycleLimits limits;
    limits.eligibility_retry_ms = 10;
    ControllerRig rig;
    rig.init(*setup.registry, true, limits);
    MP_CHECK(test, rig.controller->admit_candidate(
        *setup.receipt, setup.built, setup.chain, 2000,
        std::optional<Hash32>{setup.expected_hash}).status ==
        CandidateLedgerStatus::admitted);

    FreshChainState stale = setup.chain;
    stale.tip_height = setup.height + 1;
    stale.top_hash.fill(0x11);
    stale.tip_deadline_ms = 3000;
    stale.daemon_generation = 2;
    pump_once(rig, 2001, stale);
    MP_EQ(test, rig.controller->metrics().cumulative.eligibility_evaluations, 1u);
    MP_EQ(test, rig.controller->metrics().cumulative.eligibility_failures, 1u);
    // The only wake for a failed candidate is its authority lease deadline.
    MP_EQ(test, rig.controller->next_wake_ms(2001), 3000u);

    FreshChainState refreshed = stale;
    for (std::uint64_t i = 1; i <= 5; ++i) {
        refreshed.daemon_generation = 2 + i;
        refreshed.tip_deadline_ms = 3000 + 100 * i;
        refreshed.observed_ms = 2001 + 100 * i;
        pump_once(rig, 2001 + 100 * i, refreshed);
        MP_CHECK(test, rig.commands.empty());
        MP_EQ(test, rig.controller->metrics().cumulative.eligibility_evaluations, 1u);
        MP_EQ(test, rig.controller->metrics().cumulative.eligibility_failures, 1u);
        MP_EQ(test, rig.count_logs("candidate_eligibility_failed"), 1u);
    }
    // The wake follows the refreshed lease deadline.
    MP_EQ(test, rig.controller->next_wake_ms(2501), 3500u);

    // Authority expires on the unchanged tip: a genuine context transition.
    pump_once(rig, 3500, refreshed);
    MP_CHECK(test, rig.commands.empty());
    MP_EQ(test, rig.controller->metrics().cumulative.eligibility_evaluations, 2u);
    MP_EQ(test, rig.controller->metrics().cumulative.eligibility_failures, 2u);
    MP_CHECK(test, rig.controller->snapshots()[0].last_eligibility_failure ==
                       "tip_authority_expired");
    MP_CHECK(test, rig.controller->next_wake_ms(3500) > 3510u);
    pump_once(rig, 3600, refreshed);
    MP_EQ(test, rig.controller->metrics().cumulative.eligibility_evaluations, 2u);

    // Authority renewed for the same tip: re-evaluated once and the original
    // failure reason starts a new episode (reason transition).
    FreshChainState renewed = refreshed;
    renewed.tip_deadline_ms = 9000;
    renewed.daemon_generation = 20;
    pump_once(rig, 3700, renewed);
    MP_EQ(test, rig.controller->metrics().cumulative.eligibility_evaluations, 3u);
    MP_EQ(test, rig.controller->metrics().cumulative.eligibility_failures, 3u);
    MP_CHECK(test, rig.controller->snapshots()[0].last_eligibility_failure ==
                       "incompatible_parent");
    renewed.daemon_generation = 21;
    renewed.tip_deadline_ms = 9100;
    pump_once(rig, 3800, renewed);
    MP_EQ(test, rig.controller->metrics().cumulative.eligibility_evaluations, 3u);
    MP_EQ(test, rig.count_logs("candidate_eligibility_failed"), 3u);

    // A same-tip refresh of the original parent still submits (no lost
    // candidate): the context differs from the failed one.
    FreshChainState good = setup.chain;
    good.daemon_generation = 30;
    pump_once(rig, 3900, good);
    MP_EQ(test, rig.commands.size(), 1u);
    MP_CHECK(test, rig.commands.front().kind == SubmissionRpcKind::submit_block);
}

// MP-REL-002R1 (A3/A4): pending deferrals versus genuine failures, and gauge
// clearance on stale archival without discarding a recoverable candidate.
void test_eligibility_gauge_classification_and_archival(
    mp_test::Runner& test, const FixtureData& fixture) {
    SubmitSetup setup(fixture);
    BlockLifecycleLimits limits;
    limits.eligibility_retry_ms = 10;
    ControllerRig rig;
    rig.init(*setup.registry, true, limits);
    MP_CHECK(test, rig.controller->admit_candidate(
        *setup.receipt, setup.built, setup.chain, 2000,
        std::optional<Hash32>{setup.expected_hash}).status ==
        CandidateLedgerStatus::admitted);

    // Same parent but an inconsistent (zero) network difficulty is genuine.
    FreshChainState inconsistent = setup.chain;
    inconsistent.next_difficulty = UInt128{};
    pump_once(rig, 2001, inconsistent);
    auto metrics = rig.controller->metrics();
    MP_EQ(test, metrics.current.current_eligibility_failures, 1u);
    MP_EQ(test, metrics.current.genuine_eligibility_failures, 1u);
    MP_CHECK(test, rig.controller->snapshots()[0].last_eligibility_failure ==
                       "network_difficulty_mismatch");
    MP_CHECK(test, format_block_lifecycle_metrics(metrics).find(
                       "\"genuine_eligibility_failures\":1") != std::string::npos);

    // An incompatible parent is a normal pending deferral.
    FreshChainState stale = setup.chain;
    stale.tip_height = setup.height + 1;
    stale.top_hash.fill(0x11);
    pump_once(rig, 2100, stale);
    metrics = rig.controller->metrics();
    MP_EQ(test, metrics.current.current_eligibility_failures, 1u);
    MP_EQ(test, metrics.current.genuine_eligibility_failures, 0u);

    // Far beyond the stale depth but without tip authority: retained so a
    // reorganization can still recover it.
    FreshChainState far_unauthorized = setup.chain;
    far_unauthorized.tip_height = setup.height + limits.stale_candidate_depth + 2;
    far_unauthorized.top_hash.fill(0x22);
    far_unauthorized.tip_authorized = false;
    pump_once(rig, 2200, far_unauthorized);
    metrics = rig.controller->metrics();
    MP_EQ(test, metrics.current.total_candidates, 1u);
    MP_EQ(test, metrics.current.current_eligibility_failures, 1u);
    MP_EQ(test, metrics.current.genuine_eligibility_failures, 0u);
    MP_CHECK(test, rig.controller->snapshots()[0].last_eligibility_failure ==
                       "tip_not_authorized");

    // Just inside the depth with authority: still retained.
    FreshChainState at_depth = far_unauthorized;
    at_depth.tip_authorized = true;
    at_depth.tip_height = setup.height + limits.stale_candidate_depth;
    pump_once(rig, 2300, at_depth);
    MP_EQ(test, rig.controller->metrics().current.total_candidates, 1u);

    // Authoritatively obsolete: archived, and the live gauge clears while the
    // cumulative episode count remains.
    FreshChainState obsolete = at_depth;
    obsolete.tip_height = setup.height + limits.stale_candidate_depth + 1;
    pump_once(rig, 2400, obsolete);
    metrics = rig.controller->metrics();
    MP_EQ(test, metrics.current.total_candidates, 0u);
    MP_EQ(test, metrics.current.archived_summaries, 1u);
    MP_EQ(test, metrics.current.current_eligibility_failures, 0u);
    MP_EQ(test, metrics.current.genuine_eligibility_failures, 0u);
    MP_CHECK(test, metrics.cumulative.eligibility_failures >= 3u);
    MP_CHECK(test, rig.commands.empty());
}

void test_submission_outcomes_and_duplicate_suppression(mp_test::Runner& test,
                                                        const FixtureData& fixture) {
    {
        SubmitSetup setup(fixture);
        ControllerRig rig;
        rig.init(*setup.registry);
        MP_CHECK(test, rig.controller->admit_candidate(
            *setup.receipt, setup.built, setup.chain, 2000,
            std::optional<Hash32>{setup.expected_hash}).status ==
            CandidateLedgerStatus::admitted);
        pump_once(rig, 2000, setup.chain);
        MP_EQ(test, rig.commands.size(), 1u);
        auto cmd = rig.commands.front();
        MP_EQ(test, rig.controller->metrics().cumulative.submission_attempts, 1u);
        rig.controller->on_result(accepted_result(cmd), 2001);
        auto snaps = rig.controller->snapshots();
        MP_EQ(test, snaps.size(), 1u);
        MP_CHECK(test, snaps[0].state == BlockState::accepted);
        auto metrics = rig.controller->metrics();
        MP_EQ(test, metrics.cumulative.daemon_accepted, 1u);
        MP_EQ(test, metrics.current.daemon_accepted, 1u);
        MP_EQ(test, metrics.cumulative.confirmed_blocks, 0u);
        MP_EQ(test, metrics.cumulative.matured_blocks, 0u);
    }
    {
        SubmitSetup setup(fixture);
        ControllerRig rig;
        rig.init(*setup.registry);
        MP_CHECK(test, rig.controller->admit_candidate(
            *setup.receipt, setup.built, setup.chain, 2000,
            std::optional<Hash32>{setup.expected_hash}).status ==
            CandidateLedgerStatus::admitted);
        pump_once(rig, 2000, setup.chain);
        auto cmd = rig.commands.front();
        rig.controller->on_result(rejected_result(cmd, -7), 2001);
        auto metrics = rig.controller->metrics();
        MP_EQ(test, metrics.cumulative.daemon_rejected, 1u);
        MP_CHECK(test, rig.controller->snapshots()[0].state == BlockState::rejected);
    }
    {
        SubmitSetup setup(fixture);
        ControllerRig rig;
        rig.init(*setup.registry);
        MP_CHECK(test, rig.controller->admit_candidate(
            *setup.receipt, setup.built, setup.chain, 2000,
            std::optional<Hash32>{setup.expected_hash}).status ==
            CandidateLedgerStatus::admitted);
        pump_once(rig, 2000, setup.chain);
        auto cmd = rig.commands.front();
        rig.controller->on_result(not_sent_result(cmd), 2001);
        auto metrics = rig.controller->metrics();
        MP_EQ(test, metrics.cumulative.submission_not_sent, 1u);
        MP_CHECK(test, rig.controller->snapshots()[0].state ==
                           BlockState::submission_not_sent);
        // No automatic retry.
        for (std::uint64_t t = 2002; t < 2600; t += 50) {
            pump_once(rig, t, setup.chain);
            for (const auto& c : rig.commands)
                MP_CHECK(test, c.kind != SubmissionRpcKind::submit_block);
        }
    }
    {
        SubmitSetup setup(fixture);
        ControllerRig rig;
        rig.init(*setup.registry);
        MP_CHECK(test, rig.controller->admit_candidate(
            *setup.receipt, setup.built, setup.chain, 2000,
            std::optional<Hash32>{setup.expected_hash}).status ==
            CandidateLedgerStatus::admitted);
        pump_once(rig, 2000, setup.chain);
        auto cmd = rig.commands.front();
        rig.controller->on_result(unknown_result(cmd), 2001);
        MP_CHECK(test, rig.controller->snapshots()[0].state ==
                           BlockState::unknown_outcome);
        // Reconciliation absence never authorizes a retry or duplicate submit.
        std::uint64_t now = 2002;
        for (int cycle = 0; cycle < 3; ++cycle) {
            pump_until_command(rig, now, setup.chain, SubmissionRpcKind::get_info);
            cmd = rig.commands.front();
            rig.controller->on_result(
                info_result(cmd, setup.height + 1, setup.expected_hash), now);
            ++now;
            pump_until_command(rig, now, setup.chain,
                               SubmissionRpcKind::get_block_header_by_hash);
            cmd = rig.commands.front();
            SubmissionRpcResult absent;
            absent.session_id = cmd.session_id;
            absent.controller_lifetime = cmd.controller_lifetime;
            absent.generation = cmd.generation;
            absent.candidate_key = cmd.candidate_key;
            absent.stage = cmd.stage;
            absent.candidate_hash = cmd.candidate_hash;
            absent.kind = cmd.kind;
            absent.request_fully_sent = true;
            absent.response_received = true;
            absent.error = RpcError::rpc_error;
            absent.rpc_error_code = -5;
            rig.controller->on_result(absent, now);
            ++now;
            pump_until_command(rig, now, setup.chain, SubmissionRpcKind::get_info);
            cmd = rig.commands.front();
            rig.controller->on_result(
                info_result(cmd, setup.height + 1, setup.expected_hash), now);
            now += 200;
        }
        for (const auto& c : rig.commands)
            MP_CHECK(test, c.kind != SubmissionRpcKind::submit_block);
        MP_EQ(test, rig.controller->metrics().cumulative.submission_attempts, 1u);
        MP_CHECK(test, rig.controller->metrics().cumulative.reconciliation_absences >= 1u);
        MP_CHECK(test, rig.controller->snapshots()[0].state ==
                           BlockState::unknown_outcome);
    }
}

void test_confirmation_maturity_and_reorganizations(mp_test::Runner& test,
                                                    const FixtureData& fixture) {
    SubmitSetup setup(fixture);
    ControllerRig rig;
    rig.init(*setup.registry);
    MP_CHECK(test, rig.controller->admit_candidate(
        *setup.receipt, setup.built, setup.chain, 2000,
        std::optional<Hash32>{setup.expected_hash}).status ==
        CandidateLedgerStatus::admitted);
    std::uint64_t now = 2000;
    pump_once(rig, now, setup.chain);
    MP_EQ(test, rig.commands.size(), 1u);
    rig.controller->on_result(accepted_result(rig.commands.front()), now + 1);
    now += 2;
    const std::uint64_t height = setup.height;
    const Hash32 hash = setup.expected_hash;
    // Confirmation at chain height H+1, confirmations=1.
    complete_reconciliation_to_canonical(rig, now, setup.chain, height, hash,
                                         height + 1, hash, false);
    auto metrics = rig.controller->metrics();
    MP_EQ(test, metrics.cumulative.confirmed_blocks, 1u);
    MP_EQ(test, metrics.cumulative.matured_blocks, 0u);
    auto snaps = rig.controller->snapshots();
    MP_CHECK(test, snaps[0].state == BlockState::confirmed);
    MP_EQ(test, snaps[0].confirmations, 1u);
    MP_CHECK(test, snaps[0].canonical);
    // Confirmation growth: still confirmed, no new confirmed counter event.
    now += 200;
    complete_reconciliation_to_canonical(rig, now, setup.chain, height, hash,
                                         height + 10, hash, false);
    snaps = rig.controller->snapshots();
    MP_CHECK(test, snaps[0].state == BlockState::confirmed);
    MP_EQ(test, snaps[0].confirmations, 10u);
    MP_EQ(test, rig.controller->metrics().cumulative.confirmed_blocks, 1u);
    // Maturity at chain_height == coinbase unlock_time (height + 60), derived
    // from coinbase unlock semantics rather than a hardcoded count.
    now += 200;
    complete_reconciliation_to_canonical(rig, now, setup.chain, height, hash,
                                         height + swap_coinbase_unlock_window,
                                         hash, true);
    snaps = rig.controller->snapshots();
    MP_CHECK(test, snaps[0].state == BlockState::matured);
    MP_EQ(test, rig.controller->metrics().cumulative.matured_blocks, 1u);
    MP_CHECK(test, snaps[0].matured);
    // Same-height/lower-height/deep reorganization: canonical loss -> orphaned.
    now += 200;
    pump_until_command(rig, now, setup.chain, SubmissionRpcKind::get_info);
    auto cmd = rig.commands.front();
    rig.controller->on_result(info_result(cmd, height + 60, hash), now);
    ++now;
    pump_until_command(rig, now, setup.chain,
                       SubmissionRpcKind::get_block_header_by_hash);
    cmd = rig.commands.front();
    rig.controller->on_result(
        header_result(cmd, height, hash, Hash32{}, 59, true), now);
    ++now;
    pump_until_command(rig, now, setup.chain, SubmissionRpcKind::get_info);
    cmd = rig.commands.front();
    rig.controller->on_result(info_result(cmd, height + 60, hash), now);
    snaps = rig.controller->snapshots();
    MP_CHECK(test, snaps[0].state == BlockState::orphaned);
    MP_CHECK(test, rig.controller->metrics().cumulative.orphaned_blocks == 1u);
    // Orphaned block restoration back to canonical + maturity restoration.
    now += 200;
    complete_reconciliation_to_canonical(rig, now, setup.chain, height, hash,
                                         height + 60, hash, true);
    snaps = rig.controller->snapshots();
    MP_CHECK(test, snaps[0].state == BlockState::matured);
    MP_CHECK(test, rig.controller->metrics().cumulative.restored_blocks == 1u);
    MP_EQ(test, rig.controller->metrics().cumulative.confirmed_blocks, 2u);
    MP_EQ(test, rig.controller->metrics().cumulative.matured_blocks, 2u);
    // Matured block invalidated by later reorganization.
    now += 200;
    pump_until_command(rig, now, setup.chain, SubmissionRpcKind::get_info);
    cmd = rig.commands.front();
    rig.controller->on_result(info_result(cmd, height + 60, Hash32{}), now);
    ++now;
    pump_until_command(rig, now, setup.chain,
                       SubmissionRpcKind::get_block_header_by_hash);
    cmd = rig.commands.front();
    rig.controller->on_result(
        header_result(cmd, height, hash, Hash32{}, 59, true), now);
    ++now;
    pump_until_command(rig, now, setup.chain, SubmissionRpcKind::get_info);
    cmd = rig.commands.front();
    rig.controller->on_result(info_result(cmd, height + 60, Hash32{}), now);
    snaps = rig.controller->snapshots();
    MP_CHECK(test, snaps[0].state == BlockState::orphaned);
    MP_CHECK(test, rig.controller->metrics().cumulative.orphaned_blocks == 2u);
}

void test_reconciliation_faults_and_contradictions(mp_test::Runner& test,
                                                   const FixtureData& fixture) {
    SubmitSetup setup(fixture);
    ControllerRig rig;
    rig.init(*setup.registry);
    MP_CHECK(test, rig.controller->admit_candidate(
        *setup.receipt, setup.built, setup.chain, 2000,
        std::optional<Hash32>{setup.expected_hash}).status ==
        CandidateLedgerStatus::admitted);
    std::uint64_t now = 2000;
    pump_once(rig, now, setup.chain);
    auto submit_cmd = rig.commands.front();
    rig.controller->on_result(unknown_result(submit_cmd), now + 1);
    now += 2;
    const std::uint64_t height = setup.height;
    const Hash32 hash = setup.expected_hash;
    // Chain changes during reconciliation: status snapshot disagrees with
    // header depth -> contradiction, no false confirmation.
    pump_until_command(rig, now, setup.chain, SubmissionRpcKind::get_info);
    auto cmd = rig.commands.front();
    rig.controller->on_result(info_result(cmd, height + 5, hash), now);
    ++now;
    pump_until_command(rig, now, setup.chain,
                       SubmissionRpcKind::get_block_header_by_hash);
    cmd = rig.commands.front();
    rig.controller->on_result(
        header_result(cmd, height, hash, Hash32{}, 1, false), now);
    MP_CHECK(test, rig.controller->snapshots()[0].state ==
                       BlockState::unknown_outcome);
    MP_CHECK(test, rig.controller->metrics().cumulative.stale_reconciliation_observations >= 1u);
    // Contradictory by-height response after canonical by-hash.
    now += 200;
    pump_until_command(rig, now, setup.chain, SubmissionRpcKind::get_info);
    cmd = rig.commands.front();
    rig.controller->on_result(info_result(cmd, height + 62, hash), now);
    ++now;
    pump_until_command(rig, now, setup.chain,
                       SubmissionRpcKind::get_block_header_by_hash);
    cmd = rig.commands.front();
    rig.controller->on_result(
        header_result(cmd, height, hash, Hash32{}, 61, false), now);
    ++now;
    pump_until_command(rig, now, setup.chain,
                       SubmissionRpcKind::get_block_header_by_height);
    cmd = rig.commands.front();
    Hash32 other = hash;
    other[0] ^= 0x77;
    rig.controller->on_result(
        header_result(cmd, height, other, Hash32{}, 61, false), now);
    // Header-by-height contradicting earlier non-orphan header-by-hash is
    // inconclusive; it must not authorize a lifecycle transition.
    MP_CHECK(test, rig.controller->snapshots()[0].state ==
                       BlockState::unknown_outcome);
    MP_CHECK(test, rig.controller->metrics().cumulative.reconciliation_contradictions >= 1u);
    // Alternative-chain evidence (exact hash/height/orphan=true + coherent
    // final status) is the coherent path to orphaned.
    now += 200;
    pump_until_command(rig, now, setup.chain, SubmissionRpcKind::get_info);
    cmd = rig.commands.front();
    rig.controller->on_result(info_result(cmd, height + 62, hash), now);
    ++now;
    pump_until_command(rig, now, setup.chain,
                       SubmissionRpcKind::get_block_header_by_hash);
    cmd = rig.commands.front();
    rig.controller->on_result(
        header_result(cmd, height, hash, Hash32{}, 61, true), now);
    ++now;
    pump_until_command(rig, now, setup.chain, SubmissionRpcKind::get_info);
    cmd = rig.commands.front();
    rig.controller->on_result(info_result(cmd, height + 62, hash), now);
    MP_CHECK(test, rig.controller->snapshots()[0].state == BlockState::orphaned);
    // Timeout RPC does not change state or authorize resubmission.
    now += 200;
    pump_until_command(rig, now, setup.chain, SubmissionRpcKind::get_info);
    cmd = rig.commands.front();
    SubmissionRpcResult timeout;
    timeout.session_id = cmd.session_id;
    timeout.controller_lifetime = cmd.controller_lifetime;
    timeout.generation = cmd.generation;
    timeout.candidate_key = cmd.candidate_key;
    timeout.stage = cmd.stage;
    timeout.candidate_hash = cmd.candidate_hash;
    timeout.kind = cmd.kind;
    timeout.error = RpcError::timeout;
    timeout.detail = "synthetic_timeout";
    rig.controller->on_result(timeout, now);
    MP_CHECK(test, rig.controller->snapshots()[0].state == BlockState::orphaned);
    MP_CHECK(test, rig.controller->metrics().cumulative.reconciliation_timeouts >= 1u);
    // Late acknowledgment after unknown outcome can establish daemon outcome
    // but never creates a second submission attempt.
    SubmitSetup late_setup(fixture);
    ControllerRig late_rig;
    late_rig.init(*late_setup.registry);
    MP_CHECK(test, late_rig.controller->admit_candidate(
        *late_setup.receipt, late_setup.built, late_setup.chain, 2000,
        std::optional<Hash32>{late_setup.expected_hash}).status ==
        CandidateLedgerStatus::admitted);
    pump_once(late_rig, 2000, late_setup.chain);
    auto late_cmd = late_rig.commands.front();
    late_rig.controller->on_result(unknown_result(late_cmd), 2001);
    late_rig.controller->on_result(accepted_result(late_cmd), 2002);
    MP_CHECK(test, late_rig.controller->snapshots()[0].state == BlockState::accepted);
    MP_EQ(test, late_rig.controller->metrics().cumulative.late_acknowledgements, 1u);
    MP_EQ(test, late_rig.controller->metrics().cumulative.submission_attempts, 1u);
}

void test_unresolved_reconciliation_gauge_and_archive_window(
    mp_test::Runner& test, const FixtureData& fixture) {
    {
        SubmitSetup setup(fixture);
        ControllerRig rig;
        BlockLifecycleLimits limits;
        limits.reconciliation_interval_ms = 30;
        rig.init(*setup.registry, true, limits);
        MP_CHECK(test, rig.controller->admit_candidate(
            *setup.receipt, setup.built, setup.chain, 2000,
            std::optional<Hash32>{setup.expected_hash}).status ==
            CandidateLedgerStatus::admitted);
        std::uint64_t now = 2000;
        pump_once(rig, now, setup.chain);
        MP_CHECK(test, rig.commands.size() == 1u &&
                           rig.commands.front().kind == SubmissionRpcKind::submit_block);
        rig.controller->on_result(accepted_result(rig.commands.front()), now + 1);
        now += 2;
        complete_reconciliation_to_canonical(
            rig, now, setup.chain, setup.height, setup.expected_hash,
            setup.height + 1, setup.expected_hash, false);
        auto metrics = rig.controller->metrics();
        MP_EQ(test, metrics.current.unresolved_reconciliation_failures, 0u);
        MP_EQ(test, metrics.cumulative.reconciliation_errors, 0u);
        MP_CHECK(test, rig.controller->snapshots()[0].state == BlockState::confirmed);

        now += 100;
        pump_until_command(rig, now, setup.chain, SubmissionRpcKind::get_info);
        rig.controller->on_result(
            failed_status_result(rig.commands.front(), RpcError::connect_refused), now);
        metrics = rig.controller->metrics();
        MP_EQ(test, metrics.cumulative.reconciliation_errors, 1u);
        MP_EQ(test, metrics.current.unresolved_reconciliation_failures, 1u);
        auto snaps = rig.controller->snapshots();
        MP_CHECK(test, snaps[0].state == BlockState::confirmed);
        MP_CHECK(test, snaps[0].last_observation ==
                           ReconciliationObservation::inconclusive_contradictory);
        auto lifecycle_json =
            format_block_lifecycle_metrics(rig.controller->metrics());
        MP_CHECK(test, lifecycle_json.find(
            "\"current_gauges\":{\"pending_reconciliation\":1,"
            "\"unresolved_reconciliation_failures\":1,") != std::string::npos);

        now += 100;
        pump_until_command(rig, now, setup.chain, SubmissionRpcKind::get_info);
        rig.controller->on_result(
            failed_status_result(rig.commands.front(), RpcError::timeout), now);
        metrics = rig.controller->metrics();
        MP_EQ(test, metrics.cumulative.reconciliation_errors, 1u);
        MP_EQ(test, metrics.cumulative.reconciliation_timeouts, 1u);
        MP_EQ(test, metrics.current.unresolved_reconciliation_failures, 1u);
        MP_CHECK(test, rig.controller->snapshots()[0].last_observation ==
                           ReconciliationObservation::inconclusive_timeout);

        now += 100;
        complete_reconciliation_to_canonical(
            rig, now, setup.chain, setup.height, setup.expected_hash,
            setup.height + 1, setup.expected_hash, false);
        metrics = rig.controller->metrics();
        MP_EQ(test, metrics.cumulative.reconciliation_errors, 1u);
        MP_EQ(test, metrics.cumulative.reconciliation_timeouts, 1u);
        MP_EQ(test, metrics.current.unresolved_reconciliation_failures, 0u);
        snaps = rig.controller->snapshots();
        MP_CHECK(test, snaps[0].state == BlockState::confirmed);
        MP_CHECK(test, snaps[0].last_observation ==
                           ReconciliationObservation::canonical);
        lifecycle_json = format_block_lifecycle_metrics(metrics);
        MP_CHECK(test, lifecycle_json.find(
            "\"current_gauges\":{\"pending_reconciliation\":1,"
            "\"unresolved_reconciliation_failures\":0,") != std::string::npos);
        MP_EQ(test, metrics.cumulative.submission_attempts, 1u);
    }
    {
        SubmitSetup setup(fixture);
        ControllerRig rig;
        BlockLifecycleLimits limits;
        limits.max_candidates = 2;
        limits.max_dedup_identities = 4;
        limits.admission_reserve = 1;
        limits.archive_hold_ms = 60000;
        limits.archived_reconcile_interval_ms = 10;
        limits.archived_reconcile_window_blocks = 2;
        rig.init(*setup.registry, true, limits);
        MP_CHECK(test, rig.controller->admit_candidate(
            *setup.receipt, setup.built, setup.chain, 2000,
            std::optional<Hash32>{setup.expected_hash}).status ==
            CandidateLedgerStatus::admitted);
        std::uint64_t now = 2000;
        pump_once(rig, now, setup.chain);
        MP_CHECK(test, rig.commands.size() == 1u &&
                           rig.commands.front().kind == SubmissionRpcKind::submit_block);
        rig.controller->on_result(accepted_result(rig.commands.front()), now + 1);
        now += 2;
        complete_reconciliation_to_canonical(
            rig, now, setup.chain, setup.height, setup.expected_hash,
            setup.height + swap_coinbase_unlock_window, setup.expected_hash, true);
        pump_once(rig, now + 5, setup.chain);
        MP_EQ(test, rig.controller->metrics().current.total_candidates, 0u);
        MP_EQ(test, rig.controller->metrics().current.unresolved_reconciliation_failures, 0u);
        MP_EQ(test, rig.controller->metrics().cumulative.candidates_archived, 1u);

        FreshChainState near_chain = setup.chain;
        near_chain.tip_height = setup.height + 2;
        near_chain.top_hash = setup.expected_hash;
        now += 15;
        pump_until_command(rig, now, near_chain, SubmissionRpcKind::get_info);
        rig.controller->on_result(
            failed_status_result(rig.commands.front(), RpcError::connect_refused), now);
        auto metrics = rig.controller->metrics();
        MP_EQ(test, metrics.cumulative.reconciliation_errors, 1u);
        MP_EQ(test, metrics.current.unresolved_reconciliation_failures, 1u);

        FreshChainState far_chain = near_chain;
        far_chain.tip_height = setup.height + 3;
        now += 30;
        pump_once(rig, now, far_chain);
        MP_CHECK(test, rig.commands.empty());
        metrics = rig.controller->metrics();
        MP_EQ(test, metrics.cumulative.reconciliation_errors, 1u);
        MP_EQ(test, metrics.current.unresolved_reconciliation_failures, 0u);

        now += 30;
        complete_reconciliation_to_canonical(
            rig, now, near_chain, setup.height, setup.expected_hash,
            setup.height + 1, setup.expected_hash, false);
        metrics = rig.controller->metrics();
        MP_EQ(test, metrics.cumulative.reconciliation_errors, 1u);
        MP_EQ(test, metrics.current.unresolved_reconciliation_failures, 0u);
        MP_EQ(test, rig.controller->metrics().cumulative.submission_attempts, 1u);
    }
}

// MP-UI-013R1: unresolved reconciliation records keep their aggregate gauge,
// but only contradictory evidence and internal enqueue failures count as
// genuine failures. Timeouts, daemon query failures and temporary daemon
// unsynchronization are transient deferrals.
void test_reconciliation_cause_classification(mp_test::Runner& test,
                                              const FixtureData& fixture) {
    enum class Fault { refused, timeout, unsynchronized, contradictory, enqueue };
    for (const Fault fault : {Fault::refused, Fault::timeout, Fault::unsynchronized,
                              Fault::contradictory, Fault::enqueue}) {
        SubmitSetup setup(fixture);
        ControllerRig rig;
        BlockLifecycleLimits limits;
        limits.reconciliation_interval_ms = 30;
        rig.init(*setup.registry, true, limits);
        MP_CHECK(test, rig.controller->admit_candidate(
            *setup.receipt, setup.built, setup.chain, 2000,
            std::optional<Hash32>{setup.expected_hash}).status ==
            CandidateLedgerStatus::admitted);
        std::uint64_t now = 2000;
        pump_once(rig, now, setup.chain);
        rig.controller->on_result(accepted_result(rig.commands.front()), now + 1);
        now += 2;
        complete_reconciliation_to_canonical(
            rig, now, setup.chain, setup.height, setup.expected_hash,
            setup.height + 1, setup.expected_hash, false);
        MP_EQ(test, rig.controller->metrics().current.unresolved_reconciliation_failures, 0u);
        MP_EQ(test, rig.controller->metrics().current.genuine_reconciliation_failures, 0u);

        now += 100;
        std::uint64_t expect_genuine = 0;
        switch (fault) {
        case Fault::refused:
            pump_until_command(rig, now, setup.chain, SubmissionRpcKind::get_info);
            rig.controller->on_result(
                failed_status_result(rig.commands.front(), RpcError::connect_refused), now);
            break;
        case Fault::timeout:
            pump_until_command(rig, now, setup.chain, SubmissionRpcKind::get_info);
            rig.controller->on_result(
                failed_status_result(rig.commands.front(), RpcError::timeout), now);
            break;
        case Fault::unsynchronized: {
            pump_until_command(rig, now, setup.chain, SubmissionRpcKind::get_info);
            auto result = info_result(rig.commands.front(), setup.height + 1,
                                      setup.expected_hash);
            result.info->target_height = setup.height + 10;
            rig.controller->on_result(result, now);
            break;
        }
        case Fault::contradictory: {
            expect_genuine = 1;
            pump_until_command(rig, now, setup.chain, SubmissionRpcKind::get_info);
            rig.controller->on_result(
                info_result(rig.commands.front(), setup.height + 1, setup.expected_hash),
                now);
            ++now;
            pump_until_command(rig, now, setup.chain,
                               SubmissionRpcKind::get_block_header_by_hash);
            Hash32 other = setup.expected_hash;
            other[0] ^= 0xffu;
            rig.controller->on_result(
                header_result(rig.commands.front(), setup.height, other, Hash32{}, 0, false),
                now);
            break;
        }
        case Fault::enqueue:
            expect_genuine = 1;
            rig.fail_sink = true;
            pump_once(rig, now, setup.chain);
            rig.fail_sink = false;
            break;
        }
        auto metrics = rig.controller->metrics();
        MP_EQ(test, metrics.current.unresolved_reconciliation_failures, 1u);
        MP_EQ(test, metrics.current.genuine_reconciliation_failures, expect_genuine);
        const auto json = format_block_lifecycle_metrics(metrics);
        MP_CHECK(test, json.find("\"genuine_reconciliation_failures\":" +
                                 std::to_string(expect_genuine) + ",") !=
                           std::string::npos);
        // The aggregate observation (and legacy error counter) is unchanged.
        const auto snaps = rig.controller->snapshots();
        MP_CHECK(test, snaps[0].last_observation ==
                           (fault == Fault::timeout
                                ? ReconciliationObservation::inconclusive_timeout
                                : ReconciliationObservation::inconclusive_contradictory));

        // A later conclusive recheck clears both the aggregate and genuine counts.
        now += 100;
        complete_reconciliation_to_canonical(
            rig, now, setup.chain, setup.height, setup.expected_hash,
            setup.height + 1, setup.expected_hash, false);
        metrics = rig.controller->metrics();
        MP_EQ(test, metrics.current.unresolved_reconciliation_failures, 0u);
        MP_EQ(test, metrics.current.genuine_reconciliation_failures, 0u);
    }
}

void test_capacity_saturation_shutdown_and_reconciliation_repeat(mp_test::Runner& test,
                                                                 const FixtureData& fixture) {
    {
        SubmitSetup setup(fixture);
        ControllerRig rig;
        BlockLifecycleLimits limits;
        limits.max_candidates = 1;
        limits.max_dedup_identities = 2;
        rig.init(*setup.registry, true, limits);
        MP_CHECK(test, rig.controller->admit_candidate(
            *setup.receipt, setup.built, setup.chain, 2000,
            std::optional<Hash32>{setup.expected_hash}).status ==
            CandidateLedgerStatus::admitted);
        // Existing candidate is preserved under capacity pressure.
        pump_once(rig, 2000, setup.chain);
        auto cmd = rig.commands.front();
        rig.controller->on_result(unknown_result(cmd), 2001);
        MP_CHECK(test, rig.controller->snapshots()[0].state ==
                           BlockState::unknown_outcome);
        auto metrics = rig.controller->metrics();
        MP_CHECK(test, metrics.current.unknown_outcomes == 1u);
        MP_CHECK(test, metrics.current.total_candidates == 1u);
    }
    {
        SubmitSetup setup(fixture);
        ControllerRig rig;
        rig.init(*setup.registry);
        MP_CHECK(test, rig.controller->admit_candidate(
            *setup.receipt, setup.built, setup.chain, 2000,
            std::optional<Hash32>{setup.expected_hash}).status ==
            CandidateLedgerStatus::admitted);
        pump_once(rig, 2000, setup.chain);
        auto cmd = rig.commands.front();
        // Shutdown before transmission cancels the queued command without
        // claiming an unknown external outcome.
        rig.controller->begin_shutdown(2001);
        auto snaps = rig.controller->snapshots();
        MP_CHECK(test, snaps[0].state == BlockState::submission_not_sent);
        MP_EQ(test, rig.controller->metrics().cumulative.shutdown_inflight_unknown, 0u);
        rig.controller->on_result(accepted_result(cmd), 2002);
        MP_CHECK(test, rig.controller->snapshots()[0].state ==
                           BlockState::submission_not_sent);
        MP_EQ(test, rig.controller->metrics().cumulative.submission_attempts, 1u);
    }
    {
        // Unknown outcome capacity prevents unsafe additional submissions.
        SubmitSetup setup(fixture);
        ControllerRig rig;
        BlockLifecycleLimits limits;
        limits.max_unknown_outcomes = 1;
        rig.init(*setup.registry, true, limits);
        MP_CHECK(test, rig.controller->admit_candidate(
            *setup.receipt, setup.built, setup.chain, 2000,
            std::optional<Hash32>{setup.expected_hash}).status ==
            CandidateLedgerStatus::admitted);
        pump_once(rig, 2000, setup.chain);
        MP_EQ(test, rig.commands.size(), 1u);
        auto cmd = rig.commands.front();
        rig.controller->on_result(unknown_result(cmd), 2001);
        // Subsequent tick does not create another submission; saturation gauge.
        pump_once(rig, 2100, setup.chain);
        for (const auto& c : rig.commands)
            MP_CHECK(test, c.kind != SubmissionRpcKind::submit_block);
        MP_CHECK(test, rig.controller->metrics().current.mining_paused == 1u);
    }
}

void test_fabricated_and_edge_eligibility_regressions(
    mp_test::Runner& test, const FixtureData& fixture) {
    {
        SubmitSetup setup(fixture);
        // Public CandidateRecord fields are informational only: admitting one
        // to the legacy mock sink cannot create an authoritative candidate or
        // trigger submission.
        CandidateRecord fabricated;
        fabricated.height = setup.height;
        fabricated.previous_hash = setup.previous_hash;
        fabricated.nonce8 = setup.job.nonce8;
        fabricated.nonce = fixture.nonce;
        fabricated.proof = fixture.proof;
        fabricated.cycle_digest = setup.built.value.cycle_digest;
        fabricated.pow_hash = setup.built.value.pow_hash;
        fabricated.block_hash = setup.expected_hash;
        fabricated.serialized_block = setup.built.value.serialized_block;
        fabricated.hashing_blob = setup.built.value.hashing_blob;
        fabricated.original_template = setup.snapshot;
        fabricated.template_id = setup.snapshot->template_id();
        fabricated.independently_verified = true;
        fabricated.correctly_constructed = true;
        fabricated.parent_eligibility = ParentEligibility::current_parent_eligible;
        MockCandidateSink sink(4);
        MP_CHECK(test, sink.admit(fabricated).status ==
                           CandidateAdmissionStatus::admitted);
        // Tampered proof in a public record also has no authoritative effect.
        CandidateRecord tampered = fabricated;
        tampered.proof[0] ^= 0x1;
        MP_CHECK(test, sink.records().size() == 1u);
        ControllerRig rig;
        rig.init(*setup.registry);
        pump_once(rig, 2000, setup.chain);
        MP_CHECK(test, rig.commands.empty());
        MP_EQ(test, rig.controller->metrics().current.total_candidates, 0u);
        MP_EQ(test, rig.controller->metrics().cumulative.submission_attempts, 0u);
    }
    {
        SubmitSetup setup(fixture);
        ControllerRig rig;
        rig.init(*setup.registry);
        MP_CHECK(test, rig.controller->admit_candidate(
            *setup.receipt, setup.built, setup.chain, 2000,
            std::optional<Hash32>{setup.expected_hash}).status ==
            CandidateLedgerStatus::admitted);
        FreshChainState expired = setup.chain;
        expired.has_tip_deadline = true;
        expired.tip_deadline_ms = 2000;
        pump_once(rig, 2000, expired);
        for (const auto& c : rig.commands)
            MP_CHECK(test, c.kind != SubmissionRpcKind::submit_block);
        MP_CHECK(test, rig.controller->snapshots()[0].last_eligibility_failure ==
                           "tip_authority_expired");
    }
    {
        SubmitSetup setup(fixture);
        ControllerRig rig;
        rig.init(*setup.registry);
        MP_CHECK(test, rig.controller->admit_candidate(
            *setup.receipt, setup.built, setup.chain, 2000,
            std::optional<Hash32>{setup.expected_hash}).status ==
            CandidateLedgerStatus::admitted);
        FreshChainState diff = setup.chain;
        diff.next_difficulty = UInt128::from_u64(3);
        pump_once(rig, 2001, diff);
        for (const auto& c : rig.commands)
            MP_CHECK(test, c.kind != SubmissionRpcKind::submit_block);
        MP_CHECK(test, rig.controller->snapshots()[0].last_eligibility_failure ==
                           "network_difficulty_mismatch");
        MP_CHECK(test, rig.controller->metrics().cumulative.eligibility_failures >= 1u);
    }
    {
        // Candidate arriving after its job expired remains a preserved genuine
        // network candidate with canonical-chain-check requirement; it is not
        // ordinary share-credit eligible.
        SubmitSetup setup(fixture, 176515, true);
        MP_CHECK(test, setup.receipt->requires_canonical_chain_check());
        MP_CHECK(test, !setup.receipt->share_credit_eligible());
        ControllerRig rig;
        rig.init(*setup.registry);
        MP_CHECK(test, rig.controller->admit_candidate(
            *setup.receipt, setup.built, setup.chain, 2000,
            std::optional<Hash32>{setup.expected_hash}).status ==
            CandidateLedgerStatus::admitted);
        pump_once(rig, 2000, setup.chain);
        MP_EQ(test, rig.commands.size(), 1u);
        MP_CHECK(test, rig.commands.front().kind == SubmissionRpcKind::submit_block);
    }
    {
        // Serialized block storage saturation fails closed explicitly while
        // preserving operator-visible state.
        SubmitSetup setup(fixture);
        ControllerRig rig;
        BlockLifecycleLimits limits;
        limits.max_serialized_block_bytes = 100;
        rig.init(*setup.registry, false, limits);
        const auto result = rig.controller->admit_candidate(
            *setup.receipt, setup.built, setup.chain, 2000,
            std::optional<Hash32>{setup.expected_hash});
        MP_CHECK(test, result.status == CandidateLedgerStatus::serialized_bytes_saturated);
        const auto metrics = rig.controller->metrics();
        MP_EQ(test, metrics.cumulative.storage_saturation_rejections, 1u);
        MP_EQ(test, metrics.current.total_candidates, 0u);
        MP_EQ(test, metrics.current.storage_saturated, 1u);
        MP_EQ(test, metrics.current.mining_paused, 1u);
    }
    {
        // Out-of-order result is fenced and counted; the matching result still
        // completes the attempt exactly once.
        SubmitSetup setup(fixture);
        ControllerRig rig;
        rig.init(*setup.registry);
        MP_CHECK(test, rig.controller->admit_candidate(
            *setup.receipt, setup.built, setup.chain, 2000,
            std::optional<Hash32>{setup.expected_hash}).status ==
            CandidateLedgerStatus::admitted);
        pump_once(rig, 2000, setup.chain);
        auto cmd = rig.commands.front();
        auto stale = accepted_result(cmd);
        stale.generation += 100;
        rig.controller->on_result(stale, 2001);
        MP_EQ(test, rig.controller->metrics().cumulative.out_of_order_results, 1u);
        MP_CHECK(test, rig.controller->snapshots()[0].state ==
                           BlockState::submission_attempted);
        rig.controller->on_result(accepted_result(cmd), 2002);
        MP_CHECK(test, rig.controller->snapshots()[0].state == BlockState::accepted);
        MP_EQ(test, rig.controller->metrics().cumulative.submission_attempts, 1u);
    }
}

struct SecondCandidate {
    std::optional<VerificationReceipt> receipt;
    CandidateBlockResult built;
    Hash32 expected{};
    FreshChainState chain;
};

std::uint64_t fixture23_height(const FixtureData& fixture) {
    const auto parsed = parse_block_template(fixture.block);
    if (!parsed) throw std::runtime_error("fixture height parse failed");
    return parsed.value.coinbase_height;
}

SecondCandidate make_second_fixture_candidate(
    JobRegistry& registry, const FixtureData& fixture,
    const std::string& template_id, const std::string& login) {
    const auto parsed = parse_block_template(fixture.block);
    if (!parsed) throw std::runtime_error("second fixture parse failed");
    TemplatePublication pub = fixture_publication(fixture, template_id);
    const auto admitted = admit_block_template(
        pub.template_id, pub.block_template_blob, pub.block_hashing_blob,
        pub.metadata);
    if (!admitted) throw std::runtime_error("second template admission failed");
    auto opened = registry.open_session(login);
    if (opened.status != SessionOpenStatus::opened)
        throw std::runtime_error("second open_session failed");
    IssueJobRequest issue;
    issue.session = opened.session;
    issue.template_ref = admitted.snapshot;
    issue.share_difficulty = fixture.difficulty;
    issue.issued_unix_ms = 1;
    auto issued = registry.issue(issue);
    if (issued.status != IssueStatus::issued || !issued.job)
        throw std::runtime_error("second issue failed");
    SubmissionRequest submit;
    submit.session = opened.session;
    submit.wire_id = issued.job->wire_id;
    submit.height = issued.job->height;
    submit.nonce = fixture.nonce;
    submit.proof = fixture.proof;
    SecondCandidate out;
    out.receipt.emplace(begin_and_evaluate_submission(registry, submit));
    if (!out.receipt->network_candidate())
        throw std::runtime_error("second proof not network candidate");
    out.built = construct_block_from_receipt(registry, *out.receipt);
    if (!out.built) throw std::runtime_error("second construction failed");
    out.expected = out.built.value.block_hash;
    out.chain.tip_known = true;
    out.chain.tip_authorized = true;
    out.chain.synchronized = true;
    out.chain.tip_height = parsed.value.coinbase_height;
    out.chain.top_hash = parsed.value.header.previous_hash;
    out.chain.next_difficulty = fixture.difficulty;
    out.chain.observed_ms = 1000;
    out.chain.has_tip_deadline = true;
    out.chain.tip_deadline_ms = 1000000;
    out.chain.authority_generation = 1;
    out.chain.daemon_generation = 1;
    out.chain.current_template = TemplateLeaseIdentity{
        admitted.snapshot->template_id(), admitted.snapshot->content_digest()};
    return out;
}

void test_candidate_capacity_and_cross_template_mismatch(
    mp_test::Runner& test, const FixtureData& fixture22,
    const FixtureData& fixture23) {
    Nonce8Allocator allocator(0, 176515);
    JobRegistry registry(allocator);
    // First candidate consumes nonce8 176515.
    TemplatePublication pub22 = fixture_publication(fixture22, "cap-22");
    auto admitted22 = admit_block_template(pub22.template_id,
                                           pub22.block_template_blob,
                                           pub22.block_hashing_blob,
                                           pub22.metadata);
    if (!admitted22) throw std::runtime_error("cap22 template failed");
    auto s1 = registry.open_session("cap-1");
    if (s1.status != SessionOpenStatus::opened)
        throw std::runtime_error("cap session failed");
    IssueJobRequest issue1;
    issue1.session = s1.session;
    issue1.template_ref = admitted22.snapshot;
    issue1.share_difficulty = fixture22.difficulty;
    auto job1 = registry.issue(issue1);
    if (job1.status != IssueStatus::issued || !job1.job)
        throw std::runtime_error("cap job1 failed");
    SubmissionRequest req1;
    req1.session = s1.session;
    req1.wire_id = job1.job->wire_id;
    req1.height = job1.job->height;
    req1.nonce = fixture22.nonce;
    req1.proof = fixture22.proof;
    VerificationReceipt rec1 = begin_and_evaluate_submission(registry, req1);
    auto built1 = construct_block_from_receipt(registry, rec1);
    if (!built1 || !rec1.network_candidate())
        throw std::runtime_error("cap candidate1 failed");
    FreshChainState chain1;
    chain1.tip_known = true;
    chain1.tip_authorized = true;
    chain1.synchronized = true;
    chain1.tip_height = job1.job->height;
    chain1.top_hash = job1.job->previous_hash;
    chain1.next_difficulty = fixture22.difficulty;
    chain1.observed_ms = 1000;
    chain1.has_tip_deadline = true;
    chain1.tip_deadline_ms = 1000000;
    chain1.current_template = TemplateLeaseIdentity{
        admitted22.snapshot->template_id(), admitted22.snapshot->content_digest()};
    // Consume two nonce8 values so fixture23 (nonce8 176518) aligns.
    for (int i = 0; i < 2; ++i) {
        auto dummy = registry.open_session("cap-dummy-" + std::to_string(i));
        if (dummy.status != SessionOpenStatus::opened)
            throw std::runtime_error("cap dummy session failed");
        IssueJobRequest di;
        di.session = dummy.session;
        di.template_ref = admitted22.snapshot;
        di.share_difficulty = fixture22.difficulty;
        auto dj = registry.issue(di);
        if (dj.status != IssueStatus::issued)
            throw std::runtime_error("cap dummy job failed");
    }
    auto second = make_second_fixture_candidate(registry, fixture23, "cap-23",
                                                "cap-2");
    // Cross-template mismatch: receipt22 cannot construct candidate23.
    CandidateAdmissionGate gate(registry);
    auto mismatched = gate.admit(rec1, second.built, chain1, 2000, 50, std::nullopt);
    MP_CHECK(test, !mismatched.ok);

    {
        ControllerRig rig;
        BlockLifecycleLimits limits;
        limits.max_candidates = 1;
        limits.max_dedup_identities = 4;
        rig.init(registry, false, limits);
        const auto a = rig.controller->admit_candidate(
            rec1, built1, chain1, 2000, std::nullopt);
        MP_CHECK(test, a.status == CandidateLedgerStatus::admitted);
        const auto b = rig.controller->admit_candidate(
            *second.receipt, second.built, second.chain, 2000,
            std::optional<Hash32>{second.expected});
        MP_CHECK(test, b.status == CandidateLedgerStatus::capacity_saturated);
        const auto metrics = rig.controller->metrics();
        MP_EQ(test, metrics.cumulative.storage_saturation_rejections, 1u);
        MP_EQ(test, metrics.current.total_candidates, 1u);
        MP_EQ(test, metrics.current.storage_saturated, 1u);
        MP_CHECK(test, rig.controller->snapshots()[0].block_hash ==
                           built1.value.block_hash);
    }
    {
        ControllerRig rig;
        BlockLifecycleLimits limits;
        limits.max_candidates = 4;
        limits.max_dedup_identities = 1;
        rig.init(registry, false, limits);
        const auto a = rig.controller->admit_candidate(
            rec1, built1, chain1, 2000, std::nullopt);
        MP_CHECK(test, a.status == CandidateLedgerStatus::admitted);
        const auto b = rig.controller->admit_candidate(
            *second.receipt, second.built, second.chain, 2000,
            std::optional<Hash32>{second.expected});
        MP_CHECK(test, b.status == CandidateLedgerStatus::dedup_capacity_saturated);
        const auto metrics = rig.controller->metrics();
        MP_EQ(test, metrics.cumulative.dedup_capacity_rejections, 1u);
        MP_EQ(test, metrics.current.total_candidates, 1u);
    }    {
        // Incoming candidate exceeds remaining serialized-byte capacity while
        // existing storage stays below its cap; saturation latches and mining
        // pause persists across ticks while reconciliation continues.
        ControllerRig rig;
        BlockLifecycleLimits limits;
        limits.max_candidates = 4;
        limits.max_dedup_identities = 4;
        limits.max_serialized_block_bytes = 300;
        rig.init(registry, true, limits);
        const auto a = rig.controller->admit_candidate(
            rec1, built1, chain1, 2000, std::nullopt);
        MP_CHECK(test, a.status == CandidateLedgerStatus::admitted);
        pump_once(rig, 2000, chain1);
        MP_EQ(test, rig.commands.size(), 1u);
        rig.controller->on_result(accepted_result(rig.commands.front()), 2001);
        const auto b = rig.controller->admit_candidate(
            *second.receipt, second.built, second.chain, 2002,
            std::optional<Hash32>{second.expected});
        MP_CHECK(test, b.status == CandidateLedgerStatus::serialized_bytes_saturated);
        auto metrics = rig.controller->metrics();
        MP_EQ(test, metrics.cumulative.storage_saturation_rejections, 1u);
        MP_EQ(test, metrics.current.total_candidates, 1u);
        MP_EQ(test, metrics.current.serialized_block_bytes, 266u);
        MP_EQ(test, metrics.current.storage_saturated, 1u);
        MP_EQ(test, metrics.current.mining_paused, 1u);
        const auto evidence = rig.controller->saturation_evidence();
        MP_EQ(test, evidence.size(), 1u);
        if (!evidence.empty()) {
            MP_CHECK(test, evidence[0].canonical_block_hash == second.expected);
            MP_CHECK(test, evidence[0].height == fixture23_height(fixture23));
            MP_CHECK(test, evidence[0].reason ==
                               "serialized_block_storage_capacity_exhausted");
        }
        // Subsequent ticks do not clear the latch and still reconcile the
        // already admitted candidate; no new submission for the rejected one.
        for (int i = 0; i < 3; ++i) {
            pump_once(rig, 2100 + static_cast<std::uint64_t>(i), chain1);
            metrics = rig.controller->metrics();
            MP_EQ(test, metrics.current.storage_saturated, 1u);
            MP_EQ(test, metrics.current.mining_paused, 1u);
            bool saw_reconcile = false;
            for (const auto& c : rig.commands) {
                MP_CHECK(test, c.kind != SubmissionRpcKind::submit_block);
                if (c.kind == SubmissionRpcKind::get_info) saw_reconcile = true;
            }
            if (i == 0) MP_CHECK(test, saw_reconcile);
            if (!rig.commands.empty() && rig.commands.front().kind ==
                                             SubmissionRpcKind::get_info) {
                rig.controller->on_result(
                    info_result(rig.commands.front(), job1.job->height + 1,
                                built1.value.block_hash),
                    2100 + static_cast<std::uint64_t>(i));
                break;
            }
        }
        MP_CHECK(test, rig.controller->snapshots().size() == 1u);
        MP_CHECK(test, rig.controller->snapshots()[0].block_hash ==
                           built1.value.block_hash);
        MP_EQ(test, rig.controller->metrics().cumulative.submission_attempts, 1u);
    }
}

void test_pressure_retention_archives_terminal_before_hold(
    mp_test::Runner& test, const FixtureData& fixture) {
    // MP-BETA-002: a terminal candidate becomes eligible for durable archival
    // under hot-ledger pressure instead of pausing mining for archive_hold_ms.
    {
        SubmitSetup setup(fixture);
        ControllerRig rig;
        BlockLifecycleLimits limits;
        limits.max_candidates = 2;
        limits.max_dedup_identities = 4;
        limits.admission_reserve = 1; // soft limit 1
        limits.archive_hold_ms = 60000;
        rig.init(*setup.registry, true, limits);
        const auto admitted = rig.controller->admit_candidate(
            *setup.receipt, setup.built, setup.chain, 2000,
            std::optional<Hash32>{setup.expected_hash});
        MP_CHECK(test, admitted.status == CandidateLedgerStatus::admitted);
        std::uint64_t now = 2000;
        pump_once(rig, now, setup.chain);
        MP_EQ(test, rig.commands.size(), 1u);
        rig.controller->on_result(accepted_result(rig.commands.front()), now + 1);
        now += 2;
        complete_reconciliation_to_canonical(
            rig, now, setup.chain, setup.height, setup.expected_hash,
            setup.height + swap_coinbase_unlock_window, setup.expected_hash, true);
        auto snaps = rig.controller->snapshots();
        MP_EQ(test, snaps.size(), 1u);
        if (!snaps.empty()) MP_CHECK(test, snaps[0].state == BlockState::matured);
        // The state is terminal but far inside the 60 s hold. A tick at hot
        // pressure archives it through the normal retention path.
        pump_once(rig, now + 5, setup.chain);
        auto metrics = rig.controller->metrics();
        MP_EQ(test, metrics.current.total_candidates, 0u);
        MP_EQ(test, metrics.current.mining_paused, 0u);
        MP_EQ(test, metrics.cumulative.candidates_archived, 1u);
        MP_CHECK(test, rig.controller->snapshots().empty());
    }
    {
        // Normal retention still honours archive_hold_ms when the hot ledger
        // is below its soft limit.
        SubmitSetup setup(fixture);
        ControllerRig rig;
        BlockLifecycleLimits limits;
        limits.max_candidates = 4;
        limits.max_dedup_identities = 4;
        limits.admission_reserve = 2; // soft limit 2; one candidate is below it
        limits.archive_hold_ms = 50;
        rig.init(*setup.registry, true, limits);
        MP_CHECK(test, rig.controller->admit_candidate(
            *setup.receipt, setup.built, setup.chain, 2000,
            std::optional<Hash32>{setup.expected_hash}).status ==
            CandidateLedgerStatus::admitted);
        std::uint64_t now = 2000;
        pump_once(rig, now, setup.chain);
        MP_EQ(test, rig.commands.size(), 1u);
        rig.controller->on_result(accepted_result(rig.commands.front()), now + 1);
        now += 2;
        complete_reconciliation_to_canonical(
            rig, now, setup.chain, setup.height, setup.expected_hash,
            setup.height + swap_coinbase_unlock_window, setup.expected_hash, true);
        const std::uint64_t matured_at = now;
        // Below the soft limit, retain for the configured hold. The first tick
        // is before the hold and before the next scheduled reconciliation.
        pump_once(rig, matured_at + 10, setup.chain);
        auto metrics = rig.controller->metrics();
        MP_EQ(test, metrics.current.total_candidates, 1u);
        MP_EQ(test, metrics.cumulative.candidates_archived, 0u);
        MP_EQ(test, metrics.current.mining_paused, 0u);
        // After the hold (still before the next reconciliation due time), the
        // normal retention path archives it.
        pump_once(rig, matured_at + 60, setup.chain);
        metrics = rig.controller->metrics();
        MP_EQ(test, metrics.current.total_candidates, 0u);
        MP_EQ(test, metrics.cumulative.candidates_archived, 1u);
    }
}

void test_async_retention_headroom_and_backpressure(
    mp_test::Runner& test, const FixtureData& fixture) {
    using PT = PersistenceCommandType;
    SubmitSetup setup(fixture);
    mp_persistence_rig::CapturedPersistence store;
    store.capacity.tombstones_remaining = 100;
    store.capacity.archived_remaining = 100;
    std::vector<SubmissionRpcCommand> commands;
    BlockLifecycleLimits limits;
    limits.max_candidates = 2;
    limits.max_dedup_identities = 4;
    limits.admission_reserve = 1;
    limits.archive_hold_ms = 60000;
    limits.reconciliation_interval_ms = 50;
    limits.eligibility_retry_ms = 10;
    std::uint64_t clock = 2000;
    std::unique_ptr<BlockSubmissionController> controller;
    controller = std::make_unique<BlockSubmissionController>(
        *setup.registry, limits, true,
        [&](const SubmissionRpcCommand& command, std::string&) {
            commands.push_back(command);
            return true;
        },
        BlockLifecycleLogSink{}, 7, std::string{}, store.hooks(),
        [&] { return clock; });
    auto pump = [&](std::uint64_t now, bool allow = true) {
        clock = now;
        commands.clear();
        controller->tick(now, setup.chain, allow);
    };
    auto commit = [&] { return store.commit_all(); };

    MP_CHECK(test, controller->admit_candidate(
        *setup.receipt, setup.built, setup.chain, 2000,
        std::optional<Hash32>{setup.expected_hash}).status ==
        CandidateLedgerStatus::admitted);
    commit(); // durable admission
    bool submitted = false;
    std::uint64_t now = 2000;
    for (int i = 0; i < 12 && !submitted; ++i) {
        pump(now);
        commit();
        if (!commands.empty() &&
            commands.front().kind == SubmissionRpcKind::submit_block) {
            controller->on_result(accepted_result(commands.front()), now + 1);
            commit();
            submitted = true;
        }
        now += 1;
    }
    MP_CHECK(test, submitted);
    MP_EQ(test, controller->metrics().cumulative.submission_attempts, 1u);

    // Complete reconciliation to maturity with durable writes committed.
    auto pump_until_command = [&](std::uint64_t& t, SubmissionRpcKind kind) {
        for (int i = 0; i < 8; ++i) {
            pump(t);
            commit();
            if (!commands.empty() && commands.front().kind == kind)
                return commands.front();
            ++t;
        }
        throw std::runtime_error("expected controller command not emitted");
    };
    ++now; // after accepted result time
    auto cmd = pump_until_command(now, SubmissionRpcKind::get_info);
    controller->on_result(
        info_result(cmd, setup.height + swap_coinbase_unlock_window,
                    setup.expected_hash), now);
    commit();
    ++now;
    pump_until_command(now, SubmissionRpcKind::get_block_header_by_hash);
    controller->on_result(
        header_result(commands.front(), setup.height, setup.expected_hash,
                      Hash32{}, 59, false), now);
    commit();
    ++now;
    pump_until_command(now, SubmissionRpcKind::get_block_header_by_height);
    controller->on_result(
        header_result(commands.front(), setup.height, setup.expected_hash,
                      Hash32{}, 59, false), now);
    commit();
    ++now;
    pump_until_command(now, SubmissionRpcKind::get_info);
    controller->on_result(
        info_result(commands.front(), setup.height + swap_coinbase_unlock_window,
                    setup.expected_hash), now);
    commit();
    const std::uint64_t matured_at = now;
    {
        const auto snaps = controller->snapshots();
        MP_EQ(test, snaps.size(), 1u);
        if (!snaps.empty()) MP_CHECK(test, snaps[0].state == BlockState::matured);
    }
    // At the soft limit, pause preserves admission headroom even though the
    // terminal candidate is eligible for early archival.
    MP_CHECK(test, controller->mining_paused());
    MP_EQ_STRING(test, controller->pause_reason(), "hot_ledger_capacity");
    MP_EQ(test, controller->metrics().current.total_candidates, 1u);

    // Persistence backpressure: archive submission is refused. Retention must
    // schedule a bounded retry, not spin at now.
    store.accept = false;
    pump(matured_at + 1);
    const std::size_t refused_after_pressure = store.refused;
    MP_CHECK(test, refused_after_pressure >= 1u);
    MP_EQ(test, store.pending(PT::archive_candidate), 0u);
    MP_CHECK(test, controller->mining_paused());
    MP_EQ(test, controller->metrics().current.total_candidates, 1u);
    const std::uint64_t delayed_wake =
        controller->next_wake_ms(matured_at + 1);
    MP_CHECK(test, delayed_wake > matured_at + 1);
    MP_CHECK(test, delayed_wake <= matured_at + 1 + limits.eligibility_retry_ms);
    // Ticks before the retry deadline do not re-attempt persistence.
    pump(matured_at + 2);
    pump(matured_at + 4);
    MP_EQ(test, store.refused, refused_after_pressure);

    // Backpressure clears. Retry submits the durable archive command, but the
    // pending archive is still not reclaimed capacity until commit.
    store.accept = true;
    pump(delayed_wake);
    MP_EQ(test, store.pending(PT::archive_candidate), 1u);
    MP_CHECK(test, controller->mining_paused());
    MP_EQ(test, controller->metrics().current.total_candidates, 1u);
    // Repeated tick while archive is in flight does not resubmit it.
    pump(delayed_wake);
    MP_EQ(test, store.pending(PT::archive_candidate), 1u);
    MP_EQ(test, store.count(PT::archive_candidate), 1u);
    // Only the durable archive completion frees the slot and clears pause.
    MP_CHECK(test, store.complete(PT::archive_candidate));
    MP_EQ(test, controller->metrics().current.total_candidates, 0u);
    MP_EQ(test, controller->metrics().cumulative.candidates_archived, 1u);
    MP_CHECK(test, !controller->mining_paused());
    MP_CHECK(test, controller->snapshots().empty());
}

void test_late_result_identity_and_idempotency(mp_test::Runner& test,
                                               const FixtureData& fixture) {
    SubmitSetup setup(fixture);
    ControllerRig rig;
    rig.init(*setup.registry);
    MP_CHECK(test, rig.controller->admit_candidate(
        *setup.receipt, setup.built, setup.chain, 2000,
        std::optional<Hash32>{setup.expected_hash}).status ==
        CandidateLedgerStatus::admitted);
    pump_once(rig, 2000, setup.chain);
    auto cmd = rig.commands.front();
    rig.controller->on_result(unknown_result(cmd), 2001);
    MP_CHECK(test, rig.controller->snapshots()[0].state ==
                       BlockState::unknown_outcome);
    auto foreign_session = accepted_result(cmd);
    foreign_session.session_id += 1000;
    rig.controller->on_result(foreign_session, 2002);
    MP_CHECK(test, rig.controller->snapshots()[0].state ==
                       BlockState::unknown_outcome);
    auto foreign_lifetime = accepted_result(cmd);
    foreign_lifetime.controller_lifetime += 1000;
    rig.controller->on_result(foreign_lifetime, 2003);
    MP_CHECK(test, rig.controller->snapshots()[0].state ==
                       BlockState::unknown_outcome);
    auto foreign_candidate = accepted_result(cmd);
    foreign_candidate.candidate_hash[0] ^= 0x11;
    rig.controller->on_result(foreign_candidate, 2004);
    MP_CHECK(test, rig.controller->snapshots()[0].state ==
                       BlockState::unknown_outcome);
    auto foreign_key = accepted_result(cmd);
    foreign_key.candidate_key += 77;
    rig.controller->on_result(foreign_key, 2005);
    MP_CHECK(test, rig.controller->snapshots()[0].state ==
                       BlockState::unknown_outcome);
    auto foreign_kind = accepted_result(cmd);
    foreign_kind.kind = SubmissionRpcKind::get_info;
    rig.controller->on_result(foreign_kind, 2006);
    MP_CHECK(test, rig.controller->snapshots()[0].state ==
                       BlockState::unknown_outcome);
    auto foreign_rejection = rejected_result(cmd, -7);
    foreign_rejection.session_id += 1000;
    rig.controller->on_result(foreign_rejection, 2007);
    MP_CHECK(test, rig.controller->snapshots()[0].state ==
                       BlockState::unknown_outcome);
    MP_CHECK(test, rig.controller->metrics().cumulative.late_acknowledgements == 0u);
    auto wrong_stage = accepted_result(cmd);
    wrong_stage.stage = 1;
    rig.controller->on_result(wrong_stage, 2008);
    MP_CHECK(test, rig.controller->snapshots()[0].state ==
                       BlockState::unknown_outcome);
    auto wrong_stage_reject = rejected_result(cmd, -7);
    wrong_stage_reject.stage = 1;
    rig.controller->on_result(wrong_stage_reject, 2008);
    MP_CHECK(test, rig.controller->snapshots()[0].state ==
                       BlockState::unknown_outcome);
    const auto late_ok = accepted_result(cmd);
    rig.controller->on_result(late_ok, 2008);
    MP_CHECK(test, rig.controller->snapshots()[0].state == BlockState::accepted);
    MP_EQ(test, rig.controller->metrics().cumulative.late_acknowledgements, 1u);
    // Repeated late acknowledgment is idempotent.
    rig.controller->on_result(late_ok, 2009);
    rig.controller->on_result(late_ok, 2010);
    MP_CHECK(test, rig.controller->snapshots()[0].state == BlockState::accepted);
    MP_EQ(test, rig.controller->metrics().cumulative.late_acknowledgements, 1u);
    MP_EQ(test, rig.controller->metrics().cumulative.daemon_accepted, 1u);
    MP_EQ(test, rig.controller->snapshots()[0].attempts.size(), 1u);
    // Correct-session late rejection after unknown outcome.
    SubmitSetup reject_setup(fixture);
    ControllerRig reject_rig;
    reject_rig.init(*reject_setup.registry);
    MP_CHECK(test, reject_rig.controller->admit_candidate(
        *reject_setup.receipt, reject_setup.built, reject_setup.chain, 2000,
        std::optional<Hash32>{reject_setup.expected_hash}).status ==
        CandidateLedgerStatus::admitted);
    pump_once(reject_rig, 2000, reject_setup.chain);
    auto reject_cmd = reject_rig.commands.front();
    reject_rig.controller->on_result(unknown_result(reject_cmd), 2001);
    reject_rig.controller->on_result(rejected_result(reject_cmd, -7), 2002);
    MP_CHECK(test, reject_rig.controller->snapshots()[0].state ==
                       BlockState::rejected);
    MP_EQ(test, reject_rig.controller->metrics().cumulative.late_acknowledgements, 1u);
    reject_rig.controller->on_result(rejected_result(reject_cmd, -7), 2003);
    MP_EQ(test, reject_rig.controller->metrics().cumulative.late_acknowledgements, 1u);
    MP_EQ(test, reject_rig.controller->metrics().cumulative.daemon_rejected, 1u);
}

void test_reconciliation_identity_coherence_and_deadlines(
    mp_test::Runner& test, const FixtureData& fixture) {
    SubmitSetup setup(fixture);
    ControllerRig rig;
    rig.init(*setup.registry);
    MP_CHECK(test, rig.controller->admit_candidate(
        *setup.receipt, setup.built, setup.chain, 2000,
        std::optional<Hash32>{setup.expected_hash}).status ==
        CandidateLedgerStatus::admitted);
    std::uint64_t now = 2000;
    pump_once(rig, now, setup.chain);
    rig.controller->on_result(accepted_result(rig.commands.front()), now + 1);
    now += 2;
    const std::uint64_t height = setup.height;
    const Hash32 hash = setup.expected_hash;
    Hash32 other = hash;
    other[0] ^= 0x42;

    // Wrong header hash at correct height (non-orphan) is contradictory.
    pump_until_command(rig, now, setup.chain, SubmissionRpcKind::get_info);
    auto cmd = rig.commands.front();
    rig.controller->on_result(info_result(cmd, height + 5, hash), now);
    ++now;
    pump_until_command(rig, now, setup.chain,
                       SubmissionRpcKind::get_block_header_by_hash);
    cmd = rig.commands.front();
    rig.controller->on_result(
        header_result(cmd, height, other, Hash32{}, 4, false), now);
    MP_CHECK(test, rig.controller->snapshots()[0].state == BlockState::accepted);
    MP_CHECK(test, rig.controller->snapshots()[0].last_observation ==
                       ReconciliationObservation::inconclusive_contradictory);
    MP_CHECK(test, rig.controller->metrics().cumulative.reconciliation_contradictions >= 1u);

    // Wrong orphan header hash is also contradictory, never orphan proof.
    now += 200;
    pump_until_command(rig, now, setup.chain, SubmissionRpcKind::get_info);
    cmd = rig.commands.front();
    rig.controller->on_result(info_result(cmd, height + 5, hash), now);
    ++now;
    pump_until_command(rig, now, setup.chain,
                       SubmissionRpcKind::get_block_header_by_hash);
    cmd = rig.commands.front();
    rig.controller->on_result(
        header_result(cmd, height, other, Hash32{}, 4, true), now);
    MP_CHECK(test, rig.controller->snapshots()[0].state == BlockState::accepted);
    MP_CHECK(test, rig.controller->snapshots()[0].last_observation ==
                       ReconciliationObservation::inconclusive_contradictory);

    // Same-height tip change during reconciliation: final fresh status check
    // sees a different top hash and discards the observation.
    now += 200;
    pump_until_command(rig, now, setup.chain, SubmissionRpcKind::get_info);
    cmd = rig.commands.front();
    rig.controller->on_result(info_result(cmd, height + 5, hash), now);
    ++now;
    pump_until_command(rig, now, setup.chain,
                       SubmissionRpcKind::get_block_header_by_hash);
    cmd = rig.commands.front();
    rig.controller->on_result(
        header_result(cmd, height, hash, Hash32{}, 4, false), now);
    ++now;
    pump_until_command(rig, now, setup.chain,
                       SubmissionRpcKind::get_block_header_by_height);
    cmd = rig.commands.front();
    rig.controller->on_result(
        header_result(cmd, height, hash, Hash32{}, 4, false), now);
    ++now;
    pump_until_command(rig, now, setup.chain, SubmissionRpcKind::get_info);
    cmd = rig.commands.front();
    rig.controller->on_result(info_result(cmd, height + 5, other), now);
    MP_CHECK(test, rig.controller->snapshots()[0].state == BlockState::accepted);
    MP_CHECK(test, rig.controller->snapshots()[0].last_observation ==
                       ReconciliationObservation::stale_chain_changed);
    MP_CHECK(test, rig.controller->metrics().cumulative.stale_reconciliation_observations >= 1u);

    // Height advancement during reconciliation also discarded.
    now += 200;
    pump_until_command(rig, now, setup.chain, SubmissionRpcKind::get_info);
    cmd = rig.commands.front();
    rig.controller->on_result(info_result(cmd, height + 5, hash), now);
    ++now;
    pump_until_command(rig, now, setup.chain,
                       SubmissionRpcKind::get_block_header_by_hash);
    cmd = rig.commands.front();
    rig.controller->on_result(
        header_result(cmd, height, hash, Hash32{}, 4, false), now);
    ++now;
    pump_until_command(rig, now, setup.chain,
                       SubmissionRpcKind::get_block_header_by_height);
    cmd = rig.commands.front();
    rig.controller->on_result(
        header_result(cmd, height, hash, Hash32{}, 4, false), now);
    ++now;
    pump_until_command(rig, now, setup.chain, SubmissionRpcKind::get_info);
    cmd = rig.commands.front();
    rig.controller->on_result(info_result(cmd, height + 6, hash), now);
    MP_CHECK(test, rig.controller->snapshots()[0].state == BlockState::accepted);
    MP_CHECK(test, rig.controller->snapshots()[0].last_observation ==
                       ReconciliationObservation::stale_chain_changed);

    // Whole-plan deadline: late reconciliation response is discarded rather
    // than treated as fresh chain evidence.
    now += 200;
    pump_until_command(rig, now, setup.chain, SubmissionRpcKind::get_info);
    cmd = rig.commands.front();
    now += rig.controller->metrics().cumulative.reconciliation_plan_timeouts + 2000;
    rig.controller->on_result(info_result(cmd, height + 5, hash), now);
    MP_CHECK(test, rig.controller->snapshots()[0].state == BlockState::accepted);
    MP_CHECK(test, rig.controller->snapshots()[0].last_observation ==
                       ReconciliationObservation::inconclusive_timeout);
    MP_CHECK(test, rig.controller->metrics().cumulative.reconciliation_plan_timeouts >= 1u);

    // Unknown block absence (with coherent final status) retains last known
    // canonical state and marks not_observable.
    now += 200;
    pump_until_command(rig, now, setup.chain, SubmissionRpcKind::get_info);
    cmd = rig.commands.front();
    rig.controller->on_result(info_result(cmd, height + 5, hash), now);
    ++now;
    pump_until_command(rig, now, setup.chain,
                       SubmissionRpcKind::get_block_header_by_hash);
    cmd = rig.commands.front();
    SubmissionRpcResult absent;
    absent.session_id = cmd.session_id;
    absent.controller_lifetime = cmd.controller_lifetime;
    absent.generation = cmd.generation;
    absent.candidate_key = cmd.candidate_key;
    absent.stage = cmd.stage;
    absent.candidate_hash = cmd.candidate_hash;
    absent.kind = cmd.kind;
    absent.request_fully_sent = true;
    absent.transmission_started = true;
    absent.response_received = true;
    absent.error = RpcError::rpc_error;
    absent.rpc_error_code = -5;
    rig.controller->on_result(absent, now);
    ++now;
    pump_until_command(rig, now, setup.chain, SubmissionRpcKind::get_info);
    cmd = rig.commands.front();
    rig.controller->on_result(info_result(cmd, height + 5, hash), now);
    MP_CHECK(test, rig.controller->snapshots()[0].state == BlockState::accepted);
    MP_CHECK(test, rig.controller->snapshots()[0].last_observation ==
                       ReconciliationObservation::not_observable);
    MP_CHECK(test, rig.controller->metrics().cumulative.reconciliation_absences >= 1u);
}

void test_maturity_rollback_and_rejected_reconciliation(
    mp_test::Runner& test, const FixtureData& fixture) {
    SubmitSetup setup(fixture);
    ControllerRig rig;
    rig.init(*setup.registry);
    MP_CHECK(test, rig.controller->admit_candidate(
        *setup.receipt, setup.built, setup.chain, 2000,
        std::optional<Hash32>{setup.expected_hash}).status ==
        CandidateLedgerStatus::admitted);
    std::uint64_t now = 2000;
    pump_once(rig, now, setup.chain);
    rig.controller->on_result(accepted_result(rig.commands.front()), now + 1);
    now += 2;
    const std::uint64_t height = setup.height;
    const Hash32 hash = setup.expected_hash;
    complete_reconciliation_to_canonical(rig, now, setup.chain, height, hash,
                                         height + swap_coinbase_unlock_window,
                                         hash, true);
    auto snaps = rig.controller->snapshots();
    MP_CHECK(test, snaps[0].state == BlockState::matured);
    MP_EQ(test, rig.controller->metrics().current.matured, 1u);
    // Shorter-chain reorg keeps the block canonical but coinbase immature.
    now += 200;
    complete_reconciliation_to_canonical(rig, now, setup.chain, height, hash,
                                         height + 10, hash, false);
    snaps = rig.controller->snapshots();
    MP_CHECK(test, snaps[0].state == BlockState::confirmed);
    MP_CHECK(test, snaps[0].canonical);
    MP_CHECK(test, !snaps[0].matured);
    MP_EQ(test, snaps[0].confirmations, 10u);
    MP_EQ(test, rig.controller->metrics().cumulative.maturity_revocations, 1u);
    MP_EQ(test, rig.controller->metrics().current.matured, 0u);
    MP_EQ(test, rig.controller->metrics().current.confirmed, 1u);
    bool has_revoked_evidence = false;
    for (const auto& ev : snaps[0].evidence)
        if (ev.event == "block_maturity_revoked") has_revoked_evidence = true;
    MP_CHECK(test, has_revoked_evidence);
    // Re-matures when chain height reaches unlock height again.
    now += 200;
    complete_reconciliation_to_canonical(rig, now, setup.chain, height, hash,
                                         height + swap_coinbase_unlock_window,
                                         hash, true);
    snaps = rig.controller->snapshots();
    MP_CHECK(test, snaps[0].state == BlockState::matured);
    MP_EQ(test, rig.controller->metrics().cumulative.matured_blocks, 2u);
    // Matured block becomes orphaned through coherent alternative-chain plan.
    now += 200;
    pump_until_command(rig, now, setup.chain, SubmissionRpcKind::get_info);
    auto cmd = rig.commands.front();
    rig.controller->on_result(info_result(cmd, height + 60, hash), now);
    ++now;
    pump_until_command(rig, now, setup.chain,
                       SubmissionRpcKind::get_block_header_by_hash);
    cmd = rig.commands.front();
    rig.controller->on_result(
        header_result(cmd, height, hash, Hash32{}, 59, true), now);
    ++now;
    pump_until_command(rig, now, setup.chain, SubmissionRpcKind::get_info);
    cmd = rig.commands.front();
    rig.controller->on_result(info_result(cmd, height + 60, hash), now);
    snaps = rig.controller->snapshots();
    MP_CHECK(test, snaps[0].state == BlockState::orphaned);
    MP_CHECK(test, !snaps[0].canonical && !snaps[0].matured);
    MP_EQ(test, snaps[0].confirmations, 0u);
    // Orphaned block restored to canonical and matured again.
    now += 200;
    complete_reconciliation_to_canonical(rig, now, setup.chain, height, hash,
                                         height + 60, hash, true);
    snaps = rig.controller->snapshots();
    MP_CHECK(test, snaps[0].state == BlockState::matured);
    MP_CHECK(test, rig.controller->metrics().cumulative.restored_blocks == 1u);

    // Rejected / definitely-not-sent candidates continue reconciliation and
    // can be proven canonical without another submission attempt.
    SubmitSetup rejected_setup(fixture);
    ControllerRig rejected_rig;
    rejected_rig.init(*rejected_setup.registry);
    MP_CHECK(test, rejected_rig.controller->admit_candidate(
        *rejected_setup.receipt, rejected_setup.built, rejected_setup.chain,
        2000, std::optional<Hash32>{rejected_setup.expected_hash}).status ==
        CandidateLedgerStatus::admitted);
    std::uint64_t rejected_now = 2000;
    pump_once(rejected_rig, rejected_now, rejected_setup.chain);
    rejected_rig.controller->on_result(
        rejected_result(rejected_rig.commands.front(), -7), rejected_now + 1);
    rejected_now += 200;
    complete_reconciliation_to_canonical(
        rejected_rig, rejected_now, rejected_setup.chain,
        rejected_setup.height, rejected_setup.expected_hash,
        rejected_setup.height + 1, rejected_setup.expected_hash, false);
    MP_CHECK(test, rejected_rig.controller->snapshots()[0].state ==
                       BlockState::confirmed);
    MP_EQ(test, rejected_rig.controller->metrics().cumulative.submission_attempts, 1u);
    MP_CHECK(test, rejected_rig.controller->snapshots()[0].last_observation ==
                       ReconciliationObservation::canonical);
}

void test_mock_chain_transitions(mp_test::Runner& test, const FixtureData& fixture) {
    const auto parsed = parse_block_template(fixture.block);
    if (!parsed) throw std::runtime_error("mock chain fixture parse failed");
    const std::uint64_t fixture_height = parsed.value.coinbase_height;
    const Hash32 fixture_prev = parsed.value.header.previous_hash;
    MockChain chain(fixture_height, fixture_prev, fixture.difficulty);
    MP_EQ(test, chain.chain_height(), fixture_height);
    const Hash32 candidate_hash = compute_canonical_block_hash(fixture.hashing_blob);
    auto accepted = chain.submit_block_bytes(fixture.block, fixture.block,
                                             std::optional<Hash32>{candidate_hash});
    MP_CHECK(test, accepted == MockChainSubmitResult::accepted);
    MP_EQ(test, chain.chain_height(), fixture_height + 1);
    auto duplicate = chain.submit_block_bytes(fixture.block, fixture.block,
                                              std::optional<Hash32>{candidate_hash});
    MP_CHECK(test, duplicate == MockChainSubmitResult::duplicate);
    MP_EQ(test, chain.confirmations_for(candidate_hash, fixture_height), 1u);
    MP_CHECK(test, !chain.is_matured(candidate_hash, fixture_height,
                                     fixture_height + swap_coinbase_unlock_window));
    // Chain height must reach coinbase unlock_time (height + 60).
    chain.advance_synthetic_blocks(58, 1);
    MP_EQ(test, chain.chain_height(), fixture_height + 59);
    MP_CHECK(test, !chain.is_matured(candidate_hash, fixture_height,
                                     fixture_height + swap_coinbase_unlock_window));
    chain.advance_synthetic_blocks(1, 2);
    MP_EQ(test, chain.chain_height(), fixture_height + 60);
    MP_CHECK(test, chain.is_matured(candidate_hash, fixture_height,
                                    fixture_height + swap_coinbase_unlock_window));
    // Same-height reorganization moves the submitted block to alternative.
    Hash32 replacement{};
    replacement.fill(0x42);
    chain.reorganize_from(fixture_height, {replacement});
    MP_EQ(test, chain.chain_height(), fixture_height + 1);
    auto alt = chain.find_header_by_hash(candidate_hash);
    MP_CHECK(test, alt.found && alt.orphan_status);
    MP_CHECK(test, !chain.is_canonical(candidate_hash, fixture_height));
    // Lower-height reorganization.
    chain.reorganize_from(fixture_height - 1, {});
    MP_EQ(test, chain.chain_height(), fixture_height - 1);
    // Deep reorganization (fork below candidate height) and restoration.
    Hash32 deep_a{};
    deep_a.fill(0x55);
    Hash32 deep_b{};
    deep_b.fill(0x66);
    chain.reorganize_from(fixture_height - 2, {deep_a, deep_b});
    MP_EQ(test, chain.chain_height(), fixture_height);
    // Restore alternative block at fixture_height requires its parent to match;
    // install its recorded previous hash state by using the original chain.
    MockChain chain2(fixture_height, fixture_prev, fixture.difficulty);
    (void)chain2.submit_block_bytes(fixture.block, fixture.block,
                                    std::optional<Hash32>{candidate_hash});
    chain2.advance_synthetic_blocks(59, 3);
    Hash32 alt_hash{};
    alt_hash.fill(0x99);
    chain2.reorganize_from(fixture_height, {alt_hash});
    MP_CHECK(test, chain2.find_header_by_hash(candidate_hash).orphan_status);
    MP_CHECK(test, chain2.restore_alternative_block(candidate_hash));
    MP_CHECK(test, chain2.is_canonical(candidate_hash, fixture_height));
}

void test_submitblock_contract_helpers(mp_test::Runner& test) {
    const std::string hex = "0b0b";
    const std::string request = build_submit_block_request("id-1", hex);
    MP_CHECK(test, request ==
                       "{\"jsonrpc\":\"2.0\",\"id\":\"id-1\",\"method\":\"submitblock\","
                       "\"params\":[\"0b0b\"]}");
    DaemonRpcLimits limits;
    SubmitBlockResult result;
    auto ok = parse_submit_block_response(
        "{\"jsonrpc\":\"2.0\",\"id\":\"id-1\",\"result\":{\"status\":\"OK\",\"untrusted\":false}}",
        "id-1", limits, result);
    MP_CHECK(test, ok && result.status == "OK" && !result.untrusted);
    SubmitBlockResult rejected;
    auto err = parse_submit_block_response(
        "{\"jsonrpc\":\"2.0\",\"id\":\"id-1\",\"error\":{\"code\":-7,\"message\":\"Block not accepted\"}}",
        "id-1", limits, rejected);
    MP_CHECK(test, !err && err.error == RpcError::rpc_error && err.rpc_error_code == -7);
    SubmissionTransportOutcome o1 = classify_submit_block_exchange(
        HttpTransportError::connection_reset, true, false, 10,
        RpcParseOutcome{}, false, {});
    MP_CHECK(test, o1 == SubmissionTransportOutcome::unknown);
    SubmissionTransportOutcome o2 = classify_submit_block_exchange(
        HttpTransportError::connection_reset, false, false, 0,
        RpcParseOutcome{}, false, {});
    MP_CHECK(test, o2 == SubmissionTransportOutcome::not_submitted);
    RpcParseOutcome rpc_error;
    rpc_error.error = RpcError::rpc_error;
    rpc_error.rpc_error_code = -7;
    SubmissionTransportOutcome o3 = classify_submit_block_exchange(
        HttpTransportError::none, true, true, 100, rpc_error, false, {});
    MP_CHECK(test, o3 == SubmissionTransportOutcome::rejected);
    RpcParseOutcome malformed;
    malformed.error = RpcError::response_id_mismatch;
    SubmissionTransportOutcome o4 = classify_submit_block_exchange(
        HttpTransportError::none, true, true, 100, malformed, false, {});
    MP_CHECK(test, o4 == SubmissionTransportOutcome::unknown);
    RpcParseOutcome parsed_ok;
    SubmissionTransportOutcome o5 = classify_submit_block_exchange(
        HttpTransportError::none, true, true, 100, parsed_ok, false, "OK");
    MP_CHECK(test, o5 == SubmissionTransportOutcome::accepted);
    SubmissionTransportOutcome o6 = classify_submit_block_exchange(
        HttpTransportError::none, true, true, 100, parsed_ok, false, "DUPLICATE");
    MP_CHECK(test, o6 == SubmissionTransportOutcome::unknown);
}

} // namespace


void test_reconciliation_shared_prerequisite_gating_and_log_dedup(
    mp_test::Runner& test, const FixtureData& fixture22,
    const FixtureData& fixture23) {
    SubmitSetup setup(fixture22);
    // Align the shared allocator with fixture23's retained nonce8 value.
    for (int i = 0; i < 2; ++i) {
        auto dummy = setup.registry->open_session(
            "mp-rel-003-dummy-" + std::to_string(i));
        MP_CHECK(test, dummy.status == SessionOpenStatus::opened);
        IssueJobRequest di;
        di.session = dummy.session;
        di.template_ref = setup.snapshot;
        di.share_difficulty = fixture22.difficulty;
        auto dj = setup.registry->issue(di);
        MP_CHECK(test, dj.status == IssueStatus::issued && bool(dj.job));
    }
    auto second = make_second_fixture_candidate(
        *setup.registry, fixture23, "tpl-mp-rel-003-23", "mp-rel-003-worker.2");

    ControllerRig rig;
    BlockLifecycleLimits limits;
    limits.reconciliation_interval_ms = 30;
    rig.init(*setup.registry, true, limits);

    std::uint64_t now = 2000;
    MP_CHECK(test, rig.controller->admit_candidate(
        *setup.receipt, setup.built, setup.chain, now,
        std::optional<Hash32>{setup.expected_hash}).status ==
        CandidateLedgerStatus::admitted);
    pump_once(rig, now, setup.chain);
    MP_CHECK(test, rig.commands.size() == 1u &&
                       rig.commands.front().kind == SubmissionRpcKind::submit_block);
    rig.controller->on_result(accepted_result(rig.commands.front()), now + 1);
    now += 2;

    // Confirm the first candidate so only the second is eligible to submit.
    FreshChainState chain_first = setup.chain;
    chain_first.tip_height = fixture23_height(fixture22) + 1;
    chain_first.top_hash = setup.expected_hash;
    complete_reconciliation_to_canonical(
        rig, now, chain_first, setup.height, setup.expected_hash,
        fixture23_height(fixture22) + 1, setup.expected_hash, false);

    FreshChainState chain_second = second.chain;
    MP_CHECK(test, rig.controller->admit_candidate(
        *second.receipt, second.built, chain_second, now,
        std::optional<Hash32>{second.expected}).status ==
        CandidateLedgerStatus::admitted);
    pump_once(rig, now, chain_second);
    MP_CHECK(test, rig.commands.size() == 1u &&
                       rig.commands.front().kind == SubmissionRpcKind::submit_block);
    rig.controller->on_result(accepted_result(rig.commands.front()), now + 1);
    now += 2;
    MP_EQ(test, rig.controller->metrics().cumulative.submission_attempts, 2u);

    FreshChainState chain;
    chain.tip_known = true;
    chain.tip_authorized = true;
    chain.synchronized = true;
    chain.tip_height = fixture23_height(fixture23) + 2;
    chain.top_hash.fill(0x5c);
    chain.next_difficulty = fixture22.difficulty;
    chain.observed_ms = now;
    chain.has_tip_deadline = true;
    chain.tip_deadline_ms = 1000000;
    chain.authority_generation = 3;
    chain.daemon_generation = 3;

    // Shared daemon-authority prerequisite failure: one global retry gate
    // bounds reconciliation to one query per bounded interval instead of one
    // per pending record, and repeated diagnostics collapse to one episode.
    now = 3000;
    const auto baseline_metrics = rig.controller->metrics();
    const std::uint64_t baseline_queries =
        baseline_metrics.cumulative.reconciliation_queries;
    const std::uint64_t baseline_errors =
        baseline_metrics.cumulative.reconciliation_errors;
    pump_once(rig, now, chain);
    MP_CHECK(test, rig.commands.size() == 1u &&
                       rig.commands.front().kind == SubmissionRpcKind::get_info);
    rig.controller->on_result(
        failed_status_result(rig.commands.front(), RpcError::connect_refused), now);
    const std::uint64_t first_error_count =
        rig.controller->metrics().cumulative.reconciliation_errors;
    const std::uint64_t first_query_count =
        rig.controller->metrics().cumulative.reconciliation_queries;
    MP_EQ(test, first_error_count - baseline_errors, 1u);
    MP_EQ(test, first_query_count - baseline_queries, 1u);
    MP_EQ(test, rig.count_logs("reconciliation_inconclusive"), 1u);
    MP_EQ(test, rig.controller->metrics().current.total_candidates, 2u);
    MP_EQ(test, rig.controller->metrics().current.pending_reconciliation, 2u);

    // Before the bounded retry deadline no per-record query is scheduled.
    for (std::uint64_t t = 3001; t < 3030; ++t) {
        pump_once(rig, t, chain);
        MP_CHECK(test, rig.commands.empty());
    }
    MP_EQ(test, rig.controller->metrics().cumulative.reconciliation_queries,
          baseline_queries + 1u);

    // At the retry deadline exactly one shared query resumes; the same failure
    // does not emit another diagnostic or amplify across both records.
    now = 3030;
    std::uint64_t evaluation_count = 1;
    for (int i = 0; i < 20; ++i) {
        pump_once(rig, now, chain);
        if (!rig.commands.empty()) {
            MP_EQ(test, rig.commands.size(), 1u);
            MP_CHECK(test, rig.commands.front().kind ==
                               SubmissionRpcKind::get_info);
            rig.controller->on_result(
                failed_status_result(rig.commands.front(),
                                     RpcError::connect_refused),
                now);
            ++evaluation_count;
        }
        now += 30;
    }
    const auto gated = rig.controller->metrics();
    MP_EQ(test, gated.cumulative.reconciliation_queries - baseline_queries,
          evaluation_count);
    MP_EQ(test, gated.cumulative.reconciliation_errors - baseline_errors,
          evaluation_count);
    MP_EQ(test, rig.count_logs("reconciliation_inconclusive"), 1u);
    MP_EQ(test, gated.current.total_candidates, 2u);
    MP_EQ(test, gated.current.pending_reconciliation, 2u);
    MP_EQ(test, gated.cumulative.submission_attempts, 2u);

    // Authority returns: pending records resume promptly and complete without
    // resubmission; a later failure starts a new diagnostic episode.
    auto complete_next = [&]() {
        pump_once(rig, now, chain);
        MP_CHECK(test, rig.commands.size() == 1u &&
                           rig.commands.front().kind ==
                               SubmissionRpcKind::get_info);
        auto cmd = rig.commands.front();
        std::uint64_t candidate_height =
            cmd.candidate_hash == setup.expected_hash ? setup.height
                                                      : second.chain.tip_height;
        rig.controller->on_result(
            info_result(cmd, chain.tip_height, chain.top_hash), now);
        ++now;
        pump_once(rig, now, chain);
        MP_CHECK(test, rig.commands.size() == 1u &&
                           rig.commands.front().kind ==
                               SubmissionRpcKind::get_block_header_by_hash);
        cmd = rig.commands.front();
        const std::uint64_t depth = chain.tip_height > candidate_height
                                        ? chain.tip_height - candidate_height - 1
                                        : 0;
        rig.controller->on_result(
            header_result(cmd, candidate_height, cmd.candidate_hash,
                          Hash32{}, depth, false),
            now);
        ++now;
        pump_once(rig, now, chain);
        MP_CHECK(test, rig.commands.size() == 1u &&
                           rig.commands.front().kind ==
                               SubmissionRpcKind::get_block_header_by_height);
        cmd = rig.commands.front();
        rig.controller->on_result(
            header_result(cmd, candidate_height, cmd.candidate_hash,
                          Hash32{}, depth, false),
            now);
        ++now;
        pump_once(rig, now, chain);
        MP_CHECK(test, rig.commands.size() == 1u &&
                           rig.commands.front().kind ==
                               SubmissionRpcKind::get_info);
        cmd = rig.commands.front();
        rig.controller->on_result(
            info_result(cmd, chain.tip_height, chain.top_hash), now);
        ++now;
    };
    complete_next();
    complete_next();
    const auto recovered = rig.controller->metrics();
    MP_EQ(test, recovered.current.unresolved_reconciliation_failures, 0u);
    MP_EQ(test, recovered.current.total_candidates, 2u);
    MP_EQ(test, recovered.cumulative.submission_attempts, 2u);
    MP_EQ(test, recovered.cumulative.confirmed_blocks, 2u);
    auto snaps = rig.controller->snapshots();
    MP_EQ(test, snaps.size(), 2u);
    for (const auto& snap : snaps) {
        MP_CHECK(test, snap.canonical);
        MP_CHECK(test, snap.state == BlockState::confirmed);
        MP_CHECK(test, snap.last_observation == ReconciliationObservation::canonical);
    }

    now += 31;
    pump_once(rig, now, chain);
    MP_CHECK(test, rig.commands.size() == 1u &&
                       rig.commands.front().kind == SubmissionRpcKind::get_info);
    rig.controller->on_result(
        failed_status_result(rig.commands.front(), RpcError::connect_refused),
        now);
    MP_EQ(test, rig.count_logs("reconciliation_inconclusive"), 2u);
    MP_EQ(test, rig.controller->metrics().cumulative.submission_attempts, 2u);
}

int main(int argc, char** argv) {
    mp_test::Runner test("mp-block-submission-tests");
    try {
        if (argc < 5) throw std::invalid_argument("expected two fixture txt/block pairs");
        const auto fixture = load_fixture(argv[1], argv[2]);
        const auto fixture23 = load_fixture(argv[3], argv[4]);
        test_lifecycle_extended(test);
        test_candidate_authority_and_duplicates(test, fixture);
        test_alternative_proofs_share_block_identity(test, fixture);
        test_eligibility_parent_invalidation_and_same_parent(test, fixture);
        test_eligibility_retry_context_and_deduplication(test, fixture);
        test_eligibility_unchanged_tip_refresh_and_authority_expiry(test, fixture);
        test_eligibility_gauge_classification_and_archival(test, fixture);
        test_submission_outcomes_and_duplicate_suppression(test, fixture);
        test_confirmation_maturity_and_reorganizations(test, fixture);
        test_reconciliation_faults_and_contradictions(test, fixture);
        test_unresolved_reconciliation_gauge_and_archive_window(test, fixture);
        test_reconciliation_cause_classification(test, fixture);
        test_capacity_saturation_shutdown_and_reconciliation_repeat(test, fixture);
        test_fabricated_and_edge_eligibility_regressions(test, fixture);
        test_late_result_identity_and_idempotency(test, fixture);
        test_reconciliation_identity_coherence_and_deadlines(test, fixture);
        test_maturity_rollback_and_rejected_reconciliation(test, fixture);
        test_pressure_retention_archives_terminal_before_hold(test, fixture);
        test_async_retention_headroom_and_backpressure(test, fixture);
        test_candidate_capacity_and_cross_template_mismatch(test, fixture, fixture23);
        test_reconciliation_shared_prerequisite_gating_and_log_dedup(
            test, fixture, fixture23);
        test_mock_chain_transitions(test, fixture);
        test_submitblock_contract_helpers(test);
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << error.what() << '\n';
        return 1;
    }
    return test.finish();
}
