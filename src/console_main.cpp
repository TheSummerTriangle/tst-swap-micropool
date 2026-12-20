// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Swap MicroPool contributors
#include "tst/micropool/config_file.hpp"
#include "tst/micropool/console.hpp"
#include "tst/micropool/telemetry.hpp"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cerrno>
#include <ctime>
#include <iomanip>
#include <optional>
#include <thread>
#include <chrono>
#include <csignal>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <poll.h>
#include <termios.h>
#include <unistd.h>
#endif

namespace {

volatile std::sig_atomic_t stop_signal = 0;
std::atomic<bool> terminal_active{false};
#if defined(_WIN32)
HANDLE stop_event = nullptr;
#endif

void request_stop() {
    stop_signal = 1;
#if defined(_WIN32)
    if (stop_event != nullptr) (void)SetEvent(stop_event);
#endif
}

void handle_signal(int) { request_stop(); }

#if defined(_WIN32)
BOOL WINAPI handle_console_ctrl(DWORD type) {
    switch (type) {
    case CTRL_C_EVENT:
    case CTRL_BREAK_EVENT:
    case CTRL_CLOSE_EVENT:
    case CTRL_LOGOFF_EVENT:
    case CTRL_SHUTDOWN_EVENT:
        request_stop();
        // Give the owner loop a brief moment to restore the terminal before
        // Windows tears the process down for close/logoff/shutdown events.
        if (type != CTRL_C_EVENT && type != CTRL_BREAK_EVENT)
            (void)Sleep(150);
        return TRUE;
    default:
        return FALSE;
    }
}
#endif

class TerminalGuard {
public:
    TerminalGuard() = default;
    TerminalGuard(const TerminalGuard&) = delete;
    TerminalGuard& operator=(const TerminalGuard&) = delete;
    ~TerminalGuard() { restore(); }

    // Enables UTF-8 output and ANSI/VT processing for the Mocha display when
    // standard output is a native Windows console. Safe to call before the
    // interactive input mode is changed (for example for the setup wizard).
    bool prepare_display() {
#if defined(_WIN32)
        if (display_prepared_) return display_active_;
        display_prepared_ = true;
        HANDLE output = GetStdHandle(STD_OUTPUT_HANDLE);
        DWORD mode = 0;
        if (output == nullptr || output == INVALID_HANDLE_VALUE ||
            !GetConsoleMode(output, &mode))
            return false;
        output_handle_ = output;
        original_output_mode_ = mode;
        output_mode_saved_ = true;
        DWORD enhanced = mode | ENABLE_PROCESSED_OUTPUT |
                         ENABLE_VIRTUAL_TERMINAL_PROCESSING;
        (void)SetConsoleMode(output, enhanced);
        original_output_cp_ = GetConsoleOutputCP();
        if (original_output_cp_ != CP_UTF8) {
            if (SetConsoleOutputCP(CP_UTF8)) output_cp_changed_ = true;
        }
        display_active_ = true;
        return true;
#else
        return true;
#endif
    }

    bool enable() {
#if defined(_WIN32)
        if (!prepare_display()) return false;
        HANDLE input = GetStdHandle(STD_INPUT_HANDLE);
        DWORD mode = 0;
        if (input == nullptr || input == INVALID_HANDLE_VALUE ||
            !GetConsoleMode(input, &mode))
            return false;
        input_handle_ = input;
        original_input_mode_ = mode;
        DWORD raw = mode;
        raw &= ~(ENABLE_ECHO_INPUT | ENABLE_LINE_INPUT | ENABLE_MOUSE_INPUT |
                 ENABLE_WINDOW_INPUT);
        raw |= ENABLE_PROCESSED_INPUT;
        if (!SetConsoleMode(input, raw)) return false;
        input_active_ = true;
        active_ = true;
        terminal_active.store(true, std::memory_order_relaxed);
        return true;
#else
        if (!isatty(STDIN_FILENO)) return false;
        if (::tcgetattr(STDIN_FILENO, &original_) != 0) return false;
        termios raw = original_;
        raw.c_lflag &= static_cast<tcflag_t>(~(ICANON | ECHO));
        raw.c_cc[VMIN] = 0;
        raw.c_cc[VTIME] = 0;
        if (::tcsetattr(STDIN_FILENO, TCSANOW, &raw) != 0) return false;
        active_ = static_cast<bool>(::isatty(STDIN_FILENO));
        terminal_active.store(active_, std::memory_order_relaxed);
        return active_;
#endif
    }

    void restore() {
#if defined(_WIN32)
        if (input_active_) {
            (void)SetConsoleMode(input_handle_, original_input_mode_);
            input_active_ = false;
        }
        if (output_mode_saved_) {
            (void)SetConsoleMode(output_handle_, original_output_mode_);
            output_mode_saved_ = false;
        }
        if (output_cp_changed_) {
            (void)SetConsoleOutputCP(original_output_cp_);
            output_cp_changed_ = false;
        }
        if (active_) {
            active_ = false;
            terminal_active.store(false, std::memory_order_relaxed);
        }
        display_prepared_ = false;
        display_active_ = false;
#else
        if (active_) {
            (void)::tcsetattr(STDIN_FILENO, TCSANOW, &original_);
            active_ = false;
            terminal_active.store(false, std::memory_order_relaxed);
        }
#endif
    }

private:
    bool active_ = false;
#if defined(_WIN32)
    HANDLE input_handle_ = nullptr;
    HANDLE output_handle_ = nullptr;
    DWORD original_input_mode_ = 0;
    DWORD original_output_mode_ = 0;
    UINT original_output_cp_ = 0;
    bool input_active_ = false;
    bool display_prepared_ = false;
    bool display_active_ = false;
    bool output_mode_saved_ = false;
    bool output_cp_changed_ = false;
#else
    termios original_{};
#endif
};

int wait_for_console_keys(unsigned timeout_ms, std::string& keys) {
    keys.clear();
#if defined(_WIN32)
    HANDLE input = GetStdHandle(STD_INPUT_HANDLE);
    if (input == nullptr || input == INVALID_HANDLE_VALUE)
        return -1;
    HANDLE handles[2] = {input, stop_event};
    const DWORD count = stop_event != nullptr ? 2u : 1u;
    const DWORD waited =
        WaitForMultipleObjects(count, handles, FALSE, timeout_ms);
    if (stop_event != nullptr && waited == WAIT_OBJECT_0 + 1) return -1;
    if (waited == WAIT_TIMEOUT) return 0;
    if (waited != WAIT_OBJECT_0) return -1;
    for (;;) {
        DWORD available = 0;
        if (!GetNumberOfConsoleInputEvents(input, &available) || available == 0)
            break;
        INPUT_RECORD records[32];
        DWORD read = 0;
        if (!ReadConsoleInputW(input, records, 32, &read) || read == 0) break;
        for (DWORD i = 0; i < read; ++i) {
            if (records[i].EventType != KEY_EVENT) continue;
            const KEY_EVENT_RECORD& key = records[i].Event.KeyEvent;
            if (!key.bKeyDown) continue;
            const wchar_t rune = key.uChar.UnicodeChar;
            if (rune == VK_ESCAPE) { keys.push_back(0x1b); continue; }
            if (rune == 0) {
                if (key.wVirtualKeyCode == VK_ESCAPE) keys.push_back(0x1b);
                continue;
            }
            if (rune <= 0x7f) {
                const unsigned repeats =
                    key.wRepeatCount > 0 ? key.wRepeatCount : 1u;
                for (unsigned r = 0; r < repeats && keys.size() < 64; ++r)
                    keys.push_back(static_cast<char>(rune));
            }
        }
        if (!keys.empty()) break;
    }
    return static_cast<int>(keys.size());
#else
    pollfd entry{};
    entry.fd = STDIN_FILENO;
    entry.events = POLLIN;
    const int ready = ::poll(&entry, 1, static_cast<int>(timeout_ms));
    if (ready <= 0) return ready;
    if ((entry.revents & POLLIN) == 0) return 0;
    char data[32];
    const ssize_t count = ::read(STDIN_FILENO, data, sizeof(data));
    if (count <= 0) return 0;
    keys.assign(data, static_cast<std::size_t>(count));
    return static_cast<int>(count);
#endif
}

struct Args {
    bool help = false;
    bool version = false;
    bool setup = false;
    bool once = false;
    bool json = false;
    bool compact = true;
    bool quiet = false;
    bool verbose = false;
    bool accepted_notifications = false;
    bool job_notifications = false;
    bool compact_set = false;
    bool verbosity_set = false;
    bool accepted_set = false;
    bool job_set = false;
    bool no_preferences = false;
    std::string snapshot;
    std::string panel;
    std::string output = "auto";
    std::string color = "auto";
    std::string ascii = "auto";
    std::string unicode = "auto";
    std::string config_path = "micropool-config.json";
    std::string preferences_path;
    std::string setup_preview;
    unsigned width = 0;
    std::uint64_t interval_ms = 500;
};

void print_help() {
    std::cout
        << "TST Swap MicroPool Mocha terminal console (MP-009R2)\n"
        << "Usage:\n"
        << "  mp-micropool-console --snapshot PATH [options]\n"
        << "      --once                 render one summary and exit\n"
        << "      --panel KEY            render panel H/S/B/N/P/? and exit\n"
        << "      --output auto|human|json (auto uses JSON when redirected)\n"
        << "      --color auto|always|never   (NO_COLOR and TERM=dumb honored)\n"
        << "      --ascii auto|always|never   (always = ASCII-only fallback)\n"
        << "      --unicode auto|always|never (Unicode box/glyph mode)\n"
        << "      --width N              panel width (20..200; default terminal)\n"
        << "      --interval-ms N        snapshot poll interval (default 500)\n"
        << "      --compact --detailed --quiet --verbose\n"
        << "      --accepted-notifications --job-notifications\n"
        << "      --preferences PATH     display preference file (default XDG config)\n"
        << "      --no-preferences       do not load or save display preferences\n"
        << "  mp-micropool-console setup [--config PATH]\n"
        << "      Interactive first-run configuration wizard (never starts a server)\n"
        << "  mp-micropool-console --version\n"
        << "Monitor keys: H S B N P ? [ ] A J V C Q. Quitting the monitor never stops "
           "the pool.\n"
        << "The pool runs headless with `mp-micropool-server --config PATH` or CLI flags; "
           "add `--telemetry-snapshot PATH` to publish local read-only snapshots.\n";
}

bool read_snapshot_file(const std::string& path, std::string& text, std::string& error) {
    if (path.empty()) {
        error = "snapshot path is required";
        return false;
    }
    std::ifstream input(path, std::ios::binary);
    if (!input) {
        error = "snapshot file is not readable: " + path;
        return false;
    }
    std::ostringstream out;
    out << input.rdbuf();
    text = out.str();
    if (text.size() > 4 * 1024 * 1024) {
        error = "snapshot file exceeds 4 MiB bound";
        return false;
    }
    return true;
}

bool parse_args(int argc, char** argv, Args& args, std::string& error) {
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg = argv[i];
        auto need = [&](std::string_view& value) -> bool {
            if (i + 1 >= argc) {
                error = "missing value for " + std::string(arg);
                return false;
            }
            value = argv[++i];
            return true;
        };
        if (arg == "setup" || arg == "--setup") {
            args.setup = true;
            continue;
        }
        if (arg == "--help" || arg == "-h") { args.help = true; continue; }
        if (arg == "--version" || arg == "-V") { args.version = true; continue; }
        if (arg == "--once") { args.once = true; continue; }
        if (arg == "--json") { args.json = true; continue; }
        if (arg == "--compact") { args.compact = true; args.compact_set = true; continue; }
        if (arg == "--detailed") { args.compact = false; args.compact_set = true; continue; }
        if (arg == "--quiet") { args.quiet = true; args.verbosity_set = true; continue; }
        if (arg == "--verbose") { args.verbose = true; args.verbosity_set = true; continue; }
        if (arg == "--accepted-notifications") {
            args.accepted_notifications = true;
            args.accepted_set = true;
            continue;
        }
        if (arg == "--job-notifications") {
            args.job_notifications = true;
            args.job_set = true;
            continue;
        }
        if (arg == "--no-preferences") { args.no_preferences = true; continue; }
        if (arg == "--preferences") {
            std::string_view value;
            if (!need(value)) return false;
            args.preferences_path = std::string(value);
            continue;
        }
        if (arg == "--no-color") { args.color = "never"; continue; }
        if (arg == "--color") {
            std::string_view value;
            if (!need(value)) return false;
            args.color = std::string(value);
            continue;
        }
        if (arg == "--ascii") {
            std::string_view value;
            if (!need(value)) return false;
            args.ascii = std::string(value);
            continue;
        }
        if (arg == "--unicode") {
            std::string_view value;
            if (!need(value)) return false;
            args.unicode = std::string(value);
            continue;
        }
        if (arg == "--no-unicode") { args.ascii = "always"; continue; }
        if (arg == "--snapshot") {
            std::string_view value;
            if (!need(value)) return false;
            args.snapshot = std::string(value);
            continue;
        }
        if (arg == "--panel") {
            std::string_view value;
            if (!need(value)) return false;
            args.panel = std::string(value);
            continue;
        }
        if (arg == "--output") {
            std::string_view value;
            if (!need(value)) return false;
            args.output = std::string(value);
            continue;
        }
        if (arg == "--config") {
            std::string_view value;
            if (!need(value)) return false;
            args.config_path = std::string(value);
            continue;
        }
        if (arg == "--setup-preview") {
            std::string_view value;
            if (!need(value)) return false;
            args.setup_preview = std::string(value);
            continue;
        }
        if (arg == "--width") {
            std::string_view value;
            if (!need(value)) return false;
            char* end = nullptr;
            const long parsed = std::strtol(std::string(value).c_str(), &end, 10);
            if (!end || *end != '\0' || parsed < 20 || parsed > 200) {
                error = "--width must be between 20 and 200";
                return false;
            }
            args.width = static_cast<unsigned>(parsed);
            continue;
        }
        if (arg == "--interval-ms") {
            std::string_view value;
            if (!need(value)) return false;
            char* end = nullptr;
            const long long parsed = std::strtoll(std::string(value).c_str(), &end, 10);
            if (!end || *end != '\0' || parsed < 100 || parsed > 60000) {
                error = "--interval-ms must be between 100 and 60000";
                return false;
            }
            args.interval_ms = static_cast<std::uint64_t>(parsed);
            continue;
        }
        error = "unknown option: " + std::string(arg);
        return false;
    }
    return true;
}

std::uint64_t wall_now_ms() {
    const auto now = std::chrono::system_clock::now().time_since_epoch();
    return static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(now).count());
}

std::string timestamp_now_ms(std::uint64_t unix_ms) {
    const std::time_t seconds = static_cast<std::time_t>(unix_ms / 1000);
    std::tm local{};
#if defined(_WIN32)
    localtime_s(&local, &seconds);
#else
    localtime_r(&seconds, &local);
#endif
    std::ostringstream out;
    out << std::put_time(&local, "%H:%M:%S");
    return out.str();
}

} // namespace

int main(int argc, char** argv) {
    using namespace tst::micropool;
    using namespace tst::micropool::console;

    Args args;
    std::string error;
    if (!parse_args(argc, argv, args, error)) {
        std::cerr << "config error: " << error << '\n';
        return 2;
    }
    if (args.help) { print_help(); return 0; }
    if (args.version) { std::cout << "tst-swap-micropool 0.1.0 (Early Access)\n"; return 0; }

    TerminalGuard terminal;
    (void)terminal.prepare_display();

    Options options;
    options.width = args.width ? args.width : detect_terminal_width();
    options.color = detect_color(args.color);
    std::string unicode_request = args.unicode;
    if (args.ascii == "always") unicode_request = "never";
    else if (args.ascii == "never") unicode_request = "always";
    else if (args.ascii == "auto" && args.unicode == "auto") unicode_request = "auto";
    options.unicode = detect_unicode(unicode_request);
    options.compact = args.compact;
    options.verbosity = args.quiet ? 0 : (args.verbose ? 2 : 1);
    options.accepted_notifications = args.accepted_notifications;
    options.job_notifications = args.job_notifications;

    const std::string preferences_path =
        args.preferences_path.empty() ? default_preferences_path() : args.preferences_path;
    const bool preferences_enabled = !args.no_preferences;
    if (preferences_enabled) {
        std::string preferences_error;
        if (!load_console_preferences(preferences_path, options, preferences_error))
            std::cerr << "preferences warning: " << preferences_error << '\n';
    }
    if (args.compact_set) options.compact = args.compact;
    if (args.verbosity_set)
        options.verbosity = args.quiet ? 0 : (args.verbose ? 2 : 1);
    if (args.accepted_set) options.accepted_notifications = args.accepted_notifications;
    if (args.job_set) options.job_notifications = args.job_notifications;

    auto save_preferences = [&]() {
        if (!preferences_enabled) return;
        std::string preferences_error;
        if (!save_console_preferences(preferences_path, options, preferences_error))
            std::cout << "CONSOLE   Preferences save failed: " << preferences_error << '\n';
    };

    if (args.setup || args.setup_preview == "wizard") {
        ServerConfig defaults;
        defaults.mock_mode = true;
        const auto result =
            run_setup_wizard(std::cin, std::cout, args.config_path, defaults, options);
        if (!result.error.empty()) {
            std::cerr << "config error: " << result.error << '\n';
            return 1;
        }
        return result.saved || result.cancelled ? 0 : 1;
    }
    if (!args.setup_preview.empty()) {
        ServerConfig config;
        config.mock_mode = true;
        if (!args.config_path.empty()) {
            std::string load_error;
            if (!load_server_config_file(args.config_path, config, load_error)) {
                std::cerr << "config error: " << load_error << '\n';
                return 2;
            }
        }
        std::cout << render_setup_screen(args.setup_preview, config, args.config_path, options);
        return 0;
    }

    auto load_snapshot = [&](PoolTelemetrySnapshot& snapshot, std::string& load_error) {
        std::string text;
        if (!read_snapshot_file(args.snapshot, text, load_error)) return false;
        return parse_pool_telemetry_json(text, snapshot, load_error);
    };

    const bool json_output = args.json || args.output == "json" ||
        (args.output == "auto" && !stdout_is_tty() && args.panel.empty() && !args.once);
    if (json_output) {
        PoolTelemetrySnapshot snapshot;
        if (!load_snapshot(snapshot, error)) {
            std::cerr << "snapshot error: " << error << '\n';
            return 2;
        }
        std::cout << format_pool_telemetry_json(snapshot) << '\n';
        return 0;
    }
    if (!args.panel.empty() || args.once || !stdout_is_tty()) {
        PoolTelemetrySnapshot snapshot;
        if (!load_snapshot(snapshot, error)) {
            std::cerr << "snapshot error: " << error << '\n';
            return 2;
        }
        if (!args.panel.empty()) {
            std::cout << render_panel(args.panel.front(), snapshot, options);
        } else {
            std::cout << render_banner(snapshot, options) << render_summary(snapshot, options);
        }
        return 0;
    }

#if defined(_WIN32)
    stop_event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    SetConsoleCtrlHandler(handle_console_ctrl, TRUE);
#endif
    std::signal(SIGINT, handle_signal);
    std::signal(SIGTERM, handle_signal);
    const bool interactive = terminal.enable();
    EventTracker tracker;
    bool have_snapshot = false;
    std::string last_warning;
    double last_work = 0.0;
    std::uint64_t last_generated = 0;
    std::optional<double> rolling;
    bool stale_reported = false;
    std::size_t blocks_page = 0;
    constexpr std::size_t block_page_size = 10;
    auto last_summary = std::chrono::steady_clock::now();
    auto make_render_state = [&](const PoolTelemetrySnapshot& s) {
        RenderState state;
        state.rolling_graphrate = rolling;
        state.blocks_page = blocks_page;
        state.blocks_page_size = block_page_size;
        const std::uint64_t now_ms = wall_now_ms();
        const std::uint64_t age_ms =
            now_ms > s.generated_unix_ms ? now_ms - s.generated_unix_ms : 0;
        state.snapshot_age_ms = age_ms;
        const std::uint64_t limit_ms =
            s.snapshot_interval_ms > 0
                ? std::max<std::uint64_t>(s.snapshot_interval_ms * 3, 2000)
                : 5000;
        state.snapshot_stale = age_ms > limit_ms;
        return state;
    };

    while (stop_signal == 0) {
        PoolTelemetrySnapshot snapshot;
        std::string load_error;
        if (load_snapshot(snapshot, load_error)) {
            last_warning.clear();
            const std::string stamp = timestamp_now_ms(snapshot.generated_unix_ms);
            if (!have_snapshot) {
                have_snapshot = true;
                std::cout << render_banner(snapshot, options);
                tracker.prime(snapshot);
                const RenderState state = make_render_state(snapshot);
                std::cout << render_summary(snapshot, options, state);
                last_work = snapshot.pool.accepted_work_total;
                last_generated = snapshot.generated_unix_ms;
                last_summary = std::chrono::steady_clock::now();
            } else {
                if (snapshot.generated_unix_ms > last_generated) {
                    const double dt =
                        static_cast<double>(snapshot.generated_unix_ms - last_generated) / 1000.0;
                    const double dw = snapshot.pool.accepted_work_total - last_work;
                    if (dt > 0.0 && dw >= 0.0) rolling = dw / dt;
                }
                last_work = snapshot.pool.accepted_work_total;
                last_generated = snapshot.generated_unix_ms;
                for (const auto& line : tracker.diff(snapshot, options, stamp)) {
                    std::cout << line << '\n';
                }
                const auto now_steady = std::chrono::steady_clock::now();
                if (now_steady - last_summary >= std::chrono::seconds(60)) {
                    std::cout << render_summary(snapshot, options,
                                                make_render_state(snapshot));
                    last_summary = now_steady;
                }
            }
            {
                const RenderState state = make_render_state(snapshot);
                if (state.snapshot_stale) {
                    if (!stale_reported) {
                        stale_reported = true;
                        std::cout << stamp << "  WATCH     Telemetry snapshot is stale (age "
                                  << (*state.snapshot_age_ms / 1000) << " s); pool writer "
                                  << "may have stopped updating\n";
                    }
                } else {
                    stale_reported = false;
                }
            }
            if (!snapshot.process_active) {
                std::cout << stamp << "  POOL      stopped (final snapshot); monitor exiting\n";
                break;
            }
        } else if (load_error != last_warning) {
            last_warning = load_error;
            std::cout << timestamp_now_ms(
                             static_cast<std::uint64_t>(
                                 std::chrono::duration_cast<std::chrono::milliseconds>(
                                     std::chrono::system_clock::now().time_since_epoch())
                                     .count()))
                      << "  WATCH     " << load_error << '\n';
        }

        if (interactive) {
            std::string keys;
            const int ready = wait_for_console_keys(
                static_cast<unsigned>(args.interval_ms), keys);
            if (ready > 0) {
                for (std::size_t i = 0; i < keys.size(); ++i) {
                    const char key = keys[i];
                    if (key == 0x1b) break;
                    const char upper = static_cast<char>(
                        std::toupper(static_cast<unsigned char>(key)));
                    if (upper == 'Q') {
                        std::cout << "CONSOLE   Monitor closed; pool continues\n";
                        std::cout.flush();
                        terminal.restore();
                        return 0;
                    }
                    if (upper == 'H' || upper == 'S' || upper == 'B' ||
                        upper == 'N' || upper == 'P' || upper == '?') {
                        if (!have_snapshot) continue;
                        PoolTelemetrySnapshot panel_snapshot;
                        std::string panel_error;
                        if (!load_snapshot(panel_snapshot, panel_error)) continue;
                        if (upper == 'B') {
                            const std::size_t count = panel_snapshot.blocks.candidates.size();
                            const std::size_t pages =
                                count == 0 ? 1 : (count + block_page_size - 1) / block_page_size;
                            if (blocks_page >= pages) blocks_page = pages - 1;
                        }
                        const RenderState state = make_render_state(panel_snapshot);
                        std::cout << render_panel(upper, panel_snapshot, options, state);
                        std::cout.flush();
                        continue;
                    }
                    if (upper == '[' || upper == ']') {
                        if (!have_snapshot) continue;
                        PoolTelemetrySnapshot panel_snapshot;
                        std::string panel_error;
                        if (!load_snapshot(panel_snapshot, panel_error)) continue;
                        const std::size_t count = panel_snapshot.blocks.candidates.size();
                        const std::size_t pages =
                            count == 0 ? 1 : (count + block_page_size - 1) / block_page_size;
                        if (upper == ']' && blocks_page + 1 < pages) ++blocks_page;
                        if (upper == '[' && blocks_page > 0) --blocks_page;
                        std::cout << "CONSOLE   Block history page " << (blocks_page + 1)
                                  << " / " << pages << '\n';
                        const RenderState state = make_render_state(panel_snapshot);
                        std::cout << render_panel('B', panel_snapshot, options, state);
                        std::cout.flush();
                        continue;
                    }
                    if (upper == 'A') {
                        options.accepted_notifications = !options.accepted_notifications;
                        std::cout << "CONSOLE   Accepted-share notifications "
                                  << (options.accepted_notifications ? "On" : "Off") << '\n';
                        std::cout.flush();
                        save_preferences();
                        continue;
                    }
                    if (upper == 'J') {
                        options.job_notifications = !options.job_notifications;
                        std::cout << "CONSOLE   Job notifications "
                                  << (options.job_notifications ? "On" : "Off") << '\n';
                        std::cout.flush();
                        save_preferences();
                        continue;
                    }
                    if (upper == 'V') {
                        options.verbosity = (options.verbosity + 1) % 3;
                        std::cout << "CONSOLE   Verbosity "
                                  << (options.verbosity == 0 ? "quiet" :
                                      options.verbosity == 1 ? "normal" : "verbose")
                                  << '\n';
                        std::cout.flush();
                        save_preferences();
                        continue;
                    }
                    if (upper == 'C') {
                        options.compact = !options.compact;
                        std::cout << "CONSOLE   Display "
                                  << (options.compact ? "compact" : "detailed") << '\n';
                        std::cout.flush();
                        save_preferences();
                        continue;
                    }
                }
            }
        } else {
            std::this_thread::sleep_for(std::chrono::milliseconds(args.interval_ms));
        }
        if (!interactive && args.once) break;
    }
    terminal.restore();
#if defined(_WIN32)
    SetConsoleCtrlHandler(handle_console_ctrl, FALSE);
    if (stop_event != nullptr) {
        CloseHandle(stop_event);
        stop_event = nullptr;
    }
#endif
    if (stop_signal != 0) {
        std::cout << "CONSOLE   Monitor interrupted; pool continues\n";
        return 130;
    }
    return 0;
}
