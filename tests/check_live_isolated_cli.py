#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 TST Swap MicroPool contributors
"""MP-008A: --live-isolated executable qualification (stdlib only).

The "daemon" here is the Python mock declared as a testnet node; no real Swap
daemon is contacted. The assertions are about policy and wiring: unsafe
configurations are refused before any listener exists, the mode is reported
honestly, a wrong-network daemon never yields work, and block submission is
never attempted in any form.
"""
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
WALLET = "throwaway-public-address-for-tests"


def check(ok, why):
    global checks
    checks += 1
    if not ok:
        raise AssertionError(why)


def run(*args, timeout=5):
    return subprocess.run([server_bin, *args], capture_output=True, text=True,
                          timeout=timeout)


LIVE = ["--live-isolated", "--daemon-rpc-port", "12345",
        "--daemon-wallet-address", WALLET, "--daemon-expected-nettype", "testnet"]

# --- 1. Unsafe or incomplete configuration is refused (exit 2) before binding.
rejections = [
    (("--live-isolated",), "--daemon-rpc-port"),
    (("--live-isolated", "--daemon-rpc-port", "12345",
      "--daemon-wallet-address", WALLET), "--daemon-expected-nettype"),
    (("--live-isolated", "--daemon-rpc-port", "12345",
      "--daemon-expected-nettype", "testnet"), "--daemon-wallet-address"),
    (("--live-isolated", "--daemon-rpc-port", "12345",
      "--daemon-wallet-address", WALLET, "--daemon-expected-nettype", "mainnet"),
     "mainnet and stagenet are never accepted"),
    (("--live-isolated", "--daemon-rpc-port", "12345",
      "--daemon-wallet-address", WALLET, "--daemon-expected-nettype", "stagenet"),
     "mainnet and stagenet are never accepted"),
    (("--live-isolated", "--daemon-rpc-port", "12345",
      "--daemon-wallet-address", WALLET, "--daemon-expected-nettype", "regtest"),
     "expected_nettype"),
    (("--live-isolated", "--daemon-rpc-port", "12345",
      "--daemon-wallet-address", WALLET, "--daemon-expected-nettype", "testnet",
      "--daemon-rpc-host", "0.0.0.0"), "loopback"),
    (("--live-isolated", "--daemon-rpc-port", "12345",
      "--daemon-wallet-address", WALLET, "--daemon-expected-nettype", "testnet",
      "--daemon-rpc-host", "192.168.1.5"), "loopback"),
    # The default daemon RPC ports (mainnet/testnet/stagenet, wallet-rpc) are
    # never valid targets, even for an otherwise-correct declaration.
    *[((*LIVE[:2], str(port), *LIVE[3:]), "default service port")
      for port in (14650, 14651, 19950, 29950, 39950)],
    # Mock and live are mutually exclusive in every combination.
    ((*LIVE, "--mock-mode"), "mutually exclusive"),
    ((*LIVE, "--mock-rpc-port", "12346", "--mock-rpc-wallet-address", "x"),
     "--mock-rpc-"),
    # Default live-isolated is read-only; mock submission flags remain
    # rejected and live submission requires a separate explicit opt-in plus
    # persistence.
    ((*LIVE, "--mock-submit-blocks"), "submission is not available"),
    ((*LIVE, "--live-submit-blocks"), "persistence"),
    (("--mock-mode", "--live-submit-blocks"), "--live-isolated"),
    ((*LIVE, "--live-submit-blocks", "--persistence-enabled",
      "--daemon-expected-nettype", "mainnet"), "mainnet and stagenet"),
    ((*LIVE, "--live-submit-blocks", "--persistence-enabled",
      "--daemon-expected-nettype", "stagenet"), "mainnet and stagenet"),
    ((*LIVE, "--live-submit-blocks", "--persistence-enabled",
      "--daemon-rpc-port", "19950"), "default service port"),
    (("--mock-mode", "--daemon-rpc-port", "12345"), "--daemon-"),
    (("--mock-mode", "--daemon-single-node"), "--daemon-"),
    (("--daemon-expected-nettype", "testnet"), "--mock-mode or --live-isolated"),
    # Single-node tolerance is meaningless without a declared network; the
    # network declaration itself is already mandatory.
    (("--live-isolated", "--daemon-rpc-port", "12345",
      "--daemon-wallet-address", WALLET, "--daemon-single-node"),
     "--daemon-expected-nettype"),
    # MP-008B: the timestamp-refresh tolerance is bounded and numeric.
    ((*LIVE, "--template-timestamp-tolerance-ms", "120001"),
     "template_timestamp_tolerance_ms"),
    ((*LIVE, "--template-timestamp-tolerance-ms", "abc"),
     "--template-timestamp-tolerance-ms"),
    # The miner-facing listener rules are unchanged by live-isolated mode.
    ((*LIVE, "--port", "14650"), "port"),
    ((*LIVE, "--port", "3333"), "port"),
    ((*LIVE, "--bind", "0.0.0.0"), "loopback"),
    ((*LIVE, "--bind", "192.168.1.5"), "loopback"),
]
for args, needle in rejections:
    result = run(*args)
    check(result.returncode == 2, f"unsafe live config accepted: {args}")
    check(needle in result.stderr,
          f"config error for {args} should mention {needle!r}: {result.stderr!r}")
    check(result.stdout == "", f"listener started for rejected config: {args}")

# A fully valid configuration passes validation (help path never binds).
ok_help = run("--help")
check(ok_help.returncode == 0 and "--live-isolated" in ok_help.stdout,
      "--help must document --live-isolated")

height = 16276122
fixture = mock_swap_rpc.load_template_fixture(fixtures, height)


def start_server(rpc_port, *extra):
    proc = subprocess.Popen(
        [server_bin, "--live-isolated", "--bind", "127.0.0.1", "--port", "0",
         "--daemon-rpc-port", str(rpc_port),
         "--daemon-wallet-address", WALLET,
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
                    b'{"login":"live-iso.1","pass":"x"}}\n'))
    reply = json.loads(stream.readline())
    check(reply["id"] == "l1" and reply["result"] == "ok", "login failed")
    return client, stream


def final_telemetry(stderr):
    for line in stderr.splitlines():
        if line.startswith('{"event":"bridge_telemetry"'):
            return json.loads(line)
    raise AssertionError("bridge telemetry line missing")


def mismatch_free(node):
    forbidden = [m for m in node.method_ledger
                 if m in ("submitblock", "submit_block")]
    check(not forbidden, f"daemon saw submit calls: {forbidden}")
    check(node.json_rpc_submit_attempts == 0,
          "a submit attempt reached the read-side /json_rpc route")
    check(node.submit_requests == 0, "submit_requests counter is nonzero")
    allowed = {"get_info", "getblocktemplate", "getblockheaderbyheight"}
    extra = set(node.method_ledger) - allowed
    check(not extra, f"unexpected daemon methods: {extra}")


# --- 2. Declared network matches: jobs flow, a winning share is accepted,
# nothing is ever submitted to the daemon, and the labels say live_isolated.
node = mock_swap_rpc.MockSwapNode(fixture)
node.nettype = "testnet"
http_server, http_thread, rpc_port = mock_swap_rpc.start_mock_server(node, 0)
proc, listening = start_server(rpc_port, "--daemon-expected-nettype", "testnet")
try:
    check(listening.get("event") == "listening" and
          listening.get("mode") == "live_isolated" and
          listening.get("template_source") == "live_isolated_bridge" and
          listening.get("daemon_submission") is False and
          listening.get("address") == "127.0.0.1" and
          listening.get("port", 0) > 0,
          f"live-isolated listening report wrong: {listening}")
    client, stream = login(int(listening["port"]))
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
    check(job is not None, "no job delivered for a matching declared network")
    check(job["result"]["pre_pow"] == fixture["hashing_hex"],
          "job pre_pow does not match the template the daemon served")
    job_id = json.dumps(job["result"]["job_id"])
    client.sendall((
        f'{{"jsonrpc":"2.0","id":"s1","method":"submit","params":{{'
        f'"height":{height},"job_id":{job_id},"edge_bits":29,'
        f'"nonce":{fixture["nonce"]},"pow":[{fixture["proof"]}]}}}}\n').encode())
    submit_reply = None
    while time.monotonic() < deadline:
        reply = json.loads(stream.readline())
        if reply.get("id") == "s1":
            submit_reply = reply
            break
    check(submit_reply is not None and submit_reply.get("result") == "ok",
          f"share was not accepted: {submit_reply}")
    stream.close()
    client.close()
    time.sleep(0.1)
    proc.send_signal(signal.SIGTERM)
    check(proc.wait(timeout=5) == 0, "server did not exit cleanly")
finally:
    if proc.poll() is None:
        proc.kill()
        proc.wait(timeout=5)
    mock_swap_rpc.stop_mock_server(http_server, http_thread)
stderr = proc.stderr.read()
check('"measurement":"live_isolated_server"' in stderr and
      '"measurement":"mock_server"' not in stderr,
      "server metrics must be labelled live_isolated, not mock")
check('"measurement":"live_isolated_bridge"' in stderr,
      "bridge telemetry must be labelled live_isolated_bridge")
telemetry = final_telemetry(stderr)["data"]
check(telemetry["expected_nettype"] == "testnet" and
      telemetry["observed_nettype"] == "testnet" and
      telemetry["nettype_mismatches"] == 0 and telemetry["template_publishes"] >= 1,
      f"unexpected live telemetry: {telemetry}")
check("last_error" in telemetry, "telemetry must expose last_error")
check(WALLET not in stderr and WALLET not in proc.stdout.read(),
      "the configured address must never be logged")
mismatch_free(node)

# --- 3. Wrong network: the daemon is really mainnet. No work, ever.
node = mock_swap_rpc.MockSwapNode(fixture)
node.nettype = "mainnet"
http_server, http_thread, rpc_port = mock_swap_rpc.start_mock_server(node, 0)
proc, listening = start_server(rpc_port, "--daemon-expected-nettype", "testnet")
try:
    check(listening.get("mode") == "live_isolated", "mode not reported")
    client, stream = login(int(listening["port"]))
    end = time.monotonic() + 1.0
    index = 0
    while time.monotonic() < end:
        index += 1
        client.sendall((f'{{"jsonrpc":"2.0","id":"w{index}",'
                        f'"method":"getjobtemplate","params":{{}}}}\n').encode())
        reply = json.loads(stream.readline())
        check(not isinstance(reply.get("result"), dict),
              f"work was issued for a wrong-network daemon: {reply}")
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
stderr = proc.stderr.read()
telemetry = final_telemetry(stderr)["data"]
check(telemetry["nettype_mismatches"] >= 1 and
      telemetry["observed_nettype"] == "mainnet" and
      telemetry["template_publishes"] == 0 and
      "nettype_mismatch" in telemetry["last_error"],
      f"mismatch not surfaced in telemetry: {telemetry}")
# Not a hot loop: ~1 s at a 20 ms cadence is ~50 polls, far below thousands.
check(node.info_requests < 200, f"unusable daemon polled hot: {node.info_requests}")
check(node.template_requests == 0,
      "a template was requested from a wrong-network daemon")
mismatch_free(node)

print(f"mp-live-isolated-cli: {checks} checks passed")
