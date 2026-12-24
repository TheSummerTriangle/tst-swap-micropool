<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# TST Swap MicroPool documentation

Start with the guides below. Everything after them is reference material for operators, contributors and anyone checking the evidence.
Back to the [project README](../README.md).

> [!IMPORTANT]
> **Early Access preview.** Revision 5 (`0.1.0-early-access-r5`) is an unsigned preview and not yet production-ready. Windows qualification, seven-day endurance, restart and power-loss testing are still open. Mainnet is an explicit opt-in. See the [release notes](RELEASE-NOTES-0.1.0.md) and [release gates](RELEASE-GATES.md).

## Use the pool

| Guide | What it covers |
|---|---|
| [Set up your Swap node](NODE-SETUP.md) | The official node MicroPool needs: download, storage, synchronization and connecting the pool and the miner |
| [Installation](INSTALLATION.md) | Requirements, download, checksum, update and removal |
| [Quick start](QUICK-START.md) | From an extracted package to a running pool |
| [Mainnet deployment](MAINNET-DEPLOYMENT.md) | Mainnet opt-in, listening address, configuration, backups, upgrades and rollback |
| [Server configuration](SERVER-CONFIGURATION.md) | Every command-line flag, default and validation rule |
| [Mocha console](CONSOLE.md) | Read-only monitor, panels, preferences and setup wizard |
| [Troubleshooting](TROUBLESHOOTING.md) | Common problems and what to try |

## Reference for operators

| Document | What it covers |
|---|---|
| [Persistence](PERSISTENCE.md) | The SQLite ledger of candidates, submissions and evidence |
| [Crash recovery](CRASH-RECOVERY.md) | What happens after a crash, and its limits |
| [Nonce epochs](NONCE-EPOCHS.md) | Nonce reservation and restart safety |
| [Performance](PERFORMANCE.md) | The measured comparison with the original MicroPool, development observations and targets |
| [Live-isolated mode](LIVE-ISOLATED.md) | Developer mode against an isolated test node, and opt-in isolated block submission |
| [Observatory integration](OBSERVATORY-INTEGRATION.md) | Design for a future loopback-only telemetry integration |

## Build and extend

For contributors and reviewers.

### Design and protocol

| Document | What it covers |
|---|---|
| [Architecture](ARCHITECTURE.md) | Layers, dependency decisions and core invariants |
| [Headless server](SERVER.md) | Single-owner event loop, connections, protocol behavior and bounds |
| [Protocol](PROTOCOL.md) | The legacy Swap MicroPool newline-delimited JSON-RPC dialect |
| [Job model](JOB-MODEL.md) | Immutable jobs, templates, nonce allocation, replay and lifecycle |
| [Template lifecycle](TEMPLATE-LIFECYCLE.md) | Template admission, freshness and reorganization handling |
| [Node bridge](DAEMON-BRIDGE.md) | The strict read-side client for the Swap node, its worker and its handoff to the server loop |
| [RPC contract](RPC-CONTRACT.md) | Audit of the official Swap v3.4.1 node RPC the pool uses |
| [Consensus](CONSENSUS.md) | Cuckaroo29s verification, exact arithmetic and official oracle checks |
| [Consensus sharing](CONSENSUS-SHARING.md) | The shared consensus snapshot decision and its alternatives |
| [Candidate admission](CANDIDATE-ADMISSION.md) | Verification receipts, the admission gate and identity policy |
| [Block construction](BLOCK-CONSTRUCTION.md) | Version-11 templates, hashing blobs and exact block reconstruction |
| [Block lifecycle](BLOCK-LIFECYCLE.md) | Candidate, submission, confirmation, maturity and reorganization states |
| [Block submission](BLOCK-SUBMISSION.md) | Submission transport, authorization and outcome integrity |
| [Chain reconciliation](CHAIN-RECONCILIATION.md) | Exact hash and height observations, confirmation and maturity |
| [Storage architecture](STORAGE-ARCHITECTURE.md) | The storage decision, WAL and single-writer design |
| [Storage schema](STORAGE-SCHEMA.md) | Tables, columns, constraints and schema versions |

### Build, source and licensing

| Document | What it covers |
|---|---|
| [Distribution](DISTRIBUTION.md) | Package contract, native Windows portability, determinism and remaining blockers |
| [License audit](LICENSE-AUDIT.md) | Per-file licensing findings and dependency admission |
| [Provenance](PROVENANCE.md) | Imported files, hashes and bootstrap archive notes |
| [Upstream](UPSTREAM.md) | Audited Swap and TST revisions and protocol observations |
| [Source snapshot manifest](SOURCE-SNAPSHOT-MANIFEST.md) | Pinned consensus source, oracle and fixture hashes |

## Evidence and qualification

| Document | What it covers |
|---|---|
| [Release notes 0.1.0](RELEASE-NOTES-0.1.0.md) | Highlights, the measured comparison and the known limitations |
| [Release gates](RELEASE-GATES.md) | Status at a glance and the gates still open |
| [Qualification history](QUALIFICATION-HISTORY.md) | Every gate update, oldest first, with the evidence each cites |
| [Console previews](MP-009-CONSOLE-PREVIEWS.md) | Synthetic console captures at 40, 60, 80 and 100 columns; raw files are in [previews/mp009](previews/mp009/) |
| [Unified Mocha design](TST-UI-001-MOCHA-DESIGN.md), [screenshots](TST-UI-001-SCREENSHOTS.md), [R1 gallery](TST-UI-001R1-GALLERY.md), [R2 gallery](TST-UI-001R2-GALLERY.md) | Shared dashboard design and captured screen galleries; shared screenshot receipts are published in the [TST Swap Miner repository](https://github.com/TheSummerTriangle/tst-swap-miner/tree/main/docs/receipts) |
| Qualification receipts | Not published in this repository. Pages that name a `docs/receipts/…` path point to the private qualification archive. Shared TST-UI screenshot receipts are published in the [TST Swap Miner repository](https://github.com/TheSummerTriangle/tst-swap-miner/tree/main/docs/receipts). Each release's provenance ZIP carries the build receipt, manifest and verification reports |

## Maintainer records

How this repository's front page and release were prepared. These are not user documentation: [presentation notes](showcase-001/README.md), [asset notes](assets/showcase/README.md) and the historical [publication plan](archive/PUBLICATION-PLAN.md).
