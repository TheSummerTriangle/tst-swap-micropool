#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 TST Swap MicroPool contributors
"""MP-006-R3 / R3-F (AUD-P2-02): test hooks are absent from the distribution
binary and present (and honored) in the instrumented binary. Both directions.

Static: the distribution executable contains none of the hook environment
variable names nor the instrumented-only symbols; the instrumented
executable contains them (positive control, proves the probe can see them).

Dynamic: with MP_CRASH_BOUNDARY armed for a boundary reached during every
persistent start, the distribution server ignores it (reaches listening, no
marker), while the instrumented server SIGKILLs itself exactly at the
boundary and writes the marker.

Usage: check_hook_isolation.py <mp-micropool-server> <mp-micropool-server-instrumented>
"""
import os
import pathlib
import shutil
import signal
import subprocess
import sys
import tempfile
import time

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import harness_processes  # noqa: E402

DIST = pathlib.Path(sys.argv[1])
INSTR = pathlib.Path(sys.argv[2])
HOOK_STRINGS = [b"MP_CRASH_BOUNDARY", b"MP_CRASH_MARKER", b"MP_PERSISTENCE_FAULT_AFTER",
                b"MP_TEST_SUBMIT_WRITE_LIMIT_BYTES"]
# Every crash-boundary name (including the AUD-P3-03 pre-commit boundaries)
# must be absent from the distribution binary and present in the instrumented
# one.
HOOK_STRINGS += [n.encode() for n in (
    "before_admission_commit", "after_admission_commit",
    "admission_after_writes_before_commit",
    "before_intention_commit", "intention_after_writes_before_commit",
    "after_intention_commit_before_transmission",
    "before_outcome_commit", "outcome_after_writes_before_commit", "after_outcome_commit",
    "chain_evidence_after_writes_before_commit", "after_chain_evidence_commit",
    "before_archive_commit", "archive_after_writes_before_commit", "after_archive_commit",
    "before_epoch_reservation_commit", "epoch_reservation_after_writes_before_commit",
    "after_epoch_reservation_commit", "during_schema_init_before_commit",
    "during_migration_before_commit")]
# Only symbols the server references are linked from the static library.
HOOK_SYMBOLS = ["test_support::HttpWriteFault"]
BOUNDARY = "after_epoch_reservation_commit"
checks = 0


def check(ok, why):
    global checks
    checks += 1
    if not ok:
        raise AssertionError(why)


def symbols(binary):
    nm = shutil.which("nm")
    if nm is None:
        return None
    out = subprocess.run([nm, "-C", str(binary)], capture_output=True, text=True)
    return out.stdout


def run_with_boundary(binary):
    tmp = pathlib.Path(tempfile.mkdtemp(prefix="mp006r3_hooks_"))
    try:
        marker = tmp / "marker.txt"
        log = tmp / "server.log"
        env = {"PATH": "/usr/bin:/bin", "MP_CRASH_BOUNDARY": BOUNDARY,
               "MP_CRASH_MARKER": str(marker)}
        fixtures = pathlib.Path(__file__).resolve().parent / "fixtures"
        args = [str(binary), "--mock-mode", "--bind", "127.0.0.1", "--port", "0",
                "--fixture-dir", str(fixtures),
                "--persistence-enabled", "--persistence-database-path", str(tmp / "db.sqlite"),
                "--persistence-wal-mode", "--persistence-synchronous-full",
                "--log-level", "info"]
        with open(log, "w") as logf:
            proc = harness_processes.spawn(args, stdout=logf, stderr=logf, env=env)
        deadline = time.monotonic() + 8
        listened = False
        while time.monotonic() < deadline:
            if '"event":"listening"' in log.read_text(errors="replace"):
                listened = True
                break
            if proc.poll() is not None:
                break
            time.sleep(0.02)
        rc = proc.poll()
        harness_processes.reap(proc)
        return {"listened": listened, "rc": rc, "marker": marker.exists()}
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


def main():
    dist_bytes = DIST.read_bytes()
    instr_bytes = INSTR.read_bytes()
    for s in HOOK_STRINGS:
        check(s not in dist_bytes, f"distribution binary contains hook string {s!r}")
        check(s in instr_bytes, f"instrumented binary lacks hook string {s!r} (probe control)")
    dist_syms, instr_syms = symbols(DIST), symbols(INSTR)
    if dist_syms is not None:
        for sym in HOOK_SYMBOLS:
            check(sym not in dist_syms, f"distribution binary exports instrumented symbol {sym}")
            check(sym in instr_syms, f"instrumented binary lacks symbol {sym} (probe control)")
    else:
        print("NOTE: nm unavailable; symbol probe NOT RUN (string probe ran)")

    d = run_with_boundary(DIST)
    print("distribution with MP_CRASH_BOUNDARY:", d)
    check(d["listened"] and not d["marker"] and d["rc"] is None,
          "distribution server ignores MP_CRASH_BOUNDARY")
    i = run_with_boundary(INSTR)
    print("instrumented with MP_CRASH_BOUNDARY:", i)
    check(not i["listened"] and i["marker"] and i["rc"] == -signal.SIGKILL,
          "instrumented server honors MP_CRASH_BOUNDARY (SIGKILL at boundary)")
    print(f"hook-isolation: {checks} checks passed")
    return 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except AssertionError as e:
        print("FAIL:", e)
        sys.exit(1)
    finally:
        harness_processes.reap_all()
