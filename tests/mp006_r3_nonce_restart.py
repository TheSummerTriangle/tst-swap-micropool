#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 TST Swap MicroPool contributors
"""MP-006-R3 / R3-A (AUD-P0-01): nonce8 is never reused across restarts.

Uses the DISTRIBUTION server and the default persistence path (no test
override exists there). Over six lifetimes of one database it collects the
nonce8 of every job issued and proves:
  * each lifetime issues work only from the epoch it durably reserved
    (process_lifetimes / nonce_epoch rows), strictly increasing;
  * no nonce8 value is ever issued twice; the exact encoding
    (epoch << 32 | sequence) is kept;
  * a configured --nonce-epoch below the reservation is superseded
    (logged), one above it is honored, and a later restart still advances;
  * two default volatile lifetimes (no persistence, no explicit epoch) draw
    epochs in the volatile namespace [2^31, 2^32-1).

Usage: mp006_r3_nonce_restart.py <mp-micropool-server> <tests/fixtures>
"""
import json
import pathlib
import shutil
import socket
import sqlite3
import sys
import tempfile
import time

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import harness_processes  # noqa: E402

SERVER = pathlib.Path(sys.argv[1])
FIXTURES = pathlib.Path(sys.argv[2]).resolve()
checks = 0


def check(ok, why):
    global checks
    checks += 1
    if not ok:
        raise AssertionError(why)


class Pool:
    def __init__(self):
        self.tmp = pathlib.Path(tempfile.mkdtemp(prefix="mp006r3_nonce_"))
        self.db = self.tmp / "micropool.db"
        self.log = self.tmp / "server.log"

    def text(self):
        try:
            return self.log.read_text(errors="replace")
        except FileNotFoundError:
            return ""

    def lifetime(self, extra, jobs=3, persistent=True):
        before_text = len(self.text())
        args = [str(SERVER), "--mock-mode", "--bind", "127.0.0.1", "--port", "0",
                "--fixture-dir", str(FIXTURES), "--log-level", "info"] + list(extra)
        if persistent:
            args += ["--persistence-enabled", "--persistence-database-path", str(self.db),
                     "--persistence-wal-mode", "--persistence-synchronous-full"]
        with open(self.log, "a") as logf:
            proc = harness_processes.spawn(args, stdout=logf, stderr=logf,
                                           env={"PATH": "/usr/bin:/bin"})
        port = 0
        deadline = time.monotonic() + 8
        while time.monotonic() < deadline and not port:
            for line in self.text()[before_text:].splitlines():
                if '"event":"listening"' in line and line.startswith("{"):
                    port = int(json.loads(line)["port"])
            time.sleep(0.02)
        check(port > 0, "listening:\n" + self.text()[-1500:])
        nonces = []
        for i in range(jobs):
            s = socket.create_connection(("127.0.0.1", port), timeout=3)
            f = s.makefile("rb")
            s.sendall(('{"jsonrpc":"2.0","id":"l","method":"login","params":'
                       '{"login":"r3-nonce-%d.1","pass":"x"}}\n' % i).encode())
            check(json.loads(f.readline()).get("result") == "ok", "login")
            s.sendall(b'{"jsonrpc":"2.0","id":"j","method":"getjobtemplate","params":{}}\n')
            job = None
            while job is None:
                reply = json.loads(f.readline())
                if reply.get("id") == "j":
                    job = reply.get("result")
            check(isinstance(job, dict) and "pre_pow" in job, "job issued")
            nonces.append(int.from_bytes(bytes.fromhex(job["pre_pow"])[-8:], "little"))
            s.close()
        harness_processes.reap(proc)
        return nonces, self.text()[before_text:]

    def scalar(self, sql):
        conn = sqlite3.connect(str(self.db))
        try:
            row = conn.execute(sql).fetchone()
            return row[0] if row else None
        finally:
            conn.close()

    def cleanup(self):
        shutil.rmtree(self.tmp, ignore_errors=True)


def main():
    pool = Pool()
    try:
        issued = []
        epochs = []
        plan = [
            [],                          # fresh database, default floor 1
            [],
            ["--nonce-epoch", "1"],      # below the reservation: superseded
            ["--nonce-epoch", "100"],    # above: honored
            [],                          # restart still advances past 100
            ["--nonce-epoch", "5"],      # superseded again
        ]
        for n, extra in enumerate(plan, 1):
            nonces, text = pool.lifetime(extra)
            epoch_set = {x >> 32 for x in nonces}
            check(len(epoch_set) == 1, f"lifetime {n}: one epoch per lifetime")
            epoch = epoch_set.pop()
            db_epoch = pool.scalar("SELECT epoch FROM nonce_epoch WHERE key='current'")
            check(epoch == db_epoch, f"lifetime {n}: issued epoch {epoch} == durable reservation {db_epoch}")
            check(pool.scalar(f"SELECT COUNT(*) FROM process_lifetimes WHERE nonce_epoch={epoch}") == 1,
                  f"lifetime {n}: reservation recorded in process_lifetimes")
            if epochs:
                check(epoch > epochs[-1], f"lifetime {n}: epoch {epoch} > previous {epochs[-1]}")
            seqs = [x & 0xffffffff for x in nonces]
            check(seqs == sorted(seqs) and len(set(seqs)) == len(seqs) and min(seqs) >= 1,
                  f"lifetime {n}: sequences increasing from >= 1")
            if extra and int(extra[1]) <= (epochs[-1] if epochs else 0):
                check("nonce_epoch_configuration_superseded" in text,
                      f"lifetime {n}: superseded configured floor logged")
            epochs.append(epoch)
            issued.extend(nonces)
        print("persistent epochs:", epochs)
        check(epochs[0] == 1, "fresh database starts at the default floor 1")
        check(epochs[3] == 100 and epochs[4] == 101 and epochs[5] == 102,
              "explicit higher floor honored; later restarts advance; lower floor superseded")
        check(len(set(issued)) == len(issued), "no nonce8 value issued twice across lifetimes")
        check(pool.scalar("SELECT COUNT(*) FROM process_lifetimes") == len(plan),
              "one durable lifetime row per process lifetime")

        volatile = []
        for _ in range(2):
            # No persistence, no explicit epoch: the default volatile epoch.
            nonces, _ = pool.lifetime([], jobs=1, persistent=False)
            volatile.append(nonces[0] >> 32)
        print("volatile (no persistence) epochs:", volatile)
        check(all(2**31 <= e < 2**32 - 1 for e in volatile),
              "volatile lifetimes draw from the volatile namespace")
        check(volatile[0] != volatile[1], "consecutive volatile lifetimes use different epochs")
        check(not set(volatile) & set(epochs), "volatile epochs never collide with persistent ones")
    finally:
        harness_processes.reap_all()
        pool.cleanup()
    print(f"mp006-r3-nonce-restart: {checks} checks passed")
    return 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except AssertionError as e:
        print("FAIL:", e)
        sys.exit(1)
    finally:
        harness_processes.reap_all()
