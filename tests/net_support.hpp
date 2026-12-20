// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Swap MicroPool contributors
#pragma once

// Small POSIX/Winsock compatibility layer for the loopback test harnesses.

#include <cerrno>
#include <cstddef>
#include <cstdint>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <process.h>
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

namespace mp_net {

#if defined(_WIN32)
using Socket = SOCKET;
constexpr Socket invalid_socket = INVALID_SOCKET;
using SockLen = int;
using PollFd = WSAPOLLFD;
constexpr short poll_read_event = POLLRDNORM;
constexpr short poll_write_event = POLLWRNORM;
using Linger = ::linger;

struct WsaInit {
    WsaInit() noexcept {
        WSADATA data{};
        (void)WSAStartup(MAKEWORD(2, 2), &data);
    }
};
inline const WsaInit wsa_init{};

inline void ensure_init() noexcept { (void)&wsa_init; }
inline void close_socket(Socket s) noexcept {
    if (s != invalid_socket) (void)::closesocket(s);
}
inline int last_error() noexcept { return WSAGetLastError(); }
inline bool interrupted(int) noexcept { return false; }
inline bool connect_refused(int error) noexcept {
    return error == WSAECONNREFUSED;
}
inline bool would_block(int error) noexcept {
    return error == WSAEWOULDBLOCK || error == WSAEINPROGRESS;
}
inline bool poll_readable(const PollFd& entry) noexcept {
    return (entry.revents & (POLLRDNORM | POLLIN | POLLHUP | POLLERR)) != 0;
}
#else
using Socket = int;
constexpr Socket invalid_socket = -1;
using SockLen = socklen_t;
using PollFd = pollfd;
constexpr short poll_read_event = POLLIN;
constexpr short poll_write_event = POLLOUT;
struct Linger {
    int l_onoff;
    int l_linger;
};

inline void ensure_init() noexcept {}
inline void close_socket(Socket s) noexcept {
    if (s != invalid_socket) (void)::close(s);
}
inline int last_error() noexcept { return errno; }
inline bool interrupted(int error) noexcept { return error == EINTR; }
inline bool connect_refused(int error) noexcept {
    return error == ECONNREFUSED;
}
inline bool would_block(int error) noexcept {
    return error == EAGAIN || error == EWOULDBLOCK || error == EINPROGRESS;
}
inline bool poll_readable(const PollFd& entry) noexcept {
    return (entry.revents & (POLLIN | POLLHUP | POLLERR)) != 0;
}
#endif

inline long process_id() noexcept {
#if defined(_WIN32)
    return static_cast<long>(_getpid());
#else
    return static_cast<long>(::getpid());
#endif
}

inline Socket open_tcp() noexcept {
    ensure_init();
    return ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
}

inline int connect_socket(Socket s, const sockaddr* address,
                          std::size_t length) noexcept {
    return ::connect(s, address, static_cast<SockLen>(length));
}

inline int bind_socket(Socket s, const sockaddr* address,
                       std::size_t length) noexcept {
    return ::bind(s, address, static_cast<SockLen>(length));
}

inline Socket accept_socket(Socket s, sockaddr* address,
                            std::size_t* length) noexcept {
    SockLen actual = length ? static_cast<SockLen>(*length) : 0;
    const Socket out = ::accept(s, address, address ? &actual : nullptr);
    if (length) *length = static_cast<std::size_t>(actual);
    return out;
}

inline int getsockname_socket(Socket s, sockaddr* address,
                              std::size_t* length) noexcept {
    SockLen actual = static_cast<SockLen>(*length);
    const int rc = ::getsockname(s, address, &actual);
    *length = static_cast<std::size_t>(actual);
    return rc;
}

inline long long recv_socket(Socket s, void* data, std::size_t length,
                             int flags = 0) noexcept {
#if defined(_WIN32)
    return static_cast<long long>(::recv(
        s, static_cast<char*>(data), static_cast<int>(length), flags));
#else
    return static_cast<long long>(::recv(s, static_cast<char*>(data), length, flags));
#endif
}

inline long long send_socket(Socket s, const void* data, std::size_t length,
                             int flags = 0) noexcept {
#if defined(_WIN32)
    return static_cast<long long>(::send(
        s, static_cast<const char*>(data), static_cast<int>(length), flags));
#else
    return static_cast<long long>(::send(
        s, static_cast<const char*>(data), length, flags));
#endif
}

inline int shutdown_write(Socket s) noexcept {
#if defined(_WIN32)
    return ::shutdown(s, SD_SEND);
#else
    return ::shutdown(s, SHUT_WR);
#endif
}

inline int shutdown_both(Socket s) noexcept {
#if defined(_WIN32)
    return ::shutdown(s, SD_BOTH);
#else
    return ::shutdown(s, SHUT_RDWR);
#endif
}

inline int set_no_delay(Socket s, bool enabled) noexcept {
    const int value = enabled ? 1 : 0;
    return ::setsockopt(s, IPPROTO_TCP, TCP_NODELAY,
                        reinterpret_cast<const char*>(&value), sizeof(value));
}

inline int set_receive_buffer(Socket s, int value) noexcept {
    return ::setsockopt(s, SOL_SOCKET, SO_RCVBUF,
                        reinterpret_cast<const char*>(&value), sizeof(value));
}

inline int set_reuse_address(Socket s) noexcept {
    const int value = 1;
    return ::setsockopt(s, SOL_SOCKET, SO_REUSEADDR,
                        reinterpret_cast<const char*>(&value), sizeof(value));
}

inline int set_linger_reset(Socket s) noexcept {
    Linger value{};
    value.l_onoff = 1;
    value.l_linger = 0;
    return ::setsockopt(s, SOL_SOCKET, SO_LINGER,
                        reinterpret_cast<const char*>(&value), sizeof(value));
}

inline int poll_sockets(PollFd* fds, std::size_t count,
                        int timeout_ms) noexcept {
#if defined(_WIN32)
    return WSAPoll(fds, static_cast<ULONG>(count), timeout_ms);
#else
    return ::poll(fds, static_cast<nfds_t>(count), timeout_ms);
#endif
}

inline int poll_one(Socket s, short events, int timeout_ms) noexcept {
    PollFd entry{};
    entry.fd = s;
    entry.events = events;
    const int ready = poll_sockets(&entry, 1, timeout_ms);
    if (ready <= 0) return ready;
    return poll_readable(entry) || (entry.revents & events) != 0 ? ready : 0;
}

} // namespace mp_net
