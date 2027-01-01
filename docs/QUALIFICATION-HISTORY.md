<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# Qualification history

The dated record behind [Release gates](RELEASE-GATES.md): every gate update, oldest first, kept as written.
Each section says what a milestone added and which gates it moved, and some name the scope they were written in (mock, isolated or process-crash).
Where an older section says something has not started, a later section supersedes it. Start with the [release gates summary](RELEASE-GATES.md) for the current position.

Qualification receipts are in a private archive and are not published in this repository; each release's provenance ZIP carries the build receipt, manifest and verification reports.
Milestone labels such as `MP-006` are internal names for development increments.

## Explicitly preserved outstanding production gates (MP-006)

- Real multi-transaction daemon fixtures: **BLOCKED** (no retained actual
  multi-tx daemon template fixtures/evidence; synthetic extra-hash tests only).
- Official Boost 128-bit daemon path: **NOT RUN**.
- Live daemon integration: **NOT RUN**.
- Authoritative live canonical-parent validation: **OPEN**.
- Live block submission qualification: **OPEN**.
- Deep reorganization reconciliation: **OPEN**.
- Production authentication and network exposure policy: **OPEN**.
- Native Windows qualification: **NOT RUN**.
- Physical mining qualification: **NOT RUN**.
- Physical power-loss qualification: **NOT RUN** (process-crash scope only).

## MP-006-R2 corrections (mock/process-crash scope; independent audit pending)

- **Immutable template persistence and independent recovery validation: CLOSED
  for process-crash/mock scope** — content-addressed normalized templates;
  strict untrusted-row decoding and independent consensus-primitive validation
  of template/block/hash/PoW/cycle/C29s/nonce8/search-nonce/target/coinbase/
  lifecycle/relations before restoration; fail closed with diagnostics; no
  fabricated receipts/registry authority.
- **Persistent nonce initialization: CLOSED for process-crash/mock scope** —
  atomic schema+epoch0; explicit open modes; missing/corrupt/overflow committed
  state fails closed; exact ranges/types validated; arbitrary rollback/clone/
  deletion limitation retained.
- **Durable intention uniqueness: CLOSED for process-crash/mock scope** —
  unique canonical candidate identity + unique canonical intention identity +
  generation uniqueness; alternate sequence/generation/lifetime/restart bypass
  rejected; unresolved intentions non-retransmittable; records preserved.
- **Fresh post-commit authorization: CLOSED for process-crash/mock scope** —
  durable intention carries metadata only; fresh owner authority/time/storage
  health/candidate revalidation before one-shot permit/command; MP-005-R2
  revocation preserved; zero commands when fresh authority absent.
- **Transport lifetime after recovery: CLOSED for process-crash/mock scope** —
  actual server transport lifetime preserved, fresh controller lifetime,
  old-process ack/permits rejected; positive real-transport/full-server restart
  tests prove new submission and recovered reconciliation with actual responses.
- **Durable saturation and failure propagation: CLOSED for process-crash/mock
  scope** — durable `safety_state` latch/reconstruction; worker critical handler
  immediately revokes gate; owner/completion health checks; storage failure
  pre-write zero requests; permission/error and SQLite capacity failure fail
  closed; never volatile-only fallback.
- **Atomic lifecycle evidence: CLOSED for process-crash/mock scope** — outcome/
  attempt+lifecycle and chain evidence+lifecycle single transactions; crash
  before/after outcome and after chain-evidence coherent; no invented evidence.
- **Expanded crash/failure qualification: CLOSED for process-crash/mock scope** —
  16 preserved R1 scenarios + 12 expanded groups, 361 harness checks; actual
  partial HTTP close/reset classified separately from pre-write hook; six
  configurations 35/35, 6,681 emitted checks, zero sanitizer findings;
  unmodified TST Miner CPU protocol component interop PASS.
- **Still OPEN/NOT RUN:** physical power-loss/device failure, live daemon/
  mainnet/live submission/live deep reorg, real multi-tx fixtures, official
  Boost 128-bit path, Windows, production listener/auth/exposure, strict
  combined peak memory, physical mining and MP-007 performance optimization.
  Mandatory independent Claude audit remains pre-merge gate; no self-merge.

## Gates closed by MP-006 / corrected by MP-006-R1 (mock/process-crash scope)

- **Durable candidate deduplication: CLOSED for process-crash scope** — SQLite
  UNIQUE constraint on `canonical_block_hash`; immutable recovery data restores
  dedup identities across restart; unresolved intentions recover to
  conservative unknown-outcome; no blind retransmission (qualified in
  `mp-mp006-r1` and real crash harness).
- **Unknown submission outcome recovery: CLOSED for process-crash scope** —
  durable submission intentions and attempts; recovery reconstructs controller
  state, creates fresh lifetime/gate, does not restore stale permits or
  fabricate templates. Qualified by unit regression and 16-scenario crash LEDGER.
- **Persistent nonce epochs and restart safety: CLOSED for process-crash scope** —
  transactional epoch reservation (prev+1; rollback before commit; fail closed
  on overflow); real subprocess restart epochs observed 0→1.
- **Persistent submission receipts: CLOSED for process-crash scope** —
  submission_intentions (unique per candidate/generation) and
  submission_attempts durable transactions.
- **Durable reconciliation evidence: CLOSED for process-crash scope** —
  chain_evidence durable transactions; interrupted reconciliation qualified.
- **Crash-safe candidate ledger: CLOSED for process-crash scope** — candidate
  admission requires successful durable completion before eligibility; failed
  admission rejects candidate.
- **Process ownership enforcement: CLOSED for process-crash scope** —
  SQLite `locking_mode=EXCLUSIVE` enforced at initialization; concurrent second
  process rejected (rc=2, database is locked), demonstrated by separate process
  test and crash scenario. No separate advisory lock was required; SQLite
  lifetime exclusive mode is held for the connection lifetime.
- **Storage failure handling: MP-006-R2 closes real permission error, bounded SQLite capacity exhaustion (startup+runtime), worker-thread propagation and pre-write boundary revocation; physical disk-device failure remains NOT RUN** — injected critical
  persistence failure revokes queued permits, blocks new authorization,
  pauses mining/retires work, preserves committed rows, emits diagnostics;
  zero submission requests verified. Physical disk-full/device-failure and
  real permission/corruption qualification remains NOT RUN.
- **Checkpoint/shutdown: PASSIVE WAL checkpoint and joined worker shutdown
  qualified in Debug; physical power-loss remains NOT RUN.**

7. **Exact full-template/header construction and official oracle — OFFLINE
   QUALIFIED FOR VERSION-11 MINER-TX-ONLY; GENERAL MULTI-TX FIXTURE GATE
   BLOCKED; OFFICIAL BOOST 128-BIT PATH NOT RUN; LIVE DAEMON NOT RUN.** Three
   retained mainnet miner-transaction-only blocks reconstruct byte-for-byte;
   multi-transaction daemon fixture qualification remains BLOCKED. Official
   Boost-based full 128-bit daemon difficulty path remains **NOT RUN** (official
   64-bit excerpt + Python exact-integer differential; independence limits
   documented). No live submission path is enabled.

8. **Native Windows qualification — NOT RUN.** MP-003 adds a guarded
   Winsock/WSAPoll branch for future portability, but Linux POSIX builds/tests are
   the only qualified platform; MSVC/Windows and its socket branch are unverified.
   MP-007B tracks the Windows work as W-1 (native MSVC build), W-2 (socket-pair
   owner-wake behavior/CTest) and W-3 (full qualification receipt) in
   `docs/receipts/mp-007b-p1a/WINDOWS-QUALIFICATION.md`; all are NOT RUN/BLOCKED.

9. **Bounded stale verification work and bounded outstanding receipt ownership —
   BOUNDED SYNCHRONOUS SERVER ADMISSION IMPLEMENTED/QUALIFIED IN MP-003 AND
   RETAINED IN MP-003-R1; LIVE ASYNC/DAEMON OPERATION REMAINS OPEN (MP-004+).** The server enforces
   per-connection and global monotonic verification admission windows (including
   stale and duplicate admission attempts), a per-iteration verification budget
   with deferred/backpressure for excess submit frames, and a configured
   outstanding receipt cap; synchronous receipts are scoped to one request and
   destroyed immediately. Protocol handlers settle only through authoritative
   receipts. No async worker threads were introduced, so TSan is not applicable
   to production server code. Future async designs must keep registry/allocator
   state owner-bound and bound queued/in-flight work/receipt ownership.

10. **Global candidate identity deduplication across sessions and jobs — OPEN
    (MP-004/MP-005/MP-006).** MP-003 implements bounded **in-process mock sink**
    deduplication keyed by canonical block hash + PoW hash and preserves
    authoritative candidate identities; durable/global cross-session/cross-job
    deduplication and restart recovery remain open.

11. **Canonical-parent validation for stale candidates — OPEN (MP-004/MP-005).**
    Stale candidates carry `requires_canonical_chain_check=true`; authoritative
    template/current-chain validation before any submission decision remains
    unimplemented.

12. **Duplicate RPC submission suppression — OPEN (MP-005).** Exactly-once/
    at-most-once daemon submission policy keyed by authoritative candidate
    identity plus idempotent duplicate handling remains unimplemented; MP-003 has
    no daemon RPC path at all.

13. **Unknown submission outcome recovery and persistent receipts — OPEN
    (MP-005/MP-006).** Timeout/connection loss/missing acknowledgment, chain
    reconciliation and persistent block submission receipts remain open; MP-003
    never calls `submitblock`.

14. **Immutable-template validation performance — VALIDATION-ONCE ADMISSION AND
    SHARED SEALED SNAPSHOT IMPLEMENTED IN MP-003/R1; PERFORMANCE QUALIFICATION
    OPEN (MP-007).** `TemplateSnapshot` computes a sealed immutable validation result
    once at freeze/admission; `JobRegistry::issue` shares that sealed snapshot
    across workers/jobs without reparsing the full template, without weakening
    validation or allowing caller-built unvalidated templates. Adversarial
    tampered-spec/full-template regressions pass. MP-007 comparative latency/
    resource qualification remains separate.

15. **Aggregate retained-template memory budget — OPEN (MP-004 through MP-007).**
    Bounded `max_retained_templates` is only the server retention deque; retired
    jobs in bounded history and retained authoritative receipts can keep older
    immutable template snapshots alive. A strict aggregate retained-template
    memory budget across live jobs, retired-job history, receipts and caches
    must be defined/measured; MP-003-R1 does not prematurely redesign it.

16. **Per-turn read/write fairness bounds — OPEN (MP-007/MP-011).**
    Per-iteration request and verification budgets bound loop work, but explicit
    byte/frame read/write fairness bounds across many simultaneous/backpressured
    clients under saturation require qualification.

17. **Global verification admission fairness under multi-worker flooding —
    OPEN (MP-004/MP-007).** Per-connection and global verification windows bound
    total work; fairness of shared global-window distribution across multiple
    competing workers/turns remains to be evaluated and qualified.

18. **Mock candidate sink capacity/loss policy must not become production
    policy — OPEN (MP-004 through MP-007).** Bounded mock sink capacity
    rejection plus explicit metric/warning is acceptable for the isolated mock
    sink only. Independently verified production block candidates require a
    durable, explicit admission/retry/receipt policy and must not be silently
    lost at a bounded capacity.

19. **Mock publication-to-client latency dominated by idle poll interval —
    OPEN (MP-007).** Current client push latency observation (~20 ms p50) is
    dominated by the <=20 ms idle poll wakeup, not server admission/queueing.
    Wakeup/latency design and production timing remain MP-007 qualification
    items; no premature optimization was added in MP-003-R1.

20. **MP-009 operator CLI/monitor deliverable — TERMINAL SLICE IMPLEMENTED
    (draft review).** `mp-micropool-console` Catppuccin Mocha terminal monitor
    (H/S/B/N/P/? panels, quiet-by-default accepted/job toggles, 40/60/80/100
    width, ASCII/NO_COLOR/redirected JSON), shared schema-v1 telemetry model,
    local read-only server snapshot writer, interactive setup wizard and strict
    `--config`, with unit and short executable smoke coverage. Monitor quit
    never stops the headless pool. Embedded local web dashboard and minimal
    HTTP management API remain unimplemented; no production qualification
    claim. See [CONSOLE.md](CONSOLE.md).

## Standing boundaries (as first recorded, before the node bridge existed)

- No public service, production port binding, LAN/internet listener, live node
  activity, mainnet submission or production cutover until separately authorized
  and qualified.
- No wallet private keys, payout engine, developer fees or cloud dependency.
- No live infrastructure interference, GPU workload/lease, miner/coordinator
  modification or interruption during development.
- MP-004+ remains not started; MP-003 has no live daemon bridge, persistent
  storage, Observatory/dashboard, packaging or performance/endurance
  qualification.


## Explicitly preserved outstanding production gates (MP-004)

MP-004 adds isolated loopback mock-RPC read-side qualification only. The
following production gates remain open/NOT RUN/BLOCKED:

- Real multi-transaction daemon fixtures: **BLOCKED** (no retained actual
  multi-tx daemon template fixtures/evidence were found in authorized local
  research artifacts; synthetic extra-hash tests are not this gate; precise
  read-only acquisition procedure recorded in `PROVENANCE.md`).
- Official Boost 128-bit daemon qualification: **NOT RUN**.
- Actual live daemon interoperability: **NOT RUN** (no live Swap node
  contacted; only loopback mock HTTP JSON-RPC).
- Live canonical-parent validation: **OPEN** (deterministic mock parent/header
  checks only; live chain ancestry/deep reorg reconciliation remains open).
- Durable candidate deduplication: **OPEN** (only bounded in-process mock sink
  dedup).
- Duplicate RPC submission suppression: **OPEN** (no submitblock path).
- Unknown submission outcome recovery: **OPEN**.
- Persistent nonce epochs and restart safety: **OPEN**.
- Deep reorganization reconciliation: **OPEN** (MP-005/MP-006).
- Production authentication and network exposure policy: **OPEN**.
- Native Windows qualification: **NOT RUN** (guarded branch compiles only;
  not executed; mock bridge platform branch not Windows-qualified).
- Physical mining qualification: **NOT RUN**.
- Strict combined peak process memory enforcement across retained template
  snapshots and all bridge/worker/event/candidate transient classes: **OPEN**
  (MP-004-R1 scopes the retained snapshot budget explicitly and bounds/reports
  transient classes separately; no strict combined peak bound is claimed).

Additional MP-004 scope boundaries preserved: no enabled `submitblock`, no
live node connection, no production listener/production port binding, no
mainnet submission, no GPU workload/lease, no miner/coordinator modifications,
no public release and no self-merge.

## MP-004 gate status update (isolated mock read-side only)

| Gate | MP-004 status |
|---|---|
| 1. Persistent restart-safe epochs/identity | Still **OPEN** (MP-006); MP-004 bridge session/generation counters are process-local and add request fencing, not restart persistence |
| 2. Monotonic expiration and global template invalidation on tip change | **MP-004/MP-004-R1/MP-004-R2 mock/read-side extension qualified:** explicit monotonic freshness/outage/invalid-template policies; R1 adds independent authoritative tip-authority lease tied to fresh trusted status, hard work deadlines carried to and enforced on the owner loop (poll wakeup/event drain/dispatch/issuance/submission/candidate/pre-write), priority/coalesced control-event handoff, status-fresh check on delayed ancestry headers, fail-closed conflicting template evidence, authoritative tip-change global invalidation even when replacement template unavailable, automatic subscribed-worker recovery without polling; R2 binds every work lease to exact immutable template identity/content digest so rejected/superseded/status-only mismatched evidence cannot extend or resurrect another template's work. All MP-003-R1 deadlines preserved. **Live chain reconciliation remains OPEN** (MP-005/MP-006) |
| 3. Same-parent superseded network-target candidates | **MP-004/MP-004-R1 mock/read-side classification added:** `current_parent_eligible` / `same_parent_superseded` / `incompatible_parent` / `unknown_parent` + verified/constructed/mock-admitted stages preserve original immutable template; R1 forces unknown-parent canonical-chain checks and reclassifies retained candidates fail-closed on authority withdrawal/expiry/tip change while retaining original templates; live canonical-parent reconciliation remains **OPEN** (MP-005) |
| 4. Share difficulty <= network difficulty; independent targets | **Implemented/qualified offline and isolated wire/mock-RPC:** exact wide triplet parsing/consistency/zero/overflow boundaries (`2^53`, `2^64`, `2^128-1`), exact 128-bit UInt128, bridge network difficulty reaches existing clamp and independent share/network evaluation. Live daemon/miner qualification **OPEN** |
| 5. Authoritative block identity and deep reorg reconciliation | Distinct block identities/mock sink dedup retained; **deep reorg/maturation/durable reconciliation still OPEN** (MP-005/MP-006) |
| 6. Legacy interoperability qualification | Isolated headless TCP/loopback, captured fixture and unmodified CPU-only TST Miner protocol test-component interop re-run PASS against MP-004 release mock-RPC server; live production interoperability **OPEN** |
| 7. Exact full-template/header construction and official oracle | Retained v11 miner-tx-only fixtures still reconstruct byte-for-byte; official oracle/Python differential PASS; **MP-008B: real-daemon multi-transaction fixtures retained (0-3 RingCT pool transactions, official-oracle tree root/hashing blob agree) and real 128-bit difficulty serialization captured (daemon uses `boost::multiprecision::uint128_t`); live daemon run read-side only.** Open: genuine wide-target block solve, large/mixed-weight pools |
| 8. Native Windows qualification | **NOT RUN**; MP-004 does not claim Windows bridge qualification |
| 9. Bounded stale/verification work and outstanding receipts | Server admission bounds retained; daemon RPC has single-flight bounded worker/queues/deadlines; R1 adds owner-loop enforcement of absolute tip-authority/work deadlines and non-lossy control-event queue priority; outstanding receipts remain synchronous/bounded. No production async daemon operation; live daemon **OPEN** |
| 10. Global candidate identity deduplication | Still **OPEN** for durable/global; only bounded in-process `MockCandidateSink` dedup + explicit parent-eligibility records |
| 11. Canonical-parent validation for stale candidates | **MP-004/MP-004-R1 mock/read-side eligibility implemented/qualified:** unknown-parent always requires canonical-chain check; retained candidates reclassified and canonical-check-gated on authority withdrawal/expiry/tip change; live authoritative canonical-parent validation **OPEN** |
| 12. Duplicate RPC submission suppression | **OPEN** (no submitblock path in MP-004) |
| 13. Unknown submission outcome recovery / persistent receipts | **OPEN** (MP-005/MP-006) |
| 14. Immutable-template validation performance | Sealed validation-once snapshot reused; bridge worker validates once and shares snapshot across workers/jobs; adversarial parser/admission tests pass; comparative MP-007 performance qualification **OPEN** |
| 15. Aggregate retained-template memory budget | **MP-004 retained budget implemented/enforced; MP-004-R1 scoped Option B and isolated-qualified:** explicit `max_aggregate_template_bytes` accounts unique retained immutable snapshot bytes across current template, retained cache, live/retired jobs and candidate-record original-template references; cache/retired-history trim only; fail-closed rejection preserves active jobs/replay/candidate integrity. Bridge worker transients (`max_rpc_response_bytes`, `max_json_arena_bytes`, conservative `worker_transient_bound_bytes`), pending events (`max_pending_events`/`max_pending_template_bytes`, capacity 4 result queue) and `candidate_record_bytes` are separately bounded/reported. **Strict combined peak process memory enforcement is OPEN for production**; production sizing/multi-tx/endurance remains later qualification |
| 16. Per-turn read/write fairness bounds | Still **OPEN** (MP-007/MP-011); existing bounds retained |
| 17. Global verification admission fairness | Still **OPEN** (MP-007); MP-004 does not change server verification windows |
| 18. Mock candidate sink capacity policy not production policy | **OPEN** for production; MP-004 mock sink preserves explicit capacity rejection metrics/warning and adds no silent production candidate loss path (no submission) |
| 19. Mock publication-to-client latency dominated by idle poll interval | Still **OPEN** (MP-007); MP-004 preliminary observations show bridge poll + 20 ms server idle wake contributions, no premature optimization |
| 20. MP-009 operator CLI/monitor deliverable | **TERMINAL SLICE IMPLEMENTED (draft PR)**; Mocha console/monitor + wizard + shared read-only snapshot model; embedded web dashboard/management API remain future work; no production qualification claim |

MP-004 qualification evidence is stored under `docs/receipts/mp-004/`; R1
authority/deadline/event-queue/memory-scope revision evidence is stored under
`docs/receipts/mp-004-r1/`; R2 exact template-to-work-lease binding evidence is
stored under `docs/receipts/mp-004-r2/`. Previous receipts under
`docs/receipts/mp-001/`, `mp-002/`, `mp-002-r0/`, `mp-002-r1/`, `mp-003/` and
`mp-003-r1/` are retained unchanged.

## MP-004-R1 review-closure gate update (isolated mock read-side only)

Supervisor review of PR #7 required independent authoritative tip freshness,
owner-loop authoritative deadline resistance to poll starvation/queued events,
and honest aggregate-memory budget scoping. MP-004-R1 addresses these without
changing RPC contracts, dependencies, protocol semantics or the no-live-daemon/
no-submitblock boundary:

- **P1-A tip authority:** separate `tip_authorized` lease tied to fresh trusted
  synchronized status, independent of template availability; strict `<`
  freshness; independent `tip_withdrawn`/`authority_state` events; delayed
  ancestry header success rejected when status is stale; conflicting validated
  template fails closed immediately; status transport/timeout no longer
  immediately destroys authority; unknown-parent candidates always canonical-
  check-required.
- **P1-B owner-loop deadlines and event priority:** events carry absolute
  `tip_authority_deadline_ms` and `work_deadline_ms`; server enforces them at
  wakeup/event drain/dispatch/issuance/submission/candidate/pre-write; source
  advances time-based deadlines every poll even with queued events;
  `BridgeEventQueue` coalesces priority authority/control events and supersedes
  obsolete queued template events without dropping control transitions under
  work-queue pressure.
- **P2 memory budget scope (Option B):** retained immutable snapshot budget
  accounting explicitly excludes bridge/worker transient storage, which is
  bounded/reported in separate resource classes; `candidate_record_bytes`
  metrics added. Strict combined peak memory enforcement remains OPEN for
  production and is not claimed by isolated qualification.

All previously preserved production gates and scope boundaries remain
unchanged (live daemon, official Boost 128-bit daemon, real multi-transaction
fixtures, live canonical-parent, durable dedup, duplicate RPC suppression,
unknown-outcome recovery, persistent nonce epochs, deep reorg, production
auth/exposure, native Windows, physical mining, strict combined peak memory).


## MP-004-R2 exact template work-lease binding gate update (isolated mock read-side only)

Final narrow P1 correction accepted scope: bind every authoritative work lease
to the exact immutable template content it authorizes without redesigning the
bridge.

- `TemplateSnapshot` computes an exact `content_digest()` over every immutable
  field compared by `same_content()` (template ID, metadata, pre-PoW prefix and
  full parsed template bytes). Events carry
  `TemplateLeaseIdentity{template_id, content_digest}` alongside
  `work_deadline_ms`; `BridgeEventQueue` coalescing preserves the pair.
- Worker-side validation establishes template validity only; it does not grant
  an authoritative server work lease. Owner-side admission/refresh requires the
  publication deadline and lease identity to match the publication snapshot
  exactly or fails closed (`authoritative_work_lease_template_mismatch`).
- Status-only/authority/control events update a work deadline only when the
  owner has an admitted current template with matching exact identity and the
  existing work is not already expired. Mismatched identity preserves the
  original valid deadline and increments `work_lease_identity_mismatches`;
  no-current-template and already-expired updates are ignored/logged. A
  rejected template (e.g. retained memory budget), superseded/dropped
  publication or later status refresh therefore cannot extend or resurrect
  older admitted work. Identical independently revalidated templates may
  refresh their own matching lease.
- Deterministic regressions cover the combined bridge/server lifecycle
  (A admitted and proof associated; B same-parent different content rejected by
  retained budget; fresh status events cannot extend A; proof stale at A's
  original hard deadline; no reissue; stale network candidate preserved;
  eligible replacement admitted; subscribed worker automatic recovery), plus
  matching status-only refresh, mismatch non-extension, same-template refresh,
  expired-work non-resurrection and queue supersession identity preservation.
- Option B retained-memory scope and all prior gates/limitations remain
  unchanged. Strict combined peak memory enforcement remains **OPEN** for
  production. No RPC/schema/config flag, dependency, live-daemon, submitblock
  or miner/coordinator change is introduced.


## MP-005 gate status update (isolated mock submission/reconciliation only)

MP-005 adds isolated loopback mock block submission, authoritative candidate
admission, duplicate suppression, unknown-outcome reconciliation and
deterministic mock chain confirmation/maturity/reorganization. It does **not**
contact a live daemon, submit mainnet blocks, expose a production listener or
claim durable restart safety. Previously recorded gates remain:

- Real multi-transaction daemon fixtures: **BLOCKED**.
- Official Boost 128-bit daemon path: **NOT RUN**.
- Actual live daemon interoperability: **NOT RUN**.
- Live canonical-parent validation: **OPEN** (fresh eligibility is qualified
  against isolated mock daemon status/headers only).
- Durable candidate deduplication: **OPEN** (MP-005 dedup is process-local,
  no-eviction/ fail-closed at capacity; restart recovery remains MP-006).
- Persistent submission receipts: **OPEN** (attempt/reconciliation evidence is
  in-memory and lost on crash; MP-006).
- Restart-safe unknown-outcome recovery: **OPEN** (MP-006).
- Persistent nonce epochs: **OPEN** (MP-006).
- Strict combined peak memory enforcement: **OPEN** (candidate serialized
  bytes/dedup/evidence are bounded; retained template snapshots remain in the
  aggregate budget; strict combined peak across all classes is not claimed).
- Live deep reorganization qualification: **OPEN** (deterministic mock chain
  same/lower/deep reorg, orphan restoration, matured reorg and competing block
  evidence are qualified in isolation).
- Production authentication and network exposure: **OPEN**.
- Native Windows: **NOT RUN**.
- Physical mining: **NOT RUN**.

### MP-005 mock-qualified gates

| Gate | MP-005 status (isolated mock only) |
|---|---|
| Canonical block identity | Exact `Keccak-256(varint(len(hashing_blob))||hashing_blob)` retained distinct from cycle digest/PoW hash/template identity; fixture byte-for-byte and node-reported hash match qualified |
| Authoritative candidate admission | Opaque receipt-driven gate re-verifies registry/session/job/wire/nonce8/proof/network-target/template/exact-block-bytes/unlock rule; fabricated `CandidateRecord`/legacy mock sink cannot authorize submission |
| Fresh submission eligibility | Re-evaluated at actual submission boundary against fresh trusted tip authority, parent/height, exact network difficulty and original integrity; tip change/parent mismatch/expiry/difficulty mismatch fail closed; same-parent superseded candidate preserved on matching parent without ordinary share credit |
| Duplicate submission suppression | Process-local no-eviction canonical-hash ledger; repeated admission/stale replay/repeated events/duplicate responses never trigger second attempt; saturation fails closed explicit; durable dedup still MP-006 OPEN |
| Submission outcome integrity | Definite not-sent / accepted / rejected / unknown separated; transport classification covers lost ack, timeout after send, reset/truncate/wrong id/malformed HTTP/JSON/shutdown; ambiguous failure never classified rejection |
| Unknown-outcome reconciliation | Bounded exact-hash/height/status reconciliation; absence does not authorize retry; timeout/contradiction/chain change inconclusive; alternative chain/canonical inclusion/restoration handled; at-most-once attempted semantics only (not exactly-once) |
| Confirmation/maturity | Deterministic mock chain canonical inclusion/confirmation growth/maturity using official Swap coinbase unlock-time rule (not hardcoded confirmation count); daemon acceptance never increments confirmed/matured |
| Reorganization/orphan | Same-height/lower-height/deep reorg, orphaned restoration, competing canonical block, matured-block reorganization qualified in mock unit/e2e; live deep reorg OPEN |
| Bounded candidate storage/saturation | Explicit bounds for candidates/pending/unknown/reconciliation/dedup/serialized blocks/evidence; existing candidates preserved, diagnostics emitted, unsafe new submissions prevented, mining paused when saturated; process crash loss explicit for MP-006 |
| Owner-loop/worker integrity | Single-owner state/registry settlement preserved; isolated bounded submission/reconciliation worker plus independent MP-004 bridge worker; owner deadlines/generation fencing/nonblocking miner loop/safe shutdown; TSan-qualified |
| Operator metrics | `BlockLifecycleMetrics` cumulative event counters vs current block-state/storage gauges, labeled mock; future MP-008/MP-009 consumption without CLI coupling; not mined-mainnet reporting |
| Mock fault injection | C++ and Python isolated mock daemon support success/rejection/duplicate/lost ack/partial request/reset/delay/timeout/wrong ID/malformed HTTP/JSON/alt chain/canonical inclusion/disappearance/reorg/maturity/repeated reconciliation with deterministic request ledgers |
| Performance observations | Preliminary isolated development measurements recorded in `PERFORMANCE.md` and `docs/receipts/mp-005/`; separate from MP-007 production targets; no endurance/GPU qualification |

Mock behavior is distinct from durable or live production guarantees. MP-006
has not begun, and no previously open production gate is silently closed.


## MP-005-R1 gate status update (isolated mock authority/reconciliation corrections)

Supervisor review of PR #9 required structural mock-only submission isolation,
transmission-time authority, result authority/HTTP evidence, coherent chain
reconciliation/maturity rollback, and latched saturation/mining pause. R1
corrects these within the same isolated mock/fixture boundary:

- Write-capable `submitblock` never targets `/json_rpc`; it uses the dedicated
  mock-exclusive `/mock_submitblock` route, pinned approved historical fixture
  identities/bytes and an opaque controller permit; ordinary daemon-shaped
  services receive zero `/json_rpc` submitblock calls. Fabricated commands,
  modified bytes, wrong fixture identities and unapproved fixtures rejected.
- Per-command authorization gate binds candidate/attempt/lifetime/parent/height/
  difficulty/authority-generation/deadline and is revalidated at dequeue, after
  connect and immediately before first write; revoked/expired/shutdown queued
  commands produce zero mock requests. Result handling binds full identity and
  is idempotent; expired reconciliation responses discarded; HTTP partial
  transmission evidence preserved; only documented unambiguous rejection codes/
  statuses establish definite rejection, duplicate/already-known/unknown errors/
  unexpected statuses are reconciled as unknown without retry.
- Coherent four-stage bounded reconciliation plan with exact hash/height checks
  (including orphan responses), final fresh status consistency fence,
  contradiction/stale discard, observation classification and continued
  reconciliation for rejected/not-sent candidates. Explicit `matured ->
  confirmed` maturity rollback when canonical chain height falls below official
  coinbase unlock height, with gauges/evidence/re-maturation.
- Latched candidate-storage saturation policy with bounded rejected-candidate
  evidence/diagnostics; mining pause enforced for new/reused jobs, template
  broadcasts, pending pushes and ordinary share-credit eligibility while
  reconciliation continues; no eviction of admitted candidates/identities.

All previously listed production gates remain unchanged and OPEN/BLOCKED/NOT
RUN: multi-transaction daemon fixtures **BLOCKED**; official Boost 128-bit path
**NOT RUN**; live daemon interoperability **NOT RUN**; live canonical-parent,
durable candidate dedup, persistent submission receipts, restart-safe unknown-
outcome recovery, persistent nonce epochs, strict combined peak memory, live
deep reorganization, production authentication/exposure **OPEN**; native
Windows and physical mining **NOT RUN**. MP-006 has not begun. Mock
qualification is not production qualification.


## MP-005-R2 final submission-authority integration correction

- Owner-side authority update/revocation API is invoked at actual server
  authority transitions before callbacks/expensive event processing and
  linearized against the pre-write transition; material parent/height/
  difficulty changes, withdrawal/expiry and shutdown revoke queued permits
  immediately, same-tip freshness preserves valid permits, restored authority
  cannot revive old permits, and started transmission stays conservative
  unknown. Late submission results require the correct submission stage.
- Actual Server + isolated submission worker integration regression holds the
  worker at pre-write, delivers an incompatible tip to the server, holds owner
  inside authority-update event processing before the next controller tick,
  releases the worker, and confirms zero mock submission requests/candidates
  attempts=1/not_sent and no retry. Additional deterministic cases cover
  same-tip refresh, difficulty change, withdrawal+restoration, started
  transmission and wrong-stage late acknowledgment.
- Refreshed receipts under `docs/receipts/mp-005-r2/`; MP-005 and MP-005-R1
  receipts unchanged. All production gates remain exactly as previously
  recorded (multi-tx fixtures BLOCKED; Boost 128-bit/live daemon/Windows/
  physical mining NOT RUN; live canonical-parent, durable dedup, persistent
  receipts/restart-safe recovery, persistent nonces, strict combined peak
  memory, live deep reorg, production auth/exposure OPEN). MP-006 not begun.


## MP-007A baseline gate evidence (measurement only; no gate closed)

MP-007A (`docs/receipts/mp-007a/`, base `4c5c7a2`) adds receipt-backed
measurements to these open gates. It changes no production source, and no
gate is closed by measurement alone.

- **14 (template validation performance):** still OPEN. Template admission
  averages 58–97 µs on the fixture. Publication cost grows with retired
  history (accounting recompute).
- **15 (aggregate retained-template memory):** still OPEN.
  - Measured: retention is bounded by retired-job history (258 snapshots
    with one session), at 1,556 B/snapshot for the 266 B fixture.
  - Trimming under budget pressure was exercised (no rejection): up to
    2.99 ms per publication.
  - Real multi-tx sizes remain BLOCKED.
- **16 (per-turn read/write fairness):** still OPEN, now with evidence. A
  rate-limited 48-connection flood saturates the owner. An honest client's
  p99 rises to 36.9 ms.
- **17 (global verification fairness):** still OPEN, with a reproducible
  defect signature. One connection receives exactly 2.00× the share of
  others under contention (Jain 0.893 at 4 connections). Throughput falls
  7.8× from 1 to 48 connections from deferred re-parsing.
- **19 (publication latency dominated by idle poll):** still OPEN,
  quantified. Push p50 ~9 ms / max ~17–19 ms vs 0.15–0.35 ms of server
  work.
- **Audit O4-1:** confirmed. Admission p50 2.58 ms → 70.6 ms at the
  default 1,000,000-tombstone cap. A unique `admission_sequence` index
  gives 5 µs lookups (schema v5 proposal P1-D, audit required).


## MP-007 final integrated qualification evidence (`4c5c7a2` -> PR #24 `a969a2e`)

Final integrated CPU-only qualification using the established MP-007A/B
harness: `docs/receipts/mp-007-final/MP-007-FINAL-QUALIFICATION.md` with raw
paired JSON in `docs/receipts/mp-007-final/results/`. No production source is
changed by this evidence PR and no production gate is closed by measurement
alone; supervisor review is required. Two alternating A/B pairs per section
were used on a single quiet qualification host (i5-8250U, ext4 SSD, 266 B miner-tx-only fixture).

| Gate | Final integrated evidence | Status |
|---|---|---|
| 14. Immutable-template validation performance | Template admission average 83.0-105.8 us (A) -> 21.2-29.2 us (B); sealed snapshot cached frame data included in retained bytes; JSON encoding -66% micro. Multi-tx sizes still BLOCKED. | **Measured / improved; production closure remains supervisor decision** |
| 15. Aggregate retained-template memory | 258/21 publication-to-queue ratio 2.15-2.37x -> 0.96-0.99x; forced-trim max 2.83 ms -> <=83 us; snapshot 1,556 -> 1,802 B (+15.8%), fewer snapshots under tight budgets (55 vs 64 at 100 KB; 11 vs 12 at 20 KB), zero budget rejections. Multi-tx BLOCKED; strict combined peak memory OPEN. | **Improved / OPEN** |
| 16. Per-turn read/write fairness | Shipped-window 48-flooder honest probe p99 39-57 ms -> 3.0-3.5 ms; owner CPU ~98-100% -> 8%; limited replies ~48-58k/s -> 496/s; max probe spikes 10.8-12.4 ms remain above p99. | **Improved; gate remains OPEN pending review/MP-011** |
| 17. Global verification admission fairness | Raised-window vpi=1 Jain at K=4/16/48 0.893/0.951/0.981 -> 1.000/1.000/1.000. K=48 verified/s 1,715-1,889 -> 13,338-14,294/s (6.6-8.1x); K48/K1 ratio 0.728-0.836 (fresh median 0.782, n=2, one of two pairs MET; earlier-code PR #18 runs not pooled). | **Fairness MET; throughput ratio PARTIAL, documented exception (D-4, absolute headroom); not relabelled MET. Gate stays OPEN for production.** |
| 18. Mock candidate sink capacity policy | Unchanged; no production silent-loss policy. | **OPEN for production** |
| 19. Publication-to-client latency | Push p99 16.7-18.1 ms -> 0.62-4.24 ms at 1-32 sessions; idle wakeups 49.7 -> 1.0/s. P1-A <1 ms target met at 1 client, NOT met at 8 (1.03-1.25 ms) or 32 (3.11-4.24 ms) in quiet-state primary; stable-frequency diagnostic cited from PR #19 only, not re-verified. Original <5 ms requirement MET (D-3); stricter <1 ms target **PARTIAL**. | **Improved; <5 ms MET at shipped limits; <1 ms PARTIAL; gate stays OPEN for production** |
| O4-1 / P1-D schema v5 | Admission p50 at 1M tombstones 78.296 -> 2.694 ms (0.979x empty; target <=1.5x MET); refusal 10.85 -> 0.151 ms; covering-index lookup 69.5 ms -> 4.34 us. Regression: DB +37.6%, open+integrity_check 2.77 -> 7.58 s at 1M (no-IC 1.91 -> 4.00 s); one-time v4->v5 migration 6.85 s at 1M. | **Admission target MET; recovery/DB footprint regression and independent persistence audit remain open** |

Other targets: idle CPU <1% **MET** (0.004-0.413% across fixture/persistence/bridge);
idle RSS <32 MiB **MET** (max 7.52 MiB); single-share verification <5 ms p99
**MET** (pure p99 38-45 us; wire p99 166-187 us; small single-share RTT delta
noted); distribution <5 ms p99 at shipped 32 sessions **MET** (server max
0.51-0.61 ms; client p99 3.11-4.24 ms; 512-session out-of-scope observations
noted). Not run/blocked/open: miner throughput/activation, seven-day endurance
(MP-011), legacy comparison, real multi-tx fixtures, live daemon/canonical-
parent/deep reorg, official Boost 128-bit path, Windows/MSVC wake backend,
hardware counters, strict combined peak memory, P3-A persistent pollfd/timer,
P3-B recovery optimization. Correctness/sanitizer suites were not rerun in this
performance-only campaign; PR #24 receipts at `5b761b7` cover Debug/Release
60/60, targeted ASan+UBSan 17/17, TSan 17/17 with zero findings.


## MP-007 closeout dispositions and pre-production runbook requirements

Supervisor dispositions D-1..D-8: `docs/receipts/mp-007-closeout/DISPOSITION.md`.
No production gate is closed by MP-007. Gates 1-20 and the MP-004/MP-005/MP-006
carried-forward gates stay as recorded above. In addition, the following are
**mandatory pre-production runbook requirements** (D-5), tracked as gate **21**:

- **Migration backup:** the v4->v5 schema migration is one-way (the v4 binary
  rejects a v5 database as `unsupported_schema_version`). A verified database
  backup must be taken before first start on v5, and rollback is restore-from-backup.
- **Tombstone bound:** `persistence_max_candidate_tombstones` accepts 1..100,000,000
  (`src/server_config.cpp:286-288`). Measured at 1M: DB 157 MB, open with
  integrity check 7.58 s. Linear extrapolation to 100M is about 12 minutes and
  about 15 GB (not measured). Production must set and document a bound, or the
  range must be capped.
- **Startup timeout policy:** one-time migration was 6.85 s at 1M tombstones and
  open with integrity check scales linearly. Service-manager start timeouts must
  exceed the worst-case open/migration time at the configured bound, and an
  interrupted migration must be documented as safe to retry.
- **Deferred:** P3-A (persistent pollfd/timer) and P3-B (recovery cost) are
  deferred, not closed. Reopen P3-B if a restart-time SLO is set that the
  measured cost violates.
- **Legacy comparison:** moved to MP-011, requirement retained.
- **Sanitizers:** no full-suite ASan/UBSan/TSan run exists on the integrated
  head (authors' targeted suites only).

## MP-008B update (first contact with a real official daemon)

Receipts `docs/receipts/mp-008b/`, narrative `docs/LIVE-ISOLATED.md` section 7.
MP-008B ran the read-side `--live-isolated` bridge against official Swap v3.4.1
(isolated regtest, loopback, disposable data, block submission absent).

Moved by evidence:

- Gate 7 multi-transaction fixture sub-gate: **no longer BLOCKED** (genuine
  daemon templates with 1-3 pool transactions retained; see limits in
  `LIVE-ISOLATED.md`). The Boost 128-bit daemon path was exercised for
  serialization only.
- Live daemon interoperability, read side: exercised for 9.19 h (zero transport
  errors), through daemon interruption and a one-block reorg.
- Defects found and fixed: D-1 job churn, D-2 mislabelled log mode, D-3 every
  real header reply rejected (baseline cannot recover from a reorg).

Unchanged and still OPEN/NOT RUN: block submission and reconciliation against a
real daemon (gates 12-13), real miner share/candidate flow, deep reorgs,
maturity/orphan reconciliation, wide-target block solving, Windows, durable
production persistence and the other gates above. MP-008B closes **no**
production gate by itself.

## MP-008C update (first mining session)

Receipts `docs/receipts/mp-008c/`, narrative `docs/LIVE-ISOLATED.md` section 8.
A CPU solver (research solver, test client) mined through `--live-isolated`
against the real isolated v3.4.1 daemon: 666 graphs, 20 genuine cycles, all
independently verified by the official-source oracle; block submission absent.

Moved by evidence:

- Gate 6, live interoperability (isolated): a real solver's proofs, share
  accounting, reconnect and pool-restart behavior exercised against a real
  daemon's templates, and the unmodified TST Miner stratum component decoded the
  real-daemon job. **Production interoperability remains OPEN** (no production
  pool, no CUDA miner).
- Gate 7: shares at network difficulty 1000 vs share difficulty 2 behaved as
  distinct (0 candidates); a genuine **wide-target block solve is still not
  demonstrated**.
- Defects: I-1 idle-timeout default dropped working miners (fixed); S-1 stale
  credit on template refresh (mitigated by configuration, structural fix open);
  O-2/O-3/O-4 recorded.

Unchanged and OPEN: gates 12-13 (no submission path), deep reorgs, maturity and
orphan reconciliation, Windows, production persistence, endurance, full-suite
sanitizers on the integrated head. MP-008C closes **no** production gate.

## MP-008D1 update (submission readiness; no submission enabled)

Receipts `docs/receipts/mp-008d1/`, narrative `docs/LIVE-ISOLATED.md` section 9.
PR #29 (`live/mp-008c`) was integrated at verified head `0f44574` via true
merge commit `533a1b1` after CI success and receipt integrity verification.
No daemon was contacted, no chain was regenerated, no extended mining session
was repeated, and block submission remains structurally absent/disabled.

Moved by evidence (code/tests only; no production gate closed):

- **S-1 fixed:** bounded timestamp-refresh predecessor credit
  (`reserved_timestamp_predecessor`): one predecessor per session, exact
  timestamp-only qualification, server default `--timestamp-refresh-grace-ms
  30000` (max `600000`, `0` disables), original job TTL cap, bounded replay map,
  session ownership, immutable old job/template, successor-only active job, and
  invalidation on expiry/further refresh/reorg/template/authority/session/
  replay-saturation. Deterministic registry, receipt, server and parent-change
  regressions pass.
- **O-2 defined/tested:** alternative valid proofs sharing a canonical block
  identity classify `alternative_proof` (cumulative `alternative_proofs`),
  never replace the first candidate or schedule a second submission; exact
  duplicates and metadata conflicts remain distinct; durable SQLite uniqueness
  rejects the alternative as `rejected_duplicate` and recovery preserves the
  first row/proof; mock sink dedups by canonical block hash.
- **O-3 fixed:** timeout telemetry counts one `idle_timeouts`/`auth_timeouts`
  per closed connection; deterministic exact-once regressions pass.
- **O-4 deferred (informational):** id-less `-32700 parse_error` for unsupported
  `edge_bits` remains documented protocol hardening; not required for
  submission readiness.
- **Qualification:** Release full suite 63/63; Debug full suite 63/63;
  ASan+UBSan full suite 63/63 with zero reports; TSan targeted
  server/job/block/persistence suites 17/17 with zero reports.

Unchanged and OPEN/NOT RUN: gates 12-13 (no live submission path),
duplicate-RPC submission suppression/live receipts, unknown-outcome recovery
against a real daemon, wide-target block solving, deep reorgs, maturity/orphan
reconciliation, Windows, endurance, production persistence, O-4 informational
hardening. MP-008D1 closes **no** production gate and does not authorize block
submission.

Minimum remaining requirements for controlled isolated block submission (see
`docs/LIVE-ISOLATED.md` section 9 for detail): (1) implement isolated
`submitblock` behind a separate explicit flag plus expected-nettype/loopback
guard, structurally disabled by default and for mock/mainnet, with durable
duplicate-RPC suppression, receipts, unknown-outcome reconciliation/no-blind-
retry and abort policy; (2) supervisor confirmation of alternative-proof policy,
`same_parent_superseded` submission eligibility while parent current, and S-1
grace/timestamp-lag defaults; (3) listener-port and live persistence policy with
`--keep-fakechain`, pre-session backup and `/pop_blocks` rollback; (4) one
supervisor-approved regtest difficulty-1 pool candidate submitted to the
disposable daemon as the decisive acceptance experiment; (5) remaining
wide-target, deep-reorg, maturity/orphan, Windows, endurance and future-head
sanitizer qualification.


## MP-008D2 update (controlled isolated live submission, opt-in)

Receipts `docs/receipts/mp-008d2/`, narrative `docs/LIVE-ISOLATED.md` section
10. PR #30 (`live/mp-008d1`) was integrated at green CI head `17df9c1` as true
merge commit `ffd22f4`. Draft branch `live/mp-008d2` adds explicit
`--live-submit-blocks` behind live-isolated + testnet/fakechain + loopback +
non-default port + persistence gates; default live-isolated and mock mode remain
read-only/fixture-isolated.

- **Isolated submitblock path implemented and demonstrated:** one genuine
  difficulty-1 regtest block from the pool (height 73, hash `fc5cc399...`,
  reused 73-block chain copy and existing solver) was accepted by the official
  isolated v3.4.1 daemon (`+++++ BLOCK SUCCESSFULLY ADDED`) and reconciled by the
  pool as `block_confirmed` at chain height 74; durable SQLite candidate,
  intention, attempt and evidence receipts recorded one transmission only.
- **Safety:** live preflight `get_info` verifies declared nettype, parent/height
  and difficulty before the write; existing durable canonical dedup,
  at-most-once intention/attempt and unknown-outcome reconciliation are reused;
  default `--live-isolated` reports no submission transport and never writes.
- **Targeted regressions:** 11/11 selected tests passed, including new
  `mp-live-isolated-submit` (71 checks) and extended `mp-server-core` /
  `mp-live-isolated-cli`. Sanitizer matrices, benchmarks and extended mining
  were not repeated.

Gates 12-13 are now implemented and demonstrated **for the explicit isolated
localhost testnet/regtest scope** and remain OPEN for production/mainnet,
deep reorg, maturity/orphan, wide-target, Windows, endurance and independent
qualification on the integrated head. No production gate closes.

## MP-010A update (explicit mainnet readiness implementation)

MP-010A adds explicit opt-in `--mainnet` mode for personal self-hosted solo
mining: mandatory mainnet daemon nettype/flags and synchronization validation,
mandatory durable persistence, opt-in `--live-submit-blocks` reusing the
qualified durable submission/reconciliation path with fresh preflight checks,
a persistent listening port (loopback default; deliberate RFC1918 private LAN
with `--allow-private-lan`), and mainnet support in the setup wizard and Mocha
console. Mock and live-isolated testing modes retain their existing loopback
ephemeral isolation. Deployment, migration and rollback steps are documented
in [MAINNET-DEPLOYMENT.md](MAINNET-DEPLOYMENT.md).

No production or endurance gate is closed by this implementation alone:
seven-day endurance, restart/reorg/failure drills, physical power-loss
qualification, native Windows qualification, official Boost 128-bit live
qualification, and independent production/cutover approval remain open or not
run. At MP-010A implementation time no production daemon, wallet, miner or
legacy MicroPool was contacted or modified (MP-010B later performed the
owner-authorized cutover recorded below).

## MP-010B update (owner-authorized mainnet first light)

Controlled five-minute mainnet cutover completed under owner authorization.
PR #35 was verified green and merged as true merge commit `83c81c8`. The
original MicroPool was stopped cleanly and its configuration preserved for
rollback; TST Swap MicroPool ran with explicit `--mainnet`, loopback daemon
nettype validation, durable SQLite persistence and `--live-submit-blocks`
opt-in on a private-LAN listener with no wildcard/public bind. TST Swap Miner
reconnected automatically. In the live window: 136/136 accepted shares, zero
rejected/stale/lost, 13 new confirmed blocks (15 total at window end; 16 by
console capture) with zero rejected/unknown/orphaned/reconciliation errors,
and healthy durability. Miner share RTT improved from 13.397 ms mean to
0.441 ms; pool RSS fell from ~156 MiB max to ~8.5 MiB max while pool CPU rose
from 6.3% to 16.7% of one core. Evidence and sanitized live Mocha console are
in the `mp-010b` receipts (private provenance archive).

This is a single five-minute first-light observation, not MP-011 endurance or
production qualification. No benchmark campaign, endurance run, restart/reorg/
failure drill, physical power-loss test, public listener, firewall change,
daemon/wallet modification or redundant testing was performed. No production
endurance gate is closed; TST Swap MicroPool remains running on mainnet after
the successful cutover.


## MP-010C update (release-candidate distribution; Linux verified, Windows blocked)

PR #36 (`evidence/mp-010b`, head `5701e6f`) was verified green (`linux-release`
CI success) and integrated into `main` by true merge commit `dd7cf7a` before this
packaging slice. MP-010C adds deterministic release-candidate packaging tooling,
launchers, bundled operator documentation, license notices, retained mock
fixtures, corresponding-source archive, manifests, checksums and a bounded
package verifier. It changes no consensus, protocol, persistence or submission
behavior and does not repeat prior performance/sanitizer campaigns.

| MP-010C gate | Requirement | Status |
|---|---|---|
| P1 | Linux x86_64 package built from integrated source | **PASS** — local `tst-swap-micropool-linux-x86_64.tar.zst` (not published) |
| P2 | Package includes server, Mocha console, setup wizard, launchers, docs, licenses, fixtures, manifest, checksums | **PASS** — verified by `tools/verify_release.py` |
| P3 | Corresponding-source archive and executable/source coverage | **PASS** — local `tst-swap-micropool-corresponding-source.tar.zst` with `MANIFEST.json`/`SHA256SUMS`; `docs/receipts/` excluded explicitly |
| P4 | Deterministic package/archive output from identical inputs | **PASS** — two clean output directories compared with identical `SHA256SUMS`; recorded in MP-010C receipt |
| P5 | Short package smoke (checksums, launcher/help/version, wizard, packaged-fixture loopback mock server, console snapshot, clean shutdown) | **PASS** — essential smoke only, capped at five minutes; normal CTest also runs `mp-packaging-cli` |
| P6 | Normal CI on integrated branch/PR | **PASS** — Linux Release build + complete CTest suite on final PR head (receipt records run) |
| P7 | Windows x64 package built and smoke-tested natively | **BLOCKED / NOT RUN** — deterministic ZIP recipe and `.cmd` launchers exist, but no native Windows MSVC/Windows SDK host is available; Windows socket branch is unqualified and interactive console keyboard terminal path is POSIX-only |
| P8 | Public release, tag or release signing | **HOLD / NOT DONE** — no public release/tag, no signing key generated or used; supervisor release decision required |
| P9 | MP-011 endurance/production qualification | **OPEN / NOT RUN** — no endurance, restart/reorg/failure drill or physical power-loss campaign performed or claimed |

Explicitly preserved and not silently waived: all previously open gates above
(multi-transaction fixture breadth, official Boost 128-bit path, live deep
reorganization, production authentication/exposure policy, native Windows,
physical mining, physical power-loss, strict combined peak memory, performance
target residuals, and the mandatory MP-011 seven-day endurance/production gate).
Linux release-candidate packaging closure does not make the project
production-ready or authorize a public release. Evidence, exact commands,
toolchain, source commit and artifact hashes are in
`docs/receipts/mp-010c/` (private provenance archive).

## MP-010D update (native Windows portability and release-candidate package)

PR #37 (`packaging/mp-010c`, head `1b33f81`) was verified green (`linux-release`
CI success, run `50550962127`) and integrated into `main` by true merge commit
`8e536d7` before this Windows portability slice. MP-010D adds no consensus,
protocol, persistence or submission algorithm changes; it completes native
Windows compatibility for the existing code paths and packages the Windows
release candidate. Production MicroPool/miner were left undisturbed.

| MP-010D gate | Requirement | Status |
|---|---|---|
| W-P1 | Native Windows build (MSVC x64, `/W4 /permissive- /utf-8`) of core library, server, console and all C++ test targets | **PASS** — `windows-latest` `windows-release` job built Release targets without errors |
| W-P2 | Existing Winsock/WSAPoll server transport and loopback socket-pair owner wake exercised natively | **PASS** — essential Windows CTest subset passed, including `mp-server-core`, `mp-server-wire`, `mp-server-transport`, `mp-server-limits`, `mp-server-retained-sink`, `mp-server-owner-wake`, `mp-daemon-rpc`, `mp-mp006-r3-partial-write`, `mp-exclusive-lock` and core unit targets |
| W-P3 | Interactive Mocha console input and display on native Windows | **PASS** — `mp-windows-console-cli` drives the real console under ConPTY, checks ANSI/UTF-8 display, A/H/Q key handling, preference persistence and monitor-exit independence; terminal mode/code-page restoration implemented |
| W-P4 | Native Windows setup wizard, launchers, atomic config/preferences/snapshot replacement | **PASS** — wizard save/overwrite, `.cmd` launcher dispatch and packaged `--once`/JSON/preferences behavior verified natively |
| W-P5 | Deterministic Windows ZIP package, corresponding source, manifest/checksum verifier and short native package smoke | **PASS** — `tst-swap-micropool-win64.zip` built natively; deterministic repeat, verifier integrity PASS and smoke PASS (launchers, wizard, packaged-fixture loopback server under ConPTY, read-only console render, clean Ctrl+C shutdown) |
| W-P6 | Normal CI on branch/PR head | **PASS** — `linux-release` complete CTest suite and `windows-release` job both green |
| W-P7 | Full MP-007B W-1..W-3 Windows qualification | **OPEN** — MP-010D ran Release build and essential native subset only; clean Debug build, warning-free review, full all-C++-target Windows CTest execution, applicable sanitizer/qualification runs and independent W-3 receipt review remain open; POSIX-only Python harnesses are not registered on Windows |
| W-P8 | Public release, tag or release signing | **HOLD / NOT DONE** — Windows package is an unsigned release candidate; no public release/tag or signing key |
| W-P9 | MP-011 endurance/production qualification | **OPEN / NOT RUN** — no endurance, restart/reorg/failure drill or physical power-loss campaign performed or claimed |

MP-010D does not close the overall native Windows qualification gate (MP-007B
W-3) or any production gate. Evidence, exact commands, CI run IDs, toolchain,
source commit and artifact hashes are in
`docs/receipts/mp-010d/` (private provenance archive).


## RELEASE-001 update (0.1.0-early-access Early Access draft release preparation)

RELEASE-001 prepares the final 0.1.0-early-access Early Access draft release on top of the
integrated MP-010D source. PR #38 (`portability/mp-010d`, head `2259e02`) was
verified green (`linux-release` and `windows-release`) and integrated by true
merge commit `693586b`. Linux x86_64 and Windows x64 packages are built from
the same verified release source revision, with a corresponding-source archive,
manifests, SHA-256 checksums and a short package smoke. Existing code and
qualification artifacts are reused; no benchmark, endurance, sanitizer or live
production campaign is repeated.

No qualification gate is closed by release packaging:

| RELEASE-001 item | Status |
|---|---|
| Linux x86_64 package from release source revision | **PASS** — integrity-verified and smoke-tested on Linux |
| Windows x64 package from same release source revision | **PASS** — built natively with MSVC x64 and smoke-tested on the native CI runner |
| Corresponding source, manifests and SHA-256 checksums | **PASS** — source archive excludes `docs/receipts/` explicitly; top-level and per-package hashes verified |
| Measured comparison with original MicroPool | **RECORDED** — single five-minute MP-010B first-light comparison; not a benchmark or endurance claim |
| Full MP-007B W-1..W-3 Windows qualification | **OPEN** — Release build and essential native checks only; Debug/full suite/sanitizer/independent review remain open |
| Public release publication, tag publication and signing | **HOLD** — draft release prepared for owner approval; unsigned; no signing key exists |
| MP-011 seven-day endurance, restart/reorg/failure drills, physical power-loss and production gate | **OPEN / NOT RUN** |
| Previously open protocol, persistence and performance gates | **UNCHANGED / OPEN as recorded above** |

Publication of the draft release and any visibility change require explicit
owner approval. Packaging and release preparation left production mining
undisturbed.

## RELEASE-R3 update (owner-confirmed 24-hour live mainnet observation)

On 2026-12-22 the owner confirmed the 24-hour endurance milestone for the live
mainnet stack. MicroPool started at `2026-12-21T20:29:31Z` and was stopped
gracefully at `2026-12-22T20:37:23Z` (24.13 h uptime). The deployed package was
`0.1.0-early-access` built from source commit
`6a9698c2b4bb2b893f76f1c4b4c4bc695c946700` (server SHA-256
`5f26491471874a063380ed8c1a995de25ce1165383a9b8acb49a8d3de32d4567`, console
SHA-256 `456abc961684c7a456b69dd47ce82e53f947ce57cf74a0f1273e404438b7300b`);
the paired miner was `2.3.0-early-access` from commit
`7d79114800eef4037b7d48a4ce6b2a37888d3a02` (`MINER-REL-003` candidate) on
Windows 11 x64, NVIDIA GeForce RTX 3080 12 GB, driver 621.01.

- Pool totals: 37,489 accepted shares, 0 rejected, 13 stale; 4,572 candidates
  discovered, 4,508 admitted, 4,507 submission attempts, 4,498 accepted and
  confirmed blocks, 0 rejected or unknown outcomes, 9 orphaned; 0 daemon
  reconnects, timeouts, connect errors or RPC errors; 0 transport or protocol
  errors; 0 persistence commit errors and SQLite `integrity_check` `ok` after
  graceful stop. Share latency mean 61.8 us, p95 174.4 us, max 325.8 us.
- Miner totals: 1,196,815 graphs completed (13.78 g/s cumulative average),
  37,489 accepted shares, 0 rejected, 13 remote stale, 0 lost, 0 queue-full;
  2 bounded in-process solver retries/fallbacks/recoveries occurred at about
  12.8 h and 18.1 h and mining resumed after each; 0 process restarts, 0 hangs;
  graceful Ctrl+C stop (`exit_code` 130). Measured energy 5.809 kWh.
- Both applications were stopped gracefully after evidence capture; no restart
  or failure drill was performed.
- This was a 24-hour observation, not the seven-day **MP-011** endurance
  qualification. The tested miner build predates `MINER-REL-004R1` and
  `MINER-THERMAL-001R1`, so this run does not qualify the final Revision 3
  miner binaries or close MP-011, restart/reorg/failure drills, physical
  power-loss or the operator production gate.

## MP-REL-003 update (mainnet synchronization hotfix)

The published Revision 3 startup failure (healthy Swap v3.4.1 daemon reporting
`target_height:0`, no mining work) was corrected in
`3eb0f996c886c2d9019a292e463e8d79d47ccd01`. Upstream v3.4.1 initializes and can
leave `target_height` at 0 on a synchronized node; MicroPool now requires a
positive target to be reached and accepts a zero target only with
`offline=false`, positive height, nonzero top hash and connected-peer evidence
(or the explicit isolated testnet/fakechain single-node opt-in). The same
predicate is used by the bridge, live submission preflight and reconciliation.
Shared prerequisite reconciliation failures are globally retry-gated with a
bounded interval and deduplicated diagnostic episodes, preserving pending
records and persistence.

- Offline verification (Linux x86_64, GCC 15.2.0): Debug full suite `70/70`,
  Release full suite `70/70`, ASan+UBSan affected tests `9/9`; read-only
  temporary mainnet server against the running local v3.4.1 daemon reached
  synchronized/ready and published a template with zero errors.
- Packages from the same corrected revision: Linux archive SHA-256
  `153136f4610e04bc4a4906c6586b8a54c7a9819afe1ff43be3130cd7d81c4fcb`, Windows
  archive `d3011f88374191869383b1e0af0f046182bf77d6fa1f5c6f47b978bfc3b3efb0`,
  corresponding source `4bf3d8d57d87ce3bec035377dc78d9b9473308b0d059501c2f5af69bedf2aa54`;
  Linux smoke `2,816` checks and native Windows smoke `2,875` checks passed;
  feature inclusion and corresponding-source verification passed.
- Deployed on <redacted-host> preserving configuration and database; daemon state
  `ready`, synchronized `true`, template available, zero nettype mismatches and
  zero unresolved reconciliation failures after recovery. Productive mining and
  new block submission after an <redacted-host> miner reconnect were not observed at
  handoff (no miner process/connection present; no GPU workload initiated).
- This is a synchronization/reliability hotfix observation, not a new
  endurance, Windows full-qualification or production-readiness qualification.
  All previously open gates remain open as recorded in `docs/RELEASE-GATES.md`.

## TST-UI-001R3 update (console qualification and live smoke)

The unified Mocha dashboard and console presentation, including independent
audit remediation, was merged as development revision
`8b373520e3be3dbcd3314fda6973c10434182ff3` on top of the Revision 4 source.
Production binaries were built from the approved UI-001R3 source
`c3cd6ce6d10f42b5129c913d6798ce71ceba16bc`; the only subsequent source change is
the test-only Windows console CLI assertion correction `30ab16d`, which aligns
the test with the `Accepted shares On` console contract and changes no
production code.

- Linux CI complete suite passed (6m56s) and Windows CI passed (10m27s) on the
  final test revision, including `mp-windows-console-cli` and native Windows
  package build/verification.
- Offline/package verification: 70/70 CPU tests; Linux package verification
  `2,840` checks and native Windows verification `2,899` checks passed;
  corresponding source and feature markers passed.
- Local deployment preserved configuration, database integrity, GPU power limit
  and running services. A 5-cycle, 335 s live smoke accepted 128 shares with
  0 rejected and 0 stale, confirmed 14 blocks, and observed 4,614 graphs at
  13.724 g/s on one RTX 3080 12 GB.
- This is a short smoke and deployment check, not an endurance, seven-day
  MP-011, physical power-loss or full Windows qualification. All previously
  open gates remain open as recorded in `docs/RELEASE-GATES.md`.

## MP-011B update (automatic network suspension and console distinction)

`df27a746a22fced45c5455b4a63baeb2325a1bf1` on base `6c836d99` audited and
qualified the existing daemon-authority/synchronization suspension and recovery
machinery and added the confirmed missing console/telemetry distinction.

- Shared `classify_daemon_status()` plus additive bridge/pool telemetry
  (`sync_reason`, `outgoing_connections`, `incoming_connections`) distinguish
  unavailable daemon, missing peers and active synchronization with the same
  predicate as `daemon_status_synchronized()`; only the explicit isolated
  single-node opt-in still authorizes offline/peerless status.
- Console Node status now renders `Missing peers` and `Synchronizing`
  distinctly from generic unsynchronized state while legacy snapshots retain
  their previous labels.
- Offline loopback real-server/mock-daemon qualification
  (`tests/check_network_lifecycle_cli.py`, 45 checks, repeated 3/3) covers peer
  loss/restoration, bounded polling while peerless, slow block production with
  healthy connectivity (no pause/invalidation of active work), synchronization
  loss/recovery, daemon socket outage/restart, accepted historical proof after
  recovery and isolated single-node preservation.
- Linux Debug full suite **77/77**; focused Release/ASan/UBSan **7/7** each
  with no sanitizer findings; public documentation checks passed. Receipts:
  `docs/receipts/mp-011b/`.
- Review follow-up `79f579d`: normal connected-network mining now requires at
  least one connected peer independently of `target_height`; reached positive
  target with zero peers fails closed as `missing_peers`, while explicit
  isolated-single-node mode remains preserved. Focused Debug affected tests
  **21/21**, ASan/UBSan focused **4/4** each, and real-server/mock-daemon
  network lifecycle **47 checks** passed; receipts updated under
  `docs/receipts/mp-011b/`.
- No live deployment, migration, service interruption, miner change, wire
  protocol change or production gate closure; all previously open gates remain
  open as recorded in `docs/RELEASE-GATES.md`.
