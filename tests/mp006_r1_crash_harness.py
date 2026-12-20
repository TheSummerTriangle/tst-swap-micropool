#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 TST Swap MicroPool contributors
"""MP-006-R1 real subprocess crash/restart qualification.

Every crash scenario runs a real pool subprocess and a real isolated Python
mock daemon. The pool process terminates itself at the exact injected code
boundary (MP_CRASH_BOUNDARY) after writing MP_CRASH_MARKER, proving the named
boundary was reached. The mock daemon stays alive across pool restarts and its
submission ledger is recorded persistently for every phase.
"""
import json
import os
import pathlib
import selectors
import signal
import socket
import sqlite3
import subprocess
import sys
import tempfile
import time

import atexit
import shutil

import mock_swap_rpc
import harness_processes

# MP-006-R3 (brief section 16): scenario directories are removed at exit even
# when a scenario raises before its cleanup() runs, after every spawned
# process has been reaped.
_SCENARIO_DIRS = []


def _remove_scenario_dirs():
    harness_processes.reap_all()
    for d in _SCENARIO_DIRS:
        shutil.rmtree(d, ignore_errors=True)


atexit.register(_remove_scenario_dirs)

SERVER = pathlib.Path(sys.argv[1])
FIXTURES = pathlib.Path(sys.argv[2])

HEIGHT = 16276122
fixture = mock_swap_rpc.load_template_fixture(FIXTURES, HEIGHT)
EXPECTED = fixture["block_hash"]

results = []
checks = 0


def check(ok, why):
    global checks
    checks += 1
    if not ok:
        raise AssertionError(why)


def read_lines(path):
    try:
        return path.read_text(errors="replace").splitlines()
    except FileNotFoundError:
        return []


def wait_for(predicate, timeout=8.0, interval=0.02):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        if predicate():
            return True
        time.sleep(interval)
    return predicate()


class Scenario:
    def __init__(self, name):
        self.name = name
        self.tmp = pathlib.Path(tempfile.mkdtemp(prefix="mp006r1_"))
        _SCENARIO_DIRS.append(self.tmp)
        self.db = self.tmp / "micropool.db"
        self.log = self.tmp / "server.log"
        self.ledger_file = self.tmp / "ledger.jsonl"
        self.marker = self.tmp / "crash_marker.txt"

    def cleanup(self):
        import shutil
        shutil.rmtree(self.tmp, ignore_errors=True)

    def record_ledger(self, node):
        with open(self.ledger_file, "w") as f:
            for e in node.submit_ledger:
                f.write(json.dumps(e) + "\n")

    def base_args(self, rpc_port):
        return [
            str(SERVER), "--mock-mode", "--bind", "127.0.0.1", "--port", "0",
            "--mock-rpc-port", str(rpc_port),
            "--mock-rpc-wallet-address", "mock-wallet-address",
            "--mock-submit-blocks",
            "--mock-submission-expected-block-hash", EXPECTED,
            "--tip-poll-interval-ms", "20", "--template-poll-interval-ms", "20",
            "--rpc-timeout-ms", "120", "--rpc-connect-timeout-ms", "50",
            "--status-stale-ms", "1200", "--template-freshness-ms", "5000",
            "--outage-invalidate-ms", "1500", "--retry-initial-ms", "10",
            "--retry-max-ms", "80", "--reconciliation-interval-ms", "20",
            "--eligibility-retry-ms", "20", "--submission-owner-deadline-ms", "500",
            # Floor 0: the first lifetime of a fresh database reserves the
            # historical fixture namespace; every restart reserves a new epoch.
            "--nonce-epoch", "0", "--nonce-first-sequence", "176515",
            "--persistence-enabled", "--persistence-database-path", str(self.db),
            "--persistence-wal-mode", "--persistence-synchronous-full",
            "--persistence-integrity-check-on-open",
            "--log-level", "info",
        ]

    def start(self, rpc_port, boundary=None, fault_after=None):
        env = os.environ.copy()
        if boundary:
            env["MP_CRASH_BOUNDARY"] = boundary
            env["MP_CRASH_MARKER"] = str(self.marker)
        if fault_after is not None:
            env["MP_PERSISTENCE_FAULT_AFTER"] = str(fault_after)
        logf = open(self.log, "a")
        return harness_processes.spawn(self.base_args(rpc_port), stdout=logf,
                                       stderr=logf, env=env)

    def stop(self, proc, wait=5.0):
        harness_processes.reap(proc, wait)

    def marker_reached(self):
        return self.marker.exists() and self.name in self.marker.read_text().splitlines()

    def listening_port(self):
        for line in reversed(read_lines(self.log)):
            if '"event":"listening"' in line:
                try:
                    obj = json.loads(line)
                    if obj.get("event") == "listening":
                        return int(obj["port"])
                except Exception:
                    pass
        return 0

    def listening_count(self):
        return sum(1 for line in read_lines(self.log)
                   if '"event":"listening"' in line)

    def drive_submission(self, port, expected_node, timeout=8.0):
        """Connect a TCP miner, get a job and submit the historical proof."""
        client = socket.create_connection(("127.0.0.1", port), timeout=3)
        client.settimeout(1.0)
        stream = client.makefile("rb")
        client.sendall((b'{"jsonrpc":"2.0","id":"l1","method":"login","params":'
                        b'{"login":"crash-miner.1","pass":"x"}}\n'))
        line = stream.readline()
        check(json.loads(line)["result"] == "ok", "miner login")
        job = None
        deadline = time.monotonic() + timeout
        idx = 0
        while time.monotonic() < deadline:
            idx += 1
            try:
                client.sendall((f'{{"jsonrpc":"2.0","id":"j{idx}",'
                                f'"method":"getjobtemplate","params":{{}}}}\n').encode())
                line = stream.readline()
            except Exception:
                break
            if not line:
                break
            reply = json.loads(line)
            if reply.get("method") == "getjobtemplate" and isinstance(reply.get("result"), dict):
                job = reply
                break
            if idx > 500:
                break
            time.sleep(0.02)
        check(job is not None, "miner delivered job")
        job_id = json.dumps(job["result"]["job_id"])
        client.sendall((
            f'{{"jsonrpc":"2.0","id":"s1","method":"submit","params":{{'
            f'"height":{HEIGHT},"job_id":{job_id},"edge_bits":29,'
            f'"nonce":{fixture["nonce"]},"pow":[{fixture["proof"]}]}}}}\n'
        ).encode())
        check(wait_for(lambda: expected_node() >= 1, timeout), "daemon received submission")
        return client, stream

    def epoch(self):
        conn = None
        try:
            conn = sqlite3.connect(self.db)
            row = conn.execute("SELECT epoch FROM nonce_epoch WHERE key='current'").fetchone()
            return row[0] if row else None
        except Exception:
            return None
        finally:
            if conn is not None:
                conn.close()

    def intention_count(self):
        conn = None
        try:
            conn = sqlite3.connect(self.db)
            return conn.execute("SELECT COUNT(*) FROM submission_intentions").fetchone()[0]
        except Exception:
            return None
        finally:
            if conn:
                conn.close()

    def candidate_rows(self):
        conn = None
        try:
            conn = sqlite3.connect(self.db)
            rows = conn.execute(
                "SELECT admission_sequence, canonical_block_hash, lifecycle_state FROM candidates"
            ).fetchall()
            return rows
        except Exception:
            return []
        finally:
            if conn is not None:
                conn.close()

    def recovery_log_has(self, text):
        return any(text in line for line in read_lines(self.log))


def run_boundary_scenario(name, boundary, drive, node_mode="normal",
                          before_restart_check=None, expect_ledger_after=None,
                          after_restart_check=None):
    sc = Scenario(name)
    node = mock_swap_rpc.MockSwapNode(fixture)
    node.set_submit_mode(node_mode)
    http_server, http_thread, rpc_port = mock_swap_rpc.start_mock_server(node, 0)
    try:
        proc = sc.start(rpc_port, boundary=boundary)
        if drive:
            check(wait_for(sc.listening_port, 6.0), f"{name}: listening")
            port = sc.listening_port()
            # Drive until either marker appears or submission happens.
            try:
                sc.drive_submission(port, lambda: (1 if sc.marker_reached() else len(node.submit_ledger)), timeout=6.0)
            except Exception:
                pass
        if not wait_for(lambda: sc.marker_reached() and proc.poll() is not None, 12.0):
            relevant = [l for l in read_lines(sc.log)
                        if "template_refreshed" not in l and any(
                            k in l for k in ("share", "candidate", "reject", "error",
                                             "persistence", "submission", "event"))]
            raise AssertionError(
                f"{name}: exact crash boundary reached and SIGKILL terminated process; "
                f"rc={proc.poll()} marker={sc.marker_reached()} log_tail=" +
                " | ".join(relevant[-25:]))
        check(proc.returncode == -signal.SIGKILL,
              f"{name}: terminated by boundary SIGKILL, rc={proc.returncode}")
        check(sc.marker_reached(), f"{name}: marker proves boundary reached")
        if before_restart_check:
            before_restart_check(sc, node)

        # Restart pool against same DB; mock daemon ledger stays alive.
        ledger_before_restart = len(node.submit_ledger)
        listen_before = sc.listening_count()
        proc2 = sc.start(rpc_port)
        if not wait_for(lambda: sc.listening_count() > listen_before, 8.0):
            raise AssertionError(
                f"{name}: restart initialized; rc={proc2.poll()} log_tail=" +
                " | ".join(read_lines(sc.log)[-5:]))
        check(sc.recovery_log_has("persistence_recovered"), f"{name}: recovery log")
        time.sleep(0.4)
        sc.stop(proc2)
        sc.record_ledger(node)
        if expect_ledger_after is not None:
            check(len(node.submit_ledger) == expect_ledger_after,
                  f"{name}: ledger count {len(node.submit_ledger)} != {expect_ledger_after}")
        else:
            check(len(node.submit_ledger) <= max(1, ledger_before_restart),
                  f"{name}: no duplicate submissions after restart")
        if after_restart_check:
            after_restart_check(sc, node)
        results.append({
            "scenario": name, "boundary": boundary, "passed": True,
            "marker_reached": True, "returncode": proc.returncode,
            "ledger_entries": len(node.submit_ledger),
            "submissions_before_restart": ledger_before_restart,
            "submissions_after_restart": len(node.submit_ledger),
            "candidates_recovered": len(sc.candidate_rows()),
            "epoch_after": sc.epoch(),
        })
    except Exception as e:
        results.append({"scenario": name, "boundary": boundary, "passed": False,
                        "error": str(e)})
        print(f"FAIL {name}: {e}")
        raise
    finally:
        mock_swap_rpc.stop_mock_server(http_server, http_thread)
        sc.cleanup()


def main():
    # 1. Interrupted schema initialization (before commit; schema rolls back).
    run_boundary_scenario(
        "during_schema_init_before_commit", "during_schema_init_before_commit",
        drive=False,
        before_restart_check=lambda sc, node: check(
            sc.epoch() is None and len(sc.candidate_rows()) == 0,
            "schema rollback leaves no epoch/candidates"),
        expect_ledger_after=0)

    # 2/3. Candidate admission before/after commit.
    run_boundary_scenario(
        "before_admission_commit", "before_admission_commit", drive=True,
        before_restart_check=lambda sc, node: check(
            len(sc.candidate_rows()) == 0, "no candidate committed"),
        expect_ledger_after=0)
    run_boundary_scenario(
        "after_admission_commit", "after_admission_commit", drive=True,
        before_restart_check=lambda sc, node: check(
            len(sc.candidate_rows()) == 1, "candidate durably committed"),
        # MP-006-R3 (R3-J): the crash preceded any submission intention, so
        # the recovered candidate is definitively unsubmitted. The restarted
        # process issues exactly one fresh first intention (committed before
        # transmission) and transmits once; it never retries.
        expect_ledger_after=1,
        after_restart_check=lambda sc, node: check(
            len(sc.candidate_rows()) == 1 and sc.intention_count() == 1,
            f"after_admission_commit: one durable intention after restart: "
            f"rows={sc.candidate_rows()} intentions={sc.intention_count()}"))

    # 4/5. Nonce reservation before/after commit (during clean start).
    run_boundary_scenario(
        "before_epoch_reservation_commit", "before_epoch_reservation_commit",
        drive=False,
        before_restart_check=lambda sc, node: check(
            sc.epoch() is None, "epoch write rolled back"))
    run_boundary_scenario(
        "after_epoch_reservation_commit", "after_epoch_reservation_commit",
        drive=False,
        before_restart_check=lambda sc, node: check(
            sc.epoch() == 0, "epoch durably committed"),
        expect_ledger_after=0)

    # 6. Crash after issuing work.
    run_boundary_scenario(
        "after_work_issued", "after_work_issued", drive=True,
        expect_ledger_after=0)

    # 7-10. Intention / permit / mock transmission boundaries.
    run_boundary_scenario(
        "before_intention_commit", "before_intention_commit", drive=True,
        # R3-J: the intention transaction never committed, so the durable
        # candidate is definitively unsubmitted; exactly one fresh first
        # intention and one transmission follow the restart.
        expect_ledger_after=1,
        after_restart_check=lambda sc, node: check(
            sc.intention_count() == 1,
            f"before_intention_commit: one durable intention after restart "
            f"(got {sc.intention_count()})"))
    run_boundary_scenario(
        "after_intention_commit_before_transmission",
        "after_intention_commit_before_transmission", drive=True,
        expect_ledger_after=0)
    run_boundary_scenario(
        "after_permit_created_before_transmission",
        "after_permit_created_before_transmission", drive=True,
        expect_ledger_after=0)
    run_boundary_scenario(
        "during_mock_transmit", "during_mock_transmit", drive=True,
        expect_ledger_after=0)

    # 11. Mock daemon receives block, ack lost, pool process crashes.
    sc = Scenario("daemon_receipt_ack_lost_crash")
    node = mock_swap_rpc.MockSwapNode(fixture)
    node.set_submit_mode("lost_ack")
    http_server, http_thread, rpc_port = mock_swap_rpc.start_mock_server(node, 0)
    try:
        proc = sc.start(rpc_port)
        check(wait_for(sc.listening_port, 6.0), "lost_ack listening")
        client = socket.create_connection(("127.0.0.1", sc.listening_port()), timeout=3)
        client.settimeout(1.0)
        stream = client.makefile("rb")
        client.sendall((b'{"jsonrpc":"2.0","id":"l1","method":"login","params":'
                        b'{"login":"crash-miner.1","pass":"x"}}\n'))
        check(json.loads(stream.readline())["result"] == "ok", "lost_ack login")
        job = None
        for idx in range(1, 200):
            client.sendall((f'{{"jsonrpc":"2.0","id":"j{idx}",'
                            f'"method":"getjobtemplate","params":{{}}}}\n').encode())
            reply = json.loads(stream.readline())
            if reply.get("method") == "getjobtemplate" and isinstance(reply.get("result"), dict):
                job = reply
                break
        check(job is not None, "lost_ack job")
        job_id = json.dumps(job["result"]["job_id"])
        client.sendall((
            f'{{"jsonrpc":"2.0","id":"s1","method":"submit","params":{{'
            f'"height":{HEIGHT},"job_id":{job_id},"edge_bits":29,'
            f'"nonce":{fixture["nonce"]},"pow":[{fixture["proof"]}]}}}}\n'
        ).encode())
        check(wait_for(lambda: len(node.submit_ledger) >= 1, 6.0),
              "lost_ack daemon received block")
        # Acknowledgment is lost (lost_ack closes connection); simulate crash.
        os.killpg(os.getpgid(proc.pid), signal.SIGKILL)
        proc.wait(timeout=3)
        listen_before = sc.listening_count()
        proc2 = sc.start(rpc_port)
        check(wait_for(lambda: sc.listening_count() > listen_before, 6.0),
              "lost_ack restart")
        time.sleep(0.8)
        sc.stop(proc2)
        sc.record_ledger(node)
        check(len(node.submit_ledger) == 1,
              f"lost_ack exactly one submission request, got {len(node.submit_ledger)}")
        results.append({
            "scenario": "daemon_receipt_ack_lost_crash", "boundary": "lost_ack+kill",
            "passed": True, "marker_reached": False,
            "ledger_entries": len(node.submit_ledger),
            "submissions_before_restart": 1, "submissions_after_restart": 1,
            "candidates_recovered": len(sc.candidate_rows()),
            "epoch_after": sc.epoch(),
        })
    finally:
        mock_swap_rpc.stop_mock_server(http_server, http_thread)
        sc.cleanup()

    # 12/13/14. Ack before outcome commit, outcome persistence, reconciliation.
    run_boundary_scenario(
        "after_ack_before_outcome", "after_ack_before_outcome", drive=True,
        expect_ledger_after=1)
    run_boundary_scenario(
        "before_outcome_commit", "before_outcome_commit", drive=True,
        expect_ledger_after=1)
    run_boundary_scenario(
        "during_reconciliation", "during_reconciliation", drive=True,
        expect_ledger_after=1)

    # 15. Concurrent process startup: second process must be rejected by
    # exclusive ownership lock while first retains ownership.
    sc = Scenario("concurrent_process_startup")
    node = mock_swap_rpc.MockSwapNode(fixture)
    http_server, http_thread, rpc_port = mock_swap_rpc.start_mock_server(node, 0)
    try:
        proc_a = sc.start(rpc_port)
        check(wait_for(sc.listening_port, 6.0), "process A listening")
        proc_b = sc.start(rpc_port)
        rc_b = None
        try:
            rc_b = proc_b.wait(timeout=6)
        except subprocess.TimeoutExpired:
            rc_b = None
        check(rc_b is not None and rc_b != 0,
              f"process B rejected by exclusive lock, rc={rc_b}")
        log_text = sc.log.read_text(errors="replace")
        check("persistence initialization failed" in log_text and
              ("database is locked" in log_text or "lock" in log_text.lower()),
              "exclusive lock diagnostic recorded")
        check(proc_a.poll() is None, "process A still owns lock")
        sc.stop(proc_a)
        check(len(node.submit_ledger) == 0, "no submissions during contention")
        results.append({
            "scenario": "concurrent_process_startup", "boundary": "exclusive_lock",
            "passed": True, "marker_reached": False,
            "second_process_rc": rc_b, "ledger_entries": len(node.submit_ledger),
        })
    finally:
        mock_swap_rpc.stop_mock_server(http_server, http_thread)
        sc.cleanup()

    # 16. Storage failure integration: injected critical persistence failure
    # must revoke transmission authority, pause mining and produce zero
    # submission requests.
    sc = Scenario("storage_failure")
    node = mock_swap_rpc.MockSwapNode(fixture)
    node.set_submit_mode("normal")
    http_server, http_thread, rpc_port = mock_swap_rpc.start_mock_server(node, 0)
    try:
        proc = sc.start(rpc_port, fault_after=1)
        check(wait_for(sc.listening_port, 6.0), "storage_failure listening")
        client = socket.create_connection(("127.0.0.1", sc.listening_port()), timeout=3)
        client.settimeout(1.0)
        stream = client.makefile("rb")
        client.sendall((b'{"jsonrpc":"2.0","id":"l1","method":"login","params":'
                        b'{"login":"crash-miner.1","pass":"x"}}\n'))
        check(json.loads(stream.readline())["result"] == "ok", "storage login")
        job = None
        for idx in range(1, 200):
            client.sendall((f'{{"jsonrpc":"2.0","id":"j{idx}",'
                            f'"method":"getjobtemplate","params":{{}}}}\n').encode())
            reply = json.loads(stream.readline())
            if reply.get("method") == "getjobtemplate" and isinstance(reply.get("result"), dict):
                job = reply
                break
        check(job is not None, "storage job")
        job_id = json.dumps(job["result"]["job_id"])
        client.sendall((
            f'{{"jsonrpc":"2.0","id":"s1","method":"submit","params":{{'
            f'"height":{HEIGHT},"job_id":{job_id},"edge_bits":29,'
            f'"nonce":{fixture["nonce"]},"pow":[{fixture["proof"]}]}}}}\n'
        ).encode())
        check(wait_for(lambda: sc.recovery_log_has("persistence_critical_failure"),
                       6.0), "critical storage failure diagnostic reported")
        time.sleep(0.5)
        check(len(node.submit_ledger) == 0,
              f"zero submissions after storage failure, got {len(node.submit_ledger)}")
        sc.stop(proc)
        sc.record_ledger(node)
        results.append({
            "scenario": "storage_failure", "boundary": "injected_persistence_fault",
            "passed": True, "marker_reached": True,
            "ledger_entries": len(node.submit_ledger),
            "submissions_before_restart": 0, "submissions_after_restart": 0,
            "candidates_recovered": len(sc.candidate_rows()),
            "epoch_after": sc.epoch(),
        })
    finally:
        mock_swap_rpc.stop_mock_server(http_server, http_thread)
        sc.cleanup()

    print(json.dumps({"checks": checks, "results": results}, indent=2))
    return 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except Exception as exc:
        print(f"FAIL: {exc}")
        print(json.dumps({"checks": checks, "results": results}, indent=2))
        sys.exit(1)
