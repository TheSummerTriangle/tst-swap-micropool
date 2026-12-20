// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Swap MicroPool contributors
#pragma once

#include <array>
#include <compare>
#include <cstdint>
#include <string>
#include <vector>

namespace tst::micropool {

using Bytes = std::vector<std::uint8_t>;
using Hash32 = std::array<std::uint8_t, 32>;
using ProofEdges = std::array<std::uint32_t, 32>;

// Opaque pool-supplied job identity. Numeric and string JSON values are
// distinct identities even when their decimal text is equal.
struct WireId {
    bool numeric = false;
    std::string text;

    friend bool operator==(const WireId&, const WireId&) = default;
    friend std::strong_ordering operator<=>(const WireId&, const WireId&) = default;
};

struct SessionId {
    std::uint64_t value = 0;

    friend bool operator==(const SessionId&, const SessionId&) = default;
    friend std::strong_ordering operator<=>(const SessionId&, const SessionId&) = default;
};

struct WorkerIdentity {
    SessionId session{};
    std::string login;

    friend bool operator==(const WorkerIdentity&, const WorkerIdentity&) = default;
};

} // namespace tst::micropool
