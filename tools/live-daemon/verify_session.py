#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 TST Swap MicroPool contributors
"""MP-008C: re-verify every proof a miner session submitted with the unmodified
official-source oracle (mp-oracle-verify) and compare with the pool's verdict.

  verify_session.py <events.jsonl> <mp-oracle-verify> [difficulty]

Prints one JSON object: per-share oracle result, plus agreement counts. A pool
"ok" must correspond to oracle rc 0 and difficulty met; a pool rejection of a
valid cycle only because of share difficulty ("low diff") must correspond to
oracle rc 0 and difficulty not met.
"""
import json
import subprocess
import sys

events = [json.loads(line) for line in open(sys.argv[1])]
oracle_bin = sys.argv[2]
difficulty = sys.argv[3] if len(sys.argv) > 3 else "1"
# Job ids restart at 1 after a pool restart, so resolve each share against the
# job as it was when the share was sent (events are in time order).
jobs = {}
rows = []
pre_pows = []
for e in events:
    if e["event"] == "job":
        jobs[str(e["job_id"])] = e["pre_pow"]
    elif e["event"] == "share_result":
        rows.append(e)
        pre_pows.append(jobs[str(e["job_id"])])
stdin = "".join("%s %d %s\n" % (pp, r["nonce"], " ".join(map(str, r["edges"])))
                for pp, r in zip(pre_pows, rows))
out = subprocess.run([oracle_bin, difficulty], input=stdin, capture_output=True, text=True, check=True)
results = []
agree = disagree = 0
for r, line in zip(rows, out.stdout.splitlines()):
    rc, digest, meets = line.split()
    ok_oracle = rc == "0" and meets == "1"
    pool_ok = r["verdict"] == "ok"
    pool_lowdiff = r["verdict"].startswith("error:-32501")
    consistent = (pool_ok and ok_oracle) or (pool_lowdiff and rc == "0" and meets == "0")
    # stale/other verdicts are reported but not scored against the oracle
    scored = pool_ok or pool_lowdiff
    if scored:
        agree += consistent
        disagree += not consistent
    results.append({"job_id": r["job_id"], "nonce": r["nonce"], "pool_verdict": r["verdict"],
                    "oracle_rc": int(rc), "oracle_digest": digest, "oracle_meets_difficulty": meets == "1",
                    "scored": scored, "consistent": consistent if scored else None})
print(json.dumps({"proofs": len(results), "scored": agree + disagree, "agree": agree,
                  "disagree": disagree, "results": results}, indent=1))
sys.exit(1 if disagree else 0)
