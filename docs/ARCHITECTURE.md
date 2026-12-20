<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# Architecture

## Goals

TST Swap MicroPool is a native, headless, personal solo-mining pool for Swap (XWP). The architecture prioritizes:

- legacy Swap wire compatibility without importing the legacy implementation;
- bounded memory, state and histories on every connection and job path;
- exact integer and difficulty arithmetic (no JavaScript/double or floating-point rounding);
- immutable job/template identity so a proof can never silently resolve to another job;
- explicit distinction between daemon acceptance, chain confirmation and unknown outcomes;
- low idle resource use and low-latency job replacement for Swap's short block interval;
- independent consensus verification on CPU, with an independent official oracle;
- Linux-first development with Windows portability;
- no mandatory GPU runtime, Electron runtime, external database or cloud service;
- no developer fees, wallet private-key custody or payout engine.

## Layers

The core library `tst_micropool` keeps the following concerns independent. MP-001 implements only the portions marked implemented.

| Layer | Responsibility | Current status (MP-006) |
|---|---|---|
| **Transport framing** | Per-connection byte stream to bounded newline-delimited frames; optional CRLF; terminal malformed/oversized handling; no partial EOF dispatch | Implemented (`framing`) |
| **Exact arithmetic** | Unsigned 128-bit integers/difficulty, exact decimal parse/format, comparison | Implemented (`integer`) |
| **Protocol codec** | Strict JSON-RPC request validation and response/job encoding for `login`, `getjobtemplate`, `submit`; wire ID type/text preservation | Implemented (`protocol`) |
| **Job model** | Immutable job/template binding, pool-assigned nonce8 allocation, generation registry, bounded history/ledger, stale/reorg/expiry/session classification | Implemented (`jobs`) |
| **Block lifecycle** | Explicit block submission state machine; acceptance vs confirmation; unknown outcome reconciliation policy | MP-005 implemented (`block_lifecycle`, `block_submission`) |
| **Consensus** | Cuckaroo29s cycle verification, proof packing/hashing, exact difficulty targets, parsed v11 block template/hashing-blob binding, immutable full template retention, exact full block construction, independent official Swap oracle | Implemented offline (`consensus`, `block_template`, `verification`); see `CONSENSUS.md`, `BLOCK-CONSTRUCTION.md` |
| **Networking** | TCP listener/client transport, connection lifecycle, write queues and timeouts, loopback-first binding controls | MP-003 implemented (`server`, POSIX `poll` owner loop + guarded Windows `WSAPoll`; isolated mock/loopback only; no daemon client) |
| **Daemon bridge** | Read-side Swap JSON-RPC status/template/header client, readiness, bounded polling/backoff, generation fencing, authoritative template admission/lifecycle/reorg detection; no submitblock | MP-004 read-side mock-RPC bridge implemented (`daemon_http`/`daemon_rpc`/`daemon_bridge`); live daemon qualification and MP-005 submission not implemented |
| **Storage** | SQLite persistence for candidate ledger, submission intentions, reconciliation evidence, nonce epochs and crash recovery | **MP-006 implemented** (`persistence`, SQLite 3.46.1 WAL mode, single-writer) |
| **Telemetry** | Instrumentation and loopback-only Observatory integration; separately attributed pool-verified and miner-reported data | Minimal in-process `ServerMetrics`/`PersistenceMetrics`/structured stderr diagnostics in MP-006; Observatory/dashboard remain MP-008/MP-009 |
| **Presentation** | Embedded local dashboard with Catppuccin Mocha identity | Not implemented (MP-009); no HTTP dashboard/monitoring service in MP-006 |

The transport framing layer knows nothing about JSON. The protocol codec knows nothing about sockets or job lifecycle. The job registry knows nothing about sockets or block submission; MP-002 adds an offline verification adapter around its reservation/settlement model. The consensus layer has no GPU/vendor types, no networking, no storage and no wallet/payout authority. Proof packing/targets, header/pow/block hash identities, and parsed full-template/block serialization are distinct components with explicit boundaries.

## Dependency decisions

| Dependency | Decision | Reason / provenance |
|---|---|---|
| C++20 standard library | Required | Portable core, `std::span`, `std::variant`, `<compare>`, no custom wide-int compiler extension |
| CMake 3.20+ | Required build system | CPU-only, no network fetch in configure/build/test |
| yyjson 0.10.0 (MIT) | Admitted vendor dependency | Exact upstream files, fixed-arena strict JSON; see `third_party/README.md` |
| TST Miner consensus snapshot (GPL-3.0-or-later, Option A) | Admitted MP-002 source snapshot | Exact pinned revision/hashes/notices in `SOURCE-SNAPSHOT-MANIFEST.md`; CPU-only portable C++20; no GPU/network/vendor code |
| BLAKE2b CC0 reference | Admitted MP-002 vendor dependency | Exact Swap v3.4.1 files, notices retained; shared source compiled separately for production and test oracle; independence limits documented |
| Official Swap v3.4.1 oracle sources | Test-only dependency | Compiled only into `mp_swap_oracle` test target with own notices; no production link or submission path |
| **SQLite 3.46.1 (public domain)** | **Admitted MP-006 vendor dependency** | **Exact upstream amalgamation, SHA-256 verified, offline reproducible, WAL mode with synchronous=FULL; see `docs/PROVENANCE.md`, `docs/STORAGE-ARCHITECTURE.md`** |
| Electron | Rejected | Heavy runtime; original pool should be native headless |
| GPU runtime / CUDA / OpenCL | Not required | Consensus verification is CPU-only; no mandatory GPU runtime |
| External database | Not required | SQLite persistence is MP-006 embedded, not a server |
| Cloud / telemetry upload | Rejected | No cloud dependency; Observatory is local loopback only |
| Third-party networking stack | Not adopted in MP-003/MP-004 | Selected small native socket adapter + single-owner poll loop; MP-004 adds a bounded daemon RPC worker with a narrow strict native HTTP/1.1 client (no new library); see networking decisions below |
| Web dashboard framework | Deferred to MP-009 | No assets or framework imported in MP-001 |

## MP-003 networking decision and evaluation

MP-001 implemented no socket code and listed options for MP-003. MP-003
evaluated the lightweight approaches before implementation:

| Option | Portability / deps / license | Binary & runtime | I/O/backpressure/shutdown/maintainability | Decision |
|---|---|---|---|---|
| **A. Native platform socket abstraction + small single-owner event loop** | Small POSIX socket/poll adapter with guarded Winsock/WSAPoll branch; no new dependency or license/provenance burden; offline reproducible | Tiny static library/executable; nonblocking poll loop with <=20 ms idle timeout; low idle CPU/RSS; exact buffer bounds | Explicit partial read/write loops, monotonic timer deadlines, bounded per-connection/global queues, slow-client close, ordered drain shutdown, single-owner state easy to audit | **Selected** |
| B. Standalone Asio / established event-driven library | Mature Linux/Windows portability; header/template and provenance/license admission cost; dependency version management and offline fetch risk | Larger compile surface/binary; async completion/lifetime model adds complexity to bounded receipts/queues | Strong cancellation/timers but more machinery than required for a small personal loopback server; single-owner semantics still need deliberate enforcement | Not adopted; revisit only if self-written platform code becomes a reliability risk |
| C. Other minimal/auditable solution (libuv, thread-per-connection, web framework, Electron/Node/cloud) | libuv adds C dependency/provenance; thread-per-connection/event framework adds runtime stack; Electron/cloud violates lightweight native mission | Thread scaling/DoS and resource isolation risk; heavy frameworks increase RSS/binary and deployment surface | Blocking per-connection threads complicate orderly bounded shutdown and stale-work isolation; frameworks/cloud add unnecessary features | Rejected |

Selected decision: keep framing/protocol/job/verification layers
transport-independent and implement a small native socket adapter with a single
owner `poll(2)` event loop (`_WIN32` uses `WSAPoll`/Winsock and is compiled but
**NOT RUN**; native Windows qualification remains open). The listener requires a
literal loopback IPv4 address and ephemeral port 0. No production/LAN/internet
listener, dashboard or monitoring HTTP service is exposed in MP-003. Plain TCP
remains the legacy contract; future TLS termination must be explicit with
certificate verification and production authentication/network exposure policy
remains an open gate.

Single-owner execution: `Server::Impl::run` owns all connection state, framing
decoders, current template snapshot/history, `JobRegistry`, `Nonce8Allocator`,
verification windows, candidate sink calls and metrics. No worker threads or
registry locks are introduced; MP-003 verification is bounded synchronous on the
owner loop with per-iteration work caps (excess submits deferred/backpressured).
Monitoring/diagnostics are bounded structured stderr logs and an in-process
metrics snapshot; there is no HTTP service.

## MP-004 daemon bridge architecture (read-side, mock-RPC isolated)

MP-004 evaluated native nonblocking HTTP vs a lightweight HTTP library vs a
dedicated bounded RPC worker. Option C with a narrow strict native HTTP/1.1
client was selected (`docs/DAEMON-BRIDGE.md`):
- `daemon_http` performs bounded loopback HTTP/1.1 POST transactions with
  partial reads/writes, monotonic deadlines, cooperative cancellation and strict
  framing (Content-Length required; chunked/compressed/ambiguous/truncated/
  oversized rejected explicitly; no general HTTP/TLS/proxy/connection reuse).
- `daemon_rpc` builds JSON-RPC requests and parses responses with fixed yyjson
  pool arena, duplicate-key/depth/token/field/string/number/hex/blob/schema
  bounds, exact 128-bit wide-difficulty consistency (zero/overflow/inconsistency
  rejected), full template admission via the MP-003 sealed snapshot boundary,
  and header-query schema validation.
- `daemon_bridge` runs one dedicated RPC worker thread with bounded command/
  result queues and single-flight deadlines. The worker never touches registry,
  template, verification or candidate state. `DaemonBridgeState` and
  `DaemonTemplateSource` run on the server owner loop and apply session/
  generation/operation/deadline fencing, independent tip-authority lease and
  hard work deadlines, freshness/outage policies, status/tip/template
  transitions, priority/coalescing control-event handoff and machine-readable
  telemetry. R1 carries absolute tip-authority/work deadlines into authoritative
  events; the owner loop enforces them at wakeup, event drain, dispatch,
  issuance/submission, candidate construction and pre-write boundaries. R2 binds
  every work deadline to an exact `TemplateLeaseIdentity{template_id,
  content_digest}` over all immutable snapshot content: worker validation does
  not grant a lease, admitted/current snapshot identity is checked on
  publication/refresh and every status-only lease update, mismatched/rejected/
  superseded evidence preserves the original valid deadline or is ignored, and
  expired/no-current work cannot be resurrected by control events.
- Worker result envelopes carry immutable validated `TemplateSnapshot`
  snapshots (validated once, shared across workers/jobs); no prefix-only path.
  Owner-loop template state, replay/reservation state, verification receipts
  and settlement remain single-owner; no registry locks or concurrent mutation
  are introduced. `BridgeEventQueue` coalesces priority authority/control
  events, supersedes obsolete queued template events and never loses control
  transitions to work-queue pressure. ThreadSanitizer passes the full isolated
  suite with no diagnostics (Windows branch remains unqualified).
- `TemplateSnapshot` retained bytes are accounted across current template,
  retained cache, live/retired jobs and candidate-record original templates
  under `max_aggregate_template_bytes`; admission trims only unused cache/oldest
  retired history and otherwise fails closed (active jobs, replay protection
  and candidate template integrity are preserved). R1 scopes this explicitly to
  retained immutable snapshots (Option B); bridge/worker transients and pending
  event bounds plus mock candidate serialized record bytes are bounded and
  reported separately. Strict combined peak process memory enforcement remains
  an OPEN production gate.
- Candidate records add explicit verified/constructed/parent-eligibility
  (`current_parent_eligible`, `same_parent_superseded`, `incompatible_parent`,
  `unknown_parent`) and `mock_admitted` stages. Unknown-parent candidates always
  require canonical-chain checking; retained candidates are reclassified and
  forced canonical-check-required on tip-authority withdrawal, expiry or tip
  change while preserving original templates. No submitblock path exists.
- `ServerConfig` adds only loopback mock RPC source options (`--mock-rpc-port`,
  never live daemon access) and aggregate template memory budget; production
  listener remains loopback ephemeral port 0 with mock mode mandatory.
- Telemetry: bridge JSON state (`DaemonBridgeTelemetry`) is renderer-independent
  and printed on shutdown via `Server::bridge_telemetry_json()` (safe after
  `run()`, like metrics); future MP-008/MP-009 may consume an owner-loop snapshot
  without coupling to a terminal/UI. No dashboard/Observatory service is added.

MP-004 production dependencies are unchanged; Python mock/test/observation
scripts are standard library only. Added tests cover exact difficulty
boundaries, strict parser/HTTP faults, deterministic state/fencing/freshness/
retry logic, independent tip-authority expiry, header success after status
expiry, conflicting-template fail-closed handling, event queue priority/
coalescing, owner-loop authority/work-deadline boundaries and candidate
reclassification, real loopback mock-RPC fault injection and recovery, full
mock daemon → bridge → MicroPool → TCP miner → historical proof → receipt →
exact block → mock candidate sink pipeline, retained/transient memory budgets
and candidate eligibility. Multi-transaction daemon fixtures remain BLOCKED;
official Boost 128-bit daemon qualification and live daemon interop remain NOT
RUN.

## MP-002 consensus architecture

- `include/tst/micropool/consensus/cuckaroo29s.hpp`, `src/consensus/{cuckaroo29s.cpp,text.cpp,cycle.hpp}`: pinned TST Miner snapshot (include-path-only changes), CPU-only verifier/codecs.
- `include/tst/micropool/consensus/keccak.hpp`, `src/consensus/keccak.cpp`: independent portable legacy Keccak-256 and Swap transaction tree hash.
- `include/tst/micropool/block_template.hpp`, `src/block_template.cpp`: bounded v11 block-template parser, transaction prefix/hash/root parsing, hashing-blob consistency/metadata binding, exact full block candidate construction and canonical block hash identity.
- `include/tst/micropool/verification.hpp`, `src/verification.cpp`: six-outcome informational verification model, one-cycle-digest dual target comparison, opaque immutable verifier-issued `VerificationReceipt` binding non-reusable registry-instance `RegistryAuthority` marker/session/generation/wire/height/nonce/proof/template/difficulties, exact active-job/authority-checked reservation settlement, verified block construction, stale network-candidate preservation and canonical-chain-check flag. Informational `ProofEvaluation` and low-level `build_block_candidate` serialization helper cannot authorize credit/admission; raw `JobRegistry::settle_submission` is a trusted low-level single-owner primitive only.
- `include/tst/micropool/jobs.hpp`, `src/jobs.cpp`: extended immutable `TemplateSnapshot` full-template binding, deep-copy freeze, advertised share-difficulty clamp and template validation.
- Production `tst_micropool` links only `tst_micropool_yyjson` and `tst_micropool_blake2`; official Swap oracle is a separate test-only `mp_swap_oracle` target. Python differential tests use standard library only.

## MP-003 server architecture

- `include/tst/micropool/server_config.hpp`, `src/server_config.cpp`: explicit
  configuration, validation, CLI parsing, loopback/ephemeral/mock-only checks.
- `include/tst/micropool/server.hpp`, `src/server.cpp`: `Server` single-owner
  poll event loop, bounded connection/session state machines, nonblocking
  framing/read/write queues, monotonic timers, template admission/broadcast/tip
  invalidation, synchronous bounded verification admission, authoritative
  receipt settlement, candidate construction/mock sink delivery, structured
  metrics/logging, graceful shutdown.
- `include/tst/micropool/template_source.hpp`, `src/template_source.cpp`:
  `TemplateSource` abstraction + bounded `MockTemplateSource` + deterministic
  historical fixture loader; no daemon RPC client.
- `include/tst/micropool/candidate_sink.hpp`, `src/candidate_sink.cpp`:
  `CandidateSink` abstraction + bounded in-process `MockCandidateSink` with
  canonical block/PoW hash dedup; no `submitblock` path.
- `src/server_main.cpp`: headless `mp-micropool-server` executable (explicit
  mock-mode/loopback/ephemeral config, actual bound-port report, SIGINT/SIGTERM
  cooperative shutdown, final metrics line).
- `TemplateSnapshot` now seals validation once at freeze/admission; immutable
  snapshots are shared across jobs/sessions and issuance does not reparse the
  full template per worker. Caller-tampered specs fail closed.
- `JobRegistry` adds monotonic server-integration expiry helpers
  (`expire_active_job`, `expire_all_active_jobs`) and optional initial monotonic
  counter start values for fail-closed exhaustion tests. Persistent restart
  epochs remain MP-006.

## Core invariants (implemented in MP-001/MP-002 and MP-003 server)

- Frame payload limit is 16 KiB excluding line terminator; CRLF strips one trailing CR; empty and oversized lines are terminal errors; incomplete EOF frames are never dispatched.
- JSON parser uses a fixed 256 KiB pool arena, max depth 16, max 1024 tokens, max 64 fields/object, duplicate-key rejection, strict UTF-8/JSON, exact raw number lexemes and bounded strings.
- Difficulty and height/nonce arithmetic never pass through floating point. Difficulty is unsigned 128-bit; zero is invalid; lexical length is bounded (39 digits for 128-bit).
- Job generation is monotonic and nonzero. `open_session` and `issue` generate monotonic, never-reused `SessionId` and wire `job_id` identities (decimal strings) server-side; callers cannot supply or reuse them. A job retains exact wire identity, worker/session identity, a truly immutable deep-frozen `TemplateSnapshot` reference, exact `pre_pow`, allocated 8-byte `nonce8`, exact share/network difficulty, height, previous hash, issuance timestamp and lifecycle state.
- `TemplateSnapshot` objects are created only through `TemplateSnapshot::freeze(const Spec&)`, which copies all dynamic storage into a newly allocated const object with private const members, and are shared as `shared_ptr<const TemplateSnapshot>`; retaining pointers/spans into the source and mutating it (even across `freeze(std::move(spec))`) cannot change retained template fields, `pre_pow` or duplicate matching.
- `JobRegistry` and its allocator have a single-owner, serialized execution contract: all calls run on one owner event loop/thread, and future asynchronous verification must return results to that owner for settlement rather than mutating registry/job state concurrently. MP-001 adds no synchronization primitives or networking.
- Submission handling separates reservation from verification/credit: `begin_submission` returns `reserved` for a new proof identity (not acceptance); `settle_submission` records the verification outcome. Per-active-job replay state is bounded and never evicts reserved/accepted identities; at saturation the job retires fail-closed (`replay_saturated`) and must be reissued with fresh nonce/wire ID. Old work is never credited again.
- `Nonce8Allocator` and `JobRegistry` are noncopyable/nonmovable to prevent cloning allocation/identity state.
- `pre_pow` is retained exactly as `prefix || nonce8_le` (version-11 contract); the 4-byte search nonce is appended later by the miner and is not part of `pre_pow`.
- Nonce8 allocator values are `(epoch << 32) | sequence` encoded little-endian. Within an epoch the 32-bit sequence is unique and never wraps; exhaustion is explicit. Persistent restart recovery (MP-006) must persist epoch/next-sequence and use a fresh epoch after restart.
- Submission resolution requires exact session, wire ID type/text and height; an unknown or mismatched submission never falls back to the current job. Stale/duplicate/replay-saturation classifications are explicit and `reserved` is never proof acceptance.
- Job registry history, active sessions and per-active-job replay state are bounded; eviction produces explicit unknown/stale outcomes rather than unbounded growth. Generated monotonic identities are never reused after eviction or reconnect.
- MP-002 consensus invariants: 29-bit sorted 32-edge complete cycle; big-endian search nonce for graph keys vs little-endian serialized header nonce; 116-byte packed proof vs 128-byte header edges; exact 128-bit share/network comparison with zero/sentinel/overflow/sentinel rules; advertised share difficulty clamped `<= network_difficulty`; exact v11 template parsing with canonical varints and no hardcoded offsets; hashing blob must equal recomputed blob from parsed header/tree root/count/nonce8; full block candidate preserves original transaction body/hash list and yields distinct cycle digest, node PoW hash and canonical block hash; stale network candidates remain bound to original template and require future canonical-chain checks.
- MP-002-R1/R2 authority boundary: `settle_verification_receipt` and `construct_block_from_receipt` accept only opaque verifier-issued receipts, never a separately supplied request or mutable evaluation; registry-instance authority uses non-reusable `RegistryAuthority` markers (retained by receipts, no registry ownership/cycles), settlement verifies the live active job object identity, and mismatched/foreign/recreated/stale/saturated receipts fail closed without consuming reservations; stale candidates never regain ordinary share credit. Outstanding receipt ownership must be bounded by the future asynchronous owner lifecycle.
- MP-003 server invariants: explicit `connected -> unauthenticated -> authenticated -> active -> closing -> closed` lifecycle; login establishes a server-owned connection session and legacy labels are non-cryptographic; repeated login rejected; request IDs preserve exact type/text; push id `"Stratum"` is unsolicited and distinct from correlated responses; unsent older job pushes are dropped before newer pushes; template admission/current-template replacement retires/invalidates incompatible active jobs across sessions before ordinary share credit; marker-only loops use monotonic clocks; non-loopback/non-ephemeral/no-mock configs fail before bind; no live daemon candidate path exists.
- MP-003-R1 lifecycle/deadline invariants: persistent work-subscription intent is separate from current job eligibility; connected subscribed workers automatically receive fresh work after template unavailable/expiry or job-expiry recovery without polling; no duplicate subscriptions/pushes to closed or unauthenticated connections; same-job reuse preserves original monotonic issuance deadline; fresh monotonic deadline checks occur at poll wakeup, frame dispatch, getjobtemplate, admission, receipt settlement and pre-write boundaries; template deadlines authoritative; expired unsent pushes removed; expired jobs refused ordinary credit while stale network candidates remain canonical-check-gated; deterministic monotonic clock/test hooks provide exact-boundary owner-loop tests; wall-clock time never drives local expiry.
- MP-003 resource/verification bounds: bounded connections, authenticated sessions, framed pending input, per-connection/global output, requests/template events per owner iteration, auth/idle/job/template deadlines, replay entries/history/retained templates, per-connection/global verification windows including stale paths, per-iteration verification work with deferred backpressure, per-connection limited-reply burst allowance with read backpressure, outstanding receipt cap, sink capacity and protocol-error limit. Slow clients saturate/close in isolation; window saturation rejects explicitly then pauses reads after the finite burst; replay saturation retires/reissues fail-closed; sink capacity reports rejection rather than silent loss.
- MP-003 template validation boundary: `TemplateSnapshot::freeze` computes a sealed immutable `validated_` result once (canonical full-template reparse hashing/blob/tree/nonce8/metadata/prefix checks); `admit_block_template` returns only sealed validated snapshots; `JobRegistry::issue` checks the seal and cheap metadata instead of reparsing full templates per worker. No mutable alias, no weakened validation; adversarial tampered specs rejected.
- Candidate lifecycle stages remain distinct: discovered, locally verified, constructed, mock-sink admitted (MP-003); submitted to daemon, accepted by daemon and confirmed on chain never occur in MP-003. Mock dedup is bounded in-process only.
- Release gates still open (including durable global candidate dedup, canonical-parent validation, duplicate RPC suppression, unknown-outcome recovery, persistent submission receipts, live daemon/multi-tx/Boost qualification, Windows and physical mining qualification) are tracked in `docs/RELEASE-GATES.md`.
- Block lifecycle never treats daemon `submitblock` acceptance as chain confirmation, and never blindly retries a submission with an unknown outcome.

## Cross-platform notes

- Core library uses portable byte loads/stores and explicit little-endian encoding; it does not reinterpret host structs or use native-endian casts.
- No POSIX APIs are used in the foundation library. Future socket/platform code must be isolated in its own target.
- Windows MSVC build and behavior are unvalidated in MP-001; CMake includes MSVC warning flags, but no Windows qualification claim is made.
- Clock design: monotonic clocks for local elapsed durations, synchronized wall-clock timestamps for cross-host measurements; see `docs/PERFORMANCE.md`.

## Explicit non-goals for MP-003/MP-004/MP-005/MP-006

No live daemon or mainnet submission path (MP-004 has read-side mock RPC only; MP-005 has isolated mock submission only), no production/LAN/internet listener, no production authentication/TLS policy, no dashboard/monitoring HTTP service, no Observatory integration, no global canonical candidate reconciliation/durable dedup beyond MP-006 process-crash scope, no submitblock lifecycle, no packaging, no Windows qualification and no production cutover. Earlier MP-001/MP-002 offline non-goals remain recorded in their receipts.

## MP-005 block integrity, mock submission and reconciliation architecture

MP-005 extends the isolated architecture with four owner-loop/bounded-worker
components and one mock-only chain model (no live submission path):

- **Candidate authority** (`candidate_admission`): `CandidateAdmissionGate`
  consumes only the opaque MP-002 `VerificationReceipt` + constructed result and
  emits an opaque `AdmittedCandidate` after re-verifying registry authority,
  session/job/wire/template/nonce8/proof/network-target binding, exact block
  bytes, coinbase unlock rule, canonical block identity and optional expected
  mock-fixture hash. Public `CandidateRecord`/`ProofEvaluation` fields cannot
  authorize submission.
- **Bounded authoritative ledger + lifecycle controller**
  (`block_submission`): process-local candidate records keyed by exact canonical
  block hash, no-eviction dedup ledger, explicit `BlockLifecycle` states,
  duplicate/conflict detection, fresh eligibility re-evaluation at the actual
  submission boundary, bounded storage/unknown/reconciliation capacities,
  submission attempt evidence, unknown-outcome recording, at-most-once attempted
  submission and owner-loop reconciliation/organization state machine. The
  ledger/controller runs only on the server owner loop.
- **Isolated mock submission transport** (`block_submission`):
  `MockSubmissionTransport` is one bounded worker thread reusing the strict
  MP-004 native HTTP/1.1 client (`daemon_http`) with the exact official
  `submitblock` JSON-RPC request shape, bounded request/response/JSON/HTTP
  limits, exact request-ID correlation, monotonic deadlines, command/result
  queues cap 8/16, worker session/generation fencing and cooperative shutdown.
  It is separate from the MP-004 read-side bridge worker so delayed submission
  or reconciliation RPC cannot block node status/template polling. Isolation is
  enforced by `MockSubmissionConfig` validation (explicit mock mode, literal
  loopback IPv4, non-production port, canonical expected fixture hash) plus
  loopback checks in `daemon_http`; a CLI flag alone cannot enable real
  submission.
- **Owner-loop fairness and priority**: the server owner loop remains
  single-owner for registry/session/job/template/candidate state and never
  blocks on submission/reconciliation RPC. Each loop iteration drains bounded
  transport results, schedules at most one single-flight command alternating
  submission and reconciliation when both are due, and enforces owner deadlines
  with generation fencing. Miner frame dispatch/job broadcasts/template events
  continue during delayed RPCs; existing MP-004 bridge worker handles read-side
  polling independently. No additional worker beyond the single isolated mock
  submission worker was introduced; late results, shutdown and ownership
  boundaries are isolated-tested under TSan.
- **Deterministic mock chain** (`mock_chain`): isolated canonical/alternative
  block model with synthetic extension, same-height/lower-height/deep reorg,
  orphaned restoration, header-by-hash/height lookup, depth consistency and
  official coinbase unlock/maturity evaluation. It is test/mock infrastructure,
  not a consensus engine; C++ and Python mock RPC nodes check expected fixture
  bytes independently and keep request ledgers.
- **Operator-facing metrics**: `BlockLifecycleMetrics` separates cumulative
  event counters from current block-state/storage gauges and labels every
  output `measurement:"mock_block_lifecycle", mock:true`; exposed via
  `Server::block_lifecycle_metrics()/block_lifecycle_metrics_json()` and
  shutdown metrics output for future MP-009/Observatory consumption. Simulated
  blocks are never reported as mined mainnet blocks.

MP-005 preserves all prior layer boundaries, dependencies (no new third-party
library), retained-template memory accounting (controller original-template
references are included in aggregate snapshot accounting), single-owner
authority settlement and mock-only operational boundary. Durable candidate
dedup/submission receipts/unknown-outcome recovery remain MP-006; live daemon,
canonical-parent, multi-transaction fixture, Boost 128-bit daemon, Windows and
physical mining gates remain open/blocked/NOT RUN.

## MP-005-R1 submission authority and reconciliation integrity corrections

- **Structural mock isolation:** write-capable `submitblock` requests go only
  to the mock-exclusive `/mock_submitblock` route (never `/json_rpc`), which a
  genuine Swap daemon does not implement; read-only queries remain `/json_rpc`.
  The final transport boundary requires an opaque controller-issued
  `SubmissionPermit`, an independently pinned `ApprovedMockFixture` identity
  (canonical hash + exact serialized block digest/length; retained fixtures only)
  and exact canonical block bytes. Configurable hashes alone cannot approve
  submission. Fabricated commands, modified bytes, wrong identities and
  unapproved fixtures fail before any write.
- **Actual-transmission authorization:** `SubmissionAuthorizationGate` holds
  the owner-loop authoritative lease/epoch and per-attempt authorization fields
  (candidate identity/key/height/parent hash, exact difficulty, authority
  generation, deadlines, controller/transport lifetimes, attempt generation).
  The worker revalidates at dequeue, after TCP connect and immediately before
  the first write (atomically transitioning to transmission-started). Revoked,
  expired or shutdown-cancelled queued commands produce zero mock requests and
  `submission_not_sent`; cancellation after transmission begins remains
  conservative unknown. Deterministic barriers cover enqueue, dequeue,
  after-connect, pre-write and transmission-started boundaries.
- **Result authority/evidence:** every result including late acknowledgments
  binds controller/transport lifetime, session, candidate key/hash, attempt
  generation and operation; foreign/mismatched results leave lifecycle state
  unchanged and repeated acknowledgments are idempotent. HTTP transmission
  evidence preserves exact bytes sent on zero-byte/partial/complete/timeout/
  reset/cancel/response-timeout/malformed-ack paths; positive-byte partial
  failures are unknown, never zero-byte or definite rejection. Only documented
  unambiguous `submitblock` errors (`-1/-6/-7/-10`) or documented explicit
  `BUSY` non-acceptance establish rejection; generic errors, unexpected status
  and duplicate/already-known responses are unknown and reconciled without
  retry.
- **Coherent reconciliation/maturity rollback:** reconciliation is a bounded
  four-stage plan (initial info, exact hash+height header by hash, exact header
  by height, final fresh status consistency) with one overall deadline, exact
  hash/height checks including orphan responses, contradiction/stale-chain
  discard, observation classification and continued reconciliation for rejected/
  not-sent candidates. `block_maturity_revoked` rolls `matured -> confirmed`
  when a block remains canonical but chain height falls below official coinbase
  unlock height, with gauges/evidence/re-maturation.
- **Latched saturation/mining pause:** candidate storage saturation is latched
  when a verified candidate cannot be retained (including incoming bytes
  exceeding remaining cap while stored bytes remain below cap); existing
  admitted records and dedup identities are preserved, bounded
  `SaturatedCandidateEvidence` and diagnostics are emitted, and mining pause is
  enforced at new job issuance, existing-job reuse, template broadcasts,
  pending job pushes and ordinary share-credit eligibility while reconciliation
  continues. The latched policy has no automatic in-process unpause; crash-safe
  recovery remains MP-006.


## MP-005-R2 owner-to-worker authority revocation linearization

`BlockSubmissionController::apply_owner_authority` exposes a lightweight
owner-side gate update/revocation API that only updates the shared
`SubmissionAuthorizationGate` lease/epoch under its mutex (no RPC I/O, no
scheduling). Server authority transition paths invoke it immediately after
installing validated authority or withdrawing/expiring it and before logging
callbacks, sink reclassification, job retirement, template publication or the
next controller tick. This closes the owner-to-worker handoff race where an
already-observed tip/authority change had not yet reached `controller.tick`,
while keeping the owner loop nonblocking and linearizing revocation against
`try_begin_transmission`. Same-tip freshness refresh preserves lease epoch and
valid permits; restored authority uses a new epoch; started transmissions
retain conservative unknown semantics. Late submission results also require
stage 0 consistent with pending-result identity checks. R2 introduces no new
dependencies/workers and leaves all accepted R1 components intact.
