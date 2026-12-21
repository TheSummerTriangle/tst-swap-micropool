#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 TST Swap MicroPool contributors
"""Verify TST Swap MicroPool Early Access package integrity and smoke tests."""
import argparse
import json
import os
import re
import signal
import subprocess
import sys
import tempfile
import time
import traceback
from pathlib import Path

sys.dont_write_bytecode = True
HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import package_release as pr  # noqa: E402
from windows_conpty import ConPtyProcess  # noqa: E402

CHECKS = 0


def check(ok, why):
    global CHECKS
    CHECKS += 1
    if not ok:
        raise AssertionError(why)


def parse_sums(text):
    result = {}
    for line in text.splitlines():
        if not line:
            continue
        digest, sep, name = line.partition("  ")
        check(sep == "  " and len(digest) == 64 and name, "malformed SHA256SUMS line")
        check(name not in result, "duplicate SHA256SUMS entry: %s" % name)
        result[name] = digest
    return result


def verify_tree_metadata(root, manifest_name, sums_name, expected_format=None):
    root = Path(root)
    manifest_path = root / manifest_name
    sums_path = root / sums_name
    check(manifest_path.is_file(), "missing %s" % manifest_name)
    check(sums_path.is_file(), "missing %s" % sums_name)
    manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
    sums = parse_sums(sums_path.read_text(encoding="utf-8"))
    actual = sorted(p.relative_to(root).as_posix() for p in root.rglob("*") if p.is_file())
    check(set(actual) == set(sums) | {sums_name},
          "SHA256SUMS inventory mismatch: %s" % sorted(set(actual) ^ (set(sums) | {sums_name})))
    check(manifest_name in sums, "%s not covered by %s" % (manifest_name, sums_name))
    for name in actual:
        if name == sums_name:
            continue
        check(pr.sha_file(root / name) == sums.get(name), "hash mismatch for %s" % name)
    check(manifest.get("manifest_self_exclusion") == [manifest_name, sums_name],
          "manifest self-exclusion is not explicit")
    files = manifest.get("files")
    check(isinstance(files, dict), "manifest files map missing")
    expected_files = set(actual) - {manifest_name, sums_name}
    check(set(files) == expected_files,
          "manifest payload coverage mismatch: %s" % sorted(set(files) ^ expected_files))
    for name, record in files.items():
        check(isinstance(record, dict), "manifest entry is not an object: %s" % name)
        check(record.get("sha256") == pr.sha_file(root / name), "manifest sha mismatch: %s" % name)
        check(record.get("bytes") == (root / name).stat().st_size,
              "manifest byte size mismatch: %s" % name)
    if expected_format:
        check(manifest.get("format") == expected_format,
              "unexpected manifest format: %s" % manifest.get("format"))
    return manifest, sums


def verify_dist_sums(dist):
    sums_path = dist / "SHA256SUMS"
    check(sums_path.is_file(), "missing dist/SHA256SUMS")
    sums = parse_sums(sums_path.read_text(encoding="utf-8"))
    actual = sorted(p.name for p in dist.iterdir() if p.is_file())
    check(set(actual) == set(sums) | {"SHA256SUMS"},
          "dist SHA256SUMS inventory mismatch: %s" % sorted(set(actual) ^ (set(sums) | {"SHA256SUMS"})))
    for name, digest in sums.items():
        check(pr.sha_file(dist / name) == digest, "dist hash mismatch: %s" % name)
    return sums


def validate_common_manifest(manifest, source_commit, expected_commit, platform):
    for field in ("product", "version", "release_candidate", "tst_micropool_commit",
                  "target", "toolchain", "binaries", "components", "licenses",
                  "files", "manifest_self_exclusion", "qualification_limitations"):
        check(field in manifest, "%s manifest missing field: %s" % (platform, field))
    check(manifest.get("product") == pr.PRODUCT, "%s manifest product mismatch" % platform)
    check(manifest.get("version") == pr.VERSION, "%s manifest version mismatch" % platform)
    release = manifest.get("release_candidate", {})
    check(release.get("milestone") == pr.RELEASE_MILESTONE and release.get("public_release") is False,
          "%s manifest release boundary mismatch" % platform)
    check(manifest.get("tst_micropool_commit") == source_commit,
          "%s package commit differs from corresponding source" % platform)
    if expected_commit:
        check(manifest.get("tst_micropool_commit") == expected_commit,
              "%s package source commit differs from expected commit" % platform)


def verify_source_archive(archive, external_manifest_path, work):
    check(archive.is_file(), "missing corresponding-source archive: %s" % archive)
    check(external_manifest_path.is_file(), "missing corresponding-source manifest: %s" % external_manifest_path)
    extract = pr.safe_extract_tar_zst(archive, work / "source")
    root = extract / "tst-swap-micropool"
    check(root.is_dir(), "source archive missing tst-swap-micropool/ root")
    manifest, sums = verify_tree_metadata(root, "MANIFEST.json", "SHA256SUMS", pr.SOURCE_FORMAT)
    external = json.loads(external_manifest_path.read_text(encoding="utf-8"))
    check(external.get("format") == pr.SOURCE_FORMAT, "external source manifest format mismatch")
    check(external.get("source_commit") == manifest.get("source_commit"),
          "external source manifest commit mismatch")
    check(external.get("files") == manifest.get("files"),
          "external source manifest files differ from archive manifest")
    archive_rec = external.get("archive", {})
    check(archive_rec.get("name") == archive.name, "source manifest archive name mismatch")
    check(archive_rec.get("sha256") == pr.sha_file(archive), "source manifest archive hash mismatch")
    check(archive_rec.get("bytes") == archive.stat().st_size, "source manifest archive size mismatch")
    files = set(manifest["files"])
    for required in ("CMakeLists.txt", "LICENSE", "src/server_main.cpp", "src/console_main.cpp",
                     "include/tst/micropool/server.hpp", "third_party/sqlite/sqlite3.c",
                     "third_party/yyjson/yyjson.c", "third_party/blake2/blake2b-ref.c",
                     "packaging/linux/tst-swap-micropool", "packaging/windows/tst-swap-micropool.cmd",
                     "tools/package_release.py", "tools/verify_release.py",
                     "docs/DISTRIBUTION.md", "docs/INSTALLATION.md"):
        check(required in files, "corresponding source missing required input: %s" % required)
    check(not any(name.startswith("docs/receipts/") for name in files),
          "corresponding source unexpectedly includes docs/receipts evidence")
    for exe, inputs in manifest.get("executables", {}).items():
        check(isinstance(inputs, list) and inputs, "empty executable coverage: %s" % exe)
        missing = [item for item in inputs if item not in files]
        check(not missing, "executable coverage references missing files: %s: %s" % (exe, missing[:3]))
    return manifest


def verify_linux_package(archive, work):
    check(archive.is_file(), "missing Linux package: %s" % archive)
    root = pr.safe_extract_tar_zst(archive, work / "linux-package")
    manifest, sums = verify_tree_metadata(root, "manifest.json", "SHA256SUMS", pr.LINUX_FORMAT)
    files = set(manifest["files"])
    required = {
        "mp-micropool-server", "mp-micropool-console", "README-LINUX.md",
        "LICENSE", "LICENSE.yyjson", "LICENSE.blake2", "LICENSE.tromp", "LICENSE.sqlite",
        "fixtures/swap-mainnet-16276122.txt", "fixtures/swap-mainnet-16276122.block",
    } | set(pr.LINUX_LAUNCHERS) | set(pr.PACKAGE_DOCS)
    missing = sorted(required - files)
    check(not missing, "Linux package missing required payload: %s" % missing)
    for exe in ("mp-micropool-server", "mp-micropool-console") + pr.LINUX_LAUNCHERS:
        check(os.access(root / exe, os.X_OK), "package executable not executable: %s" % exe)
    binaries = manifest.get("binaries", {})
    check(set(binaries) == {"mp-micropool-server", "mp-micropool-console"},
          "Linux manifest binary inventory mismatch")
    for name, record in binaries.items():
        check(record.get("sha256") == pr.sha_file(root / name), "binary manifest hash mismatch: %s" % name)
        check(record.get("bytes") == (root / name).stat().st_size, "binary manifest size mismatch: %s" % name)
        check(record.get("glibc_max"), "binary glibc symbol floor missing: %s" % name)
    return manifest, root


def verify_windows_package(archive, work):
    check(archive.is_file(), "missing Windows package: %s" % archive)
    root = pr.safe_extract_zip(archive, work / "windows-package")
    manifest, sums = verify_tree_metadata(root, "manifest.json", "SHA256SUMS", pr.WINDOWS_FORMAT)
    files = set(manifest["files"])
    required = {
        "mp-micropool-server.exe", "mp-micropool-console.exe", "README-WINDOWS.md",
        "LICENSE", "LICENSE.yyjson", "LICENSE.blake2", "LICENSE.tromp", "LICENSE.sqlite",
        "fixtures/swap-mainnet-16276122.txt", "fixtures/swap-mainnet-16276122.block",
    } | set(pr.WINDOWS_LAUNCHERS) | set(pr.PACKAGE_DOCS)
    missing = sorted(required - files)
    check(not missing, "Windows package missing required payload: %s" % missing)
    extra = sorted(name for name in files - required
                   if not name.endswith(".dll")
                   and not (name.startswith("fixtures/swap-mainnet-")
                            and name.endswith((".txt", ".block"))))
    check(not extra, "Windows package unexpected payload: %s" % extra)
    for name in ("mp-micropool-server.exe", "mp-micropool-console.exe"):
        check(name in manifest.get("binaries", {}), "Windows manifest missing binary: %s" % name)
    return manifest, root


def clean_env(home):
    home.mkdir(parents=True, exist_ok=True)
    if os.name == "nt":
        temp = home / "tmp"
        temp.mkdir(parents=True, exist_ok=True)
        system_root = os.environ.get("SystemRoot", r"C:\Windows")
        return {
            "SystemRoot": system_root,
            "WINDIR": system_root,
            "COMSPEC": os.environ.get(
                "COMSPEC", system_root + r"\System32\cmd.exe"),
            "PATHEXT": os.environ.get("PATHEXT", ".COM;.EXE;.BAT;.CMD"),
            "PATH": os.environ.get(
                "PATH", system_root + r"\System32;" + system_root),
            "TEMP": str(temp),
            "TMP": str(temp),
            "USERPROFILE": str(home),
            "HOME": str(home),
            "LOCALAPPDATA": str(home / "AppData" / "Local"),
            "APPDATA": str(home / "AppData" / "Roaming"),
            "XDG_CONFIG_HOME": str(home / "config"),
            "XDG_STATE_HOME": str(home / "state"),
            "LANG": "C.UTF-8",
            "LC_ALL": "C.UTF-8",
            "TERM": "dumb",
        }
    return {
        "HOME": str(home),
        "XDG_CONFIG_HOME": str(home / "config"),
        "XDG_STATE_HOME": str(home / "state"),
        "LANG": "C.UTF-8",
        "LC_ALL": "C.UTF-8",
        "TERM": "dumb",
        "PATH": os.environ.get("PATH", "/usr/bin:/bin"),
    }


def run_command(command, cwd, env, *, input_text=None, timeout=20):
    return subprocess.run([str(part) for part in command], cwd=str(cwd), env=env,
                          input=input_text, capture_output=True, text=True,
                          encoding="utf-8", errors="replace", timeout=timeout)


def launcher_command(root, name, *args):
    path = Path(root) / name
    if os.name == "nt" and path.suffix.lower() in (".cmd", ".bat"):
        comspec = os.environ.get("COMSPEC", r"C:\Windows\System32\cmd.exe")
        return [comspec, "/d", "/c", str(path), *args]
    return [str(path), *args]


def smoke_linux(root, work):
    if not sys.platform.startswith("linux"):
        return "NOT RUN (Linux package smoke requires a Linux host)"
    home = work / "home-linux"
    env = clean_env(home)
    root = Path(root)
    checked = run_command(["sha256sum", "-c", "SHA256SUMS"], root, env, timeout=20)
    check(checked.returncode == 0, "package SHA256SUMS verification failed: " + checked.stderr[:300])
    out = run_command([root / "tst-swap-micropool", "--help"], root, env)
    check(out.returncode == 0 and "TST Swap MicroPool" in out.stdout and "setup" in out.stdout
          and "monitor" in out.stdout, "unified launcher help failed")
    out = run_command([root / "tst-swap-micropool", "--version"], root, env)
    check(out.returncode == 0 and out.stdout.startswith("tst-swap-micropool 0.1.0-early-access"),
          "unified launcher version failed")
    out = run_command([root / "tst-swap-micropool", "launch", "--help"], root, env)
    check(out.returncode == 0 and "unified launch" in out.stdout,
          "unified launch help failed")
    out = run_command([root / "tst-swap-micropool-server", "--help"], root, env)
    check(out.returncode == 0 and "TST Swap MicroPool headless server" in out.stdout,
          "server launcher help failed")
    out = run_command([root / "tst-swap-micropool-console", "--version"], root, env)
    check(out.returncode == 0 and out.stdout.startswith("tst-swap-micropool 0.1.0-early-access"),
          "console launcher version failed")
    out = run_command([root / "tst-swap-micropool-console", "--help"], root, env)
    check(out.returncode == 0 and "TST Swap MicroPool Mocha terminal console" in out.stdout,
          "console launcher help failed")

    wizard_path = home / "wizard-config.json"
    wizard = run_command(
        [root / "tst-swap-micropool", "setup", "--config", wizard_path,
         "--ascii", "always", "--color", "never", "--no-preferences"],
        root, env, input_text="1\n16276122\n0\nn\ninfo\n\n1000\n\ny\n", timeout=20)
    check(wizard.returncode == 0, "packaged setup wizard failed: " + wizard.stderr[:300])
    check(wizard_path.is_file(), "packaged setup wizard did not save configuration")
    saved = json.loads(wizard_path.read_text(encoding="utf-8"))
    check(saved.get("mode") == "mock" and saved.get("schema_version") == 1,
          "packaged setup wizard configuration mismatch")

    snapshot_path = home / "telemetry.json"
    server = subprocess.Popen(
        [str(root / "tst-swap-micropool"), "server", "--mock-mode",
         "--bind", "127.0.0.1", "--port", "0", "--fixture-dir", str(root / "fixtures"),
         "--fixture-height", "16276122", "--nonce-epoch", "0",
         "--nonce-first-sequence", "176515", "--log-level", "warn",
         "--telemetry-snapshot", str(snapshot_path),
         "--telemetry-snapshot-interval-ms", "100"],
        cwd=str(root), env=env, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
    try:
        deadline = time.time() + 5
        listening = None
        while time.time() < deadline:
            line = server.stdout.readline()
            if line:
                try:
                    event = json.loads(line.strip())
                    if event.get("event") == "listening":
                        listening = event
                        break
                except json.JSONDecodeError:
                    pass
            elif server.poll() is not None:
                break
        check(listening is not None and listening.get("mode") == "mock",
              "packaged mock server did not report listening")
        deadline = time.time() + 5
        while time.time() < deadline and not snapshot_path.exists():
            time.sleep(0.05)
        check(snapshot_path.is_file(), "packaged mock server did not write telemetry snapshot")
        console = run_command(
            [root / "tst-swap-micropool-console", "--snapshot", snapshot_path, "--once",
             "--width", "60", "--ascii", "always", "--color", "never", "--no-preferences"],
            root, env, timeout=10)
        check(console.returncode == 0 and "TST Swap MicroPool" in console.stdout
              and "MOCK" in console.stdout, "packaged console snapshot smoke failed")
        server.send_signal(signal.SIGTERM)
        rc = server.wait(timeout=5)
        check(rc == 0, "packaged mock server did not shut down cleanly: %s" % rc)
        final = json.loads(snapshot_path.read_text(encoding="utf-8"))
        check(final.get("process_active") is False and final.get("status") == "stopped",
              "packaged final stopped snapshot missing")
    finally:
        if server.poll() is None:
            server.kill()
            server.wait(timeout=5)
    return "PASS"


def strip_console_escapes(text):
    text = re.sub(r"\x1b\][^\x07\x1b]*(?:\x07|\x1b\\)", "", text)
    text = re.sub(r"\x1b\[[0-9;?]*[ -/]*[@-~]", "", text)
    return text.replace("\x07", "")


def extract_console_event(text, name):
    cleaned = strip_console_escapes(text)
    for line in cleaned.splitlines():
        start = line.find("{")
        if start < 0:
            continue
        end = line.rfind("}")
        if end < start:
            continue
        try:
            event = json.loads(line[start:end + 1])
        except json.JSONDecodeError:
            continue
        if event.get("event") == name:
            return event
    return None


def smoke_windows(root, work):
    if os.name != "nt":
        return "NOT RUN (Windows package smoke requires a native Windows host)"
    home = work / "home-windows"
    env = clean_env(home)
    root = Path(root)
    for line in (root / "SHA256SUMS").read_text(encoding="utf-8").splitlines():
        if not line:
            continue
        digest, sep, name = line.partition("  ")
        check(sep == "  " and name, "malformed package SHA256SUMS line")
        check(pr.sha_file(root / name) == digest,
              "package SHA256SUMS verification failed: %s" % name)

    def invoke(name, *args, input_text=None, timeout=20):
        return run_command(launcher_command(root, name, *args), root, env,
                           input_text=input_text, timeout=timeout)

    out = invoke("tst-swap-micropool.cmd", "--help")
    check(out.returncode == 0 and "TST Swap MicroPool" in out.stdout and "setup" in out.stdout
          and "monitor" in out.stdout, "unified Windows launcher help failed: " + out.stderr[:300])
    out = invoke("tst-swap-micropool.cmd", "--version")
    check(out.returncode == 0 and out.stdout.startswith("tst-swap-micropool 0.1.0-early-access"),
          "unified Windows launcher version failed")
    out = invoke("tst-swap-micropool.cmd", "launch", "--help")
    check(out.returncode == 0 and "unified launch" in out.stdout,
          "unified Windows launch help failed: " + out.stderr[:300])
    out = invoke("tst-swap-micropool-server.cmd", "--help")
    check(out.returncode == 0 and "TST Swap MicroPool headless server" in out.stdout,
          "server Windows launcher help failed")
    out = invoke("tst-swap-micropool-console.cmd", "--version")
    check(out.returncode == 0 and out.stdout.startswith("tst-swap-micropool 0.1.0-early-access"),
          "console Windows launcher version failed")
    out = invoke("tst-swap-micropool.cmd", "monitor", "--help")
    check(out.returncode == 0 and "TST Swap MicroPool Mocha terminal console" in out.stdout,
          "unified Windows monitor launcher help failed")

    wizard_path = home / "wizard-config.json"
    wizard = invoke(
        "tst-swap-micropool.cmd", "setup", "--config", str(wizard_path),
        "--ascii", "always", "--color", "never", "--no-preferences",
        input_text="1\n16276122\n0\nn\ninfo\n\n1000\n\ny\n", timeout=20)
    check(wizard.returncode == 0,
          "packaged Windows setup wizard failed: " + wizard.stderr[:300] + wizard.stdout[:300])
    check(wizard_path.is_file(), "packaged Windows setup wizard did not save configuration")
    saved = json.loads(wizard_path.read_text(encoding="utf-8"))
    check(saved.get("mode") == "mock" and saved.get("schema_version") == 1,
          "packaged Windows setup wizard configuration mismatch")

    snapshot_path = home / "telemetry.json"
    server = ConPtyProcess(
        [str(root / "mp-micropool-server.exe"), "--mock-mode",
         "--bind", "127.0.0.1", "--port", "0",
         "--fixture-dir", str(root / "fixtures"),
         "--fixture-height", "16276122", "--nonce-epoch", "0",
         "--nonce-first-sequence", "176515", "--log-level", "warn",
         "--telemetry-snapshot", str(snapshot_path),
         "--telemetry-snapshot-interval-ms", "100"],
        cwd=root, env=env)
    try:
        deadline = time.time() + 10
        listening = None
        while time.time() < deadline:
            listening = extract_console_event(server.text(), "listening")
            if listening is not None or server.exit_code() is not None:
                break
            time.sleep(0.05)
        check(listening is not None and listening.get("mode") == "mock",
              "packaged Windows mock server did not report listening: "
              + server.text()[:500])
        deadline = time.time() + 10
        while time.time() < deadline and not snapshot_path.exists():
            if server.exit_code() is not None:
                break
            time.sleep(0.05)
        check(snapshot_path.is_file(),
              "packaged Windows mock server did not write telemetry snapshot")
        console = invoke(
            "tst-swap-micropool-console.cmd", "--snapshot", str(snapshot_path),
            "--once", "--width", "60", "--ascii", "always", "--color", "never",
            "--no-preferences", timeout=10)
        check(console.returncode == 0 and "TST Swap MicroPool" in console.stdout
              and "MOCK" in console.stdout,
              "packaged Windows console snapshot smoke failed")
        server.write("\x03")
        rc = server.wait_exit(10)
        check(rc == 0,
              "packaged Windows mock server did not shut down cleanly: exit=%r" % (rc,))
        final = json.loads(snapshot_path.read_text(encoding="utf-8"))
        check(final.get("process_active") is False and final.get("status") == "stopped",
              "packaged Windows final stopped snapshot missing")
    finally:
        server.close()
    return "PASS"


def verify_build_receipt(dist, source_manifest, sums):
    receipt_path = dist / "build-receipt.json"
    check(receipt_path.is_file(), "missing dist/build-receipt.json")
    receipt = json.loads(receipt_path.read_text(encoding="utf-8"))
    check(receipt.get("source_commit") == source_manifest.get("source_commit"),
          "build receipt source commit differs from source archive")
    check(receipt.get("release_candidate", {}).get("public_release") is False,
          "build receipt public release boundary mismatch")
    for key in ("linux_package", "windows_package", "source_archive"):
        check(key in receipt, "build receipt missing %s" % key)
    linux = receipt["linux_package"]
    if linux.get("status", "BUILT") == "BUILT":
        check(linux.get("name") in sums and linux.get("sha256") == sums.get(linux.get("name")),
              "build receipt Linux package hash mismatch")
    src = receipt["source_archive"]
    check(src.get("name") in sums and src.get("sha256") == sums.get(src.get("name")),
          "build receipt source archive hash mismatch")
    if receipt["windows_package"].get("status") == "BUILT":
        win = receipt["windows_package"]
        check(win.get("name") in sums and win.get("sha256") == sums.get(win.get("name")),
              "build receipt Windows package hash mismatch")
    return receipt


def parse_sums_file(path):
    return parse_sums(Path(path).read_text(encoding="utf-8"))


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--dist", type=Path, default=HERE.parent / "dist")
    parser.add_argument("--platform", choices=("auto", "linux", "windows", "both"), default="auto")
    parser.add_argument("--package", type=Path)
    parser.add_argument("--windows-package", type=Path)
    parser.add_argument("--source-archive", type=Path)
    parser.add_argument("--source-manifest", type=Path)
    parser.add_argument("--expect-commit")
    parser.add_argument("--smoke", action="store_true",
                        help="run essential package smoke tests on a matching native host")
    parser.add_argument("--compare-with", type=Path,
                        help="compare dist SHA256SUMS inventory and hashes with another clean build")
    parser.add_argument("--json", type=Path)
    args = parser.parse_args(argv)
    dist = args.dist.resolve()
    result = {
        "checks": 0,
        "format": "tst-micropool-mp-010d-verification-v1",
        "integrity_only": not args.smoke,
        "smoke_requested": bool(args.smoke),
    }
    try:
        dist_sums = verify_dist_sums(dist)
        result["dist_sha256sums"] = "PASS"
        if args.compare_with:
            other = Path(args.compare_with).resolve()
            other_sums = verify_dist_sums(other)
            identical = dist_sums == other_sums
            result["comparison"] = {"with": str(other), "status": "IDENTICAL" if identical else "DIFFERENT"}
            check(identical, "clean-room dist SHA256SUMS differ")
        source_archive = args.source_archive or (dist / pr.SOURCE_ARCHIVE)
        source_manifest_path = args.source_manifest or (dist / "corresponding-source.manifest.json")
        with tempfile.TemporaryDirectory(prefix="tst-micropool-verify-") as temporary:
            work = Path(temporary)
            source_manifest = verify_source_archive(source_archive, source_manifest_path, work)
            source_commit = source_manifest["source_commit"]
            if args.expect_commit:
                check(source_commit == args.expect_commit, "source archive commit differs from expected commit")
            receipt = verify_build_receipt(dist, source_manifest, dist_sums)
            result["corresponding_source"] = {
                "archive": source_archive.name,
                "sha256": pr.sha_file(source_archive),
                "bytes": source_archive.stat().st_size,
                "source_commit": source_commit,
                "files": len(source_manifest["files"]),
            }
            targets = []
            if args.platform == "auto":
                if args.package or (dist / pr.LINUX_ARCHIVE).is_file():
                    targets.append("linux")
                if args.windows_package or (dist / pr.WINDOWS_ARCHIVE).is_file():
                    targets.append("windows")
            else:
                if args.platform in ("linux", "both"):
                    targets.append("linux")
                if args.platform in ("windows", "both"):
                    targets.append("windows")
            check(bool(targets), "no package target requested or discovered")
            pending_smoke = []
            if "linux" in targets:
                archive = args.package or (dist / pr.LINUX_ARCHIVE)
                manifest, root = verify_linux_package(archive, work)
                validate_common_manifest(manifest, source_commit, args.expect_commit, "Linux")
                coverage = {name for name in source_manifest.get("executables", {}) if name.startswith("linux:")}
                check({"linux:mp-micropool-server", "linux:mp-micropool-console"} <= coverage,
                      "corresponding source lacks Linux executable coverage")
                result["linux_package"] = {
                    "package": archive.name,
                    "sha256": pr.sha_file(archive),
                    "bytes": archive.stat().st_size,
                    "files": len(manifest["files"]),
                    "smoke": "NOT RUN",
                }
                pending_smoke.append(("linux", root, result["linux_package"]))
            if "windows" in targets:
                archive = args.windows_package or (dist / pr.WINDOWS_ARCHIVE)
                manifest, root = verify_windows_package(archive, work)
                validate_common_manifest(manifest, source_commit, args.expect_commit, "Windows")
                coverage = {name for name in source_manifest.get("executables", {}) if name.startswith("windows:")}
                check({"windows:mp-micropool-server.exe", "windows:mp-micropool-console.exe"} <= coverage,
                      "corresponding source lacks Windows executable coverage")
                result["windows_package"] = {
                    "package": archive.name,
                    "sha256": pr.sha_file(archive),
                    "bytes": archive.stat().st_size,
                    "files": len(manifest["files"]),
                    "smoke": "NOT RUN",
                }
                pending_smoke.append(("windows", root, result["windows_package"]))
            else:
                result["windows_package"] = receipt.get("windows_package", {"status": "NOT PRESENT"})
            if args.smoke:
                for target, root, info in pending_smoke:
                    if target == "linux":
                        info["smoke"] = smoke_linux(root, work)
                    else:
                        info["smoke"] = smoke_windows(root, work)
        result["checks"] = CHECKS
        result["status"] = "PASS"
        print(json.dumps(result, indent=2, sort_keys=True))
        if args.json:
            args.json.parent.mkdir(parents=True, exist_ok=True)
            args.json.write_text(json.dumps(result, indent=2, sort_keys=True) + "\n", encoding="utf-8")
        return 0
    except Exception as exc:
        result["checks"] = CHECKS
        result["status"] = "FAIL"
        result["error"] = str(exc) if isinstance(exc, AssertionError) else repr(exc)
        if not isinstance(exc, AssertionError):
            result["traceback"] = traceback.format_exc()
        print(json.dumps(result, indent=2, sort_keys=True))
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
