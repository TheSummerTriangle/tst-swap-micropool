<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# Mainnet solo mining: configuration, startup, migration and rollback

MP-010A implements the remaining operator functionality for a **personal,
self-hosted mainnet solo pool**. It is not a public mining pool: there is no
account, payout engine, developer fee, cloud service or private-key custody.
The operator supplies only a public Swap receiving address; the wallet and
private keys remain in the operator's existing wallet.

This guide is preparation for a **subsequent owner-approved cutover**. It does
not authorize touching the existing production daemon, wallet, miner, legacy
MicroPool or its data. During preparation and testing use mock or isolated
modes only; mainnet mode is an explicit opt-in for the cutover window.

## 1. Explicit mainnet opt-in

Mainnet is a distinct mode, mutually exclusive with `--mock-mode` and
`--live-isolated`:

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

Required mainnet guards:

- `--mainnet` must be present; it is never inferred from a nettype string or a
  daemon response.
- `--daemon-expected-nettype mainnet` is required. Every poll checks the
  daemon's `get_info` `nettype` **and** the consistent
  `mainnet=true`/`testnet=false`/`stagenet=false` flags. A mismatch or
  contradictory flag set fails closed: no tip authority, no work, no template
  requests, never a hot poll loop, and `nettype_mismatches` is reported in
  telemetry.
- The daemon must be synchronized (`offline=false`, positive
  `target_height`, `height >= target_height`). `--daemon-single-node` is
  rejected in mainnet mode; it is only for isolated testnet/fakechain daemons.
- Durable persistence (`--persistence-enabled`) is mandatory in mainnet mode.
  Candidate admission, one-shot submission intentions, attempts, canonical
  dedup, reconciliation evidence and nonce epochs use the existing MP-006
  SQLite WAL + `synchronous=FULL` implementation.
- `--live-submit-blocks` is a separate explicit opt-in. Without it mainnet
  mode is read-only and never sends `submitblock`. With it, the existing
  qualified block-submission controller and reconciliation path are reused,
  including fresh preflight checks before the write (network identity/flags,
  offline/synchronization state, exact parent/height and exact network
  difficulty) and at-most-once durable intentions with no blind retry after an
  unknown outcome.
- The daemon RPC host is literal IPv4 loopback only. The standard mainnet
  daemon RPC port `19950` is allowed **only** in explicit mainnet mode; legacy
  pool/control ports `14650`/`14651`, the P2P/ZMQ ports and testnet/stagenet
  defaults remain refused. The bridge does not support `--rpc-login` digest
  authentication.

Mock mode and `--live-isolated` (testnet/fakechain) keep their existing
loopback-only, ephemeral-port, read-only-by-default isolation. They are not
loosened by mainnet support.

## 2. Listening address and port

Mainnet requires an explicit nonzero persistent listening `--port`. The safe
default bind address remains literal IPv4 loopback:

```sh
# Loopback only (default): miners must run on this host or through a local tunnel.
--bind 127.0.0.1 --port 14650
```

For miners on a trusted private LAN, choose a literal RFC1918 address
(`10.0.0.0/8`, `172.16.0.0/12` or `192.168.0.0/16`) and opt in explicitly:

```sh
--bind 10.0.0.20 --port 14650 --allow-private-lan
```

`--allow-private-lan` is valid only with `--mainnet`, and only literal RFC1918
addresses are accepted. Wildcard (`0.0.0.0`), public, IPv6 and hostname binds
are refused. The mining protocol is plain TCP without TLS or authentication;
never expose the port to the internet or an untrusted network. Use host
firewall rules to limit it to your miners.

The legacy MicroPool default mining port is `14650` and its control port is
`14651`. While the legacy pool is still running, keep the new pool on a
separate port (for example `14660`) or a separate host so it cannot conflict
with or disturb the existing deployment. Move to `14650` only during the
approved cutover after the legacy listener is stopped.

## 3. Configuration file and setup wizard

The Mocha setup wizard writes the same strict schema-v1 JSON accepted by
`mp-micropool-server --config`:

```sh
mp-micropool-console setup --config micropool-config.json
```

Choose option `3` (mainnet). The wizard asks for the loopback daemon endpoint,
public mainnet receiving address, whether to enable mainnet block submission
(`Enable mainnet block submission? [Y/n]`: the default is **yes**, so pressing Enter enables it; answer `n` for a read-only pool),
the listening bind address (loopback default; private LAN needs confirmation)
and persistent port. It never starts a server, listener, miner or daemon
connection and never asks for a private key or seed.

Example mainnet configuration file:

```json
{
  "schema_version": 1,
  "mode": "mainnet",
  "bind_address": "127.0.0.1",
  "port": 14660,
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

The daemon public address is written to the owner-only configuration file
(mode `0600` on POSIX), sent only in `getblocktemplate`/`getblockcandidate`
RPC calls, and redacted in the wizard review screen and logs.

## 4. Pre-cutover preparation (no production interference)

1. **Do not stop or reconfigure** the existing production daemon, wallet,
   miner or legacy MicroPool during preparation.
2. **Back up** the existing legacy MicroPool configuration and any TST
   MicroPool SQLite database you intend to reuse. Keep wallet backups and
   daemon data under their existing operator procedures; never copy secrets
   into this repository. SQLite WAL + `synchronous=FULL` protects
   process-crash consistency, but physical power loss and device failure are
   not qualified; take a consistent backup before schema migration or first
   mainnet start.
3. If an existing TST MicroPool database is schema v1/v2/v3 (or v3 without
   the R4 provenance marker), it fails closed until migrated with the
   `--persistence-acknowledge-legacy-migration` and
   `--persistence-legacy-migration-nonce-floor` options described in
   `PERSISTENCE.md` and `NONCE-EPOCHS.md`. The v4 to v5 upgrade is one-way: a
   v4 binary rejects a v5 database as `unsupported_schema_version`, so the
   backup is the rollback path. Migration can take seconds to minutes at
   large tombstone bounds; set service-manager start timeouts accordingly and
   treat an interrupted migration as safe to retry from the backup.
4. Legacy MicroPool (Node/Electron) has no TST MicroPool SQLite data to
   import. Migration from it is a configuration/miner-endpoint change:
   the new pool starts its own durable database with a fresh persistent nonce
   epoch. Do not delete tombstones or reset nonce state to force reuse.
5. Verify the operator-run daemon is on mainnet and synchronized using your
   own read-only daemon tooling. Confirm `--rpc-login` is not needed (digest
   auth is unsupported) and that the daemon RPC endpoint is loopback-only.
6. Confirm the chosen listening port is free on the selected bind address.
   Keep `14650`/`14651` untouched while legacy MicroPool is active.
7. Rehearse the exact configuration in `--mock-mode` or `--live-isolated`
   with a disposable test database first. Those modes cannot connect to a
   mainnet daemon or submit mainnet blocks.

## 5. Owner-approved startup and cutover

1. Obtain owner approval for the mainnet cutover window.
2. Start the new pool only after the durable database backup is verified and
   the daemon is known to be synchronized on mainnet. Example with a dedicated
   service account, working directory and explicit config:

   ```sh
   mp-micropool-server --config /etc/tst-micropool/micropool-config.json
   ```

   An optional systemd unit (review paths and user before use):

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

   The startup stdout line reports the real listening address/port and
   `"mode":"mainnet"`, `"template_source":"mainnet_bridge"` and
   `"daemon_submission":false` (read-only) or `"mainnet_opt_in"` when
   submission is enabled. Configuration, binding, persistence or network
   identity errors exit with code 2 before accepting miners.
3. Open the read-only Mocha monitor against the configured snapshot path:

   ```sh
   mp-micropool-console --snapshot /var/lib/tst-micropool/micropool-telemetry.json
   ```

   Confirm the mode reads `MAINNET`, the daemon state is `ready`, observed
   and expected nettype are `mainnet`, `nettype_mismatches` is zero,
   persistence is healthy and `Mining pause` is clear. Quitting the monitor
   never stops the pool.
4. Point the miner's pool endpoint (`host:port`) to the new pool. Keep the
   same public receiving address/login convention. Do not expose the port
   beyond loopback or the approved private LAN.
5. Only after the new pool is verified, stop the legacy MicroPool listener if
   it occupies the same host/port, and leave the daemon and wallet untouched.
   Keep the legacy installation, configuration and backups available for
   rollback.
6. Preserve the SQLite database, WAL and any block evidence. On a found block,
   daemon acceptance is pre-confirmation; the pool reconciles canonical
   inclusion, confirmations and maturity from the daemon. Do not resubmit or
   edit receipts by hand.

## 6. Rollback

1. Stop the new pool gracefully with `SIGINT`/`SIGTERM` and wait for shutdown
   metrics and the final stopped telemetry snapshot. Do not delete the
   database, WAL or logs; they are evidence and may be needed if a block was
   submitted.
2. Point miners back to the legacy MicroPool endpoint and restart the legacy
   pool only if it was stopped (owner-approved). Its configuration and data
   were never modified.
3. The Swap daemon and wallet need no rollback: they were never reconfigured
   or modified by the pool. Blocks already accepted by the network remain on
   chain; rollback does not undo them and must not reuse old nonce state.
4. If you migrated an existing TST MicroPool database in place, restore the
   verified pre-cutover backup before starting the previous binary again
   (v4 cannot read v5). Restore from a consistent copy including the WAL
   checkpoint, and verify the restored database opens cleanly.
5. Record the time, configuration path, commit/version and reason for rollback
   for the operator's incident notes. No credentials or wallet secrets belong
   in logs or reports.

## 7. Residual limits

MP-010A delivers the mainnet configuration, network identity validation,
persistent listener/private LAN controls, durable submission/reconciliation
reuse, wizard/console support and deployment documentation. It does not
complete MP-011 production qualification: seven-day endurance, restart/reorg/
failure drills, physical power-loss qualification, native Windows
qualification, official Boost 128-bit live qualification and independent
production sign-off remain open or not run as recorded in
[RELEASE-GATES.md](RELEASE-GATES.md). No release or package has been
published; build from the reviewed source commit.
