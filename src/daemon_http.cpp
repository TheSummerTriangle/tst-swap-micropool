// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Swap MicroPool contributors
#include "tst/micropool/daemon_http.hpp"
#if defined(MP_TEST_HOOKS)
#include "tst/micropool/test_support.hpp"
#endif

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <limits>
#include <mutex>
#include <string>
#include <string_view>
#include <utility>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <cerrno>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

namespace tst::micropool {
namespace {

using Clock = std::chrono::steady_clock;

std::uint64_t monotonic_ns() noexcept {
    return static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(
            Clock::now().time_since_epoch())
            .count());
}

#if defined(_WIN32)
using SocketHandle = SOCKET;
constexpr SocketHandle invalid_socket = INVALID_SOCKET;
void close_socket(SocketHandle socket) noexcept { closesocket(socket); }
int last_socket_error() noexcept { return WSAGetLastError(); }
bool would_block(int error) noexcept {
    return error == WSAEWOULDBLOCK || error == WSAEINPROGRESS;
}
bool interrupted(int error) noexcept { (void)error; return false; }
bool connect_refused_error(int error) noexcept {
    return error == WSAECONNREFUSED;
}
bool timeout_error(int error) noexcept { return error == WSAETIMEDOUT; }
bool reset_error(int error) noexcept {
    return error == WSAECONNRESET || error == WSAECONNABORTED ||
           error == WSAENOTCONN;
}
bool set_nonblocking(SocketHandle socket) noexcept {
    u_long mode = 1;
    return ioctlsocket(socket, FIONBIO, &mode) == 0;
}
long long socket_send(SocketHandle socket, const char* data, std::size_t length) noexcept {
    return ::send(socket, data, static_cast<int>(length), 0);
}
long long socket_receive(SocketHandle socket, char* data, std::size_t length) noexcept {
    return ::recv(socket, data, static_cast<int>(length), 0);
}
using PollFd = WSAPOLLFD;
int poll_sockets(PollFd* fds, std::size_t count, int timeout_ms) noexcept {
    return WSAPoll(fds, static_cast<ULONG>(count), timeout_ms);
}
#else
using SocketHandle = int;
constexpr SocketHandle invalid_socket = -1;
void close_socket(SocketHandle socket) noexcept { ::close(socket); }
int last_socket_error() noexcept { return errno; }
bool would_block(int error) noexcept {
    return error == EAGAIN || error == EWOULDBLOCK || error == EINPROGRESS;
}
bool interrupted(int error) noexcept { return error == EINTR; }
bool connect_refused_error(int error) noexcept {
    return error == ECONNREFUSED;
}
bool timeout_error(int error) noexcept { return error == ETIMEDOUT; }
bool reset_error(int error) noexcept {
    return error == ECONNRESET || error == EPIPE;
}
bool set_nonblocking(SocketHandle socket) noexcept {
    const int flags = fcntl(socket, F_GETFL, 0);
    if (flags < 0) return false;
    return fcntl(socket, F_SETFL, flags | O_NONBLOCK) == 0;
}
long long socket_send(SocketHandle socket, const char* data, std::size_t length) noexcept {
#if defined(MSG_NOSIGNAL)
    constexpr int flags = MSG_NOSIGNAL;
#else
    constexpr int flags = 0;
#endif
    return static_cast<long long>(::send(socket, data, length, flags));
}
long long socket_receive(SocketHandle socket, char* data, std::size_t length) noexcept {
    return static_cast<long long>(::recv(socket, data, length, 0));
}
using PollFd = pollfd;
int poll_sockets(PollFd* fds, std::size_t count, int timeout_ms) noexcept {
    return ::poll(fds, static_cast<nfds_t>(count), timeout_ms);
}
#endif

struct SocketGuard {
    SocketHandle handle = invalid_socket;
    ~SocketGuard() {
        if (handle != invalid_socket) close_socket(handle);
    }
};

std::string lowercase(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    for (const char c : text) {
        out.push_back(static_cast<char>(
            std::tolower(static_cast<unsigned char>(c))));
    }
    return out;
}

std::string_view trim_ows(std::string_view text) noexcept {
    while (!text.empty() && (text.front() == ' ' || text.front() == '\t'))
        text.remove_prefix(1);
    while (!text.empty() && (text.back() == ' ' || text.back() == '\t'))
        text.remove_suffix(1);
    return text;
}

bool has_control(std::string_view text) noexcept {
    for (const char raw : text) {
        const auto c = static_cast<unsigned char>(raw);
        if (c < 0x20 || c == 0x7f) return true;
    }
    return false;
}

bool parse_decimal_size(std::string_view text, std::size_t& value) noexcept {
    if (text.empty() || text.size() > 20) return false;
    std::uint64_t parsed = 0;
    for (const char c : text) {
        if (c < '0' || c > '9') return false;
        const auto digit = static_cast<std::uint64_t>(c - '0');
        if (parsed > (std::numeric_limits<std::uint64_t>::max() - digit) / 10)
            return false;
        parsed = parsed * 10 + digit;
    }
    if (parsed > std::numeric_limits<std::size_t>::max()) return false;
    value = static_cast<std::size_t>(parsed);
    return true;
}

bool valid_header_name(std::string_view name) noexcept {
    if (name.empty()) return false;
    for (const char raw : name) {
        const auto c = static_cast<unsigned char>(raw);
        const bool token_char =
            (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
            (c >= '0' && c <= '9') || c == '!' || c == '#' || c == '$' ||
            c == '%' || c == '&' || c == '\'' || c == '*' || c == '+' ||
            c == '-' || c == '.' || c == '^' || c == '_' || c == '`' ||
            c == '|' || c == '~';
        if (!token_char) return false;
    }
    return true;
}

bool valid_content_type(std::string_view value) {
    auto trimmed = trim_ows(value);
    const auto semicolon = trimmed.find(';');
    const auto media = trim_ows(trimmed.substr(0, semicolon));
    if (lowercase(media) != "application/json") return false;
    if (semicolon == std::string_view::npos) return true;
    auto params = trim_ows(trimmed.substr(semicolon + 1));
    if (params.empty()) return true;
    while (!params.empty()) {
        const auto next = params.find(';');
        const auto part = trim_ows(params.substr(0, next));
        if (part.empty()) return false;
        const auto equals = part.find('=');
        if (equals == std::string_view::npos) return false;
        const auto key = trim_ows(part.substr(0, equals));
        auto val = trim_ows(part.substr(equals + 1));
        if (val.size() >= 2 && val.front() == '"' && val.back() == '"')
            val = val.substr(1, val.size() - 2);
        if (lowercase(key) != "charset" || lowercase(val) != "utf-8") return false;
        if (next == std::string_view::npos) break;
        params = trim_ows(params.substr(next + 1));
    }
    return true;
}

HttpHeadResult head_failure(HttpError error, std::string detail) {
    HttpHeadResult result;
    result.error = error;
    result.detail = std::move(detail);
    return result;
}

HttpResponseResult response_failure(HttpError error, std::string detail) {
    HttpResponseResult result;
    result.error = error;
    result.detail = std::move(detail);
    return result;
}

HttpTransportResult transport_failure(HttpTransportError error, std::string detail,
                                      std::uint64_t latency_ns) {
    HttpTransportResult result;
    result.error = error;
    result.detail = std::move(detail);
    result.latency_ns = latency_ns;
    return result;
}

HttpTransportError map_http_error(HttpError error) noexcept {
    switch (error) {
    case HttpError::none: return HttpTransportError::none;
    case HttpError::malformed_status_line: return HttpTransportError::malformed_response;
    case HttpError::unsupported_http_version: return HttpTransportError::malformed_response;
    case HttpError::status_not_200: return HttpTransportError::status_not_200;
    case HttpError::header_too_large: return HttpTransportError::header_too_large;
    case HttpError::too_many_headers: return HttpTransportError::malformed_headers;
    case HttpError::header_line_too_long: return HttpTransportError::header_too_large;
    case HttpError::malformed_header: return HttpTransportError::malformed_headers;
    case HttpError::duplicate_content_length: return HttpTransportError::malformed_headers;
    case HttpError::missing_content_length: return HttpTransportError::malformed_headers;
    case HttpError::invalid_content_length: return HttpTransportError::malformed_headers;
    case HttpError::unsupported_transfer_encoding: return HttpTransportError::unsupported_encoding;
    case HttpError::unsupported_content_encoding: return HttpTransportError::unsupported_encoding;
    case HttpError::unsupported_content_type: return HttpTransportError::unsupported_encoding;
    case HttpError::body_too_large: return HttpTransportError::body_too_large;
    case HttpError::truncated_body: return HttpTransportError::truncated_body;
    case HttpError::malformed_chunk: return HttpTransportError::malformed_response;
    case HttpError::malformed_response: return HttpTransportError::malformed_response;
    }
    return HttpTransportError::malformed_response;
}

} // namespace

bool is_loopback_ipv4_literal(std::string_view address) noexcept {
    if (address.empty() || address.size() > 15) return false;
    unsigned octets = 0;
    std::size_t start = 0;
    while (start <= address.size()) {
        const auto dot = address.find('.', start);
        const auto end = dot == std::string_view::npos ? address.size() : dot;
        if (end == start || end - start > 3) return false;
        unsigned value = 0;
        for (std::size_t i = start; i < end; ++i) {
            const char c = address[i];
            if (c < '0' || c > '9') return false;
            value = value * 10u + static_cast<unsigned>(c - '0');
        }
        if (value > 255u) return false;
        if (octets == 0 && value != 127u) return false;
        ++octets;
        if (dot == std::string_view::npos) break;
        start = dot + 1;
    }
    return octets == 4;
}

HttpHeadResult parse_http_head(std::span<const std::uint8_t> head_bytes,
                               const HttpLimits& limits) {
    if (head_bytes.size() > limits.max_header_bytes)
        return head_failure(HttpError::header_too_large,
                            "HTTP header section exceeds configured maximum");
    std::string_view head(reinterpret_cast<const char*>(head_bytes.data()),
                          head_bytes.size());
    if (head.empty())
        return head_failure(HttpError::malformed_status_line, "empty HTTP response head");
    if (head.size() >= 4 && head.substr(head.size() - 4) == "\r\n\r\n")
        return head_failure(HttpError::malformed_header, "head includes blank terminator");
    if (head.find('\0') != std::string_view::npos)
        return head_failure(HttpError::malformed_header, "NUL in HTTP headers");
    if (head.find('\n') != std::string_view::npos) {
        std::size_t position = 0;
        while (true) {
            const auto next = head.find("\r\n", position);
            if (next == std::string_view::npos) break;
            if (next - position > limits.max_header_line_bytes)
                return head_failure(HttpError::header_line_too_long,
                                    "HTTP header line exceeds maximum");
            position = next + 2;
        }
        if (head.size() - position > limits.max_header_line_bytes)
            return head_failure(HttpError::header_line_too_long,
                                "HTTP header line exceeds maximum");
    }

    HttpHead result;
    std::size_t lines = 0;
    std::size_t position = 0;
    bool have_content_type = false;
    bool have_content_length = false;
    while (position < head.size()) {
        const auto line_end = head.find("\r\n", position);
        const auto line = line_end == std::string_view::npos
                              ? head.substr(position)
                              : head.substr(position, line_end - position);
        position = line_end == std::string_view::npos ? head.size() : line_end + 2;
        if (position > head.size())
            return head_failure(HttpError::malformed_header, "malformed header boundary");
        if (line.size() > limits.max_header_line_bytes)
            return head_failure(HttpError::header_line_too_long,
                                "HTTP header line exceeds maximum");
        if (line.empty())
            return head_failure(HttpError::malformed_header, "unexpected blank header line");
        if (line.find('\r') != std::string_view::npos ||
            line.find('\n') != std::string_view::npos)
            return head_failure(HttpError::malformed_header, "bare CR/LF in header line");
        if (lines == 0) {
            ++lines;
            if (line.rfind("HTTP/1.1 ", 0) == 0 ||
                line.rfind("HTTP/1.0 ", 0) == 0) {
            } else if (line.rfind("HTTP/", 0) == 0)
                return head_failure(HttpError::unsupported_http_version,
                                    "unsupported HTTP response version");
            else
                return head_failure(HttpError::malformed_status_line,
                                    "malformed HTTP status line");
            constexpr std::size_t prefix = 9;
            if (line.size() < prefix + 3)
                return head_failure(HttpError::malformed_status_line,
                                    "short HTTP status code");
            const auto code_text = line.substr(prefix, 3);
            if (code_text.size() != 3 || code_text[0] < '0' || code_text[0] > '9' ||
                code_text[1] < '0' || code_text[1] > '9' ||
                code_text[2] < '0' || code_text[2] > '9')
                return head_failure(HttpError::malformed_status_line,
                                    "non-numeric HTTP status code");
            if (line.size() > prefix + 3 && line[prefix + 3] != ' ')
                return head_failure(HttpError::malformed_status_line,
                                    "malformed HTTP status separator");
            result.status_code = static_cast<int>(
                (code_text[0] - '0') * 100 + (code_text[1] - '0') * 10 +
                (code_text[2] - '0'));
            if (result.status_code == 401)
                return head_failure(HttpError::status_not_200,
                                    "HTTP 401: daemon requires RPC authentication "
                                    "(--rpc-login digest is not supported)");
            if (result.status_code != 200)
                return head_failure(HttpError::status_not_200,
                                    "HTTP status is not 200");
            continue;
        }
        ++lines;
        if (lines > limits.max_header_lines)
            return head_failure(HttpError::too_many_headers,
                                "HTTP header line count exceeds maximum");
        if (line.front() == ' ' || line.front() == '\t')
            return head_failure(HttpError::malformed_header,
                                "obsolete folded header line rejected");
        const auto colon = line.find(':');
        if (colon == std::string_view::npos || colon == 0)
            return head_failure(HttpError::malformed_header, "malformed header field");
        const auto name = line.substr(0, colon);
        const auto value = trim_ows(line.substr(colon + 1));
        if (!valid_header_name(name) || has_control(value))
            return head_failure(HttpError::malformed_header, "invalid header field");
        const auto lower_name = lowercase(name);
        if (lower_name == "content-length") {
            if (have_content_length)
                return head_failure(HttpError::duplicate_content_length,
                                    "duplicate Content-Length header");
            have_content_length = true;
            if (!parse_decimal_size(value, result.content_length))
                return head_failure(HttpError::invalid_content_length,
                                    "invalid Content-Length header");
            if (result.content_length > limits.max_body_bytes)
                return head_failure(HttpError::body_too_large,
                                    "Content-Length exceeds configured maximum");
        } else if (lower_name == "transfer-encoding") {
            return head_failure(HttpError::unsupported_transfer_encoding,
                                "Transfer-Encoding/chunked responses are unsupported");
        } else if (lower_name == "content-encoding") {
            if (lowercase(value) != "identity")
                return head_failure(HttpError::unsupported_content_encoding,
                                    "compressed HTTP responses are unsupported");
        } else if (lower_name == "content-type") {
            if (have_content_type)
                return head_failure(HttpError::malformed_header,
                                    "duplicate Content-Type header");
            have_content_type = true;
            if (!valid_content_type(value))
                return head_failure(HttpError::unsupported_content_type,
                                    "Content-Type must be application/json");
            result.content_type.assign(value);
        }
    }
    if (!have_content_length)
        return head_failure(HttpError::missing_content_length,
                            "Content-Length is required (no chunked/EOF framing)");
    if (!have_content_type)
        return head_failure(HttpError::unsupported_content_type,
                            "Content-Type application/json is required");
    HttpHeadResult ok;
    ok.value = std::move(result);
    return ok;
}

HttpResponseResult parse_http_response(std::span<const std::uint8_t> raw,
                                       const HttpLimits& limits) {
    if (raw.size() > limits.max_header_bytes + limits.max_body_bytes + 4)
        return response_failure(HttpError::body_too_large,
                                "HTTP response exceeds header+body bound");
    std::string_view text(reinterpret_cast<const char*>(raw.data()), raw.size());
    const auto delimiter = text.find("\r\n\r\n");
    if (delimiter == std::string_view::npos) {
        if (text.size() > limits.max_header_bytes)
            return response_failure(HttpError::header_too_large,
                                    "HTTP header section exceeds maximum");
        return response_failure(HttpError::truncated_body,
                                "HTTP response head is incomplete");
    }
    if (delimiter > limits.max_header_bytes)
        return response_failure(HttpError::header_too_large,
                                "HTTP header section exceeds maximum");
    auto head_result = parse_http_head(raw.subspan(0, delimiter), limits);
    if (!head_result) return response_failure(head_result.error, head_result.detail);
    const std::size_t body_offset = delimiter + 4;
    const std::size_t available = raw.size() - body_offset;
    if (available < head_result.value.content_length)
        return response_failure(HttpError::truncated_body,
                                "HTTP body shorter than Content-Length");
    if (available > head_result.value.content_length)
        return response_failure(HttpError::malformed_response,
                                "trailing bytes after HTTP body");
    HttpResponseResult out;
    out.value.head = std::move(head_result.value);
    out.value.body.assign(raw.begin() + static_cast<std::ptrdiff_t>(body_offset),
                          raw.end());
    return out;
}

std::string build_http_post_request(const std::string& host, std::uint16_t port,
                                    std::string_view path, std::string_view body,
                                    std::size_t max_request_body_bytes) {
    if (!is_loopback_ipv4_literal(host) || port == 0) return {};
    if (path.empty() || path.front() != '/' || path.size() > 128 ||
        path.find_first_of(" \r\n\t") != std::string_view::npos ||
        path.find_first_of('\0') != std::string_view::npos)
        return {};
    if (max_request_body_bytes == 0 || body.size() > max_request_body_bytes) return {};
    std::string out;
    out.reserve(256 + body.size());
    out += "POST ";
    out.append(path);
    out += " HTTP/1.1\r\nHost: ";
    out += host;
    out.push_back(':');
    out += std::to_string(port);
    out += "\r\nContent-Type: application/json\r\nAccept: application/json\r\n"
           "Content-Length: ";
    out += std::to_string(body.size());
    out += "\r\nConnection: close\r\nUser-Agent: tst-micropool/0.1\r\n\r\n";
    out.append(body);
    return out;
}

HttpTransportResult http_post_once(const HttpRequestOptions& options) {
    const auto start_ns = monotonic_ns();
    if (!is_loopback_ipv4_literal(options.host) || options.port == 0 ||
        options.path.empty() || options.max_request_body_bytes == 0 ||
        options.body.size() > options.max_request_body_bytes) {
        return transport_failure(HttpTransportError::invalid_endpoint,
                                 "invalid or non-loopback mock RPC endpoint",
                                 monotonic_ns() - start_ns);
    }
    const auto request = build_http_post_request(options.host, options.port,
                                                 options.path, options.body,
                                                 options.max_request_body_bytes);
    if (request.empty()) {
        return transport_failure(HttpTransportError::invalid_endpoint,
                                 "failed to build HTTP request",
                                 monotonic_ns() - start_ns);
    }

    std::size_t written = 0;
    bool response_started = false;
    bool transmission_started = false;
    auto failure = [&](HttpTransportError error, std::string detail) {
        HttpTransportResult result;
        result.error = error;
        result.detail = std::move(detail);
        result.latency_ns = monotonic_ns() - start_ns;
        result.request_bytes_sent = written;
        result.request_fully_sent = written == request.size();
        result.response_received = response_started;
        result.transmission_started = transmission_started;
        return result;
    };

    const auto total_deadline_ns =
        start_ns + options.request_timeout_ms * 1'000'000ull;
    const auto connect_deadline_ns = std::min(
        total_deadline_ns, start_ns + options.connect_timeout_ms * 1'000'000ull);
    auto cancelled = [&]() {
        return options.cancel_flag != nullptr &&
               options.cancel_flag->load(std::memory_order_relaxed);
    };
    auto wait_io = [&](SocketHandle socket, short events,
                       std::uint64_t deadline_ns, bool& cancelled_out) -> int {
        while (true) {
            if (cancelled()) {
                cancelled_out = true;
                return -2;
            }
            const auto now = monotonic_ns();
            if (now >= deadline_ns) return -1;
            const auto remaining_ns = deadline_ns - now;
            const auto slice_ns = std::min<std::uint64_t>(remaining_ns, 10'000'000ull);
            const auto slice_ms = static_cast<int>(
                std::max<std::uint64_t>(1, (slice_ns + 999'999ull) / 1'000'000ull));
            PollFd entry{};
            entry.fd = socket;
            entry.events = events;
#if defined(_WIN32)
            if (events == POLLOUT) entry.events = POLLWRNORM;
            if (events == POLLIN) entry.events = POLLRDNORM;
#endif
            const int ready = poll_sockets(&entry, 1, slice_ms);
            if (ready < 0) {
                const int error = last_socket_error();
                if (interrupted(error)) continue;
                return -3;
            }
            if (ready > 0) return 0;
        }
    };

#if defined(_WIN32)
    static std::once_flag winsock_once;
    std::call_once(winsock_once, [] {
        WSADATA data{};
        (void)WSAStartup(MAKEWORD(2, 2), &data);
    });
#endif
    SocketGuard guard;
    guard.handle = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (guard.handle == invalid_socket)
        return failure(HttpTransportError::io_error, "socket creation failed");
    if (!set_nonblocking(guard.handle))
        return failure(HttpTransportError::io_error,
                       "failed to set nonblocking socket");
    const int nodelay = 1;
    (void)::setsockopt(guard.handle, IPPROTO_TCP, TCP_NODELAY,
                       reinterpret_cast<const char*>(&nodelay), sizeof(nodelay));
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(options.port);
    if (inet_pton(AF_INET, options.host.c_str(), &address.sin_addr) != 1)
        return failure(HttpTransportError::invalid_endpoint, "invalid IPv4 endpoint");
    bool cancelled_out = false;
    int connect_rc = ::connect(guard.handle,
                               reinterpret_cast<const sockaddr*>(&address),
                               sizeof(address));
    if (connect_rc != 0) {
        const int error = last_socket_error();
        if (!would_block(error)) {
            const bool refused = connect_refused_error(error);
            return failure(refused ? HttpTransportError::connect_refused
                                   : HttpTransportError::io_error,
                           refused ? "connection refused" : "connect failed");
        }
        const int wait = wait_io(guard.handle, POLLOUT, connect_deadline_ns,
                                 cancelled_out);
        if (wait == -2)
            return failure(HttpTransportError::cancelled, "request cancelled");
        if (wait == -1)
            return failure(HttpTransportError::connect_timeout, "connect timeout");
        if (wait < 0)
            return failure(HttpTransportError::io_error,
                           "poll failed during connect");
        int socket_error = 0;
#if defined(_WIN32)
        int length = static_cast<int>(sizeof(socket_error));
#else
        socklen_t length = sizeof(socket_error);
#endif
        if (getsockopt(guard.handle, SOL_SOCKET, SO_ERROR,
                       reinterpret_cast<char*>(&socket_error), &length) != 0)
            return failure(HttpTransportError::io_error, "getsockopt failed");
        if (socket_error != 0) {
            const bool refused = connect_refused_error(socket_error);
            return failure(
                refused ? HttpTransportError::connect_refused
                        : (timeout_error(socket_error)
                               ? HttpTransportError::connect_timeout
                               : HttpTransportError::io_error),
                refused ? "connection refused" : "connect failed");
        }
    }
    if (options.authorize_after_connect &&
        !options.authorize_after_connect()) {
        return failure(HttpTransportError::authorization_denied,
                       "transmission authorization denied after connect");
    }
    if (options.authorize_pre_write &&
        !options.authorize_pre_write()) {
        return failure(HttpTransportError::authorization_denied,
                       "transmission authorization denied before write");
    }
    transmission_started = true;
    std::size_t write_cap = request.size();
#if defined(MP_TEST_HOOKS)
    if (const auto cap = test_support::HttpWriteFault::cap_for(options.path);
        cap && *cap > 0 && *cap < request.size())
        write_cap = *cap;
#endif
    while (written < write_cap) {
        if (cancelled())
            return failure(HttpTransportError::cancelled, "request cancelled");
        const auto sent = socket_send(
            guard.handle, request.data() + written, write_cap - written);
        if (sent > 0) {
            written += static_cast<std::size_t>(sent);
            continue;
        }
        if (sent == 0)
            return failure(HttpTransportError::io_error, "zero-length send");
        const int error = last_socket_error();
        if (interrupted(error)) continue;
        if (!would_block(error)) {
            const bool reset = reset_error(error);
            return failure(reset ? HttpTransportError::connection_reset
                                 : HttpTransportError::io_error,
                           reset ? "connection reset during request write"
                                 : "request write failed");
        }
        const int wait = wait_io(guard.handle, POLLOUT, total_deadline_ns,
                                 cancelled_out);
        if (wait == -2)
            return failure(HttpTransportError::cancelled, "request cancelled");
        if (wait == -1)
            return failure(HttpTransportError::timeout, "request write timeout");
        if (wait < 0)
            return failure(HttpTransportError::io_error,
                           "poll failed during write");
    }

    if (written < request.size()) {
        // Only reachable through the instrumented partial-write seam: the
        // request prefix is on the wire and the connection is torn down.
        return failure(HttpTransportError::connection_reset,
                       "request write interrupted after " + std::to_string(written) +
                           " of " + std::to_string(request.size()) + " bytes");
    }

    std::vector<std::uint8_t> header_buffer;
    header_buffer.reserve(std::min<std::size_t>(
        options.limits.max_header_bytes + 4, 64 * 1024));
    std::size_t delimiter = std::string::npos;
    HttpHead head;
    std::size_t body_received = 0;
    std::vector<std::uint8_t> body;
    auto parse_header_prefix = [&](std::size_t after_delimiter) -> HttpTransportResult {
        std::span<const std::uint8_t> head_span(header_buffer.data(), delimiter);
        auto head_result = parse_http_head(head_span, options.limits);
        if (!head_result) {
            return failure(map_http_error(head_result.error), head_result.detail);
        }
        head = std::move(head_result.value);
        body.clear();
        body.reserve(head.content_length);
        const std::size_t available = header_buffer.size() - after_delimiter;
        if (available > head.content_length)
            return failure(HttpTransportError::malformed_response,
                           "trailing bytes after HTTP body");
        body.insert(body.end(),
                    header_buffer.begin() + static_cast<std::ptrdiff_t>(after_delimiter),
                    header_buffer.end());
        body_received = available;
        HttpTransportResult ok;
        ok.error = HttpTransportError::none;
        return ok;
    };

    bool head_parsed = false;
    while (true) {
        if (!head_parsed) {
            const auto needle = std::string_view("\r\n\r\n");
            if (header_buffer.size() >= 4) {
                std::string_view view(
                    reinterpret_cast<const char*>(header_buffer.data()),
                    header_buffer.size());
                delimiter = view.find(needle);
                if (delimiter != std::string_view::npos) {
                    if (delimiter > options.limits.max_header_bytes)
                        return failure(HttpTransportError::header_too_large,
                                       "HTTP header section exceeds maximum");
                    auto parsed = parse_header_prefix(delimiter + 4);
                    if (parsed.error != HttpTransportError::none) return parsed;
                    head_parsed = true;
                    if (body_received == head.content_length) break;
                }
            }
            if (!head_parsed &&
                header_buffer.size() > options.limits.max_header_bytes + 4)
                return failure(HttpTransportError::header_too_large,
                               "HTTP header section exceeds maximum");
        }
        const std::uint64_t deadline = total_deadline_ns;
        const int wait = wait_io(guard.handle, POLLIN, deadline, cancelled_out);
        if (wait == -2)
            return failure(HttpTransportError::cancelled, "request cancelled");
        if (wait == -1)
            return failure(HttpTransportError::timeout, "response timeout");
        if (wait < 0)
            return failure(HttpTransportError::io_error,
                           "poll failed during read");
        char chunk[4096];
        std::size_t want = sizeof(chunk);
        if (head_parsed) {
            const std::size_t remaining = head.content_length - body_received;
            if (remaining == 0) break;
            want = std::min(want, remaining);
        }
        const auto received = socket_receive(guard.handle, chunk, want);
        if (received > 0) {
            const auto count = static_cast<std::size_t>(received);
            response_started = true;
            if (!head_parsed) {
                header_buffer.insert(header_buffer.end(), chunk, chunk + count);
                if (header_buffer.size() > options.limits.max_header_bytes + 4) {
                    std::string_view view(
                        reinterpret_cast<const char*>(header_buffer.data()),
                        header_buffer.size());
                    const auto found = view.find("\r\n\r\n");
                    if (found == std::string_view::npos ||
                        found > options.limits.max_header_bytes)
                        return failure(HttpTransportError::header_too_large,
                                       "HTTP header section exceeds maximum");
                }
            } else {
                body.insert(body.end(), chunk, chunk + count);
                body_received += count;
            }
            continue;
        }
        if (received == 0) {
            if (!head_parsed)
                return failure(HttpTransportError::truncated_body,
                               "connection closed before HTTP headers");
            if (body_received < head.content_length)
                return failure(HttpTransportError::truncated_body,
                               "connection closed before Content-Length body");
            break;
        }
        const int error = last_socket_error();
        if (interrupted(error)) continue;
        if (would_block(error)) continue;
        const bool reset = reset_error(error);
        return failure(reset ? HttpTransportError::connection_reset
                             : HttpTransportError::io_error,
                       reset ? "connection reset during response read"
                             : "response read failed");
    }
    if (!head_parsed || body.size() != head.content_length)
        return failure(HttpTransportError::truncated_body,
                       "incomplete HTTP response body");
    HttpTransportResult result;
    result.status_code = head.status_code;
    result.content_type = head.content_type;
    result.body = std::move(body);
    result.latency_ns = monotonic_ns() - start_ns;
    result.response_bytes = result.body.size();
    result.request_bytes_sent = written;
    result.request_fully_sent = written == request.size();
    result.response_received = response_started;
    result.transmission_started = transmission_started;
    result.error = HttpTransportError::none;
    return result;
}

std::string_view describe(HttpError error) noexcept {
    switch (error) {
    case HttpError::none: return "ok";
    case HttpError::malformed_status_line: return "malformed HTTP status line";
    case HttpError::unsupported_http_version: return "unsupported HTTP version";
    case HttpError::status_not_200: return "HTTP status is not 200";
    case HttpError::header_too_large: return "HTTP header section exceeds bound";
    case HttpError::too_many_headers: return "too many HTTP headers";
    case HttpError::header_line_too_long: return "HTTP header line exceeds bound";
    case HttpError::malformed_header: return "malformed HTTP header";
    case HttpError::duplicate_content_length: return "duplicate Content-Length";
    case HttpError::missing_content_length: return "missing Content-Length";
    case HttpError::invalid_content_length: return "invalid Content-Length";
    case HttpError::unsupported_transfer_encoding: return "unsupported Transfer-Encoding";
    case HttpError::unsupported_content_encoding: return "unsupported Content-Encoding";
    case HttpError::unsupported_content_type: return "unsupported Content-Type";
    case HttpError::body_too_large: return "HTTP body exceeds bound";
    case HttpError::truncated_body: return "truncated HTTP body";
    case HttpError::malformed_chunk: return "malformed chunk framing";
    case HttpError::malformed_response: return "malformed HTTP response";
    }
    return "unknown HTTP error";
}

std::string_view describe(HttpTransportError error) noexcept {
    switch (error) {
    case HttpTransportError::none: return "ok";
    case HttpTransportError::invalid_endpoint: return "invalid endpoint";
    case HttpTransportError::connect_refused: return "connection refused";
    case HttpTransportError::connect_timeout: return "connect timeout";
    case HttpTransportError::connection_reset: return "connection reset";
    case HttpTransportError::timeout: return "request timeout";
    case HttpTransportError::io_error: return "transport I/O error";
    case HttpTransportError::cancelled: return "request cancelled";
    case HttpTransportError::authorization_denied:
        return "transmission authorization denied";
    case HttpTransportError::unsupported_encoding: return "unsupported HTTP encoding";
    case HttpTransportError::status_not_200: return "HTTP status not 200";
    case HttpTransportError::malformed_response: return "malformed HTTP response";
    case HttpTransportError::body_too_large: return "HTTP body too large";
    case HttpTransportError::truncated_body: return "truncated HTTP response";
    case HttpTransportError::header_too_large: return "HTTP headers too large";
    case HttpTransportError::malformed_headers: return "malformed HTTP headers";
    }
    return "unknown transport error";
}

} // namespace tst::micropool
