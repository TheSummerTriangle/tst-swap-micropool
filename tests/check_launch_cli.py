#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 TST Swap MicroPool contributors
"""Focused MP-MOCHA-011 unified launcher lifecycle test."""
import json
import os
import pathlib
import pty
import select
import shutil
import signal
import subprocess
import sys
import tempfile
import time

server, console, wrapper, fixtures = map(pathlib.Path, sys.argv[1:5])
checks = 0


def check(ok, why):
    global checks
    checks += 1
    if not ok:
        raise AssertionError(why)


def wait_for(predicate, timeout=10.0, interval=0.05):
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


def read_snapshot(path):
    try:
        with open(path, "r", encoding="utf-8") as handle:
            return json.load(handle)
    except (OSError, ValueError):
        return None


def server_processes(config):
    found = []
    for entry in pathlib.Path("/proc").iterdir():
        if not entry.name.isdigit():
            continue
        try:
            raw = (entry / "cmdline").read_bytes()
        except OSError:
            continue
        argv = [part.decode(errors="replace") for part in raw.split(b"\0") if part]
        if any(str(config) in arg for arg in argv) and any(
                pathlib.Path(arg).name == "mp-micropool-server" for arg in argv):
            found.append(int(entry.name))
    return found


with tempfile.TemporaryDirectory(prefix="mp-mocha-011-launch-") as temporary:
    work = pathlib.Path(temporary)
    shutil.copy2(wrapper, work / "tst-swap-micropool")
    os.chmod(work / "tst-swap-micropool", 0o755)
    os.symlink(server, work / "mp-micropool-server")
    os.symlink(console, work / "mp-micropool-console")

    snapshot = work / "telemetry.json"
    log = work / "server.log"
    config = work / "micropool-config.json"
    config.write_text(json.dumps({
        "schema_version": 1,
        "mode": "mock",
        "bind_address": "127.0.0.1",
        "port": 0,
        "fixture_dir": str(fixtures),
        "fixture_height": 16276122,
        "nonce_epoch": 0,
        "nonce_first_sequence": 176515,
        "log_level": "warn",
        "telemetry_snapshot_path": str(snapshot),
        "telemetry_snapshot_interval_ms": 100,
    }), encoding="utf-8")

    master, slave = pty.openpty()
    process = subprocess.Popen(
        [str(work / "tst-swap-micropool"), "launch",
         "--config", str(config), "--snapshot", str(snapshot), "--log", str(log),
         "--ascii", "always", "--color", "never", "--interval-ms", "100",
         "--no-preferences"],
        stdin=slave, stdout=slave, stderr=slave, cwd=str(work), close_fds=True)
    os.close(slave)
    output = b""
    try:
        deadline = time.time() + 15
        while time.time() < deadline:
            if snapshot.exists() and read_snapshot(snapshot) and \
                    read_snapshot(snapshot).get("process_active") is True and \
                    b"Mocha console" in output:
                break
            ready, _, _ = select.select([master], [], [], 0.2)
            if ready:
                try:
                    output += os.read(master, 4096)
                except OSError:
                    break
        text = output.decode("utf-8", "replace")
        check("TST Swap MicroPool" in text, "startup product label missing")
        check("Mocha console" in text, "startup banner missing")
        check("integrated Mocha session" not in text, "unstyled launcher notice leaked")
        check(read_snapshot(snapshot) is not None and
              read_snapshot(snapshot).get("process_active") is True,
              "launcher did not wait for a running snapshot")
        check(bool(server_processes(config)), "owned server is not running")
        check(log.is_file() and '"event":"listening"' in log.read_text(encoding="utf-8"),
              "raw server listening output was not routed to the diagnostic log")
        check('"event":"listening"' not in text,
              "raw server output leaked into the integrated terminal")

        os.write(master, b"Q")
        deadline = time.time() + 20
        while time.time() < deadline and process.poll() is None:
            ready, _, _ = select.select([master], [], [], 0.2)
            if ready:
                try:
                    output += os.read(master, 4096)
                except OSError:
                    break
        rc = process.wait(timeout=5)
        check(rc == 0, f"integrated session did not exit cleanly: {rc}")
        check(not server_processes(config), "owned server survived the console session")
        final = wait_for(lambda: (read_snapshot(snapshot) or {}).get("process_active") is False)
        check(final, "final stopped snapshot missing after launcher cleanup")
        text = output.decode("utf-8", "replace")
        check("Monitor closed; pool continues" in text or "Monitor interrupted" in text,
              "console exit message missing")
    finally:
        if process.poll() is None:
            process.kill()
            process.wait(timeout=5)
        os.close(master)

    bad_config = work / "bad-config.json"
    bad_config.write_text('{"schema_version":1,"mode":"invalid"}\n', encoding="utf-8")
    bad_log = work / "bad-server.log"
    failed = subprocess.run(
        [str(work / "tst-swap-micropool"), "launch", "--config", str(bad_config),
         "--snapshot", str(work / "bad-telemetry.json"), "--log", str(bad_log),
         "--once"],
        capture_output=True, text=True, timeout=20, cwd=str(work))
    check(failed.returncode != 0, "invalid configuration launcher succeeded")
    check("launch error:" in failed.stderr, "startup failure was not exposed clearly")
    check(bad_log.is_file() and "config error:" in bad_log.read_text(encoding="utf-8"),
          "server startup failure was not routed to the diagnostic log")

print(f"check_launch_cli: {checks} checks passed")
