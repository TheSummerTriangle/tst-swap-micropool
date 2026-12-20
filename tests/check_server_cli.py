#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 TST Swap MicroPool contributors
"""CLI, listener restriction and executable wire smoke checks (stdlib only)."""
import json
import os
import pathlib
import selectors
import signal
import socket
import subprocess
import sys
import time

server, fixtures = sys.argv[1], pathlib.Path(sys.argv[2])
checks = 0


def check(ok, why):
    global checks
    checks += 1
    if not ok:
        raise AssertionError(why)


def run(*args, timeout=5):
    return subprocess.run([server, *args], capture_output=True, text=True,
                          timeout=timeout)


for args in [("--help",), ("-h",)]:
    result = run(*args)
    check(result.returncode == 0 and "mock-mode" in result.stdout,
          "help did not document mock-only mode")

bad_cases = [
    (),
    ("--bind", "127.0.0.1"),
    ("--mock-mode", "--bind", "0.0.0.0"),
    ("--mock-mode", "--bind", "192.168.1.7"),
    ("--mock-mode", "--bind", "localhost"),
    ("--mock-mode", "--port", "14650"),
    ("--mock-mode", "--port", "1"),
    ("--mock-mode", "--max-frame-bytes", "16385"),
    ("--mock-mode", "--max-connections", "0"),
    ("--mock-mode", "--max-verifications-global", "0"),
    ("--mock-mode", "--auth-timeout-ms", "0"),
    ("--mock-mode", "--unknown-flag"),
    ("--mock-mode", "--fixture-height", "99999999"),
]
for args in bad_cases:
    result = run(*args)
    check(result.returncode == 2, f"unsafe/bad CLI accepted: {args} -> {result.returncode}")

fixture_height = 16276122
fixture_lines = (fixtures / f"swap-mainnet-{fixture_height}.txt").read_text().splitlines()
expected_pre_pow = fixture_lines[0].strip()

proc = subprocess.Popen(
    [server, "--mock-mode", "--bind", "127.0.0.1", "--port", "0",
     "--fixture-dir", str(fixtures), "--fixture-height", str(fixture_height),
     "--nonce-epoch", "0", "--nonce-first-sequence", "176515", "--log-level", "warn"],
    stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
try:
    selector = selectors.DefaultSelector()
    selector.register(proc.stdout, selectors.EVENT_READ)
    ready = selector.select(timeout=5)
    check(bool(ready), "server did not report listening line")
    line = proc.stdout.readline().strip()
    listening = json.loads(line)
    check(listening.get("event") == "listening" and
          listening.get("address") == "127.0.0.1" and
          listening.get("port", 0) > 0 and
          listening.get("mode") == "mock" and
          listening.get("daemon_submission") is False,
          "listening report malformed")
    port = int(listening["port"])
    client = socket.create_connection(("127.0.0.1", port), timeout=2)
    client.sendall((b'{"jsonrpc":"2.0","id":"1","method":"login","params":'
                    b'{"login":"cli.1","pass":"x"}}\n'
                    b'{"jsonrpc":"2.0","id":"2","method":"getjobtemplate","params":{}}\n'))
    client.settimeout(2)
    stream = client.makefile("rb")
    login = json.loads(stream.readline())
    job = json.loads(stream.readline())
    check(login["id"] == "1" and login["result"] == "ok" and login["error"] is None,
          "CLI wire login mismatch")
    check(job["id"] == "2" and job["method"] == "getjobtemplate" and job["error"] is None,
          "CLI wire job mismatch")
    check(job["result"]["pre_pow"] == expected_pre_pow,
          "CLI fixture pre_pow not exact")
    check(job["result"]["difficulty"] == 1 and
          job["result"]["height"] == fixture_height and
          job["result"]["job_id"] == "1",
          "CLI job fields mismatch")
    stream.close()
    client.close()
    proc.send_signal(signal.SIGTERM)
    rc = proc.wait(timeout=5)
    check(rc == 0, f"server did not exit cleanly on SIGTERM: {rc}")
finally:
    if proc.poll() is None:
        proc.kill()
        proc.wait(timeout=5)
stderr = proc.stderr.read() if proc.stderr else ""
check('"event":"metrics"' in stderr and '"accepted_shares":0' in stderr,
      "shutdown metrics missing")
print(f"check_server_cli: {checks} checks passed")
