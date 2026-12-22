<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# Set up your Swap node

TST Swap MicroPool does not mine on its own. It takes block templates from **your own Swap node** and sends the blocks you find back to it, so mainnet mining needs a node that is **running and fully synchronized** before the pool starts.
Mock mode needs no node and is the way to look around first.

This page takes you from nothing to a synchronized node that MicroPool can use.

| You need | Details |
|---|---|
| **A Swap node** | The official `swapd`, release **v3.4.1** (tested with MicroPool), on the **same computer** as the pool |
| **A fully synchronized chain** | The first sync downloads the whole blockchain; see [Storage](#storage-and-sync-time) |
| **Free SSD space** | About **49 GB today**, and growing. Plan for **at least 100 GB free** |
| **Your public Swap address** | A standard address that starts with `fh`. Never a private key or seed |

## 1. Get the official node

Download the node only from Swap's own GitHub releases. Do not use a build from anywhere else.

| Platform | Download | SHA-256 |
|---|---|---|
| Linux x86_64 | [`swap-linux-static-v3.4.1.tar.gz`](https://github.com/swap-dev/swap/releases/download/v3.4.1/swap-linux-static-v3.4.1.tar.gz) | `a0c14a14c7f7778d617a1438bc57b4a4e3ee433fdb3edf89e61187f2123aa4b1` |
| Windows x64 | [`swap-windows-static-v3.4.1.zip`](https://github.com/swap-dev/swap/releases/download/v3.4.1/swap-windows-static-v3.4.1.zip) | `bd033987aac6c7552d8ff2d772ec15b1ab9f798b85ca92e9d1558c7a93438be0` |

The checksums are the ones Swap publishes in the [v3.4.1 release notes](https://github.com/swap-dev/swap/releases/tag/v3.4.1). Compare them with your download before you extract it:

```sh
sha256sum swap-linux-static-v3.4.1.tar.gz
```

```powershell
Get-FileHash .\swap-windows-static-v3.4.1.zip -Algorithm SHA256
```

- **Version.** MicroPool's node interface was checked against v3.4.1, the newest release when this was written. Check the [releases page](https://github.com/swap-dev/swap/releases) for newer ones; a newer node has not been tested with MicroPool.
- **Other sources.** The download table on [getswap.eu](https://getswap.eu) lists older wallet and CLI versions. For MicroPool use the GitHub release above.
- **Wallet.** You do not need a wallet program running. The pool only needs your public address.
- **Building from source** is described in the [Swap README](https://github.com/swap-dev/swap#readme). It is optional, and the static builds above need no extra packages.

## 2. Check your computer

| | |
|---|---|
| **Operating system** | Linux x86_64 or Windows x64: the platforms that have both an official node build and a MicroPool package. There is no macOS package for either. |
| **Same machine** | MicroPool talks to the node on `127.0.0.1` only. A node on another computer is not supported. |
| **Storage** | A fast SSD with room for the chain, below. A spinning disk has not been tested and is likely to make the first sync very slow. |
| **Memory and CPU** | Swap publishes no figure. One synchronized node we run used about 170 MB of resident memory when sampled; the operating system's file cache will use more. This is a single observation, not a requirement. |
| **Network** | Outbound internet access to reach other Swap nodes. The node's default peer-to-peer port is `19949`. |

MicroPool itself is a small program. Its own requirements are in [Installation](INSTALLATION.md#requirements).

## Storage and sync time

Swap publishes no official blockchain size, so these figures are our own measurements. Treat them as a guide and check your own node.

| What | Value | How it was measured |
|---|---|---|
| Blockchain database (`lmdb/data.mdb`) | **49.3 GB** (45.96 GiB) | File size on one fully synchronized, unpruned Linux node, 2026-12-22, at chain height about 16.32 million |
| Average size per block | about 3.0 KB | That size divided by the height |
| Estimated growth | about 17 MB a day, **about 6 GB a year** | Average size per block times the 15-second block time. An estimate, not a measured trend: real growth follows transaction volume |
| First synchronization | about **3 days** | One Linux workstation with an SSD, 2026-12-04 to 2026-12-07, including restarts. Yours will differ with connection, disk and peers |

Windows was not measured; expect a similar size. To see your own, check the size of `lmdb/data.mdb` inside the node's data directory (`ls -lh` on Linux, file properties on Windows).
These numbers will age: the figure for the day you read this page is whatever your own node reports.

**How much to provision.** Keep **at least 100 GB free** on the SSD that holds the node's data. That is about twice today's size: room for several years of growth and for a second complete copy while you move or resync the chain. More headroom is cheap. An almost-full disk stops the node, and with it the pool.

**What not to do**

- Do not put the blockchain on a network share or a cloud-synced folder.
- Do not copy or move `data.mdb` while the node runs.
- Do not use `--prune-blockchain` for now. The node offers it, but MicroPool has not been tested against a pruned node.

**Bootstrap file.** [getswap.eu](https://getswap.eu) also offers a blockchain bootstrap download, hosted outside GitHub. We have not tested it and its date is not stated. A normal network sync is the path this guide covers.

## 3. Start the node and let it synchronize

Choose a folder for the blockchain on your SSD. Extract the node, then start it with that folder.

**Linux**

```sh
mkdir -p ~/swap-node && tar -xzf swap-linux-static-v3.4.1.tar.gz -C ~/swap-node
cd ~/swap-node
./swapd --data-dir /path/to/blockchain
```

**Windows (PowerShell)**

```powershell
Expand-Archive .\swap-windows-static-v3.4.1.zip -DestinationPath C:\swap-node
cd C:\swap-node
.\swapd.exe --data-dir D:\swap-blockchain
```

The node stays in the foreground and prints its progress. Leave that terminal open, or add `--non-interactive` and run it under your service manager. On Linux `--detach` runs it in the background.

You do not need to configure the RPC interface. By default the node listens for RPC on `127.0.0.1:19950`, which is exactly what MicroPool expects. If you prefer a configuration file, this is all it needs:

```ini
data-dir=/path/to/blockchain
rpc-bind-ip=127.0.0.1
rpc-bind-port=19950
```

Start it with `./swapd --config-file /path/to/swap.conf`.

**Do not**

- add `--testnet`, `--stagenet` or `--offline`: MicroPool needs the **mainnet** and an online node;
- set `--rpc-login`: MicroPool does not support RPC authentication;
- open the RPC port to your network (`--rpc-bind-ip 0.0.0.0`): keep it on loopback.

### Check that it is synchronized

The node is ready when it has reached the top of the chain. In the `swapd` terminal you will see `SYNCHRONIZED OK`. You can also ask it directly (Linux shown; on Windows use `curl.exe`):

```sh
curl -s http://127.0.0.1:19950/json_rpc -H 'Content-Type: application/json' \
  -d '{"jsonrpc":"2.0","id":"0","method":"get_info"}'
```

Look in the reply for:

| Field | Ready when |
|---|---|
| `nettype` | `"mainnet"` |
| `offline`, `untrusted` | `false` |
| `height` | positive and advancing with the network |
| `target_height` | when above zero, `height` has reached it; when `0`, at least one connected peer (`outgoing_connections_count` or `incoming_connections_count`) and a nonzero `top_block_hash` |

Swap's `target_height` is a sync-progress value, not a readiness flag: a fully synchronized node can report `0` (for example after a restart while a peer reports the same top height). MicroPool checks these fields on every poll and gives no work to miners until they are right; a zero target without connected peer evidence is refused.

## 4. Connect MicroPool to the node

Run the setup wizard from the extracted MicroPool package and choose **3 (mainnet)**. These are the answers that matter:

| Prompt | Answer |
|---|---|
| Daemon RPC host | `127.0.0.1` (the default) |
| Daemon RPC port | `19950` (the default) |
| Public mainnet wallet address | Your public `fh…` address |
| Enable mainnet block submission? | `Y` to send found blocks to your node. `n` keeps the pool read-only. **Pressing Enter means yes.** |
| Listening bind address | `127.0.0.1` if the miner runs on this computer. For a miner on another computer, see [Connect the miner](#5-connect-tst-swap-miner) |
| Listening port | `14650` (the default), or any free port |

```sh
./tst-swap-micropool setup --config micropool-config.json
./tst-swap-micropool launch --config micropool-config.json
```

On Windows, use `.\tst-swap-micropool.cmd` instead. When the console opens, press `N` for the node panel: it should show the daemon as **ready**, with network `mainnet`.
Never run two pools against the same node.
All options are in [Server configuration](SERVER-CONFIGURATION.md), and the mainnet rules in [Mainnet deployment](MAINNET-DEPLOYMENT.md).

## 5. Connect TST Swap Miner

In TST Swap Miner's setup, enter the pool's address as `host:port` and a worker name such as `rig1` as the login.
The pool pays to the address in its own configuration, so the miner never needs your address.

| Where the miner runs | Pool address in the miner | What the pool must do |
|---|---|---|
| Same computer as the pool | `127.0.0.1:14650` | Nothing: the default `127.0.0.1` bind works |
| Another computer on your home network | `192.168.x.x:14650` (the pool computer's LAN address) | Bind to that private LAN address and confirm the private-LAN question in setup. Allow the port in your firewall for your own network only |

The mining protocol is plain TCP with no encryption or authentication. Keep it on a network you control, and never forward the port from your router to the internet.
The miner side is covered in the [miner's MicroPool guide](https://github.com/TheSummerTriangle/tst-swap-miner/blob/main/docs/MICROPOOL.md#connect-the-miner).

## Common mistakes

| Symptom | Likely cause and fix |
|---|---|
| The pool says the daemon is unsynchronized or unavailable and miners get no work | The node is still synchronizing, or it is offline. Wait for `SYNCHRONIZED OK`, then re-check `get_info`. |
| The pool cannot connect to the node | The node is not running, runs on another computer, or uses a different RPC port. Confirm `127.0.0.1:19950` answers the `get_info` call above. Do not use `19949`: that is the peer-to-peer port. |
| Network mismatch reported (`nettype`) | The node was started with `--testnet` or `--stagenet`. Restart it without those flags. |
| Setup refuses the daemon host | MicroPool accepts only a literal IPv4 loopback address such as `127.0.0.1`. Hostnames, LAN addresses and remote nodes are refused. |
| `curl` to the node asks for a password, or only answers on another address | The node has `--rpc-login` set or its RPC is bound elsewhere. MicroPool supports neither: remove the login and bind to `127.0.0.1`. |
| The node stopped or fails to start | The disk is full or nearly full. Free space or move the data directory to a larger SSD. Check `df -h` (Linux) or the drive's free space (Windows). |
| The first sync never seems to finish | Check free disk space and your internet connection. On a spinning disk it may simply be very slow. Let it run; it resumes after a restart. |
| Pool starts but the miner cannot connect | The pool is bound to `127.0.0.1` and the miner is on another computer, the port differs, or a firewall blocks it. See [Connect TST Swap Miner](#5-connect-tst-swap-miner). |
| The original MicroPool or another pool is already using the port | Give TST Swap MicroPool a different port, or stop the other pool first. |
| An address is rejected or blocks are not paid to you | Use your own standard address starting with `fh`. The original MicroPool's [guide](https://github.com/swap-dev/swap/wiki/Swap-Micropool-How-to-Guide) notes that exchange addresses (starting `fs` or `fi`) do not work. |
| Blocks are not being sent to the node | Block submission was answered `n` in setup, or `live_submit_blocks` is `false`. Run setup again, or see [Mainnet deployment](MAINNET-DEPLOYMENT.md#configuration-file). |

More pool-side problems and fixes are in [Troubleshooting](TROUBLESHOOTING.md).

## Keep going

- [Quick start](QUICK-START.md): the commands, start to finish.
- [Mainnet deployment](MAINNET-DEPLOYMENT.md): listener options, backups, migration and rollback.
- [Release gates](RELEASE-GATES.md): what is and is not qualified yet. This is an Early Access preview you should watch, not a service to leave unattended.
