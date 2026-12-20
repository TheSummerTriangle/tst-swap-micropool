// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Swap MicroPool contributors
#include "tst/micropool/framing.hpp"

#include <stdexcept>

namespace tst::micropool {
namespace {
constexpr std::size_t max_configurable_frame_bytes = 1024 * 1024;
}

FrameDecoder::FrameDecoder(FrameDecoderConfig config) : config_(config) {
    if (config_.max_frame_bytes == 0 || config_.max_frame_bytes > max_configurable_frame_bytes)
        throw std::invalid_argument("max_frame_bytes out of supported range");
    buffer_.reserve(config_.max_frame_bytes + (config_.allow_crlf ? 1u : 0u));
}

bool FrameDecoder::poison(FrameError error) noexcept {
    error_ = error;
    buffer_.clear();
    return false;
}

bool FrameDecoder::feed(std::span<const std::uint8_t> input,
                        std::vector<std::string>& frames) {
    return feed_bytes(input.data(), input.size(), frames);
}

bool FrameDecoder::feed(std::string_view input, std::vector<std::string>& frames) {
    return feed_bytes(reinterpret_cast<const std::uint8_t*>(input.data()), input.size(), frames);
}

bool FrameDecoder::feed_bytes(const std::uint8_t* data, std::size_t size,
                              std::vector<std::string>& frames) {
    if (poisoned()) return false;
    if (size == 0) return true;

    const std::size_t max = config_.max_frame_bytes;
    const std::size_t cr_extra = config_.allow_crlf ? 1u : 0u;

    for (std::size_t i = 0; i < size; ++i) {
        const std::uint8_t byte = data[i];
        if (byte == static_cast<std::uint8_t>('\n')) {
            std::size_t payload_size = buffer_.size();
            if (config_.allow_crlf && payload_size > 0 &&
                buffer_[payload_size - 1] == static_cast<std::uint8_t>('\r'))
                --payload_size;
            if (payload_size > max) return poison(FrameError::oversized_frame);
            if (payload_size == 0) return poison(FrameError::empty_frame);
            frames.emplace_back(reinterpret_cast<const char*>(buffer_.data()), payload_size);
            buffer_.clear();
            continue;
        }

        if (buffer_.size() >= max) {
            if (config_.allow_crlf && buffer_.size() == max &&
                byte == static_cast<std::uint8_t>('\r')) {
                buffer_.push_back(byte);
                continue;
            }
            return poison(FrameError::oversized_frame);
        }
        if (buffer_.size() + 1 > max + cr_extra)
            return poison(FrameError::oversized_frame);
        buffer_.push_back(byte);
    }
    return true;
}

EofStatus FrameDecoder::finish() noexcept {
    if (poisoned()) return EofStatus::poisoned;
    if (!buffer_.empty()) {
        buffer_.clear();
        return EofStatus::incomplete_frame;
    }
    return EofStatus::clean;
}

void FrameDecoder::reset() noexcept {
    buffer_.clear();
    error_ = FrameError::none;
}

std::string_view describe(FrameError error) noexcept {
    switch (error) {
    case FrameError::none: return "ok";
    case FrameError::empty_frame: return "empty frame";
    case FrameError::oversized_frame: return "oversized frame";
    }
    return "unknown frame error";
}

std::string_view describe(EofStatus status) noexcept {
    switch (status) {
    case EofStatus::clean: return "clean";
    case EofStatus::incomplete_frame: return "incomplete frame";
    case EofStatus::poisoned: return "poisoned decoder";
    }
    return "unknown eof status";
}

} // namespace tst::micropool
