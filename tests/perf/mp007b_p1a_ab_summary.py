#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# MP-007B P1-A A/B summary over accepted runs (author: claude/mp-007b-p1a).
# Sections: distribution (mp007a-server-bench), idle (mp007a_idle.py), scaling,
# wire, fairness (regression check) and stop (SIGTERM -> exit probe).
# usage: mp007b_p1a_ab_summary.py <results/ab dir>   (prints Markdown)
import glob
import json
import os
import statistics
import sys

d = sys.argv[1]


def load(section, v):
    return [(os.path.basename(p), json.load(open(p)))
            for p in sorted(glob.glob(os.path.join(d, f"{section}.{v}.*.accepted.json")))]


ms = lambda ns: ns / 1e6

print("## Publication -> last subscribed client push (distribution)\n")
print("| clients | variant | run | p50 ms | p95 ms | p99 ms | max ms | target p99 < 1 ms |")
print("|---|---|---|---|---|---|---|---|")
worst = {}
for v in ("A", "B"):
    for name, doc in load("distribution", v):
        for r in doc["job_distribution"]:
            n = r["subscribed_clients"]
            s = r["publish_to_last_push"]
            worst.setdefault((v, n), []).append(ms(s["p99_ns"]))
            met = "—" if n > 32 else ("met" if ms(s["p99_ns"]) < 1.0 else "NOT met")
            print(f"| {n} | {v} | {name.split('.')[2]} | {ms(s['p50_ns']):.3f} | {ms(s['p95_ns']):.3f} | "
                  f"{ms(s['p99_ns']):.3f} | {ms(s['max_ns']):.3f} | {met} |")
print("\n| clients | A p99 ms (runs) | B p99 ms (runs) | B worst p99 < 1 ms |")
print("|---|---|---|---|")
for n in sorted({k[1] for k in worst}):
    a = worst.get(("A", n), [])
    b = worst.get(("B", n), [])
    flag = "—" if n > 32 else ("**met**" if b and max(b) < 1.0 else "NOT met")
    print(f"| {n} | {', '.join(f'{x:.3f}' for x in a)} | {', '.join(f'{x:.3f}' for x in b)} | {flag} |")

print("\n## Executable idle (mp007a_idle.py, 20 s window, all threads)\n")
print("| config | variant | run | wakeups/s | CPU % one core | owner-thread wakeups/s | target < 5/s (fixture) |")
print("|---|---|---|---|---|---|---|")
for v in ("A", "B"):
    for name, doc in load("idle", v):
        for r in doc["results"]:
            # per_thread[0] is the main thread, which runs the owner loop
            # (workers are created later and listed after it).
            owner = r["per_thread"][0]["wakeups_per_s"] if r["per_thread"] else 0
            fixture = r["config"].startswith("fixture")
            met = ("met" if r["wakeups_per_s"] < 5 else "NOT met") if fixture else "—"
            print(f"| {r['config']} | {v} | {name.split('.')[2]} | {r['wakeups_per_s']:.2f} | "
                  f"{r['cpu_percent_one_core']:.4f} | {owner:.2f} | {met} |")

print("\n## In-process idle sessions (scaling)\n")
print("| sessions | variant | owner wakeups/s | owner CPU % | probe RTT p50 ms | p99 ms |")
print("|---|---|---|---|---|---|")
for v in ("A", "B"):
    for name, doc in load("scaling", v):
        for r in doc["connection_scaling"]:
            p = r["probe_getjob_rtt"]
            print(f"| {r['idle_sessions']} | {v} | {r['idle_owner_wakeups_per_s']:.2f} | "
                  f"{r['idle_owner_cpu_percent_one_core']:.3f} | {ms(p['p50_ns']):.3f} | {ms(p['p99_ns']):.3f} |")

print("\n## Wire RTT (regression check)\n")
print("| variant | invalid-nonce p50 ms | p99 ms | accepted historical p50 ms | p99 ms |")
print("|---|---|---|---|---|")
for v in ("A", "B"):
    for name, doc in load("wire", v):
        w = doc["wire_submit"]
        i, a = w["invalid_nonce_rtt"], w["accepted_historical_rtt"]
        print(f"| {v} | {ms(i['p50_ns']):.3f} | {ms(i['p99_ns']):.3f} | {ms(a['p50_ns']):.3f} | {ms(a['p99_ns']):.3f} |")

print("\n## Fairness (regression check vs MP-007B; raised windows, vpi=1, 32 in flight)\n")
print("| variant | K | verified/s | Jain |")
print("|---|---|---|---|")
for v in ("A", "B"):
    for name, doc in load("fairness", v):
        for r in doc["fairness"]:
            if (r["raised_verification_windows"] and r["max_verifications_per_iteration"] == 1
                    and r["in_flight_per_flooder"] == 32):
                print(f"| {v} | {r['flooders']} | {r['verifications_per_s']:.0f} | {r['jain_index']:.4f} |")

print("\n## SIGTERM -> exit (production executable, 10 runs per config)\n")
print("| config | variant | p50 ms | max ms | exit codes |")
print("|---|---|---|---|---|")
for v in ("A", "B"):
    for name, doc in load("stop", v):
        for r in doc["results"]:
            print(f"| {r['config']} | {v} | {r['p50_ms']:.2f} | {r['max_ms']:.2f} | {r['exit_codes']} |")
