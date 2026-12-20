<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# MP-002 source snapshot manifest

## TST Miner consensus snapshot (Option A)

| Field | Record |
|---|---|
| Original repository | `https://github.com/TheSummerTriangle/tst-miner` |
| Exact source commit | `f5836179886703455641c0174c56add6f9d9b5cf` (`docs(readme): present current miner capabilities and release boundaries (#34)`) |
| Reviewed branch check | Consensus blobs identical on `main` and `release/mocha-2.1-integration` `267f59fe...`, `production/mocha-2.1-release` `0148bf51...`, `production/observatory-2` `d2f9e3ea...`, `feat/swap-pool` `851b1819...`, `refactor/swap-pool-dialect` `8249ec60...`, `dist/dist-001` `1f063f37...`, `dist/dist-001b` `2e3a14fd...`, `build/reproducible-ship` `399c6aab...` |
| Applicable license | Project GPL-3.0-or-later; source SPDX `GPL-3.0-or-later`; Copyright (c) 2026 TST Miner contributors; cycle rules/edge algorithm attribution John Tromp with GPL-2.0-or-later alternative selected from Tromp's license |
| Admission justification | Audited portable CPU C++20 consensus boundary, no GPU/network/vendor types; qualified by official Swap oracle and mainnet fixtures; Option A avoids disruptive extraction or private dependencies |
| Modifications | Snapshot files keep original code and notices; only local header include paths were adjusted (`tst/cuckaroo29s.hpp` → `tst/micropool/consensus/cuckaroo29s.hpp`). No algorithmic or behavioral changes |

| Original path @ `f5836179...` | Snapshot path | Original SHA-256 | Snapshot SHA-256 |
|---|---|---|---|
| `include/tst/cuckaroo29s.hpp` | `include/tst/micropool/consensus/cuckaroo29s.hpp` | `3f54a54d7ba3a0b40add84b9d08d3f6d22d5f964db9c95f9da02a83a51489120` | `3f54a54d7ba3a0b40add84b9d08d3f6d22d5f964db9c95f9da02a83a51489120` |
| `src/consensus/cuckaroo29s.cpp` | `src/consensus/cuckaroo29s.cpp` | `a861f561098e81cb8e9c74f888ae1b0ea16c1ae7861f4c4122d6073c3d4c7743` | `a8618639703d28b5565d47fc2073a8e14f6a914bffab6dea0f09a628b015ee1a` |
| `src/consensus/cycle.hpp` | `src/consensus/cycle.hpp` | `5296094b249e08553830e41801b192eda63727da1427ead8d6dec95f458398fd` | `efeac16690c1ab8f038866233050a7aff001d57f52cbccd8ffe4ab690f095e9c` |
| `src/consensus/text.cpp` | `src/consensus/text.cpp` | `da0c3e3065bc9a080a10ea1e99c30171b56659b9a687a006934e3e07d0b0f8fb` | `c82c79623c44a29600ff933465e9181debc91d59b7c00bedb74ec99df69e88c9` |

## Shared BLAKE2 reference (production)

Original repository `https://github.com/swap-dev/swap`, release v3.4.1 commit `0e0cad7ed34420fb7132f1f100d0d42ddd6f1b6e` (reviewed master `32dd8f1755cb4a602909f4979ebd5a5caf637855` has identical blobs), paths under `src/crypto/cuckaroo/`. Copyright 2012 Samuel Neves; header offers CC0-1.0, OpenSSL or Apache-2.0; **CC0-1.0 selected**. Notices and `third_party/licenses/CC0-1.0.txt` retained. Unmodified.

| Snapshot path | SHA-256 |
|---|---|
| `third_party/blake2/blake2b-ref.c` | `15278a0c3b3a7a1caa3abe358edf6b5894338bf9d79f2f687e34d5b012d777a9` |
| `third_party/blake2/blake2.h` | `36cf9344cf5ece0cf357aa48c5502760ba71861bbbc6582bfe6a5529153188fe` |
| `third_party/blake2/blake2-impl.h` | `ba3892c3e644e47c9dffb76baf0f754946da23b7120fcdc6b16757e20daa97b9` |

## Independent official Swap oracle (test-only)

Pinned official Swap v3.4.1 `0e0cad7ed34420fb7132f1f100d0d42ddd6f1b6e`; reviewed master `32dd8f1755cb4a602909f4979ebd5a5caf637855` files are byte-identical. Unmodified files copied under `tests/oracle/swap/`; license notices retained in `third_party/licenses/` (`Swap-BSD.txt`, `Tromp-LICENSE.txt`, `CC0-1.0.txt`).

| Oracle path | Upstream path | SHA-256 |
|---|---|---|
| `tests/oracle/swap/cuckaroo29s.cpp` | `src/crypto/cuckaroo/cuckaroo29s.cpp` | `98e51eaadb8faeaf51ffb8705bfdf217eae3f99d39a35280e4abd0c5ec6964f2` |
| `tests/oracle/swap/cuckaroo29s.h` | `src/crypto/cuckaroo/cuckaroo29s.h` | `7078b3c6cabd7c62206146306c7a857a3646fbbcb1d2d1ebd314f6bd3a29b359` |
| `tests/oracle/swap/blake2b-ref.c` | `src/crypto/cuckaroo/blake2b-ref.c` | `15278a0c3b3a7a1caa3abe358edf6b5894338bf9d79f2f687e34d5b012d777a9` |
| `tests/oracle/swap/blake2.h` | `src/crypto/cuckaroo/blake2.h` | `36cf9344cf5ece0cf357aa48c5502760ba71861bbbc6582bfe6a5529153188fe` |
| `tests/oracle/swap/blake2-impl.h` | `src/crypto/cuckaroo/blake2-impl.h` | `ba3892c3e644e47c9dffb76baf0f754946da23b7120fcdc6b16757e20daa97b9` |
| `tests/oracle/swap/int-util.h` | `src/crypto/cuckaroo/int-util.h` | `23a6eb9aaa2f848e687e220d2a360f7ef277b58b0153ec17b184d682f72db077` |
| `tests/oracle/swap/portable_endian.h` | `src/crypto/cuckaroo/portable_endian.h` | `598dac5688bd7851f34553c599f9d0e7f501b3feb2615f771cfb075ee40ad273` |
| `tests/oracle/swap/keccak.c` | `src/crypto/keccak.c` | `f88bc112ddca3859e40f141ec0cace443fc0347e8df1208fabb756a3411f198b` |
| `tests/oracle/swap/keccak.h` | `src/crypto/keccak.h` | `83cc15c6214f5ac0cd333325f10d5c35d94439a080a74e69a7fc75ad967acb57` |
| `tests/oracle/swap/hash.c` | `src/crypto/hash.c` | `d052b2ce3345211331effac7a7e86d7a17afd70e3c16ea3d22debfba1ac80932` |
| `tests/oracle/swap/hash-ops.h` | `src/crypto/hash-ops.h` | `8f3812dfe7438b3c4956c3059708230d0b792ff375a5164bc66150153fb8eae7` |
| `tests/oracle/swap/tree-hash.c` | `src/crypto/tree-hash.c` | `fd3c5854005ed9b8d45a76905048bc7999f8733bffcbc2aaf5f6e4890817865d` |
| `tests/oracle/swap/difficulty64.inc` | Official `src/cryptonote_basic/difficulty.cpp` excerpt via TST Miner `third_party/swap-c29/` | `300d3a4b4adf78d1b5f75b7e591e11a655a441ff5d866bac1464a3b45cfda3ef` |
| `tests/oracle/swap/hashing_blob.inc` | Official `src/cryptonote_basic/cryptonote_format_utils.cpp` excerpt via TST Miner `third_party/swap-c29/` | `b352ca32ee52d89cde7330fb68e529a3513a46affb5d97c230cdefd30513c1d7` |

Test-only adapter files authored for MP-002-R1 (GPL-3.0-or-later, no production dependency; `oracle::difficulty64` uses a local reverse instead of a production byte-order helper):

- `tests/oracle/oracle.cpp` `f5fe10c05581acdb19809d975ee4f4c9ad6113e8be7ccc785873975074fe8d0c`
- `tests/oracle/oracle.hpp` `45c7530830c47cfa0bc5b8e4b2744da85d648d6a8ff86d881781bbc0d510f88c`
- `tests/oracle/include/warnings.h` `20e1e7f832e3c5ee972fd812cc225e431a926a1c1394d43b2029e86cbe202758` (no-op warning macro shim needed because `hash-ops.h` includes `warnings.h` in C builds and Boost headers are not required/available)

## Production additions authored for MP-002 (GPL-3.0-or-later)

- `include/tst/micropool/consensus/keccak.hpp` `0b2686120958d18508cea1988a3fb536cf6b62681a2a212b36f7c84b3608144c`
- `src/consensus/keccak.cpp` `55d94c34d4b7352830d6e3d139b0a7e73dd8ab037aa0a6c962752ff0ca3484d8`
- `include/tst/micropool/block_template.hpp`
- `src/block_template.cpp`
- `include/tst/micropool/verification.hpp`
- `src/verification.cpp`
- updates to `include/tst/micropool/jobs.hpp` and `src/jobs.cpp`

## Historical fixtures

The seven-line historical fixtures `tests/fixtures/swap-mainnet-{16276122,16276123,16276124}.txt` are exact copies from `TheSummerTriangle/tst-miner` branch/PR `5a3abad`/`743d669` (`fix/swap-mainnet-fixtures`, merged through PR #11), hashes `eb2e71d3...`, `cd55663f...`, `475ee1cb...`. Their raw RPC response SHA-256 values are recorded in the TST Miner fixture README.

The full block blobs `tests/fixtures/swap-mainnet-<height>.block` were extracted verbatim (hex) from the retained public mainnet RPC responses `swapd-block-<height>.json` (SHA-256 `7bfce704...`, `40559178...`, `0b88f10d...` as recorded in TST Miner `tests/fixtures/README.md`). They contain no keys, wallet data or local paths. They are miner-transaction-only blocks; no retained multi-transaction daemon template fixture is available, so that general gate is **BLOCKED**.

## Independence summary

Production and oracle compile separate copies of the same BLAKE2b CC0 source. Production cycle/key/SipHash, Keccak/tree-hash, serialization parser and full 128-bit arithmetic are independently implemented; official Swap oracle sources compile separately for cycle, hashing-blob, Keccak/tree-hash and 64-bit difficulty checks; Python independently reimplements BLAKE2b packing/digest, the graph cycle traversal, legacy Keccak-256, transaction/tree/block reconstruction and exact 128-bit difficulty arithmetic. Limits are documented in `CONSENSUS.md`.
