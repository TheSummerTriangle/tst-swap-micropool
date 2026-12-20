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
  <a href="#status"><strong>Status</strong></a> &nbsp;·&nbsp;
  <a href="#download"><strong>Download</strong></a> &nbsp;·&nbsp;
  <a href="#the-mocha-console">Console</a> &nbsp;·&nbsp;
  <a href="#architecture">Architecture</a> &nbsp;·&nbsp;
  <a href="#quick-start">Quick start</a> &nbsp;·&nbsp;
  <a href="docs/README.md">Documentation</a> &nbsp;·&nbsp;
  <a href="https://github.com/TheSummerTriangle/tst-swap-miner">TST Swap Miner</a>
</p>

> [!IMPORTANT]
> **Early Access preview — not production-ready.** TST Swap MicroPool 0.1.0
> Early Access packages for Linux x86_64 and Windows x64 are prepared from the
> same verified source revision as a draft release pending owner approval. They
> are unsigned and not production-ready; full MP-007B W-1..W-3 Windows
> qualification and MP-011 seven-day endurance, restart/reorg/failure and
> physical power-loss gates remain open. Mainnet is an explicit opt-in mode for
> a personal self-hosted solo pool with mandatory durable persistence and daemon
> network identity validation. Mock and isolated testing modes remain loopback
> ephemeral services; mainnet cutover is operator-approved and documented in the
> [mainnet deployment guide](docs/MAINNET-DEPLOYMENT.md). See [Status](#status)
> and [release notes](docs/RELEASE-NOTES-0.1.0.md).

## Status

| Area | Current state |
|---|---|
| Release | 0.1.0 Early Access packages prepared from the same verified source revision (Linux x86_64 and native Windows x64 built, smoke-verified, unsigned); draft release pending owner publication approval |
| Mainnet | Explicit opt-in `--mainnet` mode with `mainnet` daemon nettype/flag validation, mandatory durable persistence and opt-in `submitblock`; stagenet is rejected |
| Network | Mock/live-isolated: loopback IPv4 only, ephemeral port 0. Mainnet: loopback default, explicit persistent port, deliberate RFC1918 private LAN with `--allow-private-lan`; wildcard/public binds are rejected |
| Live paths | Mock/fixture mode, `--live-isolated` against a local `testnet`/`fakechain` daemon, or `--mainnet` against an operator-run mainnet daemon; `--live-submit-blocks` reuses durable submission/reconciliation |
| Platforms | Linux x86_64: CI runs the complete Release suite. Windows x64: native MSVC Release build, essential Windows regression checks and package smoke pass in CI; full MP-007B W-1..W-3 qualification remains open |
| Recovery | SQLite WAL process-crash recovery qualified; physical power loss is not qualified |

The companion miner's [MicroPool guide](https://github.com/TheSummerTriangle/tst-swap-miner/blob/main/docs/MICROPOOL.md)
documents the legacy pool path. This rewrite implements explicit opt-in
mainnet mode for a personal self-hosted solo pool; prepare any cutover with
the [mainnet deployment guide](docs/MAINNET-DEPLOYMENT.md). This remains an
independent native replacement in active Early Access development; it is not
production-ready.

## Architecture

<p align="center">
  <img src="docs/assets/showcase/architecture.svg" alt="Architecture diagram: TST Swap Miner sends jobs and shares to TST Swap MicroPool over the legacy pool protocol; MicroPool talks to a local Swap daemon over JSON-RPC; the daemon connects to the Swap peer-to-peer network." width="100%">
</p>

MicroPool is a personal solo-mining pool you run yourself. It replaces a
third-party pool with a local service between your miner and your own Swap
daemon.

- **TST Swap Miner** solves Cuckaroo29s graphs and speaks the legacy MicroPool
  newline-delimited JSON-RPC protocol.
- **TST Swap MicroPool** verifies shares on CPU with exact arithmetic, manages
  immutable templates and jobs, accounts shares, builds block candidates,
  persists receipts and reconciles the block lifecycle.
- **The local Swap daemon** supplies templates through strict JSON-RPC and is
  the only boundary to the public Swap network. The daemon remains yours; the
  pool never stores private keys or seed words.

The operator supplies a public receiving address, never a private key. There is
no third-party pool, payout engine, account or cloud service. Mock and
isolated testing modes isolate both sides: the miner-facing listener uses
loopback ephemeral ports and the daemon path accepts only isolated
`testnet`/`fakechain` networks. Mainnet mode is an explicit opt-in for a
self-hosted solo pool; it requires an operator-run mainnet daemon on loopback,
durable persistence and a persistent listening port (loopback by default).

## The Mocha console

<p align="center">
  <img src="docs/assets/showcase/console.png" alt="The TST Swap MicroPool Mocha console in a terminal, labeled MOCK preview: TST text mark, session summary, and the pool overview and graph-rate panel with workers, shares, blocks, daemon, persistence and network state in Catppuccin Mocha colors." width="86%">
</p>

<p align="center">
  <sub>Illustrative MOCK render from the console's retained preview output and synthetic fixture <code>tests/fixtures/mp009-snapshot.json</code>.<br>
  No daemon, miner, wallet or GPU was involved, and none of the values is a measurement.</sub>
</p>

The headless server stays headless. When you want a view, it can write a local
read-only telemetry snapshot and `mp-micropool-console` renders it in the same
Catppuccin Mocha palette and TST text mark as TST Swap Miner.

`H` overview, `S` shares and connected miners, `B` block lifecycle, `N` daemon
and network, `P` persistence and storage, `?` help. Preferences `A`, `J`, `V`
and `C` save atomically and reload on the next run. `Q` closes only the
monitor; the pool keeps running. The monitor is read-only and never starts a
listener or changes mining authority.

<p align="center">
  <img src="docs/assets/showcase/console-panels.png" alt="MOCK console shares and network panels: accepted, rejected and stale share counts, server latency, connected miners, daemon synchronization and estimated network values in Catppuccin Mocha colors." width="86%">
</p>

<p align="center">
  <sub>Shares and network panels from the same synthetic MOCK fixture. The network estimates are display-only sample values, not measurements.</sub>
</p>

The console also includes a first-run setup wizard that validates and writes a
local JSON configuration without starting anything. See the
[console guide](docs/CONSOLE.md) and [preview captures](docs/MP-009-CONSOLE-PREVIEWS.md).

## Why MicroPool

- **Self-hosted solo architecture.** Your miners, your pool, your node. No
  account, payout engine, cloud dependency or developer fee.
- **Exact consensus verification.** Cuckaroo29s cycle checking, exact 128-bit
  targets and parsed v11 template and block construction, cross-checked against
  an unmodified official Swap oracle and independent Python checks.
- **Strict daemon bridge.** Bounded JSON-RPC polling with explicit readiness,
  tip-authority, freshness and reorganization rules on a dedicated worker, so
  miner-facing work stays non-blocking.
- **Durable block ledger.** SQLite WAL persistence for candidates, submission
  intentions, attempts, reconciliation evidence and nonce epochs, with
  process-crash recovery, durable deduplication and no blind retry after an
  unknown outcome.
- **Bounded by construction.** Connections, queues, templates, verification
  windows, candidate ledgers and storage all have explicit limits; saturation
  fails closed with diagnostics.
- **Open and auditable.** GPL-3.0-or-later with pinned dependency hashes, no
  Electron, no mandatory GPU runtime and no cloud service.

## Download

**TST Swap MicroPool 0.1.0 Early Access** — unsigned preview release prepared
as a draft pending owner approval. Both packages correspond to the same
verified source revision.

| Platform | Package | Verification |
|---|---|---|
| **Linux** x86_64 | [tst-swap-micropool-linux-x86_64.tar.zst](https://github.com/TheSummerTriangle/tst-swap-micropool/releases/download/v0.1.0-early-access/tst-swap-micropool-linux-x86_64.tar.zst) | `sha256sum` against release `SHA256SUMS` |
| **Windows** x64 | [tst-swap-micropool-win64.zip](https://github.com/TheSummerTriangle/tst-swap-micropool/releases/download/v0.1.0-early-access/tst-swap-micropool-win64.zip) | `Get-FileHash` against release `SHA256SUMS` |
| **Source** | [tst-swap-micropool-corresponding-source.tar.zst](https://github.com/TheSummerTriangle/tst-swap-micropool/releases/download/v0.1.0-early-access/tst-swap-micropool-corresponding-source.tar.zst) | corresponding source for GPL compliance |

Release metadata:
[SHA256SUMS](https://github.com/TheSummerTriangle/tst-swap-micropool/releases/download/v0.1.0-early-access/SHA256SUMS) ·
[corresponding-source.manifest.json](https://github.com/TheSummerTriangle/tst-swap-micropool/releases/download/v0.1.0-early-access/corresponding-source.manifest.json) ·
[build-receipt.json](https://github.com/TheSummerTriangle/tst-swap-micropool/releases/download/v0.1.0-early-access/build-receipt.json) ·
[release page](https://github.com/TheSummerTriangle/tst-swap-micropool/releases/tag/v0.1.0-early-access)

Packages are unsigned; no release signing key exists. See
[installation](docs/INSTALLATION.md), [distribution](docs/DISTRIBUTION.md) and
[release notes](docs/RELEASE-NOTES-0.1.0.md) for verification, limitations and
the measured comparison with the original MicroPool.

## Quick start

From a downloaded package on Linux:

```sh
sha256sum tst-swap-micropool-linux-x86_64.tar.zst
mkdir tst-swap-micropool
tar --zstd -xf tst-swap-micropool-linux-x86_64.tar.zst -C tst-swap-micropool
cd tst-swap-micropool
sha256sum -c SHA256SUMS
./tst-swap-micropool --version
./tst-swap-micropool setup --config micropool-config.json
./tst-swap-micropool server --config micropool-config.json
# In another terminal:
./tst-swap-micropool monitor --snapshot micropool-telemetry.json
```

From a downloaded package on Windows:

```powershell
Get-FileHash .\tst-swap-micropool-win64.zip -Algorithm SHA256
Expand-Archive .\tst-swap-micropool-win64.zip -DestinationPath tst-swap-micropool
cd tst-swap-micropool
.\tst-swap-micropool.cmd --version
.\tst-swap-micropool.cmd setup --config micropool-config.json
.\tst-swap-micropool.cmd server --config micropool-config.json
# In another terminal:
.\tst-swap-micropool.cmd monitor --snapshot micropool-telemetry.json
```

To build from source instead, use CMake 3.20+ and a C++20 compiler. Configure,
build and test fetch nothing from the network and need no GPU toolkit or
running node.

```sh
git clone https://github.com/TheSummerTriangle/tst-swap-micropool.git
cd tst-swap-micropool
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=OFF
cmake --build build --parallel
```

Create a local configuration, then start the headless server:

```sh
./build/mp-micropool-console setup --config micropool-config.json
./build/mp-micropool-server --config micropool-config.json
```

Open the read-only monitor in another terminal using the snapshot path in that
configuration:

```sh
./build/mp-micropool-console --snapshot micropool-telemetry.json
```

The wizard writes local JSON only; it starts nothing, never asks for a private
key or seed, and redacts the public address on the review screen. Mock mode
uses the retained fixtures. Live-isolated mode requires your own local
`testnet`/`fakechain` daemon on loopback. Mainnet is explicit option `3` and
requires your own synchronized mainnet daemon, durable persistence, an explicit
persistent listening port (loopback default) and, if needed, deliberate
private LAN opt-in. See the
[mainnet deployment guide](docs/MAINNET-DEPLOYMENT.md) before any cutover.

## Configuration

The setup wizard writes the same strictly validated schema-v1 JSON accepted by
`mp-micropool-server --config`. Flags after `--config` override loaded values.
A mock-mode command-line example:

```sh
./build/mp-micropool-server --mock-mode --bind 127.0.0.1 --port 0 \
  --fixture-dir tests/fixtures --fixture-height 16276122 \
  --telemetry-snapshot micropool-telemetry.json \
  --persistence-enabled --persistence-database-path micropool.db \
  --log-level info
```

| Option | Purpose |
|---|---|
| `--config PATH` | Strict local JSON configuration; later flags override |
| `--mock-mode` / `--live-isolated` / `--mainnet` | Required and mutually exclusive; fixture mode, isolated testnet/fakechain bridge, or explicit self-hosted mainnet opt-in |
| `--bind` / `--port` | Loopback default `127.0.0.1`; mock/live-isolated require port `0`; mainnet requires a persistent nonzero port and permits literal RFC1918 private LAN only with `--allow-private-lan` |
| `--telemetry-snapshot PATH` | Local read-only snapshot for the monitor; interval with `--telemetry-snapshot-interval-ms` |
| `--persistence-enabled` | Durable SQLite ledger with mandatory WAL and `synchronous=FULL`; mandatory in mainnet |
| `--daemon-expected-nettype` | Live-isolated: `testnet` or `fakechain`; mainnet mode requires `mainnet` and validates daemon nettype/flags every poll |
| `--live-submit-blocks` | Opt-in durable submission and reconciliation; requires persistence and matches the selected isolated or mainnet network scope |
| `--log-level` | `off`, `error`, `warn`, `info` or `debug` |

Every flag, default and validation rule is in
[server configuration](docs/SERVER-CONFIGURATION.md).

## Performance

These are verified Release measurements from the retained MP-007 final
qualification on one quiet host (i5-8250U, ext4 SSD, Linux x86_64, GCC 15.2.0)
using a 266-byte miner-transaction-only fixture and CPU-only loopback mock
infrastructure.

| Measurement | Result | Scope |
|---|---:|---|
| Idle CPU, fixture / mock-RPC bridge | 0.004–0.007% / 0.177–0.413% of one core | 20 s executable probes |
| Idle RSS (max) | 7,696 KiB | executable probes |
| Publish → job queue at 32 sessions | 0.507–0.607 ms max | server owner metric |
| Pure valid verification | 30.4–31.4 µs p50; 37.8–44.5 µs p99 | CPU verification |
| Flood K=48 honest probe p99 | 2.996–3.467 ms | shipped verification windows |
| Durable admission p50 at 1M tombstones | 2.694 ms | SQLite on SSD |

These are one-host development qualification results, not production or
mainnet throughput, not a GPU or miner benchmark, and not an endurance claim.
No seven-day endurance run has been completed, and no GPU/miner throughput
benchmark has been run against this pool. Sources and method:
[performance](docs/PERFORMANCE.md) and the
[MP-007 final receipts](docs/receipts/mp-007-final/README.md).

### Measured comparison with the original MicroPool

One controlled five-minute mainnet first-light comparison (MP-010B) used the
same Windows RTX 3080 12 GB miner, GPU, driver and loopback mainnet daemon
(difficulty 8) across two ~300 s windows:

| Measurement | Original MicroPool | TST Swap MicroPool |
|---|---:|---:|
| Miner share RTT mean (p95 / max) | 13.397 ms (21 / 29 ms) | 0.441 ms (1.0 / 1.0 ms) |
| Pool resident memory mean (max) | 153,525 kB (~156.1 MiB) | 8,554 kB (~8.5 MiB) |
| Pool CPU mean (% one core) | 6.296% | 16.745% |
| Shares accepted in window | 128 / 128 | 136 / 136 |
| Miner rolling graphrate mean | 13.745 g/s | 13.671 g/s (-0.54%) |
| Blocks | 17 `BLOCK FOUND` log lines | 13 new confirmed, 0 rejected/unknown/orphaned |
| Pool errors | 0 error lines | 0 warnings/errors |

This is a single five-minute observation, **not a benchmark campaign, endurance
run or production qualification**. Block discovery is probabilistic; the new
pool used more CPU and ~17.9x less resident memory on mean in this window.
Source: `docs/receipts/mp-010b/comparison.md`.

## System requirements

| Requirement | Detail |
|---|---|
| Build | CMake 3.20+, a C++20 compiler and a C99 compiler for vendored C sources; no network fetch during configure, build or test |
| Runtime | CPU-only verification; no GPU or CUDA toolkit. Mock mode needs no daemon; live-isolated or mainnet modes need an operator-run local Swap daemon on loopback. No Electron, external database or cloud service |
| Platform | Linux x86_64 is the qualified development platform (Ubuntu 24.04 Release CI runs the complete test suite). Native Windows x64 builds and passes essential Winsock/WSAPoll, console and package checks in CI; full MP-007B W-1..W-3 qualification remains open |
| Storage | Embedded SQLite; the configured database path must be writable |
| Network | Loopback default; mock/live-isolated loopback ephemeral only, mainnet persistent loopback or deliberate private RFC1918 LAN; plain TCP without TLS/authentication, never expose to the internet |

## TST Swap Miner

<p align="center">
  <a href="https://github.com/TheSummerTriangle/tst-swap-miner"><img src="docs/assets/showcase/mark.svg" alt="TST mark" width="44"></a><br>
  <strong><a href="https://github.com/TheSummerTriangle/tst-swap-miner">TST Swap Miner</a></strong>
  is the companion GPU miner for Windows and Linux: zero developer fee, a Mocha
  console and the same TST identity. The two projects are designed as a
  self-hosted pair and share the legacy MicroPool wire protocol.
</p>

## Documentation

| Guide | Covers |
|---|---|
| [Documentation index](docs/README.md) | Guides, references, evidence and working notes |
| [Distribution](docs/DISTRIBUTION.md) | 0.1.0 Early Access package contract, determinism, verification and Windows portability status |
| [Installation](docs/INSTALLATION.md) | Verify, extract, update and remove a package |
| [Quick start](docs/QUICK-START.md) | From an extracted package to mock or mainnet operation |
| [Release notes 0.1.0](docs/RELEASE-NOTES-0.1.0.md) | Early Access downloads, measured comparison and explicit limitations |
| [Architecture](docs/ARCHITECTURE.md) | Layers, invariants and dependency decisions |
| [Headless server](docs/SERVER.md) | Event loop, protocol behavior and resource bounds |
| [Server configuration](docs/SERVER-CONFIGURATION.md) | Every flag, default and validation rule |
| [Mainnet deployment](docs/MAINNET-DEPLOYMENT.md) | Explicit mainnet opt-in, listening/LAN setup, migration and rollback |
| [Mocha console](docs/CONSOLE.md) | Panels, keys, preferences and setup wizard |
| [Daemon bridge](docs/DAEMON-BRIDGE.md) | Strict Swap RPC client, freshness and templates |
| [Persistence](docs/PERSISTENCE.md) | Durable ledger and crash recovery |
| [Performance](docs/PERFORMANCE.md) | Proposed targets, MP-007 results and MP-010B MicroPool comparison |
| [Release gates](docs/RELEASE-GATES.md) | Open gates and production limits |
| [License audit](docs/LICENSE-AUDIT.md) | Third-party provenance and licenses |

## Support

Questions, bug reports and review requests: [open an issue](https://github.com/TheSummerTriangle/tst-swap-micropool/issues).
Include the commit or version, operating system and compiler, build type, the
command you ran, and sanitised logs or telemetry snapshots where useful. Never
include private keys, seed words or wallet secrets; use a public receiving
address only.

This is an unsigned 0.1.0 Early Access preview. There is no production SLA;
mainnet mode is an explicit operator-approved opt-in and MP-011
endurance/production qualification remains open. The qualification evidence
behind each milestone is kept in [docs/receipts/](docs/receipts/).

## License

TST Swap MicroPool is licensed under **GPL-3.0-or-later**; see [LICENSE](LICENSE).
The no-developer-fee policy is project policy, not an extra restriction on your
GPL rights. Upstream components keep their own licenses: see the
[license audit](docs/LICENSE-AUDIT.md).

<p align="center">
  <img src="docs/assets/showcase/mark.svg" alt="" width="36"><br>
  <sub>Made by The Summer Triangle. Copyright © 2026 TST Swap MicroPool contributors.</sub>
</p>
