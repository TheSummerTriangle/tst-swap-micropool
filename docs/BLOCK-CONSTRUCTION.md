<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# Block template parsing and exact block construction

## No hardcoded offsets

MP-002 replaces the legacy MicroPool's fixed offsets (nonce8 at 39, nonce at 47, proof at 51) with parsed, bounded, consensus-aware serialization. The parser reads the version-11 Swap block template format field by field, uses canonical CryptoNote varints matching the official `tools::read_varint` rules, and rejects noncanonical or overflowing encodings, truncation, trailing bytes, unsupported versions/layouts and inconsistent metadata.

## Supported format

### Block header (version 11 template contract)

```text
major_version       varint (uint8-encoded, 8-bit width check)
minor_version       varint (8-bit width check)
timestamp           varint (uint64)
previous_hash       32 bytes
nonce8              8 bytes little-endian    (version >= 11)
search_nonce        4 bytes little-endian
proof               32 x 4 bytes little-endian (128 serialized bytes)
```

Version 10 has no `nonce8` field. The verifier/header codec remains version-10/11 compatible where the shared consensus snapshot supports it, but **live block-template parsing supports and requires version 11**. A structurally valid version-10 header is rejected as `unsupported_template_version` and never silently uses version-11 `nonce8` allocation semantics. Other header versions are rejected as `unsupported_version`.

### Miner transaction and body

The template's miner transaction must be a coinbase transaction:

- one input, variant tag `0xff` (`txin_gen`), whose varint height is retained as `coinbase_height`;
- transaction version 1 or 2 (`version == 0` or `version > 2` rejected);
- standard CryptoNote input/output variant parsing and byte-vector length bounds;
- version 2 currently supports `rct_type == 0` (RCTTypeNull), the live coinbase layout; other RCT layouts are rejected fail-closed as `unsupported_transaction_layout`;
- version 1 signatures are parsed according to input signature counts (coinbase has none).

The exact serialized miner transaction bytes are retained. After the miner transaction, the parser reads the `tx_hashes` vector (varint count plus `count × 32` bytes), checks the count bound (`max_template_tx_hashes = 65536`) and requires end-of-input with no trailing bytes.

Parser bounds: maximum input 1 MiB; max 65,536 transaction-hash entries; max 65,536 inputs/outputs/key-offsets and signature items; all count/length arithmetic is checked before allocation or skipping.

### Transaction tree root and hashing blob consistency

The pool does not trust that two daemon-supplied blobs refer to the same block.

1. `miner_tx_hash` is computed with official Swap semantics:
   - version 1: `Keccak-256(full transaction blob)`;
   - version 2 RCTTypeNull: `Keccak-256(prefix_hash || base_rct_hash || null_hash)` where `base_rct_hash = Keccak-256(0x00)` and `null_hash` is 32 zero bytes.
2. `transaction_tree_root = tree_hash([miner_tx_hash] + tx_hashes)` using the official Swap `tree_hash` pairing algorithm (special cases for 1 and 2 hashes) and legacy Keccak-256.
3. `hashing_blob` is recomputed as:

```text
major_byte | minor_byte | timestamp_le64 | previous_32 | tree_root_32 |
tx_count_varint | nonce8_le64                    (version 11)
```

where `tx_count = 1 + tx_hashes.size()`.

`bind_template_consistency` requires:

- exact byte equality between the recomputed hashing blob and the supplied daemon `blockhashing_blob`;
- supplied hashing blob length > 8 and its final 8 bytes equal the parsed template `nonce8`;
- metadata `height` equals coinbase `txin_gen.height`;
- metadata `previous_hash` equals the header previous hash;
- metadata network difficulty is nonzero;
- derived `pre_pow_prefix` (hashing blob minus the 8-byte template `nonce8`) is nonempty and within the 243-byte bound.

`admit_block_template` builds an immutable `TemplateSnapshot` only after all checks pass.

## Immutable full-template binding

`TemplateSnapshot` retains the exact original full serialized template (`ParsedBlockTemplate` with `original_blob`, exact body, miner transaction, transaction hash list, tree root, parsed header and recomputed hashing blob) alongside template identity, height, previous hash, network difficulty and exact `pre_pow_prefix`.

- `TemplateSnapshot::freeze(const Spec&)` deep-copies all dynamic storage, including the full template structure, into a private `const` object. Retaining pointers/spans into the source and mutating them after freeze or admission cannot alter the snapshot.
- Jobs share `shared_ptr<const TemplateSnapshot>`; the full template is not copied per job. Each job retains its assigned `nonce8`, exact `pre_pow = pre_pow_prefix || nonce8_le`, exact wire/generation/owner identity and exact job/template references.
- Template admission verifies the full template content, canonical reparse equality, tree root, hashing blob, nonce8 placement and snapshot metadata. Inconsistent hand-built snapshots fail validation.
- A proof is always verified/built against the exact bound job's template and `pre_pow`; a different template at the same height cannot be substituted.

## Exact full block construction

`build_block_candidate(parsed, assigned_nonce8, search_nonce, proof, expected_pre_pow)` is a **low-level serialization-only helper** explicitly not consensus validation or authorization to submit a block. Authoritative verified construction goes through `construct_block_from_receipt(registry, receipt)`, which requires the opaque verifier-issued `VerificationReceipt` bound to the exact registry, job/generation, template, nonce, proof and genuine `network_block_candidate` outcome. No separate mutable evaluation object or reconstructed request can authorize candidate construction.

The serialization helper:

1. Requires version 11, valid proof encoding and exact `expected_pre_pow` equality with the hashing blob computed using the assigned `nonce8` (binding the job's assigned nonce8 to the original template).
2. Serializes the block header exactly:

```text
major_varint | minor_varint | timestamp_varint | previous_32 |
nonce8_le64 | search_nonce_le32 | proof_32x_le32
```

3. Appends the **exact original serialized body** (miner transaction and transaction hash list) byte-for-byte.
4. Computes and returns distinct identities:
   - `cycle_digest`: BLAKE2b-256 of the 116-byte packed proof (digest order);
   - `pow_hash`: reversed cycle digest (node byte order);
   - `block_hash`: canonical Swap block hash = `Keccak-256(varint(len(hashing_blob)) || hashing_blob)`.
     This unusual length-prefixed blob hash matches the official `get_object_hash(get_block_hashing_blob(b))` behavior over the blobdata string, and overlaps neither the cycle digest nor the PoW hash.
5. Verifies through the evaluation integration that the constructed cycle digest/PoW hash equal the independently verified values.

The pool never submits the constructed block candidate in MP-002. `construct_block_from_receipt` refuses unless the authoritative receipt is a bound `network_block_candidate` for the exact original proof/template; receipt copy/move assignment and mutable accessors are unavailable, and an invalid proof receipt cannot construct. A stale/superseded/saturated candidate is still bound to its original template and returns `requires_canonical_chain_check=true`; candidate construction is distinct from candidate admission and authorization to submit. Live chain reconciliation and global candidate admission/deduplication are out of scope (future gates in `RELEASE-GATES.md`).

## Qualification against retained fixtures

Three retained mainnet blocks (heights 16276122, 16276123, 16276124) are fully reconstructed byte-for-byte from their parsed templates:

- input block blob, parsed hashing blob and node-reported PoW hash match;
- canonical block hash matches the node-reported block hash;
- serialized header equals the retained header line;
- miner transaction hash, hashing-blob root and transaction count agree;
- official Swap oracle agrees on hashing-blob bytes, Keccak/tree/cycle verification;
- independent Python implementation reconstructs the same hashing blob, block hash, miner transaction hash and tree root.

Negative parser tests cover truncation at many offsets, noncanonical/overflowing varints, unsupported header/transaction versions, non-RCTTypeNull layouts, malformed input/output tags, malformed extra length, trailing bytes, transaction-count bounds, missing/extra tx hash bytes and hashing-blob/metadata mismatches.

### Qualification limitation

All three retained blocks contain only the miner transaction (`num_txes == 0`, `tx_count == 1`). Synthetic tests with an added transaction-hash-list entry validate multi-hash parsing and tree-hash construction against the official algorithm, but they are **not** a retained daemon template fixture with additional real transactions. General block-template qualification with additional real transactions is therefore **BLOCKED**. Required additional fixtures/evidence:

- **A.** Historical version-11 blocks containing additional real transactions.
- **B.** Actual `getblocktemplate` responses containing additional transactions.
- **C.** Independently attributable hashing blobs, transaction counts, transaction tree roots and canonical block identities where available.

Do not contact the live Swap daemon or submit blocks without separate authorization. No claim is made for that gate; the official Boost-based full 128-bit daemon difficulty path also remains **NOT RUN** (official 64-bit excerpt + Python exact-integer differential used, with independence limits documented in `CONSENSUS.md`).
