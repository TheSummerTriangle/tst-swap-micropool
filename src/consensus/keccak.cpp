// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Swap MicroPool contributors
#include "tst/micropool/consensus/keccak.hpp"

#include <algorithm>
#include <bit>
#include <cstring>
#include <stdexcept>
#include <vector>

namespace tst::micropool::consensus {
namespace {

constexpr std::size_t rate_bytes = 136;
constexpr std::size_t state_lanes = 25;
constexpr std::size_t rounds = 24;

constexpr std::array<std::uint64_t, rounds> round_constants = {
    0x0000000000000001ULL, 0x0000000000008082ULL, 0x800000000000808aULL,
    0x8000000080008000ULL, 0x000000000000808bULL, 0x0000000080000001ULL,
    0x8000000080008081ULL, 0x8000000000008009ULL, 0x000000000000008aULL,
    0x0000000000000088ULL, 0x0000000080008009ULL, 0x000000008000000aULL,
    0x000000008000808bULL, 0x800000000000008bULL, 0x8000000000008089ULL,
    0x8000000000008003ULL, 0x8000000000008002ULL, 0x8000000000000080ULL,
    0x000000000000800aULL, 0x800000008000000aULL, 0x8000000080008081ULL,
    0x8000000000008080ULL, 0x0000000080000001ULL, 0x8000000080008008ULL,
};

constexpr std::array<unsigned, 24> rotation_offsets = {
    1,  3,  6,  10, 15, 21, 28, 36, 45, 55, 2,  14,
    27, 41, 56, 8,  25, 43, 62, 18, 39, 61, 20, 44,
};

constexpr std::array<unsigned, 24> permutation = {
    10, 7,  11, 17, 18, 3, 5,  16, 8,  21, 24, 4,
    15, 23, 19, 13, 12, 2, 20, 14, 22, 9,  6,  1,
};

void keccak_f(std::array<std::uint64_t, state_lanes>& state) {
    for (std::size_t round = 0; round < rounds; ++round) {
        std::array<std::uint64_t, 5> column{};
        for (std::size_t i = 0; i < 5; ++i)
            column[i] = state[i] ^ state[i + 5] ^ state[i + 10] ^
                        state[i + 15] ^ state[i + 20];

        for (std::size_t i = 0; i < 5; ++i) {
            const auto mix = column[(i + 4) % 5] ^ std::rotl(column[(i + 1) % 5], 1);
            for (std::size_t j = 0; j < 25; j += 5) state[j + i] ^= mix;
        }

        std::uint64_t carry = state[1];
        for (std::size_t i = 0; i < 24; ++i) {
            const auto lane = permutation[i];
            const auto previous = state[lane];
            state[lane] = std::rotl(carry, static_cast<int>(rotation_offsets[i]));
            carry = previous;
        }

        for (std::size_t j = 0; j < 25; j += 5) {
            std::array<std::uint64_t, 5> row{};
            for (std::size_t i = 0; i < 5; ++i) row[i] = state[j + i];
            for (std::size_t i = 0; i < 5; ++i)
                state[j + i] = row[i] ^ ((~row[(i + 1) % 5]) & row[(i + 2) % 5]);
        }

        state[0] ^= round_constants[round];
    }
}

std::uint64_t load_le64(const std::uint8_t* data) {
    std::uint64_t value = 0;
    for (std::size_t i = 0; i < 8; ++i)
        value |= static_cast<std::uint64_t>(data[i]) << (8 * i);
    return value;
}

void store_le64(std::uint8_t* data, std::uint64_t value) {
    for (std::size_t i = 0; i < 8; ++i)
        data[i] = static_cast<std::uint8_t>((value >> (8 * i)) & 0xffu);
}

} // namespace

Hash32 keccak256(std::span<const std::uint8_t> bytes) {
    std::array<std::uint64_t, state_lanes> state{};
    std::size_t offset = 0;
    while (bytes.size() - offset >= rate_bytes) {
        for (std::size_t i = 0; i < rate_bytes / 8; ++i)
            state[i] ^= load_le64(bytes.data() + offset + i * 8);
        keccak_f(state);
        offset += rate_bytes;
    }

    std::array<std::uint8_t, rate_bytes> block{};
    const auto remaining = bytes.size() - offset;
    if (remaining != 0) std::memcpy(block.data(), bytes.data() + offset, remaining);
    block[remaining] = 0x01;
    block[rate_bytes - 1] |= 0x80;
    for (std::size_t i = 0; i < rate_bytes / 8; ++i)
        state[i] ^= load_le64(block.data() + i * 8);
    keccak_f(state);

    Hash32 digest{};
    for (std::size_t i = 0; i < 4; ++i)
        store_le64(digest.data() + i * 8, state[i]);
    return digest;
}

Hash32 tree_hash(std::span<const Hash32> hashes) {
    if (hashes.empty()) throw std::invalid_argument("tree hash requires at least one hash");
    if (hashes.size() == 1) return hashes[0];

    auto hash_pair = [](const Hash32& left, const Hash32& right) {
        std::array<std::uint8_t, 64> pair{};
        std::copy(left.begin(), left.end(), pair.begin());
        std::copy(right.begin(), right.end(), pair.begin() + 32);
        return keccak256(pair);
    };

    if (hashes.size() > (std::size_t{1} << 28))
        throw std::invalid_argument("transaction tree count out of supported bounds");
    if (hashes.size() == 2) return hash_pair(hashes[0], hashes[1]);

    std::size_t count = 2;
    while (count < hashes.size()) count <<= 1;
    count >>= 1;

    std::vector<Hash32> level(count);
    const auto initial = 2 * count - hashes.size();
    for (std::size_t i = 0; i < initial; ++i) level[i] = hashes[i];
    std::size_t source = initial;
    for (std::size_t target = initial; target < count; ++target) {
        level[target] = hash_pair(hashes[source], hashes[source + 1]);
        source += 2;
    }
    while (count > 2) {
        count >>= 1;
        for (std::size_t i = 0; i < count; ++i)
            level[i] = hash_pair(level[2 * i], level[2 * i + 1]);
    }
    return hash_pair(level[0], level[1]);
}

} // namespace tst::micropool::consensus
