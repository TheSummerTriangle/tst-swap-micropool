#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 TST Swap MicroPool contributors
"""MP-006-AUDIT-001 characterization: restart nonce safety is opt-in.

persistence_enabled defaults to false (include/tst/micropool/server_config.hpp).
Without --persistence-enabled the allocator is constructed from
config nonce_epoch/nonce_first_sequence (defaults 0/1) on every start
(src/server.cpp allocator selection), so two consecutive default lifetimes
against the same template issue identical nonce8 values and identical pre_pow.

ADOPTED (MP-006-R3) from audit commit 57c1268 (upstream SHA-256 in
tests/audit/UPSTREAM-SHA256SUMS). R3 refuses mock submission without
persistence unless --volatile-mock-submission is given, so the adopted probe
adds that flag and drops the persistent floor "--nonce-epoch 0": the default
volatile lifetime must draw a fresh epoch, which is what is checked.

Usage: aud_persistence_disabled_nonce.py <server> <tests/fixtures> <repo/tests>
Exit 1 = identical nonce8/pre_pow re-issued across default restarts.
"""
import pathlib
import sys

sys.path.insert(0, sys.argv[3])
sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import mock_swap_rpc  # noqa: E402
import audit_support as A  # noqa: E402

A.configure(sys.argv[1], sys.argv[2])


class NoPersistencePool(A.Pool):
    def args(self, rpc_port, extra=None, first_sequence=None):
        a = super().args(rpc_port, extra, None)
        i = a.index("--persistence-enabled")
        # drop --persistence-enabled and its persistence-only companions
        drop = {"--persistence-enabled", "--persistence-wal-mode",
                "--persistence-synchronous-full", "--persistence-integrity-check-on-open"}
        out, skip = [], False
        for tok in a:
            if skip:
                skip = False
                continue
            if tok == "--persistence-database-path":
                skip = True
                continue
            if tok in drop:
                continue
            out.append(tok)
        assert i > 0
        j = out.index("--nonce-epoch")
        del out[j:j + 2]  # default volatile epoch (no explicit epoch)
        out.append("--volatile-mock-submission")
        return out


def lifetime(pool, rpc_port, n=3):
    before = pool.listening_count()
    proc = pool.start(rpc_port, first_sequence=None)
    assert pool.wait_listening(before), pool.text()[-1500:]
    issued = []
    for _ in range(n):
        m = A.Miner(pool.listening_port())
        job = m.job()
        m.close()
        issued.append((A.split_nonce8(A.nonce8_of(job)), job["pre_pow"]))
    pool.stop(proc)
    return issued


def main():
    node = mock_swap_rpc.MockSwapNode(A.fixture)
    hs, ht, rpc_port = mock_swap_rpc.start_mock_server(node, 0)
    pool = NoPersistencePool("nopersist")
    try:
        lt1 = lifetime(pool, rpc_port)
        lt2 = lifetime(pool, rpc_port)
        print("persistence_db_created:", pool.db.exists())
        print("lifetime1 (epoch,seq):", [x[0] for x in lt1])
        print("lifetime2 (epoch,seq):", [x[0] for x in lt2])
        same_nonce = {x[0] for x in lt1} & {x[0] for x in lt2}
        same_prepow = {x[1] for x in lt1} & {x[1] for x in lt2}
        print(f"reissued_nonce8={len(same_nonce)} identical_pre_pow={len(same_prepow)}")
    finally:
        A.kill_all_children()
        pool.cleanup()
        mock_swap_rpc.stop_mock_server(hs, ht)
    reproduced = bool(same_prepow)
    print("RESULT " + ("REPRODUCED: default (persistence disabled) restarts re-issue identical work"
                       if reproduced else "not reproduced"))
    return 1 if reproduced else 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    finally:
        A.kill_all_children()
