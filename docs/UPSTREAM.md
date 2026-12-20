<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# Upstream and protocol investigation

This audit is read-only source and metadata inspection. No upstream implementation was executed, no node was queried, no mainnet submission was made and no upstream source was imported into MP-001 except the separately recorded yyjson dependency and the captured test fixture in `PROVENANCE.md`.

## Reviewed repository revisions

| Repository | Revision reviewed | Role / finding |
|---|---|---|
| `swap-dev/micropool-gui` | `3988c3ed5fed52f3b07dbd3b5bdfc7f774bb5500` | Pinned original MicroPool GUI/Node backend. Protocol reference and failure-mode inventory. Not imported. |
| `swap-dev/swap-micropool` | `1bd3163f8b1526ed350a937b98a985978faed3f2` | Earlier Node CLI MicroPool; traces `c29s.js`/`c29s.wasm`/`c29s_nowasm.js` generated verifier origins. Not imported. |
| `swap-dev/swap` | `32dd8f1755cb4a602909f4979ebd5a5caf637855` (reviewed v3.4.1 `0e0cad7ed34420fb7132f1f100d0d42ddd6f1b6e` via TST admission) | Official daemon/consensus/RPC source. Primary external oracle/process target for future milestones; no code imported in MP-001. |
| `swap-dev/SwapReferenceMiner` | `bb215d694d45a4312e5420b2acae0c020429f8d7` | Legacy C#/CUDA/OpenCL reference miner and protocol messages. License/FAIR MINING mapping unresolved; not imported. |
| `swap-dev/cryptonote-swap-pool` | `4733293df81a76ed74c5f71a89346e5d5ca19ec8` | Public pool Node implementation; protocol dialect comparison. GPL-2.0-only text; custodial/payout machinery excluded; not imported. |
| `TheSummerTriangle/tst-miner` | `f5836179886703455641c0174c56add6f9d9b5cf` | Reviewed baseline and current `main` at inspection time. Docs, consensus files, protocol implementation, fixture and Observatory contract inspected. No miner modification. |

## TST Miner revision check

Current `main` at inspection: `f5836179886703455641c0174c56add6f9d9b5cf` (`docs(readme): present current miner capabilities and release boundaries (#34)`, 2026-12-14). It matches the reviewed baseline pinned for this project.

Read-only inspection also resolved these integration/release branch heads:

| Branch | Commit | Consensus file blobs |
|---|---|---|
| `main` | `f5836179886703455641c0174c56add6f9d9b5cf` | base |
| `release/mocha-2.1-integration` | `267f59febc7c35006e9adaf35fe9797acfb6ba18` | identical |
| `production/mocha-2.1-release` | `0148bf511f86bc3b997fed988eb27a6e05a3ef04` | identical |
| `production/observatory-2` | `d2f9e3ea3408bb7f589c1b2dca5a6fb70a7332f6` | identical |
| `feat/swap-pool` | `851b1819889756e3853deb1c2cbf68f891e1b27e` | identical |
| `refactor/swap-pool-dialect` | `8249ec60102f1bf5af759ab0efa87bb0a857704e` | identical |
| `dist/dist-001` | `1f063f379e7fadf7e0dceedb252c1670375a81e5` | identical |

"Identical" means the exact Git blob IDs of `include/tst/cuckaroo29s.hpp`, `src/consensus/cuckaroo29s.cpp`, `src/consensus/text.cpp` and `src/consensus/cycle.hpp` match across all listed branches (`fa58457d0aaf...`, `bbaf3cbd58cd...`, `de9fe8fba1...`, `537b3f9e1a...`). This is a source-tree comparison, **not** a qualification claim for newer branches; later campaigns must re-check exact revisions and tests before relying on any consensus behavior.

Pinned-commit file SHA-256 values recorded for the migration proposal:

| TST Miner path @ `f5836179...` | SHA-256 |
|---|---|
| `include/tst/cuckaroo29s.hpp` | `3f54a54d7ba3a0b40add84b9d08d3f6d22d5f964db9c95f9da02a83a51489120` |
| `src/consensus/cuckaroo29s.cpp` | `a861f561098e81cb8e9c74f888ae1b0ea16c1ae7861f4c4122d6073c3d4c7743` |
| `src/consensus/text.cpp` | `da0c3e3065bc9a080a10ea1e99c30171b56659b9a687a006934e3e07d0b0f8fb` |
| `src/consensus/cycle.hpp` | `5296094b249e08553830e41801b192eda63727da1427ead8d6dec95f458398fd` |
| `src/consensus/coin.cpp` | `d7e95241bdf988a09dd224c4cf8da157e89890bf3916464e4df692f969171b44` |
| `docs/UPSTREAM.md` | `9147f9c2995d91bc9352114619286f56b2765b11cafd8b727e62e5d640872ee3` |
| `docs/STRATUM.md` | `3ed178484cb41e03a0d9df5e0c433a32f62dd25c144f073afa030c05fa50890e` |
| `docs/VERIFIER.md` | `b9ef1ca27da0789ac65826be52a608d799de00087332051635dac649e4ca95a3` |
| `docs/OBSERVATORY.md` | `5afd459dabb532a12e93c5ee7890236d77d5881ee1e1d8cb72b9396e76232cf6` |
| `tests/fixtures/README.md` | `64d4e64f72176c8a96f9406148f8df58651b1f7fff50e76a090da26dfeac9687` |

## Original MicroPool observations

From pinned `main.js` @ `3988c3ed...` and `micropool.js` @ `1bd3163f...`:

- Electron GUI starts an inline Node TCP server listening on `0.0.0.0`, default pool port 14650 and local control port 14651 (`on-block-notify` trigger); templates refresh on a 100 ms timer; daemon calls use `/json_rpc`.
- Login uses `params.login`, `pass`, `agent`. The original splits fixed difficulty at first `.`, uses JavaScript coercion/`parseFloat` semantics and defaults invalid/`<1` suffix to difficulty 1 (`login` becomes the prefix). TST MicroPool preserves valid positive-integer suffix behavior and rejects malformed suffix values explicitly (documented in `PROTOCOL.md`).
- Login reply: `{"id":...,"jsonrpc":"2.0","method":"login","result":"ok","error":null}`.
- Job: generated per worker on template change; `job_id` is a random decimal string (`seq()`), `difficulty` is a JavaScript number, `height`, `pre_pow` = `blockhashing_blob.slice(0,-16) + miner.nextnonce()`. `nextnonce()` increments a shared `jobcounter` into a 4-byte big-endian buffer, reverses it (little-endian bytes), appends four zero bytes, making an 8-byte little-endian nonce8. This allocation resets across process restarts and is shared globally; TST replaces it with an explicit epoch/sequence allocator.
- Job delivery: response to `getjobtemplate` uses `result` and `method:"getjobtemplate"`; template refresh pushes new `getjobtemplate` result with id `"Stratum"`. Miner accepts pushed updates.
- Submit: accepts `height`, `job_id`, `nonce`, `pow`, optional `edge_bits`; original ignores `height`, `job_id` and `edge_bits` for validation, uses `current_hashblob`/`miner.jobnonce` instead, rejects `nonce == 0` as missing (falsy), builds 128-byte cycle as little-endian uint32s, appends 4-byte search nonce big-endian to hashing blob for verifier, checks current/previous hashing blobs for stale/old, checks duplicate `pow` by joined string, checks difficulty, returns `ok`/`stale`/`-32502 wrong hash`/`-32503 duplicate`/`-32501 low diff`.
- On block target hit, original copies jobnonce at byte 39, nonce at 47, 32 proof uint32 LE at 51 into `current_blob`, calls `submitblock` and unconditionally increments block counters / calls `updateJob` in callback without checking callback error/result (see `BLOCK-LIFECYCLE.md`).
- Original `verify_c29s` and `check_diff` come from generated Emscripten build `c29s_nowasm.js` in `micropool-gui` and `c29s.js`/`c29s.wasm` in `swap-micropool`; sources in `swap-micropool/build_c29s_js/` include `cuckaroo29s.c`, BLAKE2 files, `int-util.h` and `portable_endian.h`. No generated artifact or source was imported.

## Swap node RPC contract

From `swap-dev/swap` @ `32dd8f17...` (`src/rpc/core_rpc_server.cpp`, `core_rpc_server_commands_defs.h`, `src/cryptonote_basic/cryptonote_format_utils.cpp`):

- `getblocktemplate` request fields: `reserve_size` (max 255), `wallet_address`, `prev_block`, `extra_nonce`; nonempty `extra_nonce` and nonzero reserve size are not combined; subaddresses rejected.
- Response fields: `difficulty` (low 64 decimal), `wide_difficulty` (**hex string** `"0x..."`, lowercase, no leading zeroes, from `cryptonote::hex`), `difficulty_top64` (high 64 decimal), `height`, `reserved_offset`, `expected_reward`, `prev_hash`, `seed_height`, `seed_hash`, `next_seed_hash`, `blocktemplate_blob` (full serialized block hex), `blockhashing_blob` (header+suffix hex), plus status. `store_difficulty` populates wide difficulty fields; see `RPC-CONTRACT.md` for exact MP-004 source audit.
- `get_block_hashing_blob`: for `major_version >= HF_VERSION_CUCKOO`, serializes major version varint, minor version byte, timestamp, prev_id, transaction tree root hash, transaction count + 1 varint (`tx_hashes.size()+1`), then for `major_version >= HF_VERSION_NONCE8` appends 8-byte `nonce8`. It excludes miner search nonce and full transaction bodies.
- Header serialization/hashing contract recorded by TST Miner verifier: v10/v11 hashing blob = `major_u8 | minor_u8 | timestamp_le64 | previous_32 | tree_root_32 | tx_count_varint | [nonce8_le64 v11]`; block header encoding uses varints for major/minor/timestamp, previous_32, nonce8 LE v11, search nonce LE32, proof 32x uint32 LE. These encodings differ and must not be treated interchangeably.
- `submitblock`: request is a vector of hex block blobs; node checks exactly one element, parses full block, checks size, calls `handle_block_found`, returns `status:"OK"` or JSON-RPC error; node acceptance is not proof of chain confirmation.
- Difficulty comparison in official source uses exact wide arithmetic and 64-bit path sentinel behavior; TST Miner's `docs/VERIFIER.md` records official oracle checks and full 128-bit formula analysis.

## TST Miner implementation inspected (read-only)

Files inspected at `f5836179...`:

- `include/tst/cuckaroo29s.hpp`, `src/consensus/cuckaroo29s.cpp`, `src/consensus/text.cpp`, `src/consensus/cycle.hpp`, `src/consensus/coin.cpp`: CPU-only portable C++20 consensus API (keys, SipHash block, cycle validation, proof codecs, BLAKE2b, exact 128-bit difficulty comparison, header encodings, hex/decimal parsers). See `CONSENSUS-SHARING.md`.
- `src/stratum/protocol.cpp`, `src/stratum/swap_pool_dialect.cpp`, `include/tst/stratum.hpp`, `src/stratum/json.hpp`: transport-independent client state machine, exact raw JSON numbers, bounded pending/request queues, job duplicate/replacement detection, stale/late accounting, captured MicroPool dialect handling. Informs `PROTOCOL.md`; no code copied.
- `docs/UPSTREAM.md`, `docs/STRATUM.md`, `docs/VERIFIER.md`, `docs/OBSERVATORY.md`, `tests/fixtures/README.md`: protocol, consensus, fixture and telemetry references; hashes recorded above.
- `tests/fixtures/micropool-reject.jsonl`: captured 2026-12-12 legacy MicroPool exchange on the TST capture host with disposable worker label, SHA-256 `846969e94d551e1e13a2524e06a79521c4b7886a2393e1903de44a75cf57133e`; copied as a test fixture with provenance.
- `third_party/yyjson/` exact yyjson 0.10.0 files admitted by TST Miner; copied for MP-001 protocol parsing with hashes verified against upstream commit `9ddba001a4ea88e93b46932e5c5b87b222e19a5f`.

## Observatory contract inspected

`docs/OBSERVATORY.md` @ `f5836179...` defines Observatory v1: opt-in loopback-only `127.0.0.1` monitor API, `GET/HEAD /v1/telemetry`, JSON schema version 1, no CORS/origin cross-site use, bounded requests, no credentials/proofs/pool addresses, and an explicit rule that a MicroPool/coordinator extension should supply a distinct source with declared units and sampling boundaries. See `OBSERVATORY-INTEGRATION.md`.

## Limits of this investigation

- No upstream miner, pool, wallet or node was executed for MP-001.
- No live network or production service was contacted for protocol qualification; only local Git/HTTPS source reads from public repositories and local fixture replay.
- The captured fixture proves offline request parsing/encoder shape compatibility only; live pool compatibility, consensus correctness and block construction remain gates for later milestones.
- License findings are in `LICENSE-AUDIT.md`; no license ambiguity was resolved by assumption.


## MP-002 upstream addendum

- Re-checked `TheSummerTriangle/tst-miner` current `main` = `f5836179886703455641c0174c56add6f9d9b5cf`; consensus blobs also checked identical on reviewed integration/release heads recorded in `SOURCE-SNAPSHOT-MANIFEST.md`.
- Historical mainnet fixtures and the fixture-qualified verifier originate from TST Miner PR #11 (`5a3abad`/`743d669`, `fix/swap-mainnet-fixtures`) and were merged through `feat/swap-pool`/`main` lineage reviewed at `5a3abad`/`528c730`/`5a...`; the exact fixture files are copied into this repository with hashes.
- Official Swap oracle pinned to v3.4.1 `0e0cad7ed34420fb7132f1f100d0d42ddd6f1b6e`; reviewed master `32dd8f1755cb4a602909f4979ebd5a5caf637855` was verified byte-identical for all imported oracle source files.
- No upstream miner/pool/wallet/daemon was executed or modified for MP-002; no live node contact or submission occurred.

## MP-003 interop addendum

MP-003 added a headless isolated server and reused the pinned upstream protocol
fixture shapes. No upstream repository was modified or contacted. An existing
unmodified CPU-only TST Miner test component (`tst-stratum-tests
--test-live-transport` / `--test-live-pipeline`) was executed read-only over
loopback ephemeral TCP against the MP-003 mock server from a local checkout at
`af84126b7e2d1283349083f7ab6b79bb87c36562` (binary SHA-256 and output recorded in
`docs/receipts/mp-003/`). This qualifies a protocol client/test component, not
physical mining, CUDA workload, live daemon or mainnet interoperability.


## MP-004 RPC contract addendum

MP-004 performed a read-only source audit of official Swap v3.4.1
`0e0cad7ed34420fb7132f1f100d0d42ddd6f1b6e` (and verified byte-identical RPC/
difficulty/format files at reviewed master `32dd8f1755cb4a602909f4979ebd5a5caf637855`).
The full contract (endpoints, envelopes, `get_info`/`getblocktemplate`/header
schemas, exact wide difficulty representation, reserve-size/wallet behavior,
sync/BUSY semantics, errors, optional ZMQ publisher and non-enabled submitblock)
is recorded in [`RPC-CONTRACT.md`](RPC-CONTRACT.md). No live Swap daemon was
contacted and no Swap source was copied. No additional retained multi-transaction
daemon template fixtures were found in the authorized local research artifacts;
the multi-transaction gate remains BLOCKED and a precise read-only acquisition
procedure is recorded in [`PROVENANCE.md`](PROVENANCE.md).
