#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 TST Swap MicroPool contributors
"""MP-006-R3 (AUD-P3-03): crashes inside open multi-statement transactions.

The R2 ``before_*_commit`` boundaries fire at command entry, immediately after
BEGIN IMMEDIATE and before any statement runs. This harness uses the R3
``*_after_writes_before_commit`` boundaries, which fire after every statement
of the transaction has executed and immediately before COMMIT, and SIGKILLs
the instrumented server there. For each durable write class it proves that
none of the partial writes survive, that the restarted process recovers from
the last committed state, and that no block is transmitted twice.

Usage: mp006_r3_mid_transaction.py <mp-micropool-server-instrumented> <tests/fixtures>
"""
import json
import signal
import sys
import time

import mock_swap_rpc
import mp006_r2_crash_harness as r2

r1 = r2.r1
check = r1.check
wait_for = r1.wait_for
Scenario = r1.Scenario
sql_scalar = r2.sql_scalar
fixture = r1.fixture

STATE_ADMITTED = 5
STATE_SUBMISSION_ATTEMPTED = 7
STATE_ACCEPTED = 9
STATE_REJECTED = 10
STATE_CONFIRMED = 12

results = []


def counts(sc):
    return {
        "candidates": sql_scalar(sc.db, "SELECT COUNT(*) FROM candidates"),
        "templates": sql_scalar(sc.db, "SELECT COUNT(*) FROM templates"),
        "intentions": sql_scalar(sc.db, "SELECT COUNT(*) FROM submission_intentions"),
        "attempts": sql_scalar(sc.db, "SELECT COUNT(*) FROM submission_attempts"),
        "evidence": sql_scalar(sc.db, "SELECT COUNT(*) FROM chain_evidence"),
    }


def restart(sc, rpc_port, name, extra_args=None):
    listen_before = sc.listening_count()
    proc = r2.start_custom(sc, rpc_port, extra_args=extra_args)
    check(wait_for(lambda: sc.listening_count() > listen_before, 8.0),
          f"{name}: restart recovers and listens")
    check(sc.recovery_log_has("persistence_recovered"), f"{name}: recovery logged")
    return proc


def scenario_admission():
    name = "admission_after_writes_before_commit"
    sc, node, hs, ht, rpc_port = r2.crash_scenario_db(name, name)
    try:
        c = counts(sc)
        check(c["candidates"] == 0 and c["templates"] == 0 and c["intentions"] == 0,
              f"{name}: candidate and template inserts rolled back: {c}")
        check(len(node.submit_ledger) == 0, f"{name}: nothing transmitted before crash")
        proc = restart(sc, rpc_port, name)
        time.sleep(0.4)
        sc.stop(proc)
        c2 = counts(sc)
        check(c2["candidates"] == 0 and c2["intentions"] == 0,
              f"{name}: recovery fabricates no candidate: {c2}")
        check(len(node.submit_ledger) == 0, f"{name}: no transmission after restart")
        results.append({"scenario": name, "before_restart": c, "after_restart": c2,
                        "ledger": len(node.submit_ledger)})
    finally:
        r2.stop_mock(hs, ht)
        sc.cleanup()


def scenario_intention():
    name = "intention_after_writes_before_commit"
    sc, node, hs, ht, rpc_port = r2.crash_scenario_db(name, name)
    try:
        c = counts(sc)
        state = sql_scalar(sc.db, "SELECT lifecycle_state FROM candidates LIMIT 1")
        check(c["candidates"] == 1 and c["intentions"] == 0 and state == STATE_ADMITTED,
              f"{name}: intention insert and lifecycle update rolled back: {c} state={state}")
        check(len(node.submit_ledger) == 0, f"{name}: nothing transmitted before crash")
        proc = restart(sc, rpc_port, name)
        # R3-J: no intention was ever committed, so the candidate is
        # definitively unsubmitted; one fresh first intention and exactly one
        # transmission follow.
        check(wait_for(lambda: len(node.submit_ledger) >= 1, 8.0),
              f"{name}: fresh first transmission after restart")
        time.sleep(0.4)
        sc.stop(proc)
        c2 = counts(sc)
        check(len(node.submit_ledger) == 1 and c2["intentions"] == 1,
              f"{name}: exactly one intention and one transmission: ledger="
              f"{len(node.submit_ledger)} {c2}")
        results.append({"scenario": name, "before_restart": c, "after_restart": c2,
                        "ledger": len(node.submit_ledger)})
    finally:
        r2.stop_mock(hs, ht)
        sc.cleanup()


def scenario_outcome():
    name = "outcome_after_writes_before_commit"
    sc, node, hs, ht, rpc_port = r2.crash_scenario_db(name, name)
    try:
        c = counts(sc)
        state = sql_scalar(sc.db, "SELECT lifecycle_state FROM candidates LIMIT 1")
        check(c["intentions"] == 1 and c["attempts"] == 0 and c["evidence"] == 0 and
              state == STATE_SUBMISSION_ATTEMPTED,
              f"{name}: attempt insert and lifecycle update rolled back: {c} state={state}")
        check(len(node.submit_ledger) == 1, f"{name}: one transmission before crash")
        proc = restart(sc, rpc_port, name)
        time.sleep(0.6)
        sc.stop(proc)
        c2 = counts(sc)
        check(len(node.submit_ledger) == 1, f"{name}: no retransmission after restart")
        check(c2["attempts"] == 0 and c2["intentions"] == 1,
              f"{name}: recovery invents no attempt observation and no new intention: {c2}")
        if c2["evidence"] > 0:
            check(sql_scalar(sc.db,
                             "SELECT COUNT(*) FROM chain_evidence WHERE event='block_confirmed' "
                             "AND state_before=11 AND state_after=12") >= 1,
                  f"{name}: post-restart evidence is reconciliation from unknown outcome")
        results.append({"scenario": name, "before_restart": c, "after_restart": c2,
                        "ledger": len(node.submit_ledger)})
    finally:
        r2.stop_mock(hs, ht)
        sc.cleanup()


def scenario_chain_evidence():
    name = "chain_evidence_after_writes_before_commit"
    sc, node, hs, ht, rpc_port = r2.crash_scenario_db(name, name)
    try:
        c = counts(sc)
        state = sql_scalar(sc.db, "SELECT lifecycle_state FROM candidates LIMIT 1")
        check(c["attempts"] == 1 and c["evidence"] == 0 and state == STATE_ACCEPTED,
              f"{name}: evidence insert and lifecycle update rolled back: {c} state={state}")
        check(len(node.submit_ledger) == 1, f"{name}: one transmission before crash")
        # The crashed lifetime may already have logged block_confirmed (the
        # event precedes its durable commit); require a new occurrence and the
        # committed row from the restarted lifetime.
        logged_before = r2.log_text(sc).count('"event":"block_confirmed"')
        proc = restart(sc, rpc_port, name)
        # (The database is exclusively locked while the server runs; rows are
        # inspected after the graceful stop, which drains committed writes.)
        check(wait_for(lambda: r2.log_text(sc).count('"event":"block_confirmed"') > logged_before, 8.0),
              f"{name}: restart re-derives the confirmation from the chain")
        time.sleep(0.2)
        sc.stop(proc)
        c2 = counts(sc)
        state2 = sql_scalar(sc.db, "SELECT lifecycle_state FROM candidates LIMIT 1")
        first_index = sql_scalar(sc.db, "SELECT MIN(evidence_index) FROM chain_evidence")
        check(state2 == STATE_CONFIRMED and c2["evidence"] >= 1 and first_index == 1,
              f"{name}: evidence order restarts at index 1 with no gap: state={state2} "
              f"{c2} first_index={first_index}")
        check(len(node.submit_ledger) == 1 and c2["attempts"] == 1,
              f"{name}: no retransmission, attempt preserved")
        results.append({"scenario": name, "before_restart": c, "after_restart": c2,
                        "ledger": len(node.submit_ledger)})
    finally:
        r2.stop_mock(hs, ht)
        sc.cleanup()


def scenario_archive():
    name = "archive_after_writes_before_commit"
    hold = ["--archive-hold-ms", "50"]
    sc = Scenario(name)
    node = mock_swap_rpc.MockSwapNode(fixture)
    node.set_submit_mode("reject_consensus")
    hs, ht, rpc_port = mock_swap_rpc.start_mock_server(node, 0)
    try:
        proc = r2.start_custom(sc, rpc_port, extra_args=hold, boundary=name)
        check(wait_for(sc.listening_port, 6.0), f"{name}: listening")
        r2.connect_submit(sc, sc.listening_port())

        def reached():
            try:
                return name in sc.marker.read_text().splitlines() and proc.poll() is not None
            except FileNotFoundError:
                return False
        if not wait_for(reached, 12.0):
            raise AssertionError(f"{name}: boundary not reached; tail=" +
                                 " | ".join(r1.read_lines(sc.log)[-15:]))
        check(proc.returncode == -signal.SIGKILL, f"{name}: boundary SIGKILL rc={proc.returncode}")
        c = counts(sc)
        archived = sql_scalar(sc.db, "SELECT archived FROM candidates LIMIT 1")
        state = sql_scalar(sc.db, "SELECT lifecycle_state FROM candidates LIMIT 1")
        blob = sql_scalar(sc.db, "SELECT length(serialized_block) FROM candidates LIMIT 1")
        check(archived == 0 and state == STATE_REJECTED and blob and blob > 0,
              f"{name}: archive flag and blob compaction rolled back: archived={archived} "
              f"state={state} blob_len={blob}")
        check(len(node.submit_ledger) == 1, f"{name}: one (rejected) transmission before crash")
        logged_before = r2.log_text(sc).count('"event":"candidate_archived"')
        proc2 = restart(sc, rpc_port, name, extra_args=hold)
        check(wait_for(lambda: r2.log_text(sc).count('"event":"candidate_archived"') > logged_before, 8.0),
              f"{name}: restarted process archives the candidate")
        time.sleep(0.2)
        sc.stop(proc2)
        archived2 = sql_scalar(sc.db, "SELECT archived FROM candidates LIMIT 1")
        reason2 = sql_scalar(sc.db, "SELECT archive_reason FROM candidates LIMIT 1")
        c2 = counts(sc)
        check(archived2 == 1 and reason2 == "rejected" and c2["candidates"] == 1 and
              c2["attempts"] == c["attempts"] and c2["intentions"] == c["intentions"],
              f"{name}: archived once, history kept: archived={archived2} reason={reason2} {c2}")
        check(len(node.submit_ledger) == 1, f"{name}: rejected block never retransmitted")
        results.append({"scenario": name, "before_restart": c, "after_restart": c2,
                        "ledger": len(node.submit_ledger)})
    finally:
        r2.stop_mock(hs, ht)
        sc.cleanup()


def scenario_epoch_reservation():
    name = "epoch_reservation_after_writes_before_commit"
    sc = Scenario(name)
    node = mock_swap_rpc.MockSwapNode(fixture)
    hs, ht, rpc_port = mock_swap_rpc.start_mock_server(node, 0)
    try:
        proc = sc.start(rpc_port)
        check(wait_for(sc.listening_port, 6.0), f"{name}: first lifetime listening")
        sc.stop(proc)
        epoch0 = sc.epoch()
        lifetimes0 = sql_scalar(sc.db, "SELECT COUNT(*) FROM process_lifetimes")
        check(epoch0 == 0 and lifetimes0 == 1, f"{name}: first lifetime reserved epoch 0")
        # Second lifetime: the boundary fires inside the recovery transaction
        # after the new reservation and lifetime rows were written.
        proc = sc.start(rpc_port, boundary=name)
        check(wait_for(lambda: sc.marker_reached() and proc.poll() is not None, 10.0),
              f"{name}: boundary reached")
        check(proc.returncode == -signal.SIGKILL, f"{name}: boundary SIGKILL rc={proc.returncode}")
        epoch1 = sc.epoch()
        lifetimes1 = sql_scalar(sc.db, "SELECT COUNT(*) FROM process_lifetimes")
        check(epoch1 == 0 and lifetimes1 == 1,
              f"{name}: reservation and lifetime rows rolled back: epoch={epoch1} lifetimes={lifetimes1}")
        proc = restart(sc, rpc_port, name)
        sc.stop(proc)
        epoch2 = sc.epoch()
        lifetimes2 = sql_scalar(sc.db, "SELECT COUNT(*) FROM process_lifetimes")
        # The crashed lifetime never listened and issued no work, so its
        # rolled-back epoch is safely reserved by the next lifetime.
        check(epoch2 == 1 and lifetimes2 == 2,
              f"{name}: next lifetime reserves epoch 1: epoch={epoch2} lifetimes={lifetimes2}")
        results.append({"scenario": name, "epochs": [epoch0, epoch1, epoch2],
                        "lifetimes": [lifetimes0, lifetimes1, lifetimes2]})
    finally:
        r2.stop_mock(hs, ht)
        sc.cleanup()


def main():
    scenario_admission()
    scenario_intention()
    scenario_outcome()
    scenario_chain_evidence()
    scenario_archive()
    scenario_epoch_reservation()
    print(json.dumps({"checks": r1.checks, "results": results}, indent=2))
    print(f"mp006-r3-mid-transaction: {r1.checks} checks passed")
    return 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except Exception as exc:  # noqa: BLE001
        print(f"FAIL: {exc}")
        print(json.dumps({"checks": r1.checks, "results": results}, indent=2))
        sys.exit(1)
