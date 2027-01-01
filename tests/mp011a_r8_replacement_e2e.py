#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 TST Swap MicroPool contributors
"""MP-011A-R8: verified canonical replacement through a real server binary.

A miner finds a block; the server submits it and records it confirmed. The
isolated mock daemon then replaces that block at the same height and forgets
the old hash (by-hash -5). The chain height does not move again. Two coherent
replacement observations must orphan the candidate without another block.

Usage: mp011a_r8_replacement_e2e.py <server> <tests-dir> [watch-seconds]
"""
import json
import pathlib
import shutil
import socket
import subprocess
import sys
import tempfile
import time

SERVER = pathlib.Path(sys.argv[1]).resolve()
TESTS = pathlib.Path(sys.argv[2]).resolve()
WATCH = float(sys.argv[3]) if len(sys.argv) > 3 else 20.0
sys.path.insert(0, str(TESTS))
import mock_swap_rpc as m  # noqa: E402

checks = 0


def check(ok, why):
    global checks
    checks += 1
    if not ok:
        raise AssertionError(why)


H = 16276122
a = m.load_template_fixture(TESTS / "fixtures", H)
b = m.load_template_fixture(TESTS / "fixtures", H + 1)
check(b["prev_hash"] == a["block_hash"], "fixture23 extends fixture22")

tmp = pathlib.Path(tempfile.mkdtemp(prefix="mp011a_r8_"))
log = tmp / "server.log"
node = m.MockSwapNode(a)
server, thread, port = m.start_mock_server(node)
proc = None


def events(name):
    try:
        text = log.read_text(errors="replace")
    except FileNotFoundError:
        return []
    return [line for line in text.splitlines() if f'"event":"{name}"' in line]


def wait(predicate, seconds):
    deadline = time.monotonic() + seconds
    while time.monotonic() < deadline:
        if predicate():
            return True
        time.sleep(0.05)
    return predicate()


try:
    args = [
        str(SERVER), "--mock-mode", "--bind", "127.0.0.1", "--port", "0",
        "--mock-rpc-port", str(port),
        "--mock-rpc-wallet-address", "mock-wallet-address",
        "--mock-submit-blocks",
        "--mock-submission-expected-block-hash", a["block_hash"],
        "--tip-poll-interval-ms", "100",
        "--template-poll-interval-ms", "100",
        "--reconciliation-interval-ms", "1000",
        "--eligibility-retry-ms", "100",
        "--nonce-epoch", "0",
        "--nonce-first-sequence", "176515",
        "--persistence-enabled",
        "--persistence-database-path", str(tmp / "pool.db"),
        "--persistence-wal-mode",
        "--persistence-synchronous-full",
        "--log-level", "info",
    ]
    with open(log, "w") as log_file:
        proc = subprocess.Popen(args, stdout=log_file, stderr=subprocess.STDOUT,
                                start_new_session=True, env={"PATH": "/usr/bin:/bin"})
    check(wait(lambda: events("listening"), 10),
          "server listens:\n" + log.read_text(errors="replace")[-1200:])
    miner_port = int(json.loads(events("listening")[-1])["port"])
    s = socket.create_connection(("127.0.0.1", miner_port), timeout=3)
    f = s.makefile("rb")
    s.sendall(b'{"jsonrpc":"2.0","id":"l","method":"login","params":'
              b'{"login":"r8.1","pass":"x"}}\n')
    check(json.loads(f.readline()).get("result") == "ok", "miner login")
    job = None
    for i in range(200):
        s.sendall(f'{{"jsonrpc":"2.0","id":"j{i}","method":"getjobtemplate",'
                  f'"params":{{}}}}\n'.encode())
        reply = json.loads(f.readline())
        if (reply.get("method") == "getjobtemplate" and
                isinstance(reply.get("result"), dict) and
                "job_id" in reply["result"]):
            job = reply["result"]
            break
        time.sleep(0.05)
    check(job is not None, "job issued")
    s.sendall((f'{{"jsonrpc":"2.0","id":"s","method":"submit","params":'
               f'{{"height":{H},"job_id":{json.dumps(job["job_id"])},'
               f'"edge_bits":29,"nonce":{a["nonce"]},'
               f'"pow":[{a["proof"]}]}}}}\n').encode())
    check(wait(lambda: node.submit_ledger, 8), "daemon received the block")
    s.close()
    with node.lock:
        node.template = dict(b)
        node.bridge_template = dict(b)
    check(wait(lambda: events("block_confirmed"), 10), "block confirmed")
    # Let the periodic status/bridge path observe the replacement top hash
    # before the next replacement plan, so the two fresh observations are
    # deterministic (no in-flight/lagging same-height tick reset race).
    time.sleep(1.2)

    replacement = "5c" * 32
    variant = dict(b)
    for key in ("block_hex", "hashing_hex"):
        check(variant[key].count(a["block_hash"]) == 1,
              f"fixture23 contains fixture22 hash once in {key}")
        variant[key] = variant[key].replace(a["block_hash"], replacement)
    variant["prev_hash"] = replacement
    with node.lock:
        height_before = node.height
        submits_before = node.submit_requests
        node.canonical[H] = {
            "height": H,
            "hash": replacement,
            "prev_hash": a["prev_hash"],
            "unlock_time": H + 60,
            "synthetic": False,
        }
        node.top_hash = replacement
        node.template = dict(variant)
        node.bridge_template = dict(variant)
        node.hidden_hashes.add(a["block_hash"])
        node.expected_block_hash = "00" * 32
        before = dict(by_hash=node.header_by_hash_requests,
                      by_height=node.header_by_height_requests)
    changed_at = time.monotonic()
    orphaned = wait(lambda: events("block_reorganized_out"), WATCH)
    elapsed = time.monotonic() - changed_at
    check(orphaned, "verified replacement orphaned after two observations")
    with node.lock:
        height_after = node.height
        submits_after = node.submit_requests
        by_hash_probes = node.header_by_hash_requests - before["by_hash"]
        by_height_probes = node.header_by_height_requests - before["by_height"]
    pending = events("reconciliation_canonical_replacement_pending")
    check(height_after == height_before == H + 1,
          "replacement completed without another blockchain block")
    check(submits_after == submits_before,
          "verified replacement never resubmits the block")
    check(len(pending) == 1,
          f"exactly one first-observation event before the second completes: {len(pending)}")
    check(by_hash_probes >= 2 and by_height_probes >= 2,
          "two by-hash absence probes and replacement height probes observed")
    orphan_line = events("block_reorganized_out")[-1]
    check(a["block_hash"] in orphan_line and replacement in orphan_line,
          "orphan event names the candidate and replacement hashes")
    print(f"orphaned={orphaned} after={elapsed:.1f}s chain_height={height_after} "
          f"pending_events={len(pending)} by_hash_probes={by_hash_probes} "
          f"by_height_probes={by_height_probes}")
    print(f"mp011a-r8-replacement-e2e: {checks} checks passed")
finally:
    if proc and proc.poll() is None:
        proc.terminate()
        try:
            proc.wait(timeout=10)
        except subprocess.TimeoutExpired:
            proc.kill()
            proc.wait(timeout=5)
    m.stop_mock_server(server, thread)
    shutil.rmtree(tmp, ignore_errors=True)
