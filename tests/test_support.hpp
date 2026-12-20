// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Swap MicroPool contributors
#pragma once

#include <cstdlib>
#include <iostream>
#include <sstream>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>

namespace mp_test {

struct Runner {
    std::string name;
    int checks = 0;
    int failures = 0;

    explicit Runner(std::string label) : name(std::move(label)) {}

    void check(bool condition, const char* expression, const char* file, int line) {
        ++checks;
        if (condition) return;
        ++failures;
        std::cerr << name << ": FAIL " << file << ':' << line << ": " << expression << '\n';
    }

    template <typename A, typename B>
    void equal(const A& actual, const B& expected, const char* actual_expr,
               const char* expected_expr, const char* file, int line) {
        ++checks;
        if (actual == expected) return;
        ++failures;
        std::cerr << name << ": FAIL " << file << ':' << line << ": " << actual_expr
                  << " != " << expected_expr;
        if constexpr (std::is_arithmetic_v<A> && std::is_arithmetic_v<B>) {
            std::cerr << " (actual=" << actual << ", expected=" << expected << ')';
        }
        std::cerr << '\n';
    }

    void equal_string(std::string_view actual, std::string_view expected,
                      const char* actual_expr, const char* expected_expr,
                      const char* file, int line) {
        ++checks;
        if (actual == expected) return;
        ++failures;
        std::cerr << name << ": FAIL " << file << ':' << line << ": " << actual_expr
                  << " != " << expected_expr << " (actual=\"" << actual
                  << "\", expected=\"" << expected << "\")\n";
    }

    int finish() const {
        if (failures == 0) {
            std::cout << name << ": " << checks << " checks passed\n";
            return 0;
        }
        std::cerr << name << ": " << failures << " of " << checks << " checks failed\n";
        return 1;
    }
};

} // namespace mp_test

#define MP_CHECK(runner, condition) \
    (runner).check(static_cast<bool>(condition), #condition, __FILE__, __LINE__)

#define MP_EQ(runner, actual, expected) \
    (runner).equal((actual), (expected), #actual, #expected, __FILE__, __LINE__)

#define MP_EQ_STRING(runner, actual, expected) \
    (runner).equal_string((actual), (expected), #actual, #expected, __FILE__, __LINE__)
