#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 TST Swap MicroPool contributors
"""MP-006-R2 real subprocess crash/failure qualification.

Runs all 16 preserved MP-006-R1 process-crash scenarios first, then adds
targeted R2 qualification: open-mode/nonce/schema corruption, durable
intention uniqueness, independent recovery corruption regressions, actual
partial HTTP transmission, positive restart reconciliation, permission and
SQLite capacity failures, and durable saturation protection.
"""
import contextlib
import io
import json
import os
import pathlib
import shutil
import signal
import socket
import sqlite3
import subprocess
import sys
import tempfile
import time

import mock_swap_rpc
import harness_processes
import mp006_r1_crash_harness as r1

SERVER = r1.SERVER
FIXTURES = r1.FIXTURES
HEIGHT = r1.HEIGHT
EXPECTED = r1.EXPECTED
fixture = r1.fixture
check = r1.check
wait_for = r1.wait_for
read_lines = r1.read_lines
Scenario = r1.Scenario


def start_custom(sc, rpc_port, extra_args=None, boundary=None,
                 fault_after=None, env_extra=None, preexec_fn=None):
    args = sc.base_args(rpc_port) + list(extra_args or [])
    env = os.environ.copy()
    if boundary:
        env["MP_CRASH_BOUNDARY"] = boundary
        env["MP_CRASH_MARKER"] = str(sc.marker)
    if fault_after is not None:
        env["MP_PERSISTENCE_FAULT_AFTER"] = str(fault_after)
    if env_extra:
        env.update(env_extra)
    logf = open(sc.log, "a")
    return harness_processes.spawn(args, stdout=logf, stderr=logf, env=env,
                                   preexec_fn=preexec_fn)


def wait_exit(proc, timeout=6.0):
    try:
        return proc.wait(timeout=timeout)
    except subprocess.TimeoutExpired:
        try:
            os.killpg(os.getpgid(proc.pid), signal.SIGKILL)
        except Exception:
            pass
        try:
            proc.wait(timeout=2.0)
        except Exception:
            pass
        return None


def log_text(sc):
    try:
        return sc.log.read_text(errors="replace")
    except FileNotFoundError:
        return ""


def backup_db(src, dst):
    dst = pathlib.Path(dst)
    for p in (dst, pathlib.Path(str(dst) + "-wal"),
              pathlib.Path(str(dst) + "-shm")):
        try:
            p.unlink()
        except FileNotFoundError:
            pass
    src_conn = sqlite3.connect(str(src))
    dst_conn = sqlite3.connect(str(dst))
    try:
        src_conn.backup(dst_conn)
    finally:
        dst_conn.close()
        src_conn.close()


def sql_exec(path, sql):
    conn = sqlite3.connect(str(path))
    try:
        conn.executescript(sql)
        conn.commit()
    finally:
        conn.close()


def sql_scalar(path, sql):
    conn = None
    try:
        conn = sqlite3.connect(str(path))
        row = conn.execute(sql).fetchone()
        return row[0] if row else None
    except Exception:
        return None
    finally:
        if conn is not None:
            conn.close()


def connect_submit(sc, port, before_submit=None):
    client = socket.create_connection(("127.0.0.1", port), timeout=3)
    client.settimeout(1.0)
    stream = client.makefile("rb")
    client.sendall((b'{"jsonrpc":"2.0","id":"l1","method":"login","params":'
                    b'{"login":"r2-miner.1","pass":"x"}}\n'))
    line = stream.readline()
    check(json.loads(line)["result"] == "ok", "miner login")
    job = None
    deadline = time.monotonic() + 8.0
    idx = 0
    while time.monotonic() < deadline:
        idx += 1
        client.sendall((f'{{"jsonrpc":"2.0","id":"j{idx}",'
                        f'"method":"getjobtemplate","params":{{}}}}\n').encode())
        line = stream.readline()
        if not line:
            break
        reply = json.loads(line)
        if reply.get("method") == "getjobtemplate" and isinstance(
                reply.get("result"), dict):
            job = reply
            break
    check(job is not None, "miner delivered job")
    if before_submit:
        before_submit()
    job_id = json.dumps(job["result"]["job_id"])
    client.sendall((
        f'{{"jsonrpc":"2.0","id":"s1","method":"submit","params":{{'
        f'"height":{HEIGHT},"job_id":{job_id},"edge_bits":29,'
        f'"nonce":{fixture["nonce"]},"pow":[{fixture["proof"]}]}}}}\n'
    ).encode())
    return client, stream


def crash_scenario_db(name, boundary, submit_mode="normal",
                      before_submit=None):
    """Start pool, drive one submission until exact crash boundary, return
    Scenario/node/server handles and backup path created by caller."""
    sc = Scenario(name)
    node = mock_swap_rpc.MockSwapNode(fixture)
    node.set_submit_mode(submit_mode)
    http_server, http_thread, rpc_port = mock_swap_rpc.start_mock_server(node, 0)
    proc = sc.start(rpc_port, boundary=boundary)
    check(wait_for(sc.listening_port, 6.0), f"{name}: listening")
    holder = connect_submit(sc, sc.listening_port(), before_submit=before_submit)
    (void_client, void_stream) = holder
    def boundary_reached():
        try:
            return (boundary in sc.marker.read_text().splitlines() and
                    proc.poll() is not None)
        except FileNotFoundError:
            return False
    if not wait_for(boundary_reached, 12.0):
        relevant = [l for l in read_lines(sc.log)
                    if any(k in l for k in ("candidate", "intention", "outcome",
                                            "error", "recovery", "persistence"))]
        raise AssertionError(f"{name}: boundary {boundary} not reached, tail=" +
                             " | ".join(relevant[-20:]))
    check(proc.returncode == -signal.SIGKILL,
          f"{name}: exact boundary SIGKILL rc={proc.returncode}")
    return sc, node, http_server, http_thread, rpc_port


def stop_mock(http_server, http_thread):
    mock_swap_rpc.stop_mock_server(http_server, http_thread)


def run_open_mode_and_nonce_fail_closed():
    node = mock_swap_rpc.MockSwapNode(fixture)
    http_server, http_thread, rpc_port = mock_swap_rpc.start_mock_server(node, 0)
    try:
        # create_new missing succeeds, then refuses to clobber.
        sc = Scenario("open_mode_create_new")
        proc = start_custom(sc, rpc_port, ["--persistence-create-new"])
        check(wait_for(sc.listening_port, 6.0), "create_new fresh listening")
        sc.stop(proc)
        check(sc.db.exists(), "create_new created database")
        rc = wait_exit(start_custom(sc, rpc_port, ["--persistence-create-new"]))
        check(rc is not None and rc != 0, "create_new existing rejected")
        check("already exists" in log_text(sc),
              "create_new existing diagnostic")
        sc.cleanup()

        sc = Scenario("open_mode_open_existing_missing")
        rc = wait_exit(start_custom(sc, rpc_port, ["--persistence-open-existing"]))
        check(rc is not None and rc != 0, "open_existing missing rejected")
        check("does not exist" in log_text(sc),
              "open_existing missing diagnostic")
        sc.cleanup()

        sc = Scenario("open_mode_uninitialized_existing")
        sc.db.write_bytes(b"")
        rc = wait_exit(start_custom(sc, rpc_port, ["--persistence-open-existing"]))
        check(rc is not None and rc != 0, "open_existing uninitialized rejected")
        check("no schema" in log_text(sc),
              "open_existing uninitialized diagnostic")
        sc.cleanup()

        # interrupted first initialization resumes cleanly as interrupted.
        sc = Scenario("interrupted_initialization_resume")
        sc.db.write_bytes(b"")
        proc = start_custom(sc, rpc_port)
        check(wait_for(sc.listening_port, 6.0),
              "interrupted initialization resumes and listens")
        check("persistence_recovered" in log_text(sc),
              "interrupted initialization recovery log")
        sc.stop(proc)
        check(sql_scalar(sc.db,
                  "SELECT epoch FROM nonce_epoch WHERE key='current'") == 0,
              "interrupted init committed epoch 0 atomically")
        sc.cleanup()

        # Missing/corrupted committed nonce allocation state fails closed.
        cases = [
            ("missing_nonce_row",
             "DELETE FROM nonce_epoch WHERE key='current';",
             "missing its nonce allocation state"),
            ("corrupt_nonce_zero_sequence",
             "UPDATE nonce_epoch SET next_sequence=0 WHERE key='current';",
             "corrupted nonce allocation state"),
            ("corrupt_nonce_negative_epoch",
             "UPDATE nonce_epoch SET epoch=-1 WHERE key='current';",
             "corrupted nonce allocation state"),
            ("corrupt_nonce_text_epoch",
             "UPDATE nonce_epoch SET epoch='oops' WHERE key='current';",
             "corrupted nonce allocation state"),
            # R3-A: epochs >= 2^31 are the volatile namespace; the largest
            # persistent epoch is 2^31-1 and cannot be advanced.
            ("nonce_epoch_volatile_range",
             "UPDATE nonce_epoch SET epoch=4294967295 WHERE key='current';",
             "outside the persistent namespace"),
            ("nonce_epoch_overflow",
             "UPDATE nonce_epoch SET epoch=2147483647 WHERE key='current';",
             "nonce epoch overflow"),
            ("missing_safety_state",
             "DELETE FROM safety_state WHERE id=1;",
             "missing safety_state row"),
            ("corrupt_safety_state",
             "UPDATE safety_state SET storage_saturated=2 WHERE id=1;",
             "corrupted safety state"),
            ("missing_schema_version",
             "DELETE FROM metadata WHERE key='schema_version';",
             "missing schema_version"),
            ("future_schema_version",
             "UPDATE metadata SET value='99' WHERE key='schema_version';",
             "schema version 99"),
            ("missing_templates_table",
             "DROP TABLE templates;",
             "missing required table: templates"),
        ]
        for name, sql, needle in cases:
            known = Scenario("nonce_state_" + name)
            proc = start_custom(known, rpc_port)
            check(wait_for(known.listening_port, 6.0),
                  f"{name}: base db created")
            known.stop(proc)
            sql_exec(known.db, sql)
            rc = wait_exit(start_custom(known, rpc_port))
            check(rc is not None and rc != 0, f"{name}: fails closed")
            check(needle in log_text(known),
                  f"{name}: diagnostic contains '{needle}'")
            known.cleanup()
    finally:
        stop_mock(http_server, http_thread)


def run_intention_uniqueness():
    sc, node, http_server, http_thread, rpc_port = crash_scenario_db(
        "intention_uniqueness", "after_intention_commit_before_transmission")
    try:
        check(len(node.submit_ledger) == 0,
              "intention uniqueness: no submission before crash")
        check(sql_scalar(sc.db, "SELECT COUNT(*) FROM candidates") == 1,
              "intention uniqueness: one durable candidate")
        check(sql_scalar(sc.db, "SELECT COUNT(*) FROM submission_intentions") == 1,
              "intention uniqueness: one durable intention")
        conn = sqlite3.connect(str(sc.db))
        try:
            row = conn.execute(
                "SELECT candidate_admission_sequence, canonical_block_hash, height, "
                "parent_hash, network_difficulty, attempt_generation "
                "FROM submission_intentions").fetchone()
            check(row is not None, "intention row readable")
            candidate = conn.execute(
                "SELECT admission_sequence, canonical_block_hash, height, "
                "previous_hash, network_difficulty FROM candidates").fetchone()
            check(candidate is not None, "candidate row readable")
            seq, canonical_hash, height, parent, difficulty, generation = row
            failed_duplicate = False
            try:
                conn.execute(
                    "INSERT INTO submission_intentions ("
                    "candidate_admission_sequence, canonical_block_hash, "
                    "attempt_generation, controller_lifetime, transport_lifetime, "
                    "height, parent_hash, network_difficulty, authority_generation, "
                    "deadline_ms, gate_epoch, created_ms) "
                    "VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)",
                    (seq, canonical_hash, int(generation) + 100, 999, 888, height,
                     parent, difficulty, 77, 999999, 99, 1234))
                conn.commit()
            except sqlite3.IntegrityError:
                failed_duplicate = True
            check(failed_duplicate,
                  "duplicate intention with different generation/lifetimes rejected by schema")
            conn.rollback()
            failed_candidate_dup = False
            try:
                conn.execute(
                    "INSERT INTO candidates ("
                    "admission_sequence, canonical_block_hash, pow_hash, cycle_digest, "
                    "height, previous_hash, template_id, template_content_digest, "
                    "nonce8, search_nonce, proof, share_difficulty, network_difficulty, "
                    "pre_pow, serialized_block, hashing_blob, miner_tx_unlock_time, "
                    "session, job_generation, wire_id_numeric, wire_id_text, "
                    "admission_parent_class, authority_generation, daemon_generation, "
                    "admitted_ms, lifecycle_state, submission_attempts, confirmations, "
                    "chain_height, canonical, matured, eligibility_failed, "
                    "last_eligibility_failure, last_observation) "
                    "SELECT admission_sequence + 777, canonical_block_hash, pow_hash, "
                    "cycle_digest, height, previous_hash, template_id, "
                    "template_content_digest, nonce8, search_nonce, proof, "
                    "share_difficulty, network_difficulty, pre_pow, serialized_block, "
                    "hashing_blob, miner_tx_unlock_time, session, job_generation, "
                    "wire_id_numeric, wire_id_text, admission_parent_class, "
                    "authority_generation, daemon_generation, admitted_ms, "
                    "lifecycle_state, submission_attempts, confirmations, "
                    "chain_height, canonical, matured, eligibility_failed, "
                    "last_eligibility_failure, last_observation FROM candidates LIMIT 1")
                conn.commit()
            except sqlite3.IntegrityError:
                failed_candidate_dup = True
            check(failed_candidate_dup,
                  "alternate admission sequence with same canonical identity rejected")
        finally:
            conn.close()
        # Restart twice: unresolved durable intention is non-retransmittable
        # and no new row can be created across process lifetimes.
        for restart in range(2):
            listen_before = sc.listening_count()
            proc = sc.start(rpc_port)
            check(wait_for(lambda: sc.listening_count() > listen_before, 8.0),
                  f"intention restart {restart} listening")
            time.sleep(0.4)
            sc.stop(proc)
            check(len(node.submit_ledger) == 0,
                  "intention unresolved never retransmitted after restart")
            check(sql_scalar(sc.db,
                      "SELECT COUNT(*) FROM submission_intentions") == 1,
                  "intention record preserved, not deleted or duplicated")
            check(sql_scalar(sc.db,
                      "SELECT COUNT(*) FROM candidates") == 1,
                  "candidate identity preserved across restart")
    finally:
        stop_mock(http_server, http_thread)
        sc.cleanup()


def run_corruption_fail_closed():
    node = mock_swap_rpc.MockSwapNode(fixture)
    http_server, http_thread, rpc_port = mock_swap_rpc.start_mock_server(node, 0)
    base_dir = pathlib.Path(tempfile.mkdtemp(prefix="mp006r2_corrupt_base_"))
    try:
        # Base with committed template+candidate (after admission commit).
        sc_adm, node_adm, hs, ht, port_adm = crash_scenario_db(
            "corrupt_base_admission", "after_admission_commit")
        base_admission = base_dir / "admission.db"
        backup_db(sc_adm.db, base_admission)
        sc_adm.cleanup()
        stop_mock(hs, ht)

        mutations = [
            ("candidate_pow_hash",
             "UPDATE candidates SET pow_hash=randomblob(32) WHERE admission_sequence=1;"),
            ("candidate_canonical_hash",
             "UPDATE candidates SET canonical_block_hash=randomblob(32) WHERE admission_sequence=1;"),
            ("candidate_cycle_digest",
             "UPDATE candidates SET cycle_digest=randomblob(32) WHERE admission_sequence=1;"),
            ("candidate_nonce8",
             "UPDATE candidates SET nonce8=nonce8+1 WHERE admission_sequence=1;"),
            ("candidate_search_nonce",
             "UPDATE candidates SET search_nonce=search_nonce+1 WHERE admission_sequence=1;"),
            ("candidate_proof",
             "UPDATE candidates SET proof=randomblob(128) WHERE admission_sequence=1;"),
            ("candidate_proof_short",
             "UPDATE candidates SET proof=randomblob(64) WHERE admission_sequence=1;"),
            ("candidate_serialized_block",
             "UPDATE candidates SET serialized_block=zeroblob(266) WHERE admission_sequence=1;"),
            ("candidate_hashing_blob",
             "UPDATE candidates SET hashing_blob=randomblob(83) WHERE admission_sequence=1;"),
            ("candidate_pre_pow",
             "UPDATE candidates SET pre_pow=randomblob(83) WHERE admission_sequence=1;"),
            ("candidate_template_digest",
             "UPDATE candidates SET template_content_digest=randomblob(32) WHERE admission_sequence=1;"),
            ("candidate_lifecycle_contradiction",
             "UPDATE candidates SET lifecycle_state=9 WHERE admission_sequence=1;"),
            ("candidate_canonical_flag",
             "UPDATE candidates SET canonical=1 WHERE admission_sequence=1;"),
            ("candidate_wrong_type",
             "UPDATE candidates SET nonce8='not-an-integer' WHERE admission_sequence=1;"),
            ("template_original_blob",
             "UPDATE templates SET original_blob=zeroblob(266);"),
            ("template_hashing_blob",
             "UPDATE templates SET hashing_blob=randomblob(83);"),
            ("template_tree_root",
             "UPDATE templates SET transaction_tree_root=randomblob(32);"),
            ("template_tx_hashes",
             "UPDATE templates SET tx_hashes_blob=randomblob(32);"),
            ("template_missing_row",
             "DELETE FROM templates;"),
        ]
        for name, sql in mutations:
            corrupt = Scenario("corrupt_" + name)
            backup_db(base_admission, corrupt.db)
            sql_exec(corrupt.db, sql)
            rc = wait_exit(start_custom(corrupt, rpc_port))
            check(rc is not None and rc != 0, f"{name}: corrupt DB fails closed")
            text = log_text(corrupt)
            check("persisted recovery validation failed" in text or
                  "malformed persisted candidate record" in text or
                  "malformed persisted template record" in text or
                  "schema v1 -> v2 migration" in text,
                  f"{name}: actionable recovery validation diagnostic")
            corrupt.cleanup()
        # Unmutated base restarts cleanly and does not retransmit.
        healthy = Scenario("corrupt_base_healthy_restart")
        backup_db(base_admission, healthy.db)
        proc = start_custom(healthy, rpc_port)
        check(wait_for(healthy.listening_port, 6.0),
              "unmutated base restarts successfully")
        # R3-J: the base crashed after admission and before any intention, so
        # the recovered candidate is definitively unsubmitted: exactly one
        # fresh first intention and one transmission, never more.
        check(wait_for(lambda: len(node.submit_ledger) >= 1, 4.0),
              "recovered no-intention candidate receives a fresh first intention")
        time.sleep(0.3)
        healthy.stop(proc)
        check(len(node.submit_ledger) == 1,
              "recovered no-intention candidate transmitted exactly once")
        healthy.cleanup()

        # Intention corruption base and mutations.
        sc_int, node_int, hs, ht, port_int = crash_scenario_db(
            "corrupt_base_intention", "after_intention_commit_before_transmission")
        base_intention = base_dir / "intention.db"
        backup_db(sc_int.db, base_intention)
        sc_int.cleanup()
        stop_mock(hs, ht)
        intention_mutations = [
            ("intention_canonical_hash",
             "UPDATE submission_intentions SET canonical_block_hash=randomblob(32);",
             "persisted recovery validation failed"),
            ("intention_height",
             "UPDATE submission_intentions SET height=height+1;",
             "persisted recovery validation failed"),
            ("intention_parent_hash",
             "UPDATE submission_intentions SET parent_hash=randomblob(32);",
             "persisted recovery validation failed"),
            ("intention_network_difficulty",
             "UPDATE submission_intentions SET network_difficulty='3';",
             "persisted recovery validation failed"),
            ("intention_malformed_type",
             "UPDATE submission_intentions SET canonical_block_hash='oops';",
             "malformed persisted submission intention record"),
            # Caught by the open-time foreign-key integrity check before the
            # semantic validator runs.
            ("intention_orphan_candidate",
             "DELETE FROM candidates;",
             "reference missing candidate records"),
        ]
        for name, sql, needle in intention_mutations:
            corrupt = Scenario("corrupt_" + name)
            backup_db(base_intention, corrupt.db)
            sql_exec(corrupt.db, sql)
            rc = wait_exit(start_custom(corrupt, rpc_port))
            check(rc is not None and rc != 0, f"{name}: corrupt DB fails closed")
            check(needle in log_text(corrupt),
                  f"{name}: actionable diagnostic")
            corrupt.cleanup()

        # Outcome/attempt corruption base (accepted outcome committed).
        sc_out, node_out, hs, ht, port_out = crash_scenario_db(
            "corrupt_base_outcome", "after_outcome_commit")
        check(len(node_out.submit_ledger) == 1,
              "outcome corruption base submitted once")
        base_outcome = base_dir / "outcome.db"
        backup_db(sc_out.db, base_outcome)
        sc_out.cleanup()
        stop_mock(hs, ht)
        check(sql_scalar(base_outcome,
                  "SELECT COUNT(*) FROM submission_attempts") == 1,
              "outcome base has persisted attempt evidence")
        outcome_mutations = [
            ("attempt_outcome_contradiction",
             "UPDATE submission_attempts SET outcome=3;"),
            ("attempt_missing_response_evidence",
             "UPDATE submission_attempts SET response_received=0;"),
            ("attempt_finished_before_started",
             "UPDATE submission_attempts SET started_ms=1000, finished_ms=500;"),
            ("attempt_malformed_late_flag",
             "UPDATE submission_attempts SET late=7;"),
            ("attempt_missing_row",
             "DELETE FROM submission_attempts;"),
            ("candidate_confirmed_without_evidence",
             "UPDATE candidates SET lifecycle_state=12, canonical=1, confirmations=5;"),
        ]
        for name, sql in outcome_mutations:
            corrupt = Scenario("corrupt_" + name)
            backup_db(base_outcome, corrupt.db)
            sql_exec(corrupt.db, sql)
            rc = wait_exit(start_custom(corrupt, rpc_port))
            check(rc is not None and rc != 0, f"{name}: corrupt DB fails closed")
            text = log_text(corrupt)
            check("persisted recovery validation failed" in text or
                  "malformed persisted submission attempt record" in text or
                  "malformed persisted chain evidence record" in text,
                  f"{name}: actionable recovery validation diagnostic")
            corrupt.cleanup()

        # Chain evidence corruption base (confirmed candidate with evidence).
        sc_conf = Scenario("corrupt_base_confirmed")
        node_conf = mock_swap_rpc.MockSwapNode(fixture)
        hs_conf, ht_conf, port_conf = mock_swap_rpc.start_mock_server(node_conf, 0)
        try:
            proc_conf = sc_conf.start(port_conf)
            check(wait_for(sc_conf.listening_port, 6.0),
                  "confirmed corruption base listening")
            holder_conf = connect_submit(sc_conf, sc_conf.listening_port())
            check(wait_for(lambda: "block_confirmed" in log_text(sc_conf), 8.0),
                  "confirmed corruption base reached confirmed state")
            sc_conf.stop(proc_conf)
            check(sql_scalar(sc_conf.db,
                      "SELECT COUNT(*) FROM chain_evidence") >= 1,
                  "confirmed corruption base has chain evidence")
        finally:
            stop_mock(hs_conf, ht_conf)
        base_confirmed = base_dir / "confirmed.db"
        backup_db(sc_conf.db, base_confirmed)
        sc_conf.cleanup()
        evidence_mutations = [
            ("evidence_invalid_event",
             "UPDATE chain_evidence SET event='bogus_event';"),
            ("evidence_invalid_transition",
             "UPDATE chain_evidence SET state_before=12, state_after=12;"),
            ("evidence_candidate_hash",
             "UPDATE chain_evidence SET candidate_hash=randomblob(32);"),
            ("evidence_canonical_flag",
             "UPDATE chain_evidence SET canonical=0;"),
            ("evidence_malformed_observation",
             "UPDATE chain_evidence SET observation='oops';"),
            ("evidence_orphan_candidate",
             "UPDATE chain_evidence SET candidate_admission_sequence=99;"),
        ]
        for name, sql in evidence_mutations:
            corrupt = Scenario("corrupt_" + name)
            backup_db(base_confirmed, corrupt.db)
            sql_exec(corrupt.db, sql)
            rc = wait_exit(start_custom(corrupt, rpc_port))
            check(rc is not None and rc != 0, f"{name}: corrupt DB fails closed")
            text = log_text(corrupt)
            check("persisted recovery validation failed" in text or
                  "malformed persisted chain evidence record" in text or
                  "reference missing candidate records" in text,
                  f"{name}: actionable recovery validation diagnostic")
            corrupt.cleanup()
    finally:
        stop_mock(http_server, http_thread)
        shutil.rmtree(base_dir, ignore_errors=True)


def run_partial_http_transmission():
    for mode in ("partial_request_close", "partial_request_reset"):
        sc = Scenario("partial_http_" + mode)
        node = mock_swap_rpc.MockSwapNode(fixture)
        node.set_submit_mode("normal")
        http_server, http_thread, rpc_port = mock_swap_rpc.start_mock_server(node, 0)
        try:
            proc = sc.start(rpc_port, boundary="after_outcome_commit")
            check(wait_for(sc.listening_port, 6.0), f"{mode}: listening")
            holder = connect_submit(
                sc, sc.listening_port(),
                before_submit=lambda: node.set_connection_fault(mode))
            (void_client, void_stream) = holder
            def partial_boundary_reached():
                try:
                    return ("after_outcome_commit" in
                            sc.marker.read_text().splitlines() and
                            proc.poll() is not None)
                except FileNotFoundError:
                    return False
            check(wait_for(partial_boundary_reached, 12.0),
                  f"{mode}: outcome commit boundary reached after partial exchange")
            check(proc.returncode == -signal.SIGKILL,
                  f"{mode}: process killed at exact outcome commit boundary")
            check(node.partial_requests >= 1,
                  f"{mode}: mock daemon observed actual partial request bytes")
            check(len(node.submit_ledger) == 0,
                  f"{mode}: mock daemon never recorded full submission receipt")
            check(sql_scalar(sc.db,
                      "SELECT COUNT(*) FROM submission_attempts") == 1,
                  f"{mode}: one attempt evidence record persisted")
            outcome = sql_scalar(sc.db,
                "SELECT outcome FROM submission_attempts LIMIT 1")
            bytes_sent = sql_scalar(sc.db,
                "SELECT request_bytes_sent FROM submission_attempts LIMIT 1")
            check(outcome == 3,
                  f"{mode}: partial transmission classified unknown outcome")
            check(bytes_sent is not None and int(bytes_sent) > 0,
                  f"{mode}: positive transmitted bytes recorded")
            node.set_connection_fault(None)
            listen_before = sc.listening_count()
            proc2 = sc.start(rpc_port)
            check(wait_for(lambda: sc.listening_count() > listen_before, 8.0),
                  f"{mode}: restart after partial transmission")
            time.sleep(0.4)
            sc.stop(proc2)
            check(len(node.submit_ledger) == 0,
                  f"{mode}: partial transmission never blindly retransmitted")
            check(sql_scalar(sc.db,
                      "SELECT COUNT(*) FROM submission_attempts") == 1,
                  f"{mode}: no duplicate attempt evidence after restart")
        finally:
            stop_mock(http_server, http_thread)
            sc.cleanup()


def run_positive_restart_reconciliation():
    # Lost acknowledgment commits unknown outcome/attempt; daemon canonical
    # chain contains block. Restart uses actual transport lifetime to issue
    # reconciliation queries and reach confirmed state with no retransmit.
    sc, node, http_server, http_thread, rpc_port = crash_scenario_db(
        "positive_restart_reconciliation", "after_outcome_commit",
        submit_mode="lost_ack")
    try:
        check(len(node.submit_ledger) == 1,
              "positive reconciliation: one pre-crash submission receipt")
        check(sql_scalar(sc.db,
                  "SELECT lifecycle_state FROM candidates LIMIT 1") == 11,
              "positive reconciliation: candidate recovered as unknown_outcome")
        info_before = node.info_requests
        header_hash_before = node.header_by_hash_requests
        header_height_before = node.header_by_height_requests
        listen_before = sc.listening_count()
        proc2 = sc.start(rpc_port)
        check(wait_for(lambda: sc.listening_count() > listen_before, 8.0),
              "positive reconciliation: restart listening")
        confirmed = wait_for(
            lambda: "block_confirmed" in log_text(sc), 8.0)
        check(confirmed,
              "positive reconciliation: recovered unknown outcome confirmed via actual responses")
        check(len(node.submit_ledger) == 1,
              "positive reconciliation: no duplicate submission after restart")
        check(node.info_requests >= info_before + 2,
              "positive reconciliation: actual status queries reached daemon")
        check(node.header_by_hash_requests >= header_hash_before + 1,
              "positive reconciliation: actual header-by-hash query reached daemon")
        check(node.header_by_height_requests >= header_height_before + 1,
              "positive reconciliation: actual header-by-height query reached daemon")
        sc.stop(proc2)
        check(sql_scalar(sc.db,
                  "SELECT lifecycle_state FROM candidates LIMIT 1") == 12,
              "positive reconciliation: confirmed state persisted durably")
        check(sql_scalar(sc.db,
                  "SELECT COUNT(*) FROM chain_evidence WHERE event='block_confirmed'") >= 1,
              "positive reconciliation: durable confirmation evidence persisted")
    finally:
        stop_mock(http_server, http_thread)
        sc.cleanup()


def run_durable_saturation():
    sc = Scenario("durable_saturation")
    node = mock_swap_rpc.MockSwapNode(fixture)
    http_server, http_thread, rpc_port = mock_swap_rpc.start_mock_server(node, 0)
    try:
        proc = sc.start(rpc_port)
        # Use a tight serialized-block cap so the authoritative admission is
        # rejected, latching storage saturation and persisting it synchronously.
        # Re-launch with extra arg through custom start.
        sc.stop(proc)
    finally:
        stop_mock(http_server, http_thread)
    sc.cleanup()

    sc = Scenario("durable_saturation")
    node = mock_swap_rpc.MockSwapNode(fixture)
    http_server, http_thread, rpc_port = mock_swap_rpc.start_mock_server(node, 0)
    try:
        proc = start_custom(sc, rpc_port, ["--max-candidate-serialized-block-bytes", "100"])
        check(wait_for(sc.listening_port, 6.0), "saturation: listening")
        holder = connect_submit(sc, sc.listening_port())
        (void_client, void_stream) = holder
        check(wait_for(lambda: "candidate_storage_saturation_evidence" in
                       log_text(sc), 6.0),
              "saturation: admission capacity rejection observed")
        time.sleep(0.2)
        check(len(node.submit_ledger) == 0,
              "saturation: zero submissions while latched")
        sc.stop(proc)
        check(sql_scalar(sc.db,
                  "SELECT storage_saturated FROM safety_state WHERE id=1") == 1,
              "saturation: latch committed durably")
        check(sql_scalar(sc.db,
                  "SELECT COUNT(*) FROM candidates") == 0,
              "saturation: rejected candidate not committed")
        listen_before = sc.listening_count()
        proc2 = sc.start(rpc_port)
        check(wait_for(lambda: sc.listening_count() > listen_before, 8.0),
              "saturation: restart listens with restored latch")
        check(wait_for(lambda: "mining_paused_block_storage_saturation" in
                       log_text(sc), 4.0),
              "saturation: restored latch pauses mining on restart")
        sc.stop(proc2)
        check(sql_scalar(sc.db,
                  "SELECT storage_saturated FROM safety_state WHERE id=1") == 1,
              "saturation: latch remains durable across restart")
    finally:
        stop_mock(http_server, http_thread)
        sc.cleanup()


def run_storage_failure_qualification():
    node = mock_swap_rpc.MockSwapNode(fixture)
    http_server, http_thread, rpc_port = mock_swap_rpc.start_mock_server(node, 0)
    try:
        # Storage permission error on new database path.
        sc = Scenario("storage_permission_error")
        ro_dir = sc.tmp / "readonly"
        ro_dir.mkdir()
        os.chmod(ro_dir, 0o555)
        sc.db = ro_dir / "micropool.db"
        try:
            rc = wait_exit(start_custom(sc, rpc_port))
            check(rc is not None and rc != 0,
                  "permission error: server fails closed at startup")
            text = log_text(sc)
            check("persistence initialization failed" in text and
                  ("unable to open database file" in text or "permission" in text.lower()),
                  "permission error: actionable diagnostic")
            check(len(node.submit_ledger) == 0,
                  "permission error: zero submissions")
        finally:
            os.chmod(ro_dir, 0o755)
            sc.cleanup()

        # SQLite capacity exhaustion (bounded max_page_count < schema pages):
        # initialization/epoch transaction rolls back atomically and fails closed.
        sc = Scenario("sqlite_capacity_exhaustion")
        rc = wait_exit(start_custom(sc, rpc_port,
                                    ["--persistence-max-page-count", "25"]))
        check(rc is not None and rc != 0,
              "capacity exhaustion: startup fails closed at SQLITE_FULL")
        text = log_text(sc)
        check("persistence initialization failed" in text and
              ("full" in text.lower() or "disk" in text.lower()),
              "capacity exhaustion: SQLITE_FULL diagnostic recorded")
        check(len(node.submit_ledger) == 0,
              "capacity exhaustion: zero submissions")
        if sc.db.exists():
            check(sql_scalar(sc.db,
                      "SELECT COUNT(*) FROM sqlite_master WHERE type='table' "
                      "AND name='nonce_epoch'") == 0,
                  "capacity exhaustion: interrupted schema/epoch transaction rolled back")
        sc.cleanup()
    finally:
        stop_mock(http_server, http_thread)




def run_atomic_lifecycle_crash_windows():
    # Crash before outcome commit: no attempt evidence or lifecycle update is
    # visible; restart conservatively recovers without inventing observations.
    sc, node, hs, ht, rpc_port = crash_scenario_db(
        "atomic_before_outcome_commit", "before_outcome_commit")
    try:
        check(sql_scalar(sc.db,
                  "SELECT lifecycle_state FROM candidates LIMIT 1") == 7,
              "atomic before outcome: candidate remains submission_attempted")
        check(sql_scalar(sc.db, "SELECT COUNT(*) FROM submission_attempts") == 0,
              "atomic before outcome: no attempt evidence committed")
        check(sql_scalar(sc.db, "SELECT COUNT(*) FROM submission_intentions") == 1,
              "atomic before outcome: durable intention preserved")
        check(sql_scalar(sc.db, "SELECT COUNT(*) FROM chain_evidence") == 0,
              "atomic before outcome: no chain evidence before restart")
        listen_before = sc.listening_count()
        proc2 = sc.start(rpc_port)
        check(wait_for(lambda: sc.listening_count() > listen_before, 8.0),
              "atomic before outcome: restart listens")
        time.sleep(0.4)
        sc.stop(proc2)
        check(len(node.submit_ledger) == 1,
              "atomic before outcome: no retransmission after restart")
        check(sql_scalar(sc.db, "SELECT COUNT(*) FROM submission_attempts") == 0,
              "atomic before outcome: recovery invents no attempt observation")
        # Any post-restart chain evidence must be a genuine reconciliation
        # transition from the recovered unknown state, not a fabricated outcome.
        if sql_scalar(sc.db, "SELECT COUNT(*) FROM chain_evidence") > 0:
            check(sql_scalar(sc.db,
                      "SELECT COUNT(*) FROM chain_evidence WHERE event='block_confirmed' "
                      "AND state_before=11 AND state_after=12") >= 1,
                  "atomic before outcome: post-restart evidence is coherent reconciliation")
    finally:
        stop_mock(hs, ht)
        sc.cleanup()

    # Crash after outcome commit: attempt evidence and accepted lifecycle state
    # were committed atomically; restart reconciles to confirmed without
    # inventing missing confirmations or retransmitting.
    sc, node, hs, ht, rpc_port = crash_scenario_db(
        "atomic_after_outcome_commit", "after_outcome_commit")
    try:
        check(sql_scalar(sc.db,
                  "SELECT lifecycle_state FROM candidates LIMIT 1") == 9,
              "atomic after outcome: accepted state committed")
        check(sql_scalar(sc.db, "SELECT COUNT(*) FROM submission_attempts") == 1,
              "atomic after outcome: exactly one attempt evidence committed")
        check(sql_scalar(sc.db,
                  "SELECT outcome FROM submission_attempts LIMIT 1") == 1,
              "atomic after outcome: accepted attempt outcome committed")
        check(sql_scalar(sc.db,
                  "SELECT response_received FROM submission_attempts LIMIT 1") == 1 and
              sql_scalar(sc.db,
                  "SELECT transmission_started FROM submission_attempts LIMIT 1") == 1,
              "atomic after outcome: transport evidence coherent")
        check(sql_scalar(sc.db,
                  "SELECT COUNT(*) FROM chain_evidence") == 0,
              "atomic after outcome: no premature chain evidence")
        listen_before = sc.listening_count()
        proc2 = sc.start(rpc_port)
        check(wait_for(lambda: sc.listening_count() > listen_before, 8.0),
              "atomic after outcome: restart listens")
        check(wait_for(lambda: "block_confirmed" in log_text(sc), 8.0),
              "atomic after outcome: restart confirms block")
        sc.stop(proc2)
        check(sql_scalar(sc.db,
                  "SELECT lifecycle_state FROM candidates LIMIT 1") == 12,
              "atomic after outcome: durable state confirmed")
        check(sql_scalar(sc.db,
                  "SELECT COUNT(*) FROM chain_evidence WHERE event='block_confirmed'") >= 1,
              "atomic after outcome: confirmation evidence committed")
        check(sql_scalar(sc.db, "SELECT COUNT(*) FROM submission_attempts") == 1,
              "atomic after outcome: attempt evidence count remains one")
        check(len(node.submit_ledger) == 1,
              "atomic after outcome: no retransmission after restart")
    finally:
        stop_mock(hs, ht)
        sc.cleanup()

    # Crash immediately after chain-evidence/lifecycle transaction commit:
    # candidate state and evidence match atomically.
    sc, node, hs, ht, rpc_port = crash_scenario_db(
        "atomic_after_chain_evidence_commit",
        "after_chain_evidence_commit")
    try:
        check(len(node.submit_ledger) == 1,
              "atomic chain evidence: one submission before crash")
        state = sql_scalar(sc.db,
            "SELECT lifecycle_state FROM candidates LIMIT 1")
        ev_rows = sql_scalar(sc.db, "SELECT COUNT(*) FROM chain_evidence")
        ev_after = sql_scalar(sc.db,
            "SELECT state_after FROM chain_evidence ORDER BY id DESC LIMIT 1")
        check(state == 12 and ev_rows >= 1 and ev_after == 12,
              "atomic chain evidence: lifecycle state and evidence commit together")
        check(sql_scalar(sc.db,
                  "SELECT canonical FROM candidates LIMIT 1") == 1 and
              sql_scalar(sc.db,
                  "SELECT confirmations FROM candidates LIMIT 1") >= 1,
              "atomic chain evidence: canonical confirmation fields coherent")
        listen_before = sc.listening_count()
        proc2 = sc.start(rpc_port)
        check(wait_for(lambda: sc.listening_count() > listen_before, 8.0),
              "atomic chain evidence: restart listens")
        time.sleep(0.3)
        sc.stop(proc2)
        check(len(node.submit_ledger) == 1,
              "atomic chain evidence: no retransmission after restart")
        check(sql_scalar(sc.db,
                  "SELECT COUNT(*) FROM submission_attempts") == 1,
              "atomic chain evidence: attempt evidence preserved")
    finally:
        stop_mock(hs, ht)
        sc.cleanup()

def main():
    # Preserve and run the complete original 16-scenario MP-006-R1 harness.
    captured = io.StringIO()
    with contextlib.redirect_stdout(captured):
        original_rc = r1.main()
    if original_rc != 0:
        print(captured.getvalue())
        raise AssertionError("original 16 crash scenarios failed")
    original_results = list(r1.results)

    run_open_mode_and_nonce_fail_closed()
    run_intention_uniqueness()
    run_corruption_fail_closed()
    run_partial_http_transmission()
    run_positive_restart_reconciliation()
    run_durable_saturation()
    run_storage_failure_qualification()
    run_atomic_lifecycle_crash_windows()
    extra_results = [
        {"scenario": "open_mode_and_nonce_fail_closed", "passed": True},
        {"scenario": "durable_intention_uniqueness", "passed": True},
        {"scenario": "recovery_corruption_fail_closed", "passed": True},
        {"scenario": "partial_request_close_http_transmission", "passed": True},
        {"scenario": "partial_request_reset_http_transmission", "passed": True},
        {"scenario": "positive_restart_reconciliation", "passed": True},
        {"scenario": "durable_saturation_restart", "passed": True},
        {"scenario": "storage_permission_error", "passed": True},
        {"scenario": "sqlite_capacity_exhaustion", "passed": True},
        {"scenario": "atomic_before_outcome_commit", "passed": True},
        {"scenario": "atomic_after_outcome_commit", "passed": True},
        {"scenario": "atomic_after_chain_evidence_commit", "passed": True},
    ]
    r1.results.extend(extra_results)

    print(json.dumps({
        "checks": r1.checks,
        "original_16_scenarios": len(original_results),
        "total_scenarios": len(r1.results),
        "results": r1.results,
    }, indent=2))
    return 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except Exception as exc:
        print(f"FAIL: {exc}")
        print(json.dumps({"checks": r1.checks, "results": r1.results}, indent=2))
        sys.exit(1)
