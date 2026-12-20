// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Swap MicroPool contributors
#pragma once

#include <cstddef>
#include <cstdint>

namespace tst::micropool {

// Swap's legacy newline-delimited RPC frame limit, excluding the line ending.
inline constexpr std::size_t max_frame_bytes = 16 * 1024;
// TST Miner's admitted verifier bounds raw pre_pow to 251 bytes because the
// official reference uses a 255-byte scratch buffer minus the search nonce.
inline constexpr std::size_t max_pre_pow_bytes = 251;
inline constexpr std::size_t nonce8_bytes = 8;
inline constexpr std::size_t max_pre_pow_prefix_bytes = max_pre_pow_bytes - nonce8_bytes;
inline constexpr std::uint32_t swap_edge_bits = 29;
inline constexpr std::size_t swap_edges = 32;
inline constexpr std::uint32_t swap_edge_mask = (std::uint32_t{1} << swap_edge_bits) - 1u;

} // namespace tst::micropool
