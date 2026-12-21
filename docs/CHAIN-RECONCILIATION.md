<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# Mock chain reconciliation, confirmation, maturity and reorganization (MP-005/R1)

## Model and mock chain

`MockChain` (`include/tst/micropool/mock_chain.hpp`, `src/mock_chain.cpp`) is
isolated deterministic test/mock infrastructure, not a consensus engine. It
models canonical blocks indexed by height/hash, alternative blocks, synthetic
extension for confirmation/maturity tests, same-height/lower-height/deep
reorganizations, orphaned-block restoration, canonical/alternative header
lookup and explicit canonical-loss/restoration evidence. C++ and Python mock
RPC nodes expose consistent read-side mock responses.

Canonical identity is `Keccak-256(varint(len(hashing_blob)) || hashing_blob)`;
chain height uses official `get_info.height` semantics (top height + 1).
Header `depth` follows `current_blockchain_height - height - 1`; confirmations
are derived as `chain_height - block_height` for a canonical block.

## Bounded coherent reconciliation plan (R1)

Reconciliation is a bounded single-flight plan with one overall monotonic
deadline (default `reconciliation_plan_deadline_ms`), exact candidate identity
(key + canonical hash + height), consistent chain/network identity (height,
top hash, difficulty, nettype) and four bounded stages:

1. `get_info`: establish initial trusted/synchronized chain height, top hash,
   exact difficulty and nettype snapshot.
2. `getblockheaderbyhash(candidate_hash)`: require `untrusted=false`, exact
   returned hash == candidate canonical hash and exact height == candidate
   height for **all** candidate-specific responses including alternative/orphan
   responses. Non-orphan requires chain height > candidate height and depth
   consistency (`depth + height + 1 == initial_chain_height`). Absence (`-5`),
   timeout/transport error and contradiction are distinguished.
3. `getblockheaderbyheight(candidate_height)` (only after a coherent non-orphan
   by-hash response): require exact hash/height equality, non-orphan and depth
   consistency. A different hash here contradicts the earlier non-orphan
   by-hash observation and is **inconclusive**; it must not authorize an
   orphan/confirmation transition.
4. Final fresh `get_info`: require height, top hash, difficulty and nettype to
   equal the initial snapshot before applying any transition. Same-height tip
   changes and height advancement during reconciliation are detected by this
   final fence and discarded as stale; the plan retries later.

If the chain changes during reconciliation, or responses are contradictory,
malformed, untrusted, absent-incoherent or timed out, the observation is
discarded and no lifecycle transition occurs. No atomic blockchain snapshot is
claimed where the daemon provides none. Observation classification is retained
per candidate: `not_observable`, `alternative_chain`, `canonical`,
`inconclusive_contradictory`, `stale_chain_changed`, `inconclusive_timeout`
(with last observation reported in snapshots/logs/metrics). Category meaning:

- **currently not observable**: hash query `-5` with coherent status; last
  known canonical state is retained and no resubmission occurs;
- **proven alternative chain**: exact hash/height with `orphan_status=true`
  and coherent final status;
- **proven canonical**: exact hash at candidate height by both hash and height
  queries, coherent depth and coherent final status;
- **inconclusive/contradictory**: mismatched header identity, by-height
  contradiction, malformed/untrusted response or error;
- **last known canonical state with stale observation**: status changed during
  plan (same-height or height change), observation discarded, prior canonical
  state retained until a coherent future plan.

Reconciliation continues for rejected and definitely-not-sent candidates (they
may later be proven canonical externally) as well as accepted/unknown/confirmed/
matured/orphaned candidates. It never authorizes another submission attempt.

Cumulative `reconciliation_errors` and `reconciliation_timeouts` are event
history and never decrease. Live operator warnings use the derived
`current_gauges.unresolved_reconciliation_failures` count of records the
scheduler will retry whose last observation is `inconclusive_contradictory` or
`inconclusive_timeout`: eligible hot candidates (excluding archive-in-flight
records) plus archived records with a submission intention inside
`archived_reconcile_window_blocks`. A coherent observation or an archived
record aging out of the retry window clears its contribution. Server telemetry
schema v2 carries this gauge as optional additive
`blocks.unresolved_reconciliation_failures`; explicit `0` distinguishes a
recovered daemon from a legacy snapshot that omits the field. The console uses
the gauge when present and falls back to cumulative `reconciliation_errors` only
for legacy snapshots, so historical incident counters do not pin a red warning
after recovery.

## Transitions, evidence and maturity rollback

- `accepted`/`unknown_outcome` + coherent canonical evidence -> `confirmed`;
- `confirmed` + coherent canonical evidence at unlock height -> `matured`;
- **maturity rollback**: a block can remain canonical while chain height drops
  below its coinbase unlock height (e.g., shorter-chain reorganization).
  `block_maturity_revoked` transitions `matured -> confirmed`; canonical remains
  true, confirmations/chain height update, `matured=false` and current gauges
  (confirmed/matured) update, cumulative `maturity_revocations` increments, and
  explicit transition evidence records the event. The block re-matures when
  chain height again satisfies official unlock semantics.
- `accepted`/`unknown_outcome`/`confirmed`/`matured` + coherent
  alternative-chain evidence -> `orphaned` via `block_reorganized_out`
  (including matured-block reorganization); canonical/matured clear and
  confirmations become zero.
- `orphaned`/`rejected`/`submission_not_sent` + coherent canonical evidence ->
  `block_canonical_restored` -> `confirmed`, then `block_matured` if unlock
  semantics already satisfied.
- Every transition appends bounded `ChainTransitionEvidence` (observed time,
  chain height, top hash, candidate hash/height, orphan/canonical flags,
  confirmations, depth, unlock time, maturity, state before/after, event name);
  trimming is explicit. Already-orphaned or absent observations do not
  fabricate transitions.

## Official Swap maturity/unlock semantics

Pinned official `0e0cad7e...`:
- `src/cryptonote_config.h:45` `CRYPTONOTE_MINED_MONEY_UNLOCK_WINDOW=60`;
- `src/cryptonote_core/cryptonote_tx_utils.cpp:127` coinbase
  `unlock_time = height + 60`;
- `src/cryptonote_core/blockchain.cpp:1340` requires that exact unlock time;
- `blockchain.cpp:3605-3624` (`is_tx_spendtime_unlocked`): height-based
  unlock_time (< `CRYPTONOTE_MAX_BLOCK_NUMBER=500000000`) unlocks when
  blockchain height (`top+1`) >= unlock_time; time branch uses
  `current_time + DIFFICULTY_TARGET(15)*CRYPTONOTE_LOCKED_TX_ALLOWED_DELTA_BLOCKS(1)
  >= unlock_time`.

MP-005/R1 parses coinbase unlock time from the immutable original template/
block and derives maturation/rollback from that value and canonical chain
height/time, not a hardcoded confirmation count. For Swap coinbases this yields
maturity at chain height >= height + 60 (60 confirmations inclusive), and
immaturity if canonical chain height falls below that while the block remains
canonical.

## Daemon acceptance vs confirmation and limits

Daemon `submitblock` acceptance never increments confirmed/matured counters;
only coherent canonical chain evidence does. Absence alone never authorizes
resubmission. Mock acceptance/reconciliation is not live canonical-chain
qualification (production gate OPEN); durable receipts/recovery remain MP-006.
