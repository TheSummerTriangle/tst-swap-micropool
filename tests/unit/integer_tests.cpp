// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Swap MicroPool contributors
#include "tst/micropool/integer.hpp"
#include "test_support.hpp"

#include <array>
#include <cstdint>
#include <string>

using namespace tst::micropool;

int main() {
    mp_test::Runner test("mp-integer-tests");

    {
        const auto zero = parse_uint128_decimal("0");
        MP_CHECK(test, static_cast<bool>(zero));
        MP_CHECK(test, zero.value.is_zero());
        MP_EQ(test, zero.value.words, (std::array<std::uint32_t, 4>{0, 0, 0, 0}));
        const auto one = parse_uint128_decimal("1");
        MP_CHECK(test, static_cast<bool>(one));
        MP_EQ(test, one.value, UInt128::from_u64(1));
        const auto leading = parse_uint128_decimal("0001");
        MP_CHECK(test, static_cast<bool>(leading));
        MP_EQ(test, leading.value, UInt128::from_u64(1));
        const auto zeroes = parse_uint128_decimal("000000000000000000000000000000000000000");
        MP_CHECK(test, static_cast<bool>(zeroes));
        MP_EQ(test, zeroes.value.words.size(), 4u);
        MP_CHECK(test, zeroes.value.is_zero());
    }

    {
        const auto max_u32 = parse_uint32_decimal("4294967295");
        MP_CHECK(test, static_cast<bool>(max_u32));
        MP_EQ(test, max_u32.value, 4294967295u);
        const auto too_big_u32 = parse_uint32_decimal("4294967296");
        MP_CHECK(test, !too_big_u32);
        MP_CHECK(test, too_big_u32.error == NumberError::overflow);
        const auto too_long_u32 = parse_uint32_decimal("00000000001");
        MP_CHECK(test, !too_long_u32);
        MP_CHECK(test, too_long_u32.error == NumberError::too_long);

        const auto max_u64 = parse_uint64_decimal("18446744073709551615");
        MP_CHECK(test, static_cast<bool>(max_u64));
        MP_EQ(test, max_u64.value, UINT64_MAX);
        const auto too_big_u64 = parse_uint64_decimal("18446744073709551616");
        MP_CHECK(test, !too_big_u64);
        MP_CHECK(test, too_big_u64.error == NumberError::overflow);
        const auto too_long_u64 = parse_uint64_decimal("000000000000000000001");
        MP_CHECK(test, !too_long_u64);
        MP_CHECK(test, too_long_u64.error == NumberError::too_long);
    }

    {
        const std::string max_text = "340282366920938463463374607431768211455";
        const auto max = parse_uint128_decimal(max_text);
        MP_CHECK(test, static_cast<bool>(max));
        MP_EQ(test, max.value.words,
              (std::array<std::uint32_t, 4>{0xffffffffu, 0xffffffffu, 0xffffffffu,
                                            0xffffffffu}));
        MP_EQ_STRING(test, format_uint128_decimal(max.value), max_text);

        const auto over = parse_uint128_decimal("340282366920938463463374607431768211456");
        MP_CHECK(test, !over);
        MP_CHECK(test, over.error == NumberError::overflow);
        const auto too_long = parse_uint128_decimal(
            "0000000000000000000000000000000000000001");
        MP_CHECK(test, !too_long);
        MP_CHECK(test, too_long.error == NumberError::too_long);
        const auto pow64 = parse_uint128_decimal("18446744073709551616");
        MP_CHECK(test, static_cast<bool>(pow64));
        MP_EQ(test, pow64.value.words, (std::array<std::uint32_t, 4>{0, 0, 1, 0}));
        MP_EQ_STRING(test, format_uint128_decimal(pow64.value), "18446744073709551616");

        const auto max64 = parse_uint128_decimal("18446744073709551615");
        MP_CHECK(test, static_cast<bool>(max64));
        MP_EQ(test, max64.value.words,
              (std::array<std::uint32_t, 4>{0xffffffffu, 0xffffffffu, 0, 0}));
        const auto second = parse_uint128_decimal("340282366920938463463374607431768211454");
        MP_CHECK(test, static_cast<bool>(second));
        MP_CHECK(test, second.value < max.value);
        MP_CHECK(test, max.value > second.value);
        MP_CHECK(test, second.value != max.value);
        MP_EQ(test, second.value <=> max.value, std::strong_ordering::less);
        MP_EQ(test, format_uint128_decimal(UInt128{}), std::string("0"));
        MP_EQ_STRING(test, format_uint128_decimal(UInt128{}), "0");
        MP_EQ_STRING(test, format_uint128_decimal(UInt128::from_u64(123456789)) ,
                     "123456789");
    }

    {
        MP_CHECK(test, parse_uint128_decimal("").error == NumberError::empty);
        MP_CHECK(test, parse_uint128_decimal(" 1").error == NumberError::invalid_digit);
        MP_CHECK(test, parse_uint128_decimal("1 ").error == NumberError::invalid_digit);
        MP_CHECK(test, parse_uint128_decimal("+1").error == NumberError::invalid_digit);
        MP_CHECK(test, parse_uint128_decimal("-1").error == NumberError::invalid_digit);
        MP_CHECK(test, parse_uint128_decimal("1.0").error == NumberError::invalid_digit);
        MP_CHECK(test, parse_uint128_decimal("1e3").error == NumberError::invalid_digit);
        MP_CHECK(test, parse_uint128_decimal("0x10").error == NumberError::invalid_digit);
        MP_CHECK(test, parse_uint128_decimal("12a").error == NumberError::invalid_digit);
        MP_CHECK(test, parse_uint64_decimal("").error == NumberError::empty);
        MP_CHECK(test, parse_uint32_decimal("-0").error == NumberError::invalid_digit);
    }

    return test.finish();
}
