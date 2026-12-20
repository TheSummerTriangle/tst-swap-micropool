// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Swap MicroPool contributors
#pragma once

#include "tst/micropool/limits.hpp"

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace tst::micropool {

enum class FrameError {
    none,
    empty_frame,
    oversized_frame,
};

struct FrameDecoderConfig {
    std::size_t max_frame_bytes = tst::micropool::max_frame_bytes;
    bool allow_crlf = true;
};

enum class EofStatus {
    clean,
    incomplete_frame,
    poisoned,
};

// Stateful per-connection decoder for newline-delimited frames. The decoder
// never buffers more than max_frame_bytes + 1 bytes (the extra byte holds a
// pending CR before LF), reports empty and oversized lines as terminal errors,
// and never dispatches an incomplete frame at EOF.
class FrameDecoder {
public:
    explicit FrameDecoder(FrameDecoderConfig config = {});

    // Append complete frames in order. Returns false once the decoder is
    // poisoned; complete frames before the offending byte remain appended.
    // After a terminal error all further calls fail without dispatching.
    bool feed(std::span<const std::uint8_t> input, std::vector<std::string>& frames);
    bool feed(std::string_view input, std::vector<std::string>& frames);

    // Signals EOF. A trailing partial line is discarded without dispatch.
    EofStatus finish() noexcept;

    FrameError error() const noexcept { return error_; }
    bool poisoned() const noexcept { return error_ != FrameError::none; }
    std::size_t buffered_bytes() const noexcept { return buffer_.size(); }
    std::size_t max_frame_bytes() const noexcept { return config_.max_frame_bytes; }
    bool crlf_enabled() const noexcept { return config_.allow_crlf; }

    // Only for starting a fresh connection on a decoder object.
    void reset() noexcept;

private:
    bool feed_bytes(const std::uint8_t* data, std::size_t size,
                    std::vector<std::string>& frames);
    bool poison(FrameError error) noexcept;

    FrameDecoderConfig config_;
    std::vector<std::uint8_t> buffer_;
    FrameError error_ = FrameError::none;
};

std::string_view describe(FrameError error) noexcept;
std::string_view describe(EofStatus status) noexcept;

} // namespace tst::micropool
