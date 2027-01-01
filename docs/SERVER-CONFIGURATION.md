<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# Server configuration

Every option of `mp-micropool-server`, with its default and validation rule.
Most people never type these: the setup wizard writes the same settings to a JSON file
([Quick start](QUICK-START.md)), and `--config` reads it. Command-line options after `--config` override the file.

Unknown flags, missing values, invalid numbers and unsafe combinations fail before any listener is created.
Configuration errors print a message to stderr and exit with code **2**. `--help` prints usage and exits 0 without binding.

**Running a mainnet pool?** You need [Mainnet mode](#mainnet-mode), [Configuration file and telemetry snapshot](#configuration-file-and-telemetry-snapshot) and [Persistence options](#persistence-options).
The sections on mock and live-isolated modes are for testing and development.

## Required safety switches

| Flag | Default | Rule |
|---|---|---|
| `--mock-mode` | disabled | **Exactly one of `--mock-mode` / `--live-isolated` / `--mainnet` is required** and they are mutually exclusive. Without one, startup fails. |
| `--bind ADDRESS` | `127.0.0.1` | Mock/live-isolated: literal IPv4 loopback only (`127.0.0.0/8`). Mainnet: literal loopback by default, or a deliberate literal RFC1918 private LAN address with `--allow-private-lan`. Wildcard, public, IPv6 and hostnames are rejected. |
| `--port N` | `0` | Mock/live-isolated must use `0` (ephemeral test listener). Mainnet requires an explicit nonzero persistent listening port. |

The executable reports the actual bound port for test orchestration on stdout:

```json
{"event":"listening","address":"127.0.0.1","port":41235,"mode":"mock","daemon_submission":false}
```

Mock and live-isolated modes stay on loopback with an ephemeral port. Mainnet mode, below, is the only mode with a persistent port, a private-network bind, a real node address and block submission.
There is no TLS or authentication option: the mining protocol is plain TCP, so keep the listener on a network you control.

## Mock template fixture selection

| Flag | Default | Bounds/rule |
|---|---|---|
| `--fixture-dir PATH` | `tests/fixtures` | bounded nonempty path |
| `--fixture-height N` | `16276122` | positive retained fixture height; loads `swap-mainnet-<N>.txt` and `.block` |
| `--nonce-epoch N` | `0` | uint32 nonce8 epoch |
| `--nonce-first-sequence N` | `1` | uint32 first sequence (deterministic fixture matching/tests) |

The fixture is admitted through the same immutable template admission boundary as
any mock publication. Missing/invalid fixture files fail startup with exit code 2
and a fixture error message.

## Connection, framing and queue bounds

| Flag | Config field | Default | Valid range |
|---|---|---|---|
| `--max-connections N` | `max_connections` | `64` | `1..4096` |
| `--max-authenticated-sessions N` | `max_authenticated_sessions` | `32` | `1..4096` |
| `--max-frame-bytes N` | `max_frame_bytes` | `16384` | `1..16384` (legacy frame limit) |
| `--max-read-chunk-bytes N` | `max_read_chunk_bytes` | `4096` | `1..65536` |
| `--max-pending-frames N` | `max_pending_frames_per_connection` | `64` | `1..4096` |
| `--max-pending-output-bytes N` | `max_pending_output_bytes` | `65536` | `1..64 MiB` |
| `--max-global-output-bytes N` | `max_global_output_bytes` | `1048576` | `>= per-connection`, `<= 256 MiB` |
| `--max-requests-per-iteration N` | `max_requests_per_iteration` | `64` | `1..4096` |
| `--max-requests-per-connection N` | `max_requests_per_connection_per_iteration` | `4` | `1..max_requests_per_iteration` |
| `--max-template-events N` | `max_template_events_per_iteration` | `8` | `1..256` |

## Timeouts and local expiry

| Flag | Config field | Default | Rule |
|---|---|---|---|
| `--auth-timeout-ms N` | `auth_timeout_ms` | `5000` | positive; monotonic; unauthenticated connections closed |
| `--idle-timeout-ms N` | `idle_timeout_ms` | `600000` | positive; monotonic; authenticated idle connections closed. Was `30000` in earlier builds, which dropped working miners that were silent between shares (the legacy protocol has no keepalive) |
| `--job-ttl-ms N` | `job_ttl_ms` | `120000` | `0` disables; monotonic job expiry retires jobs fail-closed |
| `--template-ttl-ms N` | `template_ttl_ms` | `0` | `0` disables; monotonic current-template expiry retires active jobs |
| `--protocol-error-limit N` | `protocol_error_limit` | `16` | `1..4096`; connection closed after excess protocol errors |

All local timeout/expiry decisions use `std::chrono::steady_clock`; wall-clock
values never drive local expiry.

## Registry, replay and template retention

| Flag | Config field | Default | Rule |
|---|---|---|---|
| `--max-replay-entries N` | `max_replay_entries_per_job` | `4096` | `1..1000000`; saturation retires/reissues job |
| `--max-history N` | `max_history` | `256` | `1..1000000`; bounded retired job history |
| `--max-retained-templates N` | `max_retained_templates` | `4` | `1..1024`; bounded template snapshot retention |
| `--candidate-sink-capacity N` | `max_candidate_sink_capacity` | `64` | `1..1000000`; mock sink capacity |

## Verification admission bounds

| Flag | Config field | Default | Rule |
|---|---|---|---|
| `--verification-window-ms N` | `verification_window_ms` | `1000` | `1..3600000` monotonic window |
| `--max-verifications-per-connection N` | `max_verifications_per_connection_per_window` | `16` | positive bounded; includes stale/duplicate paths admitted |
| `--max-verifications-global N` | `max_verifications_global_per_window` | `64` | positive bounded |
| `--max-verifications-per-iteration N` | `max_verifications_per_iteration` | `1` | `1..max_requests_per_iteration`; excess submit frames are deferred/backpressured, not rejected |
| `--max-limited-replies-per-connection N` | `max_limited_replies_per_connection_per_window` | `8` | `1..1000000`; burst allowance of `-32507` replies per connection per verification window before socket reads pause |
| `--max-outstanding-receipts N` | `max_outstanding_receipts` | `4` | `1..4096`; synchronous receipt scope bound |

Window exhaustion produces explicit `-32507 "verification limited"` without
consuming a replay reservation. Per-iteration exhaustion defers queued submit
frames to later owner-loop iterations.

A connection that receives more than the configured burst allowance of
`verification limited` replies in one verification window is backpressured:
the owner stops reading and dispatching new frames for that connection until
the limiting per-connection and global windows roll. Already-read frames stay
queued in request order and resume then; the connection is not disconnected and
`verification limited` does not count toward `protocol_error_limit`. Job pushes,
other connections, verification windows and auth/idle/job/template deadlines
remain active while reads are paused. A legitimate miner burst within the
allowance (by default the per-connection verification window plus the limited
reply allowance) is answered normally; excess shares wait for the next window
instead of being dropped or closing the session.

## Diagnostic/test-only identity start counters

| Flag | Config field | Default | Note |
|---|---|---|---|
| `--initial-session-counter N` | `initial_session_counter` | `0` | diagnostic/exhaustion testing; not restart recovery |
| `--initial-generation-counter N` | `initial_generation_counter` | `0` | same |
| `--initial-wire-counter N` | `initial_wire_counter` | `0` | same |

These preserve normal monotonic behavior at defaults and exist to qualify
fail-closed exhaustion paths. Persistent, restart-safe epochs are handled by [persistence](#persistence-options).

## Logging verbosity

| Flag | Default | Values |
|---|---|---|
| `--log-level LEVEL` | `warn` | `off`, `error`, `warn`, `info`, `debug` |

Runtime logs are bounded structured JSON lines on stderr; no routine per-frame
logging occurs at default verbosity. A final `"event":"metrics"` JSON line is
written to stderr on shutdown. Logs never include raw passwords, wallet secrets
or full proof/submission payloads.

## Example isolated run

```sh
cmake -S . -B build-mp003-debug -DCMAKE_BUILD_TYPE=Debug -DBUILD_TESTING=ON
cmake --build build-mp003-debug --parallel 4
./build-mp003-debug/mp-micropool-server --mock-mode \
  --bind 127.0.0.1 --port 0 \
  --fixture-dir tests/fixtures --fixture-height 16276122 \
  --nonce-first-sequence 176515 --log-level info
```

Use SIGINT or SIGTERM to request cooperative shutdown. Startup, timeouts,
listener restrictions, shutdown metrics and invalid-configuration cases are
covered by `tests/check_server_cli.py` and `mp-server-core-tests`.


## Mock node bridge options

These options add an optional mock Swap RPC template source to the same headless
executable. It is **isolated mock infrastructure only**: the endpoint must be a
literal IPv4 loopback address and a nonzero ephemeral mock port, `--mock-mode`
is still mandatory, the listener is still loopback ephemeral port 0, and no
`submitblock`, credentials, TLS, LAN or live-daemon mode exists. A synthetic
`--mock-rpc-wallet-address` label is sent only to the loopback mock service and
is never logged by bridge/server telemetry; a real public receiving address is
never committed.

| Flag | Config field | Default | Rule |
|---|---|---|---|
| `--mock-rpc-port N` | `mock_rpc_port` | `0` (disabled; fixture source) | Nonzero enables the mock RPC source; loopback literal only; production/default service ports `14650`, `14651`, `19950`, `29950`, `39950` rejected |
| `--mock-rpc-host ADDRESS` | `mock_rpc_host` | `127.0.0.1` | Literal IPv4 loopback only (`127.0.0.0/8`) |
| `--mock-rpc-wallet-address LABEL` | `mock_rpc_wallet_address` | empty | Required when mock RPC port is nonzero; bounded printable mock label |
| `--tip-poll-interval-ms N` | `tip_poll_interval_ms` | `500` | Positive monotonic polling interval |
| `--template-poll-interval-ms N` | `template_poll_interval_ms` | `500` | Positive monotonic template polling interval |
| `--rpc-timeout-ms N` | `rpc_timeout_ms` | `1000` | Positive monotonic request deadline (bounded max 300000) |
| `--rpc-connect-timeout-ms N` | `rpc_connect_timeout_ms` | `500` | Positive connect deadline (bounded max 300000) |
| `--status-stale-ms N` | `status_stale_ms` | `2000` | Positive status staleness window |
| `--template-freshness-ms N` | `template_freshness_ms` | `5000` | Positive authoritative template freshness window |
| `--outage-invalidate-ms N` | `outage_invalidate_ms` | `3000` | Positive sustained-outage invalidation threshold |
| `--template-timestamp-tolerance-ms N` | `template_timestamp_tolerance_ms` | `15000` | A polled template that differs from the *published* one only by a header timestamp at most N ms (whole seconds) later is a refresh of the published work, not a new job. `0` republishes on every timestamp change; maximum `120000`. See `TEMPLATE-LIFECYCLE.md` |
| `--timestamp-refresh-grace-ms N` | `timestamp_refresh_grace_ms` | `30000` | Bounded monotonic grace after a timestamp-only template refresh during which the session's immediately preceding job stays share-creditable (`reserved_timestamp_predecessor`). One predecessor per session; original job TTL caps the deadline; cleared on expiry, further refresh, successor retirement/reorg/template/authority change, session close or replay saturation. `0` disables predecessor credit; maximum `600000`. Candidate stays `same_parent_superseded` with canonical-chain check |
| `--retry-initial-ms N` | `retry_initial_ms` | `100` | Positive initial retry backoff |
| `--retry-max-ms N` | `retry_max_ms` | `2000` | `>= retry-initial-ms`, bounded max 3600000 |
| `--max-rpc-response-bytes N` | `max_rpc_response_bytes` | `4194304` | 1 KiB..16 MiB bounded response body |
| `--max-json-arena-bytes N` | `max_json_arena_bytes` | `8388608` | `>= max-rpc-response-bytes`, <=64 MiB fixed JSON pool bound |
| `--max-http-header-bytes N` | `max_http_header_bytes` | `16384` | 256 B..1 MiB |
| `--max-http-header-lines N` | `max_http_header_lines` | `128` | 1..4096 |
| `--max-http-header-line-bytes N` | `max_http_header_line_bytes` | `8192` | 64 B..header-bytes |
| `--max-pending-bridge-events N` | `max_pending_bridge_events` | `32` | 1..1024 bounded owner handoff queue |
| `--max-pending-template-bytes N` | `max_pending_template_bytes` | `8388608` | 1..256 MiB bridge pending template budget |
| `--max-aggregate-template-bytes N` | `max_aggregate_template_bytes` | `33554432` | Server aggregate unique retained immutable template snapshot byte budget (1 B..1 GiB); see `DAEMON-BRIDGE.md` for its scope (retained snapshots only; bridge and worker transients are separately bounded and reported) |

The bridge uses bounded strings/int arithmetic, strict HTTP/JSON parsing as
documented in `RPC-CONTRACT.md`/`DAEMON-BRIDGE.md`, and exactly one bounded
in-flight RPC at a time. The executable reports `"template_source":"mock_rpc_bridge"`
in its listening line when enabled, always with `"daemon_submission":false`, and
prints machine-readable `"event":"bridge_telemetry"` on shutdown alongside
metrics. No additional runtime or library is required.

No further flags exist for tip authority. The existing freshness
values define the independent authoritative tip-authority lease
(`status_stale_ms`), template/work freshness (`template_freshness_ms`) and
outage invalidation (`outage_invalidate_ms`); absolute tip-authority and hard
work deadlines are carried in authoritative bridge events and enforced by the
owner loop. `--max-aggregate-template-bytes` is explicitly scoped to retained
immutable snapshots; RPC response (`--max-rpc-response-bytes`), JSON arena
(`--max-json-arena-bytes`), pending bridge events
(`--max-pending-bridge-events`/`--max-pending-template-bytes`) and the capacity-4
worker result queue are separate bounded resource classes. Strict combined peak
process memory enforcement is OPEN for production.

No flags are needed for lease binding either. Every bridge work deadline
is paired with an exact immutable template lease identity (`template_id` plus
the snapshot content digest); status-only events update only the matching
admitted current template while its work is unexpired. Rejected/superseded/
mismatched template evidence preserves the original valid deadline (and is
observable via `work_lease_identity_mismatches`/`work_lease_ignored`) instead of
renewing or resurrecting work.


## Mock submission options

All of these submission options are isolated mock-only and validated with the
existing `--mock-mode`/loopback/ephemeral listener restrictions:

- `--mock-submit-blocks` requires `--mock-rpc-port` (literal loopback,
  non-production port) and `--mock-submission-expected-block-hash <64 lowercase
  hex>`; a flag alone cannot enable real submission. The expected hash must
  match the candidate canonical block identity; the mock daemon independently
  validates expected fixture bytes.
- `--mock-submission-expected-block-hash HEX` rejected unless
  `--mock-submit-blocks` is set.
- `--reconciliation-interval-ms N` (default 100), `--eligibility-retry-ms N`
  (reconciliation uses a shared prerequisite retry gate with
  `archived_reconcile_interval_ms`; see `docs/CHAIN-RECONCILIATION.md`)
  (default 100), `--submission-owner-deadline-ms N` (default 1500; must be >=
  `--rpc-timeout-ms` and <= 600000).
- Bounds: `--max-block-candidates N` (default 64),
  `--max-pending-submissions N` (4), `--max-unknown-outcomes N` (16),
  `--max-reconciliation-work N` (64), `--max-dedup-identities N` (256),
  `--max-candidate-serialized-block-bytes N` (8 MiB),
  `--max-evidence-records N` (32 per candidate),
  `--max-submission-request-body-bytes N` (4 MiB),
  `--max-submission-response-bytes N` (1 MiB).
- `daemon_submission` listening report is `false` unless validated mock fixture
  submission is enabled, in which case it is `"mock_fixture_only"`; block
  lifecycle metrics are always labeled mock. No live daemon, mainnet or
  production listener option exists.

## Mock isolation and saturation options

`--mock-submission-expected-block-hash` must select one of the independently
pinned approved historical fixture canonical block hashes (16276122/16276123/
16276124); arbitrary hashes are rejected. Write-capable mock submission uses
the dedicated mock-exclusive `/mock_submitblock` route, never `/json_rpc`, and
requires the matching pinned fixture identity/exact serialized bytes plus an
opaque controller permit. `--max-saturation-evidence N` (default 32, 1..1024)
bounds explicit evidence for verified candidates that could not be retained;
storage saturation latches and pauses mining consistently across job issuance/
reuse/template broadcasts/pending pushes/share credit with no automatic
in-process unpause. Read-only RPC remains on `/json_rpc`.


## Persistence options

Optional durable SQLite persistence for candidate ledger, submission
intentions, reconciliation evidence, nonce epochs and crash recovery. All options
are disabled by default (`--persistence-enabled` required):

| Flag | Config field | Default | Rule |
|---|---|---|---|
| `--persistence-enabled` | `persistence_enabled` | `false` | Enables SQLite persistence; requires all other persistence options to be valid |
| `--persistence-database-path PATH` | `persistence_database_path` | `micropool.db` | Database file path; parent directory must be writable |
| `--persistence-create-new` | `persistence_database_mode=create_new` | `open_or_create` | Require creating a brand-new database; reject existing path |
| `--persistence-open-existing` | `persistence_database_mode=open_existing` | `open_or_create` | Require reopening an initialized database; reject missing/uninitialized |
| `--persistence-open-or-create` | `persistence_database_mode=open_or_create` | default | Explicit open-or-create/reopen mode |
| `--persistence-wal-mode` | `persistence_wal_mode` | `true` (mandatory) | Not a toggle: accepted for explicitness only. Persistence always uses WAL, verified by read-back; there is no flag that disables it (AUD-P3-01) |
| `--persistence-synchronous-full` | `persistence_synchronous_full` | `true` (mandatory) | Not a toggle: persistence always uses `synchronous=FULL`, verified by read-back; startup validation refuses any configuration without it |
| `--persistence-wal-autocheckpoint-pages N` | `persistence_wal_autocheckpoint_pages` | `1000` | WAL auto-checkpoint threshold (pages) |
| `--persistence-max-pending-commands N` | `persistence_max_pending_commands` | `256` | Worker command queue capacity (1..10000) |
| `--persistence-max-pending-completions N` | `persistence_max_pending_completions` | `256` | Worker completion queue capacity (1..10000) |
| `--persistence-max-candidates N` | `persistence_max_candidates` | `10000` | Maximum **active** (unarchived) candidates (1..100000) |
| `--persistence-max-templates N` | `persistence_max_templates` | `10000` | Maximum content-addressed templates (1..100000) |
| `--persistence-max-submission-attempts-per-candidate N` | `persistence_max_submission_attempts_per_candidate` | `32` | Per-candidate attempt history (1..1000) |
| `--persistence-max-chain-evidence-per-candidate N` | `persistence_max_chain_evidence_per_candidate` | `64` | Per-candidate reconciliation evidence (1..1000) |
| `--persistence-max-total-submission-attempts N` | `persistence_max_total_submission_attempts` | `100000` | Active submission intention/attempt cap (1..1000000) |
| `--persistence-max-total-chain-evidence N` | `persistence_max_total_chain_evidence` | `200000` | Active chain evidence cap (1..1000000) |
| `--persistence-max-archived-candidates N` | `persistence_max_archived_candidates` | `4096` | Retired rows retained; oldest **unprotected** retired rows pruned inside the archive transaction (1..1000000). Archived canonical confirmed-immature rows are protected and never pruned; protected capacity exhaustion fails closed with an explicit diagnostic |
| `--persistence-max-candidate-tombstones N` | `persistence_max_candidate_tombstones` | `1000000` | Retired canonical identities for durable dedup (1..100000000); separate fail-closed capacity |
| `--persistence-integrity-check-on-open` | `persistence_integrity_check_on_open` | `true` | Run `PRAGMA integrity_check` on startup |
| `--persistence-busy-timeout-ms N` | `persistence_busy_timeout_ms` | `5000` | SQLite busy timeout (ms) |
| `--persistence-max-page-count N` | `persistence_max_page_count` | `0` | 0=SQLite default; positive bounds database pages (SQLITE_FULL) |

Storage saturation behavior:
- Each durable bound is enforced inside its write transaction (N commits, N+1 is refused and rolled back with `rejected_storage_bound`). Mining pauses dynamically while fewer than `persistence_admission_reserve` candidate/template/attempt slots (or `reserve*8` evidence rows) remain, so a found block can always be admitted, attempted and reconciled; it resumes when retention frees room. Submission of already-admitted candidates is not paused
- Existing admitted candidates, dedup identities, and evidence are preserved
- No silent eviction of unresolved candidates
- Read-only reconciliation continues where possible
- Critical persistence failure (disk full, corruption, permission denied) → explicit unhealthy state, unsafe permits revoked

Recovery:
- Explicit creation vs interrupted initialization vs valid existing database vs
  missing/corrupt committed allocation state; missing/corrupt nonce/safety/schema
  state fails closed with diagnostics; schema+initial epoch 0 atomic.
- On valid restart `RecoveryStatus::recovered_from_crash`; nonce epoch
  incremented (previous abandoned); all persisted rows independently validated
  (immutable template/block/proof/canonical hash/target/coinbase/lifecycle/
  relation) before controller restoration; no fabricated receipts/observations.
- Recovered candidates retain immutable templates/dedup identities; previously
  attempted/unresolved candidates never auto-retransmitted; recovered
  unattempted admitted candidates are preserved but not auto-resubmitted;
  recovered controller keeps actual transport lifetime and fresh controller
  lifetime, issues reconciliation queries and accepts fresh new candidates.
- Durable saturation latch restored/reconstructed and mining pause preserved. The latch is an operator alarm only; the pause follows current capacity.
- Empty v1 migrates explicitly; v1 with data fails closed; newer schema rejected.

Limitations:
- Local database alone cannot guarantee globally unique nonce epochs after arbitrary storage rollback/clone/deletion (see `docs/NONCE-EPOCHS.md`)
- Physical power-loss qualification NOT RUN (process-crash only)
- Live daemon/mainnet, production listeners, Windows, multi-tx fixtures remain OPEN/NOT RUN

## Persistence validation and migration options

| Flag | Config field | Default | Rule |
|---|---|---|---|
| `--nonce-epoch N` | `nonce_epoch` (optional) | unset | Persistent: epoch **floor** `<= 2147483647`, incorporated transactionally (`max(floor, previous+1)`; default floor 1). Volatile: explicit epoch; unset = random epoch in `[2^31, 2^32-1)` per start |
| `--nonce-first-sequence N` | `nonce_first_sequence` | `1` | `>= 1`; first sequence of the newly reserved epoch |
| `--volatile-mock-submission` | `volatile_mock_submission` | `false` | Required for `--mock-submit-blocks` without persistence (no restart-safe nonce or at-most-once guarantee); contradicts `--persistence-enabled` |
| `--candidate-admission-reserve N` | `candidate_admission_reserve` | `2` | Hot-ledger headroom: mining pauses at `N_hot - reserve` so a found block can always be admitted; `< max-block-candidates` |
| `--archive-hold-ms N` | `archive_hold_ms` | `60000` | Normal hold before a terminal candidate (matured/orphaned/rejected/not_sent) or a canonical confirmed-immature candidate (`confirmed_immature`) is archived; eligible candidates are archived earlier through the same durable transaction when the hot ledger reaches its soft limit. Confirmed-immature rows remain protected reconciliation records until maturity or reorganization |
| `--stale-candidate-depth N` | `stale_candidate_depth` | `16` | A never-attempted candidate is archived as `abandoned_stale` once `tip - height > N` |
| `--max-archived-summaries N` | `max_archived_summaries` | `64` | In-memory unprotected archived summaries kept for reconciliation (`<= 4096`); durable history is separate. Protected confirmed-immature summaries are retained in addition to this budget, so they never displace matured/organized summaries; unprotected slots are filled newest-first |
| `--archived-reconcile-interval-ms N` | `archived_reconcile_interval_ms` | `5000` | Archived re-reconciliation interval (10..3600000) |
| `--archived-reconcile-window-blocks N` | `archived_reconcile_window_blocks` | `720` | Depth window of archived re-reconciliation (1..100000) |
| `--persistence-critical-reserve N` | `persistence_critical_reserve` | `16` | Queue slots reserved for critical writes; `>= 4` and below both queue bounds |
| `--persistence-admission-reserve N` | `persistence_admission_reserve` | `2` | `>= 1`; durable headroom (candidates, templates, attempts, `N*8` evidence rows) kept before mining pauses |
| `--persistence-acknowledge-saturation` | `persistence_acknowledge_saturation` | `false` | Operator acknowledgement: clears the durable storage-saturation **alarm** at open (it no longer pauses mining by itself). Never deletes data or touches nonce state |
| `--persistence-acknowledge-legacy-migration` | `persistence_legacy_migration_acknowledged` | `false` | Acknowledge a legacy v1/v2/v3 database has no trustworthy nonce provenance. Requires the floor below; refused alone |
| `--persistence-legacy-migration-nonce-floor E` | `persistence_legacy_migration_nonce_floor` | unset | Floor strictly above every epoch the legacy database ever used (`<= 2147483647`). Requires the acknowledgement; refused alone |

Startup validation (fails with exit code 2 and an actionable
message, before any database write):

- persistence requires WAL and `synchronous=FULL` (not configurable off);
- `persistence_max_chain_evidence_per_candidate >= 8` (confirm/mature
  evidence plus reorganization headroom);
- candidate, template and total-attempt bounds must exceed
  `persistence_admission_reserve`, and `persistence_max_total_chain_evidence`
  must exceed `persistence_admission_reserve * 8`: a configuration whose soft
  limits are reached on an empty database could never issue work;
- mock submission without persistence, and a `--nonce-epoch` that bypasses the durable reservation, are not accepted.

The mining pause is dynamic (see `PERSISTENCE.md`): reasons
`persistence_failed`, `hot_ledger_capacity`, `serialized_block_capacity`,
`unknown_outcome_capacity`, `reconciliation_work_capacity` and the durable
soft-limit reasons (`durable_candidate_capacity_reserve`,
`durable_template_capacity_reserve`, `durable_attempt_capacity_reserve`,
`durable_evidence_capacity_reserve`, `database_page_capacity_reserve`) or
persistence backpressure. It clears (`mining_resumed`) when the condition
clears, except after a persistence failure, which stays latched for the
lifetime of the process. Already-resolved terminal candidates are archived
through the durable retention transaction when the hot ledger reaches its soft
limit, but pending archival is not treated as reclaimed capacity: mining pauses
at the soft limit to preserve admission headroom until the durable archive
commit actually frees a hot slot. On resumption the server immediately issues
and broadcasts the current validated template job to subscribed workers rather
than waiting for another template publication; the resume log includes
`previous_reason`, `paused_ms` and `job_broadcasts`. Retention scheduling under
persistence backpressure uses a bounded retry instead of an immediate owner
loop. Archive-capacity refusals use bounded exponential backoff (one probe per
backoff window while saturated) and reset when archived contents change; chain
advancement that matures protected rows clears saturation without raising
`--persistence-max-archived-candidates`. Archive-capacity refusal is the only
write-failure path that latches the durable saturation alarm; evidence-bound
refusals are counted and logged without latching. Archived evidence transitions
apply to in-memory state only after the durable write commits, and rejected
observations retry cleanly on the next scheduled archived reconciliation.

## Migration and retired-capacity validation

- A schema v1/v2 database, or a schema v3 database without the provenance
  marker, is refused with `unsafe_migration_refused` before any epoch is
  reserved or mining work is issued. See `NONCE-EPOCHS.md`. A recognized schema v4
  database migrates transactionally to v5, and a v5 database migrates to v6
  (`chain_evidence.replacement_hash`), without changing provenance or floor.
  The v5 -> v6 upgrade is one-way; older binaries reject v6 as
  `unsupported_schema_version`. A rollback restore is not lossless: read the
  upgraded database's current epoch and start the older binary with
  `--nonce-epoch` above it; post-upgrade lifecycle and deduplication state in
  the backup-restored ledger is lost (see `MAINNET-DEPLOYMENT.md#roll-back`).
- A supported upgrade requires both `--persistence-acknowledge-legacy-migration`
  and `--persistence-legacy-migration-nonce-floor E`; either alone is a
  configuration error. The floor must be strictly greater than every epoch the
  database ever used (if it last used `--nonce-epoch 3`, use `E=4`).
- Active candidate/intention/attempt/evidence capacity no longer counts
  archived rows. `--persistence-max-archived-candidates` bounds retired rows
  (oldest unprotected rows pruned transactionally); archived canonical
  confirmed-immature rows are protected and excluded from the prune victim
  query until they mature or reorganize out. When protected capacity is
  exhausted (no unprotected victim remains and the archive bound is reached),
  archival fails closed with `rejected_storage_bound` and an explicit
  diagnostic naming the protected confirmed-immature capacity and the
  `--persistence-max-archived-candidates` remedy; the rolled-back row remains
  hot, protected rows are never pruned and tombstones are never silently
  dropped. `--persistence-max-candidate-tombstones` bounds the compact
  canonical identities that preserve duplicate protection; when tombstone
  capacity is reached, archival likewise fails closed with an explicit
  diagnostic. Raise the bound, never delete tombstones or nonce state.
- Before migration, set `--persistence-max-archived-candidates` at least as
  high as the existing archived row count, and ensure the tombstone bound
  can hold all migrated identities. For example, 9,998 archived rows require
  an archive limit of at least 9,998. Recovery does not prune on open:
  an insufficient limit returns `storage_bound_exceeded` and rolls back
  migration before nonce reservation. Reopen with the raised bound and the
  required legacy acknowledgement and nonce floor. An existing v4 database
  likewise refuses a lower limit below its retained count. Never delete
  durable history or reset nonce state to work around the refusal.


## Live-isolated mode

`--live-isolated` (developers; read-only unless submission is enabled below) replaces `--mock-mode` and selects the node bridge pointed
at an operator-run **isolated** Swap daemon (testnet or regtest/fakechain) on
loopback. It does **not** relax the miner-facing listener (loopback literal,
ephemeral port 0) and provides **no** block submission of its own. Details are in
`LIVE-ISOLATED.md`.

| Flag | Default | Rule |
|---|---|---|
| `--live-isolated` | off | Mutually exclusive with `--mock-mode` |
| `--daemon-rpc-port N` | none (required) | Nonzero; the default service ports `14650`, `14651`, `19950`, `29950`, `39950` are rejected, so the daemon needs a non-default `--rpc-bind-port` |
| `--daemon-rpc-host ADDRESS` | `127.0.0.1` | Literal IPv4 loopback only |
| `--daemon-wallet-address ADDR` | none (required) | Public address for `getblocktemplate`; bounded; never logged. Use a throwaway address; never a production wallet |
| `--daemon-expected-nettype testnet\|fakechain` | none (required) | `mainnet`, `stagenet` and any other value are rejected. `get_info` must report exactly this network with consistent `mainnet`/`testnet`/`stagenet` flags, on every poll |
| `--daemon-single-node` | off | Tolerate `offline`/`target_height 0` from a peerless single daemon (e.g. `--regtest --offline`). Requires the nettype declaration; the daemon's own `getblocktemplate` readiness stays authoritative |

Rejected combinations (exit 2, before any listener exists): `--live-isolated`
with `--mock-mode`, any `--mock-rpc-*` option or `--mock-submit-blocks`;
`--daemon-*` options without `--live-isolated`; non-loopback daemon hosts.
All polling, freshness, retry and size flags in the mock node bridge table above apply
unchanged. The listening line reports
`"mode":"live_isolated","template_source":"live_isolated_bridge","daemon_submission":false`,
and shutdown telemetry lines are labelled `live_isolated_*`.

A daemon started with `--rpc-login` answers HTTP 401 (digest authentication,
unsupported); the bridge reports this in `last_error`. Run the isolated daemon
without a login, bound to loopback.

## Live-isolated block submission

Default `--live-isolated` remains read-only. Adding `--live-submit-blocks`
explicitly enables controlled `submitblock` against the isolated daemon:

| Flag | Rule |
|---|---|
| `--live-submit-blocks` | Requires `--live-isolated`; rejected in mock mode or without live-isolated |
| expected network | `--daemon-expected-nettype` must be `testnet` or `fakechain`; mainnet/stagenet rejected |
| endpoint | literal loopback `--daemon-rpc-host` and nonzero non-default `--daemon-rpc-port` only |
| durable receipts | requires `--persistence-enabled`; live submission has no volatile mode |
| transport | official `/json_rpc` only; fresh preflight `get_info` verifies nettype, parent/height and difficulty before the write |
| default/mock | `--mock-submit-blocks` remains rejected in live mode; mock submission unchanged and fixture-pinned |


## Mainnet mode

`--mainnet` is an explicit opt-in mode for personal self-hosted solo mainnet
mining, mutually exclusive with `--mock-mode` and `--live-isolated`. It never
turns the pool into a public pool. Mock and isolated testing rules above are
unchanged and mainnet is the only mode that accepts a persistent listening
port or private LAN bind.

| Flag | Config field | Default | Rule |
|---|---|---|---|
| `--mainnet` | `mode="mainnet"` | off | Explicit opt-in; mutually exclusive with `--mock-mode`/`--live-isolated`. |
| `--daemon-expected-nettype mainnet` | `daemon_expected_nettype="mainnet"` | none | Required with `--mainnet`; every `get_info` must report nettype `mainnet` with consistent `mainnet=true`, `testnet=false`, `stagenet=false` flags, and must be synchronized (`offline=false`, positive `target_height`, `height >= target_height`). Mismatch fails closed with no work. |
| `--daemon-rpc-host` / `--daemon-rpc-port` | `daemon_rpc_host` / `daemon_rpc_port` | `127.0.0.1` / none | Literal loopback host, nonzero port. Mainnet standard daemon RPC port `19950` is allowed only in explicit mainnet mode; `14650`, `14651`, P2P/ZMQ ports and testnet/stagenet defaults remain refused. |
| `--daemon-wallet-address` | `daemon_wallet_address` | none | Public receiving address only; never a private key; never logged. |
| `--daemon-single-node` | `daemon_single_node` | off | Rejected in mainnet; only for isolated testnet/fakechain. |
| `--persistence-enabled` | `persistence_enabled` | false | Required in mainnet for durable candidates, intentions, attempts, reconciliation evidence, dedup and nonce epochs. |
| `--live-submit-blocks` | `live_submit_blocks` | false | Separate opt-in for mainnet `submitblock`. Default mainnet is read-only. Reuses durable at-most-once submission and reconciliation with fresh preflight network identity/flag/parent/height/difficulty/sync checks before transmission. |
| `--bind` | `bind_address` | `127.0.0.1` | Literal IPv4 loopback default, or literal RFC1918 private LAN (`10/8`, `172.16/12`, `192.168/16`) only together with `--allow-private-lan`. |
| `--port` | `port` | `0` | Mainnet requires a nonzero persistent port. |
| `--allow-private-lan` | `allow_private_lan` | false | Deliberate private LAN listener opt-in; valid only with `--mainnet`; never permits wildcard/public binds. |

Mainnet listening output includes `"mode":"mainnet"`,
`"template_source":"mainnet_bridge"`, `"daemon_submission":"false"` or
`"mainnet_opt_in"`, and `"block_lifecycle_measurement":"mainnet"`; shutdown
lines use `mainnet_server`, `mainnet_bridge` and `mainnet_block_lifecycle`
labels. The setup wizard supports option `3` (mainnet), writes the same
schema-v1 JSON and redacts the public address on review. Deployment, migration
and rollback steps are in [MAINNET-DEPLOYMENT.md](MAINNET-DEPLOYMENT.md).


## Configuration file and telemetry snapshot

These opt-in operator options without changing the
isolated listener or submission boundaries:

| Flag | Default | Rule |
|---|---|---|
| `--config PATH` | none | Schema-v1 local JSON configuration (strict unknown-key rejection). Options after it override loaded values. Never starts anything by itself. |
| `--telemetry-snapshot PATH` | empty (disabled) | Optional local read-only telemetry snapshot written atomically by the owner loop (owner-only `0600` on POSIX). Absent by default; the headless service has no terminal dependency. |
| `--telemetry-snapshot-interval-ms N` | `1000` | 100..3600000 ms snapshot cadence. Write failure warns once and does not stop the server. |

The configuration file schema is documented in [CONSOLE.md](CONSOLE.md) and
written by `mp-micropool-console setup`; wallet/public address values are
redacted in the review screen, and the file contains no passwords, private keys
or chain data. The optional `mp-micropool-console` monitor consumes only the
local snapshot file; quitting it never stops the pool. Existing CLI flags and
all loopback/ephemeral/mock/live-isolated validation rules are unchanged.
