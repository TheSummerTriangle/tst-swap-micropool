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
- The standalone optional monitor is read-only and consumes a local snapshot
  file written by the server. Quitting or disconnecting the standalone monitor
  **never stops the pool**. In the integrated `launch` session, quitting the
  console or closing its terminal stops the owned server gracefully.
- No new listener, HTTP API, management port, public exposure or cloud asset
  is added. The mining listener rules are unchanged (literal IPv4 loopback and
  ephemeral port 0; production ports remain rejected).
- The monitor does not consume miner telemetry, GPU sensors, power/energy or
  miner-reported graph rate. Graph rate is explicitly labeled as an
  **estimated effective graph rate** derived from pool-settled accepted shares,
  not measured solver throughput; miner-reported rate is shown as `N/A`.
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
# Integrated single-terminal session: owned server + native Mocha console
./tst-swap-micropool launch --config micropool-config.json

# Headless server with optional local read-only telemetry snapshot (MOCK example)
mp-micropool-server --mock-mode --bind 127.0.0.1 --port 0 \
  --fixture-dir tests/fixtures --fixture-height 16276122 \
  --telemetry-snapshot micropool-telemetry.json \
  --telemetry-snapshot-interval-ms 1000

# One human home screen (adaptive single/double column layout)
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

`tst-swap-micropool launch` is the canonical one-terminal experience. It starts
`mp-micropool-server` as an owned child, appends the server's raw stdout/stderr
to the diagnostic log (`server.log` beside the configuration by default), waits
for the telemetry snapshot, and then presents the native Mocha console in the
same terminal. Closing the terminal or quitting the integrated console sends a
graceful stop to the owned server. Startup failures are reported on the
terminal with a bounded tail of the diagnostic log. `server` and `monitor`
remain standalone commands; quitting the standalone monitor never stops the
pool.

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
- 40/60/80/100/120+ width handling: all output respects `--width` / `COLUMNS` /
  terminal width. The home screen and overview panel switch to an adaptive
  double-column layout at 80 columns and above, and collapse to a single column
  on narrow terminals; values wrap without exceeding the requested width.
- The home screen is one consolidated view with four clean groups: **Pool**
  (uptime, connected worker count, endpoint, node synchronization,
  persistence health), **Performance** (estimated effective pool graph rate,
  rolling estimate, estimated network graph rate, difficulty, estimated time to
  find, network height), **Shares** (accepted, rejected, stale with percentage)
  and **Blocks** (confirmed, matured, orphaned, unknown only when non-zero).
  The header combines the operating mode (`MOCK`, `LIVE-ISOLATED` or `MAINNET`)
  and the current operational status.
- Compact mode omits redundant or permanently unavailable data, engineering
  explanations, job-broadcast counters, worker capacity limits, routine
  telemetry age, historical recovery status and template implementation
  details. Detailed mode (`C` or `--detailed`) retains them, including worker names.
- Paused and currently active recovering states and their reasons are shown
  explicitly on the home screen and overview panel. Historical persistence
  outcomes such as `recovered_from_crash` are detailed-mode information and
  never replace the current Running/Stopped status with `RECOVERING`. Genuine
  failures remain visible in compact mode.
- ASCII fallback (`--ascii always`, or non-UTF-8 locale/redirected output) has
  no ANSI bytes and no high bytes.
- `--color auto|always|never`, `NO_COLOR` and `TERM=dumb` are honored.
- Redirected monitor output emits schema-v2 JSON. Explicit `--once` and
  `--panel` always render their requested human panel.
- No full-screen TUI takeover: events and panels scroll through the terminal.
- Startup uses the approved TST text mark shared with TST Swap Miner (no
  triangle or star logo). Unicode widths 44+ show the mark beside the product
  name; narrow or ASCII modes use the plain product line.
- Display preferences (verbosity, compact/detailed, accepted-share and
  new-job notification toggles) are saved atomically when toggled and loaded
  on the next run. Compact display is the default; detailed display retains
  expanded per-block history rows and is available from `C` or `--detailed`.
- Block history defaults to a simple single-row table (full block height,
  status, live confirmations, time) with ten recent entries per page and one
  concise navigation footer. Archived rows never present archived confirmation
  counts as current live counts. Interactive `]` advances and `[` returns to
  the previous page for the last selected worker or block table. The workers
  table shows eight sessions per page. Detailed mode retains hashes, canonicality, full discovery
  timestamps, eligibility/attempts, candidate/admission/reconciliation counters
  and explicit `live`/`archived` provenance. Detailed H/B reconciliation output
  separates historical `Reconcile errors` from the live `Unresolved errors`
  gauge; only a nonzero unresolved gauge raises a red warning, and legacy
  snapshots without the gauge keep the cumulative fallback. Default path is
  `$TST_MICROPOOL_PREFERENCES`, else `$XDG_CONFIG_HOME/tst-swap-micropool/preferences.json`,
  else `~/.config/tst-swap-micropool/preferences.json`. CLI flags override
  persisted values; `--preferences PATH` selects another file and
  `--no-preferences` disables load/save.

## Monitor panels and keys

| Key | Meaning |
|---|---|
| `H` | Compact four-group overview: Pool, Performance, Shares and Blocks, with mode and operational status in the header. Detailed mode adds server resources, template/telemetry detail, capacity, job counters and historical recovery information. |
| `S` | Simple share totals, acceptance and stale percentages, plus a compact worker table (worker, connected duration, estimated effective rate, accepted/rejected/stale). Compact mode includes server p95 and last processing latency. Detailed mode adds duplicate/mismatch/predecessor accounting, latency samples and verification counters. Network RTT is never shown because it is not measured. |
| `B` | Confirmed/matured/orphaned totals and a simple paginated history table (full height, status, live confirmations, time) with one navigation footer. Detailed mode adds hashes, candidate/submission/reconciliation counters and archival provenance. |
| `N` | Two compact sections: Node (connection/synchronization, RPC latency and significant errors) and Network (height, difficulty, estimated network graph rate, estimated time to find). Detailed mode adds template, tip, nettype, reconnects and internal counters. |
| `P` | Concise persistence health, stored/archived candidates and database size; genuine errors such as failed commits, corruption, saturation or mining pause remain prominent. Detailed mode adds schema, WAL, commit latency, nonce, queue and recovery metadata. |
| `A` | Toggle accepted-share event notifications (off by default) |
| `J` | Toggle new-job event notifications (off by default) |
| `V` | Cycle verbosity quiet / normal / verbose |
| `C` | Toggle compact / detailed display (compact default; detailed expands block history) |
| `[` / `]` | Previous / next page in the last selected worker or block table (eight workers or ten blocks per page) |
| `Q` | Quit console; the integrated launch stops the owned pool, while the standalone monitor leaves it running |
| `?` | Help |

Rejected/stale shares, duplicate/mismatched submissions, block state changes,
daemon state/error changes and persistence health/pause changes remain visible
even with accepted/job notifications off. Scrolling events use Mocha's timestamp,
eight-character label column and semantic value spans. Candidate lifecycle events
include the height, status, shortened hash, live confirmations when positive,
candidate age since admission when available, and retries when more than one
submission attempt was recorded. Confirmed and matured candidates have green
check marks. Reconciliation reversals retain their own outcome wording. Rewards
and worker attribution are absent from the candidate telemetry. Keyboard mode is enabled only on an
interactive TTY and restored by RAII on exit, `Q` and SIGINT/SIGTERM.

## Telemetry model (schema v2)

`include/tst/micropool/telemetry.hpp` defines the shared read-only model used by
the server snapshot writer, monitor parser and tests:

- Top level: `schema_version:2`, `source:"pool"`, `process_active`, `status`,
  `mode`, `mock`, `live_isolated`, `mainnet`, `daemon_submission`, bind
  address/port, `template_source`, `uptime_ms`, `snapshot_interval_ms`, server
  `process` resource fields (optional CPU percent/user/system and resident
  bytes), worker `capacity` gauges, and the graph-rate object.
- **MP-BETA-002R3 schema v2:** `graphrate` carries
  `estimated_average` (display-only estimated effective rate from uniquely
  settled accepted share difficulty over elapsed time, including pauses/idle),
  `credited_average` (compatibility alias equal to `estimated_average`),
  `rolling_average` over a bounded 60 s elapsed-time window,
  `rolling_window_ms`, `elapsed_ms`, `units:"graphs_per_second"`,
  `cycle_yield_denominator:32`, source and basis. Only registry-settled
  accepted work contributes; no verified-stale-work total or proof-identity
  cache is maintained. Pool telemetry retains nested `stale_reasons` counters
  (`expired`, `superseded_same_height`, `height_advanced`, `reorg`,
  `replay_saturated`, `session_closed`, `mining_paused`, `settlement_failed`,
  `mismatched`) and pause/resume fields (`mining_paused`,
  `mining_pause_reason`, `mining_pause_events`, `mining_resume_events`,
  `mining_paused_total_ms`, `current_pause_ms`, `resume_job_broadcasts`).
  Workers expose `connected_ms`, `accepted_work`,
  `credited_graphrate_average`, `estimated_graphrate_average` and the same
  nested stale-reason counters. Old schema-v2 snapshots containing additive
  `active_ms`/verified-stale fields remain parseable; `active_ms` is accepted
  only as an `elapsed_ms` fallback.
- **Legacy schema v1 compatibility:** schema-v1 snapshots are still accepted
  and converted: `graphrate.estimated_average` and worker rates were
  accepted-share-difficulty per legacy uptime in old units, and are multiplied
  by the 32-cycle yield and labeled with the legacy basis so they are not
  misinterpreted as already-physical g/s. A v1 snapshot re-serialized by the
  current monitor is emitted as schema v2.
- MP-009R1 fields included in schema v2 (and accepted as additive fields in
  legacy v1): `process`, `capacity`, `snapshot_interval_ms`, pool
  `share_latency_{samples,last_ns,avg_ns,p95_ns,max_ns}`, worker
  `last_activity_age_ms`, and block `discovered_unix_ms`. Missing measurements
  are `null`, never invented zeros.
- `pool`: existing `ServerMetrics` counters (connections, logins, jobs,
  accepted/rejected/stale shares, duplicates/mismatches, verification limits,
  template transitions/reorgs, transport/protocol errors, queue saturation).
- `workers[]`: connected session id, login protocol label, fixed difficulty,
  connected duration, jobs, per-worker share outcomes, settled accepted work,
  estimated effective average rate over the worker's elapsed connected time,
  plus stale-reason counters.
- `blocks`: `BlockLifecycleMetrics` cumulative/current counts plus bounded recent
  candidate snapshots (canonical hash, height, explicit state, confirmations,
  chain height, canonical/matured/eligibility flags, archived marker).
- `daemon`: parsed existing bridge telemetry (state, connectivity,
  synchronization, template freshness, tip authority, heights, nettype, errors,
  RPC latency, reorgs) or `null` for fixture-only mock sources.
- `persistence`: existing `PersistenceMetrics` health/storage fields.
- `network`: template network difficulty (exact decimal), height, template id,
  top block hash, nettype and template age.

Share counts are pool-verified. Cuckaroo29s expected 32-cycles per graph are
about 1/32 and a valid cycle meets difficulty `D` with probability about `1/D`,
so the estimated effective graph rate is
`32 * settled accepted share difficulty / elapsed time`, where elapsed time
includes pauses, idle periods and interruptions. Only uniquely settled accepted
work contributes (`accepted_work_total`/`accepted_work`); stale shares remain
visible in stale counts and stale-reason counters but never contribute to the
rate. The metric is an effective pool estimate, not measured solver throughput,
and is not proof authority or miner-reported telemetry. Rolling estimates use a
bounded 60 s window over elapsed monotonic time, not a single snapshot delta;
long pauses can expire prior observations, and the time-to-block estimate uses
the pause-inclusive effective rate so pauses are not optimistically ignored.
Share processing latency is measured on the pool server owner loop from submit
dispatch to completed handling over a bounded 256-sample ring; it excludes
network round-trip latency (not measured by the pool). Network
graph-rate/time-to-block estimates are display-only derivations from the exact
template network difficulty, the 32-cycle yield, the 15 s protocol target and
the estimated effective pool rate:
`G_net = 32 * D / 15` and `T_block = 32 * D / G_pool`; invalid or missing inputs
show `N/A`. Candidate, attempt, accepted, confirmed, matured, orphaned and
unknown block states remain separate fields and labels.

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
  covers schema v2/legacy-v1 round-trip including the MP-009R1 additive fields and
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
