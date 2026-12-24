<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
<p align="center">
  <img src="docs/assets/showcase/banner.svg" alt="TST Swap MicroPool. The geometric TST mark beside the product name." width="560">
</p>

<p align="center">
  <strong>Your own Swap (XWP) mining pool, on your own node.</strong><br>
  A lightweight, native personal pool for solo miners, built to pair with <a href="https://github.com/TheSummerTriangle/tst-swap-miner">TST Swap Miner</a>.<br>
  Open source. No account. Nothing runs in the cloud. Zero developer fee.
</p>

<p align="center">
  <a href="#requirements">Requirements</a> &nbsp;·&nbsp;
  <a href="#performance">Performance</a> &nbsp;·&nbsp;
  <a href="docs/README.md">Documentation</a>
</p>

## Download

**Early Access 0.1.0 — Revision 5.** CPU only: no GPU, CUDA toolkit or installer.

- **[Download for Linux](https://github.com/TheSummerTriangle/tst-swap-micropool/releases/download/v0.1.0-early-access-r5/tst-swap-micropool-linux-x86_64.tar.zst)**: x86_64
- **[Download for Windows](https://github.com/TheSummerTriangle/tst-swap-micropool/releases/download/v0.1.0-early-access-r5/tst-swap-micropool-win64.zip)**: Windows x64

[Checksums](https://github.com/TheSummerTriangle/tst-swap-micropool/releases/download/v0.1.0-early-access-r5/SHA256SUMS) ([how to verify](docs/INSTALLATION.md#verify-the-package)) ·
[Provenance ZIP](https://github.com/TheSummerTriangle/tst-swap-micropool/releases/download/v0.1.0-early-access-r5/tst-swap-micropool-provenance.zip) ·
[Corresponding source](https://github.com/TheSummerTriangle/tst-swap-micropool/releases/download/v0.1.0-early-access-r5/tst-swap-micropool-corresponding-source.tar.zst) ·
[Release page](https://github.com/TheSummerTriangle/tst-swap-micropool/releases/tag/v0.1.0-early-access-r5)

> [!IMPORTANT]
> Revision 5 (`0.1.0-early-access-r5`) is an unsigned Early Access preview and not yet production-ready. It adds the unified Mocha dashboard and console presentation with its audit-remediation fixes, retaining Revision 4's MP-REL-003 mainnet synchronization startup hotfix and bounded reconciliation retry gating. Seven-day endurance, restart and power-loss testing, and full Windows qualification are still open ([release gates](docs/RELEASE-GATES.md)).
> Mainnet mode is an explicit opt-in. The mining protocol is plain TCP with no TLS or authentication: run the pool on a network you control and never expose its port to the internet.

## Quick start

> **Mining mainnet needs your own Swap node**, fully synchronized and running on the same computer, plus about **49 GB** of SSD space for its blockchain (growing; keep 100 GB free).
> Start with **[Set up your Swap node](docs/NODE-SETUP.md)**. Mock mode needs none of this.

Extract the package, open a terminal in its folder and run setup. The wizard writes a local configuration file and starts nothing.
`launch` then runs the pool and shows the console in the same terminal; closing the terminal stops it gracefully.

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

- **Just looking around?** Choose **Mock** in setup. It uses packaged sample data and needs no node or miner.
- **Mining mainnet?** Choose **Mainnet** (option `3`). It needs your synchronized node, your public address, durable storage and a fixed listening port: read [Mainnet deployment](docs/MAINNET-DEPLOYMENT.md) first.
- **Then connect the miner.** In TST Swap Miner's setup, enter the pool's `host:port` and a worker name as the login. The pool pays to the address in its own configuration.

Full walkthrough: [Quick start guide](docs/QUICK-START.md). Something not working? See [Troubleshooting](docs/TROUBLESHOOTING.md).

## The Mocha console

<p align="center">
  <img src="docs/assets/showcase/console.png" alt="The final TST Swap MicroPool console in a terminal: the TST mark, an overview with pool, performance, shares, blocks, node and storage state, and a block lifecycle event with the combined outcome column, in Catppuccin Mocha colors." width="86%">
</p>

<p align="center">
  <sub>Captured from synthetic fixture data in mock mode. No pool, node, miner or wallet was involved, and none of the values is a measurement.</sub>
</p>

The read-only `monitor` view can run beside a pool: `H` overview, `S` shares and workers, `B` blocks, `N` node and network, `P` storage, `?` help, `Q` quit.
Quitting an integrated `launch` session stops the pool; quitting a standalone monitor never does. More in the [console guide](docs/CONSOLE.md).

## Why TST Swap MicroPool

- **Solo and self-hosted.** Your miners, your pool, your node. No account, no payout engine, no developer fee. It asks only for a public receiving address, never a private key or seed.
- **Small and quick.** No installer, service or runtime. In one five-minute mainnet test it used about 18× less memory than the original MicroPool and answered shares about 30× faster, at the cost of more CPU ([details](#performance)).
- **Every share checked.** Verified on the CPU against exact Cuckaroo29s and 128-bit target rules, cross-checked against official Swap reference code.
- **History that survives restarts.** Block candidates, submissions and outcomes live in a local SQLite database, and a block whose outcome is unknown is never blindly resubmitted.

## How it fits together

<p align="center">
  <img src="docs/assets/showcase/architecture.svg" alt="Architecture diagram: TST Swap Miner sends jobs and shares to TST Swap MicroPool over the MicroPool pool protocol; MicroPool talks to your own Swap node over JSON-RPC; the node connects to the Swap network." width="440">
</p>

Your node is the pool's only link to the Swap network, so it must be synchronized before the pool can give out work. Setup: [Set up your Swap node](docs/NODE-SETUP.md). Design details: [architecture](docs/ARCHITECTURE.md).

## Performance

<p align="center">
  <img src="docs/assets/showcase/comparison.svg" alt="Bar chart comparing the original MicroPool with TST Swap MicroPool. Mean share round-trip time: 13.4 ms against 0.44 ms, about 30 times lower. Pool resident memory: 153,523 kB against 8,554 kB, 17.9 times lower. Pool CPU: 6.3% against 16.7% of one core, 2.7 times higher." width="640">
</p>

The same Windows RTX 3080 12 GB miner mined against the same loopback mainnet node, first through the original MicroPool and then through TST Swap MicroPool, about five minutes each.
Memory dropped by about 18× and shares were answered about 30× faster, with the miner's graph rate essentially unchanged. The trade-off is about 2.7× more CPU, the cost of exact verification and the node bridge.

| | Original MicroPool | TST Swap MicroPool |
|---|---:|---:|
| Share round-trip, mean (p95) | 13.397 ms (21 ms) | 0.441 ms (1.0 ms) |
| Pool memory, mean (max) | 153,523 kB (159,852 kB) | 8,554 kB (8,712 kB) |
| Pool CPU, mean, % of one core | 6.296% | 16.745% |
| Shares accepted | 128 of 128 | 136 of 136 |
| Miner graph rate, mean | 13.745 g/s | 13.671 g/s (−0.54%) |

`g/s` is completed Cuckaroo29s graphs per second. One five-minute window per pool is an observation, not a benchmark campaign or an endurance test, so read the ratios as indicative.
Neither pool rejected a share or logged an error. Both found blocks, which says nothing about relative yield.
Method and more results: [performance](docs/PERFORMANCE.md) and the [release notes](docs/RELEASE-NOTES-0.1.0.md).

## Requirements

| | Needed for |
|---|---|
| **Linux x86_64** or **Windows x64** | The pool. No GPU, CUDA toolkit or installer |
| **The official Swap node** (`swapd`, release v3.4.1), **running and fully synchronized on the same computer** | Mainnet. Not needed for Mock mode. Get it from [Swap's releases](https://github.com/swap-dev/swap/releases); steps in [Set up your Swap node](docs/NODE-SETUP.md) |
| **An SSD with 100 GB or more free** | The node's blockchain: about **49 GB** on 2026-12-22 and growing, roughly 6 GB a year ([how this was measured](docs/NODE-SETUP.md#storage-and-sync-time)) |
| **Your public Swap address and a fixed port** | Mainnet. Never a private key or seed |

Platform status: **Linux** runs the full test suite in release CI and passes package integrity and smoke checks. **Windows** passes the native build, essential regression checks and package smoke; full Windows qualification is still open. Open gates: [release gates](docs/RELEASE-GATES.md).

## TST Swap Miner

[TST Swap Miner](https://github.com/TheSummerTriangle/tst-swap-miner) is the GPU miner this pool was built for: open-source Swap mining for NVIDIA GPUs, zero developer fee and the same Mocha console.
Together they make a self-hosted stack from GPU to node.

[Download the miner](https://github.com/TheSummerTriangle/tst-swap-miner#download) · [Its MicroPool guide](https://github.com/TheSummerTriangle/tst-swap-miner/blob/main/docs/MICROPOOL.md)

## Documentation

[Swap node setup](docs/NODE-SETUP.md) · [Installation](docs/INSTALLATION.md) · [Quick start](docs/QUICK-START.md) · [Mainnet deployment](docs/MAINNET-DEPLOYMENT.md) · [Server configuration](docs/SERVER-CONFIGURATION.md) ·
[Mocha console](docs/CONSOLE.md) · [Troubleshooting](docs/TROUBLESHOOTING.md) · [Release notes](docs/RELEASE-NOTES-0.1.0.md) · [**All documentation**](docs/README.md)

## Support

Questions and bug reports: [open an issue](https://github.com/TheSummerTriangle/tst-swap-micropool/issues)
with your version, operating system, the command you ran and sanitized logs. Never share private keys, seed words or wallet secrets.
To report a vulnerability, see [SECURITY.md](SECURITY.md).

TST Swap MicroPool is free and permanently zero developer fee. Voluntary donations help support development and hardware testing. Swap (XWP) address:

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
