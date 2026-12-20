<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# Consensus verification

## Implemented scope

MP-002 implements an offline, CPU-only Swap Cuckaroo29s consensus layer. It verifies a submitted proof from the exact job hashing prefix (`pre_pow`), search nonce, 32 edge indices, share difficulty and network difficulty, and produces structured results plus exact full block candidates. It performs no networking, daemon interaction, mining, submission or chain reconciliation.

## Shared consensus snapshot

Option A from `CONSENSUS-SHARING.md` is adopted: an audited, pinned source snapshot from `TheSummerTriangle/tst-miner` at commit `f5836179886703455641c0174c56add6f9d9b5cf`. The consensus files are identical on the inspected integration/release heads listed in `UPSTREAM.md` and `SOURCE-SNAPSHOT-MANIFEST.md`. Snapshot sources and hashes are in `SOURCE-SNAPSHOT-MANIFEST.md`.

Production consensus lives under `include/tst/micropool/consensus/` and `src/consensus/`. It has no GPU, vendor, socket, storage, wallet, telemetry or JSON dependencies. BLAKE2b uses the admitted CC0 reference implementation under `third_party/blake2/`.

## Required verification semantics

The production verifier (`tst::c29s` snapshot plus `tst::micropool::evaluate_proof`) enforces:

- 29-bit edge indices (`0 <= edge <= 2^29 - 1`).
- Exactly 32 proof edges.
- Strictly ascending edge order (also rejects duplicates).
- Complete single-cycle topology validation: endpoint XOR check, branches, dead ends and short/disconnected cycles are distinct errors.
- Graph-key derivation: `BLAKE2b-256(pre_pow || search_nonce_be32)`, digest loaded as four little-endian `uint64` SipHash state words. The 4-byte search nonce is **big-endian** in key derivation.
- Chained SipHash-2-4 64-index blocks with the final-output XOR rule and 29-bit endpoint masks.
- Proof packing: 32 edges × 29 LSB-first bits = 116 bytes for cycle hashing.
- Serialized block proof: 32 little-endian `uint32` values = 128 bytes. The two encodings are distinct and tested separately.
- Cycle digest: BLAKE2b-256 of the 116-byte packed proof in digest byte order.
- PoW node hash: byte-reversed cycle digest, matching the official verifier output and node-reported PoW hash.
- Exact unsigned 128-bit difficulty comparison using a portable 256×128-bit product; no floating point.
- Explicit zero-difficulty rejection at the API boundary.
- Official all-ones invalid-proof sentinel rejection on the <=64-bit difficulty path.
- Exact maximum 128-bit difficulty and values around `2^53` and `2^64` tested.

Header and hashing-blob encodings are deliberately different:

- Hashing blob (`pre_pow` plus search nonce): `major_varint | minor_byte | timestamp_le64 | previous_32 | tree_root_32 | tx_count_varint | [nonce8_le64 for v11]`. The miner appends the 4-byte search nonce big-endian for graph keys.
- Serialized block header: `major_varint | minor_varint | timestamp_varint | previous_32 | [nonce8_le64 for v11] | search_nonce_le32 | proof_32x_le32`.
- Version 11 carries `nonce8`; version 10 does not. Header/codec compatibility for version 10 does not imply version-11 `nonce8` allocation semantics. Live block-template parsing rejects non-v11 templates explicitly.

## Result model and difficulty gate

`evaluate_proof` returns one of:

| Outcome | Meaning |
|---|---|
| `invalid_binding` | Invalid job/template/pre_pow/difficulty binding (including zero target) |
| `structurally_invalid_proof` | Proof size/order/range is structurally invalid |
| `invalid_cycle` | Structurally ordered edges do not form one complete Cuckaroo29s cycle |
| `below_share_target` | Valid cycle that misses the assigned share target |
| `valid_share` | Valid cycle meeting share target but below network target |
| `network_block_candidate` | Valid cycle meeting the exact network difficulty |

The cycle is validated once; one verified cycle digest is compared independently against the share and network targets. No expensive proof validation is repeated for the second target.

`JobRegistry::issue` enforces the hard advertised-difficulty gate: the stored/advertised share difficulty is clamped to `<= network_difficulty` with exact 128-bit comparison. This prevents TST Miner or legacy miners that filter locally against the advertised share target from discarding a legitimate network-target proof. Server-side share and network eligibility are still evaluated independently.

## Job integration, authoritative receipt and stale candidates

`begin_and_evaluate_submission` combines the MP-001 reservation state machine with independent verification and returns an **opaque verifier-issued `VerificationReceipt`**:

- `ProofEvaluation` from `evaluate_proof`/`evaluate_job_proof` is informational only and mutable; it cannot authorize settlement or block candidate construction.
- Each `JobRegistry` owns an opaque non-reusable `RegistryAuthority` lifetime marker. The receipt retains that marker (shared immutable marker; no registry back-reference/reference cycle; no global identity table/cryptography/locking), so marker identity is not reusable while a retained receipt exists even if a destroyed registry's address is reused by a replacement instance. Outstanding receipts for future asynchronous verification must be bounded by the owner queue/lifecycle.
- `VerificationReceipt` has private construction, no mutable accessors and deleted copy/move assignment. It binds the issuing registry authority marker, session, generation, wire identity, height, exact submitted search nonce and 32-edge proof, captured immutable template reference, exact original `pre_pow`/`nonce8`, and original share/network difficulties.
- `settle_verification_receipt(registry, receipt)` accepts no separately reconstructed request. It checks the live registry instance authority marker (rejecting receipts from destroyed/recreated instances), exact immutable connection to the job/template, reservation kind and internal outcome consistency, and establishes that the actual active registry job object is the same job authorized by the receipt (not merely numeric IDs), then settles the exact reservation using fields taken only from the receipt. Mismatched or foreign registry receipts fail without consuming or modifying any reservation; a receipt's verdict cannot be substituted for another reservation.
- `construct_block_from_receipt(registry, receipt)` requires the same live registry authority marker plus an authoritative receipt whose genuine verifier outcome is `network_block_candidate` for the exact original proof and immutable template. It does not re-run full cycle validation on the normal path (it reuses the verified digest and cheaply rechecks the exact network target and built digests), and it is bound to the issuing registry/template/original proof. A retained stale candidate remains constructible within the original live registry, but a receipt from a destroyed/recreated registry or a receipt whose active job no longer matches the live registry job is rejected.
- `JobRegistry::settle_submission` is a trusted low-level single-owner reservation primitive, not a network-facing or production accounting authorization entry point; future protocol handlers must settle through the authoritative receipt boundary. Registry/allocation/settlement state remains single-owner with no locks or worker threads.
- The low-level `build_block_candidate` parser/serialization helper remains available for reference/differential use but is explicitly **serialization-only**: it does not verify consensus validity or authorize block admission/submission.
- `reserved` active submissions are evaluated against the exact immutable job/template binding. A valid share or network candidate is eligible for settlement; invalid proofs are rejected on settlement. Duplicate proof identities are never re-evaluated or credited twice, and repeat settlement returns `already_settled`.
- The same proof reservation/settlement, fail-closed replay saturation, late-settlement refusal and exact session/wire-ID/height/generation binding from MP-001 are preserved.
- MP-008D1: the immediately preceding job superseded by an exact timestamp-only template refresh remains ordinary share-credit eligible for a bounded grace (`reserved_timestamp_predecessor`: server default 30000 ms, max 600000 ms, original job TTL capped) while the successor job/template is active and parent authority remains current; replay protection remains per-generation, the old job/template remain immutable, and after grace or any authority/template/session/reorg change it reverts to stale semantics.
- A network-target proof associated with a superseded/stale/saturated job (other than an active timestamp-refresh predecessor within grace) remains bound to its original immutable template and produces a stale `VerificationReceipt` with `stale_network_candidate=true` and `requires_canonical_chain_check=true`. It is not ordinary share-credit eligible (`settle_verification_receipt` returns `not_reserved_for_credit` without modifying replay/credit state). Its block candidate can still be constructed from the original template, but construction is not admission or authorization to submit.

### Explicit phase separation and future gates

MP-002 distinguishes: ordinary share replay/reservation protection; candidate discovery (verification outcome); candidate construction (serialization from an authoritative receipt); candidate admission; and authorization to submit a block. A stale/saturated job never regains ordinary share-credit eligibility. Before any future live submission path, MP-003 through MP-006 must add and qualify:

- bounded stale verification work limits;
- global candidate identity deduplication across sessions and jobs keyed by authoritative block identity;
- canonical-parent validation for stale/same-parent candidates;
- duplicate RPC submission suppression;
- unknown submission-outcome recovery;
- persistent block submission receipts.

These are recorded in `RELEASE-GATES.md`; MP-002 does not implement live candidate admission or RPC submission.

## Independent official Swap oracle

`tests/oracle/swap/` contains unmodified official Swap v3.4.1 (`0e0cad7ed34420fb7132f1f100d0d42ddd6f1b6e`) verifier, hashing-blob, Keccak/cn_fast_hash, transaction tree-hash and 64-bit difficulty sources. The reviewed master commit `32dd8f1755cb4a602909f4979ebd5a5caf637855` has identical blobs for all these files. `tests/oracle/oracle.cpp` is a test-only adapter; it does not call production verification functions.

`tests/check_consensus.py` provides independent Python checks: BLAKE2b packing/digest via `hashlib`, graph-key derivation and full cycle traversal in Python, independent legacy Keccak-256, transaction/tree/hashing-blob/block-hash reconstruction, fixture SHA-256 checks, expected mainnet values, and exact-integer 128-bit difficulty differential cases including `2^53`, `2^64` and `2^128-1` boundaries with fixed deterministic seeds.

### Independence limits

- Production and oracle each compile separately but use identical upstream BLAKE2b reference source (`third_party/blake2/` and `tests/oracle/swap/blake2b-ref.c`). BLAKE2b correctness is therefore not independently implemented between them; Python `hashlib.blake2b` and known-answer tests cover that gap.
- Production cycle/key/SipHash code is independent C++20 (`src/consensus/cuckaroo29s.cpp`) and is compared with the unmodified official `Cuckaroo29S` oracle plus the independent Python graph traversal.
- Production Keccak/tree-hash/transaction parsing is independently written; the oracle compiles official Swap `keccak.c`/`hash.c`/`tree-hash.c` and Python independently implements Keccak for fixture reconstruction.
- Production 128-bit difficulty arithmetic is independent; the oracle compiles official 64-bit `check_hash_64` (valid for difficulties `<= 2^64-1`) with a local byte-order reversal in the test adapter, while Python exact integers validate the full 128-bit path and boundaries. The official Boost-based 128-bit daemon path remains **NOT RUN** in this environment.
- The official `hashing_blob` oracle excerpt is a narrow adapter: it receives the already supplied transaction tree root and count rather than parsing transaction bodies/tree calculation itself, and uses adapter block types. It is not a compiled full Swap daemon/oracle claim. Production independently computes miner transaction hashes, tree roots, hashing blobs and serialized blocks, cross-checked by Python reconstruction and the three retained mainnet blocks.
- Mainnet positive fixtures are miner-transaction-only blocks. Full general daemon transaction-tree qualification with additional real transactions is **BLOCKED** pending retained fixtures with additional transactions; synthetic extra-hash-list tests qualify the algorithm only. Required additional fixtures are: (A) historical version-11 blocks containing additional real transactions; (B) actual `getblocktemplate` responses containing additional transactions; (C) independently attributable hashing blobs, transaction counts, tree roots and canonical block identities where available. No live node access is authorized for this.

## Observed verification evidence

The Debug, Release, ASan+LeakSanitizer, UBSan and `-Werror` suites exercise historical positives, negative mutations, exact difficulty boundaries, graph/cycle differentials, hashing-blob consistency, full block reconstruction, verdict-substitution/authority-integrity regressions and adversarial job lifecycle integration. Exact commands, commit, toolchain, counts and logs are in `docs/receipts/mp-002/`.
