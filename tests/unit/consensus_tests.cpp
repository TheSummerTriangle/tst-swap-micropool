// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Swap MicroPool contributors
#include "tst/micropool/consensus/cuckaroo29s.hpp"
#include "tst/micropool/consensus/keccak.hpp"
#include "tst/micropool/integer.hpp"
#include "tst/micropool/protocol.hpp"
#include "oracle.hpp"
#include "test_support.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <fstream>
#include <iostream>
#include <numeric>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

using namespace tst::micropool;
using namespace tst::c29s;

namespace {

struct Fixture {
    std::string hashing_hex;
    Bytes hashing_blob;
    std::uint32_t nonce = 0;
    Proof proof{};
    std::string difficulty_text;
    Difficulty difficulty{};
    Hash expected_pow{};
    Bytes serialized_header;
    Hash miner_tx_hash{};
};

Fixture load_fixture(const char* path) {
    std::ifstream input(path);
    if (!input) throw std::runtime_error(std::string("cannot open fixture ") + path);
    std::vector<std::string> lines;
    std::string line;
    while (std::getline(input, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        lines.push_back(line);
    }
    if (lines.size() != 7) throw std::runtime_error("mainnet fixture must have seven lines");
    Fixture fixture;
    fixture.hashing_hex = lines[0];
    fixture.hashing_blob = parse_hex(lines[0]);
    fixture.nonce = parse_u32(lines[1]);
    const auto edges = parse_proof(lines[2]);
    if (edges.size() != 32) throw std::runtime_error("fixture must contain 32 edges");
    std::copy(edges.begin(), edges.end(), fixture.proof.begin());
    fixture.difficulty_text = lines[3];
    fixture.difficulty = parse_difficulty(lines[3]);
    const auto pow_bytes = parse_hex(lines[4]);
    if (pow_bytes.size() != 32) throw std::runtime_error("bad fixture pow hash");
    std::copy(pow_bytes.begin(), pow_bytes.end(), fixture.expected_pow.begin());
    fixture.serialized_header = parse_hex(lines[5]);
    const auto tx_hash = parse_hex(lines[6]);
    if (tx_hash.size() != 32) throw std::runtime_error("bad fixture tx hash");
    std::copy(tx_hash.begin(), tx_hash.end(), fixture.miner_tx_hash.begin());
    return fixture;
}

Difficulty to_difficulty(const UInt128& value) {
    Difficulty out{};
    for (std::size_t i = 0; i < 4; ++i) out.words[i] = value.words[i];
    return out;
}

std::string to_hex(std::span<const std::uint8_t> bytes) {
    constexpr char digits[] = "0123456789abcdef";
    std::string out;
    out.reserve(bytes.size() * 2);
    for (const auto byte : bytes) {
        out.push_back(digits[byte >> 4]);
        out.push_back(digits[byte & 15]);
    }
    return out;
}

Error translated(int code) {
    switch (code) {
    case 0: return Error::ok;
    case 2: return Error::edge_range;
    case 3: return Error::edge_order;
    case 4: return Error::endpoints;
    case 5: return Error::branch;
    case 6: return Error::dead_end;
    case 7: return Error::short_cycle;
    default: throw std::runtime_error("unexpected oracle result");
    }
}

void test_primitives(mp_test::Runner& test) {
    MP_EQ_STRING(test, hex(blake2b256({})),
                 "0e5751c026e543b2e8ab2eb06099daa1d1e5df47778f7787faab45cdf12fe3a8");
    const auto abc = parse_hex("616263");
    MP_EQ_STRING(test, hex(blake2b256(abc)),
                 "bddd813c634239723171ef3fee98579b94964e3bb1cb3e427262c8c068d52319");

    Proof ascending{};
    std::iota(ascending.begin(), ascending.end(), 0u);
    bool rejects = false;
    try {
        (void)derive_keys(Bytes(252), 0);
    } catch (const std::invalid_argument&) {
        rejects = true;
    }
    MP_CHECK(test, rejects);
    MP_CHECK(test, verify(Bytes(252), 0, ascending).error == Error::header_length);

    for (std::size_t size : {0u, 1u, 75u, 83u, 251u}) {
        Bytes pre_pow(size);
        for (std::size_t i = 0; i < size; ++i)
            pre_pow[i] = static_cast<std::uint8_t>(i * 7 + 3);
        for (std::uint32_t nonce : {0u, 1u, 0x01020304u, 0xffffffffu}) {
            const auto keys = derive_keys(pre_pow, nonce);
            MP_CHECK(test, keys == oracle::keys(pre_pow, nonce));
            for (std::uint32_t edge : {0u, 1u, 62u, 63u, 64u, 65u, 127u, 128u, edge_mask})
                MP_CHECK(test, sipblock(keys, edge) == oracle::edge(keys, edge));
            Hash oracle_digest{};
            auto status = oracle::verify(pre_pow, nonce, ascending, oracle_digest);
            MP_CHECK(test, verify(pre_pow, nonce, ascending).error == translated(status));
            auto duplicate = ascending;
            duplicate[1] = duplicate[0];
            status = oracle::verify(pre_pow, nonce, duplicate, oracle_digest);
            MP_CHECK(test, verify(pre_pow, nonce, duplicate).error == translated(status));
            MP_EQ(test, verify(pre_pow, nonce, duplicate).error, Error::edge_order);
            auto reversed = ascending;
            std::reverse(reversed.begin(), reversed.end());
            status = oracle::verify(pre_pow, nonce, reversed, oracle_digest);
            MP_CHECK(test, verify(pre_pow, nonce, reversed).error == translated(status));
            MP_EQ(test, verify(pre_pow, nonce, reversed).error, Error::edge_order);
            auto range = ascending;
            range[31] = edge_mask + 1;
            status = oracle::verify(pre_pow, nonce, range, oracle_digest);
            MP_CHECK(test, verify(pre_pow, nonce, range).error == translated(status));
            MP_EQ(test, verify(pre_pow, nonce, range).error, Error::edge_range);
        }
    }

    for (std::size_t size : {0u, 1u, 31u, 33u, 42u})
        MP_CHECK(test, verify({}, 0, std::vector<std::uint32_t>(size)).error ==
                              Error::proof_size);

    Proof packed_input{};
    for (unsigned i = 0; i < 32; ++i) packed_input[i] = i * 1234567;
    packed_input[31] = edge_mask;
    MP_CHECK(test, unpack_proof(pack_proof(packed_input)) == packed_input);
    MP_CHECK(test, decode_proof(encode_proof(packed_input)) == packed_input);
    packed_input.fill(edge_mask);
    const auto all_bits = pack_proof(packed_input);
    MP_CHECK(test, std::all_of(all_bits.begin(), all_bits.end(),
                               [](auto b) { return b == 255; }));
    packed_input.fill(0);
    packed_input[0] = 1;
    packed_input[1] = 1;
    const auto packed = pack_proof(packed_input);
    MP_CHECK(test, packed[0] == 1 && packed[3] == 32);
    MP_CHECK(test, encode_proof(packed_input)[4] == 1);

    Header header{};
    Hash root{};
    for (unsigned i = 0; i < 32; ++i) {
        header.previous[i] = static_cast<std::uint8_t>(i);
        root[i] = static_cast<std::uint8_t>(255 - i);
    }
    header.timestamp = 0x0102030405060708ULL;
    header.nonce8 = 0x8877665544332211ULL;
    for (auto version : {10, 11}) {
        header.major = static_cast<std::uint8_t>(version);
        for (std::uint64_t count : {1ULL, 127ULL, 128ULL, 0xffffffffffffffffULL})
            MP_CHECK(test, hashing_blob(header, root, count) ==
                                  oracle::hashing_blob(header, root, count));
    }
    header.major = 11;
    header.minor = 128;
    header.timestamp = 128;
    Proof zero_proof{};
    const auto raw = serialize_block_header(header, 0x01020304, zero_proof);
    MP_EQ_STRING(test, to_hex(std::span(raw).first(5)), "0b80018001");
    MP_EQ_STRING(test, to_hex(std::span(raw).subspan(37, 12)),
                 "112233445566778804030201");
    header.major = 10;
    MP_EQ(test, serialize_block_header(header, 0, zero_proof).size(),
          raw.size() - 8);

    bool threw = false;
    try {
        (void)hashing_blob(header, root, 0);
    } catch (const std::invalid_argument&) {
        threw = true;
    }
    MP_CHECK(test, threw);
    header.major = 9;
    threw = false;
    try {
        (void)hashing_blob(header, root, 1);
    } catch (const std::invalid_argument&) {
        threw = true;
    }
    MP_CHECK(test, threw);
}

void test_positive_fixture(mp_test::Runner& test, const char* path) {
    const auto fixture = load_fixture(path);

    MP_EQ(test, fixture.hashing_blob.size(), 83u);
    MP_EQ(test, fixture.hashing_blob[0], 11u);
    MP_EQ(test, fixture.hashing_blob[1], 11u);

    const auto result = verify(fixture.hashing_blob, fixture.nonce, fixture.proof,
                               fixture.difficulty);
    MP_CHECK(test, bool(result));
    MP_CHECK(test, hex(node_hash(result.cycle_digest)) == to_hex(fixture.expected_pow));
    MP_CHECK(test, result.cycle_digest != node_hash(result.cycle_digest));

    Hash oracle_output{};
    MP_EQ(test, oracle::verify(fixture.hashing_blob, fixture.nonce, fixture.proof,
                               oracle_output),
          0);
    MP_CHECK(test, oracle_output == fixture.expected_pow);
    MP_CHECK(test, node_hash(result.cycle_digest) == oracle_output);

    const auto keys = derive_keys(fixture.hashing_blob, fixture.nonce);
    MP_CHECK(test, keys == oracle::keys(fixture.hashing_blob, fixture.nonce));
    for (const auto edge : fixture.proof) {
        const auto block = sipblock64(keys, edge & ~63u);
        MP_CHECK(test, block[edge & 63u] == oracle::edge(keys, edge));
    }
    MP_CHECK(test, validate_cycle(keys, fixture.proof) == Error::ok);

    const std::uint64_t timestamp = [&] {
        std::uint64_t value = 0;
        for (unsigned i = 0; i < 8; ++i)
            value |= static_cast<std::uint64_t>(fixture.hashing_blob[2 + i]) << (8 * i);
        return value;
    }();
    const std::uint64_t nonce8 = [&] {
        std::uint64_t value = 0;
        for (unsigned i = 0; i < 8; ++i)
            value |= static_cast<std::uint64_t>(fixture.hashing_blob[75 + i]) << (8 * i);
        return value;
    }();
    Header header{};
    header.major = fixture.hashing_blob[0];
    header.minor = fixture.hashing_blob[1];
    header.timestamp = timestamp;
    std::copy_n(fixture.hashing_blob.begin() + 10, 32, header.previous.begin());
    header.nonce8 = nonce8;
    MP_CHECK(test, hashing_blob(header, fixture.miner_tx_hash, 1) ==
                          fixture.hashing_blob);
    MP_CHECK(test, oracle::hashing_blob(header, fixture.miner_tx_hash, 1) ==
                          fixture.hashing_blob);
    MP_CHECK(test, serialize_block_header(header, fixture.nonce, fixture.proof) ==
                          fixture.serialized_header);

    // Required negative mutations.
    MP_CHECK(test, !verify(fixture.hashing_blob, fixture.nonce ^ 1u, fixture.proof,
                           fixture.difficulty));
    auto nonce8_mutated = fixture.hashing_blob;
    nonce8_mutated[75] ^= 1u;
    MP_CHECK(test, !verify(nonce8_mutated, fixture.nonce, fixture.proof,
                           fixture.difficulty));
    auto previous_mutated = fixture.hashing_blob;
    previous_mutated[10] ^= 1u;
    MP_CHECK(test, !verify(previous_mutated, fixture.nonce, fixture.proof,
                           fixture.difficulty));
    for (std::size_t i = 0; i + 1 < fixture.hashing_blob.size(); i += 17) {
        auto truncated = fixture.hashing_blob;
        truncated.resize(i);
        const auto checked = verify(truncated, fixture.nonce, fixture.proof,
                                    fixture.difficulty);
        MP_CHECK(test, !checked);
    }
    MP_CHECK(test, verify(Bytes(252, 0), fixture.nonce, fixture.proof,
                          fixture.difficulty)
                         .error == Error::header_length);

    for (std::size_t index = 0; index < fixture.proof.size(); ++index) {
        auto mutated = fixture.proof;
        mutated[index] ^= 1u;
        const auto checked = verify(fixture.hashing_blob, fixture.nonce, mutated,
                                    fixture.difficulty);
        MP_CHECK(test, !checked);
    }
    auto swapped = fixture.proof;
    std::swap(swapped[4], swapped[5]);
    MP_CHECK(test, verify(fixture.hashing_blob, fixture.nonce, swapped,
                          fixture.difficulty)
                         .error == Error::edge_order);
    auto duplicate = fixture.proof;
    duplicate[1] = duplicate[0];
    MP_CHECK(test, verify(fixture.hashing_blob, fixture.nonce, duplicate,
                          fixture.difficulty)
                         .error == Error::edge_order);
    auto out_of_range = fixture.proof;
    out_of_range[31] = edge_mask + 1;
    MP_CHECK(test, verify(fixture.hashing_blob, fixture.nonce, out_of_range,
                          fixture.difficulty)
                         .error == Error::edge_range);
    MP_CHECK(test, verify(fixture.hashing_blob, fixture.nonce, fixture.proof,
                          parse_difficulty("340282366920938463463374607431768211455"))
                         .error == Error::insufficient_difficulty);
    MP_CHECK(test, verify(fixture.hashing_blob, fixture.nonce, fixture.proof,
                          Difficulty{{0, 0, 0, 0}})
                         .error == Error::zero_difficulty);

    const auto wrong_digest = cycle_hash(swapped);
    MP_CHECK(test, wrong_digest != result.cycle_digest);
    MP_CHECK(test, !meets_difficulty(
                       wrong_digest,
                       parse_difficulty("340282366920938463463374607431768211455")));
    MP_CHECK(test, !hex(wrong_digest).empty());

    // Reduced synthetic/all-ascending edges are never admitted as mainnet proof.
    Proof ascending{};
    std::iota(ascending.begin(), ascending.end(), 0u);
    const auto ascending_result = verify(fixture.hashing_blob, fixture.nonce, ascending,
                                         fixture.difficulty);
    MP_CHECK(test, !ascending_result);
    MP_CHECK(test, ascending_result.error == Error::endpoints ||
                        ascending_result.error == Error::dead_end ||
                        ascending_result.error == Error::short_cycle ||
                        ascending_result.error == Error::branch);

    // Unsupported graph descriptor is rejected by the wire parser.
    const auto request = parse_request(
        "{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"submit\",\"params\":"
        "{\"height\":1,\"job_id\":\"1\",\"edge_bits\":10,\"nonce\":1,"
        "\"pow\":[0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,"
        "22,23,24,25,26,27,28,29,30,31]}}");
    const auto* error = std::get_if<ParseError>(&request);
    MP_CHECK(test, error != nullptr && error->code == ProtocolError::unsupported_edge_bits);
}

void test_arithmetic(mp_test::Runner& test) {
    Hash digest{};
    for (std::uint64_t difficulty : {1ULL, 2ULL, 3ULL, 0xffffffffULL,
                                     0x100000000ULL, 0xffffffffffffffffULL}) {
        const Difficulty target{{static_cast<std::uint32_t>(difficulty),
                                 static_cast<std::uint32_t>(difficulty >> 32), 0, 0}};
        for (unsigned sample = 0; sample < 64; ++sample) {
            for (unsigned i = 0; i < 32; ++i)
                digest[i] = static_cast<std::uint8_t>(i * 71 + sample * 37);
            digest[sample % 32] = static_cast<std::uint8_t>(
                digest[sample % 32] >> static_cast<unsigned>(sample % 8u));
            MP_CHECK(test, meets_difficulty(digest, target) ==
                                  oracle::difficulty64(digest, difficulty));
        }
    }
    digest.fill(255);
    MP_CHECK(test, !meets_difficulty(digest, Difficulty{}));
    MP_CHECK(test, !oracle::difficulty64(digest, 1));
    MP_CHECK(test, !meets_difficulty(digest, parse_difficulty("1")));
    MP_CHECK(test, !meets_difficulty(digest,
                                     parse_difficulty("340282366920938463463374607431768211455")));
    digest.fill(0);
    MP_CHECK(test, meets_difficulty(
                       digest, parse_difficulty("340282366920938463463374607431768211455")));
    MP_CHECK(test, !meets_difficulty(digest, Difficulty{{0, 0, 0, 0}}));

    bool threw = false;
    try {
        (void)parse_difficulty("340282366920938463463374607431768211456");
    } catch (const std::invalid_argument&) {
        threw = true;
    }
    MP_CHECK(test, threw);
    for (const char* input : {"", "0", "-1", "+1", "1.0", "1x"}) {
        threw = false;
        try {
            (void)parse_difficulty(input);
        } catch (const std::invalid_argument&) {
            threw = true;
        }
        MP_CHECK(test, threw);
    }
    for (const char* input : {"", "-1", "4294967296", "1x", " 1"}) {
        threw = false;
        try {
            (void)parse_u32(input);
        } catch (const std::invalid_argument&) {
            threw = true;
        }
        MP_CHECK(test, threw);
    }
}

void test_independent_serialization_reference(mp_test::Runner& test, const char* path) {
    const auto fixture = load_fixture(path);
    const auto digest = cycle_hash(fixture.proof);
    MP_CHECK(test, digest == blake2b256(pack_proof(fixture.proof)));
    MP_CHECK(test, node_hash(digest) == fixture.expected_pow);
    MP_CHECK(test, digest != fixture.expected_pow);
}

} // namespace

int main(int argc, char** argv) {
    mp_test::Runner test("mp-consensus-tests");
    try {
        if (argc == 4 && std::string_view(argv[1]) == "--difficulty") {
            const auto digest_bytes = parse_hex(argv[2]);
            if (digest_bytes.size() != 32) throw std::invalid_argument("hash must be 32 bytes");
            Hash digest{};
            std::copy(digest_bytes.begin(), digest_bytes.end(), digest.begin());
            const auto parsed = parse_uint128_decimal(argv[3]);
            if (!parsed) throw std::invalid_argument("difficulty must be a 128-bit decimal");
            std::cout << (meets_difficulty(digest, to_difficulty(parsed.value)) ? 1 : 0)
                      << '\n';
            return 0;
        }
        test_primitives(test);
        test_arithmetic(test);
        for (int i = 1; i < argc; ++i) test_positive_fixture(test, argv[i]);
        if (argc > 1) test_independent_serialization_reference(test, argv[1]);
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << error.what() << '\n';
        return 1;
    }
    return test.finish();
}
