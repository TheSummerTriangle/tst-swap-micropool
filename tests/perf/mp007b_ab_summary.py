#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# MP-007B A/B summary over accepted mp007a-server-bench JSON runs.
# usage: mp007b_ab_summary.py <results/ab dir>   (prints Markdown + JSON summary)
import glob, json, os, statistics, sys

d = sys.argv[1]
def load(section, v):
    out = []
    for p in sorted(glob.glob(os.path.join(d, f"{section}.{v}.*.accepted.json"))):
        out.append((os.path.basename(p), json.load(open(p))))
    return out

def mode_key(r):
    return ("shipped" if not r["raised_verification_windows"] else "raised",
            r["max_verifications_per_iteration"], r["in_flight_per_flooder"])

summary = {}
print("## Fairness section, per accepted run\n")
for v in ("A", "B"):
    for name, doc in load("fairness", v):
        rows = {}
        for r in doc["fairness"]:
            rows.setdefault(mode_key(r), {})[r["flooders"]] = r
        summary.setdefault(v, []).append(rows)
        print(f"### {v}: `{name}`\n")
        print("| mode (windows, vpi, in-flight) | K | verified/s | Jain | min/max per flooder | deferrals | probe p99 ms |")
        print("|---|---|---|---|---|---|---|")
        for mk in sorted(rows):
            for k in sorted(rows[mk]):
                r = rows[mk][k]
                p99 = r["probe_getjob_rtt"].get("p99_ns", 0) / 1e6
                print(f"| {mk[0]}, {mk[1]}, {mk[2]} | {k} | {r['verifications_per_s']:.0f} | {r['jain_index']:.4f} | "
                      f"{r['replies_min_per_flooder']}/{r['replies_max_per_flooder']} | {r['server_verification_deferred']} | {p99:.2f} |")
        print()

print("## Acceptance (raised windows, vpi=1, 32 in flight)\n")
print("| Variant | run | verified/s K=1 | K=48 | K48/K1 | Jain K=4 | K=16 | K=48 |")
print("|---|---|---|---|---|---|---|---|")
acc = {}
key = ("raised", 1, 32)
for v in ("A", "B"):
    for i, rows in enumerate(summary.get(v, []), 1):
        m = rows[key]
        ratio = m[48]["verifications_per_s"] / m[1]["verifications_per_s"]
        acc.setdefault(v, []).append({"k1": m[1]["verifications_per_s"], "k48": m[48]["verifications_per_s"],
                                      "ratio": ratio, "jain": {k: m[k]["jain_index"] for k in (4, 16, 48)}})
        print(f"| {v} | {i} | {m[1]['verifications_per_s']:.0f} | {m[48]['verifications_per_s']:.0f} | {ratio:.3f} | "
              f"{m[4]['jain_index']:.4f} | {m[16]['jain_index']:.4f} | {m[48]['jain_index']:.4f} |")
print()
for v, runs in acc.items():
    print(f"- {v}: K48/K1 median {statistics.median(r['ratio'] for r in runs):.3f}, "
          f"min {min(r['ratio'] for r in runs):.3f}; min Jain over K=4/16/48 and runs "
          f"{min(min(r['jain'].values()) for r in runs):.4f}")
print()
# Other sections: print headline numbers side by side.
for s in ("wire", "distribution", "scaling"):
    for v in ("A", "B"):
        for name, doc in load(s, v):
            print(f"### {s} {v} `{name}`\n\n```json\n{json.dumps(doc.get(s, doc), indent=None)[:3000]}\n```\n")
json.dump(acc, open(os.path.join(d, "acceptance-summary.json"), "w"), indent=1)
