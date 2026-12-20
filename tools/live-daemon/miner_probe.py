#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 TST Swap MicroPool contributors
"""MP-008B: passive miner-protocol probe. Logs in, sends no shares, and
records every job the server pushes for a fixed window. Loopback only.

  miner_probe.py <server-port> <seconds> [out.jsonl]

Prints one JSON summary: number of distinct jobs, pushes per second and the
distinct pre_pow values (job identity vs. content).
"""
import json
import pathlib
import socket
import sys
import time


def main():
    port, seconds = int(sys.argv[1]), float(sys.argv[2])
    out = pathlib.Path(sys.argv[3]) if len(sys.argv) > 3 else None
    client = socket.create_connection(("127.0.0.1", port), timeout=2)
    client.settimeout(0.5)
    client.sendall(b'{"jsonrpc":"2.0","id":"l1","method":"login","params":'
                   b'{"login":"mp008b-probe.1","pass":"x"}}\n'
                   b'{"jsonrpc":"2.0","id":"g1","method":"getjobtemplate","params":{}}\n')
    buf = b""
    records = []
    start = time.monotonic()
    ok = False
    while time.monotonic() - start < seconds:
        try:
            data = client.recv(65536)
        except socket.timeout:
            continue
        if not data:
            break
        buf += data
        while b"\n" in buf:
            line, buf = buf.split(b"\n", 1)
            if not line.strip():
                continue
            msg = json.loads(line)
            now = round(time.monotonic() - start, 3)
            wall = round(time.time(), 3)
            if msg.get("id") == "l1":
                ok = msg.get("result") == "ok"
            elif msg.get("method") == "getjobtemplate" and isinstance(msg.get("result"), dict):
                records.append({"t": now, "wall": wall, "pushed": msg.get("id") not in ("g1",),
                                "job": msg["result"]})
            elif msg.get("method") == "job" and isinstance(msg.get("params"), dict):
                records.append({"t": now, "wall": wall, "pushed": True, "job": msg["params"]})
    client.close()
    jobs = [r["job"] for r in records if isinstance(r.get("job"), dict)]
    pre_pows = {j.get("pre_pow") for j in jobs}
    if out:
        out.write_text("".join(json.dumps(r) + "\n" for r in records))
    print(json.dumps({"login_ok": ok, "seconds": seconds,
                      "job_messages": len(jobs),
                      "distinct_job_ids": len({str(j.get("job_id")) for j in jobs}),
                      "distinct_pre_pow": len(pre_pows),
                      "jobs_per_second": round(len(jobs) / seconds, 3)}))


if __name__ == "__main__":
    main()
