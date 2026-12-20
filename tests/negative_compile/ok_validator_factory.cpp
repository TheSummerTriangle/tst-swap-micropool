// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Swap MicroPool contributors
// MP-006-R3 / R3-D negative-compile case (tests/check_negative_compile.py).
// expect: ok
#include "tst/micropool/recovery_data.hpp"
#include "tst/micropool/persistence.hpp"
using namespace tst::micropool;
// Positive control: the trusted factory is the public way to obtain RecoveryData.
bool factory(const RecoveryResult& r) { return RecoveryValidator::validate(r).ok(); }
