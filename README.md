<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
<p align="center">
  <img src="docs/assets/showcase/banner.svg" alt="TST Swap MicroPool. The geometric TST mark beside the product name." width="100%">
</p>

<p align="center">
  <strong>Self-hosted solo mining for Swap (XWP).</strong><br>
  A native personal pool for your own node, built to pair with TST Swap Miner.<br>
  Open source, no account, no cloud, no developer fee.
</p>

<p align="center">
  <a href="#download"><strong>Download</strong></a> &nbsp;·&nbsp;
  <a href="#quick-start">Quick start</a> &nbsp;·&nbsp;
  <a href="docs/README.md">Documentation</a> &nbsp;·&nbsp;
  <a href="https://github.com/TheSummerTriangle/tst-swap-miner">TST Swap Miner</a>
</p>

> [!IMPORTANT]
> **Early Access preview — not production-ready.** TST Swap MicroPool 0.1.0
> Linux x86_64 and Windows x64 packages are unsigned, built from the same
> verified source revision, and prepared as a draft release pending owner
> approval. MP-007B
> W-1..W-3 Windows qualification and MP-011 endurance, restart/reorg/failure and
> power-loss gates remain open. Mainnet is an explicit self-hosted solo-pool
> opt-in. The mining protocol is plain TCP without TLS or authentication;
> never expose the listener to the internet. See
> [release notes](docs/RELEASE-NOTES-0.1.0.md) and
> [release gates](docs/RELEASE-GATES.md).

## Download

**TST Swap MicroPool 0.1.0 Early Access** — Linux x86_64, Windows x64 and
corresponding source from the same verified source revision.

- **[Linux x86_64](https://github.com/TheSummerTriangle/tst-swap-micropool/releases/download/v0.1.0-early-access/tst-swap-micropool-linux-x86_64.tar.zst)**: `tst-swap-micropool-linux-x86_64.tar.zst`
- **[Windows x64](https://github.com/TheSummerTriangle/tst-swap-micropool/releases/download/v0.1.0-early-access/tst-swap-micropool-win64.zip)**: `tst-swap-micropool-win64.zip`
- **[Corresponding source](https://github.com/TheSummerTriangle/tst-swap-micropool/releases/download/v0.1.0-early-access/tst-swap-micropool-corresponding-source.tar.zst)**: `tst-swap-micropool-corresponding-source.tar.zst`

Verify against release
[SHA256SUMS](https://github.com/TheSummerTriangle/tst-swap-micropool/releases/download/v0.1.0-early-access/SHA256SUMS)
and in-package checksums:
[corresponding-source.manifest.json](https://github.com/TheSummerTriangle/tst-swap-micropool/releases/download/v0.1.0-early-access/corresponding-source.manifest.json),
[build-receipt.json](https://github.com/TheSummerTriangle/tst-swap-micropool/releases/download/v0.1.0-early-access/build-receipt.json),
[release page](https://github.com/TheSummerTriangle/tst-swap-micropool/releases/tag/v0.1.0-early-access).

## Features

- **Self-hosted solo architecture.** Your miners, pool and node; no account, payout engine, cloud or developer fee.
- **Exact consensus verification.** Cuckaroo29s cycles, exact 128-bit targets and v11 template/block construction, cross-checked against an official Swap oracle and Python checks.
- **Strict daemon bridge.** Bounded JSON-RPC polling with readiness, tip-authority, freshness and reorg rules on a dedicated worker.
- **Durable, bounded ledger.** SQLite WAL ledger for candidates, submissions, attempts and reconciliation, with crash recovery, no blind retry and fail-closed limits.

## Architecture

<p align="center">
  <img src="docs/assets/showcase/architecture.svg" alt="Architecture diagram: TST Swap Miner to TST Swap MicroPool over the legacy pool protocol; MicroPool to a local Swap daemon over JSON-RPC; the daemon to the Swap network." width="100%">
</p>

TST Swap Miner speaks the legacy MicroPool protocol; TST Swap MicroPool verifies
shares on CPU, manages templates and jobs, builds block candidates and
reconciles the block lifecycle. Your local Swap daemon is the only boundary to
the Swap network. The pool needs a public receiving address, never a private
key. See [architecture](docs/ARCHITECTURE.md).

## The Mocha console

<p align="center">
  <img src="docs/assets/showcase/console.png" alt="The TST Swap MicroPool Mocha console MOCK preview: TST text mark, overview and graph-rate panel, and status fields in Catppuccin Mocha colors." width="86%">
</p>

<p align="center">
  <sub>Illustrative MOCK render from synthetic fixture data, not a measurement.</sub>
</p>

The headless server can write a local read-only telemetry snapshot for
`mp-micropool-console`, in the same Catppuccin Mocha palette and TST text mark
as TST Swap Miner. The monitor is read-only; the setup wizard writes local JSON
without starting anything. See the [console guide](docs/CONSOLE.md).

## Performance

One controlled five-minute mainnet observation (MP-010B) used the same Windows
RTX 3080 12 GB miner, GPU, driver and loopback mainnet daemon (difficulty 8)
across two ~300 s windows:

| Measurement | Original MicroPool | TST Swap MicroPool |
|---|---:|---:|
| Miner share RTT mean (p95 / max) | 13.397 ms (21 / 29 ms) | 0.441 ms (1.0 / 1.0 ms) |
| Pool resident memory mean (max) | 153,523 kB (159,852 kB) | 8,554 kB (8,712 kB) |
| Pool CPU mean (% of one logical core) | 6.296% | 16.745% |
| Shares accepted in window | 128 / 128 | 136 / 136 |
| Miner rolling graph rate mean | 13.745 g/s | 13.671 g/s (-0.54%) |
| Blocks | 17 `BLOCK FOUND` log lines | 13 new confirmed, 0 rejected/unknown/orphaned |
| Pool errors | 0 error lines | 0 warnings/errors |

`g/s` is completed Cuckaroo29s graphs per second. This is one five-minute
observation, not a benchmark campaign or qualification. Block discovery is
probabilistic; the new pool used more CPU and ~17.9x less resident memory on
mean. Method and single-host MP-007 results:
[performance](docs/PERFORMANCE.md) and
[release notes](docs/RELEASE-NOTES-0.1.0.md).

## Quick start

Extract a verified package, then run setup, the server and the monitor in
another terminal.

**Linux**

```sh
./tst-swap-micropool setup --config micropool-config.json
./tst-swap-micropool server --config micropool-config.json
# In another terminal:
./tst-swap-micropool monitor --snapshot micropool-telemetry.json
```

**Windows (PowerShell)**

```powershell
.\tst-swap-micropool.cmd setup --config micropool-config.json
.\tst-swap-micropool.cmd server --config micropool-config.json
# In another terminal:
.\tst-swap-micropool.cmd monitor --snapshot micropool-telemetry.json
```

The wizard writes local JSON and never asks for a private key or seed. Mock mode
uses packaged fixtures; mainnet is option `3` and requires a synchronized
mainnet daemon, durable persistence and a persistent listen port. Read
[mainnet deployment](docs/MAINNET-DEPLOYMENT.md) before cutover. See
[installation](docs/INSTALLATION.md) for verification and
[distribution](docs/DISTRIBUTION.md) for a source build.

## Documentation

Start with the [documentation index](docs/README.md). Operator guides:
[installation](docs/INSTALLATION.md), [quick start](docs/QUICK-START.md),
[release notes](docs/RELEASE-NOTES-0.1.0.md),
[mainnet deployment](docs/MAINNET-DEPLOYMENT.md),
[server configuration](docs/SERVER-CONFIGURATION.md) and
[Mocha console](docs/CONSOLE.md). Reference:
[architecture](docs/ARCHITECTURE.md), [performance](docs/PERFORMANCE.md),
[release gates](docs/RELEASE-GATES.md) and
[license audit](docs/LICENSE-AUDIT.md). Questions and bugs:
[open an issue](https://github.com/TheSummerTriangle/tst-swap-micropool/issues)
with version, OS, command and sanitised logs; never share private keys, seed
words or wallet secrets.

## TST Swap Miner

[TST Swap Miner](https://github.com/TheSummerTriangle/tst-swap-miner) is the
companion GPU miner for Windows and Linux: zero developer fee, a Mocha console
and the same TST identity. Both share the legacy MicroPool wire protocol; see
its [MicroPool guide](https://github.com/TheSummerTriangle/tst-swap-miner/blob/main/docs/MICROPOOL.md).

## License

TST Swap MicroPool is licensed under **GPL-3.0-or-later**; see [LICENSE](LICENSE).
The no-developer-fee policy is project policy, not an extra restriction on GPL
rights. Upstream components keep their own licenses: see the
[license audit](docs/LICENSE-AUDIT.md).

<p align="center">
  <img src="docs/assets/showcase/mark.svg" alt="" width="36"><br>
  <sub>Made by The Summer Triangle. Copyright © 2026 TST Swap MicroPool contributors.</sub>
</p>
