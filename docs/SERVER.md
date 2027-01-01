<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# MP-003 headless protocol server

MP-003 delivers the first functioning headless TST Swap MicroPool TCP server for
isolated development and qualification. It integrates the qualified framing,
JSON-RPC codec, immutable job/template model, exact integer arithmetic, CPU
Cuckaroo29s verification, authoritative verification receipts, duplicate-safe
settlement, block candidate construction, a deterministic mock template source
and a mock candidate sink.

**MP-003 is not a live pool, not production-ready and has no working live
daemon submission path.** It refuses non-loopback binds and non-ephemeral ports,
requires `--mock-mode`, accepts no daemon credentials, has no `submitblock` RPC
client and never contacts a node, miner or external service.

**MP-004 addendum:** an optional isolated loopback mock Swap RPC template source
(`--mock-rpc-port`, see [`DAEMON-BRIDGE.md`](DAEMON-BRIDGE.md) and
[`SERVER-CONFIGURATION.md`](SERVER-CONFIGURATION.md)) feeds the same headless
server through strict read-side RPC validation, immutable template admission,
freshness/outage/reorg fencing and bounded memory accounting. MP-004-R1 adds
independent tip-authority leases, owner-loop-enforced absolute authority/work
deadlines, priority/coalesced control-event handoff, fail-closed conflicting
template/candidate reclassification and explicit retained-vs-transient memory
budget scoping (strict combined peak memory remains OPEN for production).
MP-004-R2 additionally binds every authoritative work deadline to exact
immutable template identity/content digest so rejected, superseded or
mismatched status/template evidence cannot extend or resurrect another
template's work. It still has no live daemon access, production listener or
`submitblock` path.

## Selected networking architecture

The MP-001 architecture assessment re-evaluated three lightweight options before
implementation:

| Option | Assessment | Decision |
|---|---|---|
| **A. Native platform socket abstraction with a small single-owner poll event loop** | Minimal code and dependency surface, exact control of bounded buffers/timeouts/backpressure/partial reads/writes, portable POSIX + guarded Winsock branch, tiny binary, low idle CPU/RSS, no third-party license/provenance or network fetch, easy bounded event-loop reasoning | **Selected** |
| B. Standalone Asio or another established event-driven library | Mature portability and timers, but adds a large template/header dependency, provenance/version admission and a more complex async lifetime model for a personal loopback service | Rejected for MP-003; revisit only if self-written platform code becomes a reliability risk |
| C. Other minimal/auditable solution (libuv, blocking thread-per-connection, web framework, Electron/Node/cloud) | Additional dependency/provenance and/or unbounded thread/resource risks; heavy stacks contradict the headless lightweight mission | Rejected |

Implementation details:

- `include/tst/micropool/server.hpp`, `src/server.cpp`, `src/server_main.cpp`,
  `src/server_config.cpp`: single-owner event loop using nonblocking TCP sockets
  and `poll(2)` on POSIX, with a Windows `WSAPoll`/Winsock branch compiled under
  `_WIN32` (`WIN32_LEAN_AND_MEAN`, `WSAStartup`). MP-010D builds this branch
  natively with MSVC and passes essential Windows server/transport/owner-wake
  regressions; full MP-007B W-1..W-3 Windows qualification remains open.
- All connection state, framing decoders, template state, the job registry,
  the nonce8 allocator, verification windows, candidate sink calls and metrics
  are mutated only on the `Server::run()` owner loop. There are no worker
  threads, locks around registry state or async verification paths in MP-003.
- Timer decisions (`auth_timeout_ms`, `idle_timeout_ms`, `job_ttl_ms`,
  `template_ttl_ms`, verification windows) use `std::chrono::steady_clock`
  monotonic time. Wall-clock timestamps appear only in the existing
  informational `Job::issued_unix_ms` field.
- The event loop polls with at most a 20 ms idle timeout and computes nearest
  deadline wakeups for local timeouts. Idle CPU is therefore bounded by short
  nonblocking polls rather than busy waiting.
- Configure/build/test remain offline and fetch no dependencies. Production
  code adds no third-party library beyond the MP-001/MP-002 admissions.

## Server executable and configuration

`mp-micropool-server` is the headless executable. See
[`SERVER-CONFIGURATION.md`](SERVER-CONFIGURATION.md) for every flag, default and
validation rule. Essential properties:

- exactly one of `--mock-mode`, `--live-isolated` or `--mainnet` is required;
- mock/live-isolated: literal IPv4 loopback only (`127.0.0.0/8`, default
  `127.0.0.1`) and ephemeral port `0` only;
- mainnet (explicit opt-in): literal loopback default or deliberate RFC1918
  private LAN with `--allow-private-lan`, and an explicit persistent nonzero
  listening port;
- reports the actual bound port on stdout as a JSON line:
  `{"event":"listening","address":"127.0.0.1","port":<N>,"mode":"mock","daemon_submission":false}`;
- configuration/startup errors are explicit on stderr with exit code 2;
- SIGINT/SIGTERM request cooperative shutdown; active sessions are ended and
  client sockets closed; a final bounded metrics JSON line is written to stderr.

The executable loads only a retained historical fixture pair
(`swap-mainnet-<height>.txt` + `.block`) through the mock template source. It
does not implement a daemon RPC bridge. `mp-micropool-server --help` starts no
socket or work.

## Transport correctness

The qualified `FrameDecoder` is reused per connection with the configured frame
limit (default 16384 payload bytes excluding line terminator, optional CRLF).
The server handles fragmented reads, multiple frames per read, LF/CRLF, partial
socket writes, EOF/half-close, resets, empty/oversized frames, malformed JSON,
slow readers/writers and graceful shutdown:

- Reads are chunked and nonblocking. Decoded frames enter a bounded per-connection
  pending queue; a full queue closes that connection explicitly and increments
  `queue_saturation`.
- Writes use a bounded per-connection output deque and a bounded global output
  budget. Partial `send()` progress is retained with offsets. A slow reader that
  exceeds its queue limit is closed without affecting other clients; unsent
  queued job pushes are dropped before newer pushes are queued.
- Incomplete frames at EOF are never dispatched. Complete frames preceding a
  terminal frame error are processed before drain/close where possible.
- EOF performs a bounded output flush then closes; sockets errors/resets close
  immediately.
- Malformed complete JSON frames receive a bounded generic parse-error response
  (`id:null`, `-32700`) and count toward a per-connection protocol-error limit.
  Empty/oversized frames poison the decoder and close the connection.
- Per-iteration bounds cap template events, accepted frames/requests, per-
  connection requests and verification work. Remaining submit frames are
  deferred/backpressured to later iterations rather than unboundedly processed.

## Legacy protocol behavior on the server

The wire contract remains the legacy Swap MicroPool newline-delimited JSON-RPC
dialect documented in [`PROTOCOL.md`](PROTOCOL.md).

### Login

- `login` establishes a connection-bound server-generated `SessionId` via
  `JobRegistry::open_session`. Worker identity is the validated prefix before
  an optional exact positive 128-bit fixed-difficulty suffix; malformed suffix
  values are rejected by the strict parser.
- Successful reply matches the legacy shape and preserves the exact request ID
  type/text: `{"id":...,"jsonrpc":"2.0","method":"login","result":"ok","error":null}`.
- Repeated login on an already-authenticated connection is explicitly rejected
  with `-32504 "already authenticated"` and does not create/replace the session.
- Session limit / monotonic session identity exhaustion returns `-32508`.
- **Legacy login labels are not cryptographic authentication.** `login`/`pass`
  are opaque bounded labels for compatibility; no password verification, TLS,
  certificate or production authentication policy is implemented in MP-003.
  Production authentication/network exposure policy remains an open gate.

### getjobtemplate

- Requires an established session; otherwise `-32505 "not authenticated"`.
- Returns the exact current eligible active job when its template and clamped
  share difficulty match the current template; otherwise issues a new job with
  the server's monotonic decimal-string wire `job_id`, disjoint nonce8 and exact
  immutable template snapshot.
- No available template returns `-32506 "no job available"`. Local capacity or
  identity/nonce exhaustion returns `-32508 "unable to issue job"`.
- Correlated replies preserve the request ID exactly (`job_id` remains a string
  identity as generated by the registry; consumers must still distinguish
  numeric/string identities).
- Descriptor values are exact: `algo:"cuckaroo"`, `edgebits:29`, `proofsize:32`,
  `noncebytes:4`, exact `difficulty` (clamped `<= network_difficulty`), exact
  `height`, `job_id`, and exact `pre_pow` bytes including the pool nonce8.

### Job subscription, broadcasts and recovery

- Persistent **work subscription intent** is tracked separately from current
  job eligibility. An authenticated connection becomes subscribed when it
  requests work via `getjobtemplate` (even if no job is currently available,
  and before a temporary mining-pause `-32508` reply is returned). Subscription
  intent survives template unavailability, template expiry, individual job
  expiry and reversible mining pauses for the life of that connection/session;
  disconnect or session close ends it. It is a boolean, so repeated requests
  create no duplicate subscriptions, and a worker connecting during a pause
  receives fresh work when mining resumes.
- On an admitted new template, the server issues fresh jobs for every connected,
  subscribed, non-closing/non-closed session (both `active` and temporarily
  `authenticated` workers) synchronously on the owner loop and pushes them using
  the legacy unsolicited shape with string `id:"Stratum"` and
  `method:"getjobtemplate"`. No push is sent to closed/unauthorized/authenticated-
  but-never-subscribed connections.
- A subscribed worker automatically receives fresh eligible jobs after template
  unavailability -> recovery, template expiry -> recovery, individual job expiry
  -> new template, initial template unavailability -> recovery, or a temporary
  template publication rejection/invalid admission -> valid publication.
  Recovery does not require the miner to poll `getjobtemplate`.
- Unsolicited pushes are distinct from correlated request responses (which carry
  the request ID). Same-height replacement, height advancement, previous-hash
  change and mock reorg invalidate old active jobs across all sessions before
  old incompatible work can receive ordinary share credit.
- When several template events are drained in one owner iteration, unsent older
  job pushes are removed before newer ones are queued
  (`stale_job_pushes_dropped`), preventing stale queued pushes from replacing a
  newer job at the miner. If an older frame was already partially written, the
  newer frame follows it and the miner's latest job wins. Expired individual
  jobs also remove their unsent queued pushes before the write phase.

### Monotonic issuance deadlines

- The monotonic `active_job_issued_ms` deadline belongs to the original job
  identity. Repeated `getjobtemplate` reuse and duplicate-active publication
  reuse **preserve** that deadline; only genuinely new issued work with a fresh
  job identity/wire ID/nonce8 receives a new deadline.
- Deadline authority is refreshed with fresh monotonic time at owner-loop poll
  wakeup, pending-frame dispatch, `getjobtemplate`, submission admission,
  immediately before verification reservation and immediately before receipt
  settlement, plus the pre-write phase. Queued requests processed after a
  deadline cannot settle against an expired job.
- Template TTL deadlines remain authoritative across polling; local deadlines use
  `steady_clock` (or an injected monotonic test clock), never wall-clock offsets.
  Wall-clock time appears only in informational `Job::issued_unix_ms`.
- Job/template expiry retires jobs as expired (`stale_expired` for subsequent
  submissions), removes unsent job pushes, preserves subscription intent, and
  refuses ordinary share credit. Late network candidates remain constructible
  from their original immutable template/receipt with
  `requires_canonical_chain_check=true`, never as ordinary share credit.
- `ServerMonotonicClock` and `ServerTestHooks` provide deterministic owner-loop
  test seams (fake monotonic clock and pause hooks at frame-dispatch/template-
  dispatch boundaries); production callers use defaults and no hook callbacks.

### Submit

- Requires an established session; connection identity is server-owned and
  client-supplied session identity is never trusted. The server resolves only
  the active/historical job belonging to that connection's session with exact
  `job_id` type+text and exact `height`.
- Every admitted submission runs through the authoritative MP-002 pipeline:
  `begin_and_evaluate_submission` creates an immutable `VerificationReceipt`;
  settlement uses `settle_verification_receipt` only. Protocol handlers never
  call raw `JobRegistry::settle_submission`. Informational `ProofEvaluation`
  cannot authorize credit.
- Responses preserve compatible outcomes:
  - accepted share/candidate: `result:"ok"`, `error:null` only after
    authoritative settlement records an accepted verdict;
  - stale work/replaced job/unknown or mismatched binding: `result:"stale"`,
    `error:null`; no ordinary share credit;
  - duplicate proof identity: `error:{"code":-32503,"message":"duplicate"}`;
  - below share target: `-32501 "low diff"`;
  - structurally invalid proof/cycle/wrong hash: `-32502 "wrong hash"`;
  - not authenticated `-32505`; verification admission limited `-32507`.
- A verified network-target candidate is constructed and delivered to the mock
  candidate sink only from its genuine authoritative receipt. A stale network
  candidate may still be constructed/mock-admitted with
  `requires_canonical_chain_check=true` and never receives ordinary share credit.
- Replay saturation retires the job fail-closed (`stale_replay_saturated`),
  returns stale, and automatically reissues fresh work for the still-active
  session when a current template exists.
- `submit` response IDs match the exact request ID type/text; numeric and string
  request/job identities are never conflated.

## Immutable template admission and shared validation

MP-002 recorded that `TemplateSnapshot` validation reparsed full templates during
every job issuance. MP-003 addresses this safely at the immutable boundary:

- `TemplateSnapshot::freeze(const Spec&)` deep-copies all content into a private
  `const` object and computes a sealed `validated_` result once from the frozen
  content, including canonical full-template reparse, hashing-blob/tree/count,
  nonce8 placement, metadata and prefix checks.
- `admit_block_template` performs bounded parse/binding/admission validation and
  returns only a sealed validated immutable snapshot.
- `JobRegistry::issue` trusts only the sealed immutable snapshot flag and cheap
  metadata/share-difficulty checks; it no longer reparses the full template per
  worker/job. Caller-built invalid/tampered specs fail closed (`invalid_request`)
  and cannot forge the seal. There is no mutable alias to frozen content.
- Jobs share `shared_ptr<const TemplateSnapshot>` without per-worker block copies.
  Retained template history in the server is bounded by `max_retained_templates`;
  job history remains bounded by `max_history`.
- Exact job/template consistency remains checked at job binding/verification/
  construction. Adversarial tests cover mutated source specs, tampered full
  template blobs and invalid admissions. This is a correctness-preserving
  optimization; MP-007 performance qualification remains separate.

## Template source and mock events

`TemplateSource` is a clean abstraction; `MockTemplateSource` is the only MP-003
implementation (no daemon source). It supports bounded queued events for:

- initial template availability and new template at same height;
- height advancement, previous-hash changes and explicit mock reorganizations;
- template unavailability and template expiry;
- invalid template publication (rejected at admission, current template/jobs
  unchanged, `template_rejections` incremented).

The server owns one authoritative immutable current template and a bounded
retained snapshot history. A mock tip/reorg publication issues replacement jobs
for every active session on the owner loop (and calls `mark_reorg` when
requested) before the loop processes queued work, so incompatible old jobs are
retired/invalidated before ordinary share credit can be given. Invalid templates
are rejected without changing current state. The server records monotonic
publication-to-job-queue latency samples for mock publications (admission through
all replacement pushes queued); this is a development observation, not a
production/MP-007 latency claim.

## Verification execution model and admission limits

- Verification is bounded synchronous on the owner loop. Deadline refresh
  occurs before dispatch/reservation/settlement and before template publication
  notification/write boundaries. Recorded development observations show the pinned
  consensus fixture verification is a few milliseconds (see `docs/PERFORMANCE.md`
  and `docs/receipts/mp-003-r1/observations*.json`). Default per-iteration verification
  work is 1; additional submit frames are deferred/backpressured to later loop
  turns, so one client's share/submission flood cannot monopolize the loop.
- Admission limits are enforced before `begin_and_evaluate_submission` for both
  fresh and stale verification paths:
  - per-connection verification window (`verification_window_ms`,
    `max_verifications_per_connection_per_window`);
  - global verification window (`max_verifications_global_per_window`);
  - per-iteration verification budget (`max_verifications_per_iteration`);
  - per-connection limited-reply burst allowance
    (`max_limited_replies_per_connection_per_window`) before socket reads pause;
  - outstanding receipt cap (`max_outstanding_receipts`; synchronous receipts are
    scoped to one request and destroyed immediately after handling).
- Window saturation returns explicit `-32507 "verification limited"` without
  consuming a replay reservation. Bounded recovery occurs when the monotonic
  window advances. After the finite burst allowance, per-connection read
  backpressure pauses new frame reads and dispatch until the limiting window
  rolls; queued frames keep their order and the connection is not closed.
  Terminal socket events remain handled without poll spinning while reads are
  paused: an abrupt reset closes promptly and frees the slot, while a graceful
  peer FIN drains already-queued frames in order (and any unread frames after
  the window rolls) before closing. Tests cover invalid-submission flooding,
  stale proof flooding, per-connection isolation, burst backpressure, abrupt
  reset, graceful half-close, global saturation recovery and replay saturation.
- No worker threads are introduced; TSan qualification is therefore not
  applicable to production server code (test threads exist only in the harness).
  Async verification remains unnecessary for MP-003 and, if introduced later,
  must preserve the owner-thread registry/allocation authority and bound receipt
  ownership.

## Candidate sink and lifecycle distinction

`CandidateSink` is an isolated abstraction; MP-003 implements only
`MockCandidateSink`, a bounded deterministic in-process sink. It never calls
`submitblock` and has no daemon RPC code.

Stages remain distinct in code, metrics and logs:

1. **Candidate discovered** — authoritative receipt evaluated a genuine
   `network_block_candidate` outcome.
2. **Candidate verified** — verified construction/binding checks succeeded.
3. **Candidate constructed** — exact full block bytes and cycle/PoW/block hashes
   produced via `construct_block_from_receipt`.
4. **Candidate admitted by mock sink** — `MockCandidateSink::admit` accepted it
   (deduplicated by canonical block hash + PoW hash within bounded capacity).
5. **Submitted to daemon / accepted by daemon / confirmed on chain** — **never
   occur in MP-003.**

Mock sink capacity saturation increments `mock_sink_capacity_rejections` and logs
a warning rather than silently discarding verified work. Bounded in-process
duplicate suppression is mock-only; durable candidate dedup, canonical-parent
validation, duplicate RPC suppression and unknown-outcome recovery remain
MP-004..MP-006 gates.

## Resource and abuse bounds

Every bound is configurable and validated (see `SERVER-CONFIGURATION.md`):

- connections, authenticated sessions, frame bytes, read chunk bytes;
- per-connection pending frames and output bytes plus global output bytes;
- requests/iteration, requests/connection/iteration, template events/iteration;
- auth/idle timeouts, local job/template TTLs;
- per-job replay entries, job history, retained templates;
- verification per-connection/global window, per-iteration budget, outstanding
  receipts;
- candidate sink capacity and protocol-error limit.

Saturation behavior is explicit: input/output queue overflow closes the
offending connection (slow-client isolation); per-iteration verification
exhaustion backpressures/defer subsequent submits; window saturation rejects
explicitly with bounded recovery; replay saturation retires/reissues the job
fail-closed; candidate sink saturation records rejection/warning.

## Logging and metrics

Minimal structured diagnostics use a bounded callback sink (executable writes
JSON lines to stderr; default verbosity `warn` avoids high-volume routine logs).
No raw passwords, wallet secrets or full submission payloads are logged.
`ServerMetrics` keeps semantically distinct counters: connections, active/authed
sessions, jobs issued/broadcast/expired/invalidated, accepted/rejected/stale/
duplicate/mismatched submissions, timestamp-refresh predecessor credits/
expirations (MP-008D1), verification work/limited/deferred, queue
saturation/high-water marks, template admissions/rejections/publications/
unavailable/expired, candidate discoveries/verified/constructed, mock sink
admissions/duplicates/capacity rejections, transport/protocol errors, auth/idle
timeouts, and monotonic mock publication-to-job-queue latency samples. Timeout
counters increment exactly once per closed connection (MP-008D1 O-3). No
dashboard, HTTP monitor or Observatory endpoint is exposed in MP-003.

## Boundaries and non-goals

MP-003 remains isolated: CPU-only, loopback ephemeral TCP, historical fixtures,
mock template/candidate sources, no live daemon, no mainnet submission, no
production listener, no miner/coordinator modification, no GPU workload, no
public deployment. Production authentication/network exposure, live daemon
bridge, chain confirmation, durable persistence, observatory/dashboard and
performance/endurance qualification remain later milestones/gates.


## MP-005 block lifecycle metrics hook

`Server` exposes `block_lifecycle_metrics()`,
`block_lifecycle_metrics_json()` and `block_candidate_snapshots()` (safe after
`run()` like `metrics()`), plus shutdown `block_lifecycle_metrics` output
labeled `mock_block_lifecycle`/`mock:true`. The authoritative candidate ledger
and submission/reconciliation controller run on the single-owner server loop;
existing `accepted_shares`/`stale_shares`/`duplicate_submissions` accounting and
mock sink metrics remain distinct from daemon accepted/confirmed/matured block
counters. MP-008D1 adds cumulative `alternative_proofs` for valid alternative
proofs sharing a canonical block identity (first candidate preserved, no second
submission) and deduplicates the mock sink by canonical block hash. No
CLI/dashboard/Observatory service is added (MP-008/MP-009).

## MP-005-R1 server pause/resume behavior

When authoritative candidate storage saturation latches, active jobs are
retired, unsent job pushes dropped, repeated `getjobtemplate` and template
broadcasts are explicitly rejected/skipped (legacy protocol receives server
capacity error `-32508` with `mining paused: candidate storage saturated`
because it cannot express a native pause), and ordinary share credit is denied
for any residual/expired work. `Server::block_saturation_evidence()` exposes
bounded rejected-candidate evidence after `run()`; reconciliation of admitted
candidates continues while paused. No automatic in-process recovery/unpause is
provided in MP-005-R1 (process restart loses in-memory state; MP-006).
