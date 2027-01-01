<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# Storage Schema (MP-006)

## Overview

This document describes the complete SQLite schema used by TST MicroPool for durable persistence.

## Version

**Current schema version: 6** (MP-011A-R4D)

Stored in `metadata` table with key `schema_version`. Schema v6 adds the
additive `chain_evidence.replacement_hash` column for verified
canonical-replacement evidence. Schema v5 adds a
unique index on `candidate_tombstones(admission_sequence)`. Schema v4 adds
the database provenance marker, canonical-identity tombstones and separate
active/retired capacity. Pre-v4 databases are migrated only with explicit
nonce provenance (see `docs/NONCE-EPOCHS.md` and
`receipts/mp-006-r4/N-01-MIGRATION-PROVENANCE.md`).

## Tables

### metadata

Key-value metadata store.

```sql
CREATE TABLE metadata (
    key TEXT PRIMARY KEY,
    value TEXT NOT NULL
);
```

Keys:
- `schema_version` - Integer schema version (current: 6 as of MP-011A-R4D)
- `database_provenance` - `native-r4` for a database created by R4 or later,
  or `legacy-vN-acknowledged` for a v1/v2/v3 database migrated with explicit
  operator acknowledgement. The v4 -> v5 and v5 -> v6 upgrades preserve it unchanged
- `database_nonce_floor` - The nonce floor recorded at creation/migration;
  recovery reserves `max(floor, persisted + 1)`

### candidates

Authoritative admitted candidate ledger. One row per candidate, keyed by `admission_sequence`.

```sql
CREATE TABLE candidates (
    admission_sequence INTEGER PRIMARY KEY,
    canonical_block_hash BLOB(32) NOT NULL UNIQUE,
    pow_hash BLOB(32) NOT NULL,
    cycle_digest BLOB(32) NOT NULL,
    height INTEGER NOT NULL,
    previous_hash BLOB(32) NOT NULL,
    template_id TEXT NOT NULL,
    template_content_digest BLOB(32) NOT NULL,
    nonce8 INTEGER NOT NULL,
    search_nonce INTEGER NOT NULL,
    proof BLOB(128) NOT NULL,
    share_difficulty TEXT NOT NULL,
    network_difficulty TEXT NOT NULL,
    pre_pow BLOB NOT NULL,
    serialized_block BLOB NOT NULL,
    hashing_blob BLOB NOT NULL,
    miner_tx_unlock_time INTEGER NOT NULL,
    session INTEGER NOT NULL,
    job_generation INTEGER NOT NULL,
    wire_id_numeric INTEGER NOT NULL,
    wire_id_text TEXT NOT NULL,
    admission_parent_class INTEGER NOT NULL,
    authority_generation INTEGER NOT NULL,
    daemon_generation INTEGER NOT NULL,
    admitted_ms INTEGER NOT NULL,
    lifecycle_state INTEGER NOT NULL,
    submission_attempts INTEGER NOT NULL DEFAULT 0,
    confirmations INTEGER NOT NULL DEFAULT 0,
    chain_height INTEGER NOT NULL DEFAULT 0,
    canonical INTEGER NOT NULL DEFAULT 0,
    matured INTEGER NOT NULL DEFAULT 0,
    eligibility_failed INTEGER NOT NULL DEFAULT 0,
    last_eligibility_failure TEXT NOT NULL DEFAULT '',
    last_observation INTEGER NOT NULL DEFAULT 0
);
```

**Indexes:**
- `idx_candidates_height` on `height`
- `idx_candidates_lifecycle` on `lifecycle_state`
- `idx_candidates_canonical` on `canonical`
- `idx_candidates_session` on `session`

**Constraints:**
- `canonical_block_hash` UNIQUE — enforces canonical identity at storage layer
- All difficulty values stored as TEXT (decimal string) — never REAL
- `proof` stored as 128-byte BLOB (32 × 32-bit edges)
- `wire_id_numeric` + `wire_id_text` encode the WireId type/text distinction

### submission_intentions

Durable submission intention records. One row per submission attempt authorization.

```sql
CREATE TABLE submission_intentions (
    id INTEGER PRIMARY KEY AUTOINCREMENT,
    candidate_admission_sequence INTEGER NOT NULL,
    attempt_generation INTEGER NOT NULL,
    controller_lifetime INTEGER NOT NULL,
    transport_lifetime INTEGER NOT NULL,
    height INTEGER NOT NULL,
    parent_hash BLOB(32) NOT NULL,
    network_difficulty TEXT NOT NULL,
    authority_generation INTEGER NOT NULL,
    deadline_ms INTEGER NOT NULL,
    gate_epoch INTEGER NOT NULL,
    created_ms INTEGER NOT NULL,
    FOREIGN KEY(candidate_admission_sequence) REFERENCES candidates(admission_sequence)
);
```

**Indexes:**
- `idx_submission_intentions_candidate` on `candidate_admission_sequence`
- `idx_submission_intentions_generation` on `attempt_generation`

**Purpose:** Establishes that transmission *may have occurred* for this candidate/attempt. Not evidence of actual transmission.

### submission_attempts

Transmission evidence and outcomes. One row per actual submission attempt.

```sql
CREATE TABLE submission_attempts (
    id INTEGER PRIMARY KEY AUTOINCREMENT,
    candidate_admission_sequence INTEGER NOT NULL,
    attempt_generation INTEGER NOT NULL,
    started_ms INTEGER NOT NULL,
    finished_ms INTEGER NOT NULL,
    outcome INTEGER NOT NULL,
    request_fully_sent INTEGER NOT NULL,
    response_received INTEGER NOT NULL,
    transmission_started INTEGER NOT NULL,
    request_bytes_sent INTEGER NOT NULL,
    response_bytes INTEGER NOT NULL,
    rpc_error_code INTEGER NOT NULL,
    status TEXT NOT NULL,
    detail TEXT NOT NULL,
    late INTEGER NOT NULL,
    controller_lifetime INTEGER NOT NULL,
    transport_lifetime INTEGER NOT NULL,
    FOREIGN KEY(candidate_admission_sequence) REFERENCES candidates(admission_sequence)
);
```

**Indexes:**
- `idx_submission_attempts_candidate` on `candidate_admission_sequence`
- `idx_submission_attempts_generation` on `attempt_generation`

**Outcome values (SubmissionTransportOutcome):**
- 0 = not_submitted
- 1 = accepted
- 2 = rejected
- 3 = unknown

### chain_evidence

Reconciliation observations. One row per chain observation event.

```sql
CREATE TABLE chain_evidence (
    id INTEGER PRIMARY KEY AUTOINCREMENT,
    candidate_admission_sequence INTEGER NOT NULL,
    observed_ms INTEGER NOT NULL,
    chain_height INTEGER NOT NULL,
    top_hash BLOB(32) NOT NULL,
    candidate_hash BLOB(32) NOT NULL,
    candidate_height INTEGER NOT NULL,
    orphan_status INTEGER NOT NULL,
    canonical INTEGER NOT NULL,
    confirmations INTEGER NOT NULL,
    depth INTEGER NOT NULL,
    unlock_time INTEGER NOT NULL,
    matured INTEGER NOT NULL,
    state_before INTEGER NOT NULL,
    state_after INTEGER NOT NULL,
    event TEXT NOT NULL,
    observation INTEGER NOT NULL,
    replacement_hash BLOB(32) NOT NULL,
    FOREIGN KEY(candidate_admission_sequence) REFERENCES candidates(admission_sequence)
);
```

**Indexes:**
- `idx_chain_evidence_candidate` on `candidate_admission_sequence`
- `idx_chain_evidence_observed` on `observed_ms`

**Observation values (ReconciliationObservation):**
- 0 = none
- 1 = not_observable
- 2 = alternative_chain
- 3 = canonical
- 4 = inconclusive_contradictory
- 5 = stale_chain_changed
- 6 = inconclusive_timeout
- 7 = canonical_replaced (explicit verified canonical-replacement evidence;
  noncanonical `block_reorganized_out` row with a distinct nonzero
  `replacement_hash` and depth matching the fenced replacement header)

### nonce_epoch

Persistent nonce allocation state. Single row with key `'current'`.

```sql
CREATE TABLE nonce_epoch (
    key TEXT PRIMARY KEY,
    epoch INTEGER NOT NULL,
    next_sequence INTEGER NOT NULL,
    allocated_count INTEGER NOT NULL,
    reserved_at_ms INTEGER NOT NULL,
    process_start_ms INTEGER NOT NULL
);
```

**Fields:**
- `epoch` - Current 32-bit epoch (high 32 bits of nonce8)
- `next_sequence` - Next 32-bit sequence to allocate (low 32 bits of nonce8)
- `allocated_count` - Total allocations in this epoch
- `reserved_at_ms` - Wall-clock timestamp when epoch was reserved
- `process_start_ms` - Wall-clock timestamp of process that reserved this epoch

**Nonce8 Format:** `(epoch << 32) | sequence` encoded little-endian.

**Safety:** On restart, a fresh epoch is allocated. Previous epoch's unused sequence space is abandoned. See `docs/NONCE-EPOCHS.md` for limitations.

### candidate_tombstones

Compact retired canonical identities. One row per archived candidate,
committed in the same transaction as archival. Tombstones survive archive
pruning, so a pruned block identity is still refused as a duplicate.

```sql
CREATE TABLE candidate_tombstones (
    canonical_block_hash BLOB(32) PRIMARY KEY,
    admission_sequence INTEGER NOT NULL,
    height INTEGER NOT NULL,
    nonce8 INTEGER NOT NULL,
    epoch INTEGER NOT NULL,
    retired_ms INTEGER NOT NULL,
    reason TEXT NOT NULL
) WITHOUT ROWID;
```

**Indexes:**
- `idx_candidate_tombstones_epoch` on `epoch`
- `idx_candidate_tombstones_sequence` UNIQUE, non-partial on the sole key
  column `admission_sequence` (schema v5; open verifies the full definition)

**Bound:** `--persistence-max-candidate-tombstones` (default 1,000,000).
When the bound is reached, archival fails closed with an explicit diagnostic;
tombstones are never silently deleted.

**Recovery high-water:** `max_admission_sequence` is the maximum over the
union of `candidates` and `candidate_tombstones`, so pruning a higher retired
sequence cannot lower the allocation high-water. The store also checks sequence
uniqueness across both tables on every admission. During recovery it checks
each tombstone's fields and unique sequence, requires a matching tombstone for
every retained archived candidate, and rejects tombstones that conflict with
any retained candidate. Tombstone epochs contribute to nonce rollback
detection, even after pruning. Schema v5 adds the unique sequence index, so the
sequence lookup and `MAX(admission_sequence)` use covering-index searches.

## Schema v6 (MP-011A-R4D)

Additive over v5: `ALTER TABLE chain_evidence ADD COLUMN replacement_hash
BLOB(32) NOT NULL DEFAULT X'00...00'` with the all-zero default for legacy
evidence rows. The v5 -> v6 migration runs inside the recovery
`BEGIN IMMEDIATE` transaction and is one-way. A pre-R4D (schema v5) binary
rejects a v6 database with `unsupported_schema_version` before reading or
writing any row, so downgrade requires restoring a verified pre-upgrade
backup. That restore resets nonce state and discards post-upgrade lifecycle and
deduplication state: read the upgraded database's current `nonce_epoch` and
start the older binary with `--nonce-epoch` above it, and preserve the upgraded
database/logs because post-backup blocks will not be reconciled. Old schema v5
evidence rows remain valid with the zero replacement
identity; new `canonical_replaced` evidence requires a distinct nonzero
replacement hash, `orphan_status=false`, `canonical=false` and a depth
relation matching `chain_height = depth + candidate_height + 1`. Invalid or
inconsistent replacement evidence fails closed at the write boundary and on
recovery validation.

## Schema v5 (MP-007B P1-D)

Additive over v4: `CREATE UNIQUE INDEX idx_candidate_tombstones_sequence ON
candidate_tombstones(admission_sequence)`. Fresh databases and migrated v4
databases have the identical schema. The v4 -> v5 migration runs inside the
recovery `BEGIN IMMEDIATE` transaction; duplicate sequences or invalid
tombstones fail closed with `database_corrupt` before any nonce reservation,
and rollback leaves the v4 database unchanged. Open validates the complete
index definition: it must be non-partial, UNIQUE, with `admission_sequence` as
its sole key column; malformed, partial, composite or missing indexes fail
closed as `database_corrupt`. A v4 database's
`database_provenance` and `database_nonce_floor` are preserved; legacy
v1/v2/v3 upgrades still record `legacy-vN-acknowledged` and the operator
floor. `PRAGMA journal_mode=WAL` and `synchronous=FULL` remain mandatory and
are verified on every open.

## Active and retired capacity

Schema v4 separates current work from historical records:

- active candidates are `candidates WHERE archived = 0`;
- active intentions/attempts/evidence are those attached to unarchived
  candidates; archived evidence has its own bound
  (`max_archived_candidates × max_chain_evidence_per_candidate`) and never
  consumes active evidence capacity;
- archived candidates are bounded by
  `--persistence-max-archived-candidates` and pruned oldest-first inside the
  archive transaction, excluding protected archived `confirmed` (immature
  canonical) rows; if only protected rows remain at the bound, archival fails
  closed with an explicit diagnostic instead of pruning them;
- archived candidate rows retain identity, intention, attempt and evidence
  history until pruned; pruned children are deleted with the row, while the
  tombstone keeps canonical duplicate protection.

See `receipts/mp-006-r4/N-02-RETIRED-CAPACITY.md`.

## Integer Representation

### UInt128 (difficulty, etc.)

Stored as **TEXT** containing decimal representation (e.g., `"12345678901234567890"`).

Rationale:
- Exact representation without floating-point conversion
- No precision loss for values > 2^53
- Human-readable in database tools
- Lexicographic ordering not required (queries use application-level comparison)

Functions:
- `format_uint128_decimal()` → TEXT
- `parse_uint128_decimal()` → UInt128

### UInt64 (height, timestamps, etc.)

Stored as **INTEGER** (SQLite 64-bit signed integer).

Range: 0 to 2^63-1 (sufficient for all blockchain heights and millisecond timestamps).

### UInt32 (sequence, epoch, etc.)

Stored as **INTEGER**.

## Binary Representation

### Hash32 (32-byte hashes)

Stored as **BLOB(32)**.

### ProofEdges (32 × 32-bit edges = 128 bytes)

Stored as **BLOB(128)**.

### WireId

Encoded as two columns:
- `wire_id_numeric` INTEGER (0 or 1)
- `wire_id_text` TEXT (the job_id string)

### BlockState / BlockEvent / CandidateParentClass / ReconciliationObservation

Stored as **INTEGER** (enum ordinal values).

## PRAGMA Settings

Applied on every connection:

```sql
PRAGMA journal_mode = WAL;
PRAGMA synchronous = FULL;
PRAGMA busy_timeout = 5000;
PRAGMA wal_autocheckpoint = 1000;
PRAGMA foreign_keys = ON;
```

## Integrity Constraints

1. **Canonical identity uniqueness**: `candidates.canonical_block_hash` UNIQUE
2. **Foreign key integrity**: All child tables reference `candidates.admission_sequence`
3. **NOT NULL**: All critical fields are NOT NULL
4. **Enum bounds**: Application validates enum values on write

## Recovery Invariants

After crash recovery:
- Every row in `candidates` has valid `canonical_block_hash`, `pow_hash`, `cycle_digest`
- Every `submission_intentions` row references existing candidate
- Every `submission_attempts` row references existing candidate
- Every `chain_evidence` row references existing candidate
- `nonce_epoch` contains exactly one row with key `'current'`
- `metadata` contains the current supported schema version (`6`)
- Every `templates` row is independently validated; every candidate references a validated template digest
- Every `submission_intentions` row has unique canonical block identity; every attempt matches one intention/candidate; evidence transitions are continuous/coherent
- `safety_state` contains the durable storage-saturation latch row id=1

## MP-006-R2 schema additions (version 2)

### templates (content-addressed immutable template persistence)

Primary key `content_digest BLOB(32)`; stores `template_id TEXT`, `height`,
`previous_hash BLOB(32)`, `network_difficulty TEXT`, `pre_pow_prefix BLOB`,
`original_blob BLOB` (exact full block template bytes), `hashing_blob BLOB`,
header fields (`header_major_version`, `header_minor_version`,
`header_timestamp`, `header_previous_hash`, `header_nonce8`,
`header_search_nonce`, `header_proof BLOB(128)`), `coinbase_height`,
`miner_tx_unlock_time`, `miner_tx BLOB`, `miner_tx_hash BLOB(32)`,
`transaction_count`, `tx_hashes_blob BLOB` (packed 32-byte hashes),
`transaction_tree_root BLOB(32)`. Inserted once per content digest in the same
transaction as candidate admission; candidates reference
`template_content_digest`.

### submission_intentions additions

`canonical_block_hash BLOB(32) NOT NULL`; unique indexes:
`idx_submission_intentions_canonical_unique(canonical_block_hash)` and existing
`idx_submission_intentions_unique(candidate_admission_sequence,
attempt_generation)`. Attempts have unique
`idx_submission_attempts_unique(candidate_admission_sequence,
attempt_generation)` supporting atomic late-ack UPSERT.

### safety_state

```sql
CREATE TABLE safety_state (
    id INTEGER PRIMARY KEY CHECK (id = 1),
    storage_saturated INTEGER NOT NULL,
    storage_saturation_reason TEXT NOT NULL,
    observed_ms INTEGER NOT NULL
);
```

Durable saturation latch row initialized atomically with schema; updated
synchronously on latch transitions; restored on recovery.

### Strict decoding / validation

All persisted fields require exact SQLite storage classes, 32/128-byte blob
widths, 0/1 booleans, bounded enum ordinals, canonical UInt128 decimal text,
uint32/uint64 range checks and configured record-count bounds. Any malformed or
contradictory record fails recovery closed with diagnostics.

## Migration Policy

- Schema version stored in `metadata`
- Newer schema version → explicit rejection
- Empty schema v1 migrates explicitly to v2 in one transaction; schema v1 with
  authoritative records is rejected fail-closed because immutable template
  snapshots cannot be reconstructed
- v4 -> v5 migration is explicit, transactional and additive; duplicate or
  corrupt tombstones fail closed before reservation and roll back completely
- v5 -> v6 migration is additive (`chain_evidence.replacement_hash`) and
  one-way; older binaries refuse v6 with `unsupported_schema_version`
- No destructive automatic migration; no silent record loss

## Performance Notes

- WAL mode allows concurrent readers during writes
- `wal_autocheckpoint = 1000` limits WAL growth (~1000 pages ≈ 4MB)
- Periodic explicit `PRAGMA wal_checkpoint(PASSIVE)` during operation
- `PRAGMA wal_checkpoint(TRUNCATE)` on clean shutdown
- Indexes optimized for recovery query patterns (by candidate, by time)
## Schema v3 (MP-006-R3)

Additive over v2 (exact DDL: `MIGRATION_V2_TO_V3_DDL` in
`src/persistence/persistence.cpp`; fresh databases are created directly at
v3). Migration runs in the recovery transaction and rolls back completely on
any failure.

| Table | Added columns / objects | Meaning |
|---|---|---|
| `candidates` | `admitted_lifetime`, `admitted_wall_ms`, `archived` (0/1), `archive_reason`, `archived_lifetime`; indexes `idx_candidates_archived`, `idx_candidates_template` | Clock domain of admission; archival state. Controller reasons: `matured`, `orphaned`, `rejected`, `not_sent` (attempted candidates, after `--archive-hold-ms`), `confirmed_immature` (canonical confirmed-immature candidates under hot pressure or after the hold) and `abandoned_stale` (never-intended candidates beyond `--stale-candidate-depth`). The archive transaction refuses unresolved states (`accepted`, `unknown_outcome`, `submission_attempted`, pre-admission) and compacts `pre_pow`/`serialized_block`/`hashing_blob` plus templates no unarchived candidate references. Archived `confirmed` (immature canonical) rows are protected from pruning until they transition to `matured` or `orphaned`; protected capacity exhaustion fails closed. No schema change is required (additive data in the existing `archive_reason` column) |
| `submission_intentions` | `lifetime`, `created_wall_ms` | Clock domain of the intention |
| `submission_attempts` | `lifetime`, `finished_wall_ms` | Clock domain of the attempt |
| `chain_evidence` | `evidence_index`, `lifetime`, `observed_wall_ms`; UNIQUE `idx_chain_evidence_order(candidate_admission_sequence, evidence_index)` (replaces the `observed_ms` index) | Durable per-candidate order; timestamps informational |
| `nonce_epoch` | `lifetime_seq` | Lifetime that holds the reservation |
| `process_lifetimes` (new) | `lifetime_seq` PK, `nonce_epoch` UNIQUE, `first_sequence`, `started_wall_ms`, `monotonic_at_start_ms`, `boot_id` | One row per process lifetime that reserved an epoch |

Ordering rule: evidence is read `ORDER BY candidate_admission_sequence,
evidence_index`; recovery requires `evidence_index` to be contiguous from 1
and the row id to increase with it. `observed_ms` (monotonic) is compared
only between rows of the same nonzero `lifetime`; lifetime 0 marks legacy v2
rows. Wall-clock columns are never used for ordering or validation.
