<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# Quick start

From an extracted package to a running pool. See [Installation](INSTALLATION.md) if you have not downloaded, verified and extracted it yet.
On Windows, use `tst-swap-micropool.cmd` in place of `./tst-swap-micropool`.

> [!IMPORTANT]
> **Mining Swap mainnet needs your own Swap node, running and fully synchronized, on this computer.** MicroPool takes its work from the node and submits found blocks to it.
> Set it up first: **[Set up your Swap node](https://github.com/TheSummerTriangle/tst-swap-micropool/blob/main/docs/NODE-SETUP.md)**. To look around without a node, choose **Mock** in step 1.

## 1. Create a configuration

```sh
./tst-swap-micropool setup --config micropool-config.json
```

| Choice | What it does |
|---|---|
| **1. Mock** | Runs on loopback with packaged sample data. No node and no miner needed. |
| **2. Live-isolated** | For developers: connects only to a local `testnet` or `fakechain` node, read-only by default. |
| **3. Mainnet** | Your own solo pool on the real network. Needs your synchronized node, your public receiving address, a fixed listening port and durable storage. |

For **Mainnet** the wizard asks for the node address (`127.0.0.1`, port `19950`), your public address, whether to send found blocks to your node, and the pool's listening address and port.
It asks `Enable mainnet block submission? [Y/n]`. **Pressing Enter means yes**; answer `n` to keep the pool read-only.
The wizard only writes a configuration file and starts nothing. It never asks for a private key or seed.

## 2. Start the pool

```sh
./tst-swap-micropool launch --config micropool-config.json
```

`launch` starts the pool and shows the [Mocha console](CONSOLE.md) in the same terminal. Closing the terminal or pressing `Q` stops the pool gracefully; there is no second terminal and no background service.

To check a Mock setup and exit, add `--once`. To run the pool without the console, for example under your own service manager, use `./tst-swap-micropool server --config micropool-config.json`; it runs until `Ctrl+C` or a termination signal.

## 3. Read the console

| Key | Shows |
|---|---|
| `H` | Overview |
| `S` | Shares and workers |
| `B` | Blocks found and their outcome |
| `N` | Node and network |
| `P` | Storage |
| `?` | All keys |
| `Q` | Quit. In `launch` this stops the pool |

On a mainnet pool, check the `N` panel: the node should read **ready** on `mainnet`.
A separate, read-only monitor can watch a running pool: `./tst-swap-micropool monitor --snapshot micropool-telemetry.json`. Quitting it never stops the pool. Details are in the [console guide](CONSOLE.md).

## 4. Connect TST Swap Miner

In the miner's setup enter the pool's `host:port`, such as `127.0.0.1:14650`, and a worker name such as `rig1` as the login.
The pool pays to the address in its own configuration, so the miner does not need your address.
For a miner on another computer, the pool must listen on your private network address: see [Connect TST Swap Miner](https://github.com/TheSummerTriangle/tst-swap-micropool/blob/main/docs/NODE-SETUP.md#5-connect-tst-swap-miner).
Full miner steps: [TST Swap Miner's MicroPool guide](https://github.com/TheSummerTriangle/tst-swap-miner/blob/main/docs/MICROPOOL.md#connect-the-miner).

## If something goes wrong

- **Errors on start.** Configuration problems print a message and exit with code `2` before any miner connects. `./tst-swap-micropool server --help` lists every option; see [Server configuration](SERVER-CONFIGURATION.md).
- **Mock mode cannot find sample data.** Keep the `fixtures/` folder beside the program files.
- **No work for miners, or "mainnet refused".** Almost always the node: it is not synchronized, not running or not on the expected port. See [Troubleshooting](https://github.com/TheSummerTriangle/tst-swap-micropool/blob/main/docs/TROUBLESHOOTING.md).

Before a mainnet cutover read [Mainnet deployment](MAINNET-DEPLOYMENT.md), and never run two pools against the same node. This is an Early Access preview, not a production qualification; see [Release gates](RELEASE-GATES.md).
