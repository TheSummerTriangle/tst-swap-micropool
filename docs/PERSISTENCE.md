<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# Durable Persistence (MP-006)

## Overview

MP-006 implements durable storage and crash-safe recovery for TST MicroPool. The pool preserves authoritative candidate records, exact block identities, submission intentions, uncertain outcomes, reconciliation evidence, and nonce allocation state across process restarts.

## Architecture

### Storage Backend

**SQLite 3.55.0** in WAL (Write-Ahead Logging) mode with `synchronous=FULL`:
- Single-writer transactional architecture matching the server's single-owner event loop
- Atomic commits with `BEGIN IMMEDIATE` / `COMMIT` / `ROLLBACK`
- Automatic crash recovery on database open
- Periodic WAL checkpointing
- Public domain license, zero-configuration, cross-platform

See `docs/STORAGE-ARCHITECTURE.md` for the full evaluation and decision rationale.

### Schema

See `docs/STORAGE-SCHEMA.md` for complete schema documentation.

Key tables:
- `metadata` - schema version, key-value metadata
- `candidates` - admitted candidates with full block data and lifecycle state
- `submission_intentions` - durable submission intention records
- `submission_attempts` - transmission evidence and outcomes
- `chain_evidence` - reconciliation observations
- `nonce_epoch` - persistent nonce allocation state

All 128-bit and 64-bit integers stored as TEXT (decimal) or BLOB — never REAL.

### Persistence Worker

Dedicated background thread with bounded command/completion queues:
- Immutable command objects submitted from owner loop
- Each command executes in its own `BEGIN IMMEDIATE` transaction
- Completion callbacks delivered back to owner loop
- Backpressure via bounded queue capacity
- Critical failures revoke unsafe permits, pause mining, preserve diagnostics

## Durability Guarantees

| Operation | Durability Point | Recovery Behavior |
|-----------|------------------|-------------------|
| Candidate admission | After `COMMIT` of admission transaction | Recovered candidate enters `admitted` state; eligibility re-evaluated |
| Submission intention | After `COMMIT` of intention transaction | Unknown-outcome recovery; no blind retry |
| Nonce epoch reservation | After `COMMIT` of epoch record | Fresh epoch allocated on restart; previous epoch abandoned |
| Reconciliation evidence | After `COMMIT` of evidence transaction | Preserved; recovery continues from last evidence |

### Submission Intention Ordering

1. Candidate independently verified
2. Candidate constructed and validated
3. Candidate durably admitted
4. Fresh submission eligibility established
5. **Submission intention durably committed** ← persistence boundary
6. Transmission permit authorized
7. Mock submission may begin
8. Transport outcome recorded
9. Chain reconciliation performed

No mock submission write begins before the durable intention commit succeeds.

## Crash Recovery

### Recovered States

On restart, the system recovers:
- Admitted candidates with no durable submission intention → `admitted` state
- Durable intentions without recorded outcomes → `unknown_outcome` reconciliation
- Definitively not-sent attempts → `submission_not_sent`, no retry
- Daemon-accepted outcomes → `accepted`, reconciliation proceeds
- Daemon-rejected outcomes → `rejected`, reconciliation proceeds
- Unknown outcomes → conservative `unknown_outcome` reconciliation
- Confirmed blocks → `confirmed`
- Matured blocks → `matured`
- Orphaned blocks → `orphaned`

### Recovery Policies

- **No automatic retransmission** of previously attempted identities
- **Interrupted durable intentions** enter conservative reconciliation
- **Absence from chain** does not authorize retransmission
- **Reconciliation uses exact canonical block identity**
- **Existing confirmation/maturity rollback semantics** remain intact
- **Recovered state distinguished** from newly observed chain evidence
- **Persisted chain evidence does not** automatically establish current authority

### Nonce Epoch Safety

- Persistent epoch/next-sequence stored in `nonce_epoch` table
- On restart: fresh epoch allocated, previous epoch abandoned
- Unused reserved nonce space may be abandoned
- **Reusing previously allocated nonce space is not acceptable**
- Database corruption does not silently reset nonce allocation
- **Limitation**: Local database alone cannot guarantee globally unique epochs after arbitrary storage rollback (documented in `docs/NONCE-EPOCHS.md`)

## Process Ownership

- Exclusive SQLite locking + advisory file lock prevents concurrent writers
- Second process fails at startup with clear error
- PID file not relied upon as exclusive guarantee
- Documented distinction between process-level ownership and SQLite transaction-level locking

## Failure Handling

Explicit handling of:
- Disk full → revoke unsafe permits, pause mining, preserve diagnostics
- Read-only filesystem → same
- Permission errors → same
- Database corruption → fail closed, integrity check on open
- Interrupted transaction → automatic rollback on recovery
- Failed synchronization → retry with backoff
- Database lock contention → busy timeout, then fail
- Storage worker failure → critical failure state
- Queue saturation → backpressure to owner loop
- Unsupported schema → explicit rejection
- Missing database → clean start
- Truncated journal → SQLite automatic recovery
- Unexpected record contents → validation fails closed

**Never silently falls back to volatile-only mining**.

## Storage Bounds

| Limit | Default | Description |
|-------|---------|-------------|
| `max_candidates` | 10,000 | Maximum **active** (unarchived) candidates |
| `max_templates` | 10,000 | Maximum content-addressed immutable template rows |
| `max_submission_attempts_per_candidate` | 32 | Per-candidate attempt history |
| `max_chain_evidence_per_candidate` | 64 | Per-candidate reconciliation evidence |
| `max_total_submission_attempts` | 100,000 | Active intention/attempt cap |
| `max_total_chain_evidence` | 200,000 | Active evidence cap |
| `max_archived_candidates` | 4,096 | Retired rows retained; oldest pruned transactionally |
| `max_candidate_tombstones` | 1,000,000 | Retired canonical identities (durable dedup) |
| `max_pending_commands` | 256 | Worker command queue depth |
| `max_pending_completions` | 256 | Worker completion queue depth |

- Active and retired capacity are separate: retention frees active capacity
- Retired rows are bounded and pruned oldest-first in the archive transaction
- Canonical duplicate identities survive pruning as compact tombstones
- Unresolved candidates are never evicted or archived
- Tombstones are never silently deleted; a separate bound fails closed with
  an explicit operator diagnostic

## Schema Versioning

- Explicit `schema_version` in `metadata` table
- Current version: **6** (v6 chain_evidence.replacement_hash; v5 unique tombstone sequence index; v4 provenance/tombstones/retired capacity; v3 evidence order; v2 normalized templates, canonical intention uniqueness, safety state)
- Deterministic initial schema creation
- Transactional schema changes where supported
- Explicit rejection of unsupported newer versions
- Validation before migration
- No destructive automatic migration
- No silent record loss
- R2: empty schema v1 migrates explicitly; v1 with authoritative data is rejected fail-closed (missing immutable templates); newer schema versions rejected

## Observability

Machine-readable `PersistenceMetrics` for MP-008/MP-009:
- Storage health, schema version, database/WAL size
- Persisted candidates, submission intentions, unknown outcomes
- Recovery status, current nonce epoch, allocation high-water mark
- Command/completion queue depth, commit latency percentiles
- Recovery latency, startup latency, commit errors
- Last successful commit, integrity check result, mining pause reason
- Durable state distinguished from in-memory pending state

No credentials, private wallet material, or unnecessary raw block data exposed.

## Qualification

### Crash Injection Testing

Subprocess-based crash test harness terminating at deterministic boundaries:
- Before/after candidate admission commit
- Before/after nonce epoch reservation commit
- Before/after submission intention commit
- Before/after permit authorization
- During/after mock transmission
- During reconciliation
- During schema initialization/migration/checkpoint

Verifies:
- No duplicate submission
- No reused allocated nonce epoch/range
- No fabricated acceptance
- No missing committed candidate
- Correct unknown-outcome recovery
- Explicit handling of incomplete uncommitted work
- Correct preservation of immutable candidate identity
- Continued safe reconciliation

### Qualification Matrix

All configurations pass:
- Debug, Release, ASan+LeakSan, UBSan, -Werror, TSAN
- Official Swap oracle comparison
- Independent Python differential checks
- Historical proof verification
- Exact historical block reconstruction
- Mock daemon fault injection
- MP-004 template lease regressions
- MP-005 submission isolation
- MP-005-R2 authority revocation
- Unknown-outcome reconciliation
- Storage saturation
- TST Miner CPU-only protocol interoperability
- Offline clean builds
- Dependency/provenance checks
- SPDX coverage
- Secret/local-path scans

### Durable Persistence Regressions Added

See R2 corrections and receipts under `docs/receipts/mp-006-r2/`.

- Crash injection matrix (see above)
- Persistent record integrity checks
- Mock submission request ledgers
- Nonce allocation evidence
- Recovery results
- Preliminary performance measurements

## Documentation

- `docs/STORAGE-ARCHITECTURE.md` - Architecture decision and durability model
- `docs/STORAGE-SCHEMA.md` - Complete schema documentation
- `docs/PERSISTENCE.md` - This file
- `docs/CRASH-RECOVERY.md` - Recovery procedures and policies
- `docs/NONCE-EPOCHS.md` - Nonce epoch format, persistence, and limitations
- `docs/BLOCK-SUBMISSION.md` - Updated with persistence integration
- `docs/BLOCK-LIFECYCLE.md` - Updated with recovery states
- `docs/CHAIN-RECONCILIATION.md` - Updated with durable reconciliation
- `docs/ARCHITECTURE.md` - Updated with persistence layer
- `docs/SERVER-CONFIGURATION.md` - Updated with persistence config
- `docs/RELEASE-GATES.md` - Updated with MP-006 gates
- `docs/PERFORMANCE.md` - Updated with persistence measurements
- `docs/PROVENANCE.md` - Updated with SQLite provenance
- `README.md` - Updated
- `ROADMAP.md` - Updated

## Evidence

Qualification records retained under `docs/receipts/mp-006/` in the development repository:
- Exact implementation commit
- Exact tested source commit
- Final PR head
- Storage architecture decision
- Dependency provenance (SQLite 3.46.1, SHA-256)
- Full build/test commands
- Sanitized logs
- Crash injection matrix
- Persistent record integrity checks
- Mock submission request ledgers
- Nonce allocation evidence
- Recovery results
- Preliminary performance measurements
- Known limitations
- SHA256SUMS

## Limitations

1. **Physical power-loss qualification**: This architecture is qualified for *process crash* recovery (SIGKILL, abort, power loss to process). Physical power-loss/storage-device failure qualification requires separate testing (OPEN gate).

2. **Database cloning/rollback**: A local database alone cannot guarantee globally unique nonce epochs after arbitrary storage rollback. This is documented in `docs/NONCE-EPOCHS.md`.

3. **Schema migration**: Not implemented in MVP; version mismatch causes explicit rejection.

4. **Concurrent writers**: Exclusive ownership enforced; second process fails at startup.

5. **Windows qualification**: Native Windows execution remains a separate qualification gate (NOT RUN).

## Remaining Production Gates

| Gate | Status |
|------|--------|
| Real multi-transaction daemon fixtures | BLOCKED |
| Official Boost 128-bit daemon path | NOT RUN |
| Live daemon interoperability | NOT RUN |
| Live canonical-parent validation | OPEN |
| Live block submission qualification | OPEN |
| Strict combined peak process memory | OPEN |
| Live deep reorganization qualification | OPEN |
| Production authentication/exposure | OPEN |
| Native Windows | NOT RUN |
| Physical mining | NOT RUN |
| Physical power-loss qualification | NOT RUN |

Only durable persistence gates demonstrated within authorized mock/process-crash scope are closed.

## MP-006-R1 corrections (tested source `7e6ef46...`)

Independent supervisor review superseded the prototype implementation summary.
Corrected and qualified behavior is recorded in `docs/receipts/mp-006-r1/`:

- SQLite 3.46.1 vendored amalgamation (version/source ID/SHA-256 and security
  configuration recorded); verified WAL + synchronous=FULL + foreign_keys PRAGMAs.
- Genuine exclusive process ownership via `PRAGMA locking_mode=EXCLUSIVE`
  enforced throughout startup/recovery/normal operation; second process rejected
  (separate process test + concurrent startup crash scenario).
- Transactional schema initialization (DDL inside transaction) and transactional
  recovery epoch reservation; fail-closed overflow/missing/corrupt state paths.
- Authoritative async candidate admission ordering (`pending_durable_admission`
  until persistence completion); durable submission intention before one-shot
  permit and transmission; duplicate/stale completions ignored.
- Immutable recovery data + dedicated controller restoration; unresolved
  intentions and in-flight states recover conservatively to `unknown_outcome`;
  persistent canonical dedup preserved; stale permits not restored; templates not
  fabricated.
- Critical persistence failure revokes queued permits, blocks new authorization,
  pauses mining, retires active work, emits operator diagnostics; never silently
  volatile-only.
- Real subprocess crash/restart qualification at exact named transaction and
  transmission boundaries (marker-before-SIGKILL) with persistent mock daemon
  ledger: 16 scenarios, 112 checks, PASS. Lost-ack demonstrates exactly one
  submission request; pre-transmission crashes demonstrate zero.
- Physical power-loss qualification remains NOT RUN (process-crash only).


## MP-006-R2 corrections (tested source `7c05809...`)

Supervisor review identified remaining correctness gaps after R1; corrected
implementation and evidence are recorded in `docs/receipts/mp-006-r2/`:

- **Complete immutable template persistence (R2-A):** normalized `templates`
  table keyed by `content_digest` PRIMARY KEY (content-addressed dedup, bounded
  by `max_templates`); stores full original template bytes, original hashing
  blob, template identity, parent/height/network difficulty, header consensus
  fields, Pre-PoW nonce8 prefix, coinbase data, packed transaction hashes,
  transaction count and tree root. Candidates reference content digest; no
  per-candidate template duplication or unbounded cache.
- **Independent recovery validation (R2-B):** persisted rows are untrusted;
  strict SQLite type/width/range/canonical-decimal decoding plus independent
  reconstruction/validation of template digest/identity, serialized block,
  canonical block hash, PoW/cycle digest, C29s proof, nonce8 insertion/hashing
  blob, search nonce, network/share target, coinbase unlock semantics,
  candidate/attempt identities, lifecycle/evidence transitions and relational
  invariants using existing qualified consensus primitives. No fabricated
  `VerificationReceipt` or registry authority; `RecoveryData.validated` gate;
  fail closed with actionable diagnostics; no silent skipping.
- **Persistent nonce initialization (R2-C):** transactional schema + initial
  epoch-0 reservation; explicit `open_or_create`/`create_new`/`open_existing`;
  clean creation vs interrupted initialization vs valid existing DB vs missing/
  corrupt allocation state distinguished; missing/corrupt committed nonce state
  and overflow fail closed; exact uint32/sequence range validation.
- **Durable intention uniqueness (R2-D):** unique canonical block identity on
  `submission_intentions.canonical_block_hash` plus candidate canonical
  uniqueness and generation uniqueness; intention transaction validates binding
  and atomically sets `submission_attempted`; unresolved intentions remain
  non-retransmittable; records never deleted.
- **Fresh post-commit authorization (R2-E):** durable intention carries
  immutable eligibility metadata only; matching completion revalidates fresh
  owner authority, current monotonic time/deadline, candidate integrity and
  storage health before one-shot gate authorization and permit/command.
- **Transport lifetime binding after recovery (R2-F):** restore preserves the
  actual server-supplied transport lifetime while issuing a fresh controller
  lifetime; old-process results/permits rejected; positive real-transport and
  full-server restart tests prove new admission/submission, actual RPC response
  delivery, recovered reconciliation queries and non-retransmission.
- **Durable saturation/failure propagation (R2-G):** durable `safety_state`
  latch written synchronously; restored/reconstructed saturation pauses mining
  without blind clearing; worker critical failure handler immediately revokes
  authorization gate; owner/completion storage-health checks close revocation
  windows; storage failure at pre-write boundary yields zero mock requests.
- **Atomic lifecycle evidence (R2-H):** outcome evidence + lifecycle state and
  chain evidence + lifecycle state commit in single transactions; controller
  suppresses separate lifecycle writes; crash regressions before/after outcome
  and after chain-evidence commit prove coherent state without invented
  observations.
- **Expanded qualification (R2-I):** 16 preserved R1 crash scenarios + 12
  expanded failure/crash groups (361 harness checks), SQL corruption mutations,
  nonce/open-mode failures, intention uniqueness across generations/lifetimes/
  process lifetimes, actual partial HTTP close/reset transmission, permission
  error, SQLite capacity exhaustion (startup+runtime), positive restart
  reconciliation, durable saturation, atomic crash windows. Six-config matrix:
  35/35 tests, 6,681 emitted checks, zero sanitizer findings. Physical
  power-loss remains **NOT RUN**.

Retained limitations: arbitrary rollback/clone/deletion of persisted state;
historical fixtures with epoch-0 nonce8 require test-only allocator alignment
for a *new* fixture after a fresh recovered epoch in the full-server restart
test (production recovery always reserves a fresh persisted epoch); physical
power-loss/device failure, live daemon/mainnet, live deep reorg, Windows,
multi-transaction fixtures and MP-007 performance optimization remain open/not
run.

## MP-006-R3 corrections (tested source `f5e7a17...`)

Corrections for the independent audit of R2 (`receipts/mp-006-audit-001/`,
PR #13). Full disposition: `receipts/mp-006-r3/AUDIT-FINDINGS-DISPOSITION.md`.

- **Durable evidence order (R3-B, AUD-P1-01).** Schema v3. Chain evidence is
  ordered by `evidence_index` (1-based, contiguous per candidate, allocated in
  the evidence transaction; UNIQUE with the candidate) and must agree with the
  AUTOINCREMENT row id. Every row, intention, attempt and admission carries
  the process `lifetime` (its clock domain). Monotonic timestamps are compared
  only within one nonzero lifetime; wall-clock columns are display only.
  `v1 -> v2 -> v3` migration is transactional (one `BEGIN IMMEDIATE` with
  validation and the new reservation); v2 evidence is indexed by insertion id
  and tagged lifetime 0 (legacy domain). `receipts/mp-006-r3/REBOOT-RECOVERY.md`.
- **Classified writes and bounds (R3-C, AUD-P1-02).** Every command completes
  with a `PersistenceWriteStatus` (`committed`, `not_enqueued_backpressure`,
  `rejected_duplicate`, `rejected_storage_bound`, `rejected_invalid_candidate`,
  `rejected_precondition`, `critical_failure`). Only `critical_failure` latches
  the store. Durable bounds are enforced inside the transaction (N committed,
  N+1 refused and rolled back); `SQLITE_FULL` is `rejected_storage_bound`.
  The queue reserves `critical_reserve` slots for critical writes; the
  controller never drops a durable write (ordered deferral queue, explicit
  backpressure; overflowing it is a persistence failure). The total-attempt
  bound is reserved per admitted identity and re-checked at the
  pre-transmission intention, so the outcome of a transmitted block is never
  refused. Soft limits (`admission_reserve`) pause mining before any hard
  bound can refuse a found block. `receipts/mp-006-r3/STORAGE-BOUNDS.md`.
- **Opaque authority (R3-D).** See `CANDIDATE-ADMISSION.md`; the write path
  revalidates every candidate before commit.
- **Retention (R3-E, AUD-P1-04).** Bounded hot ledger backed by durable
  history: terminal candidates are archived transactionally (row kept with
  intention/attempt/evidence; bulky blobs compacted); unresolved candidates
  are never archived; archived rows remain reconcilable within a configurable
  window (maturity is not finality); durable deduplication covers archived
  identities. MP-BETA-002: adaptive pressure retention archives already-
  resolved terminal candidates immediately through the same durable archive
  transaction when the hot ledger reaches its soft limit instead of waiting for
  `archive_hold_ms`; the configured hold remains in force below the soft limit.
  MP-011A-R2: canonical confirmed-immature candidates are likewise archived
  transactionally as `confirmed_immature` under hot pressure or after the hold.
  Archived confirmed-immature rows are protected: they are excluded from
  archive pruning until maturity or reorganization makes them terminal, are
  always retained as reconciliation summaries in addition to the configured
  unprotected summary budget (exempt from the archived depth window), and fail
  closed with an explicit diagnostic if protected capacity is exhausted.
  MP-011A-R4A: archived capacity refusals use bounded exponential backoff and
  reset when archived contents change, so chain advancement that matures
  protected rows clears saturation without raising the archive bound.
  `current_states.archived_*` telemetry counts retained archived lifecycle
  states; archived confirmed rows are not included in hot
  `current_states.confirmed`. Pending asynchronous archival does not count as
  reclaimed capacity: the hot soft-limit pause remains in force to preserve
  admission reserve until the durable archive commit completes.
  MP-011A-R4B: archived evidence transitions update in-memory lifecycle state
  only after the durable evidence write commits; rejection leaves the previous
  state intact for retry and restart recovery. Archived observation progress
  refreshes without a lifecycle transition. Volatile (persistence-disabled)
  runs derive archived lifecycle counts from the bounded summary set rather
  than retaining an unbounded per-sequence state map. Only archive-capacity
  refusals latch the durable saturation alarm; evidence-bound refusals are
  counted and logged without latching. Durable pruning removes pruned
  summaries before summary-budget trimming.
  `receipts/mp-006-r3/RETENTION-ARCHITECTURE.md`.
- **Hooks (R3-F).** Crash boundaries, fault injection, the partial-write seam
  and `CandidateForge` exist only in `tst_micropool_instrumented` /
  `mp-micropool-server-instrumented` (`MP_TEST_HOOKS`).
- **SQLite (R3-G).** 3.55.0, OMIT-based feature removal, DEFENSIVE,
  `trusted_schema=OFF`, strict read-back PRAGMA verification.
  `receipts/mp-006-r3/DEPENDENCY-HARDENING.md`.
- **Locking (R3-I).** `busy_timeout` is set first; the exclusive lock is taken
  before any recovery read; BUSY/LOCKED classify as `lock_contention`.
  Saturation-latch writes are asynchronous and retried from the owner tick;
  restore never replaces the gate or controller lifetime and never clears a
  latched failure.
- **Liveness (R3-J).** Four cases: no intention (fresh first intention after
  restart); intention committed but authorization lost (explicit abandonment,
  persisted as `submission_not_sent` with a durable-state precondition when the
  store is healthy, exposed as `abandoned_after_intention`); uncertain
  transmission (unknown outcome, reconciled, never retried); definitively
  attempted (outcome recorded). `receipts/mp-006-r3/PARTIAL-TRANSMISSION.md`.

Retained limits: physical power loss, native Windows, live deep
reorganization and real multi-transaction daemon fixtures remain NOT RUN;
rollback/clone limits are in `NONCE-EPOCHS.md`.

## MP-006-R4 corrections (N-01, N-02, N-03)

- **Legacy migration provenance (N-01).** Schema v1/v2 and unmarked schema v3
  databases are refused (`unsafe_migration_refused`) before any epoch
  reservation or mining work. A supported upgrade requires
  `--persistence-acknowledge-legacy-migration` and
  `--persistence-legacy-migration-nonce-floor E` with `E` strictly above every
  epoch the database ever used. Fresh R4 databases record
  `database_provenance=native-r4`; migrated databases record
  `legacy-vN-acknowledged`. See `NONCE-EPOCHS.md` and
  `receipts/mp-006-r4/N-01-MIGRATION-PROVENANCE.md`.
- **Separate active/retired capacity (N-02, corrected in R4.1).** Active
  candidate, intention, attempt and evidence bounds count only unarchived
  rows. Archived rows are bounded by `max_archived_candidates` and pruned
  oldest-first inside the archive transaction, except protected archived
  canonical confirmed-immature rows, which are never pruned; when only
  protected rows remain at the bound, archival fails closed with an explicit
  diagnostic. `candidate_tombstones`
  preserves canonical duplicate protection. Archived evidence has its own
  total bound (`max_archived_candidates × max_chain_evidence_per_candidate`)
  and never consumes or is refused by active evidence capacity. The newly
  archived row is verified before pruning and is never its own prune victim;
  pruned sequences are removed from owner-loop reconciliation. Recovery
  derives the admission high-water from the union of retained candidates and
  tombstones. R4.3 also refuses admission at the durable store boundary if
  either table already contains the sequence, even after pruning. See `receipts/mp-006-r4/N-02-RETIRED-CAPACITY.md`,
  `receipts/mp-006-r4-1/` and `receipts/mp-006-r4-2/`.
- **ODR trust boundary (N-03).** C++ friendship is not a linker boundary;
  every consuming path retains independent runtime validation of admitted and
  recovered candidates. See `CANDIDATE-ADMISSION.md` and
  `receipts/mp-006-r4/AUTHORITY-BOUNDARY.md`.

## MP-006-R4.3 tombstone integrity (N3-01, N3-02)

Admission rejects an existing sequence across both retained rows and retired
tombstones. Schema v5 enforces sequence uniqueness at the storage layer with
`idx_candidate_tombstones_sequence`; open verifies that it is non-partial,
UNIQUE and has `admission_sequence` as its sole key column. The v4 -> v5
migration is transactional, preserves nonce provenance/floor, and refuses
duplicate or corrupt tombstones before reservation (rollback leaves the
database unchanged). Recovery validates
each tombstone's SQLite field types, ranges, reason, nonce epoch and unique
positive admission sequence. A tombstone that
matches a retained sequence or canonical hash must agree with that archived
row, and each retained archived row must have a matching tombstone.
The maximum epoch includes pruned identities and is compared with the previous
durable reservation. A malformed or contradictory tombstone returns
`database_corrupt`; an otherwise valid epoch beyond the reservation returns
`nonce_namespace_inconsistent`. Failure rolls back recovery before nonce
reservation, and the server creates its listener only after recovery and
controller restoration succeed.

## MP-011A-R4D schema v6 compatibility and downgrade

Schema v6 adds the additive `chain_evidence.replacement_hash` column for
explicit verified canonical-replacement evidence (observation value 7,
`canonical_replaced`). The v5 -> v6 migration is transactional and additive;
legacy evidence receives the all-zero replacement identity. Older binaries
built against schema v5 cannot safely read new evidence rows and refuse the
database as a whole with `unsupported_schema_version` before reading or writing
any record. Downgrade therefore requires restoring a verified pre-upgrade
backup (including the WAL checkpoint); do not edit `schema_version`, drop
`replacement_hash`, or copy v6 evidence rows into a v5 database. Restoring is
not lossless: before replacing the upgraded database, read its current
`nonce_epoch` value and start the older binary with `--nonce-epoch` at least
that epoch + 1. The restored backup also contains no lifecycle, chain-evidence
or deduplication (tombstone) state recorded after the backup, so the older
binary will not reconcile or deduplicate post-upgrade blocks. See
`docs/MAINNET-DEPLOYMENT.md#roll-back` and `docs/NONCE-EPOCHS.md`.
