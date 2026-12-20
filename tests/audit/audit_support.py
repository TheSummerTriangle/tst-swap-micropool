# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 TST Swap MicroPool contributors
"""Shared helpers for MP-006-AUDIT-001 audit-only regressions.

Audit-only: isolated loopback mock RPC (ephemeral port), temporary databases,
historical fixtures, CPU only. Never contacts a live daemon or production port.

ADOPTED (MP-006-R3): copied from audit commit
57c1268919d716674f2dbd07ff81fb101cdb8512
(docs/receipts/mp-006-audit-001/regressions/audit_support.py; upstream
SHA-256 in tests/audit/UPSTREAM-SHA256SUMS). The audit branch is unmodified.
Adaptations, required by deliberate R3 CLI changes and nothing else:
  1. "--nonce-epoch 0" is passed as the persistent epoch FLOOR. R2 implicitly
     started a fresh database at epoch 0; R3 requires the operator to state
     it. The historical fixture proof verifies only in epoch 0, so the first
     lifetime of a fresh database must reserve epoch 0; every restart still
     reserves a strictly greater epoch (the R3-A invariant under test).
  2. Children are spawned through tests/harness_processes.py, which reaps
     every started process group at exit or on signal (brief section 16).
  3. Every temporary pool directory is removed at exit, also when a script
     raises before calling Pool.cleanup() (brief section 16).
Invariant checks and exit-code semantics are unchanged.

Usage pattern (from a regression script):
    sys.path.insert(0, <repo>/tests); sys.path.insert(0, <this dir>)
    import audit_support as A
    A.configure(server_binary, fixtures_dir)
"""
import json
import os
import pathlib
import shutil
import signal
import socket
import sqlite3
import subprocess
import tempfile
import time

import atexit

import mock_swap_rpc
import harness_processes

# R3 adaptation 3: every temporary pool directory is removed when the script
# exits, including on an exception path that skips Pool.cleanup(), after all
# spawned processes have been reaped (they may still write into it).
_POOL_DIRS = []


def _remove_pool_dirs():
    harness_processes.reap_all()
    for d in _POOL_DIRS:
        shutil.rmtree(d, ignore_errors=True)


atexit.register(_remove_pool_dirs)

SERVER = None
FIXTURES = None
HEIGHT = 16276122
fixture = None
EXPECTED = None
_children = []


def configure(server, fixtures):
    global SERVER, FIXTURES, fixture, EXPECTED
    SERVER = pathlib.Path(server)
    FIXTURES = pathlib.Path(fixtures)
    fixture = mock_swap_rpc.load_template_fixture(FIXTURES, HEIGHT)
    EXPECTED = fixture["block_hash"]


def wait_for(predicate, timeout=8.0, interval=0.02):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        if predicate():
            return True
        time.sleep(interval)
    return predicate()


def read_lines(path):
    try:
        return pathlib.Path(path).read_text(errors="replace").splitlines()
    except FileNotFoundError:
        return []


class Pool:
    """One temporary database directory reused across process lifetimes."""

    def __init__(self, name):
        self.name = name
        self.tmp = pathlib.Path(tempfile.mkdtemp(prefix="mp006audit_"))
        _POOL_DIRS.append(self.tmp)
        self.db = self.tmp / "micropool.db"
        self.log = self.tmp / "server.log"
        self.marker = self.tmp / "crash_marker.txt"

    def args(self, rpc_port, extra=None, first_sequence="176515"):
        a = [
            str(SERVER), "--mock-mode", "--bind", "127.0.0.1", "--port", "0",
            "--mock-rpc-port", str(rpc_port),
            "--mock-rpc-wallet-address", "mock-wallet-address",
            "--mock-submit-blocks",
            "--mock-submission-expected-block-hash", EXPECTED,
            "--tip-poll-interval-ms", "20", "--template-poll-interval-ms", "20",
            "--rpc-timeout-ms", "120", "--rpc-connect-timeout-ms", "50",
            "--status-stale-ms", "1200", "--template-freshness-ms", "5000",
            "--outage-invalidate-ms", "1500", "--retry-initial-ms", "10",
            "--retry-max-ms", "80", "--reconciliation-interval-ms", "20",
            "--eligibility-retry-ms", "20", "--submission-owner-deadline-ms", "500",
        ]
        a += ["--nonce-epoch", "0"]  # R3 adaptation 1 (persistent floor)
        if first_sequence is not None:
            a += ["--nonce-first-sequence", str(first_sequence)]
        a += [
            "--persistence-enabled", "--persistence-database-path", str(self.db),
            "--persistence-wal-mode", "--persistence-synchronous-full",
            "--persistence-integrity-check-on-open",
            "--log-level", "info",
        ]
        return a + list(extra or [])

    def start(self, rpc_port, extra=None, first_sequence="176515", env_extra=None):
        env = os.environ.copy()
        if env_extra:
            env.update(env_extra)
        logf = open(self.log, "a")
        proc = harness_processes.spawn(self.args(rpc_port, extra, first_sequence),
                                       stdout=logf, stderr=logf, env=env)
        _children.append(proc)
        return proc

    def listening_count(self):
        return sum(1 for l in read_lines(self.log) if '"event":"listening"' in l)

    def listening_port(self):
        for line in reversed(read_lines(self.log)):
            if '"event":"listening"' in line:
                try:
                    return int(json.loads(line)["port"])
                except Exception:
                    pass
        return 0

    def wait_listening(self, before, timeout=8.0):
        return wait_for(lambda: self.listening_count() > before, timeout)

    def stop(self, proc, wait=5.0):
        if proc.poll() is None:
            proc.send_signal(signal.SIGTERM)
            try:
                proc.wait(timeout=wait)
            except subprocess.TimeoutExpired:
                os.killpg(os.getpgid(proc.pid), signal.SIGKILL)
                proc.wait(timeout=wait)

    def text(self):
        try:
            return self.log.read_text(errors="replace")
        except FileNotFoundError:
            return ""

    def scalar(self, sql):
        conn = sqlite3.connect(str(self.db))
        try:
            row = conn.execute(sql).fetchone()
            return row[0] if row else None
        finally:
            conn.close()

    def rows(self, sql):
        conn = sqlite3.connect(str(self.db))
        try:
            return conn.execute(sql).fetchall()
        finally:
            conn.close()

    def cleanup(self):
        shutil.rmtree(self.tmp, ignore_errors=True)


def kill_all_children():
    harness_processes.reap_all()
    for proc in _children:
        if proc.poll() is None:
            try:
                os.killpg(os.getpgid(proc.pid), signal.SIGKILL)
            except Exception:
                pass
            try:
                proc.wait(timeout=3)
            except Exception:
                pass


class Miner:
    def __init__(self, port, login="audit-miner.1"):
        self.sock = socket.create_connection(("127.0.0.1", port), timeout=3)
        self.sock.settimeout(2.0)
        self.stream = self.sock.makefile("rb")
        self.idx = 0
        self.sock.sendall(('{"jsonrpc":"2.0","id":"l1","method":"login","params":'
                           '{"login":"%s","pass":"x"}}\n' % login).encode())
        reply = json.loads(self.stream.readline())
        assert reply["result"] == "ok", reply

    def job(self, timeout=8.0):
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            self.idx += 1
            self.sock.sendall(('{"jsonrpc":"2.0","id":"j%d","method":"getjobtemplate",'
                               '"params":{}}\n' % self.idx).encode())
            line = self.stream.readline()
            if not line:
                return None
            reply = json.loads(line)
            if reply.get("method") == "getjobtemplate" and isinstance(
                    reply.get("result"), dict):
                return reply["result"]
            time.sleep(0.05)
        return None

    def submit_fixture(self, job):
        job_id = json.dumps(job["job_id"])
        self.sock.sendall((
            '{"jsonrpc":"2.0","id":"s1","method":"submit","params":{'
            '"height":%d,"job_id":%s,"edge_bits":29,"nonce":%d,"pow":[%s]}}\n'
            % (HEIGHT, job_id, fixture["nonce"], fixture["proof"])).encode())

    def close(self):
        try:
            self.sock.close()
        except Exception:
            pass


def nonce8_of(job):
    pre_pow = bytes.fromhex(job["pre_pow"])
    return int.from_bytes(pre_pow[-8:], "little")


def split_nonce8(n):
    return n >> 32, n & 0xffffffff
