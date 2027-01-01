// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Swap MicroPool contributors
#include "tst/micropool/server.hpp"
#include "tst/micropool/config_file.hpp"
#include "tst/micropool/telemetry.hpp"

#include "tst/micropool/block_template.hpp"
#include "tst/micropool/framing.hpp"
#include "tst/micropool/graphrate.hpp"
#include "tst/micropool/jobs.hpp"
#include "tst/micropool/persistence.hpp"
#include "tst/micropool/protocol.hpp"
#include "tst/micropool/recovery_data.hpp"
#include "tst/micropool/crash_boundary.hpp"
#include "tst/micropool/verification.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cassert>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <deque>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <random>
#include <set>
#include <span>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <psapi.h>
#else
#include <arpa/inet.h>
#include <cerrno>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>
#if defined(__linux__) && !defined(MP_OWNER_WAKE_FORCE_PIPE)
#define MP_OWNER_WAKE_EVENTFD 1
#include <sys/eventfd.h>
#endif
#endif

namespace tst::micropool {
namespace {

using Clock = std::chrono::steady_clock;

#if defined(_WIN32)
using SocketHandle = SOCKET;
constexpr SocketHandle invalid_socket = INVALID_SOCKET;
void close_socket(SocketHandle socket) noexcept { closesocket(socket); }
int last_socket_error() noexcept { return WSAGetLastError(); }
bool would_block(int error) noexcept {
    return error == WSAEWOULDBLOCK || error == WSAEINPROGRESS;
}
bool interrupted(int error) noexcept { (void)error; return false; }
bool set_nonblocking(SocketHandle socket) noexcept {
    u_long mode = 1;
    return ioctlsocket(socket, FIONBIO, &mode) == 0;
}
long long socket_receive(SocketHandle socket, char* data, std::size_t length,
                         int flags) noexcept {
    return ::recv(socket, data, static_cast<int>(length), flags);
}
long long socket_send(SocketHandle socket, const char* data, std::size_t length,
                      int flags) noexcept {
    return ::send(socket, data, static_cast<int>(length), flags);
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
bool set_nonblocking(SocketHandle socket) noexcept {
    const int flags = fcntl(socket, F_GETFL, 0);
    if (flags < 0) return false;
    return fcntl(socket, F_SETFL, flags | O_NONBLOCK) == 0;
}
long long socket_receive(SocketHandle socket, char* data, std::size_t length,
                         int flags) noexcept {
    return static_cast<long long>(::recv(socket, data, length, flags));
}
long long socket_send(SocketHandle socket, const char* data, std::size_t length,
                      int flags) noexcept {
    return static_cast<long long>(::send(socket, data, length, flags));
}
using PollFd = pollfd;
int poll_sockets(PollFd* fds, std::size_t count, int timeout_ms) noexcept {
    return ::poll(fds, static_cast<nfds_t>(count), timeout_ms);
}
#endif

// Read and clear the pending socket error (SO_ERROR). Used for terminal
// poll events on a read-backpressured connection so reset/hangup can be
// distinguished from a graceful peer FIN.
int socket_pending_error(SocketHandle socket) noexcept {
    int error = 0;
#if defined(_WIN32)
    int length = static_cast<int>(sizeof(error));
#else
    socklen_t length = static_cast<socklen_t>(sizeof(error));
#endif
    if (::getsockopt(socket, SOL_SOCKET, SO_ERROR,
                     reinterpret_cast<char*>(&error), &length) != 0)
        return last_socket_error();
    return error;
}

#if defined(POLLHUP)
constexpr short kPollHangupEvent = POLLHUP;
#else
constexpr short kPollHangupEvent = 0;
#endif
#if defined(POLLERR)
constexpr short kPollErrorEvent = POLLERR;
#else
constexpr short kPollErrorEvent = 0;
#endif
#if !defined(_WIN32) && defined(POLLRDHUP)
constexpr short kPollReadCeaseEvent = POLLRDHUP;
#else
constexpr short kPollReadCeaseEvent = 0;
#endif

std::uint64_t monotonic_ms() noexcept {
    return static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(
            Clock::now().time_since_epoch())
            .count());
}

std::uint64_t monotonic_ns() noexcept {
    return static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(
            Clock::now().time_since_epoch())
            .count());
}

// Pool-server process resource sample. This runs inside the server process
// (never the monitor) and reports unavailable fields when the platform or
// measurement fails.
struct ServerResourceSample {
    bool cpu_available = false;
    std::uint64_t user_ns = 0;
    std::uint64_t system_ns = 0;
    bool resident_available = false;
    std::uint64_t resident_bytes = 0;
};

ServerResourceSample sample_server_resources() noexcept {
    ServerResourceSample out;
#if defined(_WIN32)
    FILETIME creation{}, exit_time{}, kernel{}, user{};
    if (GetProcessTimes(GetCurrentProcess(), &creation, &exit_time, &kernel, &user)) {
        auto to_ns = [](const FILETIME& ft) -> std::uint64_t {
            const std::uint64_t ticks =
                (static_cast<std::uint64_t>(ft.dwHighDateTime) << 32) |
                static_cast<std::uint64_t>(ft.dwLowDateTime);
            return ticks * 100ULL;
        };
        out.user_ns = to_ns(user);
        out.system_ns = to_ns(kernel);
        out.cpu_available = true;
    }
    PROCESS_MEMORY_COUNTERS counters{};
    if (K32GetProcessMemoryInfo(GetCurrentProcess(), &counters, sizeof(counters))) {
        out.resident_bytes = static_cast<std::uint64_t>(counters.WorkingSetSize);
        out.resident_available = true;
    }
#else
    rusage usage{};
    if (getrusage(RUSAGE_SELF, &usage) == 0) {
        auto timeval_ns = [](const timeval& tv) -> std::uint64_t {
            if (tv.tv_sec < 0 || tv.tv_usec < 0) return 0;
            return static_cast<std::uint64_t>(tv.tv_sec) * 1000000000ULL +
                   static_cast<std::uint64_t>(tv.tv_usec) * 1000ULL;
        };
        out.user_ns = timeval_ns(usage.ru_utime);
        out.system_ns = timeval_ns(usage.ru_stime);
        out.cpu_available = true;
    }
#if defined(__linux__)
    if (FILE* file = std::fopen("/proc/self/statm", "r")) {
        unsigned long long total_pages = 0;
        unsigned long long resident_pages = 0;
        if (std::fscanf(file, "%llu %llu", &total_pages, &resident_pages) == 2 &&
            resident_pages > 0) {
            const long page_size = ::sysconf(_SC_PAGESIZE);
            if (page_size > 0) {
                out.resident_bytes =
                    static_cast<std::uint64_t>(resident_pages) *
                    static_cast<std::uint64_t>(page_size);
                out.resident_available = true;
            }
        }
        std::fclose(file);
    }
#endif
#endif
    return out;
}

// MP-007B P1-A: owner-loop wake signal. One pollable handle in the owner's
// poll set; any thread (and a signal handler) may notify(). Notifications
// coalesce through `armed_`: only the false->true transition writes, so at
// most one token is ever outstanding and a write can never block or fail
// for lack of space.
//
// Handoff ordering (see docs/receipts/mp-007b-p1a/WAKE-PROTOCOL.md):
//   producer: publish work under its own lock; unlock; notify():
//             if (!armed_.exchange(true, acq_rel)) write token.
//   owner:    poll; if readable: drain(): read token(s); then
//             armed_.exchange(false, acq_rel); then drain every queue
//             before the next poll.
// A producer whose exchange observed `true` is ordered before the owner's
// clearing exchange (release sequence on armed_), so its work is visible to
// the owner's subsequent queue drain. A producer whose exchange follows the
// clear observes `false` and writes a fresh token, so the next poll returns
// immediately. No notification is lost and no token is left stale.
//
// Backends: Linux eventfd; other POSIX a nonblocking pipe (also selectable on
// Linux with MP_OWNER_WAKE_FORCE_PIPE for qualification); Windows a loopback
// TCP socket pair, since WSAPoll accepts only sockets.
class OwnerWakeSignal {
public:
    OwnerWakeSignal() = default;
    OwnerWakeSignal(const OwnerWakeSignal&) = delete;
    OwnerWakeSignal& operator=(const OwnerWakeSignal&) = delete;
    ~OwnerWakeSignal() { close_all(); }

    bool open(std::string& error) {
#if defined(_WIN32)
        SOCKET listener = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (listener == INVALID_SOCKET) {
            error = "wake socket failed";
            return false;
        }
        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_port = 0;
        address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        int length = static_cast<int>(sizeof(address));
        bool ok = ::bind(listener, reinterpret_cast<const sockaddr*>(&address),
                         sizeof(address)) == 0 &&
                  ::listen(listener, 1) == 0 &&
                  ::getsockname(listener, reinterpret_cast<sockaddr*>(&address),
                                &length) == 0;
        if (ok) {
            write_ = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
            ok = write_ != INVALID_SOCKET &&
                 ::connect(write_, reinterpret_cast<const sockaddr*>(&address),
                           sizeof(address)) == 0;
        }
        if (ok) {
            read_ = ::accept(listener, nullptr, nullptr);
            ok = read_ != INVALID_SOCKET;
        }
        closesocket(listener);
        if (ok) {
            BOOL no_delay = TRUE;
            (void)::setsockopt(write_, IPPROTO_TCP, TCP_NODELAY,
                               reinterpret_cast<const char*>(&no_delay),
                               sizeof(no_delay));
            ok = set_nonblocking(read_) && set_nonblocking(write_);
        }
        if (!ok) {
            close_all();
            error = "wake socket pair failed";
            return false;
        }
        return true;
#elif defined(MP_OWNER_WAKE_EVENTFD)
        read_ = ::eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
        if (read_ < 0) {
            error = "eventfd failed";
            return false;
        }
        write_ = read_;
        return true;
#else
        int fds[2] = {-1, -1};
        if (::pipe(fds) != 0) {
            error = "wake pipe failed";
            return false;
        }
        read_ = fds[0];
        write_ = fds[1];
        for (int fd : fds) {
            const int fd_flags = fcntl(fd, F_GETFD, 0);
            if (fd_flags < 0 || fcntl(fd, F_SETFD, fd_flags | FD_CLOEXEC) != 0 ||
                !set_nonblocking(fd)) {
                close_all();
                error = "wake pipe flags failed";
                return false;
            }
        }
        return true;
#endif
    }

    SocketHandle poll_handle() const noexcept { return read_; }

    // Thread-safe and async-signal-safe (lock-free atomic + one write).
    void notify() noexcept {
        if (armed_.exchange(true, std::memory_order_acq_rel)) return;
        write_token();
    }

    // Owner thread only, after poll reported the handle readable.
    void drain() noexcept {
#if defined(_WIN32)
        char buffer[64];
        while (::recv(read_, buffer, sizeof(buffer), 0) > 0) {
        }
#elif defined(MP_OWNER_WAKE_EVENTFD)
        std::uint64_t value = 0;
        while (::read(read_, &value, sizeof(value)) == static_cast<ssize_t>(sizeof(value))) {
        }
#else
        char buffer[64];
        while (::read(read_, buffer, sizeof(buffer)) > 0) {
        }
#endif
        armed_.exchange(false, std::memory_order_acq_rel);
    }

private:
    void write_token() noexcept {
#if defined(_WIN32)
        const char token = 1;
        (void)::send(write_, &token, 1, 0);
#else
        // May run inside a signal handler: preserve the interrupted errno.
        const int saved_errno = errno;
#if defined(MP_OWNER_WAKE_EVENTFD)
        const std::uint64_t one = 1;
        ssize_t written;
        do {
            written = ::write(write_, &one, sizeof(one));
        } while (written < 0 && errno == EINTR);
#else
        const char token = 1;
        ssize_t written;
        do {
            written = ::write(write_, &token, 1);
        } while (written < 0 && errno == EINTR);
#endif
        errno = saved_errno;
#endif
    }

    void close_all() noexcept {
#if defined(MP_OWNER_WAKE_EVENTFD)
        if (read_ != invalid_socket) ::close(read_);
#else
        if (read_ != invalid_socket) close_socket(read_);
        if (write_ != invalid_socket) close_socket(write_);
#endif
        read_ = invalid_socket;
        write_ = invalid_socket;
    }

    std::atomic<bool> armed_{false};
    SocketHandle read_ = invalid_socket;
    SocketHandle write_ = invalid_socket;
};
static_assert(std::atomic<bool>::is_always_lock_free,
              "OwnerWakeSignal::notify must be async-signal-safe");

// Legacy bounded owner poll period; still used when an input cannot signal
// the wake handle (injected test clock, a TemplateSource without wake
// support, or a wake-handle creation failure).
constexpr std::uint64_t kLegacyOwnerPollMs = 20;
// Event-driven idle backstop: the longest the owner sleeps with no deadline.
// It bounds the reaction to an unsignalled external_stop predicate and is a
// defence in depth for any untracked timer; 1 wakeup/s at idle.
constexpr std::uint64_t kOwnerIdleBackstopMs = 1000;

std::uint64_t wall_unix_ms() noexcept {
    const auto now = std::chrono::system_clock::now().time_since_epoch();
    return static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(now).count());
}

std::string json_quote(std::string_view text) {
    static constexpr char digits[] = "0123456789abcdef";
    std::string out;
    out.reserve(text.size() + 2);
    out.push_back('"');
    for (const char raw : text) {
        const auto c = static_cast<unsigned char>(raw);
        switch (c) {
        case '"': out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\b': out += "\\b"; break;
        case '\f': out += "\\f"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        default:
            if (c < 0x20 || c == 0x7f) {
                out += "\\u00";
                out.push_back(digits[c >> 4]);
                out.push_back(digits[c & 0x0f]);
            } else {
                out.push_back(static_cast<char>(c));
            }
            break;
        }
    }
    out.push_back('"');
    return out;
}

std::string hex_hash(const Hash32& hash) {
    static constexpr char digits[] = "0123456789abcdef";
    std::string out;
    out.reserve(64);
    for (const auto byte : hash) {
        out.push_back(digits[byte >> 4]);
        out.push_back(digits[byte & 0x0f]);
    }
    return out;
}

double uint128_to_display_double(const UInt128& value) {
    double out = 0.0;
    for (std::size_t i = 0; i < value.words.size(); ++i)
        out += std::ldexp(static_cast<double>(value.words[i]), 32 * static_cast<int>(i));
    return out;
}

std::string encode_generic_error(int code, std::string_view message) {
    std::string out;
    out.reserve(128 + message.size());
    out += "{\"id\":null,\"jsonrpc\":\"2.0\",\"method\":\"parse_error\",\"result\":null,\"error\":{\"code\":";
    out += std::to_string(code);
    out += ",\"message\":";
    out += json_quote(message);
    out += "}}\n";
    return out;
}

JobRegistryConfig make_registry_config(const ServerConfig& config) {
    JobRegistryConfig out;
    out.max_history = config.max_history;
    out.max_sessions = config.max_authenticated_sessions;
    out.job_ttl_ms = 0; // monotonic expiry is owned by the server event loop
    out.max_replay_entries_per_job = config.max_replay_entries_per_job;
    out.timestamp_refresh_grace_ms = config.timestamp_refresh_grace_ms;
    out.predecessor_job_ttl_ms = config.job_ttl_ms;
    out.initial_session_counter = config.initial_session_counter;
    out.initial_generation_counter = config.initial_generation_counter;
    out.initial_wire_counter = config.initial_wire_counter;
    return out;
}

PersistenceOpenMode map_persistence_open_mode(
    PersistenceDatabaseMode mode) noexcept {
    switch (mode) {
    case PersistenceDatabaseMode::create_new:
        return PersistenceOpenMode::create_new;
    case PersistenceDatabaseMode::open_existing:
        return PersistenceOpenMode::open_existing;
    case PersistenceDatabaseMode::open_or_create:
        return PersistenceOpenMode::open_or_create;
    }
    return PersistenceOpenMode::open_or_create;
}

constexpr int kLowDifficultyError = -32501;
constexpr int kWrongHashError = -32502;
constexpr int kDuplicateError = -32503;
constexpr int kAlreadyAuthenticatedError = -32504;
constexpr int kNotAuthenticatedError = -32505;
constexpr int kNoJobError = -32506;
constexpr int kVerificationLimitedError = -32507;
constexpr int kServerCapacityError = -32508;
constexpr int kInvalidRequestError = -32600;
constexpr int kParseError = -32700;

bool parse_hash_hex_lower(const std::string& text, Hash32& out) noexcept {
    if (text.size() != 64) return false;
    auto hex = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        return -1;
    };
    for (std::size_t i = 0; i < 32; ++i) {
        const int high = hex(text[i * 2]);
        const int low = hex(text[i * 2 + 1]);
        if (high < 0 || low < 0) return false;
        out[i] = static_cast<std::uint8_t>((high << 4) | low);
    }
    return true;
}

// Incremental retained-template memory accounting. Holders acquire and
// release references on the single owner loop; unique snapshot identity is the
// immutable TemplateSnapshot pointer, matching the previous set-based full
// recomputation. The raw pointer is used only as a key (and to read bytes on
// first acquisition).
class TemplateMemoryAccountant {
public:
    void retain(const TemplateSnapshot* snapshot) {
        if (snapshot == nullptr) return;
        auto [it, inserted] = entries_.try_emplace(snapshot);
        if (inserted) {
            it->second.bytes = snapshot->retained_bytes();
            total_bytes_ += it->second.bytes;
        }
        ++it->second.references;
    }

    void release(const TemplateSnapshot* snapshot) {
        if (snapshot == nullptr) return;
        const auto it = entries_.find(snapshot);
        assert(it != entries_.end());
        if (it == entries_.end()) return;
        assert(it->second.references > 0);
        --it->second.references;
        if (it->second.references == 0) {
            total_bytes_ -= it->second.bytes;
            entries_.erase(it);
        }
    }

    bool contains(const TemplateSnapshot* snapshot) const {
        return snapshot != nullptr && entries_.contains(snapshot);
    }
    std::size_t total_bytes() const noexcept { return total_bytes_; }
    std::size_t unique_count() const noexcept { return entries_.size(); }

private:
    struct Entry {
        std::size_t references = 0;
        std::size_t bytes = 0;
    };
    std::map<const TemplateSnapshot*, Entry> entries_;
    std::size_t total_bytes_ = 0;
};

} // namespace

std::string_view describe(ConnectionState state) noexcept {
    switch (state) {
    case ConnectionState::connected: return "connected";
    case ConnectionState::unauthenticated: return "unauthenticated";
    case ConnectionState::authenticated: return "authenticated";
    case ConnectionState::active: return "active";
    case ConnectionState::closing: return "closing";
    case ConnectionState::closed: return "closed";
    }
    return "unknown connection state";
}

std::string format_server_metrics(const ServerMetrics& m) {
    std::ostringstream out;
    out << "{\"uptime_ms\":" << m.uptime_ms
        << ",\"connections_total\":" << m.connections_total
        << ",\"connections_active\":" << m.connections_active
        << ",\"authenticated_sessions\":" << m.authenticated_sessions
        << ",\"max_connections_seen\":" << m.max_connections_seen
        << ",\"login_ok\":" << m.login_ok
        << ",\"login_rejected\":" << m.login_rejected
        << ",\"auth_timeouts\":" << m.auth_timeouts
        << ",\"idle_timeouts\":" << m.idle_timeouts
        << ",\"connections_closed\":" << m.connections_closed
        << ",\"transport_errors\":" << m.transport_errors
        << ",\"protocol_errors\":" << m.protocol_errors
        << ",\"jobs_issued\":" << m.jobs_issued
        << ",\"job_broadcasts\":" << m.job_broadcasts
        << ",\"jobs_expired\":" << m.jobs_expired
        << ",\"jobs_invalidated\":" << m.jobs_invalidated
        << ",\"stale_job_pushes_dropped\":" << m.stale_job_pushes_dropped
        << ",\"accepted_shares\":" << m.accepted_shares
        << ",\"rejected_shares\":" << m.rejected_shares
        << ",\"stale_shares\":" << m.stale_shares
        << ",\"stale_reasons\":{\"expired\":" << m.stale_reasons.expired
        << ",\"superseded_same_height\":"
        << m.stale_reasons.superseded_same_height
        << ",\"height_advanced\":" << m.stale_reasons.height_advanced
        << ",\"reorg\":" << m.stale_reasons.reorg
        << ",\"replay_saturated\":" << m.stale_reasons.replay_saturated
        << ",\"session_closed\":" << m.stale_reasons.session_closed
        << ",\"mining_paused\":" << m.stale_reasons.mining_paused
        << ",\"settlement_failed\":" << m.stale_reasons.settlement_failed
        << ",\"mismatched\":" << m.stale_reasons.mismatched << '}'
        << ",\"mining_pause_events\":" << m.mining_pause_events
        << ",\"mining_resume_events\":" << m.mining_resume_events
        << ",\"mining_paused_total_ms\":" << m.mining_paused_total_ms
        << ",\"resume_job_broadcasts\":" << m.resume_job_broadcasts
        << ",\"timestamp_predecessor_credits\":"
        << m.timestamp_predecessor_credits
        << ",\"timestamp_predecessor_expirations\":"
        << m.timestamp_predecessor_expirations
        << ",\"duplicate_submissions\":" << m.duplicate_submissions
        << ",\"mismatched_submissions\":" << m.mismatched_submissions
        << ",\"verification_work\":" << m.verification_work
        << ",\"verification_limited\":" << m.verification_limited
        << ",\"verification_deferred\":" << m.verification_deferred
        << ",\"verification_backpressured\":" << m.verification_backpressured
        << ",\"request_parses\":" << m.request_parses
        << ",\"owner_poll_wakeups\":" << m.owner_poll_wakeups
        << ",\"owner_signal_wakeups\":" << m.owner_signal_wakeups
        << ",\"owner_timeout_wakeups\":" << m.owner_timeout_wakeups
        << ",\"queue_saturation\":" << m.queue_saturation
        << ",\"pending_frames_high_water\":" << m.pending_frames_high_water
        << ",\"output_queue_high_water_bytes\":" << m.output_queue_high_water_bytes
        << ",\"global_output_high_water_bytes\":" << m.global_output_high_water_bytes
        << ",\"template_admissions\":" << m.template_admissions
        << ",\"template_rejections\":" << m.template_rejections
        << ",\"template_publications\":" << m.template_publications
        << ",\"template_refreshes\":" << m.template_refreshes
        << ",\"template_unavailable\":" << m.template_unavailable
        << ",\"template_expired\":" << m.template_expired
        << ",\"template_memory_budget_rejections\":"
        << m.template_memory_budget_rejections
        << ",\"template_retained_history_evictions\":"
        << m.template_retained_history_evictions
        << ",\"template_initial_publications\":" << m.template_initial_publications
        << ",\"template_same_parent_updates\":" << m.template_same_parent_updates
        << ",\"template_height_advances\":" << m.template_height_advances
        << ",\"template_same_height_parent_changes\":"
        << m.template_same_height_parent_changes
        << ",\"template_lower_height_transitions\":"
        << m.template_lower_height_transitions
        << ",\"template_unknown_ancestry_rejections\":"
        << m.template_unknown_ancestry_rejections
        << ",\"template_reorganizations\":" << m.template_reorganizations
        << ",\"authoritative_tip_changes\":" << m.authoritative_tip_changes
        << ",\"tip_incompatible_invalidations\":" << m.tip_incompatible_invalidations
        << ",\"authority_tip_withdrawals\":" << m.authority_tip_withdrawals
        << ",\"tip_authority_expirations\":" << m.tip_authority_expirations
        << ",\"bridge_work_deadline_expirations\":"
        << m.bridge_work_deadline_expirations
        << ",\"work_lease_identity_mismatches\":"
        << m.work_lease_identity_mismatches
        << ",\"template_admission_latency_samples\":"
        << m.template_admission_latency_samples
        << ",\"template_admission_latency_total_ns\":"
        << m.template_admission_latency_total_ns
        << ",\"template_admission_latency_max_ns\":"
        << m.template_admission_latency_max_ns
        << ",\"template_admission_latency_last_ns\":"
        << m.template_admission_latency_last_ns
        << ",\"candidate_discoveries\":" << m.candidate_discoveries
        << ",\"candidate_verified\":" << m.candidate_verified
        << ",\"candidate_constructed\":" << m.candidate_constructed
        << ",\"mock_sink_admissions\":" << m.mock_sink_admissions
        << ",\"mock_sink_duplicates\":" << m.mock_sink_duplicates
        << ",\"mock_sink_capacity_rejections\":" << m.mock_sink_capacity_rejections
        << ",\"candidate_parent_current_eligible\":"
        << m.candidate_parent_current_eligible
        << ",\"candidate_parent_same_parent_superseded\":"
        << m.candidate_parent_same_parent_superseded
        << ",\"candidate_parent_incompatible\":" << m.candidate_parent_incompatible
        << ",\"candidate_parent_unknown\":" << m.candidate_parent_unknown
        << ",\"candidate_record_bytes\":" << m.candidate_record_bytes
        << ",\"candidate_record_bytes_high_water\":"
        << m.candidate_record_bytes_high_water
        << ",\"mock_template_latency_samples\":" << m.mock_template_latency_samples
        << ",\"mock_template_latency_total_ns\":" << m.mock_template_latency_total_ns
        << ",\"mock_template_latency_max_ns\":" << m.mock_template_latency_max_ns
        << ",\"mock_template_latency_last_ns\":" << m.mock_template_latency_last_ns
        << ",\"aggregate_template_bytes\":" << m.aggregate_template_bytes
        << ",\"aggregate_template_bytes_high_water\":"
        << m.aggregate_template_bytes_high_water
        << ",\"unique_templates_accounted\":" << m.unique_templates_accounted
        << ",\"unique_templates_high_water\":" << m.unique_templates_high_water
        << '}';
    return out.str();
}

struct Server::Impl {
    struct OutFrame {
        std::string bytes;
        std::size_t offset = 0;
        bool job_push = false;
        std::uint64_t job_generation = 0;
    };

    struct VerificationWindow {
        std::uint64_t start_ms = 0;
        std::size_t count = 0;
    };

    struct Connection {
        Connection(std::size_t max_frame_bytes)
            : decoder(FrameDecoderConfig{max_frame_bytes, true}) {}

        SocketHandle socket = invalid_socket;
        std::uint64_t id = 0;
        ConnectionState state = ConnectionState::connected;
        FrameDecoder decoder;
        std::uint64_t accepted_ms = 0;
        std::uint64_t last_activity_ms = 0;
        std::optional<SessionId> session;
        std::string login;
        UInt128 fixed_difficulty = UInt128::from_u64(1);
        std::deque<std::string> pending_frames;
        // MP-007B P1-B: parsed form of pending_frames.front(), kept only while
        // that head frame is a submit deferred by the per-iteration
        // verification budget. Invariant: when set, pending_frames is
        // non-empty and *deferred_head == parse_request(pending_frames.front()).
        // Frames are only appended at the back, so the head never changes
        // underneath the cache; it is cleared when the head is dispatched or
        // the connection closes.
        std::optional<WireRequest> deferred_head;
        std::deque<OutFrame> outbound;
        std::size_t outbound_bytes = 0;
        bool read_eof = false;
        bool decoder_poisoned = false;
        bool close_after_drain = false;
        bool hard_close = false;
        std::size_t protocol_errors = 0;
        VerificationWindow verification_window;
        // MP-007B P2-A: bounded burst of limited replies per verification
        // window, then socket reads pause until the limiting window(s) roll.
        std::size_t limited_replies_in_window = 0;
        std::uint64_t limited_window_start_ms = 0;
        std::optional<std::uint64_t> read_backpressure_until_ms;
        // MP-007B P2-A terminal-event handling: FIN observed while reads were
        // paused. If unread bytes remain in the socket, stop polling for the
        // half-close event (it is level-triggered) and drain after backpressure
        // clears; if none remain, read_eof/close_after_drain close promptly.
        bool peer_fin_seen = false;
        bool work_subscribed = false;
        std::optional<std::uint64_t> active_job_generation;
        std::uint64_t active_job_issued_ms = 0;
        std::uint64_t session_started_ms = 0;
    };

    struct SessionTelemetryState {
        std::string login;
        std::string fixed_difficulty;
        std::uint64_t started_ms = 0;
        std::uint64_t jobs_issued = 0;
        std::uint64_t accepted = 0;
        std::uint64_t rejected = 0;
        std::uint64_t stale = 0;
        std::uint64_t duplicate = 0;
        std::uint64_t mismatched = 0;
        double accepted_work = 0.0;
        StaleReasonTelemetry stale_reasons;
    };

    Impl(ServerConfig config, std::unique_ptr<TemplateSource> template_source,
         std::unique_ptr<CandidateSink> candidate_sink, LogSink log_sink,
         ServerMonotonicClock monotonic_clock, ServerTestHooks test_hooks)
        : config_(std::move(config)),
          clock_(std::move(monotonic_clock)),
          source_(std::move(template_source)),
          sink_(std::move(candidate_sink)),
          log_sink_(std::move(log_sink)),
          hooks_(std::move(test_hooks)) {}

    TemplateMemoryAccountant template_accounting_;
    ServerConfig config_;
    ServerMonotonicClock clock_;
    std::unique_ptr<Nonce8Allocator> allocator_;
    std::unique_ptr<JobRegistry> registry_;
    std::unique_ptr<TemplateSource> source_;
    std::unique_ptr<CandidateSink> sink_;
    std::unique_ptr<MockSubmissionTransport> submission_transport_;
    std::unique_ptr<BlockSubmissionController> block_controller_;
    std::unique_ptr<Persistence> persistence_;
    std::optional<Hash32> expected_mock_block_hash_;
    bool mining_pause_logged_ = false;
    bool mining_pause_enforced_ = false;
    bool persistence_failure_reported_ = false;
    std::uint64_t authority_generation_ = 0;
    LogSink log_sink_;
    ServerTestHooks hooks_;
    LogLevel log_level_ = LogLevel::warn;

    SocketHandle listener_ = invalid_socket;
    std::uint16_t bound_port_ = 0;
    bool listening_ = false;
    std::atomic<bool> stop_requested_{false};
    // MP-007B P1-A: wake handle shared with producer callbacks; the raw
    // pointer is published once from start() for request_stop()/wake().
    std::shared_ptr<OwnerWakeSignal> wake_;
    std::atomic<OwnerWakeSignal*> wake_raw_{nullptr};
    std::uint64_t idle_wait_cap_ms_ = kLegacyOwnerPollMs;
    bool event_driven_ = false;
    bool template_backlog_ = false;
    bool started_ = false;
    bool cleaned_up_ = false;
    std::uint64_t start_ms_ = 0;
    std::uint64_t connection_sequence_ = 0;
    // MP-007B P1-C: dispatch rotation cursor, as a connection id (ids are
    // assigned in increasing order and connections_ stays sorted by id). A
    // pass starts at the first connection whose id is greater than the
    // cursor, wrapping to the front. Using an id rather than an index keeps
    // the rotation well defined when connections arrive or depart.
    std::uint64_t dispatch_cursor_id_ = 0;
    std::uint64_t last_grant_connection_id_ = 0;
    std::size_t global_outbound_bytes_ = 0;

    std::vector<std::unique_ptr<Connection>> connections_;
    std::shared_ptr<const TemplateSnapshot> current_template_;
    std::optional<std::uint64_t> current_expected_reward_;
    std::uint64_t template_published_ms_ = 0;
    std::deque<std::shared_ptr<const TemplateSnapshot>> retained_templates_;
    bool authoritative_tip_known_ = false;
    ChainTipObservation authoritative_tip_{};
    bool has_bridge_authority_ = false;
    std::optional<std::uint64_t> tip_authority_deadline_ms_;
    std::optional<std::uint64_t> work_deadline_ms_;
    std::optional<TemplateLeaseIdentity> work_lease_template_;
    std::uint64_t candidate_record_bytes_ = 0;
    VerificationWindow global_verification_window_;
    std::size_t iteration_verifications_ = 0;
    std::size_t outstanding_receipts_ = 0;
    std::vector<std::uint8_t> read_buffer_;
    ServerMetrics metrics_;
    std::map<std::uint64_t, SessionTelemetryState> session_telemetry_;
    double accepted_work_total_ = 0.0;
    BlockEffortTracker effort_tracker_;
    RollingGraphrateEstimator graphrate_estimator_;
    std::optional<double> last_rolling_graphrate_average_;
    std::uint64_t pause_started_ms_ = 0;
    std::string pause_reason_latched_;
    std::uint64_t next_telemetry_snapshot_ms_ = 0;
    bool telemetry_snapshot_failure_logged_ = false;
    std::array<std::uint64_t, kShareLatencySampleCapacity> share_latency_ns_{};
    std::size_t share_latency_count_ = 0;
    std::size_t share_latency_cursor_ = 0;
    std::uint64_t share_latency_last_ns_ = 0;
    bool resource_sample_valid_ = false;
    std::uint64_t resource_last_ns_ = 0;
    std::uint64_t resource_user_ns_ = 0;
    std::uint64_t resource_system_ns_ = 0;

    void request_stop() noexcept {
        stop_requested_.store(true, std::memory_order_relaxed);
        wake();
    }

    void wake() noexcept {
        if (OwnerWakeSignal* signal = wake_raw_.load(std::memory_order_acquire))
            signal->notify();
    }

    // Installs the wake callbacks on every producer. Event-driven waiting is
    // enabled only when every input that can produce owner work is either
    // signalled or deadline-reported: an injected clock can advance without
    // a signal and an opaque TemplateSource may not notify, so both keep the
    // legacy 20 ms cap.
    void install_owner_wake() {
        auto signal = std::make_shared<OwnerWakeSignal>();
        std::string wake_error;
        if (!signal->open(wake_error)) {
            log(LogLevel::warn, "owner_wake_unavailable",
                "\"reason\":" + json_quote(wake_error) +
                    ",\"poll_period_ms\":" + std::to_string(kLegacyOwnerPollMs));
            return;
        }
        wake_ = signal;
        std::function<void()> notify = [signal] { signal->notify(); };
        const bool source_signals = source_->set_owner_wake(notify);
        if (persistence_) persistence_->set_owner_wake(notify);
        if (submission_transport_) submission_transport_->set_owner_wake(notify);
        wake_raw_.store(signal.get(), std::memory_order_release);
        event_driven_ = source_signals && !clock_;
        idle_wait_cap_ms_ = event_driven_ ? kOwnerIdleBackstopMs : kLegacyOwnerPollMs;
        log(LogLevel::info, "owner_wake",
            std::string("\"event_driven\":") + (event_driven_ ? "true" : "false") +
                ",\"idle_wait_cap_ms\":" + std::to_string(idle_wait_cap_ms_));
    }

    std::uint64_t clock_now_ms() const {
        return clock_ ? clock_() : monotonic_ms();
    }

    void log(LogLevel level, std::string_view event, std::string_view fields = {}) {
        if (!log_sink_) return;
        if (log_level_ == LogLevel::off) return;
        if (static_cast<std::uint8_t>(level) > static_cast<std::uint8_t>(log_level_)) return;
        std::string line;
        line.reserve(64 + event.size() + fields.size());
        line += "{\"event\":";
        line += json_quote(event);
        if (!fields.empty()) {
            line += ',';
            line += fields;
        }
        line += '}';
        log_sink_(level, line);
    }

    void transition(Connection& connection, ConnectionState next) {
        connection.state = next;
    }

    void drop_unsent_job_pushes(Connection& connection, std::optional<std::uint64_t> keep_generation = {}) {
        for (auto it = connection.outbound.begin(); it != connection.outbound.end();) {
            const bool old_push = it->job_push && it->offset == 0 &&
                                  (!keep_generation || it->job_generation != *keep_generation);
            if (!old_push) {
                ++it;
                continue;
            }
            if (global_outbound_bytes_ >= it->bytes.size())
                global_outbound_bytes_ -= it->bytes.size();
            else
                global_outbound_bytes_ = 0;
            if (connection.outbound_bytes >= it->bytes.size())
                connection.outbound_bytes -= it->bytes.size();
            else
                connection.outbound_bytes = 0;
            it = connection.outbound.erase(it);
            ++metrics_.stale_job_pushes_dropped;
        }
    }

    bool queue_frame(Connection& connection, std::string bytes, bool job_push = false,
                     std::uint64_t generation = 0) {
        if (connection.state == ConnectionState::closing ||
            connection.state == ConnectionState::closed)
            return false;
        if (job_push && !connection.outbound.empty())
            drop_unsent_job_pushes(connection);
        if (connection.outbound_bytes + bytes.size() > config_.max_pending_output_bytes ||
            global_outbound_bytes_ + bytes.size() > config_.max_global_output_bytes) {
            ++metrics_.queue_saturation;
            connection.hard_close = true;
            return false;
        }
        OutFrame frame;
        frame.bytes = std::move(bytes);
        frame.job_push = job_push;
        frame.job_generation = generation;
        connection.outbound_bytes += frame.bytes.size();
        global_outbound_bytes_ += frame.bytes.size();
        metrics_.output_queue_high_water_bytes =
            std::max(metrics_.output_queue_high_water_bytes, connection.outbound_bytes);
        metrics_.global_output_high_water_bytes =
            std::max(metrics_.global_output_high_water_bytes, global_outbound_bytes_);
        connection.outbound.push_back(std::move(frame));
        return true;
    }

    void finalize_close(Connection& connection) {
        if (connection.state == ConnectionState::closed) return;
        transition(connection, ConnectionState::closing);
        if (connection.socket != invalid_socket) {
            close_socket(connection.socket);
            connection.socket = invalid_socket;
        }
        for (const auto& frame : connection.outbound) {
            if (global_outbound_bytes_ >= frame.bytes.size())
                global_outbound_bytes_ -= frame.bytes.size();
            else
                global_outbound_bytes_ = 0;
        }
        connection.outbound.clear();
        connection.outbound_bytes = 0;
        connection.pending_frames.clear();
        connection.deferred_head.reset();
        connection.read_backpressure_until_ms.reset();
        connection.limited_replies_in_window = 0;
        connection.peer_fin_seen = false;
        if (connection.session) {
            session_telemetry_.erase(connection.session->value);
            (void)registry_->end_session(*connection.session);
            connection.session.reset();
            if (metrics_.authenticated_sessions > 0) --metrics_.authenticated_sessions;
        }
        connection.active_job_generation.reset();
        connection.state = ConnectionState::closed;
        ++metrics_.connections_closed;
        if (metrics_.connections_active > 0) --metrics_.connections_active;
    }

    bool start(std::string& error) {
        const auto validation = validate_server_config(config_);
        if (!validation.ok) {
            error = validation.error;
            return false;
        }
        if (!source_ || !sink_) {
            error = "template source and candidate sink are required";
            return false;
        }
        if (started_) {
            error = "server already started";
            return false;
        }
        if (sink_->capacity() == 0) {
            error = "candidate sink capacity must be positive";
            return false;
        }
#if defined(_WIN32)
        WSADATA winsock_data{};
        if (WSAStartup(MAKEWORD(2, 2), &winsock_data) != 0) {
            error = "WSAStartup failed";
            return false;
        }
#endif
        BlockLifecycleLimits lifecycle_limits;
        lifecycle_limits.max_candidates = config_.max_block_candidates;
        lifecycle_limits.max_pending_submissions = config_.max_pending_submissions;
        lifecycle_limits.max_unknown_outcomes = config_.max_unknown_outcomes;
        lifecycle_limits.max_reconciliation_work = config_.max_reconciliation_work;
        lifecycle_limits.max_dedup_identities = config_.max_dedup_identities;
        lifecycle_limits.max_serialized_block_bytes =
            config_.max_candidate_serialized_block_bytes;
        lifecycle_limits.max_evidence_records_per_candidate =
            config_.max_evidence_records_per_candidate;
        lifecycle_limits.max_saturated_candidate_evidence =
            config_.max_saturation_evidence;
        lifecycle_limits.reconciliation_interval_ms =
            config_.reconciliation_interval_ms;
        lifecycle_limits.eligibility_retry_ms = config_.eligibility_retry_ms;
        lifecycle_limits.submission_owner_deadline_ms =
            config_.submission_owner_deadline_ms;
        if (config_.mock_submit_blocks || config_.live_submit_blocks) {
            MockSubmissionConfig submission_config;
            if (config_.live_submit_blocks) {
                submission_config.live_isolated = true;
                submission_config.mainnet_opt_in = config_.mainnet;
                submission_config.isolated_single_node =
                    config_.daemon_single_node;
                submission_config.host = config_.daemon_rpc_host;
                submission_config.port = config_.daemon_rpc_port;
                submission_config.expected_nettype =
                    config_.daemon_expected_nettype;
            } else {
                submission_config.mock_mode = config_.mock_mode;
                submission_config.host = config_.mock_rpc_host;
                submission_config.port = config_.mock_rpc_port;
                submission_config.expected_block_hash_hex =
                    config_.mock_submission_expected_block_hash;
            }
            submission_config.request_timeout_ms = config_.rpc_timeout_ms;
            submission_config.connect_timeout_ms = config_.rpc_connect_timeout_ms;
            submission_config.max_request_body_bytes =
                config_.max_submission_request_body_bytes;
            submission_config.max_response_bytes =
                config_.max_submission_response_bytes;
            submission_config.max_json_arena_bytes = config_.max_json_arena_bytes;
            submission_config.max_http_header_bytes =
                config_.max_http_header_bytes;
            submission_config.max_http_header_lines =
                config_.max_http_header_lines;
            submission_config.max_http_header_line_bytes =
                config_.max_http_header_line_bytes;
            submission_config.clock = [this] { return clock_now_ms(); };
            submission_config.test_boundary_hook =
                hooks_.submission_boundary_hook;
            std::string isolation_error;
            if (!submission_transport_isolation_valid(submission_config,
                                                      &isolation_error)) {
                error = isolation_error;
                return false;
            }
            if (!config_.live_submit_blocks) {
                Hash32 expected{};
                if (!parse_hash_hex_lower(
                        submission_config.expected_block_hash_hex, expected)) {
                    error = "invalid expected mock fixture block hash";
                    return false;
                }
                expected_mock_block_hash_ = expected;
            }
            try {
                submission_transport_ =
                    std::make_unique<MockSubmissionTransport>(submission_config);
            } catch (const std::exception& ex) {
                error = std::string("submission transport init failed: ") +
                        ex.what();
                return false;
            }
        }
        SubmissionCommandSink command_sink;
        if (submission_transport_) {
            command_sink = [this](const SubmissionRpcCommand& command,
                                  std::string& enqueue_error) {
                return submission_transport_->enqueue(command, enqueue_error);
            };
        }
        BlockLifecycleLogSink lifecycle_log =
            [this](const std::string& event, const std::string& fields) {
                log(LogLevel::info, event, fields);
            };
        const std::uint64_t transport_lifetime =
            submission_transport_ ? submission_transport_->session_id() : 0;
        log_level_ = config_.log_level;

        // Persistence is initialized before the nonce allocator: with
        // persistence the allocator ALWAYS comes from the durably committed
        // nonce reservation of this process lifetime (MP-006-R3, AUD-P0-01).
        std::unique_ptr<Persistence> persistence;
        RecoveryResult recovery_result;
        const std::uint32_t configured_floor = config_.nonce_epoch.value_or(1u);
        if (config_.persistence_enabled) {
            PersistenceConfig persistence_config;
            persistence_config.database_path = config_.persistence_database_path;
            persistence_config.open_mode = map_persistence_open_mode(config_.persistence_database_mode);
            persistence_config.wal_mode = config_.persistence_wal_mode;
            persistence_config.synchronous_full = config_.persistence_synchronous_full;
            persistence_config.wal_autocheckpoint_pages = config_.persistence_wal_autocheckpoint_pages;
            persistence_config.max_pending_commands = config_.persistence_max_pending_commands;
            persistence_config.max_pending_completions = config_.persistence_max_pending_completions;
            persistence_config.critical_reserve = config_.persistence_critical_reserve;
            persistence_config.max_candidates = config_.persistence_max_candidates;
            persistence_config.max_templates = config_.persistence_max_templates;
            persistence_config.max_submission_attempts_per_candidate = config_.persistence_max_submission_attempts_per_candidate;
            persistence_config.max_chain_evidence_per_candidate = config_.persistence_max_chain_evidence_per_candidate;
            persistence_config.max_total_submission_attempts = config_.persistence_max_total_submission_attempts;
            persistence_config.max_total_chain_evidence = config_.persistence_max_total_chain_evidence;
            persistence_config.max_archived_candidates = config_.persistence_max_archived_candidates;
            persistence_config.max_candidate_tombstones = config_.persistence_max_candidate_tombstones;
            persistence_config.admission_reserve = config_.persistence_admission_reserve;
            persistence_config.max_archived_summaries = config_.max_archived_summaries;
            persistence_config.acknowledge_storage_saturation =
                config_.persistence_acknowledge_saturation;
            persistence_config.integrity_check_on_open = config_.persistence_integrity_check_on_open;
            persistence_config.busy_timeout_ms = config_.persistence_busy_timeout_ms;
            persistence_config.max_page_count = config_.persistence_max_page_count;
            persistence_config.nonce_epoch_floor = configured_floor;
            persistence_config.nonce_first_sequence = config_.nonce_first_sequence;
            persistence_config.legacy_migration_acknowledged =
                config_.persistence_legacy_migration_acknowledged;
            persistence_config.legacy_migration_nonce_floor =
                config_.persistence_legacy_migration_nonce_floor;
            persistence = std::make_unique<Persistence>(std::move(persistence_config));
            recovery_result = persistence->initialize();
            if (recovery_status_is_fatal(recovery_result.status)) {
                error = "persistence initialization failed (" +
                        std::string(describe(recovery_result.status)) + "): " +
                        recovery_result.error;
                return false;
            }
            const bool prior_effort_state =
                recovery_result.status == RecoveryStatus::recovered_from_crash ||
                recovery_result.status ==
                    RecoveryStatus::interrupted_initialization ||
                !recovery_result.recovered_candidates.empty() ||
                !recovery_result.archived_candidates.empty();
            if (prior_effort_state) effort_tracker_.mark_current_round_unknown();
            std::uint32_t epoch = persistence->current_nonce_epoch();
            std::uint32_t first_sequence = persistence->next_nonce_sequence();
#if defined(MP_TEST_HOOKS)
            // Instrumented builds only: deterministic allocator alignment for
            // restart tests against fixed historical fixtures (epoch 0). The
            // distribution build cannot reach this path.
            if (recovery_result.status == RecoveryStatus::recovered_from_crash &&
                hooks_.recovered_nonce_allocator_override) {
                if (const auto o = hooks_.recovered_nonce_allocator_override()) {
                    epoch = o->first;
                    first_sequence = o->second;
                    log(LogLevel::warn, "test_nonce_allocator_override",
                        "\"epoch\":" + std::to_string(epoch) +
                            ",\"first_sequence\":" + std::to_string(first_sequence));
                }
            }
#endif
            allocator_ = std::make_unique<Nonce8Allocator>(epoch, first_sequence);
            registry_ = std::make_unique<JobRegistry>(*allocator_,
                                                      make_registry_config(config_));
            log(LogLevel::info, "nonce_reservation",
                "\"persistent\":true,\"epoch\":" + std::to_string(persistence->current_nonce_epoch()) +
                    ",\"first_sequence\":" + std::to_string(persistence->next_nonce_sequence()) +
                    ",\"lifetime_seq\":" + std::to_string(persistence->current_lifetime()) +
                    ",\"configured_floor\":" + std::to_string(configured_floor));
            if (persistence->current_nonce_epoch() != configured_floor)
                log(LogLevel::info, "nonce_epoch_configuration_superseded",
                    "\"configured_floor\":" + std::to_string(configured_floor) +
                        ",\"reserved_epoch\":" + std::to_string(persistence->current_nonce_epoch()) +
                        ",\"reason\":\"durable_namespace_advanced\"");
            log(LogLevel::info, "persistence_recovered",
                "\"status\":" + json_quote(std::string(describe(recovery_result.status))) +
                ",\"candidates\":" + std::to_string(recovery_result.recovered_candidates.size()) +
                ",\"archived\":" + std::to_string(recovery_result.archived_candidates.size()) +
                ",\"attempts\":" + std::to_string(recovery_result.recovered_attempts.size()) +
                ",\"evidence\":" + std::to_string(recovery_result.recovered_evidence.size()) +
                ",\"nonce_epoch\":" + std::to_string(recovery_result.nonce_epoch.epoch) +
                ",\"next_sequence\":" + std::to_string(recovery_result.nonce_epoch.next_sequence) +
                ",\"duration_ms\":" + std::to_string(recovery_result.recovery_duration_ms));
        } else {
            // Volatile: an explicitly configured epoch is honoured (legacy and
            // deterministic offline runs); otherwise a random epoch in
            // [2^31, 2^32-1) keeps volatile namespaces disjoint from every
            // persistent namespace (persistent epochs are <= 2^31-1).
            std::uint32_t epoch = 0;
            if (config_.nonce_epoch) {
                epoch = *config_.nonce_epoch;
            } else {
                std::random_device rd;
                const std::uint64_t r = (static_cast<std::uint64_t>(rd()) << 32) ^ rd();
                epoch = static_cast<std::uint32_t>(0x80000000ull + (r % 0x7fffffffull));
            }
            allocator_ = std::make_unique<Nonce8Allocator>(epoch, config_.nonce_first_sequence);
            registry_ = std::make_unique<JobRegistry>(*allocator_,
                                                      make_registry_config(config_));
            log(LogLevel::info, "nonce_reservation",
                "\"persistent\":false,\"epoch\":" + std::to_string(epoch) +
                    ",\"first_sequence\":" + std::to_string(config_.nonce_first_sequence) +
                    ",\"explicit\":" + (config_.nonce_epoch ? "true" : "false"));
            if (config_.mock_submit_blocks)
                log(LogLevel::warn, "volatile_mock_submission_authorized",
                    "\"restart_safe_nonce\":false,\"at_most_once_across_restart\":false");
        }

        auto template_observer =
            [accounting = &template_accounting_](const TemplateSnapshot* snapshot,
                                                  bool retained) {
                if (retained) accounting->retain(snapshot);
                else accounting->release(snapshot);
            };
        registry_->set_template_retention_observer(template_observer);

        BlockPersistenceHooks persistence_hooks;
        if (persistence) {
            Persistence* p = persistence.get();
            persistence_hooks.submit = [p](PersistenceCommand&& command) {
                return p->submit_command(std::move(command));
            };
            persistence_hooks.capacity = [p] { return p->capacity(); };
            persistence_hooks.healthy = [p] { return p->healthy(); };
        }
        lifecycle_limits.admission_reserve = config_.candidate_admission_reserve;
        lifecycle_limits.archive_hold_ms = config_.archive_hold_ms;
        lifecycle_limits.stale_candidate_depth = config_.stale_candidate_depth;
        lifecycle_limits.archived_reconcile_interval_ms = config_.archived_reconcile_interval_ms;
        lifecycle_limits.archived_reconcile_window_blocks = config_.archived_reconcile_window_blocks;
        lifecycle_limits.max_archived_summaries = config_.max_archived_summaries;

        block_controller_ = std::make_unique<BlockSubmissionController>(
            *registry_, lifecycle_limits,
            config_.mock_submit_blocks || config_.live_submit_blocks,
            std::move(command_sink), std::move(lifecycle_log),
            transport_lifetime,
            config_.mock_submit_blocks
                ? config_.mock_submission_expected_block_hash
                : std::string{},
            std::move(persistence_hooks),
            [this] { return clock_now_ms(); },
            config_.live_submit_blocks,
            config_.live_submit_blocks ? config_.daemon_expected_nettype
                                       : std::string{},
            wall_unix_ms,
            config_.daemon_single_node);
        block_controller_->set_template_retention_observer(template_observer);

        if (persistence) {
            persistence->set_critical_failure_handler(
                [this](const std::string& reason) {
                    if (block_controller_)
                        block_controller_->on_persistence_failure_threadsafe(reason);
                });
            // Every durable state, including a fresh one, passes the trusted
            // recovery factory before the controller may use it.
            auto recovery_data = tst::micropool::build_recovery_data(recovery_result);
            if (!recovery_data.ok()) {
                error = "recovery validation failed: " +
                        (recovery_data.error().empty() ? std::string("invalid recovery data")
                                                       : recovery_data.error());
                return false;
            }
            if (!block_controller_->restore_from_recovery(recovery_data, clock_now_ms())) {
                error = "controller restoration failed: " +
                        block_controller_->persistence_failure_reason();
                return false;
            }
            std::size_t unresolved_count = 0;
            for (const auto& c : recovery_data.candidates())
                unresolved_count += c.unresolved_intentions().size();
            log(LogLevel::info, "controller_restored",
                "\"candidates\":" + std::to_string(recovery_data.candidates().size()) +
                ",\"archived\":" + std::to_string(recovery_data.archived().size()) +
                ",\"unresolved_intentions\":" + std::to_string(unresolved_count) +
                ",\"max_admission_sequence\":" +
                std::to_string(recovery_data.max_admission_sequence()) +
                ",\"storage_saturation_latch\":" +
                (recovery_data.storage_saturated_latch() ? "true" : "false"));
        }

        // Do not expose a TCP listener until durable recovery and controller
        // restoration have succeeded. A corrupt database must fail closed
        // before the kernel can accept even a loopback connection.
        listener_ = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (listener_ == invalid_socket) {
            error = "socket creation failed";
            return false;
        }
        if (!set_nonblocking(listener_)) {
            error = "failed to set listener nonblocking";
            close_socket(listener_);
            listener_ = invalid_socket;
            return false;
        }
#if !defined(_WIN32)
        const int flags = fcntl(listener_, F_GETFD, 0);
        if (flags >= 0) (void)fcntl(listener_, F_SETFD, flags | FD_CLOEXEC);
#endif
        const int reuse = 1;
        (void)::setsockopt(listener_, SOL_SOCKET, SO_REUSEADDR,
                           reinterpret_cast<const char*>(&reuse), sizeof(reuse));

        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_port = htons(config_.port);
        if (inet_pton(AF_INET, config_.bind_address.c_str(), &address.sin_addr) != 1) {
            error = "bind address is not a literal IPv4 address";
            close_socket(listener_);
            listener_ = invalid_socket;
            return false;
        }
        if (::bind(listener_, reinterpret_cast<const sockaddr*>(&address),
                   sizeof(address)) != 0) {
            error = "bind failed (listener)";
            close_socket(listener_);
            listener_ = invalid_socket;
            return false;
        }
        if (::listen(listener_, SOMAXCONN) != 0) {
            error = "listen failed";
            close_socket(listener_);
            listener_ = invalid_socket;
            return false;
        }
        sockaddr_in bound_address{};
#if defined(_WIN32)
        int bound_length = static_cast<int>(sizeof(bound_address));
#else
        socklen_t bound_length = sizeof(bound_address);
#endif
        if (getsockname(listener_, reinterpret_cast<sockaddr*>(&bound_address),
                        &bound_length) != 0) {
            error = "failed to query bound port";
            close_socket(listener_);
            listener_ = invalid_socket;
            return false;
        }
        bound_port_ = ntohs(bound_address.sin_port);
        if (bound_port_ == 0) {
            error = "bound port is zero";
            close_socket(listener_);
            listener_ = invalid_socket;
            return false;
        }

        read_buffer_.resize(config_.max_read_chunk_bytes);
        log_level_ = config_.log_level;
        start_ms_ = clock_now_ms();
        next_telemetry_snapshot_ms_ = start_ms_;
        {
            const ServerResourceSample initial = sample_server_resources();
            if (initial.cpu_available) {
                resource_last_ns_ = monotonic_ns();
                resource_user_ns_ = initial.user_ns;
                resource_system_ns_ = initial.system_ns;
                resource_sample_valid_ = true;
            }
        }
        listening_ = true;
        started_ = true;
        cleaned_up_ = false;

        // Store persistence for runtime use
        persistence_ = std::move(persistence);
        install_owner_wake();

        log(LogLevel::info, "listening",
            "\"address\":" + json_quote(config_.bind_address) +
                ",\"port\":" + std::to_string(bound_port_) + ",\"mode\":\"" +
                std::string(config_.mainnet
                                ? "mainnet"
                                : (config_.live_isolated ? "live_isolated" : "mock")) +
                "\"");
        return true;
    }

    void accept_connections(std::uint64_t now) {
        for (std::size_t accepted = 0; accepted < 8; ++accepted) {
            sockaddr_in peer{};
#if defined(_WIN32)
            int peer_length = static_cast<int>(sizeof(peer));
#else
            socklen_t peer_length = sizeof(peer);
#endif
            SocketHandle socket = ::accept(listener_, reinterpret_cast<sockaddr*>(&peer),
                                           &peer_length);
            if (socket == invalid_socket || accepted >= 8) {
                if (socket != invalid_socket) close_socket(socket);
                break;
            }
            ++metrics_.connections_total;
            if (connections_.size() >= config_.max_connections) {
                ++metrics_.transport_errors;
                close_socket(socket);
                continue;
            }
            if (!set_nonblocking(socket)) {
                ++metrics_.transport_errors;
                close_socket(socket);
                continue;
            }
            const int nodelay = 1;
            (void)::setsockopt(socket, IPPROTO_TCP, TCP_NODELAY,
                               reinterpret_cast<const char*>(&nodelay), sizeof(nodelay));
            auto connection = std::make_unique<Connection>(config_.max_frame_bytes);
            connection->socket = socket;
            connection->id = ++connection_sequence_;
            connection->accepted_ms = now;
            connection->last_activity_ms = now;
            connection->state = ConnectionState::connected;
            transition(*connection, ConnectionState::unauthenticated);
            connections_.push_back(std::move(connection));
            ++metrics_.connections_active;
            metrics_.max_connections_seen =
                std::max(metrics_.max_connections_seen, connections_.size());
        }
    }

    bool enqueue_frame_to(Connection& connection, std::string bytes) {
        if (!queue_frame(connection, std::move(bytes))) {
            connection.hard_close = true;
            return false;
        }
        return true;
    }

    bool enqueue_job_push(Connection& connection, const Job& job) {
        if (hooks_.job_push_encode_begin)
            hooks_.job_push_encode_begin(job.generation, monotonic_ns());
        std::string encoded = encode_job_response(WireId{false, "Stratum"}, job);
        if (!queue_frame(connection, std::move(encoded), true, job.generation)) {
            connection.hard_close = true;
            return false;
        }
        if (hooks_.job_push_queued)
            hooks_.job_push_queued(job.generation, monotonic_ns());
        ++metrics_.job_broadcasts;
        return true;
    }

    void expire_connection_job(Connection& connection) {
        if (!connection.session) return;
        drop_unsent_job_pushes(connection);
        if (connection.active_job_generation) {
            const auto generation = *connection.active_job_generation;
            if (registry_->expire_active_job(*connection.session)) {
                ++metrics_.jobs_expired;
                log(LogLevel::info, "job_expired",
                    "\"generation\":" + std::to_string(generation));
            }
            connection.active_job_generation.reset();
            if (connection.state == ConnectionState::active)
                transition(connection, ConnectionState::authenticated);
        } else if (connection.state == ConnectionState::active) {
            transition(connection, ConnectionState::authenticated);
        }
        // Persistent work subscription intent survives job expiry; only a
        // closed/session-ended connection drops it.
    }

    void expire_all_jobs_for_template(Connection& connection) {
        drop_unsent_job_pushes(connection);
        if (!connection.session) return;
        if (connection.active_job_generation) {
            connection.active_job_generation.reset();
            if (connection.state == ConnectionState::active)
                transition(connection, ConnectionState::authenticated);
        } else if (connection.state == ConnectionState::active) {
            transition(connection, ConnectionState::authenticated);
        }
    }

    void apply_work_deadlines(std::uint64_t now) {
        enforce_bridge_authority_deadlines(now);
        for (const auto& owned : connections_) {
            Connection& connection = *owned;
            if (connection.state == ConnectionState::closed || connection.hard_close)
                continue;
            if (connection.session && connection.active_job_generation &&
                config_.job_ttl_ms > 0 && now >= connection.active_job_issued_ms &&
                now - connection.active_job_issued_ms >= config_.job_ttl_ms) {
                expire_connection_job(connection);
            }
        }
        if (current_template_ && config_.template_ttl_ms > 0 &&
            now >= template_published_ms_ &&
            now - template_published_ms_ >= config_.template_ttl_ms) {
            invalidate_template(true);
        }
        if (registry_) {
            const auto expired_predecessors = registry_->expire_predecessors(now);
            if (expired_predecessors > 0) {
                metrics_.timestamp_predecessor_expirations += expired_predecessors;
                log(LogLevel::info, "timestamp_predecessor_expired",
                    "\"count\":" + std::to_string(expired_predecessors));
            }
        }
    }

    void append_graphrate_sample(std::uint64_t now) {
        last_rolling_graphrate_average_ =
            graphrate_estimator_.observe(now, accepted_work_total_);
    }

    std::optional<double> rolling_graphrate_average() const {
        return last_rolling_graphrate_average_;
    }

    std::shared_ptr<const Job> issue_job_for(Connection& connection, std::uint64_t now,
                                             bool broadcast, bool& issued_new) {
        issued_new = false;
        enforce_bridge_authority_deadlines(now);
        if (block_controller_ && block_controller_->mining_paused()) return {};
        if (!connection.session || !current_template_) return {};
        IssueJobRequest request;
        request.session = *connection.session;
        request.template_ref = current_template_;
        request.share_difficulty = connection.fixed_difficulty;
        request.issued_unix_ms = wall_unix_ms();
        request.issued_monotonic_ms = now;
        if (hooks_.job_issue_begin)
            hooks_.job_issue_begin(connection.session->value, monotonic_ns());
        const auto old_job = registry_->active_job(*connection.session);
        const bool old_was_active = old_job && old_job->state == JobState::active;
        auto result = registry_->issue(request);
        if (hooks_.job_issue_end && result.job)
            hooks_.job_issue_end(result.job->generation, monotonic_ns());
        if (result.status == IssueStatus::issued && result.job) {
            issued_new = true;
            ++metrics_.jobs_issued;
            if (connection.session) {
                const auto session = session_telemetry_.find(connection.session->value);
                if (session != session_telemetry_.end()) ++session->second.jobs_issued;
            }
            if (old_was_active && old_job->state != JobState::active)
                ++metrics_.jobs_invalidated;
            connection.active_job_generation = result.job->generation;
            connection.active_job_issued_ms = now;
            transition(connection, ConnectionState::active);
            if (broadcast) (void)enqueue_job_push(connection, *result.job);
            MP_CRASH_BOUNDARY("after_work_issued");
            return result.job;
        }
        if (result.status == IssueStatus::duplicate_active && result.job) {
            // Reusing the same job must preserve its original monotonic
            // issuance deadline; only genuinely new work gets a fresh deadline.
            if (!connection.active_job_generation ||
                *connection.active_job_generation != result.job->generation) {
                connection.active_job_generation = result.job->generation;
                connection.active_job_issued_ms = now;
            }
            transition(connection, ConnectionState::active);
            return result.job;
        }
        // A new tip/template must invalidate the old incompatible job even if
        // fresh work cannot be issued (capacity/nonce exhaustion).
        if (old_job && old_job->state == JobState::active) {
            if (registry_->expire_active_job(*connection.session))
                ++metrics_.jobs_invalidated;
        }
        connection.active_job_generation.reset();
        if (connection.state == ConnectionState::active)
            transition(connection, ConnectionState::authenticated);
        log(LogLevel::warn, "job_issue_failed",
            "\"status\":" + json_quote(describe(result.status)));
        return {};
    }

    void retain_template_ref(const TemplateSnapshot* snapshot) {
        template_accounting_.retain(snapshot);
    }

    void release_template_ref(const TemplateSnapshot* snapshot) {
        template_accounting_.release(snapshot);
    }

    void push_retained_template(
        const std::shared_ptr<const TemplateSnapshot>& snapshot) {
        if (!snapshot) return;
        retain_template_ref(snapshot.get());
        retained_templates_.push_back(snapshot);
    }

    void pop_retained_template() {
        if (retained_templates_.empty()) return;
        release_template_ref(retained_templates_.front().get());
        retained_templates_.pop_front();
    }

    void set_current_template(std::shared_ptr<const TemplateSnapshot> snapshot) {
        const TemplateSnapshot* old_ptr = current_template_.get();
        const TemplateSnapshot* new_ptr = snapshot.get();
        if (old_ptr == new_ptr) {
            current_template_ = std::move(snapshot);
            return;
        }
        if (new_ptr) retain_template_ref(new_ptr);
        auto previous = std::move(current_template_);
        current_template_ = std::move(snapshot);
        if (old_ptr) release_template_ref(old_ptr);
        (void)previous;
    }

    void clear_current_template() {
        current_expected_reward_.reset();
        if (!current_template_) return;
        const TemplateSnapshot* old_ptr = current_template_.get();
        auto previous = std::move(current_template_);
        release_template_ref(old_ptr);
        (void)previous;
    }

    // Existing CandidateSink implementations expose retained snapshots only
    // through retained_template_refs(); it is the compatibility contract for
    // prepopulated and custom sinks. Internal owners stay incremental, while
    // this bounded enumeration is unioned with them by exact pointer identity
    // in project_template_accounting().
    std::vector<std::shared_ptr<const TemplateSnapshot>>
    collect_sink_template_refs() const {
        std::vector<std::shared_ptr<const TemplateSnapshot>> out;
        if (!sink_) return out;
        const auto refs = sink_->retained_template_refs();
        if (refs.size() <= 1) {
            for (const auto& snapshot : refs)
                if (snapshot) out.push_back(snapshot);
            return out;
        }
        std::set<const TemplateSnapshot*> seen;
        out.reserve(refs.size());
        for (const auto& snapshot : refs) {
            if (snapshot && seen.insert(snapshot.get()).second)
                out.push_back(snapshot);
        }
        return out;
    }

    struct TemplateAccountingView {
        std::size_t bytes = 0;
        std::size_t unique = 0;
    };

    TemplateAccountingView project_template_accounting(
        const std::vector<std::shared_ptr<const TemplateSnapshot>>& sink_refs,
        const TemplateSnapshot* extra) const {
        TemplateAccountingView view{template_accounting_.total_bytes(),
                                    template_accounting_.unique_count()};
        bool extra_is_external = false;
        for (const auto& snapshot : sink_refs) {
            const TemplateSnapshot* ptr = snapshot.get();
            if (ptr == nullptr) continue;
            if (ptr == extra) extra_is_external = true;
            if (template_accounting_.contains(ptr)) continue;
            view.bytes += ptr->retained_bytes();
            ++view.unique;
        }
        if (extra != nullptr && !extra_is_external &&
            !template_accounting_.contains(extra)) {
            view.bytes += extra->retained_bytes();
            ++view.unique;
        }
        return view;
    }

#if !defined(NDEBUG)
    std::size_t compute_aggregate_template_bytes(const TemplateSnapshot* extra,
                                                  std::size_t& unique_count) const {
        std::set<const TemplateSnapshot*> seen;
        std::size_t total = 0;
        auto add = [&](const std::shared_ptr<const TemplateSnapshot>& snapshot) {
            if (snapshot && seen.insert(snapshot.get()).second)
                total += snapshot->retained_bytes();
        };
        add(current_template_);
        for (const auto& snapshot : retained_templates_) add(snapshot);
        if (registry_) {
            for (const auto& snapshot : registry_->retained_templates()) add(snapshot);
        }
        if (sink_) {
            for (const auto& snapshot : sink_->retained_template_refs()) add(snapshot);
        }
        if (block_controller_) {
            for (const auto& snapshot : block_controller_->retained_template_refs())
                add(snapshot);
        }
        if (extra && seen.insert(extra).second) total += extra->retained_bytes();
        unique_count = seen.size();
        return total;
    }

    void assert_template_accounting_consistent(
        const std::vector<std::shared_ptr<const TemplateSnapshot>>& sink_refs) const {
        const auto projected = project_template_accounting(sink_refs, nullptr);
        std::size_t unique = 0;
        const auto bytes = compute_aggregate_template_bytes(nullptr, unique);
        assert(projected.bytes == bytes);
        assert(projected.unique == unique);
    }
#endif

    void refresh_template_memory_metrics() {
        const auto sink_refs = collect_sink_template_refs();
#if !defined(NDEBUG)
        assert_template_accounting_consistent(sink_refs);
#endif
        const auto projected = project_template_accounting(sink_refs, nullptr);
        const auto bytes = projected.bytes;
        const auto unique = projected.unique;
        metrics_.aggregate_template_bytes = bytes;
        metrics_.unique_templates_accounted = unique;
        metrics_.aggregate_template_bytes_high_water =
            std::max<std::uint64_t>(metrics_.aggregate_template_bytes_high_water, bytes);
        metrics_.unique_templates_high_water =
            std::max<std::uint64_t>(metrics_.unique_templates_high_water, unique);
    }

    void record_admission_latency(std::uint64_t ns) {
        ++metrics_.template_admission_latency_samples;
        metrics_.template_admission_latency_total_ns += ns;
        metrics_.template_admission_latency_last_ns = ns;
        metrics_.template_admission_latency_max_ns =
            std::max(metrics_.template_admission_latency_max_ns, ns);
    }

    void reject_template(std::string_view reason) {
        ++metrics_.template_rejections;
        log(LogLevel::warn, "template_rejected",
            "\"error\":" + json_quote(reason));
    }

    bool trim_for_template_budget(const TemplateSnapshot* extra,
                                  std::size_t& projected_bytes,
                                  std::size_t& projected_unique) {
        const auto sink_refs = collect_sink_template_refs();
#if !defined(NDEBUG)
        assert_template_accounting_consistent(sink_refs);
#endif
        while (true) {
            const auto projected = project_template_accounting(sink_refs, extra);
            projected_bytes = projected.bytes;
            projected_unique = projected.unique;
            if (projected_bytes <= config_.max_aggregate_template_bytes) return true;
            if (!retained_templates_.empty()) {
                pop_retained_template();
                continue;
            }
            if (registry_ && registry_->history_size() > 0 &&
                registry_->evict_oldest_retired_job()) {
                ++metrics_.template_retained_history_evictions;
                continue;
            }
            return false;
        }
    }

    std::optional<TemplateLeaseIdentity> current_template_lease() const {
        if (!current_template_) return std::nullopt;
        return TemplateLeaseIdentity{current_template_->template_id(),
                                     current_template_->content_digest()};
    }

    bool work_lease_matches_snapshot(
        const std::optional<TemplateLeaseIdentity>& lease,
        const TemplateSnapshot& snapshot) const {
        return lease.has_value() &&
               lease->template_id == snapshot.template_id() &&
               lease->content_digest == snapshot.content_digest();
    }

    void clear_work_lease() {
        work_deadline_ms_.reset();
        work_lease_template_.reset();
    }

    void retire_all_jobs_and_clear_template(JobState retire_state,
                                            std::string_view log_event,
                                            std::string_view reason) {
        const auto retired = registry_ ? registry_->retire_active_jobs(retire_state) : 0;
        metrics_.jobs_invalidated += retired;
        clear_current_template();
        template_published_ms_ = 0;
        clear_work_lease();
        for (const auto& owned : connections_)
            expire_all_jobs_for_template(*owned);
        if (retired > 0) {
            ++metrics_.tip_incompatible_invalidations;
            log(LogLevel::info, log_event,
                "\"jobs_retired\":" + std::to_string(retired) +
                    ",\"reason\":" + json_quote(reason));
        }
        if (sink_) {
            sink_->reclassify_after_authority_change(
                authoritative_tip_known_,
                authoritative_tip_known_ ? &authoritative_tip_.top_hash : nullptr,
                authoritative_tip_known_ ? authoritative_tip_.height : 0);
        }
        refresh_template_memory_metrics();
    }

    void enforce_bridge_authority_deadlines(std::uint64_t now) {
        if (tip_authority_deadline_ms_ && now >= *tip_authority_deadline_ms_) {
            if (authoritative_tip_known_) {
                authoritative_tip_known_ = false;
                ++authority_generation_;
                ++metrics_.tip_authority_expirations;
                tip_authority_deadline_ms_.reset();
                // Revoke queued submission permits immediately at the owner
                // authority transition, before logging/reclassification.
                sync_submission_authority_now(now, true);
                log(LogLevel::info, "tip_authority_expired",
                    "\"reason\":\"authority_deadline\"");
                if (sink_) sink_->reclassify_after_authority_change(false, nullptr, 0);
            } else {
                tip_authority_deadline_ms_.reset();
                sync_submission_authority_now(now, false);
            }
        }
        if (work_deadline_ms_ && now >= *work_deadline_ms_) {
            if (current_template_) {
                clear_current_template();
                template_published_ms_ = 0;
                const auto retired = registry_->expire_all_active_jobs();
                metrics_.jobs_invalidated += retired;
                metrics_.jobs_expired += retired;
                ++metrics_.bridge_work_deadline_expirations;
                for (const auto& owned : connections_)
                    expire_all_jobs_for_template(*owned);
                if (sink_) {
                    sink_->reclassify_after_authority_change(
                        authoritative_tip_known_,
                        authoritative_tip_known_ ? &authoritative_tip_.top_hash : nullptr,
                        authoritative_tip_known_ ? authoritative_tip_.height : 0);
                }
                sync_submission_authority_now(now, false);
                log(LogLevel::info, "bridge_work_deadline_expired",
                    "\"jobs_retired\":" + std::to_string(retired));
                refresh_template_memory_metrics();
            }
            clear_work_lease();
            sync_submission_authority_now(now, false);
        }
    }

    void withdraw_authority_tip_only(std::string_view reason,
                                     std::uint64_t now_ms) {
        const bool was_known = authoritative_tip_known_;
        if (was_known) {
            authoritative_tip_known_ = false;
            ++authority_generation_;
            ++metrics_.authority_tip_withdrawals;
        }
        tip_authority_deadline_ms_.reset();
        // Revoke/update queued submission permits immediately, before logging
        // callbacks and sink reclassification/event processing.
        sync_submission_authority_now(now_ms, was_known);
        if (was_known) {
            log(LogLevel::info, "authority_tip_withdrawn",
                "\"reason\":" + json_quote(reason));
        }
        if (sink_) sink_->reclassify_after_authority_change(false, nullptr, 0);
    }

    void retire_work_for_authority(const TemplateSourceEvent& event) {
        const bool reorgish =
            (event.kind == TemplateSourceEventKind::tip_changed && !event.tip.has_value()) ||
            event.transition == TemplateTransition::same_height_parent_change ||
            event.transition == TemplateTransition::lower_height_chain_transition ||
            event.transition == TemplateTransition::unknown_parent_ancestry ||
            event.transition == TemplateTransition::explicit_reorganization;
        const JobState retire_state =
            reorgish ? JobState::orphaned_reorg : JobState::expired;
        const char* log_event =
            event.kind == TemplateSourceEventKind::tip_changed ||
                    event.transition == TemplateTransition::unknown_parent_ancestry
                ? "template_invalidated_on_tip"
                : "template_invalidated_by_bridge";
        retire_all_jobs_and_clear_template(retire_state, log_event, event.reason);
        if (event.kind == TemplateSourceEventKind::unavailable) {
            if (event.reason.find("expired") != std::string::npos)
                ++metrics_.template_expired;
            else
                ++metrics_.template_unavailable;
        }
    }

    void apply_event_authority(const TemplateSourceEvent& event, std::uint64_t now) {
        if (!event.has_authority) return;
        has_bridge_authority_ = true;
        bool accepted_tip = false;
        if (event.tip_authorized) {
            accepted_tip = event.tip.has_value() &&
                           event.tip_authority_deadline_ms.has_value() &&
                           *event.tip_authority_deadline_ms > now;
            if (accepted_tip) {
                // Install the fresh validated deadline only after complete
                // authority validation and before applying the new tip.
                tip_authority_deadline_ms_ = *event.tip_authority_deadline_ms;
                apply_tip_observation(*event.tip, event.transition, now);
            } else {
                // Do not restore expired or incomplete authority evidence.
                withdraw_authority_tip_only("expired_or_incomplete_authority", now);
            }
        } else {
            withdraw_authority_tip_only(event.reason, now);
        }
        if (event.invalidate_work) {
            retire_work_for_authority(event);
            clear_work_lease();
        } else if (event.kind != TemplateSourceEventKind::publish &&
                   event.kind != TemplateSourceEventKind::refresh) {
            apply_status_work_lease(event, now);
        }
    }

    void apply_status_work_lease(const TemplateSourceEvent& event,
                                 std::uint64_t now) {
        if (!event.work_deadline_ms) return;
        const auto current = current_template_lease();
        if (!current) {
            log(LogLevel::info, "work_lease_ignored",
                "\"reason\":\"no_current_template\"");
            return;
        }
        if (!event.work_template || *event.work_template != *current) {
            ++metrics_.work_lease_identity_mismatches;
            log(LogLevel::info, "work_lease_ignored",
                "\"reason\":\"identity_mismatch\"");
            return;
        }
        if (work_deadline_ms_ && now >= *work_deadline_ms_) {
            log(LogLevel::info, "work_lease_ignored",
                "\"reason\":\"work_already_expired\"");
            return;
        }
        work_deadline_ms_ = *event.work_deadline_ms;
        work_lease_template_ = *event.work_template;
    }

    void apply_tip_observation(const ChainTipObservation& tip,
                               TemplateTransition transition, std::uint64_t now) {
        const bool changed =
            !authoritative_tip_known_ ||
            authoritative_tip_.height != tip.height ||
            authoritative_tip_.top_hash != tip.top_hash ||
            authoritative_tip_.next_difficulty != tip.next_difficulty;
        authoritative_tip_ = tip;
        authoritative_tip_known_ = true;
        if (changed) ++authority_generation_;
        // Linearize fresh authority/revocation at the actual owner authority
        // transition, before callbacks, logging, sink reclassification or
        // job/template retirement. Same-tip refresh keeps the same lease/gate
        // epoch and does not invalidate otherwise valid permits.
        sync_submission_authority_now(now, changed);
        if (changed) {
            ++metrics_.authoritative_tip_changes;
            if (sink_) {
                sink_->reclassify_after_authority_change(
                    true, &authoritative_tip_.top_hash,
                    authoritative_tip_.height);
            }
        }
        if (!current_template_) return;
        if (current_template_->height() == tip.height &&
            current_template_->previous_hash() == tip.top_hash &&
            current_template_->network_difficulty() == tip.next_difficulty)
            return;
        const JobState retire_state =
            current_template_->height() < tip.height
                ? JobState::superseded_height_advanced
                : JobState::orphaned_reorg;
        retire_all_jobs_and_clear_template(
            retire_state, "template_invalidated_on_tip",
            std::string(describe(transition)));
    }

    void withdraw_authoritative_tip(TemplateTransition transition,
                                    std::string_view reason,
                                    std::uint64_t now_ms) {
        const bool was_known = authoritative_tip_known_;
        authoritative_tip_known_ = false;
        if (was_known) ++authority_generation_;
        tip_authority_deadline_ms_.reset();
        sync_submission_authority_now(now_ms, was_known);
        if (!current_template_) return;
        (void)transition;
        retire_all_jobs_and_clear_template(JobState::orphaned_reorg,
                                           "template_invalidated_on_tip", reason);
    }

    void publish_template(const TemplatePublication& publication, std::uint64_t now,
                          bool refresh_event, TemplateTransition event_transition,
                          std::optional<std::uint64_t> event_work_deadline,
                          const std::optional<TemplateLeaseIdentity>& event_work_template) {
        const auto began_ns = monotonic_ns();
        std::shared_ptr<const TemplateSnapshot> snapshot;
        if (publication.admitted_snapshot) {
            snapshot = publication.admitted_snapshot;
            const bool valid =
                snapshot && snapshot->validated() &&
                snapshot->template_id() == publication.template_id &&
                snapshot->height() == publication.metadata.height &&
                snapshot->previous_hash() == publication.metadata.previous_hash &&
                snapshot->network_difficulty() == publication.metadata.network_difficulty;
            if (!valid) {
                reject_template("invalid_pre_admitted_template");
                return;
            }
            record_admission_latency(publication.validation_ns);
        } else {
            const auto admission_start = monotonic_ns();
            auto admitted = admit_block_template(publication.template_id,
                                                 publication.block_template_blob,
                                                 publication.block_hashing_blob,
                                                 publication.metadata);
            if (!admitted) {
                reject_template(describe(admitted.error));
                return;
            }
            snapshot = admitted.snapshot;
            const auto admission_end = monotonic_ns();
            record_admission_latency(admission_end >= admission_start
                                         ? admission_end - admission_start
                                         : 0);
        }
        if (authoritative_tip_known_) {
            if (snapshot->height() != authoritative_tip_.height ||
                snapshot->previous_hash() != authoritative_tip_.top_hash ||
                snapshot->network_difficulty() != authoritative_tip_.next_difficulty) {
                ++metrics_.template_unknown_ancestry_rejections;
                reject_template("authoritative_parent_mismatch");
                return;
            }
        }
        const bool lease_valid =
            event_work_deadline.has_value() == event_work_template.has_value() &&
            (!event_work_deadline ||
             work_lease_matches_snapshot(event_work_template, *snapshot));
        if (!lease_valid) {
            reject_template("authoritative_work_lease_template_mismatch");
            return;
        }
        const bool identical =
            current_template_ && current_template_->same_content(*snapshot);
        if (identical) {
            ++metrics_.template_admissions;
            ++metrics_.template_refreshes;
            current_expected_reward_ = publication.expected_reward;
            template_published_ms_ = now;
            work_deadline_ms_ = event_work_deadline;
            work_lease_template_ = event_work_template;
            log(LogLevel::info, "template_refreshed",
                "\"height\":" + std::to_string(snapshot->height()) +
                    ",\"reason\":" + json_quote(refresh_event
                                                     ? "daemon_authoritative_refresh"
                                                     : "identical_template_publication"));
            refresh_template_memory_metrics();
            return;
        }

        std::size_t projected_bytes = 0;
        std::size_t projected_unique = 0;
        if (!trim_for_template_budget(snapshot.get(), projected_bytes,
                                      projected_unique)) {
            ++metrics_.template_memory_budget_rejections;
            reject_template("aggregate_template_memory_budget_exceeded");
            refresh_template_memory_metrics();
            return;
        }
        ++metrics_.template_admissions;
        ++metrics_.template_publications;

        TemplateTransition transition = event_transition;
        if (publication.reorg) transition = TemplateTransition::explicit_reorganization;
        if (transition == TemplateTransition::none ||
            transition == TemplateTransition::identical_template) {
            if (!current_template_) {
                transition = TemplateTransition::initial_publication;
            } else if (snapshot->height() > current_template_->height()) {
                transition = TemplateTransition::height_advance;
            } else if (snapshot->height() < current_template_->height()) {
                transition = TemplateTransition::lower_height_chain_transition;
            } else if (snapshot->previous_hash() == current_template_->previous_hash()) {
                transition = TemplateTransition::same_parent_new_template;
            } else {
                transition = TemplateTransition::same_height_parent_change;
            }
        }
        switch (transition) {
        case TemplateTransition::initial_publication:
            ++metrics_.template_initial_publications;
            break;
        case TemplateTransition::same_parent_new_template:
            ++metrics_.template_same_parent_updates;
            break;
        case TemplateTransition::height_advance:
            ++metrics_.template_height_advances;
            break;
        case TemplateTransition::same_height_parent_change:
            ++metrics_.template_same_height_parent_changes;
            ++metrics_.template_reorganizations;
            break;
        case TemplateTransition::lower_height_chain_transition:
            ++metrics_.template_lower_height_transitions;
            ++metrics_.template_reorganizations;
            break;
        case TemplateTransition::explicit_reorganization:
            ++metrics_.template_reorganizations;
            break;
        default:
            break;
        }

        push_retained_template(snapshot);
        while (retained_templates_.size() > config_.max_retained_templates)
            pop_retained_template();
        set_current_template(snapshot);
        current_expected_reward_ = publication.expected_reward;
        template_published_ms_ = now;
        work_deadline_ms_ = event_work_deadline;
        work_lease_template_ = event_work_template;
        metrics_.aggregate_template_bytes_high_water =
            std::max<std::uint64_t>(metrics_.aggregate_template_bytes_high_water,
                                    projected_bytes);
        metrics_.unique_templates_high_water =
            std::max<std::uint64_t>(metrics_.unique_templates_high_water,
                                    projected_unique);
        if (publication.reorg) {
            const auto count = registry_->mark_reorg(publication.fork_height);
            metrics_.jobs_invalidated += count;
        }
        std::size_t broadcasts = 0;
        if (block_controller_ && block_controller_->mining_paused()) {
            enforce_block_mining_pause();
            for (const auto& owned : connections_)
                drop_unsent_job_pushes(*owned);
            log(LogLevel::info, "template_broadcast_skipped_mining_paused",
                "\"height\":" + std::to_string(snapshot->height()));
        } else {
            for (const auto& owned : connections_) {
                Connection& connection = *owned;
                if (!connection.session || !connection.work_subscribed ||
                    connection.hard_close ||
                    connection.state == ConnectionState::closing ||
                    connection.state == ConnectionState::closed)
                    continue;
                bool issued_new = false;
                (void)issue_job_for(connection, now, true, issued_new);
                if (issued_new) ++broadcasts;
            }
        }
        if (broadcasts > 0) {
            const auto elapsed_ns = monotonic_ns() >= began_ns
                                        ? monotonic_ns() - began_ns
                                        : 0;
            ++metrics_.mock_template_latency_samples;
            metrics_.mock_template_latency_total_ns += elapsed_ns;
            metrics_.mock_template_latency_last_ns = elapsed_ns;
            metrics_.mock_template_latency_max_ns =
                std::max(metrics_.mock_template_latency_max_ns, elapsed_ns);
        }
        log(LogLevel::info, "template_published",
            "\"height\":" + std::to_string(snapshot->height()) +
                ",\"job_broadcasts\":" + std::to_string(broadcasts) +
                ",\"transition\":" + json_quote(describe(transition)));
        refresh_template_memory_metrics();
        if (hooks_.after_template_dispatch) hooks_.after_template_dispatch();
        if (hooks_.crash_boundary_hook) hooks_.crash_boundary_hook();
    }

    void invalidate_template(bool expired_event, std::string_view reason = {}) {
        clear_current_template();
        template_published_ms_ = 0;
        clear_work_lease();
        const auto retired = registry_->expire_all_active_jobs();
        metrics_.jobs_invalidated += retired;
        if (expired_event) {
            ++metrics_.template_expired;
            metrics_.jobs_expired += retired;
        } else {
            ++metrics_.template_unavailable;
        }
        for (const auto& owned : connections_) {
            expire_all_jobs_for_template(*owned);
        }
        if (sink_) {
            sink_->reclassify_after_authority_change(
                authoritative_tip_known_,
                authoritative_tip_known_ ? &authoritative_tip_.top_hash : nullptr,
                authoritative_tip_known_ ? authoritative_tip_.height : 0);
        }
        std::string fields = "\"jobs_retired\":" + std::to_string(retired);
        if (!reason.empty()) fields += ",\"reason\":" + json_quote(reason);
        log(LogLevel::info, expired_event ? "template_expired" : "template_unavailable",
            fields);
        refresh_template_memory_metrics();
    }

    void drain_template_events() {
        TemplateSourceEvent event;
        template_backlog_ = false;
        for (std::size_t i = 0; i < config_.max_template_events_per_iteration; ++i) {
            if (!source_ || !source_->poll(event)) break;
            if (i + 1 == config_.max_template_events_per_iteration) template_backlog_ = true;
            const auto event_now = clock_now_ms();
            if (event.has_authority) {
                apply_event_authority(event, event_now);
                if (event.kind == TemplateSourceEventKind::publish) {
                    publish_template(event.publication, event_now, false,
                                     event.transition, event.work_deadline_ms,
                                     event.work_template);
                } else if (event.kind == TemplateSourceEventKind::refresh) {
                    publish_template(event.publication, event_now, true,
                                     event.transition, event.work_deadline_ms,
                                     event.work_template);
                } else if (event.kind == TemplateSourceEventKind::rejected) {
                    ++metrics_.template_rejections;
                    log(LogLevel::warn, "template_rejected",
                        "\"error\":" + json_quote(event.reason));
                } else if (event.kind == TemplateSourceEventKind::unavailable) {
                    log(LogLevel::info, "template_unavailable",
                        "\"reason\":" + json_quote(event.reason));
                }
                continue;
            }
            if (event.kind == TemplateSourceEventKind::publish) {
                if (event.tip) apply_tip_observation(*event.tip, event.transition, event_now);
                publish_template(event.publication, event_now, false, event.transition,
                                 std::nullopt, std::nullopt);
            } else if (event.kind == TemplateSourceEventKind::refresh) {
                if (event.tip) apply_tip_observation(*event.tip, event.transition, event_now);
                publish_template(event.publication, event_now, true, event.transition,
                                 std::nullopt, std::nullopt);
            } else if (event.kind == TemplateSourceEventKind::tip_changed) {
                if (event.tip) {
                    apply_tip_observation(*event.tip, event.transition, event_now);
                } else {
                    withdraw_authoritative_tip(event.transition, event.reason, event_now);
                }
            } else if (event.kind == TemplateSourceEventKind::rejected) {
                ++metrics_.template_rejections;
                log(LogLevel::warn, "template_rejected",
                    "\"error\":" + json_quote(event.reason));
            } else if (event.kind == TemplateSourceEventKind::unavailable) {
                if (event.tip) {
                    apply_tip_observation(*event.tip, event.transition, event_now);
                } else {
                    const bool was_known = authoritative_tip_known_;
                    if (was_known) ++authority_generation_;
                    authoritative_tip_known_ = false;
                    tip_authority_deadline_ms_.reset();
                    sync_submission_authority_now(event_now, was_known);
                }
                invalidate_template(false, event.reason);
            } else {
                invalidate_template(true, event.reason);
            }
        }
    }

    enum class VerificationAdmission { allowed, deferred, limited };

    bool read_backpressured(const Connection& connection, std::uint64_t now) const {
        return connection.read_backpressure_until_ms &&
               now < *connection.read_backpressure_until_ms;
    }

    // MP-007B P2-A: a peer FIN or abrupt reset must not be ignored (nor
    // level-triggered into a poll spin) while reads are paused. Peek without
    // consuming: if unread bytes precede FIN, record the FIN, drop the
    // half-close poll interest, and drain them in order after the backpressure
    // window rolls; if none precede it, mark EOF and let close_after_drain
    // finish once queued responses/outbound are empty.
    void handle_backpressured_peer_finish(Connection& connection) {
        if (connection.read_eof || connection.peer_fin_seen) return;
        connection.peer_fin_seen = true;
        char byte = 0;
        const auto received = socket_receive(connection.socket, &byte, 1, MSG_PEEK);
        if (received > 0) return;
        if (received == 0) {
            (void)connection.decoder.finish();
            connection.read_eof = true;
            connection.close_after_drain = true;
            return;
        }
        const int error = last_socket_error();
        if (interrupted(error)) return;
        if (would_block(error)) return;
        ++metrics_.transport_errors;
        connection.hard_close = true;
    }

    void handle_backpressured_terminal_event(Connection& connection, short revents) {
        if (connection.hard_close ||
            connection.state == ConnectionState::closing ||
            connection.state == ConnectionState::closed)
            return;
        // Read EOF only closes the peer's write side. A later transport error
        // must still release the connection even while its queued work waits.
        if ((revents & (kPollHangupEvent | kPollErrorEvent)) != 0) {
            const int pending_error = socket_pending_error(connection.socket);
            if ((revents & kPollErrorEvent) != 0 || pending_error != 0) {
                ++metrics_.transport_errors;
                connection.hard_close = true;
                return;
            }
            handle_backpressured_peer_finish(connection);
            return;
        }
        if (kPollReadCeaseEvent != 0 &&
            (revents & kPollReadCeaseEvent) != 0) {
            handle_backpressured_peer_finish(connection);
        }
    }

    // MP-007B P2-A: after a connection has used its bounded burst of limited
    // answers in this verification window, pause new socket reads and further
    // dispatch for it until every window currently limiting admission has
    // rolled. Already-read excess frames stay queued in request order and
    // resume then; job pushes and deadlines are unaffected.
    void note_limited_reply(Connection& connection, std::uint64_t now) {
        if (connection.limited_replies_in_window == 0 ||
            now < connection.limited_window_start_ms ||
            now - connection.limited_window_start_ms >= config_.verification_window_ms) {
            connection.limited_window_start_ms = now;
            connection.limited_replies_in_window = 0;
        }
        ++connection.limited_replies_in_window;
        if (connection.limited_replies_in_window <=
            config_.max_limited_replies_per_connection_per_window)
            return;
        const bool already_paused = read_backpressured(connection, now);
        std::uint64_t deadline = now;
        bool window_limit = false;
        if (connection.verification_window.count >=
            config_.max_verifications_per_connection_per_window) {
            deadline = std::max(
                deadline,
                connection.verification_window.start_ms + config_.verification_window_ms);
            window_limit = true;
        }
        if (global_verification_window_.count >=
            config_.max_verifications_global_per_window) {
            deadline = std::max(
                deadline,
                global_verification_window_.start_ms + config_.verification_window_ms);
            window_limit = true;
        }
        if (!window_limit) {
            // Defensive bound for a transient admission limit such as the
            // synchronous outstanding-receipt cap.
            deadline = now + config_.verification_window_ms;
        }
        if (deadline <= now) deadline = now + 1;
        connection.read_backpressure_until_ms = std::max(
            connection.read_backpressure_until_ms.value_or(0), deadline);
        if (!already_paused) ++metrics_.verification_backpressured;
    }

    // Rolls the global and per-connection verification windows forward to
    // `now` and classifies a submit without consuming any budget. Rate
    // limits take precedence over the per-iteration budget: an exhausted
    // window answers `limited` immediately rather than deferring.
    VerificationAdmission classify_verification(Connection& connection, std::uint64_t now) {
        const auto reset_window = [this, now](VerificationWindow& window) {
            if (window.count == 0 || now < window.start_ms ||
                now - window.start_ms >= config_.verification_window_ms) {
                window.start_ms = now;
                window.count = 0;
            }
        };
        reset_window(global_verification_window_);
        reset_window(connection.verification_window);
        if (global_verification_window_.count >=
                config_.max_verifications_global_per_window ||
            connection.verification_window.count >=
                config_.max_verifications_per_connection_per_window ||
            outstanding_receipts_ >= config_.max_outstanding_receipts)
            return VerificationAdmission::limited;
        if (iteration_verifications_ >= config_.max_verifications_per_iteration)
            return VerificationAdmission::deferred;
        return VerificationAdmission::allowed;
    }

    VerificationAdmission admit_verification(Connection& connection, std::uint64_t now) {
        const auto admission = classify_verification(connection, now);
        if (admission != VerificationAdmission::allowed) return admission;
        ++connection.verification_window.count;
        ++global_verification_window_.count;
        ++iteration_verifications_;
        ++metrics_.verification_work;
        last_grant_connection_id_ = connection.id;
        return VerificationAdmission::allowed;
    }

    FreshChainState current_fresh_chain_state(std::uint64_t now) const {
        FreshChainState chain;
        chain.tip_known = authoritative_tip_known_;
        const bool deadline_ok =
            !tip_authority_deadline_ms_ || now < *tip_authority_deadline_ms_;
        chain.tip_authorized =
            authoritative_tip_known_ && deadline_ok &&
            (!has_bridge_authority_ || tip_authority_deadline_ms_.has_value());
        chain.synchronized = chain.tip_authorized;
        chain.tip_height = authoritative_tip_.height;
        chain.top_hash = authoritative_tip_.top_hash;
        chain.next_difficulty = authoritative_tip_.next_difficulty;
        chain.observed_ms = now;
        chain.has_tip_deadline = tip_authority_deadline_ms_.has_value();
        chain.tip_deadline_ms = tip_authority_deadline_ms_.value_or(0);
        chain.authority_generation = authority_generation_;
        chain.daemon_generation = authoritative_tip_.generation;
        if (current_template_) {
            chain.current_template = TemplateLeaseIdentity{
                current_template_->template_id(),
                current_template_->content_digest()};
        }
        return chain;
    }

    void sync_submission_authority_now(std::uint64_t now_ms,
                                       bool material_change) {
        if (block_controller_) {
            const FreshChainState chain = current_fresh_chain_state(now_ms);
            const bool authoritative =
                fresh_chain_is_authoritative(chain, now_ms);
            block_controller_->apply_owner_authority(chain, now_ms,
                                                     authoritative);
        }
        if (material_change && hooks_.after_authority_update)
            hooks_.after_authority_update();
    }

    void enforce_block_mining_pause() {
        if (!block_controller_) return;
        const std::uint64_t now = clock_now_ms();
        const bool paused = block_controller_->mining_paused();
        if (!paused) {
            if (mining_pause_enforced_) {
                const std::uint64_t paused_ms =
                    now >= pause_started_ms_ ? now - pause_started_ms_ : 0;
                metrics_.mining_paused_total_ms += paused_ms;
                ++metrics_.mining_resume_events;
                mining_pause_enforced_ = false;
                mining_pause_logged_ = false;
                std::size_t broadcasts = 0;
                if (current_template_) {
                    for (const auto& owned : connections_) {
                        Connection& connection = *owned;
                        if (!connection.session || !connection.work_subscribed ||
                            connection.hard_close ||
                            connection.state == ConnectionState::closing ||
                            connection.state == ConnectionState::closed)
                            continue;
                        bool issued_new = false;
                        (void)issue_job_for(connection, now, true, issued_new);
                        if (issued_new) ++broadcasts;
                    }
                }
                metrics_.resume_job_broadcasts += broadcasts;
                log(LogLevel::info, "mining_resumed",
                    "\"previous_reason\":" + json_quote(pause_reason_latched_) +
                        ",\"paused_ms\":" + std::to_string(paused_ms) +
                        ",\"job_broadcasts\":" + std::to_string(broadcasts));
            } else {
                mining_pause_logged_ = false;
            }
            return;
        }
        if (mining_pause_enforced_) return;
        mining_pause_enforced_ = true;
        pause_started_ms_ = now;
        pause_reason_latched_ = block_controller_->pause_reason();
        if (pause_reason_latched_.empty()) {
            pause_reason_latched_ = block_controller_->persistence_failed()
                                        ? std::string("persistence_critical_failure")
                                        : std::string("mining_paused");
        }
        ++metrics_.mining_pause_events;
        if (registry_) {
            const auto retired = registry_->expire_all_active_jobs();
            metrics_.jobs_invalidated += retired;
            metrics_.jobs_expired += retired;
        }
        for (const auto& owned : connections_) {
            Connection& connection = *owned;
            drop_unsent_job_pushes(connection);
            connection.active_job_generation.reset();
            if (connection.state == ConnectionState::active)
                transition(connection, ConnectionState::authenticated);
        }
        if (!mining_pause_logged_) {
            mining_pause_logged_ = true;
            log(LogLevel::warn, "mining_paused_block_storage_saturation",
                block_controller_->persistence_failed()
                    ? std::string("\"reason\":\"persistence_critical_failure\"")
                    : "\"reason\":" + json_quote(block_controller_->pause_reason()));
        }
    }

    void check_persistence_health(std::uint64_t now) {
        if (!persistence_) return;
        if (persistence_->healthy()) return;
        const PersistenceMetrics pm = persistence_->metrics();
        const std::string reason = pm.mining_pause_reason.empty()
            ? std::string("persistence_critical_failure")
            : pm.mining_pause_reason;
        if (block_controller_ && !block_controller_->persistence_failed()) {
            block_controller_->on_persistence_failure(reason, now);
        }
        if (!persistence_failure_reported_) {
            persistence_failure_reported_ = true;
            log(LogLevel::error, "persistence_critical_failure_diagnostics",
                "\"healthy\":0,\"mining_paused\":1,\"reason\":" + json_quote(reason));
        }
        enforce_block_mining_pause();
    }

    void block_submission_tick(std::uint64_t now) {
        // The controller is ticked whether or not submission is enabled:
        // retention (archival of stale and resolved candidates), deferred
        // durable writes and the dynamic mining pause depend on it.
        if (!block_controller_) return;
        if (submission_transport_) {
            std::vector<SubmissionRpcResult> results;
            if (submission_transport_->drain_results(results)) {
                for (const auto& result : results)
                    block_controller_->on_result(result, now);
            }
        }
        const bool allow =
            !hooks_.allow_submission_scheduling || hooks_.allow_submission_scheduling();
        block_controller_->tick(now, current_fresh_chain_state(now), allow);
        enforce_block_mining_pause();
        if (hooks_.crash_boundary_hook) hooks_.crash_boundary_hook();
    }

    void admit_candidate(const VerificationReceipt& receipt,
                         const CandidateBlockResult& built) {
        const auto* job = receipt.job() ? receipt.job().get() : nullptr;
        if (job == nullptr) return;
        CandidateRecord record;
        record.height = receipt.height();
        record.previous_hash = job->previous_hash;
        record.nonce8 = receipt.nonce8();
        record.nonce = receipt.nonce();
        record.proof = receipt.proof_edges();
        record.cycle_digest = built.value.cycle_digest;
        record.pow_hash = built.value.pow_hash;
        record.block_hash = built.value.block_hash;
        record.serialized_block = built.value.serialized_block;
        record.hashing_blob = built.value.hashing_blob;
        record.job_generation = receipt.generation();
        record.session = receipt.session();
        record.source_job_active = built.source_job_active;
        record.requires_canonical_chain_check = built.requires_canonical_chain_check;
        record.original_template = receipt.template_ref();
        record.template_id = record.original_template
                                 ? record.original_template->template_id()
                                 : std::string{};
        record.independently_verified = receipt.network_candidate() &&
                                        receipt.proof().cycle_valid &&
                                        receipt.proof().network_valid;
        record.correctly_constructed = true;
        if (!authoritative_tip_known_) {
            record.parent_eligibility = ParentEligibility::unknown_parent;
            record.requires_canonical_chain_check = true;
            ++metrics_.candidate_parent_unknown;
        } else if (record.height == authoritative_tip_.height &&
                   record.previous_hash == authoritative_tip_.top_hash) {
            const bool current_template_match =
                record.source_job_active && current_template_ &&
                receipt.template_ref() &&
                current_template_->same_content(*receipt.template_ref());
            if (current_template_match) {
                record.parent_eligibility = ParentEligibility::current_parent_eligible;
                ++metrics_.candidate_parent_current_eligible;
                record.requires_canonical_chain_check =
                    built.requires_canonical_chain_check;
            } else {
                record.parent_eligibility = ParentEligibility::same_parent_superseded;
                record.requires_canonical_chain_check = true;
                ++metrics_.candidate_parent_same_parent_superseded;
            }
        } else {
            record.parent_eligibility = ParentEligibility::incompatible_parent;
            record.requires_canonical_chain_check = true;
            ++metrics_.candidate_parent_incompatible;
        }
        if (block_controller_) {
            const auto now_ms = clock_now_ms();
            const auto ledger_result = block_controller_->admit_candidate(
                receipt, built, current_fresh_chain_state(now_ms), now_ms,
                expected_mock_block_hash_);
            if (ledger_result.status == CandidateLedgerStatus::admitted) {
                effort_tracker_.complete_pool_round();
                if (hooks_.after_candidate_admitted) hooks_.after_candidate_admitted();
            } else if (ledger_result.status == CandidateLedgerStatus::identity_conflict ||
                       ledger_result.status == CandidateLedgerStatus::invalid_receipt) {
                log(LogLevel::warn, "candidate_authoritative_rejected",
                    "\"status\":" +
                        std::string("\"") + std::string(describe(ledger_result.status)) +
                        "\",\"error\":" + json_quote(ledger_result.error));
            }
            enforce_block_mining_pause();
        }
        const auto result = sink_->admit(record);
        if (result.status == CandidateAdmissionStatus::admitted) {
            ++metrics_.mock_sink_admissions;
            candidate_record_bytes_ += record.serialized_block.size() +
                                       record.hashing_blob.size();
            metrics_.candidate_record_bytes = candidate_record_bytes_;
            metrics_.candidate_record_bytes_high_water =
                std::max(metrics_.candidate_record_bytes_high_water,
                         candidate_record_bytes_);
            log(LogLevel::info, "candidate_mock_admitted",
                "\"height\":" + std::to_string(record.height) +
                    ",\"parent_eligibility\":" +
                    json_quote(describe(record.parent_eligibility)) +
                    ",\"requires_canonical_chain_check\":" +
                    (record.requires_canonical_chain_check ? "true" : "false"));
        } else if (result.status == CandidateAdmissionStatus::duplicate) {
            ++metrics_.mock_sink_duplicates;
        } else {
            ++metrics_.mock_sink_capacity_rejections;
            log(LogLevel::warn, "candidate_sink_capacity",
                "\"height\":" + std::to_string(record.height));
        }
    }

    void construct_candidate_if_any(const VerificationReceipt& receipt,
                                    bool requires_canonical_hint) {
        (void)requires_canonical_hint;
        enforce_bridge_authority_deadlines(clock_now_ms());
        if (!receipt.network_candidate() || !receipt.block_construction_available())
            return;
        ++metrics_.candidate_discoveries;
        auto built = construct_block_from_receipt(*registry_, receipt);
        if (!built) {
            log(LogLevel::warn, "candidate_construction_failed",
                "\"error\":" + json_quote(describe(built.error)));
            return;
        }
        ++metrics_.candidate_verified;
        ++metrics_.candidate_constructed;
        admit_candidate(receipt, built);
    }

    void handle_login(Connection& connection, const WireRequest& request,
                      const LoginParams& login, std::uint64_t now) {
        if (connection.session) {
            ++metrics_.login_rejected;
            (void)enqueue_frame_to(connection,
                encode_login_error(request.id, kAlreadyAuthenticatedError,
                                   "already authenticated"));
            return;
        }
        auto opened = registry_->open_session(login.login);
        if (opened.status != SessionOpenStatus::opened) {
            ++metrics_.login_rejected;
            const int code = opened.status == SessionOpenStatus::invalid_login
                                 ? kInvalidRequestError
                                 : kServerCapacityError;
            const char* message = opened.status == SessionOpenStatus::invalid_login
                                      ? "invalid login"
                                      : "session limit or identity capacity exhausted";
            (void)enqueue_frame_to(connection,
                encode_login_error(request.id, code, message));
            return;
        }
        connection.session = opened.session;
        connection.login = login.login;
        connection.fixed_difficulty = login.difficulty;
        connection.session_started_ms = now;
        SessionTelemetryState state;
        state.login = login.login;
        state.fixed_difficulty = format_uint128_decimal(login.difficulty);
        state.started_ms = now;
        session_telemetry_[opened.session.value] = std::move(state);
        transition(connection, ConnectionState::authenticated);
        ++metrics_.login_ok;
        ++metrics_.authenticated_sessions;
        (void)enqueue_frame_to(connection, encode_login_ok(request.id));
    }

    void handle_getjobtemplate(Connection& connection, const WireRequest& request,
                               std::uint64_t now) {
        if (!connection.session) {
            (void)enqueue_frame_to(connection,
                encode_job_error(request.id, kNotAuthenticatedError,
                                 "not authenticated"));
            return;
        }
        // Subscription intent is persistent across template/job outages and
        // reversible mining pauses; it is established even when no job is
        // currently available so resumption can push fresh work.
        connection.work_subscribed = true;
        if (block_controller_ && block_controller_->mining_paused()) {
            enforce_block_mining_pause();
            (void)enqueue_frame_to(connection,
                encode_job_error(request.id, kServerCapacityError,
                                 "mining paused: candidate storage saturated"));
            return;
        }
        now = clock_now_ms();
        apply_work_deadlines(now);
        if (!current_template_) {
            (void)enqueue_frame_to(connection,
                encode_job_error(request.id, kNoJobError, "no job available"));
            return;
        }
        const auto active = registry_->active_job(*connection.session);
        if (active && active->state == JobState::active &&
            active->template_ref.get() == current_template_.get() &&
            active->share_difficulty ==
                clamp_advertised_share_difficulty(connection.fixed_difficulty,
                                                  current_template_->network_difficulty())) {
            drop_unsent_job_pushes(connection);
            (void)enqueue_frame_to(connection, encode_job_response(request.id, *active));
            // Repeated polling reuses the same job and must not extend its
            // original monotonic issuance TTL.
            if (!connection.active_job_generation ||
                *connection.active_job_generation != active->generation) {
                connection.active_job_generation = active->generation;
                connection.active_job_issued_ms = now;
            }
            transition(connection, ConnectionState::active);
            return;
        }
        bool issued_new = false;
        const auto job = issue_job_for(connection, now, false, issued_new);
        if (!job) {
            (void)enqueue_frame_to(connection,
                encode_job_error(request.id, kServerCapacityError,
                                 "unable to issue job"));
            return;
        }
        drop_unsent_job_pushes(connection);
        (void)enqueue_frame_to(connection, encode_job_response(request.id, *job));
    }

    void respond_submit(Connection& connection, const WireId& id, SubmitOutcome outcome,
                        int code = 0, std::string_view message = {}) {
        (void)enqueue_frame_to(connection,
            encode_submit_response(id, outcome, code, message));
    }

    void reissue_after_retirement(Connection& connection, std::uint64_t now) {
        if (!connection.session || !current_template_) return;
        bool issued_new = false;
        (void)issue_job_for(connection, now, true, issued_new);
    }

    bool handle_submit(Connection& connection, const WireRequest& request,
                       const SubmitParams& submit, std::uint64_t now) {
        if (!connection.session) {
            ++metrics_.rejected_shares;
            respond_submit(connection, request.id, SubmitOutcome::rejected,
                           kNotAuthenticatedError, "not authenticated");
            return true;
        }
        now = clock_now_ms();
        apply_work_deadlines(now);
        const auto admission = admit_verification(connection, now);
        if (admission == VerificationAdmission::deferred) {
            ++metrics_.verification_deferred;
            return false;
        }
        if (admission == VerificationAdmission::limited) {
            ++metrics_.verification_limited;
            note_limited_reply(connection, now);
            respond_submit(connection, request.id, SubmitOutcome::rejected,
                           kVerificationLimitedError, "verification limited");
            return true;
        }
        SubmissionRequest resolution;
        resolution.session = *connection.session;
        resolution.wire_id = submit.job_id;
        resolution.height = submit.height;
        resolution.nonce = submit.nonce;
        resolution.proof = submit.proof;

        ++outstanding_receipts_;
        struct ReceiptGuard {
            std::size_t& count;
            ~ReceiptGuard() { --count; }
        } guard{outstanding_receipts_};

        now = clock_now_ms();
        apply_work_deadlines(now);
        const auto receipt = begin_and_evaluate_submission(*registry_, resolution);
        const auto disposition = receipt.disposition();
        const bool is_stale =
            disposition == SubmissionDisposition::stale_superseded_same_height ||
            disposition == SubmissionDisposition::stale_height_advanced ||
            disposition == SubmissionDisposition::stale_reorg ||
            disposition == SubmissionDisposition::stale_expired ||
            disposition == SubmissionDisposition::stale_replay_saturated ||
            disposition == SubmissionDisposition::stale_session_closed;
        const bool is_mismatch_or_unknown =
            disposition == SubmissionDisposition::job_id_mismatch ||
            disposition == SubmissionDisposition::height_mismatch ||
            disposition == SubmissionDisposition::unknown_job ||
            disposition == SubmissionDisposition::unknown_session;

        auto session_state = [this, &connection]() -> SessionTelemetryState* {
            if (!connection.session) return nullptr;
            const auto it = session_telemetry_.find(connection.session->value);
            return it == session_telemetry_.end() ? nullptr : &it->second;
        };
        auto bump_stale_reason =
            [&](std::uint64_t StaleReasonTelemetry::*member) {
                ++(metrics_.stale_reasons.*member);
                if (auto* state = session_state())
                    ++(state->stale_reasons.*member);
            };
        if (disposition == SubmissionDisposition::duplicate) {
            ++metrics_.duplicate_submissions;
            if (auto* state = session_state()) ++state->duplicate;
            respond_submit(connection, request.id, SubmitOutcome::rejected,
                           kDuplicateError, "duplicate");
            return true;
        }
        if (is_mismatch_or_unknown) {
            ++metrics_.mismatched_submissions;
            if (auto* state = session_state()) ++state->mismatched;
            bump_stale_reason(&StaleReasonTelemetry::mismatched);
            respond_submit(connection, request.id, SubmitOutcome::stale);
            return true;
        }
        if (is_stale) {
            ++metrics_.stale_shares;
            if (auto* state = session_state()) ++state->stale;
            switch (disposition) {
            case SubmissionDisposition::stale_superseded_same_height:
                bump_stale_reason(
                    &StaleReasonTelemetry::superseded_same_height);
                break;
            case SubmissionDisposition::stale_height_advanced:
                bump_stale_reason(&StaleReasonTelemetry::height_advanced);
                break;
            case SubmissionDisposition::stale_reorg:
                bump_stale_reason(&StaleReasonTelemetry::reorg);
                break;
            case SubmissionDisposition::stale_expired:
                bump_stale_reason(&StaleReasonTelemetry::expired);
                break;
            case SubmissionDisposition::stale_replay_saturated:
                bump_stale_reason(&StaleReasonTelemetry::replay_saturated);
                break;
            case SubmissionDisposition::stale_session_closed:
                bump_stale_reason(&StaleReasonTelemetry::session_closed);
                break;
            default:
                bump_stale_reason(&StaleReasonTelemetry::mismatched);
                break;
            }
            construct_candidate_if_any(receipt, true);
            respond_submit(connection, request.id, SubmitOutcome::stale);
            if (disposition == SubmissionDisposition::stale_replay_saturated)
                reissue_after_retirement(connection, now);
            return true;
        }
        if (disposition != SubmissionDisposition::reserved &&
            disposition !=
                SubmissionDisposition::reserved_timestamp_predecessor) {
            ++metrics_.mismatched_submissions;
            if (auto* state = session_state()) ++state->mismatched;
            bump_stale_reason(&StaleReasonTelemetry::mismatched);
            respond_submit(connection, request.id, SubmitOutcome::stale);
            return true;
        }
        if (block_controller_ && block_controller_->mining_paused()) {
            ++metrics_.stale_shares;
            if (auto* state = session_state()) ++state->stale;
            bump_stale_reason(&StaleReasonTelemetry::mining_paused);
            construct_candidate_if_any(receipt, true);
            respond_submit(connection, request.id, SubmitOutcome::stale);
            return true;
        }

        // Authoritative deadline check immediately before settlement: a job
        // whose monotonic deadline passed must not receive ordinary credit.
        now = clock_now_ms();
        apply_work_deadlines(now);
        const auto settled = settle_verification_receipt(*registry_, receipt);
        if (settled == SettleStatus::recorded) {
            if (receipt.share_credit_eligible()) {
                ++metrics_.accepted_shares;
                const double work = uint128_to_display_double(receipt.share_difficulty());
                accepted_work_total_ += work;
                effort_tracker_.record_accepted_share(
                    work, uint128_to_display_double(receipt.network_difficulty()));
                if (auto* state = session_state()) {
                    ++state->accepted;
                    state->accepted_work += work;
                }
                if (disposition ==
                    SubmissionDisposition::reserved_timestamp_predecessor) {
                    ++metrics_.timestamp_predecessor_credits;
                    log(LogLevel::info, "timestamp_predecessor_share_credited",
                        "\"job_generation\":" +
                            std::to_string(receipt.generation()) +
                            ",\"height\":" + std::to_string(receipt.height()));
                }
                respond_submit(connection, request.id, SubmitOutcome::accepted);
            } else {
                ++metrics_.rejected_shares;
                if (auto* state = session_state()) ++state->rejected;
                if (receipt.proof().outcome == VerificationOutcome::below_share_target) {
                    respond_submit(connection, request.id, SubmitOutcome::rejected,
                                   kLowDifficultyError, "low diff");
                } else {
                    respond_submit(connection, request.id, SubmitOutcome::rejected,
                                   kWrongHashError, "wrong hash");
                }
            }
        } else {
            ++metrics_.stale_shares;
            if (auto* state = session_state()) ++state->stale;
            bump_stale_reason(&StaleReasonTelemetry::settlement_failed);
            respond_submit(connection, request.id, SubmitOutcome::stale);
        }
        if (receipt.network_candidate()) construct_candidate_if_any(receipt, false);
        return true;
    }

    // Parses one frame. A parse failure is answered here (protocol error
    // accounting unchanged) and yields nullopt; the frame is then consumed.
    std::optional<WireRequest> parse_frame(Connection& connection, std::string_view frame) {
        ++metrics_.request_parses;
        auto parsed = parse_request(frame);
        if (const auto* error = std::get_if<ParseError>(&parsed)) {
            ++metrics_.protocol_errors;
            ++connection.protocol_errors;
            const int code = error->code == ProtocolError::frame_too_large
                                 ? kInvalidRequestError
                                 : kParseError;
            const std::string_view message = error->code == ProtocolError::malformed_json
                                                 ? "parse error"
                                                 : describe(error->code);
            (void)enqueue_frame_to(connection, encode_generic_error(code, message));
            if (connection.protocol_errors > config_.protocol_error_limit)
                connection.hard_close = true;
            return std::nullopt;
        }
        return std::move(std::get<WireRequest>(parsed));
    }

    // Dispatches one parsed request. Returns false only when a submit was
    // deferred by the per-iteration verification budget; the caller keeps
    // the frame (and its parsed form) at the head of the connection queue.
    bool dispatch_request(Connection& connection, const WireRequest& request,
                          std::uint64_t now) {
        connection.last_activity_ms = now;
        if (request.method == Method::login) {
            handle_login(connection, request, std::get<LoginParams>(request.params), now);
            return true;
        }
        if (request.method == Method::getjobtemplate) {
            handle_getjobtemplate(connection, request, now);
            return true;
        }
        const std::uint64_t started_ns = monotonic_ns();
        const bool handled =
            handle_submit(connection, request, std::get<SubmitParams>(request.params), now);
        if (handled) record_share_latency(started_ns);
        return handled;
    }

    // MP-007B P1-B fast path for a head submit that was already parsed and
    // deferred. Re-checks admission with the same window roll-forward and
    // precedence as handle_submit (so a submit whose window became exhausted
    // is still answered `limited` on this pass, and an unauthenticated
    // connection still takes the full path). When the submit is still only
    // budget-deferred, it records the same activity/metric side effects as a
    // full deferral and returns true without re-parsing the frame or sweeping
    // work deadlines: no request is dispatched, and every dispatched request
    // still applies work deadlines immediately before it runs.
    bool still_deferred(Connection& connection, std::uint64_t now) {
        if (!connection.deferred_head || !connection.session) return false;
        if (classify_verification(connection, now) != VerificationAdmission::deferred)
            return false;
        connection.last_activity_ms = now;
        ++metrics_.verification_deferred;
        return true;
    }

    bool read_connection(Connection& connection, std::uint64_t now) {
        std::uint8_t buffer[65536];
        const std::size_t want = std::min(config_.max_read_chunk_bytes, sizeof(buffer));
        for (;;) {
            const auto received = socket_receive(connection.socket,
                                                 reinterpret_cast<char*>(buffer),
                                                 want, 0);
            if (received > 0) {
                connection.last_activity_ms = now;
                const auto received_size = static_cast<std::size_t>(received);
                std::vector<std::string> frames;
                const bool ok = connection.decoder.feed(
                    std::span<const std::uint8_t>(buffer, received_size), frames);
                if (!frames.empty()) {
                    if (connection.pending_frames.size() + frames.size() >
                        config_.max_pending_frames_per_connection) {
                        ++metrics_.queue_saturation;
                        connection.hard_close = true;
                        return false;
                    }
                    for (auto& frame : frames)
                        connection.pending_frames.push_back(std::move(frame));
                    metrics_.pending_frames_high_water =
                        std::max(metrics_.pending_frames_high_water,
                                 connection.pending_frames.size());
                }
                if (!ok) {
                    ++metrics_.protocol_errors;
                    connection.decoder_poisoned = true;
                    connection.close_after_drain = true;
                    return false;
                }
                if (received_size < want) return true;
                continue;
            }
            if (received == 0) {
                const auto status = connection.decoder.finish();
                (void)status;
                connection.read_eof = true;
                connection.close_after_drain = true;
                return true;
            }
            const int error = last_socket_error();
            if (interrupted(error)) continue;
            if (would_block(error)) return true;
            ++metrics_.transport_errors;
            connection.hard_close = true;
            return false;
        }
    }

    bool write_connection(Connection& connection, std::uint64_t now) {
        while (!connection.outbound.empty()) {
            OutFrame& frame = connection.outbound.front();
            const std::size_t remaining = frame.bytes.size() - frame.offset;
            if (remaining == 0) {
                connection.outbound.pop_front();
                continue;
            }
#if defined(MSG_NOSIGNAL)
            constexpr int flags = MSG_NOSIGNAL;
#else
            constexpr int flags = 0;
#endif
            if (frame.job_push && frame.offset == 0 && hooks_.job_push_send_begin)
                hooks_.job_push_send_begin(frame.job_generation, monotonic_ns());
            const auto sent = socket_send(connection.socket,
                                          frame.bytes.data() + frame.offset,
                                          remaining, flags);
            if (sent > 0) {
                const auto n = static_cast<std::size_t>(sent);
                frame.offset += n;
                if (connection.outbound_bytes >= n)
                    connection.outbound_bytes -= n;
                else
                    connection.outbound_bytes = 0;
                if (global_outbound_bytes_ >= n)
                    global_outbound_bytes_ -= n;
                else
                    global_outbound_bytes_ = 0;
                connection.last_activity_ms = now;
                if (frame.offset == frame.bytes.size()) {
                    const bool job_push = frame.job_push;
                    const std::uint64_t generation = frame.job_generation;
                    connection.outbound.pop_front();
                    if (job_push && hooks_.job_push_written)
                        hooks_.job_push_written(generation, monotonic_ns());
                }
                continue;
            }
            if (sent == 0) {
                ++metrics_.transport_errors;
                connection.hard_close = true;
                return false;
            }
            const int error = last_socket_error();
            if (interrupted(error)) continue;
            if (would_block(error)) return true;
            ++metrics_.transport_errors;
            connection.hard_close = true;
            return false;
        }
        return true;
    }

    // Index of the first connection whose id is greater than `id`, wrapping
    // to 0. connections_ is sorted by id (append-only in accept order; erase
    // preserves order), so arrivals join the rotation in id order and a
    // departed cursor connection hands its turn to its successor.
    std::size_t first_index_after_id(std::uint64_t id) const {
        const auto it = std::upper_bound(
            connections_.begin(), connections_.end(), id,
            [](std::uint64_t value, const std::unique_ptr<Connection>& connection) {
                return value < connection->id;
            });
        return it == connections_.end()
                   ? 0
                   : static_cast<std::size_t>(it - connections_.begin());
    }

    void process_pending_frames(std::size_t budget) {
        if (budget == 0 || connections_.empty()) return;
        bool has_pending = false;
        const auto pending_now = clock_now_ms();
        for (const auto& owned : connections_) {
            if (!owned->pending_frames.empty() &&
                !read_backpressured(*owned, pending_now)) {
                has_pending = true;
                break;
            }
        }
        if (!has_pending) return;
        if (hooks_.before_frame_dispatch) hooks_.before_frame_dispatch();
        std::size_t processed = 0;
        const std::size_t count = connections_.size();
        const std::size_t start = first_index_after_id(dispatch_cursor_id_);
        const std::uint64_t start_id = connections_[start]->id;
        std::uint64_t last_processed_id = start_id;
        const std::uint64_t grants_before = metrics_.verification_work;
        for (std::size_t offset = 0; offset < count && processed < budget; ++offset) {
            const std::size_t index = (start + offset) % count;
            Connection& connection = *connections_[index];
            if (connection.state == ConnectionState::closing ||
                connection.state == ConnectionState::closed || connection.hard_close ||
                read_backpressured(connection, clock_now_ms()))
                continue;
            std::size_t per_connection = 0;
            while (!connection.pending_frames.empty() && processed < budget &&
                   per_connection < config_.max_requests_per_connection_per_iteration) {
                // P1-B: a head submit already deferred this or an earlier pass
                // is re-admitted without re-parsing or a deadline sweep.
                if (connection.deferred_head && still_deferred(connection, clock_now_ms()))
                    break;
                auto frame = std::move(connection.pending_frames.front());
                connection.pending_frames.pop_front();
                std::optional<WireRequest> request = std::move(connection.deferred_head);
                connection.deferred_head.reset();
                const auto frame_now = clock_now_ms();
                apply_work_deadlines(frame_now);
                if (connection.state == ConnectionState::closing ||
                    connection.state == ConnectionState::closed || connection.hard_close) {
                    break;
                }
                if (!request) request = parse_frame(connection, frame);
                const bool handled = !request || dispatch_request(connection, *request, frame_now);
                if (!handled) {
                    connection.pending_frames.push_front(std::move(frame));
                    connection.deferred_head = std::move(request);
                    break;
                }
                ++processed;
                ++per_connection;
                if (connection.hard_close ||
                    read_backpressured(connection, clock_now_ms()))
                    break;
            }
            if (per_connection > 0) last_processed_id = connection.id;
        }
        // P1-C: when this pass granted verification, the next pass starts
        // right after the last connection that received a grant, so grants
        // rotate one connection at a time among contenders regardless of idle
        // or non-submitting connections in between. Otherwise the next pass
        // starts after the last connection that consumed budget, so a flood
        // cannot push later connections (including an honest getjobtemplate)
        // behind repeated passes over the same leading prefix.
        dispatch_cursor_id_ = metrics_.verification_work != grants_before
                                  ? last_grant_connection_id_
                                  : last_processed_id;
    }

    void cleanup_connections() {
        for (const auto& owned : connections_) {
            Connection& connection = *owned;
            if (connection.hard_close) {
                finalize_close(connection);
            } else if (connection.close_after_drain && connection.pending_frames.empty() &&
                       connection.outbound.empty()) {
                finalize_close(connection);
            }
        }
        connections_.erase(
            std::remove_if(connections_.begin(), connections_.end(),
                           [](const std::unique_ptr<Connection>& connection) {
                               return connection->state == ConnectionState::closed;
                           }),
            connections_.end());
    }

    int next_timeout_ms(std::uint64_t now, bool has_pending_work) const {
        if (has_pending_work) return 0;
        std::uint64_t wait = idle_wait_cap_ms_;
        auto consider = [&](std::uint64_t deadline) {
            if (deadline <= now) {
                wait = 0;
                return;
            }
            wait = std::min(wait, deadline - now);
        };
        for (const auto& owned : connections_) {
            const Connection& connection = *owned;
            if (!connection.session && (connection.state == ConnectionState::connected ||
                                        connection.state == ConnectionState::unauthenticated))
                consider(connection.accepted_ms + config_.auth_timeout_ms);
            if (connection.session)
                consider(connection.last_activity_ms + config_.idle_timeout_ms);
            if (connection.session && connection.active_job_generation &&
                config_.job_ttl_ms > 0)
                consider(connection.active_job_issued_ms + config_.job_ttl_ms);
            if (connection.read_backpressure_until_ms)
                consider(*connection.read_backpressure_until_ms);
        }
        if (current_template_ && config_.template_ttl_ms > 0)
            consider(template_published_ms_ + config_.template_ttl_ms);
        if (tip_authority_deadline_ms_) consider(*tip_authority_deadline_ms_);
        if (work_deadline_ms_) consider(*work_deadline_ms_);
        if (registry_) {
            if (const auto predecessor_deadline =
                    registry_->next_predecessor_deadline_ms())
                consider(*predecessor_deadline);
        }
        if (block_controller_) consider(block_controller_->next_wake_ms(now));
        if (!config_.telemetry_snapshot_path.empty())
            consider(next_telemetry_snapshot_ms_);
        // Source timers are reported as a delay in the source's own clock
        // domain (the bridge may use a different clock than the server).
        if (source_) {
            if (const auto delay = source_->next_wake_delay_ms())
                wait = std::min(wait, *delay);
        }
        return static_cast<int>(std::max<std::uint64_t>(1, wait));
    }

    void handle_timers(std::uint64_t now) {
        for (const auto& owned : connections_) {
            Connection& connection = *owned;
            if (connection.state == ConnectionState::closed ||
                connection.hard_close)
                continue;
            if (connection.read_backpressure_until_ms &&
                now >= *connection.read_backpressure_until_ms) {
                connection.read_backpressure_until_ms.reset();
                connection.limited_replies_in_window = 0;
                connection.limited_window_start_ms = now;
            }
            if (!connection.session &&
                (connection.state == ConnectionState::connected ||
                 connection.state == ConnectionState::unauthenticated) &&
                now >= connection.accepted_ms &&
                now - connection.accepted_ms >= config_.auth_timeout_ms) {
                ++metrics_.auth_timeouts;
                connection.hard_close = true;
                continue;
            }
            if (connection.session && now >= connection.last_activity_ms &&
                now - connection.last_activity_ms >= config_.idle_timeout_ms) {
                ++metrics_.idle_timeouts;
                connection.hard_close = true;
                continue;
            }
        }
        apply_work_deadlines(now);
    }

    void flush_for_shutdown() {
        const auto now = clock_now_ms();
        for (const auto& owned : connections_) {
            Connection& connection = *owned;
            if (connection.state == ConnectionState::closed) continue;
            transition(connection, ConnectionState::closing);
            if (connection.outbound.empty()) continue;
            // One bounded nonblocking flush attempt; never wait for slow peers.
            (void)write_connection(connection, now);
        }
        for (const auto& owned : connections_) {
            if (owned->state != ConnectionState::closed) finalize_close(*owned);
        }
        connections_.clear();
        if (listener_ != invalid_socket) {
            close_socket(listener_);
            listener_ = invalid_socket;
        }
        listening_ = false;
        cleaned_up_ = true;
    }

    std::string bridge_telemetry_json() const {
        return source_ ? source_->telemetry_json() : std::string{};
    }

    std::string persistence_diagnostics_json() const {
        if (!persistence_) return "{\"enabled\":false,\"healthy\":true}";
        const PersistenceMetrics m = persistence_->metrics();
        std::ostringstream out;
        out << "{\"enabled\":true"
            << ",\"healthy\":" << (m.healthy ? "true" : "false")
            << ",\"schema_version\":" << m.schema_version
            << ",\"persisted_candidates\":" << m.persisted_candidates
            << ",\"persisted_submission_intentions\":" << m.persisted_submission_intentions
            << ",\"commit_errors\":" << m.commit_errors
            << ",\"recovery_status\":" << m.recovery_status
            << ",\"current_nonce_epoch\":" << m.current_nonce_epoch
            << ",\"allocation_high_water_mark\":" << m.allocation_high_water_mark
            << ",\"command_queue_depth\":" << m.command_queue_depth
            << ",\"completion_queue_depth\":" << m.completion_queue_depth
            << ",\"database_size_bytes\":" << m.database_size_bytes
            << ",\"wal_size_bytes\":" << m.wal_size_bytes
            << ",\"mining_pause_reason\":" << json_quote(m.mining_pause_reason)
            << "}";
        return out.str();
    }

    void record_share_latency(std::uint64_t started_ns) {
        const std::uint64_t ended_ns = monotonic_ns();
        if (ended_ns < started_ns) return;
        const std::uint64_t elapsed_ns = ended_ns - started_ns;
        share_latency_last_ns_ = elapsed_ns;
        share_latency_ns_[share_latency_cursor_] = elapsed_ns;
        share_latency_cursor_ =
            (share_latency_cursor_ + 1) % kShareLatencySampleCapacity;
        if (share_latency_count_ < kShareLatencySampleCapacity)
            ++share_latency_count_;
    }

    ProcessTelemetry sample_process_telemetry() {
        ProcessTelemetry out;
        const ServerResourceSample sample = sample_server_resources();
        const std::uint64_t now_ns = monotonic_ns();
        if (sample.cpu_available) {
            out.cpu_user_ms = sample.user_ns / 1000000ULL;
            out.cpu_system_ms = sample.system_ns / 1000000ULL;
            if (resource_sample_valid_ && now_ns > resource_last_ns_ &&
                sample.user_ns >= resource_user_ns_ &&
                sample.system_ns >= resource_system_ns_) {
                const std::uint64_t delta_cpu_ns =
                    (sample.user_ns - resource_user_ns_) +
                    (sample.system_ns - resource_system_ns_);
                const std::uint64_t elapsed_ns = now_ns - resource_last_ns_;
                if (elapsed_ns > 0) {
                    out.cpu_percent =
                        100.0 * static_cast<double>(delta_cpu_ns) /
                        static_cast<double>(elapsed_ns);
                }
            }
            resource_last_ns_ = now_ns;
            resource_user_ns_ = sample.user_ns;
            resource_system_ns_ = sample.system_ns;
            resource_sample_valid_ = true;
        }
        if (sample.resident_available)
            out.resident_bytes = sample.resident_bytes;
        return out;
    }

    PoolTelemetrySnapshot telemetry_snapshot(std::uint64_t now, bool active) {
        PoolTelemetrySnapshot snapshot;
        snapshot.schema_version = kPoolTelemetrySchemaVersion;
        snapshot.source = "pool";
        snapshot.generated_unix_ms = wall_unix_ms();
        snapshot.snapshot_interval_ms = config_.telemetry_snapshot_interval_ms;
        snapshot.process_active = active;
        snapshot.status = active ? "running" : "stopped";
        snapshot.mode = config_.mainnet
                            ? "mainnet"
                            : (config_.live_isolated ? "live_isolated" : "mock");
        snapshot.mock = config_.mock_mode;
        snapshot.live_isolated = config_.live_isolated;
        snapshot.mainnet = config_.mainnet;
        snapshot.daemon_submission = config_.mock_submit_blocks
                                         ? "mock_fixture_only"
                                         : (config_.live_submit_blocks
                                                ? (config_.mainnet
                                                       ? "mainnet_opt_in"
                                                       : "live_isolated_opt_in")
                                                : "false");
        snapshot.bind_address = config_.bind_address;
        snapshot.port = bound_port_;
        snapshot.template_source =
            config_.mainnet
                ? "mainnet_bridge"
                : (config_.live_isolated
                       ? "live_isolated_bridge"
                       : (config_.mock_rpc_port != 0 ? "mock_rpc_bridge" : "fixture"));
        const std::uint64_t live_now = active ? now : clock_now_ms();
        append_graphrate_sample(live_now);
        snapshot.uptime_ms = live_now >= start_ms_ ? live_now - start_ms_ : 0;
        // Effective rate uses elapsed server time, so pauses and idle periods
        // remain in the denominator instead of inflating the estimate.
        snapshot.graphrate_elapsed_ms = snapshot.uptime_ms;
        snapshot.graphrate_units = "graphs_per_second";
        snapshot.graphrate_cycle_yield_denominator =
            swap_cuckaroo29s_expected_cycle_yield_denominator;
        snapshot.graphrate_source = "pool_settled_accepted_share_estimate";
        snapshot.graphrate_basis =
            "estimated effective: 32 * settled accepted share difficulty / elapsed time (includes pauses)";
        snapshot.credited_graphrate_average =
            cuckaroo29s_graphrate(accepted_work_total_, snapshot.uptime_ms);
        snapshot.estimated_graphrate_average =
            cuckaroo29s_graphrate(accepted_work_total_, snapshot.uptime_ms);
        snapshot.rolling_graphrate_average = rolling_graphrate_average();
        snapshot.process = sample_process_telemetry();
        snapshot.capacity.max_connections = config_.max_connections;
        snapshot.capacity.connections_active = metrics_.connections_active;
        snapshot.capacity.max_authenticated_sessions =
            config_.max_authenticated_sessions;
        snapshot.capacity.authenticated_sessions = metrics_.authenticated_sessions;
        auto& p = snapshot.pool;
        p.uptime_ms = snapshot.uptime_ms;
        p.connections_total = metrics_.connections_total;
        p.connections_active = metrics_.connections_active;
        p.authenticated_sessions = metrics_.authenticated_sessions;
        p.login_ok = metrics_.login_ok;
        p.login_rejected = metrics_.login_rejected;
        p.auth_timeouts = metrics_.auth_timeouts;
        p.idle_timeouts = metrics_.idle_timeouts;
        p.jobs_issued = metrics_.jobs_issued;
        p.job_broadcasts = metrics_.job_broadcasts;
        p.jobs_expired = metrics_.jobs_expired;
        p.jobs_invalidated = metrics_.jobs_invalidated;
        p.accepted_shares = metrics_.accepted_shares;
        p.rejected_shares = metrics_.rejected_shares;
        p.stale_shares = metrics_.stale_shares;
        p.timestamp_predecessor_credits = metrics_.timestamp_predecessor_credits;
        p.duplicate_submissions = metrics_.duplicate_submissions;
        p.mismatched_submissions = metrics_.mismatched_submissions;
        p.verification_limited = metrics_.verification_limited;
        p.verification_deferred = metrics_.verification_deferred;
        p.transport_errors = metrics_.transport_errors;
        p.protocol_errors = metrics_.protocol_errors;
        p.queue_saturation = metrics_.queue_saturation;
        p.template_admissions = metrics_.template_admissions;
        p.template_rejections = metrics_.template_rejections;
        p.template_publications = metrics_.template_publications;
        p.template_refreshes = metrics_.template_refreshes;
        p.template_reorganizations = metrics_.template_reorganizations;
        p.template_unavailable = metrics_.template_unavailable;
        p.template_expired = metrics_.template_expired;
        p.authoritative_tip_changes = metrics_.authoritative_tip_changes;
        p.accepted_work_total = accepted_work_total_;
        p.stale_reasons = metrics_.stale_reasons;
        p.mining_paused = block_controller_ && block_controller_->mining_paused();
        p.mining_pause_reason =
            p.mining_paused ? block_controller_->pause_reason() : std::string{};
        p.mining_pause_events = metrics_.mining_pause_events;
        p.mining_resume_events = metrics_.mining_resume_events;
        p.resume_job_broadcasts = metrics_.resume_job_broadcasts;
        const std::uint64_t current_pause_ms =
            p.mining_paused && live_now >= pause_started_ms_
                ? live_now - pause_started_ms_
                : 0;
        p.current_pause_ms = current_pause_ms;
        p.mining_paused_total_ms = metrics_.mining_paused_total_ms + current_pause_ms;
        p.share_latency_samples = share_latency_count_;
        if (share_latency_count_ > 0) {
            p.share_latency_last_ns = share_latency_last_ns_;
            std::uint64_t total_ns = 0;
            std::uint64_t max_ns = 0;
            std::vector<std::uint64_t> samples;
            samples.reserve(share_latency_count_);
            for (std::size_t i = 0; i < share_latency_count_; ++i) {
                const std::uint64_t value = share_latency_ns_[i];
                samples.push_back(value);
                total_ns += value;
                max_ns = std::max(max_ns, value);
            }
            std::sort(samples.begin(), samples.end());
            const std::size_t rank =
                std::max<std::size_t>(1, (share_latency_count_ * 95 + 99) / 100);
            p.share_latency_avg_ns = total_ns / share_latency_count_;
            p.share_latency_p95_ns = samples[rank - 1];
            p.share_latency_max_ns = max_ns;
        }

        std::map<std::uint64_t, std::uint64_t> last_activity_by_session;
        for (const auto& owned : connections_) {
            if (owned && owned->session)
                last_activity_by_session[owned->session->value] =
                    owned->last_activity_ms;
        }
        snapshot.workers.reserve(session_telemetry_.size());
        for (const auto& [session_id, state] : session_telemetry_) {
            WorkerTelemetry w;
            w.session_id = session_id;
            w.login = state.login;
            w.connected = true;
            w.fixed_difficulty = state.fixed_difficulty;
            w.connected_ms = live_now >= state.started_ms ? live_now - state.started_ms : 0;
            w.jobs_issued = state.jobs_issued;
            w.accepted_shares = state.accepted;
            w.rejected_shares = state.rejected;
            w.stale_shares = state.stale;
            w.duplicate_submissions = state.duplicate;
            w.mismatched_submissions = state.mismatched;
            w.accepted_work = state.accepted_work;
            w.stale_reasons = state.stale_reasons;
            w.credited_graphrate_average =
                cuckaroo29s_graphrate(state.accepted_work, w.connected_ms);
            w.estimated_graphrate_average =
                cuckaroo29s_graphrate(state.accepted_work, w.connected_ms);
            if (const auto activity = last_activity_by_session.find(session_id);
                activity != last_activity_by_session.end()) {
                w.last_activity_age_ms =
                    live_now >= activity->second ? live_now - activity->second : 0;
            }
            snapshot.workers.push_back(std::move(w));
        }

        const BlockLifecycleMetrics lifecycle =
            block_controller_ ? block_controller_->metrics() : BlockLifecycleMetrics{};
        auto& b = snapshot.blocks;
        b.mock = config_.mainnet ? false : lifecycle.mock;
        b.mainnet = config_.mainnet || lifecycle.mainnet;
        b.candidates_discovered = lifecycle.cumulative.candidates_discovered;
        b.candidates_admitted = lifecycle.cumulative.candidates_admitted;
        b.submission_attempts = lifecycle.cumulative.submission_attempts;
        b.daemon_accepted = lifecycle.cumulative.daemon_accepted;
        b.daemon_rejected = lifecycle.cumulative.daemon_rejected;
        b.unknown_outcomes = lifecycle.cumulative.unknown_outcomes;
        b.confirmed_blocks = lifecycle.cumulative.confirmed_blocks;
        b.matured_blocks = lifecycle.cumulative.matured_blocks;
        b.orphaned_blocks = lifecycle.cumulative.orphaned_blocks;
        b.duplicate_candidates = lifecycle.cumulative.duplicate_candidates;
        b.alternative_proofs = lifecycle.cumulative.alternative_proofs;
        b.eligibility_failures = lifecycle.cumulative.eligibility_failures;
        b.current_eligibility_failures =
            lifecycle.current.current_eligibility_failures;
        b.genuine_eligibility_failures =
            lifecycle.current.genuine_eligibility_failures;
        b.reconciliation_errors = lifecycle.cumulative.reconciliation_errors;
        b.unresolved_reconciliation_failures =
            lifecycle.current.unresolved_reconciliation_failures;
        b.genuine_reconciliation_failures =
            lifecycle.current.genuine_reconciliation_failures;
        b.unresolved_absence_reconciliation =
            lifecycle.current.unresolved_absence_reconciliation;
        b.pending_canonical_replacement =
            lifecycle.current.pending_canonical_replacement;
        if (current_template_ && current_expected_reward_)
            b.block_reward_atomic = *current_expected_reward_;
        b.current_effort_ratio = effort_tracker_.current_effort_ratio();
        b.average_effort_ratio = effort_tracker_.average_effort_ratio();
        b.completed_effort_rounds = effort_tracker_.completed_rounds();
        b.total_candidates = lifecycle.current.total_candidates;
        b.current_admitted = lifecycle.current.admitted;
        b.current_submission_pending = lifecycle.current.submission_pending;
        b.current_confirmed = lifecycle.current.confirmed;
        b.current_matured = lifecycle.current.matured;
        b.current_orphaned = lifecycle.current.orphaned;
        b.current_rejected = lifecycle.current.daemon_rejected;
        b.archived_total = lifecycle.current.archived_total;
        b.archived_confirmed = lifecycle.current.archived_confirmed;
        b.archived_matured = lifecycle.current.archived_matured;
        b.archived_orphaned = lifecycle.current.archived_orphaned;
        b.archived_rejected = lifecycle.current.archived_rejected;
        b.archived_not_sent = lifecycle.current.archived_not_sent;
        b.archived_abandoned_stale = lifecycle.current.archived_abandoned_stale;
        if (block_controller_) {
            std::vector<BlockTelemetryRecord> records;
            for (const auto& c : block_controller_->snapshots()) {
                BlockTelemetryRecord record;
                record.admission_sequence = c.admission_sequence;
                record.block_hash = hex_hash(c.block_hash);
                record.height = c.height;
                if (c.admitted_wall_ms != 0)
                    record.discovered_unix_ms = c.admitted_wall_ms;
                record.state = std::string(describe(c.state));
                record.confirmations = c.confirmations;
                record.chain_height = c.chain_height;
                record.canonical = c.canonical;
                record.matured = c.matured;
                record.submission_attempts = c.submission_attempts;
                record.template_id = c.template_id;
                record.eligibility_failed = c.eligibility_failed;
                record.last_eligibility_failure = c.last_eligibility_failure;
                record.archived = false;
                records.push_back(std::move(record));
            }
            for (const auto& c : block_controller_->archived_snapshots()) {
                BlockTelemetryRecord record;
                record.admission_sequence = c.admission_sequence;
                record.block_hash = hex_hash(c.block_hash);
                record.height = c.height;
                if (c.admitted_wall_ms != 0)
                    record.discovered_unix_ms = c.admitted_wall_ms;
                record.state = std::string(describe(c.state));
                record.confirmations = c.confirmations;
                record.chain_height = c.chain_height;
                record.canonical = c.canonical;
                record.matured = c.matured;
                record.submission_attempts = 0;
                record.eligibility_failed = false;
                record.archived = true;
                records.push_back(std::move(record));
            }
            std::sort(records.begin(), records.end(),
                      [](const BlockTelemetryRecord& a, const BlockTelemetryRecord& b) {
                          return a.admission_sequence > b.admission_sequence;
                      });
            if (records.size() > 32) records.resize(32);
            b.candidates = std::move(records);
        }

        const auto bridge_json = bridge_telemetry_json();
        if (!bridge_json.empty()) {
            std::string parse_error;
            (void)parse_daemon_telemetry_json(bridge_json, snapshot.daemon, parse_error);
        }
        if (!snapshot.daemon.present) {
            snapshot.daemon.present = false;
            snapshot.daemon.state = "fixture";
        }

        snapshot.persistence.enabled = persistence_ != nullptr;
        if (persistence_) {
            const PersistenceMetrics pm = persistence_->metrics();
            auto& s = snapshot.persistence;
            s.healthy = pm.healthy;
            s.schema_version = pm.schema_version;
            s.persisted_candidates = pm.persisted_candidates;
            s.persisted_templates = pm.persisted_templates;
            s.persisted_submission_intentions = pm.persisted_submission_intentions;
            s.persisted_attempts = pm.persisted_attempts;
            s.persisted_evidence = pm.persisted_evidence;
            s.archived_candidates = pm.archived_candidates;
            s.commit_errors = pm.commit_errors;
            s.commit_latency_p99_ns = pm.commit_latency_p99_ns;
            s.database_size_bytes = pm.database_size_bytes;
            s.wal_size_bytes = pm.wal_size_bytes;
            s.recovery_status = pm.recovery_status;
            s.current_nonce_epoch = pm.current_nonce_epoch;
            s.allocation_high_water_mark = pm.allocation_high_water_mark;
            s.command_queue_depth = pm.command_queue_depth;
            s.completion_queue_depth = pm.completion_queue_depth;
            s.storage_saturated_latch = pm.storage_saturated_latch;
            s.last_integrity_check_ok = pm.last_integrity_check_ok;
            s.mining_pause_reason = pm.mining_pause_reason;
        }

        if (current_template_) {
            snapshot.network.difficulty =
                format_uint128_decimal(current_template_->network_difficulty());
            snapshot.network.height = current_template_->height();
            snapshot.network.template_id = current_template_->template_id();
        }
        if (authoritative_tip_known_) {
            snapshot.network.top_block_hash = hex_hash(authoritative_tip_.top_hash);
            if (!authoritative_tip_.nettype.empty())
                snapshot.network.nettype = authoritative_tip_.nettype;
        }
        if (snapshot.network.nettype.empty() && snapshot.daemon.present) {
            snapshot.network.nettype = !snapshot.daemon.observed_nettype.empty()
                                           ? snapshot.daemon.observed_nettype
                                           : snapshot.daemon.expected_nettype;
        }
        if (snapshot.daemon.present) {
            if (snapshot.network.top_block_hash.empty())
                snapshot.network.top_block_hash = snapshot.daemon.top_block_hash;
            if (snapshot.network.template_id.empty())
                snapshot.network.template_id = snapshot.daemon.template_id;
            if (!snapshot.network.height && snapshot.daemon.observed_height)
                snapshot.network.height = snapshot.daemon.observed_height;
        }
        return snapshot;
    }

    void write_telemetry_snapshot_file(const std::string& text) {
        const std::string& path = config_.telemetry_snapshot_path;
        if (path.empty()) return;
        const std::string temp = path + ".tmp";
        std::FILE* file = std::fopen(temp.c_str(), "wb");
        bool ok = file != nullptr;
        if (ok) {
            ok = std::fwrite(text.data(), 1, text.size(), file) == text.size();
            ok = (std::fclose(file) == 0) && ok;
        }
        if (ok) {
#if defined(_WIN32)
            ok = MoveFileExA(temp.c_str(), path.c_str(),
                             MOVEFILE_REPLACE_EXISTING |
                                 MOVEFILE_WRITE_THROUGH) != 0;
#else
            (void)::chmod(temp.c_str(), S_IRUSR | S_IWUSR);
            ok = std::rename(temp.c_str(), path.c_str()) == 0;
#endif
        }
        if (!ok) {
            (void)std::remove(temp.c_str());
            if (!telemetry_snapshot_failure_logged_) {
                telemetry_snapshot_failure_logged_ = true;
                log(LogLevel::warn, "telemetry_snapshot_write_failed",
                    "\"path\":" + json_quote(path));
            }
        }
    }

    void maybe_write_telemetry_snapshot(std::uint64_t now, bool active = true) {
        if (config_.telemetry_snapshot_path.empty()) return;
        if (active && now < next_telemetry_snapshot_ms_) return;
        next_telemetry_snapshot_ms_ =
            now + config_.telemetry_snapshot_interval_ms;
        write_telemetry_snapshot_file(
            format_pool_telemetry_json(telemetry_snapshot(now, active)));
    }

    void run(const std::function<bool()>& external_stop) {
        if (!started_) return;
        while (true) {
            if (stop_requested_.load(std::memory_order_relaxed) ||
                (external_stop && external_stop()))
                break;
            iteration_verifications_ = 0;
            handle_timers(clock_now_ms());
            drain_template_events();
            // Test hooks or real work may advance monotonic time during
            // template dispatch; refresh deadlines before polling/writing.
            handle_timers(clock_now_ms());
            check_persistence_health(clock_now_ms());
            block_submission_tick(clock_now_ms());
            cleanup_connections();
            maybe_write_telemetry_snapshot(clock_now_ms());

            // Poll persistence completions
            if (persistence_) persistence_->poll_completions();
            check_persistence_health(clock_now_ms());

            // Review fix: a cap-limited template drain may leave events queued
            // with no outstanding wake token; do not sleep on them.
            bool pending_work = template_backlog_;
            const auto pending_check_now = clock_now_ms();
            for (const auto& owned : connections_)
                if (!owned->pending_frames.empty() &&
                    !read_backpressured(*owned, pending_check_now))
                    pending_work = true;

            std::vector<PollFd> poll_fds;
            poll_fds.reserve(1 + connections_.size());
            PollFd listener_poll{};
            listener_poll.fd = listener_;
#if defined(_WIN32)
            listener_poll.events = POLLRDNORM;
#else
            listener_poll.events = POLLIN;
#endif
            poll_fds.push_back(listener_poll);
            const auto poll_build_now = clock_now_ms();
            for (const auto& owned : connections_) {
                Connection& connection = *owned;
                PollFd entry{};
                entry.fd = connection.socket;
                short events = 0;
                const bool read_paused = read_backpressured(connection, poll_build_now);
#if defined(_WIN32)
                constexpr short read_event = POLLRDNORM;
                constexpr short write_event = POLLWRNORM;
#else
                constexpr short read_event = POLLIN;
                constexpr short write_event = POLLOUT;
#endif
                if (!read_paused && !connection.read_eof &&
                    !connection.decoder_poisoned &&
                    connection.pending_frames.empty() &&
                    connection.pending_frames.size() < config_.max_pending_frames_per_connection)
                    events = static_cast<short>(events | read_event);
                if (read_paused && !connection.read_eof &&
                    !connection.decoder_poisoned && !connection.peer_fin_seen &&
                    kPollReadCeaseEvent != 0)
                    events = static_cast<short>(events | kPollReadCeaseEvent);
                if (!connection.outbound.empty())
                    events = static_cast<short>(events | write_event);
                if (events == 0 && !read_paused) events = read_event;
                entry.events = events;
                poll_fds.push_back(entry);
            }
            // P1-A: the wake handle is the last entry, after every
            // connection, so connection indices are unchanged.
            const std::size_t wake_index = poll_fds.size();
            if (wake_) {
                PollFd wake_poll{};
                wake_poll.fd = wake_->poll_handle();
#if defined(_WIN32)
                wake_poll.events = POLLRDNORM;
#else
                wake_poll.events = POLLIN;
#endif
                poll_fds.push_back(wake_poll);
            }

            const int timeout = next_timeout_ms(clock_now_ms(), pending_work);
            const std::size_t polled_connections = connections_.size();
            const int ready = poll_sockets(poll_fds.data(), poll_fds.size(), timeout);
            const auto poll_now = clock_now_ms();
            ++metrics_.owner_poll_wakeups;
            if (ready == 0) ++metrics_.owner_timeout_wakeups;
            if (ready > 0 && wake_ &&
                (poll_fds[wake_index].revents & (POLLRDNORM | POLLIN)) != 0) {
                // Consume the token before any queue is drained below; work
                // published after this point re-arms the handle.
                wake_->drain();
                ++metrics_.owner_signal_wakeups;
            }
            // Deadline authority is refreshed immediately after poll wakeup;
            // requests that arrived near expiry cannot bypass it.
            handle_timers(poll_now);
            if (ready > 0) {
#if defined(_WIN32)
                const bool listener_ready =
                    (poll_fds[0].revents &
                     (POLLRDNORM | POLLIN | kPollHangupEvent |
                      kPollErrorEvent)) != 0;
#else
                const bool listener_ready =
                    (poll_fds[0].revents & (POLLIN | POLLHUP | POLLERR)) != 0;
#endif
                if (listener_ready) accept_connections(poll_now);
                const std::size_t handled = std::min(polled_connections,
                                                       connections_.size());
                for (std::size_t i = 1; i < poll_fds.size() && i - 1 < handled; ++i) {
                    Connection& connection = *connections_[i - 1];
                    if (connection.state == ConnectionState::closing ||
                        connection.state == ConnectionState::closed ||
                        connection.hard_close)
                        continue;
                    const short revents = poll_fds[i].revents;
                    if (revents == 0) continue;
                    bool readable = false;
#if defined(_WIN32)
                    readable =
                        (revents & (POLLRDNORM | POLLIN | kPollHangupEvent |
                                    kPollErrorEvent)) != 0;
#else
                    readable = (revents & (POLLIN | POLLHUP | POLLERR)) != 0;
#endif
                    if (read_backpressured(connection, poll_now)) {
                        handle_backpressured_terminal_event(connection, revents);
                    } else if (readable && !connection.hard_close &&
                               !connection.read_eof &&
                               !connection.decoder_poisoned) {
                        (void)read_connection(connection, poll_now);
                    }
                }
            } else if (ready < 0) {
                const int error = last_socket_error();
                if (!interrupted(error)) {
                    ++metrics_.transport_errors;
                    if (!external_stop && !stop_requested_.load(std::memory_order_relaxed)) {
                        // A listener failure terminates the bounded server loop.
                        break;
                    }
                }
            }

            // Bridge events/results that arrived during poll or socket reads
            // are applied on the owner loop before any miner request dispatch.
            handle_timers(clock_now_ms());
            drain_template_events();
            handle_timers(clock_now_ms());
            block_submission_tick(clock_now_ms());
            process_pending_frames(config_.max_requests_per_iteration);
            block_submission_tick(clock_now_ms());
            // Refresh deadlines once more before the owner-loop write phase so
            // expired unsent job pushes are removed rather than transmitted.
            const auto write_now = clock_now_ms();
            handle_timers(write_now);
            for (const auto& owned : connections_) {
                Connection& connection = *owned;
                if (!connection.outbound.empty() && !connection.hard_close &&
                    connection.state != ConnectionState::closing &&
                    connection.state != ConnectionState::closed)
                    (void)write_connection(connection, write_now);
            }
            cleanup_connections();
        }
        const auto shutdown_now = clock_now_ms();
        if (block_controller_) block_controller_->begin_shutdown(shutdown_now);
        if (submission_transport_) submission_transport_->request_stop();
        if (source_) source_->begin_shutdown();
        if (persistence_) {
            persistence_->checkpoint(5000);
            persistence_->shutdown();
        }
        flush_for_shutdown();
        const auto end_now = clock_now_ms();
        metrics_.uptime_ms = start_ms_ <= end_now ? end_now - start_ms_ : 0;
        maybe_write_telemetry_snapshot(end_now, false);
        log(LogLevel::info, "shutdown",
            "\"uptime_ms\":" + std::to_string(metrics_.uptime_ms) +
                ",\"connections_total\":" + std::to_string(metrics_.connections_total));
    }
};

Server::Server(ServerConfig config, std::unique_ptr<TemplateSource> template_source,
               std::unique_ptr<CandidateSink> candidate_sink, LogSink log_sink,
               ServerMonotonicClock monotonic_clock, ServerTestHooks test_hooks)
    : impl_(std::make_unique<Impl>(std::move(config), std::move(template_source),
                                   std::move(candidate_sink), std::move(log_sink),
                                   std::move(monotonic_clock), std::move(test_hooks))) {}

Server::~Server() {
    impl_->request_stop();
    if (!impl_->cleaned_up_ && impl_->started_) {
        // Best-effort cleanup if run() was never entered or exited abnormally.
        for (const auto& owned : impl_->connections_)
            impl_->finalize_close(*owned);
        impl_->connections_.clear();
        if (impl_->listener_ != invalid_socket) {
            close_socket(impl_->listener_);
            impl_->listener_ = invalid_socket;
        }
        impl_->listening_ = false;
    }
#if defined(_WIN32)
    // Winsock cleanup is process-global; no per-server teardown.
#endif
}

bool Server::start(std::string& error) { return impl_->start(error); }

std::uint16_t Server::bound_port() const noexcept { return impl_->bound_port_; }

bool Server::listening() const noexcept { return impl_->listening_; }

void Server::run(const std::function<bool()>& external_stop) {
    impl_->run(external_stop);
}

void Server::request_stop() noexcept {
    impl_->request_stop();
}

void Server::wake() noexcept {
    impl_->wake();
}

ServerMetrics Server::metrics() const { return impl_->metrics_; }

std::string Server::bridge_telemetry_json() const {
    return impl_->bridge_telemetry_json();
}

BlockLifecycleMetrics Server::block_lifecycle_metrics() const {
    BlockLifecycleMetrics out;
    if (impl_->block_controller_) out = impl_->block_controller_->metrics();
    if (impl_->config_.mainnet) {
        out.mock = false;
        out.mainnet = true;
    }
    return out;
}

std::string Server::block_lifecycle_metrics_json() const {
    return format_block_lifecycle_metrics(block_lifecycle_metrics());
}

std::vector<CandidateSnapshot> Server::block_candidate_snapshots() const {
    if (!impl_->block_controller_) return {};
    return impl_->block_controller_->snapshots();
}

std::vector<SaturatedCandidateEvidence> Server::block_saturation_evidence() const {
    if (!impl_->block_controller_) return {};
    return impl_->block_controller_->saturation_evidence();
}

bool Server::persistence_healthy() const {
    return !impl_->persistence_ || impl_->persistence_->healthy();
}

std::string Server::persistence_diagnostics_json() const {
    return impl_->persistence_diagnostics_json();
}

} // namespace tst::micropool
