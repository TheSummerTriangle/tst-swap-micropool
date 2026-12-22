<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# Installation

TST Swap MicroPool is a folder you extract. There is no installer, no service and nothing to configure system-wide.
You choose where your configuration and database live.

> [!NOTE]
> **0.1.0-early-access** is an unsigned preview, not production-ready; open gates are in [Release gates](RELEASE-GATES.md).
> To build from source instead, see [Distribution](DISTRIBUTION.md).

## Download

- **[Linux x86_64: tst-swap-micropool-linux-x86_64.tar.zst](https://github.com/TheSummerTriangle/tst-swap-micropool/releases/download/v0.1.0-early-access/tst-swap-micropool-linux-x86_64.tar.zst)**
- **[Windows x64: tst-swap-micropool-win64.zip](https://github.com/TheSummerTriangle/tst-swap-micropool/releases/download/v0.1.0-early-access/tst-swap-micropool-win64.zip)**

`SHA256SUMS`, the provenance ZIP (build receipt, source manifest, verification reports) and the corresponding source are on the [release page](https://github.com/TheSummerTriangle/tst-swap-micropool/releases/tag/v0.1.0-early-access).
Each package also contains its own `SHA256SUMS` and `manifest.json`.

## Requirements

| | |
|---|---|
| **Operating system** | Linux x86_64 or Windows x64. Platform status is under [Platform support](#platform-support) |
| **CPU** | Share verification runs on the CPU. No GPU or CUDA toolkit |
| **Swap node (mainnet)** | Your own official Swap node, **running and fully synchronized on this computer**. Not needed for Mock mode. See [Set up your Swap node](https://github.com/TheSummerTriangle/tst-swap-micropool/blob/main/docs/NODE-SETUP.md) |
| **Disk (mainnet)** | The node's blockchain is about **49 GB** today and grows; keep **100 GB or more free** on an SSD for it ([details](https://github.com/TheSummerTriangle/tst-swap-micropool/blob/main/docs/NODE-SETUP.md#storage-and-sync-time)). The pool's own database is small and needs a writable folder |
| **Network** | Mainnet uses a fixed listening port: loopback by default, or a private home or office network address you opt in to. The mining protocol is plain TCP with no TLS or authentication, so never expose it to the internet |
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

Run `setup`, then `launch`. The [Quick start](QUICK-START.md) walks through both.
For mainnet, [set up your Swap node](https://github.com/TheSummerTriangle/tst-swap-micropool/blob/main/docs/NODE-SETUP.md) first, then read [Mainnet deployment](MAINNET-DEPLOYMENT.md).
On Windows, use the matching `.cmd` launcher (`tst-swap-micropool.cmd setup|launch|server|monitor`).

## Update

Download and verify the new package, extract it to a new folder and run it.
Your configuration and database are separate files you choose. Back up the database before an upgrade that changes its schema:
the migration from schema v4 to v5 is one-way, so keep a verified backup for rollback.

## Remove

Stop the pool, then delete the extracted folder. Delete your configuration, database files (`.db`, `-wal`, `-shm`) and telemetry snapshot separately if you no longer need them.
The pool installs no service and changes no system files. Your Swap node and its blockchain are separate and are not touched.

## Platform support

| Platform | Status |
|---|---|
| **Linux x86_64** | The primary platform. Release CI runs the complete test suite, and the package is integrity-verified and smoke-tested. |
| **Windows x64** | Native build, essential regression checks and package smoke pass. Full Windows qualification is still open; see [Distribution](DISTRIBUTION.md#windows-portability-status-and-remaining-blockers). |

Still open: seven-day endurance, restart, reorganization and failure drills, and physical power-loss qualification. The release is unsigned and not production-ready. See [Release gates](RELEASE-GATES.md).
