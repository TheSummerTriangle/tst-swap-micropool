#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 TST Swap MicroPool contributors
"""Short native Windows packaging contract test: deterministic ZIP, verification and smoke."""
import json
import os
import subprocess
import sys
import tempfile
from pathlib import Path

sys.dont_write_bytecode = True
CHECKS = 0


def check(ok, why):
    global CHECKS
    CHECKS += 1
    if not ok:
        raise AssertionError(why)


def run(command, env):
    return subprocess.run([str(part) for part in command], capture_output=True,
                          text=True, encoding="utf-8", errors="replace",
                          env=env, timeout=180)


def main():
    if os.name != "nt":
        print("check_windows_packaging: NOT RUN (requires Windows)")
        return 0
    server, console, repo = Path(sys.argv[1]), Path(sys.argv[2]), Path(sys.argv[3]).resolve()
    commit = subprocess.run(["git", "-C", str(repo), "rev-parse", "HEAD"],
                            capture_output=True, text=True, check=True).stdout.strip()
    epoch = subprocess.run(["git", "-C", str(repo), "show", "-s", "--format=%ct", commit],
                           capture_output=True, text=True, check=True).stdout.strip()
    env = dict(os.environ)
    env["PYTHONDONTWRITEBYTECODE"] = "1"
    binaries_dir = server.parent
    with tempfile.TemporaryDirectory(prefix="mp010d-win-packaging-") as temporary:
        work = Path(temporary)
        outputs = []
        for label in ("a", "b"):
            out = work / label
            result = run([
                sys.executable, repo / "tools/package_release.py",
                "--repo", repo, "--skip-linux",
                "--windows-binaries-dir", binaries_dir,
                "--out", out, "--commit", commit,
                "--source-date-epoch", epoch, "--allow-dirty",
            ], env)
            check(result.returncode == 0,
                  "Windows package build failed: " + result.stderr[:500])
            outputs.append(out)
        zip_a = (outputs[0] / "tst-swap-micropool-win64.zip").read_bytes()
        zip_b = (outputs[1] / "tst-swap-micropool-win64.zip").read_bytes()
        check(zip_a == zip_b, "two Windows package builds produced different ZIP bytes")
        sums_a = (outputs[0] / "SHA256SUMS").read_text(encoding="utf-8")
        sums_b = (outputs[1] / "SHA256SUMS").read_text(encoding="utf-8")
        check(sums_a == sums_b, "two Windows package builds produced different SHA256SUMS")
        verify = run([
            sys.executable, repo / "tools/verify_release.py",
            "--dist", outputs[0], "--platform", "windows", "--smoke",
            "--expect-commit", commit,
        ], env)
        check(verify.returncode == 0,
              "Windows package verification failed: " + verify.stdout[:1000]
              + verify.stderr[:500])
        report = json.loads(verify.stdout)
        check(report.get("status") == "PASS", "Windows verification report not PASS")
        check(report.get("windows_package", {}).get("smoke") == "PASS",
              "Windows package smoke not PASS")
    print(f"check_windows_packaging: {CHECKS} checks passed")
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except Exception as exc:
        print(f"check_windows_packaging failed: {exc}", file=sys.stderr)
        raise SystemExit(1)
