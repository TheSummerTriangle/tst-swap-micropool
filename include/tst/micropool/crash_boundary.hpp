// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Swap MicroPool contributors
#pragma once

// Test-only fault and crash injection seams (MP-006-R3 / AUD-P2-02).
//
// These hooks exist ONLY in the instrumented test build (MP_TEST_HOOKS defined
// by the CMake target tst_micropool_instrumented). In the distributable
// library and executable (tst_micropool / mp-micropool-server) every hook
// below compiles to a constant no-op: the environment variable names and the
// boundary name strings are not present in the distributable binary and the
// process environment is never consulted.

#if defined(MP_TEST_HOOKS)
#include <csignal>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <fstream>
#endif

namespace tst::micropool {

#if defined(MP_TEST_HOOKS)

inline constexpr bool mp_test_hooks_compiled = true;

namespace test_hooks_detail {
inline void crash_boundary(const char* name) {
    const char* env = std::getenv("MP_CRASH_BOUNDARY");
    if (env == nullptr || std::strcmp(env, name) != 0) return;
    if (const char* marker = std::getenv("MP_CRASH_MARKER")) {
        std::ofstream out(marker, std::ios::app);
        out << name << "\n";
        out.flush();
    }
#if defined(_WIN32)
    std::_Exit(137);
#else
    ::raise(SIGKILL);
#endif
}

inline int persistence_fault_after() {
    const char* env = std::getenv("MP_PERSISTENCE_FAULT_AFTER");
    if (env == nullptr || *env == '\0') return -1;
    return std::atoi(env);
}

// Deterministic pool-side partial-write seam for the mock submission
// transport: after this many request bytes have been written to the socket,
// the next write is failed by the pool itself (0 = disabled).
inline std::uint64_t submit_write_limit_bytes() {
    const char* env = std::getenv("MP_TEST_SUBMIT_WRITE_LIMIT_BYTES");
    if (env == nullptr || *env == '\0') return 0;
    return std::strtoull(env, nullptr, 10);
}

// Worker-side persistence delay (milliseconds) applied before each
// transactional command, used to model slow storage deterministically.
inline std::uint64_t persistence_delay_ms() {
    const char* env = std::getenv("MP_TEST_PERSISTENCE_DELAY_MS");
    if (env == nullptr || *env == '\0') return 0;
    return std::strtoull(env, nullptr, 10);
}
} // namespace test_hooks_detail

#define MP_CRASH_BOUNDARY(name) ::tst::micropool::test_hooks_detail::crash_boundary(name)
#define MP_PERSISTENCE_FAULT_AFTER() ::tst::micropool::test_hooks_detail::persistence_fault_after()
#define MP_TEST_SUBMIT_WRITE_LIMIT_BYTES() ::tst::micropool::test_hooks_detail::submit_write_limit_bytes()
#define MP_TEST_PERSISTENCE_DELAY_MS() ::tst::micropool::test_hooks_detail::persistence_delay_ms()

#else

inline constexpr bool mp_test_hooks_compiled = false;

#define MP_CRASH_BOUNDARY(name) static_cast<void>(0)
#define MP_PERSISTENCE_FAULT_AFTER() (-1)
#define MP_TEST_SUBMIT_WRITE_LIMIT_BYTES() (static_cast<std::uint64_t>(0))
#define MP_TEST_PERSISTENCE_DELAY_MS() (static_cast<std::uint64_t>(0))

#endif

} // namespace tst::micropool
