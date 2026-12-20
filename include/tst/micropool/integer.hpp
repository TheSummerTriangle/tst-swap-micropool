// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Swap MicroPool contributors
#pragma once

#include <array>
#include <compare>
#include <cstdint>
#include <string>
#include <string_view>

namespace tst::micropool {

// Exact unsigned 128-bit integer represented as four little-endian 32-bit
// limbs, matching the admitted TST consensus difficulty representation.
struct UInt128 {
    std::array<std::uint32_t, 4> words{0, 0, 0, 0};

    constexpr bool is_zero() const noexcept {
        return words[0] == 0 && words[1] == 0 && words[2] == 0 && words[3] == 0;
    }

    static constexpr UInt128 from_u64(std::uint64_t value) noexcept {
        return UInt128{{static_cast<std::uint32_t>(value & 0xffffffffu),
                        static_cast<std::uint32_t>(value >> 32), 0, 0}};
    }

    friend constexpr bool operator==(const UInt128& a, const UInt128& b) noexcept {
        return a.words == b.words;
    }

    friend constexpr std::strong_ordering operator<=>(const UInt128& a,
                                                      const UInt128& b) noexcept {
        for (int i = 3; i >= 0; --i) {
            if (a.words[static_cast<std::size_t>(i)] < b.words[static_cast<std::size_t>(i)])
                return std::strong_ordering::less;
            if (a.words[static_cast<std::size_t>(i)] > b.words[static_cast<std::size_t>(i)])
                return std::strong_ordering::greater;
        }
        return std::strong_ordering::equal;
    }
};

enum class NumberError {
    none,
    empty,
    too_long,
    invalid_digit,
    overflow,
};

template <typename T>
struct NumberResult {
    NumberError error = NumberError::none;
    T value{};

    explicit constexpr operator bool() const noexcept { return error == NumberError::none; }
};

NumberResult<UInt128> parse_uint128_decimal(std::string_view text) noexcept;
NumberResult<std::uint64_t> parse_uint64_decimal(std::string_view text) noexcept;
NumberResult<std::uint32_t> parse_uint32_decimal(std::string_view text) noexcept;
std::string format_uint128_decimal(const UInt128& value);
std::string_view describe(NumberError error) noexcept;

} // namespace tst::micropool
