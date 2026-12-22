// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Swap MicroPool contributors
#pragma once

#include <cstdint>

namespace tst::micropool {

// Official Swap v3.4.1 consensus constants (0e0cad7ed34420fb7132f1f100d0d42ddd6f1b6e):
//   src/cryptonote_config.h: CRYPTONOTE_MINED_MONEY_UNLOCK_WINDOW = 60,
//   CRYPTONOTE_MAX_BLOCK_NUMBER = 500000000, DIFFICULTY_TARGET = 15,
//   CRYPTONOTE_LOCKED_TX_ALLOWED_DELTA_BLOCKS = 1;
//   src/cryptonote_core/cryptonote_tx_utils.cpp: coinbase unlock_time =
//   height + CRYPTONOTE_MINED_MONEY_UNLOCK_WINDOW;
//   src/cryptonote_core/blockchain.cpp: is_tx_spendtime_unlocked accepts
//   height-based unlock_time when blockchain height (top+1) >= unlock_time,
//   or time-based unlock_time when current_time + allowed delta >= unlock_time.
// The maturity rule is derived from the coinbase transaction's unlock_time,
// not from a hardcoded confirmation count.
inline constexpr std::uint64_t swap_coinbase_unlock_window = 60;
inline constexpr std::uint64_t swap_max_block_number = 500000000;
inline constexpr std::uint64_t swap_difficulty_target_seconds = 15;
// Official Swap v3.4.1 cryptonote_config.h CRYPTONOTE_DISPLAY_DECIMAL_POINT=12.
inline constexpr std::uint64_t swap_atomic_units_per_xwp = 1'000'000'000'000ULL;
// Cuckaroo29s uses a 32-edge cycle in a 29-bit bipartite graph. The expected
// number of 32-cycles per graph is approximately 1/32, and a valid cycle meets
// difficulty D with probability approximately 1/D. One accepted share of
// difficulty D therefore represents about 32*D expected physical graphs.
// This consensus-grounded factor is not an empirical multiplier.
inline constexpr std::uint64_t swap_cuckaroo29s_expected_cycle_yield_denominator = 32;
inline constexpr std::uint64_t swap_graphrate_rolling_window_ms = 60000;
inline constexpr std::uint64_t swap_locked_tx_allowed_delta_blocks = 1;
inline constexpr std::uint64_t swap_locked_tx_allowed_delta_seconds =
    swap_difficulty_target_seconds * swap_locked_tx_allowed_delta_blocks;

inline constexpr bool swap_coinbase_unlock_time_consensus_valid(
    std::uint64_t block_height, std::uint64_t unlock_time) noexcept {
    return block_height + swap_coinbase_unlock_window == unlock_time;
}

inline constexpr bool swap_tx_spendtime_unlocked(
    std::uint64_t unlock_time, std::uint64_t chain_height,
    std::uint64_t chain_time_seconds) noexcept {
    if (unlock_time < swap_max_block_number)
        return chain_height >= unlock_time;
    return chain_time_seconds + swap_locked_tx_allowed_delta_seconds >= unlock_time;
}

} // namespace tst::micropool
