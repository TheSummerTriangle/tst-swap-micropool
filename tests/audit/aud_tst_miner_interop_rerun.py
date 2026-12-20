#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 TST Swap MicroPool contributors
"""MP-006-AUDIT-001 independent re-execution of the R2 TST Miner interop check.

Runs the unmodified, pre-built TST Miner protocol test binary (read-only; no
build, no checkout change, CPU-only recorder solver, loopback only) against an
ephemeral audit MicroPool on a kernel-assigned loopback port backed by the
loopback mock Swap RPC.

Usage: aud_tst_miner_interop_rerun.py <server> <tests/fixtures> <repo/tests> <tst-stratum-tests>
"""
import hashlib
import re
import pathlib
import subprocess
import sys

sys.path.insert(0, sys.argv[3])
sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import mock_swap_rpc  # noqa: E402
import audit_support as A  # noqa: E402

A.configure(sys.argv[1], sys.argv[2])
MINER_TEST = sys.argv[4]


def main():
    print("tst_stratum_tests_sha256=" + hashlib.sha256(open(MINER_TEST, "rb").read()).hexdigest())
    failures = 0
    for mode in ("--test-live-transport", "--test-live-pipeline"):
        node = mock_swap_rpc.MockSwapNode(A.fixture)
        hs, ht, rpc_port = mock_swap_rpc.start_mock_server(node, 0)
        pool = A.Pool("interop" + mode.replace("-", "_"))
        try:
            before = pool.listening_count()
            proc = pool.start(rpc_port)
            assert pool.wait_listening(before), pool.text()[-1500:]
            # Readiness gate: connect only after a template is published (the
            # R2 receipt shows template_publications=1 before login).
            assert A.wait_for(lambda: 'template_published' in pool.text(), 10.0)
            port = pool.listening_port()
            r = subprocess.run([MINER_TEST, mode, str(port)], capture_output=True,
                               text=True, timeout=60, cwd=str(pool.tmp))
            text = pool.text()
            pool.stop(proc)
            text = pool.text()
            logins = max([int(x) for x in re.findall(r'"login_ok":(\d+)', text)] or [0])
            submits = len(node.submit_ledger)
            print(f"{mode} pool_port={port} rc={r.returncode} stdout={r.stdout.strip()!r} "
                  f"stderr={r.stderr.strip()[:300]!r} mock_submit_ledger={submits} "
                  f"login_ok_metric={logins}")
            failures += int(r.returncode != 0 or submits != 0)
        finally:
            A.kill_all_children()
            pool.cleanup()
            mock_swap_rpc.stop_mock_server(hs, ht)
    print("RESULT " + ("PASS" if failures == 0 else f"FAIL failures={failures}"))
    return 1 if failures else 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    finally:
        A.kill_all_children()
