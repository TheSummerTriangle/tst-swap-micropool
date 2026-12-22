#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 TST Swap MicroPool contributors
"""Short MP-009 console smoke: server snapshot, console render/JSON, clean exit."""
import json
import os
import pathlib
import pty
import re
import select
import selectors
import signal
import socket
import subprocess
import sys
import tempfile
import time

server, console, fixtures = sys.argv[1], sys.argv[2], pathlib.Path(sys.argv[3])
checks = 0


def check(ok, why):
    global checks
    checks += 1
    if not ok:
        raise AssertionError(why)


def wait_for(predicate, timeout=5.0, interval=0.05):
    deadline = time.time() + timeout
    while time.time() < deadline:
        try:
            value = predicate()
            if value:
                return value
        except Exception:
            pass
        time.sleep(interval)
    return None


with tempfile.TemporaryDirectory(prefix="mp009-console-") as temp:
    snapshot_path = os.path.join(temp, "telemetry.json")
    preferences_path = os.path.join(temp, "preferences.json")
    fixture_height = 16276122
    proc = subprocess.Popen(
        [server, "--mock-mode", "--bind", "127.0.0.1", "--port", "0",
         "--fixture-dir", str(fixtures), "--fixture-height", str(fixture_height),
         "--nonce-epoch", "0", "--nonce-first-sequence", "176515", "--log-level", "warn",
         "--telemetry-snapshot", snapshot_path,
         "--telemetry-snapshot-interval-ms", "100"],
        stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
    client = None
    try:
        selector = selectors.DefaultSelector()
        selector.register(proc.stdout, selectors.EVENT_READ)
        check(bool(selector.select(timeout=5)), "server did not report listening line")
        listening = json.loads(proc.stdout.readline().strip())
        check(listening.get("event") == "listening", "listening event missing")
        port = int(listening["port"])

        def snapshot_ready():
            if not os.path.exists(snapshot_path):
                return None
            with open(snapshot_path, "r", encoding="utf-8") as handle:
                data = json.load(handle)
            if data.get("schema_version") == 2 and data.get("process_active") is True:
                return data
            return None

        snap = wait_for(snapshot_ready)
        check(snap is not None, "telemetry snapshot was not written")
        check(snap["mock"] is True and snap["mode"] == "mock", "mock mode not labeled")
        check(snap["port"] == port, "snapshot port mismatch")
        check(snap["template_source"] == "fixture", "fixture source mismatch")
        check(snap["persistence"]["enabled"] is False, "persistence should be disabled")
        check(bool(snap["network"]["difficulty"]), "network difficulty missing")
        check(snap.get("snapshot_interval_ms") == 100,
              "snapshot interval missing or wrong")
        check("process" in snap and "capacity" in snap,
              "process/capacity telemetry missing")
        check(snap["capacity"].get("max_connections", 0) > 0,
              "worker capacity missing")
        check(snap["process"].get("resident_bytes", 0) > 0,
              "server resident memory missing")
        check(snap["process"].get("cpu_user_ms") is not None,
              "server CPU telemetry missing")

        client = socket.create_connection(("127.0.0.1", port), timeout=2)
        client.sendall((b'{"jsonrpc":"2.0","id":"1","method":"login","params":'
                        b'{"login":"console-smoke.1","pass":"x"}}\n'
                        b'{"jsonrpc":"2.0","id":"2","method":"getjobtemplate","params":{}}\n'))
        client.settimeout(2)
        stream = client.makefile("rb")
        login = json.loads(stream.readline())
        job = json.loads(stream.readline())
        check(login.get("result") == "ok", "smoke miner login failed")
        check(job.get("method") == "getjobtemplate" and job.get("error") is None,
              "smoke miner job failed")
        client.sendall(b'{"jsonrpc":"2.0","id":"3","method":"submit","params":'
                       b'{"height":16276122,"job_id":"unknown","edge_bits":29,'
                       b'"nonce":4294967295,"pow":[0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,'
                       b'0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0]}}\n')
        rejected = json.loads(stream.readline())
        check(rejected.get("method") == "submit" and rejected.get("id") == "3",
              "malformed submit was not answered")

        def has_worker():
            data = snapshot_ready()
            if not data:
                return None
            for worker in data.get("workers", []):
                if worker.get("login") == "console-smoke":
                    return data
            return None

        snap = wait_for(has_worker)
        check(snap is not None, "connected worker missing from snapshot")
        worker = snap["workers"][0]
        check(worker["connected"] is True and worker["fixed_difficulty"] == "1",
              "worker telemetry malformed")
        check(worker.get("last_activity_age_ms") is not None,
              "worker last activity missing")

        def has_latency_sample():
            data = snapshot_ready()
            if not data:
                return None
            return data if data["pool"].get("share_latency_samples", 0) >= 1 else None

        snap = wait_for(has_latency_sample)
        check(snap is not None, "server share processing latency missing")
        check(snap["pool"].get("share_latency_last_ns", 0) > 0,
              "server share latency value invalid")

        # One-shot human summary (ASCII/no-color) is rendered from the snapshot.
        result = subprocess.run(
            [console, "--snapshot", snapshot_path, "--once", "--width", "60",
             "--ascii", "always", "--color", "never", "--no-preferences"],
            capture_output=True, text=True, timeout=5)
        check(result.returncode == 0, f"console --once failed: {result.stderr}")
        text = result.stdout
        for needle in ["TST Swap MicroPool", "MOCK", "Performance", "Workers",
                       "Persistence", "Node", "Network rate"]:
            check(needle in text, f"console summary missing: {needle}")
        check("\x1b" not in text and all(ord(c) < 128 for c in text),
              "ascii/no-color output contains ANSI or high bytes")

        panel = subprocess.run(
            [console, "--snapshot", snapshot_path, "--panel", "B", "--width", "60",
             "--ascii", "always", "--color", "never", "--no-preferences"],
            capture_output=True, text=True, timeout=5)
        check(panel.returncode == 0 and "Blocks" in panel.stdout and "MOCK" in panel.stdout
              and "Block history" in panel.stdout,
              "blocks panel smoke failed")

        # Redirected JSON behavior: auto mode emits schema-v2 JSON.
        as_json = subprocess.run(
            [console, "--snapshot", snapshot_path, "--width", "60",
             "--no-preferences"],
            capture_output=True, text=True, timeout=5)
        check(as_json.returncode == 0, "redirected JSON mode failed")
        parsed = json.loads(as_json.stdout)
        check(parsed["schema_version"] == 2 and parsed["source"] == "pool",
              "redirected JSON schema mismatch")

        # Interactive PTY monitor: H needs no terminal takeover; Q quits only the
        # monitor and must not stop the pool.
        master, slave = pty.openpty()
        monitor = subprocess.Popen(
            [console, "--snapshot", snapshot_path, "--ascii", "always",
             "--color", "always", "--interval-ms", "100",
             "--preferences", preferences_path],
            stdin=slave, stdout=slave, stderr=slave, close_fds=True)
        os.close(slave)
        output = b""
        try:
            deadline = time.time() + 5
            while time.time() < deadline and b"TST Swap MicroPool" not in output:
                ready, _, _ = select.select([master], [], [], 0.2)
                if ready:
                    try:
                        output += os.read(master, 4096)
                    except OSError:
                        break
            os.write(master, b"A")
            time.sleep(0.1)
            os.write(master, b"B")
            time.sleep(0.1)
            os.write(master, b"]")
            time.sleep(0.1)
            os.write(master, b"[")
            time.sleep(0.1)
            os.write(master, b"S")
            time.sleep(0.1)
            os.write(master, b"]")
            time.sleep(0.1)
            os.write(master, b"C")
            time.sleep(0.1)
            os.write(master, b"S")
            time.sleep(0.1)
            os.write(master, b"C")
            time.sleep(0.1)
            os.write(master, b"H")
            time.sleep(0.2)
            os.write(master, b"Q")
            deadline = time.time() + 5
            while time.time() < deadline and monitor.poll() is None:
                ready, _, _ = select.select([master], [], [], 0.2)
                if ready:
                    try:
                        output += os.read(master, 4096)
                    except OSError:
                        break
            rc_monitor = monitor.wait(timeout=3)
            # MP-TEST-001: the loop above stops as soon as the monitor exits and
            # can leave the final message (for example "Monitor closed; pool
            # continues") unread in the PTY. Drain what the child wrote before
            # exiting; bounded, and ends on EIO once the slave side is closed.
            drain_deadline = time.time() + 2
            while time.time() < drain_deadline:
                ready, _, _ = select.select([master], [], [], 0.1)
                if not ready:
                    break
                try:
                    chunk = os.read(master, 4096)
                except OSError:
                    break
                if not chunk:
                    break
                output += chunk
        finally:
            if monitor.poll() is None:
                monitor.kill()
                monitor.wait(timeout=3)
            os.close(master)
        raw = output.decode("utf-8", "replace")
        check(re.search(r"\x1b\[38;2;147;153;178m\d{2}:\d{2}:\d{2}\x1b\[0m  "
                        r"\x1b\[38;2;148;226;213mCONSOLE\x1b\[0m   "
                        r"\x1b\[38;2;205;214;244mAccepted-share notifications On\x1b\[0m", raw),
              "interactive preference event does not use the shared ANSI spans")
        text = re.sub(r"\x1b\[[0-9;]*m", "", raw)
        check(rc_monitor == 0, f"interactive monitor did not exit cleanly: {rc_monitor}")
        check("TST Swap MicroPool" in text, "interactive product label missing")
        check("Mocha console" in text, "interactive startup banner was not rendered")
        check("\x1b]0;TST Swap MicroPool\x07" in text,
              "terminal/window title was not set to the product name")
        check("mock_rpc_bridge" not in text,
              "internal template terminology leaked into startup output")
        check("Monitor closed; pool continues" in text, "interactive Q message missing")
        check("Blocks" in text or "Pool" in text, "interactive panel output missing")
        check("Accepted-share notifications On" in text,
              "interactive preference toggle missing")
        check("Block history page" in text,
              "interactive block-history pagination missing")
        check("Worker page" in text, "interactive worker pagination missing")
        check("Display detailed" in text and "Latency samples" in text and
              "Display compact" in text, "detailed mode unavailable via C")
        with open(preferences_path, "r", encoding="utf-8") as handle:
            saved_preferences = json.load(handle)
        check(saved_preferences.get("accepted_notifications") is True,
              "preferences were not persisted")
        restored = subprocess.run(
            [console, "--snapshot", snapshot_path, "--panel", "?", "--width", "80",
             "--ascii", "always", "--color", "never",
             "--preferences", preferences_path],
            capture_output=True, text=True, timeout=5)
        check(restored.returncode == 0 and
              "Accepted shares  On" in restored.stdout,
              "saved preferences were not loaded")

        # Configuration wizard via CLI writes a validated config without starting
        # a server/listener.
        wizard_path = os.path.join(temp, "wizard-config.json")
        wizard = subprocess.run(
            [console, "setup", "--config", wizard_path, "--ascii", "always",
             "--color", "never", "--no-preferences"],
            input="1\n16276122\n0\nn\ninfo\n\n1000\n\ny\n",
            capture_output=True, text=True, timeout=5)
        check(wizard.returncode == 0, f"setup wizard failed: {wizard.stderr}")
        check(os.path.exists(wizard_path), "setup wizard did not save config")
        with open(wizard_path, "r", encoding="utf-8") as handle:
            saved_config = json.load(handle)
        check(saved_config.get("mode") == "mock" and
              saved_config.get("log_level") == "info",
              "saved wizard config mismatch")

        # Monitor exit is independent of the pool: miner still responds.
        stream.close()
        client.close()
        client = None
        client = socket.create_connection(("127.0.0.1", port), timeout=2)
        client.sendall(b'{"jsonrpc":"2.0","id":"3","method":"login","params":'
                       b'{"login":"after-monitor.1","pass":"x"}}\n')
        client.settimeout(2)
        stream = client.makefile("rb")
        again = json.loads(stream.readline())
        check(again.get("result") == "ok", "pool stopped when monitor exited")

        proc.send_signal(signal.SIGTERM)
        rc = proc.wait(timeout=5)
        check(rc == 0, f"server did not shut down cleanly: {rc}")
        final = wait_for(lambda: (
            json.load(open(snapshot_path, "r", encoding="utf-8"))
            if os.path.exists(snapshot_path) else None), timeout=3)
        check(final is not None and final.get("process_active") is False and
              final.get("status") == "stopped", "final stopped snapshot missing")
    finally:
        if client is not None:
            try:
                client.close()
            except Exception:
                pass
        if proc.poll() is None:
            proc.kill()
            proc.wait(timeout=5)

print(f"check_console_cli: {checks} checks passed")
