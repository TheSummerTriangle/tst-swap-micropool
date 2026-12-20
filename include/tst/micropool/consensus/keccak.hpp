// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Swap MicroPool contributors
#pragma once

#include "tst/micropool/types.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace tst::micropool::consensus {

// Legacy Keccak-256 (padding byte 0x01, not SHA3-256) used by Swap for
// transaction hashes, transaction tree roots and canonical block hashes.
Hash32 keccak256(std::span<const std::uint8_t> bytes);

// Official Swap transaction tree hash over a non-empty list of transaction
// hashes. Callers must bound the list size before calling.
Hash32 tree_hash(std::span<const Hash32> hashes);

} // namespace tst::micropool::consensus
