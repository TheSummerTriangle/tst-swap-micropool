<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# Mocha console and setup wizard

The terminal side of TST Swap MicroPool: a lightweight, read-only console in the same Catppuccin Mocha style as TST Swap Miner, and a first-run setup wizard.
It shows pool, performance, shares, blocks, node and storage state, remembers your display preferences, and shows block history as a compact, paginated table with an expanded per-block view.
It reuses the server's existing telemetry. It does not change consensus, proof verification, share accounting, block submission or the headless service boundary.

Everyday use is in the [Quick start](QUICK-START.md#3-read-the-console); this page is the full reference.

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

- Catppuccin Mocha semantic palette shared with TST Swap Miner and documented
  in [TST-UI-001-MOCHA-DESIGN.md](TST-UI-001-MOCHA-DESIGN.md): successful
  outcomes and healthy states green; temporary conditions and caution yellow;
  failures red; performance rates and estimates blue; network metrics,
  efficiency and fan readings teal; power and energy peach; branding/event
  categories mauve; timestamps, labels, separators and metadata overlay.
- Aligned label/value fields and rule headers; no wide `key=value` walls.
- 40/60/80/100/120+ width handling: all output respects `--width` / `COLUMNS` /
  terminal width. The home screen and overview panel switch to an adaptive
  double-column layout at 80 columns and above, and collapse to a single column
  on narrow terminals; values wrap without exceeding the requested width.
- The home screen is one balanced four-group view with seven rows per upper
  column under ordinary operation: **Pool** (`Uptime`, `Workers`, `Endpoint`,
  `Node`, `Height`, `Difficulty`, `Persistence`) and **Performance**
  (`Effective rate`, `Rolling rate`, `Network rate`, `Time to find`,
  `Block reward`, `Est. gross/day`, `Block effort`). **Shares** (accepted,
  rejected, stale with percentage) and **Blocks** (confirmed, matured, orphaned;
  unknown only when non-zero) sit horizontally aligned beneath them; no extra
  padding rows remain beneath `Persistence`. Reward values are green,
  performance estimates blue and network metrics teal. `Block effort` colors
  current and average independently: below 100% green, 100% through 200%
  yellow, above 200% red, unknown neutral (`67% · avg 98%`). These colors
  describe statistical mining effort, not application faults, and do not alter
  effort calculations.
- `Height` uses the authoritative synchronization status: green when
  synchronized; yellow when reliably known to be at most 5 blocks behind; red
  when reliably known to be more than 5 blocks behind; neutral when reliable
  distance is unavailable. `target_height = 0` is green only when the
  authoritative `synchronized` flag is true and neutral otherwise; it is never
  treated as a behind distance. This is presentation only and never changes
  synchronization admission, chain authority or validation.
  The compact `N` panel balances three rows per column: **Node** (`Status`,
  `Height`, `RPC latency`) and **Network** (`Difficulty`, `Network rate`,
  `Time to find`). Status is green when synchronized, yellow for temporary
  degradation/unsynchronized/unknown lag, and red for failure or substantial
  synchronization lag; height follows the synchronization colors above.
  MP-011B status labels distinguish an offline/disconnected/unavailable daemon,
  `Missing peers` (online node with no outgoing or incoming connection,
  independently of target height) and `Synchronizing` (positive target not yet
  reached); legacy snapshots without the additive reason field retain the
  previous label.
  Detailed `N` shows `Peers` when connection counts or a reason are present.
  RPC latency is green when healthy (`<= 5 ms`), yellow when elevated
  (`> 5 ms` to `< 50 ms`) and red for severe delay (`>= 50 ms`). Difficulty and
  network rate are teal, estimated time to find is blue, and unavailable or
  supporting information is muted overlay (`N/A`). Significant `Work` staleness
  or withheld-tip warnings remain visible as an extra yellow row; detailed `N`
  retains reconnects, template/tip/nettype/error counters, reconciliation,
  eligibility and effort methodology.
  The header combines the operating mode (`MOCK`, `LIVE-ISOLATED` or `MAINNET`)
  and the current operational status. Geometry, widths and color roles are
  specified in [TST-UI-001-MOCHA-DESIGN.md](TST-UI-001-MOCHA-DESIGN.md).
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
  status, confirmations, time) with ten recent entries per page and one
  concise navigation footer. Archived rows show their archived confirmation
  progress with a muted `arch` marker (`a` at narrow widths) so it is never
  presented as current live confirmation. Interactive `]` advances and `[` returns to
  the previous page for the last selected worker or block table. The workers
  table shows eight sessions per page. Detailed mode retains hashes, canonicality, full discovery
  timestamps, eligibility/attempts, candidate/admission counters and explicit
  `live`/`archived` provenance. Overview and Blocks show the additive archived
  lifecycle total as a concise numeric `Archived` field in compact mode and
  retain the full nonzero state breakdown in detailed Blocks when the snapshot
  carries `blocks.archived_*` counts; legacy snapshots without those fields keep
  their existing layout. Fields are wrapped or clipped to their allocated
  column using visible text width, ignoring ANSI escape sequences. Overview
  and Blocks show a nonzero live
  retryable-reconciliation gauge as Mocha yellow `Reconciliation · N pending
  rechecks` and remove that line at zero; genuine operational failures remain
  red warnings. Overview, Summary and Blocks warn only on the live
  `current_eligibility_failures` gauge and hide the eligibility warning when it
  is zero. Normal deferred eligibility conditions render in Mocha yellow as
  `Eligibility  N pending`; only the genuine subset (integrity, fixture or
  configuration, same-parent difficulty inconsistency) is red
  (`Warning  N eligibility failures`). Detailed N retains cumulative
  eligibility failures (history, not red once the live gauge is present),
  `Eligibility pending` / `Eligibility errors`, failure reasons (yellow when
  every current failure is pending, red otherwise) and reconciliation
  diagnostics (pending rechecks, genuine failures and historical cumulative
  `Reconcile errors`). Legacy snapshots without the live gauge keep the
  cumulative red fallback; snapshots with the gauge but without the genuine
  subset treat every current failure as pending. Default path is
  `$TST_MICROPOOL_PREFERENCES`, else `$XDG_CONFIG_HOME/tst-swap-micropool/preferences.json`,
  else `~/.config/tst-swap-micropool/preferences.json`. CLI flags override
  persisted values; `--preferences PATH` selects another file and
  `--no-preferences` disables load/save.

## Monitor panels and keys

| Key | Meaning |
|---|---|
| `H` | Compact four-group overview: seven-row Pool and Performance columns over aligned Shares and Blocks, with mode and operational status in the header. Detailed mode adds server resources, template/telemetry detail, capacity, job counters and historical recovery information. |
| `S` | Simple share totals, acceptance and stale percentages, plus a compact worker table (worker, connected duration, estimated effective rate, accepted/rejected/stale). Compact mode includes server p95 and last processing latency. Detailed mode adds duplicate/mismatch/predecessor accounting, latency samples and verification counters. Network RTT is never shown because it is not measured. |
| `B` | Confirmed/matured/orphaned totals and a simple paginated history table (full height, status, live confirmations, time) with one navigation footer. Detailed mode adds hashes, candidate/submission counters and archival provenance. |
| `N` | Balanced compact columns: Node (status with unavailable/missing-peers/synchronizing distinction, synchronized-height color, RPC latency with healthy/elevated/severe thresholds, significant work/error warnings) and Network (difficulty, network rate, estimated time to find). Missing values remain explicit muted `N/A`. Detailed mode adds template, tip, nettype, reconnects, internal counters, reconciliation diagnostics (pending rechecks, genuine reconciliation failures, cumulative reconcile errors, eligibility failures and reasons), pending/genuine eligibility counts and rewards/effort methodology (reward source, gross-vs-matured estimate basis, current/average effort, completed rounds, effort basis and round scope). |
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
even with accepted/job notifications off. Scrolling events use Mocha's timestamp
in overlay, two spaces, an eight-character label column and semantic value
spans; BLOCK lifecycle lines use a compact five-letter `BLOCK` label and two-space
gutter so columns stay dense. Block lines align height, outcome, hash and age
across lifecycle events, cap the visible hash at 16 hex digits plus ellipsis
(shrinking only to fit narrow terminals), preserve exact millisecond ages below
one second (`176ms`, `109ms`), and reserve an aligned yellow retry column when
retries are present. Confirmed and matured outcomes include live confirmations
without duplicate "Confirmed" wording. Candidate lifecycle events include the
height, status, shortened hash, confirmations, candidate age since admission
when available, and retries when more than one submission attempt was recorded.
Confirmed and matured candidates have green check marks. Reconciliation reversals
retain their own outcome wording. Rewards and worker attribution are absent from
the candidate telemetry. Keyboard mode is enabled only on an interactive TTY and
restored by RAII on exit, `Q` and SIGINT/SIGTERM.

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
- Server-resource, share-latency and block-discovery fields included in schema v2 (and accepted as additive fields in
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
- `blocks`: `BlockLifecycleMetrics` cumulative/current counts, bounded recent
  candidate snapshots (canonical hash, height, explicit state, confirmations,
  chain height, canonical/matured/eligibility flags, archived marker), additive
  optional `current_eligibility_failures` live gauge and its optional
  `genuine_eligibility_failures` subset (both absent in older snapshots),
  additive optional archived lifecycle counts (`archived_total`,
  `archived_confirmed`, `archived_matured`, `archived_orphaned`,
  `archived_rejected`, `archived_not_sent`, `archived_abandoned_stale`; absent
  in older snapshots, explicit `0` preserved when present), and additive optional MP-UI-013 mining fields: `block_reward_atomic` (authoritative
  template `expected_reward` in 1e-12 XWP atomic units), `current_effort_ratio`
  and `average_effort_ratio` (1.0 = 100%; null when unknown/unavailable) and
  `completed_effort_rounds`. Missing values are `null`, never fabricated.
- `daemon`: parsed existing bridge telemetry (state, connectivity,
  synchronization, additive MP-011B `sync_reason`/`outgoing_connections`/
  `incoming_connections`, template freshness, tip authority, heights, nettype,
  errors, RPC latency, reorgs) or `null` for fixture-only mock sources.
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

Reward and effort display fields follow the same presentation-only rule.
`Block reward` is the current template's authoritative daemon/template
`expected_reward` divided by 1e12 atomic units per XWP; it is never hardcoded
and shows `N/A` when no authoritative reward is present (for example a fixture
publication). `expected_reward` is the coinbase output total, so it **includes
transaction fees** in the template, not only the base emission. `Est. gross/day`
(Mocha blue, like other model estimates) is an estimated gross reward derived
from the validated unrounded time-to-find/effective-work model
(`86400 / T_block * reward`) and is clearly distinct from actual matured
earnings. `Block effort` is current pool-round accepted work normalized by each
share's job network difficulty relative to expected work, combined with the
completed-round average. The current round is process-local since start or the
last pool block candidate; external network blocks/difficulty changes do not
reset it, worker reconnects do not affect it, and an admitted pool candidate
(including one later orphaned) completes a round. Effort history is not
reconstructed after restart: recovered prior state starts with unknown current
effort until a new pool block boundary and average `N/A` until a round completes
in the new process. Known limitation: a block-finding share that is answered
stale (for example during a mining pause or after job retirement) still
completes the round through candidate admission but its share work is not
credited, so that one share's difficulty is missing from that round's effort;
this is negligible against network difficulty and is never compensated.
Detailed methodology lives in the N panel and `PERFORMANCE.md`.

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

## How the console is tested, and previews

- Unit/rendering/model/wizard tests: `mp-console` (`tests/unit/console_tests.cpp`)
  covers schema v2/legacy-v1 round-trip including the server-resource, latency and discovery fields and
  the `mainnet` and mainnet-block labels and wizard config,
  40/60/80/100 width and ASCII/color assertions, approved text logo, stale
  telemetry warning, server latency/network RTT distinction, network estimates
  and unavailable handling, preference save/load, semantic labels,
  quiet-by-default notification toggles, wizard redaction, cancellation, atomic
  save and strict config loading/CLI parsing. Block-history tests cover
  table/pagination/detailed-toggle/archived-vs-live confirmation checks at
  narrow and wide widths.
- Short executable smoke: `mp-console-cli` (`tests/check_console_cli.py`) starts
  the mock server with snapshot output, connects one miner, checks snapshot and
  console summary/panel/JSON output, runs an interactive PTY monitor (`H`/`Q`)
  and verifies the pool continues, runs the CLI wizard, and verifies clean
  server shutdown plus the final stopped snapshot.
- Normal CI runs the complete existing suite plus these tests. No benchmark
  campaign, sanitizer matrix or endurance run is part of these checks.
- Generated previews: [Console previews](https://github.com/TheSummerTriangle/tst-swap-micropool/blob/main/docs/MP-009-CONSOLE-PREVIEWS.md)
  and `docs/previews/mp009/` (ANSI `.ansi` and ASCII/colorless `.txt` at
  40/60/80/100 columns, plus setup screens).

## Not included

An embedded local web dashboard, an HTTP management API and GPU, power or energy telemetry are not part of the console. The monitor never reads miner telemetry; Observatory integration keeps its loopback-only design boundary.
Production deployment and endurance qualification remain open: see [Release gates](RELEASE-GATES.md).
