<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# Troubleshooting

Start with the **node panel** (`N`) in the console and the pool's diagnostic log, `server.log`, which `launch` writes beside your configuration file.

**On this page:** [Starting](#starting) · [Node and synchronization](#node-and-synchronization) · [Miners](#miners) · [Console](#console) · [Windows](#windows) · [Getting help](#getting-help)

## Starting

Configuration problems print one message and exit with code `2` before any miner is accepted.

| Symptom | What to try |
|---|---|
| `--mainnet requires …` | Mainnet needs an explicit node port, `--daemon-expected-nettype mainnet`, your public address, `--persistence-enabled` and a nonzero `--port`. Run setup again to produce a valid file. |
| `mainnet bind address must be literal IPv4 loopback …` | Use `127.0.0.1`, or a literal private address (`10.x`, `172.16–31.x`, `192.168.x`) together with `--allow-private-lan`. `0.0.0.0`, public addresses, IPv6 and hostnames are refused. |
| Unknown flag or invalid number | Check the spelling against [Server configuration](SERVER-CONFIGURATION.md). Nothing starts when a flag is unknown. |
| Mock mode cannot find its sample data | Keep the `fixtures/` folder next to the program files, or pass `--fixture-dir`. |
| The database is refused at start | It uses an older schema (v1 to v3) or a newer one than this program reads. Follow the migration notes in [Mainnet deployment](MAINNET-DEPLOYMENT.md#back-up-and-upgrade), or for a downgrade use the [rollback procedure](MAINNET-DEPLOYMENT.md#roll-back) including the nonce epoch floor; a backup restore loses post-upgrade lifecycle and deduplication state. Never delete database files to get past it. |
| The port is already in use | Another program, such as the original MicroPool (default `14650`), holds it. Choose another port or stop the other program. |

## Node and synchronization

Most mainnet problems are node problems. Setup steps are in [Set up your Swap node](NODE-SETUP.md).

| Symptom | What to try |
|---|---|
| Node state is `unsynchronized`, `synchronizing` or `unavailable` | The node has not caught up, is offline, or is busy. Let it reach `SYNCHRONIZED OK`. The pool gives no work until `height` has reached a positive `target_height`. |
| Cannot connect to the node | Check that `swapd` is running and answers on `127.0.0.1:19950`. `19949` is the peer-to-peer port and will not work. |
| Network mismatch (`nettype_mismatches` above zero) | The node reports a network other than mainnet. Restart it without `--testnet` or `--stagenet`. |
| Node refused as remote | MicroPool talks only to a node on the same computer, at a literal IPv4 loopback address. |
| The node stops, or its sync never ends | Check free disk space first. The blockchain is about 49 GB and grows ([Storage](NODE-SETUP.md#storage-and-sync-time)). |
| Found blocks are not submitted | Block submission is off. Rerun setup and answer `Y`, or set `live_submit_blocks` to `true`. |
| A found block shows an unknown outcome | The pool never resubmits blindly. Leave it: it reconciles against the node's chain. Keep the database and logs, and see [Block submission](https://github.com/TheSummerTriangle/tst-swap-micropool/blob/main/docs/BLOCK-SUBMISSION.md). |

## Miners

| Symptom | What to try |
|---|---|
| The miner cannot connect | The pool listens on `127.0.0.1` by default. A miner on another computer needs the pool bound to your private address with `--allow-private-lan`, the right port, and a firewall rule for your own network. |
| The miner connects but gets no work (`no job available`) | The node is not ready. Check the `N` panel. |
| Shares are rejected | The reason is on the miner's `REJECT` line: `low diff`, `wrong hash` or `duplicate`. If every share is rejected, check the pool address and port and that the miner is current. |
| Shares are marked stale | Normal in small numbers: the chain moved on while a share was in flight. A steady stream usually means a slow link or a node that is falling behind. |
| Need a fixed share difficulty | Append it to the login after a dot, for example `rig1.100`. Without a suffix the difficulty is `1`. A malformed suffix is rejected. |
| Rewards go to the wrong place | The pool uses the address in **its own** configuration, not the miner's login. Check it is a standard `fh…` address from your own wallet. |

## Console

| Symptom | What to try |
|---|---|
| Garbled characters or boxes | Use a terminal that supports UTF-8. The console falls back to ASCII when it detects one that does not. |
| Keys do nothing | Keyboard controls work only in an interactive terminal, not when output is redirected or piped. |
| The monitor says the snapshot is stale | The pool is not running, or `--telemetry-snapshot` points at a different file. |
| No color | Set `NO_COLOR=1` for plain output. |

## Windows

| Symptom | What to try |
|---|---|
| Windows warns about an unknown publisher | The packages are not code-signed yet. Verify the [checksum](INSTALLATION.md#verify-the-package) before you run anything. |
| A command is not found | Use the `.cmd` launchers: `tst-swap-micropool.cmd setup`, `launch`, `server` or `monitor`. |
| Full Windows qualification | Still open. See [Distribution](DISTRIBUTION.md#windows-portability-status-and-remaining-blockers). |

## Getting help

Open an [issue](https://github.com/TheSummerTriangle/tst-swap-micropool/issues) with your version, operating system, the command you ran and sanitized logs.
Never post a private key, seed words, wallet files or an unredacted node log. For a security problem, follow the [security policy](https://github.com/TheSummerTriangle/tst-swap-micropool/blob/main/SECURITY.md) instead.
