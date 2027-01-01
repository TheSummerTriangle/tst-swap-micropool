<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# MP-004 daemon bridge and authoritative template lifecycle

MP-004 adds the **read-side** Swap daemon architecture: bounded status/template
polling, strict RPC response validation, exact wide-difficulty parsing,
authoritative template admission, immutable template lifecycle, job
invalidation/recovery, generation fencing, bounded aggregate template memory,
mock candidate parent-eligibility reasoning and machine-readable bridge
telemetry.

**Scope boundary:** MP-004 is isolated mock-RPC/loopback infrastructure only.
It does not contact a live Swap node, does not bind a production listener and
contains **no enabled `submitblock` path**. MP-005 submission lifecycle is not
implemented. Mock chain reconciliation is not qualified live canonical-chain
reconciliation.

## Selected RPC transport architecture

MP-004 evaluated three lightweight options:

| Option | Correctness / dependency / portability / operation | Decision |
|---|---|---|
| **A. Minimal native nonblocking HTTP transport in an event loop** | No dependency, but a full incremental HTTP state machine coupled to the owner loop adds subtle cancellation/partial-framing/lifecycle risk and can still let a slow socket state machine complicate miner-loop work | Not selected |
| **B. Established lightweight HTTP client library** | Mature TCP/TLS handling, but adds third-party provenance/license admission, build/network-fetch and version surface; TLS/auth are not part of MP-004 | Not selected; revisit for production if needed |
| **C. Bounded dedicated RPC worker + narrow strict native HTTP/1.1 client + owner-loop immutable handoff** | Owner loop never performs RPC I/O; one bounded worker executes single-flight strict HTTP/JSON/template validation; results cross a bounded immutable envelope queue; owner loop applies generation/authority fencing and emits events | **Selected** |

Implementation:
- `include/tst/micropool/daemon_http.hpp`, `src/daemon_http.cpp`: narrow
  native nonblocking/loopback HTTP/1.1 POST client with monotonic deadlines,
  partial read/write loops, poll slices for cancellation and strict framing. It
  intentionally is **not** a general-purpose HTTP client: one request per TCP
  connection (`Connection: close`, no reuse), `Content-Length` required,
  chunked transfer/compression/unsupported content types rejected explicitly,
  bounded headers/body and no TLS/HTTP proxy redirect support. This avoids an
  incomplete general-purpose HTTP implementation while keeping dependencies zero.
- `include/tst/micropool/daemon_rpc.hpp`, `src/daemon_rpc.cpp`: request builders,
  bounded yyjson parsing with a fixed pool arena and independent structural
  validation, exact wide-difficulty parsing, RPC schema validation and
  full-template admission via the MP-002/MP-003 `admit_block_template` seal.
- `include/tst/micropool/daemon_bridge.hpp`, `src/daemon_bridge.cpp`:
  - `DaemonBridge`: dedicated worker thread, bounded command queue (capacity 1)
    and bounded result queue (capacity 4), single active network transaction,
    cooperative stop/cancellation, no registry/template/settlement access.
  - `DaemonBridgeState`: single-owner deterministic state machine for polling,
    deadlines, freshness, fencing, transitions and telemetry; all mutation occurs
    on the server owner loop.
  - `DaemonTemplateSource`: `TemplateSource` adapter that polls worker results
    and state on the owner loop and delivers immutable snapshots/events into the
    existing server loop without blocking it.
- Production dependencies remain unchanged (`tst_micropool_yyjson` and
  `tst_micropool_blake2` plus platform socket system headers). Python mock/test
  scripts use standard library only. ThreadSanitizer is applicable and passes
  the full suite with no diagnostics (see receipts; see limitations below).

### Threading and single-owner invariants

- The worker only reads an immutable copied config, executes one HTTP/JSON/
  template validation operation at a time and posts an immutable
  `RpcResponseEnvelope`. It never mutates `JobRegistry`, templates, candidate
  state or metrics.
- The server owner loop owns all authoritative state: `DaemonBridgeState`,
  `Server` connection/session/job/template/verification/candidate state and all
  event admission. The worker result queue is mutex-protected and bounded;
  `DaemonBridge::drain_results` moves envelopes to the owner.
- Worker templates are validated once into private-const immutable
  `shared_ptr<const TemplateSnapshot>` objects using the MP-003 sealed snapshot
  architecture; envelopes carry only immutable snapshots, never mutable
  registry references.
- The owner loop checks every envelope against bridge instance session ID,
  in-flight request generation/operation, monotonic deadline and stopping state
  before any state transition. Late/stale/superseded/shutdown envelopes are
  discarded with explicit counters.
- Worker shutdown is cooperative: `begin_shutdown()` on the owner loop fences
  late results, clears pending events and sets the atomic stop flag; the HTTP
  poll loop cancels within its short poll slice and the worker joins in
  `DaemonBridge` destruction. `Server::run` calls `begin_shutdown()` before its
  final bounded client flush.

## Configuration and isolated mock mode

`DaemonBridgeConfig` (defaults):
- `host = 127.0.0.1` (literal loopback IPv4 only), `port` required nonzero;
- `wallet_address` required bounded printable label (public receiving address
  in a future live phase; synthetic `mock-wallet-address` in tests; never a
  private key; never logged by bridge/server telemetry);
- `reserve_size = 0` (0..255), `extra_nonce` not sent;
- `tip_poll_interval_ms = 500`, `template_poll_interval_ms = 500`,
  `request_timeout_ms = 1000`, `connect_timeout_ms = 500`,
  `status_stale_ms = 2000`, `template_freshness_ms = 5000`,
  `outage_invalidate_ms = 3000`, `retry_initial_ms = 100`, `retry_max_ms = 2000`;
- parser/memory bounds: `max_rpc_response_bytes = 4 MiB`,
  `max_json_arena_bytes = 8 MiB`, `max_http_header_bytes = 16 KiB`,
  `max_http_header_lines = 128`, `max_http_header_line_bytes = 8 KiB`,
  `max_json_depth = 16`, `max_json_tokens = 2048`, `max_json_fields = 96`,
  `max_pending_events = 32`, `max_pending_template_bytes = 8 MiB`.

Validation rejects non-loopback hosts, zero ports, blocked production/default
service ports (`14650`, `14651`, `19950`, `29950`, `39950`), empty wallet labels,
reserve_size >255, zero intervals/freshness windows, non-monotonic retry bounds,
inconsistent size bounds and unbounded maxima.

The headless executable optional mock-RPC source:
```sh
./build-mp004-release/mp-micropool-server --mock-mode \
  --bind 127.0.0.1 --port 0 \
  --mock-rpc-port <ephemeral-loopback-port> \
  --mock-rpc-wallet-address mock-wallet-address \
  --tip-poll-interval-ms 50 --template-poll-interval-ms 50 \
  --log-level info
```
Still requires `--mock-mode`; still binds only loopback ephemeral port 0 and
reports `daemon_submission:false`. A nonzero mock RPC port selects
`template_source:"mock_rpc_bridge"` instead of the retained fixture source.
No live daemon option exists.

## Strict bounded parsing and validation

Limits are explicit and fail closed:
- HTTP headers: total header bytes, line count, line bytes, CRLF/blank-line
  framing, status 200 only, exactly one `Content-Length`, required
  `Content-Type: application/json` (optional `charset=utf-8`), no
  `Transfer-Encoding`, no non-identity `Content-Encoding`, no trailing bytes;
  truncated/oversized/malformed responses rejected. Partial connect/send/read
  loops use monotonic deadlines and cancellation.
- JSON: fixed pool arena (`max_json_arena_bytes`), bounded body
  (`max_rpc_response_bytes`), duplicate keys rejected at every level, max depth
  `16`, tokens `2048`, fields/object `96`, generic string/raw-number bounds,
  UTF-8/JSON strictness, root object and exact response schema (unknown fields
  rejected, required fields/types checked, error object strictness).
- RPC envelope: `jsonrpc == "2.0"`, exact string `id` equality (numeric ID or
  type/text mismatch rejected), result XOR error, bounded int64 error code and
  message length; JSON-RPC errors are distinguished from transport/HTTP/JSON/
  schema errors by category.
- Integers: exact raw decimal lexemes for uint64/uint32; no floating point,
  fractions/exponents/negatives/leading zeroes/overflow rejected; hex hashes
  require 64 canonical lowercase chars; wide difficulty canonical `0x` lowercase
  hex with no leading zeroes; blobs bounded to 1 MiB template / 251-byte hashing
  blob and strict hex decoding; unsupported encodings rejected explicitly.
- Template response validation: status/OK/BUSY, untrusted, height >0, wide
  difficulty consistency, reserve/reserved_offset bounds, prev hash, full
  template parsing and hashing-blob/tree-root/count/nonce8/metadata consistency
  through `admit_block_template`; no prefix-only path.
- One bounded outstanding protocol request at a time (single-flight globally,
  which is stricter than one per operation), command queue cap 1, result queue
  cap 4, pending event counts/bytes bounded and coalesced; deadline/timeout
  checked on both worker socket and owner clock (owner deadline authoritative).
- Retry: exponential backoff between `retry_initial_ms` and `retry_max_ms` with
  one attempt at a time and no immediate retry loop; measured bounded attempts
  during outage.

Error detail strings are short category descriptions; raw bodies, wallet
configuration, endpoint credentials and unnecessary payloads are never logged
or included in telemetry. Template IDs are content-derived `swapd-<keccak256>`.

## Daemon state machine

`DaemonSyncState`: `disconnected`, `connecting`, `unavailable`,
`unsynchronized`, `synchronizing`, `ready`, `degraded`, `stopping`.

- `connecting`: initial or reconnect status attempt in progress.
- `disconnected`: transport failure/outage with no retained template (or after
  sustained outage threshold).
- `unavailable`: daemon reachable but cannot provide trustworthy work (offline,
  untrusted/error/malformed status, template missing/invalid, or chain
  verification failed).
- `unsynchronized`: trusted status reports `height < target_height`, or
  `target_height == 0` without proof of a synchronized node (offline, zero top
  hash, or no connected peer); `synchronizing` when height progresses toward
  target. `target_height == 0` is accepted when the daemon is online, reports a
  positive height and nonzero top hash, and has at least one connected peer
  (official v3.4.1 leaves the sync target at 0 when a peer reports the same top
  height), or for an explicitly opted-in isolated single-node testnet/fakechain
  daemon. Current work is invalidated immediately; templates are not requested
  while unsynchronized.
- `ready`: fresh trusted synced status + fresh authoritative template matching
  status height/parent/difficulty.
- `degraded`: previously ready work retained under brief RPC failure/staleness
  within explicit outage/freshness thresholds, or pending ancestry verification.
- `stopping`: shutdown fencing; late results are discarded.

Status/readiness is never inferred from HTTP/JSON success alone: the bridge
checks status fields, difficulty consistency, offline/untrusted/height-vs-target
indicators, connected-peer evidence for zero-target status, template-status
consistency and `getblocktemplate` OK vs BUSY/error. Zero-target acceptance does
not bypass status freshness or the tip-authority lease.

**MP-011B automatic suspension and recovery.** The existing fail-closed
lifecycle above already suspends new work on daemon loss or loss of
synchronization and resumes it automatically: unsynchronized, offline,
core-BUSY, missing-peer (no connected peer, independently of target height),
untrusted, malformed or conflicting status invalidates the current
template/work immediately; a sustained outage invalidates at
`outage_invalidate_ms`; template
polling stops while unsynchronized and status retries stay on the configured
cadence or bounded exponential backoff. On fresh trusted synchronized status
plus a matching fresh template, subscriptions receive fresh jobs without miner
polling. Brief degraded grace, hard work deadlines, candidate preservation and
persistence safeguards are unchanged; no new mining pause latch was added, so
healthy slow block production (a live peer and unchanged tip) is not paused and
existing storage-saturation pause semantics remain separate. `classify_daemon_status()`
derives `synchronized`, `synchronizing`, `missing_peers`, `daemon_unavailable`
or `unsynchronized` from the same predicate as `daemon_status_synchronized()`;
bridge telemetry also reports `sync_reason`, `outgoing_connections` and
`incoming_connections` for console status distinction.

## Polling, deadlines, freshness and recovery policies

- Scheduling is owner-loop driven with monotonic millisecond deadlines. Status
  and template polls are periodic (`tip_poll_interval_ms`,
  `template_poll_interval_ms`), globally single-flight. An authoritative tip
  change schedules a template poll immediately rather than waiting for the next
  steady interval; this is the adaptive scheduling policy (no production latency
  claim; no notification API assumed).
- Independent freshness is tracked for: node status (`status_observed_ms`),
  observed tip (`tip_observed_ms`, exposed as `tip_age_ms`), authoritative tip
  authority (`tip_authorized`/`tip_authority_deadline_ms`), current template
  (`template_observed_ms`/`template_age_ms`), hard work lifetime
  (`work_deadline_ms`), in-flight RPC (`started_ms`/`deadline_ms`), and worker
  jobs (existing MP-003-R1 monotonic issuance/TTL deadlines preserved).
  Freshness is strict: a lease is valid only while `now < deadline`.
- The authoritative tip has its own lease tied to trusted, synchronized, fresh
  node status (`status_stale_ms`), independent of template availability. A
  template refresh or retained template cannot keep the tip authoritative or
  restore it after the status lease expires. Tip withdrawal emits an explicit
  authority transition (`tip_withdrawn`/`authority_state`, reason
  `status_stale`) and reclassifies retained candidates fail-closed without
  requiring template invalidation. Mining work may remain under degraded grace
  only until its separate hard `work_deadline_ms` (`min(template freshness,
  outage_invalidate_ms)`); the server enforces absolute
  `tip_authority_deadline_ms` and `work_deadline_ms` on the owner loop at poll
  wakeup, event drain, dispatch, job issuance/submission, candidate
  construction and pre-write boundaries, independent of event arrival. Work
  deadline expiry clears the current template and retires active work.
- Successful ancestry header verification requires the supporting status lease
  to still be fresh (`now < status_stale_ms`); a matching request generation
  with expired status is rejected as stale, does not restore authority and
  requires a fresh status inquiry (and retry of verification as needed).
- A successful template response extends `template_observed_ms` only when it is
  associated with the current status generation, status is trusted/fresh/synced
  and the template's height/parent/difficulty match that authoritative status.
  A repeated template response without fresh authoritative status is rejected as
  stale and does not extend useful lifetime. Identical authoritative refreshes
  update freshness without reissuing jobs.
- Policies:
  - **Brief RPC timeout / missing response:** clear in-flight, enter
    `degraded` retaining current template/work only within explicit
    freshness/outage grace, exponential bounded backoff; no invalidation until
    a threshold expires. Tip authority still expires at `status_stale_ms`
    independently of retained work.
  - **Sustained outage:** at `outage_invalidate_ms` without trusted status (or
    template freshness expiry), invalidate current template/work globally,
    preserve work subscriptions, continue bounded retry; recovery requires fresh
    status and fresh authoritative template; fresh jobs are pushed automatically.
  - **Invalid template response:** rejected, `template_invalid` event emitted to
    server rejection metrics, no template replacement and no freshness
    extension; current work remains only until its existing freshness/outage
    deadline (or an incompatible tip observation), then invalidates.
  - **Valid but conflicting template evidence:** a validated template whose
    height/parent/difficulty contradicts the authoritative status immediately
    fails closed: tip authority and current template/work are withdrawn and a
    `template_invalid` event with `unknown_parent_ancestry` is emitted; fresh
    status and template are required before restoration. Matching template
    refreshes do not extend the status/tip lease.
  - **`getblocktemplate` BUSY / unsynchronized / offline / untrusted / invalid
    status response:** immediate fail-closed invalidation/no work; unsynchronized
    and synchronizing states are explicit; no scanning/guessing.
  - **Stale/late/out-of-order responses:** fenced by instance session ID,
    request generation/operation and owner deadline; discarded with counters;
    never restores an older tip/template. Responses during shutdown discarded.
  - **Daemon restart/disappearance:** connection reset/refusal/timeout/outage
    invalidates at threshold; on return/reconnect fresh status/template
    re-establish work; lower/same-height parent changes require ancestry
    verification; reconnect count and retry counters are recorded.
  - **Template recovery:** fresh authoritative template publishes and server
    pushes fresh eligible work to every subscribed worker without miner polling.

## Template freshness ownership and exact work-lease binding (MP-004-R2)

Freshness ownership is explicit and layered; these are not interchangeable:

- **Worker-side validated template:** the dedicated RPC worker parses and
  validates a daemon response once via `admit_block_template` into a sealed
  immutable `TemplateSnapshot`. Worker validation establishes template validity
  only; it does not admit the template into the server, does not publish jobs
  and does not own an authoritative work lease. Its snapshot travels in a
  publication event and may be rejected, dropped or superseded before owner
  admission.
- **Owner-side admitted template:** the server owner loop accepts a pre-admitted
  snapshot only after identity/metadata/tip checks and retained-memory budget
  admission. Only this accepted `current_template_` may authorize jobs, shares
  or candidate parent checks. A rejected template (for example
  `aggregate_template_memory_budget_exceeded`) leaves the previous admitted
  template and its work lease unchanged.
- **Current distributed work:** jobs/sessions reference the exact immutable
  `current_template_` snapshot; work is retirable/expirable independently of
  candidate evidence preservation.
- **Template-specific freshness:** the bridge tracks
  `template_observed_ms_` for its last worker-validated template fingerprint.
  Every authoritative work deadline is paired with an exact
  `TemplateLeaseIdentity{template_id, content_digest}`. `content_digest` is a
  keccak-256 digest of every immutable field compared by
  `TemplateSnapshot::same_content()` (including template ID, metadata,
  pre-PoW prefix and full parsed template bytes); `template_id` remains the
  content-derived RPC identifier.
- **Independent node-status freshness:** `status_observed_ms_` and the
  status-staleness/outage windows authorize the node/tip leases and bound the
  outage component of work lifetime; they are independent of template flags.
- **Tip authority:** `tip_authorized`/`tip_authority_deadline_ms` is the
  separate tip-candidate eligibility lease tied to fresh trusted synchronized
  status (`status_stale_ms`), independent of template availability/work grace.
- **Hard work deadline:** `work_deadline_ms = min(template freshness,
  outage_invalidate_ms)` authorizes degraded-grace mining work only for the
  exact template identity carried with it.

Owner-side lease rules (MP-004-R2):

1. A publication/refresh event's optional work deadline and lease identity must
   both be present or both absent and the identity must exactly match the
   publication snapshot; otherwise admission/refresh fails closed with
   `authoritative_work_lease_template_mismatch`. On admission or identical
   refresh, the server stores the deadline and exact lease identity alongside
   the admitted current template.
2. Status-only/authority/control events (`tip_changed`, `tip_withdrawn`,
   `authority_state`) may update the existing work deadline only when the
   server currently has an admitted template whose exact
   `TemplateLeaseIdentity` matches the event's lease identity. A matching
   status-only refresh therefore refreshes only the appropriate template's
   lease (still bounded by that template's freshness/outage policy).
3. An identity mismatch (for example B's freshness after the server rejected B
   under its retained budget) never transfers freshness to template A. The
   original valid A deadline and lease are preserved unchanged, the mismatch is
   counted in `work_lease_identity_mismatches`, and a `work_lease_ignored` log
   with reason `identity_mismatch` is emitted.
4. A status-only event cannot create a lease with no current admitted template
   (`no_current_template`) or resurrect work whose existing deadline has already
   expired (`work_already_expired`); these are logged and ignored. Only a fresh
   admitted template publication/refresh can establish new work.
5. Superseded/dropped bridge publications cannot renew unrelated work: a
   control event that supersedes a pending template publication keeps the
   bridge's current lease identity (`template_id` + `content_digest`), which is
   checked against the owner's current template exactly as above. Queue
   coalescing preserves the authoritative work-deadline/identity pair.
6. Existing identity/metadata/tip checks, generation fencing, immutable
   snapshot validation, original-template candidate preservation and receipt-only
   settlement are unchanged; no strict combined peak-memory claim is added.

## Generation and authority fencing

Every RPC command has:
- `session_id`: unique bridge instance identity (monotonic process counter),
- `generation`: monotonic per-state request counter,
- `request_id`: `"mp004-<session>-<generation>-<op>"` used as the exact JSON-RPC
  string ID,
- operation and associated status generation for template requests,
- monotonic start/deadline timestamps.

The owner loop accepts a response only if the bridge is not stopping, session ID
matches the current bridge instance, an in-flight request exists with exact
generation and operation, and `now < deadline`. Otherwise it increments
`superseded_instance_responses`, `stale_responses`, `late_responses` or
`shutdown_discarded_responses` and ignores the payload. A request ID is never
treated as chain/template identity; template identity is content-derived and
chain identity is parent-hash/height/difficulty plus ancestry checks.

## Authoritative template admission and chain/template lifecycle

The worker validates each template response with `admit_block_template` exactly
once into a sealed immutable `TemplateSnapshot` (full version-11 parse, hashing
blob consistency, tree root/count, nonce8 placement, coinbase height, previous
hash, metadata, nonzero exact difficulty, full body preserved). The server
verifies the pre-admitted snapshot identity/metadata and applies the authoritative
tip compatibility check before publishing; mock/raw sources still use the same
admission function on the owner loop. Multiple workers share the immutable
snapshot pointer; no per-worker block copy or prefix-only path exists.

Chain/template transitions (detailed in
[`TEMPLATE-LIFECYCLE.md`](TEMPLATE-LIFECYCLE.md)):
- identical template → authoritative freshness refresh, no job reissue;
- same-parent new template → new jobs supersede same-height old jobs;
- normal height advancement → height-advanced invalidation/new jobs;
- same-height parent change / lower-height chain transition → header ancestry
  verification via `getblockheaderbyheight(height-1)` (matching hash, height,
  non-orphan); old jobs retired as reorg immediately; fail closed if
  unverifiable;
- unknown ancestry → reject template, clear/no work, fail closed;
- explicit reorganization → confirmed reorg transitions and mock source reorg
  flag; official RPC has no explicit reorg signal;
- template unavailability → clear current template, retire jobs, preserve
  subscriptions, recover automatically on trustworthy work.

## Control-event priority and bounded handoff

`DaemonTemplateSource` advances time-based authority/work deadlines on every
`poll()`, even while queued events are waiting, before draining worker results
or popping a handoff event. `BridgeEventQueue` (`max_pending_events`,
`max_pending_template_bytes`) preserves control correctness under pressure:
- authority/control events (`tip_changed`, `tip_withdrawn`, `authority_state`,
  `unavailable`, invalidating `template_invalid`) have priority over work
  events and are coalesced into one pending authoritative outcome that cannot
  be rejected because template publish/refresh events filled the queue;
- incoming authority/control events supersede obsolete pending template publish
  events (counted as `pending_event_superseded`), so stale work events cannot
  be delivered ahead of a newer authority withdrawal;
- queued template snapshot events consume bounded event/byte capacity
  (`max_pending_template_bytes`, event count); when over capacity, the oldest
  queued work event is replaced/evicted fail-closed rather than dropping
  control events, and non-snapshot work events that cannot fit are explicitly
  rejected;
- priority coalescing increments `pending_event_overflows`/`superseded` as
  applicable; telemetry also exposes pending template bytes/high-water and
  pending event rejections.

## Bounded aggregate retained-template memory (MP-004-R1 Option B scope)

Unique immutable template storage retained on the server owner loop is
accounted across:
- current published template;
- retained template cache deque (`max_retained_templates`);
- all live and retired jobs in `JobRegistry` (bounded history);
- mock candidate records' original-template references;
- verification receipts are bounded-synchronous and reference the job/current
  template already accounted for (no persistent receipt retention in MP-004).

`TemplateSnapshot::retained_bytes()` counts object plus dynamic capacities.
`ServerConfig::max_aggregate_template_bytes` (default 32 MiB) caps the unique
sum of these admitted/retained immutable snapshots. Admission behavior:
1. identical authoritative refresh reuses the current snapshot (no new unique
   storage);
2. if projected unique bytes exceed budget, trim only the unused retained
   template cache deque and then the oldest **retired** job-history entries
   (explicit `template_retained_history_evictions` metric). Never evict active
   jobs, verification/current state, candidate sink records or retained
   candidate original templates;
3. if still over budget, reject admission fail-closed
   (`template_memory_budget_rejections`, `template_rejected` log) without
   weakening replay protection or original-template candidate integrity.

Bridge transient storage is **not** counted in that retained budget. MP-004-R1
scopes the budget claim explicitly (Option B) and bounds/reports transient
classes separately:
- RPC worker response buffer: `max_rpc_response_bytes` (default 4 MiB);
- JSON parsing arena: `max_json_arena_bytes` (default 8 MiB);
- pending template events: event-count bound `max_pending_events` and snapshot
  bytes `max_pending_template_bytes` (default 8 MiB), with control-event
  priority/coalescing described above;
- worker result queue: capacity 4 immutable result envelopes (single-flight
  worker, one validation snapshot per request);
- reported conservative per-worker transient allowance
  `worker_transient_bound_bytes = max_rpc_response_bytes +
  max_json_arena_bytes + 32 * max_block_template_bytes`, covering response/
  parse/admission copies and one worker handoff allowance;
- mock candidate records: `candidate_record_bytes` and
  `candidate_record_bytes_high_water` report serialized block + hashing-blob
  bytes of admitted records; their original-template references are already
  included in the retained snapshot budget.

These are enforced/resource-class bounds and post-admission accounting, not a
claim of strict combined peak process memory across all transient classes.
Strict aggregate peak memory enforcement across retained and transient classes
remains an **OPEN production release gate**. Tests cover budget rejection
preserving active work, retired-history eviction allowing recovery while old
evicted work fails closed and active replay remains protected,
candidate-record snapshot retention preventing eviction, and combined small
retained/transient/event budgets preserving refresh, fail-closed rejection and
recovery. `aggregate_template_bytes`,
`aggregate_template_bytes_high_water`, `unique_templates_accounted` and
high-water are recorded in metrics/receipts. Production sizing/endurance and
multi-tx template measurements remain later qualification work; no strict total
peak bound is claimed.

## Candidate eligibility model (mock/read-side only)

`CandidateRecord` distinguishes:
1. `independently_verified` — genuine verifier receipt outcome
   `network_block_candidate` with valid cycle/target;
2. `correctly_constructed` — exact full-block construction from the receipt
   matched cycle/PoW/block identities;
3. `parent_eligibility`:
   - `current_parent_eligible`: candidate height equals authoritative tip
     height, previous hash equals authoritative top hash, source job active and
     template is current (mock canonical parent check; no live submit permission);
   - `same_parent_superseded`: parent matches current tip but job/template was
     superseded (network candidate preserved from original template; canonical
     check still required);
   - `incompatible_parent`: height/parent does not match current authoritative
     tip (preserved for evidence with canonical check required; never live
     permission);
   - `unknown_parent`: authoritative tip unknown/fail-closed (e.g. unsync,
     outage, ancestry failure, expired tip authority, or legacy mock fixture
     source with no tip event); `requires_canonical_chain_check` is always
     `true`;
4. `mock_admitted` — stored by the bounded in-process `MockCandidateSink`
   (dedup by canonical block+PoW hash); not daemon submission or chain
   confirmation.

`original_template` and `template_id` bind each record to the exact original
immutable snapshot; serialized block/hashing blob are retained. When bridge
authority is withdrawn, expires or changes, retained candidate records are
reclassified on the owner loop and forced to
`requires_canonical_chain_check = true`; expired or changed chain evidence
never leaves a candidate eligible. Original template snapshots are preserved
for evidence/reconstruction. A valid proof never authorizes live
`submitblock`. Durable dedup/at-most-once submission and live canonical-parent
checks remain MP-005/MP-006 open gates.

## Telemetry architecture

`DaemonBridgeTelemetry` (`format_bridge_telemetry`) is renderer-independent
JSON with: state/connectivity/synchronization flags, `sync_reason`, observed/
target height, outgoing/incoming connection counts, top/current parent hash,
template ID/availability/age/freshness, status/tip
age, in-flight age, status/template/header poll counters, retry/backoff and
consecutive failure counters, timeouts/connect/transport/reset/HTTP/JSON/
protocol/RPC/difficulty/invalid-template counters, publish/refresh/transition/
reorganization/freshness/outage counters, stale/late/superseded/shutdown discard
counters, reconnect count, latency samples/total/max/last for RPC and
tip-to-template latency, pending template bytes/high-water and pending event
rejections. Server metrics additionally expose
`work_lease_identity_mismatches` for ignored mismatched work leases. Telemetry
contains no wallet address, endpoint credentials, raw bodies or proof material.

The executable prints a final `{"event":"bridge_telemetry",...}` JSON line next
to its server metrics line on shutdown; `Server::bridge_telemetry_json()` is
safe after `run()` returns (like `Server::metrics()`). Server metrics supply
active worker/session counts, job-distribution latency, queue high-water marks
and template admission/job-queue timings. A future MP-008/MP-009 Observatory/CLI
must consume an owner-loop snapshot without perturbation; no dashboard, HTTP
monitor or terminal renderer is coupled to the bridge in MP-004.

## Qualification coverage (isolated)

- RPC contract/difficulty/parser tests (`mp-daemon-rpc-tests`): wide-difficulty boundaries `2^53`, `2^64`, `2^128-1`, zero/overflow/inconsistency, strict
  HTTP/JSON/schema/hex/duplicate/unknown-field checks, full template
  consistency/admission, request builders, block header parsing.
- Deterministic state tests (`mp-daemon-bridge-state-tests`): normal lifecycle,
  authoritative refreshes, deadlines/timeouts, bounded backoff/retry, generation/
  instance/out-of-order/late/shutdown fencing, brief timeout vs sustained outage
  vs freshness expiry vs unsync/BUSY/invalid-template policies, independent
  tip-authority lease expiry, hard work deadlines, header success after status
  lease expiry, conflicting template fail-closed, same-parent, height-advance,
  same-height parent-change, lower-height, ancestry-failure/fail-closed and
  unknown-ancestry transitions, `BridgeEventQueue` control priority/coalescing
  and telemetry/pending budget; MP-011B adds explicit peer-loss/restoration,
  active-synchronization and isolated-single-node classification coverage.
- Real loopback mock-RPC fault tests (`mp-daemon-rpc-fault-tests`): strict HTTP
  client faults (refusal, timeout, reset/truncated/partial/oversized/chunked/
  gzip/status/malformed headers), delayed responses, malformed JSON, wrong ID,
  RPC error, invalid difficulty, mismatched hashing blob, unsync/offline/BUSY,
  daemon disappearance/recovery, reconnection refusal then appearance.
- End-to-end historical pipeline (`mp-daemon-bridge-pipeline-tests`): mock Swap
  daemon → RPC bridge → sealed template admission → MicroPool TCP server →
  multiworker clients → historical proof → authoritative receipt → exact
  byte-for-byte retained block reconstruction → mock candidate sink;
  same-parent/rapid replacement/stale late candidate/outage lower-height
  recovery/multiworker pushes/miner responsiveness under delayed RPC.
- Lifecycle/memory/candidate tests (`mp-server-daemon-lifecycle-tests`):
  unknown/incompatible-parent candidates, tip incompatible-work invalidation
  before replacement template exists, aggregate retained-template budget
  enforcement, retired-history eviction recovery, candidate snapshot
  preservation, combined retained/transient/event small-budget
  refresh/reject/recover behavior, and the deterministic R2 combined
  bridge/server lease-binding regression (A admitted -> same-parent B rejected
  by retained budget -> fresh status events cannot extend A -> proof stale at A
  hard deadline with no reissue -> stale candidate preserved -> smaller
  replacement admitted -> subscribed worker automatic recovery).
- Owner-loop authority/deadline tests (`mp-server-authority-deadline-tests`):
  independent tip-authority deadlines, owner-loop work deadlines enforced at
  wakeup/poll/dispatch/issuance/submission/candidate/pre-write boundaries,
  retained-candidate reclassification on withdrawal/expiry/change, original
  template retention, unknown-parent canonical-check enforcement, delayed
  control-event handling, and R2 lease identity binding (matching status-only
  refresh, mismatched identity non-extension, same-template refresh success,
  expired work not resurrected by a later control event, stale network
  candidate preservation).
- CLI (`check_daemon_bridge_cli.py`) and executable observations
  (`observe_daemon_bridge.py`) exercise real loopback mock HTTP RPC and the
  unmodified headless executable.

See the `mp-004` receipts in the private provenance archive for commands, logs, transcripts,
latency/memory observations and SHA256SUMS. All mock qualification is explicitly
separate from live Swap-daemon, Boost 128-bit, multi-transaction fixture,
Windows and physical mining gates.
