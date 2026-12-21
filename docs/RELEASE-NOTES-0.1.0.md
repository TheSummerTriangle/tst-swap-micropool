<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# TST Swap MicroPool 0.1.0-early-access — Early Access

TST Swap MicroPool is a self-hosted, native, lightweight personal solo-mining
pool for Swap (XWP), designed to pair with TST Swap Miner. This
**0.1.0-early-access** release is an unsigned preview: not production-ready, not
release-signed and accompanied by the open qualification gates recorded in
[RELEASE-GATES.md](RELEASE-GATES.md).

## Downloads

**TST Swap MicroPool 0.1.0-early-access — Early Access**

Release page: <https://github.com/TheSummerTriangle/tst-swap-micropool/releases/tag/v0.1.0-early-access>

- **Linux x86_64:** [`tst-swap-micropool-linux-x86_64.tar.zst`](https://github.com/TheSummerTriangle/tst-swap-micropool/releases/download/v0.1.0-early-access/tst-swap-micropool-linux-x86_64.tar.zst)
- **Windows x64:** [`tst-swap-micropool-win64.zip`](https://github.com/TheSummerTriangle/tst-swap-micropool/releases/download/v0.1.0-early-access/tst-swap-micropool-win64.zip)
- **Corresponding source:** [`tst-swap-micropool-corresponding-source.tar.zst`](https://github.com/TheSummerTriangle/tst-swap-micropool/releases/download/v0.1.0-early-access/tst-swap-micropool-corresponding-source.tar.zst)
- **Checksums and provenance:** [`SHA256SUMS`](https://github.com/TheSummerTriangle/tst-swap-micropool/releases/download/v0.1.0-early-access/SHA256SUMS) and [`tst-swap-micropool-provenance.zip`](https://github.com/TheSummerTriangle/tst-swap-micropool/releases/download/v0.1.0-early-access/tst-swap-micropool-provenance.zip)

The provenance ZIP contains the build receipt, source manifest, verification
reports and qualification disclosures.

Both platform packages are built from the same verified source revision. Each
package contains its own `manifest.json`, `SHA256SUMS`, operator documentation,
licenses and retained mock fixtures.

## Highlights

- **Linux x86_64 and Windows x64 packages** with the headless server, Mocha
  console, setup wizard, unified and direct launchers, packaged fixtures,
  licenses and checksums.
- **Corresponding source archive** with build files, vendored dependencies,
  tests, packaging recipes and operator documentation, plus an external source
  manifest and top-level `SHA256SUMS`.
- **Native Windows portability:** Winsock/WSAPoll transport, loopback
  owner-wake, atomic config/preferences/telemetry replacement, UTF-8/VT console
  display, raw console keyboard input with terminal restoration, setup wizard,
  `.cmd` launchers and a native package smoke.
- **Deterministic packaging:** fixed epochs/metadata, sorted archive members,
  deterministic manifests/checksums and a clean-room compare mode.
- **Operator surface:** explicit mock, live-isolated and explicit mainnet opt-in
  modes; durable SQLite WAL ledger; read-only Mocha monitor; bounded queues and
  storage; no developer fee, account, payout engine, cloud service or private
  key custody.

## Measured comparison with the original MicroPool

One controlled five-minute mainnet first-light comparison (MP-010B) used the
same Windows RTX 3080 12 GB miner, GPU, driver and loopback mainnet daemon
(difficulty 8) across two ~300 s windows:

| Metric | Original MicroPool | TST Swap MicroPool | Note |
|---|---:|---:|---|
| Miner share RTT mean (p95 / max) | 13.397 ms (21 / 29 ms) | 0.441 ms (1.0 / 1.0 ms) | ~30x lower mean |
| Pool resident memory mean (max) | 153,523 kB (159,852 kB) | 8,554 kB (8,712 kB) | ~17.9x lower mean |
| Pool CPU mean (% of one logical core) | 6.296% | 16.745% | +2.66x mean; exact verification/bridge work |
| Shares accepted in window | 128 / 128 | 136 / 136 | 0 rejected/stale/lost in both |
| Miner rolling graph rate mean | 13.745 g/s | 13.671 g/s | -0.54%, within rolling variation |
| Blocks | 17 `BLOCK FOUND` log lines | 13 new confirmed, 0 rejected/unknown/orphaned | probabilistic discovery |
| Pool errors | 0 error log lines | 0 warnings/errors | healthy throughput window |

`g/s` is completed Cuckaroo29s graphs per second. This is a single five-minute
observation, **not a benchmark campaign, endurance run or production
qualification**. Block discovery is probabilistic; the new pool used more CPU
and substantially less resident memory in this window.
Source: `docs/receipts/mp-010b/comparison.md`.

## Platform support and remaining limitations

- **Linux x86_64:** Release CI runs the complete test suite; package integrity
  and bounded package smoke pass. This is the primary qualified development
  platform.
- **Windows x64:** native MSVC x64 Release build, essential Windows regression
  checks and native package smoke pass in CI. Full **MP-007B W-1..W-3** Windows
  qualification remains open (clean Debug build, warning-free acceptance, full
  all-C++-target Windows CTest, applicable sanitizer/qualification runs and
  independent W-3 receipt review).
- **MP-011 remains open/not run:** seven-day endurance, restart/reorg/failure
  drills, physical power-loss qualification and the operator production gate
  were not performed.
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
