<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# Quick start

From an extracted 0.1.0-early-access Linux x86_64 or Windows x64 package to a running pool. See
[INSTALLATION.md](INSTALLATION.md) if you have not extracted and verified the
package yet.

## 1. Create a configuration

```sh
./tst-swap-micropool setup --config micropool-config.json
```

Choose:

1. **Mock/test** — runs entirely on loopback with packaged fixtures under
   `fixtures/`; no daemon or miner is needed.
2. **Live-isolated** — connects only to your local isolated `testnet` or
   `fakechain` daemon on loopback; default is read-only.
3. **Mainnet** — explicit self-hosted mainnet solo-pool opt-in. The wizard asks
   `Enable mainnet block submission? [Y/n]`; the default is **yes**, so pressing
   Enter enables it, and `n` keeps the pool read-only. Requires your
   public receiving address, a synchronized mainnet daemon on loopback, durable
   persistence, a persistent listening port (loopback default) and deliberate
   private-LAN opt-in if miners run on another LAN host.

The wizard writes schema-v1 JSON only and starts nothing. It never asks for a
private key or seed and redacts the public address on the review screen.

## 2. Start the integrated session

```sh
./tst-swap-micropool launch --config micropool-config.json
```

The launcher starts the headless server as an owned child, appends its raw
stdout/stderr to the configured diagnostic log and shows the native Mocha
console in the same terminal. Closing the terminal stops the owned server
gracefully. No tmux, detached service or second terminal is used.

For a quick daemon-free mock smoke with the packaged fixtures:

```sh
./tst-swap-micropool launch --config micropool-config.json --once
```

The standalone headless server remains available:

```sh
./tst-swap-micropool server --config micropool-config.json
```

It prints one JSON `listening` line and keeps running until `SIGINT` or
`SIGTERM` (on Windows, Ctrl+C or Ctrl+Break). Use your own service manager if
you want it supervised outside the integrated launcher.

## 3. Open the read-only Mocha console separately

The integrated session already presents the console. A separate read-only
monitor is still available against a running pool:

```sh
./tst-swap-micropool monitor --snapshot micropool-telemetry.json
```

Or print one summary/panel without entering the monitor:

```sh
./tst-swap-micropool monitor --snapshot micropool-telemetry.json --once
./tst-swap-micropool monitor --snapshot micropool-telemetry.json --panel B
```

Keys: `H` overview, `S` shares/workers, `B` blocks, `N` daemon/network,
`P` persistence, `?` help; `A`/`J`/`V`/`C` preferences. Integrated `launch`:
`Q` or closing the terminal stops the owned pool gracefully. Standalone
`monitor`: `Q` closes only the read-only monitor and never stops the pool.

## 4. Point TST Swap Miner at the pool

Use the pool endpoint (`host:port`) and the same public receiving address/login
convention in TST Swap Miner. For mainnet, review
[MAINNET-DEPLOYMENT.md](MAINNET-DEPLOYMENT.md) before any cutover and never run
two pools concurrently against the same daemon endpoint.

## If something goes wrong

- **Configuration error:** run `./tst-swap-micropool server --help` and check
  [SERVER-CONFIGURATION.md](SERVER-CONFIGURATION.md). Errors exit code `2`
  before accepting miners.
- **Mock fixture error:** keep `fixtures/` beside the package files or pass the
  correct `--fixture-dir`.
- **Mainnet refused:** confirm `--mainnet`, `--daemon-expected-nettype mainnet`,
  a synchronized daemon, persistence enabled and an explicit nonzero port.
- **Windows:** use the included `.cmd` launchers (`tst-swap-micropool.cmd`,
  `tst-swap-micropool-server.cmd`, `tst-swap-micropool-console.cmd`,
  `tst-swap-micropool-setup.cmd`). The Windows package is an unsigned Early
  Access package; full MP-007B W-1..W-3 qualification remains open. See
  [DISTRIBUTION.md](DISTRIBUTION.md).

This is an Early Access preview, not an endurance or production qualification;
see [RELEASE-GATES.md](RELEASE-GATES.md).
