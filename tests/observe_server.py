#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 TST Swap MicroPool contributors
"""Inexpensive isolated development observations of the headless server process.

CPU-only, loopback ephemeral listeners, historical fixture data only. This is
not MP-007 performance qualification and not an endurance run.
"""
import json
import os
import pathlib
import signal
import socket
import subprocess
import sys
import time

server, fixtures = sys.argv[1], pathlib.Path(sys.argv[2])
height = 16276122
fixture_lines = (fixtures / f"swap-mainnet-{height}.txt").read_text().splitlines()
expected_pre_pow = fixture_lines[0].strip()
proof_nonce = int(fixture_lines[1].strip())
proof_edges = fixture_lines[2].strip()
clk_hz = os.sysconf(os.sysconf_names["SC_CLK_TCK"])


def start_server(extra=()):
    proc = subprocess.Popen(
        [server, "--mock-mode", "--bind", "127.0.0.1", "--port", "0",
         "--fixture-dir", str(fixtures), "--fixture-height", str(height),
         "--nonce-epoch", "0", "--nonce-first-sequence", "176515", "--log-level", "warn", *extra],
        stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
    line = proc.stdout.readline().strip()
    if not line:
        proc.kill()
        raise RuntimeError("server did not report listening line")
    info = json.loads(line)
    if info.get("event") != "listening":
        proc.kill()
        raise RuntimeError("unexpected listening line")
    return proc, int(info["port"])


def stop_server(proc):
    if proc.poll() is None:
        proc.send_signal(signal.SIGTERM)
        try:
            proc.wait(timeout=5)
        except subprocess.TimeoutExpired:
            proc.kill()
            proc.wait(timeout=5)
    stderr = proc.stderr.read() if proc.stderr else ""
    return proc.returncode, stderr


def rss_kb(pid):
    text = pathlib.Path(f"/proc/{pid}/status").read_text()
    for line in text.splitlines():
        if line.startswith("VmRSS:"):
            return int(line.split()[1])
    return 0


def cpu_ticks(pid):
    # Fields after the comm field (which may contain spaces inside parens).
    text = pathlib.Path(f"/proc/{pid}/stat").read_text()
    tail = text[text.rindex(")") + 2:].split()
    # utime is field 14, stime field 15 overall -> index 11/12 in tail.
    return int(tail[11]) + int(tail[12])


def connect(port):
    sock = socket.create_connection(("127.0.0.1", port), timeout=2)
    sock.settimeout(2)
    return sock, sock.makefile("rb")


def read_json(stream):
    line = stream.readline()
    if not line:
        raise RuntimeError("unexpected EOF")
    return json.loads(line), line.decode().strip()


# 1. Idle RSS/CPU and repeated connection-cycle memory observation.
proc, port = start_server()
try:
    time.sleep(0.25)
    rss_start = rss_kb(proc.pid)
    ticks_start = cpu_ticks(proc.pid)
    t0 = time.monotonic()
    time.sleep(2.0)
    t1 = time.monotonic()
    ticks_end = cpu_ticks(proc.pid)
    rss_after_idle = rss_kb(proc.pid)
    idle_cpu_percent = ((ticks_end - ticks_start) / clk_hz) / (t1 - t0) * 100.0

    rss_before_cycles = rss_kb(proc.pid)
    rss_peak = rss_before_cycles
    cycle_count = 100
    for i in range(cycle_count):
        sock, stream = connect(port)
        sock.sendall((
            f'{{"jsonrpc":"2.0","id":"l{i}","method":"login","params":'
            f'{{"login":"cycleworker{i}.1","pass":"x"}}}}\n'
            f'{{"jsonrpc":"2.0","id":"j{i}","method":"getjobtemplate","params":{{}}}}\n'
        ).encode())
        login, _ = read_json(stream)
        job, _ = read_json(stream)
        if login.get("result") != "ok" or job.get("method") != "getjobtemplate":
            raise RuntimeError("cycle wire reply mismatch")
        stream.close()
        sock.close()
        if i % 20 == 19:
            rss_peak = max(rss_peak, rss_kb(proc.pid))
    time.sleep(0.1)
    rss_after_cycles = rss_kb(proc.pid)
    rss_peak = max(rss_peak, rss_after_cycles)
    rc, stderr = stop_server(proc)
    if rc != 0 or '"event":"metrics"' not in stderr:
        raise RuntimeError("idle/server metrics shutdown failed")
finally:
    if proc.poll() is None:
        proc.kill()
        proc.wait(timeout=5)

idle_observation = {
    "idle_rss_kb": rss_after_idle,
    "idle_cpu_percent_of_one_logical_core": round(idle_cpu_percent, 6),
    "connection_cycles": cycle_count,
    "rss_before_cycles_kb": rss_before_cycles,
    "rss_after_cycles_kb": rss_after_cycles,
    "rss_peak_kb": rss_peak,
    "rss_delta_kb": rss_after_cycles - rss_before_cycles,
}

# 2. Wire verification latency including TCP/JSON/server processing/history mix.
proc, port = start_server([
    "--verification-window-ms", "1000000",
    "--max-verifications-per-connection", "100000",
    "--max-verifications-global", "1000000",
    "--max-verifications-per-iteration", "1",
    "--max-replay-entries", "4096",
    "--max-requests-per-iteration", "64",
])
try:
    sock, stream = connect(port)
    sock.sendall((
        '{"jsonrpc":"2.0","id":"l1","method":"login","params":'
        '{"login":"latencyworker.1","pass":"x"}}\n'
        '{"jsonrpc":"2.0","id":"j1","method":"getjobtemplate","params":{}}\n'
    ).encode())
    login, _ = read_json(stream)
    job, _ = read_json(stream)
    if login.get("result") != "ok":
        raise RuntimeError("latency login mismatch")
    result = job["result"]
    if result["pre_pow"] != expected_pre_pow or result["height"] != height:
        raise RuntimeError("latency fixture pre_pow mismatch")
    job_id = json.dumps(result["job_id"])
    accepted_t0 = time.perf_counter_ns()
    sock.sendall((
        '{"jsonrpc":"2.0","id":"acc","method":"submit","params":{'
        f'"height":{height},"job_id":{job_id},"edge_bits":29,'
        f'"nonce":{proof_nonce},"pow":[{proof_edges}]}}}}\n'
    ).encode())
    accepted_reply, _ = read_json(stream)
    accepted_ns = time.perf_counter_ns() - accepted_t0
    if accepted_reply.get("result") != "ok":
        raise RuntimeError(f"historical accepted submit failed: {accepted_reply}")

    samples = []
    for i in range(60):
        nonce = (proof_nonce + i + 1) & 0xFFFFFFFF
        t = time.perf_counter_ns()
        sock.sendall((
            '{"jsonrpc":"2.0","id":"v%d","method":"submit","params":{'
            f'"height":{height},"job_id":{job_id},"edge_bits":29,'
            f'"nonce":{nonce},"pow":[{proof_edges}]}}}}\n' % i
        ).encode())
        reply, _ = read_json(stream)
        samples.append(time.perf_counter_ns() - t)
        if "result" in reply and reply.get("result") is not None and reply.get("result") != "stale":
            raise RuntimeError(f"unexpected invalid proof outcome: {reply}")
    stream.close()
    sock.close()
    rc, stderr = stop_server(proc)
    if rc != 0 or '"event":"metrics"' not in stderr:
        raise RuntimeError("latency/server metrics shutdown failed")
finally:
    if proc.poll() is None:
        proc.kill()
        proc.wait(timeout=5)

samples.sort()
def us(ns):
    return round(ns / 1000.0, 2)

observation = {
    "measurement_type": "mp003_development_observations_executable",
    "scope": "CPU-only isolated loopback; historical fixture only; not MP-007 qualification or endurance",
    "idle": idle_observation,
    "wire_submit_latency_including_tcp_json_and_verification_us": {
        "samples": len(samples),
        "min_us": us(samples[0]),
        "p50_us": us(samples[len(samples) // 2]),
        "p95_us": us(samples[(len(samples) * 95) // 100]),
        "max_us": us(samples[-1]),
    },
    "historical_accepted_submit_us": us(accepted_ns),
}
print(json.dumps(observation, indent=2))
