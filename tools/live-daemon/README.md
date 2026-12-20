<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# MP-008B live-daemon tooling

Everything here is **test scaffolding for an isolated, disposable, loopback-only
Swap daemon**. None of it is linked into the MicroPool server, and the server's
`--live-isolated` mode still has no block-submission path.

| File | Purpose |
|---|---|
| `Containerfile` | Pinned build environment (Ubuntu 22.04: GCC 11.4, CMake 3.22, Boost 1.74) |
| `build-in-container.sh` | Builds `swapd`, `swap-wallet-cli`, `swap-wallet-rpc` from a clean `swap-dev` v3.4.1 tree. Run with `--network none` (the dependencies are already in the image) |
| `run-daemon.sh` | Starts the isolated daemon container: `--regtest --offline`, private network namespace, RPC published on `127.0.0.1:<port>` only, refuses the default service ports, data in a disposable directory |
| `wallet-rpc.sh` | Calls the throwaway wallet RPC *inside* that container (it is not published) |
| `capture_rpc.py` | Writes the verbatim HTTP request and response bytes of one read-side call; refuses every method that is not a read |
| `miner_probe.py` | Passive miner-protocol client (login, `getjobtemplate`, records pushes; sends no shares) |
| `bootstrap_chain.py` | Disposable-chain scaffolding: finds real Cuckaroo29S proofs and submits them to the **isolated daemon** so the throwaway chain has spendable outputs. Not MicroPool functionality; guarded to `nettype == fakechain` on a non-default loopback port |
| `cpu_miner.py` | MP-008C: minimal legacy-protocol CPU miner (login, job, solve, submit, reconnect, optional negative probes) driving the research solver `libxwp_solver.so` via ctypes; loopback only, talks only to the MicroPool, never to the daemon |
| `oracle_verify.cpp` / `verify_session.py` | MP-008C: re-verify every proof a session submitted with the unmodified official-source verifier (CMake target `mp-oracle-verify`) and compare with the pool's verdicts |
| `make_pool_txs.py` | Creates real transactions with the throwaway wallet so the daemon's mempool is non-empty, and captures the daemon's own templates as the pool grows (read-side captures only; the transfers go to the isolated regtest daemon) |

## Why a bootstrap solver is needed

Every regtest block after genesis is hard-fork version 11 and needs a genuine
32-edge Cuckaroo29S cycle (`HF_VERSION_CUCKOO`, `regtest_hard_forks` in
`cryptonote_core.cpp`). The daemon's `generateblocks` RPC hashes an all-zero
cycle forever (`miner::find_nonce_for_given_block` never solves one), and an
invalid cycle hashes to all ones, which fails `check_hash` at any difficulty.
`bootstrap_chain.py` therefore loads the TST CPU-RP research solver
(`cpu-rp-003/harness/solver_glue_v2.cpp`, built unmodified as a shared library;
source hashes are in `docs/receipts/mp-008b/solver-sources.sha256`). That solver
is research code and is not part of this repository.

## Isolation properties

- The daemon runs `--regtest --offline` in a rootless podman container with its
  own network namespace, `--memory`/`--cpus`/`--pids-limit` caps, and a data
  directory under a throwaway work tree. Nothing from the production node tree
  is mounted and no production port is bound.
- Only the RPC port is published, and only on `127.0.0.1`.
- No `--rpc-login` (the bridge does not speak digest auth); the wallet-RPC is
  unauthenticated and reachable only inside the container.
- The throwaway address belongs to a wallet created in the container; no seed or
  key is stored in this repository.
- `regtest` deletes its database on start unless `--keep-fakechain` is given.
