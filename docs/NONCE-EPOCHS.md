<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# Nonce Epoch Persistence (MP-006)

## Nonce8 Format

Swap v11 uses an 8-byte nonce field in the block header, encoded little-endian.

**Structure:** `(epoch << 32) | sequence`

- `epoch` (32 bits, high): Process-run identifier, incremented on each restart
- `sequence` (32 bits, low): Monotonic allocation counter within epoch, never wraps

**Encoding:** Little-endian byte order (LSB first)

```
nonce8_bytes[0] = sequence & 0xFF
nonce8_bytes[1] = (sequence >> 8) & 0xFF
nonce8_bytes[2] = (sequence >> 16) & 0xFF
nonce8_bytes[3] = (sequence >> 24) & 0xFF
nonce8_bytes[4] = epoch & 0xFF
nonce8_bytes[5] = (epoch >> 8) & 0xFF
nonce8_bytes[6] = (epoch >> 16) & 0xFF
nonce8_bytes[7] = (epoch >> 24) & 0xFF
```

## Allocation Algorithm

```cpp
std::optional<uint64_t> Nonce8Allocator::allocate() noexcept {
    if (next_ > UINT32_MAX) return std::nullopt;  // Exhausted
    uint32_t sequence = static_cast<uint32_t>(next_);
    ++next_;
    ++allocated_;
    return (static_cast<uint64_t>(epoch_) << 32) | sequence;
}
```

**Properties:**
- Within one epoch, every allocation is unique
- 32-bit sequence never wraps (explicit exhaustion at 2^32)
- Exhaustion returns `std::nullopt` → mining pause, explicit error
- Allocator is non-copyable/non-movable (single-owner)

## Persistent State

Stored in `nonce_epoch` table:

```sql
CREATE TABLE nonce_epoch (
    key TEXT PRIMARY KEY,           -- Always 'current'
    epoch INTEGER NOT NULL,         -- Current epoch
    next_sequence INTEGER NOT NULL, -- Next sequence to allocate
    allocated_count INTEGER NOT NULL, -- Total allocations this epoch
    reserved_at_ms INTEGER NOT NULL,  -- Wall-clock when reserved
    process_start_ms INTEGER NOT NULL -- Wall-clock of owning process
);
```

## Restart Recovery

### On Clean Shutdown

1. Worker checkpoints WAL
2. `nonce_epoch` row reflects final state
3. Next start: fresh epoch allocated

### On Crash

1. SQLite WAL recovery restores `nonce_epoch` to last committed state
2. `Persistence::initialize()` loads `epoch` and `next_sequence`
3. **Fresh epoch allocated**: `new_epoch = persisted_epoch + 1`
4. `next_sequence` reset to 1 (or persisted for debugging)
5. Previous epoch's unused sequence space **abandoned**

### Example

```
Process 1: epoch=5, allocated 1,000,000 sequences, next_sequence=1,000,001
           CRASH (power loss to process)

Process 2 (restart): 
  Reads epoch=5, next_sequence=1,000,001
  Allocates epoch=6, next_sequence=1
  Sequences 1,000,001 .. 4,294,967,295 in epoch 5 abandoned
```

## Safety Guarantees

### No Nonce Reuse Within Process Lifetime

- `sequence` strictly monotonic within epoch
- Exhaustion checked explicitly (`next_ > UINT32_MAX`)
- Allocator single-owner, no concurrent access

### No Nonce Reuse Across Restarts

- Fresh epoch on every restart
- Epoch strictly increasing (persisted epoch + 1)
- Previous epoch's entire space abandoned

### Database Corruption Handling (MP-006-R2)

- Schema and initial epoch 0 are committed atomically during explicit first
  initialization; interrupted first initialization (existing file with no
  application schema) initializes atomically and issues no prior work.
- A committed initialized database missing its `nonce_epoch` row, with
  malformed/out-of-range state or epoch overflow fails closed with diagnostics;
  there is no silent reset to epoch 0.
- Integrity check on open catches corruption; explicit open modes distinguish
  `create_new`, `open_existing`, and open-or-create/reopen.
- Arbitrary deletion/rollback/clone remains a documented limitation below.

## Limitations

### Limitation 1: Storage Rollback / Database Clone

**A local database alone cannot guarantee globally unique epochs after arbitrary storage rollback.**

Scenario:
```
Process A: epoch=10, allocates some nonces
           Database backed up
Process A: epoch=11 (restart), allocates more nonces
           Database restored from backup (epoch=10)
Process B: epoch=11 (restart from restored DB) — EPOCH REUSE!
```

**Mitigation:**
- Operational policy: Never restore a database without raising the persistent nonce epoch.
  Stop all pool processes, read `SELECT epoch FROM nonce_epoch WHERE key='current';`
  from the current database, restore the backup, and start the program with
  `--nonce-epoch N` where `N` is strictly greater than that epoch (or with
  `--persistence-legacy-migration-nonce-floor E` for pre-R4 legacy schemas).
- Restoring a backup also discards post-backup lifecycle and deduplication
  state (chain evidence, tombstones and identities recorded after the backup);
  the restored program will not reconcile or deduplicate blocks found after
  the backup. Keep the newer database and logs as evidence.
- See `docs/CRASH-RECOVERY.md` and `docs/MAINNET-DEPLOYMENT.md#roll-back`.
- Future: External epoch authority (HSM, consensus) for multi-instance deployments

### Limitation 2: Concurrent Independent Instances

**Multiple independent pool instances sharing the same database directory will conflict.**

- SQLite locking prevents concurrent writers
- Second instance fails at startup with `SQLITE_BUSY`
- No HA/failover support in MP-006

### Limitation 3: Epoch Exhaustion

- 32-bit epoch space: 4.2 billion restarts before wrap
- Not a practical concern (≈ 130 years at 1 restart/second)
- No wrap handling implemented

### Limitation 4: Physical Power Loss

- Qualified for **process crash** recovery only
- Physical power loss to storage device may cause:
  - SQLite WAL corruption (detected by integrity_check)
  - Silent data corruption (not qualified)
- Separate testing required for physical power-loss qualification

## Compatibility

### Swap Consensus Compatibility

- Nonce8 format unchanged — exact Swap v11 specification
- 32-bit search nonce appended by miner (not part of pool nonce8)
- Pool controls only `nonce8` (epoch + sequence)
- Miner iterates `search_nonce` (4 bytes) for each `nonce8`

### Existing Work Compatibility

- Pre-MP-006 pools used `epoch=0` with in-memory allocator
- MP-006-R3 persistent pools reserve `max(floor, previous + 1)` with default floor 1, so a fresh database starts at epoch 1 and every restart moves strictly higher (in R2 this line was false: a fresh database started at epoch 0 and the allocator ignored the reservation, AUD-P0-01/AUD-P3-01). Volatile runs use epochs `>= 2^31`
- No on-wire format change — nonce8 is opaque 8 bytes
- Miners see only `nonce8` + `search_nonce` in `pre_pow`

## Testing

### Crash Injection Tests

Terminate process at:
- Before epoch reservation commit
- After epoch reservation, before first allocation
- After N allocations, before checkpoint

Verify:
- Restart allocates `epoch+1`
- No sequence overlap with previous epoch
- Abandoned sequences never reused

### Exhaustion Tests

- Configure `initial_sequence` near `UINT32_MAX`
- Verify explicit `nonce_exhausted` error
- Verify mining pause, no silent wrap

### Concurrent Startup Tests

- Start two processes simultaneously with same database
- Verify one succeeds, one fails with `SQLITE_BUSY`
- Verify no nonce allocation by loser

## Monitoring

`PersistenceMetrics` exposes:
- `current_nonce_epoch` — current epoch
- `allocation_high_water_mark` — highest sequence allocated
- `command_queue_depth` / `completion_queue_depth` — worker health

Alert on:
- `allocation_high_water_mark > 0.9 * UINT32_MAX` → approaching exhaustion
- `critical_failure` with nonce epoch error
- `recovery_status` indicating epoch mismatch

## Future Extensions

1. **External epoch authority** — HSM or consensus-based epoch allocation for multi-instance
2. **Epoch attestation** — Cryptographic proof of epoch freshness
3. **HA support** — Shared storage with leader election
4. **Physical power-loss qualification** — With UPS/battery-backed storage

## MP-006-R2 corrections

- Open modes: `PersistenceOpenMode::open_or_create` (default),
  `create_new` (reject existing path), `open_existing` (reject missing or
  uninitialized path); CLI `--persistence-create-new`,
  `--persistence-open-existing`, `--persistence-open-or-create`.
- First initialization atomically commits schema v2, `safety_state` and initial
  `nonce_epoch('current', epoch=0, next_sequence=1)` in one transaction;
  interrupted schema/epoch transaction rolls back completely and no work is
  issued before listening.
- Exact uint32 epoch/sequence range, canonical SQLite types and non-zero
  sequence checks before conversion; epoch `UINT32_MAX` overflow fails closed
  without wrapping/modifying persisted state.
- Missing or corrupted committed allocation state fails closed (no clean start).
- Retained limitations: arbitrary rollback/clone/restore/deletion of committed
  state, concurrent independent instances, physical power loss (NOT RUN).

## MP-006-R3 corrections (AUD-P0-01: nonce8 reuse across restart)

**Defect (R2):** the server built its `Nonce8Allocator` from the configured
`--nonce-epoch` before persistence was consulted, so with a fresh persistent
database it issued work in an epoch the database never reserved, and the next
restart reserved that same epoch again and re-issued identical nonce8 values.
Restart tests passed only through a test override. Without persistence every
start reused epoch 0.

**R3 rule:** every process lifetime issues mining nonces only from an epoch it
has durably reserved and that no earlier lifetime of the same database used.

- Persistence initializes first. The allocator is always constructed from the
  committed reservation (`current_nonce_epoch()`, `next_nonce_sequence()`).
  The allocator override hook exists only in the instrumented test build
  (`MP_TEST_HOOKS`) and is absent from the distribution binary.
- `--nonce-epoch` is a **floor**, incorporated in the same transaction as the
  reservation: `epoch = max(floor, previous + 1)`. A floor at or below the
  previous reservation is superseded and logged
  (`nonce_epoch_configuration_superseded`); the default floor is 1.
  `--nonce-first-sequence` (>= 1) sets the first sequence of the new epoch.
- Namespaces: persistent epochs are `[0, 2^31-1]`; epochs `>= 2^31` are
  reserved for volatile runs. A persistent row outside the persistent range is
  refused (`nonce_namespace_inconsistent`); reaching `2^31-1` refuses the next
  start (`nonce_namespace_exhausted`) without wrapping or modifying state.
- Each reservation also writes a `process_lifetimes` row (lifetime sequence,
  epoch, first sequence, wall time for display, monotonic start, boot id); the
  epoch column is UNIQUE.
- Recovery verifies that every persisted candidate (hot and archived) lies in
  an epoch at or below the reservation being superseded; a larger candidate
  epoch means rollback, cloning or forgery and fails closed.
- Missing, malformed, out-of-range or wrongly typed allocation state fails
  closed; there is no reset path. Operator intervention never means deleting
  the database or resetting nonce state.
- Volatile runs (no persistence) use the explicit `--nonce-epoch` if given,
  otherwise a fresh random epoch in `[2^31, 2^32-1)` per start. Mock block
  submission without persistence must be authorized explicitly with
  `--volatile-mock-submission` (no restart-safe nonce or at-most-once
  guarantee); it contradicts `--persistence-enabled`.
- The nonce8 encoding `(epoch << 32) | sequence`, little-endian, is unchanged.

Evidence: CTest `mp-mp006-r3-nonce-restart` (distribution server, six
lifetimes of one database: epochs 1, 2, 3 [floor 1 superseded], 100 [floor
honored], 101, 102 [floor 5 superseded]; no nonce8 issued twice; two volatile
lifetimes draw distinct epochs >= 2^31), adopted audit reproductions
`mp-audit-aud_nonce_epoch_cli_reuse` and `mp-audit-aud_persistence_disabled_nonce`
(both: defect not present), and `receipts/mp-006-r3/NONCE-RESTART-QUALIFICATION.md`.

### Limits that a local database cannot remove (documented, not fixed)

- **Independently created databases** with the same floor reserve the same
  epochs. Two pools, or one pool re-created from scratch, can issue identical
  nonce8 values for identical templates. Mitigation: give each database a
  distinct, increasing `--nonce-epoch` floor; never re-create a database for
  the same wallet address without raising the floor above every epoch the old
  one used.
- **Cloned databases** started concurrently or alternately reserve the same
  epochs. The exclusive lock prevents only concurrent use of one file.
- **Rolled-back databases** (backup restore, snapshot revert, storage that
  loses committed writes) re-reserve epochs that were already used. Recovery
  detects a rollback only when a surviving candidate's epoch exceeds the
  restored reservation; a rollback past the last candidate is undetectable
  locally. Mitigation: read the current epoch before restoring and start with
  `--nonce-epoch` above it, and remember the restored backup lacks
  post-backup lifecycle/deduplication state. Physical power-loss qualification
  remains NOT RUN.
- Epochs are unique per database, not globally; an external epoch authority
  would be needed for global uniqueness (out of scope).

## MP-006-R4 corrections (N-01: legacy migration provenance)

**Defect (N-01):** R2 could issue work in `--nonce-epoch E` while recording
epoch 0. R3 migrated schema-v2 databases silently, so after E restarts it
could re-issue the R2 namespace. Databases already migrated by R3 are
indistinguishable from native R3 databases because neither carries a
provenance marker.

**R4 rule:** a legacy database is opened only with trustworthy nonce
provenance.

- Fresh R4 databases record `metadata.database_provenance = native-r4`.
- Schema v1/v2 databases, and schema v3 databases without the R4 marker, are
  refused with `unsafe_migration_refused` before any epoch is reserved or
  mining work is issued.
- A supported legacy upgrade requires **both**
  `--persistence-acknowledge-legacy-migration` and
  `--persistence-legacy-migration-nonce-floor E`, where `E` is strictly
  greater than every epoch the database ever used. For an R2 database created
  with `--nonce-epoch 3`, use `E = 4`, not 3.
- The acknowledgement, floor, migration and new reservation
  `max(E, previous + 1)` commit in one transaction. The provenance is recorded
  as `legacy-vN-acknowledged` plus `database_nonce_floor`.
- A v4 database with missing or unknown provenance is refused. Do not delete
  the marker to bypass the check.
- The additive v4 -> v5 tombstone-index migration preserves
  `database_provenance` and `database_nonce_floor` unchanged; the recovery
  transaction still advances the reservation monotonically.

The operator-supplied floor is trusted input. A floor at or below an epoch
the legacy database already used can still collide; the local database has no
record that would let R4 detect this. See
`receipts/mp-006-r4/N-01-MIGRATION-PROVENANCE.md` and the adopted real-binary
regression `tests/audit/aud2_r2_migration_nonce_reuse.py`.
