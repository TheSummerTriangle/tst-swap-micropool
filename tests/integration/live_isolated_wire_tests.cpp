// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Swap MicroPool contributors
//
// MP-008A: live-isolated read-side bridge against official-shaped daemon
// bytes.
//
// Provenance of the fixtures in this file: they are SOURCE-DERIVED, not
// captured from a running daemon. Field sets come from the official v3.4.1
// response structs (src/rpc/core_rpc_server_commands_defs.h); the byte layout
// emulates contrib/epee/include/storages/portable_storage_to_json.h
// (std::map key order, "\r\n" newlines, two-space indent, `"key": value`) and
// contrib/epee/include/net/http_protocol_handler.inl get_response_header
// (Server/Content-Length/Content-Type/Last-Modified/Accept-Ranges). No daemon
// was contacted. Template blobs are the retained v11 mainnet fixtures.
#include "daemon_test_support.hpp"
#include "tst/micropool/daemon_bridge.hpp"
#include "tst/micropool/daemon_http.hpp"
#include "tst/micropool/daemon_rpc.hpp"
#include "test_support.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <iostream>
#include <map>
#include <set>
#include <string>
#include <thread>
#include <vector>

using namespace tst::micropool;
using namespace mp_daemon_test;

namespace {

using Fields = std::map<std::string, std::string>; // key -> raw JSON value

std::string epee_indent(std::size_t level) { return std::string(level * 2, ' '); }

// Emulates epee dump_as_json for a section at nesting level `level`.
std::string epee_section(const Fields& fields, std::size_t level) {
    std::string out = "{\r\n";
    std::size_t index = 0;
    for (const auto& [key, value] : fields) {
        out += epee_indent(level + 1) + "\"" + key + "\": " + value;
        if (++index != fields.size()) out += ",";
        out += "\r\n";
    }
    out += epee_indent(level) + "}";
    return out;
}

std::string quoted(const std::string& text) { return "\"" + text + "\""; }

std::string epee_result(const std::string& id, const Fields& result) {
    Fields top;
    top["id"] = quoted(id);
    top["jsonrpc"] = quoted("2.0");
    top["result"] = epee_section(result, 1);
    return epee_section(top, 0);
}

// Emulates simple_http_connection_handler::get_response_header.
std::string epee_http_response(int code, const std::string& comment,
                               const std::string& body,
                               const std::string& extra = {}) {
    std::string out = "HTTP/1.1 " + std::to_string(code) + " " + comment + "\r\n";
    out += "Server: Epee-based\r\n";
    out += "Content-Length: " + std::to_string(body.size()) + "\r\n";
    if (code == 200) out += "Content-Type: application/json\r\n";
    out += "Last-Modified: Fri, 18 Dec 2026 12:00:00 GMT\r\n";
    out += "Accept-Ranges: bytes\r\n";
    out += extra;
    out += "\r\n";
    out += body;
    return out;
}

// Exactly the serialized fields of COMMAND_RPC_GET_INFO::response_t (v3.4.1)
// including rpc_access_response_base and the two optional weight fields.
struct DaemonShape {
    std::string nettype = "fakechain";
    bool offline = false;
    std::uint64_t height = 0;
    std::uint64_t target_height = 0;
    std::string top_hash;
};

Fields official_get_info(const DaemonShape& shape) {
    Fields f;
    f["status"] = quoted("OK");
    f["untrusted"] = "false";
    f["credits"] = "0";
    f["top_hash"] = quoted("");
    f["height"] = std::to_string(shape.height);
    f["target_height"] = std::to_string(shape.target_height);
    f["difficulty"] = "2";
    f["wide_difficulty"] = quoted("0x2");
    f["difficulty_top64"] = "0";
    f["target"] = "15";
    f["tx_count"] = "0";
    f["tx_pool_size"] = "0";
    f["alt_blocks_count"] = "0";
    f["outgoing_connections_count"] = "0";
    f["incoming_connections_count"] = "0";
    f["rpc_connections_count"] = "1";
    f["white_peerlist_size"] = "0";
    f["grey_peerlist_size"] = "0";
    f["mainnet"] = shape.nettype == "mainnet" ? "true" : "false";
    f["testnet"] = shape.nettype == "testnet" ? "true" : "false";
    f["stagenet"] = shape.nettype == "stagenet" ? "true" : "false";
    f["nettype"] = quoted(shape.nettype);
    f["top_block_hash"] = quoted(shape.top_hash);
    f["cumulative_difficulty"] = "100";
    f["wide_cumulative_difficulty"] = quoted("0x64");
    f["cumulative_difficulty_top64"] = "0";
    f["block_size_limit"] = "600000";
    f["block_weight_limit"] = "600000";
    f["block_size_median"] = "300000";
    f["block_weight_median"] = "300000";
    f["start_time"] = "1797000000";
    f["free_space"] = "1000000000";
    f["offline"] = shape.offline ? "true" : "false";
    f["bootstrap_daemon_address"] = quoted("");
    f["height_without_bootstrap"] = std::to_string(shape.height);
    f["was_bootstrap_ever_used"] = "false";
    f["database_size"] = "4096";
    f["update_available"] = "false";
    f["version"] = quoted("3.4.1-release");
    return f;
}

// COMMAND_RPC_GETBLOCKTEMPLATE::response_t (v3.4.1): seed fields present but
// unpopulated (core_rpc_server::get_block_template does not fill them).
Fields official_block_template(const TemplateFixture& fixture,
                               const std::string& template_hex,
                               const std::string& hashing_hex,
                               const std::string& status = "OK") {
    Fields f;
    f["status"] = quoted(status);
    f["untrusted"] = "false";
    f["difficulty"] = "2";
    f["wide_difficulty"] = quoted("0x2");
    f["difficulty_top64"] = "0";
    f["height"] = std::to_string(fixture.height);
    f["reserved_offset"] = "0";
    f["expected_reward"] = "1000000000";
    f["prev_hash"] = quoted(fixture.prev_hash_hex);
    f["seed_height"] = "0";
    f["blocktemplate_blob"] = quoted(template_hex);
    f["blockhashing_blob"] = quoted(hashing_hex);
    f["seed_hash"] = quoted("");
    f["next_seed_hash"] = quoted("");
    return f;
}

std::string request_id_json_value(const MockRpcRequest& request) {
    // id_json is the raw JSON id from the request ("..." for string ids).
    return request.id_json;
}

std::string strip_quotes(const std::string& json_string) {
    if (json_string.size() >= 2 && json_string.front() == '"' &&
        json_string.back() == '"')
        return json_string.substr(1, json_string.size() - 2);
    return json_string;
}

std::uint64_t now_ms() {
    return static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now().time_since_epoch())
            .count());
}

DaemonBridgeConfig live_config(std::uint16_t port, const std::string& nettype,
                               bool single_node) {
    DaemonBridgeConfig config;
    config.host = "127.0.0.1";
    config.port = port;
    config.wallet_address = "throwaway-public-address-for-tests";
    config.expected_nettype = nettype;
    config.isolated_single_node = single_node;
    config.tip_poll_interval_ms = 20;
    config.template_poll_interval_ms = 20;
    config.request_timeout_ms = 200;
    config.connect_timeout_ms = 100;
    config.status_stale_ms = 150;
    config.template_freshness_ms = 1000;
    config.outage_invalidate_ms = 500;
    config.retry_initial_ms = 10;
    config.retry_max_ms = 80;
    return config;
}

class Pump {
public:
    explicit Pump(DaemonBridgeConfig config) : source_(std::move(config)) {}
    ~Pump() { source_.begin_shutdown(); }
    template <typename Predicate>
    bool wait_until(Predicate&& predicate, int timeout_ms = 3000) {
        const auto deadline = std::chrono::steady_clock::now() +
                              std::chrono::milliseconds(timeout_ms);
        while (std::chrono::steady_clock::now() < deadline) {
            drain();
            if (predicate()) return true;
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        drain();
        return predicate();
    }
    void drain() {
        TemplateSourceEvent event;
        for (int i = 0; i < 64 && source_.poll(event); ++i) {}
    }
    DaemonBridgeTelemetry telemetry() { return source_.state().telemetry(now_ms()); }

private:
    DaemonTemplateSource source_;
};

struct Daemon {
    std::atomic<int> mode{0}; // 0 normal, 1 mainnet, 2 http401, 3 core busy (-9)
    std::atomic<bool> offline{true};
    std::atomic<std::uint64_t> target_height{0};
    TemplateFixture fixture;
    std::string template_hex;
    std::string hashing_hex;

    MockHttpSpec respond(const MockRpcRequest& request) {
        MockHttpSpec spec;
        spec.kind = MockHttpSpec::Kind::raw_response;
        const int current = mode.load();
        if (current == 2) {
            spec.raw = epee_http_response(
                401, "Unauthorized", "",
                "WWW-Authenticate: Digest qop=\"auth\",algorithm=MD5,"
                "realm=\"monero-rpc\",nonce=\"AAAA\",stale=false\r\n");
            return spec;
        }
        const std::string id = strip_quotes(request_id_json_value(request));
        if (current == 3 && request.method == "getblocktemplate") {
            // Official on_getblocktemplate when check_core_ready() fails.
            Fields error;
            error["code"] = "-9";
            error["message"] = quoted("Core is busy");
            Fields top;
            top["id"] = quoted(id);
            top["jsonrpc"] = quoted("2.0");
            top["error"] = epee_section(error, 1);
            spec.raw = epee_http_response(200, "OK", epee_section(top, 0));
            return spec;
        }
        if (request.method == "get_info") {
            DaemonShape shape;
            shape.nettype = current == 1 ? "mainnet" : "fakechain";
            shape.offline = offline.load();
            shape.height = fixture.height;
            shape.target_height = target_height.load();
            shape.top_hash = fixture.prev_hash_hex;
            spec.raw = epee_http_response(
                200, "OK", epee_result(id, official_get_info(shape)));
        } else if (request.method == "getblocktemplate") {
            spec.raw = epee_http_response(
                200, "OK",
                epee_result(id, official_block_template(fixture, template_hex,
                                                        hashing_hex)));
        } else {
            // Official daemon answers an unknown method with -32601.
            Fields error;
            error["code"] = "-32601";
            error["message"] = quoted("Method not found");
            Fields top;
            top["id"] = quoted(id);
            top["jsonrpc"] = quoted("2.0");
            top["error"] = epee_section(error, 1);
            spec.raw = epee_http_response(200, "OK", epee_section(top, 0));
        }
        return spec;
    }
};

void init_daemon(Daemon& daemon, const FixtureData& fixture_data) {
    daemon.fixture = make_template_fixture(fixture_data);
    daemon.template_hex = hex_bytes(daemon.fixture.block);
    daemon.hashing_hex = hex_bytes(daemon.fixture.hashing_blob);
}

void test_official_shape_parsing(mp_test::Runner& test, const FixtureData& fixture_data) {
    Daemon daemon;
    init_daemon(daemon, fixture_data);
    DaemonRpcLimits limits;
    const std::string id = make_rpc_request_id(1, 1, RpcOperation::get_info);

    DaemonShape shape;
    shape.nettype = "fakechain";
    shape.offline = true;
    shape.height = daemon.fixture.height;
    shape.target_height = 0;
    shape.top_hash = daemon.fixture.prev_hash_hex;
    const std::string info_body = epee_result(id, official_get_info(shape));
    // The emulator itself: CRLF newlines, sorted keys, `"key": value`.
    MP_CHECK(test, info_body.rfind("{\r\n  \"id\": \"" + id + "\",\r\n  \"jsonrpc\": \"2.0\",\r\n  \"result\": {\r\n", 0) == 0);
    GetInfoResult info;
    auto parsed = parse_get_info_response(info_body, id, limits, info);
    MP_CHECK(test, bool(parsed));
    MP_EQ_STRING(test, info.nettype, "fakechain");
    MP_CHECK(test, info.offline);
    MP_EQ(test, info.target_height, 0u);
    MP_CHECK(test, !info.mainnet && !info.testnet && !info.stagenet);
    MP_EQ_STRING(test, info.version, "3.4.1-release");

    shape.nettype = "testnet";
    shape.offline = false;
    shape.target_height = shape.height;
    parsed = parse_get_info_response(epee_result(id, official_get_info(shape)), id,
                                     limits, info);
    MP_CHECK(test, bool(parsed));
    MP_CHECK(test, info.testnet && !info.mainnet);

    // The v3.4.1 field set is exactly what the strict parser accepts: one
    // extra field (a newer/foreign daemon) is rejected, not ignored.
    auto extended = official_get_info(shape);
    extended["rpc_credits_per_hash_found"] = "0";
    parsed = parse_get_info_response(epee_result(id, extended), id, limits, info);
    MP_EQ(test, static_cast<int>(parsed.error),
          static_cast<int>(RpcError::response_unexpected_structure));
    // A missing non-optional field is rejected too.
    auto shortened = official_get_info(shape);
    shortened.erase("database_size");
    parsed = parse_get_info_response(epee_result(id, shortened), id, limits, info);
    MP_EQ(test, static_cast<int>(parsed.error),
          static_cast<int>(RpcError::response_missing_field));
    // The optional weight fields may be absent (KV_SERIALIZE_OPT).
    auto no_weights = official_get_info(shape);
    no_weights.erase("block_weight_limit");
    no_weights.erase("block_weight_median");
    parsed = parse_get_info_response(epee_result(id, no_weights), id, limits, info);
    MP_CHECK(test, bool(parsed));

    // getblocktemplate: full admission of the retained v11 template.
    const std::string template_id =
        make_rpc_request_id(1, 2, RpcOperation::get_block_template);
    GetBlockTemplateRequestParams request;
    request.wallet_address = "throwaway-public-address-for-tests";
    GetBlockTemplateResult templ;
    parsed = parse_get_block_template_response(
        epee_result(template_id,
                    official_block_template(daemon.fixture, daemon.template_hex,
                                            daemon.hashing_hex)),
        template_id, request, limits, templ);
    MP_CHECK(test, bool(parsed));
    MP_EQ(test, templ.height, daemon.fixture.height);
    MP_EQ_STRING(test, templ.prev_hash_hex, daemon.fixture.prev_hash_hex);
    // BUSY is a *result* status, not an RPC error, on the official daemon.
    parsed = parse_get_block_template_response(
        epee_result(template_id,
                    official_block_template(daemon.fixture, daemon.template_hex,
                                            daemon.hashing_hex, "BUSY")),
        template_id, request, limits, templ);
    MP_CHECK(test, !parsed);
    MP_EQ(test, static_cast<int>(parsed.error),
          static_cast<int>(RpcError::node_busy));

    // HTTP head exactly as the official epee server writes it.
    const std::string raw = epee_http_response(200, "OK", info_body);
    HttpLimits http_limits;
    const auto response = parse_http_response(
        std::span<const std::uint8_t>(
            reinterpret_cast<const std::uint8_t*>(raw.data()), raw.size()),
        http_limits);
    MP_EQ(test, static_cast<int>(response.error), static_cast<int>(HttpError::none));
    MP_EQ(test, response.value.body.size(), info_body.size());
    MP_EQ(test, response.value.head.status_code, 200);
    MP_EQ_STRING(test, response.value.head.content_type, "application/json");
}

void test_end_to_end_live_isolated(mp_test::Runner& test,
                                   const FixtureData& fixture_data) {
    Daemon daemon;
    init_daemon(daemon, fixture_data);
    daemon.offline = true;   // peerless --offline regtest daemon
    daemon.target_height = 0;
    MockSwapRpcServer server(
        [&daemon](const MockRpcRequest& request) { return daemon.respond(request); });
    Pump pump(live_config(server.port(), "fakechain", true));

    MP_CHECK(test, pump.wait_until([&] {
        const auto t = pump.telemetry();
        return t.state == DaemonSyncState::ready && t.template_available &&
               t.tip_authorized;
    }));
    const auto ready = pump.telemetry();
    MP_CHECK(test, ready.daemon_offline);
    MP_EQ_STRING(test, ready.observed_nettype, "fakechain");
    MP_EQ_STRING(test, ready.expected_nettype, "fakechain");
    MP_EQ(test, ready.nettype_mismatches, 0u);

    // Read-only by construction: the daemon only ever sees the three
    // documented read-side methods; never submitblock/submit_block, and
    // every request went to /json_rpc.
    (void)pump.wait_until([] { return false; }, 150);
    const auto requests = server.requests();
    MP_CHECK(test, requests.size() >= 2u);
    const std::set<std::string> allowed{"get_info", "getblocktemplate",
                                        "getblockheaderbyheight"};
    for (const auto& request : requests) {
        MP_CHECK(test, allowed.contains(request.method));
        MP_EQ_STRING(test, request.path, "/json_rpc");
        MP_CHECK(test, request.body.find("submit") == std::string::npos);
    }
    // The configured public address and reserve_size reach getblocktemplate.
    bool saw_template_request = false;
    for (const auto& request : requests) {
        if (request.method != "getblocktemplate") continue;
        saw_template_request = true;
        MP_CHECK(test, request.body.find("\"wallet_address\":\"throwaway-public-address-for-tests\"") !=
                           std::string::npos);
        MP_CHECK(test, request.body.find("\"reserve_size\":0") != std::string::npos);
    }
    MP_CHECK(test, saw_template_request);

    // The daemon turns out to be on another network (restarted as mainnet):
    // work and tip authority are withdrawn and stay withdrawn.
    daemon.mode = 1;
    MP_CHECK(test, pump.wait_until([&] {
        const auto t = pump.telemetry();
        return !t.tip_authorized && !t.template_available &&
               t.nettype_mismatches >= 1;
    }));
    const auto mismatched = pump.telemetry();
    MP_EQ_STRING(test, mismatched.observed_nettype, "mainnet");
    MP_CHECK(test, mismatched.last_error.find("nettype_mismatch") != std::string::npos);
    (void)pump.wait_until([] { return false; }, 150);
    MP_CHECK(test, !pump.telemetry().tip_authorized);
    MP_CHECK(test, !pump.telemetry().template_available);
    for (const auto& request : server.requests())
        MP_CHECK(test, allowed.contains(request.method));

    // Recovery once the declared network returns.
    daemon.mode = 0;
    MP_CHECK(test, pump.wait_until([&] {
        const auto t = pump.telemetry();
        return t.state == DaemonSyncState::ready && t.template_available;
    }));

    // The daemon loses its own readiness: official getblocktemplate answers
    // JSON-RPC error -9 "Core is busy". Work is withdrawn at once (not kept
    // as a "degraded" invalid template until freshness expires).
    daemon.mode = 3;
    MP_CHECK(test, pump.wait_until([&] {
        const auto t = pump.telemetry();
        return !t.template_available && t.state == DaemonSyncState::unsynchronized;
    }));
    MP_CHECK(test, pump.telemetry().invalid_templates == 0u);
    daemon.mode = 0;
    MP_CHECK(test, pump.wait_until([&] {
        const auto t = pump.telemetry();
        return t.state == DaemonSyncState::ready && t.template_available;
    }));
}

void test_auth_required_is_clear_and_bounded(mp_test::Runner& test,
                                             const FixtureData& fixture_data) {
    Daemon daemon;
    init_daemon(daemon, fixture_data);
    daemon.mode = 2; // every request answered 401 + digest challenge
    MockSwapRpcServer server(
        [&daemon](const MockRpcRequest& request) { return daemon.respond(request); });
    Pump pump(live_config(server.port(), "fakechain", true));
    MP_CHECK(test, pump.wait_until([&] {
        return pump.telemetry().last_error.find("HTTP 401") != std::string::npos;
    }));
    const auto t = pump.telemetry();
    MP_CHECK(test, t.last_error.find("--rpc-login") != std::string::npos);
    MP_CHECK(test, t.last_error.find("get_info") != std::string::npos);
    MP_CHECK(test, !t.tip_authorized);
    MP_CHECK(test, !t.template_available);
    MP_CHECK(test, t.http_errors >= 1u);
    // Failure never spins: exponential backoff caps the request rate.
    const auto before = server.request_count();
    (void)pump.wait_until([] { return false; }, 400);
    const auto after = server.request_count();
    MP_CHECK(test, after >= before && after - before <= 12u); // retry_max 80 ms -> <= ~5 in 400 ms
}

void test_unusable_daemon_is_not_polled_hot(mp_test::Runner& test,
                                            const FixtureData& fixture_data) {
    // Peerless offline daemon WITHOUT the single-node declaration: unusable,
    // and polled at the configured cadence rather than in a tight loop.
    Daemon daemon;
    init_daemon(daemon, fixture_data);
    daemon.offline = true;
    daemon.target_height = 0;
    MockSwapRpcServer server(
        [&daemon](const MockRpcRequest& request) { return daemon.respond(request); });
    auto config = live_config(server.port(), "fakechain", false);
    config.tip_poll_interval_ms = 50;
    Pump pump(config);
    // Drive the owner-loop poll for the observation window (no early exit).
    (void)pump.wait_until([] { return false; }, 500);
    const auto t = pump.telemetry();
    MP_CHECK(test, t.state == DaemonSyncState::unavailable);
    MP_CHECK(test, !t.tip_authorized && !t.template_available);
    const auto count = server.request_count();
    MP_CHECK(test, count >= 3u);
    MP_CHECK(test, count <= 16u); // ~500/50 = 10 expected; a hot loop is thousands
    for (const auto& request : server.requests())
        MP_EQ_STRING(test, request.method, "get_info");
}

} // namespace

int main(int argc, char** argv) {
    mp_test::Runner test("mp-live-isolated-wire-tests");
    try {
        if (argc < 3) throw std::invalid_argument("expected a fixture txt/block pair");
        const auto fixture = load_fixture(argv[1], argv[2]);
        test_official_shape_parsing(test, fixture);
        test_end_to_end_live_isolated(test, fixture);
        test_auth_required_is_clear_and_bounded(test, fixture);
        test_unusable_daemon_is_not_polled_hot(test, fixture);
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << error.what() << '\n';
        return 1;
    }
    return test.finish();
}
