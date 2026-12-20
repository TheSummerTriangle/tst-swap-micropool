<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# Fixtures captured from a real official Swap v3.4.1 daemon (MP-008B)

Every `*.response.http` / `*.request.http` file here is the **verbatim byte
stream** (HTTP head and body) exchanged with a real `swapd` — not
source-derived (those live in `tests/integration/live_isolated_wire_tests.cpp`).
Nothing was edited; `SHA256SUMS` pins every byte.

## Provenance

| Item | Value |
|---|---|
| Daemon | `swap-dev` tag `v3.4.1`, commit `0e0cad7ed34420fb7132f1f100d0d42ddd6f1b6e`, built offline in a pinned container (`tools/live-daemon/`) |
| `swapd` SHA-256 | `490c5252a18126308aa284ba77fb2bffd8d86461d797bbbd90c72900c78edc97` |
| Network | `--regtest --offline` (fakechain) unless the name says testnet / rpc-login; loopback only, private network namespace, disposable data |
| Chain | Genuine Cuckaroo29S proofs found by the TST research CPU solver and accepted by the daemon's own consensus validation (no bypass). Chain heights 1–73 produced this way; see `docs/receipts/mp-008b/README.md` |
| Capture tool | `tools/live-daemon/capture_rpc.py` (read-side methods only) |
| Wallet | throwaway wallet inside the container; only its public address appears in requests; no keys, seed or wallet files are stored |

## Groups

| Files | What they are |
|---|---|
| `get_info.*`, `getblocktemplate.regtest-d10-h1.*` | coinbase-only template and status at difficulty 10 |
| `*.wide-*` | `--fixed-difficulty` 2^64+7, 2^100, 2^128-1 (real 128-bit serialization) |
| `getblocktemplate.regtest-d1-h74-pool{0,1,2,3}.*` | **multi-transaction templates**: 0..3 real wallet-created RingCT transactions (ring size 11) in the mempool; the daemon built each template |
| `get_transaction_pool.regtest-h74-pool{1,2,3}.*` | the pool contents at each step (ground truth for the tx hashes; legacy `/get_transaction_pool` route, bare JSON) |
| `get_info.regtest-d1-h74-pool3.*` | status with the matured 74-block chain |
| `getblockheaderbyheight.*`, `get_last_block_header.*` | genuine header replies (`block_header` only; MP-008B D-3) |
| `error.*` | real error replies: -4, -12, -3, -9, -2 and the 401 digest challenge |

The tests that consume them: `tests/integration/live_daemon_fixture_tests.cpp`
(ctest `mp-live-daemon-fixture`), which also cross-checks the multi-tx tree
roots and hashing blobs with the unmodified official-source oracle
(`tests/oracle`, `tree-hash.c`).

Note on the daemon's `get_info.height`: it is the block **count** (top block
index + 1), and the template `height` equals it.
