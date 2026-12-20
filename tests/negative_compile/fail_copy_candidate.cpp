// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Swap MicroPool contributors
// MP-006-R3 / R3-D negative-compile case (tests/check_negative_compile.py).
// expect: fail
#include "tst/micropool/candidate_admission.hpp"
#include <memory>
using namespace tst::micropool;
// Copying a genuine candidate into a new, mutable object is impossible.
auto f(const std::shared_ptr<const AdmittedCandidate>& g) {
    return std::make_shared<AdmittedCandidate>(*g);
}
