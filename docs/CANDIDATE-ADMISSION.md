<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# Candidate admission authority (MP-005)

## Boundary

A locally valid proof is **not** permission to submit a block. MP-005 adds an
authoritative admission boundary between consensus verification/block
construction and the mock submission/reconciliation lifecycle:

1. `VerificationReceipt` remains the only MP-002 authorization artifact. It is
   issued by `begin_and_evaluate_submission` and binds registry authority
   (`RegistryAuthority`), worker session, job generation, wire identity,
   template snapshot, height, assigned nonce8, search nonce, exact 32-edge
   proof, pre-PoW bytes, share difficulty and original network difficulty.
2. `CandidateAdmissionGate` (`include/tst/micropool/candidate_admission.hpp`,
   `src/candidate_admission.cpp`) consumes the opaque receipt plus the
   constructed `CandidateBlockResult`. It has no public constructor path for a
   candidate token and does not accept `CandidateRecord`, `ProofEvaluation`,
   caller-built bytes or caller-supplied validity flags.
3. `BlockSubmissionController` stores only the opaque
   `std::shared_ptr<const AdmittedCandidate>` produced by the gate in its
   bounded candidate ledger. Public informational `CandidateRecord` fields and
   the legacy `MockCandidateSink` cannot authorize submission.

## Checks performed by the gate

`CandidateAdmissionGate::admit` re-verifies, in one fail-closed sequence:

- receipt is a genuine `network_block_candidate` with cycle/share/network
  validity, exact binding and block construction available;
- registry authority: it calls `construct_block_from_receipt` against the gate's
  owning `JobRegistry`, so foreign/recreated registry receipts fail closed with
  a binding mismatch;
- job/session/generation/wire/height/template/nonce8/pre-PoW/difficulty binding
  between the receipt, live immutable job object and sealed
  `TemplateSnapshot` (`validated()` and full template present);
- constructed block bytes equal a fresh reconstruction from the receipt (exact
  serialized block, hashing blob, cycle digest, PoW hash and canonical block
  hash);
- independent `evaluate_proof` re-verification against the original exact
  network difficulty and zero/overflow/clamp invariants;
- structural reparse of the exact constructed block (`parse_block_template`):
  version 11, exact timestamp/previous hash, assigned nonce8, search nonce,
  32-edge proof, coinbase height, transaction tree root, miner transaction and
  body equality with the original immutable template, and exact hashing-blob
  reconstruction;
- official coinbase unlock-time consensus rule:
  `miner_tx.unlock_time == height + CRYPTONOTE_MINED_MONEY_UNLOCK_WINDOW (60)`;
- canonical block identity `Keccak-256(varint(len(hashing_blob)) ||
  hashing_blob)` matches both the template construction identity and the
  supplied constructed result;
- optional expected mock-fixture block hash allowlist used by the isolated
  mock submission boundary.

Any mismatch rejects admission with an explicit diagnostic. A public
`CandidateRecord` (including a fabricated one) is never consulted by this gate.

## Identity policy

The following identities are retained distinctly and never conflated:

| Identity | Definition | Use |
|---|---|---|
| Cycle digest | BLAKE2b-256 of packed 116-byte proof (digest order) | Proof/cycle verification |
| PoW hash | Reversed cycle digest (node byte order) | PoW target/evidence |
| Canonical block hash | `Keccak-256(varint(len(hashing_blob)) || hashing_blob)` | Duplicate suppression, mock daemon reconciliation, canonical chain identity |
| Original template content identity | `TemplateSnapshot::template_id()` + `content_digest()` | Fresh eligibility, original-template preservation, lease binding |
| Admission identity | Monotonic `admission_sequence` + immutable `AdmittedCandidate` | In-process record ownership/lifecycle |

The canonical block hash is the authoritative identity used for duplicate
suppression and daemon chain queries; the PoW digest is never treated as the
blockchain block hash. Historical fixture candidates reconstruct byte-for-byte
and the Python/C++ identity matches official node-reported block hashes.

## Duplicate and conflict handling

The ledger indexes candidate identities by exact canonical block hash:

- repeated receipt/candidate admission with byte-identical block/template
  metadata, repeated lifecycle/reconciliation requests, stale/superseded
  re-submission through the same canonical block identity, and repeated
  template/job paths are classified `duplicate` and never schedule another
  submission;
- **MP-008D1 alternative valid proofs:** canonical block identity covers
  `hashing_blob` only, not search nonce or Cuckaroo proof. A second valid proof
  for the same block identity is classified `alternative_proof` when height,
  previous hash, template identity/content digest, hashing blob, nonce8,
  share/network difficulties, unlock time and parsed transaction/body fields
  match and parsed headers differ only in search nonce/proof. The first admitted
  candidate remains authoritative (original admission sequence, proof, PoW hash,
  lifecycle and durable row); the alternative is counted (`alternative_proofs`),
  logged (`candidate_alternative_proof`) and never replaces the candidate or
  schedules a second submission attempt. A repeated exact proof is `duplicate`;
- conflicting metadata for the same canonical block hash (any consensus/template
  or non-proof field mismatch, or same proof identity with mismatched bytes)
  is rejected explicitly as `identity_conflict`;
- durable integrity: the SQLite `candidates.canonical_block_hash UNIQUE`
  constraint rejects an alternative proof as `rejected_duplicate`; the first
  durable row and its proof/search nonce/PoW hash survive recovery unchanged;
- the legacy bounded `MockCandidateSink` also deduplicates by canonical block
  hash (MP-008D1), so an alternative proof creates no second mock record
  either; and
- different worker sessions/jobs cannot normally produce the same candidate
  block identity because each job receives a unique nonce8 from the serial
  allocator (and receipts bind session/job/wire identity), but the ledger is
  also hash-keyed so any path producing the same canonical block hash is
  suppressed;
- the dedup ledger never evicts identities. At capacity new distinct
  identities fail closed with explicit saturation diagnostics and no
  submission; durable restart-safe deduplication remains an **MP-006 OPEN**
  requirement.

## Fresh submission eligibility

At admission and again at the actual mock submission boundary the controller
checks `FreshChainState`:

- trusted, synchronized, fresh node status/tip authority
  (`tip_known`, `tip_authorized`, `synchronized`, strict monotonic
  `now < tip_deadline_ms`); no live daemon assumption is made;
- candidate height and previous hash equal the current authoritative tip
  (canonical parent);
- exact original network difficulty equals current authoritative next
  difficulty;
- independent re-validation of the original network target, proof, original
  template and exact serialized block bytes;
- current template identity only distinguishes `current_parent_eligible` from
  `same_parent_superseded`; a genuine same-parent superseded network candidate
  remains preserved and submission-eligible while its parent is still
  canonical, without being credited as an ordinary fresh/stale share;
- unknown/expired tip authority, incompatible parent, or network difficulty
  mismatch fails eligibility and never authorizes submission.

Eligibility is re-evaluated at the actual submission boundary, so a tip change
between verification and attempted submission fails closed (tested in unit and
isolated mock-RPC pipeline regressions).

## Storage limits and saturation

`BlockLifecycleLimits` / `ServerConfig` define independent bounds for candidate
records, pending submissions, unknown outcomes, reconciliation work, dedup
identities, serialized block bytes and per-candidate evidence. Candidate and
dedup capacities never evict existing records; at capacity:

- already-admitted candidates and their original templates are preserved;
- new distinct admissions fail closed with a diagnostic and no submission;
- `storage_saturated` / `mining_paused` current gauges are exposed and a warning
  diagnostic is logged;
- new mining job issuance is paused while the authoritative ledger is
  saturated, preventing additional verified candidates from being silently
  dropped.

Process-local state is not durable: a process crash can still lose in-memory
candidates/unknown outcomes (explicit MP-006 limitation).

## MP-005-R1 admission/isolation and saturation corrections

- Final mock submission authorization now additionally requires an
  independently pinned `ApprovedMockFixture` identity (canonical block hash +
  exact serialized block digest and length) and matching opaque
  `SubmissionPermit`; a configurable hash alone cannot approve submission.
  See `docs/BLOCK-SUBMISSION.md`.
- Storage saturation is an explicit **latched** policy. When a verified
  candidate cannot be retained because the dedup/record/serialized-byte
  capacity would be exceeded, `storage_saturated_` latches true for the process
  lifetime (never cleared merely because existing stored bytes remain below the
  cap on later ticks). Existing admitted candidates and dedup identities are
  preserved; no eviction occurs.
- Each rejected-by-capacity verified candidate records bounded
  `SaturatedCandidateEvidence` (sequence, time, canonical block hash, PoW hash,
  height, previous hash, template ID, reason) and an explicit operator
  diagnostic, in addition to cumulative saturation counters. Evidence is
  bounded by `max_saturation_evidence` with explicit drop accounting.
- `mining_paused` gates new job issuance, existing-job reuse (`getjobtemplate`
  returns explicit server-capacity error), template broadcasts/pending job
  pushes, and ordinary share-credit eligibility (active work is retired when
  pause latches and reserved/stale submissions cannot receive ordinary credit).
  Already-admitted candidate submission/reconciliation and deduplication
  continue without authorizing duplicate attempts. The latched storage state
  has no automatic recovery/unpause in MP-005-R1; restart clears in-memory
  state and is not durable losslessness (MP-006).
  **Superseded in MP-006-R3:** the pause is dynamic (it follows current hot,
  serialized-byte, unknown-outcome, reconciliation and durable capacity and
  clears when retention frees room); the durable saturation latch is an
  operator alarm only. See "Authority boundary (MP-006-R3)" below and
  `receipts/mp-006-r3/RETENTION-ARCHITECTURE.md`.

## Authority boundary (MP-006-R3, AUD-P1-03 / AUD-P2-01)

MP-006-R2 broke this boundary: `AdmittedCandidate` became publicly
default-constructible with public setters, and `RecoveryData` /
`RecoveredCandidate` carried a public `validated` flag that
`restore_from_recovery` trusted. R3 restores and extends the MP-005 boundary:

- `AdmittedCandidate` has **no public constructor, no copy/move, and no
  mutators**. Instances are immutable and shared only as
  `std::shared_ptr<const AdmittedCandidate>`. Exactly two producers exist:
  `CandidateAdmissionGate::admit` (live admission from an opaque receipt) and
  `RecoveryValidator` (`src/recovery_data.cpp`), the single trusted recovery
  factory.
- `RecoveryData`, `RecoveredCandidate` and `RecoveredArchivedCandidate` have
  private constructors (friend `RecoveryValidator`), read-only accessors and no
  `validated` flag. `ok()` means "produced by the validator and every record
  passed": template re-admission, exact block reconstruction, C29s proof and
  network-target re-verification, nonce-namespace consistency, intention /
  attempt / evidence relational checks with durable evidence order.
- The durable write path (`admit_candidate`) calls
  `revalidate_admitted_candidate` inside the transaction and refuses a
  candidate that fails any check with `rejected_invalid_candidate` **before
  commit**, so a store can never contain a candidate that recovery would
  refuse.
- `restore_from_recovery` accepts data only once, into a freshly constructed
  controller; it never replaces the admission gate or the controller lifetime
  and never clears a latched persistence failure. A refused restore fails
  closed.
- The only way to build an invalid `AdmittedCandidate` is
  `test_support::CandidateForge`, which exists solely in the instrumented test
  library (`MP_TEST_HOOKS`); including `test_support.hpp` without it is a
  compile error.

Evidence: `tests/check_negative_compile.py` (CTest `mp-negative-compile`:
10 forbidden operations refused for the intended reason, 2 positive controls),
`tests/audit/aud_authority_and_write_validation_r3.cpp` (CTest
`mp-audit-authority-write-validation-r3`: invalid cycle, raised network
target and unbound canonical hash all refused before commit; database stays
recoverable), and `receipts/mp-006-r3/AUTHORITY-BOUNDARY.md`.

## ODR trust boundary (MP-006-R4, N-03)

C++ access control and friendship are compile-time, per-translation-unit
constraints, not a linker or process boundary. A translation unit that
includes `candidate_admission.hpp` but not `recovery_data.hpp` can define its
own `RecoveryValidator` friend. That is an ODR violation with no required
diagnostic, and it can construct an arbitrary `AdmittedCandidate` even in a
distribution build (audit probe `odr_friend_redefinition_forge.cpp`).

The project therefore does not rely on the sealed type alone. No production
translation unit defines `RecoveryValidator` except `src/recovery_data.cpp`,
and the build must not link a second definition. Independently of how an
`AdmittedCandidate` was constructed, every consuming path revalidates it:

- durable admission (`revalidate_admitted_candidate` inside the transaction);
- fresh eligibility against the authoritative tip and difficulty;
- the submission permit;
- recovery (`RecoveryValidator`, the only trusted recovery factory), including
  forged on-disk rows with recomputed byte-level bindings;
- archived rows, which are never reconstructed into an `AdmittedCandidate`
  and are still checked as compact summaries.

See `receipts/mp-006-r4/AUTHORITY-BOUNDARY.md` for the evidence map and the
residual build-integrity assumption.
