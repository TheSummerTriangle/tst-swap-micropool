// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Swap MicroPool contributors
#include "tst/micropool/config_file.hpp"
#include "tst/micropool/console.hpp"
#include "tst/micropool/telemetry.hpp"
#include "test_support.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>

using namespace tst::micropool;
using namespace tst::micropool::console;

namespace {

std::size_t display_width(std::string_view line) {
    std::size_t width = 0;
    for (std::size_t i = 0; i < line.size();) {
        const auto c = static_cast<unsigned char>(line[i]);
        if (c == 0x1b && i + 1 < line.size() && line[i + 1] == '[') {
            i += 2;
            while (i < line.size()) {
                const auto end = static_cast<unsigned char>(line[i++]);
                if (end >= 0x40 && end <= 0x7e) break;
            }
            continue;
        }
        if ((c & 0xc0) != 0x80 && c != '\r') ++width;
        ++i;
    }
    return width;
}

bool has_high_byte(std::string_view text) {
    for (const char raw : text) {
        const auto c = static_cast<unsigned char>(raw);
        if (c >= 128) return true;
    }
    return false;
}

std::size_t count_occurrences(std::string_view text, std::string_view needle) {
    std::size_t count = 0;
    std::size_t position = 0;
    while ((position = text.find(needle, position)) != std::string_view::npos) {
        ++count;
        position += needle.size();
    }
    return count;
}

bool contains_colored(std::string_view text, std::string_view rgb,
                      std::string_view needle) {
    const std::string span = "\033[38;2;" + std::string(rgb) + "m" +
                             std::string(needle) + "\033[0m";
    return text.find(span) != std::string_view::npos;
}

bool line_contains_both(std::string_view text, std::string_view first,
                        std::string_view second) {
    std::size_t start = 0;
    while (start <= text.size()) {
        const auto end = text.find('\n', start);
        const auto line = text.substr(
            start, end == std::string_view::npos ? std::string_view::npos : end - start);
        if (line.find(first) != std::string_view::npos &&
            line.find(second) != std::string_view::npos)
            return true;
        if (end == std::string_view::npos) break;
        start = end + 1;
    }
    return false;
}

bool contains_line_wider_than(std::string_view text, unsigned width) {
    std::size_t start = 0;
    while (start <= text.size()) {
        const auto newline = text.find('\n', start);
        const auto line = text.substr(
            start, newline == std::string_view::npos ? std::string_view::npos : newline - start);
        if (display_width(line) > width) return true;
        if (newline == std::string_view::npos) break;
        start = newline + 1;
    }
    return false;
}

std::string read_file(const std::string& path) {
    std::ifstream input(path, std::ios::binary);
    std::ostringstream out;
    out << input.rdbuf();
    return out.str();
}

Options ascii_options(unsigned width) {
    Options options;
    options.width = width;
    options.color = false;
    options.unicode = false;
    return options;
}

} // namespace

int main(int argc, char** argv) {
    mp_test::Runner test("mp-console-tests");
    if (argc < 3) {
        std::cerr << "usage: mp-console-tests SNAPSHOT_FIXTURE WIZARD_CONFIG\n";
        return 2;
    }
    const std::string snapshot_path = argv[1];
    const std::string wizard_config_path = argv[2];

    PoolTelemetrySnapshot snapshot;
    std::string error;
    const std::string snapshot_text = read_file(snapshot_path);
    MP_CHECK(test, !snapshot_text.empty());
    MP_CHECK(test, parse_pool_telemetry_json(snapshot_text, snapshot, error));
    MP_EQ_STRING(test, error, "");
    MP_CHECK(test, snapshot.mock);
    MP_CHECK(test, !snapshot.live_isolated);
    MP_EQ(test, snapshot.workers.size(), 2u);
    MP_EQ(test, snapshot.pool.accepted_shares, 196u);
    MP_EQ_STRING(test, snapshot.workers[0].login, "cpu-ref-a.1");
    MP_EQ(test, snapshot.blocks.confirmed_blocks, 1u);
    MP_EQ(test, snapshot.blocks.candidates.size(), 2u);
    MP_EQ_STRING(test, snapshot.blocks.candidates[0].state, "confirmed");
    MP_CHECK(test, snapshot.daemon.present);
    MP_EQ_STRING(test, snapshot.daemon.state, "ready");
    MP_CHECK(test, snapshot.persistence.enabled && snapshot.persistence.healthy);
    MP_EQ_STRING(test, snapshot.network.difficulty, "1000000000");
    MP_CHECK(test, snapshot.network.height && *snapshot.network.height == 16276122u);
    MP_EQ(test, snapshot.snapshot_interval_ms, 1000u);
    MP_CHECK(test, snapshot.process.cpu_percent && *snapshot.process.cpu_percent > 0.0);
    MP_CHECK(test, snapshot.process.resident_bytes &&
                     *snapshot.process.resident_bytes == 24117248u);
    MP_EQ(test, snapshot.capacity.max_connections, 64u);
    MP_EQ(test, snapshot.capacity.max_authenticated_sessions, 32u);
    MP_CHECK(test, snapshot.workers[0].last_activity_age_ms &&
                     *snapshot.workers[0].last_activity_age_ms == 1200u);
    MP_EQ(test, snapshot.pool.share_latency_samples, 196u);
    MP_EQ(test, snapshot.pool.share_latency_p95_ns, 980000u);
    MP_CHECK(test, snapshot.blocks.candidates[0].discovered_unix_ms.has_value());

    // Formatting round-trip preserves the shared telemetry model.
    PoolTelemetrySnapshot roundtrip;
    auto with_reason = snapshot;
    with_reason.daemon.sync_reason = "missing_peers";
    with_reason.daemon.outgoing_connections = 0;
    with_reason.daemon.incoming_connections = 0;
    MP_CHECK(test, parse_pool_telemetry_json(format_pool_telemetry_json(with_reason),
                                             roundtrip, error));
    MP_EQ_STRING(test, roundtrip.daemon.sync_reason, "missing_peers");
    MP_EQ(test, roundtrip.daemon.outgoing_connections, 0u);
    MP_CHECK(test, parse_pool_telemetry_json(format_pool_telemetry_json(snapshot),
                                             roundtrip, error));
    MP_EQ_STRING(test, roundtrip.mode, snapshot.mode);
    MP_EQ(test, roundtrip.workers.size(), snapshot.workers.size());
    MP_EQ(test, roundtrip.pool.accepted_shares, snapshot.pool.accepted_shares);
    MP_EQ_STRING(test, roundtrip.blocks.candidates[0].block_hash,
                 snapshot.blocks.candidates[0].block_hash);
    MP_CHECK(test, roundtrip.daemon.present && roundtrip.daemon.synchronized);
    MP_EQ(test, roundtrip.network.difficulty, snapshot.network.difficulty);
    MP_CHECK(test, roundtrip.graphrate_elapsed_ms == snapshot.graphrate_elapsed_ms);
    MP_CHECK(test, roundtrip.credited_graphrate_average > 0.0);
    MP_CHECK(test, roundtrip.workers[0].connected_ms == snapshot.workers[0].connected_ms);
    MP_CHECK(test, roundtrip.pool.stale_reasons.expired ==
                       snapshot.pool.stale_reasons.expired);
    MP_CHECK(test, !snapshot.blocks.unresolved_reconciliation_failures.has_value());
    MP_CHECK(test, !roundtrip.blocks.unresolved_reconciliation_failures.has_value());

    // Historical cumulative errors stay diagnostic; only the live unresolved
    // gauge drives the concise pending-recheck status, and legacy snapshots
    // without the additive field keep their cumulative red fallback.
    PoolTelemetrySnapshot history = snapshot;
    history.blocks.reconciliation_errors = 12;
    history.blocks.unresolved_reconciliation_failures = 0;
    const auto history_home = strip_ansi(render_panel('H', history, ascii_options(80)));
    MP_CHECK(test, history_home.find("pending rechecks") == std::string::npos);
    MP_CHECK(test, history_home.find("unresolved reconciliation errors") ==
                       std::string::npos);
    Options detailed_console = ascii_options(80);
    detailed_console.compact = false;
    detailed_console.verbosity = 2;
    const auto history_detailed =
        strip_ansi(render_panel('N', history, detailed_console));
    MP_CHECK(test, line_contains_both(history_detailed, "Pending rechecks", "0"));
    MP_CHECK(test, line_contains_both(history_detailed, "Reconcile errors", "12"));

    history.blocks.unresolved_reconciliation_failures = 3;
    const auto unresolved_home =
        strip_ansi(render_panel('H', history, ascii_options(80)));
    MP_CHECK(test, line_contains_both(unresolved_home, "Reconciliation",
                                      "3 pending rechecks"));
    MP_CHECK(test, unresolved_home.find("unresolved reconciliation errors") ==
                       std::string::npos);
    const auto unresolved_summary =
        strip_ansi(render_summary(history, ascii_options(80)));
    MP_CHECK(test, line_contains_both(unresolved_summary, "Reconciliation",
                                      "3 pending rechecks"));
    const auto unresolved_blocks =
        strip_ansi(render_panel('B', history, ascii_options(80)));
    MP_CHECK(test, line_contains_both(unresolved_blocks, "Reconciliation",
                                      "3 pending rechecks"));
    const auto unresolved_detailed =
        strip_ansi(render_panel('N', history, detailed_console));
    MP_CHECK(test, line_contains_both(unresolved_detailed, "Reconcile errors", "12"));
    MP_CHECK(test, line_contains_both(unresolved_detailed, "Pending rechecks", "3"));

    Options color_console = ascii_options(80);
    color_console.color = true;
    const auto colored_unresolved = render_summary(history, color_console);
    MP_CHECK(test, contains_colored(colored_unresolved, "249;226;175",
                                    "3 pending rechecks"));
    MP_CHECK(test, !contains_colored(colored_unresolved, "243;139;168",
                                     "3 pending rechecks"));
    PoolTelemetrySnapshot genuine_failure = history;
    genuine_failure.blocks.eligibility_failures = 2;
    const auto colored_genuine = render_summary(genuine_failure, color_console);
    MP_CHECK(test, contains_colored(colored_genuine, "243;139;168",
                                    "2 eligibility failures"));
    MP_CHECK(test, !contains_colored(colored_genuine, "249;226;175",
                                     "2 eligibility failures"));
    genuine_failure.blocks.candidates.front().eligibility_failed = true;
    genuine_failure.blocks.candidates.front().last_eligibility_failure =
        "fixture eligibility reason";
    const auto reason_detailed =
        strip_ansi(render_panel('N', genuine_failure, detailed_console));
    MP_CHECK(test, line_contains_both(reason_detailed, "Failure reasons",
                                      "fixture eligibility reason"));
    MP_CHECK(test, line_contains_both(reason_detailed, "Eligibility failures", "2"));

    // Live eligibility gauge: historical cumulative failures stay in `N`, but
    // only current failures warn. Snapshots without the gauge keep the old
    // cumulative warning covered above.
    PoolTelemetrySnapshot live_eligibility = genuine_failure;
    live_eligibility.blocks.current_eligibility_failures = 0;
    for (const char key : {'H', 'B'}) {
        const auto rendered = strip_ansi(
            render_panel(key, live_eligibility, ascii_options(80)));
        MP_CHECK(test, rendered.find("eligibility failures") == std::string::npos);
    }
    const auto live_idle =
        strip_ansi(render_summary(live_eligibility, ascii_options(80)));
    MP_CHECK(test, live_idle.find("eligibility failures") == std::string::npos);
    const auto live_idle_detail =
        strip_ansi(render_panel('N', live_eligibility, detailed_console));
    MP_CHECK(test, line_contains_both(live_idle_detail, "Eligibility failures", "2"));
    MP_CHECK(test, line_contains_both(live_idle_detail, "Eligibility pending", "0"));
    MP_CHECK(test, line_contains_both(live_idle_detail, "Eligibility errors", "0"));
    // Cumulative history is not red once the live gauge exists.
    MP_CHECK(test, !contains_colored(
                       render_panel('N', live_eligibility, [&] {
                           Options o = detailed_console;
                           o.color = true;
                           return o;
                       }()),
                       "243;139;168", "2"));
    // MP-REL-002R1: a normal deferral (no genuine subset) is a yellow pending
    // count, never red.
    live_eligibility.blocks.current_eligibility_failures = 1;
    for (const char key : {'H', 'B'}) {
        const auto rendered = strip_ansi(
            render_panel(key, live_eligibility, ascii_options(80)));
        MP_CHECK(test, line_contains_both(rendered, "Eligibility", "1 pending"));
        MP_CHECK(test, rendered.find("eligibility failures") == std::string::npos);
    }
    const auto live_active =
        strip_ansi(render_summary(live_eligibility, ascii_options(80)));
    MP_CHECK(test, line_contains_both(live_active, "Eligibility", "1 pending"));
    MP_CHECK(test, live_active.find("eligibility failures") == std::string::npos);
    const auto live_pending_colored =
        render_summary(live_eligibility, color_console);
    MP_CHECK(test, contains_colored(live_pending_colored, "249;226;175", "1 pending"));
    MP_CHECK(test, !contains_colored(live_pending_colored, "243;139;168", "1 pending"));
    const auto live_active_detail =
        strip_ansi(render_panel('N', live_eligibility, detailed_console));
    MP_CHECK(test, line_contains_both(live_active_detail, "Eligibility failures", "2"));
    MP_CHECK(test, line_contains_both(live_active_detail, "Eligibility pending", "1"));
    MP_CHECK(test, line_contains_both(live_active_detail, "Eligibility errors", "0"));
    // Failure reasons for pending-only deferrals are yellow; red once any
    // genuine failure is present.
    {
        Options colored_detail = detailed_console;
        colored_detail.color = true;
        MP_CHECK(test, contains_colored(
                           render_panel('N', live_eligibility, colored_detail),
                           "249;226;175", "fixture eligibility reason"));
    }

    // Genuine subset: red, excluded from the yellow pending count.
    {
        PoolTelemetrySnapshot split = live_eligibility;
        split.blocks.current_eligibility_failures = 3;
        split.blocks.genuine_eligibility_failures = 1;
        for (const char key : {'H', 'B'}) {
            const auto rendered =
                strip_ansi(render_panel(key, split, ascii_options(80)));
            MP_CHECK(test, line_contains_both(rendered, "Eligibility", "2 pending"));
            MP_CHECK(test, line_contains_both(rendered, "Warning",
                                              "1 eligibility failures"));
        }
        const auto split_colored = render_summary(split, color_console);
        MP_CHECK(test, contains_colored(split_colored, "249;226;175", "2 pending"));
        MP_CHECK(test, contains_colored(split_colored, "243;139;168",
                                        "1 eligibility failures"));
        MP_CHECK(test, !contains_colored(split_colored, "243;139;168", "2 pending"));
        const auto split_detail =
            strip_ansi(render_panel('N', split, detailed_console));
        MP_CHECK(test, line_contains_both(split_detail, "Eligibility pending", "2"));
        MP_CHECK(test, line_contains_both(split_detail, "Eligibility errors", "1"));
        Options colored_detail = detailed_console;
        colored_detail.color = true;
        MP_CHECK(test, contains_colored(render_panel('N', split, colored_detail),
                                        "243;139;168", "fixture eligibility reason"));
        // An over-large genuine subset is clamped to the aggregate.
        split.blocks.genuine_eligibility_failures = 99;
        const auto clamped = strip_ansi(render_summary(split, ascii_options(80)));
        MP_CHECK(test, line_contains_both(clamped, "Warning", "3 eligibility failures"));
        MP_CHECK(test, clamped.find("pending") == std::string::npos ||
                           clamped.find("Eligibility") == std::string::npos);
        PoolTelemetrySnapshot parsed_split;
        split.blocks.genuine_eligibility_failures = 1;
        MP_CHECK(test, parse_pool_telemetry_json(format_pool_telemetry_json(split),
                                                 parsed_split, error));
        MP_CHECK(test, parsed_split.blocks.genuine_eligibility_failures ==
                           std::optional<std::uint64_t>{1u});
    }

    // Narrow terminals: the pending condition keeps its label, never widens
    // the rendering (strict limit from 30 columns; at the 20-column floor the
    // pre-existing layout minimum is the bound) and stays yellow.
    {
        const auto max_line_width = [](std::string_view text) {
            std::size_t widest = 0;
            std::size_t start = 0;
            while (start < text.size()) {
                const auto end = text.find('\n', start);
                const auto line = text.substr(
                    start, end == std::string_view::npos ? std::string_view::npos
                                                          : end - start);
                widest = std::max(widest, display_width(line));
                if (end == std::string_view::npos) break;
                start = end + 1;
            }
            return widest;
        };
        PoolTelemetrySnapshot quiet = live_eligibility;
        quiet.blocks.current_eligibility_failures = 0;
        for (const unsigned width : {20u, 30u, 40u, 60u}) {
            Options narrow = ascii_options(width);
            for (const char key : {'H', 'B'}) {
                const auto rendered =
                    strip_ansi(render_panel(key, live_eligibility, narrow));
                const auto baseline = strip_ansi(render_panel(key, quiet, narrow));
                MP_CHECK(test, max_line_width(rendered) <=
                                   std::max<std::size_t>(width, max_line_width(baseline)));
                MP_CHECK(test, rendered.find("Eligibility") != std::string::npos);
            }
            const auto summary = strip_ansi(render_summary(live_eligibility, narrow));
            const auto quiet_summary = strip_ansi(render_summary(quiet, narrow));
            MP_CHECK(test, max_line_width(summary) <=
                               std::max<std::size_t>(width, max_line_width(quiet_summary)));
            MP_CHECK(test, summary.find("Eligibility") != std::string::npos);
            if (width >= 30u) {
                MP_CHECK(test, max_line_width(summary) <= width);
                MP_CHECK(test, line_contains_both(summary, "Eligibility", "1 pending"));
            }
            Options narrow_color = narrow;
            narrow_color.color = true;
            if (width >= 30u)
                MP_CHECK(test, contains_colored(
                                   render_summary(live_eligibility, narrow_color),
                                   "249;226;175", "1 pending"));
        }
    }
    PoolTelemetrySnapshot parsed_eligibility;
    MP_CHECK(test, parse_pool_telemetry_json(
                       format_pool_telemetry_json(live_eligibility),
                       parsed_eligibility, error));
    MP_CHECK(test, parsed_eligibility.blocks.current_eligibility_failures ==
                       std::optional<std::uint64_t>{1u});
    live_eligibility.blocks.current_eligibility_failures.reset();
    PoolTelemetrySnapshot parsed_eligibility_legacy;
    MP_CHECK(test, parse_pool_telemetry_json(
                       format_pool_telemetry_json(live_eligibility),
                       parsed_eligibility_legacy, error));
    MP_CHECK(test, !parsed_eligibility_legacy.blocks.current_eligibility_failures
                        .has_value());

    // MP-UI-013R1: the genuine subset (contradictory evidence / internal
    // enqueue failure) is red and excluded from the yellow pending count; the
    // aggregate stays 3 = 2 pending + 1 genuine.
    {
        PoolTelemetrySnapshot split = history;
        split.blocks.unresolved_reconciliation_failures = 3;
        split.blocks.genuine_reconciliation_failures = 1;
        for (const char key : {'H', 'B'}) {
            const auto rendered = strip_ansi(render_panel(key, split, ascii_options(80)));
            MP_CHECK(test, line_contains_both(rendered, "Reconciliation",
                                              "2 pending rechecks"));
            MP_CHECK(test, line_contains_both(rendered, "Warning",
                                              "1 reconciliation failures"));
        }
        const auto split_summary = render_summary(split, color_console);
        MP_CHECK(test, contains_colored(split_summary, "249;226;175",
                                        "2 pending rechecks"));
        MP_CHECK(test, contains_colored(split_summary, "243;139;168",
                                        "1 reconciliation failures"));
        MP_CHECK(test, !contains_colored(split_summary, "243;139;168",
                                         "2 pending rechecks"));
        const auto split_detail =
            strip_ansi(render_panel('N', split, detailed_console));
        MP_CHECK(test, line_contains_both(split_detail, "Pending rechecks", "2"));
        MP_CHECK(test, line_contains_both(split_detail, "Genuine failures", "1"));
        MP_CHECK(test, line_contains_both(split_detail, "Reconcile errors", "12"));

        // All-genuine: no yellow line, no duplicated warning.
        split.blocks.genuine_reconciliation_failures = 3;
        const auto all_genuine = strip_ansi(render_summary(split, ascii_options(80)));
        MP_CHECK(test, all_genuine.find("pending rechecks") == std::string::npos);
        MP_CHECK(test, line_contains_both(all_genuine, "Warning",
                                          "3 reconciliation failures"));
        // A genuine count above the aggregate is clamped, never underflows.
        split.blocks.genuine_reconciliation_failures = 9;
        const auto clamped = strip_ansi(render_summary(split, ascii_options(80)));
        MP_CHECK(test, line_contains_both(clamped, "Warning",
                                          "3 reconciliation failures"));
        // Older snapshots without the genuine subset keep a pending presentation.
        split.blocks.genuine_reconciliation_failures.reset();
        const auto no_subset = strip_ansi(render_summary(split, ascii_options(80)));
        MP_CHECK(test, line_contains_both(no_subset, "Reconciliation",
                                          "3 pending rechecks"));
        MP_CHECK(test, no_subset.find("reconciliation failures") == std::string::npos);

        split.blocks.genuine_reconciliation_failures = 1;
        PoolTelemetrySnapshot parsed_split;
        MP_CHECK(test, parse_pool_telemetry_json(format_pool_telemetry_json(split),
                                                 parsed_split, error));
        MP_CHECK(test, parsed_split.blocks.genuine_reconciliation_failures ==
                           std::optional<std::uint64_t>{1u});
        split.blocks.genuine_reconciliation_failures.reset();
        PoolTelemetrySnapshot parsed_no_subset;
        MP_CHECK(test, parse_pool_telemetry_json(format_pool_telemetry_json(split),
                                                 parsed_no_subset, error));
        MP_CHECK(test, !parsed_no_subset.blocks.genuine_reconciliation_failures.has_value());
    }

    history.blocks.unresolved_reconciliation_failures = 0;
    MP_CHECK(test, strip_ansi(render_panel('H', history, ascii_options(80)))
                       .find("pending rechecks") == std::string::npos);
    MP_CHECK(test, strip_ansi(render_panel('H', history, ascii_options(80)))
                       .find("unresolved reconciliation errors") == std::string::npos);
    MP_CHECK(test, strip_ansi(render_summary(history, ascii_options(80)))
                       .find("pending rechecks") == std::string::npos);
    MP_CHECK(test, strip_ansi(render_panel('B', history, ascii_options(80)))
                       .find("pending rechecks") == std::string::npos);
    MP_CHECK(test, line_contains_both(
                       strip_ansi(render_panel('N', history, detailed_console)),
                       "Pending rechecks", "0"));

    history.blocks.unresolved_reconciliation_failures.reset();
    MP_CHECK(test, strip_ansi(render_summary(history, ascii_options(80)))
                       .find("12 unresolved reconciliation errors") != std::string::npos);
    MP_CHECK(test, contains_colored(render_summary(history, color_console),
                                    "243;139;168",
                                    "12 unresolved reconciliation errors"));
    MP_CHECK(test, line_contains_both(
                       strip_ansi(render_panel('N', history, detailed_console)),
                       "Pending rechecks", "12"));

    history.blocks.unresolved_reconciliation_failures = 0;
    const std::string explicit_zero = format_pool_telemetry_json(history);
    PoolTelemetrySnapshot parsed_zero;
    MP_CHECK(test, parse_pool_telemetry_json(explicit_zero, parsed_zero, error));
    MP_CHECK(test, parsed_zero.blocks.unresolved_reconciliation_failures.has_value());
    MP_EQ(test, *parsed_zero.blocks.unresolved_reconciliation_failures, 0u);
    history.blocks.unresolved_reconciliation_failures = 7;
    PoolTelemetrySnapshot parsed_seven;
    MP_CHECK(test, parse_pool_telemetry_json(format_pool_telemetry_json(history),
                                             parsed_seven, error));
    MP_CHECK(test, parsed_seven.blocks.unresolved_reconciliation_failures.has_value());
    MP_EQ(test, *parsed_seven.blocks.unresolved_reconciliation_failures, 7u);
    history.blocks.unresolved_reconciliation_failures.reset();
    PoolTelemetrySnapshot parsed_missing;
    MP_CHECK(test, parse_pool_telemetry_json(format_pool_telemetry_json(history),
                                             parsed_missing, error));
    MP_CHECK(test, !parsed_missing.blocks.unresolved_reconciliation_failures.has_value());

    const auto banner = render_banner(snapshot, ascii_options(80));
    MP_CHECK(test, banner.find("TST Swap MicroPool") != std::string::npos);
    MP_CHECK(test, banner.find("MOCK") != std::string::npos);
    MP_CHECK(test, banner.find("version 0.1.0-early-access") != std::string::npos);
    MP_CHECK(test, banner.find("State") != std::string::npos);
    MP_CHECK(test, banner.find("Endpoint") != std::string::npos);
    MP_CHECK(test, banner.find("Node") != std::string::npos);
    MP_CHECK(test, banner.find("Persistence") != std::string::npos);
    MP_CHECK(test, banner.find("mock_rpc_bridge") == std::string::npos);
    MP_CHECK(test, banner.find("Template") == std::string::npos);
    MP_CHECK(test, banner.find("not production") == std::string::npos);
    MP_CHECK(test, banner.find('\033') == std::string::npos);
    MP_CHECK(test, !has_high_byte(banner));
    Options unicode_banner_options = ascii_options(60);
    unicode_banner_options.unicode = true;
    const auto unicode_banner = render_banner(snapshot, unicode_banner_options);
    MP_CHECK(test, unicode_banner.find("\u2580\u2580\u2588\u2580\u2580") !=
                     std::string::npos);
    MP_CHECK(test, unicode_banner.find("\u25b2") == std::string::npos);
    MP_CHECK(test, unicode_banner.find("\u2605") == std::string::npos);

    const std::string color_output = render_panel('H', snapshot, Options{
        80, true, true, false, 1, false, false});
    MP_CHECK(test, color_output.find("\033[38;2;") != std::string::npos);
    MP_CHECK(test, strip_ansi(color_output).find("Performance") != std::string::npos);

    for (const unsigned width : {40u, 60u, 80u, 100u, 120u}) {
        for (const bool compact : {true, false}) {
            Options options = ascii_options(width);
            options.compact = compact;
            options.verbosity = compact ? 1 : 2;
            for (const char key : {'H', 'S', 'B', 'N', 'P', '?'}) {
                const auto panel = render_panel(key, snapshot, options);
                MP_CHECK(test, !panel.empty());
                MP_CHECK(test, panel.find('\033') == std::string::npos);
                MP_CHECK(test, !has_high_byte(panel));
                MP_CHECK(test, !contains_line_wider_than(panel, width));
            }
            const auto summary = render_summary(snapshot, options);
            MP_CHECK(test, summary.find('\033') == std::string::npos);
            MP_CHECK(test, !has_high_byte(summary));
            MP_CHECK(test, !contains_line_wider_than(summary, width));
        }
    }

    const auto overview = strip_ansi(render_panel('H', snapshot, ascii_options(60)));
    MP_CHECK(test, overview.find("Pool") != std::string::npos);
    MP_CHECK(test, overview.find("Performance") != std::string::npos);
    MP_CHECK(test, overview.find("Shares") != std::string::npos);
    MP_CHECK(test, overview.find("Blocks") != std::string::npos);
    MP_CHECK(test, overview.find("MOCK") != std::string::npos);
    MP_CHECK(test, overview.find("Running") != std::string::npos);
    MP_CHECK(test, overview.find("Uptime") != std::string::npos);
    MP_CHECK(test, overview.find("Workers") != std::string::npos);
    MP_CHECK(test, overview.find("Endpoint") != std::string::npos);
    MP_CHECK(test, overview.find("Node") != std::string::npos);
    MP_CHECK(test, overview.find("Persistence") != std::string::npos);
    MP_CHECK(test, overview.find("Effective rate") != std::string::npos);
    MP_CHECK(test, overview.find("Network rate") != std::string::npos);
    MP_CHECK(test, overview.find("Difficulty") != std::string::npos);
    MP_CHECK(test, overview.find("Time to find") != std::string::npos);
    MP_CHECK(test, overview.find("Height") != std::string::npos);
    MP_CHECK(test, overview.find("Accepted") != std::string::npos);
    MP_CHECK(test, overview.find("Rejected") != std::string::npos);
    MP_CHECK(test, overview.find("Stale") != std::string::npos);
    MP_CHECK(test, overview.find("2.0%") != std::string::npos);
    MP_CHECK(test, overview.find("Confirmed") != std::string::npos);
    MP_CHECK(test, overview.find("Matured") != std::string::npos);
    MP_CHECK(test, overview.find("Orphaned") != std::string::npos);
    // Compact overview omits redundant, unavailable and engineering details.
    MP_CHECK(test, overview.find("Miner throughput") == std::string::npos);
    MP_CHECK(test, overview.find("Rate source") == std::string::npos);
    MP_CHECK(test, overview.find("not solver throughput") == std::string::npos);
    MP_CHECK(test, overview.find("CPU") == std::string::npos);
    MP_CHECK(test, overview.find("Memory") == std::string::npos);
    MP_CHECK(test, overview.find("Capacity") == std::string::npos);
    MP_CHECK(test, overview.find("Jobs") == std::string::npos);
    MP_CHECK(test, overview.find("Template") == std::string::npos);
    MP_CHECK(test, overview.find("Telemetry") == std::string::npos);
    MP_CHECK(test, overview.find("Recovery") == std::string::npos);
    MP_CHECK(test, overview.find("Unknown") == std::string::npos);

    RenderState stale_state;
    stale_state.snapshot_age_ms = 12000;
    stale_state.snapshot_stale = true;
    const auto stale_overview =
        strip_ansi(render_panel('H', snapshot, ascii_options(80), stale_state));
    MP_CHECK(test, stale_overview.find("STALE") != std::string::npos);
    MP_CHECK(test, stale_overview.find("Warning") != std::string::npos);
    MP_CHECK(test, stale_overview.find("12.0 s") != std::string::npos);
    RenderState fresh_state;
    fresh_state.snapshot_age_ms = 500;
    fresh_state.snapshot_stale = false;
    const auto fresh_overview =
        strip_ansi(render_panel('H', snapshot, ascii_options(80), fresh_state));
    MP_CHECK(test, fresh_overview.find("fresh -") == std::string::npos);
    Options detailed_home = ascii_options(80);
    detailed_home.compact = false;
    detailed_home.verbosity = 2;
    const auto fresh_detailed =
        strip_ansi(render_panel('H', snapshot, detailed_home, fresh_state));
    MP_CHECK(test, fresh_detailed.find("fresh - 500 ms old") != std::string::npos);

    // Shares and Blocks headings share one horizontal row at desktop widths,
    // even when the leading Pool/Performance groups have different heights.
    for (const unsigned width : {80u, 100u, 120u}) {
        for (const bool compact : {true, false}) {
            Options options = ascii_options(width);
            options.compact = compact;
            options.verbosity = compact ? 1 : 2;
            const auto home = strip_ansi(render_panel('H', snapshot, options));
            MP_CHECK(test, line_contains_both(home, "Shares", "Blocks"));
        }
    }

    // Label-column alignment in the Home/overview panel: all rows in a
    // section share one value column, including wrapped continuation rows.
    {
        const auto home = strip_ansi(render_panel('H', snapshot, ascii_options(100)));
        auto value_column = [&](const std::string& text, const std::string& label,
                                const std::string& value) {
            std::size_t start = 0;
            while (start <= text.size()) {
                const auto end = text.find('\n', start);
                const auto line = text.substr(
                    start, end == std::string::npos ? std::string::npos : end - start);
                if (line.find(label) != std::string::npos &&
                    line.find(value) != std::string::npos)
                    return line.find(value);
                if (end == std::string::npos) break;
                start = end + 1;
            }
            return std::string::npos;
        };
        const auto pool_col = value_column(home, "Uptime", "00:02:32");
        MP_CHECK(test, pool_col != std::string::npos);
        MP_CHECK(test, value_column(home, "Workers", "2 connected") == pool_col);
        MP_CHECK(test, value_column(home, "Endpoint", "127.0.0.1:41235") == pool_col);
        MP_CHECK(test, value_column(home, "Node", "Synchronized") == pool_col);
        MP_CHECK(test, value_column(home, "Height", "16276122") == pool_col);
        MP_CHECK(test, value_column(home, "Difficulty", "1000000000") == pool_col);
        MP_CHECK(test, value_column(home, "Persistence", "Healthy") == pool_col);
        const auto perf_col = value_column(home, "Effective rate", "41.09 g/s");
        MP_CHECK(test, perf_col != std::string::npos);
        MP_CHECK(test, value_column(home, "Rolling rate", "N/A") == perf_col);
        MP_CHECK(test, value_column(home, "Network rate", "2.1 G g/s") == perf_col);
        MP_CHECK(test, value_column(home, "Time to find", "24.7 years") == perf_col);
        MP_CHECK(test, value_column(home, "Block reward", "N/A") == perf_col);
        MP_CHECK(test, value_column(home, "Est. gross/day", "N/A") == perf_col);
        MP_CHECK(test, value_column(home, "Block effort", "N/A") == perf_col);
        // Balanced upper columns: exactly seven ordinary rows each, with no
        // padding rows left under Persistence before Shares/Blocks.
        {
            const auto lines = [&] {
                std::vector<std::string> out;
                std::istringstream input(home);
                for (std::string line; std::getline(input, line);) out.push_back(line);
                return out;
            }();
            auto find_row = [&](std::string_view needle) {
                for (std::size_t i = 0; i < lines.size(); ++i)
                    if (lines[i].find(needle) != std::string::npos) return i;
                return lines.size();
            };
            const auto first = find_row("-- Pool");
            const auto next = find_row("-- Shares");
            MP_CHECK(test, first < next && next - first == 9u);
            MP_CHECK(test, lines[first].find("-- Performance") != std::string::npos);
            MP_CHECK(test, find_row("Persistence") == first + 7u);
            MP_CHECK(test, find_row("Block effort") == first + 7u);
            MP_CHECK(test, lines[first + 8].empty());
            MP_CHECK(test, lines[first + 1].find("Shares") == std::string::npos);
        }
        const auto home80 = strip_ansi(render_panel('H', snapshot, ascii_options(80)));
        const auto workers_col = value_column(home80, "Workers", "2 connected");
        MP_CHECK(test, workers_col != std::string::npos);
        std::size_t start = 0;
        bool saw_worker_names = false;
        while (start <= home80.size()) {
            const auto end = home80.find('\n', start);
            const auto line = home80.substr(
                start, end == std::string::npos ? std::string::npos : end - start);
            if (line.find("Miners") != std::string::npos) saw_worker_names = true;
            else if (saw_worker_names && line.find("cpu-ref-b.1") != std::string::npos) {
                const auto first = line.find_first_not_of(' ');
                MP_CHECK(test, first == workers_col);
                break;
            }
            if (end == std::string::npos) break;
            start = end + 1;
        }
    }

    // TST-UI-001: network height color follows authoritative synchronization
    // status. Presentation thresholds: <=5 blocks behind yellow, >5 red;
    // target_height=0 is green only when synchronized and neutral otherwise.
    {
        Options color_home = ascii_options(100);
        color_home.color = true;
        const auto summary = render_summary(snapshot, color_home);
        MP_CHECK(test, contains_colored(summary, "166;227;161", "16276122"));
        MP_CHECK(test, !contains_colored(summary, "249;226;175", "16276122"));
        MP_CHECK(test, !contains_colored(summary, "243;139;168", "16276122"));

        auto slightly = snapshot;
        slightly.daemon.synchronized = false;
        slightly.daemon.connected = true;
        slightly.daemon.daemon_offline = false;
        slightly.daemon.status_fresh = true;
        slightly.daemon.observed_height = 16276117; // 5 behind
        slightly.daemon.target_height = 16276122;
        const auto slightly_summary = render_summary(slightly, color_home);
        MP_CHECK(test, contains_colored(slightly_summary, "249;226;175", "16276122"));
        MP_CHECK(test, !contains_colored(slightly_summary, "243;139;168", "16276122"));
        const auto slightly_network =
            strip_ansi(render_panel('N', slightly, ascii_options(80)));
        MP_CHECK(test, slightly_network.find("Not synchronized") != std::string::npos);

        auto substantially = slightly;
        substantially.daemon.observed_height = 16276116; // 6 behind
        const auto substantially_summary = render_summary(substantially, color_home);
        MP_CHECK(test, contains_colored(substantially_summary, "243;139;168", "16276122"));
        MP_CHECK(test, !contains_colored(substantially_summary, "249;226;175", "16276122"));

        auto zero_synced = snapshot;
        zero_synced.daemon.synchronized = true;
        zero_synced.daemon.observed_height = 16276122;
        zero_synced.daemon.target_height = 0;
        MP_CHECK(test, contains_colored(render_summary(zero_synced, color_home),
                                        "166;227;161", "16276122"));

        auto zero_unsynced = slightly;
        zero_unsynced.daemon.target_height = 0;
        zero_unsynced.daemon.observed_height = 16276122;
        const auto zero_summary = render_summary(zero_unsynced, color_home);
        MP_CHECK(test, contains_colored(zero_summary, "147;153;178", "16276122"));
        MP_CHECK(test, !contains_colored(zero_summary, "249;226;175", "16276122"));
        MP_CHECK(test, !contains_colored(zero_summary, "243;139;168", "16276122"));

        auto no_daemon = snapshot;
        no_daemon.daemon.present = false;
        const auto no_daemon_summary = render_summary(no_daemon, color_home);
        MP_CHECK(test, contains_colored(no_daemon_summary, "147;153;178", "16276122"));
        MP_CHECK(test, contains_colored(render_panel('N', slightly, color_home),
                                        "249;226;175", "16276122"));
        MP_CHECK(test, contains_colored(render_panel('N', substantially, color_home),
                                        "243;139;168", "16276122"));

        // MP-011B: missing peers and active synchronization are distinct from
        // generic unsynchronized status, while legacy snapshots without the
        // additive reason field keep their previous presentation.
        auto missing_peers = snapshot;
        missing_peers.daemon.synchronized = false;
        missing_peers.daemon.connected = true;
        missing_peers.daemon.daemon_offline = false;
        missing_peers.daemon.status_fresh = true;
        missing_peers.daemon.state = "unsynchronized";
        missing_peers.daemon.sync_reason = "missing_peers";
        missing_peers.daemon.target_height = 0;
        missing_peers.daemon.observed_height = 16276122;
        missing_peers.daemon.outgoing_connections = 0;
        missing_peers.daemon.incoming_connections = 0;
        const auto missing_panel = render_panel('N', missing_peers, color_home);
        MP_CHECK(test, contains_colored(missing_panel, "249;226;175", "Missing peers"));
        const auto missing_summary = strip_ansi(render_summary(missing_peers, color_home));
        MP_CHECK(test, missing_summary.find("Missing peers") != std::string::npos);

        auto active_sync = missing_peers;
        active_sync.daemon.sync_reason = "synchronizing";
        active_sync.daemon.state = "unsynchronized";
        active_sync.daemon.outgoing_connections = 1;
        active_sync.daemon.observed_height = 16276100;
        active_sync.daemon.target_height = 16276122;
        const auto active_panel = render_panel('N', active_sync, color_home);
        MP_CHECK(test, contains_colored(active_panel, "249;226;175", "Synchronizing"));
        const auto active_summary = strip_ansi(render_summary(active_sync, color_home));
        MP_CHECK(test, active_summary.find("Synchronizing") != std::string::npos);

        const auto synced_reason = snapshot;
        MP_CHECK(test, format_pool_telemetry_json(missing_peers).find(
                           "\"sync_reason\":\"missing_peers\"") !=
                           std::string::npos);
        MP_CHECK(test, format_pool_telemetry_json(synced_reason).find(
                           "\"outgoing_connections\"") != std::string::npos);
    }

    // MP-UI-013: compact Performance reward/effort statistics, estimates,
    // semantic effort colors, unavailable N/A and N detailed methodology.
    {
        PoolTelemetrySnapshot mining = snapshot;
        mining.network.difficulty = "8";
        mining.estimated_graphrate_average = 13.82;
        mining.credited_graphrate_average = 13.82;
        mining.blocks.block_reward_atomic = 90'000'000'000ULL; // 0.09 XWP
        mining.blocks.current_effort_ratio = 0.67;
        mining.blocks.average_effort_ratio = 0.98;
        mining.blocks.completed_effort_rounds = 4;
        for (const unsigned width : {80u, 100u, 120u}) {
            const auto summary = strip_ansi(render_summary(mining, ascii_options(width)));
            MP_CHECK(test, line_contains_both(summary, "Block reward", "0.09 XWP"));
            MP_CHECK(test, line_contains_both(summary, "Est. gross/day", "419.78 XWP"));
            MP_CHECK(test, line_contains_both(summary, "Block effort",
                                              "67% - avg 98%"));
            MP_CHECK(test, !contains_line_wider_than(
                               strip_ansi(render_summary(mining, ascii_options(width))),
                               width));
            // Existing Performance value column alignment includes new fields.
            auto value_column = [&](const std::string& text, const std::string& label,
                                    const std::string& value) {
                std::size_t start = 0;
                while (start <= text.size()) {
                    const auto end = text.find('\n', start);
                    const auto line = text.substr(
                        start, end == std::string::npos ? std::string::npos : end - start);
                    if (line.find(label) != std::string::npos &&
                        line.find(value) != std::string::npos)
                        return line.find(value);
                    if (end == std::string::npos) break;
                    start = end + 1;
                }
                return std::string::npos;
            };
            const auto perf_col = value_column(summary, "Effective rate", "13.82 g/s");
            MP_CHECK(test, perf_col != std::string::npos);
            MP_CHECK(test, value_column(summary, "Block reward", "0.09 XWP") == perf_col);
            MP_CHECK(test, value_column(summary, "Est. gross/day", "419.78 XWP") == perf_col);
            MP_CHECK(test, value_column(summary, "Block effort", "67% - avg 98%") == perf_col);
        }
        Options colored_mining = ascii_options(120);
        colored_mining.color = true;
        colored_mining.unicode = true;
        const auto colored_summary = render_summary(mining, colored_mining);
        MP_CHECK(test, contains_colored(colored_summary, "166;227;161", "0.09 XWP"));
        MP_CHECK(test, contains_colored(colored_summary, "137;180;250", "419.78 XWP"));
        MP_CHECK(test, contains_colored(colored_summary, "137;180;250", "18.5 s"));
        const auto colored_home = render_summary(snapshot, colored_mining);
        MP_CHECK(test, contains_colored(colored_home, "148;226;213", "2.1 G g/s"));
        MP_CHECK(test, contains_colored(colored_home, "148;226;213", "1000000000"));
        MP_CHECK(test, contains_colored(colored_summary, "166;227;161", "67%"));
        MP_CHECK(test, contains_colored(colored_summary, "166;227;161", "98%"));
        MP_CHECK(test, !contains_colored(colored_summary, "249;226;175", "67%"));
        MP_CHECK(test, !contains_colored(colored_summary, "243;139;168", "67%"));

        // Reward changes are reflected without hardcoded defaults.
        PoolTelemetrySnapshot changed_reward = mining;
        changed_reward.blocks.block_reward_atomic = 250'000'000'000ULL;
        const auto changed_home =
            strip_ansi(render_summary(changed_reward, ascii_options(100)));
        MP_CHECK(test, line_contains_both(changed_home, "Block reward", "0.25 XWP"));
        MP_CHECK(test, changed_home.find("0.09 XWP") == std::string::npos);
        MP_CHECK(test, changed_home.find("419.78 XWP") == std::string::npos);

        // Block effort colors are independent per current/average value:
        // <100% green, 100..200% yellow, >200% red. They describe statistical
        // mining luck, never application faults.
        PoolTelemetrySnapshot high_effort = mining;
        high_effort.blocks.current_effort_ratio = 1.50;
        const auto high_summary =
            strip_ansi(render_summary(high_effort, ascii_options(100)));
        MP_CHECK(test, line_contains_both(high_summary, "Block effort",
                                          "150% - avg 98%"));
        const auto colored_high = render_summary(high_effort, colored_mining);
        MP_CHECK(test, contains_colored(colored_high, "249;226;175", "150%"));
        MP_CHECK(test, contains_colored(colored_high, "166;227;161", "98%"));
        MP_CHECK(test, !contains_colored(colored_high, "243;139;168", "150%"));

        PoolTelemetrySnapshot unlucky = mining;
        unlucky.blocks.current_effort_ratio = 0.999;
        unlucky.blocks.average_effort_ratio = 2.001;
        const auto colored_unlucky = render_summary(unlucky, colored_mining);
        MP_CHECK(test, contains_colored(colored_unlucky, "166;227;161", "100%"));
        MP_CHECK(test, contains_colored(colored_unlucky, "243;139;168", "200%"));
        const auto unlucky_summary =
            strip_ansi(render_summary(unlucky, ascii_options(100)));
        MP_CHECK(test, line_contains_both(unlucky_summary, "Block effort",
                                          "100% - avg 200%"));

        PoolTelemetrySnapshot boundaries = mining;
        boundaries.blocks.current_effort_ratio = 0.5;
        boundaries.blocks.average_effort_ratio = 1.0;
        const auto colored_low = render_summary(boundaries, colored_mining);
        MP_CHECK(test, contains_colored(colored_low, "166;227;161", "50%"));
        MP_CHECK(test, contains_colored(colored_low, "249;226;175", "100%"));
        boundaries.blocks.current_effort_ratio = 1.0;
        boundaries.blocks.average_effort_ratio = 2.0;
        const auto colored_edges = render_summary(boundaries, colored_mining);
        MP_CHECK(test, contains_colored(colored_edges, "249;226;175", "100%"));
        MP_CHECK(test, contains_colored(colored_edges, "249;226;175", "200%"));
        boundaries.blocks.current_effort_ratio = 2.0;
        boundaries.blocks.average_effort_ratio.reset();
        const auto colored_unknown = render_summary(boundaries, colored_mining);
        MP_CHECK(test, contains_colored(colored_unknown, "249;226;175", "200%"));
        MP_CHECK(test, contains_colored(colored_unknown, "147;153;178", "N/A"));
        // Detailed N uses the same independent effort colors.
        PoolTelemetrySnapshot split_effort = mining;
        split_effort.blocks.current_effort_ratio = 0.5;
        split_effort.blocks.average_effort_ratio = 2.5;
        Options colored_detail_effort = colored_mining;
        colored_detail_effort.compact = false;
        colored_detail_effort.verbosity = 2;
        const auto colored_detail_n =
            render_panel('N', split_effort, colored_detail_effort);
        MP_CHECK(test, contains_colored(colored_detail_n, "166;227;161", "50%"));
        MP_CHECK(test, contains_colored(colored_detail_n, "243;139;168", "250%"));

        // Unavailable authoritative data stays N/A rather than fabricated.
        const auto missing_stats =
            strip_ansi(render_summary(snapshot, ascii_options(100)));
        MP_CHECK(test, line_contains_both(missing_stats, "Block reward", "N/A"));
        MP_CHECK(test, line_contains_both(missing_stats, "Est. gross/day", "N/A"));
        MP_CHECK(test, line_contains_both(missing_stats, "Block effort", "N/A"));

        Options mining_detailed = ascii_options(80);
        mining_detailed.compact = false;
        mining_detailed.verbosity = 2;
        const auto mining_network =
            strip_ansi(render_panel('N', mining, mining_detailed));
        MP_CHECK(test, line_contains_both(mining_network, "Block reward", "0.09 XWP"));
        MP_CHECK(test, line_contains_both(mining_network, "Est. gross/day", "419.78 XWP"));
        MP_CHECK(test, line_contains_both(mining_network, "Reward source",
                                          "template expected_reward"));
        MP_CHECK(test, line_contains_both(mining_network, "Estimate basis",
                                          "not matured earnings"));
        MP_CHECK(test, line_contains_both(mining_network, "Current effort", "67%"));
        MP_CHECK(test, line_contains_both(mining_network, "Average effort", "98%"));
        MP_CHECK(test, line_contains_both(mining_network, "Completed rounds", "4"));
        MP_CHECK(test, line_contains_both(mining_network, "Effort basis",
                                          "job network difficulty"));
        MP_CHECK(test, line_contains_both(mining_network, "Round scope",
                                          "pool block candidate completes a round"));
        const auto missing_network =
            strip_ansi(render_panel('N', snapshot, mining_detailed));
        MP_CHECK(test, line_contains_both(missing_network, "Reward source",
                                          "N/A (no template reward)"));
        for (const unsigned width : {40u, 60u, 80u, 100u, 120u}) {
            Options options = ascii_options(width);
            for (const char key : {'H', 'N'}) {
                const auto rendered = strip_ansi(render_panel(key, mining, options));
                MP_CHECK(test, !contains_line_wider_than(rendered, width));
            }
            Options detailed = ascii_options(width);
            detailed.compact = false;
            detailed.verbosity = 2;
            MP_CHECK(test, !contains_line_wider_than(
                               strip_ansi(render_panel('N', mining, detailed)), width));
        }
    }

    // MP-010A mainnet telemetry is labeled MAINNET, not MOCK/LIVE-ISOLATED.
    {
        PoolTelemetrySnapshot mainnet = snapshot;
        mainnet.mode = "mainnet";
        mainnet.mock = false;
        mainnet.live_isolated = false;
        mainnet.mainnet = true;
        mainnet.template_source = "mainnet_bridge";
        mainnet.daemon_submission = "mainnet_opt_in";
        mainnet.blocks.mock = false;
        mainnet.blocks.mainnet = true;
        PoolTelemetrySnapshot mainnet_roundtrip;
        MP_CHECK(test, parse_pool_telemetry_json(format_pool_telemetry_json(mainnet),
                                                 mainnet_roundtrip, error));
        MP_CHECK(test, mainnet_roundtrip.mainnet && !mainnet_roundtrip.mock);
        MP_CHECK(test, mainnet_roundtrip.blocks.mainnet);
        const auto mainnet_banner = render_banner(mainnet, ascii_options(80));
        MP_CHECK(test, mainnet_banner.find("MAINNET") != std::string::npos);
        MP_CHECK(test, mainnet_banner.find("MOCK") == std::string::npos);
        MP_CHECK(test, mainnet_banner.find("LIVE-ISOLATED") == std::string::npos);
        MP_CHECK(test, mainnet_banner.find("not production") == std::string::npos);
        const auto mainnet_overview =
            strip_ansi(render_panel('H', mainnet, ascii_options(80)));
        MP_CHECK(test, mainnet_overview.find("MAINNET") != std::string::npos);
        MP_CHECK(test, count_occurrences(mainnet_overview, "MAINNET") == 1);
        const auto mainnet_summary =
            strip_ansi(render_summary(mainnet, ascii_options(100)));
        MP_CHECK(test, mainnet_summary.find("MAINNET") != std::string::npos);
        MP_CHECK(test, count_occurrences(mainnet_summary, "MAINNET") == 1);
        MP_CHECK(test, count_occurrences(mainnet_banner, "MAINNET") == 1);
        const auto mainnet_blocks =
            strip_ansi(render_panel('B', mainnet, ascii_options(80)));
        MP_CHECK(test, mainnet_blocks.find("MAINNET") != std::string::npos);
        MP_CHECK(test, mainnet_blocks.find("MOCK") == std::string::npos);
    }

    // TST-UI-001R2: H/Overview is byte-identical to the periodic summary in both
    // density modes and all supported widths; Help uses the shared labels.
    for (const unsigned width : {80u, 100u, 120u}) {
        for (const bool compact_mode : {true, false}) {
            auto parity_options = ascii_options(width);
            parity_options.compact = compact_mode;
            MP_CHECK(test, render_panel('H', snapshot, parity_options) ==
                               render_summary(snapshot, parity_options));
        }
    }
    {
        auto compact_mode = ascii_options(100);
        compact_mode.compact = true;
        auto detailed_mode = ascii_options(100);
        detailed_mode.compact = false;
        const auto compact_text = strip_ansi(render_summary(snapshot, compact_mode));
        const auto detailed_text = strip_ansi(render_summary(snapshot, detailed_mode));
        MP_CHECK(test, compact_text != detailed_text);
        const auto help = strip_ansi(render_panel('?', snapshot, detailed_mode));
        MP_CHECK(test, help.find("Overview") != std::string::npos &&
                           help.find("Overview and performance") == std::string::npos &&
                           help.find("Accepted shares") != std::string::npos &&
                           help.find("New jobs") != std::string::npos &&
                           help.find("Verbosity") != std::string::npos &&
                           help.find("Display") != std::string::npos);
    }
    // MP-MOCHA-012 compact home: four clean groups, concise fields, adaptive
    // columns and critical state visibility without engineering details.
    {
        const auto home100 = strip_ansi(render_summary(snapshot, ascii_options(100)));
        const auto home60 = strip_ansi(render_summary(snapshot, ascii_options(60)));
        const auto home120 = strip_ansi(render_summary(snapshot, ascii_options(120)));
        MP_CHECK(test, line_contains_both(home100, "Pool", "Performance"));
        MP_CHECK(test, line_contains_both(home120, "Pool", "Performance"));
        MP_CHECK(test, !line_contains_both(home60, "Pool", "Performance"));
        for (const auto* text : {&home100, &home60, &home120}) {
            MP_CHECK(test, text->find("Pool") != std::string::npos);
            MP_CHECK(test, text->find("Performance") != std::string::npos);
            MP_CHECK(test, text->find("Shares") != std::string::npos);
            MP_CHECK(test, text->find("Blocks") != std::string::npos);
            MP_CHECK(test, text->find("Effective rate") != std::string::npos);
            MP_CHECK(test, text->find("Network rate") != std::string::npos);
            MP_CHECK(test, text->find("Difficulty") != std::string::npos);
            MP_CHECK(test, text->find("Time to find") != std::string::npos);
            MP_CHECK(test, text->find("Height") != std::string::npos);
            MP_CHECK(test, text->find("Accepted") != std::string::npos);
            MP_CHECK(test, text->find("Rejected") != std::string::npos);
            MP_CHECK(test, text->find("Stale") != std::string::npos);
            MP_CHECK(test, text->find("2.0%") != std::string::npos);
            MP_CHECK(test, text->find("Workers") != std::string::npos);
            MP_CHECK(test, text->find("Confirmed") != std::string::npos);
            MP_CHECK(test, text->find("Matured") != std::string::npos);
            MP_CHECK(test, text->find("Orphaned") != std::string::npos);
            MP_CHECK(test, text->find("Node") != std::string::npos);
            MP_CHECK(test, text->find("Persistence") != std::string::npos);
            MP_CHECK(test, text->find("Uptime") != std::string::npos);
            MP_CHECK(test, text->find("Running") != std::string::npos);
            MP_CHECK(test, text->find("Miner throughput") == std::string::npos);
            MP_CHECK(test, text->find("Rate source") == std::string::npos);
            MP_CHECK(test, text->find("CPU") == std::string::npos);
            MP_CHECK(test, text->find("Capacity") == std::string::npos);
            MP_CHECK(test, text->find("Jobs") == std::string::npos);
            MP_CHECK(test, text->find("Template") == std::string::npos);
            MP_CHECK(test, text->find("Telemetry") == std::string::npos);
            MP_CHECK(test, text->find("Recovery") == std::string::npos);
        }
        PoolTelemetrySnapshot rolling = snapshot;
        rolling.rolling_graphrate_average = 12.5;
        const auto rolling_home =
            strip_ansi(render_summary(rolling, ascii_options(100)));
        MP_CHECK(test, rolling_home.find("12.50 g/s") != std::string::npos);

        PoolTelemetrySnapshot paused = snapshot;
        paused.pool.mining_paused = true;
        paused.pool.mining_pause_reason = "candidate ledger backpressure";
        const auto paused_home =
            strip_ansi(render_summary(paused, ascii_options(100)));
        MP_CHECK(test, paused_home.find("PAUSED") != std::string::npos);
        MP_CHECK(test, paused_home.find("candidate ledger backpressure") !=
                           std::string::npos);
        const auto paused_overview =
            strip_ansi(render_panel('H', paused, ascii_options(100)));
        MP_CHECK(test, paused_overview.find("PAUSED") != std::string::npos);
        MP_CHECK(test, paused_overview.find("candidate ledger backpressure") !=
                           std::string::npos);

        PoolTelemetrySnapshot recovering = snapshot;
        recovering.status = "recovering";
        recovering.daemon.reconnecting = true;
        recovering.daemon.state = "reconnecting";
        recovering.daemon.last_error = "rpc timeout";
        const auto recovering_home =
            strip_ansi(render_summary(recovering, ascii_options(100)));
        MP_CHECK(test, recovering_home.find("RECOVERING") != std::string::npos);
        MP_CHECK(test, recovering_home.find("rpc timeout") != std::string::npos);

        // Historical persistence recovery stays out of the compact overview
        // but remains available in detailed mode and never overrides status.
        PoolTelemetrySnapshot historical = snapshot;
        historical.status = "recovered_from_crash";
        historical.process_active = true;
        historical.persistence.enabled = true;
        historical.persistence.healthy = true;
        historical.persistence.recovery_status = 2;
        const auto historical_home =
            strip_ansi(render_summary(historical, ascii_options(100)));
        MP_CHECK(test, historical_home.find("RECOVERING") == std::string::npos);
        MP_CHECK(test, historical_home.find("Running") != std::string::npos);
        MP_CHECK(test, historical_home.find("recovered from crash") ==
                           std::string::npos);
        Options home_detailed = ascii_options(100);
        home_detailed.compact = false;
        home_detailed.verbosity = 2;
        const auto historical_detailed =
            strip_ansi(render_panel('H', historical, home_detailed));
        MP_CHECK(test, historical_detailed.find("RECOVERING") == std::string::npos);
        MP_CHECK(test, historical_detailed.find("recovered from crash") !=
                           std::string::npos);
        MP_CHECK(test, historical_detailed.find("(historical)") != std::string::npos);

        PoolTelemetrySnapshot historical_stopped = historical;
        historical_stopped.process_active = false;
        historical_stopped.status = "stopped";
        const auto historical_stopped_home =
            strip_ansi(render_summary(historical_stopped, ascii_options(100)));
        MP_CHECK(test, historical_stopped_home.find("RECOVERING") == std::string::npos);
        MP_CHECK(test, historical_stopped_home.find("Stopped") != std::string::npos);

        PoolTelemetrySnapshot unavailable = snapshot;
        unavailable.estimated_graphrate_average = 0.0;
        unavailable.rolling_graphrate_average.reset();
        unavailable.network.difficulty.clear();
        unavailable.process.cpu_percent.reset();
        unavailable.process.resident_bytes.reset();
        unavailable.daemon.present = false;
        unavailable.persistence.enabled = false;
        const auto unavailable_home =
            strip_ansi(render_summary(unavailable, ascii_options(100)));
        MP_CHECK(test, unavailable_home.find("N/A") != std::string::npos);
        MP_CHECK(test, unavailable_home.find("0.00 g/s") == std::string::npos);
        MP_CHECK(test, unavailable_home.find("Disabled") != std::string::npos);
        MP_CHECK(test, unavailable_home.find("N/A (disabled, ephemeral)") ==
                           std::string::npos);
        MP_CHECK(test, unavailable_home.find("Miner throughput") == std::string::npos);
        MP_CHECK(test, unavailable_home.find("N/A (not measured)") == std::string::npos);
    }

    const auto shares = strip_ansi(render_panel('S', snapshot, ascii_options(60)));
    MP_CHECK(test, shares.find("Accepted") != std::string::npos);
    MP_CHECK(test, shares.find("Rejected") != std::string::npos);
    MP_CHECK(test, shares.find("Stale") != std::string::npos);
    MP_CHECK(test, shares.find("2.0%") != std::string::npos);
    MP_CHECK(test, shares.find("Acceptance") != std::string::npos);
    MP_CHECK(test, shares.find("97.0%") != std::string::npos);
    MP_CHECK(test, shares.find("Connected miners") != std::string::npos);
    MP_CHECK(test, shares.find("Worker") != std::string::npos);
    MP_CHECK(test, shares.find("Connected") != std::string::npos);
    MP_CHECK(test, shares.find("Rate") != std::string::npos);
    MP_CHECK(test, shares.find("A/R/S") != std::string::npos);
    MP_CHECK(test, shares.find("cpu-ref-a.1") != std::string::npos);
    MP_CHECK(test, shares.find("cpu-ref-b.1") != std::string::npos);
    MP_CHECK(test, shares.find("00:02:32") != std::string::npos);
    MP_CHECK(test, shares.find("112/1/2") != std::string::npos);
    MP_CHECK(test, shares.find("Network RTT") == std::string::npos);
    MP_CHECK(test, shares.find("Server p95") != std::string::npos);
    MP_CHECK(test, shares.find("Predecessor") == std::string::npos);
    MP_CHECK(test, shares.find("Duplicate") == std::string::npos);
    MP_CHECK(test, shares.find("last activity") == std::string::npos);
    MP_CHECK(test, shares.find("pool-verified") == std::string::npos);

    Options shares_detailed = ascii_options(80);
    shares_detailed.compact = false;
    shares_detailed.verbosity = 2;
    const auto detailed_shares =
        strip_ansi(render_panel('S', snapshot, shares_detailed));
    MP_CHECK(test, detailed_shares.find("Duplicate") != std::string::npos);
    MP_CHECK(test, detailed_shares.find("Mismatched") != std::string::npos);
    MP_CHECK(test, detailed_shares.find("Predecessor") != std::string::npos);
    MP_CHECK(test, detailed_shares.find("Server p95") != std::string::npos);
    MP_CHECK(test, detailed_shares.find("980.0 us") != std::string::npos);
    MP_CHECK(test, detailed_shares.find("Session 11") != std::string::npos);
    MP_CHECK(test, detailed_shares.find("difficulty 1") != std::string::npos);
    MP_CHECK(test, detailed_shares.find("last activity") != std::string::npos ||
                       detailed_shares.find("Activity") != std::string::npos);
    MP_CHECK(test, detailed_shares.find("48 jobs") != std::string::npos);
    MP_CHECK(test, detailed_shares.find("Network RTT") == std::string::npos);

    PoolTelemetrySnapshot share_errors = snapshot;
    share_errors.pool.transport_errors = 2;
    share_errors.pool.protocol_errors = 1;
    share_errors.pool.queue_saturation = 1;
    const auto share_error_panel =
        strip_ansi(render_panel('S', share_errors, ascii_options(80)));
    MP_CHECK(test, share_error_panel.find("Warning") != std::string::npos);
    MP_CHECK(test, share_error_panel.find("transport errors") != std::string::npos);
    MP_CHECK(test, share_error_panel.find("protocol errors") != std::string::npos);
    MP_CHECK(test, share_error_panel.find("queue saturation") != std::string::npos);

    // MP-MOCHA-012 compact block history: full height, status, meaningful
    // confirmations and time only; hashes and provenance stay in detailed mode.
    const auto blocks = strip_ansi(render_panel('B', snapshot, ascii_options(60)));
    MP_CHECK(test, blocks.find("MOCK") != std::string::npos);
    MP_CHECK(test, blocks.find("Confirmed") != std::string::npos);
    MP_CHECK(test, blocks.find("Matured") != std::string::npos);
    MP_CHECK(test, blocks.find("Orphaned") != std::string::npos);
    MP_CHECK(test, blocks.find("Block history") != std::string::npos);
    MP_CHECK(test, blocks.find("Height") != std::string::npos);
    MP_CHECK(test, blocks.find("Status") != std::string::npos);
    MP_CHECK(test, blocks.find("Confirmations") != std::string::npos);
    MP_CHECK(test, blocks.find("Time") != std::string::npos);
    MP_CHECK(test, blocks.find("73") != std::string::npos);
    MP_CHECK(test, blocks.find("72") != std::string::npos);
    MP_CHECK(test, blocks.find("confirmed") != std::string::npos);
    MP_CHECK(test, blocks.find("orphaned") != std::string::npos);
    MP_CHECK(test, blocks.find("Hash") == std::string::npos);
    MP_CHECK(test, blocks.find("Legend") == std::string::npos);
    MP_CHECK(test, blocks.find("Conf L/A") == std::string::npos);
    MP_CHECK(test, blocks.find("A0") == std::string::npos);
    MP_CHECK(test, blocks.find("Candidates") == std::string::npos);
    MP_CHECK(test, blocks.find("Attempts") == std::string::npos);
    MP_CHECK(test, blocks.find("daemon-accepted") == std::string::npos);

    Options detailed_options = ascii_options(60);
    detailed_options.compact = false;
    detailed_options.verbosity = 2;
    const auto detailed_blocks = strip_ansi(render_panel('B', snapshot, detailed_options));
    MP_CHECK(test, detailed_blocks.find("Discovered") != std::string::npos);
    MP_CHECK(test, detailed_blocks.find("2026-09-21") != std::string::npos);
    MP_CHECK(test, detailed_blocks.find("(archived)") != std::string::npos);
    MP_CHECK(test, detailed_blocks.find("live 1 (chain 74)") != std::string::npos);
    MP_CHECK(test, detailed_blocks.find("archived 0 (chain 73)") != std::string::npos);
    MP_CHECK(test, detailed_blocks.find("Attempts") != std::string::npos);
    MP_CHECK(test, detailed_blocks.find("Hash") != std::string::npos);
    MP_CHECK(test, detailed_blocks.find("Candidates") != std::string::npos);

    // Pagination: ten most-recent entries by default, next page holds the rest.
    PoolTelemetrySnapshot many = snapshot;
    many.blocks.candidates.clear();
    for (int i = 0; i < 12; ++i) {
        BlockTelemetryRecord record = snapshot.blocks.candidates[0];
        record.admission_sequence = static_cast<std::uint64_t>(12 - i);
        record.height = static_cast<std::uint64_t>(1000 + (12 - i));
        record.block_hash = "hash-" + std::to_string(record.admission_sequence);
        record.archived = (i >= 10);
        record.confirmations = record.archived ? 3u : 1u;
        record.state = record.archived ? "orphaned" : "confirmed";
        many.blocks.candidates.push_back(record);
    }
    const auto page1 = strip_ansi(render_panel('B', many, ascii_options(60)));
    MP_CHECK(test, page1.find("Page") != std::string::npos);
    MP_CHECK(test, page1.find("1 / 2") != std::string::npos);
    MP_CHECK(test, page1.find("[ ] navigate") != std::string::npos);
    MP_CHECK(test, page1.find("1012") != std::string::npos);
    MP_CHECK(test, page1.find("1003") != std::string::npos);
    MP_CHECK(test, page1.find("1002") == std::string::npos);
    MP_CHECK(test, page1.find("1001") == std::string::npos);
    MP_CHECK(test, page1.find("showing") == std::string::npos);
    MP_CHECK(test, page1.find("A3") == std::string::npos);
    RenderState page2_state;
    page2_state.blocks_page = 1;
    const auto page2 = strip_ansi(render_panel('B', many, ascii_options(60), page2_state));
    MP_CHECK(test, page2.find("2 / 2") != std::string::npos);
    MP_CHECK(test, page2.find("1002") != std::string::npos);
    MP_CHECK(test, page2.find("1001") != std::string::npos);
    MP_CHECK(test, page2.find("1012") == std::string::npos);
    MP_CHECK(test, page2.find("A3") == std::string::npos);
    const auto page2_detailed = strip_ansi(
        render_panel('B', many, detailed_options, page2_state));
    MP_CHECK(test, page2_detailed.find("archived 3") != std::string::npos);
    MP_CHECK(test, page2_detailed.find("(archived)") != std::string::npos);
    for (const unsigned width : {40u, 60u, 80u, 100u}) {
        for (const bool compact : {true, false}) {
            Options options = ascii_options(width);
            options.compact = compact;
            const auto narrow_blocks =
                strip_ansi(render_panel('B', many, options, page2_state));
            MP_CHECK(test, !contains_line_wider_than(narrow_blocks, width));
            MP_CHECK(test, narrow_blocks.find("1002") != std::string::npos);
            MP_CHECK(test, narrow_blocks.find("1001") != std::string::npos);
        }
    }

    // MP-011D: compact archived summary stays one concise numeric field even
    // with large archive counts and long lifecycle status values. Detailed
    // Blocks retains the full archived breakdown, and every rendered line,
    // colored or plain, stays within the requested visible width.
    {
        PoolTelemetrySnapshot populated = snapshot;
        populated.blocks.archived_total = 4096;
        populated.blocks.archived_confirmed = 1024;
        populated.blocks.archived_matured = 1024;
        populated.blocks.archived_orphaned = 1024;
        populated.blocks.archived_rejected = 1024;
        populated.blocks.archived_not_sent = 0;
        populated.blocks.archived_abandoned_stale = 0;
        for (auto& candidate : populated.blocks.candidates) {
            candidate.state =
                "awaiting_eligibility_with_a_very_long_descriptive_status_value";
        }
        populated.daemon.last_error =
            "daemon RPC status with a deliberately long descriptive message";
        for (const unsigned width : {40u, 60u, 80u, 100u, 120u}) {
            for (const bool color : {false, true}) {
                for (const bool compact : {true, false}) {
                    Options options = ascii_options(width);
                    options.color = color;
                    options.compact = compact;
                    options.verbosity = compact ? 1 : 2;
                    for (const char key : {'H', 'S', 'B', 'N', 'P', '?'}) {
                        const auto panel = render_panel(key, populated, options);
                        MP_CHECK(test, !contains_line_wider_than(panel, width));
                    }
                    const auto summary = render_summary(populated, options);
                    MP_CHECK(test, !contains_line_wider_than(summary, width));
                    if (compact) {
                        const auto plain = strip_ansi(summary);
                        MP_CHECK(test, line_contains_both(plain, "Archived", "4096"));
                        MP_CHECK(test, plain.find("4096 total") == std::string::npos);
                    }
                }
            }
        }
        Options detailed = ascii_options(120);
        detailed.compact = false;
        detailed.verbosity = 2;
        const auto detailed_blocks =
            strip_ansi(render_panel('B', populated, detailed));
        MP_CHECK(test, line_contains_both(detailed_blocks, "Archived", "4096 total"));
        MP_CHECK(test, detailed_blocks.find("1024 confirmed") != std::string::npos);
        MP_CHECK(test, detailed_blocks.find("1024 matured") != std::string::npos);
        MP_CHECK(test, detailed_blocks.find("1024 orphaned") != std::string::npos);
        MP_CHECK(test, detailed_blocks.find("1024 rejected") != std::string::npos);
        Options colored = ascii_options(100);
        colored.color = true;
        const auto colored_summary = render_summary(populated, colored);
        MP_CHECK(test, colored_summary.find('\033') != std::string::npos);
        MP_CHECK(test, !contains_line_wider_than(colored_summary, 100));
    }

    const auto network = strip_ansi(render_panel('N', snapshot, ascii_options(80)));
    MP_CHECK(test, network.find("Node") != std::string::npos);
    MP_CHECK(test, network.find("Network") != std::string::npos);
    MP_CHECK(test, network.find("Status") != std::string::npos);
    MP_CHECK(test, network.find("Synchronized") != std::string::npos);
    MP_CHECK(test, network.find("RPC latency") != std::string::npos);
    MP_CHECK(test, network.find("4.2 ms") != std::string::npos);
    MP_CHECK(test, network.find("Height") != std::string::npos);
    MP_CHECK(test, network.find("16276122") != std::string::npos);
    MP_CHECK(test, network.find("Difficulty") != std::string::npos);
    MP_CHECK(test, network.find("1000000000") != std::string::npos);
    MP_CHECK(test, network.find("Network rate") != std::string::npos);
    MP_CHECK(test, network.find("2.1 G g/s") != std::string::npos);
    MP_CHECK(test, network.find("Time to find") != std::string::npos);
    MP_CHECK(test, network.find("24.7 years") != std::string::npos);
    MP_CHECK(test, network.find("Rate basis") == std::string::npos);
    MP_CHECK(test, network.find("Template") == std::string::npos);
    MP_CHECK(test, network.find("mock_rpc_bridge") == std::string::npos);
    MP_CHECK(test, network.find("Reorgs") == std::string::npos);
    MP_CHECK(test, network.find("Nettype") == std::string::npos);

    Options network_detailed = ascii_options(80);
    network_detailed.compact = false;
    network_detailed.verbosity = 2;
    const auto detailed_network =
        strip_ansi(render_panel('N', snapshot, network_detailed));
    MP_CHECK(test, detailed_network.find("Rate basis") != std::string::npos);
    MP_CHECK(test, detailed_network.find("Template") != std::string::npos);
    MP_CHECK(test, detailed_network.find("mock_rpc_bridge") == std::string::npos);
    MP_CHECK(test, detailed_network.find("Mock RPC") != std::string::npos);
    MP_CHECK(test, detailed_network.find("Reorgs") != std::string::npos);
    MP_CHECK(test, detailed_network.find("Timeouts/errors") != std::string::npos);

    PoolTelemetrySnapshot daemon_error = snapshot;
    daemon_error.daemon.connected = false;
    daemon_error.daemon.synchronized = false;
    daemon_error.daemon.last_error = "rpc timeout";
    const auto node_error =
        strip_ansi(render_panel('N', daemon_error, ascii_options(80)));
    MP_CHECK(test, node_error.find("Disconnected") != std::string::npos);
    MP_CHECK(test, node_error.find("Last error") != std::string::npos);
    MP_CHECK(test, node_error.find("rpc timeout") != std::string::npos);

    PoolTelemetrySnapshot no_difficulty = snapshot;
    no_difficulty.network.difficulty.clear();
    const auto network_missing = strip_ansi(
        render_panel('N', no_difficulty, ascii_options(80)));
    MP_CHECK(test, network_missing.find("N/A (difficulty unavailable)") ==
                     std::string::npos);
    MP_CHECK(test, network_missing.find("Network rate") != std::string::npos);
    MP_CHECK(test, network_missing.find("Difficulty") != std::string::npos);
    const bool missing_network_balanced =
        line_contains_both(network_missing, "Difficulty", "N/A") &&
        line_contains_both(network_missing, "Network rate", "N/A") &&
        line_contains_both(network_missing, "Time to find", "N/A");
    MP_CHECK(test, missing_network_balanced);
    PoolTelemetrySnapshot no_pool_rate = snapshot;
    no_pool_rate.estimated_graphrate_average = 0.0;
    const auto network_no_rate = strip_ansi(
        render_panel('N', no_pool_rate, ascii_options(80)));
    MP_CHECK(test, network_no_rate.find("N/A (pool graph rate unavailable)") ==
                     std::string::npos);
    MP_CHECK(test, network_no_rate.find("Time to find") != std::string::npos);
    const bool missing_time_to_find =
        line_contains_both(network_no_rate, "Time to find", "N/A");
    MP_CHECK(test, missing_time_to_find);
    PoolTelemetrySnapshot bad_difficulty = snapshot;
    bad_difficulty.network.difficulty = "not-a-number";
    const auto network_bad = strip_ansi(
        render_panel('N', bad_difficulty, ascii_options(80)));
    MP_CHECK(test, network_bad.find("N/A (difficulty unavailable)") ==
                     std::string::npos);
    const bool invalid_difficulty_na =
        line_contains_both(network_bad, "Difficulty", "N/A") &&
        line_contains_both(network_bad, "Network rate", "N/A");
    MP_CHECK(test, invalid_difficulty_na);

    // TST-UI-001R1: compact Network panel balance, semantic colors and
    // documented RPC latency thresholds.
    {
        Options colored_network = ascii_options(80);
        colored_network.color = true;
        const auto colored = render_panel('N', snapshot, colored_network);
        MP_CHECK(test, contains_colored(colored, "166;227;161", "Synchronized"));
        MP_CHECK(test, contains_colored(colored, "166;227;161", "16276122"));
        MP_CHECK(test, contains_colored(colored, "166;227;161", "4.2 ms"));
        MP_CHECK(test, contains_colored(colored, "148;226;213", "1000000000"));
        MP_CHECK(test, contains_colored(colored, "148;226;213", "2.1 G g/s"));
        MP_CHECK(test, contains_colored(colored, "137;180;250", "24.7 years"));
        const auto plain = strip_ansi(colored);
        MP_CHECK(test, line_contains_both(plain, "Node", "Network"));
        MP_CHECK(test, line_contains_both(plain, "Status", "Difficulty"));
        MP_CHECK(test, line_contains_both(plain, "Height", "Network rate"));
        MP_CHECK(test, line_contains_both(plain, "RPC latency", "Time to find"));
        MP_CHECK(test, plain.find("Work") == std::string::npos);
        MP_CHECK(test, !line_contains_both(plain, "Height", "Time to find"));

        auto elevated = snapshot;
        elevated.daemon.rpc_latency_last_ns = 12'000'000;
        const auto elevated_colored = render_panel('N', elevated, colored_network);
        MP_CHECK(test, contains_colored(elevated_colored, "249;226;175", "12.0 ms"));
        auto severe = snapshot;
        severe.daemon.rpc_latency_last_ns = 60'000'000;
        const auto severe_colored = render_panel('N', severe, colored_network);
        MP_CHECK(test, contains_colored(severe_colored, "243;139;168", "60.0 ms"));

        // TST-UI-001R3 (AUDIT-001 L-1): exact latency boundaries. <= 5 ms is healthy
        // (green), > 5 ms and < 50 ms elevated (yellow), >= 50 ms severe (red).
        struct LatencyCase { std::uint64_t ns; const char* text; const char* rgb; };
        for (const auto& item : {LatencyCase{4'999'999, "5.0 ms", "166;227;161"},
                                 LatencyCase{5'000'000, "5.0 ms", "166;227;161"},
                                 LatencyCase{5'000'001, "5.0 ms", "249;226;175"},
                                 LatencyCase{49'999'999, "50.0 ms", "249;226;175"},
                                 LatencyCase{50'000'000, "50.0 ms", "243;139;168"}}) {
            auto boundary = snapshot;
            boundary.daemon.rpc_latency_last_ns = item.ns;
            MP_CHECK(test, contains_colored(render_panel('N', boundary, colored_network),
                                            item.rgb, item.text));
        }

        // TST-UI-001R3 (AUDIT-001 M-1): share and block counters are exact and grouped
        // with commas from 10,000; smaller counts stay plain; heights and difficulty
        // keep exact digits.
        {
            auto large = snapshot;
            large.pool.accepted_shares = 1'234'567;
            large.pool.rejected_shares = 12'345;
            large.pool.stale_shares = 9'999;
            large.pool.duplicate_submissions = 10'000;
            large.blocks.confirmed_blocks = 10'001;
            large.blocks.matured_blocks = 123'456;
            large.blocks.orphaned_blocks = 9'999;
            for (const bool detailed_mode : {false, true}) {
                Options grouped = ascii_options(100);
                grouped.compact = !detailed_mode;
                for (const char key : {'H', 'S'}) {
                    const auto text = strip_ansi(render_panel(key, large, grouped));
                    MP_CHECK(test, text.find("1,234,567") != std::string::npos);
                    MP_CHECK(test, text.find("12,345") != std::string::npos);
                    MP_CHECK(test, text.find("1234567") == std::string::npos);
                    MP_CHECK(test, text.find("12345 ") == std::string::npos);
                    MP_CHECK(test, text.find("9999 (") != std::string::npos);
                    MP_CHECK(test, text.find("9,999 (") == std::string::npos);
                    if (key == 'H') {
                        MP_CHECK(test, text.find("10,001") != std::string::npos);
                        MP_CHECK(test, text.find("123,456") != std::string::npos);
                        MP_CHECK(test, text.find("16276122") != std::string::npos);
                        MP_CHECK(test, text.find("16,276,122") == std::string::npos);
                    }
                    if (key == 'S' && detailed_mode)
                        MP_CHECK(test, text.find("10,000") != std::string::npos);
                }
            }
            // The wire/JSON snapshot keeps exact undelimited integers.
            const auto json = format_pool_telemetry_json(large);
            MP_CHECK(test, json.find("\"accepted_shares\":1234567") != std::string::npos);
            MP_CHECK(test, json.find("1,234,567") == std::string::npos);
        }

        auto degraded = snapshot;
        degraded.daemon.state = "degraded";
        const auto degraded_colored = render_panel('N', degraded, colored_network);
        MP_CHECK(test, contains_colored(degraded_colored, "249;226;175", "Degraded"));

        auto missing = no_difficulty;
        missing.daemon.present = false;
        missing.daemon.connected = false;
        const auto missing_colored = render_panel('N', missing, colored_network);
        MP_CHECK(test, contains_colored(missing_colored, "147;153;178", "Not attached"));
        MP_CHECK(test, contains_colored(missing_colored, "147;153;178", "N/A"));

        auto substantial = snapshot;
        substantial.daemon.synchronized = false;
        substantial.daemon.observed_height = 16276100;
        substantial.daemon.target_height = 16276122;
        substantial.daemon.status_fresh = true;
        substantial.daemon.connected = true;
        substantial.daemon.daemon_offline = false;
        const auto substantial_colored = render_panel('N', substantial, colored_network);
        MP_CHECK(test, contains_colored(substantial_colored, "243;139;168", "Not synchronized"));
        MP_CHECK(test, contains_colored(substantial_colored, "243;139;168", "16276122"));
        auto slight = substantial;
        slight.daemon.observed_height = 16276118;
        const auto slight_colored = render_panel('N', slight, colored_network);
        MP_CHECK(test, contains_colored(slight_colored, "249;226;175", "Not synchronized"));
        MP_CHECK(test, contains_colored(slight_colored, "249;226;175", "16276122"));
    }

    const auto storage = strip_ansi(render_panel('P', snapshot, ascii_options(80)));
    MP_CHECK(test, storage.find("Healthy") != std::string::npos);
    MP_CHECK(test, storage.find("Candidates") != std::string::npos);
    MP_CHECK(test, storage.find("Database") != std::string::npos);
    MP_CHECK(test, storage.find("96.0 KiB") != std::string::npos);
    MP_CHECK(test, storage.find("Schema") == std::string::npos);
    MP_CHECK(test, storage.find("WAL") == std::string::npos);
    MP_CHECK(test, storage.find("Commit p99") == std::string::npos);
    MP_CHECK(test, storage.find("Nonce epoch") == std::string::npos);
    MP_CHECK(test, storage.find("Queues") == std::string::npos);
    MP_CHECK(test, storage.find("Recovery history") == std::string::npos);

    Options persistence_detailed = ascii_options(80);
    persistence_detailed.compact = false;
    persistence_detailed.verbosity = 2;
    const auto detailed_storage =
        strip_ansi(render_panel('P', snapshot, persistence_detailed));
    MP_CHECK(test, detailed_storage.find("Schema") != std::string::npos);
    MP_CHECK(test, detailed_storage.find("v5") != std::string::npos);
    MP_CHECK(test, detailed_storage.find("WAL") != std::string::npos);
    MP_CHECK(test, detailed_storage.find("4.0 KiB") != std::string::npos);
    MP_CHECK(test, detailed_storage.find("Recovery history") != std::string::npos);
    MP_CHECK(test, detailed_storage.find("Integrity") != std::string::npos);
    MP_CHECK(test, detailed_storage.find("Commit p99") != std::string::npos);
    MP_CHECK(test, detailed_storage.find("Nonce epoch") != std::string::npos);

    PoolTelemetrySnapshot storage_error = snapshot;
    storage_error.persistence.healthy = false;
    storage_error.persistence.commit_errors = 2;
    storage_error.persistence.recovery_status = 3;
    storage_error.persistence.storage_saturated_latch = true;
    storage_error.persistence.last_integrity_check_ok = false;
    storage_error.persistence.mining_pause_reason = "storage saturated";
    const auto storage_error_panel =
        strip_ansi(render_panel('P', storage_error, ascii_options(80)));
    MP_CHECK(test, storage_error_panel.find("UNHEALTHY") != std::string::npos);
    MP_CHECK(test, storage_error_panel.find("Commit errors") != std::string::npos);
    MP_CHECK(test, storage_error_panel.find("LATCHED") != std::string::npos);
    MP_CHECK(test, storage_error_panel.find("database_corrupt") != std::string::npos);
    MP_CHECK(test, storage_error_panel.find("check failed") != std::string::npos);
    MP_CHECK(test, storage_error_panel.find("storage saturated") != std::string::npos);

    PoolTelemetrySnapshot storage_disabled = snapshot;
    storage_disabled.persistence.enabled = false;
    const auto disabled_storage =
        strip_ansi(render_panel('P', storage_disabled, ascii_options(80)));
    MP_CHECK(test, disabled_storage.find("Disabled") != std::string::npos);
    MP_CHECK(test, disabled_storage.find("N/A (disabled") == std::string::npos);

    const auto help = strip_ansi(render_panel('?', snapshot, ascii_options(80)));
    for (const char key : {'H', 'S', 'B', 'N', 'P', 'A', 'J', 'V', 'C', 'Q', '?'})
        MP_CHECK(test, help.find(std::string(1, key)) != std::string::npos);
    MP_CHECK(test, help.find("integrated launch") != std::string::npos);
    MP_CHECK(test, help.find("Standalone monitor") != std::string::npos);
    MP_CHECK(test, help.find("never stops the pool") != std::string::npos);
    MP_CHECK(test, help.find("Worker / block pages") != std::string::npos);

    const auto wide_overview = strip_ansi(render_panel('H', snapshot, ascii_options(100)));
    const auto narrow_overview = strip_ansi(render_panel('H', snapshot, ascii_options(40)));
    MP_CHECK(test, wide_overview != narrow_overview);
    MP_CHECK(test, wide_overview.find("Current window") == std::string::npos);

    // Event tracker: quiet accepted/job by default; reject/stale/block/net always visible.
    EventTracker tracker;
    tracker.prime(snapshot);
    PoolTelemetrySnapshot changed = snapshot;
    changed.pool.accepted_shares += 1;
    changed.pool.jobs_issued += 1;
    changed.pool.rejected_shares += 1;
    changed.pool.stale_shares += 1;
    changed.blocks.candidates[0].state = "matured";
    changed.blocks.candidates[0].matured = true;
    changed.daemon.state = "degraded";
    changed.persistence.healthy = false;
    Options quiet_options = ascii_options(80);
    const auto quiet_lines = tracker.diff(changed, quiet_options, "12:00:00");
    std::string joined;
    for (const auto& line : quiet_lines) joined += line + "\n";
    MP_CHECK(test, joined.find("ACCEPT") == std::string::npos);
    MP_CHECK(test, joined.find(" JOB ") == std::string::npos);
    MP_CHECK(test, joined.find("REJECT") != std::string::npos);
    MP_CHECK(test, joined.find("STALE") != std::string::npos);
    MP_CHECK(test, joined.find("BLOCK") != std::string::npos);
    MP_CHECK(test, joined.find("NET") != std::string::npos);
    MP_CHECK(test, joined.find("STORAGE") != std::string::npos);
    MP_CHECK(test, joined.find("UNHEALTHY") != std::string::npos);

    EventTracker loud;
    loud.prime(snapshot);
    Options loud_options = ascii_options(80);
    loud_options.accepted_notifications = true;
    loud_options.job_notifications = true;
    const auto loud_lines = loud.diff(changed, loud_options, "12:00:00");
    std::string loud_joined;
    for (const auto& line : loud_lines) loud_joined += line + "\n";
    MP_CHECK(test, loud_joined.find("ACCEPT") != std::string::npos);
    MP_CHECK(test, loud_joined.find(" JOB ") != std::string::npos);

    // Match the miner's actual SGR spans, label width and Unicode separator.
    Options rich = loud_options;
    rich.color = true;
    rich.unicode = true;
    EventTracker rich_tracker;
    rich_tracker.prime(snapshot);
    const auto rich_lines = rich_tracker.diff(changed, rich, "12:00:00");
    std::string rich_events;
    for (const auto& line : rich_lines) rich_events += line + "\n";
    MP_CHECK(test, rich_events.find("\033[38;2;147;153;178m12:00:00\033[0m  "
                                    "\033[38;2;166;227;161mACCEPT\033[0m    "
                                    "\033[38;2;147;153;178m#197\033[0m"
                                    "\033[38;2;69;71;90m \u00b7 \033[0m"
                                    "\033[38;2;166;227;161mpool-verified\033[0m") != std::string::npos);
    MP_CHECK(test, rich_events.find("\033[38;2;243;139;168mREJECT\033[0m") != std::string::npos);
    MP_CHECK(test, rich_events.find("\033[38;2;203;166;247mBLOCK\033[0m") != std::string::npos);
    MP_CHECK(test, rich_events.find("\033[38;2;243;139;168mPersistence UNHEALTHY\033[0m") != std::string::npos);
    MP_CHECK(test, rich_events.find("confirmed confirmations") == std::string::npos);
    MP_CHECK(test, render_event("12:00:00", "WATCH", "Stale", EventTone::warning, rich) ==
        "\033[38;2;147;153;178m12:00:00\033[0m  "
        "\033[38;2;249;226;175mWATCH\033[0m     "
        "\033[38;2;249;226;175mStale\033[0m");
    // Candidate lifecycle details come from the existing snapshot, including admission age and retries.
    PoolTelemetrySnapshot block_change = snapshot;
    auto& candidate = block_change.blocks.candidates.front();
    candidate.state = "submission_attempted";
    candidate.confirmations = 0;
    candidate.submission_attempts = 2;
    candidate.discovered_unix_ms = block_change.generated_unix_ms - 80000;
    EventTracker block_tracker;
    block_tracker.prime(snapshot);
    const auto attempt = block_tracker.diff(block_change, rich, "12:00:01");
    MP_CHECK(test, attempt.size() == 1);
    MP_CHECK(test, attempt[0].find("Submit attempted") != std::string::npos);
    MP_CHECK(test, strip_ansi(attempt[0]).find("0 conf.") == std::string::npos);
    MP_CHECK(test, strip_ansi(attempt[0]).find("fc5cc3995\u2026") != std::string::npos);
    MP_CHECK(test, attempt[0].find("\033[38;2;147;153;178m12:00:01\033[0m  "
                                   "\033[38;2;203;166;247mBLOCK\033[0m  "
                                   "\033[38;2;205;214;244m73") != std::string::npos);
    MP_CHECK(test, strip_ansi(attempt[0]).find("1 retry") != std::string::npos);
    candidate.submission_attempts = 3;
    const auto retry = block_tracker.diff(block_change, rich, "12:00:02");
    MP_CHECK(test, retry.size() == 1);
    MP_CHECK(test, strip_ansi(retry[0]).find("2 retries") != std::string::npos);
    candidate.state = "confirmed";
    candidate.confirmations = 1;
    const auto confirmed = block_tracker.diff(block_change, rich, "12:00:03");
    MP_CHECK(test, confirmed.size() == 1);
    MP_CHECK(test, confirmed[0].find("\033[38;2;166;227;161m\u2713 1 confirmation\033[0m") != std::string::npos);
    MP_CHECK(test, strip_ansi(confirmed[0]).find("1 confirmation") != std::string::npos);
    MP_CHECK(test, strip_ansi(confirmed[0]).find("\u2713 Confirmed") == std::string::npos);
    MP_CHECK(test, strip_ansi(confirmed[0]).find("age") != std::string::npos);
    MP_CHECK(test, block_tracker.diff(block_change, rich, "12:00:04").empty());
    candidate.archived = true;
    candidate.submission_attempts = 0;
    MP_CHECK(test, block_tracker.diff(block_change, rich, "12:00:05").empty());

    // A network height change alone never produces a locally mined block event.
    EventTracker network_only;
    network_only.prime(snapshot);
    auto new_tip = snapshot;
    new_tip.network.height = snapshot.network.height.value_or(0) + 1;
    MP_CHECK(test, network_only.diff(new_tip, rich, "12:00:06").empty());

    auto transition = snapshot;
    auto& record = transition.blocks.candidates.front();
    record.state = "matured";
    record.matured = true;
    EventTracker lifecycle;
    lifecycle.prime(transition);
    record.state = "confirmed";
    record.matured = false;
    const auto revoked = lifecycle.diff(transition, rich, "12:00:07");
    MP_CHECK(test, revoked.size() == 1);
    MP_CHECK(test, revoked[0].find("\033[38;2;249;226;175mMaturity revoked\033[0m") != std::string::npos);
    record.state = "orphaned";
    lifecycle.diff(transition, rich, "12:00:08");
    record.state = "confirmed";
    record.discovered_unix_ms.reset();
    record.block_hash.clear();
    record.submission_attempts = 0;
    const auto restored = lifecycle.diff(transition, rich, "12:00:09");
    MP_CHECK(test, restored.size() == 1);
    MP_CHECK(test, restored[0].find("\033[38;2;166;227;161m\u2713 Restored 1 conf.\033[0m") != std::string::npos);
    MP_CHECK(test, strip_ansi(restored[0]).find("age ") == std::string::npos);
    MP_CHECK(test, strip_ansi(restored[0]).find("retry") == std::string::npos);

    // Block cells retain their visible positions across lifecycle and missing values.
    for (const unsigned width : {80u, 100u, 120u}) {
        Options aligned = rich;
        aligned.width = width;
        auto next = snapshot;
        auto& block = next.blocks.candidates.front();
        EventTracker alignment;
        alignment.prime(next);
        const auto column = [](std::string_view line, std::string_view value) {
            const auto offset = line.find(value);
            if (offset == std::string_view::npos) return std::string_view::npos;
            std::size_t cells = 0;
            for (std::size_t i = 0; i < offset; ++i)
                if ((static_cast<unsigned char>(line[i]) & 0xc0) != 0x80) ++cells;
            return cells;
        };
        const std::string hash_token = width >= 100 ?
            "fc5cc39955a03731\u2026" : "fc5cc3995\u2026";
        std::size_t outcome_column = 0, hash_column = 0, age_column = 0;
        for (const auto state : {"accepted", "confirmed", "matured", "rejected"}) {
            block.state = state;
            block.confirmations = block.state == "confirmed" ? 1 : block.state == "matured" ? 60 : 0;
            block.submission_attempts = block.state == "accepted" ? 1 : 2;
            const auto event = alignment.diff(next, aligned, "12:00:00");
            MP_CHECK(test, event.size() == 1);
            const auto line = strip_ansi(event.front());
            MP_CHECK(test, line.find('\n') == std::string::npos);
            MP_CHECK(test, !contains_line_wider_than(line, width));
            const std::string expected_outcome =
                block.state == std::string("accepted") ? "Daemon accepted" :
                block.state == std::string("confirmed") ? "\u2713 1 confirmation" :
                block.state == std::string("matured") ? "\u2713 Matured 60 conf." :
                "Daemon rejected";
            const auto outcome = column(line, expected_outcome);
            const auto hash = column(line, hash_token);
            const auto age = column(line, "age ");
            MP_CHECK(test, outcome != std::string_view::npos &&
                           hash != std::string_view::npos && age != std::string_view::npos);
            if (block.state == std::string("accepted")) {
                outcome_column = outcome;
                hash_column = hash;
                age_column = age;
            }
            MP_CHECK(test, outcome == outcome_column &&
                           hash == hash_column && age == age_column);
            MP_CHECK(test, hash_column - outcome_column == 20u);
        }
        MP_CHECK(test, display_width(hash_token) == (width >= 100 ? 17u : 10u));

        const auto check_confirmed = [&](std::uint64_t count, std::string_view expected) {
            auto before = snapshot;
            auto& before_block = before.blocks.candidates.front();
            before_block.state = "accepted";
            before_block.confirmations = 0;
            before_block.submission_attempts = 1;
            auto after = before;
            auto& after_block = after.blocks.candidates.front();
            after_block.state = "confirmed";
            after_block.confirmations = count;
            EventTracker count_tracker;
            count_tracker.prime(before);
            const auto event = count_tracker.diff(after, aligned, "12:00:00");
            MP_CHECK(test, event.size() == 1);
            const auto line = strip_ansi(event.front());
            MP_CHECK(test, line.find(expected) != std::string::npos);
            MP_CHECK(test, !contains_line_wider_than(line, width));
            if (count == 0) {
                MP_CHECK(test, line.find("\u2713 Confirmed") != std::string::npos);
                MP_CHECK(test, line.find("confirmation") == std::string::npos);
                MP_CHECK(test, line.find("0 conf") == std::string::npos);
            } else {
                MP_CHECK(test, line.find("\u2713 Confirmed") == std::string::npos);
            }
        };
        check_confirmed(1u, "\u2713 1 confirmation");
        check_confirmed(2u, "\u2713 2 confirmations");
        check_confirmed(0u, "\u2713 Confirmed");

        auto long_status = snapshot;
        auto& status_block = long_status.blocks.candidates.front();
        status_block.state = "submission_attempted";
        status_block.confirmations = 0;
        status_block.submission_attempts = 1;
        EventTracker compact_tracker;
        compact_tracker.prime(snapshot);
        const auto compact_event = compact_tracker.diff(long_status, aligned, "12:00:00");
        MP_CHECK(test, compact_event.size() == 1);
        const auto compact_line = strip_ansi(compact_event.front());
        MP_CHECK(test, compact_line.find("Submit attempted") != std::string::npos);
        MP_CHECK(test, compact_line.find("Submission attempted") == std::string::npos);
        MP_CHECK(test, !contains_line_wider_than(compact_line, width));

        block.state = "accepted";
        block.block_hash.clear();
        const auto missing = strip_ansi(alignment.diff(next, aligned, "12:00:00").front());
        MP_CHECK(test, column(missing, "age ") == age_column);

        auto precise = snapshot;
        auto& precise_block = precise.blocks.candidates.front();
        EventTracker millis;
        millis.prime(snapshot);
        const auto check_ms = [&](std::uint64_t elapsed, std::string_view expected,
                                  const char* state) {
            precise_block.state = state;
            precise_block.confirmations = 0;
            precise_block.submission_attempts = 1;
            precise_block.discovered_unix_ms = precise.generated_unix_ms - elapsed;
            const auto event = millis.diff(precise, aligned, "12:00:00");
            MP_CHECK(test, event.size() == 1);
            const auto line = strip_ansi(event.front());
            MP_CHECK(test, line.find(expected) != std::string::npos);
            MP_CHECK(test, line.find("<1s") == std::string::npos);
            MP_CHECK(test, !contains_line_wider_than(line, width));
        };
        check_ms(810u, "age 810ms", "submission_attempted");
        check_ms(109u, "age 109ms", "accepted");
    }

    // Compact tables remain bounded and both worker pages are reachable.
    PoolTelemetrySnapshot large = many;
    large.workers.clear();
    for (unsigned i = 0; i < 19; ++i) {
        auto worker = snapshot.workers.front();
        worker.login = "worker-" + std::to_string(100 + i);
        large.workers.push_back(worker);
    }
    for (const unsigned width : {80u, 100u}) {
        for (const char key : std::string("HSBNP?")) {
            const auto panel = render_panel(key, large, ascii_options(width));
            MP_CHECK(test, std::count(panel.begin(), panel.end(), '\n') <= (width == 80 ? 24 : 30));
        }
        RenderState worker_page;
        worker_page.workers_page = 1;
        const auto next = render_panel('S', large, ascii_options(width), worker_page);
        MP_CHECK(test, next.find("worker-108") != std::string::npos);
        MP_CHECK(test, next.find("worker-100") == std::string::npos);
        MP_CHECK(test, next.find("2 / 3") != std::string::npos);
    }

    large.pool.transport_errors = 2;
    large.pool.protocol_errors = 1;
    large.pool.queue_saturation = 3;
    large.blocks.reconciliation_errors = 1;
    large.blocks.eligibility_failures = 1;
    large.daemon.last_error = std::string(230, 'x');
    large.persistence.healthy = false;
    large.persistence.last_integrity_check_ok = false;
    large.persistence.storage_saturated_latch = true;
    large.persistence.commit_errors = 1;
    large.persistence.mining_pause_reason = "storage is saturated";
    RenderState unhealthy;
    unhealthy.snapshot_stale = true;
    unhealthy.snapshot_age_ms = 3000;
    for (const char key : std::string("HSBNP")) {
        const auto panel = render_panel(key, large, ascii_options(80), unhealthy);
        MP_CHECK(test, std::count(panel.begin(), panel.end(), '\n') <= 24);
    }

    // Setup wizard config loading, redaction and screens.
    ServerConfig wizard_config;
    MP_CHECK(test, load_server_config_file(wizard_config_path, wizard_config, error));
    MP_CHECK(test, wizard_config.live_isolated && !wizard_config.mock_mode);
    MP_CHECK(test, wizard_config.daemon_rpc_port == 38651u);
    MP_CHECK(test, wizard_config.persistence_enabled);
    const auto review = render_setup_screen("review", wizard_config,
                                            wizard_config_path, ascii_options(60));
    MP_CHECK(test, review.find("swap-testnet-placeholder-address") == std::string::npos);
    MP_CHECK(test, review.find("<redacted>") != std::string::npos);
    MP_CHECK(test, review.find("LIVE-ISOLATED") != std::string::npos);
    MP_CHECK(test, review.find("No server") != std::string::npos);
    MP_CHECK(test, !contains_line_wider_than(review, 60));
    const auto welcome = render_setup_screen("welcome", wizard_config, wizard_config_path,
                                             ascii_options(40));
    MP_CHECK(test, welcome.find("never starts a server") != std::string::npos);
    const auto success = render_setup_screen("success", wizard_config, "micropool-config.json",
                                             ascii_options(60));
    MP_CHECK(test, success.find("mp-micropool-server --config") != std::string::npos);
    const auto cancel = render_setup_screen("cancel", wizard_config, wizard_config_path,
                                            ascii_options(60));
    MP_CHECK(test, cancel.find("No file was written") != std::string::npos);

    const std::filesystem::path temp_dir = std::filesystem::temp_directory_path();
    const std::string cancel_path = (temp_dir / "mp009-cancel-test.json").string();
    std::filesystem::remove(cancel_path);
    {
        std::istringstream input("q\n");
        std::ostringstream output;
        ServerConfig defaults;
        defaults.mock_mode = true;
        const auto result = run_setup_wizard(input, output, cancel_path, defaults,
                                             ascii_options(80));
        MP_CHECK(test, result.cancelled);
        MP_CHECK(test, result.error.empty());
        MP_CHECK(test, !std::filesystem::exists(cancel_path));
    }

    const std::string save_path = (temp_dir / "mp009-save-test.json").string();
    const std::string snap_path = (temp_dir / "mp009-save-snapshot.json").string();
    std::filesystem::remove(save_path);
    std::filesystem::remove(snap_path);
    {
        std::istringstream input("1\n16276122\n0\nn\ninfo\n" + snap_path + "\n1000\n" +
                                 save_path + "\ny\n");
        std::ostringstream output;
        ServerConfig defaults;
        defaults.mock_mode = true;
        const auto result = run_setup_wizard(input, output, save_path, defaults,
                                             ascii_options(80));
        MP_CHECK(test, result.error.empty());
        MP_CHECK(test, result.saved);
        MP_CHECK(test, std::filesystem::exists(save_path));
        ServerConfig saved;
        MP_CHECK(test, load_server_config_file(save_path, saved, error));
        MP_CHECK(test, saved.mock_mode && !saved.live_isolated);
        MP_CHECK(test, !saved.persistence_enabled);
        MP_CHECK(test, saved.log_level == LogLevel::info);
        MP_CHECK(test, saved.telemetry_snapshot_path == snap_path);
        MP_CHECK(test, saved.telemetry_snapshot_interval_ms == 1000u);
        const auto validation = validate_server_config(saved);
        MP_CHECK(test, validation.ok);
        ServerConfig parsed_cli;
        bool help = false;
        std::string cli_error;
        std::string config_flag = "--config";
        std::string config_value = save_path;
        char* cli_argv[] = {const_cast<char*>("mp-micropool-server"),
                            config_flag.data(), config_value.data(),
                            const_cast<char*>("--telemetry-snapshot"),
                            const_cast<char*>("from-cli.json")};
        MP_CHECK(test, parse_server_config(5, cli_argv, parsed_cli, help, cli_error));
        MP_CHECK(test, !help && cli_error.empty());
        MP_CHECK(test, parsed_cli.mock_mode && !parsed_cli.live_isolated);
        MP_CHECK(test, parsed_cli.log_level == LogLevel::info);
        MP_CHECK(test, parsed_cli.telemetry_snapshot_path == "from-cli.json");
        std::filesystem::remove(save_path);
    }

    // MP-010A mainnet setup wizard: explicit opt-in, persistent loopback port
    // and durable persistence; review redacts the public address.
    const std::string mainnet_path = (temp_dir / "mp010a-mainnet-test.json").string();
    const std::string mainnet_snap = (temp_dir / "mp010a-mainnet-snapshot.json").string();
    std::filesystem::remove(mainnet_path);
    std::filesystem::remove(mainnet_snap);
    {
        std::istringstream input(
            "3\n127.0.0.1\n19950\npublic-mainnet-address-for-tests\ny\n"
            "127.0.0.1\n14660\nmp-mainnet.db\ninfo\n" + mainnet_snap +
            "\n1000\n" + mainnet_path + "\ny\n");
        std::ostringstream output;
        ServerConfig defaults;
        defaults.mock_mode = true;
        const auto result = run_setup_wizard(input, output, mainnet_path, defaults,
                                             ascii_options(80));
        MP_CHECK(test, result.error.empty());
        MP_CHECK(test, result.saved);
        MP_CHECK(test, std::filesystem::exists(mainnet_path));
        ServerConfig saved;
        MP_CHECK(test, load_server_config_file(mainnet_path, saved, error));
        MP_CHECK(test, saved.mainnet && !saved.mock_mode && !saved.live_isolated);
        MP_CHECK(test, saved.daemon_expected_nettype == "mainnet");
        MP_CHECK(test, saved.daemon_rpc_port == 19950u);
        MP_CHECK(test, saved.port == 14660u);
        MP_CHECK(test, !saved.allow_private_lan);
        MP_CHECK(test, saved.live_submit_blocks);
        MP_CHECK(test, saved.persistence_enabled);
        MP_CHECK(test, saved.persistence_database_path == "mp-mainnet.db");
        MP_CHECK(test, validate_server_config(saved).ok);
        const auto review = render_setup_screen("review", saved, mainnet_path,
                                                ascii_options(60));
        MP_CHECK(test, review.find("MAINNET") != std::string::npos);
        MP_CHECK(test, review.find("public-mainnet-address-for-tests") ==
                           std::string::npos);
        MP_CHECK(test, review.find("<redacted>") != std::string::npos);
        MP_CHECK(test, review.find("127.0.0.1:14660") != std::string::npos);
        MP_CHECK(test, !contains_line_wider_than(review, 60));
        std::filesystem::remove(mainnet_path);
    }

    // Display preferences round-trip, ignore missing files and reject malformed input.
    const std::string prefs_path =
        (std::filesystem::temp_directory_path() / "mp009r1-prefs.json").string();
    std::filesystem::remove(prefs_path);
    {
        Options prefs;
        prefs.verbosity = 2;
        prefs.compact = true;
        prefs.accepted_notifications = true;
        prefs.job_notifications = false;
        MP_CHECK(test, save_console_preferences(prefs_path, prefs, error));
        MP_CHECK(test, error.empty());
        Options loaded;
        MP_CHECK(test, load_console_preferences(prefs_path, loaded, error));
        MP_CHECK(test, loaded.verbosity == 2);
        MP_CHECK(test, loaded.compact);
        MP_CHECK(test, loaded.accepted_notifications);
        MP_CHECK(test, !loaded.job_notifications);
        Options unchanged;
        std::ofstream bad_prefs(prefs_path);
        bad_prefs << "{\"schema_version\":1,\"unknown\":true}\n";
        bad_prefs.close();
        MP_CHECK(test, !load_console_preferences(prefs_path, unchanged, error));
        MP_CHECK(test, error.find("unknown preferences field") != std::string::npos);
        MP_CHECK(test, unchanged.verbosity == 1);
        std::filesystem::remove(prefs_path);
        Options missing;
        MP_CHECK(test, load_console_preferences(prefs_path, missing, error));
        MP_CHECK(test, missing.verbosity == 1);
    }

    // Strict config loader rejects unknown fields and invalid modes.
    const std::string bad_path = (temp_dir / "mp009-bad-config.json").string();
    {
        std::ofstream bad(bad_path);
        bad << "{\"schema_version\":1,\"mode\":\"mock\",\"unknown_key\":true}\n";
    }
    {
        ServerConfig bad_config;
        MP_CHECK(test, !load_server_config_file(bad_path, bad_config, error));
        MP_CHECK(test, error.find("unknown configuration field") != std::string::npos);
    }
    {
        std::ofstream bad(bad_path);
        bad << "{\"schema_version\":1,\"mode\":\"stagenet\"}\n";
    }
    {
        ServerConfig bad_config;
        MP_CHECK(test, !load_server_config_file(bad_path, bad_config, error));
        MP_CHECK(test, error.find("mode") != std::string::npos);
    }
    std::filesystem::remove(bad_path);

    return test.finish();
}
