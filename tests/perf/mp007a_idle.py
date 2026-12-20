#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 TST Swap MicroPool contributors
"""MP-007A idle CPU / RSS / wakeup baseline of the production executable.

CPU-only, 127.0.0.1 ephemeral listener, retained fixture or the isolated
loopback mock Swap RPC (tests/mock_swap_rpc.py). CPU time is read from
/proc/<pid>/task/*/schedstat (nanosecond run time, not clock ticks) and
wakeups from per-thread voluntary+nonvoluntary context switches.

usage: mp007a_idle.py <mp-micropool-server> <fixtures-dir> <work-dir> [window_s]
"""
import json
import os
import pathlib
import signal
import subprocess
import sys
import time

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent.parent))
import mock_swap_rpc  # noqa: E402

server_bin = sys.argv[1]
fixtures = pathlib.Path(sys.argv[2])
work = pathlib.Path(sys.argv[3])
window = float(sys.argv[4]) if len(sys.argv) > 4 else 30.0
work.mkdir(parents=True, exist_ok=True)


def tasks(pid):
    out = {}
    for t in pathlib.Path(f"/proc/{pid}/task").iterdir():
        try:
            run_ns = int((t / "schedstat").read_text().split()[0])
            comm = (t / "comm").read_text().strip()
            ctx = 0
            for line in (t / "status").read_text().splitlines():
                if line.startswith(("voluntary_ctxt_switches", "nonvoluntary_ctxt_switches")):
                    ctx += int(line.split()[1])
            out[int(t.name)] = (run_ns, ctx, comm)
        except FileNotFoundError:
            pass
    return out


def status_kb(pid, key):
    for line in pathlib.Path(f"/proc/{pid}/status").read_text().splitlines():
        if line.startswith(key + ":"):
            return int(line.split()[1])
    return None


def start(extra):
    proc = subprocess.Popen(
        [server_bin, "--mock-mode", "--bind", "127.0.0.1", "--port", "0",
         "--log-level", "warn", *extra],
        stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
    line = proc.stdout.readline().strip()
    if not line or json.loads(line).get("event") != "listening":
        proc.kill()
        raise RuntimeError(f"no listening line: {line!r} {proc.stderr.read()[:400]}")
    return proc


def stop(proc):
    proc.send_signal(signal.SIGTERM)
    try:
        proc.wait(timeout=10)
    except subprocess.TimeoutExpired:
        proc.kill()
        proc.wait()
    return proc.returncode


def measure(name, extra):
    proc = start(extra)
    try:
        time.sleep(2.0)  # settle: initial template / recovery / first polls
        rss_start = status_kb(proc.pid, "VmRSS")
        t0 = tasks(proc.pid)
        w0 = time.monotonic()
        time.sleep(window)
        w1 = time.monotonic()
        t1 = tasks(proc.pid)
        rss_end = status_kb(proc.pid, "VmRSS")
        hwm = status_kb(proc.pid, "VmHWM")
        elapsed = w1 - w0
        per_thread = []
        cpu = ctx = 0
        for tid, (r1, c1, comm) in t1.items():
            r0, c0, _ = t0.get(tid, (0, 0, comm))
            cpu += r1 - r0
            ctx += c1 - c0
            per_thread.append({"comm": comm, "cpu_ns": r1 - r0,
                               "wakeups_per_s": round((c1 - c0) / elapsed, 2)})
        rc = stop(proc)
        return {
            "config": name, "args": extra, "window_s": round(elapsed, 3),
            "threads": len(t1),
            "cpu_percent_one_core": round(100.0 * cpu / (elapsed * 1e9), 4),
            "wakeups_per_s": round(ctx / elapsed, 2),
            "rss_start_kb": rss_start, "rss_end_kb": rss_end, "vm_hwm_kb": hwm,
            "per_thread": per_thread, "exit_code": rc,
        }
    finally:
        if proc.poll() is None:
            proc.kill()


fixture_args = ["--fixture-dir", str(fixtures), "--fixture-height", "16276122",
                "--nonce-epoch", "0", "--nonce-first-sequence", "176515"]
results = []
results.append(measure("fixture_no_persistence", fixture_args))
db = work / "idle_fixture.db"
for p in (db, pathlib.Path(str(db) + "-wal"), pathlib.Path(str(db) + "-shm")):
    p.unlink(missing_ok=True)
results.append(measure("fixture_persistence", [
    "--fixture-dir", str(fixtures), "--fixture-height", "16276122",
    "--persistence-enabled", "--persistence-database-path", str(db)]))

template = mock_swap_rpc.load_template_fixture(fixtures, 16276122)
node = mock_swap_rpc.MockSwapNode(template)
server, thread, rpc_port = mock_swap_rpc.start_mock_server(node)
try:
    bridge_args = ["--mock-rpc-port", str(rpc_port),
                   "--mock-rpc-wallet-address", "mock-wallet-address",
                   "--nonce-epoch", "0", "--nonce-first-sequence", "176515"]
    results.append(measure("mock_rpc_bridge_default_500ms", bridge_args))
    db2 = work / "idle_bridge.db"
    for p in (db2, pathlib.Path(str(db2) + "-wal"), pathlib.Path(str(db2) + "-shm")):
        p.unlink(missing_ok=True)
    results.append(measure("mock_rpc_bridge_default_500ms_persistence", [
        "--mock-rpc-port", str(rpc_port), "--mock-rpc-wallet-address", "mock-wallet-address",
        "--persistence-enabled", "--persistence-database-path", str(db2)]))
finally:
    mock_swap_rpc.stop_mock_server(server, thread)

print(json.dumps({"measurement_type": "mp007a_idle_executable",
                  "scope": "CPU-only, 127.0.0.1 ephemeral; schedstat ns CPU; not endurance",
                  "results": results}, indent=1))
