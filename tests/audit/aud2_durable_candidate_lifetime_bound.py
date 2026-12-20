#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 TST Swap MicroPool contributors
"""MP-006-AUDIT-002 / N-02: the durable candidate identity bound is a
lifetime-of-database bound that retention cannot free.

Archival (cmd_archive_candidate) keeps the candidate row (archived=1); the
durable candidate bound and its soft-limit reserve count every candidate row
(SELECT COUNT(*) FROM candidates, durable.candidates), so archived rows
consume capacity forever. Hypothesis: once --persistence-max-candidates minus
--persistence-admission-reserve candidates have EVER been admitted, mining
pauses (durable_candidate_capacity_reserve) and neither retention nor restart
clears it, the AUD-P1-04 failure mode moved from the hot ledger to the
durable tier (default 10,000; maximum 1,000,000).

Scale: probe uses --persistence-max-candidates 2 --persistence-admission-reserve 1
(soft limit after one lifetime candidate) so one historical fixture block
suffices. Control: same scenario with default persistence bounds.

Usage: aud2_durable_candidate_lifetime_bound.py <r3-server> <fixtures> <repo/tests>
Exit 0 = mining resumes after retention (invariant holds), 1 = permanent pause reproduced, 2 = control failed.
"""
import pathlib
import sys

sys.path.insert(0, sys.argv[3])
sys.path.insert(0, str(pathlib.Path(sys.argv[3]) / "audit"))
import mock_swap_rpc  # noqa: E402
import audit_support as A  # noqa: E402

A.configure(sys.argv[1], sys.argv[2])


def ev(name):
    return '"event":"%s"' % name


def scenario(label, extra):
    node = mock_swap_rpc.MockSwapNode(A.fixture)
    hs, ht, rpc_port = mock_swap_rpc.start_mock_server(node, 0)
    pool = A.Pool(label)
    out = {}
    try:
        before = pool.listening_count()
        proc = pool.start(rpc_port, extra=extra)
        assert pool.wait_listening(before), pool.text()[-1500:]
        miner = A.Miner(pool.listening_port())
        job = miner.job()
        assert job is not None, "lifetime 1 received no job"
        miner.submit_fixture(job)
        out["lt1_accepted"] = A.wait_for(lambda: ev("daemon_accepted") in pool.text(), 10.0)
        node.advance_synthetic(61)
        out["lt1_matured"] = A.wait_for(lambda: ev("block_matured") in pool.text(), 10.0)
        out["lt1_archived"] = A.wait_for(lambda: ev("candidate_archived") in pool.text(), 10.0)
        A.wait_for(lambda: False, 1.5)  # let the dynamic pause settle
        t = pool.text()
        out["lt1_pause_reasons"] = sorted({l.split('"reason":"')[1].split('"')[0]
                                           for l in t.splitlines()
                                           if ev("mining_paused") in l and '"reason":"' in l})
        out["lt1_last_pause_event"] = ("resumed" if t.rfind(ev("mining_resumed")) > t.rfind(ev("mining_paused"))
                                       else "paused" if ev("mining_paused") in t else "never_paused")
        miner.close()
        pool.stop(proc)
        out["db_candidates"] = pool.scalar("SELECT COUNT(*) FROM candidates")
        out["db_archived"] = pool.scalar("SELECT COUNT(*) FROM candidates WHERE archived=1")
        out["db_hot"] = pool.scalar("SELECT COUNT(*) FROM candidates WHERE archived=0")
        mock_swap_rpc.stop_mock_server(hs, ht)
        node = mock_swap_rpc.MockSwapNode(A.fixture)
        hs, ht, rpc_port = mock_swap_rpc.start_mock_server(node, 0)
        for lt in (2, 3):
            text_before = len(pool.text())
            before = pool.listening_count()
            proc = pool.start(rpc_port, extra=extra)
            assert pool.wait_listening(before), pool.text()[-1500:]
            A.wait_for(lambda: ev("template_published") in pool.text()[text_before:], 8.0)
            m = A.Miner(pool.listening_port())
            got = m.job(timeout=3.0)
            m.close()
            pool.stop(proc)
            tail = pool.text()[text_before:]
            out[f"lt{lt}_job_issued"] = got is not None
            out[f"lt{lt}_durable_reserve_pause"] = "durable_candidate_capacity_reserve" in tail
        out["submits"] = len(node.submit_ledger)
    finally:
        A.kill_all_children()
        pool.cleanup()
        mock_swap_rpc.stop_mock_server(hs, ht)
    return out


def main():
    base = ["--max-block-candidates", "4", "--archive-hold-ms", "50"]
    ctl = scenario("control_default_durable_bounds", base)
    print("control (default --persistence-max-candidates 10000):", ctl)
    probe = scenario("probe_durable_bound_2_reserve_1",
                     base + ["--persistence-max-candidates", "2",
                             "--persistence-admission-reserve", "1"])
    print("probe (--persistence-max-candidates 2, reserve 1):", probe)
    if not (ctl["lt1_archived"] and ctl["lt2_job_issued"] and ctl["lt3_job_issued"]):
        print("CONTROL FAILED")
        return 2
    if not (probe["lt1_accepted"] and probe["lt1_archived"]):
        print("PROBE PRECONDITION FAILED (block not archived)")
        return 2
    rep = (not probe["lt2_job_issued"] and not probe["lt3_job_issued"]
           and probe["lt2_durable_reserve_pause"] and probe["db_hot"] == 0)
    print("RESULT " + ("REPRODUCED: zero hot candidates, one archived row, mining paused "
                       "permanently by the durable candidate reserve across restarts"
                       if rep else "not reproduced"))
    return 1 if rep else 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    finally:
        A.kill_all_children()
