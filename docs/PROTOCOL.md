<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# Swap MicroPool wire protocol

This document specifies the legacy Swap MicroPool wire contract preserved by TST Swap MicroPool and the behavior of the MP-001 offline protocol primitives. It is based on read-only inspection of:

- `swap-dev/micropool-gui` @ `3988c3ed5fed52f3b07dbd3b5bdfc7f774bb5500` (`main.js`).
- `swap-dev/swap-micropool` @ `1bd3163f8b1526ed350a937b98a985978faed3f2` (`micropool.js`).
- `swap-dev/swap` @ `32dd8f1755cb4a602909f4979ebd5a5caf637855` (also reviewed v3.4.1 `0e0cad7ed34420fb7132f1f100d0d42ddd6f1b6e` via TST Miner's admission records).
- `swap-dev/cryptonote-swap-pool` @ `4733293df81a76ed74c5f71a89346e5d5ca19ec8` (`lib/pool.js`) for public-pool field/type differences.
- `TheSummerTriangle/tst-miner` @ `f5836179886703455641c0174c56add6f9d9b5cf`, including `docs/UPSTREAM.md`, `docs/STRATUM.md`, `docs/VERIFIER.md`, `src/stratum/swap_pool_dialect.cpp` and the captured fixture `tests/fixtures/micropool-reject.jsonl`.

MP-001 implements the offline validation/encoding primitives, MP-002 the independent CPU consensus verifier and authoritative verification receipts, and MP-003 the isolated headless TCP server/authentication-session/protocol pipeline on loopback ephemeral ports. MP-003 is mock/isolated only and is not a production pool; live daemon integration belongs to MP-004+.

## Transport and framing

- Transport: TCP, newline-delimited UTF-8 JSON-RPC 2.0 messages. Legacy MicroPool uses plain TCP (no TLS); future TLS termination must be explicit with certificate verification.
- A frame is one JSON object terminated by `LF` (`\n`). Optional `CRLF` (`\r\n`) is accepted by the framer; one trailing `CR` before `LF` is stripped. A bare `CR` elsewhere is payload data.
- Maximum payload is **16384 bytes (`16 KiB`) excluding the line terminator**. Boundary cases:
  - 16384 payload bytes + `\n` is accepted.
  - 16384 payload bytes + `\r\n` is accepted.
  - 16385 payload bytes is a terminal `oversized_frame` error.
  - An empty line (`\n` or `\r\n`) is a terminal `empty_frame` error.
- Per-connection receive state buffers at most 16385 bytes (the extra byte is a pending CR before LF). An oversized/empty line poisons the decoder; no later bytes are dispatched on that connection. Complete valid frames preceding the offending byte in the same feed remain dispatched.
- A truncated line at EOF is **not dispatched**. `finish()` reports `incomplete_frame` or `clean`; after a terminal frame error it reports `poisoned`.
- Framing is not JSON validation, schema validation or transport security. The protocol layer independently validates JSON syntax, schema and exact integer bounds.
- MP-001 `FrameDecoder` details are in `include/tst/micropool/framing.hpp` and `src/framing.cpp`.

## JSON layers and exact numbers

- JSON must be one UTF-8 object. Duplicate keys are rejected at every nesting level. Trailing garbage is rejected.
- Fixed parser bounds: 256 KiB pool arena, maximum nesting depth 16, maximum 1024 tokens, maximum 64 fields per object, maximum frame 16384 bytes.
- String fields reject embedded NUL/control bytes and have explicit length limits (`id` string <=128, `login` <=256, `pass` <=128, `agent` <=128, error message <=512). Unknown extra fields are ignored unless they violate JSON bounds/duplicate-key rules.
- Numbers are parsed from exact lexical decimal strings, never through floating point. For legacy compatibility, exact unsigned integer values may be supplied either as JSON numbers or as decimal JSON strings (historical JavaScript servers stringify wide integers). Negative values, fractional numbers, exponents, whitespace, leading `+` and overflow are rejected.
- Lexical bounds: uint32 <=10 chars, uint64 <=20 chars, uint128 <=39 chars. Leading zeroes count toward the lexical bound and are accepted only when the value fits (numeric wire IDs specifically reject leading zeroes because strict JSON numbers do not allow them).
- `jsonrpc`, when present, must be the string `"2.0"`; absent `jsonrpc` is tolerated for legacy request compatibility.
- `id` is required and must be a nonempty string or exact unsigned uint64 integer. Numeric and string IDs are distinct identities; response `id` must preserve the original type and text representation.
- `job_id` follows the same numeric/string identity rule. `1` and `"1"` are distinct and must not be silently matched to each other.
- Incoming `params`:
  - `login`: object required.
  - `getjobtemplate`: object allowed; omitted allowed; `null`/other types rejected.
  - `submit`: object required.
- `jsonrpc` response shapes emitted by MP-001 encoders match the legacy MicroPool shapes, including `"method"` on replies and `"error":null` on success. The server layer (MP-003) owns when to emit them.

## Login

Legacy request:

```json
{"jsonrpc":"2.0","id":"1","method":"login","params":{"login":"worker.100","pass":"rig","agent":"TST-Miner/..."}}
```

- `params.login`: required bounded nonempty string.
- `params.pass`, `params.agent`: optional bounded strings; omitted values become empty strings. If present they must be strings (null/wrong types rejected).
- Worker identity and fixed difficulty suffix:
  - No `.` in `login`: normalized worker login is the whole string and difficulty is `1`.
  - First `.` splits `worker` (prefix) and fixed-difficulty suffix. Prefix must be nonempty. Suffix must be a positive unsigned 128-bit decimal integer (no sign, fraction, exponent, or zero).
  - Deliberate MP-001 hardening: the original JavaScript MicroPool fell back to difficulty `1` for invalid/`<1` suffixes and treated difficulty as a JavaScript number, risking malformed JSON or float rounding for unusual suffixes. TST MicroPool rejects malformed suffix values explicitly so difficulty is always exact. Valid integer legacy suffixes (for example `.1`, `.100`) are preserved. This is documented as a strictness decision for supervisor review.
- Legacy success reply (newline-terminated):

```json
{"id":"1","jsonrpc":"2.0","method":"login","result":"ok","error":null}
```

- Error replies use `result:null` and `error:{"code":<int>,"message":"<bounded>"}`. The legacy MicroPool always returned `ok` for any parsed login; future server authentication policy belongs to MP-003.

## Get job template and pushed job updates

Request:

```json
{"jsonrpc":"2.0","id":"2","method":"getjobtemplate","params":{}}
```

Or pushed updates sent by the pool after authentication. The original MicroPool pushes/responds with `method:"getjobtemplate"` and the job in `result`; TST Miner also accepts pushed `getjobtemplate` results and `job` method params. MP-001's response encoder emits the `getjobtemplate`/`result` shape used by the pinned MicroPool.

Legacy job response/push example (single line):

```json
{"id":"2","jsonrpc":"2.0","method":"getjobtemplate","result":{"algo":"cuckaroo","edgebits":29,"proofsize":32,"noncebytes":4,"difficulty":100,"height":16276148,"job_id":"1199556709","pre_pow":"<hex>"},"error":null}
```

Job fields:

| Field | Contract |
|---|---|
| `algo` | Swap `"cuckaroo"` (Cuckaroo29s). Missing descriptor on older clients defaults to this supported value; any other present value is rejected by a strict job consumer. |
| `edgebits` | `29`. Missing legacy descriptor defaults to 29; mismatched present values rejected. |
| `proofsize` | `32`. Missing legacy descriptor defaults to 32; mismatched present values rejected. |
| `noncebytes` | `4` (miner search nonce width). Missing legacy descriptor defaults to 4; other values rejected. |
| `difficulty` | Exact positive unsigned 128-bit decimal integer (raw JSON number or decimal string). No float/exponent/zero. Raw decimal formatting preserves values above 2^53; legacy JS consumers may lose precision and must not be used as exact implementations. |
| `height` | Exact uint64 decimal integer. |
| `job_id` | Opaque string or exact uint64 numeric identity. Exact type+text must be preserved on submission. Original MicroPool used random string digit IDs; TST MicroPool generates monotonic decimal-string IDs (`"1"`, `"2"`, ...) from its server registry, never caller-supplied and never reused. Protocol consumers must still accept numeric and string IDs and reject type mismatches. |
| `pre_pow` | Exact hex bytes of the hashing blob **excluding the 4-byte search nonce**, including the pool-assigned 8-byte `nonce8` for header version 11. Bounded to <=251 bytes by the admitted TST consensus API safety bound. Nonempty, even-length hex, no `0x`. |

`pre_pow` and nonce8 mechanics:

- Swap v11 `get_block_hashing_blob` ends with the 8-byte header `nonce8` (serialized little-endian). The original MicroPool removed the last 8 bytes (16 hex chars) of the node `blockhashing_blob`, then appended `nextnonce()`: a four-byte little-endian counter in the first four bytes and four zero bytes in the high four bytes, i.e. a little-endian uint64 nonce8. The miner later appends its own 4-byte search nonce **big-endian** for graph-key derivation.
- TST MicroPool keeps the exact supplied hash prefix and appends its own allocated `nonce8` in little-endian byte order, producing exact immutable `pre_pow` bytes. `pre_pow` does not include the miner's 4-byte search nonce.
- MP-001 `Job` construction accepts a template snapshot with `pre_pow_prefix` (max 243 bytes) and allocates a disjoint 8-byte nonce8 so `pre_pow = prefix || encode_nonce8_le(nonce8)` (<=251 bytes). The job retains the exact bytes and allocated nonce8 separately.
- Original MicroPool did not preserve full templates safely and used hardcoded block serialization offsets; TST MicroPool never uses those offsets (see `BLOCK-LIFECYCLE.md`).

## Submit

Legacy request:

```json
{"jsonrpc":"2.0","id":"3","method":"submit","params":{"height":16276148,"job_id":"1199556709","edge_bits":29,"nonce":4294967295,"pow":[0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0]}}
```

Fields:

- `height`: required exact uint64 decimal integer.
- `job_id`: required string or exact uint64 integer identity.
- `nonce`: required exact uint32 decimal integer (search nonce). The pinned MicroPool treats numeric zero as missing/falsy; TST Miner live mining starts at nonce 1 and never wraps. Syntactic parsing accepts 0 for compatibility, but policy must not submit nonce 0 as live work.
- `pow`: required JSON array of exactly 32 edge integers, each exact unsigned 29-bit value in `[0, 2^29-1]`. Parser validates array length/type/range; sortedness and complete-cycle validity are consensus checks (`verify` in MP-002), not a reason to accept a proof. Duplicate/unsorted values remain structurally parseable so deliberate invalid submissions receive a rejection outcome; they must never verify.
- `edge_bits`: optional legacy field. Missing is accepted (defaults to 29 in the job). If present it must be exact uint32 equal to 29; other values are rejected as unsupported. The original MicroPool ignored `edge_bits`; TST enforces it fail-closed.
- Exact request correlation: a submission resolves only against the exact active job for the same worker session with identical `job_id` type+text and identical `height`. A missing/unknown/mismatched job never falls back to "the current job". Numeric `job_id` versus string `job_id` is a mismatch (`job_id_mismatch`), not a match. A stale known job is classified by lifecycle state (`stale_superseded_same_height`, `stale_height_advanced`, `stale_reorg`, `stale_expired`, `stale_replay_saturated`, `stale_session_closed`); an evicted/unknown job is `unknown_job`/`unknown_session`.
- The pool must verify the proof independently from the exact supplied `pre_pow`, search nonce, 32 edges and exact share/network difficulty. A miner's own "verified" report is never accepted as proof validity. Cycle validation, proof hash and target comparison are CPU consensus work (MP-002).
- Duplicate submission / reservation: MP-001 separates proof admission from verification outcome. `begin_submission` validates exact session + job_id type/text + height and reserves a new proof identity `(generation, nonce, proof_edges)` with disposition `reserved` (admission to verification, **not** proof acceptance or share credit). Repeating any reserved or settled identity returns `duplicate` (legacy `-32503 duplicate`). `settle_submission` records the independent verification verdict (`accepted`/`rejected`).
- Replay state is bounded per eligible active job by `max_replay_entries_per_job` and entries are **never evicted** while that job is eligible, so accepted/in-flight identities cannot be churned out by invalid submissions or other workers. At saturation a new distinct proof fails closed: the registry retires the job as `replay_saturated` and returns `stale_replay_saturated`; old submissions can never be credited again, and a new job must be issued with a fresh generation, wire ID and `nonce8`. Rejected/invalid proof identities also occupy slots until job retirement (documented conservative equivalent), isolating saturation to that job/session. Late settlement for a retired job returns `job_not_active`.

Legacy responses (newline-terminated):

- Accepted share: `result:"ok"`, `error:null` (TST Miner accepts `"ok"`/`"OK"`).
- Stale share: `result:"stale"`, `error:null`.
- Rejected share: `result:null`, `error:{"code":...,"message":"..."}`. Observed legacy/authored codes include `-32501` `"low diff"`, `-32502` `"wrong hash"`, `-32503` `"duplicate"`. Error messages are bounded (<=512 bytes) and JSON-escaped.
- Response `id` must be the exact request ID, including numeric/string type. Asynchronous share replies remain correlated to the original job generation; late replies must not be attributed to a newer job.
- MP-001 encoders are `encode_login_ok`, `encode_login_error`, `encode_job_response`, `encode_submit_response` in `include/tst/micropool/protocol.hpp`.


## MP-003 server behavior and error codes

The headless server (`docs/SERVER.md`, `docs/SERVER-CONFIGURATION.md`) enforces
the wire contract above with explicit connection/session state and bounds:

- **Connection/session lifecycle:** each accepted connection owns one
  server-generated `SessionId` created only on successful `login`; client-supplied
  session identities are never trusted. Explicit states are `connected`,
  `unauthenticated`, `authenticated`, `active`, `closing`, `closed`. Closed
  sessions never regain ordinary share-credit eligibility.
- **Login limitation:** legacy login labels (`login`/`pass`/`agent`) are bounded
  compatibility labels, **not cryptographic authentication**. No password
  checking, TLS or production authentication policy is implemented in MP-003.
  Repeated login on an already-authenticated connection returns
  `-32504 "already authenticated"` without changing the session. Session-limit or
  monotonic session-identity exhaustion returns `-32508`.
- **Job requests:** `getjobtemplate` requires an authenticated session
  (`-32505 "not authenticated"` otherwise). It returns the exact active eligible
  job or issues a fresh monotonic decimal-string wire ID job bound to the
  connection's session and clamped share difficulty. No template returns
  `-32506 "no job available"`; local capacity/exhaustion returns `-32508`.
- **Job pushes and subscription recovery:** an authenticated connection becomes
  persistently subscribed to work when it requests `getjobtemplate` (even if no
  job is then available or the request receives a temporary mining-pause
  `-32508` capacity error). Admitted template updates broadcast new jobs to every
  connected subscribed session using the legacy unsolicited shape
  `{"id":"Stratum","method":"getjobtemplate",...}`. Previously subscribed workers
  automatically receive fresh work after template unavailability/expiry recovery
  and after individual job expiry followed by a new template, without polling.
  Unsolicited pushes are distinct from correlated responses carrying the original
  request ID. Unsent queued older or expired job pushes are removed before newer
  pushes/writes so a stale queued push cannot replace a newer job at the miner.
  Same-height replacement, height advance, previous-hash change and mock reorg
  invalidate active old jobs across sessions before old work can receive ordinary
  credit; no push is sent to closed or unauthenticated connections.
- **Monotonic job deadlines:** original job issuance deadlines are preserved when
  `getjobtemplate` reuses an identical job; only fresh work with a fresh identity
  gets a new deadline. Deadline checks are refreshed at owner-loop poll wakeup,
  dispatch, getjobtemplate, submission admission and settlement boundaries.
  Expired jobs cannot receive ordinary share credit; expired queued pushes are
  removed; late network candidates retain separately gated canonical-check
  candidate semantics. Local deadlines use monotonic clocks, not wall time.
- **Submission binding:** `submit` requires an established session; the server
  binds it to the server-owned connection session and validates exact job ID
  type/text and height. Numeric and string IDs remain distinct; mismatch/unknown/
  wrong-height never falls back to the current job and returns compatible
  `result:"stale"`, `error:null` with no credit.
- **Authoritative verification/settlement:** every admitted submission uses the
  MP-002 receipt pipeline (`begin_and_evaluate_submission` and
  `settle_verification_receipt`). Raw `JobRegistry::settle_submission` is never a
  protocol accounting path. Accepted share responses (`result:"ok"`) are emitted
  only after authoritative settlement records an accepted verdict. Reservations
  and constructed candidates alone never authorize acceptance.
- **Submission outcomes:** duplicate proof identity returns `-32503 "duplicate"`;
  below-share-target difficulty returns `-32501 "low diff"`; structurally
  invalid proof/cycle/wrong hash returns `-32502 "wrong hash"`; stale/retired/
  superseded/reorg/expired/replay-saturated/session-closed work returns
  `result:"stale"`, `error:null`; admission-limit refusal returns
  `-32507 "verification limited"`. Stale network-target candidates may still be
  constructed and delivered to the mock candidate sink with
  `requires_canonical_chain_check=true` and are never ordinary share credit.
- **Candidate lifecycle distinction:** MP-003 can record candidate discovered,
  verified, constructed and admitted by the bounded in-process mock sink only.
  It has no submitblock/daemon path and never claims submitted-to-daemon,
  daemon-accepted, confirmed or mined blocks. Durable dedup/canonical-parent
  validation/duplicate RPC suppression/unknown-outcome recovery remain open gates.
- **Verification admission bounds:** per-connection and global monotonic window
  limits cover fresh, stale and duplicate admission attempts; per-iteration
  verification work is bounded and excess submit frames are deferred/backpressured
  to later owner-loop iterations. Window saturation rejects explicitly with
  bounded recovery; after a finite per-connection burst allowance of limited
  replies, new frames from that connection are not read until the limiting
  window rolls (request order, job pushes and deadlines are preserved; the
  connection is not disconnected). Replay saturation retires the job and
  reissues fresh work.
- **Transport/framing errors:** empty/oversized frames poison the connection and
  close it; malformed JSON receives a bounded generic `id:null`, `-32700`
  parse-error response and counts toward a per-connection protocol-error limit.
  Partial reads/writes, CRLF/LF, coalesced requests, EOF/half-close, resets,
  slow readers/writers and slowloris incomplete requests are bounded and isolated.
- **Session/reconnect:** disconnect ends the session and invalidates its active
  job/pending correlation; reconnect creates a new monotonic session/job identity.
  Nonce8 allocation remains disjoint per job; exhaustion fails closed. Persistent
  restart-safe identity/nonce epochs remain MP-006.

Isolated compatibility qualification includes the captured
`micropool-reject.jsonl` request/reply shapes, the retained historical mainnet
proof/block reconstruction, and an unmodified CPU-only TST Miner protocol test
component over loopback TCP; live production interoperability and physical
mining remain NOT RUN/OPEN. See `docs/receipts/mp-003/`.

## Consensus parameter summary (preserved, not implemented in MP-001)

- Algorithm: Swap Cuckaroo29s, 29-bit edge indices (`2^29` edges), 32 strictly ascending distinct edges forming one complete cycle; 29-bit endpoints in each bipartition; reject branches, dead ends, short/disconnected cycles.
- Proof serialization: pack 32 edges as 29 least-significant-first bits each into 116 bytes for cycle hashing; full block header carries 32 little-endian uint32 edges (128 bytes).
- Graph key: BLAKE2b-256 of exact hashing blob bytes plus the 4-byte search nonce appended **big-endian**; digest loads four little-endian uint64 SipHash state words. `pre_pow` max raw length 251 bytes under the admitted verifier API bound.
- Chained SipHash-2-4 block over 64 indices; first 63 outputs XOR last; low/high 32-bit halves masked to 29 bits.
- Search nonce: 4 bytes; serialized in block header **little-endian**; graph-key input **big-endian**.
- `nonce8`: 8 bytes, version-11 header field, serialized little-endian in the hashing blob/header; allocated by pool.
- Difficulty: positive unsigned 128-bit integer, exact arithmetic, no floating-point rounding. Node target comparison uses exact wide arithmetic (`wide_difficulty`/`difficulty_top64`); zero invalid. Cycle digest byte order/reversal and all-ones sentinel handling must be qualified in MP-002 against the official oracle.
- Header versions 10 and 11 are the supported Swap Cuckaroo versions; other versions are not claimed.

## Reconnect behavior

- Disconnect invalidates authentication, active job and pending request correlation for that connection/session. Sessions and job wire IDs are server-generated monotonically and never reused within the process: `open_session` generates a new `SessionId`, `issue` generates a new decimal-string wire ID. A reconnecting worker receives a new higher session ID and new jobs; old session submissions are classified stale/session-closed and never resolved to new jobs. Issuing on a closed session fails (`session_inactive`). Id exhaustion fails closed. Persistent restart-safe counters/epochs are an explicit release gate (`docs/RELEASE-GATES.md`), not claimed in MP-001.
- Pool does not blindly resend a share whose acknowledgment was lost. A bounded per-session/per-job submission ledger and client-side at-most-once policy prevent duplicate submission after reconnect; block submissions follow `BLOCK-LIFECYCLE.md` reconciliation instead of blind retry.
- Reconnect must reauthenticate before work. Request IDs for new outgoing requests remain unique per connection/session; pending requests are bounded.
- Pushed job updates replace the session's active job with a fresh generation. Same-height template changes, height advancement and reorgs are classified explicitly in the job registry.

## Nonce exhaustion

- Pool `nonce8` allocator: `(epoch << 32) | sequence` little-endian. Sequence starts at configured value (default 1), allocates uniquely, and returns explicit `nonce_exhausted` at `0xffffffff`; it never wraps into the next epoch.
- Cross-restart uniqueness requires persisting `(epoch, next_sequence)` and selecting a new epoch after a restart (planned MP-006). Without persistence, a caller must supply a fresh epoch; collision-free across epochs is guaranteed only by distinct epochs.
- Miner 4-byte search nonce is uint32 and must not wrap within a job; on exhaustion the miner stops/reports rather than reusing nonces. Nonce 0 is avoided for live work because pinned pools treat 0 as missing.

## Optional future TST extensions

Any future TST extension must be optional, explicitly versioned/documented, ignored safely by legacy miners, and must never be required for ordinary Swap mining. MP-001 emits only legacy fields. The `tst_synthetic`, `tst_seed`, `tst_nonce` fields used by TST Miner's offline reduced-graph tests are **test-only extensions**, not Swap mainnet protocol fields; a production pool must not accept synthetic reduced jobs as mainnet work.

## Captured reference exchange

`tests/fixtures/micropool-reject.jsonl` is the exact six-line capture from TST Miner (`f5836179...`), SHA-256 `846969e94d551e1e13a2524e06a79521c4b7886a2393e1903de44a75cf57133e`. It records login, job template request/reply, a deliberate all-zero invalid submit and `-32502 wrong hash`. MP-001 tests parse the three requests and verify encoder shape/rejection reply compatibility offline. The capture is not live interoperability qualification, not a valid proof and not evidence of a running pool.
