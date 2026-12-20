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
    for (const char raw : line) {
        const auto c = static_cast<unsigned char>(raw);
        if ((c & 0xc0) != 0x80 && c != '\r') ++width;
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
    MP_CHECK(test, parse_pool_telemetry_json(format_pool_telemetry_json(snapshot),
                                             roundtrip, error));
    MP_EQ_STRING(test, roundtrip.mode, snapshot.mode);
    MP_EQ(test, roundtrip.workers.size(), snapshot.workers.size());
    MP_EQ(test, roundtrip.pool.accepted_shares, snapshot.pool.accepted_shares);
    MP_EQ_STRING(test, roundtrip.blocks.candidates[0].block_hash,
                 snapshot.blocks.candidates[0].block_hash);
    MP_CHECK(test, roundtrip.daemon.present && roundtrip.daemon.synchronized);
    MP_EQ(test, roundtrip.network.difficulty, snapshot.network.difficulty);

    const auto banner = render_banner(snapshot, ascii_options(80));
    MP_CHECK(test, banner.find("TST Swap MicroPool") != std::string::npos);
    MP_CHECK(test, banner.find("MOCK") != std::string::npos);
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
    MP_CHECK(test, strip_ansi(color_output).find("Graph rate") != std::string::npos);

    for (const unsigned width : {40u, 60u, 80u, 100u}) {
        for (const char key : {'H', 'S', 'B', 'N', 'P', '?'}) {
            const auto panel = render_panel(key, snapshot, ascii_options(width));
            MP_CHECK(test, !panel.empty());
            MP_CHECK(test, panel.find('\033') == std::string::npos);
            MP_CHECK(test, !has_high_byte(panel));
            MP_CHECK(test, !contains_line_wider_than(panel, width));
        }
        const auto summary = render_summary(snapshot, ascii_options(width));
        MP_CHECK(test, summary.find('\033') == std::string::npos);
        MP_CHECK(test, !has_high_byte(summary));
        MP_CHECK(test, !contains_line_wider_than(summary, width));
    }

    const auto overview = strip_ansi(render_panel('H', snapshot, ascii_options(60)));
    MP_CHECK(test, overview.find("Graph rate") != std::string::npos);
    MP_CHECK(test, overview.find("pool-verified") != std::string::npos);
    MP_CHECK(test, overview.find("Miner-reported") != std::string::npos);
    MP_CHECK(test, overview.find("MOCK") != std::string::npos);
    MP_CHECK(test, overview.find("CPU (server)") != std::string::npos);
    MP_CHECK(test, overview.find("2.4%") != std::string::npos);
    MP_CHECK(test, overview.find("Memory (server)") != std::string::npos);
    MP_CHECK(test, overview.find("23.0 MiB") != std::string::npos);
    MP_CHECK(test, overview.find("Worker capacity") != std::string::npos);
    MP_CHECK(test, overview.find("2 / 32 sessions") != std::string::npos);
    MP_CHECK(test, overview.find("Telemetry") != std::string::npos);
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
    MP_CHECK(test, fresh_overview.find("fresh - 500 ms old") != std::string::npos);

    // Label-column alignment in the Home/overview panel: all rows in a
    // section share one value column, including wrapped continuation rows.
    {
        const auto home = strip_ansi(render_panel('H', snapshot, ascii_options(100)));
        auto value_column = [&](const std::string& label, const std::string& value) {
            std::size_t start = 0;
            while (start <= home.size()) {
                const auto end = home.find('\n', start);
                const auto line = home.substr(
                    start, end == std::string::npos ? std::string::npos : end - start);
                if (line.find(label) != std::string::npos &&
                    line.find(value) != std::string::npos)
                    return line.find(value);
                if (end == std::string::npos) break;
                start = end + 1;
            }
            return std::string::npos;
        };
        const auto status_col = value_column("Status", "Running");
        MP_CHECK(test, status_col != std::string::npos);
        MP_CHECK(test, value_column("CPU (server)", "2.4%") == status_col);
        MP_CHECK(test, value_column("Memory (server)", "23.0 MiB") == status_col);
        MP_CHECK(test, value_column("Worker capacity", "2 / 32 sessions") == status_col);
        // Find the wrapped continuation of Worker capacity and verify it is
        // indented to the same value column.
        std::size_t start = 0;
        bool saw_worker = false;
        while (start <= home.size()) {
            const auto end = home.find('\n', start);
            const auto line = home.substr(
                start, end == std::string::npos ? std::string::npos : end - start);
            if (line.find("Worker capacity") != std::string::npos) saw_worker = true;
            else if (saw_worker && line.find("connections") != std::string::npos) {
                const auto first = line.find_first_not_of(' ');
                MP_CHECK(test, first == status_col);
                saw_worker = false;
                break;
            }
            if (end == std::string::npos) break;
            start = end + 1;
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
        MP_CHECK(test, mainnet_overview.find("self-hosted mainnet solo pool") !=
                           std::string::npos);
        const auto mainnet_blocks =
            strip_ansi(render_panel('B', mainnet, ascii_options(80)));
        MP_CHECK(test, mainnet_blocks.find("MAINNET lifecycle") != std::string::npos);
        MP_CHECK(test, mainnet_blocks.find("MOCK") == std::string::npos);
    }

    const auto shares = strip_ansi(render_panel('S', snapshot, ascii_options(60)));
    MP_CHECK(test, shares.find("Connected miners") != std::string::npos);
    MP_CHECK(test, shares.find("cpu-ref-a.1") != std::string::npos);
    MP_CHECK(test, shares.find("cpu-ref-b.1") != std::string::npos);
    MP_CHECK(test, shares.find("Acceptance") != std::string::npos);
    MP_CHECK(test, shares.find("Server p95") != std::string::npos);
    MP_CHECK(test, shares.find("980.0 us") != std::string::npos);
    MP_CHECK(test, shares.find("Network RTT") != std::string::npos);
    MP_CHECK(test, shares.find("N/A") != std::string::npos);
    MP_CHECK(test, shares.find("last activity 1.2 s ago") != std::string::npos);
    MP_CHECK(test, shares.find("pool-verified") != std::string::npos);

    // MP-009R2: default compact block history is a single-row-per-block table
    // with live/archived confirmation labels; detailed mode retains expanded info.
    const auto blocks = strip_ansi(render_panel('B', snapshot, ascii_options(60)));
    MP_CHECK(test, blocks.find("MOCK") != std::string::npos);
    MP_CHECK(test, blocks.find("confirmed") != std::string::npos);
    MP_CHECK(test, blocks.find("Accepted") != std::string::npos);
    MP_CHECK(test, blocks.find("daemon-accepted") != std::string::npos);
    MP_CHECK(test, blocks.find("lifetime / 1 live") != std::string::npos);
    MP_CHECK(test, blocks.find("Block history") != std::string::npos);
    MP_CHECK(test, blocks.find("1 / 1 - showing") != std::string::npos);
    MP_CHECK(test, blocks.find("Height") != std::string::npos);
    MP_CHECK(test, blocks.find("State") != std::string::npos);
    MP_CHECK(test, blocks.find("Conf L/A") != std::string::npos);
    MP_CHECK(test, blocks.find("Hash") != std::string::npos);
    MP_CHECK(test, blocks.find("Time (UTC)") != std::string::npos);
    MP_CHECK(test, blocks.find("fc5cc39955a0") != std::string::npos);
    MP_CHECK(test, blocks.find("L1") != std::string::npos);
    MP_CHECK(test, blocks.find("A0") != std::string::npos);
    MP_CHECK(test, blocks.find("Legend") != std::string::npos);
    MP_CHECK(test, blocks.find("L live, A archived") != std::string::npos);
    MP_CHECK(test, blocks.find("orphaned") != std::string::npos);
    MP_CHECK(test, blocks.find("Unknown") != std::string::npos);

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
    MP_CHECK(test, page1.find("1 / 2 - showing") != std::string::npos);
    MP_CHECK(test, page1.find("showing 1-10 of 12") != std::string::npos);
    MP_CHECK(test, page1.find("1012") != std::string::npos);
    MP_CHECK(test, page1.find("1003") != std::string::npos);
    MP_CHECK(test, page1.find("1002") == std::string::npos);
    MP_CHECK(test, page1.find("1001") == std::string::npos);
    MP_CHECK(test, page1.find("Paging") != std::string::npos);
    MP_CHECK(test, page1.find("[ previous  ] next") != std::string::npos);
    RenderState page2_state;
    page2_state.blocks_page = 1;
    const auto page2 = strip_ansi(render_panel('B', many, ascii_options(60), page2_state));
    MP_CHECK(test, page2.find("2 / 2 - showing") != std::string::npos);
    MP_CHECK(test, page2.find("showing 11-12 of 12") != std::string::npos);
    MP_CHECK(test, page2.find("1002") != std::string::npos);
    MP_CHECK(test, page2.find("1001") != std::string::npos);
    MP_CHECK(test, page2.find("A3") != std::string::npos);
    MP_CHECK(test, page2.find("1012") == std::string::npos);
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
        }
    }

    const auto network = strip_ansi(render_panel('N', snapshot, ascii_options(80)));
    MP_CHECK(test, network.find("ready") != std::string::npos);
    MP_CHECK(test, network.find("Synchronized") != std::string::npos);
    MP_CHECK(test, network.find("1000000000") != std::string::npos);
    MP_CHECK(test, network.find("Height") != std::string::npos);
    MP_CHECK(test, network.find("Est. net rate") != std::string::npos);
    MP_CHECK(test, network.find("66.7 M g/s") != std::string::npos);
    MP_CHECK(test, network.find("Time to block") != std::string::npos);
    MP_CHECK(test, network.find("24.7 years") != std::string::npos);
    MP_CHECK(test, network.find("Rate basis") != std::string::npos);
    PoolTelemetrySnapshot no_difficulty = snapshot;
    no_difficulty.network.difficulty.clear();
    const auto network_missing = strip_ansi(
        render_panel('N', no_difficulty, ascii_options(80)));
    MP_CHECK(test, network_missing.find("N/A (difficulty unavailable)") !=
                     std::string::npos);
    PoolTelemetrySnapshot no_pool_rate = snapshot;
    no_pool_rate.estimated_graphrate_average = 0.0;
    const auto network_no_rate = strip_ansi(
        render_panel('N', no_pool_rate, ascii_options(80)));
    MP_CHECK(test, network_no_rate.find("N/A (pool graph rate unavailable)") !=
                     std::string::npos);
    PoolTelemetrySnapshot bad_difficulty = snapshot;
    bad_difficulty.network.difficulty = "not-a-number";
    const auto network_bad = strip_ansi(
        render_panel('N', bad_difficulty, ascii_options(80)));
    MP_CHECK(test, network_bad.find("N/A (difficulty unavailable)") !=
                     std::string::npos);

    const auto storage = strip_ansi(render_panel('P', snapshot, ascii_options(80)));
    MP_CHECK(test, storage.find("healthy") != std::string::npos);
    MP_CHECK(test, storage.find("v5") != std::string::npos);
    MP_CHECK(test, storage.find("Schema") != std::string::npos);
    MP_CHECK(test, storage.find("Database size") != std::string::npos);
    MP_CHECK(test, storage.find("96.0 KiB") != std::string::npos);
    MP_CHECK(test, storage.find("WAL size") != std::string::npos);
    MP_CHECK(test, storage.find("4.0 KiB") != std::string::npos);
    MP_CHECK(test, storage.find("Recovery status") != std::string::npos);
    MP_CHECK(test, storage.find("Integrity") != std::string::npos);

    const auto help = strip_ansi(render_panel('?', snapshot, ascii_options(80)));
    for (const char key : {'H', 'S', 'B', 'N', 'P', 'A', 'J', 'V', 'C', 'Q', '?'})
        MP_CHECK(test, help.find(std::string(1, key)) != std::string::npos);
    MP_CHECK(test, help.find("pool keeps running") != std::string::npos);
    MP_CHECK(test, help.find("Block history previous / next page") != std::string::npos);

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
