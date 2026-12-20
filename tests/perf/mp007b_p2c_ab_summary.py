#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# MP-007B P2-C summary over paired result directories.
# usage: mp007b_p2c_ab_summary.py <work-results-dir>   (prints Markdown)
import glob
import json
import os
import sys

root = sys.argv[1]
us = lambda ns: ns / 1e3
ms = lambda ns: ns / 1e6


def load(pattern):
    return [(os.path.basename(p), json.load(open(p)))
            for p in sorted(glob.glob(pattern))]


def dist_section(title, pattern, target=False):
    print(f"\n## {title}\n")
    print("| clients | variant | run | p50 ms | p95 ms | p99 ms | max ms | server queue avg us | target p99 < 1 ms |")
    print("|---|---|---|---|---|---|---|---|---|")
    for name, doc in load(pattern):
        run = name.split(".")[2]
        variant = name.split(".")[1]
        for row in doc["job_distribution"]:
            n = row["subscribed_clients"]
            if n not in (1, 8, 32):
                continue
            s = row["publish_to_last_push"]
            q = row["server_publish_to_job_queue"]
            status = ("met" if ms(s["p99_ns"]) < 1.0 else "NOT met") if target else "—"
            print(f"| {n} | {variant} | {run} | {ms(s['p50_ns']):.3f} | {ms(s['p95_ns']):.3f} | "
                  f"{ms(s['p99_ns']):.3f} | {ms(s['max_ns']):.3f} | "
                  f"{us(q['avg_ns']):.1f} | {status} |")


dist_section("Quiet-state paired distribution (primary, no frequency warmers)",
             os.path.join(root, "ab", "distribution.*.accepted.json"), target=True)
dist_section("CPU-frequency diagnostic paired distribution (supplementary)",
             os.path.join(root, "warm", "distribution.*.*.json"), target=True)

print("\n## Paired micro benchmark (per session, p50 / p99 ns)\n")
print("| variant | run | job construction p50 | p99 | JSON encode (template_ref) p50 | p99 | JSON encode (no template_ref) p50 | p99 |")
print("|---|---|---|---|---|---|---|---|")
for name, doc in load(os.path.join(root, "micro", "micro.*.*.json")):
    parts = name.split(".")
    variant, run = parts[1], parts[2]
    c = doc["per_session_job_construction"]
    s = doc["json_encoding_job_template_ref"]
    f = doc["json_encoding_no_template_ref"]
    print(f"| {variant} | {run} | {c['p50_ns']} | {c['p99_ns']} | "
          f"{s['p50_ns']} | {s['p99_ns']} | {f['p50_ns']} | {f['p99_ns']} |")

print("\n## Phase breakdown (us; p50 / p99)\n")
print("| variant | run | clients | publish->last queued | per-session construction | encode+queue | queued->send begin | socket write completion | client observation | publish->last observed |")
print("|---|---|---|---|---|---|---|---|---|---|")
for name, doc in load(os.path.join(root, "phases", "phases.*.*.json")):
    parts = name.split(".")
    variant, run = parts[1], parts[2]
    for row in doc["runs"]:
        n = row["clients"]
        cols = [
            ("publish_to_last_queued", "publish_to_last_queued"),
            ("per_session_job_construction", "per_session_job_construction"),
            ("json_encode_and_queue", "json_encode_and_queue"),
            ("queued_to_send_begin", "queued_to_send_begin"),
            ("socket_write_completion", "socket_write_completion"),
            ("client_observation_from_send_begin", "client_observation_from_send_begin"),
            ("publish_to_last_observed", "publish_to_last_observed"),
        ]
        vals = []
        for _, key in cols:
            v = row[key]
            vals.append(f"{us(v['p50_ns']):.1f} / {us(v['p99_ns']):.1f}")
        print(f"| {variant} | {run} | {n} | " + " | ".join(vals) + " |")
