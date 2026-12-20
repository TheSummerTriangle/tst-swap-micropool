#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 TST Swap MicroPool contributors
"""MP-010A: explicit opt-in mainnet configuration and network identity CLI checks.

The daemon is a loopback mock only.  No production daemon, wallet, miner or
legacy MicroPool is contacted; the test verifies opt-in/refusal policy, a
persistent loopback listening port and fail-closed network identity handling.
"""
import json
import os
import pathlib
import selectors
import signal
import socket
import subprocess
import sys
import tempfile
import time

import mock_swap_rpc

server_bin, fixtures = sys.argv[1], pathlib.Path(sys.argv[2])
checks = 0
WALLET = "public-mainnet-address-for-tests"


def check(ok, why):
    global checks
    checks += 1
    if not ok:
        raise AssertionError(why)


def run(*args, timeout=5):
    return subprocess.run([server_bin, *args], capture_output=True, text=True,
                          timeout=timeout)


def free_loopback_port():
    sock = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    sock.bind(("127.0.0.1", 0))
    port = sock.getsockname()[1]
    sock.close()
    return port


BASE = ["--mainnet", "--bind", "127.0.0.1", "--port", "14660",
        "--daemon-rpc-host", "127.0.0.1", "--daemon-rpc-port", "12345",
        "--daemon-wallet-address", WALLET,
        "--daemon-expected-nettype", "mainnet",
        "--persistence-enabled", "--persistence-database-path",
        "/tmp/mp010a-cli-rejected.db"]


FLAGS = {"--mainnet", "--persistence-enabled", "--live-submit-blocks",
         "--mock-mode", "--live-isolated", "--allow-private-lan",
         "--daemon-single-node", "--mock-submit-blocks",
         "--volatile-mock-submission"}


def without(args, *drop):
    out = list(args)
    for item in drop:
        if item in out:
            index = out.index(item)
            del out[index:index + (1 if item in FLAGS else 2)]
    return out


# --- 1. Unsafe or incomplete mainnet configurations are refused before any
# listener exists.
rejections = [
    (without(BASE, "--daemon-rpc-port"), "--daemon-rpc-port"),
    (without(BASE, "--daemon-expected-nettype"), "mainnet"),
    (without(BASE, "--daemon-wallet-address"), "wallet"),
    (without(BASE, "--persistence-enabled"), "persistence"),
    (without(BASE, "--mainnet"), "explicit"),
    ((*BASE, "--mock-mode"), "mutually exclusive"),
    ((*BASE, "--live-isolated"), "mutually exclusive"),
    ([*BASE, "--daemon-expected-nettype", "testnet"], "mainnet"),
    ([*BASE, "--bind", "0.0.0.0"], "loopback"),
    ([*BASE, "--bind", "192.168.1.50"], "loopback"),
    ([*BASE, "--bind", "8.8.8.8", "--allow-private-lan"], "loopback"),
    (["--mock-mode", "--allow-private-lan"], "allow-private-lan"),
    ([*BASE, "--daemon-rpc-port", "14650"], "default service port"),
    ([*BASE, "--daemon-single-node"], "single-node"),
    ([*BASE, "--mock-submit-blocks"], "mock submission"),
    ([*BASE, "--mock-rpc-port", "12346", "--mock-rpc-wallet-address", "x"],
     "--mock-rpc-"),
    ([*without(BASE, "--persistence-enabled"), "--live-submit-blocks"], "persistence"),
    ([*BASE, "--port", "0"], "persistent --port"),
    (["--live-isolated", "--daemon-rpc-port", "12345",
      "--daemon-wallet-address", WALLET, "--daemon-expected-nettype", "mainnet"],
     "mainnet and stagenet"),
]
for args, needle in rejections:
    result = run(*args)
    check(result.returncode == 2, f"unsafe mainnet config accepted: {args}")
    check(needle in result.stderr,
          f"config error for {args} should mention {needle!r}: {result.stderr!r}")
    check(result.stdout == "", f"listener started for rejected config: {args}")

ok_help = run("--help")
check(ok_help.returncode == 0 and "--mainnet" in ok_help.stdout and
      "--allow-private-lan" in ok_help.stdout,
      "--help must document mainnet and private LAN opt-in")

height = 16276122
fixture = mock_swap_rpc.load_template_fixture(fixtures, height)


def start_server(rpc_port, listen_port, db_path, *extra):
    proc = subprocess.Popen(
        [server_bin, "--mainnet", "--bind", "127.0.0.1",
         "--port", str(listen_port),
         "--daemon-rpc-port", str(rpc_port),
         "--daemon-wallet-address", WALLET,
         "--daemon-expected-nettype", "mainnet",
         "--persistence-enabled", "--persistence-database-path", db_path,
         "--persistence-create-new",
         "--tip-poll-interval-ms", "20", "--template-poll-interval-ms", "20",
         "--rpc-timeout-ms", "500", "--rpc-connect-timeout-ms", "100",
         "--status-stale-ms", "1000", "--template-freshness-ms", "5000",
         "--outage-invalidate-ms", "1500", "--retry-initial-ms", "20",
         "--retry-max-ms", "100", "--nonce-epoch", "0",
         "--nonce-first-sequence", "176515", "--log-level", "info", *extra],
        stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
    selector = selectors.DefaultSelector()
    selector.register(proc.stdout, selectors.EVENT_READ)
    check(bool(selector.select(timeout=5)), "server did not report listening line")
    return proc, json.loads(proc.stdout.readline().strip())


def login(port):
    client = socket.create_connection(("127.0.0.1", port), timeout=2)
    client.settimeout(2)
    stream = client.makefile("rb")
    client.sendall((b'{"jsonrpc":"2.0","id":"l1","method":"login","params":'
                    b'{"login":"mainnet.1","pass":"x"}}\n'))
    reply = json.loads(stream.readline())
    check(reply["id"] == "l1" and reply["result"] == "ok", "login failed")
    return client, stream


def final_telemetry(stderr):
    for line in stderr.splitlines():
        if line.startswith('{"event":"bridge_telemetry"'):
            return json.loads(line)
    raise AssertionError("bridge telemetry line missing")


# --- 2. Correct mainnet identity: persistent loopback listener binds the
# requested port and issues work.  Default remains read-only (zero submit RPC).
with tempfile.TemporaryDirectory(prefix="mp010a-mainnet-") as temp:
    node = mock_swap_rpc.MockSwapNode(fixture)
    node.nettype = "mainnet"
    http_server, http_thread, rpc_port = mock_swap_rpc.start_mock_server(node, 0)
    listen_port = free_loopback_port()
    db_path = os.path.join(temp, "mainnet.db")
    proc, listening = start_server(rpc_port, listen_port, db_path)
    try:
        check(listening.get("event") == "listening" and
              listening.get("mode") == "mainnet" and
              listening.get("address") == "127.0.0.1" and
              listening.get("port") == listen_port and
              listening.get("template_source") == "mainnet_bridge" and
              listening.get("daemon_submission") is False and
              listening.get("block_lifecycle_measurement") == "mainnet",
              f"mainnet listening report wrong: {listening}")
        client, stream = login(listen_port)
        job = None
        deadline = time.monotonic() + 5
        index = 0
        while time.monotonic() < deadline:
            index += 1
            client.sendall((f'{{"jsonrpc":"2.0","id":"j{index}",'
                            f'"method":"getjobtemplate","params":{{}}}}\n').encode())
            reply = json.loads(stream.readline())
            if reply.get("method") == "getjobtemplate" and isinstance(reply.get("result"), dict):
                job = reply
                break
            time.sleep(0.005)
        check(job is not None, "no job delivered for matching mainnet identity")
        check(job["result"]["pre_pow"] == fixture["hashing_hex"],
              "job pre_pow does not match mainnet mock template")
        stream.close()
        client.close()
        proc.send_signal(signal.SIGTERM)
        check(proc.wait(timeout=5) == 0, "mainnet server did not exit cleanly")
    finally:
        if proc.poll() is None:
            proc.kill()
            proc.wait(timeout=5)
        mock_swap_rpc.stop_mock_server(http_server, http_thread)
    stderr = proc.stderr.read()
    check('"measurement":"mainnet_server"' in stderr,
          "server metrics must be labelled mainnet_server")
    check('"measurement":"mainnet_bridge"' in stderr,
          "bridge telemetry must be labelled mainnet_bridge")
    check('"measurement":"mainnet_block_lifecycle"' in stderr,
          "block lifecycle must be labelled mainnet_block_lifecycle")
    telemetry = final_telemetry(stderr)["data"]
    check(telemetry["expected_nettype"] == "mainnet" and
          telemetry["observed_nettype"] == "mainnet" and
          telemetry["nettype_mismatches"] == 0 and telemetry["template_publishes"] >= 1,
          f"unexpected mainnet telemetry: {telemetry}")
    check(WALLET not in stderr, "the configured address must never be logged")
    check(node.json_rpc_submit_attempts == 0 and node.submit_requests == 0,
          "read-only mainnet mode must never submit blocks")

# --- 3. Wrong identity (daemon says testnet): no work, ever, and no hot loop.
with tempfile.TemporaryDirectory(prefix="mp010a-mismatch-") as temp:
    node = mock_swap_rpc.MockSwapNode(fixture)
    node.nettype = "testnet"
    http_server, http_thread, rpc_port = mock_swap_rpc.start_mock_server(node, 0)
    listen_port = free_loopback_port()
    db_path = os.path.join(temp, "mismatch.db")
    proc, listening = start_server(rpc_port, listen_port, db_path)
    try:
        check(listening.get("mode") == "mainnet", "mode not reported")
        client, stream = login(listen_port)
        end = time.monotonic() + 1.0
        index = 0
        while time.monotonic() < end:
            index += 1
            client.sendall((f'{{"jsonrpc":"2.0","id":"w{index}",'
                            f'"method":"getjobtemplate","params":{{}}}}\n').encode())
            reply = json.loads(stream.readline())
            check(not isinstance(reply.get("result"), dict),
                  f"work issued for wrong-network daemon: {reply}")
            time.sleep(0.02)
        stream.close()
        client.close()
        proc.send_signal(signal.SIGTERM)
        check(proc.wait(timeout=5) == 0, "server did not exit cleanly (mismatch)")
    finally:
        if proc.poll() is None:
            proc.kill()
            proc.wait(timeout=5)
        mock_swap_rpc.stop_mock_server(http_server, http_thread)
    telemetry = final_telemetry(proc.stderr.read())["data"]
    check(telemetry["nettype_mismatches"] >= 1 and
          telemetry["observed_nettype"] == "testnet" and
          telemetry["template_publishes"] == 0 and
          "nettype_mismatch" in telemetry["last_error"],
          f"mismatch not surfaced in telemetry: {telemetry}")
    check(node.info_requests < 200, f"unusable daemon polled hot: {node.info_requests}")
    check(node.template_requests == 0,
          "a template was requested from a wrong-network daemon")

print(f"mp-mainnet-cli: {checks} checks passed")
