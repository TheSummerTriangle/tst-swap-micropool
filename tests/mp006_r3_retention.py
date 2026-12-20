#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 TST Swap MicroPool contributors
"""MP-006-R3 / R3-E (AUD-P1-04) end-to-end retention qualification.

Against the isolated mock daemon and a real database (distribution server):

 A. Matured block -> transactional archival: the hot ledger is freed
    (mining resumes), the durable row is kept (archived=1, reason matured)
    with its intention, attempt and evidence rows.
 B. Maturity is not finality: a reorganization that removes the archived
    block is detected by archived re-reconciliation (matured -> orphaned,
    evidence appended to the archived row); restoring the original chain is
    detected again (orphaned -> confirmed -> matured).
 C. The archived history survives restart: recovery validates the archived
    row with its contiguous evidence; the hot ledger starts empty.
 D. Never-attempted candidates (submission disabled) are archived as
    abandoned_stale only after the tip passes the stale depth, never before;
    no intention is ever created for them.

Usage: mp006_r3_retention.py <mp-micropool-server> <tests/fixtures> <repo/tests>
"""
import hashlib
import pathlib
import sys
import time

sys.path.insert(0, sys.argv[3])
sys.path.insert(0, str(pathlib.Path(sys.argv[3]) / "audit"))
import mock_swap_rpc  # noqa: E402
import audit_support as A  # noqa: E402
import harness_processes  # noqa: E402

A.configure(sys.argv[1], sys.argv[2])
STATE_ORPHANED, STATE_MATURED, STATE_ADMITTED = 13, 14, 5
RETENTION = ["--archive-hold-ms", "50", "--archived-reconcile-interval-ms", "50",
             "--stale-candidate-depth", "16"]
checks = 0


def check(ok, why):
    global checks
    checks += 1
    if not ok:
        raise AssertionError(why)


def ev(name):
    return '"event":"%s"' % name


def count(pool, needle, since=0):
    return pool.text()[since:].count(needle)


def restart(pool, rpc_port):
    before = pool.listening_count()
    mark = len(pool.text())
    proc = pool.start(rpc_port, extra=RETENTION)
    check(pool.wait_listening(before), "restart listening:\n" + pool.text()[-2000:])
    return proc, mark


def scenario_abc():
    # The store holds an EXCLUSIVE lock while the server runs (a second
    # process can never open it), so durable state is inspected only after
    # each lifetime ends; live behavior is observed through the event log.
    node = mock_swap_rpc.MockSwapNode(A.fixture)
    hs, ht, rpc_port = mock_swap_rpc.start_mock_server(node, 0)
    pool = A.Pool("retention")
    try:
        proc, _ = restart(pool, rpc_port)
        miner = A.Miner(pool.listening_port())
        job = miner.job()
        check(job is not None, "job issued")
        miner.submit_fixture(job)
        check(A.wait_for(lambda: ev("block_confirmed") in pool.text(), 10.0), "block confirmed")
        synthetic = node.advance_synthetic(61)
        check(A.wait_for(lambda: ev("block_matured") in pool.text(), 10.0), "block matured")
        check(A.wait_for(lambda: ev("candidate_archived") in pool.text() and
                         '"reason":"matured"' in pool.text(), 10.0),
              "A: matured candidate archived after the hold")
        check(A.wait_for(lambda: ev("mining_resumed") in pool.text() or
                         ev("mining_paused") not in pool.text(), 5.0),
              "A: hot capacity freed")
        # B1. Reorganize the archived block out while the process runs.
        mark = len(pool.text())
        fork = [hashlib.sha256(f"r3-retention-fork:{i}".encode()).hexdigest() for i in range(63)]
        node.reorganize_from(A.HEIGHT, fork)
        check(A.wait_for(lambda: ev("block_reorganized_out") in pool.text()[mark:] and
                         '"archived":true' in pool.text()[mark:], 10.0),
              "B: archived re-reconciliation detects the reorganization:\n" +
              pool.text()[mark:][-1500:])
        time.sleep(0.2)
        miner.close()
        pool.stop(proc)
        row = pool.rows("SELECT archived, archive_reason, lifecycle_state FROM candidates")
        check(row == [(1, "matured", STATE_ORPHANED)],
              f"A/B: durable row kept, archived, now orphaned: {row}")
        check(pool.scalar("SELECT COUNT(*) FROM submission_intentions") == 1 and
              pool.scalar("SELECT COUNT(*) FROM submission_attempts") == 1,
              "A: intention and attempt rows retained")
        check(pool.scalar("SELECT COUNT(*) FROM chain_evidence") == 3,
              "B: reorganization evidence appended to the archived row")

        # B2. Across a restart, restore the original chain: the archived row
        # is still reconciled (maturity is not finality, in either direction).
        proc, mark = restart(pool, rpc_port)
        restored = next((l for l in pool.text()[mark:].splitlines()
                         if ev("controller_restored") in l), "")
        print("restart 1:", restored)
        check('"candidates":0' in restored and '"archived":1' in restored,
              "C: archived candidate restored outside the hot ledger")
        node.reorganize_from(A.HEIGHT, [A.EXPECTED] + [b["hash"] for b in synthetic])
        check(A.wait_for(lambda: ev("block_canonical_restored") in pool.text()[mark:], 10.0),
              "B: archived canonical restoration detected after restart:\n" +
              pool.text()[mark:][-1500:])
        check(A.wait_for(lambda: pool.text()[mark:].count(ev("block_matured")) >= 1, 10.0),
              "B: archived candidate matured again")
        time.sleep(0.2)
        pool.stop(proc)
        check(pool.scalar("SELECT lifecycle_state FROM candidates") == STATE_MATURED and
              pool.scalar("SELECT archived FROM candidates") == 1,
              "B: archived row durably matured again")
        evidence = pool.rows("SELECT evidence_index, event, lifetime FROM chain_evidence "
                             "ORDER BY evidence_index")
        print("evidence after reorganization churn:", evidence)
        check([e[1] for e in evidence] == ["block_confirmed", "block_matured",
                                           "block_reorganized_out", "block_canonical_restored",
                                           "block_matured"],
              "B: full durable evidence history")
        check([e[0] for e in evidence] == [1, 2, 3, 4, 5], "B: contiguous durable evidence order")
        check(evidence[2][2] < evidence[3][2], "B: evidence spans two process lifetimes (clock domains)")
        check(len(node.submit_ledger) == 1, "B: re-reconciliation never resubmits")

        # C. A further restart validates the whole archived history.
        proc, mark = restart(pool, rpc_port)
        time.sleep(0.2)
        pool.stop(proc)
        check(ev("persistence_recovered") in pool.text()[mark:], "C: recovery validated")
        check(len(node.submit_ledger) == 1, "C: no submission after restarts")
    finally:
        harness_processes.reap_all()
        mock_swap_rpc.stop_mock_server(hs, ht)
        pool.cleanup()


class NoSubmitPool(A.Pool):
    """Submission disabled: candidates are admitted durably, never attempted."""

    def args(self, rpc_port, extra=None, first_sequence="176515"):
        a = super().args(rpc_port, extra, first_sequence)
        i = a.index("--mock-submit-blocks")
        del a[i]
        j = a.index("--mock-submission-expected-block-hash")
        del a[j:j + 2]
        return a


def scenario_d():
    node = mock_swap_rpc.MockSwapNode(A.fixture)
    hs, ht, rpc_port = mock_swap_rpc.start_mock_server(node, 0)
    pool = NoSubmitPool("retention_stale")
    try:
        before = pool.listening_count()
        proc = pool.start(rpc_port, extra=RETENTION)
        check(pool.wait_listening(before), "D: listening:\n" + pool.text()[-1500:])
        miner = A.Miner(pool.listening_port())
        job = miner.job()
        check(job is not None, "D: job issued")
        miner.submit_fixture(job)
        check(A.wait_for(lambda: ev("candidate_durable_admission_confirmed") in pool.text(), 10.0),
              "D: candidate durably admitted:\n" + pool.text()[-1500:])
        node.advance_synthetic(16)  # tip - height == 16: at the stale depth
        time.sleep(0.8)
        check(ev("candidate_archived") not in pool.text(),
              "D: not archived at the stale depth boundary (N)")
        node.advance_synthetic(1)   # N+1: beyond the depth
        check(A.wait_for(lambda: ev("candidate_archived") in pool.text() and
                         '"reason":"abandoned_stale"' in pool.text(), 10.0),
              "D: archived beyond the stale depth (N+1):\n" + pool.text()[-1500:])
        miner.close()
        pool.stop(proc)
        check(pool.rows("SELECT archived, archive_reason FROM candidates") ==
              [(1, "abandoned_stale")], "D: durable row archived as abandoned_stale")
        check(pool.scalar("SELECT COUNT(*) FROM submission_intentions") == 0 and
              len(node.submit_ledger) == 0, "D: never attempted, no intention")
    finally:
        harness_processes.reap_all()
        mock_swap_rpc.stop_mock_server(hs, ht)
        pool.cleanup()


if __name__ == "__main__":
    try:
        scenario_abc()
        scenario_d()
        print(f"mp006-r3-retention: {checks} checks passed")
        sys.exit(0)
    except AssertionError as e:
        print("FAIL:", e)
        sys.exit(1)
    finally:
        harness_processes.reap_all()
