<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# MP-009 / MP-009R1 / MP-009R2 Mocha MicroPool console and setup wizard

MP-009 adds an optional, lightweight terminal interface for TST Swap MicroPool
that sisters TST Miner's Catppuccin Mocha console. MP-009R1 completes the
remaining terminal panels (server resources, share latency, block discovery
history, network estimates, storage sizes), restores the approved TST text
startup logo and persists display preferences. MP-009R2 compacts the block
history into a paginated single-row-per-block table by default (ten recent
entries per page) and retains expanded per-block details through the existing
compact/detailed toggle. It reuses the existing server, bridge, block-lifecycle
and persistence telemetry; it does not change consensus, proof verification,
share accounting, block submission authority or the headless service boundary.

## Boundaries

- `mp-micropool-server` remains a headless service. It never requires a
  terminal, curses, a browser, a web runtime or a cloud dependency.
- The optional monitor is read-only and consumes a local snapshot file written
  by the server. Quitting or disconnecting the monitor **never stops the pool**.
- No new listener, HTTP API, management port, public exposure or cloud asset
  is added. The mining listener rules are unchanged (literal IPv4 loopback and
  ephemeral port 0; production ports remain rejected).
- The monitor does not consume miner telemetry, GPU sensors, power/energy or
  miner-reported graph rate. Graph rate is explicitly labeled as a
  **pool-verified share estimate**; miner-reported rate is shown as `N/A`.
- Mock/test, live-isolated and explicit mainnet states are conspicuously
  labeled (`MOCK`, `LIVE-ISOLATED`, `MAINNET`). Mainnet mode is an explicit
  opt-in for a personal self-hosted solo pool; no production qualification or
  release claim is made by this slice.
- Snapshots contain operator telemetry only (worker login labels, counters,
  block hashes, difficulty, paths). They contain no passwords, proofs, private
  keys or wallet values; the snapshot file is created owner-only (`0600`) on
  POSIX. The monitor never prints a wallet value from setup/diagnostics.

## Commands

```sh
# Headless server with optional local read-only telemetry snapshot (MOCK example)
mp-micropool-server --mock-mode --bind 127.0.0.1 --port 0 \
  --fixture-dir tests/fixtures --fixture-height 16276122 \
  --telemetry-snapshot micropool-telemetry.json \
  --telemetry-snapshot-interval-ms 1000

# One human summary (banner + compact session block)
mp-micropool-console --snapshot micropool-telemetry.json --once --width 60

# One panel: H overview, S shares/workers, B blocks, N network/daemon,
# P persistence/storage, ? help. Block history defaults to the compact table.
mp-micropool-console --snapshot micropool-telemetry.json --panel B --width 80
mp-micropool-console --snapshot micropool-telemetry.json --panel B --detailed

# Explicit display preference file or disable persistence
mp-micropool-console --snapshot micropool-telemetry.json --preferences /path/prefs.json
mp-micropool-console --snapshot micropool-telemetry.json --no-preferences

# Machine-readable JSON (also the default when stdout is redirected)
mp-micropool-console --snapshot micropool-telemetry.json --output json

# Interactive scrolling monitor
mp-micropool-console --snapshot micropool-telemetry.json

# First-run configuration wizard (writes JSON config only; starts nothing)
mp-micropool-console setup --config micropool-config.json

# Run headless server from that config
mp-micropool-server --config micropool-config.json
```

The server accepts `--config PATH` (schema v1 JSON; strictly validated, unknown
keys rejected) and optional `--telemetry-snapshot PATH` /
`--telemetry-snapshot-interval-ms N` (100..3600000 ms, default 1000). Snapshots
are written atomically by the owner loop; a write failure warns once and never
stops the server. A final snapshot with `process_active:false` is written during
clean shutdown.

## Visual contract

The renderer follows the published TST Miner Mocha 2.x conventions:

- Catppuccin Mocha semantic palette (values colored by meaning: accepted green,
  rejected red, warnings yellow, jobs/network sapphire, storage teal, headings
  mauve, secondary labels overlay).
- Aligned label/value fields and rule headers; no wide `key=value` walls.
- 40/60/80/100+ width handling: all output respects `--width` / `COLUMNS` /
  terminal width; wide overview uses side-by-side sections, narrow panels wrap
  values.
- ASCII fallback (`--ascii always`, or non-UTF-8 locale/redirected output) has
  no ANSI bytes and no high bytes.
- `--color auto|always|never`, `NO_COLOR` and `TERM=dumb` are honored.
- Redirected monitor output emits schema-v1 JSON. Explicit `--once` and
  `--panel` always render their requested human panel.
- No full-screen TUI takeover: events and panels scroll through the terminal.
- Startup uses the approved TST text mark shared with TST Swap Miner (no
  triangle or star logo). Unicode widths 44+ show the mark beside the product
  name; narrow or ASCII modes use the plain product line.
- Display preferences (verbosity, compact/detailed, accepted-share and
  new-job notification toggles) are saved atomically when toggled and loaded
  on the next run. Compact display is the default; detailed display retains
  expanded per-block history rows and is available from `C` or `--detailed`.
- Block history defaults to a single-row-per-block table (height, state,
  live/archived confirmation count, hash, time) with ten recent entries per
  page. Interactive `]` advances and `[` returns to the previous page. The
  detailed view retains hash canonicality, full discovery timestamp,
  eligibility/attempts and explicit `live`/`archived` confirmation counts. Default path is
  `$TST_MICROPOOL_PREFERENCES`, else `$XDG_CONFIG_HOME/tst-swap-micropool/preferences.json`,
  else `~/.config/tst-swap-micropool/preferences.json`. CLI flags override
  persisted values; `--preferences PATH` selects another file and
  `--no-preferences` disables load/save.

## Monitor panels and keys

| Key | Meaning |
|---|---|
| `H` | Pool overview, status, uptime, telemetry freshness/stale warning, pool **server** process CPU and resident memory, worker capacity, estimated graph rate (**pool-verified share estimate**), activity counters |
| `S` | Pool-verified share statistics, server share processing latency (verify+settle+queue, bounded recent window; network RTT shown separately as N/A) and connected miners (session, login label, fixed difficulty, connected duration, last activity, per-worker accepted/rejected/stale, jobs, estimated average rate) |
| `B` | Block lifecycle totals plus paginated recent history: compact single-row table by default (ten recent entries, `L` live / `A` archived confirmation counts), expanded detailed rows after toggling `C`; conspicuously labeled MOCK/isolated |
| `N` | Daemon synchronization and connectivity (state, connected, synchronized, template freshness, tip authority, heights, nettype, RPC latency, reorgs) plus network difficulty/height/top block/template, estimated network graph rate (difficulty / 15 s protocol target) and estimated time to find a block from pool-verified rate and network difficulty, with explicit N/A handling |
| `P` | Persistence health (enabled, healthy, schema, recovery, integrity, persisted rows, separate SQLite database and WAL sizes, commit latency/errors, nonce epoch/high-water, queues, saturation, mining pause reason) |
| `A` | Toggle accepted-share event notifications (off by default) |
| `J` | Toggle new-job event notifications (off by default) |
| `V` | Cycle verbosity quiet / normal / verbose |
| `C` | Toggle compact / detailed display (compact default; detailed expands block history) |
| `[` / `]` | Previous / next block-history page (ten recent entries per page) |
| `Q` | Quit the monitor only; the pool keeps running |
| `?` | Help |

Rejected/stale shares, duplicate/mismatched submissions, block state changes,
daemon state/error changes and persistence health/pause changes remain visible
even with accepted/job notifications off. Keyboard mode is enabled only on an
interactive TTY and restored by RAII on exit, `Q` and SIGINT/SIGTERM.

## Telemetry model (schema v1)

`include/tst/micropool/telemetry.hpp` defines the shared read-only model used by
the server snapshot writer, monitor parser and tests:

- Top level: `schema_version:1`, `source:"pool"`, `process_active`, `status`,
  `mode`, `mock`, `live_isolated`, `mainnet`, `daemon_submission`, bind
  address/port, `template_source`, `uptime_ms`, `snapshot_interval_ms`, server
  `process` resource fields (optional CPU percent/user/system and resident
  bytes), worker `capacity` gauges, graph-rate source/basis and estimated
  average.
- MP-009R1 extends schema v1 additively (older parsers tolerate the optional
  fields): `process`, `capacity`, `snapshot_interval_ms`, pool
  `share_latency_{samples,last_ns,avg_ns,p95_ns,max_ns}`, worker
  `last_activity_age_ms`, and block `discovered_unix_ms`. Missing measurements
  are `null`, never invented zeros.
- `pool`: existing `ServerMetrics` counters (connections, logins, jobs,
  accepted/rejected/stale shares, duplicates/mismatches, verification limits,
  template transitions/reorgs, transport/protocol errors, queue saturation).
- `workers[]`: connected session id, login protocol label, fixed difficulty,
  connected duration, jobs, per-worker share outcomes and display-only accepted
  share-difficulty work sum / estimated average rate.
- `blocks`: `BlockLifecycleMetrics` cumulative/current counts plus bounded recent
  candidate snapshots (canonical hash, height, explicit state, confirmations,
  chain height, canonical/matured/eligibility flags, archived marker).
- `daemon`: parsed existing bridge telemetry (state, connectivity,
  synchronization, template freshness, tip authority, heights, nettype, errors,
  RPC latency, reorgs) or `null` for fixture-only mock sources.
- `persistence`: existing `PersistenceMetrics` health/storage fields.
- `network`: template network difficulty (exact decimal), height, template id,
  top block hash, nettype and template age.

Share counts are pool-verified. Estimated graph rate is derived only for display
as `sum(accepted share difficulty) / uptime`; it is not proof authority and is
not miner-reported telemetry. Share processing latency is measured on the pool
server owner loop from submit dispatch to completed handling over a bounded
256-sample ring; it excludes network round-trip latency (not measured by the
pool). Network graph-rate/time-to-block estimates are display-only derivations
from the exact template network difficulty, the protocol 15 s target and the
pool-verified graph rate; invalid or missing inputs show `N/A`. Candidate,
attempt, accepted, confirmed, matured, orphaned and unknown block states remain
separate fields and labels.

## Configuration wizard

`mp-micropool-console setup` asks for mode (mock/test, live-isolated
testnet/fakechain or explicit mainnet opt-in), loopback daemon/mock source,
persistence, log level and the optional local snapshot path, then validates
with the same `validate_server_config` rules as the server before writing
atomically with owner-only permissions. Mainnet mode additionally asks for the
public mainnet address, block-submission opt-in, listening bind address
(loopback default; private RFC1918 LAN requires confirmation) and persistent
listening port. The review screen redacts the public wallet address
(`<redacted>`), never asks for a private key or seed, and states that no server,
miner, listener, lease or daemon connection is started. Cancel or Ctrl+C before
the final confirmation writes nothing. See
[MAINNET-DEPLOYMENT.md](MAINNET-DEPLOYMENT.md).

## Tests and previews

- Unit/rendering/model/wizard tests: `mp-console` (`tests/unit/console_tests.cpp`)
  covers schema v1 round-trip including the MP-009R1 additive fields and
  MP-010A `mainnet`/mainnet-block labels and wizard config,
  40/60/80/100 width and ASCII/color assertions, approved text logo, stale
  telemetry warning, server latency/network RTT distinction, network estimates
  and unavailable handling, preference save/load, semantic labels,
  quiet-by-default notification toggles, wizard redaction, cancellation, atomic
  save and strict config loading/CLI parsing. MP-009R2 adds block-history
  table/pagination/detailed-toggle/archived-vs-live confirmation checks at
  narrow and wide widths.
- Short executable smoke: `mp-console-cli` (`tests/check_console_cli.py`) starts
  the mock server with snapshot output, connects one miner, checks snapshot and
  console summary/panel/JSON output, runs an interactive PTY monitor (`H`/`Q`)
  and verifies the pool continues, runs the CLI wizard, and verifies clean
  server shutdown plus the final stopped snapshot.
- Normal CI runs the complete existing suite plus these tests. No benchmark
  campaign, sanitizer matrix or endurance run is part of MP-009.
- Generated previews: [MP-009-CONSOLE-PREVIEWS.md](MP-009-CONSOLE-PREVIEWS.md)
  and `docs/previews/mp009/` (ANSI `.ansi` and ASCII/colorless `.txt` at
  40/60/80/100 columns, plus setup screens).

## Not in this slice

Embedded local web dashboard, minimal HTTP management API, GPU/power/energy
telemetry, packaging (MP-010), production deployment and endurance
qualification (MP-011) remain future work. MP-008 Observatory integration keeps
its existing loopback-only design boundary.
