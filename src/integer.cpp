// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Swap MicroPool contributors
#include "tst/micropool/integer.hpp"

#include <algorithm>
#include <limits>

namespace tst::micropool {
namespace {
template <typename T>
NumberResult<T> parse_small_decimal(std::string_view text, std::size_t max_chars) noexcept {
    if (text.empty()) return {NumberError::empty, {}};
    if (text.size() > max_chars) return {NumberError::too_long, {}};
    T value = 0;
    for (const char c : text) {
        if (c < '0' || c > '9') return {NumberError::invalid_digit, {}};
        const auto digit = static_cast<T>(c - '0');
        if (value > (std::numeric_limits<T>::max() - digit) / 10)
            return {NumberError::overflow, {}};
        value = static_cast<T>(value * 10 + digit);
    }
    return {NumberError::none, value};
}
} // namespace

NumberResult<UInt128> parse_uint128_decimal(std::string_view text) noexcept {
    if (text.empty()) return {NumberError::empty, {}};
    if (text.size() > 39) return {NumberError::too_long, {}};
    UInt128 value{};
    for (const char c : text) {
        if (c < '0' || c > '9') return {NumberError::invalid_digit, {}};
        std::uint64_t carry = static_cast<unsigned>(c - '0');
        for (auto& word : value.words) {
            const std::uint64_t next = static_cast<std::uint64_t>(word) * 10u + carry;
            word = static_cast<std::uint32_t>(next & 0xffffffffu);
            carry = next >> 32;
        }
        if (carry != 0) return {NumberError::overflow, {}};
    }
    return {NumberError::none, value};
}

NumberResult<std::uint64_t> parse_uint64_decimal(std::string_view text) noexcept {
    return parse_small_decimal<std::uint64_t>(text, 20);
}

NumberResult<std::uint32_t> parse_uint32_decimal(std::string_view text) noexcept {
    return parse_small_decimal<std::uint32_t>(text, 10);
}

std::string format_uint128_decimal(const UInt128& input) {
    UInt128 value = input;
    if (value.is_zero()) return "0";
    std::string digits;
    while (!value.is_zero()) {
        std::uint64_t remainder = 0;
        for (std::size_t i = 4; i-- > 0;) {
            const std::uint64_t word = (remainder << 32) | value.words[i];
            value.words[i] = static_cast<std::uint32_t>(word / 10u);
            remainder = word % 10u;
        }
        digits.push_back(static_cast<char>('0' + remainder));
    }
    std::reverse(digits.begin(), digits.end());
    return digits;
}

std::string_view describe(NumberError error) noexcept {
    switch (error) {
    case NumberError::none: return "ok";
    case NumberError::empty: return "empty decimal integer";
    case NumberError::too_long: return "decimal integer exceeds lexical bound";
    case NumberError::invalid_digit: return "invalid decimal digit";
    case NumberError::overflow: return "decimal integer overflows target width";
    }
    return "unknown number error";
}

} // namespace tst::micropool
