// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Swap MicroPool contributors
//
// Instrumented test build only (compiled into tst_micropool_instrumented).
#include "tst/micropool/test_support.hpp"
#include <string>
#include <cstdlib>
#include <mutex>

#include "tst/micropool/block_submission.hpp"
#include "tst/micropool/block_template.hpp"
#include "tst/micropool/jobs.hpp"

namespace tst::micropool::test_support {

void ControllerProbe::forget_archived(BlockSubmissionController& controller,
                                      std::uint64_t sequence) {
    controller.forget_archived(sequence);
}

bool ControllerProbe::reconciliation_targets(const BlockSubmissionController& controller,
                                             std::uint64_t sequence) {
    return controller.reconcile_.active && controller.reconcile_.archived &&
           controller.reconcile_.candidate_key == sequence;
}

bool ControllerProbe::apply_archived_observation(
    BlockSubmissionController& controller, std::uint64_t sequence,
    std::uint64_t now_ms, std::uint64_t chain_height, const Hash32& top_hash,
    bool canonical, bool orphan_status, std::uint64_t depth,
    ReconciliationObservation observation) {
    auto* archived = controller.find_archived(sequence);
    if (archived == nullptr) return false;
    controller.apply_archived_observation(*archived, now_ms, chain_height, top_hash,
                                          canonical, orphan_status, depth, observation);
    return true;
}

std::shared_ptr<const AdmittedCandidate> CandidateForge::forge(const AdmittedCandidate& base,
                                                               const Mutation& m) {
    auto out = std::shared_ptr<AdmittedCandidate>(new AdmittedCandidate());
    AdmittedCandidate& c = *out;
    c.admission_sequence_ = base.admission_sequence_;
    c.block_hash_ = base.block_hash_;
    c.pow_hash_ = base.pow_hash_;
    c.cycle_digest_ = base.cycle_digest_;
    c.height_ = base.height_;
    c.previous_hash_ = base.previous_hash_;
    c.template_id_ = base.template_id_;
    c.template_content_digest_ = base.template_content_digest_;
    c.nonce8_ = base.nonce8_;
    c.search_nonce_ = base.search_nonce_;
    c.proof_ = base.proof_;
    c.share_difficulty_ = base.share_difficulty_;
    c.network_difficulty_ = base.network_difficulty_;
    c.pre_pow_ = base.pre_pow_;
    c.serialized_block_ = base.serialized_block_;
    c.hashing_blob_ = base.hashing_blob_;
    c.miner_tx_unlock_time_ = base.miner_tx_unlock_time_;
    c.session_ = base.session_;
    c.job_generation_ = base.job_generation_;
    c.wire_id_ = base.wire_id_;
    c.original_template_ = base.original_template_;
    c.admission_parent_class_ = base.admission_parent_class_;
    c.authority_generation_ = base.authority_generation_;
    c.daemon_generation_ = base.daemon_generation_;
    c.admitted_ms_ = base.admitted_ms_;

    if (m.proof) c.proof_ = *m.proof;
    if (m.nonce8) c.nonce8_ = *m.nonce8;
    if (m.admission_sequence) c.admission_sequence_ = *m.admission_sequence;
    if (m.share_difficulty) c.share_difficulty_ = *m.share_difficulty;
    if (m.rebind_network_difficulty && c.original_template_ &&
        c.original_template_->full_template() != nullptr) {
        const ParsedBlockTemplate* parsed = c.original_template_->full_template();
        TemplateMetadata metadata;
        metadata.height = c.original_template_->height();
        metadata.previous_hash = c.original_template_->previous_hash();
        metadata.network_difficulty = *m.rebind_network_difficulty;
        auto admitted = admit_block_template(c.original_template_->template_id(),
                                             parsed->original_blob, parsed->hashing_blob,
                                             metadata);
        if (admitted && admitted.snapshot) {
            c.original_template_ = admitted.snapshot;
            c.template_content_digest_ = admitted.snapshot->content_digest();
            c.network_difficulty_ = *m.rebind_network_difficulty;
        }
    }
    if (m.recompute_bytes && c.original_template_ &&
        c.original_template_->full_template() != nullptr) {
        Bytes pre_pow = c.original_template_->pre_pow_prefix();
        const auto nonce_bytes = encode_nonce8_le(c.nonce8_);
        pre_pow.insert(pre_pow.end(), nonce_bytes.begin(), nonce_bytes.end());
        c.pre_pow_ = pre_pow;
        const auto rebuilt = build_block_candidate(*c.original_template_->full_template(),
                                                   c.nonce8_, c.search_nonce_, c.proof_, pre_pow);
        if (rebuilt) {
            c.serialized_block_ = rebuilt.value.serialized_block;
            c.hashing_blob_ = rebuilt.value.hashing_blob;
            c.block_hash_ = rebuilt.value.block_hash;
            // Every stored digest is recomputed, so only the cryptographic
            // proof/target relation is wrong (AUD-P3-03 "relationally
            // consistent" mutation).
            c.pow_hash_ = rebuilt.value.pow_hash;
            c.cycle_digest_ = rebuilt.value.cycle_digest;
        }
    }
    if (m.serialized_block) c.serialized_block_ = *m.serialized_block;
    if (m.canonical_block_hash) c.block_hash_ = *m.canonical_block_hash;
    return out;
}

} // namespace tst::micropool::test_support

namespace tst::micropool::test_support {
namespace {
struct HttpWriteFaultState {
    std::mutex mutex;
    bool armed = false;
    bool one_shot = true;
    std::string path;
    std::size_t cap = 0;
    std::uint64_t fired = 0;
    bool env_checked = false;
};
HttpWriteFaultState& http_write_fault_state() {
    static HttpWriteFaultState state;
    return state;
}
} // namespace

void HttpWriteFault::set(std::string path, std::size_t cap, bool one_shot) {
    auto& st = http_write_fault_state();
    std::lock_guard<std::mutex> lock(st.mutex);
    st.armed = true;
    st.one_shot = one_shot;
    st.path = std::move(path);
    st.cap = cap;
    st.env_checked = true; // explicit arming overrides the environment
}

void HttpWriteFault::clear() {
    auto& st = http_write_fault_state();
    std::lock_guard<std::mutex> lock(st.mutex);
    st.armed = false;
    st.env_checked = true;
}

std::optional<std::size_t> HttpWriteFault::cap_for(std::string_view path) {
    auto& st = http_write_fault_state();
    std::lock_guard<std::mutex> lock(st.mutex);
    if (!st.env_checked) {
        st.env_checked = true;
        if (const char* v = std::getenv("MP_TEST_SUBMIT_WRITE_LIMIT_BYTES"); v && *v) {
            char* end = nullptr;
            const unsigned long long n = std::strtoull(v, &end, 10);
            if (end && *end == '\0' && n > 0) {
                st.armed = true;
                st.one_shot = true;
                st.path = "/mock_submitblock";
                st.cap = static_cast<std::size_t>(n);
            }
        }
    }
    if (!st.armed || path != st.path) return std::nullopt;
    if (st.one_shot) st.armed = false;
    ++st.fired;
    return st.cap;
}

std::uint64_t HttpWriteFault::fired() {
    auto& st = http_write_fault_state();
    std::lock_guard<std::mutex> lock(st.mutex);
    return st.fired;
}

} // namespace tst::micropool::test_support
