<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# Swap daemon read-side RPC contract

This document records the exact daemon JSON-RPC contract researched for MP-004
from the official Swap source. It is a source audit, not a live-node
qualification: **no live Swap daemon was contacted** and the official
Boost-based 128-bit daemon path remains **NOT RUN**.

## Pinned official source identity

| Identity | Commit |
|---|---|
| Pinned Swap v3.4.1 release used by this repository/TST Miner admission | `0e0cad7ed34420fb7132f1f100d0d42ddd6f1b6e` |
| Reviewed Swap master revision (RPC/consensus files checked) | `32dd8f1755cb4a602909f4979ebd5a5caf637855` |

For `src/rpc/core_rpc_server.cpp`, `src/rpc/core_rpc_server.h`,
`src/rpc/core_rpc_server_commands_defs.h`, `src/rpc/core_rpc_server_error_codes.h`,
`src/cryptonote_basic/difficulty.h`, `src/cryptonote_basic/difficulty.cpp` and
`src/cryptonote_basic/cryptonote_format_utils.cpp`, the pinned v3.4.1 commit and
the reviewed master commit are byte-identical (`git diff` is empty).

Source references below use the pinned commit. Line numbers are from that
commit's files:
- `src/rpc/core_rpc_server.h` (`BEGIN_URI_MAP2`/`BEGIN_JSON_RPC_MAP`, lines
  99-186);
- `src/rpc/core_rpc_server.cpp` (`store_128`/`store_difficulty` 133-142;
  `check_core_ready` 370-376; `on_get_height` 399-411; `on_get_info` 414-488;
  `on_getblockcount` 1593-1606; `get_block_template` 1653-1696;
  `on_getblocktemplate` 1698-1786; `on_submitblock` 1789-1834;
  `fill_block_header_response` 1923-1944; `on_get_block_header_by_hash`
  2065-2132; `on_get_block_header_by_height` 2194-2227;
  `on_get_info_json` 2305-2314; `on_sync_info` 2855-2882);
- `src/rpc/core_rpc_server_commands_defs.h` (`COMMAND_RPC_GET_HEIGHT` 138-164;
  `COMMAND_RPC_GET_INFO` 640-724; `COMMAND_RPC_GETBLOCKCOUNT` 858-880;
  `COMMAND_RPC_GETBLOCKTEMPLATE` 882-933; `COMMAND_RPC_SUBMITBLOCK` 935-948;
  `block_header_response` 981-1030; header query structs 1032-1135 and
  1570-1615; `COMMAND_RPC_SYNC_INFO` 2174-2232);
- `src/rpc/core_rpc_server_error_codes.h`; `contrib/epee/include/net/jsonrpc_structs.h`;
  `contrib/epee/include/net/http_server_handlers_map2.h` (JSON-RPC macro map
  143-265); `contrib/epee/include/storages/portable_storage_to_json.h`;
- `src/cryptonote_basic/difficulty.h` line 41
  (`typedef boost::multiprecision::uint128_t difficulty_type`) and
  `src/cryptonote_basic/difficulty.cpp` lines 272-289 (`std::string hex(...)`);
- `src/cryptonote_basic/cryptonote_format_utils.cpp` lines 1231-1253
  (`get_block_hashing_blob`) and 1255-1281 (`calculate_block_hash`);
- `src/cryptonote_protocol/cryptonote_protocol_handler.h` lines 86, 107, 157
  (`m_synchronized`, `is_synchronized()`), `.inl` lines 2289+;
- `tests/functional_tests/blockchain.py` lines 73, 109-112, 141 (official
  wide-difficulty consistency assertions);
- `src/rpc/zmq_pub.h` and `src/rpc/zmq_pub.cpp` (optional ZMQ publisher).

## Endpoints and routing

Swap serves two JSON API styles through epee's HTTP server:

- **HTTP JSON endpoints** (`MAP_URI_AUTO_JON2`), for example:
  - `/get_info` and `/getinfo` → `on_get_info` (`COMMAND_RPC_GET_INFO`);
  - `/get_height` and `/getheight` → `on_get_height` (`COMMAND_RPC_GET_HEIGHT`);
  - many binary endpoints (`/get_blocks.bin`, etc.), which MP-004 never uses.
  - There is **no** HTTP-JSON route for `getblocktemplate`; it is only in the
    `/json_rpc` map below.
- **`/json_rpc`** (`BEGIN_JSON_RPC_MAP("/json_rpc")`): JSON-RPC 2.0 methods,
  including:
  - `get_block_count` / `getblockcount` → `on_getblockcount`
  - `get_block_template` / `getblocktemplate` → `on_getblocktemplate`
  - `submit_block` / `submitblock` → `on_submitblock` (future MP-005; not called)
  - `get_last_block_header` / `getlastblockheader`
  - `get_block_header_by_hash` / `getblockheaderbyhash`
  - `get_block_header_by_height` / `getblockheaderbyheight`
  - `get_block_headers_range` / `getblockheadersrange`
  - `get_block` / `getblock`
  - `get_info` → `on_get_info_json` (internally calls `on_get_info` and maps a
    non-OK status to JSON-RPC error `-5`)
  - `get_version`, `hard_fork_info`, `sync_info` (unrestricted-only), etc.

MP-004's bridge uses HTTP POST `/json_rpc` with `get_info`,
`getblocktemplate` and `getblockheaderbyheight`. Request builders for
`getblockheaderbyhash` also exist in `daemon_rpc`. The bridge sends
`Connection: close` and does not use HTTP JSON endpoints or ZMQ.

## JSON-RPC envelope, IDs and HTTP framing

Official epee JSON-RPC response objects (`contrib/epee/include/net/jsonrpc_structs.h`):
- Success: `{"jsonrpc":"2.0","id":<id>,"result":<command response>}`.
- Error: `{"jsonrpc":"2.0","id":<id>,"error":{"code":<int64>,"message":"<text>"}}`.
- Transport parse/structure errors use standard codes from
  `http_server_handlers_map2.h`: `-32700` Parse error, `-32600` Invalid Request,
  `-32601` Method not found, `-32602` Invalid params, `-32603` Internal error.
- `id` is an epee `storage_entry`: numeric and string request IDs are distinct
  identities, and the response echoes the original type/text. MP-004 clients use
  a bounded string ID (`mp004-<session>-<generation>-<op>`) and require exact
  string equality; a numeric or mismatched ID is rejected.
- epee serializes unsigned integer fields as bare JSON decimal numbers
  (`dump_as_json` generic stream). It does not quote `uint64_t` fields. Values
  above `2^53` must therefore be parsed from the exact raw decimal lexeme, never
  through a JavaScript/JSON double. `wide_difficulty` is a quoted string (below).
- HTTP responses from the daemon RPC server are HTTP 200 with
  `Content-Type: application/json` for JSON-RPC handler results (including
  command-level RPC errors). MP-004 requires status 200, one
  `Content-Type: application/json` (optional `charset=utf-8`), exactly one
  `Content-Length`, no `Transfer-Encoding`, no compressed `Content-Encoding`,
  and rejects chunked, truncated, oversized or trailing-byte responses
  explicitly. It does not implement a general HTTP client.

Command-level error codes (`core_rpc_server_error_codes.h`):
`-1 WRONG_PARAM`, `-2 TOO_BIG_HEIGHT`, `-3 TOO_BIG_RESERVE_SIZE`,
`-4 WRONG_WALLET_ADDRESS`, `-5 INTERNAL_ERROR`, `-6 WRONG_BLOCKBLOB`,
`-7 BLOCK_NOT_ACCEPTED`, `-9 CORE_BUSY`, `-10 WRONG_BLOCKBLOB_SIZE`,
`-11 UNSUPPORTED_RPC`, `-12 MINING_TO_SUBADDRESS`, `-13 REGTEST_REQUIRED`,
`-14 PAYMENT_REQUIRED`, `-15 INVALID_CLIENT`, `-16 PAYMENT_TOO_LOW`,
`-17 DUPLICATE_PAYMENT`, `-18 STALE_PAYMENT`, `-19 RESTRICTED`.
Status strings include `"OK"`, `"BUSY"`, `"NOT MINING"`,
`"PAYMENT REQUIRED"`.

## `get_info` (node status, sync indicators, tip)

Request (`COMMAND_RPC_GET_INFO::request_t`): JSON-RPC `params` object, inherits
`rpc_access_request_base` (`client` optional string). MP-004 sends
`{"client":""}`.

Response result fields (all serialized by `KV_SERIALIZE` except the two noted
optional fields):
- `status` (`std::string`; `"OK"` on success), `untrusted` (`bool`; true for
  bootstrap-daemon proxied results);
- `credits` (`uint64_t`), `top_hash` (`std::string`, base access field);
- `height` (`uint64_t`): **blockchain height = top block height + 1**
  (`on_get_info` calls `get_blockchain_top`, then `++res.height`);
- `target_height` (`uint64_t`): `m_core.get_target_blockchain_height()` (target
  peer/network height);
- `difficulty` (`uint64_t` low 64 bits), `wide_difficulty` (`std::string`
  canonical `0x` hex), `difficulty_top64` (`uint64_t` high 64 bits) from
  `get_difficulty_for_next_block()` via `store_difficulty`;
- `target` (difficulty target seconds), `tx_count`, `tx_pool_size`,
  `alt_blocks_count`, peer/connection counts, white/grey peerlist sizes;
- `mainnet`, `testnet`, `stagenet` (`bool`), `nettype` (`"mainnet"`,
  `"testnet"`, `"stagenet"`, `"fakechain"`), `top_block_hash` (32-byte hash hex);
- `cumulative_difficulty` / `wide_cumulative_difficulty` /
  `cumulative_difficulty_top64` for block `height - 1`;
- `block_size_limit`, `block_weight_limit` (optional if zero),
  `block_size_median`, `block_weight_median` (optional if zero), `start_time`,
  `free_space`, `offline`, `bootstrap_daemon_address`,
  `height_without_bootstrap`, `was_bootstrap_ever_used`, `database_size`,
  `update_available`, `version`.

### Authoritative synchronization semantics

- `get_info` **does not call `check_core_ready()`**. It can return
  `status:"OK"` while the node is not synchronized, offline, bootstrapped, or
  behind. A successful HTTP/JSON-RPC response is therefore not readiness.
- `getblocktemplate` *does* call `check_core_ready()` (`core_rpc_server.cpp`
  370-376, 1705), which checks
  `m_p2p.get_payload_object().is_synchronized()`. If not synchronized it sets
  `res.status = "BUSY"` and returns HTTP 200 with a JSON-RPC **result** (not an
  RPC error). `m_synchronized` is set when the P2P sync path reaches
  `on_connection_synchronized()` (also initialized from `offline`).
  **Correction (MP-008A, re-read of `core_rpc_server.cpp` 1698-1710 at
  `0e0cad7`):** the `status = "BUSY"` *result* form applies to handlers that use
  the `CHECK_CORE_READY()` macro (line 396: `submitblock`, `generateblocks`).
  `on_getblocktemplate` instead calls `check_core_ready()` directly and, when
  not ready, returns the JSON-RPC **error** `-9 CORE_BUSY` /
  `"Core is busy"`. The bridge now classifies both forms as core-busy; see
  `docs/LIVE-ISOLATED.md` (gap G-3).
- `offline` and `untrusted` are explicit response flags. MP-004 treats offline,
  untrusted, `height < target_height`, or a BUSY/error `getblocktemplate` as
  not-ready/unsafe for current work. **Correction (MP-REL-003 / v3.4.1 source
  re-read):** `target_height` is initialized to 0 and set only during sync; a
  healthy synchronized node with a peer at the same top height can report
  `target_height == 0`. A positive target requires `height >= target_height`,
  and normal connected-network mining still requires at least one connected
  peer independently of target height; a zero target additionally requires
  `offline=false`, positive `height` and a nonzero `top_block_hash` (only the
  explicit isolated testnet/fakechain single-node opt-in authorizes peerless
  work, while still requiring a positive target to be reached). `get_info`
  also requires a
  template response to match a fresh trusted status: `template.height ==
  info.height`, `template.prev_hash == info.top_block_hash`, and
  `template.difficulty == info.difficulty`. A daemon reporting
  `status:"ERROR"`, a malformed/ambiguous response, wrong ID, invalid difficulty
  or untrusted result fails closed (invalidates current work immediately).
  `classify_daemon_status()` exposes `synchronized`, `synchronizing`,
  `missing_peers` (online, height/target reached, both connection counts zero),
  `daemon_unavailable` (offline/untrusted/zero height) and `unsynchronized`
  from the same predicate; only `synchronized` (or the explicit isolated
  single-node opt-in) authorizes work.

## `getblocktemplate` (work template, reserve size, wallet address)

Request (`COMMAND_RPC_GETBLOCKTEMPLATE::request_t`, inherits `rpc_request_base`):
- `reserve_size` (`uint64_t`, max **255**; error `-3` above;
- `wallet_address` (`std::string`): required; official handler parses it with
  `get_account_address_from_str(info, nettype(), ...)` and rejects invalid
  addresses (`-4`) and subaddresses (`-12 MINING_TO_SUBADDRESS`);
- `prev_block` (`std::string`, optional): if nonempty must decode to a 32-byte
  hex hash or returns `-5`; empty uses the current chain tip;
- `extra_nonce` (`std::string`, optional hex, max 510 hex characters / 255
  bytes; cannot be combined with nonzero `reserve_size` (`-1`); invalid hex
  returns `-1`).

Reserve-size behavior (official `get_block_template`, lines 1653-1696):
- When `extra_nonce` is empty, `reserve_size` zeros are passed as the coinbase
  extra-nonce reservation blob. If that blob is empty (`reserve_size == 0`),
  `reserved_offset` is `0` and the function returns immediately.
- When a nonempty reservation/extra_nonce is supplied, the handler scans the
  serialized block for the miner-transaction public key, sets `reserved_offset`
  to the byte after the pubkey plus two bytes (TX_EXTRA_NONCE tag/counter), and
  checks `reserved_offset + extra_nonce.size() <= block_blob.size()`.
- MP-004 defaults `reserve_size = 0` and `extra_nonce = ""`; it does not use the
  legacy reserved offset for nonce allocation. The nonce8 field is a version-11
  header field handled by `blockhashing_blob`/template admission. Config can set
  reserve_size 0..255; the parser checks `reserved_offset <= decoded
  blocktemplate_blob.size()` and, when configured reserve_size > 0, that
  `reserved_offset > 0` and `reserved_offset + reserve_size <= blob.size()`.

Response result fields (`COMMAND_RPC_GETBLOCKTEMPLATE::response_t`):
- `status` (`"OK"` or `"BUSY"`), `untrusted` (`bool`);
- `difficulty` (`uint64_t` low), `wide_difficulty` (string), `difficulty_top64`
  (`uint64_t` high) — exact wide triplet; verified against `wdiff` from
  `create_block_template()`;
- `height` (`uint64_t`): **next block height** (in `create_block_template` with
  no `from_block`, `height = m_db->height()` = current blockchain height =
  next block height; coinbase `txin_gen.height` equals this height);
- `reserved_offset`, `expected_reward`, `prev_hash` (hex of `b.prev_id`);
- `seed_height`, `seed_hash`, `next_seed_hash`: present in the v3.4.1 response
  schema (serialized `KV_SERIALIZE` fields), but the v3.4.1 wrapper
  `core_rpc_server::get_block_template` does not populate them; they are
  observed as default `0`/empty strings. MP-004 validates their types/bounds and
  ignores them for Cuckaroo29s.
- `blocktemplate_blob` (`blobdata` hex): full serialized block from
  `t_serializable_object_to_blob(b)` (header + miner transaction + transaction
  hash list; no trailing data). This is the blob parsed and preserved by MP-002
  version-11 template admission (max 1 MiB).
- `blockhashing_blob` (`blobdata` hex): `get_block_hashing_blob(b)`
  (`cryptonote_format_utils.cpp` 1231-1253). For Swap Cuckaroo/nonce8 versions
  (v11):
  `varint(major) | minor_byte | timestamp_le64 | prev_hash_32 | tree_root_32 |
  varint(tx_count) | nonce8_le64`.
  It excludes transaction bodies and the 4-byte miner search nonce; the final
  8 bytes are the template nonce8. MP-004 validates its exact equality with
  the recomputed blob during full template admission and retains it.

`blocktemplate_blob` and `blockhashing_blob` are hex strings (even length,
uppercase/lowercase hex accepted by the decoder; non-hex/odd/oversized rejected).
Template identity is derived by MP-004 from exact content (height, previous
hash, exact difficulty and both blobs), never from the RPC request ID.

## Wide difficulty contract (exact 128-bit)

Official representation (`difficulty.h:41`; `core_rpc_server.cpp` 133-142;
`difficulty.cpp` 272-289):
- Daemon `difficulty_type` is `boost::multiprecision::uint128_t`.
- `store_128(value, low64, wide_string, high64)` writes:
  - `difficulty` = low 64 bits (`value & 0xffffffffffffffff`) as JSON number;
  - `difficulty_top64` = high 64 bits (`value >> 64`) as JSON number;
  - `wide_difficulty` = `cryptonote::hex(value)` = `"0x"` followed by lowercase
    hexadecimal digits with no leading zeroes (`"0x0"` for zero).
- The official functional test checks
  `int(wide_difficulty, 16) == (difficulty_top64 << 64) + difficulty`
  (`blockchain.py` lines 73 and 141) for both `get_info` cumulative difficulty
  and `getblocktemplate` network difficulty.

MP-004 client parsing/validation (`daemon_rpc`):
- requires all three fields; `difficulty`/`difficulty_top64` must be bare
  canonical unsigned decimal JSON numbers (strings/fractions/exponents/negative
  or overflow rejected); `wide_difficulty` must be canonical `0x` lowercase hex
  with no leading zeroes; all must agree bit-for-bit; zero is rejected; >128
  bits or decimal overflow is rejected; the same consistency check is applied to
  cumulative difficulty triplets in `get_info`/headers.
- uses `tst::micropool::UInt128` (four little-endian 32-bit limbs) and exact
  unsigned arithmetic only; no floating-point conversion; tests cover `2^53`,
  `2^64`, `2^128-1`, zero, high/low limb mismatches, overflow and non-canonical
  encodings.
- the parsed exact network difficulty flows into `TemplateMetadata` and the
  existing MP-002/MP-003 advertised-share-difficulty clamp; share evaluation and
  network evaluation remain independent.

## Block-header and chain-height queries

`block_header_response` (`commands_defs.h` 981-1030) fields:
`major_version` (uint8), `minor_version` (uint8), `timestamp` (uint64),
`prev_hash` (hex), `nonce` (uint32), `orphan_status` (bool), `height`,
`depth` (`current_blockchain_height - height - 1`), `hash` (hex),
`difficulty`/`wide_difficulty`/`difficulty_top64`,
`cumulative_difficulty`/`wide_cumulative_difficulty`/
`cumulative_difficulty_top64`, `reward`, `block_size`, optional `block_weight`,
`num_txes`, `pow_hash` (empty unless `fill_pow_hash` true; restricted mode
suppresses it), optional `long_term_weight`, `miner_tx_hash`.

- `getblockheaderbyheight` (`COMMAND_RPC_GET_BLOCK_HEADER_BY_HEIGHT`,
  `on_get_block_header_by_height` 2194-2227): request `height` (required) and
  `fill_pow_hash` (optional false); rejects `height >= current_blockchain_height`
  with `-2`. Response result has `block_header` only. **MP-008B correction:** an
  earlier revision of this contract (and the MP-004 mock) said the reply also
  carries an empty `block_headers`; the official struct and a captured real
  reply show it does not (`block_headers` belongs to the by-hash reply).
- `getblockheaderbyhash` (`on_get_block_header_by_hash` 2065-2132): request
  `hash` string and/or `hashes` array plus `fill_pow_hash`; response result has
  `block_header` and `block_headers`. MP-004 implements the request builder and
  parser for single-header queries; its current mock qualification uses
  `getblockheaderbyheight(height - 1)` to verify that the claimed previous parent
  hash is actually the canonical header at `height - 1`, not orphaned.
- `getblockheadersrange` and `get_last_block_header` are documented in source
  but not used by MP-004.
- Chain height: `/getheight`/`/get_height` returns `height` = blockchain height
  (top height + 1) and `hash` = top block hash (`on_get_height` 399-411);
  JSON-RPC `getblockcount`/`get_block_count` returns `count =
  get_current_blockchain_height()` (`on_getblockcount` 1593-1606);
  `get_info.height` uses the same next-block-height convention. MP-004 uses
  `get_info` for status because it additionally supplies `target_height`,
  `offline`, `top_block_hash`, exact difficulty and sync-relevant flags.
- MP-004 validates required header fields and types, rejects unknown result or
  header fields, duplicate JSON keys, bad hex (hashes are 64 canonical lowercase
  hex characters), zero/inconsistent difficulties, invalid integers and
  unexpected structure. `orphan_status:true` or a mismatched height/hash fails
  parent ancestry verification.

## `submitblock`/`submit_block` exact submission contract (MP-005 audit)

Pinned Swap source `0e0cad7e...` (`core_rpc_server.h` lines 149-150;
`core_rpc_server.cpp` 1789-1834; `core_rpc_server_commands_defs.h` 935-948;
`core_rpc_server_error_codes.h`): the JSON-RPC map registers both
`submit_block` and `submitblock` to `on_submitblock`.

- Request type is `std::vector<std::string>` (`COMMAND_RPC_SUBMITBLOCK::request`),
  serialized as JSON array `params`, with **exactly one** element containing the
  **full serialized block blob as hex**: `{"jsonrpc":"2.0","id":<id>,"method":"submitblock","params":["<block hex>"]}`.
  It is not an object with named fields. Official Python RPC uses the same
  one-element array shape.
- Handler order/checks/error codes:
  1. bootstrap-daemon guard returns result status unsupported (bootstrap mode);
  2. `CHECK_CORE_READY()` sets `res.status = "BUSY"` and returns a JSON-RPC
     result (not an RPC error) when the node is not synchronized;
  3. `req.size() != 1` -> JSON-RPC error `-1 WRONG_PARAM`;
  4. hex decode failure -> `-6 WRONG_BLOCKBLOB`;
  5. `parse_and_validate_block_from_blob` failure -> `-6 WRONG_BLOCKBLOB`;
  6. `check_incoming_block_size` failure -> `-10 WRONG_BLOCKBLOB_SIZE`;
  7. `m_core.handle_block_found(b, bvc)` failure -> `-7 BLOCK_NOT_ACCEPTED`;
  8. success -> result `rpc_response_base` with `status:"OK"`,
     `untrusted:false`.
- `handle_block_found` pauses miner work, prepares/validates the block, calls
  `add_new_block`, updates the miner template, resumes mining, and if added to
  main chain relays the block. A success response does **not** promise the
  block remains canonical or has confirmations; the node can reorganize later.
  `handle_block_found` returning true can still not have added to main chain
  (e.g. alt/orphan handling); acceptance is not chain confirmation.
- MP-005 mock transport implements this exact request shape, exact ID matching,
  bounded body/JSON/HTTP parsing, and classifies: valid `status:"OK"` with
  `untrusted:false` = definite acceptance; valid explicit JSON-RPC error or
  non-OK/untrusted result = definite rejection/non-acceptance; pre-complete-send
  transport failure = definitely not submitted; any ambiguous post-send
  transport/response failure = unknown outcome (never definite rejection).
  JSON-RPC `-6/-7/-10/-1` are definite rejection; result `BUSY` is explicit
  non-acceptance (no retry in MP-005). `untrusted:true` is treated as
  non-authoritative/unknown rather than acceptance.

### Canonical block identity, header queries, orphan and depth

- `getblock_hash`/`calculate_block_hash` (`cryptonote_format_utils.cpp` 1231-1281;
  `cryptonote_format_utils.h` 176-190) hashes the block-hashing blob via
  `get_object_hash(get_block_hashing_blob(b))`; the effective canonical block
  identity is `Keccak-256(varint(len(hashing_blob)) || hashing_blob)`. This is
  distinct from the BLAKE2b/Cuckaroo cycle digest and node PoW hash. Retained
  fixtures match node-reported block hashes using this identity.
- `get_block_by_hash` (`blockchain.cpp` 773-815) searches the main chain first
  (`orphan_status=false`), then alternative-chain DB (`orphan_status=true`), and
  returns false when absent. `on_get_block_header_by_hash` maps absence to
  JSON-RPC `-5 INTERNAL_ERROR` ("Internal error: can't get block by hash").
- `fill_block_header_response` (`core_rpc_server.cpp` 1923-1947) sets
  `orphan_status`, `height` from coinbase `txin_gen.height`, and
  `depth = current_blockchain_height - height - 1`; `hash` is the canonical
  block id; `pow_hash` only when `fill_pow_hash` is true (empty otherwise).
- `getblockheaderbyheight` rejects `height >= current_blockchain_height` with
  `-2 TOO_BIG_HEIGHT`; missing internal retrieval is `-5`.
- `get_info.height`/`getblockcount`/`getblockheaderbyheight` chain height
  semantics are next-block-height (`top_height + 1`); confirmations for a
  canonical block at height `h` are `chain_height - h`.
- `get_block` returns full block `blob`/header/`miner_tx_hash`/`tx_hashes` but
  is not used by MP-005 mock reconciliation; hash/height/status queries suffice
  to detect canonical/alternative/absent/competing blocks.

### Coinbase unlock and maturity rules

- `src/cryptonote_config.h:45`: `CRYPTONOTE_MINED_MONEY_UNLOCK_WINDOW = 60`;
  `:40` `CRYPTONOTE_MAX_BLOCK_NUMBER = 500000000`; `:78`
  `DIFFICULTY_TARGET = 15`; `:86` `CRYPTONOTE_LOCKED_TX_ALLOWED_DELTA_BLOCKS = 1`.
- `src/cryptonote_core/cryptonote_tx_utils.cpp:127`: constructing a coinbase
  sets `tx.unlock_time = height + CRYPTONOTE_MINED_MONEY_UNLOCK_WINDOW`.
- `src/cryptonote_core/blockchain.cpp:1340`: block validation requires
  `miner_tx.unlock_time == height + CRYPTONOTE_MINED_MONEY_UNLOCK_WINDOW`.
- `blockchain.cpp:3605-3624` (`is_tx_spendtime_unlocked`): if `unlock_time <
  CRYPTONOTE_MAX_BLOCK_NUMBER` (height-based), unlock when blockchain height
  (`m_db->height() = top + 1`) >= `unlock_time`; otherwise time-based using
  `current_time + DIFFICULTY_TARGET * CRYPTONOTE_LOCKED_TX_ALLOWED_DELTA_BLOCKS
  >= unlock_time`.
- Therefore MP-005 derives maturity from the parsed template/block coinbase
  `unlock_time` and canonical chain height (and time branch for time-based
  unlock values), rather than hardcoding a confirmation count. For standard
  Swap coinbases this corresponds to chain height >= height + 60 (60
  confirmations inclusive). Mock chain validation enforces the official
  coinbase unlock-time equality; maturity is recalibrated after
  reorganization/orphan restoration.

### Headers/status limitations for reconciliation

- Official daemon has no explicit reorg notification in these JSON-RPC calls;
  MP-005 mock reconciliation detects canonical loss/restoration/competing blocks
  by exact hash/height/status queries plus depth consistency. Mock absence
  (`-5`) is not proof of rejection and never authorizes resubmission.
- Contradictory/malformed/slow responses are treated inconclusively and
  counted; no live node was contacted.
- MP-004/MP-005 use only `/json_rpc`; no ZMQ or binary endpoints.
## Notifications

Official Swap v3.4.1 contains `src/rpc/zmq_pub.{h,cpp}` implementing opt-in ZMQ
PUB notifications for `chain_main` and `txpool_add` events (daemon flags
`--zmq-rpc-bind-port`/`--zmq-pub`, built with libzmq availability). It is not
enabled by default and is not guaranteed in every build/deployment; MP-004 does
not assume or use ZMQ notifications. The bridge uses configurable polling and
immediate template refresh on observed tip changes; no notification dependency
or new library is introduced.

## Version-specific and unsupported behavior

- `wide_difficulty` is **hex** in pinned Swap source (not decimal); a decimal
  string, uppercase prefix/digits, leading zeroes or mismatched low/top limbs is
  rejected explicitly by MP-004.
- `seed_height`/`seed_hash`/`next_seed_hash` are present but not populated by
  this v3.4.1 handler; they are validated as bounded typed fields and ignored.
- `untrusted:true` (bootstrap-daemon proxy) is rejected as non-authoritative.
- `getblocktemplate` non-readiness is a JSON-RPC error `-9 "Core is busy"`
  (corrected in MP-008A; the earlier text here said a `status:"BUSY"` result,
  which is the `submitblock`/`generateblocks` form); other failures are
  JSON-RPC errors with the negative codes above. The bridge accepts both.
- epee treats `id` as a typed storage entry and `uint64` fields as JSON numbers.
- MP-004 does not implement wallet RPC, mining-to-address generation, RPC
  payment/authentication (`rpc_access_*` methods), restricted-mode fields,
  `getblock`/transaction retrieval or HTTP JSON binary endpoints; production
  authentication/network exposure policy remains open.

## MP-005-R1 submission classification clarification

MP-005-R1 classifies only documented unambiguous `submitblock` failures as
definite rejection: JSON-RPC `-1 WRONG_PARAM`, `-6 WRONG_BLOCKBLOB`,
`-7 BLOCK_NOT_ACCEPTED`, `-10 WRONG_BLOCKBLOB_SIZE`, and documented result
status `BUSY` from `CHECK_CORE_READY` (explicit non-acceptance). Generic/unknown
JSON-RPC errors (for example `-5` or `-32603`), unexpected status strings,
untrusted acknowledgments and duplicate/already-known responses are unknown
outcomes requiring chain reconciliation and never blind retry. Write-capable
mock submission is sent only to the mock-exclusive `/mock_submitblock` route
with the exact official JSON payload; ordinary `/json_rpc` receives zero
submitblock calls. Read-side queries remain on `/json_rpc`.
