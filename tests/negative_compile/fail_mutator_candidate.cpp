// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Swap MicroPool contributors
// MP-006-R3 / R3-D negative-compile case (tests/check_negative_compile.py).
// expect: fail
#include "tst/micropool/candidate_admission.hpp"
using namespace tst::micropool;
void f(AdmittedCandidate& c) { c.set_admission_sequence(7); }
