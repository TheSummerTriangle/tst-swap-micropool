<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# Provenance record — MP-001, MP-002 and MP-003

## Bootstrap archive status

An early unreviewed bootstrap archive (not retained in this repository and not used as source) reported the following:

- Name: `tst-swap-micropool-bootstrap.zip`
- Declared SHA-256: `529b2742227a60233447082f307e70fe874901a703f0c054a714c3b86b3816a6`
- Declared observed checks: GCC 14.2, CMake 3.31.6, Debug/Release/ASan+UBSan PASS, 114 framing checks.

The archive was **not available** in the local workspace search performed for this implementation. Its checksum was therefore **not verified** and its contents were not inspected or imported.

MP-001 implements framing and foundation primitives independently from the framing contract recorded in this repository's architecture requirements. No claim is made that the source is identical to the unreviewed bootstrap archive. The independent framing test suite passes 374 checks in the qualification build (see `docs/receipts/mp-001/`).

## Original MP-001 files

All source, tests, CMake and documentation files in this repository other than the two items below were written for TST Swap MicroPool in MP-001 and are licensed GPL-3.0-or-later with SPDX headers. No source code was copied from `swap-dev/micropool-gui`, `swap-dev/swap-micropool`, `swap-dev/swap`, `swap-dev/SwapReferenceMiner`, `swap-dev/cryptonote-swap-pool` or `TheSummerTriangle/tst-miner`.

## Imported dependency: yyjson 0.10.0

Exact files copied without modification:

| File | SHA-256 | Provenance |
|---|---|---|
| `third_party/yyjson/yyjson.c` | `98489c068ab65298320710e5be4c1090af1b5676e41301a3525b2e732641aace` | yyjson 0.10.0 upstream commit `9ddba001a4ea88e93b46932e5c5b87b222e19a5f`; also exact file from TST Miner `f5836179...` `third_party/yyjson/` |
| `third_party/yyjson/yyjson.h` | `adce02aef5dfd868f7c0b632bd23bc0e79fa710b70d93bfe334c2bd15b21a41d` | Same |
| `third_party/yyjson/LICENSE` | `45e384d3d52c73cba3a64d6e6c25d47cd738cd8a55c30629e3201046eda62947` | MIT License, Copyright (c) 2020 YaoYuan |

Upstream verified: `git show 9ddba001a4ea88e93b46932e5c5b87b222e19a5f:src/yyjson.c` and `src/yyjson.h` produce the same hashes. CMake compiles with `YYJSON_DISABLE_UTILS=1`, `YYJSON_DISABLE_NON_STANDARD=1`, `YYJSON_DISABLE_FAST_FP_CONV=1` (reader enabled, UTF-8 validation enabled). Admission record: `third_party/README.md`.

## Imported fixture

`tests/fixtures/micropool-reject.jsonl` is an exact copy from `TheSummerTriangle/tst-miner` @ `f5836179886703455641c0174c56add6f9d9b5cf`, path `tests/fixtures/micropool-reject.jsonl`.

- SHA-256: `846969e94d551e1e13a2524e06a79521c4b7886a2393e1903de44a75cf57133e` (matches TST Miner `tests/fixtures/README.md`).
- Origin: captured from the legacy MicroPool on the TST capture host (commit `3988c3ed...`) on 2026-12-12 UTC using a disposable worker label; deliberate invalid test submission returned `-32502 wrong hash`.
- Contains no wallet address, password secret, key or proof; `pass` is literal `"x"` and `pre_pow` is a public historical job/template capture.
- Used only for offline parser and response-shape tests. Not live qualification.

## Not imported

- No original MicroPool `main.js`, `index.html`, Electron assets, `c29s_nowasm.js`, `c29s.js`, `c29s.wasm` or generated verifier.
- No `swap-micropool/build_c29s_js` C verifier source or third-party helper.
- No Swap daemon, consensus, wallet or RPC source.
- No SwapReferenceMiner, GGM, Photon/Tromp GPU kernels, binaries or PTX.
- No cryptonote-swap-pool code, Redis schemas, payouts or website assets.
- No TST Miner consensus/protocol source code, only the admitted yyjson files and fixture listed above.
- No private keys, wallet files, blockchain/LMDB data, node logs or credentials.

## MP-002 additions

MP-002 adopts Option A (audited pinned snapshot). The full per-file manifest with original revisions, hashes, licenses, copyright notices, modifications and admission justification is [`SOURCE-SNAPSHOT-MANIFEST.md`](SOURCE-SNAPSHOT-MANIFEST.md). Summary:

### TST Miner consensus snapshot

Source repository `TheSummerTriangle/tst-miner`, exact commit `f5836179886703455641c0174c56add6f9d9b5cf`, preserved notices (SPDX GPL-3.0-or-later, Copyright 2026 TST Miner contributors, Tromp cycle attribution/GPL-2.0-or-later alternative). Imported files:

| Snapshot path | Original path | Modifications |
|---|---|---|
| `include/tst/micropool/consensus/cuckaroo29s.hpp` | `include/tst/cuckaroo29s.hpp` | None (byte-identical) |
| `src/consensus/cuckaroo29s.cpp` | `src/consensus/cuckaroo29s.cpp` | Include path only |
| `src/consensus/cycle.hpp` | `src/consensus/cycle.hpp` | Include path only |
| `src/consensus/text.cpp` | `src/consensus/text.cpp` | Include path only |

Consensus file blobs were verified identical across `main` and the reviewed integration/release branches (commit list in manifest).

### BLAKE2b shared dependency

Exact files from official Swap v3.4.1 (`0e0cad7e...`) `src/crypto/cuckaroo/blake2{b-ref.c,.h,-impl.h}` copied unmodified to `third_party/blake2/` (CC0-1.0 selected; notices and CC0 text retained). SHA-256 values match upstream and TST Miner's admitted copy. Production and oracle each compile separate copies of this same source; independence limits are recorded in `CONSENSUS.md`.

### Independent official Swap oracle (test-only)

Unmodified official Swap v3.4.1 (`0e0cad7e...`, identical on reviewed master `32dd8f17...`) sources under `tests/oracle/swap/`: `cuckaroo29s.cpp/.h`, `blake2b-ref.c`, `blake2.h`, `blake2-impl.h`, `int-util.h`, `portable_endian.h`, `keccak.c/.h`, `hash.c`, `hash-ops.h`, `tree-hash.c`; plus official-source excerpts `difficulty64.inc` and `hashing_blob.inc` (hashes and paths in manifest). License texts retained under `third_party/licenses/` (`Swap-BSD.txt`, `Tromp-LICENSE.txt`, `CC0-1.0.txt`). Test-only adapter `tests/oracle/oracle.cpp/.hpp` and no-op `tests/oracle/include/warnings.h` are GPL-3.0-or-later authored files, outside the production library.

### Historical fixtures and full block blobs

- `tests/fixtures/swap-mainnet-{16276122,16276123,16276124}.txt`: exact copies from TST Miner (`f5836179...` fixture branch/PR, commit `5a3abad`/`743d669`), SHA-256 `eb2e71d3...`, `cd55663f...`, `475ee1cb...`.
- `tests/fixtures/swap-mainnet-<height>.block`: exact block blob hex extracted from the retained public mainnet RPC responses whose SHA-256 values are recorded in TST Miner's fixture README (`7bfce704...`, `40559178...`, `0b88f10d...`). SHA-256 of extracted files: `1252a2eb...`, `190543a3...`, `90ef62e8...`. No keys, wallet data, local paths or private infrastructure data.
- These blocks contain only the miner transaction. No retained daemon template fixture with additional real transactions is present; general multi-transaction template qualification is **BLOCKED** and recorded as such.

### New authored production files

`include/tst/micropool/consensus/keccak.hpp`, `src/consensus/keccak.cpp`, `include/tst/micropool/block_template.hpp`, `src/block_template.cpp`, `include/tst/micropool/verification.hpp`, `src/verification.cpp`, plus updates to job headers/source/CMake/tests/docs are authored GPL-3.0-or-later with SPDX headers. No private repository fetch is required for configure/build/test.

## Reproducibility and release gates

- Configure/build/test make no network requests and download nothing.
- Exact dependency/fixture hashes are recorded above and in receipts.
- Future public builds must not depend on inaccessible private repositories; consensus migration requirements are in `CONSENSUS-SHARING.md`.
- SQLite (MP-006) admission record: SQLite 3.55.0 amalgamation, archive SHA3-256 `d1ae05ff834bde94ce8d795034d3727ea12fae09711b96703539ba580b824214` (upstream-published, recomputed), archive SHA-256 `c3408626159420e3096ff78825648787eb92e3e1250ecbae1ea096cfeb1fd782`, `sqlite3.c` SHA-256 `d16663a4682aed21b2e595c68d94758b94c1efba655636093cf18f12b4c1df5a`, `sqlite3.h` SHA-256 `40f64c4288bb9ec835d5f8926bfcbb610e715af625d4041a4d82beaaa3945ed6`; public domain; unmodified (`../third_party/README.md`, `receipts/mp-006-r3/DEPENDENCY-HARDENING.md`). Web assets (MP-009) still require admission records before use.
- Qualification commands, toolchain versions, source commit identities and test results are stored under `docs/receipts/mp-001/` and `docs/receipts/mp-002/`.

## MP-003 additions

All MP-003 code, tests, observations, configuration, docs and receipts are
authored for TST Swap MicroPool and carry `SPDX-License-Identifier: GPL-3.0-or-later`
(or the comment-form equivalent in Markdown/CMake/Python). New authored files:

- `include/tst/micropool/server.hpp`, `server_config.hpp`, `template_source.hpp`,
  `candidate_sink.hpp`; `src/server.cpp`, `server_config.cpp`,
  `template_source.cpp`, `candidate_sink.cpp`, `server_main.cpp`;
- `tests/server_test_support.hpp`, `tests/unit/server_core_tests.cpp`,
  `tests/integration/server_wire_tests.cpp`, `server_transport_tests.cpp`,
  `server_limits_tests.cpp`, `tests/observations/server_observations.cpp`,
  `tests/check_server_cli.py`, `tests/observe_server.py`;
- `docs/SERVER.md`, `docs/SERVER-CONFIGURATION.md` and MP-003 updates to
  architecture/protocol/job-model/performance/release-gates/README/ROADMAP;
- `docs/receipts/mp-003/` qualification logs, observations and manifests.

MP-003 introduces **no new third-party dependency**. The native POSIX/Winsock
socket adapter uses platform system APIs (no imported socket/framework source);
tests and observation scripts use the existing admitted yyjson test link and
Python standard library only. No new fixtures or upstream source were imported;
MP-003 reuses the retained MP-002 historical fixtures.

External interoperability qualification used an unmodified local CPU-only TST
Miner test component (`build/tst-stratum-tests` from local TST Miner checkout
`af84126b7e2d1283349083f7ab6b79bb87c36562`, binary SHA-256 recorded in the
MP-003 receipt). It was executed read-only as a protocol client against the
isolated loopback server; no miner source was modified or imported and no GPU or
live mining workload was run. The captured fixture and historical block source
provenance remains as recorded above.

MP-003 qualification checks secret/local-path scanning, SPDX coverage for new
files, no new dependency/license admission, offline clean builds and all
MP-001/MP-002 regressions. Receipts are under `docs/receipts/mp-003/`.

## MP-003-R1 additions

MP-003-R1 is a correctness/lifecycle correction on `server/mp-003` adding no new
third-party dependencies, fixtures or imported source. New authored test
`tests/integration/server_recovery_deadline_tests.cpp` (GPL-3.0-or-later, SPDX)
and deterministic clock/hook seams in the authored server test support; updated
server/docs and a new separate receipt set `docs/receipts/mp-003-r1/` while
retaining `docs/receipts/mp-003/` unchanged. The optional CLI/monitor operator
requirement is recorded as an MP-009 roadmap deliverable only (not implemented in
MP-003-R1). External unmodified TST Miner CPU-only protocol test-component
interoperability is re-run read-only as before; no miner code imported/modified.


## MP-004 additions

All MP-004 code, tests, mock services, observation scripts, configuration,
documentation and receipts are original GPL-3.0-or-later work carrying SPDX
headers. New authored files:

- production headers/sources: `include/tst/micropool/daemon_http.hpp`,
  `include/tst/micropool/daemon_rpc.hpp`,
  `include/tst/micropool/daemon_bridge.hpp`, `src/daemon_http.cpp`,
  `src/daemon_rpc.cpp`, `src/daemon_bridge.cpp`; updates to
  `include/tst/micropool/{candidate_sink,jobs,server,server_config,template_source}.hpp`
  and `src/{candidate_sink,jobs,server,server_config,server_main,template_source}.cpp`;
  `CMakeLists.txt`;
- tests/mock/observation tooling: `tests/unit/daemon_rpc_tests.cpp`,
  `tests/unit/daemon_bridge_state_tests.cpp`,
  `tests/integration/daemon_rpc_fault_tests.cpp`,
  `tests/integration/daemon_bridge_pipeline_tests.cpp`,
  `tests/integration/server_daemon_lifecycle_tests.cpp`,
  `tests/daemon_test_support.hpp`, `tests/check_daemon_bridge_cli.py`,
  `tests/mock_swap_rpc.py`, `tests/observe_daemon_bridge.py`;
- documentation: `docs/DAEMON-BRIDGE.md`, `docs/RPC-CONTRACT.md`,
  `docs/TEMPLATE-LIFECYCLE.md` and MP-004 updates to architecture/server
  configuration/performance/release gates/provenance/README/ROADMAP/upstream/
  license audit;
- `docs/receipts/mp-004/` qualification evidence; all previous receipt sets are
  retained unchanged.

### MP-004-R1 review-closure additions

MP-004-R1 is original GPL-3.0-or-later work with SPDX headers, implemented on
`daemon/mp-004` at tested source commit
`74140a139d0957f5e274e00ed9401e9dc7f810cd`. It modifies existing MP-004
headers/sources/tests (`include/tst/micropool/{candidate_sink,daemon_bridge,server,template_source}.hpp`,
`src/{candidate_sink,daemon_bridge,server}.cpp`,
`tests/integration/{server_daemon_lifecycle_tests,server_recovery_deadline_tests,server_wire_tests}.cpp`,
`tests/unit/daemon_bridge_state_tests.cpp`, `CMakeLists.txt`) and adds
`tests/integration/server_authority_deadline_tests.cpp`. No new dependency,
library, fixture, configuration flag, imported source or miner modification is
introduced. R1 qualification evidence is under `docs/receipts/mp-004-r1/`;
`docs/receipts/mp-004/` and all earlier receipt sets are retained unchanged.
The external TST Miner protocol test-component was re-run read-only (same clean
checkout/commit/binary SHA-256 as recorded above); no miner code was modified or
imported and no GPU/live daemon workload was run.

### MP-004-R2 exact template work-lease binding additions

MP-004-R2 is a narrow GPL-3.0-or-later correction on `daemon/mp-004` (tested
source commit recorded in `docs/receipts/mp-004-r2/README.md`). It modifies
existing files only: `include/tst/micropool/{jobs,template_source,daemon_bridge,server}.hpp`,
`src/{jobs,daemon_bridge,server}.cpp`,
`tests/integration/{server_authority_deadline_tests,server_daemon_lifecycle_tests}.cpp`,
`tests/unit/daemon_bridge_state_tests.cpp`, R2 docs/receipts, and no new
dependency, third-party source, fixture, configuration flag, RPC schema field,
miner modification or live daemon access. `TemplateSnapshot` now retains a
32-byte self-computed `content_digest()` over its immutable content fields, and
events carry a `TemplateLeaseIdentity` paired with work deadlines; retained
snapshot accounting includes the fixed digest field. R2 qualification evidence
is under `docs/receipts/mp-004-r2/`; `docs/receipts/mp-004/`,
`docs/receipts/mp-004-r1/` and all earlier receipts are retained unchanged.
External unmodified CPU-only TST Miner protocol test-component interop is
re-run read-only; no GPU/live daemon workload is run.

### Official source inspection (not imported)

MP-004 inspected official Swap source read-only at pinned v3.4.1
`0e0cad7ed34420fb7132f1f100d0d42ddd6f1b6e` and reviewed master
`32dd8f1755cb4a602909f4979ebd5a5caf637855` for the RPC contract documented in
`docs/RPC-CONTRACT.md`. No Swap daemon/RPC/wallet source was copied into
production or tests (the existing MP-002 test-only oracle admission is
unchanged). No live Swap daemon or external node was contacted. No official
Boost-based 128-bit daemon execution occurred (**NOT RUN**).

### Dependencies, mock infrastructure and interoperability

- **No new third-party dependency, library, package or fixture was imported.**
  Production linking remains the admitted yyjson 0.10.0 and CC0 BLAKE2b plus
  platform socket system headers. The MP-004 HTTP client is a narrow strict
  in-repository HTTP/1.1 implementation (no imported HTTP/framework source);
  Python mock-RPC and observation scripts use the Python standard library only.
- Mock Swap JSON-RPC services use ephemeral loopback TCP listeners only
  (C++ test support and Python `tests/mock_swap_rpc.py`), deterministic
  historical fixture responses, synthetic mock wallet labels, and fault
  injection. No credentials, keys, wallet data, raw node logs or blockchain
  state are stored. The sanitized mock RPC transcript contains only method,
  request ID, result/error kind, byte count and error code.
- Unmodified CPU-only TST Miner protocol test component interoperability was
  re-run read-only against the MP-004 Release mock-RPC server from local
  checkout `af84126b7e2d1283349083f7ab6b79bb87c36562`
  (`build/tst-stratum-tests`, SHA-256
  `d9c54e74a6559ebc790a7944b92f470fb24f07cfd27b91264d94dd325b2fc889`,
  clean tree); no miner code was modified/imported and no GPU/live mining
  workload was run. See `docs/receipts/mp-004/tst-miner-interop.log`.
- Existing historical fixtures (heights 16276122-16276124,
  `micropool-reject.jsonl`) are reused unchanged; SHA-256 values remain as
  recorded in `tests/fixtures/README.md` and are re-checked in
  `docs/receipts/mp-004/fixture-hashes.log`.

### Multi-transaction fixture gate investigation

Authorized local research artifacts were searched read-only (local fixture
directories, retained `swapd-block-*.json` receipts, and local research/miner
trees, excluding external contact). Only the three retained `get_block`
responses/heights 16276122-16276124 exist, and each reports `num_txes == 0`
(miner-transaction-only). No actual `getblocktemplate` response with additional
real transactions, and no additional historical version-11 block with extra real
transactions, was found locally. The gate therefore remains **BLOCKED**;
synthetic transaction-hash-list tests remain algorithmic only.

Precise read-only acquisition procedure (requires **separate operator/supervisor
authorization**; do not run as part of MP-004):

1. Obtain explicit authorization for a single read-only capture window against
   an approved synced Swap node; do not alter/restart the daemon, do not use
   wallet keys, and do not enable mining/submission.
2. Confirm node identity/network with `get_info` (`nettype`, `version`,
   `height`, `target_height`, `offline`, `top_block_hash`, exact wide
   difficulty); record the exact node binary/source commit and capture UTC time.
3. Record a raw `get_info` response and SHA-256 outside the repository.
4. Capture at least one and preferably multiple historical blocks with
   `num_txes > 0`: call `getblock` by height or hash with `fill_pow_hash: true`
   and retain the exact raw RPC response (`block_header`, `blob`, `json`,
   `tx_hashes`, `miner_tx_hash`), its response SHA-256, height, canonical block
   hash, previous hash, and full block blob SHA-256. Prefer version-11 blocks
   with simple standard transactions and no sensitive/private addresses.
5. Capture actual `getblocktemplate` responses from the same synced node using a
   dedicated public/disposable receiving address (never a key or private
   wallet), `reserve_size: 0`, empty `extra_nonce` and empty `prev_block`; retain
   exact raw response JSON, response SHA-256, request parameters, node status
   snapshot, `height`, `prev_hash`, `difficulty`/`wide_difficulty`/
   `difficulty_top64`, `blocktemplate_blob`, `blockhashing_blob`, transaction
   count and tree root as independently recomputed. If additional transactions
   are not present in the first template, repeat after mempool activity without
   altering the node.
6. Keep raw captures and private evidence outside the public distribution;
   publish only supervisor-reviewed, sanitized fixtures with exact response/blob
   hashes, provenance (commit/revision/UTC/network), license/authorization
   decision and independent qualification results. Do not contact the existing
   live node from this repository without that separate authorization.


## MP-005 additions

MP-005 is original GPL-3.0-or-later work carrying SPDX headers on branch
`block/mp-005`, built on integrated MP-004 main
`ac227c8f4729903136941054778f2df5d1d6719e`. No new third-party dependency,
fixture, binary, wallet/key data, node log, blockchain DB or upstream source
tree was imported.

New authored production files:
- `include/tst/micropool/chain_rules.hpp` (official Swap consensus constants and
  unlock helper with pinned source references),
  `include/tst/micropool/candidate_admission.hpp`,
  `src/candidate_admission.cpp`,
  `include/tst/micropool/mock_chain.hpp`, `src/mock_chain.cpp`,
  `include/tst/micropool/block_submission.hpp`, `src/block_submission.cpp`.

Updated authored files:
- `include/tst/micropool/{block_lifecycle,block_template,daemon_http,daemon_rpc,server,server_config}.hpp`,
  `src/{block_lifecycle,block_template,daemon_http,daemon_rpc,server,server_config,server_main}.cpp`,
  `include/tst/micropool/server.hpp`/`CMakeLists.txt`.

New/updated tests, mock tooling, observations and docs:
- `tests/unit/block_submission_tests.cpp`,
  `tests/integration/block_submission_pipeline_tests.cpp`,
  `tests/observations/block_submission_observations.cpp`,
  `tests/check_block_submission_cli.py`,
  updates to `tests/daemon_test_support.hpp` (isolated mock chain RPC node,
  partial-request connection fault, deterministic submit/query ledger) and
  `tests/mock_swap_rpc.py` (deterministic mock chain/submit/fault modes;
  compact authored reference Keccak helper matching `tests/check_consensus.py`);
- `docs/CANDIDATE-ADMISSION.md`, `docs/BLOCK-SUBMISSION.md`,
  `docs/CHAIN-RECONCILIATION.md` and MP-005 updates to block lifecycle,
  RPC contract, architecture, release gates, performance, provenance, README,
  ROADMAP and server configuration;
- `docs/receipts/mp-005/` qualification evidence; all previous receipt sets are
  retained unchanged.

Official Swap v3.4.1 source (`0e0cad7ed34420fb7132f1f100d0d42ddd6f1b6e`) and
reviewed master reference (`32dd8f1755cb4a602909f4979ebd5a5caf637855`) were
inspected locally only for the MP-005 RPC/submission/identity/orphan/depth/
maturity contract audit documented in `docs/RPC-CONTRACT.md`; no official Swap
source was imported into production or test trees beyond the previously
admitted MP-002 oracle files. Mock submission isolation is loopback-only and
checks expected retained fixture bytes/identities; no live node was contacted.

### Process-local durability limitation

MP-005 candidate admissions, dedup identities, submission attempt/outcome
evidence, unknown outcomes and reconciliation state are in-memory only. A
process crash loses them. Durable candidate deduplication, persistent submission
receipts, restart-safe unknown-outcome recovery and persistent nonce epochs
remain MP-006 OPEN requirements.


## MP-005-R1 additions

MP-005-R1 is original GPL-3.0-or-later work on `block/mp-005` with SPDX headers
and no new third-party dependency, fixture, binary or imported upstream source.
It updates the authored block submission/HTTP/bridge/server/lifecycle/config
headers/sources, mock support/Python mock service/tests/observations and docs,
and adds `tests/block_submission_test_support.hpp` and
`tests/integration/block_submission_r1_tests.cpp` plus refreshed evidence under
`docs/receipts/mp-005-r1/`. MP-005 receipts under `docs/receipts/mp-005/` are
retained unchanged. Official Swap source remains read-only inspection only.
All candidate/attempt/dedup/evidence/pause state remains process-local
(MP-006 durability OPEN).


## MP-005-R2 additions

MP-005-R2 is original GPL-3.0-or-later work on `block/mp-005` with SPDX headers
and no new dependency, fixture, binary or imported upstream source. It updates
authored `block_submission` controller/header, server hooks/authority
transition code and docs, and adds `tests/integration/block_submission_r2_tests.cpp`
plus refreshed evidence under `docs/receipts/mp-005-r2/`. MP-005 and MP-005-R1
receipts remain unchanged. Official Swap source remains read-only inspection
only; all submission/dedup/authority state remains process-local (MP-006
durability OPEN).
