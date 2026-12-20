#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 TST Swap MicroPool contributors
"""CLI/executable isolated mock block submission qualification (stdlib only)."""
import json
import pathlib
import selectors
import signal
import socket
import subprocess
import sys
import time

import mock_swap_rpc

server_bin, fixtures = sys.argv[1], pathlib.Path(sys.argv[2])
checks = 0


def check(ok, why):
    global checks
    checks += 1
    if not ok:
        raise AssertionError(why)


def run(*args, timeout=5):
    return subprocess.run([server_bin, *args], capture_output=True, text=True,
                          timeout=timeout)


def wait_until(predicate, timeout=6.0):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        if predicate():
            return True
        time.sleep(0.01)
    return predicate()


height = 16276122
fixture = mock_swap_rpc.load_template_fixture(fixtures, height)
expected_hash = fixture["block_hash"]

# Isolation/boundary CLI negatives.
for args in [
    ("--mock-mode", "--mock-submit-blocks"),
    ("--mock-mode", "--mock-rpc-port", "12345",
     "--mock-rpc-wallet-address", "mock-wallet-address",
     "--mock-submit-blocks"),
    ("--mock-mode", "--mock-rpc-port", "12345",
     "--mock-rpc-wallet-address", "mock-wallet-address",
     "--mock-submit-blocks", "--mock-submission-expected-block-hash", "zz" * 32),
    ("--mock-mode", "--mock-rpc-port", "14650",
     "--mock-rpc-wallet-address", "mock-wallet-address",
     "--mock-submit-blocks", "--mock-submission-expected-block-hash",
     expected_hash),
    ("--mock-mode", "--mock-rpc-host", "0.0.0.0", "--mock-rpc-port", "12345",
     "--mock-rpc-wallet-address", "mock-wallet-address",
     "--mock-submit-blocks", "--mock-submission-expected-block-hash",
     expected_hash),
    ("--mock-mode", "--mock-submission-expected-block-hash", expected_hash),
    ("--mock-mode", "--max-dedup-identities", "0"),
    ("--mock-mode", "--submission-owner-deadline-ms", "10"),
    # MP-006-R3: mock submission without persistence requires explicit
    # volatile authorization; the flags are mutually consistent only.
    ("--mock-mode", "--mock-rpc-port", "12345",
     "--mock-rpc-wallet-address", "mock-wallet-address",
     "--mock-submit-blocks", "--mock-submission-expected-block-hash",
     expected_hash),
    ("--mock-mode", "--volatile-mock-submission"),
    ("--mock-mode", "--mock-rpc-port", "12345",
     "--mock-rpc-wallet-address", "mock-wallet-address",
     "--mock-submit-blocks", "--volatile-mock-submission", "--persistence-enabled",
     "--mock-submission-expected-block-hash", expected_hash),
    ("--mock-mode", "--persistence-acknowledge-saturation"),
    ("--mock-mode", "--persistence-enabled", "--nonce-epoch", "2147483648"),
]:
    result = run(*args)
    check(result.returncode == 2,
          f"unsafe/bad mock submission CLI accepted: {args}")


def run_flow(submit_mode):
    node = mock_swap_rpc.MockSwapNode(fixture)
    node.set_submit_mode(submit_mode)
    http_server, http_thread, rpc_port = mock_swap_rpc.start_mock_server(node, 0)
    proc = subprocess.Popen(
        [server_bin, "--mock-mode", "--bind", "127.0.0.1", "--port", "0",
         "--mock-rpc-port", str(rpc_port),
         "--mock-rpc-wallet-address", "mock-wallet-address",
         "--mock-submit-blocks", "--volatile-mock-submission",
         "--mock-submission-expected-block-hash", expected_hash,
         "--tip-poll-interval-ms", "20", "--template-poll-interval-ms", "20",
         "--rpc-timeout-ms", "120", "--rpc-connect-timeout-ms", "50",
         "--status-stale-ms", "1200", "--template-freshness-ms", "5000",
         "--outage-invalidate-ms", "1500", "--retry-initial-ms", "10",
         "--retry-max-ms", "80", "--reconciliation-interval-ms", "20",
         "--eligibility-retry-ms", "20", "--submission-owner-deadline-ms", "500",
         "--nonce-epoch", "0", "--nonce-first-sequence", "176515", "--log-level", "info"],
        stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
    try:
        selector = selectors.DefaultSelector()
        selector.register(proc.stdout, selectors.EVENT_READ)
        ready = selector.select(timeout=5)
        check(bool(ready), "submission server did not report listening line")
        listening = json.loads(proc.stdout.readline().strip())
        check(listening.get("event") == "listening" and
              listening.get("address") == "127.0.0.1" and
              listening.get("port", 0) > 0 and
              listening.get("daemon_submission") == "mock_fixture_only" and
              listening.get("block_lifecycle_measurement") == "mock",
              f"submission listening report malformed: {listening}")
        port = int(listening["port"])
        client = socket.create_connection(("127.0.0.1", port), timeout=2)
        client.settimeout(2)
        stream = client.makefile("rb")
        client.sendall((b'{"jsonrpc":"2.0","id":"l1","method":"login","params":'
                        b'{"login":"cli-submit.1","pass":"x"}}\n'))
        login = json.loads(stream.readline())
        check(login["id"] == "l1" and login["result"] == "ok",
              "submission login mismatch")
        job = None
        deadline = time.monotonic() + 5
        request_index = 0
        while time.monotonic() < deadline:
            request_index += 1
            client.sendall((f'{{"jsonrpc":"2.0","id":"j{request_index}",'
                            f'"method":"getjobtemplate","params":{{}}}}\n').encode())
            line = stream.readline()
            if not line:
                break
            reply = json.loads(line)
            if reply.get("method") == "getjobtemplate" and isinstance(reply.get("result"), dict):
                job = reply
                break
            if reply.get("error", {}).get("code") not in (-32506, None):
                raise AssertionError(f"unexpected job polling error: {reply}")
            time.sleep(0.005)
        check(job is not None, "submission server did not deliver job")
        check(job["result"]["pre_pow"] == fixture["hashing_hex"],
              "submission job pre_pow mismatch")
        job_id = json.dumps(job["result"]["job_id"])
        client.sendall((
            f'{{"jsonrpc":"2.0","id":"s1","method":"submit","params":{{'
            f'"height":{height},"job_id":{job_id},"edge_bits":29,'
            f'"nonce":{fixture["nonce"]},"pow":[{fixture["proof"]}]}}}}\n'
        ).encode())
        submit_reply = None
        while time.monotonic() < deadline:
            line = stream.readline()
            if not line:
                break
            reply = json.loads(line)
            if reply.get("id") == "s1":
                submit_reply = reply
                break
        check(submit_reply is not None and submit_reply.get("result") == "ok" and
              submit_reply.get("error") is None,
              f"historical proof submit failed: {submit_reply}")
        check(wait_until(lambda: len(node.submit_ledger) == 1, 4.0),
              "mock daemon did not receive exactly one submission attempt")
        check(node.submit_requests == 1 and
              node.submit_ledger[0]["outcome"] == "accepted" and
              node.submit_ledger[0]["block_hash"] == expected_hash,
              f"unexpected submit ledger: {node.submit_ledger}")
        check(node.height == height + 1 and
              node.canonical[height]["hash"] == expected_hash,
              "mock chain did not canonically include submitted block")
        # Repeated miner submission must not create another daemon attempt.
        client.sendall((
            f'{{"jsonrpc":"2.0","id":"s2","method":"submit","params":{{'
            f'"height":{height},"job_id":{job_id},"edge_bits":29,'
            f'"nonce":{fixture["nonce"]},"pow":[{fixture["proof"]}]}}}}\n'
        ).encode())
        second_reply = None
        while time.monotonic() < deadline:
            line = stream.readline()
            if not line:
                break
            reply = json.loads(line)
            if reply.get("id") == "s2":
                second_reply = reply
                break
        check(second_reply is not None and second_reply.get("result") != "ok",
              f"duplicate submit unexpectedly accepted: {second_reply}")
        check(wait_until(lambda: node.header_by_hash_requests >= 1, 4.0),
              "reconciliation did not query candidate hash")
        # Grow the deterministic mock chain to coinbase unlock height.
        node.advance_synthetic(59, 3)
        check(wait_until(lambda: node.header_by_height_requests >= 1, 4.0),
              "reconciliation did not query canonical height")
        time.sleep(0.15)
        stream.close()
        client.close()
        proc.send_signal(signal.SIGTERM)
        rc = proc.wait(timeout=5)
        check(rc == 0, f"submission server did not exit cleanly: {rc}")
    finally:
        if proc.poll() is None:
            proc.kill()
            proc.wait(timeout=5)
        mock_swap_rpc.stop_mock_server(http_server, http_thread)
    stderr = proc.stderr.read() if proc.stderr else ""
    check('"event":"block_lifecycle_metrics"' in stderr and
          '"measurement":"mock_block_lifecycle"' in stderr and
          '"mock":true' in stderr,
          "block lifecycle metrics missing or not labeled mock")
    if submit_mode == "lost_ack":
        check('"submission_attempts":1' in stderr and
              '"daemon_accepted":0' in stderr and
              '"unknown_outcomes":1' in stderr and
              '"confirmed_blocks":1' in stderr and
              '"matured_blocks":1' in stderr,
              f"unexpected lost_ack lifecycle counters: {stderr}")
    else:
        check('"submission_attempts":1' in stderr and
              '"daemon_accepted":1' in stderr and
              '"unknown_outcomes":0' in stderr and
              '"matured_blocks":1' in stderr,
              f"unexpected lifecycle counters for mode {submit_mode}")
    check('"accepted_shares":1' in stderr,
          "ordinary share accounting mismatch")
    return node


run_flow("normal")
lost_node = run_flow("lost_ack")
check(lost_node.submit_requests == 1,
      "lost_ack mode caused duplicate daemon submission")
print(f"check_block_submission_cli: {checks} checks passed")
