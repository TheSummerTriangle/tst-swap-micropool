#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 TST Swap MicroPool contributors
"""MP-011C-E isolated miner-session/MicroPool recovery integration.

Uses the real Micropool server binary and mock Swap daemon fixtures, plus the
real miner session CLI with its deterministic local stand-in pipeline (no GPU,
network, wallet, node or live pool is contacted). Loops are ephemeral loopback
listeners only.

Usage: check_miner_recovery_integration.py <server> <fixtures-dir> <miner-session>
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
import threading
import time

TESTS = pathlib.Path(__file__).resolve().parent
sys.path.insert(0, str(TESTS))
import mock_swap_rpc  # noqa: E402

server_bin = pathlib.Path(sys.argv[1]).resolve()
fixtures = pathlib.Path(sys.argv[2]).resolve()
miner_bin = pathlib.Path(sys.argv[3]).resolve()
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
    return predicate()


def read_json(path):
    try:
        return json.loads(pathlib.Path(path).read_text())
    except (OSError, ValueError):
        return None


def read_text(path):
    try:
        return pathlib.Path(path).read_text(errors="replace")
    except OSError:
        return ""


class MinerEnv:
    def __init__(self, root):
        self.root = root
        for name in ("home", "config", "state"):
            (root / name).mkdir(parents=True, exist_ok=True)
        self.base = {k: v for k, v in os.environ.items()
                     if k not in ("NO_COLOR", "TST_MINER_CONFIG", "TST_MINER_PROFILE",
                                  "TST_MINER_PREFERENCES", "TST_STANDIN_FIXTURE")}
        self.base.update({
            "HOME": str(root / "home"),
            "XDG_STATE_HOME": str(root / "state"),
            "XDG_CONFIG_HOME": str(root / "config"),
            "APPDATA": str(root / "config"),
            "LOCALAPPDATA": str(root / "state"),
            "LANG": "C.UTF-8", "LC_ALL": "C.UTF-8",
        })

    def run(self, label, port, login, fixture, extra=(), timeout=12):
        env = dict(self.base)
        env["TST_STANDIN_FIXTURE"] = str(fixtures / fixture)
        stderr_path = self.root / f"{label}.stderr"
        stderr = open(stderr_path, "w", encoding="utf-8")
        command = [str(miner_bin), "--run", "--pool", f"127.0.0.1:{port}",
                   "--login", login, "--pass", "x", "--no-watchdog",
                   "--output", "json", "--color", "never", "--profile-pool", *extra]
        proc = subprocess.Popen(command, stdout=subprocess.PIPE, stderr=stderr,
                                text=True, env=env)
        return proc, stderr, stderr_path


def stop_process(proc, timeout=5):
    if proc is None:
        return None
    if proc.poll() is None:
        proc.send_signal(signal.SIGTERM)
        try:
            proc.wait(timeout=timeout)
        except subprocess.TimeoutExpired:
            proc.kill()
            proc.wait(timeout=timeout)
    return proc.returncode


class Server:
    def __init__(self, root, rpc_port, expected_hash=None, extra=()):
        self.log_path = root / "server.log"
        self.log_handle = open(self.log_path, "w", encoding="utf-8")
        self.snapshot_path = root / "telemetry.json"
        args = [str(server_bin), "--mock-mode", "--bind", "127.0.0.1", "--port", "0",
                "--mock-rpc-port", str(rpc_port),
                "--mock-rpc-wallet-address", "mock-wallet-address",
                "--tip-poll-interval-ms", "20", "--template-poll-interval-ms", "20",
                "--rpc-timeout-ms", "5000", "--rpc-connect-timeout-ms", "100",
                "--status-stale-ms", "60000", "--template-freshness-ms", "60000",
                "--outage-invalidate-ms", "60000",
                "--retry-initial-ms", "20", "--retry-max-ms", "120",
                "--reconciliation-interval-ms", "20", "--eligibility-retry-ms", "20",
                "--submission-owner-deadline-ms", "5000",
                "--nonce-epoch", "0", "--nonce-first-sequence", "176515",
                "--telemetry-snapshot", str(self.snapshot_path),
                "--telemetry-snapshot-interval-ms", "100", "--log-level", "info"]
        if expected_hash is not None:
            args += ["--mock-submit-blocks", "--volatile-mock-submission",
                     "--mock-submission-expected-block-hash", expected_hash]
        args += list(extra)
        self.proc = subprocess.Popen(args, stdout=subprocess.PIPE, stderr=self.log_handle,
                                     text=True)
        selector = selectors.DefaultSelector()
        selector.register(self.proc.stdout, selectors.EVENT_READ)
        check(bool(selector.select(timeout=5)), "server did not report listening line")
        line = self.proc.stdout.readline().strip()
        check(bool(line), "server exited before listening: " + read_text(self.log_path))
        listening = json.loads(line)
        check(listening.get("event") == "listening", f"listening report malformed: {listening}")
        self.port = int(listening["port"])

    def events(self, name):
        return [line for line in read_text(self.log_path).splitlines()
                if f'"event":"{name}"' in line]

    def snapshot(self):
        return read_json(self.snapshot_path)

    def stop(self):
        rc = stop_process(self.proc)
        self.log_handle.close()
        return rc


def login_raw(port, label):
    sock = socket.create_connection(("127.0.0.1", port), timeout=3)
    sock.settimeout(3)
    stream = sock.makefile("rb")
    sock.sendall((json.dumps({"jsonrpc": "2.0", "id": "login",
                              "method": "login",
                              "params": {"login": label, "pass": "x"}},
                             separators=(",", ":")) + "\n").encode())
    reply = json.loads(stream.readline())
    check(reply.get("id") == "login" and reply.get("result") == "ok",
          f"raw login failed: {reply}")
    return sock, stream


def scenario_pause_subscription(temp):
    fixture22 = mock_swap_rpc.load_template_fixture(fixtures, HEIGHT)
    fixture23 = mock_swap_rpc.load_template_fixture(fixtures, HEIGHT + 1)
    check(fixture23["prev_hash"] == fixture22["block_hash"],
          "fixture23 does not extend fixture22")
    root = temp / "pause"
    root.mkdir()
    node = mock_swap_rpc.MockSwapNode(fixture22)
    gate = threading.Event()
    original = node.handle

    def gated_handle(request):
        if (request.get("method") == "get_info" and
                str(request.get("id", "")).startswith("mp005-")):
            gate.wait(timeout=8)
        return original(request)

    node.handle = gated_handle
    http_server, http_thread, rpc_port = mock_swap_rpc.start_mock_server(node, 0)
    server = None
    miner_a = None
    miner_b = None
    dummy = None
    dummy_stream = None
    handles = []
    try:
        server = Server(
            root, rpc_port, fixture22["block_hash"],
            ["--max-block-candidates", "2", "--candidate-admission-reserve", "1",
             "--archive-hold-ms", "60000"])
        check(wait_for(lambda: server.events("template_published"), 5),
              "pause: initial template not published")

        env = MinerEnv(root)
        # Existing worker submits a valid block candidate, causing the
        # candidate-capacity pause while its connection remains authenticated.
        miner_a, err_a, path_a = env.run(
            "existing", server.port, "existing.1", "swap-mainnet-16276122.txt",
            ["--duration-ms", "8000"])
        handles.append(err_a)
        check(wait_for(lambda: server.events("mining_paused_block_storage_saturation"), 6),
              "pause: capacity pause not observed: " + read_text(server.log_path)[-1200:])
        check(wait_for(lambda: any(entry["outcome"] == "accepted"
                                   for entry in list(node.submit_ledger)), 5),
              "pause: existing worker's candidate was not submitted")
        snap = wait_for(lambda: (lambda s: s if s and s["pool"]["mining_paused"] and
                                 any(w.get("login") == "existing" for w in s.get("workers", []))
                                 else None)(server.snapshot()), 4)
        check(snap is not None, "pause: existing worker not connected during pause")
        check(snap["pool"]["jobs_issued"] == 1,
              f"pause: unexpected jobs before new worker request: {snap['pool']}")
        check(snap["pool"]["connections_total"] == 1,
              f"pause: existing worker unexpectedly reconnected: {snap['pool']}")

        # Advance the validated template while paused. The server records the
        # skipped broadcast and keeps it as the immediate-resume template.
        node.set_status(HEIGHT + 1, fixture22["block_hash"],
                        target_height=HEIGHT + 1)
        node.set_bridge_template(fixture23)
        check(wait_for(lambda: server.events("template_broadcast_skipped_mining_paused"), 5),
              "pause: template refresh during pause not recorded")

        # One subscribed dummy worker during the pause aligns the resumed
        # fixture23 nonce8 allocation (176518) with the miner's historical proof.
        dummy, dummy_stream = login_raw(server.port, "dummy.1")
        dummy.sendall(b'{"jsonrpc":"2.0","id":"dj","method":"getjobtemplate","params":{}}\n')
        dummy_reply = json.loads(dummy_stream.readline())
        check(dummy_reply.get("id") == "dj" and
              dummy_reply.get("error", {}).get("code") == -32508 and
              dummy_reply.get("result") is None,
              f"pause: dummy worker did not receive temporary pause reply: {dummy_reply}")

        # Newly authenticated worker connects during the pause and requests work.
        miner_b, err_b, path_b = env.run(
            "new-worker", server.port, "new.1", "swap-mainnet-16276123.txt",
            ["--shares", "1", "--duration-ms", "6000"])
        handles.append(err_b)
        snap = wait_for(lambda: (lambda s: s if s and s["pool"]["mining_paused"] and
                                 any(w.get("login") == "new" for w in s.get("workers", []))
                                 else None)(server.snapshot()), 4)
        check(snap is not None, "pause: new worker did not authenticate during pause")
        check(snap["pool"]["login_ok"] == 3 and snap["pool"]["jobs_issued"] == 1,
              f"pause: new worker did not receive temporary pause reply only: {snap['pool']}")
        check(snap["pool"]["connections_total"] == 3,
              f"pause: new worker reconnected instead of waiting: {snap['pool']}")
        check(miner_b.poll() is None, "pause: new worker exited while paused")

        gate.set()
        check(wait_for(lambda: server.events("mining_resumed"), 6),
              "pause: server did not resume")
        try:
            out_b, err_b_text = miner_b.communicate(timeout=8)
        except subprocess.TimeoutExpired:
            stop_process(miner_b)
            raise AssertionError("pause: new worker did not recover with fresh work")
        check(miner_b.returncode == 0,
              f"pause: new worker failed rc={miner_b.returncode}: {out_b} {err_b_text}")
        result_b = json.loads(out_b.strip().splitlines()[-1])
        check(result_b.get("reason") == "submission_limit" and
              result_b.get("accepted") == 1 and result_b.get("submissions") == 1 and
              result_b.get("jobs") == 1 and result_b.get("connections") == 1 and
              result_b.get("reconnects") == 0 and
              result_b.get("authentication_failures") == 0 and
              result_b.get("protocol_errors") == 0,
              f"pause: new worker recovery result wrong: {result_b}")

        # The pre-existing connection also receives the immediate refreshed job
        # on the same authenticated connection.
        check(wait_for(lambda: read_text(path_a).count('"event":"job"') >= 2, 5),
              "pause: existing worker did not receive fresh work after resume: " +
              read_text(path_a)[-1200:])
        resumed = wait_for(lambda: (lambda s: s if s and
                                    s["pool"]["resume_job_broadcasts"] >= 3
                                    else None)(server.snapshot()), 4)
        check(server.events("mining_resumed") and resumed is not None,
              "pause: resume did not broadcast fresh work to all subscribed workers")
    finally:
        gate.set()
        stop_process(miner_b)
        stop_process(miner_a)
        if dummy_stream is not None:
            dummy_stream.close()
        if dummy is not None:
            dummy.close()
        for handle in handles:
            handle.close()
        if server is not None:
            check(server.stop() == 0, "pause: server did not exit cleanly")
        mock_swap_rpc.stop_mock_server(http_server, http_thread)


def scenario_login_capacity(temp):
    fixture22 = mock_swap_rpc.load_template_fixture(fixtures, HEIGHT)
    root = temp / "capacity"
    root.mkdir()
    node = mock_swap_rpc.MockSwapNode(fixture22)
    http_server, http_thread, rpc_port = mock_swap_rpc.start_mock_server(node, 0)
    server = None
    miner = None
    occupier = None
    stream = None
    handles = []
    try:
        server = Server(root, rpc_port, extra=["--max-authenticated-sessions", "1"])
        check(wait_for(lambda: server.events("template_published"), 5),
              "capacity: initial template not published")
        occupier, stream = login_raw(server.port, "occupier.1")
        snap = wait_for(lambda: (lambda s: s if s and s["pool"]["login_ok"] == 1
                                 and s["pool"]["authenticated_sessions"] == 1 else None)(
                                     server.snapshot()), 4)
        check(snap is not None, "capacity: occupier session not established")

        env = MinerEnv(root)
        miner, err, _ = env.run(
            "capacity-worker", server.port, "capacity.1",
            "swap-mainnet-16276122.txt",
            ["--shares", "1", "--duration-ms", "6000"])
        handles.append(err)
        check(wait_for(lambda: (lambda s: s if s and s["pool"]["login_rejected"] >= 2
                                else None)(server.snapshot()), 4),
              "capacity: miner did not retry temporary login capacity error")
        # Hold capacity briefly and verify bounded retry frequency (no storm).
        time.sleep(1.2)
        snap = server.snapshot()
        check(snap is not None and 2 <= snap["pool"]["login_rejected"] <= 8,
              f"capacity: retry frequency was not bounded: {snap and snap['pool']}")
        check(miner.poll() is None, "capacity: miner exited while capacity was full")
        check(snap["pool"]["login_ok"] == 1,
              f"capacity: miner authenticated while full: {snap['pool']}")

        stream.close()
        occupier.close()
        occupier = None
        try:
            out, err_text = miner.communicate(timeout=8)
        except subprocess.TimeoutExpired:
            stop_process(miner)
            raise AssertionError("capacity: miner did not recover after slot freed")
        check(miner.returncode == 0,
              f"capacity: miner failed rc={miner.returncode}: {out} {err_text}")
        result = json.loads(out.strip().splitlines()[-1])
        check(result.get("reason") == "submission_limit" and
              result.get("accepted") == 1 and result.get("submissions") == 1 and
              result.get("connections", 0) >= 3 and result.get("reconnects", 0) >= 2 and
              result.get("authentication_failures") == 0 and
              result.get("protocol_errors") == 0 and result.get("timeouts") == 0 and
              result.get("jobs") == 1,
              f"capacity: recovery result wrong: {result}")
        final = wait_for(lambda: (lambda s: s if s and
                                  s["pool"]["login_rejected"] >= 2 and
                                  s["pool"]["login_ok"] >= 2 and
                                  s["pool"]["accepted_shares"] == 1 else None)(
                                      server.snapshot()), 4)
        check(final is not None,
              f"capacity: server counters wrong: {server.snapshot() and server.snapshot()['pool']}")
    finally:
        if stream is not None:
            stream.close()
        if occupier is not None:
            occupier.close()
        stop_process(miner)
        for handle in handles:
            handle.close()
        if server is not None:
            check(server.stop() == 0, "capacity: server did not exit cleanly")
        mock_swap_rpc.stop_mock_server(http_server, http_thread)


def scenario_invalid_credentials(temp):
    root = temp / "invalid"
    root.mkdir()
    listener = socket.socket()
    listener.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    listener.bind(("127.0.0.1", 0))
    listener.listen(4)
    listener.settimeout(5)
    port = listener.getsockname()[1]
    accepted = []
    failure = []

    def serve():
        try:
            connection, _ = listener.accept()
            accepted.append(1)
            with connection, connection.makefile("rb") as stream:
                connection.settimeout(3)
                line = stream.readline()
                request = json.loads(line)
                reply = {"jsonrpc": "2.0", "id": request["id"], "method": "login",
                         "result": None,
                         "error": {"code": -32504, "message": "invalid login"}}
                connection.sendall(json.dumps(reply).encode() + b"\n")
                connection.settimeout(1)
                try:
                    extra = connection.recv(128)
                    if extra:
                        failure.append("unexpected retry after permanent auth rejection")
                except socket.timeout:
                    pass
        except Exception as error:
            failure.append(str(error))

    thread = threading.Thread(target=serve, daemon=True)
    thread.start()
    env = MinerEnv(root)
    miner = None
    err = None
    try:
        miner, err, _ = env.run("invalid-worker", port, "invalid.1",
                                "swap-mainnet-16276122.txt",
                                ["--shares", "1", "--duration-ms", "3000"])
        try:
            out, err_text = miner.communicate(timeout=6)
        except subprocess.TimeoutExpired:
            stop_process(miner)
            raise AssertionError("invalid credentials: miner did not stop promptly")
        check(miner.returncode == 3,
              f"invalid credentials: unexpected rc={miner.returncode}: {out} {err_text}")
        result = json.loads(out.strip().splitlines()[-1])
        check(result.get("reason") == "authentication_failed" and
              result.get("authentication_failures") == 1 and
              result.get("connections") == 1 and result.get("reconnects") == 0 and
              result.get("protocol_errors") == 0,
              f"invalid credentials were not permanent: {result}")
    finally:
        if err is not None:
            err.close()
        stop_process(miner)
        listener.close()
        thread.join(timeout=2)
        check(not thread.is_alive(), "invalid credentials listener leaked")
    check(len(accepted) == 1 and not failure,
          f"invalid credentials were retried: accepted={len(accepted)} failure={failure}")


with tempfile.TemporaryDirectory(prefix="mp011c-e-integration-") as temporary:
    temp = pathlib.Path(temporary)
    scenario_pause_subscription(temp)
    scenario_login_capacity(temp)
    scenario_invalid_credentials(temp)

print(f"check_miner_recovery_integration: {checks} checks passed")
