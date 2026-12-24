<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# Distribution and native Windows portability

Status: **0.1.0-early-access Early Access, published as an unsigned pre-release.** Linux x86_64 and native Windows x64 packages are built from the
same verified source revision, with a corresponding-source archive, manifests
and SHA-256 checksums. Full Windows qualification, seven-day endurance and the
previously open gates remain as recorded in [RELEASE-GATES.md](RELEASE-GATES.md).
This document describes the distribution contract.

## Package identity and layout

Names follow the TST Swap Miner convention:

| Artifact | Platform | Status in 0.1.0-early-access |
|---|---|---|
| `tst-swap-micropool-linux-x86_64.tar.zst` | Linux x86_64 | Built from the release source revision, integrity-verified and smoke-tested |
| `tst-swap-micropool-win64.zip` | Windows x64 | Built natively with MSVC x64 from the same release source revision, smoke-tested, unsigned |
| `tst-swap-micropool-corresponding-source.tar.zst` | Source | Built alongside the packages with `MANIFEST.json` + `SHA256SUMS` |
| `corresponding-source.manifest.json` | Metadata | External source manifest with archive hash |
| `build-receipt.json` | Metadata | Source commit, toolchain, hashes and per-package status |
| `SHA256SUMS` | Metadata | Sorted hashes of every file in the release directory (self-excluded) |

Each binary package is a flat, self-contained folder (no installer, service or
system-wide changes) and contains:

- headless server: `mp-micropool-server` (`.exe` on Windows);
- Mocha console and setup wizard: `mp-micropool-console` (`.exe` on Windows);
- launchers: `tst-swap-micropool`, `tst-swap-micropool-server`,
  `tst-swap-micropool-console`, `tst-swap-micropool-setup` (`.cmd` wrappers on
  Windows, plus the `tst-swap-micropool-launch.ps1` helper used by `launch`);
- retained mock fixtures under `fixtures/` for a daemon-free mock smoke;
- operator documentation under `docs/` and a package `README-LINUX.md` or
  `README-WINDOWS.md`;
- licenses: `LICENSE` (GPL-3.0-or-later), `LICENSE.yyjson` (MIT),
  `LICENSE.blake2` (CC0-1.0), `LICENSE.tromp` (Tromp GPL-2.0-or-later / FAIR
  MINING notice text) and `LICENSE.sqlite` (SQLite public-domain notice);
- `manifest.json` with `manifest_self_exclusion: ["manifest.json",
  "SHA256SUMS"]`, source commit, toolchain, binary hashes, component list,
  target platform and qualification limitations;
- `SHA256SUMS` covering `manifest.json` and every payload file.

The unified launcher supports `launch`, `setup`, `monitor`/`console`, `server`,
`--help` and `--version`. `launch` is the canonical one-terminal experience: it
owns the headless server as a child, routes raw server output to the diagnostic
log and presents the native Mocha console in the same terminal. Unknown
arguments pass through to the headless server so existing server flags work
unchanged. Direct `mp-micropool-*` executable names remain available and
documented.

## Build and verify

From a clean tracked worktree at the release commit on Linux:

```sh
cmake -S . -B build-release -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=OFF
cmake --build build-release --parallel
python3 tools/package_release.py \
  --linux-build-dir build-release \
  --out dist
python3 tools/verify_release.py \
  --dist dist --platform linux --smoke --expect-commit "$(git rev-parse HEAD)"
```

`tools/package_release.py` refuses a dirty tracked tree unless `--allow-dirty`
is supplied for development tests, and refuses a non-empty output directory.
`tools/verify_release.py` is integrity-only unless `--smoke` is supplied; smoke
tests run only on a matching native host. A second clean output directory can
be compared byte-for-byte with:

```sh
python3 tools/verify_release.py \
  --dist dist --compare-with /path/to/other-dist
```

The Linux package smoke is intentionally short and capped at five minutes by
the operator command (`timeout 300`); it covers checksums, launcher/help/version
dispatch, the configuration wizard, a loopback mock server using packaged
fixtures, one read-only console snapshot render and clean shutdown. It does not
mine, contact a daemon, bind production ports, run benchmarks or replace the
normal CTest suite.

### Native Windows build and packaging

On a native Windows host with MSVC x64, CMake, Python 3 and `zstd` (all present
on GitHub's `windows-latest` runner; no paid infrastructure or offline production access):

```powershell
cmake -S . -B build -A x64 -DCMAKE_BUILD_TYPE=Release
cmake --build build --config Release --parallel 4
python tools/package_release.py --skip-linux `
  --windows-binaries-dir build/Release --out dist-windows
python tools/verify_release.py --dist dist-windows --platform windows `
  --smoke --expect-commit (git rev-parse HEAD)
```

`tools/package_release.py --skip-linux` selects the native Windows executable
directory (`mp-micropool-server.exe`, `mp-micropool-console.exe`, optional
runtime `.dll` files), emits the deterministic ZIP with `.cmd` launchers,
licenses, documentation, fixtures, manifest and checksums, and builds the
corresponding-source archive. `tools/verify_release.py --platform windows
--smoke` verifies checksums, manifest/self-exclusion, source-commit binding and
corresponding-source coverage, then runs a short native smoke on the extracted
ZIP: package checksums, `.cmd` launcher help/version dispatch, setup wizard
save/overwrite, loopback mock server with packaged fixtures under a native
pseudoconsole, one read-only console snapshot render and clean Ctrl+C
shutdown. `tests/check_windows_packaging.py` runs the deterministic ZIP,
verifier and smoke contract in normal Windows CTest. The Windows CI job
`windows-release` performs these steps natively, runs the essential Windows
regression subset and uploads the release artifact.

For the release, Linux and Windows packages are recorded against the
same verified source revision; the combined release `build-receipt.json` and
`SHA256SUMS` bind both platform packages and the corresponding source archive.

## Determinism controls

- fixed `SOURCE_DATE_EPOCH` (default: source commit timestamp; overridable via
  environment/flag), fixed archive member order;
- fixed TAR metadata (`mtime`, uid/gid `0`, empty user/group, canonical
  permissions, no directory/link/special members), single-threaded `zstd -19`;
- fixed ZIP timestamps (`1980-01-01 00:00:00`), POSIX canonical permissions,
  sorted names and explicit deflate level;
- deterministic JSON manifests (sorted keys, no current-time fields; the
  generated timestamp is derived from `SOURCE_DATE_EPOCH`);
- Python standard library only; no network fetch during package or verify;
- source archive is built from the tracked source tree and excludes
  `docs/receipts/` evidence (not required to build), recorded explicitly in
  `excluded_prefixes`; the public source snapshot also excludes internal
  development references and personal machine details from distributable
  documentation.

## Verification and provenance

- `tools/package_release.py` records exact source commit, binary SHA-256/bytes,
  ELF `NEEDED` libraries and glibc symbol floor, toolchain versions and package
  hashes.
- `tools/verify_release.py` verifies top-level checksums, package/source
  manifest coverage and self-exclusion, executable bits, required payload,
  source-commit binding and corresponding-source executable coverage.
- `tests/check_packaging.py` runs a short package-contract test in normal CTest:
  two builds from the same inputs must have identical archive hashes, and the
  extracted Linux package must pass the bounded smoke.
- The packages are **unsigned**; no production signing key was generated or
  used.

## Windows portability status and remaining blockers

Implemented and exercised natively:

- Winsock/WSAPoll server and daemon HTTP transport, including terminal
  HUP/ERR/EOF handling and the loopback TCP socket-pair owner wakeup; essential
  native checks cover `mp-server-core`, `mp-server-wire`,
  `mp-server-transport`, `mp-server-limits`, `mp-server-retained-sink`,
  `mp-server-owner-wake`, `mp-daemon-rpc`, `mp-mp006-r3-partial-write` and
  `mp-exclusive-lock`.
- Native Windows console display (UTF-8 output code page, enabled VT/ANSI
  processing, terminal width clamp) and interactive keyboard input for the
  Mocha monitor (raw console key events, Ctrl+C/Ctrl+Break handling, terminal
  mode and code-page restoration); `mp-windows-console-cli` drives the real
  executable through a ConPTY session, sends A/H/Q keys, verifies ANSI/text
  display, preference persistence and monitor-exit independence.
- Atomic preference/configuration/telemetry replacement on Windows
  (`MoveFileExA` replace-existing), setup wizard save/overwrite, all `.cmd`
  launchers and the deterministic Windows ZIP builder/verifier.
- Native MSVC x64 Release build of the core library, server, console and all
  C++ test targets with `/W4 /permissive- /utf-8`; native Windows CI run green.

Remaining blockers (explicit, not waived):

1. **Full Windows qualification is still open.** The release
   delivers a native Release build and essential Windows regression checks.
   A clean Debug build, warning-free review, full all-C++-target Windows CTest
   execution, MSVC-compatible sanitizer/qualification runs where applicable,
   and independent receipt review remain open. POSIX-only Python harnesses
   are intentionally not registered on Windows; Windows has its own native
   console and packaging checks.
2. **Release signing remains HOLD.** The 0.1.0-early-access artifacts are unsigned; no release signing key exists.
3. **Endurance and production qualification remain OPEN / NOT RUN.** Seven-day endurance, restart/reorg/failure
   drills, physical power-loss and the operator production gate were not run.
4. All previously open protocol/persistence/performance gates remain recorded
   in [RELEASE-GATES.md](RELEASE-GATES.md).

No paid infrastructure, GPU lease, offline production access or production mining
disturbance was involved; the Windows runner was GitHub-hosted
`windows-latest`.

## Gates and release boundary

The 0.1.0-early-access release preparation, with its Linux packaging and native
Windows portability work, does **not close**:

- full Windows qualification (see blockers above);
- seven-day endurance, restart/reorg/failure drills, physical power-loss
  or production qualification (**OPEN / NOT RUN**);
- release signing/key custody (design only; no key generated);
- any previously open protocol/persistence/performance gate in
  [RELEASE-GATES.md](RELEASE-GATES.md).

See [INSTALLATION.md](INSTALLATION.md) and [QUICK-START.md](QUICK-START.md) for
operator steps. Historical evidence is in `docs/receipts/mp-010c/` and
`docs/receipts/mp-010d/` (private provenance archive); release asset hashes and verification are recorded in
the release assets and `build-receipt.json`.

## Release link maintenance

The GitHub release page is the authoritative download location. Keep
version-specific links in `README.md`, `docs/INSTALLATION.md`,
`docs/RELEASE-NOTES-0.1.0.md` and `packaging/README-*.md` so every published
package remains reproducible. Do not use `releases/latest/download` while only
pre-releases exist.

Before publishing a release:

1. Build and verify both platform packages, the corresponding source and the
   provenance archive; publish them under the new tag.
2. Update the release tag in `README.md`, `docs/INSTALLATION.md`,
   `docs/RELEASE-NOTES-0.1.0.md` and `packaging/README-*.md`. The validation
   script reads the current tag from `README.md` and rejects outdated tags
   elsewhere.
3. Run `python3 -I docs/showcase-001/check_showcase.py` and
   `python3 -I tools/check_public_links.py --online` with a GitHub token.
4. Confirm the release is marked pre-release for Early Access (or latest stable
   for 1.0), that all five assets exist, and that the companion-product link is
   intact.
5. For 1.0, update the Early Access and qualification wording in the README,
   release notes and release gates before publishing as a stable release.
