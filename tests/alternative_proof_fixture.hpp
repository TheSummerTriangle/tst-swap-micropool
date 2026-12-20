// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Swap MicroPool contributors
// MP-008D1 deterministic alternative valid Cuckaroo29S proof for the hashing
// blob of retained fixture swap-mainnet-16276122. It differs from the fixture
// proof in search nonce and proof edges while the canonical block hash
// (Keccak-256 over the hashing blob) is identical. Verified with the
// unmodified official-source oracle (tests/oracle): rc 0 and meets the
// fixture's network difficulty 2.
#pragma once

#include "tst/micropool/types.hpp"

#include <cstdint>

namespace mp_test {

inline constexpr std::uint32_t fixture22_alternative_nonce = 105;
inline constexpr tst::micropool::ProofEdges fixture22_alternative_proof = {
    37233956,  46747954,  48357327,  51694575,  72954810,  94095322,
    123875736, 138063973, 147030615, 147998547, 149058746, 172646047,
    202899199, 231713390, 270018601, 313464229, 332828214, 346278588,
    350081248, 351044180, 373427127, 376771133, 402262674, 411006980,
    432151919, 438374904, 438766706, 439802402, 441892696, 451565428,
    472502329, 535818961};

} // namespace mp_test
