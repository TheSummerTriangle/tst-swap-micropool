<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# MP-008A: live-isolated daemon template bridge

**Status (MP-008A): implemented and tested against official-shaped bytes only.
No Swap daemon was started or contacted, no wallet was touched, nothing was
mined, and no block submission path exists.** **MP-008B has since run it against
a real official v3.4.1 daemon: see section 7. MP-008C ran the first real
CPU miner session through it: see section 8.** No production release gate is
closed by any of these milestones (see `RELEASE-GATES.md`).

`--live-isolated` points the existing MP-004 read-side bridge at an
operator-run, **isolated** Swap daemon (testnet or regtest/fakechain) on
loopback, with block submission structurally absent. Mock mode is unchanged and
remains the default behaviour of every existing test.

## 1. Evidence base

| Item | Value |
|---|---|
| Official source | `swap-dev` core, tag `v3.4.1`, commit `0e0cad7ed34420fb7132f1f100d0d42ddd6f1b6e` (local checkout, clean, read-only) |
| What was read | `src/rpc/core_rpc_server.{h,cpp}`, `core_rpc_server_commands_defs.h`, `core_rpc_server_error_codes.h`, `rpc_args.cpp`, `cryptonote_config.h`, `cryptonote_core.cpp`, `blockchain.cpp`, `contrib/epee/include/{storages/portable_storage_to_json.h,net/http_protocol_handler.inl,net/http_server_handlers_map2.h}` |
| Derived fixtures | `tests/integration/live_isolated_wire_tests.cpp` emulates epee's exact JSON and HTTP serialization. **Source-derived, not captured from a daemon.** Template blobs are the retained v11 mainnet fixtures |
| Executed against a real daemon | **MP-008A: not run. MP-008B: run** against official v3.4.1 (section 7) |
| Prebuilt binary seen, not run | A prebuilt `swapd` exists in the operator's existing node installation (path deliberately not recorded here): 35,450,008 bytes, SHA-256 `3568b7166c2aeaf9d19da511628e69d8ab5cf4b148935b061438f0b7463f3c9d`. Its relation to `v3.4.1` is **unverified**, and it sits beside live node state that must not be reused for isolated testing |

`RPC-CONTRACT.md` (MP-004/005) already documents the field-level contract; this
document records what MP-008A newly established and what it changed.

## 2. Official daemon findings

### Networks and isolation options

| Option | Source | Notes |
|---|---|---|
| mainnet | `cryptonote_config.h:190-200` | P2P 19949 / RPC 19950 / ZMQ 19951; address prefix `0x2867` |
| `--testnet` | `:214-226` | P2P 29949 / RPC 29950 / ZMQ 29952; prefix `0x5b1d`; own genesis nonce and network id |
| `--stagenet` | `:229-241` | P2P 39949 / RPC 39950; **prefix `0x2867`, identical to mainnet** |
| `--regtest` | `cryptonote_core.cpp:84-96, 466-467, 667-673` | Creates a `FAKECHAIN` chain with its own hard-fork table; `get_info.nettype` reports `"fakechain"`. At most one of testnet/stagenet/regtest (`daemon/main.cpp:234-237`) |
| `--fixed-difficulty N` | `cryptonote_core.cpp:94-95` | Constant difficulty for test chains |
| `--offline`, `--rpc-bind-ip`, `--rpc-bind-port`, `--data-dir` | `rpc_args.cpp:92`, `cryptonote_core.cpp:100-113` | RPC binds loopback by default; non-loopback needs `--confirm-external-bind` (`rpc_args.cpp:153,181`) |
| `generateblocks` RPC | `core_rpc_server.cpp:1845-1860` | **FAKECHAIN only**, otherwise error `-13 REGTEST_REQUIRED`; unavailable on a restricted RPC |

`FAKECHAIN` uses the **mainnet** address configuration (`cryptonote_config.h:307`).
Stagenet shares mainnet's address prefix. Consequence: a daemon-side address
check cannot tell a stagenet or regtest daemon from mainnet, so the declared
network must be verified from `get_info` (below), and stagenet is excluded from
"isolated" use altogether.

### `get_info` readiness semantics (key finding)

- `get_info` does not call `check_core_ready()`. `m_synchronized` is
  initialized from `--offline` (`cryptonote_protocol_handler.inl:86`) and is
  otherwise set only when a peer connection completes sync.
- `target_height` stays **0** until a peer reports a higher height
  (`cryptonote_core.cpp:234, 1963-1970`; `protocol_handler.inl:334-344, 384, 1068-1069, 2612-2628`).
  It is a sync-progress target, not a readiness flag: a fully synchronized
  daemon that restarts and connects to a peer at the same top height can leave
  `target_height == 0` indefinitely; closing connections can also reset it.
  `get_info` does not expose `m_synchronized`; `getblocktemplate` enforces it
  via `check_core_ready()` (`core_rpc_server.cpp:370-380, 1705-1710`).
- MP-REL-003 predicate: a positive target requires `height >= target_height`;
  a zero target is accepted only when `offline=false`, `height > 0`, the top
  hash is nonzero, and at least one peer connection is reported (or an explicit
  `--daemon-single-node` testnet/fakechain opt-in). This fixed the observed
  mainnet startup failure (healthy daemon, one connected peer, `target_height:0`)
  without accepting peerless/unknown/offline zero-target nodes. Status freshness
  and template consensus checks are unchanged.
- A **single isolated daemon** therefore reports either (a) `offline:true`,
  `target_height:0` with `getblocktemplate` working (`--offline`, or regtest),
  or (b) not synchronized (template error `-9`). Case (a) requires the explicit
  `--daemon-single-node` opt-in (gap G-1); `offline`, unproven zero target, and
  a core-busy template stay unusable/fail-closed by default.
- Topologies that need no relaxation: two isolated loopback daemons in an
  exclusive-node pair, where the serving daemon syncs from its peer, sets
  `target_height` and clears `offline`.

### `getblocktemplate` contract

Field set, `reserve_size` ≤ 255, `wallet_address` validation (`-4`, subaddress
`-12`), `blocktemplate_blob`/`blockhashing_blob`, wide difficulty and
`seed_*` fields: as recorded in `RPC-CONTRACT.md` and re-verified against
`core_rpc_server.cpp:1698-1786`. New in MP-008A:

- **Not ready is a JSON-RPC error `-9 "Core is busy"`** (`:1705-1710`), not a
  `status:"BUSY"` result. The earlier contract text was wrong; corrected in
  place. The result form is used by `submitblock`/`generateblocks`
  (`CHECK_CORE_READY`, `:396`). Gap G-3.
- Every call **rebuilds** the template from the current tip and transaction
  pool (`blockchain.cpp:1495, 1604`: `create_block_template` →
  `tx_pool.fill_block_template`). There is no long-poll, no template id and no
  "unchanged" reply. A new tip or a new pool transaction is visible only to the
  next poll. Tip changes are therefore detected by `get_info` polling; ZMQ
  (`--zmq-pub`, `chain_main`/`txpool_add`) and `--block-notify` exist upstream
  but are optional and not used.
- **Multi-transaction templates:** the pool's transactions enter `b.tx_hashes`
  (`blockchain.cpp:1604`); `blocktemplate_blob` carries the hash list, and
  `blockhashing_blob` carries the tree root and `tx_count`
  (`cryptonote_format_utils.cpp:1231-1253`). The bridge's admission path parses
  and re-derives both for up to 65,536 hashes (`block_template.cpp`); this is
  covered by synthetic unit tests only. **No real multi-transaction template
  has been captured**; gate 7 stays BLOCKED.

### HTTP and JSON wire format

epee writes JSON with `"\r\n"` newlines, two-space indentation, `"key": value`
spacing and keys in `std::map` (sorted) order, followed by
`Server: Epee-based`, `Content-Length`, `Content-Type: application/json`,
`Last-Modified`, `Accept-Ranges: bytes` (and `Connection: close` when the
request asked for it). This differs visibly from the compact output of the mock
server. The wire tests prove the strict client and parser accept exactly this
shape, and that the official field sets equal the parser's allow-lists
(`get_info`, `getblocktemplate`, block header).

### Authentication

`--rpc-login user:pass` enables HTTP **digest** authentication
(`rpc_args.cpp:96, 192-218`). The bridge speaks plain HTTP/1.1 without
authentication, so an isolated daemon must run **without** `--rpc-login`, bound
to loopback. A login-protected daemon answers 401; the bridge now reports that
explicitly (gap G-6). Production authentication and TLS exposure policy remain
OPEN, as already recorded.

## 3. Compatibility gaps: mock vs official

| ID | Gap | Resolution |
|---|---|---|
| G-1 | A peerless single-node daemon (`offline`, `target_height 0`) could never become ready | **Fixed, opt-in:** `--daemon-single-node`, valid only with a declared testnet/fakechain; the daemon's own `getblocktemplate` gate stays authoritative; `target_height > height` is still "behind". **MP-REL-003:** peer-connected online zero-target mainnet status is also accepted with connected-peer evidence and without relaxing offline/unknown rejection |
| G-2 | `nettype` parsed but never used; the mock reports `mainnet` | **Fixed:** `--daemon-expected-nettype` is mandatory (`testnet`/`fakechain` only); mismatch or contradictory `mainnet`/`testnet`/`stagenet` flags fail closed on every poll, including mid-session |
| G-3 | Official not-ready is error `-9`; bridge only knew the `BUSY` result, so `-9` kept stale work "degraded" instead of withdrawing it | **Fixed:** `-9` on `getblocktemplate` classifies as core-busy (immediate invalidation); other daemon errors stay generic |
| G-4 | A reachable but unusable daemon (offline, unsynchronized, wrong network) was re-polled on every owner-loop iteration: ≈ 630 `get_info` requests in 0.5 s (~1,200/s) in the negative control, one TCP connection each | **Fixed** (pre-existing defect): such polls are spaced by `--tip-poll-interval-ms`; negative control reverted and confirmed failing |
| G-5 | Wire shape (CRLF/indent/header set) was never exercised | **Verified**: no change needed |
| G-6 | 401 surfaced only as "HTTP status is not 200" | **Fixed:** explicit message; digest auth remains unsupported |
| G-7 | Wallet address handling: mock accepts any label | The daemon validates (`-4`, `-12`); use a throwaway public address; the address is sent only in `getblocktemplate`, never logged |
| G-8 | `submitblock` | **Not implemented, by design.** Official form is a one-element array to `/json_rpc` (`RPC-CONTRACT.md`); the mock-only `/mock_submitblock` route does not exist on a real daemon. Gates 12/13 stay OPEN |
| G-9 | Real multi-tx templates and Boost 128-bit values | **OPEN** (MP-008B) |
| G-10 | Default RPC ports | Already blocked (14650, 14651, 19950, 29950, 39950): the isolated daemon must use a non-default `--rpc-bind-port` |

## 4. Configuration and invariants

| Flag | Rule |
|---|---|
| `--live-isolated` | Replaces `--mock-mode`; the two are mutually exclusive and one is required |
| `--daemon-rpc-port N` | Required, nonzero, not a default service port |
| `--daemon-rpc-host ADDR` | Literal IPv4 loopback only (default `127.0.0.1`) |
| `--daemon-wallet-address ADDR` | Required public address; bounded; never logged |
| `--daemon-expected-nettype testnet\|fakechain` | Required; `mainnet`, `stagenet` and anything else rejected at startup |
| `--daemon-single-node` | Optional; tolerates `offline`/`target_height 0` (G-1) |

All existing bridge bounds and freshness flags apply unchanged
(`SERVER-CONFIGURATION.md`).

Invariants preserved or added:

- **Listener unchanged:** loopback literal, ephemeral port 0 only; nonzero and
  default ports (14650/14651) still rejected. Nothing was loosened to enable
  integration.
- **No submission, structurally:** `--mock-submit-blocks` and its options are
  rejected; the submission engine itself requires `mock_mode`
  (`block_submission.cpp:255`) and is never constructed; the bridge worker
  refuses a submit operation outright. Tests assert the daemon sees only
  `get_info`, `getblocktemplate` and `getblockheaderbyheight`, and zero
  submit attempts on any route.
- **Mock isolation:** `--daemon-*` options are rejected in mock mode and
  `--mock-rpc-*` in live mode; telemetry labels read `live_isolated_*`, never
  `mock_*`.
- **Authority/persistence/consensus untouched:** the same template admission,
  tip-authority lease, work deadlines, candidate admission and persistence code
  runs; the change adds only a network-identity gate and a readiness exception
  in front of it.
- **Bounded:** same single-flight RPC, queue, JSON, header and body bounds;
  failure backoff unchanged; unusable-daemon polling now cadence-limited (G-4).

### Telemetry (read-only)

The shutdown `bridge_telemetry` line (and `DaemonBridgeTelemetry`) gains:
`expected_nettype`, `observed_nettype`, `nettype_mismatches`, `daemon_offline`
and `last_error`. `last_error` is a bounded (under 200 characters) category plus short
detail such as `get_info: HTTP status not 200 (HTTP 401: daemon requires RPC
authentication (--rpc-login digest is not supported))`; it never carries
response bodies, addresses or credentials.

## 5. Evidence produced

| Test | Covers |
|---|---|
| `mp-daemon-bridge-state` (extended) | Validation (nettype, ports, loopback, single-node), mismatch fail-closed on every poll and mid-session, flag contradiction, single-node ready/behind/BUSY, last-error telemetry and bound |
| `mp-daemon-rpc` (extended) | `-9` classified as core-busy; `-4`/`-12` stay generic |
| `mp-live-isolated-wire` (new) | epee-exact JSON/HTTP through the real parser and client; end-to-end bridge against a raw-socket daemon: ready, read-only method set, address/reserve_size sent, network switch withdraws work, `-9` withdraws work and recovers, 401 clear and rate-bounded, unusable daemon not polled hot |
| `mp-live-isolated-cli` (new) | 148 checks on the real executable: 24 refused configurations, mode labels, a miner session receiving a job and an accepted share, wrong-network daemon never yields a job, zero submit calls |
| Existing suites | Unchanged and passing (see PR) |

Negative control: with the G-4 fix removed, `mp-daemon-bridge-state` and
`mp-live-isolated-wire` fail (≈ 630 requests in 0.5 s).

## 6. Remaining blockers and MP-008B prerequisites

Nothing below is authorized by this document.

1. **Supervisor authorization** for an isolated daemon session naming network
   (recommend regtest/fakechain, single node), duration, abort conditions and
   host (not shared qualification-workstation state, not the existing node tree).
2. **Daemon binary:** build `v3.4.1` (`0e0cad7`) into a dedicated directory and
   record its SHA-256; do not reuse the prebuilt `swapd` above until its
   identity is established. Dedicated `--data-dir`, `--regtest --offline`
   (or testnet with `--add-exclusive-node` to a second loopback daemon),
   `--rpc-bind-ip 127.0.0.1`, non-default `--rpc-bind-port`, no `--rpc-login`,
   `--fixed-difficulty` to make blocks obtainable, resource caps.
3. **Throwaway address** generated for the isolated network; no production
   wallet or key material. A wallet is needed only to create transactions.
4. **Multi-transaction fixtures (G-9):** mine to maturity on regtest, create
   transactions into the pool, capture `get_info` and `getblocktemplate`
   responses (including a template with ≥ 2 transactions and real wide
   difficulty), then verify block reconstruction with the official oracle.
   Retires gate 7's BLOCKED item only if the capture is genuine.
5. **First live read-side run:** `--live-isolated` against the daemon with
   telemetry captured to a file; pass/fail = `ready`, templates match the
   daemon's own answers, tip change re-issues work, daemon restart recovers,
   `-9`/wrong-network/401 behave as tested here.
6. **Miner session:** pinned miner build/hash, CPU or single-device profile,
   shares verified and counted, no block submission. GPU activation and
   hardware changes need their own approval; existing offline production systems stay offline.
7. **Listener port policy:** the first real miner needs to learn the ephemeral
   port from the `listening` line; a fixed port requires a deliberate listener
   policy decision (not made here).
8. **Still OPEN after all of the above:** `submitblock` implementation, duplicate
   suppression and unknown-outcome recovery (gates 12/13), deep reorg
   reconciliation, production authentication/TLS, Windows, endurance, and
   gate 21 runbook items. Full-suite sanitizers on the integrated head also
   remain unrun.

## 7. MP-008B: first contact with a real official daemon

Receipts: `docs/receipts/mp-008b/`. Fixtures: `tests/fixtures/swapd-v3.4.1/`
(verbatim HTTP responses). Tooling: `tools/live-daemon/`.

| Item | Value |
|---|---|
| Daemon | `swap-dev` tag `v3.4.1`, commit `0e0cad7ed34420fb7132f1f100d0d42ddd6f1b6e`, clean tree, built from source in a pinned Ubuntu 22.04 container with `--network none` (GCC 11.4, Boost 1.74) |
| `swapd` SHA-256 | `490c5252a18126308aa284ba77fb2bffd8d86461d797bbbd90c72900c78edc97` |
| Isolation | rootless podman, private network namespace, RPC published on `127.0.0.1` only, disposable data dir, `--regtest --offline` (plus short-lived `--testnet` and `--rpc-login` instances for the `-9` and `401` captures); the existing production node, its data and ports were never touched |
| Version self-report | `get_info.version` is `3.4.0-release` **even though the tree is tagged v3.4.1** (`src/version.cpp.in` still says 3.4.0). The self-reported version cannot identify a build; identify by commit and binary hash |

### What the real daemon confirmed (no change needed)

- Strict `get_info`, `getblocktemplate`, header and error replies parse.
  Field sets, epee formatting, `Connection: close` framing and the `-4`, `-12`,
  `-3`, `-2`, `-9` errors and the `401` digest challenge are as MP-008A derived.
- `nettype` is `fakechain` on regtest and `testnet` on testnet, with the
  `mainnet`/`testnet`/`stagenet` booleans all false for `fakechain`.
- A peerless non-offline testnet daemon answers `getblocktemplate` with
  JSON-RPC `-9 "Core is busy"`; the bridge withdraws and reports it.
- A `--rpc-login` daemon answers 401 with two `WWW-authenticate` digest
  challenges; the bridge reports the explicit authentication message.
- **128-bit difficulty (G-9 part):** `--fixed-difficulty` is a `uint128`
  option, so a real daemon serializes true wide values. Captured and accepted:
  2^64+7 (`difficulty` 7, `difficulty_top64` 1), 2^100 (`difficulty` **0**,
  `difficulty_top64` 2^36, so a zero low word with a nonzero wide value) and
  2^128-1. The bridge published work for all three. No 128-bit defect.
- Daemon interruption: SIGKILL withdraws work (`tip_authority_expired`,
  `template_unavailable: daemon_outage`) and jobs resume about one daemon
  boot after the restart; SIGSTOP (accepts TCP, never answers) withdraws work
  and jobs resume 1.2 s after SIGCONT; no pool restart was needed.

### Defects found and fixed

| ID | Defect against the real daemon | Fix |
|---|---|---|
| D-1 | **Job churn.** The daemon serves a cached template and restamps the current second into the header on every `getblocktemplate` (`blockchain.cpp:1505-1516`), so an unchanged tip and pool differ by timestamp on every poll. Baseline: 20 distinct jobs pushed in 20 s to an idle worker (1.0/s). | A polled template that differs from the *published* one only by a header timestamp at most `--template-timestamp-tolerance-ms` (default 15000) later refreshes the published work instead of publishing new work. After: 3 job messages in 40 s (initial plus one per tolerance interval); 78 of 81 polls absorbed. `0` restores the old behaviour. Live, 9.19 h: 61,495 of 65,644 polls absorbed, 1310 of 1380 consecutive jobs differ by timestamp/nonce only and the other 70 are the 70 new blocks (`docs/receipts/mp-008b/`). |
| D-2 | `listening` log line on stderr hardcoded `"mode":"mock"` in live-isolated mode, contradicting the MP-008A labelling claim | Uses the configured mode |
| D-3 | **Every real header reply failed to parse.** The parser required a `block_headers` array that exists only in the by-hash reply; the official `getblockheaderbyheight`/`get_last_block_header` replies carry `block_header` only (the MP-004 mock and `RPC-CONTRACT.md` had it wrong). Header queries are the ancestry check for same-height parent changes and lower-height transitions, so any real reorg would have left the bridge unavailable. | `block_headers` is optional (if present it must still be an empty array); contract corrected; verbatim fixture added **Live demonstration:** one block popped on the real daemon; the baseline withdraws and never recovers, the fixed build publishes `lower_height_chain_transition` at the new height within 1.1 s (`docs/receipts/mp-008b/evidence/reorg/`). |

### Chain bootstrap note

On the official daemon `generateblocks` cannot produce a regtest block: every
block after genesis is v11 and needs a genuine Cuckaroo29S cycle, and
`generateblocks` hashes an all-zero cycle forever. That is an upstream
limitation of regtest, not of this project. See `tools/live-daemon/README.md`.

### Chain acquisition (result)

74 consensus-valid regtest blocks were produced with genuine Cuckaroo29S
proofs found by the TST research CPU solver and validated by the daemon itself
(1974 graphs, 12,991 s on a 4-core/8-thread laptop; ~27 graphs per block). No
daemon change, no consensus bypass. The same approach on a GPU or a faster CPU
would be proportionally quicker; none was used.

### Multi-transaction templates (gate 7 fixture sub-gate)

The daemon's own templates with 0, 1, 2 and 3 real RingCT pool transactions
are retained as fixtures (`getblocktemplate.regtest-d1-h74-pool{0..3}`) with
the pool contents and the wallet-printed hashes as ground truth. Admission and
the unmodified official-source oracle (`tree-hash.c`) both reproduce the daemon's
tree root and hashing blob; a one-nibble mutation fails (negative control).
Limits: at most 3 transactions, all one input/two output ring-11 transfers; no
large-pool or mixed-weight template.

### Template cache observation

The daemon caches the template on (address, extra nonce, pool cookie, tip)
(`blockchain.cpp:1505-1516`). Another `getblocktemplate` client with a
different `reserve_size` evicts it and forces a fresh miner transaction, which
changes the tree root and defeats timestamp-only coalescing for that poll.
Treat the bridge as the only client of the daemon template endpoint.

### Live session and reorg

9.19 h against the real daemon (fixed build `803cce18…`): 65,644 polls, 0
timeouts/retries/transport errors, RSS 3.9-6.6 MB without growth, every new tip
reaching a job within the 10 s sampling window. One-block pop demonstrated D-3
(baseline stuck withdrawn, fixed build recovers). Deep (>1 block) reorgs were
not run.

### Remaining blockers for a first miner session

Block submission is still structurally absent (gates 12-13 untouched); no
share/candidate has crossed a real miner to a real daemon; wide-target block
solving, deep reorgs, maturity/orphan reconciliation and Windows are not
exercised. See `docs/receipts/mp-008b/README.md` section 8.

## 8. MP-008C: first mining session (CPU, isolated regtest)

Receipts: `docs/receipts/mp-008c/`. Tooling: `tools/live-daemon/cpu_miner.py`,
`oracle_verify.cpp` (target `mp-oracle-verify`), `verify_session.py`.
Scope held: isolated regtest daemon on loopback, existing disposable chain
(73 blocks) reused and **not** regenerated or altered (tip `889fad9f...` before and after),
block submission structurally absent (`"daemon_submission":false`,
`submission_attempts` 0 in every session), CPU only, no offline production
system, GPU, production wallet or mainnet.

| Item | Value |
|---|---|
| Pool | merged MP-008B head `e4497ec` plus the MP-008C changes in this PR; sessions 1-2 ran the byte-identical MP-008B binary (`803cce18...`), sessions 3-4 the fixed build (`c6f77292...`) |
| Miner | `tools/live-daemon/cpu_miner.py` (minimal legacy-protocol client, test scaffolding) driving the TST CPU-RP research solver `libxwp_solver.so` (variant `v2-fix`, sources pinned in `docs/receipts/mp-008b/solver-sources.sha256`, library SHA-256 in the receipts), 6 threads, `nice 5`, Intel i5-8250U |
| Independent check | every submitted proof re-verified with the unmodified official-source verifier (`mp-oracle-verify`, `tests/oracle`) |
| Compatibility | the unmodified TST Miner stratum test component (`tst-stratum-tests --test-live-transport` and `--test-live-pipeline`, tst-miner `83fccaf`) connected to the live-daemon-backed pool, decoded the 83-byte `pre_pow` job (mainnet graph parameters, nonce from 1) and exited 0 |

### Results (4 sessions, 4,360 s of mining, 666 graphs, 20 genuine cycles)

- **Proof acceptance:** all 20 cycles are valid 32-edge Cuckaroo29S proofs under the
  official verifier. The pool's verdict agreed with the official verifier on all
  16 verdicts that carry a difficulty decision (13 `ok` credited shares, 3
  `low diff`); the other 4 proofs were answered `stale` (S-1 below) and are valid
  cycles. The pool's logged `pow_hash` equals the verifier's digest for every
  admitted candidate.
- **Share accounting:** the 13 credited shares equal `accepted_shares` in the
  pool's shutdown metrics; duplicate (`-32503`), corrupted edge, wrong nonce,
  unsorted and all-zero proofs (`-32502`), wrong job id/height (`stale`) and
  unsupported `edge_bits` (generic `-32700`, no request id) were exercised with real
  proofs. At network difficulty 1000 and share difficulty 2 (session 4) 3
  cycles were credited, 3 refused `low diff` (`-32501`), and **0 candidates**
  were discovered: shares and blocks are distinct. At network difficulty 1 every
  cycle is also a network candidate: 8 of 8 in session 3 were constructed and
  admitted to the in-process sink (`current_parent_eligible` 6,
  `same_parent_superseded` 2), none submitted.
- **Reconnect:** a dropped TCP connection gets a new session and job; submitting
  the old session's job id returns `stale`. After the pool process was killed and
  restarted (new ephemeral port, new random nonce epoch) the miner retried,
  logged in 0.7 s after the new listener appeared (8.8 s after the old pool was killed) and
  mined again; the restarted pool issued different `nonce8` values (random volatile epochs). Job ids restart at 1 after a pool restart.
- **Throughput:** 0.153 graphs/s aggregate (666 graphs / 4,360 s); mean solve time
  5.8, 6.4, 6.9 and 6.6 s per graph in the four sessions (laptop, shared with
  an idle desktop; no thermal or frequency control). 1 cycle per 33.3 graphs
  overall (74 blocks / 1,974 graphs, i.e. 1 per 26.7, during chain bootstrap).
  Session 2 alone found 3 in 281 graphs (Poisson p ~ 0.02 against the bootstrap
  rate): unexplained, no proof was dropped client-side (cycles found = share
  results in every session).
- **Share latency** (client send to reply, loopback, n = 20 shares, includes
  the pool's independent verification): min 0.23 ms, p50 0.37 ms, p95 1.23 ms,
  max 6.4 ms (the first, cold share). Invalid probes 0.06-0.44 ms. Tip-to-job
  latency was **not** measured: the chain was deliberately not advanced.

### Defects and findings

| ID | Finding | Status |
|---|---|---|
| I-1 | **Working miners were disconnected after 30 s of silence.** The legacy protocol has no application keepalive and a miner is silent between shares (minutes for a CPU miner). The pool counted only frames read or written as activity, so a miner stayed connected only while the pool pushed jobs. With the default 15 s timestamp tolerance a push every 16 s hid this; at 120 s tolerance session 2 was cut 45 times in 30 min (`idle_timeouts` 176, about 45 closures). TST Miner does not send keepalives to MicroPool (`docs/STRATUM.md`), so it would reconnect repeatedly. | **Fixed:** `idle_timeout_ms` default 30000 -> 600000. Session 3 (same flags otherwise) had `idle_timeouts` 0 over 25 min with silent gaps above 2 min. Regression check in `mp-server-core` (default >= 300000), negative control confirmed |
| S-1 | **Valid work is answered `stale` when a template refresh lands during a solve.** After the D-1 tolerance (15 s default) a timestamp-only change publishes a new job every ~16 s, retiring the session's active job (`superseded_same_height`). A CPU graph takes ~6 s, so 36.8% of graphs overlap a push (28 of 76) and 2 of 3 cycles in session 1 were `stale`. At the bounded maximum tolerance (120 s) 5.1% of graphs overlap (30 of 590) and 2 of 17 cycles were `stale`. The block is not lost: the stale proof is still verified and constructed as a `same_parent_superseded` candidate. Only share credit is lost. | **Fixed in MP-008D1 (section 9):** the immediately preceding timestamp-equivalent job remains creditable as `reserved_timestamp_predecessor` for a bounded grace (`--timestamp-refresh-grace-ms`, default 30000, max 600000, original job TTL capped; one predecessor per session; replay protected; cleared on expiry/refresh/reorg/template/authority/session change). `--template-timestamp-tolerance-ms` remains independent tuning (120 s historical mitigation still documented) |
| O-2 | A second valid proof for the same job/template has the same block identity (the block id does not cover the search nonce or the proof), so the authoritative ledger answers `identity_conflict` (`conflicting_metadata_for_canonical_block_identity`, warn) instead of recognizing an alternative solution of one block. Safe (the first candidate stays), but it should be a named, tested case before submission exists. Seen once (session 3). | **Defined and tested in MP-008D1 (section 9):** alternative proofs are classified `alternative_proof`, counted (`alternative_proofs`), logged, and never replace the first candidate or schedule a second submission; exact duplicate/conflicting metadata remain distinct; durable SQLite uniqueness preserves the first row across recovery; mock sink dedups by canonical block hash |
| O-3 | `idle_timeouts` over-counts: it incremented 176 times for 45 closures because the check re-runs while a `hard_close` connection is still listed. Telemetry only. | **Fixed in MP-008D1:** `handle_timers` skips `hard_close` connections so idle/auth timeout counters increment exactly once per closure; deterministic regression tests cover both |
| O-4 | An unsupported `edge_bits` is answered with a generic `-32700 parse_error` that carries no request id, so a client cannot correlate it (documented hardening; recorded for miner authors). | **Deferred in MP-008D1 (informational):** the id-less `-32700` envelope is a documented protocol-compatibility boundary; changing semantic-error correlation is not required for submission readiness and remains recorded for miner authors |

### Prerequisites for controlled block submission (MP-008C baseline; updated status in section 9)

1. **Implementation of `submitblock`** (gates 12-13: duplicate-RPC suppression,
   unknown-outcome recovery, durable receipts), first against the isolated
   regtest daemon only, behind an explicit separate flag and an expected-nettype
   guard, with a supervisor-defined abort policy. Nothing here constructs or
   sends one.
2. **Candidate semantics:** define alternative solutions of one block identity
   (O-2) and whether a `same_parent_superseded` candidate is submittable (it is
   valid while its parent is the tip, which on a quiet chain is the normal case
   for stale shares).
3. **Decide S-1:** accept the 120 s tolerance for live use, or approve the grace
   design, before share credit is relied on.
4. **A cheapest decisive experiment for acceptance:** one pool-constructed
   candidate at regtest difficulty 1 submitted to the disposable daemon (chain
   advance is the intended, reversible effect; the pre-session chain backup and
   `/pop_blocks` exist), checking the daemon's own verdict against the pool's
   admission. Requires the explicit approval this task did not have.
5. **Listener policy:** the miner learns the ephemeral port from the `listening`
   line (a fixed port needs a deliberate decision); persistence on in live mode
   (the restart test above used volatile epochs).
6. Still open from MP-008B: wide-target block solving, deep reorgs, maturity and
   orphan reconciliation, Windows, endurance, full-suite sanitizers on the
   integrated head.

## 9. MP-008D1: submission readiness (no block submission enabled)

Receipts: `docs/receipts/mp-008d1/`. PR #29 was integrated at verified head
`0f44574` as true merge commit `533a1b1` after CI success and receipt hash
verification. MP-008D1 changes no block-submission path: `submitblock` remains
structurally absent/disabled, no daemon was contacted, the regtest chain was
not regenerated or advanced, no extended mining session was repeated, and the
offline production system, GPUs, production wallets and mainnet were not touched.

### Defect resolutions

| ID | MP-008D1 resolution |
|---|---|
| **S-1** | **Fixed.** `JobRegistry` recognizes an exact timestamp-only template refresh (strictly newer header timestamp; height, parent, difficulty, nonce8, version, coinbase, unlock, transactions, tree root and all other fields identical) and keeps only the immediately preceding job creditable as `reserved_timestamp_predecessor` for the owning session. Lifetime is `min(replacement + timestamp_refresh_grace_ms, original_issue + job_ttl_ms when known)`: server default `30000` ms, CLI `--timestamp-refresh-grace-ms`, bounded maximum `600000` ms, `0` disables. Memory is bounded to one predecessor slot per active session plus its bounded replay map; history eviction/expiry/saturation clears both. The old job stays `superseded_same_height` with immutable identity/template/pre-PoW; the successor stays the sole active job. Successor retirement/reorg/template invalidation/authority expiry/mining pause/session close or a further timestamp refresh clears the slot. Replay protection is per-generation (duplicate `-32503`, saturation fails closed); predecessor receipts settle only while still creditable (`job_not_active` otherwise); network candidates remain `same_parent_superseded` with `requires_canonical_chain_check=true`. Server metrics/logs: `timestamp_predecessor_credits`, `timestamp_predecessor_expirations`, `timestamp_predecessor_share_credited`, `timestamp_predecessor_expired`. |
| **O-2** | **Defined and tested.** A valid alternative proof for the same canonical block identity (same block/template/parent/nonce8 metadata, different search nonce/proof) is classified `alternative_proof`, counted (`alternative_proofs`), logged (`candidate_alternative_proof`), and never replaces the first candidate or schedules a second submission. Exact repeats remain `duplicate`; metadata mismatches remain `identity_conflict`. Durable SQLite canonical-hash uniqueness rejects an alternative as `rejected_duplicate` and recovery returns the first row/proof unchanged. The mock sink now deduplicates by canonical block hash. Deterministic fixture: `tests/alternative_proof_fixture.hpp` (nonce 105, oracle-verified at fixture difficulty 2). |
| **O-3** | **Fixed.** `handle_timers` skips connections already marked `hard_close`, so `idle_timeouts` (and `auth_timeouts`) increment exactly once per closure even though the owner loop calls timer handling multiple times per iteration. |
| **O-4** | **Deferred.** Unsupported `edge_bits` still returns the documented id-less `-32700 parse_error`; changing the error envelope/correlation is a protocol-compatibility change not required for submission readiness and remains recorded for miner authors. |

### Tests and qualification

- Release full suite: **63/63** (`logs/release-ctest.log`).
- Debug full suite: **63/63** (`logs/debug-ctest.log`).
- ASan+UBSan full suite: **63/63**, zero findings (`logs/asan-ubsan-ctest.log`).
- TSan targeted server/job/block/persistence suites: **17/17**, zero findings
  (`logs/tsan-ctest.log`).
- New deterministic regressions: job registry predecessor qualification/lifetime/TTL
  cap/expiry/session ownership/replay/saturation/reorg/eviction boundedness;
  verification receipt predecessor settlement and expiry; server predecessor
  credit/duplicate/foreign-session/parent-authority invalidation; O-2 controller
  and server alternative-proof identity/no-resubmission plus SQLite durable
  duplicate/recovery integrity; O-3 exact-once idle/auth timeout telemetry;
  `--timestamp-refresh-grace-ms` parsing/validation.
- **NOT RUN in MP-008D1:** Windows, live daemon contact, chain regeneration,
  extended mining sessions, any block-submission experiment.

### Minimum remaining requirements for controlled isolated block submission

These are prerequisites only; MP-008D1 does **not** authorize or enable block
submission. Explicit supervisor approval is required for each live step.

1. **Isolated submission implementation (gates 12-13):** add `submitblock`
   only against the isolated regtest/testnet daemon on loopback behind a
   separate explicit opt-in flag and an expected-nettype guard; it must remain
   structurally unavailable in mock mode, default `--live-isolated`, mainnet and
   production. Include durable duplicate-RPC suppression keyed by canonical
   block identity, durable at-most-once submission intentions/attempts/receipts,
   unknown-outcome reconciliation with no blind retry, transmission-time fresh
   authority/parent/difficulty checks, and a supervisor-defined abort/shutdown
   policy. Keep existing mock submission isolation unchanged.
2. **Candidate/lifecycle decisions:** confirm the now-defined alternative-proof
   policy (first candidate wins; alternatives are never resubmitted) and the
   existing `same_parent_superseded` submission eligibility while its parent is
   current (with fresh tip authority, exact difficulty and candidate integrity
   rechecked at transmission). Confirm S-1 default grace `30000` ms / maximum
   `600000` ms and the timestamp-lag implication for mainnet.
3. **Isolation and operational policy:** decide listener port policy (ephemeral
   discovery from `listening` vs fixed port), enable and qualify persistence in
   live mode (nonce epoch, WAL/checkpoint, durable candidate/submission
   receipts), retain the disposable chain with `--keep-fakechain` and its
   pre-session backup plus `/pop_blocks` rollback, and bind the daemon to
   loopback only with no production infrastructure contact.
4. **Cheapest decisive acceptance experiment (requires separate approval):**
   construct one pool candidate at regtest difficulty 1, submit it through the
   isolated submission flag to the disposable daemon, verify the daemon's own
   verdict against pool admission/lifecycle/reconciliation and durable receipts,
   then roll back with the chain backup or `/pop_blocks`. No mainnet block, GPU,
   offline production system or production wallet.
5. **Remaining non-submission qualification:** wide-target block solve,
   deep/real-daemon reorgs, coinbase maturity and orphan reconciliation on the
   real isolated daemon, Windows, endurance, and sanitizer/full-suite
   qualification on the future submission-integrated head.

## 10. MP-008D2: first controlled isolated block submission

Receipts: `docs/receipts/mp-008d2/`. PR #30 (`live/mp-008d1`) was integrated at
green CI head `17df9c1` as true merge commit `ffd22f4`. Implementation commit:
`e4519a7` on draft branch `live/mp-008d2`.

**Status:** controlled submission is implemented behind a separate explicit
opt-in, `--live-submit-blocks`, and was demonstrated once against the existing
isolated regtest daemon. Default `--live-isolated` remains read-side only.
Mock submission isolation is unchanged. This does not authorize mainnet,
production or automatic implementation release, and closes no production gate
by itself.

### Boundary and invariants

| Rule | Enforcement |
|---|---|
| Separate opt-in | `--live-submit-blocks` only; rejected unless `--live-isolated` is set |
| Network guard | `--daemon-expected-nettype` must be `testnet` or `fakechain`; `mainnet`, `stagenet`, other values rejected; locked to loopback literal and non-default RPC port |
| Durable authority | requires `--persistence-enabled`; no volatile live-submission mode; same durable candidate/intention/attempt/evidence controller and SQLite schema |
| Default/mock unchanged | default `--live-isolated` reports `"daemon_submission":false` and never constructs the submission transport; mock submission remains fixture-pinned and sends only to `/mock_submitblock` |
| Transport | live mode sends `submitblock` only to the official `/json_rpc`; preflight fresh `get_info` immediately before the write verifies declared nettype, exact parent/height and authorized difficulty, then existing permit fences revalidate at dequeue/connect/pre-write |
| Duplicate/no-blind-retry | canonical block identity dedup, one durable intention/attempt per candidate, unknown-outcome reconciliation without retry, durable receipts (reused MP-006 paths) |
| Single-node reconciliation | live-isolated reconciliation accepts the peerless regtest status shape (`offline:true`, `target_height:0`) while still requiring positive height and declared nettype; mock behavior unchanged |
| Telemetry | lifecycle `measurement` is `live_isolated_block_lifecycle` and `"mock":false`; default read/mock tests retain their labels |

### Genuine isolated block demonstration

One live test, 54.3 s solver wall (8 CPU threads, 10 graphs), stopped
immediately after confirmation:

| Item | Value |
|---|---|
| Daemon | existing pinned official v3.4.1 `swapd` (`490c5252...`), isolated rootless podman, loopback `127.0.0.1:38651`, `--regtest --offline --fixed-difficulty 1 --keep-fakechain` |
| Chain | reused existing 73-block chain copy (pre-session tip `889fad9f...`); not regenerated; original chain data untouched |
| Solver/wallet | reused existing CPU solver `libxwp_solver.so` (`2dec6cdb...`) and throwaway public address |
| Block | height 73, hash `fc5cc39955a03731126ffe5038e5e6631841ec7035a048e71f3a0f6382e513f3`, PoW `5c9b79a714a5589e9ebce62af2168e117de64770cd9b568acfb9c075229435c3` |
| Daemon verdict | official log `+++++ BLOCK SUCCESSFULLY ADDED`, `HEIGHT 73`; `get_info` after: `height=74`, tip `fc5cc399...`, nettype `fakechain` |
| Pool verdict | `daemon_accepted` `status:"OK"`; reconciliation `block_confirmed`, `chain_height=74`, `confirmations=1`; no reconciliation errors |
| Durable receipts | SQLite: 1 candidate, 1 intention, 1 attempt (`transmission_started=1`, `outcome=accepted`, `status=OK`), 1 `block_confirmed` evidence row |

Targeted regressions: new `mp-live-isolated-submit` (71 checks), extended
`mp-server-core` (153 checks) and `mp-live-isolated-cli` (170 checks), plus the
related submission/persistence suites: 11/11 selected tests passed. Sanitizer
matrices, benchmarks and extended mining were intentionally not repeated.

**Still OPEN/NOT RUN:** wide-target block solving, deep/real-daemon reorgs,
coinbase maturity/orphan reconciliation, Windows, endurance, listener-port
production policy, production authentication/TLS, and alternative-proof /
`same_parent_superseded` supervisor policy confirmation beyond the existing
tests. No mainnet or offline production access occurred.
