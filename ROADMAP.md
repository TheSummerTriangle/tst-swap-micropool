<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# TST Swap MicroPool Roadmap

> **Internal milestone log.** This is the maintainers' record of development increments, kept for reference. For what you can use today and what is still open, read the [README](README.md) and [Release gates](docs/RELEASE-GATES.md).

Milestones are cumulative and each requires its own review, tests and receipts before the next begins. A milestone name is not authority to operate live infrastructure.

| Phase | Scope | Status |
|---|---|---|
| **MP-001** | Foundation and offline primitives: C++20/CMake repo, framing, exact integers, offline protocol codec, immutable job model/nonce allocator, generated monotonic identities, per-job fail-closed replay state, bounded state, block lifecycle primitive, upstream/license/protocol docs, receipts | **Review corrections implemented; draft PR pending independent supervisor review.** Not a live server; not production-ready. |
| **MP-002** | Shared consensus and exact block construction: pinned consensus snapshot + independent official Swap oracle, parsed header/block serialization, full template preservation, official-oracle qualification | **Merged into integrated main (`8244c7a...`); offline implementation and R1/R2 authority corrections reviewed.** Version-11 parsing/block reconstruction/official-oracle qualification pass for miner-transaction-only fixtures; retained multi-transaction daemon fixture gate is **BLOCKED**. Not a live server. |
| **MP-003** | Legacy-compatible headless protocol server: loopback-first TCP service, mock fixture template source, auth/session state machine, request correlation, push jobs, bounded queues, authoritative receipt verification, mock candidate sink, legacy compatibility/tests | **Merged into integrated main (`10fe35e60e7a206c3f13751740135a8781c320e7`).** Loopback ephemeral TCP, historical proof wire replay + exact mock block reconstruction, subscription recovery without polling, deterministic exact-deadline tests, adversarial limits/admission/template/reorg tests pass; native Windows/live daemon/mainnet/physical mining **NOT RUN**. Not production-ready. |
| **MP-004** | Swap daemon bridge and template management: bounded read-side `get_info`/`getblocktemplate`/header RPC polling, readiness/synchronization checks, strict RPC parsing, exact wide difficulty, authoritative immutable template admission, freshness/outage/reorg transitions, generation fencing, aggregate template memory budget, candidate parent eligibility, mock RPC fault injection/telemetry | **MP-004 implemented; MP-004-R2 exact work-lease binding revision on `daemon/mp-004`; draft PR #7 pending final independent supervisor review.** Isolated loopback mock-RPC only, CPU-only, no live daemon/submitblock/production listener. R1 adds independent authoritative tip-authority lease, owner-loop-enforced absolute authority/work deadlines, priority/coalesced control-event handoff, fail-closed conflicting-template/header-expiry handling, fail-closed retained-candidate reclassification and Option B retained-snapshot memory budget scoping with separately bounded/reported transients. R2 binds every work lease to exact immutable template identity/content digest so rejected/superseded/status-only mismatched freshness cannot extend or resurrect older admitted work. Strict HTTP/JSON/wide-difficulty parsing; dedicated bounded RPC worker with nonblocking owner-loop handoff; deterministic tests; real mock-RPC fault injection/recovery; end-to-end mock daemon → bridge → MicroPool → TCP miner historical proof → exact block → mock sink; full Debug/Release/ASan+LSan/UBSan/-Werror/TSan suite passes; R2 receipt records exact counts. Live daemon, official Boost 128-bit daemon, real multi-transaction fixtures, live canonical-parent, strict combined peak memory, Windows and physical mining remain **NOT RUN/BLOCKED/OPEN**. |
| **MP-005** | Block integrity and chain confirmation: authoritative candidate admission, exact canonical block identity, isolated mock submitblock transport, duplicate suppression, explicit accepted/rejected/unknown/confirmed/orphaned/matured lifecycle, bounded reconciliation, deterministic mock chain and mock metrics | **MP-005 implemented; MP-005-R1 correctness corrections on `block/mp-005` / PR #9 pending independent supervisor re-review.** Isolated loopback mock/fixture submission only; structural `/mock_submitblock` isolation, pinned approved fixture identity/permit, transmission-time authorization, result/HTTP evidence fencing, coherent reconciliation/maturity rollback, latched saturation pause; CPU-only; no live daemon/mainnet submission; durable restart-safe storage remains MP-006. |
| **MP-006** | Persistent statistics and recovery: SQLite schema, crash-safe job/nonce-epoch/block receipts, restart recovery, bounded retention | R4.3 (`4c5c7a2`) accepted as MP-007 baseline; isolated/mock scope; merge pending PR #11 |
| **MP-007** | Low-latency optimization and legacy comparison: instrumentation, stale-work reduction, measured latency/resource qualification vs legacy baseline | **CPU-only qualification concluded** vs MP-006-R4.3 baseline (PRs #17-#26; closeout `docs/receipts/mp-007-closeout/`); P1-A <1 ms and P1-B ratio PARTIAL; P3-A/P3-B deferred; legacy comparison moved to MP-011; no production gate closed; merge pending |
| **MP-008A** | First light: live-isolated daemon template bridge foundation: minimal Linux CI, official daemon contract audit, opt-in read-side `--live-isolated` mode (testnet/regtest only, loopback, no submission), historical manifest notes | **Implemented on `live/mp-008a`, draft PR pending supervisor review.** Source-derived wire fixtures only: **no daemon was started or contacted.** Findings and the MP-008B prerequisites are in `docs/LIVE-ISOLATED.md`; no production gate closed |
| **MP-008B** | First contact: read-side `--live-isolated` bridge exercised against a real official Swap v3.4.1 daemon (isolated regtest, loopback). 3 interoperability defects found and fixed; real multi-transaction and 128-bit fixtures retained; 9 h live session and one-block reorg demonstrated | Draft PR; evidence in `docs/receipts/mp-008b/`; **no block submission, no miner session** |
| **MP-008C** | First mining: a CPU solver session through the live-isolated pool against the real isolated daemon: 20 genuine cycles independently verified, share accounting, reconnect and pool-restart behavior, share latency | Draft PR; evidence in `docs/receipts/mp-008c/`; idle-timeout default fixed, stale-on-refresh mitigated; **block submission still absent** |
| **MP-008D1** | Submission readiness: integrate MP-008C at verified head, fix timestamp-refresh stale-share credit (S-1), define/test alternative proofs sharing a canonical block identity (O-2), correct idle-timeout telemetry overcount (O-3), defer O-4, prepare minimum remaining requirements for controlled isolated block submission | Draft PR; evidence in `docs/receipts/mp-008d1/`; S-1/O-2/O-3 fixed with deterministic regressions; **block submission still absent/disabled**; supervisor approval still required |
| **MP-008D2** | First block: integrate MP-008D1 at green CI via true merge; add explicit opt-in `--live-submit-blocks` behind live-isolated + testnet/fakechain + loopback + persistence guards with fresh preflight authority/parent/difficulty checks; demonstrate one genuine regtest block accepted by the official isolated daemon and reconciled with durable receipts | Draft PR; evidence in `docs/receipts/mp-008d2/`; one block confirmed at height 74 (hash `fc5cc399...`); default live-isolated and mock isolation unchanged; **no self-merge of new implementation** |
| **MP-008** | Observatory integration: loopback-only pool telemetry with distinct pool-verified vs miner-reported sources | **Next mission** with MP-009 as a joint live-integration slice (see `docs/receipts/mp-007-closeout/LIVE-INTEGRATION-PREREQUISITES.md` and `docs/LIVE-ISOLATED.md`); MP-008A is the foundation; isolated daemon activation (MP-008B), first CPU mining session (MP-008C) and controlled opt-in isolated block submission demonstration (MP-008D2 draft) done |
| **MP-009** | Catppuccin Mocha operator experience: dedicated TST MicroPool CLI, optional interactive terminal dashboard, local management CLI, setup wizard, read-only live stats/JSON output, shared telemetry model, plus embedded local web dashboard and minimal local API; no cloud assets | **Terminal console slice on `console/mp-009` draft PR:** `mp-micropool-console` Mocha panels (H/S/B/N/P/?), quiet-by-default events, read-only local snapshot schema v1 from headless server, interactive setup wizard + strict `--config`, 40/60/80/100 width and ASCII/ANSI previews, unit + short smoke tests. Monitor quit never stops the pool. Embedded web dashboard/local management API remain future work; no production qualification claim. |
| **MP-010A** | Mainnet readiness: explicit opt-in mainnet mode/network identity validation, durable submission/reconciliation reuse, persistent loopback/private-LAN listener, mainnet wizard/console and deployment/migration/rollback documentation | **Merged via PR #35 (`83c81c8` true merge of `168266d`).** Mock/live-isolated isolation preserved |
| **MP-010B** | Mainnet first light: owner-authorized controlled cutover from original MicroPool, five-minute baseline and live comparison, live Mocha console presentation and published evidence | **Controlled cutover completed; evidence in `docs/receipts/mp-010b/`.** TST Swap MicroPool left running on mainnet. Single five-minute comparison only; MP-011 endurance/qualification remains open |
| **MP-010C** | Release-candidate distribution: deterministic Linux/Windows package recipes, server/console/wizard launchers, bundled operator docs/licenses/fixtures, corresponding source, manifests, checksums, verifier and bounded package smoke | **Linux x86_64 RC package built and verified locally; source archive and deterministic compare PASS; native Windows packaging remained open in MP-010C; no public release.** See `docs/DISTRIBUTION.md` and `docs/receipts/mp-010c/` |
| **MP-010D** | Windows portability and distribution: native MSVC build, Winsock/WSAPoll validation, interactive Mocha console input/display, `.cmd` launchers, setup wizard and deterministic Windows ZIP packaging | **Native Windows x64 RC package built and smoke-verified on GitHub `windows-latest`; Winsock/WSAPoll, owner-wake, ConPTY interactive console, setup wizard and packaging regressions pass; draft PR; no public release; full MP-007B W-1..W-3 and MP-011 qualification remain open.** See `docs/DISTRIBUTION.md` and `docs/receipts/mp-010d/` |
| **MP-010** | Packaging, setup wizard and migration: reproducible Linux/Windows packages, operator wizard, migration from legacy MicroPool without live cutover surprises | Partially complete: mainnet readiness MP-010A, first-light MP-010B, Linux release-candidate packaging MP-010C and native Windows release-candidate packaging MP-010D are done; full Windows qualification and public release approval withheld |
| **MP-REL-003** | Mainnet synchronization hotfix: correct zero-`target_height` synchronization predicate across bridge, reconciliation and live preflight; gate reconciliation retries on shared daemon authority with bounded intervals and deduplicated diagnostics; rebuild Linux/Windows packages and verify | Implemented with deterministic regressions and running local daemon verification; deployed to <redacted-host>; public release staged for owner approval |
| **MP-011** | Endurance and production qualification: seven-day endurance, restart/reorg/failure drills, fixed build/package hashes, operator-approved production gate | Not started |

## MP-004 delivered read-side scope (isolated mock qualification)

- Official Swap v3.4.1 RPC contract audit in `docs/RPC-CONTRACT.md`; no live
  node contacted and no daemon source imported.
- Selected bounded dedicated RPC worker + narrow strict native HTTP/1.1 client
  with immutable owner-loop handoff (`docs/DAEMON-BRIDGE.md`); miner-facing
  event loop never blocks on daemon RPC.
- Bounded HTTP headers/body, JSON depth/tokens/fields/strings, blob sizes,
  single-flight outstanding requests/deadlines/retry backoff; exact raw
  integer/hex parsing and consistent wide `difficulty`/`difficulty_top64`/
  `wide_difficulty` with zero/overflow rejection; no floating-point difficulty.
- Explicit daemon sync/readiness states and authoritative freshness/outage/
  invalid-template/stale-response/reconnect/restart policies; late/
  out-of-order/superseded/shutdown response generation fencing.
- Authoritative template admission reuses the sealed MP-003 immutable snapshot
  (validated once, shared across workers/jobs); chain/template transitions
  distinguish identical refresh, same-parent refresh, normal height advance,
  same-height parent change, lower-height transition, explicit reorganization,
  unknown ancestry fail-closed and template unavailability; ancestry header
  verification; global job invalidation and automatic subscription recovery.
- MP-004-R1 independent tip-authority lease and owner-loop deadline enforcement
  with control-event priority/coalescing (`BridgeEventQueue`); conflicting-template/header-expiry
  fail-closed transitions; retained candidate reclassification with original
  templates preserved; Option B retained-template byte budget across
  current/cache/jobs/candidate original-template refs with separately bounded/
  reported worker/RPC/JSON/pending-event/result-queue transients and candidate
  serialized-record bytes (strict combined peak memory OPEN for production);
  renderer-independent bridge telemetry prepared for MP-008/009.
- MP-004-R2 exact work-lease binding: `TemplateLeaseIdentity{template_id,
  content_digest}` travels with every work deadline; owner-side
  admission/refresh and status-only lease updates require exact admitted
  template identity, rejected/superseded/mismatched freshness preserves or
  ignores rather than extending/resurrecting work, and combined deterministic
  bridge/server lifecycle regression covers rejection, expiry, stale network
  candidate preservation, replacement admission and automatic recovery.
- Mock Swap RPC service/fault injection, CLI and executable observations,
  end-to-end historical proof/exact reconstruction pipeline, unmodified CPU-only
  TST Miner protocol test-component interoperability and receipts under
  `docs/receipts/mp-004/`; R1 qualification evidence under
  `docs/receipts/mp-004-r1/`; R2 evidence under `docs/receipts/mp-004-r2/`.
- **Not delivered in MP-004:** live daemon connection/qualification,
  `submitblock`/submission lifecycle, durable candidate dedup, duplicate RPC
  suppression, unknown-outcome recovery, persistent nonce epochs, deep reorg
  chain reconciliation, production auth/exposure, macOS/Windows qualification,
  physical mining, strict combined peak process memory enforcement,
  CLI/dashboard implementation, packaging. MP-005 has not begun. The
  multi-transaction daemon fixture gate remains **BLOCKED**; the official
  Boost 128-bit daemon path remains **NOT RUN**.

## MP-005 delivered scope (isolated mock qualification)

- Official Swap v3.4.1 `submitblock`/block-hash/header/orphan/depth/coinbase
  unlock/maturity contract audit in `docs/RPC-CONTRACT.md`; no live node
  contacted and no daemon source imported.
- Opaque authoritative candidate admission gate (`candidate_admission`) bound to
  genuine MP-002 receipts, registry authority, job/session/wire/template/nonce8/
  proof/network-target/exact-block-bytes/coinbase-unlock/expected-fixture
  identity; public `CandidateRecord`/legacy mock sink fields cannot authorize
  submission (`docs/CANDIDATE-ADMISSION.md`).
- Canonical block identity `Keccak-256(varint(len(hashing_blob))||hashing_blob)`
  distinct from cycle digest/PoW hash/template/admission identity; historical
  byte-for-byte reconstruction; explicit conflicting-metadata detection.
- Fresh submission eligibility re-evaluated at the actual submission boundary
  against fresh trusted synchronized tip authority, canonical parent/height,
  exact network difficulty and original integrity; same-parent superseded
  candidates preserved on matching parent without ordinary stale-share credit;
  unknown/expired/incompatible/difficulty-mismatch parents fail closed.
- Extended block lifecycle states/transitions including explicit construction/
  eligibility/admission/pending/not-sent states, unknown outcomes, confirmation,
  maturity, reorganization after maturity and canonical restoration
  (`docs/BLOCK-LIFECYCLE.md`).
- Isolated `MockSubmissionTransport` reusing the accepted strict native HTTP/1.1
  client for the exact official `submitblock` request/response contract, with
  bounded request/response/queue limits, exact ID correlation, deadlines,
  generation fencing, worker shutdown, nonblocking miner loop and fair
  submission/reconciliation scheduling; separate from read-side bridge worker
  (`docs/BLOCK-SUBMISSION.md`).
- Process-local no-eviction dedup keyed by canonical block hash; duplicate
  deliveries/repeated events never trigger another attempt; saturation fails
  closed explicitly; durable dedup/receipts/recovery remain MP-006 OPEN.
- Submission outcome integrity (definite not-sent/accepted/rejected/unknown)
  with no blind retry; bounded mock reconciliation by exact hash/height/status
  with absence-only non-retry, contradiction/timeout/chain-change handling;
  deterministic mock chain confirmation/maturity/organization/restoration using
  official Swap coinbase unlock-time semantics (`docs/CHAIN-RECONCILIATION.md`).
- Bounded candidate ledger capacities (candidates/pending/unknown/reconciliation/
  dedup/serialized bytes/evidence) preserving admitted candidates, explicit
  diagnostics and mining pause under saturation; in-memory crash loss explicit.
- Mock-labeled `BlockLifecycleMetrics` (cumulative events vs current state/
  storage gauges), C++/Python mock fault injection and request ledgers,
  preliminary performance observations, full test matrix and receipts under
  `docs/receipts/mp-005/`; prior receipt sets retained.
- **Not delivered in MP-005:** live daemon/mainnet submission, live
  canonical-parent/chain reconciliation, durable candidate dedup/submission
  receipts/restart-safe unknown-outcome recovery/persistent epochs (MP-006),
  strict combined peak memory enforcement, production auth/exposure, Windows,
  physical mining, CLI/dashboard (MP-009), packaging (MP-010), endurance
  (MP-011). All previously open gates remain as recorded in
  `docs/RELEASE-GATES.md`; MP-006 has not begun.

## MP-005-R1 review corrections (isolated mock qualification)

- P1-A structural isolation: dedicated `/mock_submitblock` route (never
  `/json_rpc`), pinned approved historical fixture identity/exact serialized
  bytes at final transport boundary, opaque controller permits; fabricated
  commands/modified bytes/wrong identities/unapproved fixtures rejected;
  ordinary daemon-shaped service receives zero `/json_rpc` submitblock calls.
- P1-B actual-transmission authority: `SubmissionAuthorizationGate` binds
  candidate/attempt/lifetime/parent/height/difficulty/authority-generation/
  deadline/revocation; worker revalidates at dequeue, after connect and before
  first write with deterministic barriers; revoked/expired/shutdown queued
  commands send zero mock requests; started cancellation stays conservative
  unknown; at-most-once attempted semantics preserved.
- P1-C result/evidence authority: full controller/transport/session/candidate/
  attempt/operation binding including late results, idempotent repeated acks,
  expired reconciliation discard, exact HTTP zero/partial/complete/timeout/
  reset/cancel/malformed evidence, documented-only definite rejection and
  duplicate/known reconciliation without retry.
- P1-D coherent reconciliation/maturity: exact hash/height header checks
  including orphan responses, four-stage bounded plan with final fresh status
  consistency check, contradiction/stale-chain discard, observation
  classification, rejected/not-sent continued reconciliation and explicit
  `matured -> confirmed` maturity rollback/re-maturation.
- P1-E saturation/pause: latched storage saturation (including incoming bytes
  exceeding remaining cap while stored bytes below cap), bounded rejected
  candidate evidence/diagnostics, consistent pause across job issuance/reuse,
  template broadcasts, pending pushes and ordinary share-credit eligibility,
  continued reconciliation, no eviction/recovery duplicate submission.
- Refreshed qualification receipts live under `docs/receipts/mp-005-r1/`;
  `docs/receipts/mp-005/` is retained unchanged. All production gates remain
  open/blocked/NOT RUN; MP-006 not begun.

## MP-005-R2 final submission-authority integration correction

- Added owner-side `apply_owner_authority` API linearized with
  `try_begin_transmission` and invoked at actual server authority transitions
  before logging callbacks, sink reclassification, job retirement/template
  publication or next controller tick; revoked/expired/withdrawn/difficulty-
  changed queued permits cannot begin transmission; same-tip freshness
  preserves valid permits; restoration cannot revive old permits; started
  transmission retains conservative unknown semantics; late submission results
  require submission stage 0.
- Added deterministic actual Server+submission-worker integration regression
  plus additional same-tip refresh/difficulty/withdrawal-restoration/started/
  wrong-stage cases; refreshed receipts under `docs/receipts/mp-005-r2/`;
  MP-005/MP-005-R1 receipts preserved unchanged; all production gates and
  operational boundaries unchanged; MP-006 not begun.

## MP-009 operator CLI/monitor deliverable (terminal console slice implemented)

Delivered terminal slice on `console/mp-009`: shared schema-v1 telemetry model (`telemetry.hpp`), optional owner-loop snapshot writer (`--telemetry-snapshot`), `mp-micropool-console` Mocha terminal monitor/panels, read-only JSON behavior, and interactive setup wizard writing strict local JSON config (`--config`). See [docs/CONSOLE.md](docs/CONSOLE.md) and [docs/MP-009-CONSOLE-PREVIEWS.md](docs/MP-009-CONSOLE-PREVIEWS.md). Embedded local web dashboard and minimal HTTP management API remain unimplemented future work.

The operator requires a dedicated **TST MicroPool CLI** consistent with TST
Miner's Catppuccin Mocha interface. This is recorded as an MP-009 deliverable;
MP-003-R1 implements none of it, and MP-003-R1 preserves the architectural
compatibility needed for it.

Planned architecture:

- Independent headless pool engine (the pool must run unattended without any
  mandatory GUI or terminal dependency).
- Optional interactive terminal dashboard.
- Local management CLI over a separate management interface distinct from the
  mining protocol interface.
- First-run setup wizard.
- Read-only live worker and pool statistics.
- Machine-readable JSON output.
- Monitor exit must not terminate the running pool.
- Terminal and optional graphical dashboard eventually share one authoritative
  telemetry model.
- Telemetry must distinguish miner-reported graphrate, estimated graphrate and
  actual verified share statistics (verified share accounting remains
  authoritative).

Potential commands: `tst-micropool start`, `status`, `workers`, `blocks`,
`monitor`, `doctor`, `--version`.

Potential interactive panels: Pool overview, Worker statistics, Node
synchronization, Network difficulty, Job distribution, Share outcomes, Block
lifecycle, Resource usage, Diagnostics, Help.

No CLI/dashboard/management API is implemented during MP-003 or MP-003-R1.

## Proposed future targets (not established results)

- Idle CPU below 1% of one logical CPU.
- Idle RSS below 32 MiB.
- Job distribution overhead below 5 ms p99, excluding daemon RPC.
- Share verification below 5 ms p99 on the target reference machine.
- No measurable miner throughput regression.
- Seven-day endurance qualification.

These remain proposed MP-007/MP-011 targets. MP-003 records only inexpensive isolated development observations (idle CPU/RSS, connection-cycle RSS, wire/pure verification latency, mock publication-to-job-queue latency, queue high-water marks) in `docs/PERFORMANCE.md` and `docs/receipts/mp-003/`; they are not MP-007 performance qualification or endurance evidence.

## Standing constraints

- No live infrastructure interference during development.
- No mainnet block candidates without explicit supervision.
- No GPU workloads or leases; CPU-only development until a later approved milestone.
- No developer fees, wallet private-key custody, payout engine, Electron runtime, mandatory GPU runtime, external database or cloud dependency.
- GPL-3.0-or-later, with file-level dependency admission and retained notices.
- Carried-forward release gates are explicit in [`docs/RELEASE-GATES.md`](docs/RELEASE-GATES.md); MP-002 prioritizes exact full-template/header construction and independent official Swap oracle qualification.
