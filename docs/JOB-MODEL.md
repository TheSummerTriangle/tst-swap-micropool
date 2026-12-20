<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# Immutable job model and invariants

The offline job model is implemented in `include/tst/micropool/jobs.hpp` and `src/jobs.cpp`; regressions are in `tests/unit/jobs_tests.cpp` and `tests/integration/foundation_pipeline_tests.cpp`. MP-001 does not verify proofs, contact a node or persist state; assignment, verification, clock selection, storage and block handling join this model in later phases.

## Retained fields

Every `Job` retains:

| Field | Type / meaning |
|---|---|
| `generation` | Monotonic nonzero local `uint64` identity; never reused |
| `wire_id` | Server-generated `WireId{numeric=false, text=decimal}`; monotonically increasing decimal string per registry, matching the legacy MicroPool `job_id` style; never caller-supplied |
| `owner` | `WorkerIdentity{session, login}` derived from an active `SessionId` and its login |
| `template_ref` | Shared pointer to a truly immutable, deep-frozen `TemplateSnapshot` (template ID, height, previous hash, exact network difficulty, exact `pre_pow_prefix`) |
| `pre_pow` | Exact immutable bytes = template prefix + 8-byte little-endian `nonce8`; excludes 4-byte search nonce; bounded <=251 bytes |
| `nonce8` | Pool-assigned 64-bit `(epoch << 32) | sequence`, encoded little-endian into `pre_pow`; retained separately |
| `share_difficulty` | Exact positive 128-bit `UInt128` |
| `network_difficulty` | Exact positive 128-bit `UInt128` from template |
| `height` | Exact `uint64` template height |
| `previous_hash` | Exact 32-byte template previous hash |
| `issued_unix_ms` | Wall-clock issuance timestamp (milliseconds); local duration clocks are documented separately in `PERFORMANCE.md` |
| `state` | Explicit lifecycle state (`active`, `superseded_same_height`, `superseded_height_advanced`, `orphaned_reorg`, `expired`, `replay_saturated`, `session_closed`) |

Identity fields are immutable after issue; callers receive `std::shared_ptr<const Job>`. Lifecycle `state` transitions are owned by `JobRegistry`.

## True template immutability

Callers build a mutable `TemplateSnapshot::Spec`, then call `TemplateSnapshot::freeze(spec)`. `freeze` accepts the spec by **`const Spec&`** and always deep-copies all dynamically allocated string/vector backing storage into a newly allocated heap `const TemplateSnapshot` object with private `const` members, returning only `std::shared_ptr<const TemplateSnapshot>`. Even when invoked as `freeze(std::move(spec))`, it copies from the source rather than moving backing storage, so a mutable pointer/span retained into the source vector cannot alias the frozen object and the source remains alive/valid through the call. There is no public constructor or mutable accessor and no retained mutable alias exists to the frozen object. Mutating the original `Spec` (including through a retained pointer/span) after `freeze` or after `issue` cannot change the job's retained template, copied height/previous hash/network target, `pre_pow` or duplicate matching.

## Ownership and execution model

`JobRegistry`, its referenced `Nonce8Allocator`, and all session/job/replay state have a **single owner and are not thread-safe**. Every call (`open_session`, `issue`, `begin_submission`, `settle_submission`, `end_session`, `mark_reorg`, `expire`, lookups/counters) must be serialized on that owner event loop/thread. No locks are present in MP-001.

Future asynchronous CPU verification workers must receive immutable job/proof inputs and return verification results to the owner (for example by posting to the owner queue) for settlement; only the owner may call `settle_submission` or mutate registry/job state. Verification workers must not retain mutable references into registry state or settle concurrently. MP-001 introduces no networking, worker threads, mutexes or other synchronization; single-owner serialized execution is the contract future layers must preserve.

Multiple jobs issued from the same frozen pointer share the same immutable snapshot (`template_ref.get()` equality). Duplicate matching compares frozen content, not caller storage, so a separately frozen equal snapshot still matches an active duplicate while a mutated original `Spec` does not.

## Invariants

1. **Collision-free proof replay state:** `Nonce8Allocator` allocates `(epoch << 32) | sequence` with an incrementing uint32 sequence. Within an epoch every allocation is unique; sequence never wraps; at `0xffffffff` the next allocation returns `nonce_exhausted` and the registry leaves the previous active job intact and consumes no generation/wire ID. Allocator and registry are noncopyable and nonmovable.
2. **Multiple workers:** sessions are opened by `open_session(login)` and receive monotonic, never-reused `SessionId`s. Each active session has at most one active job. Different sessions receive disjoint `nonce8`, generation and wire identities; a submission from one session cannot resolve another session's job even if template/share difficulty/proof bytes match.
3. **Worker reconnects:** `end_session` closes the session and retires its active job as `session_closed`; later `issue` on that session returns `session_inactive`. The closed `SessionId` is never reissued; reconnecting calls `open_session` and receives a strictly higher `SessionId`. Old submissions classify `stale_session_closed` while retained, never current.
4. **Process restarts (release gate, not MP-001 blocker):** monotonic session/wire/generation counters, allocator epoch/sequence, job history and block receipts are process-local in MP-001. Persistent restart-safe epochs and identity state are required in MP-006 and are carried in `RELEASE-GATES.md`; MP-001 does not claim crash-safe uniqueness.
5. **Per-active-job replay state and reservation/settlement:** `begin_submission` validates exact session + wire-ID type/text + height against the active job (or the session's creditable timestamp-refresh predecessor; see invariant 9 and MP-008D1 below). A new proof identity `(generation, nonce, proof_edges)` is added to that job's private replay map and returns `reserved` (or `reserved_timestamp_predecessor` for the bounded predecessor); reservation is admission to verification, **not** proof acceptance or share credit. `settle_submission` records the independent verification verdict (`accepted`/`rejected`). Any repeat of a reserved or settled identity returns `duplicate` (legacy `-32503 duplicate`), and duplicate settlement returns `already_settled`. No entry is ever evicted while the job is eligible.
6. **Fail-closed replay saturation:** each active job's replay map is bounded by `max_replay_entries_per_job`. When a new distinct proof arrives at capacity, the registry retires the job as `replay_saturated`, returns `stale_replay_saturated`, removes active eligibility and clears its replay tracker. Any later submission/reservation for that old job classifies `stale_replay_saturated` (or unknown after history eviction), and late `settle_submission` returns `job_not_active`. Reissue allocates a fresh generation, wire ID and `nonce8`; old work can never be credited again. Invalid/rejected submissions consume slots until retirement (conservative equivalent), so an invalid flood can force a fail-closed reissue for that job but cannot evict accepted/in-flight identities or affect another session/job.
7. **Duplicate active content:** issuing the same active job content (same session/login, share difficulty, frozen template content; issuance timestamp ignored) returns `duplicate_active` with the existing job and does not allocate a new wire ID, generation or nonce. Changed content replaces the job with a fresh generated wire ID/generation/nonce; reissuing old template content later also gets a fresh identity and the old job stays stale. Caller-supplied wire IDs no longer exist, so caller reuse/collision cannot occur.
8. **Expired jobs:** with `job_ttl_ms > 0`, `expire(now)` transitions active jobs whose `now - issued_unix_ms >= ttl` to `expired`; submissions classify `stale_expired`. Timestamp subtraction is overflow-safe (`now >= issued`). TTL 0 disables expiry. MP-001's expiry input is wall-clock milliseconds; monotonic expiration is carried in `RELEASE-GATES.md`.
9. **Same-height template replacements:** new job for the same session at the same height with the same previous hash retires the old job as `superseded_same_height`; stale submissions classify `stale_superseded_same_height`. Old `pre_pow` is never rewritten. **MP-008D1 timestamp-refresh exception:** when the replacement is an exact timestamp-only refresh (strictly newer header timestamp; every other consensus/template field identical, same session/login and share difficulty) and timestamp-refresh grace is enabled, that immediately preceding job remains creditable as `reserved_timestamp_predecessor` until the bounded predecessor deadline (one predecessor per session, capped by the original job TTL when supplied). The old job stays `superseded_same_height`, its template/pre-PoW stay immutable, the successor remains the sole active job, and predecessor credit/replay state is erased when the deadline passes, a further timestamp refresh replaces it, the successor retires/changes, authority/template/session ends, or predecessor replay saturates. Non-timestamp replacements and all old proofs outside the grace remain stale.
10. **Height advancement:** new job at a greater height retires the old active job as `superseded_height_advanced`; submissions classify `stale_height_advanced`.
11. **Reorganizations:** same/smaller height with changed previous hash, or any lower-height replacement, retires old as `orphaned_reorg`; `mark_reorg(fork_height)` marks all active jobs at height >= fork height `orphaned_reorg`; submissions classify `stale_reorg`. Global template invalidation on tip change and authoritative deep reorg reconciliation are carried in `RELEASE-GATES.md`.
12. **Exact stale/unknown classification:** `begin_submission` returns one of `reserved`, `reserved_timestamp_predecessor`, `duplicate`, `stale_superseded_same_height`, `stale_height_advanced`, `stale_reorg`, `stale_expired`, `stale_replay_saturated`, `stale_session_closed`, `job_id_mismatch`, `height_mismatch`, `unknown_job`, `unknown_session`. There is no fallback from an unmatched wire ID/height to the active job. Numeric and string wire IDs are distinct (`job_id_mismatch` on type mismatch). Only `reserved`/`reserved_timestamp_predecessor` may proceed to verification and settlement; `duplicate` and all stale/unknown dispositions never credit work.
13. **Enforced monotonic generated identities:** `open_session` generates monotonic nonzero `SessionId`s; `issue` generates monotonic decimal-string `WireId`s (`"1"`, `"2"`, ...) from a registry-global counter. Both fail closed at `UINT64_MAX` without reuse. Identities are never reused after history eviction, session disconnect/reconnect or job replacement. A late submission carrying an evicted old wire ID cannot bind to a newer job because the newer job has a different generated wire ID; it returns `unknown_job`/`unknown_session` (or explicit stale state while retained).
14. **Bounded memory and history:** `max_history` bounds retired jobs retained for stale/identity lookup; eviction erases identity index entries and yields unknown outcomes for ancient submissions. `max_sessions` bounds active sessions (`open_session` returns `session_limit`; closing one frees a slot; new session still receives a new monotonic ID). `max_replay_entries_per_job` bounds per-active-job replay state; trackers are removed on retirement, except that the single bounded per-session timestamp predecessor retains its own bounded replay map until expiry/invalidation/eviction. `predecessors_` holds at most one slot per active session and is cleared on session close/eviction. Frame/JSON/pre_pow/string bounds apply upstream. No unbounded per-connection or per-job growth is introduced.
15. **Exact numeric handling:** `height`, `nonce8`, `generation`, `issued_unix_ms` are fixed-width integers; difficulties are exact 128-bit `UInt128` words, never floating point; parser rejects overflow/rational/exponent lexemes; formatting is exact decimal.

## Regressions added after supervisor review

`tests/unit/jobs_tests.cpp` includes targeted regressions for:

- valid-proof replay and settlement (`reserved`/`recorded`/`already_settled`/`duplicate`), accepted/in-flight entries protected from eviction, invalid-flood rejection entries filling capacity, saturation, job retirement, fresh-nonce reissue and late settlement refusal;
- multi-session isolation during one session's saturation/flood;
- template `Spec` mutation after freeze/issue, sharing of frozen snapshots and duplicate matching against equal/mutated inputs;
- evicted wire identity (`max_history=1`) A/B/C/D/E generation, late old-A/B/C submissions never binding to D/E, monotonic numeric-string IDs and session reconnect monotonic IDs;
- noncopyable `Nonce8Allocator`/`JobRegistry` static assertions and bounded session/history limits.

## MP-002 immutable full-template extension and verification integration

MP-002 extends `TemplateSnapshot::Spec` / `TemplateSnapshot` with an optional `ParsedBlockTemplate` full-template binding while preserving MP-001 prefix-only test snapshots:

- `TemplateSnapshot` retains the exact full serialized template, exact body (miner transaction + transaction hash list), miner transaction bytes/hash, transaction tree root/count, parsed version-11 header fields, and derived `pre_pow_prefix`.
- `TemplateSnapshot::freeze(const Spec&)` still deep-copies all dynamic storage, now including the full template vectors/hash lists, into a private `const` object. Mutating source buffers/spans/strings after `freeze` or admission cannot alter the snapshot; jobs share the same `shared_ptr<const TemplateSnapshot>` rather than copying full blocks per job.
- Full-template snapshots are validated on admission and again for template issuance/evaluation: canonical reparse equality, hashing-blob consistency, transaction root/count, `nonce8` placement, metadata height/previous-hash/network-difficulty consistency and exact prefix.
- Template identity includes full-template content; a separately frozen snapshot with different full-template content is not treated as duplicate active job content.

### Advertised difficulty gate

`JobRegistry::issue` applies exact 128-bit clamping: the requested share difficulty is clamped to `<= template.network_difficulty` before duplicate comparison and job storage. `job.share_difficulty` (advertised to miners) therefore never exceeds `job.network_difficulty`. Zero requested share difficulty is still rejected as invalid.

### Verification result model, authoritative receipt and reservation/settlement

`evaluate_proof` / `evaluate_job_proof` return mutable informational `ProofEvaluation` values distinguishing `invalid_binding`, `structurally_invalid_proof`, `invalid_cycle`, `below_share_target`, `valid_share` and `network_block_candidate`. These informational values cannot authorize share credit, settlement or block construction.

Authoritative operations consume an opaque verifier-issued `VerificationReceipt` created only by `begin_and_evaluate_submission(registry, request)`:

- Each `JobRegistry` owns an opaque non-reusable `RegistryAuthority` lifetime marker (shared immutable marker, private construction, no registry back-reference and no reference cycles). A receipt retains that marker, so marker identity cannot be reused while any retained receipt is alive even if the destroyed registry's address is reused by a new registry instance. No global identity registry, cryptography or locking is used.
- The receipt privately binds the authority marker, disposition, session, generation, wire identity, exact height, exact submitted search nonce and 32-edge proof, immutable template pointer, original `pre_pow`/`nonce8`, and original share/network difficulties, plus a private snapshot of the genuine verification outcome.
- It has private construction, no mutable accessors, and deleted copy/move assignment. Public informational accessors return immutable/copy values only.
- `settle_verification_receipt(registry, receipt)` accepts no separately supplied request. It first checks the registry-instance authority marker, refuses foreign-receipt authority (`foreign_registry`) and stale/duplicate/non-credit receipts (`not_reserved_for_credit`) without modifying reservations, verifies receipt/job/template consistency, and establishes that the actual live active job (or, for `reserved_timestamp_predecessor`, the live creditable predecessor slot of that session) is the job object authorized by the receipt (not merely matching numeric IDs) before settling only the exact reservation encoded in the receipt. Mismatched settlement/substitution cannot consume another reservation; repeated settlement returns `already_settled`.
- `construct_block_from_receipt(registry, receipt)` requires the same live registry authority marker plus an exact-bound genuine `network_block_candidate` receipt for the original proof/template, and checks the exact network target. It reuses the verified cycle digest without redundant full cycle revalidation. A retained stale/superseded/saturated candidate can still be constructed within the original live registry from its original template with `requires_canonical_chain_check=true`; a receipt from a destroyed/recreated registry and a receipt whose active job no longer matches the live registry job are rejected. Construction is still not admission or submission.
- `JobRegistry::settle_submission` remains a trusted low-level single-owner reservation primitive only; it does not authenticate verifier receipts and is not a network-facing or production accounting authorization entry point. Future protocol handlers must settle through the authoritative receipt boundary. All registry/allocation/receipt settlement remains on the single owner execution thread with no locks or worker threads.
- Outstanding receipt ownership for future asynchronous verification must be bounded by the owner queue/lifecycle; retain only required receipts, release them on completion/expiry, and never create unbounded retained receipt sets. A retained receipt keeps only its immutable authority marker, job/template snapshots and bound verification data alive, never the registry.

| Registry disposition | Receipt behavior |
|---|---|
| `reserved` | Evaluate against exact immutable job/template; valid share or network candidate is share-credit eligible; invalid/below-target is rejected on settlement |
| `reserved_timestamp_predecessor` | MP-008D1: same exact-binding evaluation and ordinary credit eligibility on the session's bounded timestamp-refresh predecessor while its successor remains active/current; settlement records into the predecessor replay map; stale/expired/retired predecessor fails `job_not_active`; candidate construction (if network candidate) remains `same_parent_superseded` with `requires_canonical_chain_check=true` |
| `duplicate` | No re-evaluation, no new credit; receipt is not reserved for credit and settlement is refused (`not_reserved_for_credit`) |
| User-confirmed stale (`superseded_same_height`, `height_advanced`, `reorg`, `expired`, `replay_saturated`, `session_closed`) with retained exact job | Evaluate against original immutable job/template. A valid network-target proof produces `stale_network_candidate=true` with `requires_canonical_chain_check=true`; ordinary stale-share credit is refused; late receipt settlement fails without modifying old/new job state |
| `job_id_mismatch`, `height_mismatch`, `unknown_job`, `unknown_session` | No evaluation, no reservation, `invalid_binding`; receipt cannot settle or construct |

Lifecycle completion after job replacement, expiry or replay saturation fails ordinary settlement without consuming any reservation; a prior network-candidate receipt can still construct from its original immutable template within the same live registry with `source_job_active=false` and `requires_canonical_chain_check=true`.

### Phase separation and future gates

Ordinary share replay protection, candidate discovery, candidate construction, candidate admission and authorization to submit are distinct. A stale/saturated job never regains ordinary share-credit eligibility. Future MP-003 through MP-006 integration must add: bounded stale verification work; global candidate-identity deduplication across sessions and jobs keyed by authoritative block identity; canonical-parent validation; duplicate RPC suppression; unknown-outcome recovery; and persistent block submission receipts (see `RELEASE-GATES.md`).

### Future validation performance note

`TemplateSnapshot` validation currently reparses the complete block template during `JobRegistry::issue` (and validation is repeated for immutable template snapshots). MP-003/MP-007 should evaluate validating once at immutable template admission and safely sharing the validated object across workers, without weakening validation guarantees. This is a recorded future optimization opportunity, not implemented or used to relax validation in MP-002-R1.

## MP-003 server integration and validation seal

- **Validated immutable template seal (admission performance correction):**
  `TemplateSnapshot::freeze(const Spec&)` and `admit_block_template` now compute
  a private `const bool validated_` once from the deep-frozen content, including
  canonical full-template reparse equality, hashing-blob/tree/count/nonce8
  placement, metadata and exact prefix bounds/consistency. `JobRegistry::issue`
  validates only `snapshot->validated()` plus cheap request/share-difficulty
  fields instead of reparsing the complete block template for every worker job.
  Public `freeze` of a tampered/invalid full-template spec seals as invalid and
  fails closed (`IssueStatus::invalid_request`); there is no mutable alias and no
  way for a caller to forge the seal. Jobs/sessions share the same immutable
  `shared_ptr<const TemplateSnapshot>` with no per-worker block copying.
  Qualification includes tampered-blob/mutated-spec adversarial regressions.
- **Monotonic server expiry helpers:** `expire_active_job(session)` and
  `expire_all_active_jobs()` retire active jobs as `JobState::expired` without
  altering authentication/session state. The server drives them from
  `std::chrono::steady_clock` deadlines (`job_ttl_ms`, `template_ttl_ms`), while
  the legacy wall-clock `expire(now_unix_ms)` remains for offline callers/tests.
- **Global tip/template invalidation:** on an admitted template publication the
  server issues fresh jobs for every active session on its owner loop (and calls
  `mark_reorg` when the mock source declares a reorg) before queued work is
  processed. Existing active jobs retire as superseded/reorg/height-advanced and
  cannot regain ordinary share credit; if fresh issuance fails due nonce/identity
  exhaustion, the old incompatible job is expired rather than left eligible.
- **Stale candidate handling:** authoritative stale receipts never settle for
  ordinary share credit; a genuine stale network-target candidate can still be
  constructed within the original live registry and is delivered to the bounded
  mock sink with `requires_canonical_chain_check=true`. Its mock admission is not
  submitblock authorization or chain confirmation.
- **Fail-closed identity exhaustion test hooks:** `JobRegistryConfig` has
  optional initial monotonic session/generation/wire counter values (default 0).
  They support qualification of explicit `session_id_exhausted`,
  `generation_exhausted` and `wire_id_exhausted` paths; they are not restart
  persistence/recovery (MP-006 remains open).
- **Single-owner server execution:** the headless server owns the registry,
  allocator, templates, verification windows and candidate sink calls on one
  `poll` event-loop thread. Verification is bounded synchronous with
  per-connection/global window admission and deferred per-iteration backpressure;
  no worker threads or registry locks are introduced in MP-003-R1. Outstanding
  receipts are scoped to one synchronous request and bounded by configuration.
- **MP-003-R1 work subscription intent:** `work_subscribed` is distinct from
  `ConnectionState::active`. An authenticated worker becomes subscribed on its
  first `getjobtemplate` (even if no template/job is available), keeps that
  intent across template unavailability/expiry and individual job expiry, and
  automatically receives a fresh job push on the next valid template
  publication. Disconnect/session close drops the connection and intent; no
  pushes go to closed/unauthenticated sessions. Duplicate requests/page reuse
  never create duplicate subscriptions.
- **MP-003-R1 monotonic deadline integrity:** `active_job_issued_ms` is preserved
  whenever the same job identity is reused (repeated `getjobtemplate` or
  duplicate-active publication). Only genuinely new issued work gets a fresh
  deadline. Deadline validation uses fresh monotonic time at poll wakeup,
  pending-frame dispatch, getjobtemplate, submission admission, before
  verification reservation, before authoritative settlement, and before writes.
  Expiry removes unsent queued pushes and refuses ordinary share credit; stale
  network candidates remain constructed/mock-admitted with canonical-chain-check
  semantics only. `ServerMonotonicClock` plus pre-dispatch/dispatch hooks give
  deterministic exact-boundary tests without relying on real-time sleeps.
  Wall-clock `issued_unix_ms` is informational metadata and cannot drive local
  expiry.

## MP-008D1 timestamp-refresh predecessor credit

`JobRegistry` distinguishes an exact timestamp-only template refresh from every
other same-height replacement and keeps at most one bounded predecessor credit
slot per session:

- **Qualification:** same height, previous hash and network difficulty; full
  parsed templates identical except `header.timestamp`, which must be strictly
  newer; same session/login and clamped share difficulty. A changed transaction
  set, parent, nonce8, version, difficulty, coinbase/unlock or non-timestamp
  field never qualifies.
- **Bounded lifetime:** `timestamp_refresh_grace_ms` (server CLI
  `--timestamp-refresh-grace-ms`, default `30000`, bounded maximum `600000`,
  `0` disables) starts at successor issuance. When the predecessor has a
  monotonic issuance timestamp and the server has `job_ttl_ms > 0`, the deadline
  is also capped at `old_issued_monotonic_ms + job_ttl_ms`; credit never extends
  the original job TTL. The server owns monotonic deadline enforcement and wakes
  for the earliest predecessor deadline; `expire_predecessors(now_ms)` erases
  expired/invalid slots and their replay maps.
- **Bounded memory / replay:** the slot holds only generation ids and a
  monotonic deadline; at most one per active session (`max_sessions`), matching
  the bounded retired job history. The predecessor's proof replay map is the
  only retired replay map retained, bounded by `max_replay_entries_per_job`;
  saturation fails closed by clearing the slot and returning
  `stale_replay_saturated`. History eviction clears the slot/replay map first.
- **Session ownership / immutability / authority:** only the owning session can
  resolve the predecessor identity; old `Job` template/pre-PoW/identity fields
  stay immutable and state stays `superseded_same_height`; the successor remains
  the sole active job. Any active-job retirement (height advance, reorg,
  template/authority invalidation or expiry, mining pause, session close,
  replay saturation) or a further timestamp refresh clears the slot before the
  old proof can be credited, preserving current-parent authority.
- **Observability:** `ServerMetrics` adds `timestamp_predecessor_credits` and
  `timestamp_predecessor_expirations`; logs emit
  `timestamp_predecessor_share_credited` / `timestamp_predecessor_expired`.

## Process restart and release gates

See [`RELEASE-GATES.md`](RELEASE-GATES.md). MP-001 deliberately does not claim persistence, monotonic-clock expiry, global tip invalidation, advertised share-difficulty cap versus network target and independent target policy, deep reorg/matured recovery, or legacy interoperability qualification; those are explicit release gates carried forward for later milestones.
