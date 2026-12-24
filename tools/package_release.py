#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 TST Swap MicroPool contributors
"""Build deterministic TST Swap MicroPool Early Access packages and source archive."""
import argparse
import datetime
import hashlib
import json
import os
import platform
import re
import shutil
import subprocess
import sys
import tarfile
import tempfile
from io import BytesIO
from pathlib import Path, PurePosixPath
from zipfile import ZIP_DEFLATED, ZipFile, ZipInfo

sys.dont_write_bytecode = True

PRODUCT = "TST Swap MicroPool"
VERSION = "0.1.0-early-access"
RELEASE_MILESTONE = "RELEASE-001"
LINUX_ARCHIVE = "tst-swap-micropool-linux-x86_64.tar.zst"
WINDOWS_ARCHIVE = "tst-swap-micropool-win64.zip"
SOURCE_ARCHIVE = "tst-swap-micropool-corresponding-source.tar.zst"
LINUX_FORMAT = "tst-micropool-linux-x86_64-v1"
WINDOWS_FORMAT = "tst-micropool-windows-x64-v1"
SOURCE_FORMAT = "tst-micropool-corresponding-source-v1"
DEFAULT_EPOCH = 1797638400
MAX_ARCHIVE_MEMBERS = 10000
MAX_MEMBER_BYTES = 64 * 1024 * 1024
MAX_TOTAL_BYTES = 256 * 1024 * 1024

PACKAGE_DOCS = (
    "docs/DISTRIBUTION.md",
    "docs/INSTALLATION.md",
    "docs/QUICK-START.md",
    "docs/CONSOLE.md",
    "docs/MAINNET-DEPLOYMENT.md",
    "docs/SERVER-CONFIGURATION.md",
    "docs/RELEASE-GATES.md",
    "docs/QUALIFICATION-HISTORY.md",
    "docs/NODE-SETUP.md",
    "docs/TROUBLESHOOTING.md",
    "docs/LICENSE-AUDIT.md",
    "docs/RELEASE-NOTES-0.1.0.md",
    "docs/PERFORMANCE.md",
    "docs/TST-UI-001-MOCHA-DESIGN.md",
)
LICENSES = {
    "LICENSE": "LICENSE",
    "LICENSE.yyjson": "third_party/yyjson/LICENSE",
    "LICENSE.blake2": "third_party/licenses/CC0-1.0.txt",
    "LICENSE.tromp": "third_party/licenses/Tromp-LICENSE.txt",
    "LICENSE.sqlite": "third_party/licenses/SQLite-PUBLIC-DOMAIN.txt",
}
LINUX_LAUNCHERS = (
    "tst-swap-micropool",
    "tst-swap-micropool-server",
    "tst-swap-micropool-console",
    "tst-swap-micropool-setup",
)
WINDOWS_LAUNCHERS = (
    "tst-swap-micropool.cmd",
    "tst-swap-micropool-server.cmd",
    "tst-swap-micropool-console.cmd",
    "tst-swap-micropool-setup.cmd",
    "tst-swap-micropool-launch.ps1",
)
EXCLUDED_SOURCE_PREFIXES = ("docs/receipts/",)
QUALIFICATION_LIMITATIONS = [
    "TST Swap MicroPool 0.1.0-early-access Early Access package; unsigned and not production-ready.",
    "Platform package integrity and short smoke checks do not substitute for physical power-loss or seven-day endurance qualification.",
    "MP-007B W-1..W-3 Windows qualification and MP-011 endurance/production gates remain open as recorded in docs/RELEASE-GATES.md.",
    "No release signing key was generated or used; packages are checksum-verifiable but unsigned.",
]
WINDOWS_BLOCKER = (
    "NOT BUILT in this invocation: supply --windows-binaries-dir containing native "
    "Windows mp-micropool-server.exe and mp-micropool-console.exe."
)


def sha_bytes(data):
    return hashlib.sha256(data).hexdigest()


def sha_file(path):
    digest = hashlib.sha256()
    with open(path, "rb") as handle:
        for chunk in iter(lambda: handle.read(1 << 20), b""):
            digest.update(chunk)
    return digest.hexdigest()


def run(command, **kwargs):
    return subprocess.run(command, capture_output=True, text=True, **kwargs)


def git(repo, *args):
    result = run(["git", "-C", str(repo), *args])
    if result.returncode != 0:
        raise RuntimeError("git %s failed: %s" % (" ".join(args), result.stderr.strip()))
    return result.stdout


def git_bytes(repo, *args):
    result = subprocess.run(["git", "-C", str(repo), *args], capture_output=True)
    if result.returncode != 0:
        raise RuntimeError("git %s failed: %s" % (" ".join(args), result.stderr.decode(errors="replace")))
    return result.stdout


def first_line(command):
    result = run(command)
    if result.returncode != 0:
        return "unknown"
    lines = [line.strip() for line in (result.stdout or result.stderr).splitlines() if line.strip()]
    return lines[0] if lines else "unknown"


def glibc_version():
    text = first_line(["ldd", "--version"])
    match = re.search(r"GLIBC\s+([0-9]+(?:\.[0-9]+)+)", text)
    return match.group(1) if match else "unknown"


def output_matching_line(command, needles=()):
    result = run(command)
    text = (result.stdout or "") + "\n" + (result.stderr or "")
    lines = [line.strip() for line in text.splitlines() if line.strip()]
    for line in lines:
        lowered = line.lower()
        if any(needle in lowered for needle in needles):
            return line
    return lines[0] if lines else "unknown"


def msvc_version():
    if os.name != "nt":
        return "unknown"
    vswhere_candidates = []
    for base in (os.environ.get("ProgramFiles(x86)"),
                 os.environ.get("ProgramFiles")):
        if base:
            vswhere_candidates.append(
                Path(base) / "Microsoft Visual Studio" / "Installer" / "vswhere.exe")
    installations = []
    for vswhere in vswhere_candidates:
        if vswhere.is_file():
            result = run([str(vswhere), "-latest", "-products", "*",
                          "-requires", "Microsoft.VisualStudio.Component.VC.Tools.x86.x64",
                          "-property", "installationPath"])
            path = (result.stdout or "").strip()
            if result.returncode == 0 and path:
                installations.append(Path(path))
    for installation in installations:
        compilers = sorted(installation.glob(
            "VC/Tools/MSVC/*/bin/Hostx64/x64/cl.exe"))
        for compiler in reversed(compilers):
            line = output_matching_line([str(compiler), "/Bv"],
                                        ("compiler version", "version"))
            if line != "unknown" and "usage:" not in line.lower():
                return "MSVC: " + line
            line = output_matching_line([str(compiler)])
            if line != "unknown" and "usage:" not in line.lower():
                return "MSVC: " + line
    line = output_matching_line(["cl", "/Bv"], ("compiler version", "version"))
    if line != "unknown" and "usage:" not in line.lower():
        return "MSVC: " + line
    return "unknown (MSVC; cl not resolved)"


def toolchain():
    cxx = msvc_version() if os.name == "nt" else first_line(["c++", "--version"])
    return {
        "platform": platform.platform(),
        "machine": platform.machine(),
        "cmake": first_line(["cmake", "--version"]),
        "cxx": cxx,
        "python": first_line([sys.executable, "--version"]),
        "zstd": first_line(["zstd", "--version"]),
        "glibc": glibc_version() if os.name == "posix" else "n/a (non-POSIX)",
    }


def elf_details(path):
    glibc = None
    objdump = run(["objdump", "-T", str(path)])
    if objdump.returncode == 0:
        versions = re.findall(r"GLIBC_([0-9]+(?:\.[0-9]+)*)", objdump.stdout)
        if versions:
            glibc = max(versions, key=lambda value: tuple(int(part) for part in value.split(".")))
    needed = []
    readelf = run(["readelf", "-d", str(path)])
    if readelf.returncode == 0:
        needed = sorted(set(re.findall(r"Shared library: \[([^\]]+)\]", readelf.stdout)))
    return {"glibc_max": glibc, "needed": needed}


def canonical_archive_path(name):
    if not isinstance(name, str) or not name or "\x00" in name or "\\" in name:
        raise ValueError("invalid archive path: %r" % (name,))
    if ":" in name or name.startswith("/") or name.endswith("/"):
        raise ValueError("unsafe archive path: %r" % (name,))
    parts = name.split("/")
    for part in parts:
        if part in ("", ".", ".."):
            raise ValueError("unsafe archive path: %r" % (name,))
        if part.endswith((" ", ".")):
            raise ValueError("non-canonical archive path: %r" % (name,))
        if any(ord(ch) < 32 or ch in '<>"|?*' for ch in part):
            raise ValueError("invalid character in archive path: %r" % (name,))
    return "/".join(parts)


def safe_member_path(name):
    canonical = canonical_archive_path(name)
    return PurePosixPath(canonical)


def safe_extract_tar_zst(archive, destination, *, allow_dirs=True):
    archive = Path(archive)
    destination = Path(destination)
    destination.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.NamedTemporaryFile(dir=destination.parent, prefix=destination.name + ".",
                                     suffix=".tar", delete=False) as handle:
        tar_path = Path(handle.name)
    try:
        with open(tar_path, "wb") as out:
            process = subprocess.Popen(["zstd", "-dc", str(archive)], stdout=out,
                                       stderr=subprocess.PIPE)
            _, stderr = process.communicate()
            if process.returncode != 0:
                raise ValueError("zstd decompression failed: " + stderr.decode(errors="replace"))
        if tar_path.stat().st_size > MAX_TOTAL_BYTES * 2:
            raise ValueError("decompressed tar exceeds resource limit")
        with tarfile.open(tar_path, "r:") as bundle:
            planned = []
            total = 0
            count = 0
            for member in bundle.getmembers():
                count += 1
                if count > MAX_ARCHIVE_MEMBERS:
                    raise ValueError("archive member count exceeds limit")
                if member.isdir():
                    if not allow_dirs:
                        raise ValueError("unexpected directory member: %s" % member.name)
                    is_dir = True
                elif member.isfile():
                    is_dir = False
                else:
                    raise ValueError("unsupported archive member type: %s" % member.name)
                canonical = str(safe_member_path(member.name))
                mode = member.mode
                if mode & ~0o777 or mode == 0:
                    raise ValueError("non-canonical mode for archive member: %s" % member.name)
                if is_dir and member.size:
                    raise ValueError("directory member has nonzero size: %s" % member.name)
                if not is_dir:
                    if member.size < 0 or member.size > MAX_MEMBER_BYTES:
                        raise ValueError("archive member exceeds size limit: %s" % member.name)
                    total += member.size
                    if total > MAX_TOTAL_BYTES:
                        raise ValueError("archive total size exceeds limit")
                planned.append((member, canonical, is_dir, mode))
            destination.mkdir(parents=True)
            root = destination.resolve()
            for member, canonical, is_dir, mode in planned:
                path = destination / canonical
                try:
                    path.resolve().relative_to(root)
                except ValueError as exc:
                    raise ValueError("archive member escapes destination: %s" % canonical) from exc
                if is_dir:
                    path.mkdir(parents=True, exist_ok=True)
                    continue
                path.parent.mkdir(parents=True, exist_ok=True)
                stream = bundle.extractfile(member)
                if stream is None:
                    raise ValueError("archive member has no data: %s" % canonical)
                data = stream.read(member.size + 1)
                if len(data) != member.size:
                    raise ValueError("archive member size mismatch: %s" % canonical)
                path.write_bytes(data)
                if os.name == "posix":
                    os.chmod(path, mode)
    finally:
        tar_path.unlink(missing_ok=True)
    return destination


def safe_extract_zip(archive, destination, *, allow_dirs=False):
    archive = Path(archive)
    destination = Path(destination)
    destination.mkdir(parents=True)
    root = destination.resolve()
    total = 0
    seen = set()
    with ZipFile(archive) as bundle:
        infos = bundle.infolist()
        if len(infos) > MAX_ARCHIVE_MEMBERS:
            raise ValueError("archive member count exceeds limit")
        planned = []
        for info in infos:
            if info.is_dir():
                if not allow_dirs:
                    raise ValueError("unexpected directory member: %s" % info.filename)
                canonical = canonical_archive_path(info.filename.rstrip("/"))
                is_dir = True
            else:
                canonical = canonical_archive_path(info.filename)
                is_dir = False
            if canonical in seen:
                raise ValueError("duplicate archive member: %s" % canonical)
            seen.add(canonical)
            if info.flag_bits & 0x1:
                raise ValueError("encrypted archive member rejected: %s" % canonical)
            if info.file_size < 0 or info.file_size > MAX_MEMBER_BYTES:
                raise ValueError("archive member exceeds size limit: %s" % canonical)
            total += info.file_size
            if total > MAX_TOTAL_BYTES:
                raise ValueError("archive total size exceeds limit")
            planned.append((info, canonical, is_dir))
        for info, canonical, is_dir in planned:
            path = destination / canonical
            try:
                path.resolve().relative_to(root)
            except ValueError as exc:
                raise ValueError("archive member escapes destination: %s" % canonical) from exc
            if is_dir:
                path.mkdir(parents=True, exist_ok=True)
                continue
            path.parent.mkdir(parents=True, exist_ok=True)
            data = bundle.read(info)
            if len(data) != info.file_size:
                raise ValueError("archive member size mismatch: %s" % canonical)
            path.write_bytes(data)
            if os.name == "posix":
                mode = (info.external_attr >> 16) & 0o777
                if mode:
                    os.chmod(path, mode)
    return destination


def tar_info(name, size, mode, epoch):
    info = tarfile.TarInfo(name)
    info.size = size
    info.mtime = epoch
    info.mode = mode
    info.uid = 0
    info.gid = 0
    info.uname = ""
    info.gname = ""
    info.type = tarfile.REGTYPE
    return info


def write_tar_zst(output, entries, epoch):
    output = Path(output)
    output.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.NamedTemporaryFile(dir=output.parent, prefix=output.name + ".",
                                     suffix=".tar", delete=False) as handle:
        tar_path = Path(handle.name)
    try:
        with tarfile.open(tar_path, "w", format=tarfile.GNU_FORMAT) as bundle:
            for name in sorted(entries):
                data, mode = entries[name]
                bundle.addfile(tar_info(name, len(data), mode, epoch), BytesIO(data))
        with open(output, "wb") as out:
            process = subprocess.Popen(["zstd", "-19", "--no-progress", "-T1", "-q", "-c", str(tar_path)],
                                       stdout=out, stderr=subprocess.PIPE)
            _, stderr = process.communicate()
            if process.returncode != 0:
                raise RuntimeError("zstd compression failed: " + stderr.decode(errors="replace"))
    finally:
        tar_path.unlink(missing_ok=True)


def write_deterministic_zip(output, entries):
    output = Path(output)
    output.parent.mkdir(parents=True, exist_ok=True)
    with ZipFile(output, "w", compression=ZIP_DEFLATED, compresslevel=9) as bundle:
        for name in sorted(entries):
            data, mode = entries[name]
            info = ZipInfo(name, date_time=(1980, 1, 1, 0, 0, 0))
            info.compress_type = ZIP_DEFLATED
            info.create_system = 3
            info.external_attr = (mode & 0xFFFF) << 16
            bundle.writestr(info, data, compress_type=ZIP_DEFLATED, compresslevel=9)


def kind_for(name):
    base = Path(name).name
    if base.startswith("LICENSE") or "NOTICE" in base:
        return "license"
    if base in ("SHA256SUMS", "manifest.json"):
        return "manifest"
    if base.startswith("README"):
        return "documentation"
    if name.startswith("docs/"):
        return "documentation"
    if name.startswith("fixtures/"):
        return "fixture"
    if base.endswith((".sh", ".cmd", ".bat", ".ps1")) or base.startswith("tst-swap-micropool") and "." not in base:
        return "launcher"
    if base in ("mp-micropool-server", "mp-micropool-console"):
        return "executable"
    if base.endswith((".exe", ".dll")):
        return "executable" if base.endswith(".exe") else "runtime"
    return "payload"


def files_manifest(entries, *, omit=("manifest.json", "SHA256SUMS")):
    result = {}
    for name in sorted(entries):
        if name in omit:
            continue
        data = entries[name][0]
        result[name] = {
            "name": name,
            "kind": kind_for(name),
            "bytes": len(data),
            "sha256": sha_bytes(data),
        }
    return result


def sums_text(entries, *, omit=("SHA256SUMS",)):
    lines = []
    for name in sorted(entries):
        if name in omit:
            continue
        lines.append("%s  %s\n" % (sha_bytes(entries[name][0]), name))
    return "".join(lines)


def load_common(repo):
    entries = {}
    for package_name, source_path in LICENSES.items():
        path = repo / source_path
        if not path.is_file():
            raise ValueError("missing license file: %s" % source_path)
        entries[package_name] = (path.read_bytes(), 0o644)
    for doc in PACKAGE_DOCS:
        path = repo / doc
        if not path.is_file():
            raise ValueError("missing packaged documentation: %s" % doc)
        entries[doc] = (path.read_bytes(), 0o644)
    fixture_paths = sorted((repo / "tests/fixtures").glob("swap-mainnet-*"))
    if not fixture_paths:
        raise ValueError("no retained mock fixtures found")
    for path in fixture_paths:
        if path.suffix not in (".txt", ".block"):
            continue
        entries["fixtures/" + path.name] = (path.read_bytes(), 0o644)
    return entries


def generated_time(epoch):
    return datetime.datetime.fromtimestamp(epoch, datetime.timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ")


def linux_manifest(entries, commit, epoch, binary_records, toolchain_info):
    files = files_manifest(entries)
    floor = None
    for record in binary_records.values():
        value = record.get("glibc_max")
        if value and (floor is None or tuple(int(x) for x in value.split(".")) > tuple(int(x) for x in floor.split("."))):
            floor = value
    return {
        "format": LINUX_FORMAT,
        "product": PRODUCT,
        "version": VERSION,
        "release_candidate": {"milestone": RELEASE_MILESTONE, "public_release": False},
        "tst_micropool_commit": commit,
        "source_date_epoch": epoch,
        "generated_utc": generated_time(epoch),
        "target": {"os": "Linux", "arch": "x86_64", "glibc_symbol_floor": floor or "unknown"},
        "toolchain": toolchain_info,
        "binaries": binary_records,
        "components": {
            "server": "mp-micropool-server",
            "console": "mp-micropool-console",
            "configuration_wizard": "tst-swap-micropool setup (mp-micropool-console setup)",
            "launchers": list(LINUX_LAUNCHERS),
            "documentation": list(PACKAGE_DOCS),
            "fixtures": "fixtures/",
        },
        "licenses": sorted(LICENSES),
        "files": files,
        "manifest_self_exclusion": ["manifest.json", "SHA256SUMS"],
        "qualification_limitations": QUALIFICATION_LIMITATIONS,
    }


def windows_manifest(entries, commit, epoch, binary_records, toolchain_info):
    files = files_manifest(entries)
    return {
        "format": WINDOWS_FORMAT,
        "product": PRODUCT,
        "version": VERSION,
        "release_candidate": {"milestone": RELEASE_MILESTONE, "public_release": False},
        "tst_micropool_commit": commit,
        "source_date_epoch": epoch,
        "generated_utc": generated_time(epoch),
        "target": {"os": "Windows", "arch": "x64"},
        "toolchain": toolchain_info,
        "binaries": binary_records,
        "components": {
            "server": "mp-micropool-server.exe",
            "console": "mp-micropool-console.exe",
            "configuration_wizard": "tst-swap-micropool setup (mp-micropool-console.exe setup)",
            "launchers": list(WINDOWS_LAUNCHERS),
            "documentation": list(PACKAGE_DOCS),
            "fixtures": "fixtures/",
        },
        "licenses": sorted(LICENSES),
        "files": files,
        "manifest_self_exclusion": ["manifest.json", "SHA256SUMS"],
        "qualification_limitations": QUALIFICATION_LIMITATIONS + [
            "Native Windows x64 Early Access package; short native smoke does not close the full MP-007B W-1..W-3 or MP-011 qualification gates.",
        ],
    }


def add_metadata(entries, manifest):
    entries["manifest.json"] = ((json.dumps(manifest, indent=2, sort_keys=True) + "\n").encode("utf-8"), 0o644)
    entries["SHA256SUMS"] = (sums_text(entries).encode("utf-8"), 0o644)
    return entries


def build_linux_package(repo, server_bin, console_bin, output, commit, epoch, toolchain_info):
    entries = load_common(repo)
    binaries = {}
    for name, path in (("mp-micropool-server", Path(server_bin)),
                       ("mp-micropool-console", Path(console_bin))):
        if not path.is_file():
            raise ValueError("missing Linux executable: %s" % path)
        data = path.read_bytes()
        mode = 0o755
        entries[name] = (data, mode)
        details = elf_details(path)
        binaries[name] = {
            "sha256": sha_bytes(data),
            "bytes": len(data),
            **details,
        }
    for launcher in LINUX_LAUNCHERS:
        path = repo / "packaging/linux" / launcher
        if not path.is_file():
            raise ValueError("missing Linux launcher: %s" % launcher)
        entries[launcher] = (path.read_bytes(), 0o755)
    readme = repo / "packaging/README-LINUX.md"
    if not readme.is_file():
        raise ValueError("missing packaging/README-LINUX.md")
    entries["README-LINUX.md"] = (readme.read_bytes(), 0o644)
    manifest = linux_manifest(entries, commit, epoch, binaries, toolchain_info)
    add_metadata(entries, manifest)
    write_tar_zst(output, entries, epoch)
    return manifest


def build_windows_package(repo, windows_binaries_dir, output, commit, epoch, toolchain_info):
    root = Path(windows_binaries_dir)
    server = root / "mp-micropool-server.exe"
    console = root / "mp-micropool-console.exe"
    for path in (server, console):
        if not path.is_file():
            raise ValueError("missing Windows executable: %s" % path)
    entries = load_common(repo)
    binaries = {}
    for name, path in (("mp-micropool-server.exe", server),
                       ("mp-micropool-console.exe", console)):
        data = path.read_bytes()
        entries[name] = (data, 0o755)
        binaries[name] = {"sha256": sha_bytes(data), "bytes": len(data)}
    for dll in sorted(root.glob("*.dll")):
        data = dll.read_bytes()
        entries[dll.name] = (data, 0o755)
        binaries[dll.name] = {"sha256": sha_bytes(data), "bytes": len(data), "kind": "runtime-dll"}
    for launcher in WINDOWS_LAUNCHERS:
        path = repo / "packaging/windows" / launcher
        if not path.is_file():
            raise ValueError("missing Windows launcher: %s" % launcher)
        entries[launcher] = (path.read_bytes(), 0o644)
    readme = repo / "packaging/README-WINDOWS.md"
    if not readme.is_file():
        raise ValueError("missing packaging/README-WINDOWS.md")
    entries["README-WINDOWS.md"] = (readme.read_bytes(), 0o644)
    manifest = windows_manifest(entries, commit, epoch, binaries, toolchain_info)
    add_metadata(entries, manifest)
    write_deterministic_zip(output, entries)
    return manifest


def source_role(name):
    lower = name.lower()
    if lower.startswith(("license", "third_party/licenses/")):
        return "license-notice"
    if lower.startswith("docs/"):
        return "documentation"
    if lower.startswith("tests/"):
        return "test"
    if lower.startswith("third_party/"):
        return "third-party-source"
    if lower.startswith(("src/", "include/")):
        return "source"
    if lower.startswith(("packaging/", "tools/", "cmake")) or lower in ("cmakelists.txt", "license"):
        return "build-or-distribution"
    if lower.endswith((".md", ".txt")):
        return "documentation"
    return "configuration-or-data"


def source_license(name):
    lower = name.lower()
    if lower.startswith("third_party/sqlite/"):
        return "Public domain (SQLite)"
    if lower.startswith("third_party/yyjson/"):
        return "MIT"
    if lower.startswith("third_party/blake2/"):
        return "CC0-1.0"
    if lower.startswith("third_party/licenses/tromp-"):
        return "GPL-2.0-or-later / FAIR MINING notice text"
    if lower.startswith(("src/consensus/", "include/tst/micropool/consensus/")):
        return "GPL-3.0-or-later with Tromp GPL-2.0-or-later attribution"
    if lower.startswith("tests/oracle/swap/"):
        return "Swap BSD-style / Tromp GPL-2.0-or-later / CC0-1.0 (test-only)"
    return "GPL-3.0-or-later"


def select_source_entries(repo, commit):
    listing = git_bytes(repo, "ls-files", "-s", "-z")
    entries = {}
    for record in listing.split(b"\0"):
        if not record:
            continue
        meta, raw_path = record.split(b"\t", 1)
        mode_text, _, _ = meta.decode().split(" ", 2)
        path = raw_path.decode("utf-8")
        if any(path.startswith(prefix) for prefix in EXCLUDED_SOURCE_PREFIXES):
            continue
        mode = 0o755 if mode_text == "100755" else 0o644
        data = (repo / path).read_bytes()
        entries[path] = (data, mode)
    return entries


def build_source_archive(repo, output, commit, epoch, toolchain_info):
    entries = select_source_entries(repo, commit)
    files = {}
    for name in sorted(entries):
        data = entries[name][0]
        files[name] = {
            "sha256": sha_bytes(data),
            "bytes": len(data),
            "mode": "%04o" % entries[name][1],
            "role": source_role(name),
            "license": source_license(name),
        }
    build_inputs = sorted(
        name for name in entries
        if name == "CMakeLists.txt"
        or name in ("LICENSE", "tools/package_release.py", "tools/verify_release.py")
        or name.startswith(("src/", "include/", "third_party/"))
    )
    linux_launcher_inputs = sorted(
        ["packaging/linux/" + name for name in LINUX_LAUNCHERS]
    )
    windows_launcher_inputs = sorted(
        ["packaging/windows/" + name for name in WINDOWS_LAUNCHERS]
    )
    manifest = {
        "format": SOURCE_FORMAT,
        "product": PRODUCT,
        "version": VERSION,
        "release_candidate": {"milestone": RELEASE_MILESTONE, "public_release": False},
        "source_commit": commit,
        "source_date_epoch": epoch,
        "generated_utc": generated_time(epoch),
        "toolchain": toolchain_info,
        "files": files,
        "executables": {
            "linux:mp-micropool-server": sorted(build_inputs + ["src/server_main.cpp"]),
            "linux:mp-micropool-console": sorted(build_inputs + ["src/console_main.cpp"]),
            "linux:tst-swap-micropool": linux_launcher_inputs,
            "linux:tst-swap-micropool-server": linux_launcher_inputs,
            "linux:tst-swap-micropool-console": linux_launcher_inputs,
            "linux:tst-swap-micropool-setup": linux_launcher_inputs,
            "windows:mp-micropool-server.exe": sorted(build_inputs + ["src/server_main.cpp"]),
            "windows:mp-micropool-console.exe": sorted(build_inputs + ["src/console_main.cpp"]),
            "windows:tst-swap-micropool.cmd": windows_launcher_inputs,
            "windows:tst-swap-micropool-server.cmd": windows_launcher_inputs,
            "windows:tst-swap-micropool-console.cmd": windows_launcher_inputs,
            "windows:tst-swap-micropool-setup.cmd": windows_launcher_inputs,
        },
        "manifest_self_exclusion": ["MANIFEST.json", "SHA256SUMS"],
        "excluded_prefixes": list(EXCLUDED_SOURCE_PREFIXES),
        "notes": [
            "Complete source, build configuration, vendored dependencies, tests, packaging recipes and operator documentation needed to build and verify the packages.",
            "docs/receipts/ evidence is excluded from the corresponding-source archive and remains in the development repository.",
        ],
        "qualification_limitations": QUALIFICATION_LIMITATIONS,
    }
    internal = dict(entries)
    internal["MANIFEST.json"] = ((json.dumps(manifest, indent=2, sort_keys=True) + "\n").encode("utf-8"), 0o644)
    internal["SHA256SUMS"] = (sums_text(internal).encode("utf-8"), 0o644)
    prefixed = {"tst-swap-micropool/" + name: value for name, value in internal.items()}
    write_tar_zst(output, prefixed, epoch)
    return manifest


def build_dist(repo, out_dir, server_bin, console_bin, windows_binaries_dir,
               commit, epoch, toolchain_info, allow_dirty, skip_linux=False):
    out = Path(out_dir)
    if out.exists() and any(out.iterdir()):
        raise ValueError("output directory is not empty: %s" % out)
    out.mkdir(parents=True, exist_ok=True)
    linux_info = {"status": "NOT BUILT", "reason": "Linux package was not built in this invocation."}
    if not skip_linux:
        linux_archive = out / LINUX_ARCHIVE
        linux_manifest = build_linux_package(repo, server_bin, console_bin, linux_archive,
                                             commit, epoch, toolchain_info)
        linux_info = {
            "status": "BUILT",
            "name": linux_archive.name,
            "sha256": sha_file(linux_archive),
            "bytes": linux_archive.stat().st_size,
            "format": linux_manifest["format"],
            "files": len(linux_manifest["files"]),
            "binary_sha256": {name: record["sha256"] for name, record in linux_manifest["binaries"].items()},
        }
    source_archive = out / SOURCE_ARCHIVE
    source_manifest = build_source_archive(repo, source_archive, commit, epoch, toolchain_info)
    windows_info = {"status": "NOT BUILT", "reason": WINDOWS_BLOCKER}
    if windows_binaries_dir:
        windows_archive = out / WINDOWS_ARCHIVE
        windows_manifest = build_windows_package(
            repo, windows_binaries_dir, windows_archive, commit, epoch, toolchain_info)
        windows_info = {
            "status": "BUILT",
            "name": windows_archive.name,
            "sha256": sha_file(windows_archive),
            "bytes": windows_archive.stat().st_size,
            "format": windows_manifest["format"],
            "files": len(windows_manifest["files"]),
            "binary_sha256": {
                name: record["sha256"]
                for name, record in windows_manifest["binaries"].items()
            },
        }
    external_source_manifest = dict(source_manifest)
    external_source_manifest["archive"] = {
        "name": source_archive.name,
        "sha256": sha_file(source_archive),
        "bytes": source_archive.stat().st_size,
    }
    (out / "corresponding-source.manifest.json").write_text(
        json.dumps(external_source_manifest, indent=2, sort_keys=True) + "\n", encoding="utf-8")
    receipt = {
        "format": "tst-micropool-release-001-build-receipt-v1",
        "product": PRODUCT,
        "version": VERSION,
        "release_candidate": {"milestone": RELEASE_MILESTONE, "public_release": False},
        "source_commit": commit,
        "source_date_epoch": epoch,
        "source_dirty": allow_dirty,
        "generated_utc": generated_time(epoch),
        "toolchain": toolchain_info,
        "linux_package": linux_info,
        "windows_package": windows_info,
        "source_archive": {
            "name": source_archive.name,
            "sha256": sha_file(source_archive),
            "bytes": source_archive.stat().st_size,
            "format": source_manifest["format"],
            "files": len(source_manifest["files"]),
        },
        "smoke": {
            "status": "NOT RUN (run tools/verify_release.py --smoke)",
            "limit": "essential package smoke only; capped at five minutes",
        },
        "notes": [
            "Draft release prepared for owner review; no release signing key was used and no public release was published by packaging.",
            "A platform package is BUILT only when its corresponding inputs were supplied; otherwise see that package's status/reason.",
        ],
    }
    (out / "build-receipt.json").write_text(
        json.dumps(receipt, indent=2, sort_keys=True) + "\n", encoding="utf-8")
    names = sorted(p.name for p in out.iterdir() if p.is_file() and p.name != "SHA256SUMS")
    (out / "SHA256SUMS").write_text(
        "".join("%s  %s\n" % (sha_file(out / name), name) for name in names), encoding="utf-8")
    return receipt


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--repo", type=Path, default=Path(__file__).resolve().parents[1])
    parser.add_argument("--linux-build-dir", type=Path,
                        help="directory containing mp-micropool-server and mp-micropool-console")
    parser.add_argument("--server-bin", type=Path)
    parser.add_argument("--console-bin", type=Path)
    parser.add_argument("--windows-binaries-dir", type=Path,
                        help="directory containing native Windows mp-micropool-server.exe and mp-micropool-console.exe")
    parser.add_argument("--skip-linux", action="store_true",
                        help="build only the source archive and Windows package (for a native Windows host)")
    parser.add_argument("--out", type=Path, default=Path(__file__).resolve().parents[1] / "dist")
    parser.add_argument("--commit", help="source commit identity (default: git HEAD)")
    parser.add_argument("--source-date-epoch", type=int)
    parser.add_argument("--allow-dirty", action="store_true",
                        help="development/test packaging from a dirty tracked tree")
    args = parser.parse_args(argv)
    repo = args.repo.resolve()
    try:
        commit = args.commit or os.environ.get("TST_MICROPOOL_COMMIT") or git(repo, "rev-parse", "HEAD").strip()
        epoch = args.source_date_epoch
        if epoch is None:
            env_epoch = os.environ.get("SOURCE_DATE_EPOCH")
            epoch = int(env_epoch) if env_epoch else int(git(repo, "show", "-s", "--format=%ct", commit).strip())
        dirty = bool(git(repo, "status", "--porcelain", "--untracked-files=no").strip())
        if dirty and not args.allow_dirty:
            raise ValueError("tracked working tree is dirty; commit first or use --allow-dirty for development tests")
        server = args.server_bin
        console = args.console_bin
        if args.linux_build_dir:
            server = server or args.linux_build_dir / "mp-micropool-server"
            console = console or args.linux_build_dir / "mp-micropool-console"
        if not args.skip_linux and (not server or not console):
            raise ValueError("supply --linux-build-dir or both --server-bin and --console-bin")
        if args.skip_linux and not args.windows_binaries_dir:
            raise ValueError("--skip-linux requires --windows-binaries-dir")
        receipt = build_dist(repo, args.out, server, console, args.windows_binaries_dir,
                             commit, epoch, toolchain(), bool(dirty or args.allow_dirty),
                             skip_linux=args.skip_linux)
        print(json.dumps({
            "status": "PASS",
            "out": str(args.out.resolve()),
            "source_commit": commit,
            "source_date_epoch": epoch,
            "linux_package": receipt["linux_package"],
            "windows_package": receipt["windows_package"],
            "source_archive": receipt["source_archive"],
        }, indent=2, sort_keys=True))
        return 0
    except Exception as exc:
        print("package_release error: %s" % exc, file=sys.stderr)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
