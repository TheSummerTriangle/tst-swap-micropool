// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Swap MicroPool contributors
// MP-006-R3 / R3-D negative-compile case (tests/check_negative_compile.py).
// expect: ok
#include "tst/micropool/candidate_admission.hpp"
#include "tst/micropool/recovery_data.hpp"
#include <memory>
using namespace tst::micropool;
// Positive control: the read-only public surface compiles.
std::uint64_t read(const std::shared_ptr<const AdmittedCandidate>& c, const RecoveryData& d) {
    return c->admission_sequence() + c->height() + (d.ok() ? 1u : 0u) + d.candidates().size();
}
