// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Swap MicroPool contributors
#pragma once

#include "server_test_support.hpp"
#include "tst/micropool/block_template.hpp"
#include "tst/micropool/daemon_http.hpp"
#include "tst/micropool/block_template.hpp"
#include "tst/micropool/candidate_admission.hpp"
#include "tst/micropool/daemon_rpc.hpp"
#include "tst/micropool/mock_chain.hpp"
#include "tst/micropool/protocol.hpp"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <functional>
#include <memory>
#include <mutex>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace mp_daemon_test {

using namespace tst::micropool;
using namespace mp_server_test;

struct MockRpcRequest {
    std::string method;
    std::string id_json;
    std::string body;
    std::string path;
    std::uint64_t sequence = 0;
};

struct MockHttpSpec {
    enum class Kind {
        raw_response,
        close_without_response,
        reset_connection,
        partial_then_close,
    };
    Kind kind = Kind::raw_response;
    std::string raw;
    int delay_ms = 0;
};

using MockRpcHandler = std::function<MockHttpSpec(const MockRpcRequest&)>;

class MockSwapRpcServer {
public:
    explicit MockSwapRpcServer(MockRpcHandler handler = {},
                               std::uint16_t bind_port = 0)
        : handler_(std::move(handler)) {
        listener_ = mp_net::open_tcp();
        if (listener_ == mp_net::invalid_socket)
            throw std::runtime_error("mock rpc socket failed");
        (void)mp_net::set_reuse_address(listener_);
        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        address.sin_port = htons(bind_port);
        if (mp_net::bind_socket(listener_,
                                reinterpret_cast<const sockaddr*>(&address),
                                sizeof(address)) != 0)
            throw std::runtime_error("mock rpc bind failed");
        if (::listen(listener_, 16) != 0)
            throw std::runtime_error("mock rpc listen failed");
        std::size_t length = sizeof(address);
        if (mp_net::getsockname_socket(
                listener_, reinterpret_cast<sockaddr*>(&address), &length) != 0)
            throw std::runtime_error("mock rpc getsockname failed");
        port_ = ntohs(address.sin_port);
        const auto listener = listener_;
        accept_thread_ = std::thread([this, listener] { accept_loop(listener); });
    }

    ~MockSwapRpcServer() { stop(); }

    MockSwapRpcServer(const MockSwapRpcServer&) = delete;
    MockSwapRpcServer& operator=(const MockSwapRpcServer&) = delete;

    std::uint16_t port() const noexcept { return port_; }

    enum class ConnectionFault {
        none,
        partial_request_close,
        partial_request_reset,
    };

    void set_connection_fault(ConnectionFault fault) {
        connection_fault_.store(static_cast<int>(fault));
    }

    std::uint64_t partial_request_count() const noexcept {
        return partial_request_count_.load();
    }

    void set_handler(MockRpcHandler handler) {
        std::lock_guard<std::mutex> lock(mutex_);
        handler_ = std::move(handler);
    }

    void stop() {
        if (stopped_.exchange(true)) return;
        if (listener_ != mp_net::invalid_socket)
            (void)mp_net::shutdown_both(listener_);
        {
            std::lock_guard<std::mutex> lock(socket_mutex_);
            for (const auto fd : sockets_) {
                (void)mp_net::shutdown_both(fd);
            }
        }
        if (accept_thread_.joinable()) accept_thread_.join();
        if (listener_ != mp_net::invalid_socket) {
            mp_net::close_socket(listener_);
            listener_ = mp_net::invalid_socket;
        }
        std::vector<std::thread> join;
        {
            std::lock_guard<std::mutex> lock(threads_mutex_);
            join.swap(threads_);
        }
        for (auto& thread : join) {
            if (thread.joinable()) thread.join();
        }
    }

    std::vector<MockRpcRequest> requests() const {
        std::lock_guard<std::mutex> lock(record_mutex_);
        return requests_;
    }

    std::size_t request_count() const {
        std::lock_guard<std::mutex> lock(record_mutex_);
        return requests_.size();
    }

private:
    void register_socket(mp_net::Socket fd) {
        std::lock_guard<std::mutex> lock(socket_mutex_);
        sockets_.insert(fd);
    }
    void unregister_socket(mp_net::Socket fd) {
        std::lock_guard<std::mutex> lock(socket_mutex_);
        sockets_.erase(fd);
    }
    void record_request(MockRpcRequest request) {
        std::lock_guard<std::mutex> lock(record_mutex_);
        requests_.push_back(std::move(request));
    }

    void accept_loop(mp_net::Socket listener) {
        while (!stopped_.load()) {
            mp_net::PollFd entry{};
            entry.fd = listener;
            entry.events = mp_net::poll_read_event;
            const int ready = mp_net::poll_sockets(&entry, 1, 20);
            if (ready <= 0) continue;
            if (!mp_net::poll_readable(entry)) continue;
            sockaddr_in peer{};
            std::size_t length = sizeof(peer);
            const auto client = mp_net::accept_socket(
                listener, reinterpret_cast<sockaddr*>(&peer), &length);
            if (client == mp_net::invalid_socket) {
                if (stopped_.load()) break;
                continue;
            }
            register_socket(client);
            std::lock_guard<std::mutex> lock(threads_mutex_);
            threads_.emplace_back([this, client] { handle_connection(client); });
        }
    }

    void handle_connection(mp_net::Socket fd) {
        std::string buffer;
        const auto deadline = std::chrono::steady_clock::now() +
                              std::chrono::milliseconds(1500);
        std::size_t header_end = std::string::npos;
        while (!stopped_.load() && header_end == std::string::npos) {
            if (std::chrono::steady_clock::now() >= deadline) break;
            mp_net::PollFd entry{};
            entry.fd = fd;
            entry.events = mp_net::poll_read_event;
            const int ready = mp_net::poll_sockets(&entry, 1, 20);
            if (ready <= 0) continue;
            if (!mp_net::poll_readable(entry)) continue;
            char chunk[4096];
            const auto received = mp_net::recv_socket(fd, chunk, sizeof(chunk));
            if (received <= 0) break;
            buffer.append(chunk, static_cast<std::size_t>(received));
            header_end = buffer.find("\r\n\r\n");
            if (buffer.size() > 32 * 1024) break;
        }
        if (header_end == std::string::npos) {
            finish_connection(fd);
            return;
        }
        const auto head = buffer.substr(0, header_end);
        std::string request_path;
        if (head.rfind("POST ", 0) == 0) {
            const auto end = head.find(' ', 5);
            if (end != std::string::npos)
                request_path = head.substr(5, end - 5);
        }
        std::size_t content_length = 0;
        std::size_t position = 0;
        while (position < head.size()) {
            const auto end = head.find("\r\n", position);
            const auto line = end == std::string::npos
                                  ? head.substr(position)
                                  : head.substr(position, end - position);
            position = end == std::string::npos ? head.size() : end + 2;
            const auto colon = line.find(':');
            if (colon == std::string::npos) continue;
            const auto name = line.substr(0, colon);
            const auto value = line.substr(colon + 1);
            if (name == "Content-Length") {
                content_length = static_cast<std::size_t>(std::stoull(value));
            }
        }
        if (content_length > 8 * 1024 * 1024) {
            finish_connection(fd);
            return;
        }
        const std::size_t body_start = header_end + 4;
        const auto fault = static_cast<ConnectionFault>(
            connection_fault_.load());
        if (fault != ConnectionFault::none && content_length > 0) {
            partial_request_count_.fetch_add(1);
            // Read only a fragment of the body, then close/reset without
            // dispatching a complete request or recording a submission.
            const auto deadline_partial = std::chrono::steady_clock::now() +
                                          std::chrono::milliseconds(200);
            const std::size_t want_partial =
                std::min<std::size_t>(content_length / 3 + 1, 64);
            while (buffer.size() < body_start + want_partial &&
                   !stopped_.load()) {
                if (std::chrono::steady_clock::now() >= deadline_partial) break;
                char chunk[64];
                const auto received = mp_net::recv_socket(fd, chunk, sizeof(chunk));
                if (received <= 0) break;
                buffer.append(chunk, static_cast<std::size_t>(received));
            }
            if (fault == ConnectionFault::partial_request_reset) {
                (void)mp_net::set_linger_reset(fd);
            }
            finish_connection(fd);
            return;
        }
        while (buffer.size() < body_start + content_length && !stopped_.load()) {
            if (std::chrono::steady_clock::now() >= deadline) break;
            mp_net::PollFd entry{};
            entry.fd = fd;
            entry.events = mp_net::poll_read_event;
            const int ready = mp_net::poll_sockets(&entry, 1, 20);
            if (ready <= 0) continue;
            if (!mp_net::poll_readable(entry)) continue;
            char chunk[4096];
            const auto received = mp_net::recv_socket(fd, chunk, sizeof(chunk));
            if (received <= 0) break;
            buffer.append(chunk, static_cast<std::size_t>(received));
        }
        if (buffer.size() < body_start + content_length) {
            finish_connection(fd);
            return;
        }
        MockRpcRequest request;
        request.body = buffer.substr(body_start, content_length);
        request.path = std::move(request_path);
        parse_request_identity(request);
        {
            std::lock_guard<std::mutex> lock(record_mutex_);
            request.sequence = ++request_sequence_;
            requests_.push_back(request);
        }
        MockRpcHandler handler;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            handler = handler_;
        }
        MockHttpSpec spec;
        if (handler) spec = handler(request);
        if (spec.delay_ms > 0) {
            const auto until = std::chrono::steady_clock::now() +
                               std::chrono::milliseconds(spec.delay_ms);
            while (!stopped_.load() && std::chrono::steady_clock::now() < until)
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        if (stopped_.load()) {
            finish_connection(fd);
            return;
        }
        if (spec.kind == MockHttpSpec::Kind::close_without_response) {
            finish_connection(fd);
            return;
        }
        if (spec.kind == MockHttpSpec::Kind::reset_connection) {
            (void)mp_net::set_linger_reset(fd);
            finish_connection(fd);
            return;
        }
        if (spec.kind == MockHttpSpec::Kind::partial_then_close) {
            send_all(fd, spec.raw);
            finish_connection(fd);
            return;
        }
        send_all(fd, spec.raw);
        finish_connection(fd);
    }

    void finish_connection(mp_net::Socket fd) {
        unregister_socket(fd);
        (void)mp_net::shutdown_both(fd);
        mp_net::close_socket(fd);
    }

    static void send_all(mp_net::Socket fd, std::string_view data) {
        std::size_t offset = 0;
        while (offset < data.size()) {
            const auto sent = mp_net::send_socket(
                fd, data.data() + offset, data.size() - offset);
            if (sent <= 0) break;
            offset += static_cast<std::size_t>(sent);
        }
    }

    static void parse_request_identity(MockRpcRequest& request) {
        JsonDoc doc(request.body);
        auto* root = doc.root();
        if (auto method = jstring(root, "method")) request.method = *method;
        auto* id = jfield(root, "id");
        if (!id) return;
        if (yyjson_is_str(id)) {
            const std::string text(yyjson_get_str(id), yyjson_get_len(id));
            request.id_json = "\"" + text + "\"";
        } else if (yyjson_is_raw(id)) {
            request.id_json.assign(yyjson_get_raw(id), yyjson_get_len(id));
        }
    }

    MockRpcHandler handler_;
    mutable std::mutex mutex_;
    mp_net::Socket listener_ = mp_net::invalid_socket;
    std::uint16_t port_ = 0;
    std::atomic<bool> stopped_{false};
    std::atomic<int> connection_fault_{0};
    std::atomic<std::uint64_t> partial_request_count_{0};
    std::thread accept_thread_;
    std::mutex socket_mutex_;
    std::set<mp_net::Socket> sockets_;
    std::mutex threads_mutex_;
    std::vector<std::thread> threads_;
    mutable std::mutex record_mutex_;
    std::vector<MockRpcRequest> requests_;
    std::uint64_t request_sequence_ = 0;
};

inline std::string http_response(int status, std::string_view body,
                                 std::string_view extra_headers = {},
                                 std::string_view content_type = "application/json") {
    std::string out = "HTTP/1.1 " + std::to_string(status) + " OK\r\n";
    if (!content_type.empty())
        out += "Content-Type: " + std::string(content_type) + "\r\n";
    out += "Content-Length: " + std::to_string(body.size()) + "\r\n";
    out += extra_headers;
    out += "Connection: close\r\n\r\n";
    out.append(body);
    return out;
}

inline std::string jsonrpc_result(const std::string& id_json,
                                  std::string_view result_json) {
    return "{\"jsonrpc\":\"2.0\",\"id\":" + id_json + ",\"result\":" +
           std::string(result_json) + "}";
}

inline std::string jsonrpc_error(const std::string& id_json, std::int64_t code,
                                 std::string_view message) {
    return "{\"jsonrpc\":\"2.0\",\"id\":" + id_json + ",\"error\":{\"code\":" +
           std::to_string(code) + ",\"message\":\"" + std::string(message) + "\"}}";
}

inline std::string hex_bytes(const Bytes& bytes) { return encode_hex(bytes); }

inline std::string wide_hex(std::uint64_t low, std::uint64_t high) {
    UInt128 value;
    value.words[0] = static_cast<std::uint32_t>(low & 0xffffffffu);
    value.words[1] = static_cast<std::uint32_t>(low >> 32);
    value.words[2] = static_cast<std::uint32_t>(high & 0xffffffffu);
    value.words[3] = static_cast<std::uint32_t>(high >> 32);
    return format_wide_difficulty_hex(value);
}

inline std::string get_info_result_json(std::uint64_t height,
                                        const std::string& top_hash,
                                        std::uint64_t difficulty_low = 2,
                                        std::uint64_t difficulty_high = 0,
                                        bool offline = false,
                                        std::uint64_t target_height = 0,
                                        std::string_view nettype = "mainnet",
                                        std::uint64_t outgoing_connections = 4,
                                        std::uint64_t incoming_connections = 0,
                                        bool literal_zero_target = false) {
    if (target_height == 0 && !literal_zero_target) target_height = height;
    const std::string wide = wide_hex(difficulty_low, difficulty_high);
    return "{\"status\":\"OK\",\"untrusted\":false,\"credits\":0,\"top_hash\":\"\","
           "\"height\":" + std::to_string(height) +
           ",\"target_height\":" + std::to_string(target_height) +
           ",\"difficulty\":" + std::to_string(difficulty_low) +
           ",\"wide_difficulty\":\"" + wide + "\",\"difficulty_top64\":" +
           std::to_string(difficulty_high) +
           ",\"target\":120,\"tx_count\":0,\"tx_pool_size\":0,\"alt_blocks_count\":0,"
           "\"outgoing_connections_count\":" +
           std::to_string(outgoing_connections) +
           ",\"incoming_connections_count\":" +
           std::to_string(incoming_connections) +
           ",\"rpc_connections_count\":1,\"white_peerlist_size\":0,"
           "\"grey_peerlist_size\":0,\"mainnet\":" +
           std::string(nettype == "mainnet" ? "true" : "false") +
           ",\"testnet\":false,\"stagenet\":false,\"nettype\":\"" +
           std::string(nettype) + "\",\"top_block_hash\":\"" + top_hash +
           "\",\"cumulative_difficulty\":40654348822082,"
           "\"wide_cumulative_difficulty\":\"0x24f994052642\","
           "\"cumulative_difficulty_top64\":0,\"block_size_limit\":1000000,"
           "\"block_size_median\":1000000,\"start_time\":1700000000,"
           "\"free_space\":1000000000,\"offline\":" +
           std::string(offline ? "true" : "false") +
           ",\"bootstrap_daemon_address\":\"\",\"height_without_bootstrap\":" +
           std::to_string(height) +
           ",\"was_bootstrap_ever_used\":false,\"database_size\":1000,"
           "\"update_available\":false,\"version\":\"3.4.1\"}";
}

inline std::string block_template_result_json(std::uint64_t height,
                                              const std::string& prev_hash,
                                              const std::string& template_hex,
                                              const std::string& hashing_hex,
                                              std::uint64_t difficulty_low = 2,
                                              std::uint64_t difficulty_high = 0,
                                              std::uint64_t reserved_offset = 0) {
    const std::string wide = wide_hex(difficulty_low, difficulty_high);
    return "{\"status\":\"OK\",\"untrusted\":false,\"difficulty\":" +
           std::to_string(difficulty_low) + ",\"wide_difficulty\":\"" + wide +
           "\",\"difficulty_top64\":" + std::to_string(difficulty_high) +
           ",\"height\":" + std::to_string(height) +
           ",\"reserved_offset\":" + std::to_string(reserved_offset) +
           ",\"expected_reward\":100000000,\"prev_hash\":\"" + prev_hash +
           "\",\"seed_height\":0,\"seed_hash\":\"\",\"next_seed_hash\":\"\","
           "\"blocktemplate_blob\":\"" + template_hex +
           "\",\"blockhashing_blob\":\"" + hashing_hex + "\"}";
}

inline std::string block_header_result_json(
    const std::string& header_json, std::uint64_t height,
    const std::string& hash, const std::string& prev_hash,
    std::uint64_t difficulty_low = 2, std::uint64_t difficulty_high = 0,
    bool orphan_status = false) {
    (void)height;
    const std::string wide = wide_hex(difficulty_low, difficulty_high);
    const std::string header =
        "{\"major_version\":11,\"minor_version\":11,\"timestamp\":1797116540,"
        "\"prev_hash\":\"" + prev_hash + "\",\"nonce\":12345,\"orphan_status\":" +
        std::string(orphan_status ? "true" : "false") +
        ",\"height\":" + std::to_string(height) +
        ",\"depth\":1,\"hash\":\"" + hash + "\",\"difficulty\":" +
        std::to_string(difficulty_low) + ",\"wide_difficulty\":\"" + wide +
        "\",\"difficulty_top64\":" + std::to_string(difficulty_high) +
        ",\"cumulative_difficulty\":100,\"wide_cumulative_difficulty\":\"0x64\","
        "\"cumulative_difficulty_top64\":0,\"reward\":1,\"block_size\":100,"
        "\"block_weight\":100,\"num_txes\":0,\"pow_hash\":\"\","
        "\"long_term_weight\":100,\"miner_tx_hash\":\"" +
        std::string(64, '0') + "\"}";
    (void)header_json;
    return "{\"status\":\"OK\",\"untrusted\":false,\"credits\":0,\"top_hash\":\"\","
           "\"block_header\":" + header + ",\"block_headers\":[]}";
}

struct TemplateFixture {
    Bytes block;
    Bytes hashing_blob;
    std::uint64_t height = 0;
    Hash32 prev_hash{};
    std::string prev_hash_hex;
    UInt128 difficulty = UInt128::from_u64(2);
};

inline TemplateFixture make_template_fixture(const FixtureData& fixture) {
    auto parsed = parse_block_template(fixture.block);
    if (!parsed) throw std::runtime_error("fixture parse failed");
    TemplateFixture out;
    out.block = fixture.block;
    out.hashing_blob = fixture.hashing_blob;
    out.height = parsed.value.coinbase_height;
    out.prev_hash = parsed.value.header.previous_hash;
    out.prev_hash_hex = encode_hex(out.prev_hash);
    out.difficulty = fixture.difficulty;
    return out;
}

inline TemplateFixture make_same_parent_variant(const TemplateFixture& base,
                                                std::uint8_t timestamp_delta) {
    auto parsed = parse_block_template(base.block);
    if (!parsed) throw std::runtime_error("variant parse failed");
    parsed.value.header.timestamp += timestamp_delta;
    tst::c29s::Header header{};
    header.major = parsed.value.header.major_version;
    header.minor = parsed.value.header.minor_version;
    header.timestamp = parsed.value.header.timestamp;
    header.previous = parsed.value.header.previous_hash;
    header.nonce8 = parsed.value.header.nonce8;
    const auto hashing = tst::c29s::hashing_blob(
        header, parsed.value.transaction_tree_root, parsed.value.transaction_count());
    const auto built = build_block_candidate(parsed.value, parsed.value.header.nonce8,
                                             parsed.value.header.search_nonce,
                                             parsed.value.header.proof, hashing);
    if (!built) throw std::runtime_error("variant build failed");
    TemplateFixture out = base;
    out.block = built.value.serialized_block;
    out.hashing_blob = built.value.hashing_blob;
    return out;
}

inline TemplateFixture make_parent_variant(const TemplateFixture& base,
                                           std::uint8_t previous_byte) {
    auto parsed = parse_block_template(base.block);
    if (!parsed) throw std::runtime_error("variant parse failed");
    parsed.value.header.previous_hash.fill(previous_byte);
    tst::c29s::Header header{};
    header.major = parsed.value.header.major_version;
    header.minor = parsed.value.header.minor_version;
    header.timestamp = parsed.value.header.timestamp;
    header.previous = parsed.value.header.previous_hash;
    header.nonce8 = parsed.value.header.nonce8;
    const auto hashing = tst::c29s::hashing_blob(
        header, parsed.value.transaction_tree_root, parsed.value.transaction_count());
    const auto built = build_block_candidate(parsed.value, parsed.value.header.nonce8,
                                             parsed.value.header.search_nonce,
                                             parsed.value.header.proof, hashing);
    if (!built) throw std::runtime_error("variant build failed");
    TemplateFixture out = base;
    out.block = built.value.serialized_block;
    out.hashing_blob = built.value.hashing_blob;
    out.prev_hash = parsed.value.header.previous_hash;
    out.prev_hash_hex = encode_hex(out.prev_hash);
    return out;
}

class MockSwapNode {
public:
    explicit MockSwapNode(const TemplateFixture& initial) : templ_(initial) {
        height_ = initial.height;
        top_hash_ = initial.prev_hash_hex;
        target_height_ = initial.height;
    }

    void set_template(const TemplateFixture& templ) {
        std::lock_guard<std::mutex> lock(mutex_);
        templ_ = templ;
        height_ = templ.height;
        top_hash_ = templ.prev_hash_hex;
        target_height_ = templ.height;
        literal_zero_target_ = false;
    }

    void set_template_preserve_status(const TemplateFixture& templ) {
        std::lock_guard<std::mutex> lock(mutex_);
        templ_ = templ;
    }

    void set_status(std::uint64_t height, std::string top_hash,
                    std::uint64_t target_height, bool offline = false) {
        std::lock_guard<std::mutex> lock(mutex_);
        height_ = height;
        top_hash_ = std::move(top_hash);
        target_height_ = target_height;
        literal_zero_target_ = target_height == 0;
        offline_ = offline;
    }

    void set_status_exact(std::uint64_t height, std::string top_hash,
                          std::uint64_t target_height,
                          bool offline = false) {
        set_status(height, std::move(top_hash), target_height, offline);
    }

    void set_target_height_exact(std::uint64_t target_height) {
        std::lock_guard<std::mutex> lock(mutex_);
        target_height_ = target_height;
        literal_zero_target_ = target_height == 0;
    }

    void set_connected_peers(std::uint64_t outgoing, std::uint64_t incoming) {
        std::lock_guard<std::mutex> lock(mutex_);
        outgoing_connections_ = outgoing;
        incoming_connections_ = incoming;
    }

    void set_mode(std::string mode) {
        std::lock_guard<std::mutex> lock(mutex_);
        mode_ = std::move(mode);
    }

    std::string mode() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return mode_;
    }

    void set_template_delay_ms(int delay) {
        std::lock_guard<std::mutex> lock(mutex_);
        template_delay_ms_ = delay;
    }

    void set_status_delay_ms(int delay) {
        std::lock_guard<std::mutex> lock(mutex_);
        status_delay_ms_ = delay;
    }

    void set_header_override(std::optional<std::string> hash, bool orphan = false) {
        std::lock_guard<std::mutex> lock(mutex_);
        header_hash_override_ = std::move(hash);
        header_orphan_ = orphan;
    }

    TemplateFixture current_template() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return templ_;
    }

    std::uint64_t template_requests() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return template_requests_;
    }
    std::uint64_t info_requests() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return info_requests_;
    }
    std::uint64_t header_requests() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return header_requests_;
    }

    MockHttpSpec handle(const MockRpcRequest& request) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (request.method == "get_info") ++info_requests_;
        else if (request.method == "getblocktemplate") ++template_requests_;
        else if (request.method == "getblockheaderbyheight") ++header_requests_;
        const std::string& mode = mode_;
        auto json_spec = [&](std::string body, int delay = 0) {
            MockHttpSpec spec;
            spec.kind = MockHttpSpec::Kind::raw_response;
            spec.raw = http_response(200, body);
            spec.delay_ms = delay;
            return spec;
        };
        const std::string quoted_id = request.id_json.empty()
                                          ? std::string("null")
                                          : request.id_json;
        if (mode == "http_500") {
            MockHttpSpec spec;
            spec.kind = MockHttpSpec::Kind::raw_response;
            spec.raw = http_response(500, "{\"error\":true}");
            return spec;
        }
        if (mode == "chunked") {
            MockHttpSpec spec;
            spec.kind = MockHttpSpec::Kind::raw_response;
            spec.raw = "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\n"
                       "Transfer-Encoding: chunked\r\nConnection: close\r\n\r\n"
                       "2\r\n{}\r\n0\r\n\r\n";
            return spec;
        }
        if (mode == "gzip") {
            MockHttpSpec spec;
            spec.kind = MockHttpSpec::Kind::raw_response;
            spec.raw = "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\n"
                       "Content-Encoding: gzip\r\nContent-Length: 2\r\n"
                       "Connection: close\r\n\r\n{}";
            return spec;
        }
        if (mode == "oversized") {
            MockHttpSpec spec;
            spec.kind = MockHttpSpec::Kind::raw_response;
            spec.raw = "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\n"
                       "Content-Length: 99999999\r\nConnection: close\r\n\r\n{}";
            return spec;
        }
        if (mode == "partial") {
            MockHttpSpec spec;
            spec.kind = MockHttpSpec::Kind::partial_then_close;
            spec.raw = "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\n"
                       "Content-Length: 40\r\n\r\n{\"jsonrpc\":";
            return spec;
        }
        if (mode == "truncated") {
            MockHttpSpec spec;
            spec.kind = MockHttpSpec::Kind::raw_response;
            spec.raw = "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\n"
                       "Content-Length: 40\r\n\r\n{\"jsonrpc\":";
            return spec;
        }
        if (mode == "reset") {
            MockHttpSpec spec;
            spec.kind = MockHttpSpec::Kind::reset_connection;
            return spec;
        }
        if (mode == "close") {
            MockHttpSpec spec;
            spec.kind = MockHttpSpec::Kind::close_without_response;
            return spec;
        }
        if (mode == "malformed_json" ||
            (mode == "status_bad_json" && request.method == "get_info") ||
            (mode == "template_bad_json" && request.method == "getblocktemplate"))
            return json_spec("{not-json");
        if (mode == "wrong_id" ||
            (mode == "status_wrong_id" && request.method == "get_info") ||
            (mode == "template_wrong_id" &&
             request.method == "getblocktemplate"))
            return json_spec(jsonrpc_result("\"wrong-id\"",
                                             "{\"status\":\"OK\"}"));
        if (mode == "rpc_error" ||
            (mode == "status_rpc_error" && request.method == "get_info") ||
            (mode == "template_rpc_error" &&
             request.method == "getblocktemplate"))
            return json_spec(jsonrpc_error(quoted_id, -9, "Core is busy"));

        if (request.method == "get_info") {
            std::uint64_t height = height_;
            std::uint64_t target = target_height_;
            bool offline = offline_;
            std::string top = top_hash_;
            if (mode == "unsync") {
                height = 10;
                target = 20;
            }
            std::string result = get_info_result_json(
                height, top, 2, 0, offline, target, "mainnet",
                outgoing_connections_, incoming_connections_,
                literal_zero_target_);
            if (mode == "info_invalid_difficulty") {
                const std::string from = "\"wide_difficulty\":\"0x2\"";
                const auto pos = result.find(from);
                if (pos != std::string::npos)
                    result.replace(pos, from.size(),
                                   "\"wide_difficulty\":\"0x3\"");
            }
            if (mode == "info_bad_json") return json_spec("{bad");
            return json_spec(jsonrpc_result(quoted_id, result), status_delay_ms_);
        }
        if (request.method == "getblocktemplate") {
            if (mode == "busy") {
                std::string result = block_template_result_json(
                    templ_.height, templ_.prev_hash_hex, hex_bytes(templ_.block),
                    hex_bytes(templ_.hashing_blob));
                const std::string from = "\"status\":\"OK\"";
                const auto pos = result.find(from);
                if (pos != std::string::npos)
                    result.replace(pos, from.size(), "\"status\":\"BUSY\"");
                return json_spec(jsonrpc_result(quoted_id, result));
            }
            Bytes hashing = templ_.hashing_blob;
            if (mode == "bad_hashing" && !hashing.empty()) hashing[0] ^= 0x55;
            std::string result = block_template_result_json(
                templ_.height, templ_.prev_hash_hex, hex_bytes(templ_.block),
                hex_bytes(hashing));
            if (mode == "template_invalid_difficulty") {
                const std::string from = "\"wide_difficulty\":\"0x2\"";
                const auto pos = result.find(from);
                if (pos != std::string::npos)
                    result.replace(pos, from.size(),
                                   "\"wide_difficulty\":\"0x3\"");
            }
            return json_spec(jsonrpc_result(quoted_id, result),
                             template_delay_ms_);
        }
        if (request.method == "getblockheaderbyheight") {
            const std::string hash =
                header_hash_override_.value_or(top_hash_);
            const std::string result = block_header_result_json(
                "", height_ == 0 ? 0 : height_ - 1, hash,
                std::string(64, '0'), 2, 0, header_orphan_);
            return json_spec(jsonrpc_result(quoted_id, result));
        }
        return json_spec(jsonrpc_error(quoted_id, -32601, "Method not found"));
    }

private:
    mutable std::mutex mutex_;
    TemplateFixture templ_;
    std::uint64_t height_ = 0;
    std::uint64_t target_height_ = 0;
    std::uint64_t outgoing_connections_ = 4;
    std::uint64_t incoming_connections_ = 0;
    bool literal_zero_target_ = false;
    std::string top_hash_;
    bool offline_ = false;
    std::string mode_;
    int template_delay_ms_ = 0;
    int status_delay_ms_ = 0;
    std::optional<std::string> header_hash_override_;
    bool header_orphan_ = false;
    std::uint64_t template_requests_ = 0;
    std::uint64_t info_requests_ = 0;
    std::uint64_t header_requests_ = 0;
};


struct MockSubmitLedgerEntry {
    std::uint64_t sequence = 0;
    std::string request_id;
    std::string path;
    std::string block_hash_hex;
    std::uint64_t height = 0;
    std::string outcome;
    std::string response_kind;
    std::size_t request_bytes = 0;
};

class MockChainRpcNode {
public:
    explicit MockChainRpcNode(const TemplateFixture& fixture)
        : fixture_(fixture),
          bridge_template_(fixture),
          chain_(fixture.height, fixture.prev_hash, fixture.difficulty),
          expected_block_bytes_(fixture.block),
          expected_block_hash_(compute_canonical_block_hash(fixture.hashing_blob)) {
        fixture_hash_ = expected_block_hash_;
    }

    void set_bridge_template(const TemplateFixture& templ) {
        std::lock_guard<std::mutex> lock(mutex_);
        bridge_template_ = templ;
    }

    void set_nettype(std::string nettype) {
        std::lock_guard<std::mutex> lock(mutex_);
        chain_.mutable_status().nettype = std::move(nettype);
    }

    void set_connected_peers(std::uint64_t outgoing, std::uint64_t incoming) {
        std::lock_guard<std::mutex> lock(mutex_);
        chain_.mutable_status().outgoing_connections_count = outgoing;
        chain_.mutable_status().incoming_connections_count = incoming;
    }

    void set_target_height_exact(std::uint64_t target_height) {
        std::lock_guard<std::mutex> lock(mutex_);
        chain_.set_target_height(target_height);
    }

    void set_allow_json_rpc_submit(bool allow) {
        std::lock_guard<std::mutex> lock(mutex_);
        allow_json_rpc_submit_ = allow;
    }

    void set_isolated_single_node_status(bool offline = true) {
        std::lock_guard<std::mutex> lock(mutex_);
        chain_.set_offline(offline);
        chain_.set_target_height(0);
    }

    void set_mode(std::string mode) {
        std::lock_guard<std::mutex> lock(mutex_);
        mode_ = std::move(mode);
    }

    void set_delay_ms(int delay) {
        std::lock_guard<std::mutex> lock(mutex_);
        delay_ms_ = delay;
    }

    void set_status(std::uint64_t chain_height, std::string top_hash_hex,
                    std::uint64_t target_height = 0, bool offline = false) {
        std::lock_guard<std::mutex> lock(mutex_);
        Hash32 top{};
        if (!parse_hash_hex(top_hash_hex, top))
            throw std::runtime_error("bad mock chain top hash");
        if (chain_height == 0) chain_height = 1;
        chain_.set_status_height_and_top(chain_height, top);
        chain_.set_target_height(target_height == 0 ? chain_height : target_height);
        chain_.set_offline(offline);
    }

    void set_tip(std::uint64_t next_height, const std::string& top_hash_hex) {
        set_status(next_height, top_hash_hex, next_height, false);
    }

    std::vector<MockChainBlock> advance_synthetic(std::uint64_t count,
                                                  std::uint64_t seed = 1) {
        std::lock_guard<std::mutex> lock(mutex_);
        return chain_.advance_synthetic_blocks(count, seed);
    }

    void reorganize_from(std::uint64_t fork_height,
                         const std::vector<Hash32>& hashes) {
        std::lock_guard<std::mutex> lock(mutex_);
        chain_.reorganize_from(fork_height, hashes);
    }

    bool restore_alternative(const Hash32& hash) {
        std::lock_guard<std::mutex> lock(mutex_);
        return chain_.restore_alternative_block(hash);
    }

    void add_alternative(const MockChainBlock& block) {
        std::lock_guard<std::mutex> lock(mutex_);
        chain_.add_alternative_block(block);
    }

    void hide_hash(const Hash32& hash, bool hidden = true) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (hidden) hidden_hashes_.insert(hash);
        else hidden_hashes_.erase(hash);
    }

    void set_contradictory_mode(bool enabled) {
        std::lock_guard<std::mutex> lock(mutex_);
        contradictory_ = enabled;
    }

    MockChainStatus status() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return chain_.status();
    }

    std::uint64_t chain_height() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return chain_.chain_height();
    }

    const MockChain& chain_view() const { return chain_; }

    std::vector<MockSubmitLedgerEntry> submit_ledger() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return ledger_;
    }

    std::vector<std::string> method_ledger() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return method_ledger_;
    }

    std::uint64_t submit_requests() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return submit_requests_;
    }
    std::uint64_t info_requests() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return info_requests_;
    }
    std::uint64_t template_requests() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return template_requests_;
    }
    std::uint64_t header_by_hash_requests() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return header_by_hash_requests_;
    }
    std::uint64_t header_by_height_requests() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return header_by_height_requests_;
    }
    const Hash32& expected_block_hash() const noexcept {
        return expected_block_hash_;
    }

    MockHttpSpec handle(const MockRpcRequest& request) {
        std::lock_guard<std::mutex> lock(mutex_);
        method_ledger_.push_back(request.method);
        auto json_spec = [](std::string body, int delay = 0) {
            MockHttpSpec spec;
            spec.kind = MockHttpSpec::Kind::raw_response;
            spec.raw = http_response(200, body);
            spec.delay_ms = delay;
            return spec;
        };
        const std::string quoted_id = request.id_json.empty()
                                          ? std::string("null")
                                          : request.id_json;
        if (request.method == "get_info") {
            ++info_requests_;
            const auto st = chain_.status();
            const std::uint64_t low =
                (static_cast<std::uint64_t>(st.difficulty.words[1]) << 32) |
                st.difficulty.words[0];
            const std::uint64_t high =
                (static_cast<std::uint64_t>(st.difficulty.words[3]) << 32) |
                st.difficulty.words[2];
            const std::string top_hex = encode_hex(
                std::span<const std::uint8_t>(st.top_hash.data(), st.top_hash.size()));
            const std::string result = get_info_result_json(
                st.chain_height, top_hex, low, high, st.offline,
                st.target_height, st.nettype,
                st.outgoing_connections_count, st.incoming_connections_count,
                true);
            return json_spec(jsonrpc_result(quoted_id, result));
        }
        if (request.method == "getblocktemplate") {
            ++template_requests_;
            const auto st = chain_.status();
            const std::string top_hex = encode_hex(
                std::span<const std::uint8_t>(st.top_hash.data(), st.top_hash.size()));
            const std::string prev_hex = encode_hex(
                std::span<const std::uint8_t>(bridge_template_.prev_hash.data(),
                                              bridge_template_.prev_hash.size()));
            if (st.chain_height != bridge_template_.height || top_hex != prev_hex) {
                std::string result = block_template_result_json(
                    bridge_template_.height, prev_hex,
                    hex_bytes(bridge_template_.block),
                    hex_bytes(bridge_template_.hashing_blob), 2, 0);
                const std::string from = "\"status\":\"OK\"";
                const auto pos = result.find(from);
                if (pos != std::string::npos)
                    result.replace(pos, from.size(), "\"status\":\"BUSY\"");
                return json_spec(jsonrpc_result(quoted_id, result));
            }
            return json_spec(jsonrpc_result(
                quoted_id,
                block_template_result_json(bridge_template_.height,
                                           bridge_template_.prev_hash_hex,
                                           hex_bytes(bridge_template_.block),
                                           hex_bytes(bridge_template_.hashing_blob))));
        }
        if (request.method == "getblockheaderbyhash") {
            ++header_by_hash_requests_;
            Hash32 hash{};
            std::string hash_hex;
            try {
                JsonDoc doc(request.body);
                auto* params = jfield(doc.root(), "params");
                auto* h = jfield(params, "hash");
                if (h && yyjson_is_str(h))
                    hash_hex.assign(yyjson_get_str(h), yyjson_get_len(h));
                if (!parse_hash_hex(hash_hex, hash)) {
                    return json_spec(jsonrpc_error(quoted_id, -1, "Failed to parse hash"));
                }
            } catch (...) {
                return json_spec(jsonrpc_error(quoted_id, -1, "bad request"));
            }
            if (hidden_hashes_.count(hash))
                return json_spec(jsonrpc_error(quoted_id, -5,
                                               "Internal error: can't get block by hash"));
            const auto lookup = chain_.find_header_by_hash(hash);
            if (!lookup.found)
                return json_spec(jsonrpc_error(quoted_id, -5,
                                               "Internal error: can't get block by hash"));
            bool orphan = lookup.orphan_status;
            std::uint64_t depth = lookup.depth;
            if (contradictory_) {
                orphan = !orphan;
                depth += 1;
            }
            return json_spec(jsonrpc_result(
                quoted_id,
                header_result_json(lookup.block.height, hash_hex,
                                   hash32_hex(lookup.block.previous_hash),
                                   orphan, depth)));
        }
        if (request.method == "getblockheaderbyheight") {
            ++header_by_height_requests_;
            std::uint64_t height = 0;
            try {
                JsonDoc doc(request.body);
                auto* params = jfield(doc.root(), "params");
                auto* h = jfield(params, "height");
                if (h && yyjson_is_uint(h)) height = yyjson_get_uint(h);
                else if (h && yyjson_is_raw(h)) {
                    std::string_view raw{yyjson_get_raw(h), yyjson_get_len(h)};
                    height = std::stoull(std::string(raw));
                }
            } catch (...) {
                return json_spec(jsonrpc_error(quoted_id, -1, "bad height"));
            }
            const auto lookup = chain_.find_header_by_height(height);
            if (!lookup.found) {
                // Official TOO_BIG_HEIGHT for height >= current
                // blockchain height.
                if (height >= chain_.chain_height())
                    return json_spec(jsonrpc_error(quoted_id, -2,
                                                   "Requested block height too big"));
                return json_spec(jsonrpc_error(quoted_id, -5,
                                               "Internal error: can't get block by height"));
            }
            bool orphan = lookup.orphan_status;
            std::uint64_t depth = lookup.depth;
            if (contradictory_) {
                depth += 1;
            }
            return json_spec(jsonrpc_result(
                quoted_id,
                header_result_json(lookup.block.height,
                                   hash32_hex(lookup.block.hash),
                                   hash32_hex(lookup.block.previous_hash),
                                   orphan, depth)));
        }
        if (request.method == "submitblock" || request.method == "submit_block") {
            if (request.path != "/mock_submitblock" &&
                !(allow_json_rpc_submit_ && request.path == "/json_rpc")) {
                return json_spec(jsonrpc_error(quoted_id, -32601, "Method not found"));
            }
            ++submit_requests_;
            std::string block_hex;
            bool params_valid = false;
            try {
                JsonDoc doc(request.body);
                auto* params = jfield(doc.root(), "params");
                if (params && yyjson_is_arr(params) &&
                    yyjson_arr_size(params) == 1) {
                    auto* item = yyjson_arr_get(params, 0);
                    if (item && yyjson_is_str(item)) {
                        block_hex.assign(yyjson_get_str(item),
                                         yyjson_get_len(item));
                        params_valid = true;
                    }
                }
            } catch (...) {
                params_valid = false;
            }
            MockSubmitLedgerEntry entry;
            entry.sequence = ++ledger_sequence_;
            entry.request_id = request.id_json;
            entry.path = request.path;
            entry.request_bytes = request.body.size();
            if (!params_valid) {
                entry.outcome = "invalid_params";
                entry.response_kind = "error";
                ledger_.push_back(entry);
                return json_spec(jsonrpc_error(quoted_id, -1, "Wrong param"));
            }
            const auto block_bytes = decode_hex(block_hex, max_block_template_bytes);
            if (!block_bytes || block_bytes->empty()) {
                entry.outcome = "invalid_blob";
                entry.response_kind = "error";
                ledger_.push_back(entry);
                return json_spec(jsonrpc_error(quoted_id, -6, "Wrong block blob"));
            }
            entry.request_bytes = block_bytes->size();
            const auto parsed = parse_block_template(*block_bytes);
            if (parsed) {
                entry.height = parsed.value.coinbase_height;
                entry.block_hash_hex =
                    encode_hex(std::span<const std::uint8_t>(
                        compute_canonical_block_hash(parsed.value.hashing_blob).data(),
                        32));
            }
            const std::string mode = mode_;
            if (mode == "reject_consensus") {
                entry.outcome = "rejected_consensus";
                entry.response_kind = "error";
                ledger_.push_back(entry);
                return json_spec(jsonrpc_error(quoted_id, -7, "Block not accepted"));
            }
            if (mode == "duplicate_response") {
                entry.outcome = "duplicate";
                entry.response_kind = "result";
                ledger_.push_back(entry);
                return json_spec(jsonrpc_result(
                    quoted_id, "{\"status\":\"DUPLICATE\",\"untrusted\":false}"));
            }
            if (mode == "already_known_response") {
                entry.outcome = "already_known";
                entry.response_kind = "result";
                ledger_.push_back(entry);
                return json_spec(jsonrpc_result(
                    quoted_id, "{\"status\":\"Already known\",\"untrusted\":false}"));
            }
            if (mode == "unexpected_status") {
                entry.outcome = "unexpected_status";
                entry.response_kind = "result";
                ledger_.push_back(entry);
                return json_spec(jsonrpc_result(
                    quoted_id, "{\"status\":\"UNEXPECTED\",\"untrusted\":false}"));
            }
            if (mode == "unknown_rpc_error") {
                entry.outcome = "unknown_rpc_error";
                entry.response_kind = "error";
                ledger_.push_back(entry);
                return json_spec(jsonrpc_error(quoted_id, -5,
                                               "Internal error"));
            }
            if (mode == "alternative_chain") {
                if (parsed) {
                    MockChainBlock alt;
                    alt.height = parsed.value.coinbase_height;
                    alt.hash = compute_canonical_block_hash(
                        parsed.value.hashing_blob);
                    alt.previous_hash = parsed.value.header.previous_hash;
                    alt.unlock_time = parsed.value.miner_tx_unlock_time;
                    chain_.add_alternative_block(alt);
                }
                entry.outcome = "accepted_alternative";
                entry.response_kind = "result";
                ledger_.push_back(entry);
                return json_spec(jsonrpc_result(
                    quoted_id, "{\"status\":\"OK\",\"untrusted\":false}"));
            }
            const auto submitted = chain_.submit_block_bytes(
                *block_bytes, expected_block_bytes_, expected_block_hash_);
            entry.outcome = std::string(describe(submitted));
            if (submitted == MockChainSubmitResult::accepted) {
                if (mode == "lost_ack") {
                    entry.response_kind = "close";
                    ledger_.push_back(entry);
                    MockHttpSpec spec;
                    spec.kind = MockHttpSpec::Kind::close_without_response;
                    return spec;
                }
                if (mode == "reset_after_receipt") {
                    entry.response_kind = "reset";
                    ledger_.push_back(entry);
                    MockHttpSpec spec;
                    spec.kind = MockHttpSpec::Kind::reset_connection;
                    return spec;
                }
                if (mode == "wrong_id") {
                    entry.response_kind = "wrong_id";
                    ledger_.push_back(entry);
                    return json_spec(jsonrpc_result(
                        "\"wrong-id\"",
                        "{\"status\":\"OK\",\"untrusted\":false}"));
                }
                if (mode == "malformed_json") {
                    entry.response_kind = "malformed_json";
                    ledger_.push_back(entry);
                    return json_spec("{not-json");
                }
                if (mode == "malformed_http") {
                    entry.response_kind = "malformed_http";
                    ledger_.push_back(entry);
                    MockHttpSpec spec;
                    spec.kind = MockHttpSpec::Kind::raw_response;
                    spec.raw =
                        "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\n"
                        "Content-Length: 999\r\nConnection: close\r\n\r\n{}";
                    return spec;
                }
                if (mode == "timeout") {
                    entry.response_kind = "timeout_delay";
                    ledger_.push_back(entry);
                    return json_spec(
                        jsonrpc_result(
                            quoted_id,
                            "{\"status\":\"OK\",\"untrusted\":false}"),
                        delay_ms_ > 0 ? delay_ms_ : 400);
                }
                if (mode == "delayed_accept") {
                    entry.response_kind = "delayed_result";
                    ledger_.push_back(entry);
                    return json_spec(
                        jsonrpc_result(
                            quoted_id,
                            "{\"status\":\"OK\",\"untrusted\":false}"),
                        delay_ms_ > 0 ? delay_ms_ : 30);
                }
                entry.response_kind = "result";
                ledger_.push_back(entry);
                return json_spec(jsonrpc_result(
                    quoted_id, "{\"status\":\"OK\",\"untrusted\":false}"));
            }
            if (submitted == MockChainSubmitResult::duplicate) {
                entry.response_kind = "result";
                ledger_.push_back(entry);
                return json_spec(jsonrpc_result(
                    quoted_id, "{\"status\":\"DUPLICATE\",\"untrusted\":false}"));
            }
            entry.response_kind = "error";
            ledger_.push_back(entry);
            return json_spec(jsonrpc_error(quoted_id, -7, "Block not accepted"));
        }
        return json_spec(jsonrpc_error(quoted_id, -32601, "Method not found"));
    }

private:
    static bool parse_hash_hex(const std::string& text, Hash32& out) {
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
    static std::string hash32_hex(const Hash32& hash) {
        return encode_hex(std::span<const std::uint8_t>(hash.data(), hash.size()));
    }
    static std::string header_result_json(std::uint64_t height,
                                          const std::string& hash,
                                          const std::string& prev_hash,
                                          bool orphan, std::uint64_t depth) {
        const std::string header =
            "{\"major_version\":11,\"minor_version\":11,"
            "\"timestamp\":1797116540,\"prev_hash\":\"" + prev_hash +
            "\",\"nonce\":12345,\"orphan_status\":" +
            std::string(orphan ? "true" : "false") +
            ",\"height\":" + std::to_string(height) +
            ",\"depth\":" + std::to_string(depth) +
            ",\"hash\":\"" + hash +
            "\",\"difficulty\":2,\"wide_difficulty\":\"0x2\","
            "\"difficulty_top64\":0,\"cumulative_difficulty\":100,"
            "\"wide_cumulative_difficulty\":\"0x64\","
            "\"cumulative_difficulty_top64\":0,\"reward\":1,"
            "\"block_size\":100,\"block_weight\":100,\"num_txes\":0,"
            "\"pow_hash\":\"\",\"long_term_weight\":100,"
            "\"miner_tx_hash\":\"" + std::string(64, '0') + "\"}";
        return "{\"status\":\"OK\",\"untrusted\":false,\"credits\":0,"
               "\"top_hash\":\"\",\"block_header\":" + header +
               ",\"block_headers\":[]}";
    }

private:
    TemplateFixture fixture_;
    TemplateFixture bridge_template_;
    mutable std::mutex mutex_;
    MockChain chain_;
    Bytes expected_block_bytes_;
    Hash32 expected_block_hash_{};
    Hash32 fixture_hash_{};
    std::string mode_ = "normal";
    int delay_ms_ = 0;
    bool contradictory_ = false;
    std::set<Hash32> hidden_hashes_;
    std::vector<MockSubmitLedgerEntry> ledger_;
    std::vector<std::string> method_ledger_;
    std::uint64_t ledger_sequence_ = 0;
    std::uint64_t submit_requests_ = 0;
    std::uint64_t info_requests_ = 0;
    std::uint64_t template_requests_ = 0;
    std::uint64_t header_by_hash_requests_ = 0;
    std::uint64_t header_by_height_requests_ = 0;
    bool allow_json_rpc_submit_ = false;
};

} // namespace mp_daemon_test
