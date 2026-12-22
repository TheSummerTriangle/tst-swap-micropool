// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Swap MicroPool contributors
#include "tst/micropool/graphrate.hpp"
#include "tst/micropool/telemetry.hpp"
#include "test_support.hpp"

#include <cmath>
#include <iostream>
#include <string>

using namespace tst::micropool;

namespace {

bool near(double a, double b, double eps = 1e-9) {
    return std::isfinite(a) && std::isfinite(b) && std::fabs(a - b) <= eps;
}

void test_protocol_grounded_conversions(mp_test::Runner& test) {
    MP_EQ(test, swap_cuckaroo29s_expected_cycle_yield_denominator, 32u);
    MP_CHECK(test, near(cuckaroo29s_graphrate(1.0, 1000), 32.0));
    MP_CHECK(test, near(cuckaroo29s_graphrate(1.0, 500), 64.0));
    MP_CHECK(test, near(cuckaroo29s_graphrate(2.0, 1000), 64.0));
    MP_CHECK(test, near(cuckaroo29s_graphrate(195.7, 152400),
                        32.0 * 195.7 / 152.4));
    MP_EQ(test, cuckaroo29s_graphrate(1.0, 0), 0.0);
    MP_EQ(test, cuckaroo29s_graphrate(-1.0, 1000), 0.0);
    // Elapsed time includes interruptions: doubling the denominator halves
    // the estimated effective rate and doubles the conservative ETTF.
    const double active_rate = cuckaroo29s_graphrate(1.0, 1000);
    const double paused_rate = cuckaroo29s_graphrate(1.0, 2000);
    MP_CHECK(test, near(paused_rate * 2.0, active_rate));
    const long double eta_active =
        cuckaroo29s_estimated_block_seconds(2.0L, active_rate);
    const long double eta_paused =
        cuckaroo29s_estimated_block_seconds(2.0L, paused_rate);
    MP_CHECK(test, near(static_cast<double>(eta_paused),
                        static_cast<double>(eta_active) * 2.0, 1e-9));

    const long double network_2 = cuckaroo29s_network_graphrate(2.0L);
    MP_CHECK(test, std::fabs(static_cast<double>(network_2) - 64.0 / 15.0) < 1e-9);
    const long double network_1e9 = cuckaroo29s_network_graphrate(1000000000.0L);
    MP_CHECK(test, std::fabs(static_cast<double>(network_1e9) -
                             32.0 * 1e9 / 15.0) < 1e-3);
    const long double eta = cuckaroo29s_estimated_block_seconds(2.0L, 13.9);
    MP_CHECK(test, std::fabs(static_cast<double>(eta) - 64.0 / 13.9) < 1e-9);
    MP_EQ(test, cuckaroo29s_network_graphrate(0.0L), 0.0L);
    MP_EQ(test, cuckaroo29s_estimated_block_seconds(2.0L, 0.0), 0.0L);
}

void test_rolling_window_uses_elapsed_time_and_is_bounded(mp_test::Runner& test) {
    RollingGraphrateEstimator rolling(60000, 8);
    MP_CHECK(test, !rolling.observe(1000, 0.0).has_value());
    auto rate = rolling.observe(2000, 1.0);
    MP_CHECK(test, rate.has_value());
    MP_CHECK(test, near(*rate, 32.0));
    // Half a unit of additional work over the two-second available window
    // gives (1.5 * 32 / 2) = 24 g/s.
    rate = rolling.observe(3000, 1.5);
    MP_CHECK(test, rate.has_value());
    MP_CHECK(test, near(*rate, 24.0));
    // A 28-second interruption with no new work stays in the elapsed
    // denominator and dilutes the estimate rather than being ignored.
    rate = rolling.observe(31000, 1.5);
    MP_CHECK(test, rate.has_value());
    MP_CHECK(test, near(*rate, 32.0 * 1.5 / 30.0));
    // When an interruption exceeds the rolling window, old samples expire and
    // there is no optimistic rate until a newer observation exists.
    RollingGraphrateEstimator paused(60000, 8);
    MP_CHECK(test, !paused.observe(1000, 0.0).has_value());
    rate = paused.observe(2000, 1.0);
    MP_CHECK(test, rate.has_value() && near(*rate, 32.0));
    MP_CHECK(test, !paused.observe(70000, 1.0).has_value());
    rate = paused.observe(71000, 1.0);
    MP_CHECK(test, rate.has_value() && near(*rate, 0.0));
    // Boundary: a sample exactly one window old is retained and contributes
    // its full elapsed interval.
    RollingGraphrateEstimator windowed(60000, 8);
    MP_CHECK(test, !windowed.observe(1000, 0.0).has_value());
    rate = windowed.observe(2000, 1.0);
    MP_CHECK(test, rate.has_value() && near(*rate, 32.0));
    rate = windowed.observe(61000, 1.0);
    MP_CHECK(test, rate.has_value() && near(*rate, 32.0 / 60.0));
    // Bound is enforced even with frequent observations.
    RollingGraphrateEstimator bounded(60000, 8);
    (void)bounded.observe(1000, 0.0);
    for (std::uint64_t i = 1; i <= 40; ++i)
        (void)bounded.observe(1000 + i * 250,
                              static_cast<double>(i) * 0.25);
    MP_CHECK(test, bounded.size() <= 8u);
    // Negative work deltas never fabricate a rate.
    RollingGraphrateEstimator bad;
    (void)bad.observe(1000, 2.0);
    MP_CHECK(test, !bad.observe(2000, 1.0).has_value());
    // Non-monotonic elapsed time and decreasing work are rejected.
    RollingGraphrateEstimator reversed;
    (void)reversed.observe(1000, 1.0);
    MP_CHECK(test, !reversed.observe(999, 2.0).has_value());
    // Multiple observations in the same millisecond keep the latest work
    // boundary instead of losing the update.
    RollingGraphrateEstimator same_ms;
    (void)same_ms.observe(1000, 0.0);
    rate = same_ms.observe(2000, 0.5);
    MP_CHECK(test, rate.has_value() && near(*rate, 16.0));
    rate = same_ms.observe(2000, 1.0);
    MP_CHECK(test, rate.has_value() && near(*rate, 32.0));
}

void test_telemetry_roundtrip_for_new_fields(mp_test::Runner& test) {
    PoolTelemetrySnapshot snapshot;
    snapshot.generated_unix_ms = 1790000000000ULL;
    snapshot.graphrate_elapsed_ms = 152400;
    snapshot.credited_graphrate_average = 41.1;
    snapshot.estimated_graphrate_average = 41.1;
    snapshot.rolling_graphrate_average = 42.25;
    snapshot.pool.accepted_work_total = 195.7;
    snapshot.pool.stale_shares = 9;
    snapshot.pool.stale_reasons.expired = 5;
    snapshot.pool.stale_reasons.mining_paused = 2;
    snapshot.pool.stale_reasons.mismatched = 1;
    snapshot.pool.stale_reasons.settlement_failed = 1;
    snapshot.pool.mining_paused = true;
    snapshot.pool.mining_pause_reason = "hot_ledger_capacity";
    snapshot.pool.mining_pause_events = 3;
    snapshot.pool.mining_resume_events = 2;
    snapshot.pool.mining_paused_total_ms = 12000;
    snapshot.pool.current_pause_ms = 500;
    snapshot.pool.resume_job_broadcasts = 2;
    WorkerTelemetry worker;
    worker.session_id = 4;
    worker.login = "worker";
    worker.connected_ms = 1000;
    worker.accepted_work = 1.0;
    worker.credited_graphrate_average = 32.0;
    worker.estimated_graphrate_average = 32.0;
    worker.stale_reasons.expired = 2;
    worker.stale_reasons.height_advanced = 1;
    snapshot.workers.push_back(worker);
    snapshot.network.difficulty = "2";
    snapshot.blocks.block_reward_atomic = 90'000'000'000ULL;
    snapshot.blocks.current_effort_ratio = 0.67;
    snapshot.blocks.average_effort_ratio = 0.98;
    snapshot.blocks.completed_effort_rounds = 4;

    const std::string text = format_pool_telemetry_json(snapshot);
    PoolTelemetrySnapshot parsed;
    std::string error;
    MP_CHECK(test, parse_pool_telemetry_json(text, parsed, error));
    MP_EQ_STRING(test, error, "");
    MP_EQ(test, parsed.schema_version, kPoolTelemetrySchemaVersion);
    MP_EQ(test, parsed.graphrate_elapsed_ms, 152400u);
    MP_EQ(test, parsed.graphrate_rolling_window_ms,
          swap_graphrate_rolling_window_ms);
    MP_EQ_STRING(test, parsed.graphrate_units, "graphs_per_second");
    MP_EQ(test, parsed.graphrate_cycle_yield_denominator, 32u);
    MP_EQ_STRING(test, parsed.graphrate_source,
                 "pool_settled_accepted_share_estimate");
    MP_CHECK(test, parsed.graphrate_basis.find("estimated effective") !=
                       std::string::npos);
    MP_CHECK(test, parsed.graphrate_basis.find("elapsed time") !=
                       std::string::npos);
    MP_CHECK(test, near(parsed.credited_graphrate_average, 41.1));
    MP_CHECK(test, near(parsed.estimated_graphrate_average, 41.1));
    MP_CHECK(test, parsed.rolling_graphrate_average.has_value() &&
                        near(*parsed.rolling_graphrate_average, 42.25));
    MP_CHECK(test, near(parsed.pool.accepted_work_total, 195.7));
    MP_CHECK(test, parsed.blocks.block_reward_atomic ==
                       std::optional<std::uint64_t>{90'000'000'000ULL});
    MP_CHECK(test, parsed.blocks.current_effort_ratio.has_value() &&
                       near(*parsed.blocks.current_effort_ratio, 0.67));
    MP_CHECK(test, parsed.blocks.average_effort_ratio.has_value() &&
                       near(*parsed.blocks.average_effort_ratio, 0.98));
    MP_EQ(test, parsed.blocks.completed_effort_rounds, 4u);
    MP_EQ(test, parsed.pool.stale_reasons.expired, 5u);
    MP_EQ(test, parsed.pool.stale_reasons.mining_paused, 2u);
    MP_EQ(test, parsed.pool.stale_reasons.mismatched, 1u);
    MP_EQ(test, parsed.pool.stale_reasons.settlement_failed, 1u);
    MP_CHECK(test, parsed.pool.mining_paused);
    MP_EQ_STRING(test, parsed.pool.mining_pause_reason, "hot_ledger_capacity");
    MP_EQ(test, parsed.pool.mining_pause_events, 3u);
    MP_EQ(test, parsed.pool.mining_resume_events, 2u);
    MP_EQ(test, parsed.pool.mining_paused_total_ms, 12000u);
    MP_EQ(test, parsed.pool.current_pause_ms, 500u);
    MP_EQ(test, parsed.pool.resume_job_broadcasts, 2u);
    MP_EQ(test, parsed.workers.size(), 1u);
    if (!parsed.workers.empty()) {
        const auto& w = parsed.workers[0];
        MP_EQ(test, w.connected_ms, 1000u);
        MP_CHECK(test, near(w.accepted_work, 1.0));
        MP_CHECK(test, near(w.credited_graphrate_average, 32.0));
        MP_CHECK(test, near(w.estimated_graphrate_average, 32.0));
        MP_EQ(test, w.stale_reasons.expired, 2u);
        MP_EQ(test, w.stale_reasons.height_advanced, 1u);
    }
    // Older snapshots without additive fields keep their legacy values.
    PoolTelemetrySnapshot legacy;
    MP_CHECK(test, parse_pool_telemetry_json(
        R"J({"schema_version":1,"pool":{"uptime_ms":1,"connections_total":0,"connections_active":0,"authenticated_sessions":0,"login_ok":0,"login_rejected":0,"auth_timeouts":0,"idle_timeouts":0,"jobs_issued":0,"job_broadcasts":0,"jobs_expired":0,"jobs_invalidated":0,"accepted_shares":0,"rejected_shares":0,"stale_shares":0,"timestamp_predecessor_credits":0,"duplicate_submissions":0,"mismatched_submissions":0,"verification_limited":0,"verification_deferred":0,"transport_errors":0,"protocol_errors":0,"queue_saturation":0,"template_admissions":0,"template_rejections":0,"template_publications":0,"template_refreshes":0,"template_reorganizations":0,"template_unavailable":0,"template_expired":0,"authoritative_tip_changes":0,"accepted_work_total":1,"share_latency_samples":0,"share_latency_last_ns":0,"share_latency_avg_ns":0,"share_latency_p95_ns":0,"share_latency_max_ns":0},"workers":[{"session_id":1,"login":"legacy","connected":true,"fixed_difficulty":"1","connected_ms":1000,"jobs_issued":1,"accepted_shares":1,"rejected_shares":0,"stale_shares":0,"duplicate_submissions":0,"mismatched_submissions":0,"accepted_work":1.0,"estimated_graphrate_average":0.5}],"blocks":{},"persistence":{},"graphrate":{"estimated_average":1.5,"source":"pool_verified_share_estimate","basis":"accepted share difficulties / process uptime"},"network":{"difficulty":"2"}})J", legacy, error));
    MP_EQ(test, legacy.schema_version, kPoolTelemetrySchemaVersion);
    // Legacy schema-v1 rates are share-difficulty per legacy window; convert
    // them with the consensus cycle yield rather than reinterpreting as g/s.
    MP_CHECK(test, near(legacy.estimated_graphrate_average, 48.0));
    MP_CHECK(test, near(legacy.credited_graphrate_average, 48.0));
    MP_EQ_STRING(test, legacy.graphrate_units, "graphs_per_second");
    MP_EQ(test, legacy.graphrate_cycle_yield_denominator, 32u);
    MP_CHECK(test, legacy.graphrate_basis.find("legacy schema v1") !=
                       std::string::npos);
    MP_EQ(test, legacy.graphrate_elapsed_ms, 0u);
    MP_EQ(test, legacy.pool.stale_reasons.expired, 0u);
    MP_CHECK(test, !legacy.blocks.block_reward_atomic.has_value());
    MP_CHECK(test, !legacy.blocks.current_effort_ratio.has_value());
    MP_CHECK(test, !legacy.blocks.average_effort_ratio.has_value());
    MP_EQ(test, legacy.blocks.completed_effort_rounds, 0u);
    MP_EQ(test, legacy.workers.size(), 1u);
    if (!legacy.workers.empty()) {
        MP_CHECK(test, near(legacy.workers[0].estimated_graphrate_average, 16.0));
        MP_CHECK(test, near(legacy.workers[0].credited_graphrate_average, 16.0));
    }
    // Unsupported/newer schema versions still fail closed.
    PoolTelemetrySnapshot rejected;
    MP_CHECK(test, !parse_pool_telemetry_json(
        R"({"schema_version":99,"pool":{},"blocks":{},"persistence":{},"network":{}})",
        rejected, error));
}

void test_block_effort_tracker(mp_test::Runner& test) {
    // No work yet: current round is explicitly 0%, completed average N/A.
    BlockEffortTracker fresh;
    MP_CHECK(test, fresh.current_effort_ratio().has_value());
    MP_EQ(test, *fresh.current_effort_ratio(), 0.0);
    MP_CHECK(test, !fresh.average_effort_ratio().has_value());
    MP_EQ(test, fresh.completed_rounds(), 0u);

    // Accepted share work is normalized by the job network difficulty. A
    // difficulty change accumulates without resetting the current round.
    fresh.record_accepted_share(1.0, 2.0);
    MP_CHECK(test, near(*fresh.current_effort_ratio(), 0.5));
    fresh.record_accepted_share(1.0, 4.0);
    MP_CHECK(test, near(*fresh.current_effort_ratio(), 0.75));
    // Invalid/non-positive difficulty or work is ignored (never fabricated).
    fresh.record_accepted_share(1.0, 0.0);
    fresh.record_accepted_share(0.0, 2.0);
    MP_CHECK(test, near(*fresh.current_effort_ratio(), 0.75));

    // Completing a pool round records its effort and starts a new round.
    fresh.complete_pool_round();
    MP_CHECK(test, near(*fresh.current_effort_ratio(), 0.0));
    MP_CHECK(test, near(*fresh.average_effort_ratio(), 0.75));
    MP_EQ(test, fresh.completed_rounds(), 1u);

    // Over-100% effort is normal and remains an exact neutral ratio.
    fresh.record_accepted_share(5.0, 2.0);
    fresh.complete_pool_round();
    MP_CHECK(test, near(*fresh.average_effort_ratio(), (0.75 + 2.5) / 2.0));
    MP_EQ(test, fresh.completed_rounds(), 2u);
    MP_CHECK(test, fresh.current_effort_ratio().has_value());
    MP_EQ(test, *fresh.current_effort_ratio(), 0.0);
    // After completion with no accepted work the new round stays empty.
    fresh.complete_pool_round();
    MP_EQ(test, fresh.completed_rounds(), 2u);

    // Restart boundary: recovered prior state makes the current round unknown
    // and completed history is not reconstructed. A new pool block resumes
    // tracking from a clean known round without inventing a completed round.
    BlockEffortTracker restarted(false);
    MP_CHECK(test, !restarted.current_effort_ratio().has_value());
    MP_CHECK(test, !restarted.average_effort_ratio().has_value());
    restarted.record_accepted_share(1.0, 2.0);
    MP_CHECK(test, !restarted.current_effort_ratio().has_value());
    restarted.complete_pool_round();
    MP_EQ(test, restarted.completed_rounds(), 0u);
    MP_CHECK(test, !restarted.average_effort_ratio().has_value());
    restarted.record_accepted_share(1.0, 2.0);
    MP_CHECK(test, near(*restarted.current_effort_ratio(), 0.5));
    restarted.complete_pool_round();
    MP_EQ(test, restarted.completed_rounds(), 1u);
    MP_CHECK(test, near(*restarted.average_effort_ratio(), 0.5));
}

} // namespace

int main() {
    mp_test::Runner test("mp-graphrate-tests");
    try {
        test_protocol_grounded_conversions(test);
        test_rolling_window_uses_elapsed_time_and_is_bounded(test);
        test_telemetry_roundtrip_for_new_fields(test);
        test_block_effort_tracker(test);
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << error.what() << '\n';
        return 1;
    }
    return test.finish();
}
