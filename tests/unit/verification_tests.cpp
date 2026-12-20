// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Swap MicroPool contributors
#include "tst/micropool/block_template.hpp"
#include "tst/micropool/consensus/cuckaroo29s.hpp"
#include "tst/micropool/jobs.hpp"
#include "tst/micropool/verification.hpp"
#include "test_support.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <fstream>
#include <iostream>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

using namespace tst::micropool;

namespace {

static_assert(!std::is_default_constructible_v<VerificationReceipt>);
static_assert(!std::is_aggregate_v<VerificationReceipt>);
static_assert(!std::is_copy_assignable_v<VerificationReceipt>);
static_assert(!std::is_move_assignable_v<VerificationReceipt>);
static_assert(std::is_copy_constructible_v<VerificationReceipt>);
static_assert(!std::is_constructible_v<VerificationReceipt, ProofEvaluation>);
static_assert(!std::is_constructible_v<VerificationReceipt, const SubmissionRequest&>);
static_assert(!std::is_constructible_v<VerificationReceipt, JobRegistry&,
                                        const SubmissionRequest&>);
static_assert(!std::is_default_constructible_v<RegistryAuthority>);
static_assert(!std::is_constructible_v<RegistryAuthority, const RegistryAuthority&>);
static_assert(!std::is_copy_constructible_v<RegistryAuthority>);
static_assert(!std::is_move_constructible_v<RegistryAuthority>);

template <typename Void, typename... Args>
struct IsSettleCallable : std::false_type {};
template <typename... Args>
struct IsSettleCallable<std::void_t<decltype(settle_verification_receipt(
                                      std::declval<Args>()...))>,
                       Args...> : std::true_type {};

template <typename Void, typename... Args>
struct IsConstructCallable : std::false_type {};
template <typename... Args>
struct IsConstructCallable<std::void_t<decltype(construct_block_from_receipt(
                                         std::declval<Args>()...))>,
                           Args...> : std::true_type {};

static_assert(IsSettleCallable<void, JobRegistry&,
                               const VerificationReceipt&>::value);
static_assert(!IsSettleCallable<void, JobRegistry&, const VerificationReceipt&,
                                const SubmissionRequest&>::value);
static_assert(!IsSettleCallable<void, JobRegistry&, const ProofEvaluation&>::value);
static_assert(!IsSettleCallable<void, JobRegistry&, const VerificationReceipt&,
                                const ProofEvaluation&>::value);
static_assert(IsConstructCallable<void, const JobRegistry&,
                                  const VerificationReceipt&>::value);
static_assert(!IsConstructCallable<void, const ProofEvaluation&,
                                   const SubmissionRequest&>::value);
static_assert(!IsConstructCallable<void, const JobRegistry&,
                                   const ProofEvaluation&>::value);
static_assert(!IsConstructCallable<void, const JobRegistry&,
                                   const VerificationReceipt&,
                                   const SubmissionRequest&>::value);

std::string trim(std::string text) {
    while (!text.empty() && (text.back() == '\r' || text.back() == '\n')) text.pop_back();
    return text;
}

Bytes hex_or_throw(std::string_view text) {
    Bytes out;
    auto digit = [](char c) -> unsigned {
        if (c >= '0' && c <= '9') return static_cast<unsigned>(c - '0');
        if (c >= 'a' && c <= 'f') return static_cast<unsigned>(c - 'a' + 10);
        if (c >= 'A' && c <= 'F') return static_cast<unsigned>(c - 'A' + 10);
        throw std::runtime_error("bad hex");
    };
    for (std::size_t i = 0; i < text.size(); i += 2)
        out.push_back(static_cast<std::uint8_t>((digit(text[i]) << 4) | digit(text[i + 1])));
    return out;
}

struct Fixture {
    Bytes hashing_blob;
    std::uint32_t nonce = 0;
    ProofEdges proof{};
    UInt128 difficulty{};
    Bytes pow_hash;
    Bytes serialized_header;
    Bytes miner_tx_hash;
};

Fixture load_fixture(const char* path) {
    std::ifstream input(path);
    if (!input) throw std::runtime_error("cannot open fixture");
    std::vector<std::string> lines;
    std::string line;
    while (std::getline(input, line)) lines.push_back(trim(std::move(line)));
    if (lines.size() != 7) throw std::runtime_error("bad fixture lines");
    Fixture fixture;
    fixture.hashing_blob = hex_or_throw(lines[0]);
    fixture.nonce = static_cast<std::uint32_t>(std::stoul(lines[1]));
    std::size_t index = 0;
    std::size_t start = 0;
    while (start <= lines[2].size()) {
        const auto comma = lines[2].find(',', start);
        const auto value = lines[2].substr(
            start, comma == std::string::npos ? std::string::npos : comma - start);
        if (index >= fixture.proof.size()) throw std::runtime_error("too many edges");
        fixture.proof[index++] = static_cast<std::uint32_t>(std::stoul(value));
        if (comma == std::string::npos) break;
        start = comma + 1;
    }
    if (index != fixture.proof.size()) throw std::runtime_error("bad proof size");
    const auto difficulty = parse_uint128_decimal(lines[3]);
    if (!difficulty) throw std::runtime_error("bad difficulty");
    fixture.difficulty = difficulty.value;
    fixture.pow_hash = hex_or_throw(lines[4]);
    fixture.serialized_header = hex_or_throw(lines[5]);
    fixture.miner_tx_hash = hex_or_throw(lines[6]);
    return fixture;
}

Bytes load_block(const char* path) {
    std::ifstream input(path);
    if (!input) throw std::runtime_error("cannot open block fixture");
    std::string text;
    std::getline(input, text);
    return hex_or_throw(trim(std::move(text)));
}

std::shared_ptr<const TemplateSnapshot> admit_fixture(
    const Bytes& block, const Fixture& fixture, std::uint64_t network_difficulty,
    std::string template_id) {
    const auto parsed = parse_block_template(block);
    if (!parsed) throw std::runtime_error("fixture block failed to parse");
    TemplateMetadata metadata;
    metadata.height = parsed.value.coinbase_height;
    metadata.previous_hash = parsed.value.header.previous_hash;
    metadata.network_difficulty = UInt128::from_u64(network_difficulty);
    const auto admitted = admit_block_template(std::move(template_id), block,
                                               fixture.hashing_blob, metadata);
    if (!admitted) throw std::runtime_error("fixture template failed to admit");
    return admitted.snapshot;
}

tst::c29s::Difficulty consensus_difficulty(const UInt128& value) {
    tst::c29s::Difficulty out{};
    for (std::size_t i = 0; i < 4; ++i) out.words[i] = value.words[i];
    return out;
}

Hash32 to_hash32(const Bytes& bytes) {
    Hash32 out{};
    if (bytes.size() != out.size()) throw std::runtime_error("bad hash size");
    std::copy(bytes.begin(), bytes.end(), out.begin());
    return out;
}

Hash32 digest_with_bit(unsigned bit) {
    Hash32 out{};
    out[31 - bit / 8] = static_cast<std::uint8_t>(1u << (bit % 8));
    return out;
}

Hash32 digest_u128_plus_one_with_low(unsigned low) {
    Hash32 out{};
    out[15] = 1; // 2^128
    out[31] = static_cast<std::uint8_t>(low);
    return out;
}

SubmissionRequest make_request(const Job& job, std::uint32_t nonce, const ProofEdges& proof) {
    SubmissionRequest request;
    request.session = job.owner.session;
    request.wire_id = job.wire_id;
    request.height = job.height;
    request.nonce = nonce;
    request.proof = proof;
    return request;
}

struct JobHarness {
    explicit JobHarness(std::shared_ptr<const TemplateSnapshot> snapshot,
                        std::uint64_t share_difficulty = 1,
                        JobRegistryConfig config = {})
        : allocator(0, 176515),
          registry(allocator, config),
          template_ref(std::move(snapshot)),
          session(registry.open_session("worker").session) {
        const auto issued = registry.issue(
            IssueJobRequest{session, template_ref, UInt128::from_u64(share_difficulty), 1});
        if (issued.status != IssueStatus::issued || !issued.job)
            throw std::runtime_error("job harness issue failed");
        job = issued.job;
    }

    Nonce8Allocator allocator;
    JobRegistry registry;
    std::shared_ptr<const TemplateSnapshot> template_ref;
    SessionId session;
    std::shared_ptr<const Job> job;
};

void test_result_model(mp_test::Runner& test, const Fixture& fixture) {
    const auto valid_below_share = evaluate_proof(
        fixture.hashing_blob, fixture.nonce, fixture.proof, UInt128::from_u64(2),
        UInt128::from_u64(3));
    MP_CHECK(test, valid_below_share.outcome == VerificationOutcome::valid_share);
    MP_CHECK(test, valid_below_share.cycle_valid);
    MP_CHECK(test, valid_below_share.share_valid);
    MP_CHECK(test, !valid_below_share.network_valid);
    MP_CHECK(test, valid_below_share.cycle_digest ==
                       tst::c29s::cycle_hash(fixture.proof));

    const auto below = evaluate_proof(fixture.hashing_blob, fixture.nonce, fixture.proof,
                                      UInt128::from_u64(3), UInt128::from_u64(3));
    MP_CHECK(test, below.outcome == VerificationOutcome::below_share_target);
    MP_CHECK(test, below.cycle_valid && !below.share_valid && !below.network_valid);

    const auto candidate = evaluate_proof(fixture.hashing_blob, fixture.nonce, fixture.proof,
                                          UInt128::from_u64(1), UInt128::from_u64(2));
    MP_CHECK(test, candidate.outcome == VerificationOutcome::network_block_candidate);
    MP_CHECK(test, candidate.network_valid && candidate.share_valid);
    MP_CHECK(test, candidate.pow_hash ==
                       tst::c29s::node_hash(tst::c29s::cycle_hash(fixture.proof)));
    MP_CHECK(test, candidate.cycle_digest != candidate.pow_hash);
    MP_CHECK(test, candidate.consensus_error == tst::c29s::Error::ok);

    auto duplicate = fixture.proof;
    duplicate[1] = duplicate[0];
    MP_CHECK(test, evaluate_proof(fixture.hashing_blob, fixture.nonce, duplicate,
                                  UInt128::from_u64(1), UInt128::from_u64(2))
                         .outcome == VerificationOutcome::structurally_invalid_proof);
    auto range = fixture.proof;
    range[31] = swap_edge_mask + 1;
    MP_CHECK(test, evaluate_proof(fixture.hashing_blob, fixture.nonce, range,
                                  UInt128::from_u64(1), UInt128::from_u64(2))
                         .outcome == VerificationOutcome::structurally_invalid_proof);
    ProofEdges ascending{};
    for (std::size_t i = 0; i < ascending.size(); ++i)
        ascending[i] = static_cast<std::uint32_t>(i);
    MP_CHECK(test, evaluate_proof(fixture.hashing_blob, fixture.nonce, ascending,
                                  UInt128::from_u64(1), UInt128::from_u64(2))
                         .outcome == VerificationOutcome::invalid_cycle);
    MP_CHECK(test, evaluate_proof(Bytes(252, 0), fixture.nonce, fixture.proof,
                                  UInt128::from_u64(1), UInt128::from_u64(2))
                         .outcome == VerificationOutcome::invalid_binding);
    MP_CHECK(test, evaluate_proof(fixture.hashing_blob, fixture.nonce, fixture.proof,
                                  UInt128{}, UInt128::from_u64(2))
                         .outcome == VerificationOutcome::invalid_binding);
    MP_CHECK(test, evaluate_proof(fixture.hashing_blob, fixture.nonce, fixture.proof,
                                  UInt128::from_u64(1), UInt128{})
                         .outcome == VerificationOutcome::invalid_binding);

    const std::uint32_t swapped_nonce = ((fixture.nonce & 0xffu) << 24) |
                                        ((fixture.nonce & 0xff00u) << 8) |
                                        ((fixture.nonce >> 8) & 0xff00u) |
                                        ((fixture.nonce >> 24) & 0xffu);
    MP_CHECK(test, swapped_nonce != fixture.nonce || fixture.nonce == 0);
    MP_CHECK(test, tst::c29s::derive_keys(fixture.hashing_blob, fixture.nonce) !=
                       tst::c29s::derive_keys(fixture.hashing_blob, swapped_nonce));
    MP_CHECK(test, evaluate_proof(fixture.hashing_blob, swapped_nonce, fixture.proof,
                                  UInt128::from_u64(1), UInt128::from_u64(2))
                         .outcome != VerificationOutcome::network_block_candidate);

    MP_EQ(test, tst::c29s::pack_proof(fixture.proof).size(), 116u);
    MP_EQ(test, tst::c29s::encode_proof(fixture.proof).size(), 128u);
    MP_CHECK(test, tst::c29s::cycle_hash(fixture.proof) ==
                       tst::c29s::blake2b256(tst::c29s::pack_proof(fixture.proof)));
    MP_CHECK(test, tst::c29s::cycle_hash(fixture.proof) !=
                       tst::c29s::blake2b256(tst::c29s::encode_proof(fixture.proof)));

    const auto d53 = digest_with_bit(203); // 2^203
    const auto target53_minus = UInt128::from_u64((uint64_t{1} << 53) - 1);
    const auto target53 = UInt128::from_u64(uint64_t{1} << 53);
    MP_CHECK(test, tst::c29s::meets_difficulty(d53, consensus_difficulty(target53_minus)));
    MP_CHECK(test, !tst::c29s::meets_difficulty(d53, consensus_difficulty(target53)));

    const auto d64 = digest_with_bit(192); // 2^192
    const auto target64_minus = UInt128::from_u64((~uint64_t{0}));
    const auto target64 = UInt128{{0, 0, 1, 0}};
    MP_CHECK(test, tst::c29s::meets_difficulty(d64, consensus_difficulty(target64_minus)));
    MP_CHECK(test, !tst::c29s::meets_difficulty(d64, consensus_difficulty(target64)));

    const auto max128 = UInt128{{0xffffffffu, 0xffffffffu, 0xffffffffu, 0xffffffffu}};
    const auto zero_digest = Hash32{};
    MP_CHECK(test, tst::c29s::meets_difficulty(zero_digest, consensus_difficulty(max128)));
    const auto max_exact = digest_u128_plus_one_with_low(1); // 2^128 + 1
    const auto max_exceeded = digest_u128_plus_one_with_low(2); // 2^128 + 2
    MP_CHECK(test, tst::c29s::meets_difficulty(max_exact, consensus_difficulty(max128)));
    MP_CHECK(test, !tst::c29s::meets_difficulty(max_exceeded, consensus_difficulty(max128)));
    Hash32 sentinel{};
    sentinel.fill(0xff);
    MP_CHECK(test, !tst::c29s::meets_difficulty(sentinel, consensus_difficulty(UInt128::from_u64(1))));
    MP_CHECK(test, !tst::c29s::meets_difficulty(sentinel, consensus_difficulty(max128)));
    MP_CHECK(test, !tst::c29s::meets_difficulty(zero_digest, consensus_difficulty(UInt128{})));

    const auto max_candidate = evaluate_proof(
        fixture.hashing_blob, fixture.nonce, fixture.proof, max128, max128);
    MP_CHECK(test, max_candidate.outcome == VerificationOutcome::below_share_target);
    MP_CHECK(test, !max_candidate.share_valid && !max_candidate.network_valid);

    bool threw = false;
    try {
        (void)tst::c29s::decode_proof(Bytes(116, 0));
    } catch (const std::invalid_argument&) {
        threw = true;
    }
    MP_CHECK(test, threw);
    threw = false;
    try {
        std::vector<std::uint32_t> wrong_size(31, 0);
        (void)tst::c29s::pack_proof(wrong_size);
    } catch (const std::invalid_argument&) {
        threw = true;
    }
    MP_CHECK(test, threw);
}

void test_verdict_substitution(mp_test::Runner& test, const Fixture& fixture,
                               const Bytes& block,
                               const std::shared_ptr<const TemplateSnapshot>& template_net2) {
    JobHarness harness(template_net2);
    const Job& job = *harness.job;
    auto request_a = make_request(job, fixture.nonce, fixture.proof);
    auto request_b = request_a;
    request_b.proof[0] ^= 1u;

    const auto receipt_a = begin_and_evaluate_submission(harness.registry, request_a);
    const auto receipt_b = begin_and_evaluate_submission(harness.registry, request_b);
    MP_CHECK(test, receipt_a.disposition() == SubmissionDisposition::reserved);
    MP_CHECK(test, receipt_b.disposition() == SubmissionDisposition::reserved);
    MP_CHECK(test, receipt_a.exact_binding() && receipt_b.exact_binding());
    MP_CHECK(test, receipt_a.proof_evaluated() && receipt_b.proof_evaluated());
    MP_CHECK(test, receipt_a.proof().outcome == VerificationOutcome::network_block_candidate);
    MP_CHECK(test, receipt_b.proof().outcome ==
                       VerificationOutcome::invalid_cycle);
    MP_CHECK(test, receipt_a.share_credit_eligible());
    MP_CHECK(test, !receipt_b.share_credit_eligible());
    MP_CHECK(test, receipt_a.network_candidate() && !receipt_b.network_candidate());
    MP_EQ(test, harness.registry.replay_entries(harness.session), 2u);

    MP_CHECK(test, receipt_a.session() == request_a.session);
    MP_CHECK(test, receipt_a.generation() == job.generation);
    MP_CHECK(test, receipt_a.wire_id() == request_a.wire_id);
    MP_EQ(test, receipt_a.height(), request_a.height);
    MP_EQ(test, receipt_a.nonce(), request_a.nonce);
    MP_CHECK(test, receipt_a.proof_edges() == request_a.proof);
    MP_CHECK(test, receipt_a.template_ref().get() == job.template_ref.get());
    MP_CHECK(test, receipt_a.share_difficulty() == job.share_difficulty);
    MP_CHECK(test, receipt_a.network_difficulty() == job.network_difficulty);
    MP_EQ(test, receipt_a.nonce8(), job.nonce8);
    MP_CHECK(test, receipt_a.pre_pow() == job.pre_pow);
    MP_CHECK(test, receipt_b.nonce() == request_b.nonce);
    MP_CHECK(test, receipt_b.proof_edges() == request_b.proof);

    // Settle invalid B first; A stays reserved and accepted/rejected stay distinct.
    MP_CHECK(test, settle_verification_receipt(harness.registry, receipt_b) ==
                       SettleStatus::recorded);
    MP_CHECK(test, harness.registry.settlement_verdict(
                       harness.session, job.generation, request_b) ==
                       SubmissionVerdict::rejected);
    MP_CHECK(test, !harness.registry.settlement_verdict(
                        harness.session, job.generation, request_a)
                        .has_value());
    MP_CHECK(test, settle_verification_receipt(harness.registry, receipt_a) ==
                       SettleStatus::recorded);
    MP_CHECK(test, harness.registry.settlement_verdict(
                       harness.session, job.generation, request_a) ==
                       SubmissionVerdict::accepted);
    MP_CHECK(test, harness.registry.settlement_verdict(
                       harness.session, job.generation, request_b) ==
                       SubmissionVerdict::rejected);
    MP_CHECK(test, settle_verification_receipt(harness.registry, receipt_a) ==
                       SettleStatus::already_settled);
    MP_CHECK(test, settle_verification_receipt(harness.registry, receipt_b) ==
                       SettleStatus::already_settled);

    // Reverse order: A accepted first, B remains untouched and then rejected.
    JobHarness reverse(template_net2);
    auto reverse_a = make_request(*reverse.job, fixture.nonce, fixture.proof);
    auto reverse_b = reverse_a;
    reverse_b.proof[0] ^= 1u;
    const auto receipt_rev_a =
        begin_and_evaluate_submission(reverse.registry, reverse_a);
    const auto receipt_rev_b =
        begin_and_evaluate_submission(reverse.registry, reverse_b);
    MP_CHECK(test, settle_verification_receipt(reverse.registry, receipt_rev_a) ==
                       SettleStatus::recorded);
    MP_CHECK(test, reverse.registry.settlement_verdict(
                       reverse.session, reverse.job->generation, reverse_a) ==
                       SubmissionVerdict::accepted);
    MP_CHECK(test, !reverse.registry.settlement_verdict(
                        reverse.session, reverse.job->generation, reverse_b)
                        .has_value());
    MP_CHECK(test, settle_verification_receipt(reverse.registry, receipt_rev_b) ==
                       SettleStatus::recorded);
    MP_CHECK(test, reverse.registry.settlement_verdict(
                       reverse.session, reverse.job->generation, reverse_b) ==
                       SubmissionVerdict::rejected);
    MP_CHECK(test, reverse.registry.settlement_verdict(
                       reverse.session, reverse.job->generation, reverse_a) ==
                       SubmissionVerdict::accepted);
    MP_CHECK(test, settle_verification_receipt(reverse.registry, receipt_rev_b) ==
                       SettleStatus::already_settled);

    // Duplicate submission identity is not an authoritative credit receipt.
    const auto duplicate = begin_and_evaluate_submission(harness.registry, request_a);
    MP_CHECK(test, duplicate.disposition() == SubmissionDisposition::duplicate);
    MP_CHECK(test, !duplicate.proof_evaluated());
    MP_CHECK(test, !duplicate.reserved_for_credit());
    MP_CHECK(test, !duplicate.share_credit_eligible());
    MP_CHECK(test, settle_verification_receipt(harness.registry, duplicate) ==
                       SettleStatus::not_reserved_for_credit);
    MP_EQ(test, harness.registry.replay_entries(harness.session), 2u);
    MP_CHECK(test, harness.registry.settlement_verdict(
                       harness.session, job.generation, request_a) ==
                       SubmissionVerdict::accepted);
    MP_CHECK(test, harness.registry.settlement_verdict(
                       harness.session, job.generation, request_b) ==
                       SubmissionVerdict::rejected);

    // Verified block construction is bound to the exact original proof only.
    const auto constructed = construct_block_from_receipt(harness.registry, receipt_a);
    MP_CHECK(test, bool(constructed));
    if (constructed) MP_EQ(test, constructed.value.serialized_block, block);
    const auto invalid_constructed =
        construct_block_from_receipt(harness.registry, receipt_b);
    MP_CHECK(test, !invalid_constructed);
    MP_EQ(test, invalid_constructed.error, TemplateError::binding_mismatch);
}

void test_receipt_authority_integrity(
    mp_test::Runner& test, const Fixture& fixture, const Bytes& block,
    const std::shared_ptr<const TemplateSnapshot>& template_net2) {
    JobHarness harness(template_net2);
    const Job& job = *harness.job;
    auto request_a = make_request(job, fixture.nonce, fixture.proof);
    auto request_b = request_a;
    request_b.proof[0] ^= 1u;
    const auto receipt = begin_and_evaluate_submission(harness.registry, request_a);
    const auto invalid = begin_and_evaluate_submission(harness.registry, request_b);

    // Copy/mutate informational proof values; the authoritative receipt is unchanged.
    auto proof_copy = receipt.proof();
    proof_copy.outcome = VerificationOutcome::invalid_cycle;
    proof_copy.cycle_valid = false;
    proof_copy.share_valid = false;
    proof_copy.network_valid = false;
    proof_copy.cycle_digest.fill(0);
    proof_copy.pow_hash.fill(0);
    proof_copy.job_generation = 999;
    MP_CHECK(test, receipt.proof().outcome == VerificationOutcome::network_block_candidate);
    MP_CHECK(test, receipt.proof().cycle_valid && receipt.proof().share_valid &&
                       receipt.proof().network_valid);
    MP_CHECK(test, receipt.proof().cycle_digest ==
                       tst::c29s::cycle_hash(fixture.proof));
    MP_CHECK(test, receipt.proof().pow_hash == to_hash32(fixture.pow_hash));
    MP_EQ(test, receipt.proof().job_generation, job.generation);

    auto forged = invalid.proof();
    forged.outcome = VerificationOutcome::network_block_candidate;
    forged.cycle_valid = true;
    forged.share_valid = true;
    forged.network_valid = true;
    forged.cycle_digest = receipt.proof().cycle_digest;
    forged.pow_hash = receipt.proof().pow_hash;
    forged.job_generation = job.generation;
    MP_CHECK(test, invalid.proof().outcome != VerificationOutcome::network_block_candidate);
    MP_CHECK(test, !construct_block_from_receipt(harness.registry, invalid));

    // Copy/mutate the job object returned for information; receipt stays intact.
    auto job_copy = *receipt.job();
    job_copy.previous_hash[0] ^= 1;
    job_copy.nonce8 ^= 1;
    job_copy.pre_pow[0] ^= 1;
    MP_CHECK(test, receipt.job()->previous_hash == job.previous_hash);
    MP_CHECK(test, receipt.job()->nonce8 == job.nonce8);
    MP_CHECK(test, receipt.job()->pre_pow == job.pre_pow);
    const auto constructed = construct_block_from_receipt(harness.registry, receipt);
    MP_CHECK(test, bool(constructed));
    if (constructed) {
        MP_EQ(test, constructed.value.serialized_block, block);
        MP_CHECK(test, constructed.source_job_active);
        MP_CHECK(test, !constructed.requires_canonical_chain_check);
    }

    // Wrong registry cannot construct from an otherwise genuine receipt.
    JobHarness other(template_net2);
    const auto foreign_constructed =
        construct_block_from_receipt(other.registry, receipt);
    MP_CHECK(test, !foreign_constructed);
    MP_EQ(test, foreign_constructed.error, TemplateError::binding_mismatch);

    // Receipt copy remains immutable but cannot be reassigned.
    auto copied = receipt;
    MP_CHECK(test, copied.proof().outcome == VerificationOutcome::network_block_candidate);
    MP_CHECK(test, copied.proof_edges() == receipt.proof_edges());
}

void test_exact_binding_variants(
    mp_test::Runner& test, const Fixture& fixture,
    const std::shared_ptr<const TemplateSnapshot>& template_net2,
    const std::shared_ptr<const TemplateSnapshot>& template_net3) {
    // Changed nonce and changed proof edge are distinct reservations and receive
    // distinct outcomes; receipts cannot authorize one another.
    {
        JobHarness harness(template_net2);
        const Job& job = *harness.job;
        auto valid_request = make_request(job, fixture.nonce, fixture.proof);
        auto changed_nonce = valid_request;
        changed_nonce.nonce ^= 1u;
        auto changed_edge = valid_request;
        changed_edge.proof[0] ^= 1u;

        const auto valid_receipt =
            begin_and_evaluate_submission(harness.registry, valid_request);
        const auto nonce_receipt =
            begin_and_evaluate_submission(harness.registry, changed_nonce);
        const auto edge_receipt =
            begin_and_evaluate_submission(harness.registry, changed_edge);
        MP_CHECK(test, valid_receipt.proof().outcome ==
                           VerificationOutcome::network_block_candidate);
        MP_CHECK(test, nonce_receipt.proof().outcome !=
                           VerificationOutcome::network_block_candidate);
        MP_CHECK(test, edge_receipt.proof().outcome !=
                           VerificationOutcome::network_block_candidate);
        MP_CHECK(test, !nonce_receipt.share_credit_eligible());
        MP_CHECK(test, !edge_receipt.share_credit_eligible());
        MP_EQ(test, nonce_receipt.nonce(), changed_nonce.nonce);
        MP_CHECK(test, edge_receipt.proof_edges() == changed_edge.proof);
        MP_CHECK(test, !construct_block_from_receipt(harness.registry, nonce_receipt));
        MP_CHECK(test, !construct_block_from_receipt(harness.registry, edge_receipt));
        MP_CHECK(test, settle_verification_receipt(harness.registry, nonce_receipt) ==
                           SettleStatus::recorded);
        MP_CHECK(test, settle_verification_receipt(harness.registry, edge_receipt) ==
                           SettleStatus::recorded);
        MP_CHECK(test, harness.registry.settlement_verdict(
                           harness.session, job.generation, changed_nonce) ==
                           SubmissionVerdict::rejected);
        MP_CHECK(test, harness.registry.settlement_verdict(
                           harness.session, job.generation, changed_edge) ==
                           SubmissionVerdict::rejected);
        MP_CHECK(test, !harness.registry.settlement_verdict(
                            harness.session, job.generation, valid_request)
                            .has_value());
        MP_CHECK(test, settle_verification_receipt(harness.registry, valid_receipt) ==
                           SettleStatus::recorded);
        MP_CHECK(test, harness.registry.settlement_verdict(
                           harness.session, job.generation, valid_request) ==
                           SubmissionVerdict::accepted);
    }

    // Wrong wire identity (unknown or numeric/string mismatch) and height/session.
    {
        JobHarness harness(template_net2);
        const Job& job = *harness.job;
        const auto valid_request = make_request(job, fixture.nonce, fixture.proof);
        auto unknown_wire = valid_request;
        unknown_wire.wire_id = WireId{false, "999"};
        auto numeric_wire = valid_request;
        numeric_wire.wire_id = WireId{true, job.wire_id.text};
        auto wrong_height = valid_request;
        wrong_height.height += 1;
        auto wrong_session = valid_request;
        wrong_session.session = harness.registry.open_session("other").session;

        for (const auto& [request, expected_disposition] :
             std::array<std::pair<SubmissionRequest, SubmissionDisposition>, 4>{
                 {{unknown_wire, SubmissionDisposition::unknown_job},
                  {numeric_wire, SubmissionDisposition::job_id_mismatch},
                  {wrong_height, SubmissionDisposition::height_mismatch},
                  {wrong_session, SubmissionDisposition::unknown_job}}}) {
            const auto receipt =
                begin_and_evaluate_submission(harness.registry, request);
            MP_CHECK(test, receipt.disposition() == expected_disposition);
            MP_CHECK(test, !receipt.exact_binding());
            MP_CHECK(test, !receipt.proof_evaluated());
            MP_CHECK(test, !receipt.reserved_for_credit());
            MP_CHECK(test, receipt.proof().outcome ==
                               VerificationOutcome::invalid_binding);
            MP_CHECK(test, settle_verification_receipt(harness.registry, receipt) ==
                               SettleStatus::not_reserved_for_credit);
            const auto constructed =
                construct_block_from_receipt(harness.registry, receipt);
            MP_CHECK(test, !constructed);
            MP_EQ(test, constructed.error, TemplateError::binding_mismatch);
        }
        MP_EQ(test, harness.registry.replay_entries(harness.session), 0u);
        MP_CHECK(test, !harness.registry.settlement_verdict(
                            harness.session, job.generation, valid_request)
                            .has_value());
        const auto good =
            begin_and_evaluate_submission(harness.registry, valid_request);
        MP_CHECK(test, settle_verification_receipt(harness.registry, good) ==
                           SettleStatus::recorded);
    }

    // Changed generation / template via same-height replacement.
    {
        JobHarness harness(template_net2);
        const Job& old_job = *harness.job;
        auto old_request = make_request(old_job, fixture.nonce, fixture.proof);
        const auto old_receipt =
            begin_and_evaluate_submission(harness.registry, old_request);
        MP_CHECK(test, old_receipt.generation() == old_job.generation);
        MP_CHECK(test, old_receipt.template_ref().get() == template_net2.get());

        const auto replacement = harness.registry.issue(IssueJobRequest{
            harness.session, template_net3, UInt128::from_u64(1), 2});
        MP_CHECK(test, replacement.status == IssueStatus::issued);
        MP_CHECK(test, replacement.job != nullptr);
        if (!replacement.job) return;
        MP_CHECK(test, old_job.state == JobState::superseded_same_height);
        MP_CHECK(test, replacement.job->generation != old_job.generation);
        MP_CHECK(test, replacement.job->template_ref.get() == template_net3.get());

        MP_CHECK(test, settle_verification_receipt(harness.registry, old_receipt) ==
                           SettleStatus::job_not_active);
        MP_CHECK(test, !harness.registry.settlement_verdict(
                            harness.session, old_job.generation, old_request)
                            .has_value());
        MP_EQ(test, harness.registry.replay_entries(harness.session), 0u);
        const auto old_block =
            construct_block_from_receipt(harness.registry, old_receipt);
        MP_CHECK(test, bool(old_block));
        if (old_block) {
            MP_CHECK(test, old_block.source_job_active == false);
            MP_CHECK(test, old_block.requires_canonical_chain_check);
        }

        auto new_request =
            make_request(*replacement.job, fixture.nonce, fixture.proof);
        const auto new_receipt =
            begin_and_evaluate_submission(harness.registry, new_request);
        MP_CHECK(test, new_receipt.disposition() == SubmissionDisposition::reserved);
        MP_CHECK(test, new_receipt.generation() == replacement.job->generation);
        MP_CHECK(test, new_receipt.template_ref().get() == template_net3.get());
        MP_CHECK(test, settle_verification_receipt(harness.registry, new_receipt) ==
                           SettleStatus::recorded);
        MP_CHECK(test, harness.registry.settlement_verdict(
                           harness.session, replacement.job->generation,
                           new_request) == SubmissionVerdict::rejected);

        // Informational binding check: a job copy with a different template fails.
        Job mismatch = *replacement.job;
        mismatch.template_ref = template_net2;
        MP_CHECK(test, evaluate_job_proof(mismatch, fixture.nonce, fixture.proof)
                               .outcome == VerificationOutcome::invalid_binding);
    }

    // Cross-registry receipt/reservation substitution fails without consuming.
    {
        JobHarness first(template_net2);
        JobHarness second(template_net2);
        MP_CHECK(test, first.session == second.session);
        MP_CHECK(test, first.job->generation == second.job->generation);
        MP_CHECK(test, first.job->wire_id == second.job->wire_id);
        auto request = make_request(*first.job, fixture.nonce, fixture.proof);
        const auto first_receipt =
            begin_and_evaluate_submission(first.registry, request);
        const auto second_receipt =
            begin_and_evaluate_submission(second.registry, request);
        MP_CHECK(test, first_receipt.disposition() == SubmissionDisposition::reserved);
        MP_CHECK(test, second_receipt.disposition() == SubmissionDisposition::reserved);
        MP_EQ(test, first.registry.replay_entries(first.session), 1u);
        MP_EQ(test, second.registry.replay_entries(second.session), 1u);

        MP_CHECK(test, settle_verification_receipt(second.registry, first_receipt) ==
                           SettleStatus::foreign_registry);
        MP_CHECK(test, !second.registry.settlement_verdict(
                            second.session, second.job->generation, request)
                            .has_value());
        MP_EQ(test, second.registry.replay_entries(second.session), 1u);
        MP_CHECK(test, second.registry.begin_submission(request).disposition ==
                           SubmissionDisposition::duplicate);
        MP_CHECK(test, settle_verification_receipt(first.registry, second_receipt) ==
                           SettleStatus::foreign_registry);
        MP_CHECK(test, !first.registry.settlement_verdict(
                            first.session, first.job->generation, request)
                            .has_value());
        MP_CHECK(test, !construct_block_from_receipt(second.registry, first_receipt));
        MP_CHECK(test, !construct_block_from_receipt(first.registry, second_receipt));

        MP_CHECK(test, settle_verification_receipt(first.registry, first_receipt) ==
                           SettleStatus::recorded);
        MP_CHECK(test, settle_verification_receipt(second.registry, second_receipt) ==
                           SettleStatus::recorded);
        MP_CHECK(test, first.registry.settlement_verdict(
                           first.session, first.job->generation, request) ==
                           SubmissionVerdict::accepted);
        MP_CHECK(test, second.registry.settlement_verdict(
                           second.session, second.job->generation, request) ==
                           SubmissionVerdict::accepted);
        MP_CHECK(test, settle_verification_receipt(first.registry, first_receipt) ==
                           SettleStatus::already_settled);
    }
}

void test_registry_lifetime_recreation(
    mp_test::Runner& test, const Fixture& fixture,
    const std::shared_ptr<const TemplateSnapshot>& template_net2,
    const std::shared_ptr<const TemplateSnapshot>& template_net3) {
    Nonce8Allocator allocator_a(0, 176515);
    Nonce8Allocator allocator_b(0, 176515);
    std::optional<JobRegistry> slot;
    slot.emplace(allocator_a);
    JobRegistry* address_a = &*slot;
    const auto session_a = slot->open_session("worker").session;
    const auto issued_a = slot->issue(
        IssueJobRequest{session_a, template_net2, UInt128::from_u64(1), 1});
    MP_CHECK(test, issued_a.status == IssueStatus::issued && issued_a.job != nullptr);
    if (!issued_a.job) return;
    const auto request = make_request(*issued_a.job, fixture.nonce, fixture.proof);
    const auto receipt_a = begin_and_evaluate_submission(*slot, request);
    MP_CHECK(test, receipt_a.disposition() == SubmissionDisposition::reserved);
    MP_CHECK(test, receipt_a.network_candidate());
    MP_CHECK(test, receipt_a.proof().outcome ==
                       VerificationOutcome::network_block_candidate);
    MP_EQ(test, receipt_a.generation(), issued_a.job->generation);
    MP_EQ(test, receipt_a.session().value, session_a.value);
    MP_CHECK(test, receipt_a.wire_id() == issued_a.job->wire_id);
    MP_CHECK(test, receipt_a.template_ref().get() == template_net2.get());

    // Destroy registry A while its receipt remains retained. The receipt owns
    // only the immutable authority marker and old job/template, never the registry.
    slot.reset();
    MP_CHECK(test, !slot.has_value());
    MP_CHECK(test, receipt_a.proof().outcome ==
                       VerificationOutcome::network_block_candidate);
    MP_CHECK(test, receipt_a.job() != nullptr);
    MP_CHECK(test, receipt_a.template_ref().get() == template_net2.get());

    // Construct registry B at the exact same address with matching numeric
    // session/generation/wire/height identities but a different template.
    slot.emplace(allocator_b);
    MP_CHECK(test, &*slot == address_a);
    const auto session_b = slot->open_session("worker").session;
    MP_EQ(test, session_b.value, session_a.value);
    const auto issued_b = slot->issue(
        IssueJobRequest{session_b, template_net3, UInt128::from_u64(1), 1});
    MP_CHECK(test, issued_b.status == IssueStatus::issued && issued_b.job != nullptr);
    if (!issued_b.job) return;
    MP_EQ(test, issued_b.job->generation, issued_a.job->generation);
    MP_CHECK(test, issued_b.job->wire_id == issued_a.job->wire_id);
    MP_EQ(test, issued_b.job->height, issued_a.job->height);
    MP_CHECK(test, issued_b.job->template_ref.get() == template_net3.get());
    MP_CHECK(test, issued_b.job->template_ref.get() != template_net2.get());

    // Create a pending reservation in registry B with the same numeric request.
    const auto request_b = make_request(*issued_b.job, fixture.nonce, fixture.proof);
    MP_EQ(test, request_b.session.value, request.session.value);
    MP_CHECK(test, request_b.wire_id == request.wire_id);
    MP_EQ(test, request_b.height, request.height);
    MP_EQ(test, request_b.nonce, request.nonce);
    MP_CHECK(test, request_b.proof == request.proof);
    const auto receipt_b = begin_and_evaluate_submission(*slot, request_b);
    MP_CHECK(test, receipt_b.disposition() == SubmissionDisposition::reserved);
    MP_CHECK(test, receipt_b.template_ref().get() == template_net3.get());
    MP_EQ(test, slot->replay_entries(session_b), 1u);
    MP_CHECK(test, !slot->settlement_verdict(session_b, issued_b.job->generation,
                                             request_b)
                        .has_value());

    // Old registry A receipt must be rejected by replacement registry B without
    // consuming B's pending reservation or constructing a candidate.
    MP_CHECK(test, settle_verification_receipt(*slot, receipt_a) ==
                       SettleStatus::foreign_registry);
    MP_CHECK(test, !slot->settlement_verdict(session_b, issued_b.job->generation,
                                             request_b)
                        .has_value());
    MP_EQ(test, slot->replay_entries(session_b), 1u);
    MP_CHECK(test, slot->begin_submission(request_b).disposition ==
                       SubmissionDisposition::duplicate);
    const auto old_construction = construct_block_from_receipt(*slot, receipt_a);
    MP_CHECK(test, !old_construction);
    MP_EQ(test, old_construction.error, TemplateError::binding_mismatch);
    MP_CHECK(test, settle_verification_receipt(*slot, receipt_a) ==
                       SettleStatus::foreign_registry);
    MP_EQ(test, slot->replay_entries(session_b), 1u);

    // B's genuine receipt settles normally and retains its own accept verdict.
    MP_CHECK(test, settle_verification_receipt(*slot, receipt_b) ==
                       SettleStatus::recorded);
    MP_CHECK(test, slot->settlement_verdict(session_b, issued_b.job->generation,
                                            request_b) ==
                       SubmissionVerdict::accepted);
    MP_CHECK(test, settle_verification_receipt(*slot, receipt_b) ==
                       SettleStatus::already_settled);
    MP_CHECK(test, settle_verification_receipt(*slot, receipt_a) ==
                       SettleStatus::foreign_registry);
}

void test_difficulty_clamp_and_share_outcomes(
    mp_test::Runner& test, const Fixture& fixture,
    const std::shared_ptr<const TemplateSnapshot>& template_net2,
    const std::shared_ptr<const TemplateSnapshot>& template_net3) {
    {
        Nonce8Allocator allocator(0, 176515);
        JobRegistry registry(allocator);
        const auto session = registry.open_session("worker").session;
        const auto issued = registry.issue(IssueJobRequest{
            session, template_net2, UInt128::from_u64(100), 1});
        MP_CHECK(test, issued.status == IssueStatus::issued && issued.job != nullptr);
        if (!issued.job) return;
        MP_CHECK(test, issued.job->share_difficulty == UInt128::from_u64(2));
        MP_CHECK(test, issued.job->network_difficulty == UInt128::from_u64(2));
        const auto duplicate = registry.issue(IssueJobRequest{
            session, template_net2, UInt128::from_u64(2), 2});
        MP_CHECK(test, duplicate.status == IssueStatus::duplicate_active);
    }
    {
        JobHarness harness(template_net3, 2);
        auto request = make_request(*harness.job, fixture.nonce, fixture.proof);
        const auto receipt =
            begin_and_evaluate_submission(harness.registry, request);
        MP_CHECK(test, receipt.disposition() == SubmissionDisposition::reserved);
        MP_CHECK(test, receipt.proof().outcome == VerificationOutcome::valid_share);
        MP_CHECK(test, receipt.share_credit_eligible());
        MP_CHECK(test, !receipt.network_candidate());
        MP_CHECK(test, !receipt.stale_network_candidate());
        const auto constructed =
            construct_block_from_receipt(harness.registry, receipt);
        MP_CHECK(test, !constructed);
        MP_EQ(test, constructed.error, TemplateError::binding_mismatch);
        MP_CHECK(test, settle_verification_receipt(harness.registry, receipt) ==
                           SettleStatus::recorded);
        MP_CHECK(test, harness.registry.settlement_verdict(
                           harness.session, harness.job->generation, request) ==
                           SubmissionVerdict::accepted);
    }
    {
        JobHarness harness(template_net3, 3);
        auto request = make_request(*harness.job, fixture.nonce, fixture.proof);
        const auto receipt =
            begin_and_evaluate_submission(harness.registry, request);
        MP_CHECK(test, receipt.proof().outcome ==
                           VerificationOutcome::below_share_target);
        MP_CHECK(test, !receipt.share_credit_eligible());
        MP_CHECK(test, !construct_block_from_receipt(harness.registry, receipt));
        MP_CHECK(test, settle_verification_receipt(harness.registry, receipt) ==
                           SettleStatus::recorded);
        MP_CHECK(test, harness.registry.settlement_verdict(
                           harness.session, harness.job->generation, request) ==
                           SubmissionVerdict::rejected);
    }
}

std::shared_ptr<const TemplateSnapshot> admit_timestamp_variant(
    const Bytes& block, const Fixture& fixture, std::uint64_t delta,
    std::string template_id) {
    auto parsed = parse_block_template(block);
    if (!parsed) throw std::runtime_error("timestamp variant parse failed");
    parsed.value.header.timestamp += delta;
    tst::c29s::Header header{};
    header.major = parsed.value.header.major_version;
    header.minor = parsed.value.header.minor_version;
    header.timestamp = parsed.value.header.timestamp;
    header.previous = parsed.value.header.previous_hash;
    header.nonce8 = parsed.value.header.nonce8;
    const auto hashing = tst::c29s::hashing_blob(
        header, parsed.value.transaction_tree_root, parsed.value.transaction_count());
    const auto built = build_block_candidate(
        parsed.value, parsed.value.header.nonce8, parsed.value.header.search_nonce,
        parsed.value.header.proof, hashing);
    if (!built) throw std::runtime_error("timestamp variant build failed");
    TemplateMetadata metadata;
    metadata.height = parsed.value.coinbase_height;
    metadata.previous_hash = parsed.value.header.previous_hash;
    metadata.network_difficulty = fixture.difficulty;
    const auto admitted = admit_block_template(
        std::move(template_id), built.value.serialized_block,
        built.value.hashing_blob, metadata);
    if (!admitted) throw std::runtime_error("timestamp variant admission failed");
    return admitted.snapshot;
}

void test_timestamp_predecessor_receipt(mp_test::Runner& test,
                                        const Fixture& fixture,
                                        const Bytes& block) {
    const auto original = admit_fixture(block, fixture, 2, "tpl-ts-receipt");
    const auto refreshed =
        admit_timestamp_variant(block, fixture, 10, "tpl-ts-receipt-next");
    JobRegistryConfig config;
    config.timestamp_refresh_grace_ms = 5000;
    Nonce8Allocator allocator(0, 176515);
    JobRegistry registry(allocator, config);
    const auto session = registry.open_session("worker").session;
    IssueJobRequest first_req{session, original, UInt128::from_u64(1), 1};
    first_req.issued_monotonic_ms = 1000;
    const auto first = registry.issue(first_req);
    MP_CHECK(test, first.status == IssueStatus::issued && first.job != nullptr);
    if (!first.job) return;
    IssueJobRequest second_req{session, refreshed, UInt128::from_u64(1), 2};
    second_req.issued_monotonic_ms = 2000;
    const auto second = registry.issue(second_req);
    MP_CHECK(test, second.status == IssueStatus::issued && second.job != nullptr);

    const auto request = make_request(*first.job, fixture.nonce, fixture.proof);
    const auto receipt = begin_and_evaluate_submission(registry, request);
    MP_CHECK(test, receipt.disposition() ==
                       SubmissionDisposition::reserved_timestamp_predecessor);
    MP_CHECK(test, receipt.exact_binding());
    MP_CHECK(test, receipt.proof_evaluated());
    MP_CHECK(test, receipt.reserved_for_credit());
    MP_CHECK(test, receipt.share_credit_eligible());
    MP_CHECK(test, receipt.network_candidate());
    MP_CHECK(test, !receipt.stale_network_candidate());
    MP_CHECK(test, receipt.proof().outcome ==
                       VerificationOutcome::network_block_candidate);
    MP_CHECK(test, receipt.template_ref().get() == original.get());
    const auto constructed = construct_block_from_receipt(registry, receipt);
    MP_CHECK(test, bool(constructed));
    if (constructed) {
        MP_CHECK(test, constructed.value.serialized_block == block);
        MP_CHECK(test, !constructed.source_job_active);
        MP_CHECK(test, constructed.requires_canonical_chain_check);
    }
    MP_CHECK(test, settle_verification_receipt(registry, receipt) ==
                       SettleStatus::recorded);
    MP_CHECK(test, registry.settlement_verdict(session, first.generation, request) ==
                       std::optional<SubmissionVerdict>{SubmissionVerdict::accepted});
    MP_CHECK(test, registry.expire_predecessors(7000) == 1u);

    // Expired predecessor receipt cannot settle for credit.
    const auto session2 = registry.open_session("worker2").session;
    IssueJobRequest third_req{session2, original, UInt128::from_u64(1), 3};
    third_req.issued_monotonic_ms = 8000;
    const auto third = registry.issue(third_req);
    MP_CHECK(test, third.status == IssueStatus::issued && third.job != nullptr);
    if (!third.job) return;
    IssueJobRequest fourth_req{session2, refreshed, UInt128::from_u64(1), 4};
    fourth_req.issued_monotonic_ms = 9000;
    const auto fourth = registry.issue(fourth_req);
    MP_CHECK(test, fourth.status == IssueStatus::issued);
    const auto expiring_request =
        make_request(*third.job, fixture.nonce, fixture.proof);
    const auto expiring_receipt =
        begin_and_evaluate_submission(registry, expiring_request);
    MP_CHECK(test, expiring_receipt.disposition() ==
                       SubmissionDisposition::reserved_timestamp_predecessor);
    MP_CHECK(test, registry.expire_predecessors(14000) == 1u);
    MP_CHECK(test, settle_verification_receipt(registry, expiring_receipt) ==
                       SettleStatus::job_not_active);
}

void test_stale_and_lifecycle(
    mp_test::Runner& test, const Fixture& fixture, const Bytes& block,
    const std::shared_ptr<const TemplateSnapshot>& template_net2,
    const std::shared_ptr<const TemplateSnapshot>& template_net3) {
    // Reserved completion after same-height replacement.
    {
        JobHarness harness(template_net2);
        const Job& job = *harness.job;
        auto request = make_request(job, fixture.nonce, fixture.proof);
        const auto reserved =
            begin_and_evaluate_submission(harness.registry, request);
        MP_CHECK(test, reserved.disposition() == SubmissionDisposition::reserved);
        MP_CHECK(test, reserved.network_candidate());
        const auto replacement = harness.registry.issue(IssueJobRequest{
            harness.session, template_net3, UInt128::from_u64(1), 2});
        MP_CHECK(test, replacement.status == IssueStatus::issued);
        MP_CHECK(test, settle_verification_receipt(harness.registry, reserved) ==
                           SettleStatus::job_not_active);
        MP_CHECK(test, !harness.registry.settlement_verdict(
                            harness.session, job.generation, request)
                            .has_value());
        const auto late_block =
            construct_block_from_receipt(harness.registry, reserved);
        MP_CHECK(test, bool(late_block));
        if (late_block) {
            MP_EQ(test, late_block.value.serialized_block, block);
            MP_CHECK(test, !late_block.source_job_active);
            MP_CHECK(test, late_block.requires_canonical_chain_check);
        }
        MP_EQ(test, harness.registry.replay_entries(harness.session), 0u);
    }

    // Stale same-parent candidate and ordinary stale-share refusal.
    {
        JobHarness harness(template_net2);
        const Job& old_job = *harness.job;
        auto old_request = make_request(old_job, fixture.nonce, fixture.proof);
        const auto replacement = harness.registry.issue(IssueJobRequest{
            harness.session, template_net3, UInt128::from_u64(1), 2});
        MP_CHECK(test, replacement.status == IssueStatus::issued);
        MP_CHECK(test, old_job.state == JobState::superseded_same_height);

        const auto stale =
            begin_and_evaluate_submission(harness.registry, old_request);
        MP_CHECK(test, stale.disposition() ==
                           SubmissionDisposition::stale_superseded_same_height);
        MP_CHECK(test, stale.exact_binding() && stale.proof_evaluated());
        MP_CHECK(test, !stale.reserved_for_credit());
        MP_CHECK(test, !stale.share_credit_eligible());
        MP_CHECK(test, stale.proof().outcome ==
                           VerificationOutcome::network_block_candidate);
        MP_CHECK(test, stale.network_candidate() && stale.stale_network_candidate());
        MP_CHECK(test, stale.requires_canonical_chain_check());
        MP_CHECK(test, stale.block_construction_available());
        MP_CHECK(test, settle_verification_receipt(harness.registry, stale) ==
                           SettleStatus::not_reserved_for_credit);
        MP_CHECK(test, !harness.registry.settlement_verdict(
                            harness.session, old_job.generation, old_request)
                            .has_value());
        const auto stale_block =
            construct_block_from_receipt(harness.registry, stale);
        MP_CHECK(test, bool(stale_block));
        if (stale_block) {
            MP_EQ(test, stale_block.value.serialized_block, block);
            MP_CHECK(test, !stale_block.source_job_active);
            MP_CHECK(test, stale_block.requires_canonical_chain_check);
        }
        MP_CHECK(test, stale.template_ref().get() == template_net2.get());
    }
    {
        // Stale valid-share (below network) still gets no ordinary credit.
        Nonce8Allocator allocator(0, 176515);
        JobRegistryConfig config;
        JobRegistry registry(allocator, config);
        const auto session = registry.open_session("worker").session;
        const auto issued = registry.issue(IssueJobRequest{
            session, template_net3, UInt128::from_u64(2), 1});
        MP_CHECK(test, issued.status == IssueStatus::issued && issued.job != nullptr);
        if (!issued.job) return;
        const auto old_job = issued.job;
        auto old_request = make_request(*old_job, fixture.nonce, fixture.proof);
        const auto replacement = registry.issue(IssueJobRequest{
            session, template_net2, UInt128::from_u64(1), 2});
        MP_CHECK(test, replacement.status == IssueStatus::issued);
        const auto stale = begin_and_evaluate_submission(registry, old_request);
        MP_CHECK(test, stale.disposition() ==
                           SubmissionDisposition::stale_superseded_same_height);
        MP_CHECK(test, stale.proof().outcome == VerificationOutcome::valid_share);
        MP_CHECK(test, !stale.share_credit_eligible());
        MP_CHECK(test, settle_verification_receipt(registry, stale) ==
                           SettleStatus::not_reserved_for_credit);
        MP_CHECK(test, !registry.settlement_verdict(
                            session, old_job->generation, old_request)
                            .has_value());
        MP_CHECK(test, !construct_block_from_receipt(registry, stale));
    }

    // Verification completion after expiry.
    {
        JobRegistryConfig config;
        config.job_ttl_ms = 1000;
        JobHarness harness(template_net2, 1, config);
        const Job& job = *harness.job;
        auto request = make_request(job, fixture.nonce, fixture.proof);
        const auto reserved =
            begin_and_evaluate_submission(harness.registry, request);
        MP_CHECK(test, reserved.disposition() == SubmissionDisposition::reserved);
        MP_EQ(test, harness.registry.expire(11000), 1u);
        MP_CHECK(test, harness.job->state == JobState::expired);
        MP_CHECK(test, settle_verification_receipt(harness.registry, reserved) ==
                           SettleStatus::job_not_active);
        MP_CHECK(test, !harness.registry.settlement_verdict(
                            harness.session, job.generation, request)
                            .has_value());
        const auto expired_block =
            construct_block_from_receipt(harness.registry, reserved);
        MP_CHECK(test, bool(expired_block));
        if (expired_block) {
            MP_CHECK(test, !expired_block.source_job_active);
            MP_CHECK(test, expired_block.requires_canonical_chain_check);
        }
        const auto stale_request = request;
        const auto stale =
            begin_and_evaluate_submission(harness.registry, stale_request);
        MP_CHECK(test, stale.disposition() == SubmissionDisposition::stale_expired);
        MP_CHECK(test, settle_verification_receipt(harness.registry, stale) ==
                           SettleStatus::not_reserved_for_credit);
    }

    // Verification completion after replay saturation, and saturated candidate.
    {
        JobRegistryConfig config;
        config.max_replay_entries_per_job = 1;
        JobHarness harness(template_net2, 1, config);
        const Job& job = *harness.job;
        auto invalid_request = make_request(job, fixture.nonce ^ 1u, fixture.proof);
        const auto invalid =
            begin_and_evaluate_submission(harness.registry, invalid_request);
        MP_CHECK(test, invalid.disposition() == SubmissionDisposition::reserved);
        MP_CHECK(test, !invalid.share_credit_eligible());
        MP_CHECK(test, settle_verification_receipt(harness.registry, invalid) ==
                           SettleStatus::recorded);
        MP_CHECK(test, harness.registry.settlement_verdict(
                           harness.session, job.generation, invalid_request) ==
                           SubmissionVerdict::rejected);
        auto valid_request = make_request(job, fixture.nonce, fixture.proof);
        const auto saturated =
            begin_and_evaluate_submission(harness.registry, valid_request);
        MP_CHECK(test, saturated.disposition() ==
                           SubmissionDisposition::stale_replay_saturated);
        MP_CHECK(test, saturated.exact_binding() && saturated.proof_evaluated());
        MP_CHECK(test, saturated.proof().outcome ==
                           VerificationOutcome::network_block_candidate);
        MP_CHECK(test, saturated.stale_network_candidate());
        MP_CHECK(test, saturated.requires_canonical_chain_check());
        MP_CHECK(test, !saturated.share_credit_eligible());
        MP_CHECK(test, settle_verification_receipt(harness.registry, saturated) ==
                           SettleStatus::not_reserved_for_credit);
        MP_CHECK(test, !harness.registry.settlement_verdict(
                            harness.session, job.generation, valid_request)
                            .has_value());
        MP_EQ(test, harness.registry.replay_entries(harness.session), 0u);
        const auto candidate =
            construct_block_from_receipt(harness.registry, saturated);
        MP_CHECK(test, bool(candidate));
        if (candidate) {
            MP_EQ(test, candidate.value.serialized_block, block);
            MP_CHECK(test, candidate.requires_canonical_chain_check);
        }
    }
    {
        // A prior reservation's completion after another proof saturates the job.
        JobRegistryConfig config;
        config.max_replay_entries_per_job = 1;
        JobHarness harness(template_net2, 1, config);
        const Job& job = *harness.job;
        auto valid_request = make_request(job, fixture.nonce, fixture.proof);
        const auto reserved =
            begin_and_evaluate_submission(harness.registry, valid_request);
        auto other_request = make_request(job, fixture.nonce ^ 1u, fixture.proof);
        const auto saturated_other =
            begin_and_evaluate_submission(harness.registry, other_request);
        MP_CHECK(test, saturated_other.disposition() ==
                           SubmissionDisposition::stale_replay_saturated);
        MP_CHECK(test, job.state == JobState::replay_saturated);
        MP_CHECK(test, settle_verification_receipt(harness.registry, reserved) ==
                           SettleStatus::job_not_active);
        MP_CHECK(test, !harness.registry.settlement_verdict(
                            harness.session, job.generation, valid_request)
                            .has_value());
        const auto late_block =
            construct_block_from_receipt(harness.registry, reserved);
        MP_CHECK(test, bool(late_block));
        if (late_block) {
            MP_EQ(test, late_block.value.serialized_block, block);
            MP_CHECK(test, !late_block.source_job_active);
            MP_CHECK(test, late_block.requires_canonical_chain_check);
        }
    }

    // Shared immutable template across jobs and sessions.
    {
        Nonce8Allocator allocator(0, 176515);
        JobRegistry registry(allocator);
        const auto s1 = registry.open_session("a").session;
        const auto s2 = registry.open_session("b").session;
        const auto j1 = registry.issue(IssueJobRequest{
            s1, template_net2, UInt128::from_u64(1), 1});
        const auto j2 = registry.issue(IssueJobRequest{
            s2, template_net2, UInt128::from_u64(1), 1});
        MP_CHECK(test, j1.status == IssueStatus::issued && j2.status == IssueStatus::issued);
        MP_CHECK(test, j1.job && j2.job);
        if (j1.job && j2.job) {
            MP_CHECK(test, j1.job->template_ref.get() == template_net2.get());
            MP_CHECK(test, j2.job->template_ref.get() == template_net2.get());
            MP_CHECK(test, j1.job->nonce8 != j2.job->nonce8);
            MP_CHECK(test, j1.job->pre_pow != j2.job->pre_pow);
            MP_CHECK(test, j1.job->template_ref->full_template() != nullptr);
            MP_CHECK(test, j2.job->template_ref->full_template() != nullptr);
            if (j1.job->template_ref->full_template() != nullptr)
                MP_EQ(test, j1.job->template_ref->full_template()->original_blob, block);
        }
    }
}

} // namespace

int main(int argc, char** argv) {
    mp_test::Runner test("mp-verification-tests");
    try {
        if (argc < 4) throw std::invalid_argument("expected fixture, block, second fixture");
        const auto fixture = load_fixture(argv[1]);
        const auto block = load_block(argv[2]);
        const auto fixture2 = load_fixture(argv[3]);
        (void)fixture2;
        const auto template_net2 = admit_fixture(block, fixture, 2, "tpl-net2");
        const auto template_net3 = admit_fixture(block, fixture, 3, "tpl-net3");
        test_result_model(test, fixture);
        test_verdict_substitution(test, fixture, block, template_net2);
        test_receipt_authority_integrity(test, fixture, block, template_net2);
        test_exact_binding_variants(test, fixture, template_net2, template_net3);
        test_registry_lifetime_recreation(test, fixture, template_net2,
                                          template_net3);
        test_difficulty_clamp_and_share_outcomes(test, fixture, template_net2,
                                                 template_net3);
        test_timestamp_predecessor_receipt(test, fixture, block);
        test_stale_and_lifecycle(test, fixture, block, template_net2, template_net3);
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << error.what() << '\n';
        return 1;
    }
    return test.finish();
}
