// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Swap MicroPool contributors
// Catppuccin Mocha rendering conventions follow the published TST Miner
// Mocha 2.x console contract (docs/MOCHA-2.2.md, docs/MOCHA-2.3.md); this is
// an independent implementation for MicroPool with no shared runtime.
#include "tst/micropool/console.hpp"

#include "tst/micropool/config_file.hpp"
#include "tst/micropool/chain_rules.hpp"
#include "yyjson.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <ios>
#include <istream>
#include <ostream>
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
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace tst::micropool::console {
namespace {

using namespace std::string_view_literals;

// Catppuccin Mocha palette.
constexpr std::string_view c_rosewater = "245;224;220";
constexpr std::string_view c_pink = "245;194;231";
constexpr std::string_view c_mauve = "203;166;247";
constexpr std::string_view c_red = "243;139;168";
constexpr std::string_view c_peach = "250;179;135";
constexpr std::string_view c_yellow = "249;226;175";
constexpr std::string_view c_green = "166;227;161";
constexpr std::string_view c_teal = "148;226;213";
constexpr std::string_view c_sky = "137;220;235";
constexpr std::string_view c_sapphire = "116;199;236";
constexpr std::string_view c_blue = "137;180;250";
constexpr std::string_view c_lavender = "180;190;254";
constexpr std::string_view c_text = "205;214;244";
constexpr std::string_view c_subtext = "166;173;200";
constexpr std::string_view c_overlay = "147;153;178";
constexpr std::string_view c_surface = "69;71;90";

struct Span {
    std::string text;
    std::string_view rgb;
};
using Line = std::vector<Span>;
using Block = std::vector<Line>;

std::string clean(std::string_view input, bool unicode, std::size_t maximum = 240) {
    std::string out;
    out.reserve(std::min(input.size(), maximum));
    for (const char raw : input) {
        const auto c = static_cast<unsigned char>(raw);
        if (out.size() >= maximum) break;
        if (c == '\n' || c == '\t' || c == '\r') {
            out += ' ';
            continue;
        }
        if (c >= 32 && c < 127) out += static_cast<char>(c);
        else if (unicode && c >= 128) out += static_cast<char>(c);
        else out += '?';
    }
    return out;
}

std::size_t ansi_sequence_length(std::string_view input, std::size_t position) {
    if (position + 1 >= input.size() || static_cast<unsigned char>(input[position]) != 0x1b)
        return 0;
    if (input[position + 1] == '[') {
        std::size_t i = position + 2;
        while (i < input.size()) {
            const auto c = static_cast<unsigned char>(input[i++]);
            if (c >= 0x40 && c <= 0x7e) return i - position;
        }
        return input.size() - position;
    }
    return 0;
}

std::size_t visible_width(std::string_view input) {
    std::size_t width = 0;
    for (std::size_t i = 0; i < input.size();) {
        if (const auto escape = ansi_sequence_length(input, i)) {
            i += escape;
            continue;
        }
        const unsigned char c = static_cast<unsigned char>(input[i]);
        if ((c & 0xc0) != 0x80) ++width;
        std::size_t bytes = 1;
        if ((c & 0xe0) == 0xc0) bytes = 2;
        else if ((c & 0xf0) == 0xe0) bytes = 3;
        else if ((c & 0xf8) == 0xf0) bytes = 4;
        i += std::min(bytes, input.size() - i);
    }
    return width;
}

std::string clip(std::string_view input, unsigned width, bool unicode) {
    if (width == 0) return {};
    if (visible_width(input) <= width) return std::string(input);
    const std::string ellipsis = unicode ? "\u2026" : (width >= 3 ? "..." : std::string(width, '.'));
    const unsigned ellipsis_width = static_cast<unsigned>(ellipsis.size() == 3 && !unicode ? 3 : 1);
    const unsigned use = unicode ? ellipsis_width
                                 : std::min<unsigned>(width, ellipsis_width);
    const unsigned keep = width > use ? width - use : 0;
    std::string out;
    std::size_t used = 0;
    for (std::size_t i = 0; i < input.size() && used < keep;) {
        if (const auto escape = ansi_sequence_length(input, i)) {
            out.append(input.substr(i, escape));
            i += escape;
            continue;
        }
        const unsigned char c = static_cast<unsigned char>(input[i]);
        std::size_t bytes = 1;
        if ((c & 0xe0) == 0xc0) bytes = 2;
        else if ((c & 0xf0) == 0xe0) bytes = 3;
        else if ((c & 0xf8) == 0xf0) bytes = 4;
        if (i + bytes > input.size()) bytes = 1;
        out.append(input.substr(i, bytes));
        ++used;
        i += bytes;
    }
    out += ellipsis;
    return out;
}

std::vector<std::string> wrap_text(std::string_view input, unsigned width, bool unicode) {
    std::vector<std::string> lines;
    if (width == 0) width = 1;
    std::size_t start = 0;
    while (start <= input.size()) {
        const auto newline = input.find('\n', start);
        const auto segment = input.substr(
            start, newline == std::string_view::npos ? std::string_view::npos : newline - start);
        if (segment.empty()) {
            lines.emplace_back();
        } else if (visible_width(segment) <= width) {
            lines.emplace_back(segment);
        } else {
            std::size_t position = 0;
            while (position < segment.size()) {
                const auto remaining = segment.substr(position);
                if (visible_width(remaining) <= width) {
                    lines.emplace_back(remaining);
                    break;
                }
                std::size_t consumed = 0;
                std::size_t consumed_bytes = 0;
                std::size_t last_space = std::string_view::npos;
                for (std::size_t i = 0; i < remaining.size() && consumed < width;) {
                    const unsigned char c = static_cast<unsigned char>(remaining[i]);
                    std::size_t bytes = 1;
                    if ((c & 0xe0) == 0xc0) bytes = 2;
                    else if ((c & 0xf0) == 0xe0) bytes = 3;
                    else if ((c & 0xf8) == 0xf0) bytes = 4;
                    if (i + bytes > remaining.size()) bytes = 1;
                    if (remaining[i] == ' ') last_space = i;
                    ++consumed;
                    i += bytes;
                    consumed_bytes = i;
                }
                const std::size_t byte_end =
                    last_space != std::string_view::npos && last_space > 0
                        ? last_space
                        : std::max<std::size_t>(1, consumed_bytes);
                lines.emplace_back(clip(segment.substr(position, byte_end), width, unicode));
                position += byte_end;
                while (position < segment.size() && segment[position] == ' ') ++position;
            }
        }
        if (newline == std::string_view::npos) break;
        start = newline + 1;
    }
    if (lines.empty()) lines.emplace_back();
    return lines;
}

Line pad_line(Line line, unsigned width) {
    unsigned used = 0;
    for (const auto& span : line) used += static_cast<unsigned>(visible_width(span.text));
    if (used < width) line.push_back({std::string(width - used, ' '), c_text});
    return line;
}

Line join_lines(Line left, const Line& right, unsigned column) {
    left = pad_line(std::move(left), column);
    left.insert(left.end(), right.begin(), right.end());
    return left;
}

Block join_columns(Block left, const Block& right, unsigned width, unsigned gap = 2) {
    if (left.empty()) return right;
    if (right.empty()) return left;
    const unsigned available = width > gap ? width - gap : 1;
    const unsigned left_width = available / 2;
    const unsigned right_start = left_width + gap;
    const std::size_t rows = std::max(left.size(), right.size());
    Block out;
    out.reserve(rows);
    for (std::size_t i = 0; i < rows; ++i) {
        const Line empty;
        const auto& l = i < left.size() ? left[i] : empty;
        const auto& r = i < right.size() ? right[i] : empty;
        if (r.empty()) out.push_back(l);
        else out.push_back(join_lines(l, r, right_start));
    }
    return out;
}

Line rule_line(std::string_view label, std::string_view label_rgb, unsigned width,
               bool unicode) {
    const std::string dash = unicode ? "\u2500" : "-";
    const unsigned label_width = static_cast<unsigned>(visible_width(label));
    if (label.empty()) {
        std::string out;
        out.reserve(width);
        for (unsigned i = 0; i < width; ++i) out += dash;
        return {{out, c_surface}};
    }
    if (width <= label_width + 4) return {{std::string(label), label_rgb}};
    const unsigned left = 2;
    const unsigned right = width - left - label_width - 2;
    std::string left_text;
    std::string right_text;
    for (unsigned i = 0; i < left; ++i) left_text += dash;
    for (unsigned i = 0; i < right; ++i) right_text += dash;
    return {{left_text, c_surface},
            {" ", c_surface},
            {std::string(label), label_rgb},
            {" ", c_surface},
            {right_text, c_surface}};
}

std::string render_block(const Block& block, const Options& options) {
    std::string out;
    for (const auto& line : block) {
        if (!line.empty()) {
            for (const auto& span : line) {
                std::string text = options.unicode ? span.text : ascii_fallback(span.text);
                if (options.color) {
                    out += "\033[38;2;" + std::string(span.rgb) + "m" + text + "\033[0m";
                } else {
                    out += text;
                }
            }
        }
        out += '\n';
    }
    return out;
}

std::string fmt_uint(std::uint64_t value) {
    return std::to_string(value);
}

std::string fmt_duration(std::uint64_t ms) {
    const std::uint64_t seconds = ms / 1000;
    std::ostringstream out;
    out << std::setfill('0') << std::setw(2) << seconds / 3600 << ':'
        << std::setw(2) << (seconds / 60) % 60 << ':' << std::setw(2) << seconds % 60;
    return out.str();
}

std::string fmt_rate(double value) {
    if (!std::isfinite(value) || value < 0.0) return "N/A";
    std::ostringstream out;
    out << std::fixed << std::setprecision(3) << value << " g/s";
    return out.str();
}

std::string fmt_bytes(std::uint64_t bytes) {
    static constexpr const char* units[] = {"B", "KiB", "MiB", "GiB"};
    double value = static_cast<double>(bytes);
    std::size_t unit = 0;
    while (value >= 1024.0 && unit + 1 < 4) {
        value /= 1024.0;
        ++unit;
    }
    std::ostringstream out;
    if (unit == 0) out << bytes << " B";
    else out << std::fixed << std::setprecision(1) << value << ' ' << units[unit];
    return out.str();
}

std::string fmt_latency_ms(std::uint64_t ns) {
    if (ns == 0) return "N/A";
    std::ostringstream out;
    out << std::fixed << std::setprecision(1)
        << static_cast<double>(ns) / 1000000.0 << " ms";
    return out.str();
}

std::string fmt_pct(std::uint64_t accepted, std::uint64_t rejected, std::uint64_t stale) {
    const std::uint64_t total = accepted + rejected + stale;
    if (total == 0) return "N/A";
    std::ostringstream out;
    out << std::fixed << std::setprecision(1)
        << 100.0 * static_cast<double>(accepted) / static_cast<double>(total) << '%';
    return out.str();
}

std::string fmt_latency_short(std::uint64_t ns) {
    if (ns == 0) return "N/A";
    std::ostringstream out;
    if (ns < 1000) {
        out << ns << " ns";
    } else if (ns < 1000000) {
        out << std::fixed << std::setprecision(1)
            << static_cast<double>(ns) / 1000.0 << " us";
    } else {
        out << std::fixed << std::setprecision(2)
            << static_cast<double>(ns) / 1000000.0 << " ms";
    }
    return out.str();
}

std::string fmt_age_ms(std::uint64_t ms) {
    if (ms < 1000) return std::to_string(ms) + " ms";
    std::ostringstream out;
    if (ms < 60000) {
        out << std::fixed << std::setprecision(1)
            << static_cast<double>(ms) / 1000.0 << " s";
    } else if (ms < 3600000) {
        out << (ms / 60000) << "m " << std::setfill('0') << std::setw(2)
            << (ms / 1000) % 60 << "s";
    } else {
        out << (ms / 3600000) << "h " << std::setfill('0') << std::setw(2)
            << (ms / 60000) % 60 << "m";
    }
    return out.str();
}

std::string fmt_unix_ms_utc(std::uint64_t unix_ms) {
    const std::time_t seconds = static_cast<std::time_t>(unix_ms / 1000);
    std::tm utc{};
#if defined(_WIN32)
    gmtime_s(&utc, &seconds);
#else
    gmtime_r(&seconds, &utc);
#endif
    std::ostringstream out;
    out << std::put_time(&utc, "%Y-%m-%d %H:%M:%S UTC");
    return out.str();
}

std::string fmt_unix_ms_utc_table(std::uint64_t unix_ms, bool with_year) {
    const std::time_t seconds = static_cast<std::time_t>(unix_ms / 1000);
    std::tm utc{};
#if defined(_WIN32)
    gmtime_s(&utc, &seconds);
#else
    gmtime_r(&seconds, &utc);
#endif
    std::ostringstream out;
    out << std::put_time(&utc, with_year ? "%Y-%m-%d %H:%M" : "%m-%d %H:%M");
    return out.str();
}

bool parse_difficulty_decimal(std::string_view text, long double& value) {
    if (text.empty() || text.size() > 39) return false;
    long double out = 0.0L;
    for (const char c : text) {
        if (c < '0' || c > '9') return false;
        out = out * 10.0L + static_cast<long double>(c - '0');
    }
    if (!std::isfinite(out) || out <= 0.0L) return false;
    value = out;
    return true;
}

std::string fmt_estimated_rate(long double value) {
    if (!std::isfinite(value) || value < 0.0L) return "N/A";
    static constexpr const char* units[] = {"g/s", "k g/s", "M g/s", "G g/s"};
    int unit = 0;
    while (value >= 1000.0L && unit + 1 < 4) {
        value /= 1000.0L;
        ++unit;
    }
    std::ostringstream out;
    out << std::fixed << std::setprecision(unit == 0 ? 3 : 1)
        << static_cast<double>(value) << ' ' << units[unit];
    return out.str();
}

std::string fmt_span_seconds(long double seconds) {
    if (!std::isfinite(seconds) || seconds < 0.0L) return "N/A";
    std::ostringstream out;
    if (seconds < 60.0L) {
        out << std::fixed << std::setprecision(1)
            << static_cast<double>(seconds) << " s";
    } else if (seconds < 3600.0L) {
        const auto minutes = static_cast<unsigned long long>(seconds / 60.0L);
        out << minutes << "m " << static_cast<unsigned long long>(seconds - minutes * 60) << "s";
    } else if (seconds < 86400.0L) {
        const auto hours = static_cast<unsigned long long>(seconds / 3600.0L);
        out << hours << "h " << static_cast<unsigned long long>((seconds - hours * 3600.0L) / 60.0L) << "m";
    } else if (seconds < 31536000.0L) {
        const auto days = static_cast<unsigned long long>(seconds / 86400.0L);
        out << days << "d " << static_cast<unsigned long long>((seconds - days * 86400.0L) / 3600.0L) << "h";
    } else {
        out << std::fixed << std::setprecision(1)
            << static_cast<double>(seconds / 31536000.0L) << " years";
    }
    return out.str();
}

std::string fmt_cpu_percent(const ProcessTelemetry& process) {
    if (!process.cpu_percent || !std::isfinite(*process.cpu_percent) ||
        *process.cpu_percent < 0.0)
        return "N/A (no sample)";
    std::ostringstream out;
    out << std::fixed << std::setprecision(1) << *process.cpu_percent
        << "% (100% = 1 core)";
    return out.str();
}

std::string fmt_optional_bytes(const std::optional<std::uint64_t>& bytes) {
    if (!bytes) return "N/A";
    return fmt_bytes(*bytes);
}

struct NetworkEstimate {
    bool difficulty_available = false;
    bool network_rate_available = false;
    bool block_time_available = false;
    long double network_rate = 0.0L;
    long double block_seconds = 0.0L;
};

NetworkEstimate estimate_network(const PoolTelemetrySnapshot& s) {
    NetworkEstimate out;
    long double difficulty = 0.0L;
    if (!parse_difficulty_decimal(s.network.difficulty, difficulty)) return out;
    out.difficulty_available = true;
    out.network_rate =
        difficulty / static_cast<long double>(swap_difficulty_target_seconds);
    out.network_rate_available = std::isfinite(out.network_rate);
    if (std::isfinite(s.estimated_graphrate_average) &&
        s.estimated_graphrate_average > 0.0) {
        out.block_seconds = difficulty /
            static_cast<long double>(s.estimated_graphrate_average);
        out.block_time_available = std::isfinite(out.block_seconds);
    }
    return out;
}

std::string short_hash(const std::string& hash, bool unicode) {
    if (hash.empty()) return "N/A";
    if (hash.size() <= 16) return hash;
    return hash.substr(0, 12) + (unicode ? "\u2026" : "...");
}

std::string mode_label(const PoolTelemetrySnapshot& snapshot) {
    if (snapshot.mainnet) return "MAINNET";
    if (snapshot.live_isolated) return "LIVE-ISOLATED";
    if (snapshot.mock) return "MOCK";
    return snapshot.mode.empty() ? "UNKNOWN" : snapshot.mode;
}

std::string mode_detail(const PoolTelemetrySnapshot& snapshot) {
    if (snapshot.mainnet) return "self-hosted mainnet solo pool";
    if (snapshot.live_isolated) return "isolated testnet/fakechain only";
    if (snapshot.mock) return "mock/test server";
    return snapshot.mode;
}

std::string_view mode_color(const PoolTelemetrySnapshot& snapshot) {
    if (snapshot.mainnet) return c_green;
    if (snapshot.live_isolated) return c_peach;
    return c_yellow;
}

std::string mode_notice(const PoolTelemetrySnapshot& snapshot, std::string_view suffix) {
    std::string out = mode_label(snapshot);
    if (snapshot.mock || snapshot.live_isolated) out += " / test state";
    if (!suffix.empty()) out += " - " + std::string(suffix);
    return out;
}

std::string_view block_state_color(std::string_view state) {
    if (state == "confirmed" || state == "matured") return c_green;
    if (state == "accepted") return c_blue;
    if (state == "orphaned" || state == "rejected") return c_red;
    if (state == "unknown_outcome" || state == "submission_not_sent") return c_yellow;
    if (state == "discovered" || state == "locally_verified" || state == "constructed")
        return c_sapphire;
    return c_text;
}

std::string_view daemon_state_color(std::string_view state, bool error) {
    if (error) return c_red;
    if (state == "ready") return c_green;
    if (state == "connecting" || state == "synchronizing") return c_sapphire;
    if (state == "degraded" || state == "unsynchronized") return c_yellow;
    if (state == "unavailable" || state == "disconnected") return c_red;
    return c_overlay;
}

class Panel {
public:
    Panel(unsigned width, bool unicode, unsigned label_width = 13)
        : width_(std::clamp(width, 20u, 200u)), unicode_(unicode),
          label_width_(label_width) {}

    void header(std::string_view title, std::string_view subtitle = {},
                std::string_view rgb = c_mauve) {
        flush_pending();
        std::string label(title);
        if (!subtitle.empty()) {
            label += unicode_ ? " \u00b7 " : " - ";
            label += subtitle;
        }
        block_.push_back(rule_line(clean(label, unicode_), rgb, width_, unicode_));
    }

    void subheader(std::string_view title, std::string_view rgb = c_overlay) {
        flush_pending();
        block_.push_back(Line{});
        block_.push_back(rule_line(clean(title, unicode_), rgb, width_, unicode_));
    }

    void field(std::string_view label, std::string_view value, std::string_view rgb = c_text) {
        queue_field(label, Line{{clean(value, unicode_), rgb}});
    }

    void field_wrapped(std::string_view label, std::string_view value,
                       std::string_view rgb = c_text) {
        queue_field(label, Line{{clean(value, unicode_), rgb}});
    }

    void line(std::string_view text, std::string_view rgb = c_text, unsigned indent = 2) {
        flush_pending();
        const unsigned available = width_ > indent + 2 ? width_ - indent - 2 : 4;
        for (const auto& row : wrap_text(clean(text, unicode_), available, unicode_)) {
            Line entry{{std::string(indent, ' '), c_text}, {row, rgb}};
            block_.push_back(std::move(entry));
        }
    }

    void rule() {
        flush_pending();
        block_.push_back(rule_line("", c_surface, width_, unicode_));
    }

    void blank() {
        flush_pending();
        block_.push_back(Line{});
    }

    // Pre-clipped Mocha table rows; callers keep each line within width_.
    void preformatted(Line line) {
        flush_pending();
        block_.push_back(std::move(line));
    }

    Block take() {
        flush_pending();
        return std::move(block_);
    }

private:
    struct PendingField {
        std::string label;
        Line value;
    };

    void queue_field(std::string_view raw_label, const Line& value) {
        pending_.push_back({clean(raw_label, unicode_, 80), value});
    }

    void flush_pending() {
        if (pending_.empty()) return;
        // Use one label-column width for every row in this section (heading or
        // rule boundaries separate sections). Continuation lines use the same
        // padding so wrapped values stay aligned with the value column.
        unsigned label_column = label_width_;
        for (const auto& item : pending_) {
            const unsigned used = static_cast<unsigned>(visible_width(item.label));
            if (used > label_column) label_column = used;
        }
        const unsigned prefix = label_column + 4;
        const unsigned available = width_ > prefix + 4 ? width_ - prefix : 4;
        for (const auto& item : pending_) {
            std::string label = item.label;
            const unsigned used = static_cast<unsigned>(visible_width(label));
            if (used < label_column) label.append(label_column - used, ' ');
            const std::string_view rgb =
                item.value.empty() ? c_text : item.value.front().rgb;
            const auto rows =
                wrap_text(clean(line_text(item.value), unicode_), available, unicode_);
            if (rows.empty()) {
                block_.push_back(Line{{"  ", c_text}, {label, c_overlay}, {"  ", c_text}});
                continue;
            }
            Line first{{"  ", c_text}, {label, c_overlay}, {"  ", c_text},
                       {rows.front(), rgb}};
            block_.push_back(std::move(first));
            for (std::size_t i = 1; i < rows.size(); ++i) {
                Line row{{"  ", c_text}, {std::string(label_column, ' '), c_text},
                         {"  ", c_text},
                         {rows[i], rgb}};
                block_.push_back(std::move(row));
            }
        }
        pending_.clear();
    }

    static std::string line_text(const Line& value) {
        std::string out;
        for (const auto& span : value) out += span.text;
        return out;
    }

    unsigned width_;
    bool unicode_;
    unsigned label_width_;
    Block block_;
    std::vector<PendingField> pending_;
};

struct TableCell {
    std::string text;
    std::string_view rgb;
};

Line table_row(const std::vector<TableCell>& cells, const std::vector<unsigned>& widths,
               bool unicode) {
    Line line{{"  ", c_text}};
    for (std::size_t i = 0; i < cells.size() && i < widths.size(); ++i) {
        if (i != 0) line.push_back({" ", c_text});
        const std::string clipped =
            clip(clean(cells[i].text, unicode), widths[i], unicode);
        const unsigned used = static_cast<unsigned>(visible_width(clipped));
        line.push_back({clipped, cells[i].rgb});
        if (used < widths[i])
            line.push_back({std::string(widths[i] - used, ' '), c_text});
    }
    return line;
}

struct FreshnessText {
    std::string text;
    std::string_view rgb;
};

FreshnessText freshness_text(const PoolTelemetrySnapshot& s, const RenderState& state) {
    if (state.snapshot_age_ms) {
        if (state.snapshot_stale) {
            return {"STALE - no update for " + fmt_age_ms(*state.snapshot_age_ms) +
                        " (writer stopped?)",
                    c_red};
        }
        return {"fresh - " + fmt_age_ms(*state.snapshot_age_ms) + " old", c_green};
    }
    if (!s.process_active) return {"stopped (final snapshot)", c_overlay};
    if (s.snapshot_interval_ms > 0)
        return {"single snapshot (interval " + fmt_uint(s.snapshot_interval_ms) + " ms)",
                c_overlay};
    return {"single snapshot", c_overlay};
}

std::string capacity_text(const PoolTelemetrySnapshot& s) {
    if (s.capacity.max_authenticated_sessions == 0 &&
        s.capacity.max_connections == 0)
        return "N/A (not reported)";
    return fmt_uint(s.capacity.authenticated_sessions) + " / " +
           fmt_uint(s.capacity.max_authenticated_sessions) + " sessions, " +
           fmt_uint(s.capacity.connections_active) + " / " +
           fmt_uint(s.capacity.max_connections) + " connections";
}

Block summary_block(const PoolTelemetrySnapshot& s, const Options& o,
                    const RenderState& state) {
    Panel p(o.width, o.unicode, 15);
    p.header("TST Swap MicroPool", mode_label(s), mode_color(s));
    p.field("Status", s.process_active ? "Running" : "Stopped",
            s.process_active ? c_green : c_overlay);
    p.field("Mode", mode_label(s) + " - " + mode_detail(s), mode_color(s));
    p.field("Endpoint", s.bind_address + ":" + std::to_string(s.port), c_text);
    p.field("Uptime", fmt_duration(s.uptime_ms), c_text);
    std::string rate = fmt_rate(s.estimated_graphrate_average) + " estimated";
    if (state.rolling_graphrate) rate += " (rolling " + fmt_rate(*state.rolling_graphrate) + ")";
    p.field("Graph rate", rate, c_blue);
    p.field("Rate source", "pool-verified share estimate", c_overlay);
    p.field("Workers", fmt_uint(s.workers.size()) + " connected", c_text);
    if (!s.workers.empty()) {
        std::string names;
        for (std::size_t i = 0; i < s.workers.size() && i < 4; ++i) {
            if (i) names += ", ";
            names += clean(s.workers[i].login, o.unicode);
        }
        if (s.workers.size() > 4)
            names += " +" + fmt_uint(s.workers.size() - 4) + " more";
        p.field("Miners", names, c_text);
    }
    p.field("Shares", fmt_uint(s.pool.accepted_shares) + " accepted / " +
                          fmt_uint(s.pool.rejected_shares) + " rejected / " +
                          fmt_uint(s.pool.stale_shares) + " stale", c_green);
    p.field("Blocks", fmt_uint(s.blocks.confirmed_blocks) + " confirmed / " +
                          fmt_uint(s.blocks.matured_blocks) + " matured / " +
                          fmt_uint(s.blocks.orphaned_blocks) + " orphaned / " +
                          fmt_uint(s.blocks.unknown_outcomes) + " unknown", c_green);
    if (s.daemon.present) {
        p.field("Daemon", s.daemon.state + (s.daemon.synchronized ? " - synchronized"
                                                                  : " - not synchronized"),
                daemon_state_color(s.daemon.state, !s.daemon.last_error.empty()));
    } else {
        p.field("Daemon", "not attached (" + s.template_source + " source)", c_overlay);
    }
    if (s.persistence.enabled) {
        p.field("Persistence", s.persistence.healthy ? "healthy" : "UNHEALTHY",
                s.persistence.healthy ? c_green : c_red);
    } else {
        p.field("Persistence", "disabled (ephemeral; no durable receipts)", c_yellow);
    }
    if (!s.network.difficulty.empty()) {
        std::string net = "height " + (s.network.height ? fmt_uint(*s.network.height) : "N/A") +
                          " - difficulty " + s.network.difficulty;
        p.field("Network", net, c_sky);
    }
    if (s.persistence.storage_saturated_latch ||
        !s.persistence.mining_pause_reason.empty()) {
        p.field("Mining", "PAUSED - " +
                              (s.persistence.mining_pause_reason.empty()
                                   ? std::string("storage saturated")
                                   : s.persistence.mining_pause_reason),
                c_red);
    }
    p.field("Notice", s.mainnet ? std::string("MAINNET - self-hosted solo mainnet mining")
                                : mode_notice(s, "not production mining"),
            mode_color(s));
    p.rule();
    return p.take();
}

Block panel_overview(const PoolTelemetrySnapshot& s, const Options& o,
                     const RenderState& state) {
    if (o.width >= 96) {
        Panel left(static_cast<unsigned>(o.width / 2) - 1, o.unicode, 13);
        left.header("Pool", "overview");
        left.field("Status", s.process_active ? "Running" : "Stopped",
                   s.process_active ? c_green : c_overlay);
        left.field("Mode", mode_label(s) + " - " + mode_detail(s), mode_color(s));
        left.field("Endpoint", s.bind_address + ":" + std::to_string(s.port), c_text);
        left.field("Template", s.template_source, c_overlay);
        left.field("Uptime", fmt_duration(s.uptime_ms), c_text);
        const auto fresh = freshness_text(s, state);
        left.field("Telemetry", fresh.text, fresh.rgb);
        if (state.snapshot_stale)
            left.field("Warning", "Snapshot stopped updating; pool writer may be stalled",
                       c_red);
        left.field("CPU (server)", fmt_cpu_percent(s.process), c_teal);
        left.field("Memory (server)", fmt_optional_bytes(s.process.resident_bytes),
                   c_teal);
        left.field("Worker capacity", capacity_text(s), c_text);
        left.blank();
        left.header("Activity", "");
        left.field("Workers", fmt_uint(s.workers.size()) + " connected", c_text);
        left.field("Shares", fmt_uint(s.pool.accepted_shares) + " / " +
                                 fmt_uint(s.pool.rejected_shares) + " / " +
                                 fmt_uint(s.pool.stale_shares), c_green);
        left.field("Jobs", fmt_uint(s.pool.jobs_issued) + " issued / " +
                               fmt_uint(s.pool.job_broadcasts) + " broadcasts", c_text);
        left.field("Blocks", fmt_uint(s.blocks.confirmed_blocks) + " confirmed / " +
                                 fmt_uint(s.blocks.matured_blocks) + " matured", c_green);
        left.rule();

        Panel right(static_cast<unsigned>(o.width) -
                        (static_cast<unsigned>(o.width / 2) - 1) - 2,
                    o.unicode, 15);
        right.header("Graph rate", "pool estimate");
        right.field("Average", fmt_rate(s.estimated_graphrate_average), c_blue);
        right.field("Rolling", state.rolling_graphrate ? fmt_rate(*state.rolling_graphrate)
                                                       : "N/A (single sample)", c_blue);
        right.field("Source", "pool-verified share estimate", c_overlay);
        right.field("Basis", s.graphrate_basis, c_overlay);
        right.field("Miner-reported", "N/A (miner telemetry not consumed)", c_overlay);
        right.blank();
        right.header("State", "");
        right.field("Persistence",
                    s.persistence.enabled
                        ? (s.persistence.healthy ? "healthy" : "UNHEALTHY")
                        : "disabled (ephemeral)",
                    !s.persistence.enabled ? c_yellow
                                           : (s.persistence.healthy ? c_green : c_red));
        right.field("Daemon", s.daemon.present ? s.daemon.state : "not attached",
                    s.daemon.present
                        ? daemon_state_color(s.daemon.state, !s.daemon.last_error.empty())
                        : c_overlay);
        right.field("Network", !s.network.difficulty.empty()
                                   ? "diff " + s.network.difficulty
                                   : "N/A",
                    c_sky);
        right.field("Notice", s.mainnet ? std::string("MAINNET - self-hosted solo pool")
                                        : mode_notice(s, "local read-only monitor"),
                    mode_color(s));
        right.rule();
        return join_columns(left.take(), right.take(), o.width);
    }

    Panel p(o.width, o.unicode, 15);
    p.header("Pool", "overview and graph rate");
    p.field("Status", s.process_active ? "Running" : "Stopped",
            s.process_active ? c_green : c_overlay);
    p.field("Mode", mode_label(s) + " - " + mode_detail(s), mode_color(s));
    p.field("Endpoint", s.bind_address + ":" + std::to_string(s.port), c_text);
    p.field("Template source", s.template_source, c_overlay);
    p.field("Uptime", fmt_duration(s.uptime_ms), c_text);
    const auto fresh = freshness_text(s, state);
    p.field("Telemetry", fresh.text, fresh.rgb);
    if (state.snapshot_stale)
        p.field("Warning", "Snapshot stopped updating; pool writer may be stalled",
                c_red);
    p.field("CPU (server)", fmt_cpu_percent(s.process), c_teal);
    p.field("Memory (server)", fmt_optional_bytes(s.process.resident_bytes), c_teal);
    p.field("Worker capacity", capacity_text(s), c_text);
    p.subheader("Graph rate");
    p.field("Average", fmt_rate(s.estimated_graphrate_average), c_blue);
    p.field("Rolling", state.rolling_graphrate ? fmt_rate(*state.rolling_graphrate)
                                               : "N/A (single sample)", c_blue);
    p.field("Source", "pool-verified share estimate", c_overlay);
    p.field("Basis", s.graphrate_basis, c_overlay);
    p.field("Miner-reported", "N/A (miner telemetry not consumed)", c_overlay);
    p.subheader("Activity");
    p.field("Workers", fmt_uint(s.workers.size()) + " connected", c_text);
    p.field("Shares", fmt_uint(s.pool.accepted_shares) + " accepted / " +
                          fmt_uint(s.pool.rejected_shares) + " rejected / " +
                          fmt_uint(s.pool.stale_shares) + " stale", c_green);
    p.field("Jobs", fmt_uint(s.pool.jobs_issued) + " issued / " +
                         fmt_uint(s.pool.job_broadcasts) + " broadcasts", c_text);
    p.field("Blocks", fmt_uint(s.blocks.confirmed_blocks) + " confirmed / " +
                          fmt_uint(s.blocks.matured_blocks) + " matured / " +
                          fmt_uint(s.blocks.orphaned_blocks) + " orphaned", c_green);
    p.rule();
    return p.take();
}

Block panel_shares(const PoolTelemetrySnapshot& s, const Options& o) {
    Panel p(o.width, o.unicode, 15);
    p.header("Shares", "pool-verified");
    p.field("Accepted", fmt_uint(s.pool.accepted_shares), c_green);
    p.field("Rejected", fmt_uint(s.pool.rejected_shares), c_red);
    p.field("Stale", fmt_uint(s.pool.stale_shares), c_yellow);
    p.field("Duplicate", fmt_uint(s.pool.duplicate_submissions), c_overlay);
    p.field("Mismatched", fmt_uint(s.pool.mismatched_submissions), c_yellow);
    p.field("Acceptance", fmt_pct(s.pool.accepted_shares, s.pool.rejected_shares,
                                  s.pool.stale_shares), c_teal);
    p.field("Predecessor", fmt_uint(s.pool.timestamp_predecessor_credits) +
                               " credited (timestamp refresh)", c_overlay);
    p.field("Limited/deferred", fmt_uint(s.pool.verification_limited) + " / " +
                                    fmt_uint(s.pool.verification_deferred), c_overlay);
    if (s.pool.share_latency_samples > 0) {
        p.field("Server p95", fmt_latency_short(s.pool.share_latency_p95_ns) + " (" +
                                  fmt_uint(s.pool.share_latency_samples) + " samples)",
                c_teal);
        p.field("Server last", fmt_latency_short(s.pool.share_latency_last_ns), c_teal);
        if (o.verbosity > 1) {
            p.field("Server avg/max", fmt_latency_short(s.pool.share_latency_avg_ns) +
                                          " / " +
                                          fmt_latency_short(s.pool.share_latency_max_ns),
                    c_teal);
        }
    } else {
        p.field("Share latency", "N/A (no completed submissions)", c_overlay);
    }
    p.field("Latency scope", "server verify+settle+queue only", c_overlay);
    p.field("Network RTT", "N/A (pool does not measure round-trip)", c_overlay);
    if (o.verbosity > 1) {
        p.field("Transport errors", fmt_uint(s.pool.transport_errors), c_red);
        p.field("Protocol errors", fmt_uint(s.pool.protocol_errors), c_yellow);
        p.field("Queue saturation", fmt_uint(s.pool.queue_saturation), c_red);
    }
    p.subheader("Connected miners");
    if (s.workers.empty()) {
        p.field("Workers", "none connected", c_overlay);
    } else {
        for (const auto& w : s.workers) {
            p.field("Session " + fmt_uint(w.session_id),
                    clean(w.login, o.unicode) + (w.connected ? "" : " (disconnected)") +
                        " - diff " + clean(w.fixed_difficulty, o.unicode), c_text);
            p.field("  Connected", fmt_duration(w.connected_ms) + " - last activity " +
                                       (w.last_activity_age_ms
                                            ? fmt_age_ms(*w.last_activity_age_ms) + " ago"
                                            : std::string("N/A")),
                    c_text);
            p.field("  Rate", fmt_rate(w.estimated_graphrate_average) +
                                  " est (pool-verified)", c_blue);
            p.field("  Shares", fmt_uint(w.accepted_shares) + " / " +
                                    fmt_uint(w.rejected_shares) + " / " +
                                    fmt_uint(w.stale_shares) + " (acc/rej/stale)",
                    c_green);
            p.field("  Jobs", fmt_uint(w.jobs_issued) + " issued", c_overlay);
        }
    }
    p.rule();
    return p.take();
}

Block panel_blocks(const PoolTelemetrySnapshot& s, const Options& o,
                   const RenderState& state) {
    Panel p(o.width, o.unicode, 15);
    p.header("Blocks",
             s.blocks.mock ? "MOCK lifecycle"
                           : (s.blocks.mainnet ? "MAINNET lifecycle"
                                               : "isolated lifecycle"),
             s.blocks.mock ? c_yellow : (s.blocks.mainnet ? c_green : c_peach));
    p.field("Candidates", fmt_uint(s.blocks.candidates_discovered) + " discovered / " +
                              fmt_uint(s.blocks.candidates_admitted) + " admitted", c_text);
    p.field("Accepted", fmt_uint(s.blocks.daemon_accepted) +
                            " daemon-accepted (pre-confirmation)", c_blue);
    p.field("Attempts", fmt_uint(s.blocks.submission_attempts) + " submitted (" +
                            fmt_uint(s.blocks.daemon_accepted) + " accepted / " +
                            fmt_uint(s.blocks.daemon_rejected) + " rejected)", c_text);
    p.field("Confirmed", fmt_uint(s.blocks.confirmed_blocks) + " lifetime / " +
                             fmt_uint(s.blocks.current_confirmed) + " live", c_green);
    p.field("Matured", fmt_uint(s.blocks.matured_blocks) + " lifetime / " +
                           fmt_uint(s.blocks.current_matured) + " live", c_teal);
    p.field("Orphaned", fmt_uint(s.blocks.orphaned_blocks) + " lifetime / " +
                            fmt_uint(s.blocks.current_orphaned) + " live", c_red);
    p.field("Unknown", fmt_uint(s.blocks.unknown_outcomes), c_yellow);
    p.field("Rejected", fmt_uint(s.blocks.daemon_rejected) + " daemon / " +
                            fmt_uint(s.blocks.eligibility_failures) + " eligibility", c_red);
    p.field("Duplicates", fmt_uint(s.blocks.duplicate_candidates) + " / " +
                              fmt_uint(s.blocks.alternative_proofs) + " alternative proofs",
            c_overlay);
    p.field("Reconcile err", fmt_uint(s.blocks.reconciliation_errors), c_yellow);

    std::vector<const BlockTelemetryRecord*> ordered;
    ordered.reserve(s.blocks.candidates.size());
    for (const auto& block : s.blocks.candidates) ordered.push_back(&block);
    std::stable_sort(ordered.begin(), ordered.end(),
                     [](const BlockTelemetryRecord* a, const BlockTelemetryRecord* b) {
                         return a->admission_sequence > b->admission_sequence;
                     });
    const unsigned panel_width = std::clamp(o.width, 20u, 200u);
    const std::size_t page_size = state.blocks_page_size ? state.blocks_page_size : 10;
    const std::size_t pages =
        ordered.empty() ? 1u : (ordered.size() + page_size - 1) / page_size;
    const std::size_t page = std::min(state.blocks_page, pages - 1);

    p.subheader("Block history");
    if (ordered.empty()) {
        p.field("History", "none recorded", c_overlay);
    } else {
        const std::size_t begin = page * page_size;
        const std::size_t end = std::min(begin + page_size, ordered.size());
        p.field("Page", fmt_uint(page + 1) + " / " + fmt_uint(pages) + " - showing " +
                              fmt_uint(begin + 1) + "-" + fmt_uint(end) + " of " +
                              fmt_uint(ordered.size()) + " retained", c_overlay);
        if (o.compact) {
            const bool include_hash = panel_width >= 40;
            const bool include_time = panel_width >= 56;
            const bool full_time = panel_width >= 64;
            const unsigned height_w = panel_width >= 40 ? 6u : 5u;
            const unsigned conf_w = panel_width >= 40 ? 8u : 6u;
            const unsigned hash_w = include_hash ? 12u : 0u;
            const unsigned time_w = include_time ? (full_time ? 16u : 11u) : 0u;
            const unsigned columns = 3u + (include_hash ? 1u : 0u) +
                                     (include_time ? 1u : 0u);
            const unsigned gaps = columns - 1u;
            const unsigned available =
                panel_width > 2u + gaps ? panel_width - 2u - gaps : 1u;
            const unsigned fixed = height_w + conf_w + hash_w + time_w;
            unsigned state_w = available > fixed ? available - fixed : 1u;
            if (state_w > 14u) state_w = 14u;

            std::vector<unsigned> widths;
            std::vector<TableCell> header;
            widths.push_back(height_w);
            header.push_back({"Height", c_overlay});
            widths.push_back(state_w);
            header.push_back({"State", c_overlay});
            widths.push_back(conf_w);
            header.push_back({panel_width >= 40 ? "Conf L/A" : "Conf", c_overlay});
            if (include_hash) {
                widths.push_back(hash_w);
                header.push_back({"Hash", c_overlay});
            }
            if (include_time) {
                widths.push_back(time_w);
                header.push_back({"Time (UTC)", c_overlay});
            }
            p.preformatted(table_row(header, widths, o.unicode));
            for (std::size_t i = begin; i < end; ++i) {
                const auto& block = *ordered[i];
                const std::string hash =
                    block.block_hash.empty()
                        ? std::string("N/A")
                        : block.block_hash.substr(0, std::min<std::size_t>(12, block.block_hash.size()));
                const std::string time =
                    block.discovered_unix_ms
                        ? fmt_unix_ms_utc_table(*block.discovered_unix_ms, full_time)
                        : std::string("unknown");
                const std::string conf =
                    std::string(block.archived ? "A" : "L") + fmt_uint(block.confirmations);
                std::string state_text = clean(block.state, o.unicode);
                if (block.matured && state_text != "matured") state_text += "*";
                std::vector<TableCell> cells;
                cells.push_back({fmt_uint(block.height), c_text});
                cells.push_back({state_text, block_state_color(block.state)});
                cells.push_back({conf, block.archived ? c_overlay : c_text});
                if (include_hash) cells.push_back({hash, c_overlay});
                if (include_time) cells.push_back({time, c_overlay});
                p.preformatted(table_row(cells, widths, o.unicode));
            }
            p.field("Legend", "Conf: L live, A archived; * matured", c_overlay);
        } else {
            for (std::size_t i = begin; i < end; ++i) {
                const auto& block = *ordered[i];
                std::string title = "Height " + fmt_uint(block.height) + " - " + block.state;
                if (block.archived) title += " (archived)";
                p.field("Block", title, block_state_color(block.state));
                p.field("  Hash", short_hash(block.block_hash, o.unicode) +
                                      (block.canonical ? " - canonical" : " - not canonical"),
                        c_overlay);
                p.field("  Discovered", block.discovered_unix_ms
                                            ? fmt_unix_ms_utc(*block.discovered_unix_ms)
                                            : std::string("unknown"),
                        c_overlay);
                const std::string conf_text =
                    std::string(block.archived ? "archived " : "live ") +
                    fmt_uint(block.confirmations) + " (chain " +
                    fmt_uint(block.chain_height) + ")" +
                    (block.matured ? " - matured" : "");
                p.field("  Confirmations", conf_text,
                        block.archived ? c_overlay
                                       : (block.matured ? c_teal : c_text));
                if (block.eligibility_failed)
                    p.field("  Eligibility", "failed: " +
                                                 (block.last_eligibility_failure.empty()
                                                      ? std::string("unspecified")
                                                      : block.last_eligibility_failure),
                            c_red);
                if (o.verbosity > 1)
                    p.field("  Attempts", fmt_uint(block.submission_attempts), c_overlay);
            }
        }
        if (pages > 1)
            p.field("Paging", "[ previous  ] next (page " + fmt_uint(page + 1) + " of " +
                                  fmt_uint(pages) + ")", c_overlay);
    }
    if (s.blocks.mock) {
        p.field("Label", "MOCK fixture/test submission only; not production blocks",
                c_yellow);
    } else if (s.blocks.mainnet) {
        p.field("Label", "MAINNET daemon submission with durable reconciliation", c_green);
    }
    p.rule();
    return p.take();
}

Block panel_network(const PoolTelemetrySnapshot& s, const Options& o) {
    Panel p(o.width, o.unicode, 15);
    p.header("Daemon", s.daemon.present ? s.daemon.state : "not attached",
             daemon_state_color(s.daemon.state, !s.daemon.last_error.empty()));
    if (!s.daemon.present) {
        p.field("Source", s.template_source + " (no daemon bridge)", c_overlay);
        p.field("Connectivity", "N/A - fixture template source", c_overlay);
    } else {
        const auto& d = s.daemon;
        p.field("Source", s.template_source, c_overlay);
        p.field("State", d.state, daemon_state_color(d.state, !d.last_error.empty()));
        p.field("Connected", d.connected ? "yes" : "no", d.connected ? c_green : c_red);
        p.field("Synchronized", d.synchronized ? "yes" : "no",
                d.synchronized ? c_green : c_yellow);
        p.field("Template", d.template_available
                                ? (d.template_fresh ? "fresh" : "available (stale)")
                                : "unavailable",
                d.template_available ? (d.template_fresh ? c_green : c_yellow) : c_red);
        p.field("Tip authority", d.tip_authorized ? "authorized" : "withheld",
                d.tip_authorized ? c_green : c_yellow);
        const std::string observed =
            d.observed_height ? fmt_uint(*d.observed_height) : "N/A";
        const std::string target = d.target_height ? fmt_uint(*d.target_height) : "N/A";
        p.field("Height", observed + " observed / " + target + " target", c_text);
        p.field("Nettype", (d.observed_nettype.empty() ? "N/A" : d.observed_nettype) +
                               (d.expected_nettype.empty() ? "" : " (expected " +
                                                                      d.expected_nettype + ")"),
                c_sky);
        if (d.daemon_offline) p.field("Daemon offline", "yes", c_peach);
        if (!d.last_error.empty())
            p.field("Last error", d.last_error, c_red);
        if (o.verbosity > 0) {
            p.field("Reconnects/timeouts", fmt_uint(d.reconnects) + " / " +
                                               fmt_uint(d.timeouts), c_overlay);
            p.field("RPC latency", fmt_latency_ms(d.rpc_latency_last_ns), c_teal);
            p.field("Reorgs/tip changes", fmt_uint(d.reorganizations) + " / " +
                                              fmt_uint(d.tip_changes), c_overlay);
        }
    }
    p.subheader("Network");
    const NetworkEstimate estimate = estimate_network(s);
    p.field("Est. net rate",
            estimate.network_rate_available
                ? fmt_estimated_rate(estimate.network_rate) + " (estimated)"
                : std::string("N/A (difficulty unavailable)"),
            c_sky);
    if (estimate.block_time_available) {
        p.field("Time to block", fmt_span_seconds(estimate.block_seconds) +
                                     " (pool-verified rate)", c_blue);
    } else {
        p.field("Time to block",
                estimate.difficulty_available
                    ? std::string("N/A (pool graph rate unavailable)")
                    : std::string("N/A (difficulty unavailable)"),
                c_overlay);
    }
    if (o.verbosity > 0) {
        p.field("Rate basis", "difficulty / " +
                                  fmt_uint(swap_difficulty_target_seconds) +
                                  " s protocol target", c_overlay);
    }
    p.field("Difficulty", s.network.difficulty.empty() ? "N/A" : s.network.difficulty,
            c_sky);
    p.field("Height", s.network.height ? fmt_uint(*s.network.height) : "N/A", c_text);
    p.field("Nettype", s.network.nettype.empty() ? "N/A" : s.network.nettype, c_sky);
    p.field("Top block", short_hash(s.network.top_block_hash, o.unicode), c_overlay);
    p.field("Template", s.network.template_id.empty() ? "N/A"
                                                       : s.network.template_id, c_overlay);
    p.field("Reorgs (templates)", fmt_uint(s.pool.template_reorganizations), c_overlay);
    p.field("Template adm/rej", fmt_uint(s.pool.template_admissions) + " / " +
                                    fmt_uint(s.pool.template_rejections), c_overlay);
    p.field("Tip changes", fmt_uint(s.pool.authoritative_tip_changes), c_overlay);
    if (o.verbosity > 1) {
        p.field("Template pub/ref", fmt_uint(s.pool.template_publications) + " / " +
                                        fmt_uint(s.pool.template_refreshes), c_overlay);
        p.field("Unavailable/expired", fmt_uint(s.pool.template_unavailable) + " / " +
                                           fmt_uint(s.pool.template_expired), c_yellow);
    }
    p.rule();
    return p.take();
}

Block panel_persistence(const PoolTelemetrySnapshot& s, const Options& o) {
    Panel p(o.width, o.unicode, 15);
    p.header("Storage", "persistence health");
    const auto& p0 = s.persistence;
    p.field("Enabled", p0.enabled ? "yes" : "no", p0.enabled ? c_text : c_overlay);
    p.field("Health", !p0.enabled ? "N/A (disabled)"
                                  : (p0.healthy ? "healthy" : "UNHEALTHY"),
            !p0.enabled ? c_overlay : (p0.healthy ? c_green : c_red));
    if (!p0.enabled) {
        p.field("Mode", "ephemeral; no durable receipts", c_yellow);
        p.field("Database size", "N/A (disabled)", c_overlay);
        p.field("WAL size", "N/A (disabled)", c_overlay);
        p.field("Recovery", "N/A", c_overlay);
        p.rule();
        return p.take();
    }
    p.field("Schema", "v" + std::to_string(p0.schema_version), c_text);
    p.field("Recovery status", fmt_uint(p0.recovery_status), c_text);
    p.field("Integrity", p0.last_integrity_check_ok ? "ok" : "not checked/failed",
            p0.last_integrity_check_ok ? c_green : c_yellow);
    p.field("Candidates", fmt_uint(p0.persisted_candidates) + " persisted / " +
                              fmt_uint(p0.archived_candidates) + " archived", c_text);
    p.field("Templates", fmt_uint(p0.persisted_templates), c_text);
    p.field("Intentions", fmt_uint(p0.persisted_submission_intentions), c_text);
    p.field("Attempts/evidence", fmt_uint(p0.persisted_attempts) + " / " +
                                     fmt_uint(p0.persisted_evidence), c_text);
    p.field("Database size", fmt_bytes(p0.database_size_bytes), c_text);
    p.field("WAL size", fmt_bytes(p0.wal_size_bytes), c_text);
    p.field("Commit p99", fmt_latency_ms(p0.commit_latency_p99_ns), c_teal);
    p.field("Commit errors", fmt_uint(p0.commit_errors),
            p0.commit_errors == 0 ? c_text : c_red);
    p.field("Nonce epoch", fmt_uint(p0.current_nonce_epoch) + " / high-water " +
                               fmt_uint(p0.allocation_high_water_mark), c_overlay);
    p.field("Queues", fmt_uint(p0.command_queue_depth) + " cmd / " +
                          fmt_uint(p0.completion_queue_depth) + " completion", c_overlay);
    p.field("Saturation", p0.storage_saturated_latch ? "LATCHED" : "no",
            p0.storage_saturated_latch ? c_red : c_green);
    p.field("Mining pause", p0.mining_pause_reason.empty()
                                ? "no"
                                : ("yes - " + p0.mining_pause_reason),
            p0.mining_pause_reason.empty() ? c_green : c_red);
    if (o.verbosity > 1)
        p.field("Recovery counters", "see shutdown persistence_diagnostics JSON", c_overlay);
    p.rule();
    return p.take();
}

Block panel_help(const Options& o) {
    Panel p(o.width, o.unicode, 3);
    p.header("Help", "TST Swap MicroPool monitor");
    p.field("H", "Pool overview and graph rate", c_sapphire);
    p.field("S", "Shares and connected miners", c_green);
    p.field("B", "Blocks and confirmation status", c_yellow);
    p.field("N", "Daemon synchronization and network", c_sky);
    p.field("P", "Persistence and storage health", c_teal);
    p.field("A", std::string("Accepted-share notifications (") +
                     (o.accepted_notifications ? "On" : "Off") + ")", c_overlay);
    p.field("J", std::string("New-job notifications (") +
                     (o.job_notifications ? "On" : "Off") + ")", c_overlay);
    p.field("V", "Cycle verbosity (quiet/normal/verbose)", c_overlay);
    p.field("C", std::string("Compact/detailed display (") + (o.compact ? "compact" : "detailed") +
                     ")", c_overlay);
    p.field("[ ]", "Block history previous / next page", c_overlay);
    p.field("Q", "Quit monitor (pool keeps running)", c_yellow);
    p.field("?", "This help", c_overlay);
    p.field("Note", "Monitor is read-only. Quitting it never stops the pool.",
            c_overlay);
    p.rule();
    return p.take();
}

} // namespace

std::string ascii_fallback(std::string text) {
    struct Replacement { const char* from; const char* to; };
    static constexpr Replacement replacements[] = {
        {"\u00b7", "-"}, {"\u203a", ">"}, {"\u2026", "..."}, {"\u2014", "-"},
        {"\u2013", "-"}, {"\u00b0", " deg"}, {"\u2022", "-"}, {"\u2500", "-"},
        {"\u2502", "|"}, {"\u258c", "_"}, {"\u2713", "[ok]"}, {"\u2717", "[!!]"},
        {"\u2026", "..."}, {"\u2028", " "},
    };
    for (const auto& replacement : replacements) {
        const std::string_view from(replacement.from);
        std::size_t position = 0;
        while ((position = text.find(from, position)) != std::string::npos) {
            text.replace(position, from.size(), replacement.to);
            position += std::char_traits<char>::length(replacement.to);
        }
    }
    return text;
}

std::string strip_ansi(std::string_view text) {
    std::string out;
    for (std::size_t i = 0; i < text.size();) {
        if (const auto escape = ansi_sequence_length(text, i)) {
            i += escape;
            continue;
        }
        out.push_back(text[i++]);
    }
    return out;
}

bool stdout_is_tty() {
#if defined(_WIN32)
    DWORD mode = 0;
    return GetConsoleMode(GetStdHandle(STD_OUTPUT_HANDLE), &mode) != 0;
#else
    return isatty(STDOUT_FILENO) != 0;
#endif
}

unsigned detect_terminal_width() {
    if (const auto* columns = std::getenv("COLUMNS")) {
        char* end = nullptr;
        const long parsed = std::strtol(columns, &end, 10);
        if (end != columns && parsed >= 20 && parsed <= 200)
            return static_cast<unsigned>(parsed);
    }
#if defined(_WIN32)
    CONSOLE_SCREEN_BUFFER_INFO info{};
    if (GetConsoleScreenBufferInfo(GetStdHandle(STD_OUTPUT_HANDLE), &info) &&
        info.srWindow.Right >= info.srWindow.Left)
        return std::clamp<unsigned>(
            static_cast<unsigned>(info.srWindow.Right - info.srWindow.Left + 1),
            20, 200);
#else
    winsize window{};
    if (isatty(STDOUT_FILENO) && ioctl(STDOUT_FILENO, TIOCGWINSZ, &window) == 0 &&
        window.ws_col != 0)
        return std::clamp<unsigned>(window.ws_col, 20, 200);
#endif
    return 80;
}

bool detect_color(std::string_view requested) {
    if (requested == "never") return false;
    if (requested == "always") return true;
    if (!stdout_is_tty()) return false;
    if (std::getenv("NO_COLOR")) return false;
    if (const auto* term = std::getenv("TERM");
        term && std::string_view(term) == "dumb")
        return false;
#if defined(_WIN32)
    DWORD mode = 0;
    if (!GetConsoleMode(GetStdHandle(STD_OUTPUT_HANDLE), &mode) ||
        (mode & ENABLE_VIRTUAL_TERMINAL_PROCESSING) == 0)
        return false;
#endif
    return true;
}

bool detect_unicode(std::string_view requested) {
    if (requested == "never") return false;
    if (requested == "always") return true;
    if (!stdout_is_tty()) return false;
    auto has_utf8 = [](const char* value) {
        if (!value) return false;
        std::string lowered(value);
        for (auto& c : lowered)
            if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + ('a' - 'A'));
        return lowered.find("utf-8") != std::string::npos ||
               lowered.find("utf8") != std::string::npos;
    };
    if (has_utf8(std::getenv("LC_ALL")) || has_utf8(std::getenv("LC_CTYPE")) ||
        has_utf8(std::getenv("LANG")))
        return true;
#if defined(_WIN32)
    return GetConsoleOutputCP() == CP_UTF8;
#else
    return false;
#endif
}

Block banner_identity_block(const PoolTelemetrySnapshot& snapshot,
                           const Options& options) {
    // Approved TST text mark shared visually with TST Miner (BRAND-001 grid):
    // no triangle, star or pictorial emblem. ASCII/narrow modes use the plain
    // product line, matching TST Miner's fallback.
    const std::string dot = options.unicode ? " \u00b7 " : " - ";
    constexpr std::array<std::string_view, 3> mark{
        "\u2580\u2580\u2588\u2580\u2580 \u2588\u2580\u2580\u2580  \u2580\u2580\u2588\u2580\u2580",
        "  \u2588   \u2580\u2580\u2580\u2580\u2588   \u2588  ",
        "  \u2580    \u2580\u2580\u2580\u2580   \u2580  "};
    const std::string product = "TST Swap MicroPool";
    const std::string version = "version 0.1.0";
    const std::string mocha = "Mocha console";
    Block out;
    if (options.unicode && options.width >= 44) {
        out.push_back(Line{{" ", c_text}, {std::string(mark[0]), c_blue}, {"   ", c_text},
                           {product, c_blue}});
        out.push_back(Line{{" ", c_text}, {std::string(mark[1]), c_blue}, {"   ", c_text},
                           {version, c_overlay}});
        out.push_back(Line{{" ", c_text}, {std::string(mark[2]), c_blue}, {"   ", c_text},
                           {mocha, c_overlay}, {dot, c_surface},
                           {mode_label(snapshot), mode_color(snapshot)}});
    } else if (options.unicode && options.width >= 24) {
        for (const auto row : mark)
            out.push_back(Line{{" ", c_text}, {std::string(row), c_blue}});
        if (options.width >= 36) {
            out.push_back(Line{{" ", c_text}, {product, c_blue}, {dot, c_surface},
                               {mocha, c_overlay}});
        } else {
            out.push_back(Line{{" ", c_text}, {product, c_blue}});
            out.push_back(Line{{" ", c_text}, {mocha, c_overlay}, {dot, c_surface},
                               {mode_label(snapshot), mode_color(snapshot)}});
        }
    } else if (options.width >= 36) {
        out.push_back(Line{{" ", c_text}, {product, c_blue}, {dot, c_surface},
                           {mocha, c_overlay}, {dot, c_surface},
                           {mode_label(snapshot), mode_color(snapshot)}});
    } else {
        out.push_back(Line{{" ", c_text}, {product, c_blue}});
        out.push_back(Line{{" ", c_text}, {mocha, c_overlay}, {dot, c_surface},
                           {mode_label(snapshot), mode_color(snapshot)}});
    }
    out.push_back(Line{});
    return out;
}

std::string default_preferences_path() {
    if (const auto* env = std::getenv("TST_MICROPOOL_PREFERENCES"); env && *env)
        return env;
    if (const auto* xdg = std::getenv("XDG_CONFIG_HOME"); xdg && *xdg)
        return (std::filesystem::path(xdg) / "tst-swap-micropool" /
                "preferences.json").string();
#if defined(_WIN32)
    if (const auto* local = std::getenv("LOCALAPPDATA"); local && *local)
        return (std::filesystem::path(local) / "tst-swap-micropool" /
                "preferences.json").string();
#endif
    if (const auto* home = std::getenv("HOME"); home && *home)
        return (std::filesystem::path(home) / ".config" / "tst-swap-micropool" /
                "preferences.json").string();
    return "micropool-console-preferences.json";
}

bool load_console_preferences(const std::string& path, Options& options,
                              std::string& error) {
    error.clear();
    if (path.empty()) {
        error = "preferences path is empty";
        return false;
    }
    std::error_code ec;
    if (!std::filesystem::exists(path, ec)) return true;
    std::ifstream input(path, std::ios::binary);
    if (!input) {
        error = "preferences file is not readable: " + path;
        return false;
    }
    std::ostringstream buffer;
    buffer << input.rdbuf();
    const std::string text = buffer.str();
    if (text.size() > 64 * 1024) {
        error = "preferences file exceeds 64 KiB bound";
        return false;
    }
    yyjson_doc* doc = yyjson_read(text.data(), text.size(), 0);
    if (!doc) {
        error = "invalid preferences JSON: " + path;
        return false;
    }
    yyjson_val* root = yyjson_doc_get_root(doc);
    if (!root || !yyjson_is_obj(root)) {
        yyjson_doc_free(doc);
        error = "preferences JSON root must be an object";
        return false;
    }
    static constexpr std::string_view allowed[] = {
        "schema_version", "verbosity", "compact", "accepted_notifications",
        "job_notifications"};
    yyjson_obj_iter iter;
    yyjson_obj_iter_init(root, &iter);
    while (yyjson_val* key = yyjson_obj_iter_next(&iter)) {
        const std::string_view name(yyjson_get_str(key), yyjson_get_len(key));
        bool known = false;
        for (const auto candidate : allowed)
            if (candidate == name) known = true;
        if (!known) {
            yyjson_doc_free(doc);
            error = "unknown preferences field: " + std::string(name);
            return false;
        }
    }
    auto fail = [&](std::string message) {
        yyjson_doc_free(doc);
        error = std::move(message);
        return false;
    };
    yyjson_val* version = yyjson_obj_get(root, "schema_version");
    if (!version || !yyjson_is_int(version) || yyjson_get_uint(version) != 1)
        return fail("preferences schema_version must be 1");
    Options loaded = options;
    if (yyjson_val* value = yyjson_obj_get(root, "verbosity")) {
        if (!yyjson_is_str(value)) return fail("preferences verbosity must be a string");
        const std::string_view mode(yyjson_get_str(value), yyjson_get_len(value));
        if (mode == "quiet") loaded.verbosity = 0;
        else if (mode == "normal") loaded.verbosity = 1;
        else if (mode == "verbose") loaded.verbosity = 2;
        else return fail("preferences verbosity must be quiet, normal or verbose");
    }
    if (yyjson_val* value = yyjson_obj_get(root, "compact")) {
        if (!yyjson_is_bool(value)) return fail("preferences compact must be a boolean");
        loaded.compact = yyjson_get_bool(value);
    }
    if (yyjson_val* value = yyjson_obj_get(root, "accepted_notifications")) {
        if (!yyjson_is_bool(value))
            return fail("preferences accepted_notifications must be a boolean");
        loaded.accepted_notifications = yyjson_get_bool(value);
    }
    if (yyjson_val* value = yyjson_obj_get(root, "job_notifications")) {
        if (!yyjson_is_bool(value))
            return fail("preferences job_notifications must be a boolean");
        loaded.job_notifications = yyjson_get_bool(value);
    }
    yyjson_doc_free(doc);
    options = loaded;
    return true;
}

bool save_console_preferences(const std::string& path, const Options& options,
                              std::string& error) {
    error.clear();
    if (path.empty()) {
        error = "preferences path is empty";
        return false;
    }
    const std::filesystem::path target(path);
    const auto parent = target.parent_path();
    if (!parent.empty()) {
        std::error_code ec;
        std::filesystem::create_directories(parent, ec);
        if (ec) {
            error = "cannot create preferences directory: " + parent.string();
            return false;
        }
    }
    const char* verbosity = options.verbosity <= 0 ? "quiet"
                            : options.verbosity == 1 ? "normal"
                            : "verbose";
    std::ostringstream out;
    out << "{\n"
        << "  \"schema_version\": 1,\n"
        << "  \"verbosity\": \"" << verbosity << "\",\n"
        << "  \"compact\": " << (options.compact ? "true" : "false") << ",\n"
        << "  \"accepted_notifications\": "
        << (options.accepted_notifications ? "true" : "false") << ",\n"
        << "  \"job_notifications\": "
        << (options.job_notifications ? "true" : "false") << "\n"
        << "}\n";
    const std::string payload = out.str();
    const std::string temp = path + ".tmp";
    {
        std::ofstream file(temp, std::ios::binary | std::ios::trunc);
        if (!file) {
            error = "cannot write temporary preferences file: " + temp;
            return false;
        }
        file.write(payload.data(), static_cast<std::streamsize>(payload.size()));
        if (!file) {
            error = "failed writing temporary preferences file: " + temp;
            return false;
        }
    }
#if !defined(_WIN32)
    (void)::chmod(temp.c_str(), S_IRUSR | S_IWUSR);
#endif
#if defined(_WIN32)
    if (!MoveFileExA(temp.c_str(), path.c_str(),
                     MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        error = "cannot replace preferences file: " + path;
        (void)std::remove(temp.c_str());
        return false;
    }
#else
    if (std::rename(temp.c_str(), path.c_str()) != 0) {
        error = "cannot replace preferences file: " + path;
        (void)std::remove(temp.c_str());
        return false;
    }
#endif
    return true;
}

std::string render_banner(const PoolTelemetrySnapshot& snapshot, const Options& options) {
    Block block = banner_identity_block(snapshot, options);
    Panel p(options.width, options.unicode, 12);
    p.field("State", snapshot.process_active ? "Running" : "Stopped",
            snapshot.process_active ? c_green : c_overlay);
    p.field("Mode", mode_label(snapshot) + " - " + mode_detail(snapshot),
            mode_color(snapshot));
    p.field("Endpoint", snapshot.bind_address + ":" + std::to_string(snapshot.port),
            c_text);
    p.field("Template", snapshot.template_source, c_overlay);
    p.field("Persistence", snapshot.persistence.enabled
                               ? (snapshot.persistence.healthy ? "healthy" : "UNHEALTHY")
                               : "disabled (ephemeral)",
            !snapshot.persistence.enabled
                ? c_yellow
                : (snapshot.persistence.healthy ? c_green : c_red));
    p.field("Notice", mode_notice(snapshot, "local read-only monitor"),
            mode_color(snapshot));
    p.rule();
    auto fields = p.take();
    block.insert(block.end(), fields.begin(), fields.end());
    return render_block(block, options);
}

std::string render_summary(const PoolTelemetrySnapshot& snapshot, const Options& options,
                           const RenderState& state) {
    return render_block(summary_block(snapshot, options, state), options);
}

std::string render_panel(char key, const PoolTelemetrySnapshot& snapshot,
                         const Options& options, const RenderState& state) {
    const char normalized = static_cast<char>(
        std::toupper(static_cast<unsigned char>(key)));
    Block block;
    switch (normalized) {
    case 'H': block = panel_overview(snapshot, options, state); break;
    case 'S': block = panel_shares(snapshot, options); break;
    case 'B': block = panel_blocks(snapshot, options, state); break;
    case 'N': block = panel_network(snapshot, options); break;
    case 'P': block = panel_persistence(snapshot, options); break;
    case '?': block = panel_help(options); break;
    default: {
        Panel p(options.width, options.unicode, 13);
        p.header("Panel", "unknown");
        p.field("Key", std::string(1, normalized) + " is not a monitor panel", c_red);
        p.field("Keys", "H S B N P ?", c_overlay);
        p.rule();
        block = p.take();
        break;
    }
    }
    return render_block(block, options);
}

void EventTracker::prime(const PoolTelemetrySnapshot& s) {
    initialized_ = true;
    accepted_shares_ = s.pool.accepted_shares;
    rejected_shares_ = s.pool.rejected_shares;
    stale_shares_ = s.pool.stale_shares;
    duplicate_submissions_ = s.pool.duplicate_submissions;
    mismatched_submissions_ = s.pool.mismatched_submissions;
    jobs_issued_ = s.pool.jobs_issued;
    daemon_state_ = s.daemon.present ? s.daemon.state : "not_attached";
    daemon_error_ = s.daemon.present ? s.daemon.last_error : std::string{};
    persistence_enabled_ = s.persistence.enabled;
    persistence_healthy_ = s.persistence.healthy;
    mining_pause_reason_ = s.persistence.mining_pause_reason;
    block_states_.clear();
    for (const auto& c : s.blocks.candidates)
        block_states_.push_back(fmt_uint(c.admission_sequence) + ":" + c.state);
}

std::vector<std::string> EventTracker::diff(const PoolTelemetrySnapshot& s,
                                            const Options& options,
                                            const std::string& timestamp) {
    if (!initialized_) {
        prime(s);
        return {};
    }
    std::vector<std::string> lines;
    auto emit = [&](std::string_view kind, std::string_view detail, std::string_view rgb) {
        (void)rgb;
        std::ostringstream out;
        out << timestamp << "  " << kind;
        if (kind.size() < 10) out << std::string(10 - kind.size(), ' ');
        out << ' ' << detail;
        lines.push_back(out.str());
    };
    if (s.pool.rejected_shares > rejected_shares_) {
        emit("REJECT", "rejected shares " + fmt_uint(rejected_shares_ + 1) + "-" +
                           fmt_uint(s.pool.rejected_shares) + " (pool-verified)", c_red);
    }
    if (s.pool.stale_shares > stale_shares_) {
        emit("STALE", "stale shares " + fmt_uint(stale_shares_ + 1) + "-" +
                          fmt_uint(s.pool.stale_shares), c_yellow);
    }
    if (s.pool.duplicate_submissions > duplicate_submissions_) {
        emit("DUP", "duplicate submissions " + fmt_uint(s.pool.duplicate_submissions),
             c_overlay);
    }
    if (s.pool.mismatched_submissions > mismatched_submissions_) {
        emit("MISMATCH", "mismatched submissions " +
                             fmt_uint(s.pool.mismatched_submissions), c_yellow);
    }
    if (options.accepted_notifications && s.pool.accepted_shares > accepted_shares_) {
        emit("ACCEPT", "accepted share #" + fmt_uint(s.pool.accepted_shares) +
                           " (pool-verified)", c_green);
    }
    if (options.job_notifications && s.pool.jobs_issued > jobs_issued_) {
        emit("JOB", "jobs issued " + fmt_uint(s.pool.jobs_issued), c_sapphire);
    }
    const std::string daemon_state = s.daemon.present ? s.daemon.state : "not_attached";
    if (daemon_state != daemon_state_) {
        emit("NET", s.daemon.present
                        ? ("daemon " + daemon_state +
                           (s.daemon.observed_height
                                ? " at height " + fmt_uint(*s.daemon.observed_height)
                                : std::string{}))
                        : "template source " + s.template_source,
             c_sky);
        daemon_state_ = daemon_state;
    }
    const std::string daemon_error = s.daemon.present ? s.daemon.last_error : std::string{};
    if (daemon_error != daemon_error_ && !daemon_error.empty()) {
        emit("NET", "daemon error: " + daemon_error, c_red);
        daemon_error_ = daemon_error;
    } else if (daemon_error.empty()) {
        daemon_error_.clear();
    }
    if (s.persistence.enabled != persistence_enabled_) {
        emit("STORAGE", s.persistence.enabled ? "persistence enabled"
                                              : "persistence disabled", c_teal);
        persistence_enabled_ = s.persistence.enabled;
    }
    if (s.persistence.enabled && s.persistence.healthy != persistence_healthy_) {
        emit("STORAGE", s.persistence.healthy ? "persistence recovered"
                                              : "persistence UNHEALTHY", c_teal);
        persistence_healthy_ = s.persistence.healthy;
    }
    if (s.persistence.mining_pause_reason != mining_pause_reason_) {
        emit("STORAGE", s.persistence.mining_pause_reason.empty()
                            ? "mining resumed"
                            : "mining paused: " + s.persistence.mining_pause_reason,
             c_yellow);
        mining_pause_reason_ = s.persistence.mining_pause_reason;
    }
    for (const auto& c : s.blocks.candidates) {
        const std::string marker = fmt_uint(c.admission_sequence) + ":" + c.state;
        if (std::find(block_states_.begin(), block_states_.end(), marker) ==
            block_states_.end()) {
            emit("BLOCK", "height " + fmt_uint(c.height) + " " + c.state +
                              " confirmations " + fmt_uint(c.confirmations) +
                              (c.matured ? " matured" : ""),
                 block_state_color(c.state));
            bool replaced = false;
            for (auto& known : block_states_) {
                if (known.rfind(fmt_uint(c.admission_sequence) + ":", 0) == 0) {
                    known = marker;
                    replaced = true;
                    break;
                }
            }
            if (!replaced) block_states_.push_back(marker);
        }
    }
    accepted_shares_ = s.pool.accepted_shares;
    rejected_shares_ = s.pool.rejected_shares;
    stale_shares_ = s.pool.stale_shares;
    duplicate_submissions_ = s.pool.duplicate_submissions;
    mismatched_submissions_ = s.pool.mismatched_submissions;
    jobs_issued_ = s.pool.jobs_issued;
    return lines;
}

std::string render_setup_screen(std::string_view state, const ServerConfig& config,
                                const std::string& path, const Options& options) {
    Panel p(options.width, options.unicode, 14);
    const bool live = config.live_isolated;
    const bool mainnet = config.mainnet;
    if (state == "welcome") {
        p.header("TST Swap MicroPool", "setup wizard");
        p.field("Scope", "Mocha console configuration wizard", c_text);
        p.line("This wizard only validates and writes a local JSON configuration. "
               "It never starts a server, opens a listener or contacts a daemon, "
               "and it never stores private keys or seed words.");
        p.blank();
        p.field("Mode", "1) mock/test  2) live-isolated (testnet/fakechain)  "
                        "3) mainnet (explicit opt-in)", c_overlay);
        p.field("Safety", "Loopback is the safe default; private LAN needs explicit "
                          "opt-in; mainnet needs explicit opt-in and durable persistence",
                c_yellow);
        p.field("Target", path.empty() ? "micropool-config.json" : path, c_overlay);
        p.rule();
        return render_block(p.take(), options);
    }
    if (state == "review") {
        p.header("TST Swap MicroPool", "setup review");
        p.field("Mode", mainnet
                             ? "MAINNET (self-hosted solo pool, explicit opt-in)"
                             : (live ? "LIVE-ISOLATED (testnet/fakechain only)"
                                     : "mock/test (offline fixtures or mock RPC)"),
                mainnet ? c_green : (live ? c_peach : c_yellow));
        if (mainnet || live) {
            p.field("Daemon", config.daemon_rpc_host + ":" +
                                  std::to_string(config.daemon_rpc_port), c_text);
            p.field("Nettype", config.daemon_expected_nettype, c_sky);
            p.field("Wallet", redacted_value(!config.daemon_wallet_address.empty()),
                    c_overlay);
            if (live)
                p.field("Single node", config.daemon_single_node ? "yes" : "no", c_overlay);
            p.field("Submit blocks", config.live_submit_blocks
                                         ? (mainnet
                                                ? "mainnet opt-in (durable reconciliation)"
                                                : "isolated opt-in (testnet/fakechain only)")
                                         : "disabled (read-only)",
                    config.live_submit_blocks ? (mainnet ? c_green : c_peach) : c_green);
            if (mainnet) {
                p.field("Listen", config.bind_address + ":" +
                                      std::to_string(config.port) +
                                      (config.allow_private_lan
                                           ? " (deliberate private LAN)"
                                           : " (loopback only)"),
                        c_text);
            }
        } else {
            p.field("Template source",
                    config.mock_rpc_port != 0
                        ? "loopback mock RPC " + config.mock_rpc_host + ":" +
                              std::to_string(config.mock_rpc_port)
                        : "fixture " + config.fixture_dir + "/swap-mainnet-" +
                              std::to_string(config.fixture_height),
                    c_text);
            if (config.mock_rpc_port != 0)
                p.field("Mock wallet label",
                        redacted_value(!config.mock_rpc_wallet_address.empty()),
                        c_overlay);
        }
        p.field("Persistence", config.persistence_enabled
                                   ? ("enabled (" + config.persistence_database_path + ")")
                                   : "disabled (ephemeral)",
                config.persistence_enabled ? c_green : c_yellow);
        p.field("Log level", std::string(describe(config.log_level)), c_overlay);
        p.field("Snapshot", config.telemetry_snapshot_path.empty()
                               ? "disabled"
                               : config.telemetry_snapshot_path + " every " +
                                     std::to_string(config.telemetry_snapshot_interval_ms) +
                                     " ms",
                c_teal);
        p.field("Target", path.empty() ? "micropool-config.json" : path, c_overlay);
        p.field("Notice", mainnet
                              ? "No server, miner or daemon connection is started; "
                                "verify daemon nettype and backups before cutover"
                              : "No server, miner, lease or daemon connection is started",
                c_yellow);
        p.rule();
        return render_block(p.take(), options);
    }
    if (state == "success") {
        p.header("TST Swap MicroPool", "setup complete", c_green);
        p.field("Saved", path.empty() ? "micropool-config.json" : path, c_green);
        p.field("Next", "mp-micropool-server --config " +
                            (path.empty() ? std::string("micropool-config.json") : path),
                c_sapphire);
        if (!config.telemetry_snapshot_path.empty()) {
            p.field("Monitor", "mp-micropool-console --snapshot " +
                                   config.telemetry_snapshot_path,
                    c_sapphire);
        }
        p.field("Notice", "Configuration only; starting the server remains an "
                          "explicit operator action", c_yellow);
        p.rule();
        return render_block(p.take(), options);
    }
    if (state == "cancel") {
        p.header("TST Swap MicroPool", "setup cancelled", c_yellow);
        p.field("Cancelled", "No file was written; existing configuration untouched",
                c_yellow);
        p.rule();
        return render_block(p.take(), options);
    }
    p.header("TST Swap MicroPool", "setup");
    p.field("State", std::string(state), c_overlay);
    p.rule();
    return render_block(p.take(), options);
}

namespace {

bool read_answer(std::istream& input, std::ostream& output, const std::string& prompt,
                 std::string& value, const Options& options) {
    if (options.color) output << "\033[38;2;" << c_mauve << "m" << prompt << "\033[0m ";
    else output << prompt << ' ';
    output.flush();
    value.clear();
    if (!std::getline(input, value)) return false;
    while (!value.empty() && (value.back() == '\r' || value.back() == '\n')) value.pop_back();
    return true;
}

std::string trim_copy(std::string text) {
    const auto not_space = [](unsigned char c) { return !std::isspace(c); };
    text.erase(text.begin(), std::find_if(text.begin(), text.end(), not_space));
    text.erase(std::find_if(text.rbegin(), text.rend(), not_space).base(), text.end());
    return text;
}

bool ask_yes_no(std::istream& input, std::ostream& output, const std::string& prompt,
                bool fallback, bool& answer, const Options& options) {
    std::string value;
    if (!read_answer(input, output, prompt, value, options)) return false;
    const std::string trimmed = trim_copy(value);
    if (trimmed.empty()) {
        answer = fallback;
        return true;
    }
    const char c = static_cast<char>(
        std::tolower(static_cast<unsigned char>(trimmed.front())));
    if (c == 'y') { answer = true; return true; }
    if (c == 'n') { answer = false; return true; }
    answer = fallback;
    return true;
}

bool ask_text(std::istream& input, std::ostream& output, const std::string& prompt,
              const std::string& fallback, std::string& answer, const Options& options) {
    std::string value;
    if (!read_answer(input, output, prompt, value, options)) return false;
    answer = trim_copy(value);
    if (answer.empty()) answer = fallback;
    return true;
}

} // namespace

SetupWizardResult run_setup_wizard(std::istream& input, std::ostream& output,
                                   const std::string& default_path,
                                   const ServerConfig& defaults,
                                   const Options& options) {
    SetupWizardResult result;
    result.config = defaults;
    result.path = default_path.empty() ? "micropool-config.json" : default_path;
    output << render_setup_screen("welcome", result.config, result.path, options);
    std::string value;
    if (!ask_text(input, output, "Mode [1=mock, 2=live-isolated, 3=mainnet] (1):", "1",
                  value, options)) {
        result.cancelled = true;
        return result;
    }
    std::string mode = trim_copy(value);
    if (mode == "q" || mode == "cancel" || mode == "quit") {
        result.cancelled = true;
        output << render_setup_screen("cancel", result.config, result.path, options);
        return result;
    }
    const bool mainnet = mode == "3" || mode == "mainnet" || mode == "main";
    const bool live = mode == "2" || mode == "live" || mode == "live-isolated" ||
                      mode == "live_isolated";
    if (!mainnet && !live && mode != "1" && mode != "mock" && mode != "mock-mode") {
        result.error = "mode must be 1 (mock), 2 (live-isolated) or 3 (mainnet)";
        return result;
    }
    result.config.mock_mode = !live && !mainnet;
    result.config.live_isolated = live;
    result.config.mainnet = mainnet;
    result.config.allow_private_lan = false;
    if (mainnet) {
        if (!ask_text(input, output, "Daemon RPC host (127.0.0.1):", "127.0.0.1",
                      value, options)) {
            result.cancelled = true;
            return result;
        }
        result.config.daemon_rpc_host = trim_copy(value);
        if (!is_loopback_ipv4(result.config.daemon_rpc_host)) {
            result.error = "daemon host must be a literal IPv4 loopback address";
            return result;
        }
        if (!ask_text(input, output, "Daemon RPC port (19950):", "19950", value,
                      options)) {
            result.cancelled = true;
            return result;
        }
        {
            std::istringstream port_stream(trim_copy(value));
            std::uint32_t port = 0;
            port_stream >> port;
            if (!port_stream || port == 0 || port > 65535) {
                result.error = "daemon RPC port is invalid";
                return result;
            }
            result.config.daemon_rpc_port = static_cast<std::uint16_t>(port);
        }
        result.config.daemon_expected_nettype = "mainnet";
        result.config.daemon_single_node = false;
        if (!ask_text(input, output,
                      "Public mainnet wallet address (not a private key):", "", value,
                      options) || trim_copy(value).empty()) {
            result.error = "a public daemon wallet address is required for mainnet";
            return result;
        }
        result.config.daemon_wallet_address = trim_copy(value);
        bool submit = true;
        if (!ask_yes_no(input, output,
                        "Enable mainnet block submission? [Y/n] (durable persistence):",
                        true, submit, options)) {
            result.cancelled = true;
            return result;
        }
        result.config.live_submit_blocks = submit;
        result.config.persistence_enabled = true;
        result.config.persistence_database_mode =
            PersistenceDatabaseMode::open_or_create;
        if (!ask_text(input, output,
                      "Listening bind address (127.0.0.1; RFC1918 private LAN needs "
                      "confirmation):", "127.0.0.1", value, options)) {
            result.cancelled = true;
            return result;
        }
        result.config.bind_address = trim_copy(value);
        if (result.config.bind_address.empty()) result.config.bind_address = "127.0.0.1";
        if (!is_loopback_ipv4(result.config.bind_address)) {
            bool allow_lan = false;
            if (!ask_yes_no(input, output,
                            "Expose the listening port on this private LAN? [y/N]:",
                            false, allow_lan, options)) {
                result.cancelled = true;
                return result;
            }
            if (!allow_lan || !is_private_lan_ipv4(result.config.bind_address)) {
                result.error = "mainnet bind address must be loopback or a deliberate "
                               "RFC1918 private LAN address";
                return result;
            }
            result.config.allow_private_lan = true;
        }
        if (!ask_text(input, output, "Listening port (14650):", "14650", value,
                      options)) {
            result.cancelled = true;
            return result;
        }
        {
            std::istringstream port_stream(trim_copy(value));
            std::uint32_t port = 0;
            port_stream >> port;
            if (!port_stream || port == 0 || port > 65535) {
                result.error = "mainnet listening port must be 1..65535";
                return result;
            }
            result.config.port = static_cast<std::uint16_t>(port);
        }
    } else if (live) {
        if (!ask_text(input, output, "Daemon RPC host (127.0.0.1):", "127.0.0.1", value, options)) {
            result.cancelled = true;
            return result;
        }
        result.config.daemon_rpc_host = trim_copy(value);
        if (!is_loopback_ipv4(result.config.daemon_rpc_host)) {
            result.error = "daemon host must be a literal IPv4 loopback address";
            return result;
        }
        if (!ask_text(input, output, "Daemon RPC port (non-default):", "", value, options) ||
            trim_copy(value).empty()) {
            result.error = "a nonzero non-default daemon RPC port is required";
            return result;
        }
        {
            std::istringstream port_stream(trim_copy(value));
            std::uint32_t port = 0;
            port_stream >> port;
            if (!port_stream || port == 0 || port > 65535) {
                result.error = "daemon RPC port is invalid";
                return result;
            }
            result.config.daemon_rpc_port = static_cast<std::uint16_t>(port);
        }
        if (!ask_text(input, output, "Expected nettype [testnet/fakechain] (fakechain):",
                      "fakechain", value, options)) {
            result.cancelled = true;
            return result;
        }
        result.config.daemon_expected_nettype = trim_copy(value);
        if (!ask_text(input, output, "Public testnet wallet address (not a private key):",
                      "", value, options) || trim_copy(value).empty()) {
            result.error = "a public daemon wallet address is required for live-isolated";
            return result;
        }
        result.config.daemon_wallet_address = trim_copy(value);
        bool single = false;
        if (!ask_yes_no(input, output, "Isolated single-node daemon? [y/N]:", false, single,
                        options)) {
            result.cancelled = true;
            return result;
        }
        result.config.daemon_single_node = single;
        bool submit = false;
        if (!ask_yes_no(input, output,
                        "Enable isolated block submission? [y/N] (requires persistence):",
                        false, submit, options)) {
            result.cancelled = true;
            return result;
        }
        result.config.live_submit_blocks = submit;
        if (submit) {
            result.config.mock_mode = false;
            result.config.live_isolated = true;
            result.config.persistence_enabled = true;
            result.config.persistence_database_mode = PersistenceDatabaseMode::open_or_create;
        }
    } else {
        if (!ask_text(input, output, "Fixture height (16276122):", "16276122", value, options)) {
            result.cancelled = true;
            return result;
        }
        {
            std::istringstream height_stream(trim_copy(value));
            std::uint64_t height = 0;
            height_stream >> height;
            if (!height_stream || height == 0) {
                result.error = "fixture height must be positive";
                return result;
            }
            result.config.fixture_height = height;
        }
        if (!ask_text(input, output, "Mock RPC port (0 = fixture template source):", "0",
                      value, options)) {
            result.cancelled = true;
            return result;
        }
        {
            std::istringstream port_stream(trim_copy(value));
            std::uint32_t port = 0;
            port_stream >> port;
            if (!port_stream || port > 65535) {
                result.error = "mock RPC port is invalid";
                return result;
            }
            result.config.mock_rpc_port = static_cast<std::uint16_t>(port);
        }
        if (result.config.mock_rpc_port != 0) {
            if (!ask_text(input, output, "Mock wallet label (never a real wallet):",
                          "mock-wallet", value, options)) {
                result.cancelled = true;
                return result;
            }
            result.config.mock_rpc_wallet_address = trim_copy(value);
        }
        result.config.live_submit_blocks = false;
    }
    if (!result.config.persistence_enabled) {
        bool persistence = false;
        if (!ask_yes_no(input, output, "Enable durable SQLite persistence? [y/N]:", false,
                        persistence, options)) {
            result.cancelled = true;
            return result;
        }
        result.config.persistence_enabled = persistence;
    }
    if (result.config.persistence_enabled) {
        if (!ask_text(input, output, "Persistence database path (micropool.db):",
                      "micropool.db", value, options)) {
            result.cancelled = true;
            return result;
        }
        result.config.persistence_database_path = trim_copy(value);
    }
    if (!ask_text(input, output, "Log level [off/error/warn/info/debug] (warn):", "warn",
                  value, options)) {
        result.cancelled = true;
        return result;
    }
    value = trim_copy(value);
    if (value == "off") result.config.log_level = LogLevel::off;
    else if (value == "error") result.config.log_level = LogLevel::error;
    else if (value == "warn") result.config.log_level = LogLevel::warn;
    else if (value == "info") result.config.log_level = LogLevel::info;
    else if (value == "debug") result.config.log_level = LogLevel::debug;
    else {
        result.error = "log level must be off, error, warn, info or debug";
        return result;
    }
    if (!ask_text(input, output, "Local read-only telemetry snapshot path "
                                 "(micropool-telemetry.json; blank = disabled):",
                  "micropool-telemetry.json", value, options)) {
        result.cancelled = true;
        return result;
    }
    result.config.telemetry_snapshot_path = trim_copy(value);
    if (!result.config.telemetry_snapshot_path.empty()) {
        if (!ask_text(input, output, "Snapshot interval ms (1000):", "1000", value, options)) {
            result.cancelled = true;
            return result;
        }
        std::istringstream interval_stream(trim_copy(value));
        std::uint64_t interval = 0;
        interval_stream >> interval;
        if (!interval_stream || interval < 100 || interval > 3600000) {
            result.error = "snapshot interval must be between 100 and 3600000 ms";
            return result;
        }
        result.config.telemetry_snapshot_interval_ms = interval;
    }
    if (!ask_text(input, output, "Configuration output path (" + result.path + "):",
                  result.path, value, options)) {
        result.cancelled = true;
        return result;
    }
    if (!trim_copy(value).empty()) result.path = trim_copy(value);
    const auto validation = validate_server_config(result.config);
    if (!validation.ok) {
        result.error = validation.error;
        return result;
    }
    output << render_setup_screen("review", result.config, result.path, options);
    bool save = true;
    if (!ask_yes_no(input, output, "Save this configuration? [Y/n]:", true, save, options)) {
        result.cancelled = true;
        return result;
    }
    if (!save) {
        result.cancelled = true;
        output << render_setup_screen("cancel", result.config, result.path, options);
        return result;
    }
    if (!save_server_config_file(result.path, result.config, result.error)) return result;
    result.saved = true;
    output << render_setup_screen("success", result.config, result.path, options);
    return result;
}

} // namespace tst::micropool::console
