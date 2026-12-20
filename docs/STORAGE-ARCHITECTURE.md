<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# Storage Architecture Decision (MP-006)

## Evaluation Summary

After evaluating the three options specified in the MP-006 mission, **Option A — SQLite with WAL mode** is selected as the storage architecture for TST MicroPool.

## Option A: SQLite (Selected)

### Rationale

| Criterion | Assessment |
|-----------|------------|
| **Single-writer transactional architecture** | Excellent — SQLite's single-writer model matches our single-owner event loop exactly |
| **WAL mode durability** | Excellent — `PRAGMA journal_mode=WAL` with `PRAGMA synchronous=FULL` provides crash-safe atomic commits |
| **Transaction boundaries** | Explicit `BEGIN IMMEDIATE` / `COMMIT` / `ROLLBACK` control |
| **Crash recovery** | Automatic on open; WAL checkpoint on clean shutdown or explicit `PRAGMA wal_checkpoint` |
| **Database integrity** | `PRAGMA integrity_check` and `PRAGMA quick_check` available |
| **Dependency/licensing** | SQLite is public domain; single amalgamation file; zero-configuration |
| **Offline reproducible builds** | Amalgamation source can be vendored with pinned version/hash |
| **Linux/Windows compatibility** | Native on both platforms; no external runtime dependency |
| **Database growth** | WAL limits growth; periodic checkpoint controls size |
| **Read-only monitoring** | Multiple readers supported in WAL mode; MP-008/MP-009 can query safely |
| **Implementation complexity** | Low — mature C API, well-understood behavior |

### Durability Model

- **WAL mode** (`journal_mode=WAL`) with **synchronous=FULL**
- Each logical operation (candidate admission, submission intention, nonce epoch reservation) executes in its own `BEGIN IMMEDIATE` transaction
- `fsync` on commit ensures durability before returning success
- Checkpoint strategy: automatic on clean shutdown; periodic during operation; manual `PRAGMA wal_checkpoint(TRUNCATE)` on demand
- Power-loss safety: WAL guarantees atomic commit/rollback; torn writes detected on recovery

### Schema Design Principles

- **Append-only for evidence**: Submission attempts, reconciliation evidence, chain observations are immutable once written
- **Enforceable constraints**: UNIQUE indexes on canonical identities prevent duplicate admission at the storage layer
- **Schema versioning**: Explicit `schema_version` table with version 2 R2 schema (templates, canonical intention uniqueness, safety_state); empty v1 migration / fail-closed v1 data migration
- **Integer fidelity**: All 128-bit and 64-bit values stored as BLOB (16 bytes) or TEXT (decimal) — never REAL
- **Epoch-based nonce allocation**: Persistent high-water mark per epoch prevents reuse across restarts

## Option B: Custom Append-Only Journal (Not Selected)

### Rejected Because

- Implementation and verification complexity is significantly higher
- Torn-write recovery, index reconstruction, and compaction require substantial custom code
- Cross-platform filesystem behavior (especially `fsync`/`fdatasync` semantics on Windows) adds risk
- No material reliability or resource-consumption improvement over SQLite for our workload
- Would effectively be writing a custom database engine — prohibited by mission guidance

## Option C: Other Architectures (Not Evaluated)

No alternative materially improves reliability or resource consumption for the stated requirements.

## Dependency Decision

**SQLite 3.46.1** (released 2024-08-13) will be vendored as a single amalgamation file (`sqlite3.c` + `sqlite3.h`) in `third_party/sqlite/`.

- License: Public domain (no license compliance burden)
- Provenance: Official release from sqlite.org with SHA-256 verification
- Build: Compiled as static library `tst_micropool_sqlite` with `-DSQLITE_THREADSAFE=1 -DSQLITE_DEFAULT_MEMSTATUS=0 -DSQLITE_OMIT_DEPRECATED -DSQLITE_OMIT_LOAD_EXTENSION -DSQLITE_MAX_MMAP_SIZE=0`
- Link: Static only; no system SQLite dependency

## Integration Architecture

```
┌─────────────────────────────────────────────────────────────┐
│                    Server Owner Loop                        │
│  ┌─────────────┐  ┌──────────────┐  ┌────────────────────┐  │
│  │ JobRegistry │  │ BlockSubmCtrl│  │ Nonce8Allocator    │  │
│  └──────┬──────┘  └──────┬───────┘  └─────────┬──────────┘  │
│         │                │                     │             │
│         └────────────────┼─────────────────────┘             │
│                          ▼                                   │
│              ┌───────────────────────┐                       │
│              │  PersistenceWorker    │  (dedicated thread)  │
│              │  - Command queue      │                       │
│              │  - Completion queue   │                       │
│              │  - SQLite connection  │                       │
│              └───────────┬───────────┘                       │
│                          │                                   │
│                          ▼                                   │
│              ┌───────────────────────┐                       │
│              │   SQLite Database     │                       │
│              │   (WAL mode, FULL)    │                       │
│              └───────────────────────┘                       │
└─────────────────────────────────────────────────────────────┘
```

- **Single-writer**: Only the persistence worker holds the SQLite connection
- **Bounded queues**: Command/completion queues have explicit capacity limits
- **Immutable commands**: Each command carries all data needed for the transaction
- **Acknowledgment**: Completion delivered back to owner loop with success/failure
- **Failure handling**: Critical persistence failures revoke unsafe permits, pause mining, preserve diagnostics

## Durability Guarantees

| Operation | Durability Point | Recovery Behavior |
|-----------|------------------|-------------------|
| Candidate admission | After `COMMIT` of admission transaction | Recovered candidate enters `admitted` state; eligibility re-evaluated |
| Submission intention | After `COMMIT` of intention transaction | Unknown-outcome recovery; no blind retry |
| Nonce epoch reservation | After `COMMIT` of epoch record | Fresh epoch allocated on restart; previous epoch abandoned |
| Reconciliation evidence | After `COMMIT` of evidence transaction | Preserved; recovery continues from last evidence |

## Limitations

- **Database cloning/rollback**: A local database alone cannot guarantee globally unique nonce epochs after arbitrary storage rollback. This is documented in `docs/NONCE-EPOCHS.md`.
- **Power-loss qualification**: This architecture is qualified for *process crash* recovery (SIGKILL, abort, power loss to process). Physical power-loss/storage-device failure qualification requires separate testing (OPEN gate).
- **Concurrent writers**: Exclusive ownership enforced via SQLite locking + advisory file lock; second process fails at startup.

## References

- [SQLite WAL Documentation](https://www.sqlite.org/wal.html)
- [SQLite Atomic Commit](https://www.sqlite.org/atomiccommit.html)
- MP-006 mission document (sections 7-16)

## MP-006-R2 storage/durability refinements

- Schema version 2 adds content-addressed `templates` (immutable original
  template persistence, normalized consensus fields, bounded dedup),
  `submission_intentions.canonical_block_hash` unique canonical intention
  identity, unique attempt identity for atomic late-ack UPSERT, and durable
  `safety_state` saturation latch.
- Initial schema + initial nonce epoch 0 commit atomically in one transaction;
  explicit open modes distinguish creation vs reopening vs interrupted
  initialization; committed missing/corrupt allocation state fails closed.
- All recovered rows are strictly typed/decoded and independently validated
  (proof/block/template/canonical hash/target/coinbase/lifecycle/relations)
  before any controller restoration; no fabricated receipts/observations.
- Outcome+lifecycle and evidence+lifecycle persistence are atomic single
  transactions; critical storage failure propagates immediately from worker to
  authorization gate via registered thread-safe handler, plus owner/completion
  storage-health checks.
- Qualification and evidence: `docs/receipts/mp-006-r2/`.
