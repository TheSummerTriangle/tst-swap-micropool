<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
<p align="center">
  <img src="docs/assets/showcase/banner.svg" alt="TST Swap MicroPool. The geometric TST mark beside the product name." width="100%">
</p>

<p align="center">
  <strong><a href="https://github.com/TheSummerTriangle/tst-swap-micropool/releases/download/v0.1.0-early-access/tst-swap-micropool-linux-x86_64.tar.zst">Download for Linux</a></strong>
  &nbsp;·&nbsp;
  <strong><a href="https://github.com/TheSummerTriangle/tst-swap-micropool/releases/download/v0.1.0-early-access/tst-swap-micropool-win64.zip">Download for Windows</a></strong>
  &nbsp;·&nbsp;
  <a href="https://github.com/TheSummerTriangle/tst-swap-micropool/releases/tag/v0.1.0-early-access">Release and checksums</a>
</p>

<p align="center">
  <strong>Your own Swap (XWP) mining pool, on your own node.</strong><br>
  A lightweight, native personal pool for solo miners, built to pair with <a href="https://github.com/TheSummerTriangle/tst-swap-miner">TST Swap Miner</a>.<br>
  Open source. No account. Nothing runs in the cloud. Zero developer fee.
</p>

<p align="center">
  <a href="#download"><strong>Download</strong></a> &nbsp;·&nbsp;
  <a href="#quick-start">Quick start</a> &nbsp;·&nbsp;
  <a href="#performance">Performance</a> &nbsp;·&nbsp;
  <a href="#requirements">Requirements</a> &nbsp;·&nbsp;
  <a href="docs/README.md">Documentation</a> &nbsp;·&nbsp;
  <a href="https://github.com/TheSummerTriangle/tst-swap-miner">TST Swap Miner</a>
</p>

TST Swap MicroPool sits between your miners and your own Swap node. Miners connect to it, it takes work straight from your node,
checks every share and can submit the blocks you find. No public pool, no sign-up, nobody in the middle: one folder for Linux or Windows, in native C++.

## Download

**Early Access 0.1.0** · CPU only: no GPU, CUDA toolkit or installer

| System | Download |
|---|---|
| **Linux** x86_64 | **[tst-swap-micropool-linux-x86_64.tar.zst](https://github.com/TheSummerTriangle/tst-swap-micropool/releases/download/v0.1.0-early-access/tst-swap-micropool-linux-x86_64.tar.zst)** |
| **Windows** x64 | **[tst-swap-micropool-win64.zip](https://github.com/TheSummerTriangle/tst-swap-micropool/releases/download/v0.1.0-early-access/tst-swap-micropool-win64.zip)** |

Verify the download with [`SHA256SUMS`](https://github.com/TheSummerTriangle/tst-swap-micropool/releases/download/v0.1.0-early-access/SHA256SUMS) ([how](docs/INSTALLATION.md#verify-the-package)).
Also on the [release page](https://github.com/TheSummerTriangle/tst-swap-micropool/releases/tag/v0.1.0-early-access): the [provenance ZIP](https://github.com/TheSummerTriangle/tst-swap-micropool/releases/download/v0.1.0-early-access/tst-swap-micropool-provenance.zip) (build receipt and verification reports) and the [corresponding source](https://github.com/TheSummerTriangle/tst-swap-micropool/releases/download/v0.1.0-early-access/tst-swap-micropool-corresponding-source.tar.zst).

> [!IMPORTANT]
> **Early Access.** 0.1.0-early-access is an unsigned preview and not yet production-ready. Long-duration endurance, restart and power-loss testing, and full Windows qualification are still open ([release gates](docs/RELEASE-GATES.md)).
> Mainnet mode is an explicit opt-in. The mining protocol is plain TCP with no TLS or authentication: run the pool on a network you control and never expose its port to the internet.

## Quick start

Extract the package, open a terminal in its folder and run setup. The wizard writes a local
configuration file and starts nothing.

**Linux**

```sh
./tst-swap-micropool setup --config micropool-config.json
./tst-swap-micropool launch --config micropool-config.json
```

**Windows (PowerShell)**

```powershell
.\tst-swap-micropool.cmd setup --config micropool-config.json
.\tst-swap-micropool.cmd launch --config micropool-config.json
```

`launch` runs the server and shows the Mocha console in the same terminal; closing the terminal stops the pool gracefully.
The standalone `server` and read-only `monitor` commands remain available for separate terminals or service management.

- **Just looking around?** Choose **Mock** in setup. It uses packaged fixtures and needs no node or miner.
- **Mining mainnet?** Choose **Mainnet** (option `3`). It needs your synchronized node, durable storage and a fixed listen port: read [Mainnet deployment](docs/MAINNET-DEPLOYMENT.md) first.
- **Then connect the miner.** In TST Swap Miner's setup, enter the pool's host and port and a worker name as the login. The pool pays to the address in its own configuration.

More: [installation](docs/INSTALLATION.md), [quick start guide](docs/QUICK-START.md), [building from source](docs/DISTRIBUTION.md).

## The Mocha console

<p align="center">
  <img src="docs/assets/showcase/console.png" alt="The final TST Swap MicroPool console in a terminal: the TST mark, an overview with pool, performance, shares, blocks, node and storage state, and a block lifecycle event with the combined outcome column, in Catppuccin Mocha colors." width="86%">
</p>

<p align="center">
  <sub>Captured from synthetic fixture data in mock mode. No pool, node, miner or wallet was involved, and none of the values is a measurement.</sub>
</p>

`monitor` opens a read-only view of the running pool. Keys: `H` overview, `S` shares and workers, `B` blocks, `N` node and network, `P` storage, `?` help, `Q` quit.
In an integrated `launch` session, quitting stops the pool; quitting a standalone monitor never does. See the [console guide](docs/CONSOLE.md).

## Why TST Swap MicroPool

- **Solo and self-hosted.** Your miners, your pool, your node. No account, no payout engine, no developer fee. It asks only for a public receiving address, never a private key or seed.
- **Small and quick.** No installer, service or runtime. In one five-minute mainnet test it used about 18× less memory than the original MicroPool and answered shares about 30× faster, at the cost of more CPU ([details](#performance)).
- **Every share checked.** Verified on the CPU against exact Cuckaroo29s and 128-bit target rules, cross-checked against official Swap reference code.
- **History that survives restarts.** Block candidates, submissions and outcomes live in a local SQLite database, and a block whose outcome is unknown is never blindly resubmitted.
- **A monitor worth keeping open.** The read-only [Mocha console](#the-mocha-console) shows workers, shares, blocks and your node at a glance.

## How it fits together

<p align="center">
  <img src="docs/assets/showcase/architecture.svg" alt="Architecture diagram: TST Swap Miner sends jobs and shares to TST Swap MicroPool over the MicroPool pool protocol; MicroPool talks to your own Swap node over JSON-RPC; the node connects to the Swap network." width="440">
</p>

TST Swap Miner finds proofs on the GPU and sends shares to the pool. MicroPool verifies them on the CPU, hands out jobs built from your node's templates and,
when a share is also a block and submission is enabled, submits the block through the node's JSON-RPC. Your node is the pool's only link to the Swap network.
Details: [architecture](docs/ARCHITECTURE.md).

## Performance

<p align="center">
  <img src="docs/assets/showcase/comparison.svg" alt="Bar chart comparing the original MicroPool with TST Swap MicroPool. Mean share round-trip time: 13.4 ms against 0.44 ms, about 30 times lower. Pool resident memory: 153,523 kB against 8,554 kB, 17.9 times lower. Pool CPU: 6.3% against 16.7% of one core, 2.7 times higher." width="640">
</p>

The same Windows RTX 3080 12 GB miner mined against the same loopback mainnet node, first through the original MicroPool and then through TST Swap MicroPool, about five minutes each.
Memory dropped by about 18× and shares were answered about 30× faster, with the miner's graph rate essentially unchanged. The trade-off is CPU: about 2.7× more of one core, the cost of exact verification and the node bridge.

| | Original MicroPool | TST Swap MicroPool |
|---|---:|---:|
| Share round-trip, mean (p95) | 13.397 ms (21 ms) | 0.441 ms (1.0 ms) |
| Pool memory, mean (max) | 153,523 kB (159,852 kB) | 8,554 kB (8,712 kB) |
| Pool CPU, mean, % of one core | 6.296% | 16.745% |
| Shares accepted | 128 of 128 | 136 of 136 |
| Miner graph rate, mean | 13.745 g/s | 13.671 g/s (−0.54%) |

`g/s` is completed Cuckaroo29s graphs per second. One five-minute window per pool is an observation, not a benchmark campaign or an endurance test, so read the ratios as indicative.
Neither pool rejected a share or logged an error. Both found blocks, but block discovery is probabilistic and says nothing about relative yield.
Method and more results: [performance](docs/PERFORMANCE.md) and the [release notes](docs/RELEASE-NOTES-0.1.0.md).

## Requirements

| Platform | Status |
|---|---|
| **Linux x86_64** | Full test suite runs in release CI; package integrity and smoke checks pass. The primary development platform. |
| **Windows x64** | Native build, essential regression checks and package smoke pass. Full Windows qualification is still open. |

No GPU needed. **Mock** mode needs nothing else. To mine mainnet you need your own synchronized Swap node on the same machine, durable storage and a fixed listen port. Open gates: [release gates](docs/RELEASE-GATES.md).

## TST Swap Miner

<p align="center">
  <a href="https://github.com/TheSummerTriangle/tst-swap-miner"><img src="docs/assets/showcase/wordmark-miner.svg" alt="TST Swap Miner" width="320"></a>
</p>

[TST Swap Miner](https://github.com/TheSummerTriangle/tst-swap-miner) is the GPU miner this pool was built for: open-source Swap mining for NVIDIA GPUs,
zero developer fee and the same Mocha console. Together they make a self-hosted stack from GPU to node.
[Download the miner](https://github.com/TheSummerTriangle/tst-swap-miner#download) · [its MicroPool guide](https://github.com/TheSummerTriangle/tst-swap-miner/blob/main/docs/MICROPOOL.md)

## Documentation

| Guide | Covers |
|---|---|
| [Installation](docs/INSTALLATION.md) | Requirements, checksum, update and removal |
| [Quick start](docs/QUICK-START.md) | From package to a running pool |
| [Mainnet deployment](docs/MAINNET-DEPLOYMENT.md) | Opt-in, listener, startup, migration and rollback |
| [Server configuration](docs/SERVER-CONFIGURATION.md) | Every flag, default and validation rule |
| [Mocha console](docs/CONSOLE.md) | Panels, keys and the setup wizard |
| [Architecture](docs/ARCHITECTURE.md) | Layers, invariants and design decisions |
| [Release notes](docs/RELEASE-NOTES-0.1.0.md) and [gates](docs/RELEASE-GATES.md) | What 0.1.0 includes, what is qualified and what is still open |

Everything else, including protocol, consensus and storage reference: [all documentation](docs/README.md).

## Support

Questions and bug reports: [open an issue](https://github.com/TheSummerTriangle/tst-swap-micropool/issues)
with your version, operating system, the command you ran and sanitized logs. Never share private keys,
seed words or wallet secrets. To report a vulnerability, see [SECURITY.md](SECURITY.md).

## Support development

TST Swap MicroPool is free, open-source and permanently zero developer fee. Voluntary donations help support continued development and hardware testing.

Swap (XWP) donation address:

```text
fh2xTahFo6LTcHrFd6sDUaXiXn4u8TLQbQKRAXM3TouvZDhsaX3UMgFce2nFuKwmQAGpB8p3hU7c6A63dh3hLNsb1pMCXCwhH
```

## License

TST Swap MicroPool is licensed under **GPL-3.0-or-later**; see [LICENSE](LICENSE).
The zero-fee promise is project policy, not an extra restriction on your GPL rights.
Upstream components keep their own licenses: see the [license audit](docs/LICENSE-AUDIT.md).

<p align="center">
  <img src="docs/assets/showcase/mark.svg" alt="" width="36"><br>
  <sub>Made by The Summer Triangle. Copyright © 2026 TST Swap MicroPool contributors.</sub>
</p>
