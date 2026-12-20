// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Swap MicroPool contributors
#include "tst/micropool/block_template.hpp"
#include "tst/micropool/consensus/cuckaroo29s.hpp"
#include "tst/micropool/consensus/keccak.hpp"
#include "tst/micropool/jobs.hpp"
#include "oracle.hpp"
#include "test_support.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <fstream>
#include <iostream>
#include <map>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

using namespace tst::micropool;

namespace {

std::string trim(std::string text) {
    while (!text.empty() && (text.back() == '\r' || text.back() == '\n')) text.pop_back();
    return text;
}

Bytes hex_or_throw(std::string_view text) {
    if (text.size() % 2 != 0) throw std::runtime_error("odd hex fixture");
    Bytes out;
    out.reserve(text.size() / 2);
    auto digit = [](char c) -> unsigned {
        if (c >= '0' && c <= '9') return static_cast<unsigned>(c - '0');
        if (c >= 'a' && c <= 'f') return static_cast<unsigned>(c - 'a' + 10);
        if (c >= 'A' && c <= 'F') return static_cast<unsigned>(c - 'A' + 10);
        throw std::runtime_error("bad hex fixture");
    };
    for (std::size_t i = 0; i < text.size(); i += 2)
        out.push_back(static_cast<std::uint8_t>((digit(text[i]) << 4) | digit(text[i + 1])));
    return out;
}

std::string hex_string(std::span<const std::uint8_t> bytes) {
    constexpr char digits[] = "0123456789abcdef";
    std::string out;
    out.reserve(bytes.size() * 2);
    for (auto b : bytes) {
        out.push_back(digits[b >> 4]);
        out.push_back(digits[b & 15]);
    }
    return out;
}

struct TextFixture {
    Bytes hashing_blob;
    std::uint32_t nonce = 0;
    ProofEdges proof{};
    std::string difficulty_text;
    UInt128 difficulty{};
    Bytes pow_hash;
    Bytes serialized_header;
    Bytes miner_tx_hash;
};

TextFixture load_text_fixture(const char* path) {
    std::ifstream input(path);
    if (!input) throw std::runtime_error(std::string("cannot open fixture ") + path);
    std::vector<std::string> lines;
    std::string line;
    while (std::getline(input, line)) lines.push_back(trim(std::move(line)));
    if (lines.size() != 7) throw std::runtime_error("bad fixture line count");
    TextFixture fixture;
    fixture.hashing_blob = hex_or_throw(lines[0]);
    fixture.nonce = static_cast<std::uint32_t>(std::stoul(lines[1]));
    std::size_t index = 0;
    std::size_t start = 0;
    while (start <= lines[2].size()) {
        const auto comma = lines[2].find(',', start);
        const auto value = lines[2].substr(
            start, comma == std::string::npos ? std::string::npos : comma - start);
        if (index >= fixture.proof.size()) throw std::runtime_error("too many fixture edges");
        fixture.proof[index++] = static_cast<std::uint32_t>(std::stoul(value));
        if (comma == std::string::npos) break;
        start = comma + 1;
    }
    if (index != fixture.proof.size()) throw std::runtime_error("bad fixture proof size");
    fixture.difficulty_text = lines[3];
    const auto parsed_difficulty = parse_uint128_decimal(lines[3]);
    if (!parsed_difficulty) throw std::runtime_error("bad fixture difficulty");
    fixture.difficulty = parsed_difficulty.value;
    fixture.pow_hash = hex_or_throw(lines[4]);
    fixture.serialized_header = hex_or_throw(lines[5]);
    fixture.miner_tx_hash = hex_or_throw(lines[6]);
    return fixture;
}

Bytes load_block_fixture(const char* path) {
    std::ifstream input(path);
    if (!input) throw std::runtime_error(std::string("cannot open block fixture ") + path);
    std::string text;
    std::getline(input, text);
    return hex_or_throw(trim(std::move(text)));
}

std::uint64_t load_le(std::span<const std::uint8_t> bytes) {
    std::uint64_t value = 0;
    for (std::size_t i = 0; i < bytes.size(); ++i)
        value |= static_cast<std::uint64_t>(bytes[i]) << (8 * i);
    return value;
}

Hash32 to_hash32(const Bytes& bytes) {
    Hash32 out{};
    if (bytes.size() != out.size()) throw std::runtime_error("bad fixture hash size");
    std::copy(bytes.begin(), bytes.end(), out.begin());
    return out;
}

TemplateMetadata metadata_for(const ParsedBlockTemplate& parsed, const UInt128& difficulty) {
    TemplateMetadata metadata;
    metadata.height = parsed.coinbase_height;
    metadata.previous_hash = parsed.header.previous_hash;
    metadata.network_difficulty = difficulty;
    return metadata;
}

Bytes hashing_blob_for(const ParsedBlockTemplate& parsed, std::uint64_t nonce8) {
    tst::c29s::Header header{};
    header.major = parsed.header.major_version;
    header.minor = parsed.header.minor_version;
    header.timestamp = parsed.header.timestamp;
    header.previous = parsed.header.previous_hash;
    header.nonce8 = nonce8;
    return tst::c29s::hashing_blob(header, parsed.transaction_tree_root,
                                   parsed.transaction_count());
}

const std::map<std::uint64_t, std::string>& expected_block_hashes() {
    static const std::map<std::uint64_t, std::string> values = {
        {16276122, "20e4418abdcfe8fbd23f161fda472625ad9e060b5a51cdf7885480e1a59ddd0e"},
        {16276123, "a44b70e207837a733f6519804460736c73d951066972dbe6ce66b7cd1c4808ba"},
        {16276124, "3fd0d1c3a9ba1500667faea25a6f1a23bb456df6a4c1c52f699737179b4ea3cb"},
    };
    return values;
}

void test_positive_block(mp_test::Runner& test, const char* txt_path, const char* block_path) {
    const auto fixture = load_text_fixture(txt_path);
    const auto block = load_block_fixture(block_path);

    const auto parse_result = parse_block_template(block);
    MP_CHECK(test, bool(parse_result));
    if (!parse_result) {
        std::cerr << "parse failure: " << describe(parse_result.error) << '\n';
        return;
    }
    const auto& parsed = parse_result.value;
    MP_EQ(test, parsed.original_blob, block);
    MP_EQ(test, parsed.hashing_blob, fixture.hashing_blob);
    MP_EQ(test, parsed.header.search_nonce, fixture.nonce);
    MP_CHECK(test, parsed.header.proof == fixture.proof);
    MP_EQ(test, parsed.header.major_version, 11u);
    MP_EQ(test, parsed.header.minor_version, 11u);
    MP_CHECK(test, parsed.header.nonce8 ==
                       load_le(std::span(fixture.hashing_blob).subspan(75, 8)));
    MP_CHECK(test, parsed.tx_hashes.empty());
    MP_EQ(test, parsed.transaction_count(), 1u);
    MP_CHECK(test, parsed.miner_tx_hash == to_hash32(fixture.miner_tx_hash));
    MP_CHECK(test, parsed.transaction_tree_root == parsed.miner_tx_hash);
    MP_EQ(test, parsed.body.size(), block.size() - fixture.serialized_header.size());

    // Hashing blob consistency against the official oracle and metadata.
    const tst::c29s::Header header{
        parsed.header.major_version, parsed.header.minor_version,
        parsed.header.timestamp, parsed.header.previous_hash, parsed.header.nonce8};
    MP_CHECK(test, oracle::hashing_blob(header, parsed.transaction_tree_root,
                                        parsed.transaction_count()) == fixture.hashing_blob);
    MP_CHECK(test, consensus::keccak256(block) == oracle::keccak256(block));
    const std::array<Hash32, 1> single{parsed.miner_tx_hash};
    MP_CHECK(test, consensus::tree_hash(single) == oracle::tree_hash(single));

    const auto metadata = metadata_for(parsed, fixture.difficulty);
    const auto binding = bind_template_consistency(parsed, fixture.hashing_blob, metadata);
    MP_CHECK(test, bool(binding));
    if (binding) {
        MP_EQ(test, binding.value.hashing_blob, fixture.hashing_blob);
        MP_EQ(test, binding.value.pre_pow_prefix.size(), 75u);
        MP_CHECK(test, binding.value.pre_pow_prefix ==
                           Bytes(fixture.hashing_blob.begin(), fixture.hashing_blob.end() - 8));
    }

    const auto template_id = "mainnet-" + std::to_string(parsed.coinbase_height);
    const auto admitted =
        admit_block_template(template_id, block, fixture.hashing_blob, metadata);
    MP_CHECK(test, bool(admitted));
    if (admitted) {
        const auto& snapshot = *admitted.snapshot;
        MP_EQ_STRING(test, snapshot.template_id(), template_id);
        MP_EQ(test, snapshot.height(), parsed.coinbase_height);
        MP_CHECK(test, snapshot.previous_hash() == parsed.header.previous_hash);
        MP_CHECK(test, snapshot.network_difficulty() == fixture.difficulty);
        MP_CHECK(test, snapshot.pre_pow_prefix() == binding.value.pre_pow_prefix);
        MP_CHECK(test, snapshot.has_full_template());
        MP_CHECK(test, snapshot.full_template() != nullptr);
        if (snapshot.full_template() != nullptr) {
            MP_EQ(test, snapshot.full_template()->original_blob, block);
            MP_EQ(test, snapshot.full_template()->hashing_blob, fixture.hashing_blob);
            MP_CHECK(test, snapshot.full_template()->miner_tx_hash == parsed.miner_tx_hash);
            MP_CHECK(test, snapshot.full_template()->transaction_tree_root ==
                               parsed.transaction_tree_root);
        }
    }

    // Genuine defensive copying: mutate all admission inputs after admission.
    {
        auto mutable_block = block;
        auto mutable_hashing = fixture.hashing_blob;
        auto mutable_metadata = metadata;
        const auto source = admit_block_template("alias-test", mutable_block, mutable_hashing,
                                                 mutable_metadata);
        MP_CHECK(test, bool(source));
        std::fill(mutable_block.begin(), mutable_block.end(), 0xaa);
        std::fill(mutable_hashing.begin(), mutable_hashing.end(), 0x55);
        mutable_metadata.height = 999;
        mutable_metadata.previous_hash.fill(0x99);
        mutable_metadata.network_difficulty = UInt128::from_u64(1);
        if (source) {
            MP_EQ(test, source.snapshot->full_template()->original_blob, block);
            MP_EQ(test, source.snapshot->full_template()->hashing_blob, fixture.hashing_blob);
            MP_CHECK(test, source.snapshot->pre_pow_prefix() == binding.value.pre_pow_prefix);
            MP_EQ(test, source.snapshot->height(), parsed.coinbase_height);
            MP_CHECK(test, source.snapshot->network_difficulty() == fixture.difficulty);
        }
    }

    // Defensive copying of a manually built full-template Spec.
    {
        TemplateSnapshot::Spec spec;
        spec.template_id = "spec-copy";
        spec.height = parsed.coinbase_height;
        spec.previous_hash = parsed.header.previous_hash;
        spec.network_difficulty = fixture.difficulty;
        spec.pre_pow_prefix = binding.value.pre_pow_prefix;
        spec.full_template = parsed;
        auto* retained = spec.full_template->original_blob.data();
        const Bytes original_blob = spec.full_template->original_blob;
        const auto frozen = TemplateSnapshot::freeze(spec);
        MP_CHECK(test, frozen->has_full_template());
        MP_CHECK(test, frozen->full_template() != nullptr &&
                           frozen->full_template()->original_blob.data() != retained);
        spec.full_template->original_blob[0] ^= 0xff;
        *retained ^= 0x01;
        spec.full_template->hashing_blob.assign(spec.full_template->hashing_blob.size(), 0);
        spec.height = 0;
        spec.network_difficulty = UInt128{};
        MP_EQ(test, frozen->full_template()->original_blob, original_blob);
        MP_EQ(test, frozen->full_template()->hashing_blob, fixture.hashing_blob);
        MP_EQ(test, frozen->height(), parsed.coinbase_height);
        MP_CHECK(test, frozen->network_difficulty() == fixture.difficulty);
    }

    // Exact full block reconstruction from the parsed template.
    const auto built = build_block_candidate(parsed, parsed.header.nonce8, fixture.nonce,
                                             parsed.header.proof, fixture.hashing_blob);
    MP_CHECK(test, bool(built));
    if (built) {
        MP_EQ(test, built.value.serialized_block, block);
        MP_EQ(test, built.value.hashing_blob, fixture.hashing_blob);
        MP_EQ_STRING(test, hex_string(built.value.pow_hash), hex_string(fixture.pow_hash));
        MP_EQ(test, built.value.cycle_digest, tst::c29s::cycle_hash(parsed.header.proof));
        const auto& expected = expected_block_hashes();
        const auto found = expected.find(parsed.coinbase_height);
        MP_CHECK(test, found != expected.end());
        if (found != expected.end())
            MP_EQ_STRING(test, hex_string(built.value.block_hash), found->second);
    }

    // Changed assigned nonce8 must only change the header/hash, never the body.
    const std::uint64_t alternate_nonce8 = parsed.header.nonce8 ^ 0x0102030405060708ULL;
    const auto alternate_hashing = hashing_blob_for(parsed, alternate_nonce8);
    const auto alternate = build_block_candidate(parsed, alternate_nonce8, fixture.nonce,
                                                 parsed.header.proof, alternate_hashing);
    MP_CHECK(test, bool(alternate));
    if (alternate) {
        MP_CHECK(test, alternate.value.serialized_block != block);
        MP_EQ(test, alternate.value.hashing_blob, alternate_hashing);
        const auto header_bytes = fixture.serialized_header.size();
        MP_CHECK(test, Bytes(alternate.value.serialized_block.begin() +
                                 static_cast<std::ptrdiff_t>(header_bytes),
                             alternate.value.serialized_block.end()) == parsed.body);
        MP_EQ_STRING(test, hex_string(alternate.value.pow_hash), hex_string(fixture.pow_hash));
        if (built) MP_CHECK(test, alternate.value.block_hash != built.value.block_hash);
    }
    const auto nonce_mismatch = build_block_candidate(parsed, alternate_nonce8, fixture.nonce,
                                                      parsed.header.proof,
                                                      fixture.hashing_blob);
    MP_CHECK(test, !nonce_mismatch);
    MP_EQ(test, nonce_mismatch.error, TemplateError::pre_pow_mismatch);
    auto bad_proof = parsed.header.proof;
    bad_proof[0] = swap_edge_mask + 1;
    const auto bad_proof_result = build_block_candidate(parsed, parsed.header.nonce8,
                                                        fixture.nonce, bad_proof,
                                                        fixture.hashing_blob);
    MP_CHECK(test, !bad_proof_result);
    MP_EQ(test, bad_proof_result.error, TemplateError::invalid_proof_encoding);
}

void test_tree_hash_and_keccak(mp_test::Runner& test) {
    for (std::size_t length : {0u, 1u, 3u, 32u, 135u, 136u, 137u, 271u, 272u}) {
        Bytes data(length);
        for (std::size_t i = 0; i < length; ++i)
            data[i] = static_cast<std::uint8_t>((i * 37 + 11) & 0xff);
        MP_CHECK(test, consensus::keccak256(data) == oracle::keccak256(data));
    }
    for (std::size_t count = 1; count <= 65; ++count) {
        std::vector<Hash32> hashes(count);
        for (std::size_t i = 0; i < count; ++i)
            for (std::size_t j = 0; j < 32; ++j)
                hashes[i][j] = static_cast<std::uint8_t>((i * 53 + j * 17 + 5) & 0xff);
        MP_CHECK(test, consensus::tree_hash(hashes) == oracle::tree_hash(hashes));
    }
}

void test_parser_negatives(mp_test::Runner& test, const char* txt_path,
                           const char* block_path) {
    const auto fixture = load_text_fixture(txt_path);
    const auto block = load_block_fixture(block_path);
    const auto expect_error = [&](const Bytes& input, TemplateError expected,
                                  const char* label) {
        const auto checked = parse_block_template(input);
        MP_CHECK(test, !checked);
        if (checked.error != expected)
            std::cerr << label << ": got " << describe(checked.error) << " expected "
                      << describe(expected) << '\n';
        MP_EQ(test, checked.error, expected);
    };

    expect_error({}, TemplateError::input_empty, "empty");
    expect_error(Bytes(max_block_template_bytes + 1, 0), TemplateError::input_too_large,
                 "oversized");
    const std::vector<std::size_t> cut_lengths = {
        std::size_t{1}, std::size_t{2}, std::size_t{5}, std::size_t{38},
        std::size_t{42}, std::size_t{46}, std::size_t{50}, std::size_t{178},
        std::size_t{179}, std::size_t{180}, std::size_t{200},
        block.size() - 2, block.size() - 1};
    for (const std::size_t length : cut_lengths) {
        const auto checked = parse_block_template(
            std::span<const std::uint8_t>(block.data(), length));
        MP_CHECK(test, !checked);
    }
    {
        auto mutated = block;
        mutated.push_back(0);
        expect_error(mutated, TemplateError::trailing_data, "trailing");
    }
    {
        auto mutated = block;
        mutated[0] = 9;
        expect_error(mutated, TemplateError::unsupported_version, "version-9");
    }
    {
        auto mutated = block;
        mutated[0] = 12;
        expect_error(mutated, TemplateError::unsupported_version, "version-12");
    }
    {
        auto mutated = block;
        mutated[0] = 10;
        mutated.erase(mutated.begin() + 39, mutated.begin() + 47);
        expect_error(mutated, TemplateError::unsupported_template_version, "version-10");
    }
    expect_error(Bytes{0x8b, 0x00}, TemplateError::varint_noncanonical, "noncanonical-major");
    expect_error(Bytes{0x0b, 0x0b, 0x80, 0x00}, TemplateError::varint_noncanonical,
                 "noncanonical-timestamp");
    expect_error(Bytes{0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff},
                 TemplateError::varint_overflow, "overflow-major");

    {
        auto mutated = block;
        mutated[179] = 3;
        expect_error(mutated, TemplateError::unsupported_transaction_version, "tx-version-3");
    }
    {
        auto mutated = block;
        mutated[179] = 0;
        expect_error(mutated, TemplateError::unsupported_transaction_version, "tx-version-0");
    }
    {
        auto mutated = block;
        mutated[264] = 1;
        expect_error(mutated, TemplateError::unsupported_transaction_layout, "rct-type");
    }
    {
        auto mutated = block;
        mutated[185] = 0x42;
        expect_error(mutated, TemplateError::malformed_transaction, "input-tag");
    }
    {
        auto mutated = block;
        mutated[197] = 0x07;
        expect_error(mutated, TemplateError::malformed_transaction, "output-tag");
    }
    {
        auto mutated = block;
        mutated[230] = 0x7f;
        expect_error(mutated, TemplateError::truncated, "extra-length");
    }
    {
        auto mutated = block;
        mutated[265] = 1;
        expect_error(mutated, TemplateError::truncated, "tx-hash-missing-bytes");
    }
    {
        Bytes mutated(block.begin(), block.end() - 1);
        mutated.insert(mutated.end(), {0x81, 0x80, 0x04});
        expect_error(mutated, TemplateError::transaction_count_exceeded, "tx-hash-count");
    }
    {
        Bytes mutated(block.begin(), block.begin() + 179);
        mutated.insert(mutated.end(), {0x02, 0x00, 0x81, 0x80, 0x04});
        expect_error(mutated, TemplateError::malformed_coinbase, "vin-count-bound");
    }
    {
        Bytes mutated(block.begin(), block.begin() + 179);
        for (int i = 0; i < 10; ++i) mutated.push_back(0xff);
        expect_error(mutated, TemplateError::varint_overflow, "tx-version-overflow");
    }
    {
        Bytes mutated(block.begin(), block.begin() + 179);
        mutated.insert(mutated.end(), {0x82, 0x00});
        expect_error(mutated, TemplateError::varint_noncanonical, "tx-version-noncanonical");
    }

    const auto parsed = parse_block_template(block);
    MP_CHECK(test, bool(parsed));
    if (!parsed) return;
    const auto metadata = metadata_for(parsed.value, fixture.difficulty);
    {
        auto bad_hash = fixture.hashing_blob;
        bad_hash[40] ^= 1;
        MP_EQ(test, bind_template_consistency(parsed.value, bad_hash, metadata).error,
              TemplateError::hashing_blob_mismatch);
    }
    {
        auto short_hash = fixture.hashing_blob;
        short_hash.pop_back();
        MP_EQ(test, bind_template_consistency(parsed.value, short_hash, metadata).error,
              TemplateError::hashing_blob_mismatch);
    }
    MP_EQ(test, bind_template_consistency(parsed.value, {}, metadata).error,
          TemplateError::hashing_blob_mismatch);
    {
        auto bad = metadata;
        bad.height += 1;
        MP_EQ(test, bind_template_consistency(parsed.value, fixture.hashing_blob, bad).error,
              TemplateError::metadata_height_mismatch);
    }
    {
        auto bad = metadata;
        bad.previous_hash[0] ^= 1;
        MP_EQ(test, bind_template_consistency(parsed.value, fixture.hashing_blob, bad).error,
              TemplateError::metadata_previous_hash_mismatch);
    }
    {
        auto bad = metadata;
        bad.network_difficulty = UInt128{};
        MP_EQ(test, bind_template_consistency(parsed.value, fixture.hashing_blob, bad).error,
              TemplateError::zero_network_difficulty);
    }

    // Synthetic extra transaction-hash-list member (not a retained daemon
    // multi-transaction fixture): validates parsing and tree construction only.
    {
        Bytes synthetic(block.begin(), block.end() - 1);
        synthetic.push_back(0x01);
        Hash32 extra_hash{};
        for (std::size_t i = 0; i < extra_hash.size(); ++i)
            extra_hash[i] = static_cast<std::uint8_t>(i * 9 + 1);
        synthetic.insert(synthetic.end(), extra_hash.begin(), extra_hash.end());
        const auto synthetic_parsed = parse_block_template(synthetic);
        MP_CHECK(test, bool(synthetic_parsed));
        if (synthetic_parsed) {
            const auto& value = synthetic_parsed.value;
            MP_EQ(test, value.tx_hashes.size(), 1u);
            MP_EQ(test, value.transaction_count(), 2u);
            MP_EQ(test, value.tx_hashes[0], extra_hash);
            const std::array<Hash32, 2> tree_input{value.miner_tx_hash, extra_hash};
            MP_CHECK(test, value.transaction_tree_root == consensus::tree_hash(tree_input));
            MP_CHECK(test, value.transaction_tree_root == oracle::tree_hash(tree_input));
            const auto new_hashing = hashing_blob_for(value, value.header.nonce8);
            MP_CHECK(test, new_hashing != fixture.hashing_blob);
            MP_EQ(test, oracle::hashing_blob(
                            tst::c29s::Header{value.header.major_version,
                                              value.header.minor_version,
                                              value.header.timestamp,
                                              value.header.previous_hash,
                                              value.header.nonce8},
                            value.transaction_tree_root, 2),
                  new_hashing);
            MP_EQ(test, bind_template_consistency(value, fixture.hashing_blob, metadata).error,
                  TemplateError::hashing_blob_mismatch);
            const auto rebind = bind_template_consistency(value, new_hashing, metadata);
            MP_CHECK(test, bool(rebind));
            if (rebind) MP_EQ(test, rebind.value.pre_pow_prefix.size(), 75u);
            const auto built = build_block_candidate(value, value.header.nonce8,
                                                     fixture.nonce, value.header.proof,
                                                     new_hashing);
            MP_CHECK(test, bool(built));
            if (built) MP_EQ(test, built.value.serialized_block, synthetic);
        }
    }

    const auto admitted = admit_block_template("valid", block, fixture.hashing_blob, metadata);
    MP_CHECK(test, bool(admitted));
    MP_EQ(test, admit_block_template("", block, fixture.hashing_blob, metadata).error,
          TemplateError::invalid_template_id);
    MP_EQ(test, admit_block_template("bad\nid", block, fixture.hashing_blob, metadata).error,
          TemplateError::invalid_template_id);
    {
        auto bad_hash = fixture.hashing_blob;
        bad_hash[0] ^= 1;
        MP_EQ(test, admit_block_template("bad", block, bad_hash, metadata).error,
              TemplateError::hashing_blob_mismatch);
    }
}

} // namespace

int main(int argc, char** argv) {
    mp_test::Runner test("mp-block-template-tests");
    try {
        if (argc < 3 || (argc - 1) % 2 != 0) {
            throw std::invalid_argument("expected fixture/block path pairs");
        }
        for (int i = 1; i + 1 < argc; i += 2)
            test_positive_block(test, argv[i], argv[i + 1]);
        test_tree_hash_and_keccak(test);
        test_parser_negatives(test, argv[1], argv[2]);
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << error.what() << '\n';
        return 1;
    }
    return test.finish();
}
