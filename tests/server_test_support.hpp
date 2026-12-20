// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Swap MicroPool contributors
#pragma once

#include "net_support.hpp"
#include "tst/micropool/block_template.hpp"
#include "tst/micropool/candidate_sink.hpp"
#include "tst/micropool/consensus/cuckaroo29s.hpp"
#include "tst/micropool/jobs.hpp"
#include "tst/micropool/protocol.hpp"
#include "tst/micropool/server.hpp"
#include "tst/micropool/server_config.hpp"
#include "tst/micropool/template_source.hpp"
#include "tst/micropool/verification.hpp"
#include "yyjson.h"

#include <atomic>
#include <condition_variable>
#include <cerrno>
#include <charconv>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace mp_server_test {

using namespace tst::micropool;

inline std::string trim(std::string text) {
    while (!text.empty() && (text.back() == '\r' || text.back() == '\n')) text.pop_back();
    return text;
}

inline Bytes hex_or_throw(std::string_view text) {
    if (text.size() % 2 != 0 || text.empty()) throw std::runtime_error("bad hex length");
    Bytes out;
    out.reserve(text.size() / 2);
    auto digit = [](char c) -> unsigned {
        if (c >= '0' && c <= '9') return static_cast<unsigned>(c - '0');
        if (c >= 'a' && c <= 'f') return static_cast<unsigned>(c - 'a' + 10);
        if (c >= 'A' && c <= 'F') return static_cast<unsigned>(c - 'A' + 10);
        throw std::runtime_error("bad hex digit");
    };
    for (std::size_t i = 0; i < text.size(); i += 2)
        out.push_back(static_cast<std::uint8_t>((digit(text[i]) << 4) | digit(text[i + 1])));
    return out;
}

struct FixtureData {
    Bytes hashing_blob;
    std::uint32_t nonce = 0;
    ProofEdges proof{};
    UInt128 difficulty{};
    Bytes pow_hash;
    Bytes serialized_header;
    Bytes miner_tx_hash;
    Bytes block;
};

inline FixtureData load_fixture(const std::string& txt_path, const std::string& block_path) {
    std::ifstream input(txt_path);
    if (!input) throw std::runtime_error("cannot open fixture text");
    std::vector<std::string> lines;
    std::string line;
    while (std::getline(input, line)) lines.push_back(trim(std::move(line)));
    if (lines.size() != 7) throw std::runtime_error("bad fixture line count");
    FixtureData fixture;
    fixture.hashing_blob = hex_or_throw(lines[0]);
    const auto nonce = parse_uint32_decimal(lines[1]);
    if (!nonce) throw std::runtime_error("bad fixture nonce");
    fixture.nonce = nonce.value;
    std::size_t index = 0;
    std::size_t start = 0;
    while (start <= lines[2].size()) {
        const auto comma = lines[2].find(',', start);
        const auto value = lines[2].substr(
            start, comma == std::string::npos ? std::string::npos : comma - start);
        const auto parsed = parse_uint32_decimal(value);
        if (!parsed || index >= fixture.proof.size()) throw std::runtime_error("bad fixture proof");
        fixture.proof[index++] = parsed.value;
        if (comma == std::string::npos) break;
        start = comma + 1;
    }
    if (index != fixture.proof.size()) throw std::runtime_error("short fixture proof");
    const auto difficulty = parse_uint128_decimal(lines[3]);
    if (!difficulty || difficulty.value.is_zero()) throw std::runtime_error("bad fixture difficulty");
    fixture.difficulty = difficulty.value;
    fixture.pow_hash = hex_or_throw(lines[4]);
    fixture.serialized_header = hex_or_throw(lines[5]);
    fixture.miner_tx_hash = hex_or_throw(lines[6]);
    std::ifstream block_input(block_path);
    if (!block_input) throw std::runtime_error("cannot open block fixture");
    std::string block_text;
    std::getline(block_input, block_text);
    fixture.block = hex_or_throw(trim(std::move(block_text)));
    return fixture;
}

inline TemplatePublication publication_from_block(
    const Bytes& block, const Bytes& hashing_blob, std::string template_id,
    UInt128 network_difficulty, bool reorg = false, std::uint64_t fork_height = 0) {
    const auto parsed = parse_block_template(block);
    if (!parsed) throw std::runtime_error("publication block parse failed");
    TemplatePublication pub;
    pub.template_id = std::move(template_id);
    pub.block_template_blob = block;
    pub.block_hashing_blob = hashing_blob;
    pub.metadata.height = parsed.value.coinbase_height;
    pub.metadata.previous_hash = parsed.value.header.previous_hash;
    pub.metadata.network_difficulty = network_difficulty;
    pub.reorg = reorg;
    pub.fork_height = fork_height;
    return pub;
}

inline TemplatePublication fixture_publication(const FixtureData& fixture,
                                               const std::string& template_id,
                                               std::optional<UInt128> difficulty_override = {},
                                               bool reorg = false,
                                               std::uint64_t fork_height = 0) {
    return publication_from_block(fixture.block, fixture.hashing_blob, template_id,
                                  difficulty_override.value_or(fixture.difficulty),
                                  reorg, fork_height);
}

// Creates a valid timestamp-only refresh variant of the fixture template.
// Every consensus field is identical except the header timestamp (advanced by
// timestamp_delta), so it is predecessor-credit equivalent to the original.
inline TemplatePublication timestamp_variant_publication(
    const FixtureData& fixture, std::string template_id,
    std::uint64_t timestamp_delta) {
    auto parsed = parse_block_template(fixture.block);
    if (!parsed) throw std::runtime_error("timestamp variant parse failed");
    parsed.value.header.timestamp += timestamp_delta;
    tst::c29s::Header header{};
    header.major = parsed.value.header.major_version;
    header.minor = parsed.value.header.minor_version;
    header.timestamp = parsed.value.header.timestamp;
    header.previous = parsed.value.header.previous_hash;
    header.nonce8 = parsed.value.header.nonce8;
    const auto hashing = tst::c29s::hashing_blob(
        header, parsed.value.transaction_tree_root, parsed.value.transaction_count());
    const auto built = build_block_candidate(
        parsed.value, parsed.value.header.nonce8,
        parsed.value.header.search_nonce, parsed.value.header.proof, hashing);
    if (!built) throw std::runtime_error("timestamp variant build failed");
    return publication_from_block(built.value.serialized_block,
                                  built.value.hashing_blob,
                                  std::move(template_id), fixture.difficulty);
}

// Creates a valid template variant with a changed previous hash at the same
// height (for mock reorganization / prev-hash replacement tests).
inline TemplatePublication variant_publication(const FixtureData& fixture,
                                               std::string template_id,
                                               std::uint8_t previous_byte,
                                               std::optional<UInt128> difficulty_override = {},
                                               bool reorg = false) {
    auto parsed = parse_block_template(fixture.block);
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
    if (!built) throw std::runtime_error("variant block build failed");
    return publication_from_block(built.value.serialized_block, built.value.hashing_blob,
                                  std::move(template_id),
                                  difficulty_override.value_or(fixture.difficulty),
                                  reorg, parsed.value.coinbase_height);
}

inline void split_block_fixture(const std::string& path, Bytes& block, FixtureData& fixture) {
    fixture = load_fixture(path, path);
    (void)block;
}

struct ReadLineResult {
    bool got = false;
    bool eof = false;
    bool timeout = false;
    std::string line;
};

class TcpClient {
public:
    TcpClient() = default;
    TcpClient(const TcpClient&) = delete;
    TcpClient& operator=(const TcpClient&) = delete;
    TcpClient(TcpClient&& other) noexcept
        : fd_(other.fd_), buffer_(std::move(other.buffer_)), eof_(other.eof_) {
        other.fd_ = mp_net::invalid_socket;
        other.buffer_.clear();
        other.eof_ = false;
    }
    TcpClient& operator=(TcpClient&&) = delete;
    ~TcpClient() { close(); }

    bool connect(std::uint16_t port, int timeout_ms = 1500, int receive_buffer = 0) {
        close();
        fd_ = mp_net::open_tcp();
        if (fd_ == mp_net::invalid_socket) return false;
        if (receive_buffer > 0)
            (void)mp_net::set_receive_buffer(fd_, receive_buffer);
        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_port = htons(port);
        address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        const auto deadline = std::chrono::steady_clock::now() +
                              std::chrono::milliseconds(timeout_ms);
        while (true) {
            if (mp_net::connect_socket(
                    fd_, reinterpret_cast<const sockaddr*>(&address),
                    sizeof(address)) == 0)
                return true;
            const int error = mp_net::last_error();
            if (!mp_net::connect_refused(error) && !mp_net::interrupted(error)) break;
            if (std::chrono::steady_clock::now() >= deadline) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        close();
        return false;
    }

    bool send_all(std::string_view data) {
        std::size_t offset = 0;
        while (offset < data.size()) {
            const auto sent = mp_net::send_socket(
                fd_, data.data() + offset, data.size() - offset);
            if (sent < 0) {
                if (mp_net::interrupted(mp_net::last_error())) continue;
                return false;
            }
            if (sent == 0) return false;
            offset += static_cast<std::size_t>(sent);
        }
        return true;
    }

    void send_bytewise(std::string_view data) {
        for (const char c : data) {
            const std::string one(1, c);
            if (!send_all(one)) throw std::runtime_error("send_bytewise failed");
            std::this_thread::sleep_for(std::chrono::microseconds(200));
        }
    }

    ReadLineResult read_line(int timeout_ms) {
        ReadLineResult result;
        const auto deadline = std::chrono::steady_clock::now() +
                              std::chrono::milliseconds(timeout_ms);
        while (true) {
            const auto newline = buffer_.find('\n');
            if (newline != std::string::npos) {
                result.line = buffer_.substr(0, newline);
                buffer_.erase(0, newline + 1);
                if (!result.line.empty() && result.line.back() == '\r') result.line.pop_back();
                result.got = true;
                return result;
            }
            const auto now = std::chrono::steady_clock::now();
            if (now >= deadline) {
                result.timeout = true;
                return result;
            }
            const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(
                deadline - now).count();
            mp_net::PollFd entry{};
            entry.fd = fd_;
            entry.events = mp_net::poll_read_event;
            const int ready = mp_net::poll_sockets(
                &entry, 1, static_cast<int>(remaining));
            if (ready < 0) {
                if (mp_net::interrupted(mp_net::last_error())) continue;
                return result;
            }
            if (ready == 0) {
                result.timeout = true;
                return result;
            }
            if (!mp_net::poll_readable(entry)) continue;
            char data[4096];
            const auto received = mp_net::recv_socket(fd_, data, sizeof(data));
            if (received > 0) {
                buffer_.append(data, static_cast<std::size_t>(received));
                continue;
            }
            if (received == 0) {
                eof_ = true;
                result.eof = true;
                return result;
            }
            if (mp_net::interrupted(mp_net::last_error())) continue;
            result.eof = true;
            return result;
        }
    }

    bool wait_eof(int timeout_ms) {
        const auto deadline = std::chrono::steady_clock::now() +
                              std::chrono::milliseconds(timeout_ms);
        while (true) {
            if (!buffer_.empty()) return false;
            const auto now = std::chrono::steady_clock::now();
            if (now >= deadline) return false;
            const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(
                deadline - now).count();
            mp_net::PollFd entry{};
            entry.fd = fd_;
            entry.events = mp_net::poll_read_event;
            const int ready = mp_net::poll_sockets(
                &entry, 1, static_cast<int>(remaining));
            if (ready < 0) {
                if (mp_net::interrupted(mp_net::last_error())) continue;
                return false;
            }
            if (ready == 0) return false;
            if (!mp_net::poll_readable(entry)) continue;
            char data[512];
            const auto received = mp_net::recv_socket(fd_, data, sizeof(data));
            if (received == 0) {
                eof_ = true;
                return true;
            }
            if (received < 0) {
                if (mp_net::interrupted(mp_net::last_error())) continue;
                eof_ = true;
                return true;
            }
            buffer_.append(data, static_cast<std::size_t>(received));
        }
    }

    void half_close_write() { (void)mp_net::shutdown_write(fd_); }

    void reset_abruptly() {
        (void)mp_net::set_linger_reset(fd_);
        close();
    }

    void close() {
        if (fd_ != mp_net::invalid_socket) {
            mp_net::close_socket(fd_);
            fd_ = mp_net::invalid_socket;
        }
        buffer_.clear();
        eof_ = false;
    }

    mp_net::Socket fd() const { return fd_; }
    bool open() const { return fd_ != mp_net::invalid_socket; }
    bool eof_seen() const { return eof_; }
    std::string& buffer() { return buffer_; }

private:
    mp_net::Socket fd_ = mp_net::invalid_socket;
    std::string buffer_;
    bool eof_ = false;
};

class JsonDoc {
public:
    explicit JsonDoc(std::string_view text) {
        doc_ = yyjson_read(text.data(), text.size(), YYJSON_READ_NUMBER_AS_RAW);
        if (doc_ == nullptr) throw std::runtime_error("invalid JSON response: " + std::string(text));
    }
    ~JsonDoc() { if (doc_) yyjson_doc_free(doc_); }
    JsonDoc(const JsonDoc&) = delete;
    JsonDoc& operator=(const JsonDoc&) = delete;
    yyjson_val* root() const { return yyjson_doc_get_root(doc_); }

private:
    yyjson_doc* doc_ = nullptr;
};

inline yyjson_val* jfield(yyjson_val* object, const char* key) {
    return object ? yyjson_obj_get(object, key) : nullptr;
}

inline std::optional<std::string> jstring(yyjson_val* object, const char* key) {
    auto* value = jfield(object, key);
    if (!value || !yyjson_is_str(value)) return std::nullopt;
    return std::string(yyjson_get_str(value), yyjson_get_len(value));
}

inline std::optional<std::uint64_t> juint(yyjson_val* object, const char* key) {
    auto* value = jfield(object, key);
    if (!value) return std::nullopt;
    if (yyjson_is_raw(value)) {
        const std::string_view raw{yyjson_get_raw(value), yyjson_get_len(value)};
        const auto parsed = parse_uint64_decimal(raw);
        if (parsed) return parsed.value;
    }
    if (yyjson_is_str(value)) {
        const std::string_view raw{yyjson_get_str(value), yyjson_get_len(value)};
        const auto parsed = parse_uint64_decimal(raw);
        if (parsed) return parsed.value;
    }
    if (yyjson_is_uint(value)) return yyjson_get_uint(value);
    return std::nullopt;
}

inline bool jnull(yyjson_val* object, const char* key) {
    auto* value = jfield(object, key);
    return value == nullptr || yyjson_is_null(value);
}

inline std::optional<std::int64_t> jerror_code(yyjson_val* root) {
    auto* error = jfield(root, "error");
    if (!error || yyjson_is_null(error)) return std::nullopt;
    auto* code = jfield(error, "code");
    if (!code) return std::nullopt;
    if (yyjson_is_raw(code)) {
        std::string_view raw{yyjson_get_raw(code), yyjson_get_len(code)};
        std::int64_t value = 0;
        const auto result = std::from_chars(raw.data(), raw.data() + raw.size(), value);
        if (result.ec == std::errc{} && result.ptr == raw.data() + raw.size())
            return value;
    }
    if (yyjson_is_sint(code)) return yyjson_get_sint(code);
    return std::nullopt;
}

inline std::optional<std::string> jerror_message(yyjson_val* root) {
    auto* error = jfield(root, "error");
    if (!error || !yyjson_is_obj(error)) return std::nullopt;
    return jstring(error, "message");
}

inline std::string read_line_required(TcpClient& client, int timeout_ms = 2500) {
    auto result = client.read_line(timeout_ms);
    if (!result.got) {
        throw std::runtime_error(result.timeout ? "timed out waiting for line"
                                                : "EOF waiting for line");
    }
    return result.line;
}

inline std::string login_request(std::string_view id, std::string_view login,
                                 std::string_view pass = "x",
                                 std::string_view agent = "TST-Miner/MP003-test") {
    return "{\"jsonrpc\":\"2.0\",\"id\":\"" + std::string(id) +
           "\",\"method\":\"login\",\"params\":{\"login\":\"" + std::string(login) +
           "\",\"pass\":\"" + std::string(pass) + "\",\"agent\":\"" + std::string(agent) +
           "\"}}\n";
}

inline std::string job_request(std::string_view id) {
    return "{\"jsonrpc\":\"2.0\",\"id\":\"" + std::string(id) +
           "\",\"method\":\"getjobtemplate\",\"params\":{}}\n";
}

inline std::string submit_request(std::string_view id, std::uint64_t height,
                                  const std::string& job_id_json, std::uint32_t nonce,
                                  const ProofEdges& proof, bool include_edge_bits = true) {
    std::string out = "{\"jsonrpc\":\"2.0\",\"id\":\"" + std::string(id) +
                      "\",\"method\":\"submit\",\"params\":{\"height\":" +
                      std::to_string(height) + ",\"job_id\":" + job_id_json +
                      ",\"nonce\":" + std::to_string(nonce);
    if (include_edge_bits) out += ",\"edge_bits\":29";
    out += ",\"pow\":[";
    for (std::size_t i = 0; i < proof.size(); ++i) {
        if (i != 0) out += ',';
        out += std::to_string(proof[i]);
    }
    out += "]}}\n";
    return out;
}

// Waits until predicate is true or timeout; used for asynchronous server state.
template <typename Predicate>
inline bool wait_until(Predicate&& predicate, int timeout_ms = 2000) {
    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::milliseconds(timeout_ms);
    while (std::chrono::steady_clock::now() < deadline) {
        if (predicate()) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    return predicate();
}

class FakeClock {
public:
    explicit FakeClock(std::uint64_t initial_ms = 1000000) : now_ms_(initial_ms) {}
    ServerMonotonicClock function() {
        return [this]() { return now_ms_.load(std::memory_order_seq_cst); };
    }
    void set(std::uint64_t value) { now_ms_.store(value, std::memory_order_seq_cst); }
    std::uint64_t get() const { return now_ms_.load(std::memory_order_seq_cst); }

private:
    std::atomic<std::uint64_t> now_ms_;
};

class HookGate {
public:
    void arm() {
        std::lock_guard<std::mutex> lock(mutex_);
        armed_ = true;
        reached_ = false;
        released_ = false;
    }
    void hook() {
        std::unique_lock<std::mutex> lock(mutex_);
        if (!armed_) return;
        reached_ = true;
        changed_.notify_all();
        changed_.wait(lock, [this] { return released_; });
        armed_ = false;
        reached_ = false;
    }
    bool wait_reached(int timeout_ms = 2000) {
        std::unique_lock<std::mutex> lock(mutex_);
        return changed_.wait_for(lock, std::chrono::milliseconds(timeout_ms),
                                 [this] { return reached_; });
    }
    void release() {
        std::lock_guard<std::mutex> lock(mutex_);
        released_ = true;
        changed_.notify_all();
    }

private:
    std::mutex mutex_;
    std::condition_variable changed_;
    bool armed_ = false;
    bool reached_ = false;
    bool released_ = false;
};

class ServerHarness {
public:
    struct LogEntry {
        LogLevel level;
        std::string line;
    };

    explicit ServerHarness(ServerConfig config,
                           ServerMonotonicClock monotonic_clock = {},
                           ServerTestHooks test_hooks = {})
        : config_(std::move(config)),
          clock_(std::move(monotonic_clock)),
          hooks_(std::move(test_hooks)) {}

    void set_initial_publication(TemplatePublication publication) {
        initial_ = std::move(publication);
    }

    void start() {
        source_ = std::make_unique<MockTemplateSource>(64);
        sink_ = new MockCandidateSink(config_.max_candidate_sink_capacity);
        std::unique_ptr<CandidateSink> sink_owner(sink_);
        if (initial_) {
            if (!source_->publish(std::move(*initial_)))
                throw std::runtime_error("initial publication queue full");
            initial_.reset();
        }
        source_raw_ = source_.get();
        server_ = std::make_unique<Server>(
            config_, std::move(source_), std::move(sink_owner),
            [this](LogLevel level, std::string_view line) {
                std::lock_guard<std::mutex> lock(log_mutex_);
                logs_.push_back(LogEntry{level, std::string(line)});
            },
            clock_, hooks_);
        std::string error;
        if (!server_->start(error)) throw std::runtime_error("server start failed: " + error);
        port_ = server_->bound_port();
        thread_ = std::thread([this] { server_->run(); });
    }

    ~ServerHarness() {
        stop();
    }

    void stop() {
        if (server_) server_->request_stop();
        if (thread_.joinable()) thread_.join();
    }

    ServerMetrics metrics() {
        if (!server_) return {};
        return server_->metrics();
    }

    TcpClient connect_client(int receive_buffer = 0) {
        TcpClient client;
        if (!client.connect(port_, 1500, receive_buffer))
            throw std::runtime_error("client connect failed");
        return client;
    }

    MockTemplateSource& source() { return *source_raw_; }
    MockCandidateSink& sink() { return *sink_; }
    Server& server() { return *server_; }
    std::uint16_t port() const { return port_; }
    ServerConfig& config() { return config_; }

    std::vector<LogEntry> logs() const {
        std::lock_guard<std::mutex> lock(log_mutex_);
        return logs_;
    }

    bool wait_for_log(std::string_view event, int timeout_ms = 2000) {
        return wait_until([this, event] {
            std::lock_guard<std::mutex> lock(log_mutex_);
            for (const auto& entry : logs_) {
                if (entry.line.find("\"event\":\"" + std::string(event) + "\"") !=
                    std::string::npos)
                    return true;
            }
            return false;
        }, timeout_ms);
    }

private:
    ServerConfig config_;
    ServerMonotonicClock clock_;
    ServerTestHooks hooks_;
    std::optional<TemplatePublication> initial_;
    std::unique_ptr<MockTemplateSource> source_;
    MockTemplateSource* source_raw_ = nullptr;
    MockCandidateSink* sink_ = nullptr;
    std::unique_ptr<Server> server_;
    std::thread thread_;
    std::uint16_t port_ = 0;
    mutable std::mutex log_mutex_;
    std::vector<LogEntry> logs_;
};

} // namespace mp_server_test
