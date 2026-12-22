<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# TST Swap MicroPool 0.1.0-early-access Early Access — public publication plan

Status: **executed; kept as a historical record.** The 0.1.0-early-access
pre-release was published on 2026-12-21 and this repository is public. The
checklist below is the plan as it was written before publication, and it is not
current user documentation.
Publication was coordinated with TST Swap Miner.

## Product identity

- Preserve the product name **TST Swap MicroPool** and the repository name
  `TheSummerTriangle/tst-swap-micropool`.
- Release tag/name: `v0.1.0-early-access` — **TST Swap MicroPool 0.1.0-early-access**.
- Keep the early-access status, GPL-3.0-or-later license, upstream notices and
  all documented qualification limitations unchanged.

## Public source snapshot

The public source snapshot is prepared from the sanitized release commit and:

- excludes `docs/receipts/` and private development history;
- excludes `.git` history and does not rewrite any existing commits;
- removes internal machine aliases, private research coordination references
  and local evidence-store references from distributable documentation;
- retains source, build configuration, vendored dependencies and licenses,
  tests, packaging recipes, fixtures, operator documentation and the
  qualification-limitation records;
- retains the existing private repository, its complete commit history and all
  qualification evidence locally.

## Release assets

Both platform packages are rebuilt only at the packaging layer from the same
sanitized source revision, reusing the previously verified Linux x86_64 and
Windows x64 binaries. No runtime feature, protocol, persistence or submission
code is changed. Assets:

- `tst-swap-micropool-linux-x86_64.tar.zst`
- `tst-swap-micropool-win64.zip`
- `tst-swap-micropool-corresponding-source.tar.zst`
- `corresponding-source.manifest.json`
- `build-receipt.json`
- `SHA256SUMS`
- release verification and binary-provenance records

The package manifests bind the sanitized source revision and retain the package
qualification limitations. Existing binaries are reused only where their source
provenance remains valid; their hashes are recorded unchanged.

## Owner-approval checklist

1. Review and accept the sanitized public documentation and public source
   snapshot verification.
2. Confirm coordination with TST Swap Miner for the same publication window.
3. Confirm release signing status (the 0.1.0-early-access artifacts remain
   unsigned; no signing key exists) and explicit publication authorization.
4. Confirm the draft release tag/target and final asset `SHA256SUMS`.
5. Publish the draft release only after approval; verify public asset links and
   checksums.
6. Change repository visibility only after separate owner approval and the
   coordinated announcement. Do not force-push or rewrite shared history.
7. If repository visibility changes, keep historical private evidence and
   qualification receipts out of the public tree and record the publication
   decision.
8. After the draft release is published, confirm that the README download and
   checksum links resolve, then revise the pre-release notices that no longer
   apply: the README sentence stating that TST Swap Miner has had no public
   release (when the miner publishes), and the Early Access notice only if the
   release status changes. Record each revision in the release notes. Re-run
   `docs/showcase-001/check_showcase.py` in the same commit.

## Remaining qualification boundary

Publication preparation does not close or relabel any gate:

- **MP-007B W-1..W-3** full native Windows qualification remains open.
- **MP-011** seven-day endurance, restart/reorg/failure drills, physical
  power-loss and operator production qualification remain open/not run.
- Release signing remains absent; packages are unsigned.
- Previously open protocol, persistence and performance gates remain as
  recorded in [RELEASE-GATES.md](../RELEASE-GATES.md).
