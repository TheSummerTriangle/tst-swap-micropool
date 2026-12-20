<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# Observatory integration design

## Existing TST Miner boundary (read-only reference)

From `TheSummerTriangle/tst-miner` @ `f5836179886703455641c0174c56add6f9d9b5cf` `docs/OBSERVATORY.md`:

- Observatory is opt-in (`--monitor-port`, omitted by default). Listener binds **IPv4 `127.0.0.1` only**, never LAN/remote. No proxy/off-host forwarding is permitted.
- `GET /v1/telemetry` returns UTF-8 JSON with `schema_version: 1`, `Cache-Control: no-store`; `HEAD` returns corresponding headers. Other paths return 404; mutation methods return 405.
- Requests with an origin, non-loopback Host or nonempty body are refused; no CORS. Request header budget 4096 bytes, 8-connection backlog, 750 ms I/O deadline; one request at a time, no streaming state.
- Responses exclude pool addresses, logins, credentials, proofs and raw protocol frames.
- Contract distinguishes counters/rates/null values; worker telemetry includes solver/useful graph throughput, job-switch losses, shares accepted/rejected/pool-stale/local-stale/lost, pool connection/round-trip state, board power/energy/efficiency/temperature/clocks/VRAM where available, Guardian/watchdog state and source-attributed per-device fields. Clients must tolerate unknown keys/state strings in v1; semantic/unit changes require a new API version.
- `docs/OBSERVATORY.md` explicitly states a MicroPool or coordinator extension should supply a distinct source with declared units and sampling boundaries and preserve v1 semantics or add optional fields/version.

## TST Swap MicroPool future integration (MP-008; not implemented in MP-001)

MP-001 adds no telemetry endpoint and makes no miner changes. Design constraints for MP-008:

1. **Preserve loopback-only boundary.** A future pool monitor API must be opt-in, bind literal IPv4 `127.0.0.1` by default/only, enforce Host/origin/method/body limits, no CORS and no remote proxy of TST Miner's current endpoint. Do not expose or proxy the miner's monitoring endpoint remotely.
2. **Distinct sources.** Pool telemetry must identify source (`"pool"` vs `"miner"`/advisory), units and sampling boundaries. Preserve v1 semantics where shared; add optional fields or a separately versioned pool payload rather than redefining worker v1 meanings.
3. **Separate pool-verified statistics from miner-reported data.**
   - **Pool-verified (authoritative for proof/block decisions):** exact job generation/wire identity, accepted/stale/rejected/lost shares after independent CPU verification, duplicate/expired/superseded classifications, block lifecycle state (accepted/unknown/confirmed/orphaned/matured), template/bridge latencies, pool job broadcast timings, verifier durations, chain confirmation evidence, pool resource counters. These are derived from pool state and receipts.
   - **Miner-reported/advisory:** solver graph rate, useful graph rate, pool-estimated graph rate (if computed by pool from verified shares/difficulty, label derivation clearly), GPU power/energy/efficiency, temperatures, device clocks, miner-side accepted/stale/rejected/lost counters, job-switch losses, Guardian state, Watchdog state. These must be marked as miner-reported, sampled at miner publication time, and may be stale/absent (`null`).
4. **No authority leak.** Miner-reported data must never determine proof validity, share acceptance, block eligibility, difficulty or job assignment. A miner reporting "verified" or inflated graph rate cannot affect pool proof decisions or appear as pool-verified acceptance.
5. **Timestamps/units.** Pool events carry monotonic durations for local latencies and synchronized wall-clock timestamps for cross-host alignment; miner samples include worker uptime/publication time and explicit source/device identity. Missing sensors are `null`, never zero.
6. **Privacy.** No pool endpoint/login credentials, proof material, raw pool error strings or wallet identity in telemetry. No cloud upload.
7. **Compatibility.** Clients tolerate unknown optional keys; semantic/unit changes require new API version. Keep miner's existing endpoint unchanged; MicroPool reads/combines only under operator-configured local policy in a later approved phase.

## MP-001 status

Design only. No telemetry code, endpoint, miner changes or Observatory deployment exists in MP-001. MP-008 implementation and live overhead qualification require separate supervisor approval.
