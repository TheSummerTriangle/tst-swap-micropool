<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# Test fixtures

## `micropool-reject.jsonl`

Exact copy from `TheSummerTriangle/tst-miner` @ `f5836179886703455641c0174c56add6f9d9b5cf`, path `tests/fixtures/micropool-reject.jsonl`.

- SHA-256: `846969e94d551e1e13a2524e06a79521c4b7886a2393e1903de44a75cf57133e`
- Origin per TST Miner `tests/fixtures/README.md`: alternating requests/replies from the legacy MicroPool on the TST capture host (commit `3988c3ed5fed52f3b07dbd3b5bdfc7f774bb5500`) captured 2026-12-12 UTC. Login uses a disposable worker label `tst-wire-fixture.1`; the real job at height `16276148` was followed by a deliberate invalid all-zero test submission; MicroPool returned `-32502 wrong hash`.
- Six lines total:
  1. `login` request
  2. `login` reply
  3. `getjobtemplate` request
  4. `getjobtemplate` reply containing a job (string `job_id` `1199556709`, `pre_pow` 166 hex chars = 83 bytes, difficulty 1)
  5. `submit` request with string `job_id`, `edge_bits:29`, `nonce:4294967295`, 32 zero edges
  6. `submit` reply `result:null`, error `-32502 wrong hash`

MP-001 tests use lines 1, 3 and 5 as offline request parsing fixtures and verify that the rejection encoder reproduces line 6 plus trailing newline. They also use the line-4 `pre_pow` prefix to exercise job `pre_pow`/nonce8 byte binding. The fixture contains no valid proof and is not live qualification.

## MP-002 historical Swap mainnet fixtures

The seven-line fixtures `swap-mainnet-{16276122,16276123,16276124}.txt` are exact copies from `TheSummerTriangle/tst-miner` fixture branch/PR (`5a3abad`/`743d669`, merged through PR #11). They were produced on 2026-12-12 UTC from the synced Swap v3.4.1 node on the qualification host via `get_block` with `fill_pow_hash: true`; the operator's local RPC receipts were `swapd-block-<height>.json`. The fixture README there records each block's exact RPC response SHA-256 (`7bfce704...`, `40559178...`, `0b88f10d...`). These fixtures contain only their miner transaction (`num_txes == 0`).

| Height | Mainnet block hash | PoW node hash (byte order) | Difficulty | Search nonce | Timestamp |
|---|---|---|---|---|---|
| 16276122 | `20e4418abdcfe8fbd23f161fda472625ad9e060b5a51cdf7885480e1a59ddd0e` | `00d658dd113c87f9bdcfb40f8c83c46fcb5483e8af16a23c27545387e19c7f65` | 2 | 717566131 | 1797116540 |
| 16276123 | `a44b70e207837a733f6519804460736c73d951066972dbe6ce66b7cd1c4808ba` | `79e68e036ca11fe6d588e6449ef2b61c23a9a9059138b1aff08a85fd4b54575e` | 2 | 82587852 | 1797116558 |
| 16276124 | `3fd0d1c3a9ba1500667faea25a6f1a23bb456df6a4c1c52f699737179b4ea3cb` | `1f3b0182c46b019bc7381907cedffcfc0dd16994e2890cae6c525f6f1c35122c` | 2 | 3490656537 | 1797116566 |

Seven lines per `.txt`: hex hashing blob including 8-byte nonce8 and excluding search nonce; decimal search nonce; 32 comma-separated decimal edges; decimal block difficulty; node-reported PoW hash (node byte order); exact serialized block header through cycle; node-reported miner transaction hash.

`swap-mainnet-<height>.block` contains the exact full serialized block blob hex extracted from the same retained public RPC `blob` field. These full blocks are used for byte-for-byte exact block reconstruction and independent transaction/tree/hashing-blob/block-hash checks.

Fixture file SHA-256 values:

| File | SHA-256 |
|---|---|
| `swap-mainnet-16276122.txt` | `eb2e71d38432383ae7bc7e5c03dfe0e9b875d4be3397580cb47a18d5d8ffc368` |
| `swap-mainnet-16276122.block` | `1252a2eb07c57dfaf49a301c93c8c6413e8368d0151425996372a84fb56fc220` |
| `swap-mainnet-16276123.txt` | `cd55663f82edd5ecbc5f68907c6455905b3f691a35d3bf0f440a9bc24841edb0` |
| `swap-mainnet-16276123.block` | `190543a3f731a502da190f904120fed14c0ace18880f134ef46fabad505c8c02` |
| `swap-mainnet-16276124.txt` | `475ee1cba7a0507b76aba88d650d2301a3fba7dd5153beb3faf4310880503def` |
| `swap-mainnet-16276124.block` | `90ef62e8749116af49dc87a4c0ce90df197fb98aa83d2f43dbf4909960a1fbf5` |

The fixtures contain no keys, wallet addresses, local paths or private infrastructure data beyond the public mainnet block data. They are used only in offline tests; no node, live pool or mainnet submission was contacted for MP-002.

### Limitations

All retained mainnet blocks are miner-transaction-only, so they qualify the single-hash transaction tree case. Synthetic extra-hash-list cases exercise parsing and tree construction against the official algorithm but are not retained daemon templates with additional real transactions. General multi-transaction daemon template qualification is **BLOCKED** pending such fixtures; see `docs/BLOCK-CONSTRUCTION.md`. Reduced synthetic graphs are never admitted as real mainnet proofs.
