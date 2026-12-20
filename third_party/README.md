<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# Third-party admission

MP-001 admits exactly one vendored third-party source dependency: **yyjson 0.10.0**.

| File | Upstream source | SHA-256 | License | Modifications |
|---|---|---|---|---|
| `third_party/yyjson/yyjson.c` | [yyjson](https://github.com/ibireme/yyjson) commit `9ddba001a4ea88e93b46932e5c5b87b222e19a5f` (tag `0.10.0` object `a963bbe338fb0a1e862637d1fc1389e357a07629`) | `98489c068ab65298320710e5be4c1090af1b5676e41301a3525b2e732641aace` | MIT, Copyright (c) 2020 YaoYuan | None (byte-for-byte; also matches TST Miner @ `f5836179...`) |
| `third_party/yyjson/yyjson.h` | Same | `adce02aef5dfd868f7c0b632bd23bc0e79fa710b70d93bfe334c2bd15b21a41d` | Same | None |
| `third_party/yyjson/LICENSE` | Same | `45e384d3d52c73cba3a64d6e6c25d47cd738cd8a55c30629e3201046eda62947` | MIT | None |

Upstream hashes were independently verified from the yyjson repository at the pinned commit. MIT is compatible with GPL-3.0-or-later; the copyright/license text is retained.

CMake builds a separate static target `tst_micropool_yyjson` with:

```cmake
YYJSON_DISABLE_UTILS=1
YYJSON_DISABLE_NON_STANDARD=1
YYJSON_DISABLE_FAST_FP_CONV=1
```

The reader and UTF-8 validation remain enabled. Protocol parsing uses `YYJSON_READ_NUMBER_AS_RAW` with a fixed 256 KiB pool arena and independent depth/token/field/duplicate-key limits; no writer or floating-point conversion is used for wire values. No network fetch occurs at configure/build/test.

No other third-party source, binary, generated verifier, font, image or package is present in MP-001. Upstream license findings and non-imported repositories are documented in `../docs/LICENSE-AUDIT.md`.

## MP-002 admitted dependencies

MP-002 adds the following, with full per-file hashes, revisions, licenses and modifications in `../docs/SOURCE-SNAPSHOT-MANIFEST.md`:

- **TST Miner consensus snapshot** from `TheSummerTriangle/tst-miner` @ `f5836179886703455641c0174c56add6f9d9b5cf` (GPL-3.0-or-later snapshot headers; Tromp cycle attribution with GPL-2.0-or-later alternative; include-path-only changes). Production files live under `include/tst/micropool/consensus/` and `src/consensus/`.
- **BLAKE2b reference** (`third_party/blake2/blake2b-ref.c`, `blake2.h`, `blake2-impl.h`) from official Swap v3.4.1 `0e0cad7e...`; CC0-1.0 selected, notices retained (`third_party/licenses/CC0-1.0.txt`). Unmodified.
- **Official Swap oracle sources (test-only)** under `tests/oracle/swap/` from official Swap v3.4.1 `0e0cad7e...` with `third_party/licenses/{Swap-BSD.txt,Tromp-LICENSE.txt,CC0-1.0.txt}`. They compile only into the test-only `mp_swap_oracle` target and are not linked into production submission code.
- **Fixture cards**: mainnet fixtures and full block blobs documented in `../tests/fixtures/README.md` and `../docs/PROVENANCE.md`.

No network fetch is performed by configure/build/test. No wallet data, keys, node logs, blockchain databases or private repository content is present. License compatibility and independence limits are recorded in `../docs/LICENSE-AUDIT.md` and `../docs/CONSENSUS.md`.

## MP-006 admitted dependency: SQLite 3.55.0 (admission record completed in MP-006-R3)

MP-006 vendored the SQLite amalgamation without an admission record; R2 shipped
3.46.1 (source id `2024-08-13 09:16:08 c9c2ab54...`) and defined
`SQLITE_ENABLE_FTS5=0`, `SQLITE_ENABLE_RTREE=0`, `SQLITE_ENABLE_JSON1=0`, which
SQLite treats as *defined* (features compiled in). MP-006-R3 replaces it and
records provenance (`docs/receipts/mp-006-r3/DEPENDENCY-HARDENING.md`).

| Item | Value |
|---|---|
| Upstream | SQLite project, official amalgamation release 3.55.0 (2026-12-07) |
| Archive | `sqlite-amalgamation-3550000.zip` (download path `2026/sqlite-amalgamation-3550000.zip`, 3,076,745 bytes) |
| Archive SHA3-256 (published by upstream) | `d1ae05ff834bde94ce8d795034d3727ea12fae09711b96703539ba580b824214` (independently recomputed: match) |
| Archive SHA-256 (recomputed) | `c3408626159420e3096ff78825648787eb92e3e1250ecbae1ea096cfeb1fd782` |
| `SQLITE_SOURCE_ID` | `2026-12-07 14:18:39 c63252be05c68d554991a6c822b67595ea358916c16f2c27d1c611000e56a985` |
| `third_party/sqlite/sqlite3.c` SHA-256 | `d16663a4682aed21b2e595c68d94758b94c1efba655636093cf18f12b4c1df5a` (byte-identical to the archive member) |
| `third_party/sqlite/sqlite3.h` SHA-256 | `40f64c4288bb9ec835d5f8926bfcbb610e715af625d4041a4d82beaaa3945ed6` (byte-identical to the archive member) |
| Not vendored | `shell.c` (CLI) and `sqlite3ext.h` (loadable-extension API) — unused; removed in R3 |
| License | Public domain (SQLite copyright/blessing notice retained in the file headers); compatible with GPL-3.0-or-later |
| Modifications | None (byte-for-byte) |

Build configuration (`CMakeLists.txt`, target `tst_micropool_sqlite`; no
`SQLITE_ENABLE_*` macro is defined at all):

```cmake
SQLITE_THREADSAFE=1  SQLITE_DEFAULT_MEMSTATUS=0  SQLITE_DQS=0
SQLITE_TRUSTED_SCHEMA=0  SQLITE_DEFAULT_FOREIGN_KEYS=1
SQLITE_OMIT_DEPRECATED  SQLITE_OMIT_LOAD_EXTENSION  SQLITE_OMIT_JSON
SQLITE_OMIT_SHARED_CACHE  SQLITE_OMIT_PROGRESS_CALLBACK
SQLITE_USE_ALLOCA  SQLITE_MAX_MMAP_SIZE=0
```

FTS3/4/5, R-Tree, Geopoly, session, JSON and extension loading are absent
(default-off features stay undefined; JSON is removed with `SQLITE_OMIT_JSON`).
At runtime every connection enables `SQLITE_DBCONFIG_DEFENSIVE`, disables
`TRUSTED_SCHEMA`, double-quoted string literals and extension loading, and
verifies each PRAGMA by reading it back. Regression test:
`tests/unit/sqlite_compile_options_test.c` (CTest `mp-sqlite-compile-options`).
No network fetch occurs at configure/build/test; the archive was obtained once
for admission and is not referenced by the build.


## MP-010C packaging notice

The packaged releases include `LICENSE.sqlite`, copied from
`third_party/licenses/SQLite-PUBLIC-DOMAIN.txt` (the public-domain dedication
and blessing retained from the vendored SQLite 3.55.0 headers). This adds no
new dependency; it makes the existing public-domain notice explicit in binary
packages alongside the GPL-3.0-or-later, MIT (yyjson), CC0-1.0 (BLAKE2) and
Tromp GPL-2.0-or-later notice texts.
