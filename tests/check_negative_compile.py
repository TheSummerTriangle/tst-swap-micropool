#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 TST Swap MicroPool contributors
"""MP-006-R3 / R3-D (AUD-P1-03): negative-compile suite for the opaque
authority types. Every tests/negative_compile/fail_*.cpp must FAIL to compile
(distribution flags: no MP_TEST_HOOKS) with an access/deletion/missing-member
diagnostic about the forbidden operation; every ok_*.cpp must compile (proves
include paths and flags are correct, so failures are not spurious).

Usage: check_negative_compile.py <c++ compiler> <repo root>
"""
import pathlib
import re
import subprocess
import sys

CXX = sys.argv[1]
ROOT = pathlib.Path(sys.argv[2])
CASES = ROOT / "tests" / "negative_compile"
INCLUDES = ["-I", str(ROOT / "include")]
# Diagnostics that prove the failure is the intended type-level refusal
# (GCC and Clang wordings), not an unrelated error.
EXPECTED = re.compile(
    r"(is private|is protected|private within this context|deleted function|"
    r"use of deleted|has no member named|no member named|cannot be accessed|"
    r"is a private member|calling a private constructor|"
    r"available only in the instrumented test build|discards qualifiers|"
    r"passing 'const|no matching function)")
checks = 0
failures = []


def compile_one(path):
    cmd = [CXX, "-std=c++20", "-fsyntax-only", *INCLUDES, str(path)]
    return subprocess.run(cmd, capture_output=True, text=True)


for path in sorted(CASES.glob("*.cpp")):
    r = compile_one(path)
    checks += 1
    if path.name.startswith("ok_"):
        if r.returncode != 0:
            failures.append(f"{path.name}: positive control failed to compile:\n{r.stderr[-1500:]}")
        else:
            print(f"ok   {path.name}: compiles (control)")
    elif path.name.startswith("fail_"):
        if r.returncode == 0:
            failures.append(f"{path.name}: forbidden operation COMPILED")
        elif not EXPECTED.search(r.stderr):
            failures.append(f"{path.name}: failed for an unexpected reason:\n{r.stderr[-1500:]}")
        else:
            first = next((l for l in r.stderr.splitlines() if "error" in l), "").strip()
            print(f"ok   {path.name}: refused ({first[-140:]})")

if failures:
    for f in failures:
        print("FAIL:", f)
    sys.exit(1)
print(f"negative-compile: {checks} checks passed (each case behaved as required)")
