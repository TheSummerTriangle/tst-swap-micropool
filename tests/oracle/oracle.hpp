// SPDX-License-Identifier: GPL-3.0-or-later
// Test-only adapter around the unmodified official Swap v3.4.1 sources.
#pragma once

#include "tst/micropool/consensus/cuckaroo29s.hpp"

#include <cstddef>
#include <cstdint>
#include <span>

namespace oracle {

using tst::c29s::Bytes;
using tst::c29s::Difficulty;
using tst::c29s::Hash;
using tst::c29s::Header;
using tst::c29s::Keys;
using tst::c29s::Proof;
using tst::c29s::Result;

Keys keys(const Bytes& pre_pow, std::uint32_t nonce);
std::uint64_t edge(const Keys& keys, std::uint32_t index);
int verify(const Bytes& pre_pow, std::uint32_t nonce, Proof proof, Hash& node_hash);
bool difficulty64(const Hash& digest, std::uint64_t difficulty);
Bytes hashing_blob(const Header& header, const Hash& root, std::uint64_t count);
Hash keccak256(std::span<const std::uint8_t> bytes);
Hash tree_hash(std::span<const Hash> hashes);

} // namespace oracle
