#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 TST Swap MicroPool contributors
"""CLI/executable isolated mock-RPC bridge smoke qualification (stdlib only)."""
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


for args in [
    ("--mock-mode", "--mock-rpc-port", "12345"),
    ("--mock-mode", "--mock-rpc-port", "12345", "--mock-rpc-wallet-address",
     "mock-wallet-address", "--mock-rpc-host", "0.0.0.0"),
    ("--mock-mode", "--mock-rpc-port", "14650", "--mock-rpc-wallet-address",
     "mock-wallet-address"),
    ("--mock-mode", "--mock-rpc-port", "19950", "--mock-rpc-wallet-address",
     "mock-wallet-address"),
    ("--mock-mode", "--mock-rpc-port", "12345", "--mock-rpc-wallet-address",
     "mock-wallet-address", "--rpc-timeout-ms", "0"),
    ("--mock-mode", "--mock-rpc-port", "12345", "--mock-rpc-wallet-address",
     "mock-wallet-address", "--retry-initial-ms", "100",
     "--retry-max-ms", "50"),
    ("--mock-mode", "--max-aggregate-template-bytes", "0"),
]:
    result = run(*args)
    check(result.returncode == 2, f"unsafe/bad bridge CLI accepted: {args}")

height = 16276122
fixture = mock_swap_rpc.load_template_fixture(fixtures, height)
node = mock_swap_rpc.MockSwapNode(fixture)
http_server, http_thread, rpc_port = mock_swap_rpc.start_mock_server(node, 0)
proc = subprocess.Popen(
    [server_bin, "--mock-mode", "--bind", "127.0.0.1", "--port", "0",
     "--mock-rpc-port", str(rpc_port),
     "--mock-rpc-wallet-address", "mock-wallet-address",
     "--tip-poll-interval-ms", "20", "--template-poll-interval-ms", "20",
     "--rpc-timeout-ms", "500", "--rpc-connect-timeout-ms", "100",
     "--status-stale-ms", "1000", "--template-freshness-ms", "5000",
     "--outage-invalidate-ms", "1500", "--retry-initial-ms", "20",
     "--retry-max-ms", "100", "--nonce-epoch", "0", "--nonce-first-sequence", "176515",
     "--log-level", "info"],
    stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
try:
    selector = selectors.DefaultSelector()
    selector.register(proc.stdout, selectors.EVENT_READ)
    ready = selector.select(timeout=5)
    check(bool(ready), "bridge server did not report listening line")
    listening = json.loads(proc.stdout.readline().strip())
    check(listening.get("event") == "listening" and
          listening.get("address") == "127.0.0.1" and
          listening.get("port", 0) > 0 and
          listening.get("template_source") == "mock_rpc_bridge" and
          listening.get("daemon_submission") is False,
          "bridge listening report malformed")
    port = int(listening["port"])
    client = socket.create_connection(("127.0.0.1", port), timeout=2)
    client.settimeout(2)
    stream = client.makefile("rb")
    client.sendall((b'{"jsonrpc":"2.0","id":"l1","method":"login","params":'
                    b'{"login":"cli-rpc.1","pass":"x"}}\n'))
    login = json.loads(stream.readline())
    check(login["id"] == "l1" and login["result"] == "ok" and login["error"] is None,
          "bridge login mismatch")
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
    check(job is not None, "bridge did not deliver an admitted template job")
    check(job["result"]["height"] == height, "bridge job height mismatch")
    check(job["result"]["pre_pow"] == fixture["hashing_hex"],
          "bridge job pre_pow does not match retained historical fixture")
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
          f"historical proof submit failed via bridge: {submit_reply}")
    stream.close()
    client.close()
    proc.send_signal(signal.SIGTERM)
    rc = proc.wait(timeout=5)
    check(rc == 0, f"bridge server did not exit cleanly on SIGTERM: {rc}")
finally:
    if proc.poll() is None:
        proc.kill()
        proc.wait(timeout=5)
    mock_swap_rpc.stop_mock_server(http_server, http_thread)

stderr = proc.stderr.read() if proc.stderr else ""
check('"event":"metrics"' in stderr and '"accepted_shares":1' in stderr,
      "bridge shutdown metrics missing accepted share")
check('"event":"bridge_telemetry"' in stderr, "bridge telemetry line missing")
check('"template_publishes":1' in stderr and
      '"observed_height":16276122' in stderr,
      "bridge telemetry fields mismatch")
check(node.info_requests >= 1 and node.template_requests >= 1,
      "bridge did not issue expected mock RPC calls")
check(all(entry["response_kind"] == "result" for entry in node.transcript),
      "bridge received unexpected RPC error in normal mock flow")
print(f"check_daemon_bridge_cli: {checks} checks passed")
