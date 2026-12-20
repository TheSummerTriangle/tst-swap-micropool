#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 TST Swap MicroPool contributors
"""MP-006-R3 / R3-H end-to-end: deterministic POOL-SIDE partial transmission.

The instrumented server (MP_TEST_SUBMIT_WRITE_LIMIT_BYTES) writes only a
prefix of the /mock_submitblock request to the real loopback socket and
closes it. Proves, against a real database and the isolated mock daemon:

  1. transmission started (durable attempt row: transmission_started=1);
  2. 0 < bytes written < total (pool side) and the mock received exactly the
     body prefix the pool wrote, then EOF (daemon side);
  3. request_fully_sent=0;
  4. outcome unknown (attempt outcome=unknown, candidate unknown_outcome);
  5. the durable intention is preserved;
  6. no retransmission after restart (the uncertain submission is
     reconciled, never auto-retried).

A negative control (seam not armed) submits exactly once and is accepted.

Usage: mp006_r3_partial_transmission.py <mp-micropool-server-instrumented> <tests/fixtures>
Offline: loopback mock only, temporary database, CPU only.
"""
import json
import pathlib
import shutil
import socket
import sqlite3
import sys
import tempfile
import time

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import harness_processes  # noqa: E402
import mock_swap_rpc  # noqa: E402

SERVER = pathlib.Path(sys.argv[1])
FIXTURES = pathlib.Path(sys.argv[2])
HEIGHT = 16276122
fixture = mock_swap_rpc.load_template_fixture(FIXTURES, HEIGHT)
EXPECTED = fixture["block_hash"]
OUTCOME_UNKNOWN = 3          # SubmissionTransportOutcome::unknown
STATE_UNKNOWN_OUTCOME = 11   # BlockState::unknown_outcome
WRITE_CAP = 400              # lands inside the request body (headers < 300 B)
checks = 0


def check(ok, why):
    global checks
    checks += 1
    if not ok:
        raise AssertionError(why)


def wait_for(pred, timeout=8.0):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        if pred():
            return True
        time.sleep(0.02)
    return pred()


class Pool:
    def __init__(self):
        self.tmp = pathlib.Path(tempfile.mkdtemp(prefix="mp006r3_partial_"))
        self.db = self.tmp / "micropool.db"
        self.log = self.tmp / "server.log"

    def text(self):
        try:
            return self.log.read_text(errors="replace")
        except FileNotFoundError:
            return ""

    def listening_count(self):
        return self.text().count('"event":"listening"')

    def port(self):
        for line in reversed(self.text().splitlines()):
            if '"event":"listening"' in line:
                try:
                    return int(json.loads(line)["port"])
                except Exception:
                    pass
        return 0

    def start(self, rpc_port, write_cap=None):
        env = {"PATH": "/usr/bin:/bin"}
        if write_cap is not None:
            env["MP_TEST_SUBMIT_WRITE_LIMIT_BYTES"] = str(write_cap)
        before = self.listening_count()
        args = [str(SERVER), "--mock-mode", "--bind", "127.0.0.1", "--port", "0",
                "--mock-rpc-port", str(rpc_port),
                "--mock-rpc-wallet-address", "mock-wallet-address",
                "--mock-submit-blocks", "--mock-submission-expected-block-hash", EXPECTED,
                "--tip-poll-interval-ms", "20", "--template-poll-interval-ms", "20",
                "--rpc-timeout-ms", "300", "--rpc-connect-timeout-ms", "100",
                "--status-stale-ms", "1200", "--template-freshness-ms", "5000",
                "--outage-invalidate-ms", "1500", "--retry-initial-ms", "10",
                "--retry-max-ms", "80", "--reconciliation-interval-ms", "20",
                "--eligibility-retry-ms", "20", "--submission-owner-deadline-ms", "800",
                "--nonce-epoch", "0", "--nonce-first-sequence", "176515",
                "--persistence-enabled", "--persistence-database-path", str(self.db),
                "--persistence-wal-mode", "--persistence-synchronous-full",
                "--persistence-integrity-check-on-open", "--log-level", "info"]
        logf = open(self.log, "a")
        proc = harness_processes.spawn(args, stdout=logf, stderr=logf, env=env)
        check(wait_for(lambda: self.listening_count() > before, 8.0),
              "server listening:\n" + self.text()[-1500:])
        return proc

    def rows(self, sql):
        conn = sqlite3.connect(str(self.db))
        try:
            return conn.execute(sql).fetchall()
        finally:
            conn.close()

    def cleanup(self):
        shutil.rmtree(self.tmp, ignore_errors=True)


def submit_fixture(port):
    sock = socket.create_connection(("127.0.0.1", port), timeout=3)
    sock.settimeout(3)
    stream = sock.makefile("rb")
    sock.sendall(b'{"jsonrpc":"2.0","id":"l1","method":"login","params":'
                 b'{"login":"r3-partial.1","pass":"x"}}\n')
    check(json.loads(stream.readline()).get("result") == "ok", "login ok")
    job = None
    for i in range(100):
        sock.sendall(('{"jsonrpc":"2.0","id":"j%d","method":"getjobtemplate","params":{}}\n'
                      % i).encode())
        reply = json.loads(stream.readline())
        if isinstance(reply.get("result"), dict) and "job_id" in reply["result"]:
            job = reply["result"]
            break
        time.sleep(0.05)
    check(job is not None, "job issued")
    sock.sendall(('{"jsonrpc":"2.0","id":"s1","method":"submit","params":{'
                  '"height":%d,"job_id":%s,"edge_bits":29,"nonce":%d,"pow":[%s]}}\n'
                  % (HEIGHT, json.dumps(job["job_id"]), fixture["nonce"],
                     fixture["proof"])).encode())
    return sock


def scenario(armed):
    node = mock_swap_rpc.MockSwapNode(fixture)
    hs, ht, rpc_port = mock_swap_rpc.start_mock_server(node, 0)
    pool = Pool()
    out = {}
    try:
        proc = pool.start(rpc_port, WRITE_CAP if armed else None)
        sock = submit_fixture(pool.port())
        settle = "submission_outcome_unknown" if armed else "daemon_accepted"
        check(wait_for(lambda: settle in pool.text(), 10.0),
              f"settled with {settle}:\n" + pool.text()[-2500:])
        time.sleep(0.3)
        sock.close()
        harness_processes.reap(proc)
        out["intentions_l1"] = pool.rows("SELECT COUNT(*) FROM submission_intentions")[0][0]
        out["attempts_l1"] = pool.rows(
            "SELECT outcome, request_fully_sent, request_bytes_sent, transmission_started, "
            "response_received FROM submission_attempts")
        out["state_l1"] = pool.rows("SELECT lifecycle_state FROM candidates")
        out["truncated_l1"] = list(node.truncated_requests)
        out["ledger_l1"] = len(node.submit_ledger)
        out["submit_requests_l1"] = node.submit_requests

        # Restart WITHOUT the seam: the uncertain submission must never be
        # retransmitted; it is reconciled against the (mock) chain.
        text_before = len(pool.text())
        proc = pool.start(rpc_port, None)
        time.sleep(1.5)
        harness_processes.reap(proc)
        tail = pool.text()[text_before:]
        out["restored_line"] = next((l for l in tail.splitlines()
                                     if '"event":"controller_restored"' in l), "")
        out["intentions_l2"] = pool.rows("SELECT COUNT(*) FROM submission_intentions")[0][0]
        out["attempt_rows_l2"] = pool.rows("SELECT COUNT(*) FROM submission_attempts")[0][0]
        out["truncated_l2"] = list(node.truncated_requests)
        out["ledger_l2"] = len(node.submit_ledger)
        out["submit_requests_l2"] = node.submit_requests
        out["reconciliation_queries"] = node.header_by_hash_requests + node.header_by_height_requests
        return out
    finally:
        harness_processes.reap_all()
        mock_swap_rpc.stop_mock_server(hs, ht)
        pool.cleanup()


def main():
    probe = scenario(armed=True)
    print("PARTIAL:", json.dumps(probe, default=str))
    check(probe["intentions_l1"] == 1, "durable intention committed before transmission")
    check(len(probe["attempts_l1"]) == 1, "exactly one durable attempt row")
    outcome, fully, sent, started, response = probe["attempts_l1"][0]
    check(started == 1, "1. transmission_started=1")
    check(0 < sent < WRITE_CAP + 1 and sent == WRITE_CAP,
          f"2. pool wrote exactly the {WRITE_CAP}-byte prefix (got {sent})")
    check(fully == 0, "3. request_fully_sent=0")
    check(outcome == OUTCOME_UNKNOWN and response == 0, "4. attempt outcome unknown, no response")
    check(probe["state_l1"] == [(STATE_UNKNOWN_OUTCOME,)], "4. candidate durably unknown_outcome")
    check(len(probe["truncated_l1"]) == 1, "daemon side saw exactly one truncated request")
    t = probe["truncated_l1"][0]
    check(t["path"] == "/mock_submitblock" and 0 < t["body_bytes_received"] < t["content_length"],
          "2. daemon received a strict body prefix then EOF")
    check(probe["ledger_l1"] == 0, "mock daemon never received a complete block")
    check(probe["intentions_l2"] == 1 and probe["attempt_rows_l2"] == 1,
          "5. intention and attempt preserved across restart")
    check('"unresolved_intentions":1' in probe["restored_line"],
          "5. restart restored one unresolved (uncertain) intention: " + probe["restored_line"])
    check(probe["truncated_l2"] == probe["truncated_l1"] and probe["ledger_l2"] == 0 and
          probe["submit_requests_l2"] == probe["submit_requests_l1"],
          "6. no retransmission after restart")
    check(probe["reconciliation_queries"] >= 1, "uncertain submission reconciled after restart")

    control = scenario(armed=False)
    print("CONTROL:", json.dumps(control, default=str))
    check(control["truncated_l1"] == [] and control["ledger_l1"] == 1,
          "control: full request, exactly one submission")
    check(control["attempts_l1"][0][1] == 1, "control: request_fully_sent=1")
    check(control["ledger_l2"] == 1, "control: no retransmission after restart")
    print(f"mp006-r3-partial-transmission: {checks} checks passed")
    return 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except AssertionError as e:
        print("FAIL:", e)
        sys.exit(1)
    finally:
        harness_processes.reap_all()
