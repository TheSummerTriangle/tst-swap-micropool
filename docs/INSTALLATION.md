<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# Installation

TST Swap MicroPool is a folder you extract. There is no installer, no service
and nothing to configure system-wide. Your configuration and SQLite database
paths are chosen by you.

> [!NOTE]
> **0.1.0-early-access** is an unsigned preview, not production-ready; open gates are in [RELEASE-GATES.md](RELEASE-GATES.md).
> To build from source instead, see [DISTRIBUTION.md](DISTRIBUTION.md).

## Download

| Platform | Package |
|---|---|
| Linux x86_64 | **[tst-swap-micropool-linux-x86_64.tar.zst](https://github.com/TheSummerTriangle/tst-swap-micropool/releases/download/v0.1.0-early-access/tst-swap-micropool-linux-x86_64.tar.zst)** |
| Windows x64 | **[tst-swap-micropool-win64.zip](https://github.com/TheSummerTriangle/tst-swap-micropool/releases/download/v0.1.0-early-access/tst-swap-micropool-win64.zip)** |

`SHA256SUMS`, the provenance ZIP (build receipt, source manifest, verification reports) and the corresponding source are on the [release page](https://github.com/TheSummerTriangle/tst-swap-micropool/releases/tag/v0.1.0-early-access).
Each package also contains its own `SHA256SUMS` and `manifest.json`.

## Requirements

| | |
|---|---|
| **OS** | Linux x86_64 (Release CI complete suite and package smoke) or native Windows x64 (native MSVC Release build, essential regression checks and package smoke); see platform limitations below |
| **CPU** | CPU-only share verification; no GPU or CUDA toolkit |
| **Storage** | Embedded SQLite database path writable when persistence is enabled |
| **Network** | Loopback default. Mainnet requires an operator-run local synchronized Swap daemon on loopback and a persistent listening port (loopback default, or explicit private RFC1918 LAN opt-in). Plain TCP without TLS/authentication; never expose to the internet |
| **Also needed** | Only your public Swap receiving address. Never enter a private key, seed, wallet password or recovery phrase |

## Verify the package

Compare the SHA-256 of the downloaded archive with the release
[`SHA256SUMS`](https://github.com/TheSummerTriangle/tst-swap-micropool/releases/download/v0.1.0-early-access/SHA256SUMS). If it differs,
delete it and download it again.

```sh
sha256sum tst-swap-micropool-linux-x86_64.tar.zst
```

```powershell
Get-FileHash .\tst-swap-micropool-win64.zip -Algorithm SHA256
```

The packages are unsigned in this Early Access release; no production signing
key exists. Inside each package, `SHA256SUMS` and `manifest.json` cover every
file.

## Extract

```sh
mkdir tst-swap-micropool
tar --zstd -xf tst-swap-micropool-linux-x86_64.tar.zst -C tst-swap-micropool
cd tst-swap-micropool
sha256sum -c SHA256SUMS
./tst-swap-micropool --help
```

```powershell
Expand-Archive .\tst-swap-micropool-win64.zip -DestinationPath tst-swap-micropool
cd tst-swap-micropool
.\tst-swap-micropool.cmd --help
```

Keep the program files together in one folder; launchers resolve the matching
executables beside themselves.

## First run

```sh
./tst-swap-micropool setup --config micropool-config.json
./tst-swap-micropool launch --config micropool-config.json
```

On Windows use the matching `.cmd` launchers
(`tst-swap-micropool.cmd setup|launch|server|monitor`). `launch` owns the
server as a child and presents the native Mocha console in the same terminal;
closing that terminal stops the pool gracefully. The standalone `server` and
`monitor` commands remain available.

Open the read-only monitor separately using the snapshot path in the
configuration:

```sh
./tst-swap-micropool monitor --snapshot micropool-telemetry.json
```

The wizard writes local JSON only, starts nothing, and supports mock/test,
live-isolated testnet/fakechain and explicit mainnet opt-in. Mainnet requires
your own synchronized mainnet daemon, durable SQLite persistence, an explicit
persistent listening port and, if needed, deliberate private LAN opt-in. See
[MAINNET-DEPLOYMENT.md](MAINNET-DEPLOYMENT.md) before any cutover.

## Update

Download and verify the new package, extract it to a new folder and run it.
Your configuration and SQLite database are separate files you choose; back up
the database before schema-changing upgrades. The v4 to v5 schema migration is
one-way, so preserve a verified backup for rollback.

## Remove

Stop the server, then delete the extracted folder. Delete your configuration,
SQLite database/WAL files and telemetry snapshot separately if you no longer
need them. The pool installs no service and changes no system files by itself.

## Platform support and limitations

- **Linux x86_64:** primary qualified development platform. Release CI runs the
  complete test suite; the package is integrity-verified and smoke-tested.
- **Windows x64:** native MSVC x64 Release build, essential Windows regression
  checks and native package smoke pass. Interactive Mocha console input/display
  is exercised under ConPTY. Full **MP-007B W-1..W-3** Windows qualification
  remains open; see
  [DISTRIBUTION.md](DISTRIBUTION.md#windows-portability-status-and-remaining-blockers).
- **Open gates:** MP-011 seven-day endurance, restart/reorg/failure drills,
  physical power-loss qualification and the operator production gate are
  **OPEN / NOT RUN**. The release is unsigned and not production-ready. All
  previously open gates in [RELEASE-GATES.md](RELEASE-GATES.md) remain as
  recorded.
