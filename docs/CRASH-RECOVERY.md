<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# Crash Recovery Procedures (MP-006)

## Recovery Model

TST MicroPool implements **process-crash-safe** recovery. The system is qualified for:
- Abrupt process termination (SIGKILL, SIGTERM, abort, panic)
- Power loss to the process (not physical power loss to storage device)
- Storage device errors resulting in SQLite-detectable corruption

**Not qualified for** (OPEN gates):
- Physical power loss to storage device
- Storage device firmware bugs causing silent corruption
- Arbitrary database file rollback/clone/restore

## Recovery Entry Point

Recovery occurs automatically on `Persistence::initialize()`:
1. Open database (SQLite handles WAL recovery)
2. Run `PRAGMA integrity_check` if configured
3. Read `schema_version` from `metadata`
4. Load `nonce_epoch` state
5. Load all candidates, submission intentions, attempts, chain evidence
6. Return `RecoveryResult` with recovered data

## Recovered State Mapping

R2 validation rejects impossible pre-durable persisted states (discovered/
locally_verified/constructed/pending_durable_admission/submission_pending) and
ensures every state/flag/evidence/intention/attempt relation is coherent.

| Persisted State | Recovered In-Memory State | Action |
|-----------------|---------------------------|--------|
| `lifecycle_state = admitted` | `BlockState::admitted` (validated original template) | Preserved; recovered unattempted candidate is not auto-resubmitted |
| `lifecycle_state = submission_attempted` with unresolved intention | becomes `unknown_outcome` for conservative reconciliation | Original template/dedup/IDs preserved; no retransmit |
| `lifecycle_state = submission_not_sent` | `BlockState::submission_not_sent` | No retry, reconciliation proceeds |
| `lifecycle_state = accepted` | `BlockState::accepted` | Reconciliation proceeds with actual transport lifetime |
| `lifecycle_state = rejected` | `BlockState::rejected` | Reconciliation proceeds |
| `lifecycle_state = unknown_outcome` | `BlockState::unknown_outcome` | Conservative reconciliation |
| `lifecycle_state = confirmed` | `BlockState::confirmed` | Verify against current chain |
| `lifecycle_state = matured` | `BlockState::matured` | Verify against current chain |
| `lifecycle_state = orphaned` | `BlockState::orphaned` | Verify against current chain |

## Submission Intention Recovery

### States at Crash Time

| Crash Boundary | Persisted State | Recovery Action |
|----------------|-----------------|-----------------|
| Before intention commit | No intention record | Candidate in `admitted`; fresh eligibility check |
| After intention commit | Intention record exists | Candidate in `unknown_outcome`; no blind retry |
| During transmission | Intention + attempt (not_submitted) | `submission_not_sent` if 0 bytes sent; `unknown_outcome` if partial |
| After daemon ACK | Intention + attempt (accepted/rejected/unknown) | State per outcome; reconciliation proceeds |

### Unknown-Outcome Reconciliation

For intentions without definitive outcomes:
1. Candidate enters `unknown_outcome` state
2. Reconciliation queries chain via `getblockheaderbyhash`/`getblockheaderbyheight`
3. **No automatic retransmission** — at-most-once attempted submission semantics
4. If chain confirms block → `confirmed` → `matured`
5. If chain shows alternative → `orphaned`
6. If chain absent → continue periodic reconciliation

## Nonce Epoch Recovery

### Persisted State

```sql
SELECT epoch, next_sequence, allocated_count, reserved_at_ms, process_start_ms
FROM nonce_epoch WHERE key = 'current';
```

### Recovery Algorithm

1. Read persisted `epoch` and `next_sequence`
2. Allocate **new epoch** = `persisted_epoch + 1` (or 1 if clean start)
3. Start `next_sequence` at 1 (or persisted value for debugging)
4. Previous epoch's unused sequence space **abandoned permanently**

### Safety Properties (MP-006-R2)

- **No nonce reuse**: Fresh epoch guarantees no overlap with previous allocations
- **Unused space abandoned**: Acceptable per mission requirements
- **Atomic initialization**: schema + initial epoch 0 committed together; interrupted initialization leaves no partial state
- **Fail-closed committed state**: missing/corrupt `nonce_epoch`, overflow, wrong types/ranges or missing safety state fail closed with diagnostics (no clean-start reset)
- **Open modes**: explicit create-new vs open-existing vs open-or-create; distinguish interrupted initialization
- **Limitation**: Arbitrary database rollback/clone/restore/deletion can cause epoch reuse — documented in `docs/NONCE-EPOCHS.md`

## Chain Reconciliation Recovery

### Persisted Evidence

All `chain_evidence` rows preserved with:
- `state_before` / `state_after` — lifecycle transition
- `observation` — `ReconciliationObservation` enum (including `canonical_replaced` with `replacement_hash` in schema v6)
- `canonical`, `orphan_status`, `confirmations`, `depth` — chain state
- `matured`, `unlock_time` — maturity evaluation

### Recovery Reconciliation

1. Load all evidence for each candidate
2. Reconstruct `BlockLifecycle` state from `state_after`
3. Resume periodic reconciliation from `next_reconcile_ms = now`
4. **Do not trust** persisted `canonical`/`matured` flags — re-verify against live chain
5. Persisted evidence is **diagnostic only** — not authority

## Candidate Validation on Recovery (MP-006-R2)

Every recovered template/candidate/intention/attempt/evidence row is untrusted
input and undergoes independent validation using qualified consensus primitives:
strict SQLite type/width/range/canonical decoding; immutable template
reconstruction/admission/content digest/identity/normalized fields/tx hashes/
root/coinbase; candidate pre-PoW/nonce8 insertion semantics, block
reconstruction, serialized block parse/consensus bindings, canonical block
hash, cycle/PoW/C29s proof, search nonce, network/share target, coinbase unlock
semantics and original template binding; candidate/attempt/intention identities
and lifetimes; lifecycle vs outcome/evidence/flag/confirmation consistency;
continuous chain evidence transitions; referential/relational integrity.
`RecoveryData.validated` is required before controller restoration; no
VerificationReceipt or old registry authority is fabricated.

**Fail closed**: Any validation failure rejects recovery with database_corrupt
and actionable diagnostics; no authoritative record is silently skipped and no
controller state is restored.

## Process Ownership Recovery

### Exclusive Lock

On `sqlite3_open_v2`:
- SQLite acquires `RESERVED` lock for WAL mode
- Second process gets `SQLITE_BUSY` after `busy_timeout`
- Application-level advisory lock file (`micropool.db.lock`) as defense in depth

### Stale Lock Handling

- Lock file contains `PID` and `process_start_ms`
- On startup: if lock exists and process not alive → remove and proceed
- If process alive → fail with "another instance running"

### PID Reuse Caveat

PID text alone is **not** an exclusive guarantee (PID reuse). The advisory lock is a best-effort defense; SQLite locking is the authority.

## Storage Failure Recovery

### Disk Full

1. `sqlite3_step` returns `SQLITE_FULL`
2. Worker marks `critical_failure = true`
3. Owner loop: revoke unsafe permits, pause mining, log diagnostics
4. Manual intervention required: free space, restart

### Read-Only Filesystem

1. `sqlite3_open_v2` or first write returns `SQLITE_READONLY`
2. Same critical failure handling as disk full

### Permission Errors

1. `sqlite3_open_v2` returns `SQLITE_CANTOPEN`
3. Critical failure, explicit error logging

### Database Corruption

1. `PRAGMA integrity_check` fails on open
2. Recovery status = `database_corrupt`
3. **No automatic repair** — manual intervention required
4. Original database preserved for forensics

### Interrupted Transaction

- SQLite WAL: automatic rollback on next open
- No partial commits visible
- Recovery proceeds normally

### Failed Synchronization

- `fsync` failure → `SQLITE_IOERR`
- Worker marks critical failure
- Same handling as disk full

## Manual Recovery Procedures

### Database Backup

```bash
# Online backup (SQLite supports this)
sqlite3 micropool.db ".backup micropool_backup.db"

# Or copy WAL+DB files after checkpoint
sqlite3 micropool.db "PRAGMA wal_checkpoint(TRUNCATE);"
cp micropool.db micropool_backup.db
```

### Database Restore (DANGEROUS)

**⚠️ Restoring a database backup resets nonce epoch safety and discards post-backup lifecycle and deduplication state.**

If restore is necessary:
1. Stop all pool processes.
2. Preserve the current database, WAL and logs separately if a block may have been submitted after the backup; the restored backup will not contain those post-backup records.
3. Read the highest reserved epoch from the current database before replacing it:
   ```sh
   sqlite3 micropool.db "SELECT epoch FROM nonce_epoch WHERE key='current';"
   ```
4. Restore `micropool.db`, `micropool.db-wal`, `micropool.db-shm`.
5. Start with `--nonce-epoch N`, where `N` is strictly greater than the epoch read in step 3 (for example, `4` -> `--nonce-epoch 5`). The restored database holds the old epoch; this persistent floor prevents reissuing nonce epochs and sequences already used after the backup. Do not rely on editing `nonce_epoch` by hand.
6. If the restored database predates R4, also pass
   `--persistence-acknowledge-legacy-migration` and
   `--persistence-legacy-migration-nonce-floor E`, where `E` exceeds every
   epoch used by the database and by every process that wrote since the backup,
   including post-upgrade lifetimes.
7. Restart the pool and check that it opens cleanly. The restored ledger and
   duplicate-identity window contain nothing found after the backup, so the
   older program will not reconcile, archive or deduplicate those post-upgrade
   blocks. See [Nonce epochs](NONCE-EPOCHS.md) and [Mainnet rollback](MAINNET-DEPLOYMENT.md#roll-back).

### Forensic Analysis

On corruption/failure:
```bash
# Dump schema and data
sqlite3 micropool.db .dump > forensic_dump.sql

# Check integrity
sqlite3 micropool.db "PRAGMA integrity_check;"

# Examine WAL
sqlite3 micropool.db "PRAGMA wal_checkpoint(PASSIVE);"
```

## Testing Recovery

### Crash Injection Harness

Located in `tests/integration/persistence_crash_tests.cpp` (to be implemented):

Terminates test process at:
- Before/after candidate admission commit
- Before/after nonce epoch reservation
- Before/after submission intention commit
- Before/after permit authorization
- During mock transmission
- During reconciliation

Verifies:
- No duplicate submission
- No nonce reuse
- No fabricated acceptance
- Correct unknown-outcome recovery
- Preserved candidate identity

### Qualification Scope

| Scenario | Qualified |
|----------|-----------|
| Process crash (SIGKILL) | ✅ |
| Process crash (abort) | ✅ |
| Power loss to process | ✅ |
| Physical power loss to disk | ❌ (OPEN) |
| Storage device silent corruption | ❌ (OPEN) |
| Database rollback/clone | ❌ (Documented limitation) |

## Known Limitations

1. **No global nonce uniqueness after storage rollback** — Local database cannot detect external rollback. Mitigation: Operational procedures must prevent database restore without epoch increment.

2. **No physical power-loss qualification** — Requires separate testing with power-cut hardware.

3. **Legacy schema migration requires nonce provenance (MP-006-R4/N-01)** —
   schema v1/v2, and schema v3 without the R4 marker, are refused unless the
   operator supplies `--persistence-acknowledge-legacy-migration` and a floor
   strictly above every epoch the database ever used. See
   `docs/NONCE-EPOCHS.md` and `receipts/mp-006-r4/N-01-MIGRATION-PROVENANCE.md`.
   A newer-than-supported schema is still rejected.
   Schema v4 migrates transactionally to v5 (unique tombstone admission-sequence
   index); duplicate or corrupt tombstones fail closed before any reservation
   and a failed migration rolls back to the unchanged v4 database. Schema v5
   migrates transactionally to v6 (additive `chain_evidence.replacement_hash`);
   the v5 -> v6 upgrade is one-way and older binaries reject v6 as
   `unsupported_schema_version`. Downgrade requires restoring a pre-upgrade
   backup, which resets nonce state and drops post-upgrade lifecycle and
   deduplication state; read the current epoch before restoring and start the
   older binary with `--nonce-epoch` above it as described in
   [Database Restore](#database-restore-dangerous).

4. **Single-writer only** — No HA/failover support.

5. **WAL growth unbounded** under sustained write load without checkpoint — mitigated by `wal_autocheckpoint` and periodic explicit checkpoint.

## Escalation

Stop and escalate to supervisor if:
- Recovery produces `database_corrupt` status
- `unsupported_schema_version` encountered
- `lock_contention` persists beyond timeout
- Critical failure during operation (disk full, permission denied)
- Nonce epoch appears to have been reused

## MP-006-R2 note

R2 adds independent validated recovery representation, full immutable template
persistence (content-addressed), strict SQL decoding with fail-closed corrupt/
missing state handling, durable intention uniqueness, atomic outcome/evidence
lifecycle transactions, fresh post-commit authority, actual transport lifetime
preservation on restore, durable/reconstructed saturation and immediate critical
storage-failure gate revocation. Receipts: `docs/receipts/mp-006-r2/`.
