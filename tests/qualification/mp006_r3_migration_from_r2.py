#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 TST Swap MicroPool contributors
"""MP-006-R4 / N-01 qualification: schema v2 -> v5 migration of databases
produced by the REAL R2 server (tested source 7c05809, built out of tree
from `git archive`), opened by the R3 distribution server.

Scenario A (matured block, durable evidence): R2 finds the historical
fixture block, the mock daemon accepts it, it confirms and matures (two
chain_evidence rows). R3 must migrate transactionally to v3, assign
evidence_index 1..n in durable insertion order, tag legacy rows lifetime 0,
reserve a strictly greater nonce epoch, and never resubmit.

Scenario B (uncertain intention): R2 is killed at its
after_intention_commit_before_transmission boundary (R2 honored crash hooks
in its release binary; AUD-P2-02). R3 must migrate, restore the intention as
an uncertain submission and never transmit it.

Not part of CTest (needs the R2 build). Usage:
  mp006_r3_migration_from_r2.py <r2-server> <r3-server> <tests/fixtures> <repo/tests>
Exit 0 = all checks passed.
"""
import json
import pathlib
import sys
import time

sys.path.insert(0, sys.argv[4])
sys.path.insert(0, str(pathlib.Path(sys.argv[4]) / "audit"))
import mock_swap_rpc  # noqa: E402
import audit_support as A  # noqa: E402
import harness_processes  # noqa: E402

R2 = pathlib.Path(sys.argv[1])
R3 = pathlib.Path(sys.argv[2])
A.configure(str(R3), sys.argv[3])
checks = 0


def check(ok, why):
    global checks
    checks += 1
    if not ok:
        raise AssertionError(why)


def ev(name):
    return '"event":"%s"' % name


R4_MIGRATION = ["--persistence-acknowledge-legacy-migration",
                "--persistence-legacy-migration-nonce-floor", "0"]


def start(pool, server, rpc_port, env=None, extra=None):
    A.SERVER = server
    before = pool.listening_count()
    proc = pool.start(rpc_port, extra=extra, env_extra=env)
    return proc, before


def scenario_a():
    node = mock_swap_rpc.MockSwapNode(A.fixture)
    hs, ht, rpc_port = mock_swap_rpc.start_mock_server(node, 0)
    pool = A.Pool("migrate_matured")
    try:
        proc, before = start(pool, R2, rpc_port)
        check(pool.wait_listening(before), "R2 listening:\n" + pool.text()[-1500:])
        miner = A.Miner(pool.listening_port())
        job = miner.job()
        check(job is not None, "R2 issued a job")
        miner.submit_fixture(job)
        check(A.wait_for(lambda: "block_confirmed" in pool.text(), 10.0), "R2 confirmed block")
        node.advance_synthetic(61)
        check(A.wait_for(lambda: "block_matured" in pool.text(), 10.0), "R2 matured block")
        miner.close()
        pool.stop(proc)
        v2 = {
            "schema": pool.scalar("SELECT value FROM metadata WHERE key='schema_version'"),
            "evidence": pool.rows("SELECT id, event, observed_ms FROM chain_evidence ORDER BY id"),
            "epoch": pool.scalar("SELECT epoch FROM nonce_epoch WHERE key='current'"),
            "submits": len(node.submit_ledger),
        }
        print("R2 v2 database:", v2)
        check(v2["schema"] == "2", "R2 produced a schema v2 database")
        check(len(v2["evidence"]) == 2, "R2 wrote two evidence rows")
        check(v2["submits"] == 1, "R2 submitted once")

        text_before = len(pool.text())
        proc, before = start(pool, R3, rpc_port, extra=R4_MIGRATION)
        check(pool.wait_listening(before), "R3 opened the R2 database:\n" + pool.text()[-2000:])
        time.sleep(0.5)
        pool.stop(proc)
        tail = pool.text()[text_before:]
        v3 = {
            "schema": pool.scalar("SELECT value FROM metadata WHERE key='schema_version'"),
            "evidence": pool.rows("SELECT id, evidence_index, lifetime, event FROM chain_evidence "
                                  "ORDER BY candidate_admission_sequence, evidence_index"),
            "epoch": pool.scalar("SELECT epoch FROM nonce_epoch WHERE key='current'"),
            "lifetimes": pool.rows("SELECT lifetime_seq, nonce_epoch FROM process_lifetimes"),
            "state": pool.scalar("SELECT lifecycle_state FROM candidates"),
        }
        print("R3 after migration:", v3)
        check(v3["schema"] == "5", "migrated to schema v5")
        check([r[1] for r in v3["evidence"]] == [1, 2], "evidence_index assigned 1..n")
        check([r[0] for r in v3["evidence"]] == [r[0] for r in v2["evidence"]],
              "evidence order equals durable insertion order")
        check(all(r[2] == 0 for r in v3["evidence"]), "legacy evidence tagged lifetime 0")
        check(v3["epoch"] > v2["epoch"], "R3 reserved a strictly greater nonce epoch")
        check(v3["state"] == 14, "matured state preserved")
        check(ev("persistence_recovered") in tail, "R3 recovery logged")
        check(len(node.submit_ledger) == 1, "no resubmission after migration")

        # A second R3 start opens the (now v3) database normally.
        text_before = len(pool.text())
        proc, before = start(pool, R3, rpc_port)
        check(pool.wait_listening(before), "second R3 start on migrated database")
        pool.stop(proc)
        check(pool.scalar("SELECT epoch FROM nonce_epoch WHERE key='current'") > v3["epoch"],
              "every lifetime reserves a new epoch")
    finally:
        harness_processes.reap_all()
        mock_swap_rpc.stop_mock_server(hs, ht)
        pool.cleanup()


def scenario_b():
    node = mock_swap_rpc.MockSwapNode(A.fixture)
    hs, ht, rpc_port = mock_swap_rpc.start_mock_server(node, 0)
    pool = A.Pool("migrate_intention")
    try:
        env = {"MP_CRASH_BOUNDARY": "after_intention_commit_before_transmission",
               "MP_CRASH_MARKER": str(pool.marker)}
        proc, before = start(pool, R2, rpc_port, env)
        check(pool.wait_listening(before), "R2 listening")
        miner = A.Miner(pool.listening_port())
        job = miner.job()
        miner.submit_fixture(job)
        check(A.wait_for(lambda: proc.poll() is not None, 10.0), "R2 killed at intention boundary")
        miner.close()
        check(pool.marker.exists(), "R2 crash marker written")
        check(pool.scalar("SELECT COUNT(*) FROM submission_intentions") == 1,
              "R2 left one committed intention")
        check(len(node.submit_ledger) == 0, "R2 transmitted nothing")

        text_before = len(pool.text())
        proc, before = start(pool, R3, rpc_port, extra=R4_MIGRATION)
        check(pool.wait_listening(before), "R3 opened the R2 database:\n" + pool.text()[-2000:])
        time.sleep(1.0)
        pool.stop(proc)
        tail = pool.text()[text_before:]
        restored = next((l for l in tail.splitlines() if ev("controller_restored") in l), "")
        print("R3 restore:", restored)
        check('"unresolved_intentions":1' in restored, "intention restored as uncertain")
        check(pool.scalar("SELECT value FROM metadata WHERE key='schema_version'") == "5",
              "migrated to schema v5")
        check(len(node.submit_ledger) == 0 and node.submit_requests == 0,
              "uncertain migrated intention never transmitted")
    finally:
        harness_processes.reap_all()
        mock_swap_rpc.stop_mock_server(hs, ht)
        pool.cleanup()


if __name__ == "__main__":
    try:
        scenario_a()
        scenario_b()
        print(f"mp006-r3-migration-from-r2: {checks} checks passed")
        sys.exit(0)
    except AssertionError as e:
        print("FAIL:", e)
        sys.exit(1)
    finally:
        harness_processes.reap_all()
