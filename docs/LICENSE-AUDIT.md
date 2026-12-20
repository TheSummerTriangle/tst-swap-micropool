<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# License audit and dependency admission

## Project license

TST Swap MicroPool original code is licensed **GPL-3.0-or-later** (`LICENSE`, full GNU GPL v3 text). Agent-written source/test/build files carry `SPDX-License-Identifier: GPL-3.0-or-later` (Markdown and CMake use comment-form SPDX markers). The GPL-3.0-or-later election is compatible with admitted permissive dependencies and with GPL-2.0-or-later alternatives where selected upstream material requires them.

## Upstream per-repository findings

| Repository @ revision | License evidence | Admission decision |
|---|---|---|
| `swap-dev/micropool-gui` @ `3988c3ed5fed52f3b07dbd3b5bdfc7f774bb5500` | `package.json` declares lowercase `"0bsd"`, author `sebseb7`; no root `LICENSE` or standalone grant text exists in the reviewed tree. `main.js` has no license header. `c29s_nowasm.js` contains Emscripten MIT/NCSA notices and is a generated artifact derived from the `swap-micropool` C verifier plus BLAKE2/third-party helpers. Repository metadata detects no license. | **Not admitted for import.** Protocol and failure-mode reference only. No JavaScript, HTML, CSS, font, icon or generated verifier copied. Eventual reuse requires explicit grant clarification and complete provenance. |
| `swap-dev/swap-micropool` @ `1bd3163f8b1526ed350a937b98a985978faed3f2` | `package.json` declares `"license": "0BSD"`, author `sebseb7`; no root `LICENSE` file in reviewed tree. `micropool.js` has no license header. `c29s.js`/`c29s.wasm`/`c29s_nowasm.js` generated artifacts. `build_c29s_js/` contains `cuckaroo29s.c` (no file header grant; derived Cuckaroo verifier), `blake2*` (CC0/OpenSSL/Apache-2.0 header alternatives), `int-util.h` (Monero BSD-style), `portable_endian.h` (public domain dedication with alternatives). Metadata alone is not a complete per-file license resolution. | **Not admitted for import.** Useful to trace generated artifact provenance only. No C verifier, WASM/JS or helper source copied. |
| `swap-dev/swap` @ `32dd8f1755cb4a602909f4979ebd5a5caf637855`; reviewed release v3.4.1 `0e0cad7ed34420fb7132f1f100d0d42ddd6f1b6e` | Root `LICENSE`: Monero Project BSD-style 3-clause plus Cryptonote/Boolberry MIT notices. Per-file headers vary: `cuckaroo29s.cpp` credits John Tromp (2013–2019); BLAKE2 headers explicitly offer CC0, OpenSSL or Apache-2.0; `int-util.h` Monero BSD-style; `portable_endian.h` public-domain/alternatives. TST Miner's `third_party/README.md` records per-file admission for its oracle (Tromp's GPL-2.0-or-later alternative selected for inherited material, CC0 for BLAKE2, BSD/public-domain helpers). | **No direct import in MP-001.** Use as external official daemon/oracle in later milestones. If files are imported into this repository, copy only per-file-admitted files with notices/license texts and hash records; do not assume blanket root license covers every file. |
| `swap-dev/SwapReferenceMiner` @ `bb215d694d45a4312e5420b2acae0c020429f8d7` | Root `LICENSE` is GPLv3 text; `README.md` says CUDA/OpenCL solvers are under FAIR MINING license and references Tromp license; `Cudacka/kernel.cu`, `Cudacka10/kernel.cu`, `OclSolver/kernel.cl` carry FAIR MINING notices; controller has GPLv3-era copyright notices but fee/legacy network logic. | **Not admitted for import.** Per-file grant mapping unresolved; never copy kernels, controller or precompiled PTX. Protocol message reference only. |
| `swap-dev/cryptonote-swap-pool` @ `4733293df81a76ed74c5f71a89346e5d5ca19ec8` | `LICENSE` is GNU GPL version 2 text; `package.json` declares `GPL-2.0`; README says GPLv2. No established "or later" election. Dependencies include Redis, native hash/blob addons, wallet/payout machinery. | **Not admitted for import.** Treat as GPL-2.0-only and incompatible with combining into a GPLv3 distribution. Protocol comparison only; no custodial/payout code. |
| `TheSummerTriangle/tst-miner` @ `f5836179886703455641c0174c56add6f9d9b5cf` | Project license GPL-3.0-or-later; source headers carry SPDX GPL-3.0-or-later. `third_party/README.md` documents admitted Swap oracle files, BLAKE2 CC0, Tromp GPL-2.0-or-later alternative, yyjson MIT and later CUDA algorithm admissions. | **No miner source imported in MP-001.** Exact yyjson 0.10.0 files and the captured JSON fixture were copied with provenance/hashes (see below). Consensus sharing proposal is in `CONSENSUS-SHARING.md`. No miner modification. |
| `swap-dev/swap-gui`, `swap-dev/node-cuckaroo29s-hashing`, `swap-dev/node-cryptoforknote-util`, `swap-dev/cuckoo`, GGM/GrinPro | Reviewed by TST Miner Phase 0 (`docs/UPSTREAM.md`); unresolved/mixed licenses or separate components. | **Not used/imported.** Future reuse requires new admission record. |

## Dependencies admitted in MP-001

| Component | Files / license | Compatible with GPLv3? | Requirements |
|---|---|---|---|
| yyjson 0.10.0 | `third_party/yyjson/yyjson.c`, `yyjson.h`, `LICENSE` (MIT, Copyright (c) 2020 YaoYuan), upstream commit `9ddba001a4ea88e93b46932e5c5b87b222e19a5f` | Yes (MIT permissive, notice retained) | Keep LICENSE and copyright notice; no file modifications; exact hashes recorded in `PROVENANCE.md` and `third_party/README.md`; disabled writer/utils/nonstandard/fast-fp build options |
| Captured fixture | `tests/fixtures/micropool-reject.jsonl` from TST Miner @ `f5836179...` | Project fixture/test data; no upstream code | Attribution/SHA-256 in `tests/fixtures/README.md` and `PROVENANCE.md`; disposable label, no secrets |

No other third-party code is present in MP-001.

## Dependencies admitted in MP-002

| Component | Files / license | Compatible with GPLv3? | Requirements / evidence |
|---|---|---|---|
| TST Miner consensus snapshot | `include/tst/micropool/consensus/cuckaroo29s.hpp`, `src/consensus/{cuckaroo29s.cpp,cycle.hpp,text.cpp}` from `TheSummerTriangle/tst-miner` @ `f5836179886703455641c0174c56add6f9d9b5cf` | Yes: GPL-3.0-or-later headers; Tromp attribution with GPL-2.0-or-later alternative selected | Original headers/copyright retained; include-path-only modifications; exact hashes in `SOURCE-SNAPSHOT-MANIFEST.md`; no GPU/network/vendor code |
| BLAKE2b reference (production + oracle) | `third_party/blake2/{blake2b-ref.c,blake2.h,blake2-impl.h}` from Swap v3.4.1 `0e0cad7e...`; header offers CC0/OpenSSL/Apache-2.0, **CC0-1.0 selected** | Yes (CC0 public-domain dedication) | Unmodified; notices retained; `third_party/licenses/CC0-1.0.txt`; exact hashes recorded |
| Official Swap oracle sources (test-only) | `tests/oracle/swap/` files from Swap v3.4.1 `0e0cad7e...` (identical on reviewed master `32dd8f17...`): `cuckaroo29s.cpp/.h`, `blake2*`, `int-util.h`, `portable_endian.h`, `keccak.c/.h`, `hash.c`, `hash-ops.h`, `tree-hash.c`, plus excerpts `difficulty64.inc`, `hashing_blob.inc` | Yes: Swap root BSD-style/Monero+CryptoNote+Boolberry notices per file; Tromp GPL-2.0-or-later alternative selected for inherited Cuckaroo material; BLAKE2 CC0; int-util BSD; portable_endian public-domain dedication | Test-only target `mp_swap_oracle`; original notices retained; `third_party/licenses/{Swap-BSD.txt,Tromp-LICENSE.txt,CC0-1.0.txt}`; hashes in manifest; not linked into production submission path |
| MP-002 authored adapters/tests | `tests/oracle/oracle.cpp/.hpp`, `tests/oracle/include/warnings.h`, `tests/check_consensus.py`, new unit tests, `src/consensus/keccak.cpp`, `src/block_template.cpp`, `src/verification.cpp`, headers | Yes: GPL-3.0-or-later original work | SPDX headers; Python script uses standard library only; no external package |
| Retained mainnet fixtures and full block blobs | `tests/fixtures/swap-mainnet-*.txt` from TST Miner; `.block` files extracted from retained public mainnet RPC responses | Project/public mainnet data; no code; no keys/wallet/local path data | SHA-256 and provenance in `tests/fixtures/README.md`, `PROVENANCE.md`, manifest; miner-transaction-only limitation recorded |

No GPL-2.0-only `cryptonote-swap-pool` or unknown-license/original-MicroPool/generated-verifier material is imported. No Swap daemon/wallet/RPC code is used in production; official oracle sources are test-only.

## MP-003 additions

MP-003 adds **no new third-party code or license obligation**. The networking
decision selected a small in-repository native platform socket adapter
(POSIX sockets/`poll`; guarded Winsock/`WSAPoll` branch, NOT RUN on Windows)
using system headers only. MP-003 source/tests/scripts/docs/receipts are
GPL-3.0-or-later with SPDX headers. Python CLI/observation scripts use standard
library only. No MicroPool/Electron/Node/cloud/Asio/libuv/web-framework code was
imported. Reused MP-002 fixtures/existing yyjson test linkage retain their prior
provenance and licenses. External TST Miner protocol test component execution is
read-only interoperability evidence, not imported code or a new dependency.

## MP-003-R1 additions

MP-003-R1 adds no new third-party code, fixtures or license obligations. New
authored tests/clock-hook seams are GPL-3.0-or-later with SPDX headers; the new
`docs/receipts/mp-003-r1/` evidence set replaces only the current qualification
evidence while `docs/receipts/mp-003/` remains retained separately. MP-009 CLI/
monitor roadmap addition is documentation only.

## Future dependency gates

- **Consensus snapshot updates (MP-002+):** any snapshot change must update `SOURCE-SNAPSHOT-MANIFEST.md`, re-verify per-file hashes/notices and rerun official-oracle and fixture differential tests. The existing snapshot is admitted for MP-002 only.
- **SQLite (MP-006):** ADMITTED in MP-006-R3 as SQLite 3.55.0 amalgamation (public domain; byte-for-byte `sqlite3.c`/`sqlite3.h`, hashes and compile options in `../third_party/README.md`). Gap closed: R2 shipped 3.46.1 with no admission record and with FTS5/R-Tree/JSON compiled in despite `ENABLE_*=0` defines (AUD dependency finding). No bindings, CLI (`shell.c`) or extension header are vendored. Any version change must update the record, rerun `mp-sqlite-compile-options` and requalify.
- **Embedded dashboard (MP-009):** Catppuccin Mocha colors/palette and any embedded fonts/JS/CSS require explicit license/provenance review before distribution; prefer zero-dependency local assets and no cloud CDN.
- **Packaging (MP-010):** binary/linking obligations, full corresponding source and notices for GPL/third-party components; do not bundle wallet/node binaries without separate review.
- **No GPLv2-only mixing:** do not copy `cryptonote-swap-pool` or other unclarified GPL-2.0-only code into this GPLv3 project.
- **No unknown-license or private-source dependencies in public builds:** public builds must be reproducible from public repository content and admitted public dependencies.

## Open license questions (explicit gaps)

1. Standalone grant/permission status of original MicroPool/swap-micropool metadata `0bsd` claims and generated verifier provenance remains unresolved; MP-001 avoids these files entirely.
2. Per-file FAIR MINING/GPL mapping in SwapReferenceMiner remains unresolved; no import.
3. Any future asset/dashboard/font dependency licensing is unassessed until MP-009 admission.


## MP-004 additions

MP-004 adds **no new third-party source, binary, package, fixture or license
obligation**. New C++20 daemon RPC HTTP parsing, JSON-RPC codec, bounded worker,
state machine, tests, Python stdlib mock/observation scripts and documentation
are original GPL-3.0-or-later work with SPDX headers. Official Swap source
(reviewed commits in `RPC-CONTRACT.md`) was inspected read-only for contract
research; no Swap RPC/daemon source was copied into production or tests. The
existing admitted yyjson/BLAKE2/consensus snapshot/oracle/fixture admissions
are unchanged. Mock RPC services use loopback TCP and Python standard library
only; no wallet credentials, blockchain data or raw node logs are imported.


## MP-010C additions

MP-010C adds **no new source dependency or license obligation**. Packaging adds
`third_party/licenses/SQLite-PUBLIC-DOMAIN.txt`, an explicit copy of the SQLite
public-domain dedication/blessing already retained in the vendored 3.55.0
headers, and includes it in binary packages as `LICENSE.sqlite`. Release-candidate
packages include `LICENSE` (GPL-3.0-or-later), `LICENSE.yyjson` (MIT),
`LICENSE.blake2` (CC0-1.0), `LICENSE.tromp` (GPL-2.0-or-later / FAIR MINING
notice text), `LICENSE.sqlite` (public domain), `manifest.json`, `SHA256SUMS`,
packaging launchers and the corresponding-source archive. Test-only official
Swap oracle sources are included in the corresponding source with their
notices but are not linked into packaged executables. No release signing key was
generated or used; no public release was made.

## MP-010D additions

MP-010D adds **no new source dependency, vendored binary or license obligation**.
Windows portability uses only the OS Windows SDK/Winsock APIs and standard C++
libraries; the native console test helper (`tools/windows_conpty.py`) and MSVC
compatibility shims for the existing test-only oracle (`tests/compat/msvc/`) are
original GPL-3.0-or-later files with SPDX headers. Existing third-party
admissions and notices are unchanged. The Windows release candidate is unsigned
and no public release was made.
