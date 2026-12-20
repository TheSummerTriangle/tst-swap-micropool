// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Swap MicroPool contributors
#include "tst/micropool/framing.hpp"
#include "test_support.hpp"

#include <array>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <vector>

using namespace tst::micropool;

int main() {
    mp_test::Runner test("mp-framing-tests");

    {
        FrameDecoder decoder;
        std::vector<std::string> frames;
        MP_CHECK(test, decoder.feed("", frames));
        MP_CHECK(test, frames.empty());
        MP_CHECK(test, decoder.feed("hello\n", frames));
        MP_EQ(test, frames.size(), 1u);
        MP_EQ_STRING(test, frames[0], "hello");
        MP_EQ(test, decoder.buffered_bytes(), 0u);
        frames.clear();
        MP_CHECK(test, decoder.feed("a\nbb\nccc\n", frames));
        MP_EQ(test, frames.size(), 3u);
        MP_EQ_STRING(test, frames[0], "a");
        MP_EQ_STRING(test, frames[1], "bb");
        MP_EQ_STRING(test, frames[2], "ccc");
        MP_CHECK(test, !decoder.poisoned());
        MP_CHECK(test, decoder.error() == FrameError::none);
    }

    {
        FrameDecoder decoder;
        std::vector<std::string> frames;
        MP_CHECK(test, decoder.feed(std::string_view("a\r\nbb\r\n"), frames));
        MP_EQ(test, frames.size(), 2u);
        MP_EQ_STRING(test, frames[0], "a");
        MP_EQ_STRING(test, frames[1], "bb");
    }

    {
        FrameDecoder decoder{FrameDecoderConfig{16, false}};
        std::vector<std::string> frames;
        MP_CHECK(test, decoder.feed("a\r\n", frames));
        MP_EQ(test, frames.size(), 1u);
        MP_EQ_STRING(test, frames[0], "a\r");
    }

    {
        FrameDecoder decoder;
        std::vector<std::string> frames;
        MP_CHECK(test, !decoder.feed("\n", frames));
        MP_CHECK(test, frames.empty());
        MP_CHECK(test, decoder.poisoned());
        MP_CHECK(test, decoder.error() == FrameError::empty_frame);
        MP_CHECK(test, !decoder.feed("valid\n", frames));
        MP_CHECK(test, frames.empty());
        MP_CHECK(test, decoder.finish() == EofStatus::poisoned);
        decoder.reset();
        MP_CHECK(test, !decoder.poisoned());
        MP_CHECK(test, decoder.feed("after\n", frames));
        MP_EQ(test, frames.size(), 1u);
        MP_EQ_STRING(test, frames[0], "after");
    }

    {
        FrameDecoder decoder;
        std::vector<std::string> frames;
        MP_CHECK(test, !decoder.feed("\r\n", frames));
        MP_CHECK(test, decoder.error() == FrameError::empty_frame);
    }

    {
        FrameDecoder decoder{FrameDecoderConfig{4, true}};
        std::vector<std::string> frames;
        MP_CHECK(test, decoder.feed("abcd\n", frames));
        MP_EQ(test, frames.size(), 1u);
        MP_EQ_STRING(test, frames[0], "abcd");
        frames.clear();
        MP_CHECK(test, decoder.feed("abcd\r\n", frames));
        MP_EQ(test, frames.size(), 1u);
        MP_EQ_STRING(test, frames[0], "abcd");
        frames.clear();
        MP_CHECK(test, decoder.feed("abc\r\r\n", frames));
        MP_EQ(test, frames.size(), 1u);
        MP_EQ_STRING(test, frames[0], "abc\r");
    }

    {
        FrameDecoder decoder{FrameDecoderConfig{4, true}};
        std::vector<std::string> frames;
        MP_CHECK(test, !decoder.feed("abcde\n", frames));
        MP_CHECK(test, frames.empty());
        MP_CHECK(test, decoder.error() == FrameError::oversized_frame);
        MP_CHECK(test, decoder.buffered_bytes() == 0u);
        MP_CHECK(test, !decoder.feed("ab\n", frames));
        MP_CHECK(test, decoder.finish() == EofStatus::poisoned);
    }

    {
        FrameDecoder decoder{FrameDecoderConfig{4, true}};
        std::vector<std::string> frames;
        MP_CHECK(test, !decoder.feed("abcde\r\n", frames));
        MP_CHECK(test, frames.empty());
        MP_CHECK(test, decoder.error() == FrameError::oversized_frame);
    }

    {
        FrameDecoder decoder{FrameDecoderConfig{4, true}};
        std::vector<std::string> frames;
        MP_CHECK(test, decoder.feed("abcd\r", frames));
        MP_EQ(test, decoder.buffered_bytes(), 5u);
        MP_CHECK(test, frames.empty());
        MP_CHECK(test, decoder.finish() == EofStatus::incomplete_frame);
        MP_CHECK(test, frames.empty());
        MP_EQ(test, decoder.buffered_bytes(), 0u);
        MP_CHECK(test, decoder.finish() == EofStatus::clean);
        MP_CHECK(test, !decoder.poisoned());
    }

    {
        FrameDecoder decoder{FrameDecoderConfig{4, true}};
        std::vector<std::string> frames;
        MP_CHECK(test, !decoder.feed("abcde", frames));
        MP_CHECK(test, decoder.error() == FrameError::oversized_frame);
        MP_CHECK(test, decoder.buffered_bytes() == 0u);
    }

    {
        FrameDecoder decoder{FrameDecoderConfig{2, false}};
        std::vector<std::string> frames;
        MP_CHECK(test, decoder.feed("ab\n", frames));
        MP_EQ(test, frames.size(), 1u);
        MP_EQ_STRING(test, frames[0], "ab");
        frames.clear();
        MP_CHECK(test, !decoder.feed("ab\r\n", frames));
        MP_CHECK(test, decoder.error() == FrameError::oversized_frame);
    }

    {
        FrameDecoder decoder{FrameDecoderConfig{1, true}};
        std::vector<std::string> frames;
        MP_CHECK(test, decoder.feed("a\n", frames));
        MP_EQ_STRING(test, frames[0], "a");
        frames.clear();
        MP_CHECK(test, decoder.feed("\r\n", frames) == false);
        MP_CHECK(test, decoder.error() == FrameError::empty_frame);
    }

    {
        FrameDecoder decoder{FrameDecoderConfig{4, true}};
        std::vector<std::string> frames;
        MP_CHECK(test, !decoder.feed("ok\nabcde", frames));
        MP_EQ(test, frames.size(), 1u);
        MP_EQ_STRING(test, frames[0], "ok");
        MP_CHECK(test, decoder.poisoned());
        MP_CHECK(test, !decoder.feed("more\n", frames));
        MP_EQ(test, frames.size(), 1u);
    }

    {
        bool threw = false;
        try {
            FrameDecoder bad{FrameDecoderConfig{0, true}};
            (void)bad;
        } catch (const std::invalid_argument&) {
            threw = true;
        }
        MP_CHECK(test, threw);
        threw = false;
        try {
            FrameDecoder bad{FrameDecoderConfig{1024 * 1024 + 1, true}};
            (void)bad;
        } catch (const std::invalid_argument&) {
            threw = true;
        }
        MP_CHECK(test, threw);
    }

    {
        FrameDecoder decoder;
        std::vector<std::string> frames;
        const std::string binary("a\0b\n", 4);
        MP_CHECK(test, decoder.feed(binary, frames));
        MP_EQ(test, frames.size(), 1u);
        MP_EQ(test, frames[0].size(), 3u);
        MP_CHECK(test, frames[0][1] == '\0');
    }

    {
        const std::string wire = "{\"a\":1}\n{\"b\":2}\r\n{\"c\":3}\n\"x\"\n";
        const std::array<std::string, 4> expected = {"{\"a\":1}", "{\"b\":2}", "{\"c\":3}",
                                                     "\"x\""};
        for (std::size_t split = 0; split <= wire.size(); ++split) {
            FrameDecoder decoder;
            std::vector<std::string> frames;
            MP_CHECK(test, decoder.feed(std::string_view(wire).substr(0, split), frames));
            MP_CHECK(test, decoder.feed(std::string_view(wire).substr(split), frames));
            MP_EQ(test, frames.size(), expected.size());
            for (std::size_t i = 0; i < expected.size() && i < frames.size(); ++i)
                MP_EQ_STRING(test, frames[i], expected[i]);
            MP_CHECK(test, decoder.finish() == EofStatus::clean);
        }

        FrameDecoder bytewise;
        std::vector<std::string> frames;
        for (const char c : wire)
            MP_CHECK(test, bytewise.feed(std::string_view(&c, 1), frames));
        MP_EQ(test, frames.size(), expected.size());
        for (std::size_t i = 0; i < expected.size() && i < frames.size(); ++i)
            MP_EQ_STRING(test, frames[i], expected[i]);
    }

    {
        FrameDecoder decoder;
        std::vector<std::string> frames;
        MP_CHECK(test, decoder.feed("one\ntwo", frames));
        MP_EQ(test, frames.size(), 1u);
        MP_EQ_STRING(test, frames[0], "one");
        MP_CHECK(test, decoder.finish() == EofStatus::incomplete_frame);
        MP_EQ(test, frames.size(), 1u);
        MP_CHECK(test, decoder.finish() == EofStatus::clean);
    }

    {
        FrameDecoder decoder;
        std::vector<std::string> frames;
        std::string exact(max_frame_bytes, 'x');
        MP_CHECK(test, decoder.feed(exact, frames));
        MP_EQ(test, decoder.buffered_bytes(), exact.size());
        MP_CHECK(test, decoder.feed("\n", frames));
        MP_EQ(test, frames.size(), 1u);
        MP_EQ(test, frames[0].size(), max_frame_bytes);
        frames.clear();
        FrameDecoder oversized;
        std::string too_long(max_frame_bytes + 1, 'x');
        MP_CHECK(test, !oversized.feed(too_long, frames));
        MP_CHECK(test, oversized.error() == FrameError::oversized_frame);
        frames.clear();
        FrameDecoder crlf_exact;
        MP_CHECK(test, crlf_exact.feed(exact, frames));
        MP_CHECK(test, crlf_exact.feed("\r\n", frames));
        MP_EQ(test, frames.size(), 1u);
        MP_EQ(test, frames[0].size(), max_frame_bytes);
    }

    return test.finish();
}
