// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Swap MicroPool contributors
#pragma once

#include "tst/micropool/chain_rules.hpp"

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <optional>

namespace tst::micropool {

// Protocol-grounded Cuckaroo29s estimated effective graphrate conversion.
// `work` is the sum of uniquely settled accepted share difficulties and
// `elapsed_ms` is elapsed observation time including pauses, idle time and
// interruptions. The result is an estimated effective rate, not measured
// solver throughput, and is never used for proof, share-credit or consensus
// authority.
inline double cuckaroo29s_graphrate(double work, std::uint64_t elapsed_ms) {
    if (!(elapsed_ms > 0) || !std::isfinite(work) || work < 0.0) return 0.0;
    const double elapsed_s = static_cast<double>(elapsed_ms) / 1000.0;
    if (!(elapsed_s > 0.0)) return 0.0;
    const double rate =
        static_cast<double>(swap_cuckaroo29s_expected_cycle_yield_denominator) *
        work / elapsed_s;
    return std::isfinite(rate) ? rate : 0.0;
}

inline long double cuckaroo29s_network_graphrate(long double difficulty) {
    if (!std::isfinite(difficulty) || difficulty <= 0.0L) return 0.0L;
    return difficulty *
           static_cast<long double>(
               swap_cuckaroo29s_expected_cycle_yield_denominator) /
           static_cast<long double>(swap_difficulty_target_seconds);
}

inline long double cuckaroo29s_estimated_block_seconds(long double difficulty,
                                                       double pool_graphrate) {
    if (!std::isfinite(difficulty) || difficulty <= 0.0L ||
        !std::isfinite(pool_graphrate) || pool_graphrate <= 0.0)
        return 0.0L;
    const long double seconds =
        difficulty *
        static_cast<long double>(
            swap_cuckaroo29s_expected_cycle_yield_denominator) /
        static_cast<long double>(pool_graphrate);
    return std::isfinite(seconds) ? seconds : 0.0L;
}

// Bounded rolling estimator over elapsed monotonic time. Observations are the
// cumulative uniquely settled accepted work and a monotonic elapsed timestamp.
// Pauses and interruptions advance the window: they remain in the denominator
// and can dilute or expire earlier observations instead of being ignored.
// Pruning retains at most the configured window and a fixed sample bound.
class RollingGraphrateEstimator {
public:
    explicit RollingGraphrateEstimator(
        std::uint64_t window_ms = swap_graphrate_rolling_window_ms,
        std::size_t max_samples = 4096)
        : window_ms_(window_ms), max_samples_(max_samples) {}

    std::optional<double> observe(std::uint64_t monotonic_ms,
                                  double total_work) {
        if (!std::isfinite(total_work) || total_work < 0.0) return std::nullopt;
        if (!samples_.empty()) {
            const Sample& back = samples_.back();
            if (monotonic_ms < back.monotonic_ms) return std::nullopt;
            if (total_work < back.total_work) return std::nullopt;
            if (monotonic_ms == back.monotonic_ms) {
                // Multiple observations in the same elapsed millisecond keep
                // one boundary sample so the accumulated work is not lost.
                samples_.back().total_work = total_work;
            } else {
                if (samples_.size() >= max_samples_) samples_.pop_front();
                samples_.push_back(Sample{monotonic_ms, total_work});
            }
        } else {
            samples_.push_back(Sample{monotonic_ms, total_work});
        }
        // The rolling window is measured in elapsed monotonic milliseconds,
        // the same coordinate used by the denominator. Paused/idle time
        // advances the window and evicts old samples.
        while (samples_.size() > 1 &&
               samples_.back().monotonic_ms > window_ms_ &&
               samples_.front().monotonic_ms <
                   samples_.back().monotonic_ms - window_ms_)
            samples_.pop_front();
        if (samples_.size() < 2) return std::nullopt;
        const Sample& base = samples_.front();
        const Sample& current = samples_.back();
        if (current.monotonic_ms <= base.monotonic_ms)
            return std::nullopt;
        const double delta_work = current.total_work - base.total_work;
        if (!std::isfinite(delta_work) || delta_work < 0.0) return std::nullopt;
        return cuckaroo29s_graphrate(delta_work,
                                     current.monotonic_ms - base.monotonic_ms);
    }

    std::size_t size() const noexcept { return samples_.size(); }
    void reset() noexcept { samples_.clear(); }

private:
    struct Sample {
        std::uint64_t monotonic_ms = 0;
        double total_work = 0.0;
    };
    std::uint64_t window_ms_ = swap_graphrate_rolling_window_ms;
    std::size_t max_samples_ = 4096;
    std::deque<Sample> samples_;
};

// Display-only block-effort accumulation. Accepted share work is normalized by
// the exact network difficulty bound to that share's job, so difficulty
// changes accumulate without resetting the current pool round. A round is
// completed only when this pool records a new network block candidate; network
// height/tip changes caused by other miners never reset it. Completed-round
// effort includes pool-found candidates even if they are later orphaned.
// Effort history is process-local only: after a restart with recovered prior
// state the current round is unknown until a new pool block completes it, and
// completed-round history is never reconstructed.
class BlockEffortTracker {
public:
    explicit BlockEffortTracker(bool current_round_known = true) noexcept
        : current_known_(current_round_known) {}

    void mark_current_round_unknown() noexcept {
        current_known_ = false;
        current_ratio_ = 0.0L;
        current_has_work_ = false;
    }

    void record_accepted_share(double share_difficulty,
                               double network_difficulty) noexcept {
        if (!current_known_ || !std::isfinite(share_difficulty) ||
            !std::isfinite(network_difficulty) || share_difficulty <= 0.0 ||
            network_difficulty <= 0.0)
            return;
        const long double ratio = static_cast<long double>(share_difficulty) /
                                  static_cast<long double>(network_difficulty);
        if (!std::isfinite(ratio) || ratio <= 0.0L) return;
        const long double next = current_ratio_ + ratio;
        if (!std::isfinite(next)) return;
        current_ratio_ = next;
        current_has_work_ = true;
    }

    void complete_pool_round() noexcept {
        if (current_known_ && current_has_work_) {
            const long double next = completed_sum_ + current_ratio_;
            if (std::isfinite(next)) {
                completed_sum_ = next;
                ++completed_rounds_;
            }
        }
        // After any pool block boundary, tracking resumes for a new round even
        // if the prior round total was unknown after a restart.
        current_known_ = true;
        current_ratio_ = 0.0L;
        current_has_work_ = false;
    }

    std::optional<double> current_effort_ratio() const noexcept {
        if (!current_known_) return std::nullopt;
        return static_cast<double>(current_ratio_);
    }

    std::optional<double> average_effort_ratio() const noexcept {
        if (completed_rounds_ == 0u) return std::nullopt;
        return static_cast<double>(completed_sum_) /
               static_cast<double>(completed_rounds_);
    }

    std::uint64_t completed_rounds() const noexcept { return completed_rounds_; }

private:
    bool current_known_ = true;
    bool current_has_work_ = false;
    long double current_ratio_ = 0.0L;
    long double completed_sum_ = 0.0L;
    std::uint64_t completed_rounds_ = 0;
};

} // namespace tst::micropool
