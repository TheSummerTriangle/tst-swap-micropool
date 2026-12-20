#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 TST Swap MicroPool contributors
"""Short MP-010C packaging contract test: deterministic outputs, layout and package smoke."""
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
    return subprocess.run([str(part) for part in command], capture_output=True, text=True,
                          env=env, timeout=120)


def main():
    server, console, repo = Path(sys.argv[1]), Path(sys.argv[2]), Path(sys.argv[3]).resolve()
    commit = subprocess.run(["git", "-C", str(repo), "rev-parse", "HEAD"],
                            capture_output=True, text=True, check=True).stdout.strip()
    epoch = subprocess.run(["git", "-C", str(repo), "show", "-s", "--format=%ct", commit],
                           capture_output=True, text=True, check=True).stdout.strip()
    env = dict(os.environ)
    env["PYTHONDONTWRITEBYTECODE"] = "1"
    with tempfile.TemporaryDirectory(prefix="mp010c-packaging-") as temporary:
        work = Path(temporary)
        outputs = []
        for label in ("a", "b"):
            out = work / label
            result = run([
                sys.executable, repo / "tools/package_release.py",
                "--repo", repo,
                "--server-bin", server,
                "--console-bin", console,
                "--out", out,
                "--commit", commit,
                "--source-date-epoch", epoch,
                "--allow-dirty",
            ], env)
            check(result.returncode == 0, "package_release failed: " + result.stderr[:500])
            outputs.append(out)
        sums_a = (outputs[0] / "SHA256SUMS").read_text(encoding="utf-8")
        sums_b = (outputs[1] / "SHA256SUMS").read_text(encoding="utf-8")
        check(sums_a == sums_b, "two package builds produced different SHA256SUMS")
        check((outputs[0] / "tst-swap-micropool-linux-x86_64.tar.zst").is_file(),
              "Linux package archive missing")
        check((outputs[0] / "tst-swap-micropool-corresponding-source.tar.zst").is_file(),
              "corresponding source archive missing")
        verify = run([
            sys.executable, repo / "tools/verify_release.py",
            "--dist", outputs[0],
            "--platform", "linux",
            "--smoke",
            "--expect-commit", commit,
        ], env)
        check(verify.returncode == 0, "Linux package verification failed: " + verify.stdout[:1000] + verify.stderr[:500])
        report = json.loads(verify.stdout)
        check(report.get("status") == "PASS", "verification report not PASS")
        check(report["linux_package"]["smoke"] == "PASS", "Linux package smoke not PASS")
        check(report.get("comparison") is None, "unexpected comparison block")
        compare = run([
            sys.executable, repo / "tools/verify_release.py",
            "--dist", outputs[0],
            "--platform", "linux",
            "--compare-with", outputs[1],
        ], env)
        check(compare.returncode == 0, "clean-room compare failed: " + compare.stdout[:1000])
        compare_report = json.loads(compare.stdout)
        check(compare_report.get("comparison", {}).get("status") == "IDENTICAL",
              "clean-room package compare not IDENTICAL")

        windows_dir = work / "windows-standin"
        windows_dir.mkdir()
        (windows_dir / "mp-micropool-server.exe").write_bytes(b"TEST ONLY WINDOWS LAYOUT STAND-IN\n")
        (windows_dir / "mp-micropool-console.exe").write_bytes(b"TEST ONLY WINDOWS LAYOUT STAND-IN\n")
        win_out = work / "windows-dist"
        result = run([
            sys.executable, repo / "tools/package_release.py",
            "--repo", repo,
            "--skip-linux",
            "--windows-binaries-dir", windows_dir,
            "--out", win_out,
            "--commit", commit,
            "--source-date-epoch", epoch,
            "--allow-dirty",
        ], env)
        check(result.returncode == 0, "Windows packaging recipe failed: " + result.stderr[:500])
        check((win_out / "tst-swap-micropool-win64.zip").is_file(),
              "Windows package layout archive missing")
        verify_win = run([
            sys.executable, repo / "tools/verify_release.py",
            "--dist", win_out,
            "--platform", "windows",
            "--expect-commit", commit,
        ], env)
        check(verify_win.returncode == 0,
              "Windows package layout integrity failed: " + verify_win.stdout[:1000])
    print(f"check_packaging: {CHECKS} checks passed")


if __name__ == "__main__":
    try:
        main()
    except Exception as exc:
        print(f"check_packaging failed: {exc}", file=sys.stderr)
        raise SystemExit(1)
