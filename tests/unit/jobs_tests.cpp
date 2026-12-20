// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Swap MicroPool contributors
#include "tst/micropool/consensus/cuckaroo29s.hpp"
#include "tst/micropool/jobs.hpp"
#include "test_support.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <fstream>
#include <limits>
#include <memory>
#include <span>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

using namespace tst::micropool;

namespace {

using FrozenTemplate = std::shared_ptr<const TemplateSnapshot>;

FrozenTemplate make_template(std::string id, std::uint64_t height,
                             std::uint8_t prev_byte,
                             std::uint64_t network_difficulty = 5000,
                             std::size_t prefix_length = 4) {
    TemplateSnapshot::Spec spec;
    spec.template_id = std::move(id);
    spec.height = height;
    spec.previous_hash.fill(prev_byte);
    spec.network_difficulty = UInt128::from_u64(network_difficulty);
    spec.pre_pow_prefix.resize(prefix_length);
    for (std::size_t i = 0; i < prefix_length; ++i)
        spec.pre_pow_prefix[i] = static_cast<std::uint8_t>(i + 1);
    return TemplateSnapshot::freeze(std::move(spec));
}

SessionId open_worker(JobRegistry& registry, const std::string& login) {
    const auto opened = registry.open_session(login);
    return opened.session;
}

IssueResult issue_job(JobRegistry& registry, SessionId session, FrozenTemplate snapshot,
                      std::uint64_t share_difficulty = 100,
                      std::uint64_t issued_unix_ms = 10000) {
    return registry.issue(IssueJobRequest{session, std::move(snapshot),
                                          UInt128::from_u64(share_difficulty),
                                          issued_unix_ms});
}

SubmissionRequest submission(SessionId session, WireId wire_id, std::uint64_t height,
                             std::uint32_t nonce = 1,
                             std::uint32_t edge_seed = 0) {
    SubmissionRequest out;
    out.session = session;
    out.wire_id = std::move(wire_id);
    out.height = height;
    out.nonce = nonce;
    for (std::size_t i = 0; i < out.proof.size(); ++i)
        out.proof[i] = edge_seed + static_cast<std::uint32_t>(i);
    return out;
}

std::string trim_line(std::string text) {
    while (!text.empty() && (text.back() == '\r' || text.back() == '\n')) text.pop_back();
    return text;
}

Bytes hex_bytes(const std::string& text) {
    if (text.size() % 2 != 0) throw std::runtime_error("bad fixture hex");
    auto nibble = [](char c) -> unsigned {
        if (c >= '0' && c <= '9') return static_cast<unsigned>(c - '0');
        if (c >= 'a' && c <= 'f') return static_cast<unsigned>(c - 'a' + 10);
        if (c >= 'A' && c <= 'F') return static_cast<unsigned>(c - 'A' + 10);
        throw std::runtime_error("bad fixture hex digit");
    };
    Bytes out;
    out.reserve(text.size() / 2);
    for (std::size_t i = 0; i < text.size(); i += 2)
        out.push_back(static_cast<std::uint8_t>((nibble(text[i]) << 4) |
                                               nibble(text[i + 1])));
    return out;
}

struct FullFixture {
    Bytes block;
    Bytes hashing_blob;
    std::uint32_t nonce = 0;
    ProofEdges proof{};
    UInt128 difficulty{};
};

FullFixture load_full_fixture(const char* txt_path, const char* block_path) {
    std::ifstream text_file(txt_path);
    if (!text_file) throw std::runtime_error("cannot open fixture text");
    std::vector<std::string> lines;
    std::string line;
    while (std::getline(text_file, line)) lines.push_back(trim_line(std::move(line)));
    if (lines.size() != 7) throw std::runtime_error("fixture text must have seven lines");
    FullFixture out;
    out.hashing_blob = hex_bytes(lines[0]);
    const auto nonce = parse_uint32_decimal(lines[1]);
    if (!nonce) throw std::runtime_error("bad fixture nonce");
    out.nonce = nonce.value;
    std::size_t index = 0;
    std::size_t start = 0;
    while (start <= lines[2].size()) {
        const auto comma = lines[2].find(',', start);
        const auto value = lines[2].substr(
            start, comma == std::string::npos ? std::string::npos : comma - start);
        const auto edge = parse_uint32_decimal(value);
        if (!edge || index >= out.proof.size()) throw std::runtime_error("bad fixture proof");
        out.proof[index++] = edge.value;
        if (comma == std::string::npos) break;
        start = comma + 1;
    }
    if (index != out.proof.size()) throw std::runtime_error("short fixture proof");
    const auto difficulty = parse_uint128_decimal(lines[3]);
    if (!difficulty) throw std::runtime_error("bad fixture difficulty");
    out.difficulty = difficulty.value;
    std::ifstream block_file(block_path);
    if (!block_file) throw std::runtime_error("cannot open fixture block");
    std::string block_text;
    std::getline(block_file, block_text);
    out.block = hex_bytes(trim_line(std::move(block_text)));
    return out;
}

std::shared_ptr<const TemplateSnapshot> admit_full_snapshot(
    const FullFixture& fixture, const Bytes& block, const Bytes& hashing_blob,
    std::string id) {
    const auto parsed = parse_block_template(block);
    if (!parsed) throw std::runtime_error("fixture block parse failed");
    TemplateMetadata metadata;
    metadata.height = parsed.value.coinbase_height;
    metadata.previous_hash = parsed.value.header.previous_hash;
    metadata.network_difficulty = fixture.difficulty;
    const auto admitted = admit_block_template(std::move(id), block, hashing_blob, metadata);
    if (!admitted) throw std::runtime_error("fixture template admission failed");
    return admitted.snapshot;
}

std::shared_ptr<const TemplateSnapshot> timestamp_variant_snapshot(
    const FullFixture& fixture, std::string id, std::uint64_t delta) {
    auto parsed = parse_block_template(fixture.block);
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
    return admit_full_snapshot(fixture, built.value.serialized_block,
                               built.value.hashing_blob, std::move(id));
}

void test_timestamp_predecessor_credit(mp_test::Runner& test,
                                       const FullFixture& fixture) {
    const auto original =
        admit_full_snapshot(fixture, fixture.block, fixture.hashing_blob, "tpl-ts-1");
    const auto refreshed = timestamp_variant_snapshot(fixture, "tpl-ts-2", 10);
    const auto refreshed2 = timestamp_variant_snapshot(fixture, "tpl-ts-3", 20);
    const auto same_timestamp =
        admit_full_snapshot(fixture, fixture.block, fixture.hashing_blob, "tpl-ts-same");

    // Basic bounded predecessor credit: replay-protected, session-owned,
    // immutable old job, active successor remains the sole active job.
    {
        JobRegistryConfig config;
        config.timestamp_refresh_grace_ms = 5000;
        Nonce8Allocator allocator(0, 1);
        JobRegistry registry(allocator, config);
        const auto s1 = open_worker(registry, "a");
        const auto s2 = open_worker(registry, "b");
        IssueJobRequest first_req{s1, original, UInt128::from_u64(1), 1000};
        first_req.issued_monotonic_ms = 1000;
        const auto first = registry.issue(first_req);
        MP_CHECK(test, first.status == IssueStatus::issued && first.job != nullptr);
        if (!first.job) return;
        IssueJobRequest second_req{s1, refreshed, UInt128::from_u64(1), 2000};
        second_req.issued_monotonic_ms = 2000;
        const auto second = registry.issue(second_req);
        MP_CHECK(test, second.status == IssueStatus::issued && second.job != nullptr);
        if (!second.job) return;
        MP_CHECK(test, first.job->state == JobState::superseded_same_height);
        MP_CHECK(test, first.job->template_ref.get() == original.get());
        MP_CHECK(test, second.job->state == JobState::active);
        MP_CHECK(test, registry.active_job(s1)->generation == second.job->generation);
        MP_EQ(test, registry.retained_predecessors(), 1u);
        MP_CHECK(test, registry.next_predecessor_deadline_ms() ==
                           std::optional<std::uint64_t>{7000});
        MP_CHECK(test, registry.is_creditable_predecessor(s1, first.generation));

        const auto old_request =
            submission(s1, first.job->wire_id, first.job->height, fixture.nonce);
        const auto reserved = registry.begin_submission(old_request);
        MP_CHECK(test, reserved.disposition ==
                           SubmissionDisposition::reserved_timestamp_predecessor);
        MP_EQ(test, reserved.generation.value_or(0), first.generation);
        MP_CHECK(test, reserved.job == first.job);
        MP_EQ(test, registry.replay_entries(s1), 0u);
        MP_EQ(test, registry.predecessor_replay_entries(s1), 1u);
        const auto duplicate = registry.begin_submission(old_request);
        MP_CHECK(test, duplicate.disposition == SubmissionDisposition::duplicate);
        MP_EQ(test, registry.predecessor_replay_entries(s1), 1u);
        MP_CHECK(test, registry.settle_submission(s1, first.generation, old_request,
                                                  SubmissionVerdict::accepted) ==
                           SettleStatus::recorded);
        MP_CHECK(test, registry.settle_submission(s1, first.generation, old_request,
                                                  SubmissionVerdict::accepted) ==
                           SettleStatus::already_settled);
        MP_CHECK(test, registry.settlement_verdict(s1, first.generation, old_request) ==
                           std::optional<SubmissionVerdict>{SubmissionVerdict::accepted});

        // Cross-session submission of another session's predecessor identity is
        // never credited.
        auto other = registry.issue(IssueJobRequest{
            s2, refreshed, UInt128::from_u64(1), 2000});
        MP_CHECK(test, other.status == IssueStatus::issued);
        auto cross = old_request;
        cross.session = s2;
        cross.proof[0] ^= 0x11u;
        MP_CHECK(test, registry.begin_submission(cross).disposition ==
                           SubmissionDisposition::unknown_job);

        // A pending reservation made while the old job was active survives a
        // timestamp-only supersession as predecessor credit.
        const auto s3 = open_worker(registry, "c");
        IssueJobRequest third_req{s3, original, UInt128::from_u64(1), 3000};
        third_req.issued_monotonic_ms = 3000;
        const auto third = registry.issue(third_req);
        MP_CHECK(test, third.status == IssueStatus::issued && third.job != nullptr);
        if (!third.job) return;
        const auto in_flight =
            submission(s3, third.job->wire_id, third.job->height, fixture.nonce);
        MP_CHECK(test, registry.begin_submission(in_flight).disposition ==
                           SubmissionDisposition::reserved);
        IssueJobRequest fourth_req{s3, refreshed, UInt128::from_u64(1), 4000};
        fourth_req.issued_monotonic_ms = 4000;
        const auto fourth = registry.issue(fourth_req);
        MP_CHECK(test, fourth.status == IssueStatus::issued && fourth.job != nullptr);
        MP_CHECK(test, registry.settle_submission(s3, third.generation, in_flight,
                                                  SubmissionVerdict::accepted) ==
                           SettleStatus::recorded);
        MP_CHECK(test, registry.end_session(s3));
        MP_CHECK(test, !registry.is_creditable_predecessor(s3, third.generation));
        MP_EQ(test, registry.predecessor_replay_entries(s3), 0u);
    }

    // Bounded lifetime (grace and original-job TTL cap) and memory cleanup.
    {
        JobRegistryConfig config;
        config.timestamp_refresh_grace_ms = 5000;
        config.predecessor_job_ttl_ms = 3000;
        Nonce8Allocator allocator(0, 1);
        JobRegistry registry(allocator, config);
        const auto session = open_worker(registry, "expiry");
        IssueJobRequest first_req{session, original, UInt128::from_u64(1), 1000};
        first_req.issued_monotonic_ms = 1000;
        const auto first = registry.issue(first_req);
        MP_CHECK(test, first.status == IssueStatus::issued && first.job != nullptr);
        if (!first.job) return;
        IssueJobRequest second_req{session, refreshed, UInt128::from_u64(1), 2000};
        second_req.issued_monotonic_ms = 2000;
        const auto second = registry.issue(second_req);
        MP_CHECK(test, second.status == IssueStatus::issued);
        // TTL cap 1000 + 3000 = 4000 wins over refresh 2000 + 5000 = 7000.
        MP_CHECK(test, registry.next_predecessor_deadline_ms() ==
                           std::optional<std::uint64_t>{4000});
        const auto old_request =
            submission(session, first.job->wire_id, first.job->height, fixture.nonce);
        MP_CHECK(test, registry.begin_submission(old_request).disposition ==
                           SubmissionDisposition::reserved_timestamp_predecessor);
        MP_EQ(test, registry.expire_predecessors(3999), 0u);
        MP_CHECK(test, registry.is_creditable_predecessor(session, first.generation));
        MP_EQ(test, registry.expire_predecessors(4000), 1u);
        MP_EQ(test, registry.retained_predecessors(), 0u);
        MP_EQ(test, registry.predecessor_replay_entries(session), 0u);
        MP_CHECK(test, registry.begin_submission(old_request).disposition ==
                           SubmissionDisposition::stale_superseded_same_height);
        MP_CHECK(test, registry.settle_submission(session, first.generation, old_request,
                                                  SubmissionVerdict::accepted) ==
                           SettleStatus::job_not_active);
    }

    // Replay saturation on the predecessor fails closed and clears the slot.
    {
        JobRegistryConfig config;
        config.timestamp_refresh_grace_ms = 5000;
        config.max_replay_entries_per_job = 2;
        Nonce8Allocator allocator(0, 1);
        JobRegistry registry(allocator, config);
        const auto session = open_worker(registry, "replay");
        IssueJobRequest first_req{session, original, UInt128::from_u64(1), 1000};
        first_req.issued_monotonic_ms = 1000;
        const auto first = registry.issue(first_req);
        IssueJobRequest second_req{session, refreshed, UInt128::from_u64(1), 2000};
        second_req.issued_monotonic_ms = 2000;
        const auto second = registry.issue(second_req);
        MP_CHECK(test, first.status == IssueStatus::issued &&
                           second.status == IssueStatus::issued);
        if (!first.job) return;
        const auto base =
            submission(session, first.job->wire_id, first.job->height, 1, 0);
        MP_CHECK(test, registry.begin_submission(base).disposition ==
                           SubmissionDisposition::reserved_timestamp_predecessor);
        auto second_proof = base;
        second_proof.proof[0] += 1;
        MP_CHECK(test, registry.begin_submission(second_proof).disposition ==
                           SubmissionDisposition::reserved_timestamp_predecessor);
        auto third_proof = base;
        third_proof.proof[0] += 2;
        MP_CHECK(test, registry.begin_submission(third_proof).disposition ==
                           SubmissionDisposition::stale_replay_saturated);
        MP_EQ(test, registry.retained_predecessors(), 0u);
        MP_EQ(test, registry.predecessor_replay_entries(session), 0u);
        MP_EQ(test, registry.replay_entries(session), 0u);
    }

    // Non-timestamp-equivalent same-height replacements are not creditable,
    // and active-job retirement/authority invalidation clears the predecessor.
    {
        JobRegistryConfig config;
        config.timestamp_refresh_grace_ms = 5000;
        Nonce8Allocator allocator(0, 1);
        JobRegistry registry(allocator, config);
        const auto session = open_worker(registry, "equiv");
        IssueJobRequest first_req{session, original, UInt128::from_u64(1), 1000};
        first_req.issued_monotonic_ms = 1000;
        const auto first = registry.issue(first_req);
        MP_CHECK(test, first.status == IssueStatus::issued && first.job != nullptr);
        if (!first.job) return;
        // Same timestamp, different template id is a replacement, not a
        // timestamp-only refresh.
        IssueJobRequest second_req{session, same_timestamp, UInt128::from_u64(1), 2000};
        second_req.issued_monotonic_ms = 2000;
        MP_CHECK(test, registry.issue(second_req).status == IssueStatus::issued);
        MP_EQ(test, registry.retained_predecessors(), 0u);
        MP_CHECK(test, registry.begin_submission(
                           submission(session, first.job->wire_id, first.job->height))
                       .disposition ==
                   SubmissionDisposition::stale_superseded_same_height);
    }
    {
        JobRegistryConfig config;
        config.timestamp_refresh_grace_ms = 5000;
        Nonce8Allocator allocator(0, 1);
        JobRegistry registry(allocator, config);
        const auto session = open_worker(registry, "reorg");
        IssueJobRequest first_req{session, original, UInt128::from_u64(1), 1000};
        first_req.issued_monotonic_ms = 1000;
        const auto first = registry.issue(first_req);
        if (!first.job) return;
        IssueJobRequest second_req{session, refreshed, UInt128::from_u64(1), 2000};
        second_req.issued_monotonic_ms = 2000;
        const auto second = registry.issue(second_req);
        MP_CHECK(test, second.status == IssueStatus::issued);
        MP_EQ(test, registry.retained_predecessors(), 1u);
        MP_EQ(test, registry.mark_reorg(first.job->height), 1u);
        MP_EQ(test, registry.retained_predecessors(), 0u);
        MP_CHECK(test, registry.begin_submission(
                           submission(session, first.job->wire_id, first.job->height))
                       .disposition ==
                   SubmissionDisposition::stale_superseded_same_height);
    }

    // Bounded memory: at most one predecessor per active session and older
    // predecessors/replay maps are dropped on the next timestamp refresh.
    {
        JobRegistryConfig config;
        config.timestamp_refresh_grace_ms = 60000;
        config.max_history = 8;
        config.max_sessions = 3;
        Nonce8Allocator allocator(0, 1);
        JobRegistry registry(allocator, config);
        std::array<SessionId, 3> sessions{};
        std::array<std::uint64_t, 3> first_generations{};
        for (std::size_t i = 0; i < sessions.size(); ++i) {
            sessions[i] = open_worker(registry, "mem-" + std::to_string(i));
            IssueJobRequest r1{sessions[i], original, UInt128::from_u64(1), 1000};
            r1.issued_monotonic_ms = 1000;
            const auto j1 = registry.issue(r1);
            MP_CHECK(test, j1.status == IssueStatus::issued && j1.job != nullptr);
            if (!j1.job) return;
            first_generations[i] = j1.generation;
            IssueJobRequest r2{sessions[i], refreshed, UInt128::from_u64(1), 2000};
            r2.issued_monotonic_ms = 2000;
            MP_CHECK(test, registry.issue(r2).status == IssueStatus::issued);
        }
        MP_EQ(test, registry.retained_predecessors(), 3u);
        for (const auto generation : first_generations) {
            (void)generation;
        }
        for (std::size_t i = 0; i < sessions.size(); ++i) {
            IssueJobRequest r3{sessions[i], refreshed2, UInt128::from_u64(1), 3000};
            r3.issued_monotonic_ms = 3000;
            MP_CHECK(test, registry.issue(r3).status == IssueStatus::issued);
        }
        MP_EQ(test, registry.retained_predecessors(), 3u);
        // Oldest predecessor is replaced; only the immediately previous job
        // remains creditable.
        const auto old_job = registry.find_job(first_generations[0]);
        MP_CHECK(test, old_job != nullptr);
        if (old_job) {
            MP_CHECK(test, !registry.is_creditable_predecessor(sessions[0],
                                                               first_generations[0]));
            MP_CHECK(test, registry.begin_submission(submission(
                               sessions[0], old_job->wire_id, old_job->height))
                           .disposition ==
                       SubmissionDisposition::stale_superseded_same_height);
        }
        for (const auto& session : sessions)
            MP_CHECK(test, registry.end_session(session));
        MP_EQ(test, registry.retained_predecessors(), 0u);
    }
}

} // namespace

int main(int argc, char** argv) {
    mp_test::Runner test("mp-job-tests");
    try {
        if (argc < 3) throw std::invalid_argument("expected fixture txt and block paths");
        const auto full_fixture = load_full_fixture(argv[1], argv[2]);

    static_assert(!std::is_default_constructible_v<TemplateSnapshot>);
    static_assert(!std::is_copy_constructible_v<TemplateSnapshot>);
    static_assert(!std::is_copy_assignable_v<TemplateSnapshot>);
    static_assert(!std::is_copy_constructible_v<Nonce8Allocator>);
    static_assert(!std::is_copy_assignable_v<Nonce8Allocator>);
    static_assert(!std::is_move_constructible_v<Nonce8Allocator>);
    static_assert(!std::is_move_assignable_v<Nonce8Allocator>);
    static_assert(!std::is_copy_constructible_v<JobRegistry>);
    static_assert(!std::is_copy_assignable_v<JobRegistry>);
    static_assert(!std::is_move_constructible_v<JobRegistry>);
    static_assert(!std::is_move_assignable_v<JobRegistry>);

    {
        const auto encoded = encode_nonce8_le(0x0102030405060708ULL);
        const std::array<std::uint8_t, 8> expected = {0x08, 0x07, 0x06, 0x05,
                                                      0x04, 0x03, 0x02, 0x01};
        MP_CHECK(test, encoded == expected);
        MP_EQ(test, decode_nonce8_le(encoded), 0x0102030405060708ULL);
        Nonce8Allocator allocator(0x01020304u, 0x05060708u);
        MP_EQ(test, allocator.allocated(), 0u);
        MP_EQ(test, allocator.epoch(), 0x01020304u);
        MP_CHECK(test, allocator.next_sequence() == 0x05060708u);
        const auto value = allocator.allocate();
        MP_CHECK(test, value.has_value());
        if (value) {
            MP_EQ(test, *value, 0x0102030405060708ULL);
            MP_CHECK(test, encode_nonce8_le(*value) == expected);
        }
        MP_EQ(test, allocator.allocated(), 1u);
        MP_EQ(test, allocator.next_sequence(), 0x05060709u);
    }

    {
        Nonce8Allocator allocator(0, 1);
        const auto first = allocator.allocate();
        const auto second = allocator.allocate();
        MP_CHECK(test, first.has_value() && second.has_value());
        if (first && second) {
            MP_EQ(test, *first, 1ULL);
            MP_EQ(test, *second, 2ULL);
            MP_CHECK(test, *first != *second);
        }
        Nonce8Allocator zero(9, 0);
        const auto zero_first = zero.allocate();
        MP_CHECK(test, zero_first.has_value());
        if (zero_first) MP_EQ(test, *zero_first, (9ULL << 32));
        Nonce8Allocator a(1, 1);
        Nonce8Allocator b(2, 1);
        const auto av = a.allocate();
        const auto bv = b.allocate();
        MP_CHECK(test, av.has_value() && bv.has_value() && *av != *bv);
    }

    {
        Nonce8Allocator allocator(7, std::numeric_limits<std::uint32_t>::max());
        const auto last = allocator.allocate();
        MP_CHECK(test, last.has_value());
        if (last) MP_EQ(test, *last, (7ULL << 32) | 0xffffffffULL);
        MP_CHECK(test, !allocator.allocate().has_value());
        MP_CHECK(test, !allocator.next_sequence().has_value());
        MP_EQ(test, allocator.allocated(), 1u);
        MP_CHECK(test, !allocator.allocate().has_value());
        MP_EQ(test, allocator.allocated(), 1u);
        Nonce8Allocator max_allocator(std::numeric_limits<std::uint32_t>::max(),
                                      std::numeric_limits<std::uint32_t>::max());
        const auto max_value = max_allocator.allocate();
        MP_CHECK(test, max_value.has_value());
        if (max_value) MP_EQ(test, *max_value, std::numeric_limits<std::uint64_t>::max());
    }

    {
        TemplateSnapshot::Spec spec;
        spec.template_id = "original";
        spec.height = 100;
        spec.previous_hash.fill(0x11);
        spec.network_difficulty = UInt128::from_u64(5000);
        spec.pre_pow_prefix = {1, 2, 3, 4};
        const auto frozen = TemplateSnapshot::freeze(spec);

        spec.template_id = "mutated";
        spec.height = 999;
        spec.previous_hash.fill(0x99);
        spec.network_difficulty = UInt128::from_u64(9999);
        spec.pre_pow_prefix = {9, 9};
        MP_EQ_STRING(test, frozen->template_id(), "original");
        MP_EQ(test, frozen->height(), 100u);
        MP_CHECK(test, frozen->previous_hash() == ([] {
                      Hash32 h{};
                      h.fill(0x11);
                      return h;
                  }()));
        MP_CHECK(test, frozen->network_difficulty() == UInt128::from_u64(5000));
        MP_CHECK(test, frozen->pre_pow_prefix() == (Bytes{1, 2, 3, 4}));

        Nonce8Allocator allocator(0xabcd, 1);
        JobRegistry registry(allocator);
        const auto s1 = open_worker(registry, "alice");
        const auto s2 = open_worker(registry, "bob");
        const auto first = issue_job(registry, s1, frozen, 100, 10000);
        MP_CHECK(test, first.status == IssueStatus::issued);
        MP_CHECK(test, first.job && first.job->template_ref.get() == frozen.get());
        if (first.job) {
            MP_EQ(test, first.job->height, 100u);
            MP_CHECK(test, first.job->network_difficulty == UInt128::from_u64(5000));
            for (std::size_t i = 0; i < 4; ++i)
                MP_EQ(test, first.job->pre_pow[i], static_cast<std::uint8_t>(i + 1));
            MP_EQ(test, first.job->pre_pow.size(), 12u);
        }
        const auto shared = issue_job(registry, s2, frozen, 100, 10000);
        MP_CHECK(test, shared.status == IssueStatus::issued);
        MP_CHECK(test, shared.job && first.job &&
                             shared.job->template_ref.get() == frozen.get());
        MP_CHECK(test, shared.job && first.job &&
                             shared.job->nonce8 != first.job->nonce8);

        spec.template_id = "mutated-after-issue";
        spec.height = 777;
        spec.previous_hash.fill(0x77);
        spec.network_difficulty = UInt128::from_u64(7777);
        spec.pre_pow_prefix = {7, 7, 7};
        MP_CHECK(test, first.job && first.job->template_ref.get() == frozen.get());
        MP_CHECK(test, first.job && first.job->template_ref->template_id() == "original");
        MP_CHECK(test, first.job && first.job->height == 100);
        if (first.job) {
            for (std::size_t i = 0; i < 4; ++i)
                MP_EQ(test, first.job->pre_pow[i], static_cast<std::uint8_t>(i + 1));
            MP_EQ(test, first.job->pre_pow.size(), 12u);
        }

        TemplateSnapshot::Spec equal_spec;
        equal_spec.template_id = "original";
        equal_spec.height = 100;
        equal_spec.previous_hash.fill(0x11);
        equal_spec.network_difficulty = UInt128::from_u64(5000);
        equal_spec.pre_pow_prefix = {1, 2, 3, 4};
        const auto equal_frozen = TemplateSnapshot::freeze(equal_spec);
        const auto duplicate = issue_job(registry, s1, equal_frozen, 100, 99999);
        MP_CHECK(test, duplicate.status == IssueStatus::duplicate_active);
        MP_CHECK(test, duplicate.job == first.job);
        MP_EQ(test, allocator.allocated(), 2u);

        const auto mutated_frozen = TemplateSnapshot::freeze(spec);
        const auto replacement = issue_job(registry, s1, mutated_frozen, 100, 20000);
        MP_CHECK(test, replacement.status == IssueStatus::issued);
        MP_CHECK(test, first.job &&
                             first.job->state == JobState::superseded_height_advanced);
        MP_CHECK(test, replacement.job &&
                             replacement.job->template_ref.get() == mutated_frozen.get());
        if (replacement.job) {
            MP_EQ_STRING(test, replacement.job->template_ref->template_id(),
                         "mutated-after-issue");
            MP_EQ(test, replacement.job->height, 777u);
            MP_CHECK(test, replacement.job->previous_hash == ([] {
                          Hash32 h{};
                          h.fill(0x77);
                          return h;
                      }()));
        }
    }

    {
        TemplateSnapshot::Spec source;
        source.template_id = "moved-source-template-identifier-0123456789";
        source.height = 321;
        source.previous_hash.fill(0x22);
        source.network_difficulty = UInt128::from_u64(6000);
        source.pre_pow_prefix = {10, 20, 30, 40, 50};
        const Bytes original_prefix = source.pre_pow_prefix;
        std::uint8_t* retained_prefix = source.pre_pow_prefix.data();
        const std::size_t retained_size = source.pre_pow_prefix.size();
        std::span<std::uint8_t> retained_span(retained_prefix, retained_size);
        char* retained_id = source.template_id.data();
        const auto frozen = TemplateSnapshot::freeze(std::move(source));

        MP_CHECK(test, frozen->pre_pow_prefix().data() != retained_prefix);
        MP_CHECK(test, source.pre_pow_prefix.data() == retained_prefix);
        retained_span[0] = 0xee;
        retained_span[4] = 0xdd;
        retained_id[0] = 'X';
        source.height = 999;
        source.previous_hash.fill(0x99);
        source.network_difficulty = UInt128::from_u64(1);

        MP_CHECK(test, frozen->pre_pow_prefix() == original_prefix);
        MP_EQ_STRING(test, frozen->pre_pow_prefix_hex(), "0a141e2832");
        MP_EQ_STRING(test, frozen->job_fields_prefix(),
                     ",\"height\":321,\"job_id\":");
        MP_EQ_STRING(test, frozen->template_id(),
                     "moved-source-template-identifier-0123456789");
        MP_EQ(test, frozen->height(), 321u);
        MP_CHECK(test, frozen->previous_hash() == ([] {
                      Hash32 h{};
                      h.fill(0x22);
                      return h;
                  }()));
        MP_CHECK(test, frozen->network_difficulty() == UInt128::from_u64(6000));

        Nonce8Allocator allocator(0x55, 1);
        JobRegistry registry(allocator);
        const auto session = open_worker(registry, "alice");
        const auto issued = issue_job(registry, session, frozen, 100, 10000);
        MP_CHECK(test, issued.status == IssueStatus::issued);
        MP_CHECK(test, issued.job && issued.job->template_ref.get() == frozen.get());
        if (issued.job) {
            MP_EQ(test, issued.job->pre_pow.size(), 13u);
            for (std::size_t i = 0; i < original_prefix.size(); ++i)
                MP_EQ(test, issued.job->pre_pow[i], original_prefix[i]);
            MP_EQ(test, issued.job->height, 321u);
            MP_CHECK(test, issued.job->template_ref->pre_pow_prefix() == original_prefix);
        }

        retained_span[1] = 0xcc;
        source.template_id[1] = 'Y';
        if (issued.job) {
            MP_EQ(test, issued.job->pre_pow[1], static_cast<std::uint8_t>(20));
            MP_CHECK(test, issued.job->template_ref->pre_pow_prefix() == original_prefix);
        }
        MP_CHECK(test, frozen->pre_pow_prefix() == original_prefix);
        MP_EQ_STRING(test, frozen->pre_pow_prefix_hex(), "0a141e2832");
        MP_EQ_STRING(test, frozen->job_fields_prefix(),
                     ",\"height\":321,\"job_id\":");
        MP_EQ_STRING(test, frozen->template_id(),
                     "moved-source-template-identifier-0123456789");

        TemplateSnapshot::Spec equal_source;
        equal_source.template_id = "moved-source-template-identifier-0123456789";
        equal_source.height = 321;
        equal_source.previous_hash.fill(0x22);
        equal_source.network_difficulty = UInt128::from_u64(6000);
        equal_source.pre_pow_prefix = original_prefix;
        const auto equal_frozen = TemplateSnapshot::freeze(std::move(equal_source));
        const auto duplicate = issue_job(registry, session, equal_frozen, 100, 20000);
        MP_CHECK(test, duplicate.status == IssueStatus::duplicate_active);
        MP_CHECK(test, duplicate.job == issued.job);

        const auto mutated_frozen = TemplateSnapshot::freeze(source);
        const auto replacement = issue_job(registry, session, mutated_frozen, 100, 30000);
        MP_CHECK(test, replacement.status == IssueStatus::issued);
        MP_CHECK(test, issued.job &&
                             issued.job->state == JobState::superseded_height_advanced);
        MP_CHECK(test, replacement.job &&
                             replacement.job->template_ref.get() == mutated_frozen.get());
        MP_CHECK(test, replacement.job &&
                             replacement.job->template_ref->template_id() !=
                                 "moved-source-template-identifier-0123456789");
        if (issued.job) {
            MP_EQ(test, issued.job->pre_pow[0], static_cast<std::uint8_t>(10));
            MP_EQ(test, issued.job->pre_pow[1], static_cast<std::uint8_t>(20));
            MP_CHECK(test, issued.job->template_ref->pre_pow_prefix() == original_prefix);
        }
    }

    {
        Nonce8Allocator allocator(0xabcd, 1);
        JobRegistryConfig config;
        config.max_history = 4;
        config.max_sessions = 4;
        config.job_ttl_ms = 1000;
        config.max_replay_entries_per_job = 4;
        JobRegistry registry(allocator, config);
        const auto opened1 = registry.open_session("alice");
        MP_CHECK(test, opened1.status == SessionOpenStatus::opened);
        MP_EQ(test, opened1.session.value, 1u);
        const auto opened2 = registry.open_session("bob");
        MP_CHECK(test, opened2.status == SessionOpenStatus::opened);
        MP_EQ(test, opened2.session.value, 2u);
        const SessionId session1{1};
        MP_EQ(test, registry.active_sessions(), 2u);

        auto tmpl = make_template("t1", 100, 0x11);
        const auto issued = issue_job(registry, session1, tmpl, 100, 10000);
        MP_CHECK(test, issued.status == IssueStatus::issued);
        MP_EQ(test, issued.generation, 1u);
        MP_CHECK(test, issued.job != nullptr);
        if (issued.job) {
            const Job& job = *issued.job;
            MP_EQ(test, job.generation, 1u);
            MP_CHECK(test, job.wire_id == (WireId{false, "1"}));
            MP_CHECK(test, job.owner == (WorkerIdentity{SessionId{1}, "alice"}));
            MP_CHECK(test, job.template_ref.get() == tmpl.get());
            MP_EQ(test, job.nonce8, (static_cast<std::uint64_t>(0xabcd) << 32) | 1ULL);
            MP_EQ(test, job.pre_pow.size(), 12u);
            for (std::size_t i = 0; i < tmpl->pre_pow_prefix().size(); ++i)
                MP_EQ(test, job.pre_pow[i], tmpl->pre_pow_prefix()[i]);
            const auto nonce_bytes = encode_nonce8_le(job.nonce8);
            for (std::size_t i = 0; i < nonce_bytes.size(); ++i)
                MP_EQ(test, job.pre_pow[4 + i], nonce_bytes[i]);
            MP_CHECK(test, job.share_difficulty == UInt128::from_u64(100));
            MP_CHECK(test, job.network_difficulty == UInt128::from_u64(5000));
            MP_EQ(test, job.height, 100u);
            MP_CHECK(test, job.previous_hash == tmpl->previous_hash());
            MP_EQ(test, job.issued_unix_ms, 10000u);
            MP_CHECK(test, job.state == JobState::active);
        }
        MP_EQ(test, allocator.allocated(), 1u);
        MP_EQ(test, registry.retained_jobs(), 1u);
        MP_EQ(test, registry.history_size(), 0u);
        MP_CHECK(test, registry.active_job(session1) == issued.job);
        MP_CHECK(test, registry.active_job(SessionId{3}) == nullptr);
        MP_CHECK(test, registry.find_job(1) == issued.job);
        MP_CHECK(test, registry.find_job(session1, WireId{false, "1"}) == issued.job);
        MP_CHECK(test, registry.find_job(999) == nullptr);

        const auto duplicate = issue_job(registry, session1, make_template("t1", 100, 0x11),
                                         100, 20000);
        MP_CHECK(test, duplicate.status == IssueStatus::duplicate_active);
        MP_EQ(test, duplicate.generation, 1u);
        MP_CHECK(test, duplicate.job == issued.job);
        MP_EQ(test, allocator.allocated(), 1u);

        const auto next = issue_job(registry, session1, make_template("t2", 100, 0x11),
                                    100, 20000);
        MP_CHECK(test, next.status == IssueStatus::issued);
        MP_EQ(test, next.generation, 2u);
        MP_CHECK(test, next.job && next.job->wire_id == (WireId{false, "2"}));
        MP_CHECK(test, issued.job && issued.job->state == JobState::superseded_same_height);
        MP_EQ(test, allocator.allocated(), 2u);
    }

    {
        Nonce8Allocator allocator(0, 1);
        JobRegistry registry(allocator);
        const auto session = open_worker(registry, "alice");
        const auto good_template = make_template("t", 10, 0x01);
        std::vector<IssueJobRequest> invalid;
        invalid.push_back(IssueJobRequest{session, nullptr, UInt128::from_u64(100), 1});
        invalid.push_back(IssueJobRequest{session, make_template("", 10, 0x01),
                                          UInt128::from_u64(100), 1});
        invalid.push_back(IssueJobRequest{session, make_template("x", 10, 0x01, 5000, 0),
                                          UInt128::from_u64(100), 1});
        invalid.push_back(IssueJobRequest{
            session, make_template("x", 10, 0x01, 5000, max_pre_pow_prefix_bytes + 1),
            UInt128::from_u64(100), 1});
        invalid.push_back(IssueJobRequest{session, make_template("x", 10, 0x01, 0),
                                          UInt128::from_u64(100), 1});
        invalid.push_back(IssueJobRequest{session, good_template, UInt128{}, 1});
        for (const auto& req : invalid) {
            const auto result = registry.issue(req);
            MP_CHECK(test, result.status == IssueStatus::invalid_request);
            MP_CHECK(test, result.job == nullptr);
        }
        const auto inactive = registry.issue(IssueJobRequest{
            SessionId{999}, good_template, UInt128::from_u64(100), 1});
        MP_CHECK(test, inactive.status == IssueStatus::session_inactive);
        MP_EQ(test, allocator.allocated(), 0u);
        MP_EQ(test, registry.retained_jobs(), 0u);

        MP_CHECK(test, registry.open_session("").status == SessionOpenStatus::invalid_login);
        MP_CHECK(test, registry.open_session("ali\nce").status ==
                             SessionOpenStatus::invalid_login);
        MP_EQ(test, registry.active_sessions(), 1u);

        const auto valid = issue_job(registry, session, good_template, 100, 1);
        MP_CHECK(test, valid.status == IssueStatus::issued);
        MP_CHECK(test, valid.job && valid.job->nonce8 == 1ULL);
        MP_CHECK(test, valid.job && valid.job->wire_id == (WireId{false, "1"}));
        const auto max_prefix =
            make_template("max", 11, 0x02, 5000, max_pre_pow_prefix_bytes);
        const auto max_job = issue_job(registry, session, max_prefix, 100, 2);
        MP_CHECK(test, max_job.status == IssueStatus::issued);
        MP_CHECK(test, max_job.job &&
                             max_job.job->pre_pow.size() == max_pre_pow_bytes);
    }

    {
        Nonce8Allocator allocator(5, 1);
        JobRegistry registry(allocator);
        const auto s1 = open_worker(registry, "alice");
        const auto s2 = open_worker(registry, "bob");
        const auto tmpl = make_template("t", 100, 0x11);
        const auto a = issue_job(registry, s1, tmpl);
        const auto b = issue_job(registry, s2, tmpl);
        MP_CHECK(test, a.status == IssueStatus::issued && b.status == IssueStatus::issued);
        MP_CHECK(test, a.job && b.job && a.job->nonce8 != b.job->nonce8);
        MP_CHECK(test, a.job && b.job && a.job->pre_pow != b.job->pre_pow);
        MP_CHECK(test, a.job && b.job && a.job->wire_id != b.job->wire_id);
        MP_EQ(test, allocator.allocated(), 2u);
        const auto cross = registry.begin_submission(
            submission(s2, a.job->wire_id, 100));
        MP_CHECK(test, cross.disposition == SubmissionDisposition::unknown_job);
        MP_CHECK(test, cross.job == nullptr);
        const auto own = registry.begin_submission(
            submission(s2, b.job->wire_id, 100));
        MP_CHECK(test, own.disposition == SubmissionDisposition::reserved);
        MP_CHECK(test, own.job == b.job);
    }

    {
        Nonce8Allocator allocator(0, 1);
        JobRegistry registry(allocator);
        const auto s1 = open_worker(registry, "alice");
        const auto tmpl = make_template("t", 100, 0x11);
        const auto first = issue_job(registry, s1, tmpl, 100, 10000);
        MP_CHECK(test, first.status == IssueStatus::issued);
        const auto duplicate = issue_job(registry, s1, make_template("t", 100, 0x11),
                                         100, 20000);
        MP_CHECK(test, duplicate.status == IssueStatus::duplicate_active);
        MP_EQ(test, duplicate.generation, first.generation);
        MP_CHECK(test, duplicate.job == first.job);
        MP_EQ(test, allocator.allocated(), 1u);
        const auto changed = issue_job(registry, s1, tmpl, 101, 20000);
        MP_CHECK(test, changed.status == IssueStatus::issued);
        MP_CHECK(test, changed.job && first.job &&
                             changed.job->wire_id != first.job->wire_id);
        MP_CHECK(test, first.job && first.job->state == JobState::superseded_same_height);
        const auto mismatch = registry.begin_submission(
            submission(s1, WireId{true, changed.job->wire_id.text}, 100));
        MP_CHECK(test, mismatch.disposition == SubmissionDisposition::job_id_mismatch);
        const auto reserved = registry.begin_submission(
            submission(s1, changed.job->wire_id, 100));
        MP_CHECK(test, reserved.disposition == SubmissionDisposition::reserved);
        MP_CHECK(test, reserved.job == changed.job);
        const auto old_content = issue_job(registry, s1, make_template("t", 100, 0x11),
                                           100, 30000);
        MP_CHECK(test, old_content.status == IssueStatus::issued);
        MP_CHECK(test, old_content.job &&
                             old_content.job->wire_id != first.job->wire_id);
        MP_CHECK(test, changed.job &&
                             changed.job->state == JobState::superseded_same_height);
    }

    {
        Nonce8Allocator allocator(0, 1);
        JobRegistryConfig config;
        config.max_history = 4;
        JobRegistry registry(allocator, config);
        const auto s1 = open_worker(registry, "alice");
        const auto a = make_template("A", 100, 0x11);
        const auto b = make_template("B", 100, 0x11);
        const auto c = make_template("C", 100, 0x22);
        const auto d = make_template("D", 101, 0x33);
        const auto e = make_template("E", 99, 0x44);
        const auto f = make_template("F", 99, 0x44);
        const auto j1 = issue_job(registry, s1, a);
        const auto j2 = issue_job(registry, s1, b);
        MP_CHECK(test, j1.job && j2.job);
        MP_CHECK(test, j1.job && j1.job->state == JobState::superseded_same_height);
        MP_CHECK(test, j2.job && j2.job->state == JobState::active);
        MP_CHECK(test, registry.begin_submission(
                             submission(s1, j1.job->wire_id, 100))
                         .disposition ==
                     SubmissionDisposition::stale_superseded_same_height);
        const auto j3 = issue_job(registry, s1, c);
        MP_CHECK(test, j3.status == IssueStatus::issued);
        MP_CHECK(test, j2.job && j2.job->state == JobState::orphaned_reorg);
        MP_CHECK(test, registry.begin_submission(
                             submission(s1, j2.job->wire_id, 100))
                         .disposition == SubmissionDisposition::stale_reorg);
        const auto j4 = issue_job(registry, s1, d);
        MP_CHECK(test, j4.status == IssueStatus::issued);
        MP_CHECK(test, j3.job && j3.job->state == JobState::superseded_height_advanced);
        MP_CHECK(test, registry.begin_submission(
                             submission(s1, j3.job->wire_id, 100))
                         .disposition == SubmissionDisposition::stale_height_advanced);
        const auto j5 = issue_job(registry, s1, e);
        MP_CHECK(test, j5.status == IssueStatus::issued);
        MP_CHECK(test, j4.job && j4.job->state == JobState::orphaned_reorg);
        MP_CHECK(test, registry.begin_submission(
                             submission(s1, j4.job->wire_id, 101))
                         .disposition == SubmissionDisposition::stale_reorg);
        MP_EQ(test, registry.history_size(), 4u);
        const auto j6 = issue_job(registry, s1, f);
        MP_CHECK(test, j6.status == IssueStatus::issued);
        MP_EQ(test, registry.history_size(), 4u);
        MP_EQ(test, registry.retained_jobs(), 5u);
        MP_CHECK(test, registry.find_job(1) == nullptr);
        MP_CHECK(test, registry.begin_submission(
                             submission(s1, j1.job->wire_id, 100))
                         .disposition == SubmissionDisposition::unknown_job);
    }

    {
        Nonce8Allocator allocator(0, 1);
        JobRegistryConfig config;
        config.max_history = 8;
        config.job_ttl_ms = 1000;
        JobRegistry registry(allocator, config);
        const auto s1 = open_worker(registry, "a");
        const auto s2 = open_worker(registry, "b");
        const auto t1 = make_template("r1", 105, 0x11);
        const auto t2 = make_template("r2", 106, 0x22);
        const auto j1 = issue_job(registry, s1, t1, 100, 10000);
        const auto j2 = issue_job(registry, s2, t2, 100, 10000);
        MP_CHECK(test, j1.job && j2.job);
        MP_EQ(test, registry.mark_reorg(106), 1u);
        MP_CHECK(test, j1.job && j1.job->state == JobState::active);
        MP_CHECK(test, j2.job && j2.job->state == JobState::orphaned_reorg);
        MP_CHECK(test, registry.begin_submission(
                             submission(s2, j2.job->wire_id, 106))
                         .disposition == SubmissionDisposition::stale_reorg);
        MP_EQ(test, registry.mark_reorg(106), 0u);
        MP_EQ(test, registry.expire(10999), 0u);
        MP_EQ(test, registry.expire(11000), 1u);
        MP_CHECK(test, j1.job && j1.job->state == JobState::expired);
        MP_CHECK(test, registry.begin_submission(
                             submission(s1, j1.job->wire_id, 105))
                         .disposition == SubmissionDisposition::stale_expired);
        MP_EQ(test, registry.expire(11000), 0u);

        Nonce8Allocator no_ttl_allocator(0, 1);
        JobRegistryConfig no_ttl_config;
        no_ttl_config.job_ttl_ms = 0;
        JobRegistry no_ttl(no_ttl_allocator, no_ttl_config);
        const auto s = open_worker(no_ttl, "a");
        const auto t = make_template("n", 1, 0x01);
        const auto issued = issue_job(no_ttl, s, t, 100, 0);
        MP_CHECK(test, issued.status == IssueStatus::issued);
        MP_EQ(test, no_ttl.expire(std::numeric_limits<std::uint64_t>::max()), 0u);
        MP_CHECK(test, no_ttl.begin_submission(
                             submission(s, issued.job->wire_id, 1))
                         .disposition == SubmissionDisposition::reserved);
    }

    {
        Nonce8Allocator allocator(0, 1);
        JobRegistryConfig config;
        config.max_history = 8;
        JobRegistry registry(allocator, config);
        const auto s1 = open_worker(registry, "alice");
        const auto tmpl = make_template("t", 100, 0x11);
        const auto j1 = issue_job(registry, s1, tmpl);
        MP_CHECK(test, j1.status == IssueStatus::issued);
        MP_CHECK(test, registry.end_session(s1));
        MP_CHECK(test, !registry.end_session(s1));
        MP_CHECK(test, j1.job && j1.job->state == JobState::session_closed);
        MP_CHECK(test, registry.active_job(s1) == nullptr);
        MP_CHECK(test, registry.begin_submission(
                             submission(s1, j1.job->wire_id, 100))
                         .disposition == SubmissionDisposition::stale_session_closed);
        const auto inactive = issue_job(registry, s1, tmpl);
        MP_CHECK(test, inactive.status == IssueStatus::session_inactive);
        MP_EQ(test, allocator.allocated(), 1u);
        const auto opened2 = registry.open_session("alice");
        MP_CHECK(test, opened2.status == SessionOpenStatus::opened);
        MP_CHECK(test, opened2.session.value > s1.value);
        const auto j2 = issue_job(registry, opened2.session, tmpl);
        MP_CHECK(test, j2.status == IssueStatus::issued);
        MP_CHECK(test, j1.job && j2.job && j1.job->nonce8 != j2.job->nonce8);
        MP_CHECK(test, j1.job && j2.job && j1.job->wire_id != j2.job->wire_id);
        MP_CHECK(test, registry.begin_submission(
                             submission(opened2.session, j2.job->wire_id, 100))
                         .disposition == SubmissionDisposition::reserved);
        MP_CHECK(test, registry.begin_submission(
                             submission(s1, j1.job->wire_id, 100))
                         .disposition == SubmissionDisposition::stale_session_closed);
        MP_CHECK(test, registry.end_session(opened2.session));
        const auto opened3 = registry.open_session("alice");
        MP_CHECK(test, opened3.status == SessionOpenStatus::opened);
        MP_CHECK(test, opened3.session.value > opened2.session.value);
    }

    {
        Nonce8Allocator allocator(0, 1);
        JobRegistryConfig config;
        config.max_history = 8;
        config.max_replay_entries_per_job = 3;
        JobRegistry registry(allocator, config);
        const auto s1 = open_worker(registry, "alice");
        const auto tmpl = make_template("t", 100, 0x11);
        const auto issued = issue_job(registry, s1, tmpl);
        MP_CHECK(test, issued.status == IssueStatus::issued);
        MP_CHECK(test, issued.job != nullptr);
        if (!issued.job) return test.finish();
        const auto& wire = issued.job->wire_id;
        const auto gen = issued.generation;
        const auto p1 = submission(s1, wire, 100, 1, 0);
        const auto p2 = submission(s1, wire, 100, 2, 0);
        const auto p3 = submission(s1, wire, 100, 3, 0);
        const auto p4 = submission(s1, wire, 100, 4, 0);

        const auto first = registry.begin_submission(p1);
        MP_CHECK(test, first.disposition == SubmissionDisposition::reserved);
        MP_CHECK(test, first.job == issued.job);
        MP_CHECK(test, issued.job->state == JobState::active);
        MP_EQ(test, registry.replay_entries(s1), 1u);
        MP_CHECK(test, registry.settle_submission(s1, gen, p1,
                                                  SubmissionVerdict::accepted) ==
                             SettleStatus::recorded);
        MP_CHECK(test, registry.settle_submission(s1, gen, p1,
                                                  SubmissionVerdict::rejected) ==
                             SettleStatus::already_settled);
        MP_CHECK(test, registry.begin_submission(p1).disposition ==
                             SubmissionDisposition::duplicate);
        MP_EQ(test, registry.replay_entries(s1), 1u);

        const auto second = registry.begin_submission(p2);
        MP_CHECK(test, second.disposition == SubmissionDisposition::reserved);
        MP_CHECK(test, registry.begin_submission(p2).disposition ==
                             SubmissionDisposition::duplicate);
        MP_CHECK(test, registry.settle_submission(s1, gen, p2,
                                                  SubmissionVerdict::rejected) ==
                             SettleStatus::recorded);
        MP_EQ(test, registry.replay_entries(s1), 2u);

        const auto third = registry.begin_submission(p3);
        MP_CHECK(test, third.disposition == SubmissionDisposition::reserved);
        MP_CHECK(test, registry.settle_submission(s1, gen, p3,
                                                  SubmissionVerdict::accepted) ==
                             SettleStatus::recorded);
        MP_EQ(test, registry.replay_entries(s1), 3u);
        MP_CHECK(test, registry.begin_submission(p1).disposition ==
                             SubmissionDisposition::duplicate);
        MP_EQ(test, registry.replay_entries(s1), 3u);

        const auto saturated = registry.begin_submission(p4);
        MP_CHECK(test, saturated.disposition ==
                             SubmissionDisposition::stale_replay_saturated);
        MP_CHECK(test, issued.job->state == JobState::replay_saturated);
        MP_CHECK(test, registry.active_job(s1) == nullptr);
        MP_EQ(test, registry.active_sessions(), 1u);
        MP_EQ(test, registry.replay_entries(s1), 0u);
        MP_CHECK(test, registry.settle_submission(s1, gen, p1,
                                                  SubmissionVerdict::accepted) ==
                             SettleStatus::job_not_active);
        MP_CHECK(test, registry.begin_submission(p1).disposition ==
                             SubmissionDisposition::stale_replay_saturated);
        MP_CHECK(test, registry.begin_submission(p4).disposition ==
                             SubmissionDisposition::stale_replay_saturated);

        const auto reissued = issue_job(registry, s1, tmpl);
        MP_CHECK(test, reissued.status == IssueStatus::issued);
        MP_CHECK(test, reissued.job && reissued.job->nonce8 != issued.job->nonce8);
        MP_CHECK(test, reissued.job && reissued.job->wire_id != issued.job->wire_id);
        MP_CHECK(test, reissued.job && reissued.job->generation != issued.job->generation);
        MP_EQ(test, registry.replay_entries(s1), 0u);
        MP_CHECK(test, registry.begin_submission(
                             submission(s1, issued.job->wire_id, 100, 1, 0))
                         .disposition ==
                     SubmissionDisposition::stale_replay_saturated);
        const auto reused_proof_new_job =
            submission(s1, reissued.job->wire_id, 100, 1, 0);
        MP_CHECK(test, registry.begin_submission(reused_proof_new_job).disposition ==
                             SubmissionDisposition::reserved);
        MP_CHECK(test, registry.settle_submission(s1, reissued.generation,
                                                  reused_proof_new_job,
                                                  SubmissionVerdict::accepted) ==
                             SettleStatus::recorded);
    }

    {
        Nonce8Allocator allocator(0, 1);
        JobRegistryConfig config;
        config.max_history = 8;
        config.max_replay_entries_per_job = 2;
        JobRegistry registry(allocator, config);
        const auto a_session = open_worker(registry, "alice");
        const auto b_session = open_worker(registry, "bob");
        const auto tmpl = make_template("t", 100, 0x11);
        const auto a_job = issue_job(registry, a_session, tmpl);
        const auto b_job = issue_job(registry, b_session, tmpl);
        MP_CHECK(test, a_job.job && b_job.job);

        const auto a1 = submission(a_session, a_job.job->wire_id, 100, 1, 0);
        const auto a2 = submission(a_session, a_job.job->wire_id, 100, 2, 0);
        const auto a3 = submission(a_session, a_job.job->wire_id, 100, 3, 0);
        const auto b1 = submission(b_session, b_job.job->wire_id, 100, 1, 0);
        const auto b2 = submission(b_session, b_job.job->wire_id, 100, 2, 0);

        MP_CHECK(test, registry.begin_submission(a1).disposition ==
                             SubmissionDisposition::reserved);
        MP_CHECK(test, registry.settle_submission(a_session, a_job.generation, a1,
                                                  SubmissionVerdict::rejected) ==
                             SettleStatus::recorded);
        MP_CHECK(test, registry.begin_submission(a2).disposition ==
                             SubmissionDisposition::reserved);
        MP_CHECK(test, registry.settle_submission(a_session, a_job.generation, a2,
                                                  SubmissionVerdict::rejected) ==
                             SettleStatus::recorded);
        MP_EQ(test, registry.replay_entries(a_session), 2u);
        MP_CHECK(test, registry.begin_submission(a3).disposition ==
                             SubmissionDisposition::stale_replay_saturated);
        MP_CHECK(test, a_job.job->state == JobState::replay_saturated);
        MP_CHECK(test, registry.active_job(a_session) == nullptr);
        MP_CHECK(test, registry.begin_submission(a3).disposition ==
                             SubmissionDisposition::stale_replay_saturated);

        MP_CHECK(test, b_job.job->state == JobState::active);
        MP_CHECK(test, registry.active_job(b_session) == b_job.job);
        MP_CHECK(test, registry.begin_submission(b1).disposition ==
                             SubmissionDisposition::reserved);
        MP_CHECK(test, registry.settle_submission(b_session, b_job.generation, b1,
                                                  SubmissionVerdict::accepted) ==
                             SettleStatus::recorded);
        MP_CHECK(test, registry.begin_submission(b1).disposition ==
                             SubmissionDisposition::duplicate);
        MP_CHECK(test, registry.begin_submission(b2).disposition ==
                             SubmissionDisposition::reserved);
        MP_CHECK(test, registry.settle_submission(b_session, b_job.generation, b2,
                                                  SubmissionVerdict::accepted) ==
                             SettleStatus::recorded);
        MP_EQ(test, registry.replay_entries(b_session), 2u);
        MP_CHECK(test, registry.begin_submission(b1).disposition ==
                             SubmissionDisposition::duplicate);
        MP_CHECK(test, registry.begin_submission(b2).disposition ==
                             SubmissionDisposition::duplicate);

        const auto a_reissued = issue_job(registry, a_session, tmpl);
        MP_CHECK(test, a_reissued.status == IssueStatus::issued);
        MP_CHECK(test, registry.begin_submission(
                             submission(a_session, a_reissued.job->wire_id, 100, 1, 0))
                         .disposition == SubmissionDisposition::reserved);
    }

    {
        Nonce8Allocator allocator(0, 1);
        JobRegistryConfig config;
        config.max_history = 1;
        JobRegistry registry(allocator, config);
        const auto s1 = open_worker(registry, "alice");
        const auto a = issue_job(registry, s1, make_template("A", 100, 0x11));
        const auto b = issue_job(registry, s1, make_template("B", 100, 0x11));
        const auto c = issue_job(registry, s1, make_template("C", 100, 0x11));
        const auto d = issue_job(registry, s1, make_template("D", 100, 0x11));
        MP_CHECK(test, a.job && b.job && c.job && d.job);
        if (!a.job || !b.job || !c.job || !d.job) return test.finish();
        const auto id_a = std::stoull(a.job->wire_id.text);
        const auto id_b = std::stoull(b.job->wire_id.text);
        const auto id_c = std::stoull(c.job->wire_id.text);
        const auto id_d = std::stoull(d.job->wire_id.text);
        MP_CHECK(test, id_a < id_b && id_b < id_c && id_c < id_d);
        MP_CHECK(test, a.job->wire_id.numeric == false);
        MP_EQ(test, registry.history_size(), 1u);
        MP_CHECK(test, registry.find_job(a.generation) == nullptr);
        MP_CHECK(test, registry.find_job(b.generation) == nullptr);
        MP_CHECK(test, registry.find_job(c.generation) == c.job);

        MP_CHECK(test, registry.begin_submission(
                             submission(s1, a.job->wire_id, 100))
                         .disposition == SubmissionDisposition::unknown_job);
        MP_CHECK(test, registry.begin_submission(
                             submission(s1, b.job->wire_id, 100))
                         .disposition == SubmissionDisposition::unknown_job);
        MP_CHECK(test, registry.begin_submission(
                             submission(s1, c.job->wire_id, 100))
                         .disposition ==
                     SubmissionDisposition::stale_superseded_same_height);
        MP_CHECK(test, registry.begin_submission(
                             submission(s1, d.job->wire_id, 100))
                         .disposition == SubmissionDisposition::reserved);
        const auto e = issue_job(registry, s1, make_template("E", 100, 0x11));
        MP_CHECK(test, e.status == IssueStatus::issued);
        MP_CHECK(test, e.job && std::stoull(e.job->wire_id.text) > id_d);
        MP_CHECK(test, e.job && e.job->wire_id != a.job->wire_id);
        MP_CHECK(test, registry.begin_submission(
                             submission(s1, a.job->wire_id, 100))
                         .disposition == SubmissionDisposition::unknown_job);
        MP_CHECK(test, registry.begin_submission(
                             submission(s1, c.job->wire_id, 100))
                         .disposition == SubmissionDisposition::unknown_job);
        MP_CHECK(test, registry.begin_submission(
                             submission(s1, e.job->wire_id, 100))
                         .disposition == SubmissionDisposition::reserved);
    }

    {
        Nonce8Allocator allocator(0, 1);
        JobRegistryConfig config;
        config.max_history = 2;
        JobRegistry registry(allocator, config);
        std::vector<std::pair<const TemplateSnapshot*, bool>> events;
        registry.set_template_retention_observer(
            [&](const TemplateSnapshot* snapshot, bool retained) {
                events.emplace_back(snapshot, retained);
            });
        const auto session = open_worker(registry, "observer");
        const auto a = make_template("obs-a", 100, 0x11);
        const auto b = make_template("obs-b", 100, 0x11);
        const auto c = make_template("obs-c", 100, 0x11);
        const auto d = make_template("obs-d", 100, 0x11);
        MP_CHECK(test, issue_job(registry, session, a).status == IssueStatus::issued);
        MP_CHECK(test, issue_job(registry, session, b).status == IssueStatus::issued);
        MP_CHECK(test, issue_job(registry, session, c).status == IssueStatus::issued);
        MP_CHECK(test, issue_job(registry, session, d).status == IssueStatus::issued);
        const auto duplicate = issue_job(registry, session, d);
        MP_CHECK(test, duplicate.status == IssueStatus::duplicate_active);
        MP_CHECK(test, registry.evict_oldest_retired_job());
        MP_CHECK(test, events.size() == 6u);
        if (events.size() == 6u) {
            MP_CHECK(test, events[0].first == a.get() && events[0].second);
            MP_CHECK(test, events[1].first == b.get() && events[1].second);
            MP_CHECK(test, events[2].first == c.get() && events[2].second);
            MP_CHECK(test, events[3].first == a.get() && !events[3].second);
            MP_CHECK(test, events[4].first == d.get() && events[4].second);
            MP_CHECK(test, events[5].first == b.get() && !events[5].second);
        }
        const auto retained = registry.retained_templates();
        MP_EQ(test, retained.size(), 2u);
    }

    {
        Nonce8Allocator allocator(0, 1);
        JobRegistryConfig config;
        config.max_history = 3;
        config.max_sessions = 2;
        JobRegistry registry(allocator, config);
        const auto s1 = open_worker(registry, "a");
        const auto s2 = open_worker(registry, "b");
        MP_EQ(test, s1.value, 1u);
        MP_EQ(test, s2.value, 2u);
        const auto limited = registry.open_session("c");
        MP_CHECK(test, limited.status == SessionOpenStatus::session_limit);
        MP_EQ(test, limited.session.value, 0u);
        MP_EQ(test, registry.active_sessions(), 2u);
        MP_CHECK(test, registry.end_session(s1));
        MP_EQ(test, registry.active_sessions(), 1u);
        const auto s3 = registry.open_session("c");
        MP_CHECK(test, s3.status == SessionOpenStatus::opened);
        MP_CHECK(test, s3.session.value > s2.value);
        MP_EQ(test, registry.active_sessions(), 2u);
        MP_CHECK(test, issue_job(registry, s1, make_template("x", 1, 1)).status ==
                             IssueStatus::session_inactive);

        const auto tmpl = make_template("t", 100, 0x11);
        const auto first = issue_job(registry, s3.session, tmpl);
        const auto second = issue_job(registry, s2, tmpl);
        MP_CHECK(test, first.status == IssueStatus::issued);
        MP_CHECK(test, second.status == IssueStatus::issued);
        MP_EQ(test, registry.active_sessions(), 2u);
        for (int i = 1; i <= 6; ++i) {
            const auto step = issue_job(
                registry, s3.session,
                make_template("step" + std::to_string(i), 100, 0x11));
            MP_CHECK(test, step.status == IssueStatus::issued);
        }
        MP_EQ(test, registry.active_sessions(), 2u);
        MP_EQ(test, registry.history_size(), 3u);
        MP_CHECK(test, registry.retained_jobs() <= 5u);
        MP_CHECK(test, registry.find_job(first.generation) == nullptr);
        MP_CHECK(test, registry.begin_submission(
                             submission(s3.session, first.job->wire_id, 100))
                         .disposition == SubmissionDisposition::unknown_job);
    }

    {
        Nonce8Allocator allocator(7, std::numeric_limits<std::uint32_t>::max());
        JobRegistry registry(allocator);
        const auto s1 = open_worker(registry, "alice");
        const auto tmpl = make_template("t", 100, 0x11);
        const auto first = issue_job(registry, s1, tmpl);
        MP_CHECK(test, first.status == IssueStatus::issued);
        const auto exhausted =
            issue_job(registry, s1, make_template("other", 100, 0x11));
        MP_CHECK(test, exhausted.status == IssueStatus::nonce_exhausted);
        MP_CHECK(test, exhausted.job == nullptr);
        MP_CHECK(test, registry.active_job(s1) == first.job);
        MP_CHECK(test, first.job && first.job->state == JobState::active);
        MP_EQ(test, registry.retained_jobs(), 1u);
        MP_EQ(test, registry.history_size(), 0u);
        MP_EQ(test, allocator.allocated(), 1u);
    }

    {
        Nonce8Allocator allocator(0, 1);
        JobRegistry registry(allocator);
        const auto s1 = open_worker(registry, "alice");
        const auto tmpl = make_template("t", 100, 0x11);
        const auto issued = issue_job(registry, s1, tmpl);
        MP_CHECK(test, issued.status == IssueStatus::issued);
        const auto p = submission(s1, issued.job->wire_id, 100, 1, 0);
        MP_CHECK(test, registry.begin_submission(p).disposition ==
                             SubmissionDisposition::reserved);
        const auto replacement = issue_job(registry, s1,
                                           make_template("other", 100, 0x11));
        MP_CHECK(test, replacement.status == IssueStatus::issued);
        MP_CHECK(test, registry.settle_submission(s1, issued.generation, p,
                                                  SubmissionVerdict::accepted) ==
                             SettleStatus::job_not_active);
        MP_CHECK(test, registry.begin_submission(p).disposition ==
                             SubmissionDisposition::stale_superseded_same_height);
    }

    {
        bool threw = false;
        try {
            Nonce8Allocator allocator(0, 1);
            JobRegistryConfig config;
            config.max_history = 0;
            JobRegistry registry(allocator, config);
            (void)registry;
        } catch (const std::invalid_argument&) {
            threw = true;
        }
        MP_CHECK(test, threw);
        threw = false;
        try {
            Nonce8Allocator allocator(0, 1);
            JobRegistryConfig config;
            config.max_sessions = 0;
            JobRegistry registry(allocator, config);
            (void)registry;
        } catch (const std::invalid_argument&) {
            threw = true;
        }
        MP_CHECK(test, threw);
        threw = false;
        try {
            Nonce8Allocator allocator(0, 1);
            JobRegistryConfig config;
            config.max_replay_entries_per_job = 0;
            JobRegistry registry(allocator, config);
            (void)registry;
        } catch (const std::invalid_argument&) {
            threw = true;
        }
        MP_CHECK(test, threw);
    }

    test_timestamp_predecessor_credit(test, full_fixture);
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << error.what() << '\n';
        return 1;
    }
    return test.finish();
}
