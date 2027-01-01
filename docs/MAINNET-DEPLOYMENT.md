<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# Mainnet deployment

How to run TST Swap MicroPool as a **personal, self-hosted solo pool** on the real Swap network, and how to back up, upgrade and roll back.
It is not a public pool: there is no account, payout engine, developer fee or cloud service, and it only ever needs your **public** receiving address, never a private key or seed.

> [!IMPORTANT]
> Mainnet mode needs your own **synchronized Swap node** on the same computer. Follow [Set up your Swap node](NODE-SETUP.md) first.
> This is an Early Access preview: seven-day endurance, restart and failure drills, and physical power-loss testing are still open ([Release gates](RELEASE-GATES.md)). Watch it; do not leave it unattended.

## Before you start

- [ ] The node is running, on mainnet, and synchronized.
- [ ] You have your public `fh…` receiving address.
- [ ] You chose a free listening port and know whether the miner runs on this computer or on your private network.
- [ ] You have a backup of any existing pool database you intend to reuse.
- [ ] You tried your settings first in **Mock** mode with a disposable database. Mock and live-isolated modes cannot reach a mainnet node or submit mainnet blocks.

## Mainnet opt-in

Mainnet is its own mode, mutually exclusive with `--mock-mode` and `--live-isolated`. A complete command line looks like this:

```sh
mp-micropool-server --mainnet \
  --daemon-rpc-host 127.0.0.1 --daemon-rpc-port 19950 \
  --daemon-wallet-address YOUR_PUBLIC_ADDRESS \
  --daemon-expected-nettype mainnet \
  --bind 127.0.0.1 --port 14650 \
  --persistence-enabled --persistence-database-path /var/lib/tst-micropool/micropool.db \
  --live-submit-blocks \
  --telemetry-snapshot /var/lib/tst-micropool/micropool-telemetry.json \
  --log-level info
```

Most people use the setup wizard instead (see [Configuration file](#configuration-file)).

What the pool insists on:

- **`--mainnet` is explicit.** It is never inferred from a network name or a node response.
- **`--daemon-expected-nettype mainnet` is required.** Every poll checks that the node reports `nettype` `mainnet` with consistent `mainnet=true`, `testnet=false`, `stagenet=false` flags. A mismatch fails closed: no work is given out, and `nettype_mismatches` rises in telemetry.
- **The node must be synchronized:** `offline=false`, `untrusted=false`, positive `height`, and `height >= target_height` when `target_height > 0`. Swap v3.4.1 can report `target_height=0` on a fully synchronized daemon (its sync target is only set while synchronizing), so a zero target is accepted only with a live connected peer (`outgoing_connections_count + incoming_connections_count > 0`) and a coherent nonzero top hash; an isolated or peerless `target_height=0` node is refused. `--daemon-single-node` is refused in mainnet mode.
- **Durable storage is mandatory** (`--persistence-enabled`). Block candidates, one-shot submission intentions, attempts, de-duplication, reconciliation evidence and nonce epochs live in a local SQLite database in WAL mode with `synchronous=FULL`.
- **Block submission is a separate opt-in** (`--live-submit-blocks`). Without it the pool is read-only and never sends `submitblock`. With it, every submission is preceded by fresh checks of network identity, synchronization, the exact parent and height, and the exact network difficulty. Each block is submitted at most once, and an unknown outcome is never blindly retried.
- **The node address is loopback only.** The RPC host must be a literal IPv4 loopback address. RPC port `19950` is accepted only in mainnet mode; the pool's own ports `14650` and `14651`, the peer-to-peer and ZMQ ports and the testnet and stagenet defaults are refused. RPC authentication (`--rpc-login`) is not supported.

## Listening address and port

Mainnet needs an explicit, nonzero listening `--port`. The default bind address is literal IPv4 loopback:

```sh
# Loopback only (default): miners must run on this computer, or reach it through a local tunnel.
--bind 127.0.0.1 --port 14650
```

For miners on a trusted private network, choose a literal private (RFC 1918) address (`<redacted-private-endpoint>/8`, `<redacted-private-endpoint>/12` or `<redacted-private-endpoint>/16`) and opt in:

```sh
--bind <redacted-private-endpoint> --port 14650 --allow-private-lan
```

`--allow-private-lan` works only with `--mainnet`, and only for literal private addresses. Wildcard (`0.0.0.0`), public, IPv6 and hostname binds are refused.
The mining protocol is plain TCP with no TLS or authentication. Never expose the port to the internet or an untrusted network, and use your firewall to limit it to your own miners.

If the original MicroPool is also installed, `14650` is its default mining port and `14651` its control port. Give TST Swap MicroPool a different port, such as `14660`, or stop the original first. Never run two pools against the same node.

## Configuration file

The setup wizard writes the same strict, schema-v1 JSON that `mp-micropool-server --config` reads:

```sh
./tst-swap-micropool setup --config micropool-config.json
```

Choose option `3` (mainnet). It asks for the node endpoint, your public address, whether to enable block submission (`Enable mainnet block submission? [Y/n]`; **Enter means yes**, `n` keeps the pool read-only), the bind address (loopback by default; a private network address needs confirmation) and the port. It never starts anything and never asks for a private key or seed.

Example mainnet configuration:

```json
{
  "schema_version": 1,
  "mode": "mainnet",
  "bind_address": "127.0.0.1",
  "port": 14650,
  "daemon_rpc_host": "127.0.0.1",
  "daemon_rpc_port": 19950,
  "daemon_wallet_address": "YOUR_PUBLIC_ADDRESS",
  "daemon_expected_nettype": "mainnet",
  "daemon_single_node": false,
  "allow_private_lan": false,
  "live_submit_blocks": true,
  "persistence_enabled": true,
  "persistence_database_path": "/var/lib/tst-micropool/micropool.db",
  "log_level": "info",
  "telemetry_snapshot_path": "/var/lib/tst-micropool/micropool-telemetry.json",
  "telemetry_snapshot_interval_ms": 1000
}
```

Your public address is stored in this file (owner-only, mode `0600` on Linux), sent to the node only in block-template requests, and hidden in the wizard's review screen and in logs.

## Start the pool

Start it only when your database backup is verified and the node is synchronized on mainnet.

```sh
./tst-swap-micropool launch --config micropool-config.json
```

`launch` runs the pool and the console together. To run the headless server under a service manager instead, here is an example systemd unit. Review the paths and user before you use it:

```ini
[Unit]
Description=TST Swap MicroPool (personal solo pool)
After=network.target

[Service]
Type=simple
User=tst-micropool
WorkingDirectory=/var/lib/tst-micropool
ExecStart=/usr/local/bin/mp-micropool-server --config /etc/tst-micropool/micropool-config.json
Restart=on-failure
RestartSec=5
TimeoutStartSec=300
NoNewPrivileges=true
PrivateTmp=true

[Install]
WantedBy=multi-user.target
```

The server prints one JSON line on start with the real address and port, `"mode":"mainnet"` and `"template_source":"mainnet_bridge"`. `"daemon_submission"` is `false` when read-only and `"mainnet_opt_in"` when block submission is on.
Configuration, bind, storage and network-identity errors exit with code `2` before any miner is accepted.

To watch a running pool, open the read-only console against the snapshot file. Quitting it never stops the pool:

```sh
./tst-swap-micropool monitor --snapshot /var/lib/tst-micropool/micropool-telemetry.json
```

Confirm that the mode reads `MAINNET`, the node state is `ready`, observed and expected network are both `mainnet`, `nettype_mismatches` is zero, storage is healthy and `Mining pause` is clear.

Then point your miner at the pool's `host:port` ([Connect TST Swap Miner](NODE-SETUP.md#5-connect-tst-swap-miner)). When you find a block, the node's acceptance is only the first step: the pool then follows the chain to confirm it and to see it mature. Do not resubmit a block or edit its records by hand.

## Back up and upgrade

- **Back up** the pool database, with its `-wal` file, before the first mainnet start and before any upgrade. SQLite in WAL mode with `synchronous=FULL` protects against a crash of the pool process. Physical power loss and device failure are not qualified, so keep a consistent copy.
- **Your node and wallet are separate.** The pool never changes the node's configuration or your wallet. Keep their backups under your own procedures, and never put keys or wallet files in a pool backup or a bug report.
- **Older databases.** A database at schema v1, v2 or v3 (or v3 without the provenance marker) is refused until you migrate it with `--persistence-acknowledge-legacy-migration` and `--persistence-legacy-migration-nonce-floor`; see `PERSISTENCE.md` and `NONCE-EPOCHS.md` in the source tree.
- **Schema upgrades are one-way.** A v4 program rejects a v5 database and a v5 program rejects a v6 database (`unsupported_schema_version`); the v5 to v6 upgrade adds `chain_evidence.replacement_hash` for verified canonical-replacement evidence. Older binaries cannot read v6 evidence rows; do not edit schema metadata or columns. Migration can take seconds to minutes with large tombstone bounds, so set a generous start timeout in your service manager. If migration is interrupted before commit, the database stays at the previous schema and can be reopened by the older binary or retried by the new one. Once the upgraded database has been used, returning to an older binary requires restoring the pre-upgrade backup. That restore is **not** a lossless rollback: it resets nonce state and discards post-upgrade lifecycle and deduplication state, so follow [Roll back](#roll-back) below.
- **Coming from the original MicroPool?** It has no TST MicroPool data to import. The switch is a configuration and miner-endpoint change, and the new pool starts its own database with a fresh nonce epoch. Never delete tombstones or reset nonce state to force reuse.

## Roll back

1. Stop the pool gracefully with `Ctrl+C`, `SIGINT` or `SIGTERM`, and wait for the final stopped snapshot. Keep the database, WAL and logs: they are the evidence if a block was submitted. Before replacing anything, preserve a separate copy of the upgraded database and its WAL as well; blocks accepted after the pre-upgrade backup exist only there.
2. Point your miners back to the previous pool and restart it if you had stopped it. Its configuration and data were never modified.
3. Your node and wallet need no rollback. Blocks the network already accepted stay on the chain; rolling back does not undo them and must not reuse old nonce state.
4. If you migrated a database in place, restoring the pre-migration backup is not unconditionally safe. With all pool processes stopped, read the highest reserved epoch from the upgraded database before replacing it:
   ```sh
   sqlite3 /path/to/micropool.db "SELECT epoch FROM nonce_epoch WHERE key='current';"
   ```
   Then restore the verified pre-migration backup, including the WAL checkpoint (replace the database file and its `-wal`/`-shm` files), and start the older program with `--nonce-epoch N`, where `N` is strictly greater than the epoch you just read (for example, read `4`, start with `--nonce-epoch 5`). The restored backup holds the old epoch, so without that floor the older program would reissue nonce epochs and sequences already used by the new version. If the restored database predates schema v4 or lacks nonce provenance, also pass `--persistence-acknowledge-legacy-migration` and set `--persistence-legacy-migration-nonce-floor E` above every epoch ever used, including post-upgrade epochs; see [Nonce epochs](NONCE-EPOCHS.md) and [Crash recovery](CRASH-RECOVERY.md).

   The restored backup contains none of the post-upgrade lifecycle or deduplication state: blocks found, submitted, confirmed or orphaned after the backup, their chain evidence and tombstones, and duplicate identities recorded after the upgrade are absent. The older program will not reconcile, mature, archive or deduplicate those post-upgrade blocks. Keep the upgraded database and logs for that evidence, and check that the older program opens the restored database cleanly.
5. Note the time, configuration path, version and reason. Leave credentials and wallet secrets out of your notes.

## Limits

Seven-day endurance, restart, reorganization and failure drills, physical power-loss qualification, full native Windows qualification, the official 128-bit Boost path against a live node, and independent production sign-off remain open or not run. See [Release gates](RELEASE-GATES.md) for the record.
