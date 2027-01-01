// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Swap MicroPool contributors
#pragma once

#include "daemon_test_support.hpp"
#include "server_test_support.hpp"
#include "test_support.hpp"

#include "tst/micropool/block_submission.hpp"
#include "tst/micropool/daemon_bridge.hpp"
#include "tst/micropool/mock_chain.hpp"
#include "tst/micropool/protocol.hpp"
#include "tst/micropool/server.hpp"
#include "tst/micropool/verification.hpp"

#include <array>
#include <chrono>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <optional>
#include <string>

namespace mp_block_test {

using namespace tst::micropool;
using namespace mp_daemon_test;
using namespace mp_server_test;

struct CandidateSetup {
    std::unique_ptr<Nonce8Allocator> allocator;
    std::unique_ptr<JobRegistry> registry;
    std::shared_ptr<const TemplateSnapshot> snapshot;
    std::optional<VerificationReceipt> receipt;
    CandidateBlockResult built;
    FreshChainState chain;
    Hash32 expected_hash{};
    uint64_t height = 0;
    Hash32 previous_hash{};

    explicit CandidateSetup(const FixtureData& fixture,
                            std::uint32_t first_sequence = 176515,
                            std::string template_id = "r1-fixture") {
        allocator = std::make_unique<Nonce8Allocator>(0, first_sequence);
        registry = std::make_unique<JobRegistry>(*allocator);
        const auto parsed = parse_block_template(fixture.block);
        if (!parsed) throw std::runtime_error("r1 fixture parse failed");
        height = parsed.value.coinbase_height;
        previous_hash = parsed.value.header.previous_hash;
        TemplatePublication pub = fixture_publication(fixture, std::move(template_id));
        const auto admitted = admit_block_template(
            pub.template_id, pub.block_template_blob, pub.block_hashing_blob,
            pub.metadata);
        if (!admitted) throw std::runtime_error("r1 template admission failed");
        snapshot = admitted.snapshot;
        auto opened = registry->open_session("r1-worker");
        if (opened.status != SessionOpenStatus::opened)
            throw std::runtime_error("r1 open_session failed");
        IssueJobRequest issue;
        issue.session = opened.session;
        issue.template_ref = snapshot;
        issue.share_difficulty = fixture.difficulty;
        issue.issued_unix_ms = 1;
        auto issued = registry->issue(issue);
        if (issued.status != IssueStatus::issued || !issued.job)
            throw std::runtime_error("r1 issue failed");
        SubmissionRequest submit;
        submit.session = opened.session;
        submit.wire_id = issued.job->wire_id;
        submit.height = height;
        submit.nonce = fixture.nonce;
        submit.proof = fixture.proof;
        receipt.emplace(begin_and_evaluate_submission(*registry, submit));
        if (!receipt->network_candidate())
            throw std::runtime_error("r1 proof not network candidate");
        built = construct_block_from_receipt(*registry, *receipt);
        if (!built) throw std::runtime_error("r1 construction failed");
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

inline std::string hash_hex(const Hash32& hash) {
    return encode_hex(std::span<const std::uint8_t>(hash.data(), hash.size()));
}

inline MockSubmissionConfig mock_config_for(
    std::uint16_t port, const Hash32& expected_hash,
    SubmissionMonotonicClock clock = {}) {
    MockSubmissionConfig config;
    config.mock_mode = true;
    config.host = "127.0.0.1";
    config.port = port;
    config.expected_block_hash_hex = hash_hex(expected_hash);
    config.request_timeout_ms = 400;
    config.connect_timeout_ms = 100;
    config.max_request_body_bytes = 4 * 1024 * 1024;
    config.clock = std::move(clock);
    return config;
}

class SubmissionBoundaryBarrier {
public:
    explicit SubmissionBoundaryBarrier(SubmissionBoundary target)
        : target_(target) {}

    void arm() {
        std::lock_guard<std::mutex> lock(mutex_);
        active_ = true;
        reached_ = false;
        released_ = false;
    }

    SubmissionBoundaryHook hook() {
        return [this](SubmissionBoundary boundary) {
            std::unique_lock<std::mutex> lock(mutex_);
            if (static_cast<std::size_t>(boundary) < counts_.size())
                ++counts_[static_cast<std::size_t>(boundary)];
            if (active_ && boundary == target_) {
                reached_ = true;
                changed_.notify_all();
                changed_.wait(lock, [this] { return released_; });
                active_ = false;
                reached_ = false;
            }
        };
    }

    bool wait_reached(int timeout_ms = 2000) {
        std::unique_lock<std::mutex> lock(mutex_);
        return changed_.wait_for(lock, std::chrono::milliseconds(timeout_ms),
                                 [this] { return reached_; });
    }

    void release() {
        std::lock_guard<std::mutex> lock(mutex_);
        released_ = true;
        changed_.notify_all();
    }

    std::size_t count(SubmissionBoundary boundary) const {
        std::lock_guard<std::mutex> lock(mutex_);
        const auto index = static_cast<std::size_t>(boundary);
        return index < counts_.size() ? counts_[index] : 0;
    }

private:
    SubmissionBoundary target_;
    mutable std::mutex mutex_;
    std::condition_variable changed_;
    bool active_ = false;
    bool reached_ = false;
    bool released_ = false;
    std::array<std::size_t, 5> counts_{};
};

inline SubmissionRpcResult accepted_result_for(const SubmissionRpcCommand& command) {
    SubmissionRpcResult result;
    result.session_id = command.session_id;
    result.controller_lifetime = command.controller_lifetime;
    result.generation = command.generation;
    result.candidate_key = command.candidate_key;
    result.stage = command.stage;
    result.kind = command.kind;
    result.candidate_hash = command.candidate_hash;
    result.request_fully_sent = true;
    result.transmission_started = true;
    result.response_received = true;
    result.submission_outcome = SubmissionTransportOutcome::accepted;
    result.submit_status = "OK";
    return result;
}

inline SubmissionRpcResult unknown_result_for(const SubmissionRpcCommand& command) {
    SubmissionRpcResult result = accepted_result_for(command);
    result.response_received = false;
    result.error = RpcError::timeout;
    result.detail = "synthetic_unknown";
    result.submission_outcome = SubmissionTransportOutcome::unknown;
    return result;
}

inline SubmissionRpcResult info_result_for(const SubmissionRpcCommand& command,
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
    result.transmission_started = true;
    result.response_received = true;
    GetInfoResult info;
    info.height = chain_height;
    info.target_height = chain_height;
    info.top_block_hash = top_hash;
    info.top_block_hash_hex = hash_hex(top_hash);
    info.difficulty = UInt128::from_u64(2);
    info.nettype = "mainnet";
    info.outgoing_connections_count = 1;
    info.offline = false;
    info.untrusted = false;
    result.info = info;
    return result;
}

inline SubmissionRpcResult header_result_for(const SubmissionRpcCommand& command,
                                             std::uint64_t height,
                                             const Hash32& hash,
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
    result.transmission_started = true;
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

class AuthorizedTransportRig {
public:
    AuthorizedTransportRig(CandidateSetup& setup, MockSubmissionConfig config)
        : setup_(setup) {
        transport_ = std::make_unique<MockSubmissionTransport>(std::move(config));
        controller_ = std::make_unique<BlockSubmissionController>(
            *setup.registry, limits_, true,
            [this](const SubmissionRpcCommand& command, std::string& error) {
                return transport_->enqueue(command, error);
            },
            BlockLifecycleLogSink{}, transport_->session_id(),
            hash_hex(setup.expected_hash));
    }

    CandidateSetup& setup() { return setup_; }
    MockSubmissionTransport& transport() { return *transport_; }
    BlockSubmissionController& controller() { return *controller_; }
    BlockLifecycleLimits& limits() { return limits_; }

    unsigned admit(std::uint64_t now_ms) {
        return static_cast<unsigned>(controller_->admit_candidate(
            *setup_.receipt, setup_.built, setup_.chain, now_ms,
            std::optional<Hash32>{setup_.expected_hash}).status);
    }

    void tick(std::uint64_t now_ms, const FreshChainState& chain,
              bool allow_submission = true) {
        controller_->tick(now_ms, chain, allow_submission);
    }

    std::vector<SubmissionRpcResult> drain_raw() {
        std::vector<SubmissionRpcResult> results;
        if (transport_->drain_results(results)) return results;
        return {};
    }

    bool pump_result(std::uint64_t now_ms, int timeout_ms = 2000) {
        const auto deadline = std::chrono::steady_clock::now() +
                              std::chrono::milliseconds(timeout_ms);
        while (std::chrono::steady_clock::now() < deadline) {
            auto results = drain_raw();
            if (!results.empty()) {
                for (const auto& result : results)
                    controller_->on_result(result, now_ms);
                return true;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        return false;
    }

private:
    CandidateSetup& setup_;
    BlockLifecycleLimits limits_{};
    std::unique_ptr<MockSubmissionTransport> transport_;
    std::unique_ptr<BlockSubmissionController> controller_;
};

} // namespace mp_block_test
