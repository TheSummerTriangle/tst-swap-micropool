<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# Release gates and qualification status

What is qualified, what is still open and what has not been run, for TST Swap MicroPool 0.1.0-early-access.
This is an Early Access preview. **It is not production-ready**, and no gate is closed by packaging or by a short observation.

## Status at a glance

| Area | Status |
|---|---|
| **Protocol server, job model and consensus verification** | **Qualified offline.** The complete test suite runs in Linux release CI, and proof verification is checked against the official Swap reference code |
| **Durable storage and crash recovery** | **Qualified for a process crash** (SQLite in WAL mode with `synchronous=FULL`). Physical power loss and device failure are **not qualified** |
| **Official node interoperability** | The read side ran against the official Swap v3.4.1 node in an isolated test network for 9.19 hours with no transport errors, and one block was submitted and confirmed there |
| **Mainnet** | **One five-minute first-light session**: 136 of 136 shares accepted and 13 new blocks confirmed, with none rejected, unknown or orphaned. An observation, **not a qualification** |
| **Packages** | Linux x86_64 and Windows x64 packages are built from the same source revision, integrity-verified and smoke-tested. They are **unsigned** |
| **Native Windows** | Release build, essential regression checks and package smoke pass. **Full Windows qualification is open** |
| **Endurance and failure drills** | Seven-day endurance, restart, reorganization and failure drills, and the operator production gate are **open and not run** |

A gate is not a production capability until it is implemented, independently qualified and approved. Mock qualification does not make the pool production-ready and is not live qualification. No unexecuted gate is silently closed.

## Gates last recorded as open

None of these is closed by packaging, by the five-minute mainnet observation or by this documentation.

- Seven-day endurance, restart, reorganization and failure drills, and the operator production gate.
- Physical power-loss and device-failure qualification (the storage layer is qualified for a process crash only).
- Full native Windows qualification: a clean Debug build, warning-free review, the full Windows test suite, applicable sanitizer and qualification runs, and independent receipt review.
- Official 128-bit Boost path against a live node.
- Multi-transaction fixture breadth.
- Deep-reorganization reconciliation against a live node.
- Production authentication and network-exposure policy: the mining protocol is plain TCP, so keep it on a network you control.
- Strict combined peak-memory enforcement and the remaining performance targets.
- Physical mining qualification (the five-minute mainnet observation exists but is not a qualification).
- Release signing: the packages are unsigned and no signing key exists.

This list is the last recorded position, taken from the most recent dated entries in the [qualification history](https://github.com/TheSummerTriangle/tst-swap-micropool/blob/main/docs/QUALIFICATION-HISTORY.md). Where the two ever differ, the history is the record.

## Where to read more

| | |
|---|---|
| [Qualification history](https://github.com/TheSummerTriangle/tst-swap-micropool/blob/main/docs/QUALIFICATION-HISTORY.md) | Every gate update, oldest first, with the evidence each one cites |
| [Release notes](RELEASE-NOTES-0.1.0.md) | Highlights, the measured comparison and the known limitations |
| [Distribution](DISTRIBUTION.md#windows-portability-status-and-remaining-blockers) | The package contract and the Windows blockers |
