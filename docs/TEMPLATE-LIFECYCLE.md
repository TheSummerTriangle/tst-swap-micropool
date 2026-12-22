<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# Authoritative template lifecycle, chain transitions and candidate eligibility

This document specifies how MP-004 turns authoritative Swap read-side daemon
status/template observations into immutable admitted templates, fresh worker
jobs, invalidation on incompatible tip changes and bounded retained memory.
Mock chain reconciliation is explicitly distinct from qualified live
canonical-chain reconciliation (open gate).

## Chain identity and status semantics

- `get_info.height` is Swap's blockchain height = top block height + 1 = next
  block height; `top_block_hash` is the canonical top block hash at
  `height - 1`.
- A template response has `height` (next block height), `prev_hash` (parent
  block hash = status `top_block_hash` at the same authoritative height) and
  exact network difficulty via the wide-difficulty triplet.
- Height alone is never treated as chain identity. A template is accepted as
  authoritative only when it matches a fresh trusted synchronized status:
  `template.height == status.height`,
  `template.prev_hash == status.top_block_hash`, and
  `template.network_difficulty == status.difficulty`, with status not
  offline/untrusted, positive height, `height >= target_height` when the target
  is positive (or the documented connected-peer / explicit single-node evidence
  when `target_height == 0`), and `getblocktemplate.result.status == "OK"`.
- Template identity is content-derived: `swapd-` + Keccak-256 over exact
  height, previous hash, network difficulty and both daemon blobs. Request IDs
  are correlation only and never chain/template identity.

## Transition classification

| Transition | Detection | Old work | New work | Notes |
|---|---|---|---|---|
| Identical template | Same content/template identity under fresh authoritative status | No reissue; job issuance deadline unchanged | Same job preserved | Freshness extends only with fresh authoritative status/template confirmation; no job push |
| Timestamp-only refresh (MP-008B) | Same height, parent, difficulty, version, nonce8, coinbase and transaction set as the **published** template; only the header timestamp is later, by at most `--template-timestamp-tolerance-ms` | No reissue; the published template stays authoritative | Same job preserved | A real daemon rebuilds the template on every `getblocktemplate` and stamps the current second, so an unchanged chain differs by timestamp on every poll (measured: 1 job push/s per worker before this rule, ~1 per 15 s after). Refresh events carry the published snapshot, never the fresh poll. Tolerance is measured from the published template, so work is re-issued at most once per tolerance interval. Any other difference (including a transaction-set change) is genuine new work |
| New template, same parent | Same height and previous hash, different content (e.g. coinbase timestamp beyond the tolerance, or a transaction-set change) | Active jobs superseded same-height; ordinary stale credit refused | Fresh jobs pushed to all subscribed workers | Same-parent template refresh |
| Normal height advancement | New authoritative status height > previous template height; new template matches new status | Active jobs superseded height-advanced | Fresh jobs pushed | Parent identity comes from matching new status top hash; no extra header query required |
| Same-height parent change | New status same height, different top hash | All active jobs retired `orphaned_reorg` immediately, even before replacement template | Blocked until header ancestry verification + matching new template | Requires `getblockheaderbyheight(height - 1)` hash == new top hash, non-orphan; mismatch/unavailable fails closed |
| Lower-height chain transition | New status height lower than prior observed height | All active jobs retired `orphaned_reorg` immediately | Blocked until header ancestry verification + matching new template | Requires canonical header check at new height - 1; counted as reorganization |
| Explicit reorganization | Confirmed same-height/lower parent change, or mock source `publication.reorg=true` | Global reorg invalidation | Fresh jobs when reliable template arrives | Official Swap RPC has no explicit reorg flag; bridge derives explicit reorg from header-verified parent changes; mock source reorg flag supported |
| Unknown parent ancestry | Template height/prev/diff does not match authoritative status, or ancestry header cannot be verified | No admission; incompatible current work cleared; tip marked unknown | Withheld until fresh trusted status/header/template | Fail closed; do not guess |
| Template unavailability | Outage, unsynchronized/offline/BUSY, invalid template expiry, local expiry | Current template cleared; active jobs retired; unsent pushes dropped | Preserved subscriptions receive fresh jobs automatically on recovery | Recovery does not require miner polling |
| Incompatible tip observed before replacement | Authoritative tip change makes current template height/parent/difficulty incompatible | Immediately invalidated globally | Withheld until replacement template admitted | Required even when replacement template is unavailable |

On every transition the server retires active jobs globally on the owner loop,
prevents ordinary stale-share credit, removes unsent incompatible pushes,
preserves subscribed-worker intent, and preserves previously constructed
network candidates bound to their original template (canonical-chain check
required). `mp-daemon-bridge-pipeline-tests` and
`mp-server-daemon-lifecycle-tests` cover identical, same-parent, height-advance,
same-height parent-change, lower-height, unknown-ancestry, incompatible-tip-
without-template and recovery cases.

### Ancestry verification and fail-closed behavior

When a same-height parent change or lower-height transition is observed,
the bridge emits an incompatible-tip event without an authoritative tip and
requests `getblockheaderbyheight(status.height - 1)`. The header must report the
expected height and exact top hash and `orphan_status == false`, for the same
status generation. A mismatch emits `chain_verification_failed` / unavailable,
clears the server's authoritative tip/template, withholds template polling and
retries with bounded backoff; no jobs are issued from unverified ancestry.
When the header later matches, the verified tip is emitted and template
polling resumes. A repeated status response for an unverified tip cannot bypass
pending ancestry verification. This is deterministic **mock** chain
reconciliation; live canonical-chain/ancestry qualification and deep
reorganization accounting remain MP-005/MP-006 gates.

## Authoritative template admission

Every accepted template, whether raw mock-source or pre-admitted bridge worker
output, must pass the existing sealed immutable admission boundary:
- bounded version-11 full `blocktemplate_blob` parse (no hardcoded offsets,
  canonical varints, tx tree/count, coinbase height, exact body preservation);
- exact supplied `blockhashing_blob` equality with the recomputed hashing blob
  (major/minor/timestamp/prev/tree root/tx count/nonce8);
- previous hash and coinbase height metadata equality;
- exact nonzero upstream difficulty from the validated wide-difficulty triplet;
- transaction tree/count consistency and full serialized body retention;
- immutable deep-frozen `shared_ptr<const TemplateSnapshot>` identity validated
  once (`TemplateSnapshot::validated()`), shared across all worker jobs;
- no prefix-only production template path and no bypass for performance.

The server also verifies the bridge's pre-admitted snapshot identity/metadata
and authoritative-tip compatibility before publishing; bridge events are only
admitted after owner-side generation/tip fencing. Invalid template responses
emit rejection events/metrics, do not replace the current template and do not
extend freshness.

## Freshness and authority policy summary

Freshness is tracked independently for node status, observed tip/authoritative
tip authority, current template, hard work lifetime, in-flight RPC and worker
jobs (existing MP-003-R1 deadlines preserved). All freshness comparisons are
strict (`now < deadline`).
- **Independent tip authority lease:** the authoritative tip is authorized only
  by trusted, synchronized, fresh node status (`status_stale_ms`) and naturally
  matching authoritative evidence. A retained or refreshed template cannot keep
  the tip authoritative or restore it after status staleness. Expiry withdraws
  tip authority independently (`tip_withdrawn`/`authority_state`, reason
  `status_stale`) without requiring template invalidation, and retained
  candidates are reclassified fail-closed.
- **Hard work deadline:** published work carries `work_deadline_ms =
  min(template freshness, outage_invalidate_ms)` in authoritative events,
  paired with an exact `TemplateLeaseIdentity{template_id, content_digest}`
  for the immutable template content it authorizes (MP-004-R2). The owner loop
  stores that identity with the admitted current template and enforces
  absolute tip-authority and work deadlines on every poll wakeup, post-poll
  event drain, dispatch, job issuance/submission, candidate construction and
  pre-write boundary; stale/queued events cannot outlive them. Work-deadline
  expiry clears the current template and retires active work.
- **Work-lease identity binding:** a worker-validated template is not an
  admitted template and owns no work lease. A publication/refresh lease must
  match its snapshot exactly or fail closed. A status-only authority event may
  update the lease only for the exact matching admitted template and only while
  work is unexpired; mismatched identity preserves the original valid deadline
  and increments `work_lease_identity_mismatches`, while no-current-template or
  already-expired events are ignored (`work_lease_ignored` log). A rejected
  template or superseded/dropped publication therefore cannot extend or
  resurrect older admitted work; identical independently revalidated templates
  may refresh their appropriate lease. This does not change independent tip
  authority, immutable template identity, candidate original-template
  preservation or receipt-only settlement.
- **Brief RPC timeout/missing response:** degraded grace retains current work
  only within explicit freshness/outage/work deadlines; bounded exponential
  backoff; no retry storm. Tip authority still expires independently at status
  staleness.
- **Sustained outage:** at outage threshold invalidates current template/work
  and clears trusted tip; recovery requires fresh status + template and pushes
  fresh jobs automatically.
- **Invalid template:** rejected; no freshness extension; work retained only
  until its existing freshness/outage/work deadline or incompatible tip.
- **Valid conflicting template:** a validated template contradicting
  authoritative status height/parent/difficulty fails closed immediately:
  tip authority and current template/work are withdrawn, and fresh status and
  template are required before restoration.
- **Delayed ancestry header verification:** header success requires fresh
  trusted status (`now < status_stale_ms`); matching request generation with
  expired status is rejected as stale, does not restore authority and keeps
  verification pending for fresh status.
- **Stale/late/out-of-order responses:** generation/session/deadline fencing
  discards them; never restores old tip/template or extends freshness.
- **Unsynchronized/offline/BUSY/untrusted/error status:** immediate fail-closed
  invalidation/no work; explicit synchronization states.
- **Daemon restart:** reconnect and re-establish fresh status/template;
  lower/same-height chain changes require ancestry verification; recovery
  counted and observed.
- **Template recovery:** fresh admitted template issue/push to all subscribed
  workers without polling.
- **Control-event priority:** authority/control events are coalesced with
  priority and supersede obsolete queued template publish events under bounded
  event/byte capacity, so a full work queue cannot delay tip withdrawal or
  invalidation. Time-based deadlines advance every source poll even while
  events are pending.

## Candidate eligibility and permission distinction (mock/read-side)

A locally valid proof is **not** permission to submit a block. MP-004 extends
the mock candidate record with explicit stages/classifications:

| Classification | Meaning |
|---|---|
| `independently_verified` | Genuine authoritative receipt outcome `network_block_candidate` with valid cycle and exact network target |
| `correctly_constructed` | Full block construction from receipt succeeded and digest/PoW/block identities matched |
| `current_parent_eligible` | Parent/height match current authoritative tip, source job active and template is current (mock canonical-parent eligibility only) |
| `same_parent_superseded` | Parent matches current tip, but source job/template was superseded; original-template network candidate preserved; canonical check required |
| `incompatible_parent` | Height/parent does not match current authoritative tip; record preserved for evidence with checks required |
| `unknown_parent` | Authoritative tip unknown/fail-closed (unsync/outage/ancestry failure/expired tip authority/legacy no-tip mode); canonical-chain check always required |
| `mock_admitted` | Bounded in-process `MockCandidateSink` admitted record (MP-008D1: dedup by canonical block hash); not daemon submission/acceptance/confirmation |

Each record retains the exact `original_template` snapshot and template ID plus
serialized block/hashing blob; stale/superseded/incompatible candidates remain
constructible from their original template and are never credited as ordinary
fresh shares. On authority withdrawal, expiry or tip change, retained records
are reclassified on the owner loop and forced to
`requires_canonical_chain_check = true`; original templates stay retained for
evidence. Unknown-parent records always require canonical-chain checking (the
prior legacy exemption is removed). No live `submitblock` path exists in
MP-004. Durable candidate dedup, duplicate RPC suppression, unknown-outcome
recovery and live canonical-parent validation remain MP-005/MP-006/production
gates.

MP-008D1 adds bounded timestamp-refresh predecessor share credit: the
immediately preceding job superseded by an exact timestamp-only refresh is
creditable as `reserved_timestamp_predecessor` for its owning session during the
bounded grace while the successor remains active and parent authority current;
the old job/template stay immutable and network candidates remain
`same_parent_superseded` with canonical-chain check. After expiry or any
template/tip/session change it reverts to stale semantics.

## Bounded aggregate retained-template memory policy (MP-004-R1 Option B)

`max_aggregate_template_bytes` counts unique retained immutable
`TemplateSnapshot` storage across current template, retained cache, all
live/retired job history and mock candidate records' original-template
references; receipts are bounded-synchronous and reference already-accounted
job/current templates. `retained_bytes()` includes dynamic capacities. Admission
may trim unused cache and oldest **retired** history entries under pressure; it
never evicts active jobs, current/receipt state or candidate original-template
snapshots. If still over `max_aggregate_template_bytes`, admission rejects
fail-closed with explicit metrics.

Bridge transient storage and mock candidate serialized records are bounded and
reported separately rather than misrepresented as part of the retained snapshot
budget: RPC response buffer (`max_rpc_response_bytes`), JSON arena
(`max_json_arena_bytes`), pending template events
(`max_pending_events`/`max_pending_template_bytes` with control-event priority
and coalescing), worker result queue capacity 4, conservative
`worker_transient_bound_bytes`, and `candidate_record_bytes`/high-water
(serialized block + hashing blob; candidate original-template refs remain in
the retained snapshot budget). These are enforced/resource-class bounds and
post-admission accounting, not a strict combined peak memory proof. Strict
aggregate peak memory enforcement across retained and transient classes remains
OPEN for production; production sizing, endurance and multi-transaction
template measurements remain later qualification work.

## MP-005 submission-boundary eligibility update (isolated mock only)

MP-005 retains the MP-004 parent-eligibility classifications and re-evaluates
submission eligibility at the actual mock submission boundary using fresh
trusted synchronized tip authority, canonical parent/height, exact original
network difficulty match, and original template/proof/block integrity. A
same-parent superseded genuine network candidate remains preserved and may be
mock-submitted on a matching current parent, while never receiving ordinary
fresh/stale share credit. Unknown/expired/incompatible/difficulty-mismatched
parents fail closed. This is isolated mock qualification; live canonical-parent
validation remains OPEN and durable state remains MP-006.
