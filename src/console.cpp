// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Swap MicroPool contributors
// Catppuccin Mocha rendering conventions follow the published TST Miner
// Mocha 2.x console contract (docs/MOCHA-2.2.md, docs/MOCHA-2.3.md); this is
// an independent implementation for MicroPool with no shared runtime.
#include "tst/micropool/console.hpp"

#include "tst/micropool/config_file.hpp"
#include "tst/micropool/chain_rules.hpp"
#include "tst/micropool/graphrate.hpp"
#include "tst/micropool/version.hpp"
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
#include <span>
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


std::string line_text(const Line& line) {
    std::string out;
    for (const auto& span : line) out += span.text;
    return out;
}

unsigned line_width(const Line& line) {
    return static_cast<unsigned>(visible_width(line_text(line)));
}

std::vector<Line> wrap_line(const Line& line, unsigned width, bool unicode) {
    (void)unicode;
    if (width == 0) width = 1;
    if (line_width(line) <= width) return {line};
    struct Word { Line spans; };
    std::vector<Word> words;
    Line current;
    const auto flush = [&] {
        if (!current.empty()) {
            words.push_back({std::move(current)});
            current.clear();
        }
    };
    const auto append = [&](std::string_view piece, std::string_view rgb) {
        if (!current.empty() && current.back().rgb == rgb) current.back().text.append(piece);
        else current.push_back({std::string(piece), rgb});
    };
    for (const auto& span : line) {
        for (std::size_t i = 0; i < span.text.size();) {
            if (span.text[i] == ' ') {
                flush();
                while (i < span.text.size() && span.text[i] == ' ') ++i;
                continue;
            }
            const auto byte = static_cast<unsigned char>(span.text[i]);
            std::size_t bytes = 1;
            if ((byte & 0xe0) == 0xc0) bytes = 2;
            else if ((byte & 0xf0) == 0xe0) bytes = 3;
            else if ((byte & 0xf8) == 0xf0) bytes = 4;
            if (i + bytes > span.text.size()) bytes = 1;
            append(span.text.substr(i, bytes), span.rgb);
            i += bytes;
        }
    }
    flush();
    if (words.empty()) return {{}};
    std::vector<Line> rows;
    Line row;
    unsigned row_width = 0;
    const auto emit_row = [&] {
        if (!row.empty()) {
            rows.push_back(std::move(row));
            row.clear();
            row_width = 0;
        }
    };
    const auto append_word = [&](const Line& word) {
        for (const auto& span : word) {
            for (std::size_t i = 0; i < span.text.size();) {
                const auto byte = static_cast<unsigned char>(span.text[i]);
                std::size_t bytes = 1;
                if ((byte & 0xe0) == 0xc0) bytes = 2;
                else if ((byte & 0xf0) == 0xe0) bytes = 3;
                else if ((byte & 0xf8) == 0xf0) bytes = 4;
                if (i + bytes > span.text.size()) bytes = 1;
                if (row_width == width) emit_row();
                const auto piece = span.text.substr(i, bytes);
                if (!row.empty() && row.back().rgb == span.rgb) row.back().text.append(piece);
                else row.push_back({std::string(piece), span.rgb});
                ++row_width;
                i += bytes;
            }
        }
    };
    for (auto& word : words) {
        const auto word_width = line_width(word.spans);
        if (!row.empty() && row_width + 1 + word_width > width) emit_row();
        if (row.empty()) {
            if (word_width <= width) {
                row = std::move(word.spans);
                row_width = word_width;
            } else {
                append_word(word.spans);
                if (row_width == width) emit_row();
            }
        } else {
            if (!row.empty() && row.back().rgb == c_text) row.back().text += ' ';
            else row.push_back({" ", c_text});
            ++row_width;
            if (word_width <= width - row_width) {
                row.insert(row.end(), word.spans.begin(), word.spans.end());
                row_width += word_width;
            } else {
                append_word(word.spans);
            }
        }
    }
    emit_row();
    return rows.empty() ? std::vector<Line>{{}} : rows;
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
    if (width <= label_width + 4)
        return {{clip(label, width, unicode), label_rgb}};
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

// Same fixed columns as TST Miner's pool_display.cpp::rich_line.
std::string rich_event(std::string_view timestamp, std::string_view label,
                       std::string_view label_rgb, const Line& body, const Options& options,
                       unsigned label_column = 8) {
    const auto paint = [&](std::string_view value, std::string_view rgb) {
        return options.color ? "\033[38;2;" + std::string(rgb) + "m" +
            std::string(value) + "\033[0m" : std::string(value);
    };
    const bool narrow = options.width < 48;
    const auto name = clean(label, options.unicode);
    const auto stamp = clean(timestamp, options.unicode);
    const auto padding = static_cast<unsigned>(visible_width(name)) < label_column
        ? label_column - static_cast<unsigned>(visible_width(name)) : 0u;
    const std::string prefix = narrow ? name.substr(0, 6) + ": " : stamp + "  " +
        name + std::string(padding, ' ') + "  ";
    std::string out = narrow ? paint(prefix, label_rgb) : paint(stamp, c_overlay) + "  " +
        paint(name, label_rgb) + std::string(padding, ' ') + "  ";
    const auto indent = static_cast<unsigned>(visible_width(prefix));
    const unsigned available = options.width > indent + 4 ? options.width - indent : 4;
    Line sanitized;
    std::string plain;
    for (const auto& span : body) {
        sanitized.push_back({clean(span.text, options.unicode), span.rgb});
        plain += sanitized.back().text;
    }
    const auto rows = wrap_text(plain, available, options.unicode);
    std::size_t position = 0;
    for (std::size_t i = 0; i < rows.size(); ++i) {
        if (i) out += '\n' + std::string(indent, ' ');
        const auto start = plain.find(rows[i], position);
        if (start == std::string::npos) break;
        const auto end = start + rows[i].size();
        std::size_t span_start = 0;
        for (const auto& span : sanitized) {
            const auto span_end = span_start + span.text.size();
            const auto first = std::max(start, span_start);
            const auto last = std::min(end, span_end);
            if (first < last)
                out += paint(std::string_view(span.text).substr(first - span_start, last - first), span.rgb);
            span_start = span_end;
        }
        position = end;
    }
    return out;
}

std::string fmt_uint(std::uint64_t value) {
    return std::to_string(value);
}

// TST-UI-001 section 5: share and block counters are exact but grouped with
// commas from 10,000 upward; smaller values stay plain. Heights, difficulty and
// ports keep fmt_uint (exact digits, no grouping).
std::string fmt_count(std::uint64_t value) {
    const std::string digits = std::to_string(value);
    if (value < 10000) return digits;
    std::string out;
    out.reserve(digits.size() + digits.size() / 3);
    const std::size_t first = digits.size() % 3;
    for (std::size_t i = 0; i < digits.size(); ++i) {
        if (i > 0 && i >= first && (i - first) % 3 == 0) out += ',';
        out += digits[i];
    }
    return out;
}

std::string fmt_duration(std::uint64_t ms) {
    const std::uint64_t seconds = ms / 1000;
    std::ostringstream out;
    out << std::setfill('0') << std::setw(2) << seconds / 3600 << ':'
        << std::setw(2) << (seconds / 60) % 60 << ':' << std::setw(2) << seconds % 60;
    return out.str();
}

std::string fmt_rate(double value) {
    if (!std::isfinite(value) || value <= 0.0) return "N/A";
    std::ostringstream out;
    out << std::fixed << std::setprecision(2) << value << " g/s";
    return out.str();
}

std::string fmt_rate_optional(const std::optional<double>& value) {
    if (!value) return "N/A";
    return fmt_rate(*value);
}

std::string fmt_stale_pct(std::uint64_t accepted, std::uint64_t rejected,
                          std::uint64_t stale) {
    const std::uint64_t total = accepted + rejected + stale;
    if (total == 0) return "N/A";
    std::ostringstream out;
    out << std::fixed << std::setprecision(1)
        << 100.0 * static_cast<double>(stale) / static_cast<double>(total) << '%';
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
    if (!std::isfinite(value) || value <= 0.0L) return "N/A";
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
    out.network_rate = cuckaroo29s_network_graphrate(difficulty);
    out.network_rate_available =
        std::isfinite(out.network_rate) && out.network_rate > 0.0L;
    if (std::isfinite(s.estimated_graphrate_average) &&
        s.estimated_graphrate_average > 0.0) {
        out.block_seconds =
            cuckaroo29s_estimated_block_seconds(difficulty,
                                                s.estimated_graphrate_average);
        out.block_time_available =
            std::isfinite(out.block_seconds) && out.block_seconds > 0.0L;
    }
    return out;
}

std::optional<long double> block_reward_xwp(const PoolTelemetrySnapshot& s) {
    if (!s.blocks.block_reward_atomic) return std::nullopt;
    const long double reward =
        static_cast<long double>(*s.blocks.block_reward_atomic) /
        static_cast<long double>(swap_atomic_units_per_xwp);
    if (!std::isfinite(reward) || reward < 0.0L) return std::nullopt;
    return reward;
}

std::optional<long double> estimated_daily_reward_xwp(
    const PoolTelemetrySnapshot& s) {
    const auto reward = block_reward_xwp(s);
    if (!reward) return std::nullopt;
    const NetworkEstimate estimate = estimate_network(s);
    if (!estimate.block_time_available) return std::nullopt;
    const long double daily =
        86400.0L / estimate.block_seconds * *reward;
    if (!std::isfinite(daily) || daily < 0.0L) return std::nullopt;
    return daily;
}

std::string fmt_xwp(long double value) {
    if (!std::isfinite(value) || value < 0.0L) return "N/A";
    std::ostringstream out;
    out << std::fixed;
    if (value >= 0.01L) out << std::setprecision(2);
    else if (value >= 0.0001L) out << std::setprecision(4);
    else if (value >= 0.000001L) out << std::setprecision(6);
    else out << std::setprecision(8);
    out << static_cast<double>(value) << " XWP";
    return out.str();
}

std::optional<double> valid_effort_ratio(const std::optional<double>& ratio) {
    if (!ratio || !std::isfinite(*ratio) || *ratio < 0.0) return std::nullopt;
    return *ratio;
}

std::string fmt_effort_percent(double ratio) {
    if (!std::isfinite(ratio) || ratio < 0.0) return "N/A";
    const long double percent = static_cast<long double>(ratio) * 100.0L;
    if (percent > 0.0L && percent < 0.5L) return "<1%";
    std::ostringstream out;
    out << std::llround(percent) << '%';
    return out.str();
}

std::string_view effort_color(const std::optional<double>& ratio) {
    const auto valid = valid_effort_ratio(ratio);
    if (!valid) return c_overlay;
    if (*valid < 1.0) return c_green;
    if (*valid <= 2.0) return c_yellow;
    return c_red;
}

Line effort_line(const PoolTelemetrySnapshot& s, bool unicode) {
    const auto current = valid_effort_ratio(s.blocks.current_effort_ratio);
    const auto average = valid_effort_ratio(s.blocks.average_effort_ratio);
    if (!current && !average) return Line{{"N/A", c_overlay}};
    Line line;
    if (current) line.push_back({fmt_effort_percent(*current), effort_color(current)});
    else line.push_back({"N/A", c_overlay});
    line.push_back({unicode ? " \u00b7 " : " - ", c_overlay});
    line.push_back({"avg ", c_overlay});
    if (average) line.push_back({fmt_effort_percent(*average), effort_color(average)});
    else line.push_back({"N/A", c_overlay});
    return line;
}

std::string short_hash(const std::string& hash, bool unicode) {
    if (hash.empty()) return "N/A";
    if (hash.size() <= 16) return hash;
    return hash.substr(0, 12) + (unicode ? "\u2026" : "...");
}

std::string template_source_label(std::string_view source) {
    if (source == "fixture") return "Fixture";
    if (source == "mock_rpc_bridge") return "Mock RPC";
    if (source == "mainnet_bridge") return "Mainnet node";
    if (source == "live_isolated_bridge") return "Isolated node";
    if (source.empty()) return "not configured";
    return "configured source";
}

std::string mode_label(const PoolTelemetrySnapshot& snapshot) {
    if (snapshot.mainnet) return "MAINNET";
    if (snapshot.live_isolated) return "LIVE-ISOLATED";
    if (snapshot.mock) return "MOCK";
    return snapshot.mode.empty() ? "UNKNOWN" : snapshot.mode;
}

std::string_view mode_color(const PoolTelemetrySnapshot& snapshot) {
    if (snapshot.mainnet) return c_green;
    if (snapshot.live_isolated) return c_peach;
    return c_yellow;
}

std::string_view block_state_color(std::string_view state) {
    if (state == "confirmed" || state == "matured") return c_green;
    if (state == "accepted") return c_blue;
    if (state == "orphaned" || state == "rejected") return c_red;
    if (state == "unknown_outcome" || state == "submission_not_sent" ||
        state == "awaiting_eligibility" || state == "submission_pending") return c_yellow;
    if (state == "discovered" || state == "locally_verified" || state == "constructed")
        return c_sapphire;
    return c_text;
}

std::string block_event_status(std::string_view state, bool unicode) {
    const std::string check = unicode ? "\u2713 " : "[ok] ";
    if (state == "confirmed") return check + "Confirmed";
    if (state == "matured") return check + "Matured";
    if (state == "accepted") return "Daemon accepted";
    if (state == "rejected") return "Daemon rejected";
    if (state == "orphaned") return "Orphaned";
    if (state == "unknown_outcome") return "Outcome unknown";
    if (state == "submission_not_sent") return "Submission not sent";
    if (state == "submission_pending") return "Submission pending";
    if (state == "submission_attempted") return "Submission attempted";
    if (state == "awaiting_eligibility") return "Awaiting eligibility";
    if (state == "pending_durable_admission") return "Awaiting durable admission";
    if (state == "admitted") return "Candidate admitted";
    if (state == "discovered") return "Candidate discovered";
    if (state == "locally_verified") return "Candidate verified";
    if (state == "constructed") return "Candidate constructed";
    return std::string(state);
}

std::string_view daemon_state_color(std::string_view state, bool error) {
    if (error) return c_red;
    if (state == "ready") return c_green;
    if (state == "connecting" || state == "synchronizing") return c_sapphire;
    if (state == "degraded" || state == "unsynchronized") return c_yellow;
    if (state == "unavailable" || state == "disconnected") return c_red;
    return c_overlay;
}

// Presentation-only height synchronization color. The authoritative daemon
// synchronization predicate remains the bridge/server admission result; this
// helper only classifies the already-published snapshot for color feedback.
// A positive distance is "slightly behind" through five blocks and
// "substantially behind" above five blocks. target_height=0 is never treated as
// a behind distance; it is green only when the authoritative synchronized flag
// is true and neutral otherwise.
inline constexpr std::uint64_t kSlightlyBehindHeightBlocks = 5;

enum class HeightSyncTone { neutral, synchronized, slightly_behind, substantially_behind };

HeightSyncTone height_sync_tone(const PoolTelemetrySnapshot& s) {
    if (!s.daemon.present) return HeightSyncTone::neutral;
    if (s.daemon.daemon_offline || !s.daemon.connected) return HeightSyncTone::neutral;
    if (s.daemon.synchronized) return HeightSyncTone::synchronized;
    if (!s.daemon.status_fresh) return HeightSyncTone::neutral;
    if (!s.daemon.observed_height || !s.daemon.target_height) return HeightSyncTone::neutral;
    const auto observed = *s.daemon.observed_height;
    const auto target = *s.daemon.target_height;
    if (target == 0 || observed >= target) return HeightSyncTone::neutral;
    return target - observed <= kSlightlyBehindHeightBlocks
        ? HeightSyncTone::slightly_behind
        : HeightSyncTone::substantially_behind;
}

std::string_view height_color(const PoolTelemetrySnapshot& s) {
    switch (height_sync_tone(s)) {
    case HeightSyncTone::synchronized: return c_green;
    case HeightSyncTone::slightly_behind: return c_yellow;
    case HeightSyncTone::substantially_behind: return c_red;
    case HeightSyncTone::neutral: return c_overlay;
    }
    return c_overlay;
}

// Presentation-only RPC/daemon request latency bands. <=5 ms is healthy,
// >5 ms is elevated/temporary (yellow), and >=50 ms is a severe delay (red).
inline constexpr std::uint64_t kRpcLatencyElevatedNs = 5'000'000;
inline constexpr std::uint64_t kRpcLatencySevereNs = 50'000'000;

std::string_view rpc_latency_color(std::uint64_t ns) {
    if (ns >= kRpcLatencySevereNs) return c_red;
    if (ns > kRpcLatencyElevatedNs) return c_yellow;   // exactly 5 ms is still healthy
    return c_green;
}

std::string friendly_node_state(std::string_view state) {
    if (state == "unavailable") return "Unavailable";
    if (state == "error") return "Error";
    if (state == "fault") return "Fault";
    if (state.empty()) return "Unknown";
    return std::string(state);
}

struct NodeStatusView {
    std::string text;
    std::string_view rgb;
};

NodeStatusView node_status_view(const PoolTelemetrySnapshot& s) {
    if (!s.daemon.present) return {"Not attached", c_overlay};
    const auto& d = s.daemon;
    if (d.daemon_offline) return {"Offline", c_red};
    if (!d.connected) return {"Disconnected", c_red};
    if (d.state == "degraded") return {"Degraded", c_yellow};
    if (d.state == "reconnecting") return {"Reconnecting", c_yellow};
    if (d.state == "connecting") return {"Connecting", c_sapphire};
    if (d.state == "synchronizing") return {"Synchronizing", c_yellow};
    if (d.sync_reason == "daemon_offline") return {"Offline", c_red};
    if (d.sync_reason == "missing_peers") return {"Missing peers", c_yellow};
    if (d.sync_reason == "synchronizing") return {"Synchronizing", c_yellow};
    if (d.state == "unavailable" || d.state == "error" || d.state == "fault" ||
        d.sync_reason == "daemon_unavailable")
        return {friendly_node_state(d.state == "unavailable" ? d.state : "unavailable"), c_red};
    if (!d.synchronized) {
        return {"Not synchronized",
                height_sync_tone(s) == HeightSyncTone::substantially_behind
                    ? c_red : c_yellow};
    }
    return {"Synchronized", c_green};
}

Line brand_header_line(const PoolTelemetrySnapshot& snapshot, unsigned width,
                       bool unicode, std::string_view status = {},
                       std::string_view status_rgb = c_text) {
    const std::string dot = unicode ? " \u00b7 " : " - ";
    const std::string title = "TST Swap MicroPool";
    const std::string mode = clean(mode_label(snapshot), unicode);
    const std::string state = clean(status, unicode);
    const std::string label =
        title + dot + mode + (state.empty() ? std::string{} : dot + state);
    const unsigned label_width = static_cast<unsigned>(visible_width(label));
    if (width <= label_width + 4) {
        return {{clip(clean(label, unicode), width, unicode),
                 state.empty() ? mode_color(snapshot) : status_rgb}};
    }
    const std::string dash = unicode ? "\u2500" : "-";
    const unsigned left = 2;
    const unsigned right = width - left - label_width - 2;
    std::string left_text;
    std::string right_text;
    for (unsigned i = 0; i < left; ++i) left_text += dash;
    for (unsigned i = 0; i < right; ++i) right_text += dash;
    Line line{{left_text, c_surface},
              {" ", c_surface},
              {title, c_mauve},
              {dot, c_surface},
              {mode, mode_color(snapshot)}};
    if (!state.empty()) {
        line.push_back({dot, c_surface});
        line.push_back({state, status_rgb});
    }
    line.push_back({" ", c_surface});
    line.push_back({right_text, c_surface});
    return line;
}

std::string recovery_status_label(std::uint64_t status) {
    switch (status) {
    case 0: return "clean_start";
    case 1: return "interrupted_initialization";
    case 2: return "recovered_from_crash";
    case 3: return "database_corrupt";
    case 4: return "schema_mismatch";
    case 5: return "unsupported_schema_version";
    case 6: return "lock_contention";
    case 7: return "permission_denied";
    case 8: return "disk_full";
    case 9: return "io_error";
    case 10: return "open_mode_mismatch";
    case 11: return "storage_bound_exceeded";
    case 12: return "nonce_namespace_exhausted";
    case 13: return "nonce_namespace_inconsistent";
    case 14: return "configuration_invalid";
    case 15: return "unsafe_migration_refused";
    default: return "unknown(" + std::to_string(status) + ")";
    }
}

std::string lower_copy(std::string_view input) {
    std::string out(input);
    for (auto& c : out)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out;
}

struct RuntimeConditions {
    bool paused = false;
    std::string pause_reason;
    bool recovering = false;
    std::string recovery_reason;
    std::string persistence_recovery;
    std::string_view persistence_recovery_color = c_overlay;
};

RuntimeConditions runtime_conditions(const PoolTelemetrySnapshot& s, bool unicode = false) {
    RuntimeConditions out;
    if (s.pool.mining_paused || !s.pool.mining_pause_reason.empty() ||
        !s.persistence.mining_pause_reason.empty() ||
        s.persistence.storage_saturated_latch) {
        out.paused = true;
        if (!s.pool.mining_pause_reason.empty())
            out.pause_reason = clean(s.pool.mining_pause_reason, unicode);
        else if (!s.persistence.mining_pause_reason.empty())
            out.pause_reason = clean(s.persistence.mining_pause_reason, unicode);
        else if (s.persistence.storage_saturated_latch)
            out.pause_reason = "storage saturated";
        else
            out.pause_reason = "unspecified";
    }
    const std::string status = lower_copy(s.status);
    // Only a currently active recovery may replace the running status.
    // "recovered_from_crash" is a durable historical outcome and must not
    // label a healthy, already-running (or stopped) pool as RECOVERING.
    const bool active_status_recovery =
        status == "recovering" || status.rfind("recovering", 0) == 0 ||
        status.find("recovery in progress") != std::string::npos;
    if (s.process_active && active_status_recovery) {
        out.recovering = true;
        if (status != "recovering")
            out.recovery_reason = clean(s.status, unicode);
    }
    if (s.process_active && s.daemon.present) {
        const std::string daemon_state = lower_copy(s.daemon.state);
        if (daemon_state == "recovering" || daemon_state == "reconnecting" ||
            s.daemon.reconnecting) {
            out.recovering = true;
            if (out.recovery_reason.empty()) {
                out.recovery_reason = !s.daemon.last_error.empty()
                                          ? clean(s.daemon.last_error, unicode)
                                          : clean(s.daemon.state, unicode);
            }
        }
    }
    if (s.persistence.enabled && s.persistence.recovery_status != 0) {
        const std::string label = recovery_status_label(s.persistence.recovery_status);
        if (s.persistence.recovery_status == 1) {
            out.persistence_recovery = "interrupted initialization (historical)";
            out.persistence_recovery_color = c_yellow;
        } else if (s.persistence.recovery_status == 2) {
            out.persistence_recovery = "recovered from crash (historical)";
            out.persistence_recovery_color = c_yellow;
        } else {
            out.persistence_recovery = "RECOVERY ERROR - " + label;
            out.persistence_recovery_color = c_red;
        }
    }
    return out;
}

std::string effective_pause_reason(const PoolTelemetrySnapshot& s) {
    const RuntimeConditions conditions = runtime_conditions(s, false);
    return conditions.paused ? conditions.pause_reason : std::string{};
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

    void field_line(std::string_view label, Line value) {
        for (auto& span : value) span.text = clean(span.text, unicode_);
        queue_field(label, value);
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

    std::size_t height() {
        flush_pending();
        return block_.size();
    }

    void pad_to(std::size_t height) {
        flush_pending();
        while (block_.size() < height) block_.push_back(Line{});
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
        const unsigned max_label_column = width_ > 6 ? width_ - 6 : 1;
        if (label_column > max_label_column) label_column = max_label_column;
        const unsigned prefix = label_column + 4;
        const unsigned available = width_ > prefix ? width_ - prefix : 1;
        for (const auto& item : pending_) {
            std::string label = clip(item.label, label_column, unicode_);
            const unsigned used = static_cast<unsigned>(visible_width(label));
            if (used < label_column) label.append(label_column - used, ' ');
            const auto rows = wrap_line(item.value, available, unicode_);
            for (std::size_t i = 0; i < rows.size(); ++i) {
                Line row;
                row.push_back({"  ", c_text});
                row.push_back(i == 0 ? Span{label, c_overlay}
                                     : Span{std::string(label_column, ' '), c_text});
                row.push_back({"  ", c_text});
                row.insert(row.end(), rows[i].begin(), rows[i].end());
                block_.push_back(std::move(row));
            }
        }
        pending_.clear();
    }

    unsigned width_;
    bool unicode_;
    unsigned label_width_;
    Block block_;
    std::vector<PendingField> pending_;
};

template<class Left, class Right>
void panel_columns(Panel& panel, const Options& options, unsigned label_width,
                   Left left_fields, Right right_fields) {
    const auto width = std::clamp(options.width, 20u, 200u);
    if (width < 80) {
        left_fields(panel);
        panel.blank();
        right_fields(panel);
        return;
    }
    const unsigned left_width = (width - 2) / 2;
    Panel left(left_width, options.unicode, label_width);
    Panel right(width - 2 - left_width, options.unicode, label_width);
    left_fields(left);
    right_fields(right);
    for (auto& row : join_columns(left.take(), right.take(), width))
        panel.preformatted(std::move(row));
}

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

std::string worker_names(const PoolTelemetrySnapshot& s, const Options& o) {
    std::string names;
    for (std::size_t i = 0; i < s.workers.size() && i < 4; ++i) {
        if (i) names += ", ";
        names += clean(s.workers[i].login, o.unicode);
    }
    if (s.workers.size() > 4)
        names += " +" + fmt_uint(s.workers.size() - 4) + " more";
    return names;
}

std::string_view count_color(std::uint64_t value, std::string_view active) {
    return value ? active : c_overlay;
}

std::string_view acceptance_color(const PoolStatusTelemetry& pool) {
    return pool.rejected_shares ? c_red : pool.stale_shares ? c_yellow :
           pool.accepted_shares ? c_green : c_overlay;
}

// Reconciliation presentation split. `live` snapshots carry the unresolved
// gauge; the optional genuine subset (contradictory evidence / internal
// enqueue failure) is red, the remainder are transient pending rechecks
// (yellow). Snapshots without the genuine subset keep every unresolved record
// as a pending recheck; legacy snapshots without the gauge keep the red
// cumulative fallback.
struct ReconciliationView {
    bool live = false;
    std::uint64_t pending = 0;
    std::uint64_t genuine = 0;
    std::uint64_t legacy_errors = 0;
    std::uint64_t total() const { return pending + genuine + legacy_errors; }
};

ReconciliationView reconciliation_view(const PoolTelemetrySnapshot& s) {
    ReconciliationView v;
    if (s.blocks.unresolved_reconciliation_failures) {
        v.live = true;
        const std::uint64_t unresolved = *s.blocks.unresolved_reconciliation_failures;
        v.genuine = std::min(s.blocks.genuine_reconciliation_failures.value_or(0u),
                             unresolved);
        v.pending = unresolved - v.genuine;
    } else {
        v.legacy_errors = s.blocks.reconciliation_errors;
    }
    return v;
}

// Eligibility presentation split. Live snapshots carry the current gauge; the
// optional genuine subset (integrity, fixture/configuration or difficulty
// inconsistency) is red and the remainder are normal chain/authority
// deferrals shown as pending (yellow). Snapshots without the genuine subset
// treat every current record as pending; historical cumulative failures stay
// in `N`; legacy snapshots without the gauge keep their cumulative red
// fallback.
struct EligibilityView {
    bool live = false;
    std::uint64_t pending = 0;
    std::uint64_t genuine = 0;
    std::uint64_t legacy_failures = 0;
    std::uint64_t current() const { return pending + genuine; }
};

EligibilityView eligibility_view(const PoolTelemetrySnapshot& s) {
    EligibilityView v;
    if (s.blocks.current_eligibility_failures) {
        v.live = true;
        const std::uint64_t current = *s.blocks.current_eligibility_failures;
        v.genuine = std::min(s.blocks.genuine_eligibility_failures.value_or(0u),
                             current);
        v.pending = current - v.genuine;
    } else {
        v.legacy_failures = s.blocks.eligibility_failures;
    }
    return v;
}

struct ArchivedLifecycleView {
    bool present = false;
    std::uint64_t total = 0;
    std::uint64_t confirmed = 0;
    std::uint64_t matured = 0;
    std::uint64_t orphaned = 0;
    std::uint64_t rejected = 0;
    std::uint64_t not_sent = 0;
    std::uint64_t abandoned_stale = 0;
};

ArchivedLifecycleView archived_lifecycle_view(const PoolTelemetrySnapshot& s) {
    ArchivedLifecycleView v;
    const auto& b = s.blocks;
    v.present = b.archived_total.has_value() ||
                b.archived_confirmed.has_value() ||
                b.archived_matured.has_value() ||
                b.archived_orphaned.has_value() ||
                b.archived_rejected.has_value() ||
                b.archived_not_sent.has_value() ||
                b.archived_abandoned_stale.has_value();
    v.confirmed = b.archived_confirmed.value_or(0u);
    v.matured = b.archived_matured.value_or(0u);
    v.orphaned = b.archived_orphaned.value_or(0u);
    v.rejected = b.archived_rejected.value_or(0u);
    v.not_sent = b.archived_not_sent.value_or(0u);
    v.abandoned_stale = b.archived_abandoned_stale.value_or(0u);
    v.total = b.archived_total.value_or(v.confirmed + v.matured + v.orphaned +
                                        v.rejected + v.not_sent +
                                        v.abandoned_stale);
    return v;
}

std::string archived_lifecycle_summary(const ArchivedLifecycleView& v) {
    return fmt_count(v.total);
}

std::string archived_lifecycle_text(const ArchivedLifecycleView& v) {
    std::string breakdown;
    auto add = [&](std::uint64_t count, std::string_view label) {
        if (count == 0) return;
        if (!breakdown.empty()) breakdown += ", ";
        breakdown += fmt_uint(count) + " " + std::string(label);
    };
    add(v.confirmed, "confirmed");
    add(v.matured, "matured");
    add(v.orphaned, "orphaned");
    add(v.rejected, "rejected");
    add(v.not_sent, "not sent");
    add(v.abandoned_stale, "stale");
    if (breakdown.empty()) return fmt_uint(v.total) + " total";
    return fmt_uint(v.total) + " total: " + breakdown;
}

Block home_block(const PoolTelemetrySnapshot& s, const Options& o,
                 const RenderState& state, bool diagnostics) {
    (void)diagnostics;
    const RuntimeConditions conditions = runtime_conditions(s, o.unicode);
    const bool detailed = !o.compact;
    const ReconciliationView recon = reconciliation_view(s);
    const EligibilityView eligibility = eligibility_view(s);

    std::string state_text;
    std::string_view state_rgb = c_text;
    if (!s.process_active) {
        state_text = "Stopped";
        state_rgb = c_overlay;
    } else if (conditions.paused) {
        state_text = "PAUSED";
        state_rgb = c_red;
    } else if (conditions.recovering) {
        state_text = "RECOVERING";
        state_rgb = c_yellow;
    } else {
        state_text = "Running";
        state_rgb = c_green;
    }

    Block out;
    out.push_back(brand_header_line(s, std::clamp(o.width, 20u, 200u), o.unicode,
                                    state_text, state_rgb));

    const auto append_pool = [&](Panel& p) {
        p.header("Pool", {}, c_overlay);
        p.field("Uptime", fmt_duration(s.uptime_ms), c_text);
        p.field("Workers",
                fmt_uint(s.workers.size()) + " connected",
                s.workers.empty() ? c_overlay : c_text);
        if (detailed && !s.workers.empty())
            p.field("Miners", worker_names(s, o), c_text);
        p.field("Endpoint", s.bind_address + ":" + std::to_string(s.port), c_text);
        if (s.daemon.present) {
            const auto node = node_status_view(s);
            p.field("Node", clean(node.text, o.unicode), node.rgb);
        } else {
            p.field("Node", "Not attached", c_overlay);
        }
        if (s.network.height)
            p.field_line("Height", Line{{fmt_uint(*s.network.height), height_color(s)}});
        else
            p.field("Height", "N/A", c_overlay);
        if (!s.network.difficulty.empty())
            p.field("Difficulty", clean(s.network.difficulty, o.unicode), c_teal);
        else
            p.field("Difficulty", "N/A", c_overlay);
        if (s.persistence.enabled) {
            p.field("Persistence", s.persistence.healthy ? "Healthy" : "UNHEALTHY",
                    s.persistence.healthy ? c_green : c_red);
            if ((detailed || s.persistence.recovery_status > 2) && !conditions.persistence_recovery.empty())
                p.field("Recovery", conditions.persistence_recovery,
                        conditions.persistence_recovery_color);
        } else {
            p.field("Persistence", "Disabled", c_yellow);
        }

        if (detailed) {
            p.field("Source", template_source_label(s.template_source), c_overlay);
            if (!state.snapshot_stale) {
                const auto fresh = freshness_text(s, state);
                p.field("Telemetry", fresh.text, fresh.rgb);
            }
            p.field("CPU", fmt_cpu_percent(s.process), c_teal);
            p.field("Memory", fmt_optional_bytes(s.process.resident_bytes), c_teal);
            p.field("Capacity", capacity_text(s), c_text);
            p.field("Jobs", fmt_uint(s.pool.jobs_issued) + " issued / " +
                                fmt_uint(s.pool.job_broadcasts) + " broadcasts", c_text);
            if (s.daemon.present)
                p.field("Node state", s.daemon.state,
                        daemon_state_color(s.daemon.state, !s.daemon.last_error.empty()));
        }
    };

    const auto append_shares = [&](Panel& p) {
        p.subheader("Shares");
        p.field("Accepted", fmt_count(s.pool.accepted_shares),
                count_color(s.pool.accepted_shares, c_green));
        p.field("Rejected", fmt_count(s.pool.rejected_shares),
                count_color(s.pool.rejected_shares, c_red));
        p.field("Stale", fmt_count(s.pool.stale_shares) + " (" +
                             fmt_stale_pct(s.pool.accepted_shares,
                                           s.pool.rejected_shares,
                                           s.pool.stale_shares) + ")",
                count_color(s.pool.stale_shares, c_yellow));
        if (detailed) {
            p.field("Acceptance", fmt_pct(s.pool.accepted_shares,
                                          s.pool.rejected_shares,
                                          s.pool.stale_shares), acceptance_color(s.pool));
            p.field("Duplicate", fmt_count(s.pool.duplicate_submissions), c_overlay);
            p.field("Mismatched", fmt_count(s.pool.mismatched_submissions), c_yellow);
            p.field("Predecessor", fmt_count(s.pool.timestamp_predecessor_credits),
                    c_overlay);
        }
    };

    const auto append_performance = [&](Panel& p) {
        p.header("Performance", {}, c_overlay);
        p.field("Effective rate", fmt_rate(s.estimated_graphrate_average), c_blue);
        const std::optional<double> rolling =
            state.rolling_graphrate ? state.rolling_graphrate
                                    : s.rolling_graphrate_average;
        p.field("Rolling rate", fmt_rate_optional(rolling), c_blue);
        const NetworkEstimate estimate = estimate_network(s);
        p.field("Network rate",
                estimate.network_rate_available ? fmt_estimated_rate(estimate.network_rate) : "N/A",
                estimate.network_rate_available ? c_teal : c_overlay);
        p.field("Time to find",
                estimate.block_time_available ? fmt_span_seconds(estimate.block_seconds) : "N/A",
                estimate.block_time_available ? c_blue : c_overlay);
        const auto reward = block_reward_xwp(s);
        p.field("Block reward", reward ? fmt_xwp(*reward) : "N/A",
                reward ? c_green : c_overlay);
        const auto daily_reward = estimated_daily_reward_xwp(s);
        p.field("Est. gross/day", daily_reward ? fmt_xwp(*daily_reward) : "N/A",
                daily_reward ? c_blue : c_overlay);
        p.field_line("Block effort", effort_line(s, o.unicode));
        if (detailed) {
            p.field("Miner throughput", "N/A (not measured)", c_overlay);
            p.field("Rate source", "pool-settled accepted shares", c_overlay);
            if (o.verbosity > 1)
                p.field("Basis", s.graphrate_basis, c_overlay);
        }
    };

    const auto append_blocks = [&](Panel& p) {
        p.subheader("Blocks");
        p.field("Confirmed", fmt_count(s.blocks.confirmed_blocks),
                count_color(s.blocks.confirmed_blocks, c_green));
        p.field("Matured", fmt_count(s.blocks.matured_blocks),
                count_color(s.blocks.matured_blocks, c_teal));
        p.field("Orphaned", fmt_count(s.blocks.orphaned_blocks),
                count_color(s.blocks.orphaned_blocks, c_red));
        if (s.blocks.unknown_outcomes > 0 || detailed)
            p.field("Unknown", fmt_count(s.blocks.unknown_outcomes), c_yellow);
        const ArchivedLifecycleView archived = archived_lifecycle_view(s);
        if (archived.present && archived.total > 0)
            p.field("Archived",
                    detailed ? archived_lifecycle_text(archived)
                             : archived_lifecycle_summary(archived),
                    c_text);
        if (detailed) {
            p.field("Candidates", fmt_count(s.blocks.candidates_discovered) +
                                      " discovered / " +
                                      fmt_count(s.blocks.candidates_admitted) +
                                      " admitted", c_text);
            p.field("Accepted", fmt_count(s.blocks.daemon_accepted), c_blue);
            p.field("Attempts", fmt_count(s.blocks.submission_attempts), c_text);
            p.field("Rejected", fmt_count(s.blocks.daemon_rejected), c_red);
        }
    };

    const unsigned label_width = detailed ? 17u : 13u;
    if (o.width >= 80) {
        const unsigned gap = 2;
        const unsigned width = std::clamp(o.width, 20u, 200u);
        const unsigned left_width = (width - gap) / 2;
        const unsigned right_width = width - gap - left_width;
        Panel left(left_width, o.unicode, label_width);
        append_pool(left);
        Panel right(right_width, o.unicode, label_width);
        append_performance(right);
        const std::size_t first_row_height = std::max(left.height(), right.height());
        left.pad_to(first_row_height);
        right.pad_to(first_row_height);
        append_shares(left);
        append_blocks(right);
        Block joined = join_columns(left.take(), right.take(), width, gap);
        out.insert(out.end(), joined.begin(), joined.end());
    } else {
        Panel p(o.width, o.unicode, label_width);
        append_pool(p);
        append_performance(p);
        append_shares(p);
        append_blocks(p);
        Block single = p.take();
        out.insert(out.end(), single.begin(), single.end());
    }
    const unsigned warnings_label_width =
        recon.pending ? 14u : 13u;
    Panel warnings(o.width, o.unicode, warnings_label_width);
    const auto warn = [&](std::string_view label, std::string_view text, std::string_view rgb) {
        const auto width = std::clamp(o.width, 20u, 200u);
        const unsigned text_width = width > warnings_label_width + 4
                                        ? width - warnings_label_width - 4
                                        : 4u;
        warnings.field(label, detailed ? std::string(text) :
                       clip(clean(text, o.unicode), std::max(4u, text_width), o.unicode), rgb);
    };
    if (conditions.paused && !conditions.pause_reason.empty())
        warn("Paused", conditions.pause_reason, c_red);
    if (conditions.recovering && !conditions.recovery_reason.empty())
        warn("Recovery", conditions.recovery_reason, c_yellow);
    if (state.snapshot_stale)
        warn("Warning", "STALE - no update for " +
                       fmt_age_ms(state.snapshot_age_ms.value_or(0)) + " (writer stopped?)", c_red);
    if (s.daemon.present && !s.daemon.last_error.empty())
        warn("Node error", s.daemon.last_error, c_red);
    if (s.persistence.enabled && s.persistence.storage_saturated_latch)
        warn("Storage", "Saturation latched", c_red);
    if (s.persistence.enabled && !s.persistence.last_integrity_check_ok)
        warn("Storage", "Integrity check failed", c_red);
    if (s.persistence.enabled && s.persistence.commit_errors)
        warn("Storage", fmt_uint(s.persistence.commit_errors) + " commit errors", c_red);
    if (recon.pending)
        warn("Reconciliation", fmt_uint(recon.pending) + " pending rechecks", c_yellow);
    if (recon.genuine)
        warn("Warning", fmt_uint(recon.genuine) + " reconciliation failures", c_red);
    if (recon.legacy_errors)
        warn("Warning", fmt_uint(recon.legacy_errors) +
                            " unresolved reconciliation errors", c_red);
    if (eligibility.pending)
        warn("Eligibility", fmt_uint(eligibility.pending) + " pending", c_yellow);
    const std::uint64_t eligibility_failures =
        eligibility.genuine + eligibility.legacy_failures;
    if (eligibility_failures)
        warn("Warning", fmt_uint(eligibility_failures) + " eligibility failures", c_red);
    for (auto& row : warnings.take()) out.push_back(std::move(row));
    out.push_back(rule_line("", c_surface, std::clamp(o.width, 20u, 200u), o.unicode));
    return out;
}

Block summary_block(const PoolTelemetrySnapshot& s, const Options& o,
                    const RenderState& state) {
    return home_block(s, o, state, false);
}

Block panel_overview(const PoolTelemetrySnapshot& s, const Options& o,
                     const RenderState& state) {
    return home_block(s, o, state, true);
}

Block panel_shares(const PoolTelemetrySnapshot& s, const Options& o,
                   const RenderState& state) {
    const bool detailed = !o.compact;
    const unsigned labels = detailed ? 17u : 13u;
    Panel p(o.width, o.unicode, labels);
    panel_columns(p, o, labels, [&](Panel& left) {
        left.header("Shares", {}, c_overlay);
        left.field("Accepted", fmt_count(s.pool.accepted_shares),
                   count_color(s.pool.accepted_shares, c_green));
        left.field("Rejected", fmt_count(s.pool.rejected_shares),
                   count_color(s.pool.rejected_shares, c_red));
        left.field("Stale", fmt_count(s.pool.stale_shares) + " (" +
                   fmt_stale_pct(s.pool.accepted_shares, s.pool.rejected_shares,
                                 s.pool.stale_shares) + ")",
                   count_color(s.pool.stale_shares, c_yellow));
        left.field("Acceptance", fmt_pct(s.pool.accepted_shares, s.pool.rejected_shares,
                                         s.pool.stale_shares), acceptance_color(s.pool));
    }, [&](Panel& right) {
        right.header("Performance", {}, c_overlay);
        right.field("Effective rate", fmt_rate(s.estimated_graphrate_average), c_blue);
        right.field("Workers", fmt_uint(s.workers.size()), c_text);
        right.field("Server p95", s.pool.share_latency_samples ?
                    fmt_latency_short(s.pool.share_latency_p95_ns) : "N/A", c_teal);
        right.field("Server last", s.pool.share_latency_samples ?
                    fmt_latency_short(s.pool.share_latency_last_ns) : "N/A", c_teal);
    });
    if (!detailed) {
        if (s.pool.transport_errors > 0)
            p.field("Warning", fmt_uint(s.pool.transport_errors) + " transport errors", c_red);
        if (s.pool.protocol_errors > 0)
            p.field("Warning", fmt_uint(s.pool.protocol_errors) + " protocol errors", c_yellow);
        if (s.pool.queue_saturation > 0)
            p.field("Warning", fmt_uint(s.pool.queue_saturation) + " queue saturation events", c_red);
    }
    if (detailed) {
        p.field("Duplicate", fmt_count(s.pool.duplicate_submissions), c_overlay);
        p.field("Mismatched", fmt_count(s.pool.mismatched_submissions), c_yellow);
        p.field("Predecessor", fmt_count(s.pool.timestamp_predecessor_credits) +
                                   " credited", c_overlay);
        p.field("Limited/deferred", fmt_uint(s.pool.verification_limited) + " / " +
                                        fmt_uint(s.pool.verification_deferred),
                c_overlay);
        if (s.pool.share_latency_samples > 0) {
            p.field("Latency samples", fmt_uint(s.pool.share_latency_samples), c_overlay);
            if (o.verbosity > 1)
                p.field("Server avg/max",
                        fmt_latency_short(s.pool.share_latency_avg_ns) + " / " +
                            fmt_latency_short(s.pool.share_latency_max_ns), c_teal);
        } else {
            p.field("Share latency", "N/A", c_overlay);
        }
        p.field("Transport errors", fmt_uint(s.pool.transport_errors),
                s.pool.transport_errors ? c_red : c_overlay);
        p.field("Protocol errors", fmt_uint(s.pool.protocol_errors),
                s.pool.protocol_errors ? c_yellow : c_overlay);
        p.field("Queue saturation", fmt_uint(s.pool.queue_saturation),
                s.pool.queue_saturation ? c_red : c_overlay);
    }

    p.subheader("Connected miners");
    if (s.workers.empty()) {
        p.field("Workers", "none connected", c_overlay);
        p.rule();
        return p.take();
    }

    const std::size_t page_size = std::max<std::size_t>(1, state.workers_page_size);
    const std::size_t pages = (s.workers.size() + page_size - 1) / page_size;
    const std::size_t page = std::min(state.workers_page, pages - 1);
    const auto begin = page * page_size;
    const auto workers = std::span(s.workers).subspan(begin, std::min(page_size, s.workers.size() - begin));
    const unsigned panel_width = std::clamp(o.width, 20u, 200u);
    const bool table = panel_width >= 44u;
    if (!table) {
        for (const auto& w : workers) {
            p.field(clean(w.login, o.unicode),
                    fmt_duration(w.connected_ms) + " - " +
                        fmt_rate(w.estimated_graphrate_average) + " - " +
                        fmt_uint(w.accepted_shares) + "/" +
                        fmt_uint(w.rejected_shares) + "/" +
                        fmt_uint(w.stale_shares),
                    w.connected ? c_text : c_overlay);
        }
    } else {
        const bool include_connected = panel_width >= 56u;
        const unsigned columns = include_connected ? 4u : 3u;
        const unsigned gaps = columns - 1u;
        const unsigned available =
            panel_width > 2u + gaps ? panel_width - 2u - gaps : 1u;
        unsigned shares_w = panel_width >= 80u ? 15u : 11u;
        unsigned rate_w = panel_width >= 80u ? 11u : 9u;
        unsigned connected_w = include_connected ? 10u : 0u;
        const unsigned fixed = shares_w + rate_w + connected_w;
        unsigned worker_w = available > fixed ? available - fixed : 1u;
        if (worker_w > 28u) worker_w = 28u;
        if (worker_w < 10u) {
            shares_w = 10u;
            rate_w = 8u;
            connected_w = 0u;
            worker_w = available > 18u ? available - 18u : 1u;
        }

        std::vector<unsigned> widths;
        std::vector<TableCell> header;
        widths.push_back(worker_w);
        header.push_back({"Worker", c_overlay});
        if (connected_w) {
            widths.push_back(connected_w);
            header.push_back({"Connected", c_overlay});
        }
        widths.push_back(rate_w);
        header.push_back({"Rate", c_overlay});
        widths.push_back(shares_w);
        header.push_back({"A/R/S", c_overlay});
        p.preformatted(table_row(header, widths, o.unicode));
        for (const auto& w : workers) {
            std::vector<TableCell> cells;
            cells.push_back({clean(w.login, o.unicode),
                             w.connected ? c_text : c_overlay});
            if (connected_w)
                cells.push_back({fmt_duration(w.connected_ms), c_overlay});
            cells.push_back({fmt_rate(w.estimated_graphrate_average), c_blue});
            const std::string accepted = fmt_uint(w.accepted_shares);
            const std::string rejected = fmt_uint(w.rejected_shares);
            const std::string stale = fmt_uint(w.stale_shares);
            const std::string counts = accepted + "/" + rejected + "/" + stale;
            if (counts.size() <= shares_w) {
                Line row = table_row(cells, widths, o.unicode);
                row.insert(row.end(), {{" ", c_text}, {accepted, count_color(w.accepted_shares, c_green)},
                    {"/", c_surface}, {rejected, count_color(w.rejected_shares, c_red)},
                    {"/", c_surface}, {stale, count_color(w.stale_shares, c_yellow)}});
                p.preformatted(std::move(row));
            } else {
                cells.push_back({counts, w.rejected_shares ? c_red : c_text});
                p.preformatted(table_row(cells, widths, o.unicode));
            }
        }
        if (detailed) {
            for (const auto& w : workers) {
                p.field("Session " + fmt_uint(w.session_id),
                        clean(w.login, o.unicode) + " - difficulty " +
                            clean(w.fixed_difficulty, o.unicode),
                        w.connected ? c_text : c_overlay);
                p.field("  Activity",
                        (w.last_activity_age_ms
                             ? fmt_age_ms(*w.last_activity_age_ms) + " ago"
                             : std::string("N/A")) +
                            " - " + fmt_uint(w.jobs_issued) + " jobs",
                        c_overlay);
            }
        }
    }
    if (pages > 1)
        p.field("Page", fmt_uint(page + 1) + " / " + fmt_uint(pages) +
                        "   [ ] navigate", c_overlay);
    p.rule();
    return p.take();
}

Block panel_blocks(const PoolTelemetrySnapshot& s, const Options& o,
                   const RenderState& state) {
    const bool detailed = !o.compact;
    Panel p(o.width, o.unicode, detailed ? 17u : 14u);
    panel_columns(p, o, detailed ? 17u : 13u, [&](Panel& left) {
        left.header("Blocks", mode_label(s), mode_color(s));
        left.field("Confirmed", fmt_count(s.blocks.confirmed_blocks),
                   count_color(s.blocks.confirmed_blocks, c_green));
        left.field("Matured", fmt_count(s.blocks.matured_blocks),
                   count_color(s.blocks.matured_blocks, c_teal));
    }, [&](Panel& right) {
        right.header("Outcomes", {}, c_overlay);
        right.field("Orphaned", fmt_count(s.blocks.orphaned_blocks),
                    count_color(s.blocks.orphaned_blocks, c_red));
        right.field("Unknown", fmt_count(s.blocks.unknown_outcomes),
                    count_color(s.blocks.unknown_outcomes, c_yellow));
    });
    const ArchivedLifecycleView archived_lifecycle =
        archived_lifecycle_view(s);
    if (archived_lifecycle.present && archived_lifecycle.total > 0)
        p.field("Archived",
                detailed ? archived_lifecycle_text(archived_lifecycle)
                         : archived_lifecycle_summary(archived_lifecycle),
                c_text);
    const ReconciliationView recon = reconciliation_view(s);
    if (recon.pending > 0)
        p.field("Reconciliation", fmt_uint(recon.pending) + " pending rechecks",
                c_yellow);
    if (recon.genuine > 0)
        p.field("Warning", fmt_uint(recon.genuine) + " reconciliation failures",
                c_red);
    if (recon.legacy_errors > 0)
        p.field("Warning", fmt_uint(recon.legacy_errors) +
                               " unresolved reconciliation errors", c_red);
    const EligibilityView eligibility = eligibility_view(s);
    if (eligibility.pending > 0)
        p.field("Eligibility", fmt_uint(eligibility.pending) + " pending", c_yellow);
    const std::uint64_t eligibility_failures =
        eligibility.genuine + eligibility.legacy_failures;
    if (eligibility_failures > 0)
        p.field("Warning", fmt_uint(eligibility_failures) +
                               " eligibility failures", c_red);
    if (detailed) {
        p.field("Candidates", fmt_count(s.blocks.candidates_discovered) +
                                  " discovered / " +
                                  fmt_count(s.blocks.candidates_admitted) + " admitted",
                c_text);
        p.field("Accepted", fmt_count(s.blocks.daemon_accepted) +
                                " daemon-accepted", c_blue);
        p.field("Attempts", fmt_count(s.blocks.submission_attempts) + " submitted (" +
                                fmt_count(s.blocks.daemon_accepted) + " accepted / " +
                                fmt_count(s.blocks.daemon_rejected) + " rejected)", c_text);
        p.field("Duplicates", fmt_uint(s.blocks.duplicate_candidates) + " / " +
                                  fmt_uint(s.blocks.alternative_proofs) + " proofs",
                c_overlay);
    }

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
        if (o.compact) {
            unsigned height_w = 6u;
            for (const auto* block : ordered) {
                const unsigned digits =
                    static_cast<unsigned>(fmt_uint(block->height).size());
                if (digits > height_w) height_w = digits;
            }
            const bool wide_conf = panel_width >= 56u;
            const bool full_time = panel_width >= 70u;
            const unsigned conf_w = wide_conf ? 13u : 6u;
            const unsigned time_w = full_time ? 16u : 11u;
            const unsigned columns = 4u;
            const unsigned gaps = columns - 1u;
            const unsigned available =
                panel_width > 2u + gaps ? panel_width - 2u - gaps : 1u;
            const unsigned fixed = height_w + conf_w + time_w;
            unsigned status_w = available > fixed ? available - fixed : 1u;
            if (status_w > 14u) status_w = 14u;

            std::vector<unsigned> widths{height_w, status_w, conf_w, time_w};
            std::vector<TableCell> header{
                {"Height", c_overlay}, {"Status", c_overlay},
                {wide_conf ? "Confirmations" : "Conf.", c_overlay},
                {"Time", c_overlay}};
            p.preformatted(table_row(header, widths, o.unicode));
            for (std::size_t i = begin; i < end; ++i) {
                const auto& block = *ordered[i];
                std::string state_text = clean(block.state, o.unicode);
                if (block.matured && state_text != "matured") state_text += "*";
                const std::string conf =
                    block.archived
                        ? fmt_uint(block.confirmations) +
                              (wide_conf ? " arch" : "a")
                        : fmt_uint(block.confirmations);
                const std::string time =
                    block.discovered_unix_ms
                        ? fmt_unix_ms_utc_table(*block.discovered_unix_ms, full_time)
                        : std::string("unknown");
                std::vector<TableCell> cells{
                    {fmt_uint(block.height), c_text},
                    {state_text, block_state_color(block.state)},
                    {conf, block.archived ? c_overlay : c_text},
                    {time, c_overlay}};
                p.preformatted(table_row(cells, widths, o.unicode));
            }
        } else {
            for (std::size_t i = begin; i < end; ++i) {
                const auto& block = *ordered[i];
                std::string title = "Height " + fmt_uint(block.height) +
                                    " - " + block.state;
                if (block.archived) title += " (archived)";
                p.field("Block", title, block_state_color(block.state));
                p.field("  Hash", short_hash(block.block_hash, o.unicode) +
                                      (block.canonical ? " - canonical"
                                                       : " - not canonical"),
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
            p.field("Page", fmt_uint(page + 1) + " / " + fmt_uint(pages) +
                                "   [ ] navigate", c_overlay);
    }
    p.rule();
    return p.take();
}

Block panel_network(const PoolTelemetrySnapshot& s, const Options& o) {
    const bool detailed = !o.compact;
    Panel p(o.width, o.unicode, detailed ? 17u : 14u);
    const auto node_fields = [&](Panel& p) {
        p.header("Node", {}, c_overlay);
        const auto status = node_status_view(s);
        p.field("Status", status.text, status.rgb);
        if (s.network.height)
            p.field_line("Height", Line{{fmt_uint(*s.network.height), height_color(s)}});
        else
            p.field("Height", "N/A", c_overlay);
        if (s.daemon.present) {
            const auto& d = s.daemon;
            if (d.connected && d.rpc_latency_last_ns > 0)
                p.field("RPC latency", fmt_latency_ms(d.rpc_latency_last_ns),
                        rpc_latency_color(d.rpc_latency_last_ns));
            else
                p.field("RPC latency", "N/A", c_overlay);
            if (!detailed && (!d.status_fresh || !d.template_fresh || !d.tip_authorized))
                p.field("Work", !d.status_fresh ? "Status stale" :
                    !d.template_fresh ? "Template stale" : "Tip withheld", c_yellow);
            if (detailed) {
                if (d.reconnects > 0)
                    p.field("Reconnects", fmt_uint(d.reconnects), c_yellow);
                p.field("Source", template_source_label(s.template_source), c_overlay);
                p.field("Template", d.template_available
                                        ? (d.template_fresh ? "fresh" : "stale")
                                        : "unavailable",
                        d.template_available ? (d.template_fresh ? c_green : c_yellow)
                                             : c_red);
                p.field("Tip authority", d.tip_authorized ? "authorized" : "withheld",
                        d.tip_authorized ? c_green : c_yellow);
                if (d.target_height && *d.target_height != 0 &&
                    (!d.observed_height || *d.target_height != *d.observed_height))
                    p.field("Target height", fmt_uint(*d.target_height),
                            height_color(s));
                p.field("Nettype", (d.observed_nettype.empty() ? "N/A"
                                                               : d.observed_nettype) +
                                       (d.expected_nettype.empty()
                                            ? ""
                                            : " (expected " + d.expected_nettype + ")"),
                        c_teal);
                if (!d.sync_reason.empty() || d.outgoing_connections != 0 ||
                    d.incoming_connections != 0)
                    p.field("Peers", fmt_uint(d.outgoing_connections) + " out / " +
                                         fmt_uint(d.incoming_connections) + " in",
                            (d.sync_reason == "missing_peers") ? c_yellow : c_overlay);
                p.field("Timeouts/errors", fmt_uint(d.timeouts) + " / " +
                                              fmt_uint(d.connect_errors + d.rpc_errors),
                        c_overlay);
                p.field("Reorgs/tip changes", fmt_uint(d.reorganizations) + " / " +
                                                  fmt_uint(d.tip_changes), c_overlay);
            }
        } else {
            p.field("RPC latency", "N/A", c_overlay);
            if (detailed)
                p.field("Source", template_source_label(s.template_source) +
                                       " (no node attached)", c_overlay);
        }
    };
    const auto network_fields = [&](Panel& p) {
        p.header("Network", {}, c_overlay);
        const NetworkEstimate estimate = estimate_network(s);
        if (estimate.difficulty_available)
            p.field("Difficulty", clean(s.network.difficulty, o.unicode), c_teal);
        else
            p.field("Difficulty", "N/A", c_overlay);
        if (estimate.network_rate_available)
            p.field("Network rate", fmt_estimated_rate(estimate.network_rate), c_teal);
        else
            p.field("Network rate", "N/A", c_overlay);
        if (estimate.block_time_available)
            p.field("Time to find", fmt_span_seconds(estimate.block_seconds), c_blue);
        else
            p.field("Time to find", "N/A", c_overlay);
        if (detailed) {
            p.field("Nettype", s.network.nettype.empty() ? "N/A" : s.network.nettype,
                    c_teal);
            p.field("Top block", short_hash(s.network.top_block_hash, o.unicode),
                    c_overlay);
            p.field("Template", s.network.template_id.empty() ? "N/A"
                                                              : s.network.template_id,
                    c_overlay);
            p.field("Reorgs (templates)", fmt_uint(s.pool.template_reorganizations),
                    c_overlay);
            p.field("Template adm/rej", fmt_uint(s.pool.template_admissions) + " / " +
                                            fmt_uint(s.pool.template_rejections),
                    c_overlay);
            if (o.verbosity > 1) {
                p.field("Template pub/ref", fmt_uint(s.pool.template_publications) + " / " +
                                                fmt_uint(s.pool.template_refreshes),
                        c_overlay);
                p.field("Unavailable/expired", fmt_uint(s.pool.template_unavailable) +
                                                   " / " + fmt_uint(s.pool.template_expired),
                        c_yellow);
                p.field("Rate basis", "32 * difficulty / " +
                                          fmt_uint(swap_difficulty_target_seconds) +
                                          " s target", c_overlay);
            }
        }
    };
    panel_columns(p, o, detailed ? 17u : 13u, node_fields, network_fields);
    if (s.daemon.present && !s.daemon.last_error.empty())
        p.field("Last error", s.daemon.last_error, c_red);
    if (detailed) {
        const ReconciliationView recon = reconciliation_view(s);
        p.subheader("Reconciliation");
        p.field("Pending rechecks", fmt_uint(recon.pending + recon.legacy_errors),
                recon.legacy_errors ? c_red
                                    : (recon.pending ? c_yellow : c_overlay));
        p.field("Genuine failures", fmt_uint(recon.genuine),
                recon.genuine ? c_red : c_overlay);
        p.field("Reconcile errors", fmt_uint(s.blocks.reconciliation_errors),
                c_overlay);
        const EligibilityView eligibility = eligibility_view(s);
        // Cumulative episodes are history once the live gauge is present.
        p.field("Eligibility failures", fmt_uint(s.blocks.eligibility_failures),
                s.blocks.eligibility_failures && !eligibility.live ? c_red
                                                                    : c_overlay);
        if (eligibility.live) {
            p.field("Eligibility pending", fmt_uint(eligibility.pending),
                    eligibility.pending ? c_yellow : c_overlay);
            p.field("Eligibility errors", fmt_uint(eligibility.genuine),
                    eligibility.genuine ? c_red : c_overlay);
        }
        std::string reasons;
        for (const auto& block : s.blocks.candidates) {
            if (!block.eligibility_failed ||
                block.last_eligibility_failure.empty())
                continue;
            if (reasons.find(block.last_eligibility_failure) !=
                std::string::npos)
                continue;
            if (!reasons.empty()) reasons += "; ";
            reasons += block.last_eligibility_failure;
        }
        if (!reasons.empty())
            p.field("Failure reasons", reasons,
                    eligibility.live && eligibility.genuine == 0 ? c_yellow : c_red);
    }
    if (detailed) {
        const auto reward = block_reward_xwp(s);
        const auto daily_reward = estimated_daily_reward_xwp(s);
        const auto current_effort =
            valid_effort_ratio(s.blocks.current_effort_ratio);
        const auto average_effort =
            valid_effort_ratio(s.blocks.average_effort_ratio);
        p.subheader("Rewards & effort");
        p.field("Block reward", reward ? fmt_xwp(*reward) : "N/A",
                reward ? c_green : c_overlay);
        p.field("Est. gross/day", daily_reward ? fmt_xwp(*daily_reward) : "N/A",
                daily_reward ? c_blue : c_overlay);
        p.field("Reward source",
                s.blocks.block_reward_atomic
                    ? "template expected_reward"
                    : "N/A (no template reward)",
                c_overlay);
        p.field("Estimate basis",
                "gross estimate from effective rate; not matured earnings",
                c_overlay);
        p.field("Current effort",
                current_effort ? fmt_effort_percent(*current_effort) : "N/A",
                effort_color(s.blocks.current_effort_ratio));
        p.field("Average effort",
                average_effort ? fmt_effort_percent(*average_effort) : "N/A",
                effort_color(s.blocks.average_effort_ratio));
        p.field("Completed rounds",
                fmt_uint(s.blocks.completed_effort_rounds), c_overlay);
        p.field("Effort basis",
                "accepted share work / job network difficulty", c_overlay);
        p.field("Round scope",
                "pool block candidate completes a round; external blocks do not reset; orphaned blocks keep completed effort",
                c_overlay);
    }
    p.rule();
    return p.take();
}

Block panel_persistence(const PoolTelemetrySnapshot& s, const Options& o) {
    const bool detailed = !o.compact;
    Panel p(o.width, o.unicode, detailed ? 17u : 14u);
    const auto& p0 = s.persistence;
    if (!p0.enabled) {
        p.header("Persistence", "storage health");
        p.field("Health", "Disabled", c_yellow);
        if (detailed)
            p.field("Mode", "ephemeral; no durable receipts", c_yellow);
        p.rule();
        return p.take();
    }

    panel_columns(p, o, detailed ? 17u : 13u, [&](Panel& left) {
        left.header("Persistence", {}, c_overlay);
        left.field("Health", p0.healthy ? "Healthy" : "UNHEALTHY",
                   p0.healthy ? c_green : c_red);
        left.field("Integrity", p0.last_integrity_check_ok ? "OK" : "check failed",
                   p0.last_integrity_check_ok ? c_green : c_red);
    }, [&](Panel& right) {
        right.header("Database", {}, c_overlay);
        right.field("Database", fmt_bytes(p0.database_size_bytes), c_text);
        right.field("Candidates", fmt_uint(p0.persisted_candidates) + " stored", c_text);
        right.field("Archived", fmt_uint(p0.archived_candidates), c_text);
    });
    if (p0.commit_errors > 0)
        p.field("Commit errors", fmt_uint(p0.commit_errors), c_red);
    if (p0.storage_saturated_latch)
        p.field("Saturation", "LATCHED", c_red);
    if (p0.recovery_status > 2)
        p.field("Recovery", recovery_status_label(p0.recovery_status), c_red);
    if (!p0.mining_pause_reason.empty())
        p.field("Mining pause", p0.mining_pause_reason, c_red);
    if (detailed) {
        p.field("Schema", "v" + std::to_string(p0.schema_version), c_text);
        if (p0.recovery_status <= 2) {
            const std::string recovery =
                recovery_status_label(p0.recovery_status) + " (" +
                fmt_uint(p0.recovery_status) + ")";
            p.field("Recovery history", recovery, c_overlay);
        }
        p.field("Templates", fmt_uint(p0.persisted_templates), c_text);
        p.field("Intentions", fmt_uint(p0.persisted_submission_intentions), c_text);
        p.field("Attempts/evidence", fmt_uint(p0.persisted_attempts) + " / " +
                                         fmt_uint(p0.persisted_evidence), c_text);
        p.field("WAL", fmt_bytes(p0.wal_size_bytes), c_text);
        p.field("Commit p99", fmt_latency_ms(p0.commit_latency_p99_ns), c_teal);
        p.field("Nonce epoch", fmt_uint(p0.current_nonce_epoch) + " / high-water " +
                                   fmt_uint(p0.allocation_high_water_mark), c_overlay);
        p.field("Queues", fmt_uint(p0.command_queue_depth) + " cmd / " +
                              fmt_uint(p0.completion_queue_depth) + " completion",
                c_overlay);
        if (!p0.storage_saturated_latch)
            p.field("Saturation", "no", c_green);
        if (p0.mining_pause_reason.empty())
            p.field("Mining pause", "no", c_green);
        if (o.verbosity > 1)
            p.field("Recovery counters", "see shutdown persistence_diagnostics JSON",
                    c_overlay);
    }
    p.rule();
    return p.take();
}

Block panel_help(const Options& o) {
    Panel p(o.width, o.unicode, 3);
    const auto shortcut = [&](Panel& panel, std::string_view key, std::string_view label,
                              std::string_view state = {}) {
        const unsigned width = o.width >= 80 ? (o.width - 2) / 2 : std::max(20u, o.width);
        const unsigned indent = 4 + static_cast<unsigned>(key.size());
        const auto rows = wrap_text(label, width - indent, o.unicode);
        Line line{{"  ", c_text}, {std::string(key), c_mauve},
                  {"  ", c_text}, {rows.front(), c_text}};
        if (!state.empty() && visible_width(rows.front()) + indent + 2 + state.size() <= width) {
            line.push_back({"  ", c_text});
            line.push_back({std::string(state), state == "On" ? c_green : c_overlay});
        } else if (!state.empty()) {
            panel.preformatted(std::move(line));
            line = {{std::string(indent, ' '), c_text},
                    {std::string(state), state == "On" ? c_green : c_overlay}};
        }
        panel.preformatted(std::move(line));
        for (std::size_t i = 1; i < rows.size(); ++i)
            panel.preformatted({{std::string(indent, ' '), c_text}, {rows[i], c_text}});
    };
    panel_columns(p, o, 3, [&](Panel& left) {
        left.header("Panels", {}, c_overlay);
        shortcut(left, "H", "Overview");
        shortcut(left, "S", "Shares and workers");
        shortcut(left, "B", "Block history");
        shortcut(left, "N", "Network and node");
        shortcut(left, "P", "Persistence");
        shortcut(left, "?", "Help");
    }, [&](Panel& right) {
        right.header("Console", {}, c_overlay);
        shortcut(right, "A", "Accepted shares", o.accepted_notifications ? "On" : "Off");
        shortcut(right, "J", "New jobs", o.job_notifications ? "On" : "Off");
        shortcut(right, "V", "Verbosity", o.verbosity == 0 ? "quiet" : o.verbosity == 1 ? "normal" : "verbose");
        shortcut(right, "C", "Display", o.compact ? "compact" : "detailed");
        shortcut(right, "[ ]", "Worker / block pages");
        shortcut(right, "Q", "Quit console");
    });
    p.line("Quit integrated launch to stop the owned pool gracefully.", c_yellow);
    p.line("Standalone monitor: quitting it never stops the pool.", c_overlay);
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
                           const Options& options, bool identity_only) {
    // Shared BRAND-001 identity and field rhythm with TST Swap Miner's current
    // Mocha console: geometric TST mark, blue product wordmark, overlay
    // metadata, then checked startup fields in one aligned label column.
    const std::string dot = options.unicode ? " \u00b7 " : " - ";
    constexpr std::array<std::string_view, 3> mark{
        "\u2580\u2580\u2588\u2580\u2580 \u2588\u2580\u2580\u2580  \u2580\u2580\u2588\u2580\u2580",
        "  \u2588   \u2580\u2580\u2580\u2580\u2588   \u2588  ",
        "  \u2580    \u2580\u2580\u2580\u2580   \u2580  "};
    const std::string product = "TST Swap MicroPool";
    const std::string version(tst::micropool::version);
    const std::string mocha = "Mocha console";
    const unsigned width = std::clamp(options.width, 20u, 200u);
    Block out{{}};

    Line summary{{" " + product, c_blue}, {dot, c_surface},
                 {"version " + version, c_overlay}};
    if (width >= 52) {
        summary.push_back({dot, c_surface});
        summary.push_back({mocha, c_overlay});
        summary.push_back({dot, c_surface});
        summary.push_back({mode_label(snapshot), mode_color(snapshot)});
    }

    if (options.unicode && width >= 44) {
        out.push_back(Line{{" ", c_text}, {std::string(mark[0]), c_blue},
                           {"   ", c_text}, {product, c_blue}});
        out.push_back(Line{{" ", c_text}, {std::string(mark[1]), c_blue},
                           {"   ", c_text}, {"version " + version, c_overlay}});
        out.push_back(Line{{" ", c_text}, {std::string(mark[2]), c_blue},
                           {"   ", c_text}, {mocha, c_overlay}, {dot, c_surface},
                           {mode_label(snapshot), mode_color(snapshot)}});
    } else if (options.unicode && width >= 24) {
        for (const auto row : mark)
            out.push_back(Line{{" ", c_text}, {std::string(row), c_blue}});
        if (width >= 30) {
            out.push_back(summary);
        } else {
            out.push_back(Line{{" " + product, c_blue}});
            out.push_back(Line{{" version " + version, c_overlay}});
        }
    } else if (width >= 52) {
        out.push_back(summary);
    } else {
        out.push_back(Line{{" " + product, c_blue}, {dot, c_surface},
                           {"version " + version, c_overlay}});
        out.push_back(Line{{" " + mocha, c_overlay}, {dot, c_surface},
                           {mode_label(snapshot), mode_color(snapshot)}});
    }
    out.push_back(Line{});

    if (identity_only) return out;
    const RuntimeConditions conditions = runtime_conditions(snapshot, options.unicode);
    const std::string glyph_done = options.unicode ? "\u2713" : "[ok]";
    const std::string glyph_off = options.unicode ? "\u2013" : "[--]";
    const std::string glyph_pending = options.unicode ? "\u2026" : "[..]";
    const std::string glyph_failed = options.unicode ? "\u2717" : "[!!]";
    const std::string glyph_warn = "!";
    auto add_field = [&](std::string_view glyph_text, std::string_view glyph_rgb,
                         std::string_view label, std::string value,
                         std::string_view value_rgb) {
        constexpr unsigned label_width = 12;
        const std::string padded =
            " " + std::string(label) +
            std::string(label.size() < label_width ? label_width - label.size() : 0, ' ');
        Line first{{" ", c_text}, {std::string(glyph_text), glyph_rgb}, {" ", c_text},
                   {padded.substr(1), c_overlay}, {"  ", c_text}};
        const unsigned used = 1 + static_cast<unsigned>(visible_width(glyph_text)) +
                              1 + label_width + 2;
        const std::string cleaned = clean(value, options.unicode);
        if (used + static_cast<unsigned>(visible_width(cleaned)) <= width) {
            first.push_back({cleaned, value_rgb});
            out.push_back(std::move(first));
            return;
        }
        out.push_back({{" ", c_text}, {std::string(glyph_text), glyph_rgb}, {" ", c_text},
                       {std::string(label), c_overlay}});
        const unsigned limit = width > 4 ? width - 4 : 1;
        for (const auto& row : wrap_text(cleaned, limit, options.unicode))
            out.push_back(Line{{"   ", c_text}, {row, value_rgb}});
    };

    std::string state = "Running";
    std::string_view state_rgb = c_green;
    std::string_view state_glyph = glyph_done;
    if (!snapshot.process_active) {
        state = "Stopped";
        state_rgb = c_overlay;
        state_glyph = glyph_off;
    } else if (conditions.paused) {
        state = "PAUSED";
        state_rgb = c_red;
        state_glyph = glyph_warn;
    } else if (conditions.recovering) {
        state = "RECOVERING";
        state_rgb = c_yellow;
        state_glyph = glyph_pending;
    }
    add_field(state_glyph, state_rgb, "State", state, state_rgb);
    add_field(glyph_done, c_green, "Endpoint",
              snapshot.bind_address + ":" + std::to_string(snapshot.port), c_text);

    std::string node = "Not attached";
    std::string_view node_rgb = c_overlay;
    std::string_view node_glyph = glyph_off;
    if (snapshot.daemon.present) {
        const auto view = node_status_view(snapshot);
        node = view.text;
        node_rgb = view.rgb;
        if (snapshot.daemon.synchronized) node_glyph = glyph_done;
        else if (node_rgb == c_red) node_glyph = glyph_failed;
        else node_glyph = glyph_warn;
    }
    add_field(node_glyph, node_rgb, "Node", node, node_rgb);

    std::string persistence = "Disabled";
    std::string_view persistence_rgb = c_yellow;
    std::string_view persistence_glyph = glyph_off;
    if (snapshot.persistence.enabled) {
        persistence = snapshot.persistence.healthy ? "Healthy" : "UNHEALTHY";
        persistence_rgb = snapshot.persistence.healthy ? c_green : c_red;
        persistence_glyph = snapshot.persistence.healthy ? glyph_done : glyph_failed;
    }
    add_field(persistence_glyph, persistence_rgb, "Persistence",
              persistence, persistence_rgb);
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
            const std::string field_name(name);
            yyjson_doc_free(doc);
            error = "unknown preferences field: " + field_name;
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

std::string render_banner(const PoolTelemetrySnapshot& snapshot, const Options& options, bool identity_only) {
    return render_block(banner_identity_block(snapshot, options, identity_only), options);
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
    case 'S': block = panel_shares(snapshot, options, state); break;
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

std::string render_event(std::string_view timestamp, std::string_view label,
                         std::string_view message, EventTone tone, const Options& options) {
    const auto rgb = tone == EventTone::success ? c_green :
        tone == EventTone::warning ? c_yellow : tone == EventTone::error ? c_red :
        tone == EventTone::info ? c_sapphire : label == "CONSOLE" ? c_teal : c_overlay;
    return rich_event(timestamp, label, rgb, {{std::string(message),
        tone == EventTone::warning || tone == EventTone::error ? rgb : c_text}}, options);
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
    mining_pause_reason_ = effective_pause_reason(s);
    block_states_.clear();
    for (const auto& c : s.blocks.candidates)
        block_states_.push_back({c.admission_sequence, c.state, c.submission_attempts});
}

std::vector<std::string> EventTracker::diff(const PoolTelemetrySnapshot& s,
                                            const Options& options,
                                            const std::string& timestamp) {
    if (!initialized_) {
        prime(s);
        return {};
    }
    std::vector<std::string> lines;
    const Span dot{options.unicode ? " \u00b7 " : " | ", c_surface};
    const auto emit = [&](std::string_view kind, std::string_view rgb, const Line& body) {
        lines.push_back(rich_event(timestamp, kind, rgb, body, options));
    };
    const auto share = [&](std::string_view kind, std::string_view rgb,
                           std::uint64_t previous, std::uint64_t current) {
        std::string number = "#" + fmt_uint(previous + 1);
        if (current > previous + 1) number += "-#" + fmt_uint(current);
        Line body{{number, c_overlay}};
        if (kind == "ACCEPT") { body.push_back(dot); body.push_back({"pool-verified", rgb}); }
        emit(kind, rgb, body);
    };
    if (s.pool.rejected_shares > rejected_shares_)
        share("REJECT", c_red, rejected_shares_, s.pool.rejected_shares);
    if (s.pool.stale_shares > stale_shares_)
        share("STALE", c_yellow, stale_shares_, s.pool.stale_shares);
    if (s.pool.duplicate_submissions > duplicate_submissions_)
        emit("DUP", c_overlay, {{"Duplicate submissions ", c_overlay},
                              {fmt_count(s.pool.duplicate_submissions), c_text}});
    if (s.pool.mismatched_submissions > mismatched_submissions_)
        emit("MISMATCH", c_yellow, {{"Mismatched submissions ", c_overlay},
                                    {fmt_count(s.pool.mismatched_submissions), c_yellow}});
    if (options.accepted_notifications && s.pool.accepted_shares > accepted_shares_)
        share("ACCEPT", c_green, accepted_shares_, s.pool.accepted_shares);
    if (options.job_notifications && s.pool.jobs_issued > jobs_issued_) {
        Line body;
        if (s.network.height) {
            body = {{"Height ", c_overlay}, {fmt_uint(*s.network.height), c_text}, dot,
                    {"Diff ", c_overlay}, {s.network.difficulty.empty() ? "N/A" :
                    s.network.difficulty, c_sapphire}, dot};
        }
        body.push_back({"Jobs issued ", c_overlay});
        body.push_back({fmt_uint(s.pool.jobs_issued), c_sapphire});
        emit("JOB", c_sapphire, body);
    }
    const std::string daemon_state = s.daemon.present ? s.daemon.state : "not_attached";
    if (daemon_state != daemon_state_) {
        const auto tone = s.daemon.present ?
            daemon_state_color(daemon_state, !s.daemon.last_error.empty()) : c_overlay;
        Line body{{"Daemon ", c_overlay}, {s.daemon.present ? daemon_state :
            template_source_label(s.template_source), tone}};
        if (s.daemon.present && s.daemon.observed_height) {
            body.push_back(dot);
            body.push_back({"Height ", c_overlay});
            body.push_back({fmt_uint(*s.daemon.observed_height), c_text});
        }
        emit("NET", tone, body);
        daemon_state_ = daemon_state;
    }
    const std::string daemon_error = s.daemon.present ? s.daemon.last_error : std::string{};
    if (daemon_error != daemon_error_ && !daemon_error.empty()) {
        emit("NET", c_red, {{"Daemon error", c_red}, dot, {daemon_error, c_text}});
        daemon_error_ = daemon_error;
    } else if (daemon_error.empty()) {
        daemon_error_.clear();
    }
    if (s.persistence.enabled != persistence_enabled_) {
        emit("STORAGE", s.persistence.enabled ? c_green : c_yellow,
             {{s.persistence.enabled ? "Persistence enabled" : "Persistence disabled", c_text}});
        persistence_enabled_ = s.persistence.enabled;
    }
    if (s.persistence.enabled && s.persistence.healthy != persistence_healthy_) {
        emit("STORAGE", s.persistence.healthy ? c_green : c_red,
             {{s.persistence.healthy ? "Persistence recovered" : "Persistence UNHEALTHY",
               s.persistence.healthy ? c_green : c_red}});
        persistence_healthy_ = s.persistence.healthy;
    }
    const std::string pause_reason = effective_pause_reason(s);
    if (pause_reason != mining_pause_reason_) {
        Line body{{pause_reason.empty() ? "Mining resumed" : "Mining paused",
                   pause_reason.empty() ? c_green : c_yellow}};
        if (!pause_reason.empty()) { body.push_back(dot); body.push_back({pause_reason, c_text}); }
        emit("STORAGE", pause_reason.empty() ? c_green : c_yellow, body);
        mining_pause_reason_ = pause_reason;
    }
    for (const auto& c : s.blocks.candidates) {
        const auto known = std::find_if(block_states_.begin(), block_states_.end(),
            [&](const BlockEventState& previous) { return previous.sequence == c.admission_sequence; });
        const bool new_candidate = known == block_states_.end();
        const bool changed = new_candidate || known->state != c.state ||
            (!c.archived && c.submission_attempts > known->attempts);
        if (changed) {
            auto status = block_event_status(c.state, options.unicode);
            auto status_rgb = block_state_color(c.state);
            if (c.archived && new_candidate) {
                status = c.state;
                status_rgb = c_overlay;
            } else if (!new_candidate && c.state == "confirmed" && known->state == "matured") {
                status = "Maturity revoked (confirmed)";
                status_rgb = c_yellow;
            } else if (!new_candidate && c.state == "confirmed" &&
                       (known->state == "orphaned" || known->state == "rejected" ||
                        known->state == "submission_not_sent")) {
                status = std::string(options.unicode ? "\u2713 " : "[ok] ") + "Canonical restored";
            }
            constexpr unsigned kBlockLabelColumn = 5;
            constexpr unsigned kMinHeightWidth = 8;
            constexpr unsigned kOutcomeWidth = 18;
            constexpr unsigned kAgeWidth = 9;
            constexpr unsigned kRetryWidth = 10;
            constexpr unsigned kMaxHashWidth = 17;
            constexpr unsigned kGutterWidth = 2;

            const auto status_width = 16u;
            const auto height = fmt_uint(c.height);
            const unsigned height_width = std::max(
                kMinHeightWidth, static_cast<unsigned>(visible_width(height)));
            const auto compact_status = [&]() -> std::string {
                if (c.archived && new_candidate) return "Archived " + c.state;
                if (status == "Maturity revoked (confirmed)") return "Maturity revoked";
                if (visible_width(status) <= status_width) return status;
                if (c.state == "submission_attempted") return "Submit attempted";
                if (c.state == "submission_pending") return "Submit pending";
                if (c.state == "submission_not_sent") return "Not sent";
                if (c.state == "pending_durable_admission") return "Awaiting durable";
                if (c.state == "awaiting_eligibility") return "Eligibility wait";
                if (c.state == "admitted") return "Admitted";
                if (c.state == "discovered") return "Discovered";
                if (c.state == "locally_verified") return "Verified";
                if (c.state == "constructed") return "Constructed";
                if (c.state == "confirmed") return options.unicode ? "\u2713 Restored" : "[ok] Restored";
                return status;
            }();
            std::string outcome = compact_status;
            if (!c.archived && c.confirmations > 0) {
                const std::string check = options.unicode ? "\u2713 " : "[ok] ";
                const auto count = fmt_uint(c.confirmations);
                if (c.state == "confirmed" && status == check + "Confirmed") {
                    outcome = check + count +
                        (c.confirmations == 1 ? " confirmation" : " confirmations");
                } else if (c.state == "matured" && status == check + "Matured") {
                    // No duplicate "Confirmed" wording; keep the matured count.
                    outcome = status + " " + count + " conf.";
                } else {
                    const std::string suffix = " " + count + " conf.";
                    if (visible_width(compact_status) + visible_width(suffix) <= kOutcomeWidth)
                        outcome = compact_status + suffix;
                }
            }
            const unsigned outcome_width = std::max(
                kOutcomeWidth, static_cast<unsigned>(visible_width(outcome)));
            std::string age;
            if (c.discovered_unix_ms && *c.discovered_unix_ms != 0 &&
                s.generated_unix_ms >= *c.discovered_unix_ms) {
                const auto ms = s.generated_unix_ms - *c.discovered_unix_ms;
                age = "age " + (ms < 1000 ? fmt_uint(ms) + "ms" :
                    ms < 60000 ? fmt_uint(ms / 1000) + "s" :
                    ms < 3600000 ? fmt_uint(ms / 60000) + "m" :
                    ms < 86400000 ? fmt_uint(ms / 3600000) + "h" :
                    fmt_uint(ms / 86400000) + "d");
            }
            const auto retries = c.submission_attempts > 1 && !c.archived
                ? c.submission_attempts - 1 : 0;
            const auto retry = retries
                ? fmt_uint(retries) + (retries == 1 ? " retry" : " retries") : std::string();

            const unsigned prefix_width = 8 + 2 + kBlockLabelColumn + 2;
            const unsigned available = options.width > prefix_width
                ? options.width - prefix_width : 1;
            const unsigned fixed_width = height_width + outcome_width + kAgeWidth +
                kRetryWidth + 4 * kGutterWidth;
            if (options.width < 80 || available <= fixed_width) {
                // Keep full lifecycle semantics when the fixed block layout cannot fit.
                Line body{{height, c_text}, {"  ", c_text}, {outcome, status_rgb}};
                if (!age.empty()) {
                    body.push_back({"  ", c_text});
                    body.push_back({age, c_overlay});
                }
                if (!retry.empty()) {
                    body.push_back({"  ", c_text});
                    body.push_back({retry, c_yellow});
                }
                lines.push_back(rich_event(timestamp, "BLOCK", c_mauve, body, options,
                                           kBlockLabelColumn));
            } else {
                unsigned hash_width = available - fixed_width;
                if (hash_width > kMaxHashWidth) hash_width = kMaxHashWidth;
                Line body;
                const auto field = [&](std::string value, unsigned width, std::string_view rgb) {
                    if (!body.empty()) body.push_back({std::string(kGutterWidth, ' '), c_text});
                    const auto cells = static_cast<unsigned>(visible_width(value));
                    if (cells > width) {
                        body.push_back({std::move(value), rgb});
                        return;
                    }
                    if (!value.empty()) body.push_back({std::move(value), rgb});
                    if (cells < width) body.push_back({std::string(width - cells, ' '), c_text});
                };
                field(height, height_width, c_text);
                field(outcome, outcome_width, status_rgb);
                const auto hash = c.block_hash.empty() ? std::string{}
                    : clip(c.block_hash, hash_width, options.unicode);
                field(hash, hash_width, c_overlay);
                field(age, kAgeWidth, c_overlay);
                field(retry, kRetryWidth, c_yellow);
                while (!body.empty()) {
                    auto& last = body.back();
                    const auto end = last.text.find_last_not_of(' ');
                    if (end == std::string::npos) {
                        body.pop_back();
                        continue;
                    }
                    if (end + 1 < last.text.size()) last.text.resize(end + 1);
                    break;
                }
                lines.push_back(rich_event(timestamp, "BLOCK", c_mauve, body, options,
                                           kBlockLabelColumn));
            }
            if (c.eligibility_failed)
                lines.push_back(rich_event(timestamp, "BLOCK", c_red,
                    Line{{"Eligibility failed at height " + height, c_red}}, options,
                    kBlockLabelColumn));
        }
        if (new_candidate)
            block_states_.push_back({c.admission_sequence, c.state, c.submission_attempts});
        else {
            known->state = c.state;
            known->attempts = std::max(known->attempts, c.submission_attempts);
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
            p.field("Nettype", config.daemon_expected_nettype, c_teal);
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
            p.field("Data source",
                    config.mock_rpc_port != 0
                        ? "Mock RPC at " + config.mock_rpc_host + ":" +
                              std::to_string(config.mock_rpc_port)
                        : "Packaged fixture at height " +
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
        if (!ask_text(input, output, "Mock RPC port (0 = packaged fixture):", "0",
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
