<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# Isolated mock block submission lifecycle (MP-005/MP-005-R1)

## Structural mock-only isolation

MP-005-R1 makes write-capable submission **structurally mock-only**; no live
Swap daemon or mainnet submission path exists. (MP-008D2 later adds a separate
explicit opt-in `--live-submit-blocks` path for an isolated loopback
testnet/fakechain daemon only; see the final section and
`docs/LIVE-ISOLATED.md` section 10. Mock isolation below is unchanged.)

- The transport never sends `submitblock` to the ordinary `/json_rpc`
  endpoint. Official-Swap JSON-RPC read-side queries (`get_info`,
  `getblockheaderbyhash`, `getblockheaderbyheight`) remain on `/json_rpc`; the
  exact official `submitblock` JSON payload is sent only to the dedicated
  mock-exclusive route `/mock_submitblock`, which a genuine Swap daemon does
  not implement. Config/transport never fall back to `/json_rpc` for writes.
- A configurable expected hash is no longer sufficient approval:
  `MockSubmissionConfig` must select one of the independently pinned
  `ApprovedMockFixture` identities (retained mainnet fixtures 16276122,
  16276123, 16276124) with pinned canonical block hash, exact serialized block
  digest and byte length. Approval is compiled into the library, not caller
  supplied.
- At both `MockSubmissionTransport::enqueue` and worker execution the final
  transport boundary independently verifies:
  - an opaque `SubmissionPermit` (private constructor; only
    `BlockSubmissionController` can issue one) matching command controller/
    transport lifetime, candidate key/hash, height, attempt generation and
    approved fixture;
  - canonical lowercase hex decoding, exact approved fixture serialized bytes/
    length/digest, structural block reparse, canonical block identity and
    coinbase unlock rule;
  - exact match between candidate identity, permit, config-selected fixture and
    serialized block.
- Fabricated low-level `SubmissionRpcCommand` objects without a valid permit,
  modified block bytes, mismatched candidate/attempt identities, unapproved
  fixtures and incorrect fixture identities fail closed before any write.
- Enforced runtime isolation still requires explicit `--mock-mode`, literal
  loopback IPv4, nonzero non-production port and a pinned approved fixture
  selection; loopback checks are repeated in the native HTTP client. The mock
  daemon independently checks expected fixture bytes/identity and records a
  deterministic submission ledger.
- Read-only mock RPC behavior remains functional on `/json_rpc`; ordinary
  daemon-shaped service tests prove zero submitblock calls reach `/json_rpc`.

## Eligibility retry and failure-episode accounting

A failed fresh-chain eligibility check moves the candidate to
`awaiting_eligibility` and records the failure reason. Failed candidates are not
polled on `eligibility_retry_ms`: re-evaluation is gated by a chain/authority
context: tip known/authorized/synchronized, whether the tip authority is
currently valid (`authoritative`, which captures lease expiry), tip height/hash,
next difficulty and the owner authority generation. Daemon status generations
and rolling authority-lease deadlines are deliberately **not** part of the
context: an unchanged-tip refresh (every `tip_poll_interval_ms`) cannot alter
eligibility, so it produces no re-evaluation. A genuine transition does: a tip
or difficulty change, authority withdrawal, or authority expiry (the
controller wakes at the lease deadline of a failed candidate so expiry is
detected even with an unchanged tip) and renewal. An unchanged context produces
no re-evaluation and no timed wake; a changed context re-evaluates once.
Changes to the current template alone are not an eligibility context change.
`cumulative.eligibility_evaluations` counts evaluations, so re-evaluation
activity is distinguishable from deduplicated failure episodes.

`cumulative.eligibility_failures` and the `candidate_eligibility_failed` event
record one failure episode. An episode is a run of consecutive evaluations of
one candidate that return the **same reason**:

- The first failure, and any failure after eligibility success, starts an
  episode.
- A change of reason starts a new episode, including a return to an earlier
  reason. A candidate that alternates `incompatible_parent` and
  `tip_authority_expired` (for example across repeated authority lease
  expiry/renewal) therefore counts one episode per transition, not one per
  candidate/reason pair.
- A re-evaluation on a changed context that returns the same reason updates the
  stored context without incrementing the counter or repeating the event.
- Counters are per process lifetime. After restart a recovered candidate that
  was persisted as `eligibility_failed` has no known context, is re-evaluated
  exactly once on the first tick, and that evaluation counts as one new episode
  in the new process; later unchanged-tip polls add nothing. The recovered
  failure is visible in the live gauge immediately, before that evaluation.

Eligibility success clears the failure state.
Reorganization recovery remains intact: when the original parent becomes
authoritative again, its changed context permits submission. Stale-candidate
retention and `abandoned_stale` archival rules are unchanged.

`current_gauges.current_eligibility_failures` counts candidates currently
blocked on eligibility; `current_gauges.genuine_eligibility_failures` is the
subset that is not a normal deferral. Normal deferrals are chain/authority
states that resolve on their own or by stale archival: `tip_unknown`,
`tip_not_authorized`, `tip_authority_expired`, `tip_height_zero`,
`unknown_parent` and `incompatible_parent`. Everything else is genuine and
fails closed: candidate integrity errors, `unapproved_mock_fixture`,
`approved_fixture_height_mismatch` and `network_difficulty_mismatch` (a
same-parent difficulty inconsistency). A lost-race candidate with an
incompatible parent is retained until it is more than `stale_candidate_depth`
(16) blocks behind an authoritative tip, so its pending deferral can persist
for that many blocks; it clears the gauge when archived. The cumulative counter
is historical and remains available for diagnostics.

## Transmission authorization at the actual write boundary

Submission eligibility is not trusted indefinitely from admission time. Each
write-capable command carries a permit/attempt binding:

- exact candidate canonical identity/key/height/parent hash;
- exact attempt generation and controller/transport lifetime identity;
- authorized parent and height;
- exact network difficulty;
- authority generation and monotonic authorization deadline (min of owner
  submission deadline and tip-authority deadline);
- revocation/cancellation semantics through `SubmissionAuthorizationGate`.

The owner loop maintains the authoritative lease and increments a gate epoch on
material tip/authority change, withdrawal or shutdown, invalidating queued
permits. The worker revalidates authorization deterministically:

1. before worker execution (after dequeue);
2. after TCP connection establishment;
3. immediately before the first request write (atomically transitioning the
   attempt to `transmission_started`).

An expired, revoked, superseded or shutdown-cancelled queued command fails
these checks and produces zero request bytes and zero mock daemon requests.
Deterministic test barriers cover enqueue, dequeue, after-connect, pre-write and
transmission-started boundaries; tests cover tip change after enqueue,
authority withdrawal, deadline expiry while queued/during connect/at pre-write,
shutdown before transmission, and cancellation after transmission begins.
Owner deadline/shutdown classification distinguishes:

- **definitely not transmitted** (`submission_not_sent`, zero mock requests)
  when the attempt was still queued/not started and is cancelled;
- **transmission already initiated** (permit transitioned and bytes may be in
  flight; cancellation after this point is ambiguous and becomes unknown);
- **unknown external outcome** (started attempt with timeout/loss/cancellation)
  requiring conservative at-most-once handling and reconciliation.

Local authorization fences cannot eliminate unavoidable external blockchain
races after transmission begins; MP-005 does not claim atomic chain snapshots
or exactly-once external execution.

## Transport request/response contract

Request JSON-RPC to `/mock_submitblock` preserves the exact official payload:

```json
{"jsonrpc":"2.0","id":"mp005-<transport>-<generation>-s","method":"submitblock","params":["<full block bytes lowercase hex>"]}
```

- one-element array of exact full serialized block hex; exact ID correlation;
  bounded request body (default 4 MiB), response body, HTTP headers, JSON
  arena/tokens/depth; explicit connect/request deadlines and cooperative
  cancellation; strict native HTTP/1.1 framing (Content-Length required;
  chunked/compressed/ambiguous/truncated/trailing rejected).
- HTTP transmission evidence is preserved on every path: zero-byte failure
  (`request_bytes_sent=0`), partial/positive-byte write failure (exact bytes
  written, `request_fully_sent=false`, `transmission_started=true`),
  complete write, write timeout, reset, cancellation, response timeout and
  malformed acknowledgment. Partial transmission is never reported as zero-byte.
- Outcome classification:
  - definite not submitted: no complete-send/positive-byte transmission failure
    (including pre-write authorization denial, connect failure, zero-byte write
    or partial failure with zero bytes sent) — zero mock requests;
  - definite accepted: valid exact-ID JSON-RPC result `status:"OK"`,
    `untrusted:false`;
  - definite rejected: documented unambiguous official `submitblock` errors
    `-1 WRONG_PARAM`, `-6 WRONG_BLOCKBLOB`, `-7 BLOCK_NOT_ACCEPTED`,
    `-10 WRONG_BLOCKBLOB_SIZE`, or documented result status `BUSY`
    (`CHECK_CORE_READY` explicit non-acceptance);
  - unknown outcome: ambiguous post-send transport failure, positive-byte
    partial write, timeout after send, reset/truncation, wrong/missing/numeric
    ID, malformed HTTP/JSON/schema, `untrusted:true`, generic/unknown JSON-RPC
    errors (e.g. `-5`, `-32603`), unexpected status strings and
    duplicate/already-known responses. Duplicate/already-known responses are
    reconciled against chain state rather than classified definite rejection
    and are never blindly retried.

## Worker, fencing, result authority and fairness

`MockSubmissionTransport` is one bounded dedicated worker reusing the MP-004
strict HTTP client, separate from the read-side bridge worker so delayed
submission/reconciliation cannot block node status/template polling. Queues are
bounded (default command 8/result 16); server owner loop remains nonblocking.

Every result (normal or late) is bound to and checked against:

- matching controller lifetime and transport session/lifetime;
- matching candidate key and exact canonical block hash;
- matching attempt/command generation;
- matching operation/kind and reconciliation stage.

Foreign-session/lifetime results, wrong candidate/attempt identities, wrong
operations and mismatched stages are rejected without changing lifecycle state.
Late definite acknowledgments are accepted only when the complete identity tuple
matches an attempt in `unknown_outcome`; repeated acknowledgments are
idempotent and do not add another transition/evidence entry. Reconciliation
read results arriving after their owner/plan deadlines are discarded as stale,
not treated as fresh chain evidence.

## Lifecycle, attempts and unknown outcomes

Per admitted candidate: `discovered -> locally_verified -> constructed ->
awaiting_eligibility -> admitted -> submission_pending ->
submission_attempted -> {accepted | rejected | unknown_outcome |
submission_not_sent}`. `submission_attempted` records the client attempt
authorization; evidence records `transmission_started`, bytes sent, full-send
flag, response received, outcome, RPC code/status/detail and late flag. Mock
daemon request ledgers independently prove actual complete request counts.

- one intended submission attempt per admitted canonical identity in-process;
  duplicates never enqueue another attempt;
- no blind retry on unknown outcome, timeout, shutdown, duplicate response or
  reconciliation absence;
- at-most-once *attempted* submission semantics are claimed, not exactly-once
  external execution;
- daemon acceptance is not confirmation; confirmed/matured counters increment
  only from coherent chain reconciliation evidence;
- rejected and definitely-not-sent candidates continue bounded reconciliation
  (they may be proven canonical externally) without authorizing another
  submission attempt.

## Archived lifecycle telemetry (MP-011A-R2)

Canonical confirmed-immature candidates may be archived as
`confirmed_immature` under hot pressure or after `archive_hold_ms`. They remain
protected reconciliation records: excluded from archive pruning until maturity
or reorganization, always retained within reconciliation summary coverage in
addition to the unprotected `--max-archived-summaries` budget (even when that
budget is zero), and exempt from the archived depth window while protected.
Hot and archived reconciliation share a single earliest-due schedule with
deterministic archived-first tie-breaking, and archive-capacity refusals use
bounded retry backoff that resets when archived contents change. `BlockLifecycleCurrentMetrics` exposes additive
`archived_total`, `archived_confirmed`, `archived_matured`,
`archived_orphaned`, `archived_rejected`, `archived_not_sent` and
`archived_abandoned_stale` counts across retained archived rows. These are
archived lifecycle states, separate from hot `current_states.confirmed`; an
archived confirmed row never counts as a hot candidate. Archived confirmed rows
still deduplicate canonical identities, remain non-retransmittable (blobs are
compacted) and support maturity, maturity rollback, reorganization and
canonical restoration through archived reconciliation.

MP-011A-R4B exposes the same seven additive `archived_*` counts in the server
telemetry snapshot (`blocks.archived_total`, `blocks.archived_confirmed`,
`blocks.archived_matured`, `blocks.archived_orphaned`,
`blocks.archived_rejected`, `blocks.archived_not_sent`,
`blocks.archived_abandoned_stale`, optional for backward compatibility) and in
the native console Blocks/Overview panels. Every coherent archived observation
refreshes confirmation progress, chain height and canonical status even when no
lifecycle transition occurs; maturity rollback and canonical restoration report
the current values. Archived lifecycle transitions are applied in memory only
after the durable evidence transaction commits (or immediately when no durable
evidence is required): a refused evidence write leaves memory equal to the
durable row, is not counted as a transition, and retries on the next archived
reconciliation. With persistence disabled, archived lifecycle telemetry is
derived from the bounded in-memory summary set instead of an unbounded history
map. Archive-capacity refusal remains the only write-failure path that latches
the durable saturation alarm; evidence-bound refusals are reported but not
latched as archive saturation. Pruned archived summaries are removed before
summary trimming so dead summaries cannot evict live reconciliation records.

MP-011A-R4D adds verified canonical replacement: coherent hash absence (`-5`)
alone never orphans. Confirmed/matured hot or archived records probe the
canonical header by height in the same fenced plan and require two consecutive
coherent observations with the same distinct replacement block hash; the
in-memory streak resets on any contradiction, unstable/changed hash, rollback,
timeout, disconnection, unsynchronized status or restart. The committed
`block_reorganized_out` evidence records observation `canonical_replaced` and
`replacement_hash`; protection is released only after durable commit.
Lifecycle telemetry adds `unresolved_absence_reconciliation` and
`pending_canonical_replacement` (server telemetry
`blocks.unresolved_absence_reconciliation` and
`blocks.pending_canonical_replacement`).

## Mock fault injection

Isolated C++ and Python mock services support deterministic success, explicit
consensus rejection, duplicate/already-known response, unknown RPC error,
unexpected status, lost acknowledgement, partial request transmission,
connection reset before/after receipt, delayed acceptance, timeout, wrong
response ID, malformed HTTP/JSON, alternative-chain block, canonical inclusion,
block disappearance, same/lower/deep reorganization, maturity and repeated
reconciliation, with deterministic request ledgers. Partial-request faults
increment the mock server counter without dispatching a complete request.

## MP-005-R2 owner-side authority revocation linearization

The owner loop calls `BlockSubmissionController::apply_owner_authority` directly
at each actual server authority transition (`apply_tip_observation`,
`withdraw_authority_tip_only`, `withdraw_authoritative_tip`,
`enforce_bridge_authority_deadlines`, unavailable/no-tip authority withdrawal),
before logging callbacks, sink reclassification, job retirement, template
publication or the next controller tick. The API only locks/updates the shared
`SubmissionAuthorizationGate` lease/epoch and performs no RPC I/O or scheduling,
so revocation is linearized against `try_begin_transmission` at the actual
pre-write boundary.

- Material parent/height/network-difficulty changes, authority withdrawal and
  authority expiry immediately advance the gate epoch so queued permits cannot
  begin transmission; fresh authority is installed only after complete event
  validation; shutdown revokes queued permits through the controller.
- Same-tip freshness refresh updates the lease deadline without changing
  lease identity/authority generation or advancing the epoch, preserving
  otherwise valid permits; restored authority gets a new epoch and cannot
  revive an old permit.
- An already-started transmission retains conservative unknown-outcome
  semantics (unavoidable external blockchain race after transmission begins is
  distinct from this internal handoff race).
- Late submission results additionally require `stage == 0` (the submission
  stage) in addition to controller/transport lifetime, session, candidate
  identity, attempt generation and operation/kind binding; incorrect-stage late
  results are rejected without state change.

## Durable limitation

Candidate ledger, dedup identities, attempts, unknown outcomes, transmission
evidence and reconciliation state are process-local in MP-005/R1. Restart-safe
deduplication, persistent submission receipts and durable unknown-outcome
recovery remain **MP-006 OPEN**.


## MP-006-R2 durable ordering and transport lifetime (tested `7c05809...`)

- Ordering: durably admitted candidate -> current eligibility -> durable
  `record_submission_intention` transaction (immutable eligibility metadata
  only; no executable attempt authorization/permit) -> successful matching
  completion -> current owner authority + current monotonic time/deadline +
  current storage health + candidate revalidation -> one-shot
  `SubmissionAuthorizationGate::authorize_attempt` -> storage health recheck ->
  `SubmissionPermit`/transport command. MP-005-R2 immediate authority revocation
  (gate epoch/revoke at dequeue/after-connect/pre-write) is preserved.
- Persistence worker critical failure triggers immediate thread-safe handler
  revoking the shared gate; completion-side storage health checks and owner-loop
  health checks close internal revocation windows. Storage failure at the
  pre-write boundary yields zero mock submission requests.
- Recovery preserves the actual server-supplied current
  `MockSubmissionTransport::session_id()` as `transport_lifetime_id_` while
  issuing a fresh controller lifetime/gate. Old-process controller/session
  results and permits are rejected; recovered candidates issue reconciliation
  queries and new valid candidates can be admitted/submitted over actual mock
  transport/mock RPC after restart. Previously attempted/unresolved candidates
  remain non-retransmittable.
- Evidence: `docs/receipts/mp-006-r2/` (`FRESH-AUTHORITY.md`,
  `TRANSPORT-LIFETIME-RESTART.md`, `INVARIANT-MATRIX.md`, logs).

## MP-008D2 explicit isolated live opt-in

`--live-submit-blocks` requires either `--live-isolated` (testnet/fakechain
daemon on a literal loopback non-default port) or explicit `--mainnet` opt-in
with `--daemon-expected-nettype mainnet` (where the standard `19950` mainnet
RPC port is allowed only in that opt-in scope), plus durable persistence. In
that mode the same controller, durable canonical dedup, at-most-once
intention/attempt receipts and reconciliation run against the official
`/json_rpc` `submitblock` endpoint, with a fresh preflight `get_info` at
transmission time. Default live-isolated and mainnet modes remain read-only;
mock submission stays fixture-pinned. See `docs/receipts/mp-008d2/` and
[MAINNET-DEPLOYMENT.md](MAINNET-DEPLOYMENT.md).
