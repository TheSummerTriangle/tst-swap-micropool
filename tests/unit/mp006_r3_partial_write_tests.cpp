// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Swap MicroPool contributors
//
// MP-006-R3 / R3-H: deterministic POOL-SIDE partial request write, proven at
// the socket level. A raw loopback listener counts the bytes that actually
// arrive. With the instrumented seam armed, http_post_once must write a
// strict prefix of the request to the real socket and close it; the result
// must report transmission_started, 0 < bytes < total, request_fully_sent =
// false, and the submit-block classifier must map it to an unknown outcome
// (never "not submitted", which would permit a retransmission).
#include "net_support.hpp"

#include "tst/micropool/block_submission.hpp"
#include "tst/micropool/daemon_http.hpp"
#include "tst/micropool/test_support.hpp"

#include <atomic>
#include <cstdint>
#include <iostream>
#include <stdexcept>
#include <string>
#include <thread>

using namespace tst::micropool;

namespace {
int checks = 0;
void check(bool ok, const std::string& why) {
    ++checks;
    if (!ok) throw std::runtime_error("FAIL: " + why);
}

// One-connection raw listener: accepts, reads until EOF/RST, counts bytes,
// never writes a response.
class CountingListener {
public:
    CountingListener() {
        fd_ = mp_net::open_tcp();
        if (fd_ == mp_net::invalid_socket) throw std::runtime_error("socket");
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        addr.sin_port = 0;
        if (mp_net::bind_socket(fd_, reinterpret_cast<sockaddr*>(&addr),
                                sizeof(addr)) != 0)
            throw std::runtime_error("bind");
        std::size_t len = sizeof(addr);
        if (mp_net::getsockname_socket(
                fd_, reinterpret_cast<sockaddr*>(&addr), &len) != 0)
            throw std::runtime_error("getsockname");
        port_ = ntohs(addr.sin_port);
        if (::listen(fd_, 1) != 0) throw std::runtime_error("listen");
        thread_ = std::thread([this] {
            std::size_t ignored = 0;
            const auto c = mp_net::accept_socket(fd_, nullptr, &ignored);
            if (c == mp_net::invalid_socket) return;
            char buf[4096];
            while (true) {
                const auto n = mp_net::recv_socket(c, buf, sizeof(buf));
                if (n <= 0) {
                    eof_ = (n == 0);
                    break;
                }
                received_ += static_cast<std::size_t>(n);
            }
            mp_net::close_socket(c);
            done_ = true;
        });
    }
    ~CountingListener() {
        if (fd_ != mp_net::invalid_socket) {
            (void)mp_net::shutdown_both(fd_);
            mp_net::close_socket(fd_);
        }
        if (thread_.joinable()) thread_.join();
    }
    std::uint16_t port() const { return port_; }
    void join() {
        if (thread_.joinable()) thread_.join();
    }
    std::size_t received() const { return received_; }
    bool eof() const { return eof_; }
    bool done() const { return done_; }

private:
    mp_net::Socket fd_ = mp_net::invalid_socket;
    std::uint16_t port_ = 0;
    std::thread thread_;
    std::atomic<std::size_t> received_{0};
    std::atomic<bool> eof_{false};
    std::atomic<bool> done_{false};
};

HttpRequestOptions options_for(std::uint16_t port, const std::string& body) {
    HttpRequestOptions o;
    o.host = "127.0.0.1";
    o.port = port;
    o.path = "/mock_submitblock";
    o.body = body;
    o.connect_timeout_ms = 500;
    o.request_timeout_ms = 400; // listener never answers
    return o;
}

std::size_t request_size(std::uint16_t port, const std::string& body) {
    return build_http_post_request("127.0.0.1", port, "/mock_submitblock", body,
                                   1024 * 1024)
        .size();
}
} // namespace

int main() {
    try {
        const std::string body(4000, 'a'); // > one small cap, < socket buffer
        // 1. Armed: exactly cap bytes reach the peer, then EOF.
        for (const std::size_t cap : {std::size_t{1}, std::size_t{100}, std::size_t{2048}}) {
            CountingListener listener;
            const std::size_t total = request_size(listener.port(), body);
            test_support::HttpWriteFault::set("/mock_submitblock", cap);
            const auto fired_before = test_support::HttpWriteFault::fired();
            const HttpTransportResult r = http_post_once(options_for(listener.port(), body));
            listener.join();
            const std::string tag = "cap=" + std::to_string(cap) + ": ";
            check(test_support::HttpWriteFault::fired() == fired_before + 1,
                  tag + "seam fired exactly once");
            check(r.transmission_started, tag + "transmission started");
            check(r.request_bytes_sent == cap, tag + "pool reports exactly cap bytes written");
            check(r.request_bytes_sent > 0 && r.request_bytes_sent < total,
                  tag + "0 < bytes written < total");
            check(!r.request_fully_sent, tag + "request_fully_sent=false");
            check(!r.response_received, tag + "no response");
            check(r.error == HttpTransportError::connection_reset, tag + "write interruption reported");
            check(listener.received() == cap,
                  tag + "peer received exactly the prefix (" + std::to_string(listener.received()) +
                      " bytes)");
            check(listener.eof(), tag + "peer observed orderly EOF after the prefix");
            const auto outcome = classify_submit_block_exchange(
                r.error, r.request_fully_sent, r.response_received, r.request_bytes_sent,
                RpcParseOutcome{}, false, "");
            check(outcome == SubmissionTransportOutcome::unknown,
                  tag + "partial transmission classified as unknown outcome (never not_submitted)");
        }
        // 2. One-shot: the next request is written completely.
        {
            CountingListener listener;
            const std::size_t total = request_size(listener.port(), body);
            const HttpTransportResult r = http_post_once(options_for(listener.port(), body));
            listener.join();
            check(r.request_fully_sent && r.request_bytes_sent == total,
                  "negative control: disarmed seam writes the full request");
            check(listener.received() == total, "negative control: peer received the full request");
        }
        // 3. Other paths are never affected.
        {
            CountingListener listener;
            test_support::HttpWriteFault::set("/mock_submitblock", 10);
            HttpRequestOptions o = options_for(listener.port(), body);
            o.path = "/json_rpc";
            const HttpTransportResult r = http_post_once(o);
            listener.join();
            check(r.request_fully_sent, "seam is path-scoped (json_rpc unaffected)");
            test_support::HttpWriteFault::clear();
        }
        // 4. Cap >= request size has no effect.
        {
            CountingListener listener;
            const std::size_t total = request_size(listener.port(), body);
            test_support::HttpWriteFault::set("/mock_submitblock", total + 1);
            const HttpTransportResult r = http_post_once(options_for(listener.port(), body));
            listener.join();
            check(r.request_fully_sent && listener.received() == total,
                  "cap beyond request size writes the full request");
        }
        // 5. Zero bytes written stays "not submitted" (contrast).
        {
            const auto outcome = classify_submit_block_exchange(
                HttpTransportError::connect_refused, false, false, 0, RpcParseOutcome{}, false, "");
            check(outcome == SubmissionTransportOutcome::not_submitted,
                  "contrast: zero bytes written is definitively not submitted");
        }
        std::cout << "mp006-r3-partial-write: " << checks << " checks passed\n";
        return 0;
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
