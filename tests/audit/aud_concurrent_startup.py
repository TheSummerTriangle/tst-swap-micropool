#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 TST Swap MicroPool contributors
"""MP-006 Audit F: independent concurrent-process startup exclusion.

Case 1: process A holds the database; process B starts on the same path.
Case 2: N trials of A and B launched simultaneously on a fresh path.
Case 3: A is SIGKILLed while holding the lock; B must take over (WAL recovery).

Records exit codes, time-to-fail and the exact diagnostic/classification so
lock contention can be distinguished from database corruption.

ADOPTED (MP-006-R3) from audit commit 57c1268; see audit_support.py for the
only adaptations. Upstream SHA-256 in tests/audit/UPSTREAM-SHA256SUMS.

Usage: aud_concurrent_startup.py <server> <tests/fixtures> <repo/tests>
Exit 0 = exclusion holds in every trial (classification reported separately),
1 = two processes concurrently owned one database.
"""
import json
import os
import pathlib
import signal
import sys
import time

sys.path.insert(0, sys.argv[3])
sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import mock_swap_rpc  # noqa: E402
import audit_support as A  # noqa: E402

A.configure(sys.argv[1], sys.argv[2])


class SharedDbPool(A.Pool):
    """Second handle on the same database with its own log file."""

    def __init__(self, name, db, log_name):
        super().__init__(name)
        self.db = db
        self.log = db.parent / log_name


def start_error(pool):
    errs = [l for l in A.read_lines(pool.log) if "start error" in l]
    return errs[-1] if errs else ""


def main():
    node = mock_swap_rpc.MockSwapNode(A.fixture)
    hs, ht, rpc_port = mock_swap_rpc.start_mock_server(node, 0)
    violations = 0
    report = {}
    try:
        # Case 1
        a = A.Pool("holder")
        b = SharedDbPool("contender", a.db, "contender.log")
        pa = a.start(rpc_port)
        assert a.wait_listening(0), a.text()[-1500:]
        t0 = time.monotonic()
        pb = b.start(rpc_port)
        b_listened = b.wait_listening(0, 9.0)
        try:
            rc_b = pb.wait(timeout=8)
        except Exception:
            rc_b = None
        report["case1"] = {
            "contender_listened": b_listened,
            "contender_rc": rc_b,
            "contender_time_to_exit_s": round(time.monotonic() - t0, 3),
            "contender_diagnostic": start_error(b),
            "holder_still_running": pa.poll() is None,
        }
        if b_listened:
            violations += 1
        # Case 3 (reuse A's database): SIGKILL holder, contender takes over.
        os.killpg(os.getpgid(pa.pid), signal.SIGKILL)
        pa.wait(timeout=3)
        c = SharedDbPool("takeover", a.db, "takeover.log")
        pc = c.start(rpc_port)
        took_over = c.wait_listening(0, 8.0)
        report["case3"] = {"takeover_listened_after_sigkill": took_over,
                           "takeover_diagnostic": start_error(c)}
        if took_over:
            c.stop(pc)
        a.cleanup()

        # Case 2
        trials = []
        for i in range(10):
            x = A.Pool(f"race{i}")
            y = SharedDbPool(f"race{i}b", x.db, "race_b.log")
            px = x.start(rpc_port)
            py = y.start(rpc_port)
            A.wait_for(lambda: (x.listening_count() + y.listening_count() >= 1 and
                                (px.poll() is not None or py.poll() is not None)), 12.0)
            time.sleep(0.3)
            both = x.listening_count() >= 1 and y.listening_count() >= 1 and \
                px.poll() is None and py.poll() is None
            winners = int(x.listening_count() >= 1 and px.poll() is None) + \
                int(y.listening_count() >= 1 and py.poll() is None)
            loser_diag = start_error(y) or start_error(x)
            trials.append({"trial": i, "winners": winners, "both_running": both,
                           "loser_diagnostic": loser_diag[:220]})
            if both:
                violations += 1
            for p, pool in ((px, x), (py, y)):
                if p.poll() is None:
                    pool.stop(p)
            x.cleanup()
        report["case2"] = trials
    finally:
        A.kill_all_children()
        mock_swap_rpc.stop_mock_server(hs, ht)
    print(json.dumps(report, indent=2))
    classified = {}
    for t in report.get("case2", []):
        d = t["loser_diagnostic"]
        key = ("lock_contention" if "exclusive lock" in d else
               "pragma_verification(classified database_corrupt)" if "PRAGMA verification" in d else
               "other:" + d[:80])
        classified[key] = classified.get(key, 0) + 1
    print("RESULT violations=%d case1_contender_diag=%r race_classifications=%s" %
          (violations, report["case1"]["contender_diagnostic"][:160], classified))
    return 1 if violations else 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    finally:
        A.kill_all_children()
