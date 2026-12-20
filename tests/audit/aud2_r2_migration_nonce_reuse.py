#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 TST Swap MicroPool contributors
"""MP-006-R4 / N-01: real R2 -> R4 migration nonce-provenance regression.

Adopted from MP-006-AUDIT-002 (PR #14, b710b07,
docs/receipts/mp-006-audit-002/regressions/aud2_r2_migration_nonce_reuse.py),
which reproduced the defect against R3 82c50ef. The R4 fix does not trust the
R2 schema: a schema-v2 database is refused unless the operator acknowledges
the legacy history and supplies a nonce floor strictly above every epoch the
database ever used. This regression proves:

  * refusal without provenance (exit before listening / before any epoch),
  * a supported upgrade with the correct floor (R2 --nonce-epoch 3 -> floor 4)
    issues no R2 nonce8 or pre_pow work unit again across three R4 lifetimes,
  * the control (R2 default -> floor 0) also issues no reused work.

Usage: aud2_r2_migration_nonce_reuse.py <r2-server> <r4-server> <fixtures> <repo/tests> <repo/tests/audit>
Exit 0 = invariant holds, 1 = reuse reproduced, 2 = control failed.
"""
import sys

sys.path.insert(0, sys.argv[4])
sys.path.insert(0, sys.argv[5])
import mock_swap_rpc  # noqa: E402
import audit_support as A  # noqa: E402

R2, R4 = sys.argv[1], sys.argv[2]
A.configure(R4, sys.argv[3])


class P(A.Pool):
    server = R4

    def args(self, rpc_port, extra=None, first_sequence=None):
        a = super().args(rpc_port, None, None)
        a[0] = str(self.server)
        i = a.index("--nonce-epoch")  # drop the harness floor: operator default
        del a[i:i + 2]
        return a + list(extra or [])


def provenance(floor):
    return ["--persistence-acknowledge-legacy-migration",
            "--persistence-legacy-migration-nonce-floor", str(floor)]


def lifetime(pool, rpc_port, server, extra, jobs=3):
    pool.server = server
    before = pool.listening_count()
    proc = pool.start(rpc_port, extra=extra, first_sequence=None)
    assert pool.wait_listening(before), "server did not listen:\n" + pool.text()[-2000:]
    nonces, pre_pows = [], []
    for _ in range(jobs):
        m = A.Miner(pool.listening_port())
        job = m.job()
        assert job is not None, "no job"
        nonces.append(A.nonce8_of(job))
        pre_pows.append(job["pre_pow"])
        m.close()
    pool.stop(proc)
    row = pool.rows("SELECT epoch, next_sequence FROM nonce_epoch WHERE key='current'")
    ver = pool.scalar("SELECT value FROM metadata WHERE key='schema_version'")
    return nonces, pre_pows, row, ver


def run(label, r2_extra, r4_floor):
    node = mock_swap_rpc.MockSwapNode(A.fixture)
    hs, ht, rpc_port = mock_swap_rpc.start_mock_server(node, 0)
    pool = P(label)
    try:
        lts = [("R2", R2, r2_extra)] + [("R4", R4, provenance(r4_floor))] * 3
        issued = []
        for i, (name, srv, extra) in enumerate(lts, 1):
            n, p, row, ver = lifetime(pool, rpc_port, srv, extra)
            issued.append((name, n, p))
            print(f"[{label}] lifetime {i} ({name}{' ' + ' '.join(extra) if extra else ''}): "
                  f"issued (epoch,seq)={[A.split_nonce8(x) for x in n]} "
                  f"durable nonce_epoch row after stop={row} schema_version={ver}")
        r2n, r2p = set(issued[0][1]), set(issued[0][2])
        reused = set()
        same_pp = set()
        for name, n, p in issued[1:]:
            reused |= r2n & set(n)
            same_pp |= r2p & set(p)
        print(f"[{label}] R2 nonce8 re-issued by R4: {sorted(A.split_nonce8(x) for x in reused)}")
        print(f"[{label}] identical pre_pow work units R2 vs R4: {len(same_pp)}")
        print(f"[{label}] mock submits: {len(node.submit_ledger)}")
        return len(reused), len(same_pp)
    finally:
        A.kill_all_children()
        mock_swap_rpc.stop_mock_server(hs, ht)
        pool.cleanup()


def expect_refusal(label, r2_extra):
    """The same R2 database, opened without provenance, must fail closed."""
    node = mock_swap_rpc.MockSwapNode(A.fixture)
    hs, ht, rpc_port = mock_swap_rpc.start_mock_server(node, 0)
    pool = P(label)
    try:
        pool.server = R2
        before = pool.listening_count()
        proc = pool.start(rpc_port, extra=r2_extra, first_sequence=None)
        assert pool.wait_listening(before), "R2 did not listen:\n" + pool.text()[-2000:]
        for _ in range(3):
            m = A.Miner(pool.listening_port())
            assert m.job() is not None, "R2 issued no job"
            m.close()
        pool.stop(proc)
        text_before = len(pool.text())
        pool.server = R4
        proc = pool.start(rpc_port, extra=[], first_sequence=None)
        exited = A.wait_for(lambda: proc.poll() is not None, 8.0)
        pool.stop(proc)
        tail = pool.text()[text_before:]
        refused = (exited and proc.returncode != 0 and
                   ("unsafe_migration_refused" in tail or
                    "no trustworthy nonce provenance" in tail) and
                   '"event":"listening"' not in tail and
                   '"event":"nonce_reservation"' not in tail)
        print(f"[{label}] R4 without provenance: exited={exited} "
              f"rc={proc.returncode} refused={refused}")
        return refused
    finally:
        A.kill_all_children()
        mock_swap_rpc.stop_mock_server(hs, ht)
        pool.cleanup()


def main():
    c_r, c_p = run("control_r2_default", [], 0)
    p_r, p_p = run("probe_r2_nonce_epoch_3", ["--nonce-epoch", "3"], 4)
    refused = expect_refusal("refusal_r2_nonce_epoch_3", ["--nonce-epoch", "3"])
    print(f"RESULT control_reused={c_r} probe_reused={p_r} "
          f"probe_identical_prepow={p_p} refusal={refused}")
    if c_r != 0 or c_p != 0:
        print("CONTROL FAILED")
        return 2
    if p_r or p_p:
        print("REPRODUCED: R4 re-issues R2 work identities after migration")
        return 1
    if not refused:
        print("REFUSAL MISSING: R4 opened a legacy database without provenance")
        return 1
    print("N-01 CLOSED: unsafe legacy migration refused; supported upgrade never reuses work")
    return 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    finally:
        A.kill_all_children()
