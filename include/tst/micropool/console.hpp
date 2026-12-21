// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Swap MicroPool contributors
#pragma once

#include "tst/micropool/server_config.hpp"
#include "tst/micropool/telemetry.hpp"

#include <cstddef>
#include <cstdint>
#include <iosfwd>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace tst::micropool::console {

// Mocha console options. The visual language follows TST Miner Mocha 2.x
// (Catppuccin Mocha palette, aligned semantic fields, rule headers, compact
// 40-60 column panels, 40/60/80/100+ width adaptation, ASCII/NO_COLOR and
// TERM=dumb fallbacks). This is an independent lightweight renderer.
struct Options {
    unsigned width = 80;
    bool color = true;
    bool unicode = true;
    // MP-009R2: compact is the default display mode, including the
    // single-row-per-block history table; detailed mode retains expanded
    // per-block information through the existing compact/detailed toggle.
    bool compact = true;
    int verbosity = 1; // 0 quiet, 1 normal, 2 verbose
    bool accepted_notifications = false;
    bool job_notifications = false;
};

struct RenderState {
    std::optional<double> rolling_graphrate;
    // Interactive monitor freshness observation. Absent in one-shot rendering,
    // where no update cadence has been observed yet.
    std::optional<std::uint64_t> snapshot_age_ms;
    bool snapshot_stale = false;
    // MP-009R2 block-history pagination. Page 0 is the ten most recent
    // retained blocks; the renderer clamps the page to the available range.
    std::size_t blocks_page = 0;
    std::size_t blocks_page_size = 10;
    std::size_t workers_page = 0;
    std::size_t workers_page_size = 8;
};

struct SetupWizardResult {
    bool saved = false;
    bool cancelled = false;
    ServerConfig config;
    std::string path;
    std::string error;
};

std::string render_banner(const PoolTelemetrySnapshot& snapshot,
                          const Options& options, bool identity_only = false);
std::string render_summary(const PoolTelemetrySnapshot& snapshot,
                           const Options& options,
                           const RenderState& state = {});
// Panel keys: H pool/performance, S shares/workers, B blocks, N network/daemon,
// P persistence/storage, ? help. Unknown keys return an explicit error panel.
std::string render_panel(char key, const PoolTelemetrySnapshot& snapshot,
                         const Options& options,
                         const RenderState& state = {});

// Scrolling event output shares the miner's timestamp and label columns.
enum class EventTone { normal, success, warning, error, info };
std::string render_event(std::string_view timestamp, std::string_view label,
                         std::string_view message, EventTone tone, const Options& options);

// Quiet-by-default event derivation between snapshots. Accepted-share and new
// job lines are emitted only when the matching notification toggle is on;
// rejected/stale shares, block transitions, daemon changes and persistence
// health changes are always visible.
class EventTracker {
public:
    std::vector<std::string> diff(const PoolTelemetrySnapshot& snapshot,
                                  const Options& options,
                                  const std::string& timestamp);
    void prime(const PoolTelemetrySnapshot& snapshot);
private:
    bool initialized_ = false;
    std::uint64_t accepted_shares_ = 0;
    std::uint64_t rejected_shares_ = 0;
    std::uint64_t stale_shares_ = 0;
    std::uint64_t duplicate_submissions_ = 0;
    std::uint64_t mismatched_submissions_ = 0;
    std::uint64_t jobs_issued_ = 0;
    std::string daemon_state_;
    std::string daemon_error_;
    bool persistence_healthy_ = true;
    bool persistence_enabled_ = false;
    std::string mining_pause_reason_;
    struct BlockEventState {
        std::uint64_t sequence;
        std::string state;
        std::uint64_t attempts;
    };
    std::vector<BlockEventState> block_states_;
};

// Wizard screens shared by the interactive setup flow and preview generator.
std::string render_setup_screen(std::string_view state, const ServerConfig& config,
                                const std::string& path, const Options& options);

// Interactive line-oriented first-run wizard. Never starts a server, listener,
// daemon connection or miner; only validates and atomically writes config.
SetupWizardResult run_setup_wizard(std::istream& input, std::ostream& output,
                                   const std::string& default_path,
                                   const ServerConfig& defaults,
                                   const Options& options);

// Display preferences persisted across monitor runs (schema v1 JSON). A
// missing file is not an error; malformed files report an error and leave
// the caller's defaults untouched. Saving is atomic and owner-only on POSIX.
bool load_console_preferences(const std::string& path, Options& options,
                              std::string& error);
bool save_console_preferences(const std::string& path, const Options& options,
                              std::string& error);
std::string default_preferences_path();

bool stdout_is_tty();
unsigned detect_terminal_width();
bool detect_color(std::string_view requested);
bool detect_unicode(std::string_view requested);
std::string ascii_fallback(std::string text);
std::string strip_ansi(std::string_view text);

} // namespace tst::micropool::console
