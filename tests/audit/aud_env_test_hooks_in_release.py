#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 TST Swap MicroPool contributors
"""AUD-P2 regression: environment-controlled test hooks are live in the
ordinary (Release) server executable.

MP_PERSISTENCE_FAULT_AFTER=0 injects a persistence critical failure on the
first durable command; MP_CRASH_BOUNDARY=<name> SIGKILLs the process at a
named durability boundary (and appends to MP_CRASH_MARKER if set). Neither is
gated by a build option, configuration flag or test hook interface.

ADOPTED (MP-006-R3) from audit commit 57c1268; see audit_support.py for the
only adaptations. Upstream SHA-256 in tests/audit/UPSTREAM-SHA256SUMS.

Usage: aud_env_test_hooks_in_release.py <server> <tests/fixtures> <repo/tests>
Exit 1 = hooks honored by the binary (defect reproduced), 0 = ignored.
"""
import pathlib
import signal
import sys

sys.path.insert(0, sys.argv[3])
sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import mock_swap_rpc  # noqa: E402
import audit_support as A  # noqa: E402

A.configure(sys.argv[1], sys.argv[2])


def main():
    node = mock_swap_rpc.MockSwapNode(A.fixture)
    hs, ht, rpc_port = mock_swap_rpc.start_mock_server(node, 0)
    honored = 0
    try:
        # Crash boundary hook: startup boundary reached on every start.
        pool = A.Pool("env_crash_boundary")
        proc = pool.start(rpc_port, env_extra={
            "MP_CRASH_BOUNDARY": "after_epoch_reservation_commit"})
        try:
            rc = proc.wait(timeout=8)
        except Exception:
            rc = None
        killed = rc == -signal.SIGKILL
        print(f"MP_CRASH_BOUNDARY=after_epoch_reservation_commit -> rc={rc} "
              f"(SIGKILL={killed}), listened={pool.listening_count() > 0}")
        honored += int(killed)
        pool.cleanup()

        # Persistence fault injection: first durable command fails -> mining paused.
        pool = A.Pool("env_fault_after")
        before = pool.listening_count()
        proc = pool.start(rpc_port, env_extra={"MP_PERSISTENCE_FAULT_AFTER": "0"})
        assert pool.wait_listening(before), pool.text()[-1500:]
        miner = A.Miner(pool.listening_port())
        job = miner.job()
        miner.submit_fixture(job)
        injected = A.wait_for(
            lambda: "injected_persistence_storage_failure" in pool.text(), 8.0)
        miner.close()
        pool.stop(proc)
        print(f"MP_PERSISTENCE_FAULT_AFTER=0 -> injected failure logged={injected}, "
              f"mock submits={len(node.submit_ledger)}")
        honored += int(injected)
        pool.cleanup()
    finally:
        A.kill_all_children()
        mock_swap_rpc.stop_mock_server(hs, ht)
    print(f"RESULT env_hooks_honored={honored}/2")
    return 1 if honored else 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    finally:
        A.kill_all_children()
