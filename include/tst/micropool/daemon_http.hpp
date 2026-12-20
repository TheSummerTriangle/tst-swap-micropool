// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Swap MicroPool contributors
#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace tst::micropool {

// Strict bounds for the narrow HTTP/1.1 response parser used by the daemon RPC
// worker. The parser is intentionally not a general-purpose HTTP client: it
// accepts status 200 responses carrying a Content-Length body and rejects
// chunked/compressed/ambiguous framing explicitly.
struct HttpLimits {
    std::size_t max_header_bytes = 16 * 1024;
    std::size_t max_header_lines = 128;
    std::size_t max_header_line_bytes = 8192;
    std::size_t max_body_bytes = 4 * 1024 * 1024;
};

enum class HttpError {
    none,
    malformed_status_line,
    unsupported_http_version,
    status_not_200,
    header_too_large,
    too_many_headers,
    header_line_too_long,
    malformed_header,
    duplicate_content_length,
    missing_content_length,
    invalid_content_length,
    unsupported_transfer_encoding,
    unsupported_content_encoding,
    unsupported_content_type,
    body_too_large,
    truncated_body,
    malformed_chunk,
    malformed_response,
};

struct HttpHead {
    int status_code = 0;
    std::size_t content_length = 0;
    std::string content_type;
};

struct HttpHeadResult {
    HttpError error = HttpError::none;
    std::string detail;
    HttpHead value{};

    explicit operator bool() const noexcept { return error == HttpError::none; }
};

struct HttpResponse {
    HttpHead head;
    std::vector<std::uint8_t> body;
};

struct HttpResponseResult {
    HttpError error = HttpError::none;
    std::string detail;
    HttpResponse value{};

    explicit operator bool() const noexcept { return error == HttpError::none; }
};

// Parses a complete HTTP response head (without the terminating blank line,
// which callers locate before invoking this function).
HttpHeadResult parse_http_head(std::span<const std::uint8_t> head_bytes,
                               const HttpLimits& limits);

// Parses a complete HTTP response buffer. Used by unit tests and the worker
// after framing; validates Content-Length and rejects trailing bytes.
HttpResponseResult parse_http_response(std::span<const std::uint8_t> raw,
                                       const HttpLimits& limits);

struct HttpRequestOptions {
    std::string host = "127.0.0.1";
    std::uint16_t port = 0;
    std::string path = "/json_rpc";
    std::string body;
    HttpLimits limits;
    std::uint64_t connect_timeout_ms = 500;
    std::uint64_t request_timeout_ms = 1000;
    std::size_t max_request_body_bytes = 1024 * 1024;
    const std::atomic<bool>* cancel_flag = nullptr;
    // Optional transmission authorization fences. Returning false aborts
    // before any request bytes are written (authorization_denied).
    std::function<bool()> authorize_after_connect;
    std::function<bool()> authorize_pre_write;
};

enum class HttpTransportError {
    none,
    invalid_endpoint,
    connect_refused,
    connect_timeout,
    connection_reset,
    timeout,
    io_error,
    cancelled,
    authorization_denied,
    unsupported_encoding,
    status_not_200,
    malformed_response,
    body_too_large,
    truncated_body,
    header_too_large,
    malformed_headers,
};

struct HttpTransportResult {
    HttpTransportError error = HttpTransportError::none;
    std::string detail;
    int status_code = 0;
    std::string content_type;
    std::vector<std::uint8_t> body;
    std::uint64_t latency_ns = 0;
    std::uint64_t response_bytes = 0;
    std::size_t request_bytes_sent = 0;
    bool request_fully_sent = false;
    bool response_received = false;
    bool transmission_started = false;

    explicit operator bool() const noexcept { return error == HttpTransportError::none; }
};

// Builds a bounded HTTP/1.1 POST request with Connection: close and exact
// Content-Length framing. Rejects header injection characters.
std::string build_http_post_request(const std::string& host, std::uint16_t port,
                                    std::string_view path, std::string_view body,
                                    std::size_t max_request_body_bytes = 1024 * 1024);

// Performs one bounded synchronous HTTP POST transaction over an isolated
// loopback IPv4 TCP connection. Must be called from the dedicated RPC worker
// thread (never from the server owner loop).
HttpTransportResult http_post_once(const HttpRequestOptions& options);

bool is_loopback_ipv4_literal(std::string_view address) noexcept;
std::string_view describe(HttpError error) noexcept;
std::string_view describe(HttpTransportError error) noexcept;

} // namespace tst::micropool
