<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# TST Swap MicroPool 0.1.0 Early Access release notes — Revision 4

TST Swap MicroPool is a self-hosted, native, lightweight personal solo-mining
pool for Swap (XWP), designed to pair with TST Swap Miner. **Revision 4**
(`v0.1.0-early-access-r4`) is the mainnet synchronization startup hotfix on top
of Revision 3. It remains an unsigned preview: not production-ready, not
release-signed and accompanied by the open qualification gates recorded in
[RELEASE-GATES.md](RELEASE-GATES.md).

Mainnet mining needs your own synchronized Swap node; see [Set up your Swap node](NODE-SETUP.md).

## Downloads

Packages, `SHA256SUMS`, the provenance ZIP and the corresponding source are on the
[release page](https://github.com/TheSummerTriangle/tst-swap-micropool/releases/tag/v0.1.0-early-access-r4).
The provenance ZIP contains the build receipt, source manifest, verification reports and qualification disclosures.
Both platform packages are built from the same verified source revision. Each
package contains its own `manifest.json`, `SHA256SUMS`, operator documentation,
licenses and retained mock fixtures.

## What changed in Revision 4 (MP-REL-003)

- **Synchronization startup hotfix.** Official Swap v3.4.1 leaves
  `target_height` at `0` on a fully synchronized node when a peer reports the
  same top height (for example after restart). MicroPool now accepts a positive
  target only when `height >= target_height`, and a zero target only with
  `offline=false`, positive height, a nonzero top hash and at least one
  connected peer (or the explicit isolated testnet/fakechain single-node
  opt-in). Peerless, offline, untrusted, stale and behind nodes still fail
  closed. The same predicate is used by the bridge, live submission preflight
  and chain reconciliation.
- **Reconciliation retry amplification fix.** A shared daemon-authority
  prerequisite failure now gates reconciliation globally with a bounded retry
  interval instead of retrying every pending record, preserves pending records
  and persistence, resumes promptly when authority returns, and emits one
  deduplicated `reconciliation_inconclusive` diagnostic per failure episode.
- **Regression coverage.** Deterministic tests reproduce the observed mainnet
  startup shape, zero-target negative controls, bounded reconciliation
  query/log counts, successful recovery and live loopback daemon verification.

## What changed in Revision 3

- **Eligibility status and retry accounting.** Failed-candidate re-evaluation is
  gated by chain context, and repeated same-reason evaluations no longer inflate
  counters or repeat log events. The console shows Mocha yellow
  `Eligibility N pending` for normal deferrals and keeps red warnings for genuine
  failures. Telemetry adds `current_eligibility_failures`,
  `genuine_eligibility_failures` and `eligibility_evaluations`.
- **Reconciliation status.** Pending retryable rechecks render in Mocha yellow,
  genuine unresolved failures render in red, and the live warning clears after
  recovery while cumulative history remains available. Telemetry adds
  `unresolved_reconciliation_failures` and `genuine_reconciliation_failures`.
- **Rewards and block effort.** The Overview adds `Block reward`,
  `Est. gross/day` and `Block effort` (current and average) derived from the
  authoritative template reward and accepted-work round accounting. Method and
  limitations are in [PERFORMANCE.md](PERFORMANCE.md) and [CONSOLE.md](CONSOLE.md).
- **Documentation.** New [Swap node setup](NODE-SETUP.md),
  [Troubleshooting](TROUBLESHOOTING.md) and
  [Qualification history](QUALIFICATION-HISTORY.md) guides, rewritten
  installation, quick start and mainnet deployment pages, and the new guides
  are included in both packages.

## Highlights

- **Linux x86_64 and Windows x64 packages** with the headless server, Mocha
  console, setup wizard, unified and direct launchers, packaged fixtures,
  licenses, checksums and updated documentation.
- **Corresponding source archive** with build files, vendored dependencies,
  tests, packaging recipes and operator documentation, plus an external source
  manifest and top-level `SHA256SUMS`.
- **Native Windows portability** and deterministic packaging with fixed epochs,
  sorted archive members, manifests and checksums.
- **Operator surface:** explicit mock, live-isolated and explicit mainnet opt-in
  modes; durable SQLite WAL ledger; read-only Mocha monitor; bounded queues and
  storage; no developer fee, account, payout engine, cloud service or private
  key custody.

## Measured comparison with the original MicroPool

One controlled five-minute mainnet comparison used the same Windows RTX 3080
12 GB miner, GPU, driver and loopback mainnet daemon (difficulty 8) across two
~300 s windows. MicroPool used about 18× less resident memory and answered
shares about 30× faster, at about 2.7× more CPU; the miner's graph rate stayed
essentially unchanged. All 136 shares in the MicroPool window were accepted and
13 new blocks were confirmed. This is a single observation, **not a benchmark
campaign, endurance run or production qualification**. Full table, method and
sources: [PERFORMANCE.md](PERFORMANCE.md).

## 24-hour live observation (2026-12-22)

An owner-confirmed 24-hour live mainnet observation ran from
`2026-12-21T20:29:31Z` to `2026-12-22T20:37:23Z` with the deployed
`0.1.0-early-access` pool (`6a9698c2b4bb`) and a `MINER-REL-003` candidate
miner (`7d79114`) on one RTX 3080 12 GB:

- 37,489 accepted shares, 0 rejected, 13 stale; 4,498 confirmed blocks, 0
  rejected/unknown, 9 orphaned.
- 0 daemon reconnects, timeouts, RPC errors, transport/protocol errors or
  persistence commit errors; SQLite integrity check `ok` after graceful stop.
- The miner completed 1,196,815 graphs at 13.78 g/s cumulative average with
  two bounded solver recoveries (at about 12.8 h and 18.1 h) and no process
  restarts or hangs.

This is an observation, not the seven-day MP-011 qualification, and the final
Revision 3 package was not the miner build under test. Details:
[Qualification history](QUALIFICATION-HISTORY.md).

## Platform support and remaining limitations

- **Linux x86_64:** Release CI runs the complete test suite; package integrity
  and bounded package smoke pass. This is the primary development platform.
- **Windows x64:** native MSVC x64 Release build, essential Windows regression
  checks and native package smoke pass in CI. Full Windows qualification remains
  open (clean Debug build, warning-free acceptance, the full Windows test suite,
  applicable sanitizer and qualification runs and independent receipt review).
- **Endurance and production qualification remain open:** seven-day endurance,
  restart, reorganization and failure drills, physical power-loss qualification
  and the operator production gate were not performed.
- **Unsigned:** no release signing key exists or was used; verify downloads
  against the release `SHA256SUMS` and in-package `SHA256SUMS`/`manifest.json`.
- **Not production-ready:** previously open protocol, persistence and
  performance gates remain as recorded in [RELEASE-GATES.md](RELEASE-GATES.md).
- **Network safety:** the mining protocol is plain TCP without TLS or
  authentication; never expose the listener to the internet. Mainnet mode is an
  explicit opt-in for a personal self-hosted solo pool.

## Install

See [INSTALLATION.md](INSTALLATION.md) for full verification, extraction,
update and removal steps. Short version:

```sh
sha256sum tst-swap-micropool-linux-x86_64.tar.zst
mkdir tst-swap-micropool
tar --zstd -xf tst-swap-micropool-linux-x86_64.tar.zst -C tst-swap-micropool
cd tst-swap-micropool
sha256sum -c SHA256SUMS
./tst-swap-micropool setup --config micropool-config.json
```

```powershell
Get-FileHash .\tst-swap-micropool-win64.zip -Algorithm SHA256
Expand-Archive .\tst-swap-micropool-win64.zip -DestinationPath tst-swap-micropool
cd tst-swap-micropool
.\tst-swap-micropool.cmd setup --config micropool-config.json
```

## License

GPL-3.0-or-later. Third-party notices are included in the packages and in
[LICENSE-AUDIT.md](LICENSE-AUDIT.md).
