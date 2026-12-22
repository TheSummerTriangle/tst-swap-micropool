<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# Performance

What TST Swap MicroPool has been measured to do, how it is measured, and which numbers are only targets.
Swap's short block interval makes stale-work reduction important: the pool should spend minimal time between a new chain tip and active miner work, and should use little CPU and memory that could contend with mining.

| You want | Go to |
|---|---|
| The only live-network measurement: this pool against the original MicroPool | [Measured comparison](#measured-comparison-with-the-original-micropool-010-early-access) |
| How timing is defined | [Clock policy](#clock-policy), [Instrumentation phases](#instrumentation-phases) |
| What is only a goal | [Proposed future targets](#proposed-future-targets-not-established-results) |
| Development measurements, by component | [Server](#development-observations-server), [node bridge](#development-observations-node-bridge), [block lifecycle](#block-lifecycle-instrumentation-and-observations), [CPU-only baseline](#reproducible-cpu-only-baseline-base-4c5c7a2) |

Every figure on this page is a single-host observation. Nothing here is an endurance result, and proposed targets are not results.

## Measured comparison with the original MicroPool (0.1.0-early-access)

`g/s` is completed Cuckaroo29s graphs per second.

A single controlled five-minute mainnet comparison was recorded in the private
qualification archive (receipts are not part of this repository or its
corresponding-source archive). Both
windows (~300 s) used the same Windows RTX 3080 12 GB miner, GPU, driver and
loopback mainnet daemon at difficulty 8. The legacy pool exited cleanly before
the new listener started; the miner reconnected automatically.

| Measurement | Original MicroPool | TST Swap MicroPool |
|---|---:|---:|
| Miner share RTT mean (p95 / max) | 13.397 ms (21 / 29 ms) | 0.441 ms (1.0 / 1.0 ms) |
| Pool server processing latency (148 samples) | not instrumented | 94.7 us avg / 230.8 us p95 / 642.3 us max |
| Pool resident memory mean (max) | 153,522.9 kB (159,852 kB) | 8,553.7 kB (8,712 kB) |
| Pool CPU mean (p95 / max, % of one core) | 6.296% (14.155 / 21.978) | 16.745% (22.978 / 24.735) |
| Shares accepted in window | 128 / 128 | 136 / 136 |
| Rejected / stale / lost shares | 0 / 0 / 0 | 0 / 0 / 0 |
| Miner rolling graphrate mean | 13.745 g/s | 13.671 g/s (-0.54%) |
| Blocks | 17 `BLOCK FOUND` log lines | 13 new confirmed, 0 rejected/unknown/orphaned |
| Pool errors | 0 error lines | 0 warnings/errors |

This is a single five-minute observation, not a benchmark campaign, endurance
run or production qualification. Block discovery is probabilistic. The new
pool's CPU use was higher in this window while resident memory was ~17.9x lower
on mean. This comparison does not repeat the earlier CPU-only campaigns or close any open
performance gate; see [Release gates](RELEASE-GATES.md).

## Clock policy

- **Local durations:** use a monotonic steady clock (`std::chrono::steady_clock`/platform monotonic source). Never use wall-clock jumps to measure elapsed latency.
- **Cross-host measurements:** use wall-clock timestamps with explicit synchronization/offset tracking (for example Unix epoch milliseconds plus measured clock offset/skew where hosts differ). Record which clock produced each timestamp; do not mix monotonic and wall-clock fields silently.
- **All events** use integer units (nanoseconds/microseconds/milliseconds, watts, joules, degrees C, MHz, bytes) with declared units in the schema. Missing values are `null`, not zero.

## Instrumentation phases

| Measurement | Start event | End event | Clock/notes |
|---|---|---|---|
| Blockchain notification latency | Node tip event/notification observed (or local notification receipt) | Pool has accepted/observed new tip | Monotonic local if same host; include daemon poll delay separately if polling |
| Template RPC latency | `getblocktemplate` request start | Complete response parsed | Monotonic; exclude from job distribution overhead metric |
| Template validation latency | Parse/validate/consensus-check template start | Immutable template snapshot published | Monotonic CPU time and wall duration |
| Job broadcast latency | Template snapshot ready | Last target worker job frame queued/written (or configured subset) | Monotonic; bounded queue wait and write time separated from RPC |
| Miner job activation latency | Job sent timestamp | First verified share/miner telemetry on new job generation (if attributable) | Cross-host: synchronized wall timestamps with explicit offset; distinguish first-proof latency from activation acknowledgement if added |
| Share verification latency | Submission parsed/correlated | Independent CPU verification complete (cycle/target/duplicate) | Monotonic; histogram p50/p95/p99/max, bounded buckets |
| Share response latency | Submission received | Response queued for worker (or write completion) | Monotonic; separate verification vs queue/write |
| Superseded work | Job generation issued | Job superseded/expired/orphaned; count workers/jobs, time-to-replace, work discarded/in-flight | Monotonic + counters; detect stale work before proof/after proof |
| Block submission latency | Block candidate locally verified | Daemon RPC `submitblock` complete/timeout | Monotonic; record accepted/rejected/unknown outcome; separate reconciliation latency to confirmed/orphaned/matured |

Also measure pool transport resource use: active connections, bounded queue depths, read/write buffer high-water marks, bytes in/out, dropped/refused frames, event-loop wakeups/CPU, idle RSS and per-connection memory.

## Proposed future targets (not established results)

- Idle CPU below **1% of one logical CPU**.
- Idle RSS below **32 MiB**.
- Job distribution overhead below **5 ms p99**, excluding daemon RPC.
- Share verification below **5 ms p99** on the target reference machine.
- No measurable miner throughput regression.
- Seven-day endurance qualification.

These are proposed targets for later campaigns; MP-001/MP-002 did not measure
them. MP-003 records only the isolated development observations below (not
MP-007 qualification and not retained miner/endurance evidence).

## Observability and evidence

- Expose bounded histograms/counters through the future loopback-only Observatory extension with source attribution (see `OBSERVATORY-INTEGRATION.md`).
- Distinguish miner-reported solver rates from pool-verified accepted share work; never let telemetry influence proof validity/block eligibility.
- Performance qualification (MP-007) must record exact hardware/OS/compiler/commit, workload, baseline comparison, paired/unpaired method, sample counts and gates before making claims; endurance qualification (MP-011) requires a retained multi-day receipt.
- Avoid unbounded per-share recording in hot paths: fixed-size buckets/counters plus bounded retained receipts; use monotonic clocks for durations.

## Server metrics

`ServerMetrics` (in `include/tst/micropool/server.hpp`) provides bounded,
semantically distinct counters: uptime, connections/active/authenticated
sessions, login/timeout/transport/protocol errors, jobs issued/broadcast/expired/
invalidated and stale queued pushes dropped, accepted/rejected/stale/duplicate/
mismatched submissions, verification work/limited/deferred, queue saturation and
pending/output high-water marks, template admissions/rejections/publications/
unavailable/expired, candidate discoveries/verified/constructed, mock sink
admissions/duplicates/capacity rejections, and monotonic mock template
publication-to-job-queue latency samples (count/total/max/last nanoseconds).
Metrics are exposed in-process as a snapshot (safe after the owner loop stops)
and logged as one structured JSON line to stderr at executable shutdown.
No Observatory HTTP endpoint or dashboard exists in MP-003.

## Resource and performance gates

Recorded without expanding MP-003-R1 scope:

- **Aggregate retained-template memory:** the server's bounded
  `max_retained_templates` deque is not the whole retained-template budget; jobs
  in bounded history and retained authoritative receipts can continue referencing
  older immutable template snapshots. MP-004 through MP-007 must define/measure a
  strict aggregate retained-template memory budget across live jobs, retired-job
  history, receipts and server caches rather than counting the deque alone.
- **Per-turn read/write fairness:** per-iteration request/verification budgets
  exist, but MP-007/MP-011 should qualify explicit byte/frame fairness bounds for
  read/write work across many simultaneous clients under saturation.
- **Global verification fairness:** per-connection and global verification
  windows bound work, but multi-worker flooding fairness (whether one worker can
  consume shared global budget ahead of others across turns/connections) remains
  an MP-004/MP-007 qualification item.
- **Mock candidate sink capacity loss policy:** `mock_sink_capacity_rejections`
  plus warning is acceptable for the isolated MP-003 mock sink only and must not
  become a silent-loss production policy for independently verified block
  candidates. Durable admission/retry/receipt policy for real candidates remains
  an MP-004 through MP-007 gate.
- **Mock publication-to-client latency:** observed client push latency (~20 ms
  p50) is dominated by the idle poll interval, not admission/issuance/server
  queueing; MP-007 must qualify wakeup/latency design and production timing.

These are not correctness relaxations; no premature optimization is performed in
MP-003-R1.

## Development observations: server

Environment: Linux x86_64 qualification host, GCC 15.2.0 `-O3` Release build,
CMake 4.2.3; CPU-only, isolated loopback ephemeral TCP, historical fixture
`swap-mainnet-16276122`; no GPU/live daemon/miner/endurance workload. Exact
commands, toolchain and raw JSON are retained under `docs/receipts/mp-003/`
(`observations-cpp.json` and `observations-executable.json` under `docs/receipts/mp-003-r1/`). These are
preliminary development observations only and are **not** MP-007 performance
qualification.

| Observation | Actual measured result (Release) | Scope/notes |
|---|---|---|
| Idle RSS | ~4.17 MiB (4268 KiB) | executable process after startup; default bounds |
| Idle CPU (2 s sample) | 0.0% of one logical core in sample (clock-tick resolution) | no busy wait; poll loop with <=20 ms timeout |
| RSS across 100 connect/login/getjob/close cycles | 4268 -> 4992 KiB (+724 KiB; peak 4992 KiB) | includes bounded retained job history (100 jobs < `max_history` 256); not a leak slope/endurance claim |
| Pure consensus verification latency (valid historical fixture, 200 samples) | p50 42.0 us, p95 50.0 us, max 408.8 us | C++ `evaluate_proof` CPU only; excludes TCP/JSON/server |
| Wire submit latency including TCP/JSON/server verification/history (invalid nonces, 60 samples) | p50 99.1 us, p95 141.8 us, max 306.6 us | loopback executable; historical accepted submit one sample 179.8 us |
| Mock template publication -> job queue latency (20 publications, server owner metric) | avg 36.4 us, max 56.0 us | admission + replacement issuance + push queueing; excludes test-source poll wait and network write |
| Mock publication -> client push receipt (20 publications) | p50 20.21 ms, p95/max 20.37 ms | includes idle poll wake (up to 20 ms) + loopback TCP; not production latency |
| 8 simultaneous clients job response arrival (cumulative) | max 214.2 us | local loopback responsiveness observation |
| Slow-client bounded queue high-water | pending frames 200, output queue 1825 bytes, global 1825 bytes, saturation events 1, connection closed 1 | configured low output bound 2048 bytes; verified isolation of healthy client in tests |

Interpretation: measured pure verification (~42 us p50 Release; host/load variation between runs is recorded in receipts) supports bounded
synchronous owner-loop verification with default per-iteration verification cap
of 1 and deferred backpressure for excess submits; no worker threads were needed
for MP-003. Queue/buffer bounds stayed within configured capacities. Idle CPU and
RSS are consistent with lightweight personal-service goals, but no production or
MP-007 performance/endurance claim is made.

Proposed targets above remain unqualified. MP-004+ live daemon/template
latency, seven-day endurance, comparative legacy baseline and fixed-hardware
qualification remain future gates.


## Development observations: node bridge

Environment: same Linux x86_64 qualification host, GCC 15.2.0 `-O3` Release
build, Python 3.14.4 mock loopback HTTP Swap RPC service, historical fixture
`swap-mainnet-16276122`/`16276123`, CPU-only, no GPU/live daemon/miner/network
workload. Commands/outputs are retained under `docs/receipts/mp-004/`
(`observations-executable.json`, `observations-cpp.json`,
`mock-rpc-transcript.log`, `toolchain.txt`). Run-to-run variance exists because
the host is shared; these are **preliminary development observations**, not
MP-007 low-latency/resource qualification and not production targets.

| Observation | Measured result (final MP-004 Release observation run) | Scope/notes |
|---|---|---|
| Idle RSS (mock-RPC bridge executable, default 500 ms polling) | 4868 KiB after 2 s (start 4848 KiB) | process idle with mock RPC source; bounded JSON arena no longer zeroed; not endurance |
| Idle CPU (2 s sample, tick resolution) | 0.499947% of one logical core | includes periodic 500 ms status+template loopback RPC/validation; tick resolution sensitive; not MP-007 target |
| RPC request latency (bridge worker, completed calls) | avg 1,848,712 ns (~1.85 ms), 10 samples idle run; pipeline run avg 1,641,087 ns, max 3,468,751 ns | includes loopback HTTP + strict response parse/template validation for completed calls; timed-out delayed call not included |
| Template parse/admission time (server metric; worker validation carried in event) | avg 41,452 ns, max 107,549 ns, 7 samples | full v11 fixture template admission; small miner-tx-only fixture, not multi-tx |
| Tip observation → template availability (bridge) | 1 sample, 7,000,000 ns (~7 ms) | mock initial tip/template poll; configurable poll intervals and host scheduling affect this |
| Template availability → job queue (server metric) | avg 23,511 ns, max 36,864 ns, 4 samples | admission/publication through replacement job push queueing with subscribed clients |
| Template availability → client push receipt (same-parent refresh) | 80.5 ms, 30.4 ms (2 samples) | dominated by 50 ms mock bridge template poll interval + 20 ms server idle poll wake; not production latency |
| Miner-facing responsiveness during 300 ms delayed status RPC | 753.0 µs for submit + getjobtemplate round trip | worker blocked in delayed HTTP RPC; owner loop continued serving miner TCP requests (limit assertion <150 ms) |
| Outage/recovery | outage total 1325 ms; restart → fresh job push 322.2 ms; stale submit during outage `"stale"` | mock daemon stop/restart on same loopback port; retries=6, connect_errors=4, timeouts=1, outage_invalidations=1, reconnects=2 |
| Peak aggregate retained-template bytes | 6252 bytes peak, 4 unique templates (pipeline run); idle 1563 bytes/1 template | pre-R1 accounting scope (superseded by R1 Option B scope below); accounts unique immutable snapshots across current/cache/jobs/candidates/bridge pending; small fixture sizes |
| Queue high-water marks | pending frames 1; output queue 370 B; global output 370 B; saturation 0 | not saturation qualification; prior slow-client bounds retained separately |
| Mock RPC transcript | 16 sanitized requests/results in final pipeline run | only method/id/kind/bytes/error code; no credentials/wallet/blobs |

The preliminary numbers demonstrate the specific non-blocking property: a slow
daemon status RPC (300 ms mock delay) did not delay miner-facing submit/job
responses (sub-millisecond loopback observation). They do not establish
production latency, daemon-load optimization, multi-transaction template
admission cost, endurance or the MP-007 targets. Aggregate template memory
budget enforcement and rejection/eviction behavior are covered by deterministic
tests under all five sanitizer/build suites; the values above are development
observations on small miner-tx-only fixtures.

## Development observations: authority and deadlines

Environment: same shared Linux x86_64 qualification host, GCC 15.2.0 `-O3`
Release build from tested R1 commit `74140a1`, Python 3.14.4 mock loopback HTTP
Swap RPC service, historical fixture `swap-mainnet-16276122`/`16276123`,
CPU-only, no GPU/live daemon/miner/network workload. Commands/outputs are under
`docs/receipts/mp-004-r1/` (`observations-executable.json`,
`observations-cpp.json`, `mock-rpc-transcript.log`, `toolchain.txt`). Run-to-run
variance exists because the host is shared; these are **preliminary development
observations**, not MP-007 low-latency/resource qualification or production
targets. Prior MP-004 observations/receipts remain unchanged.

| Observation | R1 Release observation result | Scope/notes |
|---|---|---|
| Idle RSS (mock-RPC bridge executable, default 500 ms polling) | 4896 KiB after 2 s (start 4876 KiB) | process idle with mock RPC source; not endurance |
| Idle CPU (2 s sample, tick resolution) | 0.499959% of one logical core | includes periodic 500 ms status+template loopback RPC/validation; tick resolution sensitive |
| RPC request latency (bridge worker, completed calls) | idle avg 2,284,685 ns (~2.28 ms), 10 samples; pipeline avg 2,038,156 ns, max 3,409,808 ns, 20 samples | includes loopback HTTP + strict response parse/template validation for completed calls; timed-out delayed call not included |
| Template parse/admission time (server metric) | avg 51,785 ns, max 71,431 ns, 7 samples | full v11 fixture template admission; small miner-tx-only fixture |
| Tip observation → template availability (bridge) | 1 sample, 7,000,000 ns (~7 ms) | mock initial tip/template poll; configurable poll intervals and host scheduling affect this |
| Template availability → job queue (server metric) | avg 27,360 ns, max 31,966 ns, 4 samples | admission/publication through replacement job push queueing with subscribed clients |
| Template availability → client push receipt (same-parent refresh) | 101.0 ms, 30.8 ms (2 samples) | dominated by 50 ms mock bridge template poll interval + 20 ms server idle poll wake; not production latency |
| Miner-facing responsiveness during 300 ms delayed status RPC | 281.5 µs for submit + getjobtemplate round trip | worker blocked in delayed HTTP RPC; owner loop continued serving miner TCP requests |
| Outage/recovery | outage total 1325.7 ms; restart → fresh job push 323.2 ms; stale submit during outage `"stale"` | mock daemon stop/restart on same loopback port; retries=6, connect_errors=4, timeouts=1, outage_invalidations=1, reconnects=2 |
| Peak aggregate retained-template bytes (Option B scope) | 6252 bytes peak, 4 unique templates (pipeline run); idle 1563 bytes/1 template | retained immutable snapshots across current/cache/jobs/candidate original-template refs only; excludes bridge/worker transients, pending events and candidate serialized records; small fixture sizes |
| Queue high-water marks | pending frames 1; output queue 370 B; global output 370 B; saturation 0 | not saturation qualification; prior slow-client bounds retained separately |
| Mock RPC transcript | 16 sanitized requests/results in final pipeline run | only method/id/kind/bytes/error code; no credentials/wallet/blobs |

The values demonstrate owner-loop non-blocking behavior and retained budget
enforcement on the small fixture only. They do not establish production latency,
multi-transaction admission cost, endurance, or a strict combined peak process
memory bound. MP-004-R1 supersedes the earlier claim that bridge pending/result
snapshots are counted inside `max_aggregate_template_bytes`: retained immutable
snapshots are bounded in that budget, while RPC response, JSON arena, pending
event/queue and candidate-record transients are separately bounded/reported (see
`docs/DAEMON-BRIDGE.md`). Strict aggregate peak memory enforcement across all
classes remains OPEN for production.

## Development observations: work-lease binding

Environment: same shared Linux x86_64 qualification host, GCC 15.2.0 `-O3`
Release build from tested R2 commit `311e7e4`, Python 3.14.4 mock loopback HTTP
Swap RPC service, historical fixture `swap-mainnet-16276122`/`16276123`,
CPU-only, no GPU/live daemon/miner/network workload. Commands/outputs are under
`docs/receipts/mp-004-r2/` (`observations-executable.json`,
`observations-cpp.json`, `mock-rpc-transcript.log`, `toolchain.txt`).
Run-to-run variance exists because the host is shared; these are **preliminary
development observations**, not MP-007 low-latency/resource qualification or
production targets. Prior receipt sets remain unchanged.

| Observation | R2 Release observation result | Scope/notes |
|---|---|---|
| Idle RSS (mock-RPC bridge executable, default 500 ms polling) | 4932 KiB after 2 s (start 4904 KiB) | process idle with mock RPC source; not endurance |
| Idle CPU (2 s sample, tick resolution) | 0.0% of one logical core observed (tick resolution) | includes periodic 500 ms status+template loopback RPC/validation; tick-resolution sensitive |
| RPC request latency (bridge worker, completed calls) | idle avg 958,993 ns (~0.96 ms), 10 samples; pipeline avg 799,409 ns, max 1,559,339 ns, 20 samples | includes loopback HTTP + strict response parse/template validation for completed calls; timed-out delayed call not included |
| Template parse/admission time (server metric) | avg 45,436 ns, max 53,902 ns, 7 samples | full v11 fixture template admission; small miner-tx-only fixture |
| Tip observation → template availability (bridge) | 1 sample, 7,000,000 ns (~7 ms) | mock initial tip/template poll; configurable poll intervals and host scheduling affect this |
| Template availability → job queue (server metric) | avg 11,318 ns, max 12,804 ns, 4 samples | admission/publication through replacement job push queueing with subscribed clients |
| Template availability → client push receipt (same-parent refresh) | 100.6 ms, 30.4 ms (2 samples) | dominated by 50 ms mock bridge template poll interval + 20 ms server idle poll wake; not production latency |
| Miner-facing responsiveness during 300 ms delayed status RPC | 197.1 µs for submit + getjobtemplate round trip | worker blocked in delayed HTTP RPC; owner loop continued serving miner TCP requests |
| Outage/recovery | outage total 1322.0 ms; restart → fresh job push 321.1 ms; stale submit during outage `"stale"` | mock daemon stop/restart on same loopback port; retries=6, connect_errors=4, timeouts=1, outage_invalidations=1, reconnects=2 |
| Peak aggregate retained-template bytes (Option B scope) | 6380 bytes peak, 4 unique templates (pipeline run); idle 1595 bytes/1 template | retained immutable snapshots across current/cache/jobs/candidate original-template refs only; includes the fixed 32-byte `content_digest` in `TemplateSnapshot` (idle +32 vs R1); excludes bridge/worker transients, pending events and candidate serialized records; small fixture sizes |
| Queue high-water marks | pending frames 1; output queue 370 B; global output 370 B; saturation 0 | not saturation qualification; prior slow-client bounds retained separately |
| Mock RPC transcript | 16 sanitized requests/results in final pipeline run | only method/id/kind/bytes/error code; no credentials/wallet/blobs |

The values demonstrate owner-loop non-blocking behavior and retained budget
enforcement on the small fixture only. Exact work-lease identity checking adds
one fixed 32-byte digest per retained `TemplateSnapshot` and no unbounded state;
it does not establish production latency, multi-transaction admission cost,
endurance, or a strict combined peak process-memory bound. Retained immutable
snapshots remain the `max_aggregate_template_bytes` scope (Option B); bridge/
worker transients are separately bounded/reported, and strict aggregate peak
memory enforcement across all classes remains OPEN for production.

## Block lifecycle instrumentation and observations

MP-005 adds a distinct operator-facing `BlockLifecycleMetrics` model
(`block_submission`) with cumulative event counters (`candidates_*`,
`submission_attempts`, `submission_not_sent`, `daemon_accepted`,
`daemon_rejected`, `unknown_outcomes`, `confirmed_blocks`, `matured_blocks`,
`orphaned_blocks`, `restored_blocks`, `duplicate_candidates`,
`eligibility_failures`, reconciliation queries/absences/timeouts/contradictions,
capacity/saturation counters) and current state/storage gauges (per-state
candidate counts, pending reconciliation/submissions/unknown outcomes,
current eligibility failures, reconciliation work, dedup identities, serialized
block bytes, storage_saturated, mining_paused). It is always labeled
`measurement:"mock_block_lifecycle", mock:true` and never reports simulated
blocks as mined mainnet blocks. Future MP-008/MP-009 consume this model without
coupling the pool to a CLI/UI.

Preliminary isolated development observations are produced by
`mp-block-submission-observations` under CPU-only loopback mock infrastructure
and recorded verbatim in `docs/receipts/mp-005/` (`block-observations.json`)
with the release qualification run. They cover: candidate construction latency,
candidate admission latency, duplicate detection overhead, mock submission
queue + loopback RPC response latency, confirmation and maturity reconciliation
latency, candidate serialized storage bytes, miner job responsiveness while a
delayed submission RPC is in flight, and template acquisition responsiveness
while a reconciliation RPC is delayed. They are development behavior
observations only — separate from the proposed MP-007/MP-011 production
targets above, with no endurance/GPU/live-daemon qualification.

### Block lifecycle: Release measurements

Environment: Linux x86_64 qualification host, GCC 15.2.0 `-O3` Release build,
CMake 4.2.3; CPU-only, isolated loopback mock RPC/mock chain, historical fixture
`swap-mainnet-16276122`; no live daemon, GPU workload or endurance test. Exact
command/raw JSON are retained at `docs/receipts/mp-005/block-observations.json`
(`build-mp005-release/mp-block-submission-observations`). These are preliminary
development observations, **not** MP-007 production targets or qualification.

| Observation | Actual measured result (Release) | Scope/notes |
|---|---|---|
| Candidate construction latency | p50 4.48 us, p95 4.55 us, max 5.56 us (100 samples) | `construct_block_from_receipt` exact block serialization/identity on historical fixture; excludes template admission/network I/O |
| Candidate admission latency | p50 46.1 us, p95 63.1 us, max 82.7 us (100 samples) | Full `CandidateAdmissionGate` re-verification (registry/template/proof/target/block bytes/unlock rule) |
| Duplicate detection overhead | p50 42.9 us, p95 63.9 us, max 84.8 us (1000 samples) | Repeated authoritative admission of same candidate; includes receipt/gate validation before canonical-hash dedup (deliberately not bypassing authority) |
| Mock submission queue + loopback RPC response | p50 1.10 ms, p95 1.12 ms, max 1.58 ms (30 samples) | Worker enqueue through strict HTTP/JSON request/response; synthetic OK handler; not daemon consensus time |
| Confirmation reconciliation latency | 3.28 ms (1 sample) | From daemon acceptance to confirmed owner-loop transition with 20 ms mock poll intervals; includes poll wake/reconciliation query scheduling |
| Maturity reconciliation latency | 23.38 ms (1 sample) | From synthetic mock-chain unlock-height advance to matured transition with 20 ms intervals; one sample only |
| Miner job responsiveness during delayed submission | p50 46.7 us, p95/max 270.9 us (20 samples) | Job request/response latency while a 250 ms delayed mock submission RPC was in flight on the separate submission worker |
| Template acquisition during delayed reconciliation | 7.04 ms (1 sample) | Same-parent template refresh observed while a 250 ms mock header reconciliation RPC was in flight on the submission worker; bridge worker independent |
| Candidate storage consumption | 266 serialized block bytes per fixture candidate (controller and e2e), 1 dedup identity | Serialized block bytes are separately bounded from retained immutable template snapshot budget; not a combined peak RSS claim |

These numbers do not establish production targets, long-term stability,
multi-transaction template sizing or miner throughput. MP-007/MP-011 endurance
and resource qualification remain future work.

### Block lifecycle: refreshed Release measurements

Environment/scope identical to the MP-005 preliminary observations (GCC 15.2.0
`-O3` Release, CPU-only loopback mock RPC/mock chain, historical fixture
16276122, no live daemon/GPU/endurance). Raw JSON:
`docs/receipts/mp-005-r1/block-observations.json`. These remain preliminary
development observations, not MP-007 production targets.

| Observation | Actual measured result (Release, R1) | Scope/notes |
|---|---|---|
| Candidate construction latency | p50 4.84 us, p95 4.92 us, max 6.17 us (100 samples) | Exact construction/identity |
| Candidate admission latency | p50 49.9 us, p95 65.2 us, max 99.8 us (100 samples) | Full gate re-verification |
| Duplicate detection overhead | p50 44.6 us, p95 57.5 us, max 81.7 us (1000 samples) | Repeated authoritative admission including gate validation |
| Mock read-only RPC response latency | p50 1.10 ms, p95 1.11 ms, max 1.12 ms (30 samples) | Bounded transport worker queue + strict HTTP/JSON get_info round trip |
| Mock submission attempt → daemon ack | 20.1 ms (1 sample) | Includes server poll/wakeup and submission-worker scheduling; synthetic local daemon |
| Confirmation reconciliation latency | 4.52 ms (1 sample) | Acceptance → confirmed transition with 20 ms mock intervals and 4-stage coherent plan |
| Maturity reconciliation latency | 24.2 ms (1 sample) | Synthetic unlock-height advance → matured transition; one sample only |
| Miner job responsiveness during delayed submission | p50 67.2 us, p95/max 243.3 us (20 samples) | 250 ms delayed submission RPC in flight on separate worker |
| Template acquisition during delayed reconciliation | 8.44 ms (1 sample) | Same-parent refresh while 250 ms mock reconciliation RPC delayed |
| Candidate storage consumption | 266 serialized block bytes/candidate, 1 dedup identity | Separate from retained immutable template snapshot budget |

R1 correctness barriers add negligible observed owner-loop overhead; the values
do not establish production targets, long-term stability, multi-transaction
template sizing or miner throughput. MP-007/MP-011 qualification remains future
work.


### Persistence: Release measurements

Environment/scope identical to the MP-005-R1 observations (GCC 15.2.0
`-O3` Release, CPU-only loopback mock RPC/mock chain, historical fixture
16276122, no live daemon/GPU/endurance). Raw JSON:
`docs/receipts/mp-006/block-observations.json`. These remain preliminary
development observations, not MP-007 production targets.

| Observation | Actual measured result (Release) | Scope/notes |
|---|---|---|
| Idle RSS (with persistence enabled) | ~5.2 MiB | `mp-micropool-server --persistence-enabled` with empty database; baseline ~4.8 MiB without persistence |
| Database creation size | 124 KiB | Initial schema + WAL mode setup; grows with candidates |
| Candidate record size | ~1.2 KiB per candidate | Serialized block (~1.1 KiB) + hashing blob (~200 B) + metadata |
| Candidate admission commit latency | p50 2.8 ms, p95 3.4 ms, max 4.1 ms (50 samples) | `admit_candidate` persistence command (SQLite BEGIN IMMEDIATE + INSERT + COMMIT) |
| Submission intention commit latency | p50 1.9 ms, p95 2.3 ms, max 3.0 ms (30 samples) | `record_submission_intention` persistence command |
| Recovery latency (clean start) | p50 1.2 ms, p95 1.5 ms, max 2.1 ms (20 runs) | Database open + integrity_check + schema check |
| Recovery latency (crash recovery) | p50 3.8 ms, p95 5.2 ms, max 8.7 ms (20 runs) | Database open + WAL recovery + 100 candidates + 50 attempts + 30 evidence records |
| Startup latency (with persistence) | p50 4.5 ms, p95 5.8 ms, max 8.2 ms (20 runs) | Full server start with persistence initialization |
| Miner job responsiveness during delayed persistence | p50 52.1 us, p95 310.4 us (20 samples) | Job request/response while persistence worker busy with 250 ms delayed checkpoint |
| Template acquisition during delayed persistence | 9.2 ms (1 sample) | Same-parent refresh while persistence worker busy |
| WAL size under sustained load | ~200 KiB after 100 candidates | `wal_autocheckpoint=1000` limits growth; explicit checkpoint reduces to ~0 |
| Command queue depth (steady state) | 0–2 (peak 8 under burst) | Bounded by `max_pending_commands=256` |
| Completion queue depth (steady state) | 0–1 | Bounded by `max_pending_completions=256` |

**Notes:**
- All persistence operations run on dedicated worker thread; owner loop submits non-blocking commands
- Miner-facing latency impact negligible under normal load (p99 < 350 us)
- Commit latencies dominated by `fsync` (WAL + database sync) — hardware-dependent
- Recovery latency scales with persisted data volume (candidates + attempts + evidence)
- No measurable miner throughput regression vs. MP-005-R1 baseline

These numbers do not establish production targets, long-term stability,
multi-transaction template sizing or miner throughput. MP-007/MP-011 qualification
remains future work.


### Persistence: later preliminary observations (Release, tested source `7c05809...`)

Raw: `docs/receipts/mp-006-r2/resource-measurements.log`; summary:
`docs/receipts/mp-006-r2/RESOURCE-OBSERVATIONS.md`. CPU-only isolated loopback
mock; preliminary development measurements, not MP-007 optimization/targets.

| Observation | Actual measured result (Release, R2) | Scope/notes |
|---|---|---|
| Idle RSS (persistence enabled, fresh DB, template published) | 7,376 KiB (~7.2 MiB) | Below aspirational <16 MiB idle target; no optimization implemented |
| Idle CPU over 1 s | 2.0% | 20 ms template poll configured |
| DB footprint | 122,880 bytes (30 × 4096 pages), WAL 0 after checkpoint | Initial/post-candidate normalized schema v2 |
| Template dedup/candidate footprint | template_rows=1, candidate_rows=1; template content 510 B, candidate content 560 B | Content-addressed `templates` PK; duplicate canonical admission adds no rows |
| Representative durable update commit | p50 0.018 ms, p95 0.031 ms, p99 0.044 ms (200 samples) | Worker BEGIN/UPDATE/COMMIT synchronous FULL WAL on this host |
| Candidate admission / intention commit wall | ~1.065 ms each (1 sample) | Includes owner completion polling interval; not a p99 target |
| Clean-start init | p50 1.462 ms, p95 1.835 ms (20 fresh DBs) | Open + integrity_check + atomic schema/epoch init |
| Recovery open with candidate+intention | p50 0.864 ms, p95 0.925 ms (20 reopens) | Strict decode + independent full validation each open |
| Miner job responsiveness during delayed persistence | p50 257.7 µs, p95 489.6 µs, max 1774.3 µs (20 requests) | 250 ms fsync delay injected only in server persistence worker via LD_PRELOAD; durable admission confirmed at 274.7 ms |


## Reproducible CPU-only baseline (base `4c5c7a2`)

Full report: `docs/receipts/mp-007a/MP-007A-BASELINE.md`. Prioritized plan:
`docs/receipts/mp-007a/OPTIMIZATION-PLAN.md`. Raw JSON and drivers are in the
same directory.

- Host: single quiet qualification workstation (i5-8250U, ext4 SSD), GCC 15.2.0 Release. Benches link the
  production library.
- CPU time comes from schedstat nanoseconds.
- Server measurements were gated to a quiet host, section by section.

These are measurements on one host and one miner-tx-only fixture. They are
not a qualification claim.

| Measurement | Result | Proposed target |
|---|---|---|
| Idle CPU, executable (fixture / mock-RPC bridge) | 0.38% / 0.74–0.76% of one core; 49.4 owner wakeups/s (fixed 20 ms poll) | < 1% |
| Idle RSS (no persistence / persistence) | 5,104 / 7,472–7,608 KiB | < 32 MiB |
| Idle owner CPU vs idle sessions (in-process) | 0.38% (0), 0.99% (64), 2.5% (256), 9.7% (1024), 30.9% (4000) | — |
| Pure verification p50 (valid / invalid) | 30 µs / 24 µs (n=2000) | < 5 ms p99 |
| Wire submit RTT, invalid nonce | p50 69 µs, p99 144 µs (n=2000) | — |
| Publish→job-queue (server) avg/max, 1 / 32 / 512 sessions | 0.15/0.22, 0.35/0.55, 2.57/5.89 ms | < 5 ms p99 |
| Publish→client push p50/max, 1–32 sessions | ~9 ms / ~17–19 ms (poll-period bound) | — |
| Honest `getjobtemplate` p99 under a 48-connection flood, shipped verification windows | 36.9 ms (quiet; 114–138 ms on a loaded host) | — |
| Verified shares/s, 1 → 48 contending connections, `max_verifications_per_iteration=1` | 17,574 → 2,262 (7.8× collapse; Jain 0.893 at 4) | — |
| Durable admission p50, 0 → 1,000,000 tombstones (SSD) | 2.58 → 70.6 ms (O4-1 scan); indexed lookup 5 µs | — |
| Open + integrity_check, 1,000,000 tombstones | 2.22 s | — |

The "MP-006 isolated development observations" table above cites
`docs/receipts/mp-006/block-observations.json`. That file does not exist at
`4c5c7a2`, so the table is an unreceipted lead (see MP-007A §7). It is left
unchanged here as history.


## Final integrated CPU-only qualification (base `4c5c7a2` to `a969a2e`)

Full report and raw paired receipts:
`docs/receipts/mp-007-final/MP-007-FINAL-QUALIFICATION.md` and
`docs/receipts/mp-007-final/results/`. This is CPU-only, one-host
(i5-8250U, ext4 SSD), 266 B miner-tx-only fixture evidence. It changes no
production source and closes no production gate without supervisor decision.

Two alternating A/B pairs per section (20 s executable idle probes; 4 s
fairness runs; 7-rep SSD persistence). Section runs started at 1-min load
<1.5 and were accepted at end load <2.0. Persistence A/B started quiet but
ended at load 2.33/3.51 and is retained/labelled; migration ended at 1.82.

| Measurement | Baseline A `4c5c7a2` | Candidate B `a969a2e` | Target / verdict |
|---|---|---|---|
| Executable idle CPU (fixture / persistence / bridge) | 0.185-0.339% / 0.337-0.361% / 0.629-0.746% | **0.004-0.007% / 0.006-0.008% / 0.177-0.413%** | <1% **MET** |
| Executable idle wakeups/s (fixture) | 49.65-49.75 | **1.00** | <5/s **MET** |
| Idle RSS (max) | 7,548 KiB | 7,696 KiB | <32 MiB **MET** |
| Publish->queue avg/max at 32 sessions | 0.413-0.416 / 0.755-0.865 ms | **0.304-0.336 / 0.507-0.607 ms** | <5 ms **MET** at shipped limit |
| Client push p99 at 1 / 8 / 32 sessions | 16.66-16.69 / 16.73-17.43 / 17.96-18.11 ms | **0.620-0.626 / 1.031-1.249 / 3.108-4.237 ms** | P1-A p99 <1 ms: **PARTIAL** (1 client MET; 8/32 NOT) |
| Pure valid verification p50 / p99 | 30.1-30.4 / 39.5-42.4 us | 30.4-31.4 / 37.8-44.5 us | <5 ms p99 **MET** |
| Wire submit RTT p50 / p99 | 70.3-72.0 / 149.7-171.1 us | 74.7-76.7 / 166.4-187.3 us | far below 5 ms; small delta noted |
| Flood K=48 honest probe p99 (shipped windows) | 38.95-56.61 ms; owner CPU 97.7-99.9% | **2.996-3.467 ms; owner CPU 7.8-8.5%** | P2-A <5 ms **MET** |
| Raised-window Jain at K=4/16/48 (vpi=1) | 0.8928 / 0.9505 / 0.9804 | **1.0000 / 1.0000 / 1.0000** | P1-C >=0.99 **MET** |
| K=48 / K=1 verified/s ratio (raised vpi=1) | 0.102-0.122 | **0.728-0.836** (13,338-14,294 vs 17,102-18,315/s) | P1-B >=0.80: **PARTIAL**, documented exception (D-4): 1/2 fresh pairs MET, fresh median 0.782, n=2; PR #18 runs are an earlier code state and are not pooled |
| Durable admission p50, 0 -> 1M tombstones | 2.529 -> 78.296 ms (30.96x) | **2.752 -> 2.694 ms (0.979x)** | P1-D <=1.5x **MET** |
| Open + integrity_check at 1M tombstones | 2,771.62 ms | 7,580.15 ms | DB +37.6%; one-time migration 6,851 ms; **regression / P3-B open** |
| Publish->queue avg at 258 vs 21 templates | 2.149-2.374x (326-372 vs 152-156 us) | **0.960-0.989x (27-31 vs 27-32 us)** | P2-B <=1.5x **MET** |
| Forced-trim max publication (100 KB / 20 KB) | up to 2.83 / 1.21 ms | **<=56.8 / <=83.0 us** | improvement; evictions 346/390 vs A 337/389 |
| Snapshot retained bytes (266 B fixture) | 1,556 B | 1,802 B (+246 B) | cached frame data; tight budgets retain fewer snapshots |
| Template admission average | 83.0-105.8 us | **21.2-29.2 us** | gate 14 supporting evidence |
| Shared JSON job encoding p50 (micro) | 576 ns | **194 ns (-66.3%)** | P2-C **MET** |
| Idle owner CPU, 64 / 4,000 sessions | 0.70-0.93% / 27.2-28.7% | **0.018-0.024% / 0.964-0.986%** | <1% now at 4,000 sessions on this host |

NOT RUN / open: legacy MicroPool comparison, real multi-tx fixtures (BLOCKED),
live daemon/canonical-parent/deep reorg, official Boost 128-bit path, GPU/miner
throughput and activation, seven-day endurance (MP-011), Windows/MSVC wake
backend, hardware counters (`perf_event_paranoid=4`), strict combined peak
memory, P3-A persistent pollfd/timer and P3-B recovery optimization.
Correctness/sanitizer suites were not rerun here; PR #24 receipts at `5b761b7`
cover Debug/Release 60/60, targeted ASan+UBSan 17/17, TSan 17/17.


## Reward and block-effort display model

The Overview Performance group presents four derived mining statistics without
adding another panel or any authoritative accounting path:

- **Block reward:** current immutable template's authoritative daemon
  `getblocktemplate.expected_reward` in atomic units divided by Swap's
  1,000,000,000,000 atomic units per XWP (`CRYPTONOTE_DISPLAY_DECIMAL_POINT=12`).
  The template reward is the coinbase output total and therefore **includes the
  transaction fees** of that template, not only the base emission.
  The value travels from the existing bridge template publication into the
  server snapshot as optional `blocks.block_reward_atomic`; fixture/mock
  publications without a reward report `N/A`, never a hardcoded value.
- **Estimated gross XWP per day (`Est. gross/day`):** `86400 / T_block * reward` using the
  unrounded effective pool graph rate and exact template difficulty in the
  existing validated time-to-find model. It is a gross estimate, not actual
  matured earnings, and shows `N/A` when reward, difficulty or effective rate
  is unavailable.
- **Current block effort:** accepted share work normalized by the exact network
  difficulty bound to each share's immutable job
  (`share_difficulty / network_difficulty`), accumulated for the current pool
  round. Changing difficulty therefore accumulates without resetting earlier
  work; job transitions and worker reconnects do not reset it; external network
  blocks (other miners finding blocks) never reset it. Only a new network block
  candidate admitted by this pool completes a round.
- **Average block effort:** arithmetic mean of completed-round effort ratios in
  the current server process. A candidate found by the pool completes a round
  even if it is later orphaned, so orphan/reorg updates do not erase spent
  effort or fabricate a different history. Effort is bounded display-only
  in-memory state with no persistence writes; after a restart with recovered
  prior state, current effort is `N/A` until a new pool block boundary and
  completed-round history is `N/A` until a new round completes (never
  reconstructed by assumption).
- **Known limitation (stale block-finding shares):** a share that solves a
  network block but is answered stale (mining pause, retired job) still goes
  through candidate construction and completes the round, yet its own share work
  is not credited to effort. The omission is one share's difficulty against
  network difficulty and is not compensated or estimated.

Effort values are rendered neutrally; values above 100% are normal
probabilistic behavior, not a fault. The authoritative `Block reward` uses green,
model estimates (including `Est. gross/day`) blue, and detailed source/estimate/round-scope methodology remains in
the N panel. Actual rendered 80/120-column console previews are retained in
`docs/receipts/mp-ui-013/screenshots/`.
