<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# Shared consensus investigation and migration proposal

## Inspected TST Miner consensus components

Read-only inspection at `TheSummerTriangle/tst-miner` @ `f5836179886703455641c0174c56add6f9d9b5cf`:

- `include/tst/cuckaroo29s.hpp` — public CPU consensus API: BLAKE2b-256, key derivation from exact `pre_pow` + 4-byte nonce, `sipblock`/`sipblock64`, cycle validation, packed codecs, cycle hash, node hash byte reversal, exact 128-bit difficulty `meets_difficulty`, `verify`, v10/v11 `hashing_blob`, `serialize_block_header`, exact text parsers.
- `src/consensus/cuckaroo29s.cpp`, `src/consensus/cycle.hpp`, `src/consensus/text.cpp` — portable standard C++20 implementation, no GPU/vendor types, bounded proof/header inputs, explicit error enum.
- `src/consensus/coin.cpp`, `include/tst/coin.hpp` — thin XWP coin adapter.
- `docs/VERIFIER.md` — verifier contract, bounds, difficulty arithmetic, official oracle cross-check history and open mainnet-positive gate notes.
- `third_party/swap-c29/` — admitted official Swap test oracle + BLAKE2 reference + license notices; BLAKE2 is also used in production verifier via TST's admitted CC0 copy.
- Official Swap source pinned in TST records: v3.4.1 `0e0cad7ed34420fb7132f1f100d0d42ddd6f1b6e`; reviewed master `32dd8f1755cb4a602909f4979ebd5a5caf637855`.
- Existing admitted BLAKE2 implementation: `third_party/swap-c29/blake2b-ref.c` from Swap v3.4.1 (CC0/OpenSSL/Apache-2.0 alternatives; TST selects CC0; expected source hash recorded in `UPSTREAM.md`).

File hashes and branch comparisons are in `UPSTREAM.md`. All listed consensus file blobs were identical across the inspected `main` and release/integration branch heads; this is not a qualification claim for those branches.

## Requirements for sharing

1. MicroPool and TST Miner must verify proofs independently on CPU from the exact job `pre_pow`, search nonce, 32 edges and exact share/network difficulties. Miner-reported verification is never trusted.
2. MicroPool must preserve an **independent official Swap oracle** (pinned official verifier/daemon) in qualification tests. Miner and pool agreeing with each other is not sufficient evidence of consensus correctness.
3. No GPU/vendor types, networking, wallet or protocol state may enter the consensus boundary.
4. Exact commits, file hashes, license notices and offline reproducibility must be recorded.
5. No disruptive extraction/reorganization of TST Miner during MP-001.
6. Do not assume newer branches have qualified consensus changes; pin exact revisions and rerun differential/oracle qualification.
7. Public builds must be reproducible from public sources and must not depend on inaccessible private repositories.

## Options evaluated

### A. Audited, pinned source snapshot

Copy the specific admitted consensus files from a pinned TST Miner commit (or equivalent standalone subset) into `tst-swap-micropool` with a snapshot manifest recording commit, paths, SHA-256, licenses/notices and provenance. Add an independent official Swap oracle under `tests/oracle` (test-only, with its own notices) and MicroPool-specific differential tests.

- **Strengths:** simplest and lowest risk in MP-002; offline/reproducible; no new repository/package/release pipeline; exact source is reviewable in one tree; license notices preserved.
- **Costs:** code duplicated between miner and pool; changes must be synchronized deliberately by re-pinning; risk of drift if one project updates without the other.
- **MP-001 action:** no import. Recommended bridge for MP-002 after supervisor approval.

### B. Independent shared consensus repository

Create a separate shared repository (or library repository) consumed by both miner and MicroPool as a pinned submodule/package.

- **Strengths:** single source of truth; independent versioning and test ownership.
- **Costs:** new repository/provenance/release workflow; submodules/binary packages complicate offline and public builds; extraction from TST Miner is disruptive and outside MP-001; private-repo dependency risk for eventual public builds; governance/license ownership review needed.
- **Decision:** not now. Revisit only after MP-002/MP-011 if two independently qualified consumers justify it and public reproducibility is proven.

### C. Versioned standalone consensus library

Package the consensus implementation as a versioned standalone C++20 library (in-repo target or separately released source tarball) with a frozen API/ABI-like compatibility contract and its own version manifest, consumed by both projects.

- **Strengths:** clean ownership boundary; explicit compatibility versioning; can evolve to a separate package/repository later; no protocol/network/GPU coupling.
- **Costs:** extraction/API stabilization work is disruptive during MP-001; must preserve current API semantics (`Edge`, `Difficulty`, errors, header bounds) and independent oracle tests; release engineering overhead.
- **Decision:** long-term target (C) after MP-002 proves the consensus boundary and after qualification; can be reached by evolving the pinned snapshot from option A without destabilizing TST Miner.

## Recommendation

For **MP-002**, adopt **Option A: audited pinned source snapshot** with strict provenance and independent official Swap oracle tests, while structuring the snapshot under `include/tst/micropool/consensus/` and `src/consensus/` with a version manifest so it can later become Option C. Do not perform a disruptive extraction from TST Miner in MP-001, do not add a private-repository dependency, and do not claim consensus qualification before official-oracle differential evidence passes. **MP-002 priority:** exact full-template preservation/header/block construction and independent official Swap oracle qualification; miner and pool agreeing with each other is not sufficient evidence of consensus correctness.

## Compatibility and reproducibility requirements for MP-002 migration

1. Pin exact source repository/revision(s); record per-file SHA-256, license/SPDX headers and third-party notices (Tromp attribution/GPL-2.0-or-later alternative, BLAKE2 CC0 notice, Swap BSD notices where oracle files are used).
2. Preserve public semantics required by TST Miner and MicroPool: exact `pre_pow` max length 251 bytes, 29-bit edges/32-edge sorted cycle, big-endian search nonce for key derivation, little-endian serialized nonce/edges, proof packing 116 bytes/encoded 128 bytes, exact 128-bit difficulty including sentinel behavior, explicit zero-difficulty rejection, v10/v11 header encodings.
3. Keep consensus target independent: no protocol JSON, sockets, jobs, daemon RPC, telemetry or GPU dependencies.
4. Add independent official Swap oracle build/tests (pinned official source/verifier, test-only) plus Python/exact-integer arithmetic checks where applicable; retain the official oracle outside the production library.
5. Require positive fixture/receipt qualification (including attributable known-good mainnet proof data if the TST gate remains open), negative mutations, exact difficulty boundaries and header serialization differentials before any block submission path is enabled.
6. Verify file licenses and notice retention at every snapshot update; reject incompatible GPLv2-only or unknown-license files.
7. Make configure/build/test offline and deterministic; no network fetches; record compiler/CMake versions and commit identities in receipts.
8. Add a snapshot manifest file (source commit, files/hashes, license selection, test commands/results) and require independent reviewer approval on every consensus snapshot change.
9. Keep MicroPool's block serialization/construction (MP-002) qualified against the official oracle and never rely solely on miner/pool agreement; do not enable live submission before MP-004/MP-005 gates.

## Current status

MP-001 imported no consensus code. MP-002 adopts **Option A** and imports the audited pinned snapshot recorded in `SOURCE-SNAPSHOT-MANIFEST.md`:

- Source repository: `TheSummerTriangle/tst-miner`.
- Selected revision: `f5836179886703455641c0174c56add6f9d9b5cf` (current `main` at inspection; reviewed baseline). Consensus blobs were checked identical on the reviewed integration/release heads (`release/mocha-2.1-integration`, `production/mocha-2.1-release`, `production/observatory-2`, `feat/swap-pool`, `refactor/swap-pool-dialect`, `dist/dist-001`, `dist/dist-001b`, `build/reproducible-ship`). Selection is by reviewed content and qualification evidence, not simply newest branch head.
- Snapshot files: `include/tst/cuckaroo29s.hpp`, `src/consensus/cuckaroo29s.cpp`, `src/consensus/text.cpp`, `src/consensus/cycle.hpp`; placed under `include/tst/micropool/consensus/`, `src/consensus/`, with only include-path updates recorded in the manifest.
- Shared BLAKE2: `third_party/blake2/` (CC0 reference, exact Swap v3.4.1 files).
- Independent official oracle: `tests/oracle/swap/` from official Swap v3.4.1 `0e0cad7ed34420fb7132f1f100d0d42ddd6f1b6e` (files identical on reviewed master `32dd8f1755cb4a602909f4979ebd5a5caf637855`) plus an independent Python reference suite.
- Fixtures and license/provenance records are in `tests/fixtures/README.md`, `PROVENANCE.md`, `LICENSE-AUDIT.md` and `docs/receipts/mp-002/`.

The implementation is offline CPU-only and has no live daemon, network or production submission path. See `CONSENSUS.md` and `BLOCK-CONSTRUCTION.md` for semantics and limitations, including the blocked real multi-transaction template fixture gate.
