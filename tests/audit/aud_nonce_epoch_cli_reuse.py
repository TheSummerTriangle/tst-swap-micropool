#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 TST Swap MicroPool contributors
"""AUD-P0-01 regression: executable --nonce-epoch with a fresh persistent
database issues work in an epoch the database never reserved; the first
restart reserves that same epoch again and re-issues identical nonce8 values.

Invariant (MP-006 Audit D): every process lifetime issues mining nonces only
from a durably reserved, never-previously-used epoch.

ADOPTED (MP-006-R3) from audit commit 57c1268; see audit_support.py for the
only adaptations. Upstream SHA-256 in tests/audit/UPSTREAM-SHA256SUMS.

Usage: aud_nonce_epoch_cli_reuse.py <mp-micropool-server> <tests/fixtures> <repo/tests>
Exit 0 = defect NOT present (invariant holds), exit 1 = defect reproduced.
"""
import pathlib
import sys

sys.path.insert(0, sys.argv[3])
sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import mock_swap_rpc  # noqa: E402
import audit_support as A  # noqa: E402

A.configure(sys.argv[1], sys.argv[2])


def lifetime(pool, rpc_port, extra, first_sequence, jobs=3):
    before = pool.listening_count()
    proc = pool.start(rpc_port, extra=extra, first_sequence=first_sequence)
    assert pool.wait_listening(before), "server did not listen:\n" + pool.text()[-2000:]
    miner = A.Miner(pool.listening_port())
    nonces = []
    pre_pows = []
    for _ in range(jobs):
        job = miner.job()
        assert job is not None, "no job"
        nonces.append(A.nonce8_of(job))
        pre_pows.append(job["pre_pow"])
        # Force a fresh job identity by reconnecting (fresh session).
        miner.close()
        miner = A.Miner(pool.listening_port())
    miner.close()
    pool.stop(proc)
    epoch_row = pool.scalar("SELECT epoch FROM nonce_epoch WHERE key='current'")
    return nonces, pre_pows, epoch_row


def run(label, extra_first, extra_restart):
    node = mock_swap_rpc.MockSwapNode(A.fixture)
    hs, ht, rpc_port = mock_swap_rpc.start_mock_server(node, 0)
    pool = A.Pool(label)
    try:
        n1, p1, db_epoch_1 = lifetime(pool, rpc_port, extra_first, None)
        n2, p2, db_epoch_2 = lifetime(pool, rpc_port, extra_restart, None)
        print(f"[{label}] lifetime-1 issued (epoch,seq): "
              f"{[A.split_nonce8(n) for n in n1]}; durable epoch row after run: {db_epoch_1}")
        print(f"[{label}] lifetime-2 issued (epoch,seq): "
              f"{[A.split_nonce8(n) for n in n2]}; durable epoch row after run: {db_epoch_2}")
        reused = sorted(set(n1) & set(n2))
        same_prepow = sorted(set(p1) & set(p2))
        print(f"[{label}] reused nonce8 across lifetimes: "
              f"{[A.split_nonce8(n) for n in reused]}")
        print(f"[{label}] identical pre_pow work units across lifetimes: {len(same_prepow)}")
        print(f"[{label}] submit requests observed by mock daemon: {len(node.submit_ledger)}")
        return len(reused), len(same_prepow)
    finally:
        A.kill_all_children()
        mock_swap_rpc.stop_mock_server(hs, ht)
        pool.cleanup()


def main():
    # Positive control: default configuration (epoch 0) must not reuse.
    ctl_reused, ctl_prepow = run("control_default_epoch", [], [])
    # Defect probe: operator passes the ordinary executable --nonce-epoch flag
    # on the first (fresh database) lifetime; restart uses the same command.
    bug_reused, bug_prepow = run("cli_nonce_epoch_1", ["--nonce-epoch", "1"],
                                 ["--nonce-epoch", "1"])
    print(f"RESULT control_reused={ctl_reused} probe_reused={bug_reused} "
          f"probe_identical_prepow={bug_prepow}")
    if ctl_reused != 0:
        print("CONTROL FAILED: default configuration reused nonce8")
        return 2
    return 1 if bug_reused > 0 else 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    finally:
        A.kill_all_children()
