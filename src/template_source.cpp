// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Swap MicroPool contributors
#include "tst/micropool/template_source.hpp"

#include "tst/micropool/block_template.hpp"
#include "tst/micropool/integer.hpp"
#include "tst/micropool/protocol.hpp"

#include <fstream>
#include <sstream>
#include <utility>
#include <vector>

namespace tst::micropool {
namespace {

std::string trim(std::string text) {
    while (!text.empty() && (text.back() == '\r' || text.back() == '\n')) text.pop_back();
    return text;
}

std::optional<Bytes> hex_bytes(std::string_view text, std::string& error) {
    if (text.size() % 2 != 0 || text.empty()) {
        error = "fixture hex field has invalid length";
        return std::nullopt;
    }
    Bytes out;
    out.reserve(text.size() / 2);
    auto nybble = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    };
    for (std::size_t i = 0; i < text.size(); i += 2) {
        const int high = nybble(text[i]);
        const int low = nybble(text[i + 1]);
        if (high < 0 || low < 0) {
            error = "fixture hex field contains non-hex data";
            return std::nullopt;
        }
        out.push_back(static_cast<std::uint8_t>((high << 4) | low));
    }
    return out;
}

} // namespace

std::string_view describe(TemplateTransition transition) noexcept {
    switch (transition) {
    case TemplateTransition::none: return "none";
    case TemplateTransition::initial_publication: return "initial_publication";
    case TemplateTransition::identical_template: return "identical_template";
    case TemplateTransition::same_parent_new_template: return "same_parent_new_template";
    case TemplateTransition::height_advance: return "height_advance";
    case TemplateTransition::same_height_parent_change: return "same_height_parent_change";
    case TemplateTransition::lower_height_chain_transition:
        return "lower_height_chain_transition";
    case TemplateTransition::unknown_parent_ancestry:
        return "unknown_parent_ancestry";
    case TemplateTransition::explicit_reorganization: return "explicit_reorganization";
    case TemplateTransition::template_unavailable: return "template_unavailable";
    }
    return "unknown";
}

MockTemplateSource::MockTemplateSource(std::size_t capacity)
    : capacity_(capacity == 0 ? 1 : capacity) {}

bool MockTemplateSource::enqueue(TemplateSourceEvent event) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (queue_.size() >= capacity_) return false;
        queue_.push_back(std::move(event));
    }
    // P1-A: signal after the event is visible and the queue lock is released.
    wake_.notify();
    return true;
}

bool MockTemplateSource::publish(TemplatePublication publication) {
    TemplateSourceEvent event;
    event.kind = TemplateSourceEventKind::publish;
    event.publication = std::move(publication);
    return enqueue(std::move(event));
}

bool MockTemplateSource::publish_batch(
    const std::vector<TemplatePublication>& publications) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (queue_.size() + publications.size() > capacity_) return false;
        for (const auto& publication : publications) {
            TemplateSourceEvent event;
            event.kind = TemplateSourceEventKind::publish;
            event.publication = publication;
            queue_.push_back(std::move(event));
        }
    }
    if (!publications.empty()) wake_.notify();
    return true;
}

bool MockTemplateSource::reorg(TemplatePublication publication) {
    publication.reorg = true;
    return publish(std::move(publication));
}

bool MockTemplateSource::unavailable() {
    TemplateSourceEvent event;
    event.kind = TemplateSourceEventKind::unavailable;
    return enqueue(std::move(event));
}

bool MockTemplateSource::expire() {
    TemplateSourceEvent event;
    event.kind = TemplateSourceEventKind::expire;
    return enqueue(std::move(event));
}

bool MockTemplateSource::poll(TemplateSourceEvent& event) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (queue_.empty()) return false;
    event = std::move(queue_.front());
    queue_.pop_front();
    return true;
}

bool MockTemplateSource::set_owner_wake(std::function<void()> notify) {
    wake_.set(std::move(notify));
    return true;
}

std::size_t MockTemplateSource::pending() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return queue_.size();
}

FixtureTemplateLoad load_fixture_template(
    const std::string& fixture_txt_path, const std::string& block_path,
    std::string template_id,
    std::optional<UInt128> network_difficulty_override) {
    FixtureTemplateLoad result;
    std::ifstream text_file(fixture_txt_path);
    if (!text_file) {
        result.error = "cannot open fixture text file: " + fixture_txt_path;
        return result;
    }
    std::vector<std::string> lines;
    std::string line;
    while (std::getline(text_file, line)) lines.push_back(trim(std::move(line)));
    if (lines.size() != 7) {
        result.error = "fixture text file must contain seven lines";
        return result;
    }
    std::string hex_error;
    auto hashing_blob = hex_bytes(lines[0], hex_error);
    if (!hashing_blob) {
        result.error = hex_error;
        return result;
    }
    const auto difficulty = parse_uint128_decimal(lines[3]);
    if (!difficulty) {
        result.error = "fixture difficulty is not a positive 128-bit decimal integer";
        return result;
    }
    if (difficulty.value.is_zero()) {
        result.error = "fixture difficulty must be positive";
        return result;
    }
    std::ifstream block_file(block_path);
    if (!block_file) {
        result.error = "cannot open block fixture file: " + block_path;
        return result;
    }
    std::string block_text;
    std::getline(block_file, block_text);
    block_text = trim(std::move(block_text));
    auto block_bytes = hex_bytes(block_text, hex_error);
    if (!block_bytes) {
        result.error = hex_error;
        return result;
    }
    const auto parsed = parse_block_template(*block_bytes);
    if (!parsed) {
        result.error = "fixture block failed template parsing: " +
                       std::string(describe(parsed.error));
        return result;
    }
    TemplatePublication publication;
    publication.template_id = template_id.empty()
                                  ? "fixture-" + std::to_string(parsed.value.coinbase_height)
                                  : std::move(template_id);
    publication.block_template_blob = std::move(*block_bytes);
    publication.block_hashing_blob = std::move(*hashing_blob);
    publication.metadata.height = parsed.value.coinbase_height;
    publication.metadata.previous_hash = parsed.value.header.previous_hash;
    publication.metadata.network_difficulty =
        network_difficulty_override.value_or(difficulty.value);
    result.ok = true;
    result.publication = std::move(publication);
    return result;
}

} // namespace tst::micropool
