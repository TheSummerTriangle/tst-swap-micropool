#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 TST Swap MicroPool contributors
"""AUD-P1-02 regression: advertised persistence storage bounds are not
enforced on the write path; recovery enforces some of them, so a database
that a running process legitimately grew past a bound cannot be reopened.

Probe A: --persistence-max-total-chain-evidence 1. One block is confirmed and
matured in a single lifetime (two lifecycle transitions => two evidence rows).
Expected (bounded storage): the second write is refused / latched before it
commits, and the database remains reopenable. Observed: both rows commit and
the next start fails closed ("exceeds configured storage bound").

Probe B: --persistence-max-chain-evidence-per-candidate 1 (never referenced by
the write path or recovery): two rows for one candidate commit and the bound is
silently ignored.

ADOPTED (MP-006-R3) from audit commit 57c1268; see audit_support.py for the
only adaptations. Upstream SHA-256 in tests/audit/UPSTREAM-SHA256SUMS.

Usage: aud_storage_bounds_unenforced.py <server> <tests/fixtures> <repo/tests>
Exit 0 = bounds enforced, 1 = defect reproduced, 2 = setup failure.
"""
import pathlib
import sys

sys.path.insert(0, sys.argv[3])
sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import mock_swap_rpc  # noqa: E402
import audit_support as A  # noqa: E402

A.configure(sys.argv[1], sys.argv[2])


def probe(label, extra):
    node = mock_swap_rpc.MockSwapNode(A.fixture)
    hs, ht, rpc_port = mock_swap_rpc.start_mock_server(node, 0)
    pool = A.Pool(label)
    try:
        before = pool.listening_count()
        proc = pool.start(rpc_port, extra=extra)
        if not pool.wait_listening(before):
            text = pool.text()
            # ADOPTED (R3-C): a bound that could never record one block
            # lifecycle is refused at startup, before any database write.
            return {"refused_at_startup": "config error" in text,
                    "db_created": pool.db.exists(),
                    "setup_error": text[-600:]}
        miner = A.Miner(pool.listening_port())
        job = miner.job()
        if job is None:
            return {"setup_error": "no job issued:\n" + pool.text()[-1500:]}
        miner.submit_fixture(job)
        A.wait_for(lambda: "block_confirmed" in pool.text(), 10.0)
        node.advance_synthetic(61)
        A.wait_for(lambda: "block_matured" in pool.text(), 10.0)
        miner.close()
        pool.stop(proc)
        res = {
            "evidence_rows": pool.scalar("SELECT COUNT(*) FROM chain_evidence"),
            "state": pool.scalar("SELECT lifecycle_state FROM candidates"),
            "saturation_latch": pool.scalar(
                "SELECT storage_saturated FROM safety_state WHERE id=1"),
        }
        before = pool.listening_count()
        proc = pool.start(rpc_port, extra=extra)
        res["restart_listened"] = pool.wait_listening(before, 6.0)
        if res["restart_listened"]:
            pool.stop(proc)
        else:
            try:
                res["restart_rc"] = proc.wait(timeout=5)
            except Exception:
                res["restart_rc"] = None
        errs = [l for l in A.read_lines(pool.log) if "start error" in l]
        res["restart_error"] = errs[-1] if errs else ""
        res["submits"] = len(node.submit_ledger)
        return res
    finally:
        A.kill_all_children()
        mock_swap_rpc.stop_mock_server(hs, ht)
        pool.cleanup()


def enforced_by_refusal(r):
    return r.get("refused_at_startup") is True and r.get("db_created") is False


def boundary_ok(r, bound):
    return ("setup_error" not in r and r["evidence_rows"] == 2 and
            r["evidence_rows"] <= bound and r["restart_listened"] and r["submits"] == 1)


def main():
    a = probe("total_chain_evidence_bound_1",
              ["--persistence-max-total-chain-evidence", "1"])
    print("PROBE A (--persistence-max-total-chain-evidence 1):", a)
    b = probe("per_candidate_evidence_bound_1",
              ["--persistence-max-chain-evidence-per-candidate", "1"])
    print("PROBE B (--persistence-max-chain-evidence-per-candidate 1):", b)
    # ADOPTED boundary probes (smallest accepted values with the default
    # persistence_admission_reserve 2): total 2*8+2 = 18, per-candidate 8.
    a2 = probe("total_chain_evidence_bound_18",
               ["--persistence-max-total-chain-evidence", "18"])
    print("PROBE A' (--persistence-max-total-chain-evidence 18):", a2)
    b2 = probe("per_candidate_evidence_bound_8",
               ["--persistence-max-chain-evidence-per-candidate", "8"])
    print("PROBE B' (--persistence-max-chain-evidence-per-candidate 8):", b2)
    if not (enforced_by_refusal(a) or "evidence_rows" in a) or \
            not (enforced_by_refusal(b) or "evidence_rows" in b):
        return 2
    a_bug = (not enforced_by_refusal(a)) and a["evidence_rows"] > 1 and not a["restart_listened"]
    b_bug = (not enforced_by_refusal(b)) and b["evidence_rows"] > 1
    a2_bug = not boundary_ok(a2, 18)
    b2_bug = not boundary_ok(b2, 8)
    print(f"RESULT total_bound_written_past_then_unrecoverable={a_bug} "
          f"per_candidate_bound_ignored={b_bug} "
          f"boundary_total_18_failed={a2_bug} boundary_per_candidate_8_failed={b2_bug}")
    return 1 if (a_bug or b_bug or a2_bug or b2_bug) else 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    finally:
        A.kill_all_children()
