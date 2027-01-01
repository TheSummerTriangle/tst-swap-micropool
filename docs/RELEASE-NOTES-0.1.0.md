<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# TST Swap MicroPool 0.1.0 Early Access release notes — Revision 6

**Official Community Beta — Revision 6** of TST Swap MicroPool (`v0.1.0-early-access-r6`): a self-hosted solo-mining pool for Swap (XWP). This is an unsigned community beta for testers. It is **not** a final stable release.

> **Upgrading from Revision 5 is one-way.** The database moves from schema 5 to 6 and Revision 5 refuses to open it. Stop the pool and back up the database first; see [Roll back](https://github.com/TheSummerTriangle/tst-swap-micropool/blob/main/docs/MAINNET-DEPLOYMENT.md#roll-back).

### Downloads

- **[Linux x86_64](https://github.com/TheSummerTriangle/tst-swap-micropool/releases/download/v0.1.0-early-access-r6/tst-swap-micropool-linux-x86_64.tar.zst)**
- **[Windows x64](https://github.com/TheSummerTriangle/tst-swap-micropool/releases/download/v0.1.0-early-access-r6/tst-swap-micropool-win64.zip)**
- [Checksums](https://github.com/TheSummerTriangle/tst-swap-micropool/releases/download/v0.1.0-early-access-r6/SHA256SUMS) · [Corresponding source](https://github.com/TheSummerTriangle/tst-swap-micropool/releases/download/v0.1.0-early-access-r6/tst-swap-micropool-corresponding-source.tar.zst)
- [Windows provenance](https://github.com/TheSummerTriangle/tst-swap-micropool/releases/download/v0.1.0-early-access-r6/tst-swap-micropool-provenance-windows.zip)

### Changes since Revision 5

- **Network suspension.** The pool pauses mining when the node has no connected peer or is not synchronized, shows why, and resumes without a restart. Miners are subscribed first, so they receive work when it resumes.
- **Persistence and reconciliation.** Confirmed blocks still waiting for maturity are archived so they no longer crowd out reconciliation, and a verified replacement on the canonical chain is recorded as such.
- **Mocha console.** The unified dashboard, with compact archived totals.

### Limitations

- **Maintainer-reported:** the Revision 6 Linux pool served the Revision 6 miner under both Linux and Windows, including idle and automatic recovery. No independent receipt of those runs is published.
- **Windows pool qualification is open:** full native Windows qualification has not been done. The maintainer reports that the essential native Windows tests passed; no independent receipt of that run is published.
- **Building the tests on Windows fails with MSVC.** Two test files (`tests/qualification/mp011a_r1_tests.cpp` and `mp011a_r2_tests.cpp`) use `far` as a variable name, which Windows headers define as a macro. The compile errors in CI are confined to these two files. Configuring with `-DBUILD_TESTING=OFF` skips the tests.
- Seven-day endurance and restart, reorganization and power-loss drills have not been run.
- Mainnet mining needs your own synchronized Swap node; see [Set up your Swap node](https://github.com/TheSummerTriangle/tst-swap-micropool/blob/main/docs/NODE-SETUP.md).

### Source

Both packages were built from development commit `ee4434d39f54a8bcfe87150ed3b180060117fd19`. The corresponding source archive is a public export of that revision: every source file compiled into the shipped executables is byte-identical; internal notes and infrastructure identifiers are removed.

### Feedback

Please report problems and results at [Issues](https://github.com/TheSummerTriangle/tst-swap-micropool/issues). Include operating system, node version and the pool log. Do not post wallet secrets.

---

## Earlier revisions

TST Swap MicroPool is a self-hosted, native, lightweight personal solo-mining
pool for Swap (XWP), designed to pair with TST Swap Miner. **Revision 5**
(`v0.1.0-early-access-r5`) packages the unified Mocha dashboard and console
presentation with its audit-remediation fixes on top of Revision 4's MP-REL-003
mainnet synchronization startup hotfix and bounded reconciliation retry gating.
It remains an unsigned preview: not production-ready, not release-signed and
accompanied by the open qualification gates recorded in
[RELEASE-GATES.md](RELEASE-GATES.md).

Mainnet mining needs your own synchronized Swap node; see [Set up your Swap node](NODE-SETUP.md).

### What changed in Revision 5 (TST-UI-001)

- **Unified Mocha dashboard and console presentation.** The Overview (`H`)
  renders the same shared structured dashboard as periodic summaries and
  shutdown output, with compact and detailed modes, aligned Pool/Performance
  and Shares/Blocks sections, consistent semantic colors, shared Help labels
  (`Overview`, `Accepted shares`, `New jobs`, `Verbosity`, `Display`) and
  matching notification feedback on both platforms.
- **Independent audit remediation.** Share and block counters group from
  10,000; RPC latency 5 ms is healthy; block effort and height-sync colors are
  display-only derivations of existing telemetry; a dangling-pointer warning in
  panel rendering was removed. Regression tests cover each finding, and the
  gallery and pre-existing-issues record are retained in the documentation
  receipts.
- **Windows console regression correction.** The native Windows console CLI
  test expectation was aligned with the unified `Accepted shares On` feedback.
  This was a test-only source change; production code and the verified package
  binaries are unchanged. Final-revision Linux and Windows CI passed.
- **Retained Revision 4 reliability fixes.** The MP-REL-003 mainnet
  synchronization startup hotfix and bounded reconciliation retry gating remain
  included.

### What changed in Revision 4 (MP-REL-003)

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

### What changed in Revision 3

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

### Highlights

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

### Measured comparison with the original MicroPool

One controlled five-minute mainnet comparison used the same Windows RTX 3080
12 GB miner, GPU, driver and loopback mainnet daemon (difficulty 8) across two
~300 s windows. MicroPool used about 18× less resident memory and answered
shares about 30× faster, at about 2.7× more CPU; the miner's graph rate stayed
essentially unchanged. All 136 shares in the MicroPool window were accepted and
13 new blocks were confirmed. This is a single observation, **not a benchmark
campaign, endurance run or production qualification**. Full table, method and
sources: [PERFORMANCE.md](PERFORMANCE.md).

### Live smoke observation (2026-12-24)

A 5-cycle live smoke on the exact UI-001 qualification packages ran for 335 s on
one Windows RTX 3080 12 GB miner paired with the upgraded reference MicroPool:

- 128 shares accepted by both miner and pool, 0 rejected and 0 stale; 14 pool
  blocks confirmed; miner 4,614 graphs completed at 13.724 g/s.
- Guardian remained armed with the GPU power limit unchanged; configuration,
  database integrity and live service processes were preserved.
- Two pre-smoke transport errors from aborted clean-start attempts occurred
  before the smoke session and remained constant across all five cycles.

This is a short smoke and deployment check, not an endurance or production
qualification. The tested production source is the UI-001R3 revision; the
subsequent test-only Windows assertion change does not alter package binaries.

### 24-hour live observation (2026-12-22)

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

### Platform support and remaining limitations

- **Linux x86_64:** Release CI runs the complete test suite; package integrity
  and bounded package smoke pass. This is the primary development platform.
- **Windows x64:** native MSVC x64 Release build, essential Windows regression
  checks, final-revision Windows CI and native package smoke pass. Full Windows qualification remains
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

### Install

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

### License

GPL-3.0-or-later. Third-party notices are included in the packages and in
[LICENSE-AUDIT.md](LICENSE-AUDIT.md).
