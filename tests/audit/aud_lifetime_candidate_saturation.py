#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 TST Swap MicroPool contributors
"""MP-006-AUDIT-001 regression: candidate ledger capacity is a lifetime-of-
database bound with no retention, so mining pauses permanently and restarts
cannot clear it.

The controller never retires terminal (accepted/confirmed/matured/orphaned)
candidates; recovery restores every persisted candidate; restore latches
storage saturation when restored count >= --max-block-candidates
(src/block_submission.cpp restore_from_recovery). The server then issues no
jobs (issue_job_for returns empty while mining_paused()).

Scale: production default --max-block-candidates 64. The probe uses 1 so a
single historical-fixture block reproduces the condition; the control uses the
default with the same single block.

ADOPTED (MP-006-R3) from audit commit 57c1268; see audit_support.py for the
only adaptations. Upstream SHA-256 in tests/audit/UPSTREAM-SHA256SUMS.

Usage: aud_lifetime_candidate_saturation.py <server> <tests/fixtures> <repo/tests>
Exit 1 = reproduced, 0 = not reproduced, 2 = control failure.
"""
import pathlib
import sys

sys.path.insert(0, sys.argv[3])
sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import mock_swap_rpc  # noqa: E402
import audit_support as A  # noqa: E402

A.configure(sys.argv[1], sys.argv[2])


def ev(name):
    return '"event":"%s"' % name


def scenario(label, extra):
    node = mock_swap_rpc.MockSwapNode(A.fixture)
    hs, ht, rpc_port = mock_swap_rpc.start_mock_server(node, 0)
    pool = A.Pool(label)
    out = {"restart_mock": "fresh node per restart"}
    try:
        # Lifetime 1: find one block; daemon accepts it.
        before = pool.listening_count()
        proc = pool.start(rpc_port, extra=extra)
        assert pool.wait_listening(before), pool.text()[-1500:]
        miner = A.Miner(pool.listening_port())
        job = miner.job()
        assert job is not None, "lifetime 1 received no job"
        miner.submit_fixture(job)
        out["lt1_accepted"] = A.wait_for(lambda: ev("daemon_accepted") in pool.text(), 10.0)
        miner.close()
        pool.stop(proc)
        out["lt1_submits"] = len(node.submit_ledger)
        out["db_candidates"] = pool.scalar("SELECT COUNT(*) FROM candidates")
        # Lifetimes 2 and 3: plain restarts, no new candidates. The loopback
        # mock serves only the single fixture template and answers BUSY once
        # its chain advances, so each restart uses a fresh mock node at the
        # fixture height (harness constraint; the restore-time saturation
        # latch depends only on the persisted candidate count).
        for lt in (2, 3):
            mock_swap_rpc.stop_mock_server(hs, ht)
            node = mock_swap_rpc.MockSwapNode(A.fixture)
            hs, ht, rpc_port = mock_swap_rpc.start_mock_server(node, 0)
            text_before = len(pool.text())
            before = pool.listening_count()
            proc = pool.start(rpc_port, extra=extra)
            assert pool.wait_listening(before), pool.text()[-1500:]
            A.wait_for(lambda: ev("template_published") in pool.text()[text_before:]
                       or ev("template_broadcast_skipped_mining_paused") in pool.text()[text_before:], 8.0)
            miner = A.Miner(pool.listening_port())
            got = miner.job(timeout=3.0)
            miner.close()
            pool.stop(proc)
            tail = pool.text()[text_before:]
            out[f"lt{lt}_job_issued"] = got is not None
            out[f"lt{lt}_paused_logged"] = ev("mining_paused_block_storage_saturation") in tail
    finally:
        A.kill_all_children()
        pool.cleanup()
        mock_swap_rpc.stop_mock_server(hs, ht)
    return out


def maturity_scenario(label, extra):
    """ADOPTED extension (MP-006-R3, R3-E): the upstream probe restarts on a
    fresh mock node, so its single accepted block stays unresolved (not yet
    on any observed chain) and legitimately occupies the only hot slot;
    unresolved candidates are never evicted. The defect claimed by AUD-P1-04
    is that the pause is PERMANENT. This phase lets the block mature on the
    same node, then requires archival, mining_resumed, and a subsequent
    restart that issues work immediately."""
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
        out["lt1_paused"] = A.wait_for(lambda: ev("mining_paused") in pool.text(), 5.0)
        node.advance_synthetic(61)
        out["lt1_matured"] = A.wait_for(lambda: ev("block_matured") in pool.text(), 10.0)
        out["lt1_archived"] = A.wait_for(lambda: ev("candidate_archived") in pool.text(), 10.0)
        out["lt1_resumed"] = A.wait_for(lambda: ev("mining_resumed") in pool.text(), 10.0)
        miner.close()
        pool.stop(proc)
        out["db_candidates"] = pool.scalar("SELECT COUNT(*) FROM candidates")
        out["db_archived"] = pool.scalar("SELECT COUNT(*) FROM candidates WHERE archived=1")
        mock_swap_rpc.stop_mock_server(hs, ht)
        node = mock_swap_rpc.MockSwapNode(A.fixture)
        hs, ht, rpc_port = mock_swap_rpc.start_mock_server(node, 0)
        text_before = len(pool.text())
        before = pool.listening_count()
        proc = pool.start(rpc_port, extra=extra)
        assert pool.wait_listening(before), pool.text()[-1500:]
        A.wait_for(lambda: ev("template_published") in pool.text()[text_before:], 8.0)
        miner = A.Miner(pool.listening_port())
        got = miner.job(timeout=3.0)
        miner.close()
        pool.stop(proc)
        tail = pool.text()[text_before:]
        out["lt2_job_issued"] = got is not None
        out["lt2_paused_logged"] = ev("mining_paused_block_storage_saturation") in tail
        out["submits"] = len(node.submit_ledger)
    finally:
        A.kill_all_children()
        pool.cleanup()
        mock_swap_rpc.stop_mock_server(hs, ht)
    return out


def main():
    control = scenario("sat_control", None)
    print("control (default --max-block-candidates 64):", control)
    if not (control["lt1_accepted"] and control["lt2_job_issued"] and control["lt3_job_issued"]):
        print("CONTROL FAILED")
        return 2
    probe = scenario("sat_probe", ["--max-block-candidates", "1"])
    print("upstream probe (--max-block-candidates 1, block never matures):", probe)
    upstream_condition = (probe["lt1_accepted"] and not probe["lt2_job_issued"]
                          and not probe["lt3_job_issued"] and probe["lt2_paused_logged"])
    print("upstream condition observed (pause while the only hot slot holds an "
          f"unresolved accepted block): {upstream_condition}")
    mat = maturity_scenario("sat_maturity", ["--max-block-candidates", "1",
                                             "--archive-hold-ms", "50"])
    print("adopted maturity phase:", mat)
    if not (mat["lt1_accepted"] and mat["lt1_matured"]):
        print("MATURITY SETUP FAILED")
        return 2
    permanent = not (mat["lt1_archived"] and mat["lt1_resumed"] and
                     mat["lt2_job_issued"] and not mat["lt2_paused_logged"])
    print("RESULT " + ("REPRODUCED: terminal candidate permanently pauses mining"
                       if permanent else
                       "not reproduced: matured candidate archived, mining resumed, "
                       "restart issues work"))
    return 1 if permanent else 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    finally:
        A.kill_all_children()
