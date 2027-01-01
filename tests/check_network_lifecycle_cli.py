#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 TST Swap MicroPool contributors
"""MP-011B targeted real-server/mock-daemon network suspension qualification.

Offline, loopback only, CPU-only. Exercises the real server binary and a
loopback mock Swap RPC daemon through peer loss/restoration, synchronization
loss/recovery, daemon outage/restart, slow block production with healthy
connectivity and accepted proofs after each recovery.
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

server_bin, console_bin, fixtures = sys.argv[1], sys.argv[2], pathlib.Path(sys.argv[3])
checks = 0
HEIGHT = 16276122


def check(ok, why):
    global checks
    checks += 1
    if not ok:
        raise AssertionError(why)


def wait_for(predicate, timeout=8.0, interval=0.02):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        value = predicate()
        if value:
            return value
        time.sleep(interval)
    return None


class Client:
    def __init__(self, port):
        self.sock = socket.create_connection(("127.0.0.1", port), timeout=3)
        self.sock.settimeout(3)
        self.stream = self.sock.makefile("rb")
        self.counter = 0

    def close(self):
        try:
            self.stream.close()
        finally:
            self.sock.close()

    def send(self, request):
        self.sock.sendall((json.dumps(request, separators=(",", ":")) + "\n").encode())

    def read_until_id(self, wanted, timeout=5.0):
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            self.sock.settimeout(max(0.05, deadline - time.monotonic()))
            line = self.stream.readline()
            if not line:
                raise RuntimeError("client EOF")
            reply = json.loads(line)
            if reply.get("id") == wanted:
                return reply
        raise AssertionError(f"no reply for {wanted}")

    def login(self, label):
        self.counter += 1
        request_id = f"l{self.counter}"
        self.send({"jsonrpc": "2.0", "id": request_id, "method": "login",
                   "params": {"login": label, "pass": "x"}})
        reply = self.read_until_id(request_id)
        check(reply.get("result") == "ok", f"login failed: {reply}")

    def job(self, expect_available=True, timeout=6.0):
        deadline = time.monotonic() + timeout
        last = None
        while time.monotonic() < deadline:
            self.counter += 1
            request_id = f"j{self.counter}"
            self.send({"jsonrpc": "2.0", "id": request_id,
                       "method": "getjobtemplate", "params": {}})
            reply = self.read_until_id(request_id)
            last = reply
            if reply.get("error") is None and isinstance(reply.get("result"), dict):
                if expect_available:
                    return reply["result"]
                raise AssertionError("job unexpectedly available")
            if reply.get("error", {}).get("code") == -32506:
                if expect_available:
                    time.sleep(0.02)
                    continue
                return None
            raise AssertionError(f"unexpected job reply: {reply}")
        raise AssertionError(f"no expected job result; last={last}")

    def submit(self, job, fixture, timeout=5.0):
        self.counter += 1
        request_id = f"s{self.counter}"
        proof = [int(part) for part in fixture["proof"].split(",")]
        self.send({"jsonrpc": "2.0", "id": request_id, "method": "submit",
                   "params": {"height": job["height"], "job_id": job["job_id"],
                              "edge_bits": 29, "nonce": fixture["nonce"],
                              "pow": proof}})
        reply = self.read_until_id(request_id, timeout)
        check(reply.get("result") == "ok" and reply.get("error") is None,
              f"proof submit failed: {reply}")


def read_snapshot(path):
    try:
        with open(path, "r", encoding="utf-8") as handle:
            return json.load(handle)
    except (OSError, ValueError):
        return None


def wait_daemon(path, predicate, timeout=8.0):
    def ready():
        snap = read_snapshot(path)
        if not snap or not snap.get("daemon"):
            return None
        return snap if predicate(snap["daemon"], snap) else None
    return wait_for(ready, timeout)


def render_network(snapshot_path):
    result = subprocess.run(
        [console_bin, "--snapshot", snapshot_path, "--panel", "N", "--width", "80",
         "--ascii", "always", "--color", "never", "--no-preferences"],
        capture_output=True, text=True, timeout=5)
    check(result.returncode == 0, f"console N failed: {result.stderr}")
    return result.stdout


def start_server(rpc_port, snapshot_path, log_path, extra=()):
    args = [server_bin, "--mock-mode", "--bind", "127.0.0.1", "--port", "0",
            "--mock-rpc-port", str(rpc_port),
            "--mock-rpc-wallet-address", "mock-wallet-address",
            "--tip-poll-interval-ms", "20", "--template-poll-interval-ms", "20",
            "--rpc-timeout-ms", "200", "--rpc-connect-timeout-ms", "100",
            "--status-stale-ms", "400", "--template-freshness-ms", "2000",
            "--outage-invalidate-ms", "600",
            "--retry-initial-ms", "20", "--retry-max-ms", "120",
            "--nonce-epoch", "0", "--nonce-first-sequence", "176515",
            "--telemetry-snapshot", snapshot_path,
            "--telemetry-snapshot-interval-ms", "100",
            "--log-level", "info", *extra]
    log_handle = open(log_path, "w", encoding="utf-8")
    proc = subprocess.Popen(args, stdout=subprocess.PIPE, stderr=log_handle,
                            text=True)
    selector = selectors.DefaultSelector()
    selector.register(proc.stdout, selectors.EVENT_READ)
    if not selector.select(timeout=5):
        proc.kill()
        log_handle.close()
        raise RuntimeError("server did not report listening line")
    line = proc.stdout.readline().strip()
    if not line:
        log_handle.close()
        stderr = pathlib.Path(log_path).read_text(encoding="utf-8")
        proc.kill()
        raise RuntimeError(f"server exited before listening: {stderr}")
    listening = json.loads(line)
    check(listening.get("event") == "listening", "listening report missing")
    return proc, int(listening["port"]), log_handle


def stop_server(proc, log_handle=None, log_path=None):
    if proc is None:
        return "", ""
    if proc.poll() is None:
        proc.send_signal(signal.SIGTERM)
        try:
            proc.wait(timeout=5)
        except subprocess.TimeoutExpired:
            proc.kill()
            proc.wait(timeout=5)
    if log_handle is not None:
        log_handle.close()
    stderr = pathlib.Path(log_path).read_text(encoding="utf-8") if log_path else ""
    check(proc.returncode == 0, f"server did not exit cleanly: {proc.returncode}")
    return stderr


fixture = mock_swap_rpc.load_template_fixture(fixtures, HEIGHT)
node = mock_swap_rpc.MockSwapNode(fixture)
http_server, http_thread, rpc_port = mock_swap_rpc.start_mock_server(node, 0)

with tempfile.TemporaryDirectory(prefix="mp011b-network-") as temp:
    snapshot_path = os.path.join(temp, "telemetry.json")
    log_path = os.path.join(temp, "server.log")
    proc = None
    log_handle = None
    client = None
    try:
        proc, port, log_handle = start_server(rpc_port, snapshot_path, log_path)
        client = Client(port)
        client.login("mp011b-network.1")

        ready = wait_daemon(snapshot_path, lambda d, _: (
            d["state"] == "ready" and d["template_available"] and
            d["synchronized"] and d.get("sync_reason") == "synchronized"))
        check(ready is not None, "server did not reach healthy ready state")
        check(ready["daemon"].get("outgoing_connections") == 4,
              "connected-peer telemetry missing")

        # --- 1a. Peer loss and restoration with a reached nonzero target:
        # reaching target_height is not peer evidence for connected mining.
        node.set_connected_peers(0, 0)
        nonzero_peerless = wait_daemon(snapshot_path, lambda d, s: (
            d.get("sync_reason") == "missing_peers" and
            not d["template_available"] and not d["synchronized"] and
            not s["pool"]["mining_paused"]))
        check(nonzero_peerless is not None,
              "nonzero-target peer loss did not suspend work")
        node.set_connected_peers(1, 0)
        nonzero_restored = wait_daemon(snapshot_path, lambda d, _: (
            d["state"] == "ready" and d["template_available"] and
            d["synchronized"] and d.get("sync_reason") == "synchronized"))
        check(nonzero_restored is not None,
              "nonzero-target peer restoration did not recover automatically")

        # --- 1b. Peer loss and restoration (zero target, live peers required).
        node.set_connected_peers(0, 0)
        node.set_target_height_exact(0)
        peerless = wait_daemon(snapshot_path, lambda d, s: (
            d.get("sync_reason") == "missing_peers" and
            not d["template_available"] and not d["synchronized"] and
            not s["pool"]["mining_paused"]))
        check(peerless is not None, "peer loss did not suspend work")
        check(peerless["daemon"]["state"] == "unsynchronized",
              "peerless daemon state mismatch")
        client.job(expect_available=False)
        panel = render_network(snapshot_path)
        check("Missing peers" in panel, f"console did not show Missing peers:\n{panel}")
        check("Not synchronized" not in panel,
              "missing peers was not distinguished from generic unsync")

        # Bounded polling: no template requests while peerless and status polls
        # stay on the configured cadence rather than hot-looping.
        info_before = node.info_requests
        template_before = node.template_requests
        time.sleep(0.25)
        info_delta = node.info_requests - info_before
        template_delta = node.template_requests - template_before
        check(template_delta == 0,
              f"template polled while peerless: {template_delta}")
        check(info_delta <= 30,
              f"excessive status polling while peerless: {info_delta} in 250ms")

        node.set_connected_peers(1, 0)
        restored = wait_daemon(snapshot_path, lambda d, _: (
            d["state"] == "ready" and d["template_available"] and
            d["synchronized"] and d.get("sync_reason") == "synchronized"))
        check(restored is not None, "peer restoration did not resume work")
        job1 = client.job()
        check(job1["pre_pow"] == fixture["hashing_hex"],
              "recovered job does not match the supported fixture nonce8")
        check(job1["height"] == HEIGHT, "recovered job height mismatch")

        # --- 2. Slow block production with healthy connectivity. The chain
        # tip does not advance for longer than template freshness; healthy
        # polling refreshes the template without pausing or invalidating work.
        unavailable_before = restored["pool"]["template_unavailable"]
        time.sleep(2.4)
        steady = read_snapshot(snapshot_path)
        check(steady is not None, "telemetry snapshot disappeared")
        check(steady["daemon"]["state"] == "ready" and
              steady["daemon"]["template_available"] and
              steady["daemon"]["synchronized"],
              "healthy idle chain did not remain ready")
        check(steady["pool"]["template_unavailable"] == unavailable_before,
              "no-block interval was treated as a template outage")
        check(steady["pool"]["mining_paused"] is False,
              "healthy no-block interval paused mining")
        job_same = client.job()
        check(job_same["job_id"] == job1["job_id"],
              "healthy idle chain unexpectedly reissued the active job")
        check(job_same.get("pre_pow") == fixture["hashing_hex"],
              f"recovered job pre_pow mismatch: {job_same}")
        client.submit(job_same, fixture)
        accepted = wait_daemon(snapshot_path, lambda d, s: (
            s["pool"]["accepted_shares"] >= 1))
        check(accepted is not None, "accepted proof not counted after peer recovery")

        # --- 3. Synchronization loss and recovery (active sync state).
        node.set_status(HEIGHT, fixture["prev_hash"], target_height=HEIGHT + 5)
        syncing = wait_daemon(snapshot_path, lambda d, _: (
            d.get("sync_reason") == "synchronizing" and
            not d["template_available"] and not d["synchronized"]))
        check(syncing is not None, "synchronization loss did not suspend work")
        client.job(expect_available=False)
        panel = render_network(snapshot_path)
        check("Synchronizing" in panel,
              f"console did not show active synchronization:\n{panel}")
        node.set_status(HEIGHT, fixture["prev_hash"], target_height=HEIGHT)
        resynced = wait_daemon(snapshot_path, lambda d, _: (
            d["state"] == "ready" and d["template_available"] and
            d["synchronized"]))
        check(resynced is not None, "synchronization recovery did not resume work")
        job2 = client.job()
        check(job2["job_id"] != job1["job_id"] and job2["height"] == HEIGHT,
              "synchronization recovery did not issue fresh work")

        # --- 4. Daemon outage and restart (real socket outage).
        mock_swap_rpc.stop_mock_server(http_server, http_thread)
        http_server = None
        http_thread = None
        outage = wait_daemon(snapshot_path, lambda d, _: (
            not d["template_available"] and not d["connected"] and
            d.get("sync_reason") == "daemon_unavailable"))
        check(outage is not None, "daemon outage did not suspend work")
        client.job(expect_available=False)
        panel = render_network(snapshot_path)
        check("Disconnected" in panel or "Unavailable" in panel,
              f"console did not show unavailable daemon:\n{panel}")

        restarted = None
        for _ in range(30):
            try:
                http_server, http_thread, restarted_port = \
                    mock_swap_rpc.start_mock_server(node, rpc_port)
                restarted = restarted_port
                break
            except OSError:
                time.sleep(0.05)
        check(restarted == rpc_port, "mock daemon did not restart on same port")
        recovered = wait_daemon(snapshot_path, lambda d, _: (
            d["state"] == "ready" and d["template_available"] and
            d["synchronized"] and d["connected"]))
        check(recovered is not None, "daemon restart did not recover automatically")
        job3 = client.job()
        check(job3["job_id"] != job2["job_id"] and job3["height"] == HEIGHT,
              "daemon restart recovery did not issue fresh work")
        stopped = wait_daemon(snapshot_path, lambda d, s: (
            s["pool"]["accepted_shares"] >= 1))
        check(stopped is not None, "accepted share lost across later recoveries")

        stderr = stop_server(proc, log_handle, log_path)
        proc = None
        log_handle = None
        check('"template_unavailable"' in stderr or '"template_published"' in stderr,
              "server logs missing template lifecycle evidence")
        check('"sync_reason"' in stderr, "bridge telemetry missing sync_reason")
        check('"accepted_shares":1' in stderr,
              "shutdown metrics missing accepted shares after recovery")
    finally:
        if client is not None:
            client.close()
        if proc is not None:
            try:
                proc.kill()
                proc.wait(timeout=5)
            except Exception:
                pass
        if log_handle is not None:
            try:
                log_handle.close()
            except Exception:
                pass
        if http_server is not None:
            mock_swap_rpc.stop_mock_server(http_server, http_thread)

# --- 5. Explicitly supported isolated single-node mode remains accepted.
node_isolated = mock_swap_rpc.MockSwapNode(fixture)
node_isolated.nettype = "fakechain"
node_isolated.offline = True
node_isolated.set_target_height_exact(0)
node_isolated.set_connected_peers(0, 0)
http_server, http_thread, rpc_port = mock_swap_rpc.start_mock_server(node_isolated, 0)
with tempfile.TemporaryDirectory(prefix="mp011b-isolated-") as temp:
    snapshot_path = os.path.join(temp, "telemetry.json")
    log_path = os.path.join(temp, "server.log")
    proc = None
    log_handle = None
    try:
        args = [server_bin, "--live-isolated", "--bind", "127.0.0.1", "--port", "0",
                "--daemon-rpc-port", str(rpc_port),
                "--daemon-wallet-address", "mock-wallet-address",
                "--daemon-expected-nettype", "fakechain",
                "--daemon-single-node",
                "--tip-poll-interval-ms", "20", "--template-poll-interval-ms", "20",
                "--rpc-timeout-ms", "200", "--rpc-connect-timeout-ms", "100",
                "--status-stale-ms", "400", "--template-freshness-ms", "2000",
                "--outage-invalidate-ms", "600",
                "--retry-initial-ms", "20", "--retry-max-ms", "120",
                "--nonce-epoch", "0", "--nonce-first-sequence", "176515",
                "--telemetry-snapshot", snapshot_path,
                "--telemetry-snapshot-interval-ms", "100",
                "--log-level", "info"]
        log_handle = open(log_path, "w", encoding="utf-8")
        proc = subprocess.Popen(args, stdout=subprocess.PIPE, stderr=log_handle,
                                text=True)
        selector = selectors.DefaultSelector()
        selector.register(proc.stdout, selectors.EVENT_READ)
        check(bool(selector.select(timeout=5)), "isolated server did not listen")
        line = proc.stdout.readline().strip()
        if not line:
            log_handle.close()
            stderr = pathlib.Path(log_path).read_text(encoding="utf-8")
            raise AssertionError(f"isolated server exited before listening: {stderr}")
        listening = json.loads(line)
        port = int(listening["port"])
        client = Client(port)
        client.login("mp011b-isolated.1")
        isolated = wait_daemon(snapshot_path, lambda d, _: (
            d["state"] == "ready" and d["template_available"] and
            d["synchronized"]))
        check(isolated is not None, "isolated single-node mode was suspended")
        job = client.job()
        check(job["height"] == HEIGHT, "isolated single-node job mismatch")
        client.submit(job, fixture)
        accepted = wait_daemon(snapshot_path, lambda d, s: (
            s["pool"]["accepted_shares"] >= 1))
        check(accepted is not None, "isolated single-node proof not accepted")
        client.close()
        stop_server(proc, log_handle, log_path)
        proc = None
        log_handle = None
    finally:
        if proc is not None:
            try:
                proc.kill()
                proc.wait(timeout=5)
            except Exception:
                pass
        if log_handle is not None:
            try:
                log_handle.close()
            except Exception:
                pass
        mock_swap_rpc.stop_mock_server(http_server, http_thread)

print(f"check_network_lifecycle_cli: {checks} checks passed")
