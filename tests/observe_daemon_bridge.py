#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 TST Swap MicroPool contributors
"""Preliminary isolated MP-004 daemon-bridge development observations.

CPU-only loopback mock Swap RPC + executable + historical fixture. These are
development observations, not MP-007 performance qualification or endurance.
"""
import json
import os
import pathlib
import selectors
import signal
import socket
import subprocess
import sys
import time

import mock_swap_rpc

server_bin, fixtures = sys.argv[1], pathlib.Path(sys.argv[2])
clk_hz = os.sysconf(os.sysconf_names["SC_CLK_TCK"])


def rss_kb(pid):
    for line in pathlib.Path(f"/proc/{pid}/status").read_text().splitlines():
        if line.startswith("VmRSS:"):
            return int(line.split()[1])
    return 0


def cpu_ticks(pid):
    text = pathlib.Path(f"/proc/{pid}/stat").read_text()
    tail = text[text.rindex(")") + 2:].split()
    return int(tail[11]) + int(tail[12])


def start_server(rpc_port, extra=()):
    proc = subprocess.Popen(
        [server_bin, "--mock-mode", "--bind", "127.0.0.1", "--port", "0",
         "--mock-rpc-port", str(rpc_port),
         "--mock-rpc-wallet-address", "mock-wallet-address",
         "--nonce-epoch", "0", "--nonce-first-sequence", "176515", "--log-level", "warn", *extra],
        stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
    selector = selectors.DefaultSelector()
    selector.register(proc.stdout, selectors.EVENT_READ)
    if not selector.select(timeout=5):
        proc.kill()
        raise RuntimeError("server did not report listening line")
    line = proc.stdout.readline().strip()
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
    metrics = None
    bridge = None
    for line in stderr.splitlines():
        line = line.strip()
        if not line.startswith("{"):
            continue
        try:
            obj = json.loads(line)
        except ValueError:
            continue
        if obj.get("event") == "metrics":
            metrics = obj.get("data")
        elif obj.get("event") == "bridge_telemetry":
            bridge = obj.get("data")
    return proc.returncode, metrics, bridge, stderr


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

    def read(self, timeout=4):
        self.sock.settimeout(timeout)
        line = self.stream.readline()
        if not line:
            raise RuntimeError("client EOF")
        return json.loads(line)

    def login(self, label):
        self.counter += 1
        self.send({"jsonrpc": "2.0", "id": f"l{self.counter}", "method": "login",
                   "params": {"login": label, "pass": "x"}})
        reply = self.read()
        if reply.get("result") != "ok":
            raise RuntimeError(f"login failed: {reply}")

    def request_job_until(self, timeout=5.0):
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            self.counter += 1
            request_id = f"j{self.counter}"
            started = time.monotonic()
            self.send({"jsonrpc": "2.0", "id": request_id,
                       "method": "getjobtemplate", "params": {}})
            reply = self.read()
            elapsed = time.monotonic() - started
            if reply.get("method") == "getjobtemplate" and isinstance(reply.get("result"), dict):
                return reply["result"], reply, elapsed
            time.sleep(0.005)
        raise AssertionError("no job available")

    def read_push_job(self, timeout=5.0):
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            remaining = max(0.05, deadline - time.monotonic())
            reply = self.read(remaining)
            if (reply.get("id") == "Stratum" and
                    reply.get("method") == "getjobtemplate" and
                    isinstance(reply.get("result"), dict)):
                return reply["result"], reply
        raise AssertionError("no pushed job")


def listening_rss_idle_observation(fixture):
    node = mock_swap_rpc.MockSwapNode(fixture)
    http_server, http_thread, rpc_port = mock_swap_rpc.start_mock_server(node, 0)
    proc, port = start_server(rpc_port)
    try:
        deadline = time.monotonic() + 5
        while time.monotonic() < deadline and (node.info_requests < 1 or node.template_requests < 1):
            time.sleep(0.02)
        time.sleep(0.3)
        rss_start = rss_kb(proc.pid)
        ticks_start = cpu_ticks(proc.pid)
        t0 = time.monotonic()
        time.sleep(2.0)
        t1 = time.monotonic()
        ticks_end = cpu_ticks(proc.pid)
        rss_after = rss_kb(proc.pid)
        idle_cpu = ((ticks_end - ticks_start) / clk_hz) / (t1 - t0) * 100.0
        rc, metrics, bridge, _ = stop_server(proc)
        if rc != 0 or metrics is None or bridge is None:
            raise RuntimeError("idle observation shutdown metrics missing")
        return {
            "poll_intervals_ms": {"tip": 500, "template": 500},
            "idle_rss_kb": rss_after,
            "idle_rss_after_start_kb": rss_start,
            "idle_cpu_percent_of_one_logical_core": round(idle_cpu, 6),
            "aggregate_template_bytes": metrics.get("aggregate_template_bytes"),
            "aggregate_template_bytes_high_water": metrics.get("aggregate_template_bytes_high_water"),
            "bridge_rpc_latency_samples": bridge.get("rpc_latency_samples"),
            "bridge_rpc_latency_avg_ns": (
                bridge["rpc_latency_total_ns"] // bridge["rpc_latency_samples"]
                if bridge.get("rpc_latency_samples") else None),
        }
    finally:
        if proc.poll() is None:
            proc.kill()
            proc.wait(timeout=5)
        mock_swap_rpc.stop_mock_server(http_server, http_thread)


def main_observation(fixture22, fixture23):
    node = mock_swap_rpc.MockSwapNode(fixture22)
    http_server, http_thread, rpc_port = mock_swap_rpc.start_mock_server(node, 0)
    proc, port = start_server(rpc_port, (
        "--tip-poll-interval-ms", "50",
        "--template-poll-interval-ms", "50",
        "--rpc-timeout-ms", "200",
        "--rpc-connect-timeout-ms", "100",
        "--status-stale-ms", "400",
        "--template-freshness-ms", "2500",
        "--outage-invalidate-ms", "800",
        "--retry-initial-ms", "50",
        "--retry-max-ms", "400",
    ))
    client = None
    try:
        client = Client(port)
        client.login("observe.1")
        job, _, initial_job_latency = client.request_job_until()

        # Same-parent template publication -> job queue -> client delivery.
        push_latency_samples = []
        variant = mock_swap_rpc.make_same_parent_variant(fixture22)
        for template_fixture in (variant, fixture22):
            node.set_template_preserve_status(template_fixture)
            started = time.monotonic()
            pushed, _ = client.read_push_job(timeout=5)
            push_latency_samples.append(round((time.monotonic() - started) * 1e6, 1))
            job = pushed
            time.sleep(0.05)

        # Miner-facing responsiveness while a status RPC is delayed.
        status_requests_before = node.info_requests
        node.set_status_delay_ms(300)
        deadline = time.monotonic() + 2
        while time.monotonic() < deadline and node.info_requests <= status_requests_before:
            time.sleep(0.002)
        client.counter += 1
        submit_id = f"s{client.counter}"
        started = time.monotonic()
        job_id = json.dumps(job["job_id"])
        client.send({"jsonrpc": "2.0", "id": submit_id, "method": "submit",
                     "params": {"height": job["height"], "job_id": job["job_id"],
                                "edge_bits": 29, "nonce": 1, "pow": [0] * 32}})
        reply = client.read()
        while reply.get("id") != submit_id:
            reply = client.read()
        responsiveness_us = round((time.monotonic() - started) * 1e6, 1)
        node.set_status_delay_ms(0)
        time.sleep(0.35)

        # Daemon disappearance -> bounded retries/outage invalidation ->
        # recovery with fresh automatic job push.
        mock_swap_rpc.stop_mock_server(http_server, http_thread)
        http_server = None
        http_thread = None
        outage_started = time.monotonic()
        time.sleep(1.0)
        client.counter += 1
        stale_id = f"out{client.counter}"
        old_job = job
        client.send({"jsonrpc": "2.0", "id": stale_id, "method": "submit",
                     "params": {"height": old_job["height"], "job_id": old_job["job_id"],
                                "edge_bits": 29, "nonce": 2, "pow": [0] * 32}})
        stale_reply = client.read()
        while stale_reply.get("id") != stale_id:
            stale_reply = client.read()
        http_server, http_thread, _ = mock_swap_rpc.start_mock_server(node, rpc_port)
        recovery_start = time.monotonic()
        recovered_job, _ = client.read_push_job(timeout=5)
        recovery_ms = round((time.monotonic() - recovery_start) * 1000.0, 1)
        outage_total_ms = round((time.monotonic() - outage_started) * 1000.0, 1)
        if recovered_job["job_id"] == old_job["job_id"]:
            raise RuntimeError("recovery did not issue fresh job identity")
        time.sleep(0.1)
        client.close()
        client = None
        rc, metrics, bridge, _ = stop_server(proc)
        if rc != 0 or metrics is None or bridge is None:
            raise RuntimeError("observation shutdown metrics missing")
        return {
            "measurement_type": "mp004_daemon_bridge_development_observations",
            "scope": ("CPU-only isolated loopback mock Swap RPC + historical fixture; "
                      "not MP-007 performance qualification or endurance"),
            "initial_job_request_latency_ms": round(initial_job_latency * 1000.0, 3),
            "template_publication_to_client_push_us_samples": push_latency_samples,
            "miner_facing_responsiveness_during_300ms_delayed_status_rpc_us": responsiveness_us,
            "daemon_outage_and_recovery": {
                "outage_total_ms": outage_total_ms,
                "restart_to_fresh_job_push_ms": recovery_ms,
                "stale_submit_during_outage_result": stale_reply.get("result"),
                "stale_submit_error": stale_reply.get("error"),
            },
            "server_metrics": {
                "template_admission_latency_samples": metrics.get("template_admission_latency_samples"),
                "template_admission_latency_avg_ns": (
                    metrics["template_admission_latency_total_ns"] //
                    metrics["template_admission_latency_samples"]
                    if metrics.get("template_admission_latency_samples") else None),
                "template_admission_latency_max_ns": metrics.get("template_admission_latency_max_ns"),
                "template_publication_to_job_queue_samples": metrics.get("mock_template_latency_samples"),
                "template_publication_to_job_queue_avg_ns": (
                    metrics["mock_template_latency_total_ns"] //
                    metrics["mock_template_latency_samples"]
                    if metrics.get("mock_template_latency_samples") else None),
                "template_publication_to_job_queue_max_ns": metrics.get("mock_template_latency_max_ns"),
                "aggregate_template_bytes": metrics.get("aggregate_template_bytes"),
                "aggregate_template_bytes_high_water": metrics.get("aggregate_template_bytes_high_water"),
                "unique_templates_accounted": metrics.get("unique_templates_accounted"),
                "unique_templates_high_water": metrics.get("unique_templates_high_water"),
                "queue_high_water": {
                    "pending_frames_high_water": metrics.get("pending_frames_high_water"),
                    "output_queue_high_water_bytes": metrics.get("output_queue_high_water_bytes"),
                    "global_output_high_water_bytes": metrics.get("global_output_high_water_bytes"),
                    "queue_saturation": metrics.get("queue_saturation"),
                },
                "template_admissions": metrics.get("template_admissions"),
                "template_publications": metrics.get("template_publications"),
                "template_refreshes": metrics.get("template_refreshes"),
                "template_rejections": metrics.get("template_rejections"),
                "template_unavailable": metrics.get("template_unavailable"),
            },
            "bridge_telemetry": {
                "state": bridge.get("state"),
                "rpc_latency_samples": bridge.get("rpc_latency_samples"),
                "rpc_latency_avg_ns": (
                    bridge["rpc_latency_total_ns"] // bridge["rpc_latency_samples"]
                    if bridge.get("rpc_latency_samples") else None),
                "rpc_latency_max_ns": bridge.get("rpc_latency_max_ns"),
                "tip_to_template_samples": bridge.get("tip_to_template_samples"),
                "tip_to_template_avg_ns": (
                    bridge["tip_to_template_total_ns"] // bridge["tip_to_template_samples"]
                    if bridge.get("tip_to_template_samples") else None),
                "tip_to_template_max_ns": bridge.get("tip_to_template_max_ns"),
                "timeouts": bridge.get("timeouts"),
                "connect_errors": bridge.get("connect_errors"),
                "http_errors": bridge.get("http_errors"),
                "request_retries": bridge.get("request_retries"),
                "outage_invalidations": bridge.get("outage_invalidations"),
                "reconnects": bridge.get("reconnects"),
                "next_retry_backoff_ms": bridge.get("next_retry_backoff_ms"),
                "pending_template_bytes_high_water": bridge.get("pending_template_bytes_high_water"),
                "template_publishes": bridge.get("template_publishes"),
                "template_refreshes": bridge.get("template_refreshes"),
            },
            "mock_rpc_transcript": node.transcript,
        }
    finally:
        if client is not None:
            client.close()
        if proc.poll() is None:
            proc.kill()
            proc.wait(timeout=5)
        if http_server is not None:
            mock_swap_rpc.stop_mock_server(http_server, http_thread)


fixture22 = mock_swap_rpc.load_template_fixture(fixtures, 16276122)
fixture23 = mock_swap_rpc.load_template_fixture(fixtures, 16276123)
result = {
    "idle": listening_rss_idle_observation(fixture22),
    "pipeline": main_observation(fixture22, fixture23),
}
print(json.dumps(result, indent=2))
