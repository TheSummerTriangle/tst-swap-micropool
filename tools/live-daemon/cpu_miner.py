#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 TST Swap MicroPool contributors
"""MP-008C: minimal CPU Stratum-style miner for the isolated test chain.

This is TEST SCAFFOLDING, not a product miner. It speaks the legacy MicroPool
wire contract (docs/PROTOCOL.md) over loopback TCP and solves genuine
Cuckaroo29S graphs with the TST CPU-RP research solver, loaded through ctypes
from a library built from the sources pinned in
docs/receipts/mp-008b/solver-sources.sha256 (research code, not part of this
repository). It never touches the daemon: it talks only to a MicroPool server
on 127.0.0.1 and refuses default service ports.

  cpu_miner.py --port P --solver libxwp_solver.so --out DIR [options]

Per run it appends JSON lines to DIR/events.jsonl (every job, graph, submit and
reply, with monotonic timestamps) and prints one JSON summary on exit.

Optional probes (--probe) replay a proof the pool already accepted, to exercise
the negative paths on real proofs: duplicate, corrupted edges, wrong nonce,
wrong job id, wrong height, edge_bits, unsorted and all-zero proofs. A genuine
below-target ("low diff") reply needs a proof solved for a job issued at a high
fixed difficulty: run with --worker NAME.<large> --stop-after-proofs 1.
"""
import argparse
import ctypes
import json
import pathlib
import socket
import sys
import threading
import time

DEFAULT_PORTS = {14650, 14651, 19949, 19950, 19951, 29949, 29950, 29952, 38650, 39949, 39950}


class Recorder:
    def __init__(self, path):
        self.fh = open(path, "a", buffering=1)
        self.lock = threading.Lock()
        self.t0 = time.monotonic()

    def emit(self, event, **fields):
        rec = {"t": round(time.monotonic() - self.t0, 4), "wall": round(time.time(), 3), "event": event}
        rec.update(fields)
        with self.lock:
            self.fh.write(json.dumps(rec) + "\n")


class Solver:
    def __init__(self, path, threads):
        lib = ctypes.CDLL(path)
        lib.xwp_solver_create.restype = ctypes.c_void_p
        lib.xwp_solver_create.argtypes = [ctypes.c_uint32, ctypes.c_uint32]
        lib.xwp_solver_set_headernonce.argtypes = [ctypes.c_void_p, ctypes.c_char_p, ctypes.c_size_t, ctypes.c_uint32]
        lib.xwp_solver_solve.argtypes = [ctypes.c_void_p]
        lib.xwp_solver_abort.argtypes = [ctypes.c_void_p]
        lib.xwp_solver_get_proof.argtypes = [ctypes.c_void_p, ctypes.c_int, ctypes.POINTER(ctypes.c_uint32)]
        lib.xwp_solver_shared_bytes.restype = ctypes.c_uint64
        lib.xwp_solver_shared_bytes.argtypes = [ctypes.c_void_p]
        lib.xwp_solver_variant.restype = ctypes.c_char_p
        self.lib = lib
        self.ctx = lib.xwp_solver_create(threads, 0)
        self.threads = threads
        self.variant = lib.xwp_solver_variant().decode()
        self.shared_bytes = lib.xwp_solver_shared_bytes(self.ctx)

    def solve(self, header, nonce):
        self.lib.xwp_solver_set_headernonce(self.ctx, header, len(header), nonce)
        count = self.lib.xwp_solver_solve(self.ctx)
        proofs = []
        for index in range(max(count, 0)):
            edges = (ctypes.c_uint32 * 32)()
            if self.lib.xwp_solver_get_proof(self.ctx, index, edges) == 0:
                proofs.append([int(e) for e in edges])
        return proofs


class Session:
    """One TCP connection: reader thread, request/response correlation."""

    def __init__(self, port, login, rec, tag):
        self.port, self.login, self.rec, self.tag = port, login, rec, tag
        self.sock = socket.create_connection(("127.0.0.1", port), timeout=5)
        self.sock.settimeout(1.0)
        self.send_lock = threading.Lock()
        self.cv = threading.Condition()
        self.job = None            # latest job dict
        self.jobs_seen = 0
        self.pending = {}          # id -> (send_ns, kind, meta)
        self.replies = {}          # id -> reply message
        self.closed = False
        self.login_ok = None
        self.seq = 0
        self.reader = threading.Thread(target=self._read, daemon=True)
        self.reader.start()

    def _next_id(self, prefix):
        with self.cv:
            self.seq += 1
            return "%s%d" % (prefix, self.seq)

    def send(self, obj, kind="req", meta=None):
        line = (json.dumps(obj, separators=(",", ":")) + "\n").encode()
        with self.send_lock:
            if "id" in obj:
                self.pending[obj["id"]] = (time.monotonic_ns(), kind, meta)
            self.sock.sendall(line)

    def do_login(self):
        self.send({"jsonrpc": "2.0", "id": "login", "method": "login",
                   "params": {"login": self.login, "pass": "x", "agent": "mp008c-cpu-miner/1"}}, "login")
        self.send({"jsonrpc": "2.0", "id": "job0", "method": "getjobtemplate", "params": {}}, "job")

    def submit(self, job, nonce, edges, kind="share", edge_bits=29, height=None, job_id=None):
        rid = self._next_id("s")
        params = {"height": job["height"] if height is None else height,
                  "job_id": job["job_id"] if job_id is None else job_id,
                  "edge_bits": edge_bits, "nonce": nonce, "pow": edges}
        self.send({"jsonrpc": "2.0", "id": rid, "method": "submit", "params": params}, kind,
                  {"job_id": params["job_id"], "height": params["height"], "nonce": nonce})
        return rid

    def wait_reply(self, rid, timeout=10.0):
        end = time.monotonic() + timeout
        with self.cv:
            while rid not in self.replies and not self.closed:
                left = end - time.monotonic()
                if left <= 0:
                    return None
                self.cv.wait(left)
            return self.replies.get(rid)

    def _read(self):
        buf = b""
        while not self.closed:
            try:
                data = self.sock.recv(65536)
            except socket.timeout:
                continue
            except OSError:
                break
            if not data:
                break
            recv_ns = time.monotonic_ns()
            buf += data
            while b"\n" in buf:
                line, buf = buf.split(b"\n", 1)
                if not line.strip():
                    continue
                try:
                    msg = json.loads(line)
                except ValueError:
                    self.rec.emit("bad_json", tag=self.tag, raw=line[:200].decode("latin1"))
                    continue
                self._on_message(msg, recv_ns)
        with self.cv:
            self.closed = True
            self.cv.notify_all()
        self.rec.emit("disconnected", tag=self.tag)

    def _on_message(self, msg, recv_ns):
        rid = msg.get("id")
        job = None
        if msg.get("method") == "getjobtemplate" and isinstance(msg.get("result"), dict):
            job = msg["result"]
        elif msg.get("method") == "job" and isinstance(msg.get("params"), dict):
            job = msg["params"]
        if job is not None:
            self.rec.emit("job", tag=self.tag, pushed=rid == "Stratum", job_id=job.get("job_id"),
                          height=job.get("height"), difficulty=job.get("difficulty"),
                          pre_pow_len=len(job.get("pre_pow", "")) // 2, pre_pow=job.get("pre_pow"))
            with self.cv:
                self.job = job
                self.jobs_seen += 1
                self.cv.notify_all()
        if rid == "login":
            self.login_ok = msg.get("result") == "ok"
            self.rec.emit("login", tag=self.tag, ok=self.login_ok, error=msg.get("error"))
        sent = self.pending.pop(rid, None) if rid is not None else None
        if sent is None and job is None and rid != "login":
            self.rec.emit("unmatched", tag=self.tag, message=msg)
        if sent is not None and sent[1] in ("share", "probe"):
            rtt_ms = (recv_ns - sent[0]) / 1e6
            self.rec.emit("reply", tag=self.tag, id=rid, kind=sent[1], rtt_ms=round(rtt_ms, 3),
                          result=msg.get("result"), error=msg.get("error"), meta=sent[2])
        if sent is not None:
            with self.cv:
                self.replies[rid] = {"msg": msg, "rtt_ms": (recv_ns - sent[0]) / 1e6}
                self.cv.notify_all()

    def close(self):
        self.closed = True
        try:
            self.sock.shutdown(socket.SHUT_RDWR)
        except OSError:
            pass
        self.sock.close()


def classify(reply):
    if reply is None:
        return "timeout"
    msg = reply["msg"]
    if msg.get("error"):
        return "error:%s:%s" % (msg["error"].get("code"), msg["error"].get("message"))
    return str(msg.get("result"))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", type=int, required=True)
    ap.add_argument("--solver", required=True)
    ap.add_argument("--out", required=True)
    ap.add_argument("--worker", default="mp008c-cpu.1")
    ap.add_argument("--threads", type=int, default=6)
    ap.add_argument("--duration", type=float, default=600.0, help="stop after this many seconds")
    ap.add_argument("--max-graphs", type=int, default=0)
    ap.add_argument("--max-shares", type=int, default=0, help="stop after N accepted shares")
    ap.add_argument("--probe", action="store_true", help="replay the first accepted proof through negative probes")
    ap.add_argument("--stop-after-proofs", type=int, default=0,
                    help="stop after N cycles found (use with a large --worker difficulty suffix to get real low-diff replies)")
    ap.add_argument("--reconnect-after-shares", type=int, default=0,
                    help="drop the TCP connection after N accepted shares and reconnect")
    ap.add_argument("--port-file", help="re-read the pool port from this file (a number, or the pool's "
                    "'listening' JSON line) on every (re)connect; lets a pool restart on a new ephemeral port be followed")
    ap.add_argument("--ready-file", help="touch this file once the solver is initialised and logged in")
    args = ap.parse_args()
    if args.port in DEFAULT_PORTS:
        sys.exit("refusing default service port")

    out = pathlib.Path(args.out)
    out.mkdir(parents=True, exist_ok=True)
    rec = Recorder(out / "events.jsonl")
    solver = Solver(args.solver, args.threads)
    rec.emit("start", variant=solver.variant, threads=args.threads, shared_bytes=solver.shared_bytes,
             worker=args.worker, port=args.port)

    def current_port():
        if not args.port_file:
            return args.port
        text = pathlib.Path(args.port_file).read_text().strip()
        try:
            return int(json.loads(text.splitlines()[0])["port"])
        except (ValueError, KeyError, TypeError):
            return int(text)

    def connect():
        deadline = time.monotonic() + 120
        while True:
            try:
                port = current_port()
                if port in DEFAULT_PORTS:
                    sys.exit("refusing default service port")
                s = Session(port, args.worker, rec, "main")
                break
            except OSError as exc:
                if time.monotonic() > deadline:
                    raise
                rec.emit("connect_retry", error=str(exc))
                time.sleep(1.0)
        s.do_login()
        end = time.monotonic() + 15
        with s.cv:
            while s.job is None and not s.closed and time.monotonic() < end:
                s.cv.wait(0.5)
        if not s.login_ok or s.job is None:
            sys.exit("login/job failed: login_ok=%r job=%r" % (s.login_ok, s.job))
        return s

    session = connect()
    stats = {"graphs": 0, "solve_s": 0.0, "proofs": 0, "accepted": 0, "stale": 0, "rejected": 0,
             "timeouts": 0, "reconnects": 0, "jobs_seen_total": 0, "rtt_ms": [], "probes": {}}
    first_accepted = None
    started = time.monotonic()
    if args.ready_file:
        pathlib.Path(args.ready_file).touch()

    nonce_by_job = {}
    low_session = None
    while True:
        elapsed = time.monotonic() - started
        if elapsed >= args.duration or (args.max_graphs and stats["graphs"] >= args.max_graphs) or \
                (args.max_shares and stats["accepted"] >= args.max_shares) or \
                (args.stop_after_proofs and stats["proofs"] >= args.stop_after_proofs):
            break
        if session.closed:
            rec.emit("reconnecting")
            stats["jobs_seen_total"] += session.jobs_seen
            session = connect()
            stats["reconnects"] += 1
        with session.cv:
            job = session.job
        jid = str(job["job_id"])
        nonce = nonce_by_job.get(jid, 0) + 1
        nonce_by_job[jid] = nonce
        header = bytes.fromhex(job["pre_pow"])
        t0 = time.monotonic()
        proofs = solver.solve(header, nonce)
        solve_s = time.monotonic() - t0
        stats["graphs"] += 1
        stats["solve_s"] += solve_s
        rec.emit("graph", job_id=jid, nonce=nonce, solve_s=round(solve_s, 4), cycles=len(proofs))
        for edges in proofs:
            stats["proofs"] += 1
            try:
                rid = session.submit(job, nonce, edges)
            except OSError as exc:
                stats["lost_in_flight"] = stats.get("lost_in_flight", 0) + 1
                rec.emit("submit_failed", job_id=jid, nonce=nonce, error=str(exc), edges=edges)
                continue
            reply = session.wait_reply(rid)
            verdict = classify(reply)
            if reply is None:
                stats["timeouts"] += 1
            else:
                stats["rtt_ms"].append(reply["rtt_ms"])
            if verdict == "ok":
                stats["accepted"] += 1
            elif verdict == "stale":
                stats["stale"] += 1
            else:
                stats["rejected"] += 1
            rec.emit("share_result", job_id=jid, nonce=nonce, verdict=verdict, edges=edges)
            if verdict == "ok" and first_accepted is None:
                first_accepted = (dict(job), nonce, edges)
                if args.probe:
                    run_probes(args, rec, session, first_accepted, stats)
            if verdict == "ok" and args.reconnect_after_shares and \
                    stats["accepted"] % args.reconnect_after_shares == 0:
                rec.emit("forced_disconnect", accepted=stats["accepted"])
                old_job = dict(job)
                session.close()
                stats["jobs_seen_total"] += session.jobs_seen
                session = connect()
                stats["reconnects"] += 1
                # Replay the last accepted proof against the OLD session's job id.
                rid = session.submit(old_job, nonce, edges, kind="probe")
                reply = session.wait_reply(rid)
                stats["probes"]["old_session_job_after_reconnect"] = classify(reply)
                break
    stats["jobs_seen_total"] += session.jobs_seen
    wall = time.monotonic() - started
    rtts = sorted(stats.pop("rtt_ms"))

    def pct(p):
        return round(rtts[min(len(rtts) - 1, int(p * len(rtts)))], 3) if rtts else None

    summary = {"wall_s": round(wall, 1), "graphs": stats["graphs"],
               "graphs_per_s": round(stats["graphs"] / wall, 4) if wall else None,
               "mean_solve_s": round(stats["solve_s"] / stats["graphs"], 3) if stats["graphs"] else None,
               "proofs": stats["proofs"], "accepted": stats["accepted"], "stale": stats["stale"],
               "rejected": stats["rejected"], "timeouts": stats["timeouts"],
               "reconnects": stats["reconnects"], "lost_in_flight": stats.get("lost_in_flight", 0), "jobs_seen_total": stats["jobs_seen_total"],
               "share_rtt_ms": {"n": len(rtts), "min": rtts[0] if rtts else None, "p50": pct(0.5),
                                "p95": pct(0.95), "max": rtts[-1] if rtts else None},
               "probes": stats["probes"], "threads": args.threads, "solver_variant": solver.variant}
    rec.emit("summary", **summary)
    (out / "summary.json").write_text(json.dumps(summary, indent=2) + "\n")
    print(json.dumps(summary))
    session.close()


def run_probes(args, rec, session, accepted, stats):
    job, nonce, edges = accepted
    probes = stats["probes"]

    def probe(name, rid, timeout=3.0):
        reply = session.wait_reply(rid, timeout)
        probes[name] = classify(reply)
        probes[name + "_rtt_ms"] = round(reply["rtt_ms"], 3) if reply else None
        rec.emit("probe", name=name, verdict=probes[name])

    probe("duplicate", session.submit(job, nonce, edges, kind="probe"))
    bad = list(edges)
    bad[5] = (bad[5] + 1) % (1 << 29)
    probe("corrupted_edge", session.submit(job, nonce, bad, kind="probe"))
    probe("wrong_nonce", session.submit(job, nonce + 1, edges, kind="probe"))
    probe("wrong_job_id", session.submit(job, nonce, edges, kind="probe", job_id="999999999"))
    probe("wrong_height", session.submit(job, nonce, edges, kind="probe", height=int(job["height"]) + 1))
    probe("unsorted", session.submit(job, nonce, list(reversed(edges)), kind="probe"))
    probe("zero_proof", session.submit(job, nonce, [0] * 32, kind="probe"))
    # Last: a request with an unsupported edge_bits may be answered without
    # the request id (generic error), which shows up as an "unmatched" event.
    probe("edge_bits_30", session.submit(job, nonce, edges, kind="probe", edge_bits=30), timeout=2.0)


if __name__ == "__main__":
    main()
