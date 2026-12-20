// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Swap MicroPool contributors
// MP-006-R3 / R3-D negative-compile case (tests/check_negative_compile.py).
// expect: fail
#include "tst/micropool/recovery_data.hpp"
using namespace tst::micropool;
// The candidate list is read-only.
void f(RecoveryData& d, RecoveredCandidate&& c) { d.candidates().push_back(std::move(c)); }
