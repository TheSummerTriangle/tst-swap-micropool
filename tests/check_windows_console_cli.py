#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 TST Swap MicroPool contributors
"""Native Windows console/setup/server regression check (stdlib only)."""
import json
import os
import pathlib
import re
import socket
import subprocess
import sys
import tempfile
import time

HERE = pathlib.Path(__file__).resolve().parent
REPO = HERE.parent
sys.path.insert(0, str(REPO / "tools"))
from windows_conpty import ConPtyProcess  # noqa: E402

server, console, fixtures = sys.argv[1], sys.argv[2], pathlib.Path(sys.argv[3])
checks = 0


def check(ok, why):
    global checks
    checks += 1
    if not ok:
        raise AssertionError(why)


def clean_env(home):
    temp = home / "tmp"
    temp.mkdir(parents=True, exist_ok=True)
    system_root = os.environ.get("SystemRoot", r"C:\Windows")
    return {
        "SystemRoot": system_root,
        "WINDIR": system_root,
        "COMSPEC": os.environ.get("COMSPEC", system_root + r"\System32\cmd.exe"),
        "PATHEXT": os.environ.get("PATHEXT", ".COM;.EXE;.BAT;.CMD"),
        "PATH": os.environ.get("PATH", system_root + r"\System32;" + system_root),
        "TEMP": str(temp),
        "TMP": str(temp),
        "USERPROFILE": str(home),
        "HOME": str(home),
        "LOCALAPPDATA": str(home / "AppData" / "Local"),
        "APPDATA": str(home / "AppData" / "Roaming"),
        "XDG_CONFIG_HOME": str(home / "config"),
        "XDG_STATE_HOME": str(home / "state"),
        "LANG": "C.UTF-8",
        "LC_ALL": "C.UTF-8",
        "TERM": "dumb",
    }


def extract_event(text, name):
    cleaned = re.sub(r"\x1b\][^\x07\x1b]*(?:\x07|\x1b\\)", "", text)
    cleaned = re.sub(r"\x1b\[[0-9;?]*[ -/]*[@-~]", "", cleaned)
    cleaned = cleaned.replace("\x07", "")
    for line in cleaned.splitlines():
        start = line.find("{")
        if start < 0:
            continue
        end = line.rfind("}")
        if end < start:
            continue
        try:
            event = json.loads(line[start:end + 1])
        except json.JSONDecodeError:
            continue
        if event.get("event") == name:
            return event
    return None


def wait_for_event(process, name, timeout=10.0):
    deadline = time.time() + timeout
    while time.time() < deadline:
        event = extract_event(process.text(), name)
        if event is not None:
            return event
        if process.exit_code() is not None:
            return None
        time.sleep(0.05)
    return extract_event(process.text(), name)


def wait_for_file(path, predicate, timeout=5.0):
    deadline = time.time() + timeout
    while time.time() < deadline:
        if path.exists():
            try:
                data = json.loads(path.read_text(encoding="utf-8"))
                if predicate(data):
                    return data
            except (OSError, json.JSONDecodeError):
                pass
        time.sleep(0.05)
    return None


def main():
    if os.name != "nt":
        print("check_windows_console_cli: NOT RUN (requires Windows)")
        return 0
    with tempfile.TemporaryDirectory(prefix="mp010d-win-console-") as temporary:
        work = pathlib.Path(temporary)
        home = work / "home"
        home.mkdir()
        env = clean_env(home)
        snapshot_path = work / "telemetry.json"
        preferences_path = work / "preferences.json"
        server_proc = ConPtyProcess(
            [server, "--mock-mode", "--bind", "127.0.0.1", "--port", "0",
             "--fixture-dir", str(fixtures), "--fixture-height", "16276122",
             "--nonce-epoch", "0", "--nonce-first-sequence", "176515",
             "--log-level", "warn", "--telemetry-snapshot", str(snapshot_path),
             "--telemetry-snapshot-interval-ms", "100"],
            cwd=work, env=env)
        client = None
        try:
            listening = wait_for_event(server_proc, "listening", 10)
            if listening is None:
                raise AssertionError(
                    "server did not report listening (exit=%r output=%r)"
                    % (server_proc.exit_code(), server_proc.text()[:600]))
            check(listening.get("mode") == "mock", "server listening mode mismatch")
            port = int(listening["port"])
            snapshot = wait_for_file(
                snapshot_path,
                lambda data: data.get("schema_version") == 2
                and data.get("process_active") is True)
            check(snapshot is not None, "telemetry snapshot was not written")
            check(snapshot.get("mock") is True and snapshot.get("mode") == "mock",
                  "mock mode not labeled")

            one = subprocess.run(
                [console, "--snapshot", str(snapshot_path), "--once", "--width", "60",
                 "--ascii", "always", "--color", "never", "--no-preferences"],
                cwd=str(work), env=env, capture_output=True, text=True,
                encoding="utf-8", errors="replace", timeout=10)
            check(one.returncode == 0,
                  "console --once failed: " + one.stderr[:300])
            for needle in ("TST Swap MicroPool", "MOCK", "Workers", "Persistence"):
                check(needle in one.stdout, "console summary missing: " + needle)
            check("\x1b" not in one.stdout and all(ord(c) < 128 for c in one.stdout),
                  "ascii/no-color output contains ANSI or high bytes")

            panel = subprocess.run(
                [console, "--snapshot", str(snapshot_path), "--panel", "B",
                 "--width", "60", "--ascii", "always", "--color", "never",
                 "--no-preferences"],
                cwd=str(work), env=env, capture_output=True, text=True,
                encoding="utf-8", errors="replace", timeout=10)
            check(panel.returncode == 0 and "Blocks" in panel.stdout
                  and "MOCK" in panel.stdout, "blocks panel smoke failed")

            as_json = subprocess.run(
                [console, "--snapshot", str(snapshot_path), "--width", "60",
                 "--no-preferences"],
                cwd=str(work), env=env, capture_output=True, text=True,
                encoding="utf-8", errors="replace", timeout=10)
            check(as_json.returncode == 0, "redirected JSON mode failed")
            parsed = json.loads(as_json.stdout)
            check(parsed.get("schema_version") == 2 and parsed.get("source") == "pool",
                  "redirected JSON schema mismatch")

            wizard_path = work / "wizard-config.json"
            wizard = subprocess.run(
                [console, "setup", "--config", str(wizard_path), "--ascii", "always",
                 "--color", "never", "--no-preferences"],
                cwd=str(work), env=env,
                input="1\n16276122\n0\nn\ninfo\n\n1000\n\ny\n",
                capture_output=True, text=True, encoding="utf-8",
                errors="replace", timeout=15)
            check(wizard.returncode == 0,
                  "setup wizard failed: " + wizard.stderr[:300] + wizard.stdout[:300])
            check(wizard_path.is_file(), "setup wizard did not save config")
            saved = json.loads(wizard_path.read_text(encoding="utf-8"))
            check(saved.get("mode") == "mock" and saved.get("log_level") == "info",
                  "saved wizard config mismatch")
            second_save = subprocess.run(
                [console, "setup", "--config", str(wizard_path), "--ascii", "always",
                 "--color", "never", "--no-preferences"],
                cwd=str(work), env=env,
                input="1\n16276122\n0\nn\nwarn\n\n1000\n\ny\n",
                capture_output=True, text=True, encoding="utf-8",
                errors="replace", timeout=15)
            check(second_save.returncode == 0,
                  "setup wizard overwrite failed: " + second_save.stderr[:300])
            saved = json.loads(wizard_path.read_text(encoding="utf-8"))
            check(saved.get("log_level") == "warn",
                  "setup wizard overwrite configuration mismatch")

            with ConPtyProcess(
                    [console, "--snapshot", str(snapshot_path),
                     "--ascii", "always", "--color", "always", "--width", "80",
                     "--interval-ms", "100", "--preferences",
                     str(preferences_path)],
                    cwd=work, env=env) as monitor:
                if not monitor.wait_for("TST Swap MicroPool", 10):
                    raise AssertionError(
                        "interactive monitor did not render the banner (exit=%r output=%r)"
                        % (monitor.exit_code(), monitor.text()[:600]))
                check(monitor.wait_for("\x1b[38;2;", 5),
                      "interactive monitor did not render ANSI color display")
                monitor.write("A")
                check(monitor.wait_for("Accepted-share notifications On", 5),
                      "interactive A toggle failed")
                monitor.write("H")
                check(monitor.wait_for("Effective rate", 5),
                      "interactive H panel failed")
                monitor.write("Q")
                rc_monitor = monitor.wait_exit(8)
                # MP-TEST-001: output written just before exit may still be in
                # flight in the reader thread; drain before asserting on it.
                monitor.drain()
                check(rc_monitor == 0,
                      "interactive monitor did not exit cleanly: %s" % (rc_monitor,))
                text = monitor.text()
                check("Monitor closed; pool continues" in text,
                      "interactive Q message missing")
            check(preferences_path.is_file(), "preferences were not persisted")
            preferences = json.loads(preferences_path.read_text(encoding="utf-8"))
            check(preferences.get("accepted_notifications") is True,
                  "preferences accepted_notifications not saved")
            restored = subprocess.run(
                [console, "--snapshot", str(snapshot_path), "--panel", "?",
                 "--width", "80", "--ascii", "always", "--color", "never",
                 "--preferences", str(preferences_path)],
                cwd=str(work), env=env, capture_output=True, text=True,
                encoding="utf-8", errors="replace", timeout=10)
            check(restored.returncode == 0,
                  "restored help render failed: rc=%r stderr=%r"
                  % (restored.returncode, restored.stderr[:400]))
            check("Accepted shares  On" in restored.stdout,
                  "saved preferences were not loaded: stdout=%r"
                  % (restored.stdout[:800],))

            client = socket.create_connection(("127.0.0.1", port), timeout=3)
            client.sendall(
                b'{"jsonrpc":"2.0","id":"1","method":"login","params":'
                b'{"login":"after-monitor.1","pass":"x"}}\n')
            client.settimeout(3)
            stream = client.makefile("rb")
            login = json.loads(stream.readline())
            check(login.get("result") == "ok", "pool stopped when monitor exited")
            stream.close()
            client.close()
            client = None

            server_proc.write("\x03")
            rc = server_proc.wait_exit(10)
            if rc != 0:
                raise AssertionError(
                    "server did not shut down cleanly: exit=%r output=%r"
                    % (rc, server_proc.text()[-400:]))
            final = wait_for_file(
                snapshot_path,
                lambda data: data.get("process_active") is False
                and data.get("status") == "stopped")
            check(final is not None, "final stopped snapshot missing")
        finally:
            if client is not None:
                try:
                    client.close()
                except OSError:
                    pass
            server_proc.close()
    print(f"check_windows_console_cli: {checks} checks passed")
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except Exception as exc:
        print(f"check_windows_console_cli failed: {exc}", file=sys.stderr)
        raise SystemExit(1)
