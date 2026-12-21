<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# TST Swap MicroPool documentation

Start with the guides below. Everything after them is reference material for
operators, contributors and anyone checking the evidence. Back to the
[project README](../README.md).

> **Early Access preview.** TST Swap MicroPool 0.1.0-early-access is an unsigned preview and
> not yet production-ready. Windows qualification, long-duration endurance,
> restart and power-loss testing are still open. Mainnet is an explicit opt-in
> mode with mandatory durable persistence and daemon network identity
> validation. See the [release notes](RELEASE-NOTES-0.1.0.md) and
> [release gates](RELEASE-GATES.md).

## Start here

| Guide | What it covers |
|---|---|
| [Distribution](DISTRIBUTION.md) | 0.1.0-early-access Early Access packages, native Windows portability, determinism, verification and remaining blockers |
| [Installation](INSTALLATION.md) | Verify, extract, update and remove a package |
| [Quick start](QUICK-START.md) | From an extracted package to mock or mainnet operation |
| [Release notes 0.1.0](RELEASE-NOTES-0.1.0.md) | Early Access highlights, download links, measured comparison and explicit limitations |
| [Mainnet deployment](MAINNET-DEPLOYMENT.md) | Explicit mainnet opt-in, persistent listener/private LAN, startup, migration and rollback |
| [Live-isolated mode](LIVE-ISOLATED.md) | Isolated daemon bridge, first CPU mining session and opt-in isolated block submission |
| [Mocha console](CONSOLE.md) | Read-only monitor, panels, preferences and setup wizard |
| [Console previews](MP-009-CONSOLE-PREVIEWS.md) | Synthetic MOCK preview captures at 40, 60, 80 and 100 columns |
| [Server configuration](SERVER-CONFIGURATION.md) | Every command-line flag, default and validation rule |
| [Release gates](RELEASE-GATES.md) | What is qualified, what is open and what is not implemented |

## Architecture and protocol

| Document | What it covers |
|---|---|
| [Architecture](ARCHITECTURE.md) | Layers, dependency decisions and core invariants |
| [Headless server](SERVER.md) | Single-owner event loop, connections, protocol behavior and bounds |
| [Job model](JOB-MODEL.md) | Immutable jobs, templates, nonce allocation, replay and lifecycle |
| [Protocol](PROTOCOL.md) | Legacy Swap MicroPool newline-delimited JSON-RPC dialect |
| [Template lifecycle](TEMPLATE-LIFECYCLE.md) | Authoritative template admission, freshness and reorganization handling |
| [Daemon bridge](DAEMON-BRIDGE.md) | Strict read-side Swap RPC client, worker and owner-loop handoff |
| [RPC contract](RPC-CONTRACT.md) | Official Swap v3.4.1 read-side and submission RPC contract audit |
| [Consensus](CONSENSUS.md) | Cuckaroo29s verification, exact arithmetic and official oracle checks |
| [Consensus sharing](CONSENSUS-SHARING.md) | Shared consensus snapshot decision and alternatives |
| [Candidate admission](CANDIDATE-ADMISSION.md) | Opaque verification receipts, admission gate and identity policy |
| [Block construction](BLOCK-CONSTRUCTION.md) | Parsed v11 templates, hashing blobs and exact block reconstruction |
| [Block lifecycle](BLOCK-LIFECYCLE.md) | Candidate, submission, confirmation, maturity and reorganization states |
| [Block submission](BLOCK-SUBMISSION.md) | Mock and isolated submission transport, authorization and outcome integrity |
| [Chain reconciliation](CHAIN-RECONCILIATION.md) | Exact hash/height observations and confirmation/maturity reconciliation |

## Storage, operations and performance

| Document | What it covers |
|---|---|
| [Persistence](PERSISTENCE.md) | SQLite durable candidate ledger, intentions, attempts and evidence |
| [Storage architecture](STORAGE-ARCHITECTURE.md) | Storage backend decision, WAL and single-writer architecture |
| [Storage schema](STORAGE-SCHEMA.md) | Tables, columns, constraints and schema versions |
| [Crash recovery](CRASH-RECOVERY.md) | Process-crash recovery policy, validation and limits |
| [Nonce epochs](NONCE-EPOCHS.md) | Persistent nonce epoch reservation and restart safety |
| [Performance](PERFORMANCE.md) | Measured comparison with the original MicroPool, development observations and targets |
| [Observatory integration](OBSERVATORY-INTEGRATION.md) | Future loopback-only telemetry integration design |

## Provenance and evidence

| Document | What it covers |
|---|---|
| [Source snapshot manifest](SOURCE-SNAPSHOT-MANIFEST.md) | Pinned consensus source, oracle and fixture hashes |
| [Provenance](PROVENANCE.md) | Imported inventory, hashes and bootstrap archive notes |
| [Upstream](UPSTREAM.md) | Audited Swap and TST revisions and protocol observations |
| [License audit](LICENSE-AUDIT.md) | Per-file licensing findings and admission decisions |
| [Receipts directory](receipts/) | Qualification receipts for each milestone and revision |
| [Historical manifest notes](receipts/HISTORICAL-MANIFEST-NOTES.md) | Why two retained historical manifests name older file hashes |
| [Preview directory](previews/mp009/) | Raw ANSI and ASCII console preview files |

## Contributor working notes

These records describe how the documentation and presentation were prepared and
verified. They are not user documentation.

| Document | What it covers |
|---|---|
| [Presentation notes](showcase-001/README.md) | How the README and brand assets are made, checked and regenerated |
| [Publication plan](PUBLICATION-PLAN.md) | How the Early Access release is staged for publication |
| [Asset notes](assets/showcase/README.md) | Fonts, palette, provenance and regeneration of brand assets |
