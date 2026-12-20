// SPDX-License-Identifier: GPL-3.0-or-later
// Test-only compatibility shim for the official Swap oracle build. The
// upstream hash-ops.h includes contrib/epee/include/warnings.h only when
// compiled as C; this shim supplies the same no-op macro surface without a
// Boost preprocessor dependency. No upstream hashing logic is changed.
#pragma once
#define PUSH_WARNINGS
#define POP_WARNINGS
#define DISABLE_VS_WARNINGS(w)
#define DISABLE_GCC_WARNING(w)
#define DISABLE_CLANG_WARNING(w)
#define DISABLE_GCC_AND_CLANG_WARNING(w)
