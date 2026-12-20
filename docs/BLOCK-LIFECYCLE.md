<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# Block submission lifecycle

## Original MicroPool failure modes (observations)

Read-only inspection of `swap-dev/micropool-gui` @ `3988c3ed5fed52f3b07dbd3b5bdfc7f774bb5500` (`main.js`) found:

- fixed hardcoded block serialization offsets (nonce8 at byte 39, search nonce at 47, proof at 51..178), previous-hash parsing without structural validation;
- unconditional `blocks++`/miner block-counter updates in `submitblock` callback without checking RPC error, result status, acceptance, confirmation or orphan status;
- only current/previous hashblob retained; old job proofs checked against current/previous rather than immutable job records;
- template refresh plus optional control trigger with no chain confirmation, orphan or coinbase maturity tracking.

TST Swap MicroPool does not reproduce these behaviors.

## MP-005 explicit lifecycle states

`BlockLifecycle` (`include/tst/micropool/block_lifecycle.hpp`,
`src/block_lifecycle.cpp`) represents:

| State | Meaning |
|---|---|
| `discovered` | Candidate proof/block discovered from a share; no trust yet |
| `locally_verified` | Independent consensus verification produced a genuine network candidate |
| `constructed` | Exact full block construction from authoritative receipt succeeded |
| `awaiting_eligibility` | Verified/constructed/admitted candidate waiting for fresh canonical-parent eligibility |
| `admitted` | Authoritative candidate admission boundary accepted the opaque candidate |
| `submission_pending` | Submission authorized and queued to the mock transport |
| `submission_attempted` | Submission attempt recorded (one explicit attempt; attempt count incremented) |
| `submission_not_sent` | Definite pre-send/partial-write failure (no complete request transmitted) |
| `accepted` | Daemon RPC explicitly accepted the block (not yet chain confirmation) |
| `rejected` | Daemon explicitly rejected/refused the block |
| `unknown_outcome` | Timeout, connection loss, lost/truncated/malformed ack or shutdown while in flight |
| `confirmed` | Canonical chain evidence includes candidate at expected height/hash |
| `orphaned` | Was accepted/confirmed/candidate but no longer canonical (reorg/competing block) |
| `matured` | Canonical and coinbase unlock/maturity condition satisfied |

## Transition rules (MP-005)

Legacy MP-001 event semantics are preserved and extended with explicit stage and
reorganization events:

- `discovered -> locally_verified -> constructed -> awaiting_eligibility ->
  admitted -> submission_pending -> submission_attempted` (legacy
  `locally_verified -> submission_attempted` also remains valid for old tests);
- `awaiting_eligibility <-> admitted` re-evaluation; `admitted` may return to
  `awaiting_eligibility` on failed fresh eligibility;
- `submission_attempted -> submission_not_sent` (definite not submitted),
  `-> accepted`, `-> rejected`, `-> unknown_outcome`;
- `unknown_outcome -> accepted | rejected | confirmed | orphaned` through
  reconciliation/late evidence; `submission_not_sent` is not auto-retried;
- `accepted/unknown_outcome -> confirmed -> matured`;
- `accepted | unknown_outcome | confirmed -> orphaned` via legacy
  `block_orphaned`; `accepted | unknown_outcome | confirmed | matured ->
  orphaned` via explicit `block_reorganized_out` (including matured-block
  reorganization);
- `orphaned` or contradictory `rejected` -> `confirmed` via
  `block_canonical_restored`; `confirmed -> matured` via `block_matured`;
- duplicate/no-op/invalid transitions return false; only valid transitions apply;
- `rejected`, `orphaned`, `matured` are terminal for the *legacy* events (so
  existing MP-001 regressions remain valid), but explicit reorg/restoration
  events permit official chain reorganization and canonical restoration after
  orphan/maturity. `matured` is not treated as permanently terminal;
- `can_retry_submission()` is always false. At-most-once attempted submission
  semantics are enforced; a duplicate or unknown outcome never authorizes blind
  resubmission.

## Lifecycle authority and accounting distinctions

- `accepted` is deliberately not `confirmed`; daemon acceptance never increments
  confirmed/matured counters.
- `BlockSubmissionController` increments lifecycle transition/event counters
  separately from current block-state gauges (see `BlockLifecycleMetrics`).
- Candidate discovery/verification/construction/admission counts are separate
  from actual submission attempts; mock daemon request ledgers independently
  prove actual complete submission request counts.
- Duplicate candidate deliveries are counted and never trigger another
  submission attempt.
- Every confirmation/maturity/orphan/restoration transition records bounded
  canonical chain evidence (height, top hash, hash/height, orphan/canonical
  flags, confirmations, depth, unlock time, maturity, before/after state).
- Storage/capacity pressure preserves existing candidates, logs explicit
  saturation diagnostics, prevents unsafe new submission attempts and exposes
  `storage_saturated`/`mining_paused`; processes crash still loses in-memory
  state (MP-006 limitation).

## Unknown outcomes, timeouts and retry policy

- Submission attempts are recorded with canonical block identity, attempt
  generation and evidence before/while handing bytes to the transport.
- Timeout, connection loss after request transmission, truncated/malformed
  response, wrong correlation, daemon disappearance and shutdown during
  submission become `unknown_outcome`, never definite rejection or retry.
- Reconciliation queries the mock daemon by exact canonical block hash/height
  and chain status; absence alone does not authorize resubmission.
- No automatic retry policy is proposed in MP-005; conservative at-most-once
  attempted submission semantics are used. Exactly-once external execution is
  not claimed.
- Durable receipts/restart-safe recovery remain MP-006 OPEN.

## Confirmation and maturity

Confirmation requires canonical chain evidence (candidate block hash at expected
height, not orphaned, consistent chain height/depth). Orphan means competing
canonical block or alternative-chain-only status. Maturity uses actual official
Swap coinbase unlock semantics (`unlock_time == height + 60` and blockchain
height >= unlock_time for height-based unlock rules; see
`docs/CHAIN-RECONCILIATION.md`), not a hardcoded confirmation count. Maturation
does not transfer funds or authorize payouts; TST MicroPool has no wallet
private-key custody or payout engine.

## MP-001..MP-004 status retained

Offline consensus verification, parsed version-11 full-template admission,
immutable snapshot binding, exact full block construction, canonical block
identity, read-side mock-RPC daemon bridge, template lifecycle and candidate
parent classification are inherited and qualified unchanged. MP-005 adds
authoritative candidate admission, isolated mock submission transport,
duplicate suppression, unknown-outcome reconciliation, deterministic mock chain
confirmation/maturity/reorganization and operator-facing block lifecycle
metrics. Live daemon/canonical-chain qualification, durable dedup/recovery,
multi-transaction daemon fixtures and production listening remain open/blocked
as recorded in `RELEASE-GATES.md`.

## MP-005-R1 lifecycle corrections

- `block_maturity_revoked` explicitly transitions `matured -> confirmed` when a
  block remains canonical but chain height drops below its coinbase unlock
  height (shorter-chain reorganization); current matured/confirmed gauges,
  confirmations, canonical state, evidence and cumulative
  `maturity_revocations` are updated, and re-maturation is supported.
- `block_canonical_restored` may restore canonical evidence from `orphaned`,
  contradictory `rejected`, or definitely `submission_not_sent` candidates;
  rejected/not-sent candidates continue bounded reconciliation without
  authorizing another submission attempt.
- Submission result/authority fencing binds every result to controller/transport
  lifetime, session, candidate identity, attempt generation and operation;
  foreign-session/lifetime or mismatched results are rejected without lifecycle
  change, repeated acknowledgments are idempotent, and expired reconciliation
  results are discarded as stale.
- Definitely-not-transmitted queued/revoked/expired/shutdown commands become
  `submission_not_sent` with zero mock requests; cancellation after transmission
  began remains conservative `unknown_outcome` (at-most-once attempted
  semantics; no exactly-once claim).
