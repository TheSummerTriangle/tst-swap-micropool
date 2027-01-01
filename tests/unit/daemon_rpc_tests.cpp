// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Swap MicroPool contributors
#include "daemon_test_support.hpp"
#include "tst/micropool/daemon_http.hpp"
#include "tst/micropool/daemon_rpc.hpp"
#include "test_support.hpp"

#include <iostream>
#include <string>
#include <vector>

using namespace tst::micropool;
using namespace mp_daemon_test;

namespace {

void test_wide_difficulty_boundaries(mp_test::Runner& test) {
    WideDifficultyFields out;
    std::string detail;
    MP_EQ(test, static_cast<int>(parse_wide_difficulty("2", "0", "0x2", out, detail)),
          static_cast<int>(RpcError::none));
    MP_CHECK(test, out.value == UInt128::from_u64(2));
    MP_EQ_STRING(test, format_wide_difficulty_hex(out.value), "0x2");

    // 2^53 boundary: no floating-point rounding.
    const std::string two53 = "9007199254740992";
    MP_EQ(test,
          static_cast<int>(parse_wide_difficulty(two53, "0", "0x20000000000000",
                                                 out, detail)),
          static_cast<int>(RpcError::none));
    MP_EQ_STRING(test, format_uint128_decimal(out.value), two53);
    MP_EQ_STRING(test, format_wide_difficulty_hex(out.value), "0x20000000000000");

    // 2^64 boundary crosses low/high limb.
    const std::string two64 = "18446744073709551616";
    MP_EQ(test,
          static_cast<int>(parse_wide_difficulty("0", "1", "0x10000000000000000",
                                                 out, detail)),
          static_cast<int>(RpcError::none));
    MP_EQ_STRING(test, format_uint128_decimal(out.value), two64);
    MP_EQ(test, out.value.words[2], 1u);

    // Maximum unsigned 128-bit value.
    const std::string max128 = "340282366920938463463374607431768211455";
    MP_EQ(test,
          static_cast<int>(parse_wide_difficulty("18446744073709551615",
                                                 "18446744073709551615",
                                                 "0xffffffffffffffffffffffffffffffff",
                                                 out, detail)),
          static_cast<int>(RpcError::none));
    MP_EQ_STRING(test, format_uint128_decimal(out.value), max128);
    MP_EQ(test, out.value.words[0], 0xffffffffu);
    MP_EQ(test, out.value.words[1], 0xffffffffu);
    MP_EQ(test, out.value.words[2], 0xffffffffu);
    MP_EQ(test, out.value.words[3], 0xffffffffu);

    // Zero, overflow, inconsistency and non-canonical representations.
    MP_EQ(test, static_cast<int>(parse_wide_difficulty("0", "0", "0x0", out, detail)),
          static_cast<int>(RpcError::difficulty_zero));
    MP_EQ(test, static_cast<int>(parse_wide_difficulty("1", "0", "0x1",
                                                       out, detail)),
          static_cast<int>(RpcError::none));
    MP_EQ(test, static_cast<int>(parse_wide_difficulty("2", "0", "0x3", out, detail)),
          static_cast<int>(RpcError::difficulty_inconsistent));
    MP_EQ(test, static_cast<int>(parse_wide_difficulty("0", "1", "0xffffffffffffffff",
                                                       out, detail)),
          static_cast<int>(RpcError::difficulty_inconsistent));
    MP_EQ(test, static_cast<int>(parse_wide_difficulty("1", "0",
                                                       "0x100000000000000000000000000000000",
                                                       out, detail)),
          static_cast<int>(RpcError::difficulty_overflow));
    MP_EQ(test, static_cast<int>(parse_wide_difficulty("2", "0", "0x02", out, detail)),
          static_cast<int>(RpcError::difficulty_inconsistent));
    MP_EQ(test, static_cast<int>(parse_wide_difficulty("2", "0", "0X2", out, detail)),
          static_cast<int>(RpcError::difficulty_inconsistent));
    MP_EQ(test, static_cast<int>(parse_wide_difficulty("10", "0", "0xa", out, detail)),
          static_cast<int>(RpcError::none));
    MP_EQ(test, static_cast<int>(parse_wide_difficulty("1", "0", "0xa", out, detail)),
          static_cast<int>(RpcError::difficulty_inconsistent));
    MP_EQ(test, static_cast<int>(parse_wide_difficulty("2", "0", "2", out, detail)),
          static_cast<int>(RpcError::difficulty_inconsistent));
    MP_EQ(test, static_cast<int>(parse_wide_difficulty("2", "0", "0x2.0", out, detail)),
          static_cast<int>(RpcError::difficulty_inconsistent));
    MP_EQ(test, static_cast<int>(parse_wide_difficulty("", "0", "0x2", out, detail)),
          static_cast<int>(RpcError::difficulty_inconsistent));
    MP_EQ(test, static_cast<int>(parse_wide_difficulty("02", "0", "0x2", out, detail)),
          static_cast<int>(RpcError::difficulty_inconsistent));
    MP_EQ(test, static_cast<int>(parse_wide_difficulty("18446744073709551616", "0",
                                                       "0x10000000000000000",
                                                       out, detail)),
          static_cast<int>(RpcError::difficulty_overflow));
    MP_EQ(test, static_cast<int>(parse_wide_difficulty("-1", "0", "0x1", out, detail)),
          static_cast<int>(RpcError::difficulty_inconsistent));

    // Formatting preserves exact values for all word boundaries.
    UInt128 value{{0x89abcdefu, 0x01234567u, 0xfedcba98u, 0x76543210u}};
    const auto hex = format_wide_difficulty_hex(value);
    MP_EQ_STRING(test, hex, "0x76543210fedcba980123456789abcdef");
    WideDifficultyFields fields;
    MP_EQ(test, static_cast<int>(parse_wide_difficulty_fields(
                      "0x1", 1, 0, fields, detail)),
          static_cast<int>(RpcError::none));
    MP_EQ_STRING(test, format_uint128_decimal(fields.value), "1");
}

void test_http_parser_bounds(mp_test::Runner& test) {
    HttpLimits limits;
    const std::string good_body = "{\"ok\":true}";
    const auto good = http_response(200, good_body);
    const auto parsed = parse_http_response(
        std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(good.data()),
                                      good.size()),
        limits);
    MP_CHECK(test, bool(parsed));
    MP_EQ(test, parsed.value.head.status_code, 200);
    MP_EQ_STRING(test, parsed.value.head.content_type, "application/json");
    MP_EQ(test, parsed.value.body.size(), good_body.size());

    auto check_error = [&](const std::string& raw, HttpError expected) {
        const auto result = parse_http_response(
            std::span<const std::uint8_t>(
                reinterpret_cast<const std::uint8_t*>(raw.data()), raw.size()),
            limits);
        MP_EQ(test, static_cast<int>(result.error), static_cast<int>(expected));
    };
    check_error(http_response(500, good_body), HttpError::status_not_200);
    check_error("HTTP/1.1 200 OK\r\nContent-Length: 2\r\n"
                "Content-Length: 2\r\nContent-Type: application/json\r\n\r\n{}",
                HttpError::duplicate_content_length);
    check_error("HTTP/1.1 200 OK\r\nContent-Type: application/json\r\n\r\n{}",
                HttpError::missing_content_length);
    check_error("HTTP/1.1 200 OK\r\nContent-Length: 2\r\nContent-Type: application/json\r\n"
                "Transfer-Encoding: chunked\r\n\r\n{}",
                HttpError::unsupported_transfer_encoding);
    check_error("HTTP/1.1 200 OK\r\nContent-Length: 2\r\nContent-Type: application/json\r\n"
                "Content-Encoding: gzip\r\n\r\n{}",
                HttpError::unsupported_content_encoding);
    check_error(http_response(200, good_body, {}, "text/html"),
                HttpError::unsupported_content_type);
    check_error("HTTP/1.1 200 OK\r\nContent-Type: application/json\r\n"
                "Content-Length: 10\r\n\r\n{}",
                HttpError::truncated_body);
    check_error("HTTP/1.1 200 OK\r\nContent-Type: application/json\r\n"
                "Content-Length: 2\r\n\r\n{}trailing",
                HttpError::malformed_response);
    check_error("HTTP/1.1 200 OK\r\nContent-Type: application/json\r\n"
                "Content-Length: 99999999\r\n\r\n{}",
                HttpError::body_too_large);
    check_error("HTTP/2.0 200 OK\r\nContent-Type: application/json\r\n"
                "Content-Length: 2\r\n\r\n{}",
                HttpError::unsupported_http_version);
    check_error("HTTP/1.1 200 OK\r\nContent-Type: application/json; charset=utf-8\r\n"
                "Content-Length: 2\r\n\r\n{}",
                HttpError::none);
    check_error("HTTP/1.1 200 OK\r\nContent-Type: application/json\r\n"
                "X-Pad: " + std::string(20000, 'a') + "\r\nContent-Length: 2\r\n\r\n{}",
                HttpError::header_too_large);

    HttpLimits tiny;
    tiny.max_header_bytes = 64;
    auto tiny_parsed = parse_http_head(
        std::span<const std::uint8_t>(
            reinterpret_cast<const std::uint8_t*>(good.data()),
            good.find("\r\n\r\n")),
        tiny);
    MP_EQ(test, static_cast<int>(tiny_parsed.error),
          static_cast<int>(HttpError::header_too_large));
    (void)limits;
}

void test_request_builders(mp_test::Runner& test) {
    const auto id = make_rpc_request_id(7, 3, RpcOperation::get_block_template);
    MP_EQ_STRING(test, id, "mp004-7-3-t");
    const auto info = build_get_info_request("r1");
    MP_CHECK(test, info.find("\"method\":\"get_info\"") != std::string::npos);
    MP_CHECK(test, info.find("\"client\":\"\"") != std::string::npos);
    GetBlockTemplateRequestParams params;
    params.reserve_size = 4;
    params.wallet_address = "mock-wallet-address";
    const auto templ = build_get_block_template_request("r2", params);
    MP_CHECK(test, templ.find("\"reserve_size\":4") != std::string::npos);
    MP_CHECK(test, templ.find("\"wallet_address\":\"mock-wallet-address\"") !=
                       std::string::npos);
    const auto header = build_get_block_header_by_height_request("r3", 16276121);
    MP_CHECK(test, header.find("\"height\":16276121") != std::string::npos);
    const auto by_hash = build_get_block_header_by_hash_request("r4", std::string(64, 'a'));
    MP_CHECK(test, by_hash.find(std::string(64, 'a')) != std::string::npos);
}

void test_get_info_parsing(mp_test::Runner& test) {
    DaemonRpcLimits limits;
    const auto id = make_rpc_request_id(1, 1, RpcOperation::get_info);
    GetInfoResult parsed;
    const auto good = jsonrpc_result(
        "\"" + id + "\"",
        get_info_result_json(16276122, std::string(64, 'a')));
    auto result = parse_get_info_response(good, id, limits, parsed);
    MP_CHECK(test, bool(result));
    MP_EQ(test, parsed.height, 16276122u);
    MP_EQ(test, parsed.target_height, 16276122u);
    MP_CHECK(test, parsed.difficulty == UInt128::from_u64(2));
    MP_CHECK(test, parsed.top_block_hash_hex == std::string(64, 'a'));
    MP_CHECK(test, !parsed.offline && parsed.mainnet);
    MP_EQ(test, parsed.outgoing_connections_count, 4u);
    MP_EQ(test, parsed.incoming_connections_count, 0u);
    {
        const auto observed = jsonrpc_result(
            "\"" + id + "\"",
            get_info_result_json(16320797, std::string(64, 'b'), 8, 0, false,
                                 0, "mainnet", 1, 0, true));
        GetInfoResult zero_target;
        MP_CHECK(test, bool(parse_get_info_response(observed, id, limits, zero_target)));
        MP_EQ(test, zero_target.height, 16320797u);
        MP_EQ(test, zero_target.target_height, 0u);
        MP_EQ(test, zero_target.outgoing_connections_count, 1u);
        MP_CHECK(test, daemon_status_synchronized(zero_target, false));
        zero_target.outgoing_connections_count = 0;
        MP_CHECK(test, !daemon_status_synchronized(zero_target, false));
        MP_CHECK(test, daemon_status_synchronized(zero_target, true));
        MP_CHECK(test, classify_daemon_status(zero_target, false) ==
                           DaemonStatusCategory::missing_peers);
        MP_CHECK(test, classify_daemon_status(zero_target, true) ==
                           DaemonStatusCategory::synchronized);
        zero_target.incoming_connections_count = 1;
        MP_CHECK(test, classify_daemon_status(zero_target, false) ==
                           DaemonStatusCategory::synchronized);
        GetInfoResult syncing = zero_target;
        syncing.target_height = syncing.height + 5;
        MP_CHECK(test, classify_daemon_status(syncing, false) ==
                           DaemonStatusCategory::synchronizing);
        // A reached positive target still requires a live peer for normal
        // connected-network mining, independently of target_height.
        GetInfoResult reached_peerless = syncing;
        reached_peerless.target_height = reached_peerless.height;
        reached_peerless.outgoing_connections_count = 0;
        reached_peerless.incoming_connections_count = 0;
        MP_CHECK(test, !daemon_status_synchronized(reached_peerless, false));
        MP_CHECK(test, classify_daemon_status(reached_peerless, false) ==
                           DaemonStatusCategory::missing_peers);
        MP_CHECK(test, daemon_status_synchronized(reached_peerless, true));
        MP_CHECK(test, classify_daemon_status(reached_peerless, true) ==
                           DaemonStatusCategory::synchronized);
        reached_peerless.outgoing_connections_count = 1;
        MP_CHECK(test, daemon_status_synchronized(reached_peerless, false));
        MP_CHECK(test, classify_daemon_status(reached_peerless, false) ==
                           DaemonStatusCategory::synchronized);
        GetInfoResult offline = syncing;
        offline.offline = true;
        MP_CHECK(test, classify_daemon_status(offline, false) ==
                           DaemonStatusCategory::daemon_unavailable);
        MP_CHECK(test, classify_daemon_status(offline, true) ==
                           DaemonStatusCategory::synchronizing);
    }

    // Numeric/string ID distinction and exact correlation.
    const auto numeric = "{\"jsonrpc\":\"2.0\",\"id\":5,\"result\":" +
                         get_info_result_json(1, std::string(64, 'b')) + "}";
    result = parse_get_info_response(numeric, "5", limits, parsed);
    MP_EQ(test, static_cast<int>(result.error),
          static_cast<int>(RpcError::response_id_mismatch));
    result = parse_get_info_response(good, "other", limits, parsed);
    MP_EQ(test, static_cast<int>(result.error),
          static_cast<int>(RpcError::response_id_mismatch));

    auto mutate = [&](std::string body, RpcError expected) {
        GetInfoResult out;
        const auto parsed_result = parse_get_info_response(body, id, limits, out);
        MP_EQ(test, static_cast<int>(parsed_result.error),
              static_cast<int>(expected));
    };
    mutate("{\"jsonrpc\":\"1.0\",\"id\":\"" + id + "\",\"result\":{}}",
           RpcError::jsonrpc_invalid);
    mutate("{\"id\":\"" + id + "\",\"result\":{}}", RpcError::response_missing_field);
    mutate("{\"jsonrpc\":\"2.0\",\"id\":\"" + id + "\",\"result\":{},\"error\":null}",
           RpcError::response_unexpected_structure);
    mutate(jsonrpc_error("\"" + id + "\"", -9, "Core is busy"), RpcError::rpc_error);
    {
        GetInfoResult out;
        const auto err = parse_get_info_response(
            jsonrpc_error("\"" + id + "\"", -9, "Core is busy"), id, limits, out);
        MP_EQ(test, err.rpc_error_code, -9);
    }
    mutate("{\"jsonrpc\":\"2.0\",\"id\":\"" + id + "\",\"result\":{\"status\":\"OK\","
           "\"status\":\"OK\"}}", RpcError::json_duplicate_key);
    mutate("{\"jsonrpc\":\"2.0\",\"id\":\"" + id + "\",\"result\":{\"status\":\"OK\","
           "\"unexpected\":1}}", RpcError::response_unexpected_structure);
    mutate("{\"jsonrpc\":\"2.0\",\"id\":\"" + id + "\",\"result\":[]}",
           RpcError::response_field_type);
    mutate("not json", RpcError::json_malformed);
    mutate("{\"jsonrpc\":\"2.0\",\"id\":\"" + id + "\",\"result\":{\"status\":\"OK\"}}",
           RpcError::response_missing_field);

    // Difficulty consistency/zero/untrusted/offline/statuses in response.
    auto replace = [](std::string body, std::string_view from, std::string_view to) {
        const auto pos = body.find(from);
        if (pos != std::string::npos) body.replace(pos, from.size(), to);
        return body;
    };
    std::string base = jsonrpc_result("\"" + id + "\"",
                                      get_info_result_json(10, std::string(64, 'c')));
    mutate(replace(base, "\"wide_difficulty\":\"0x2\"",
                   "\"wide_difficulty\":\"0x3\""),
           RpcError::difficulty_inconsistent);
    mutate(replace(base, "\"difficulty\":2", "\"difficulty\":0"),
           RpcError::difficulty_zero);
    mutate(replace(base, "\"wide_difficulty\":\"0x2\"",
                   "\"wide_difficulty\":\"0x0\""),
           RpcError::difficulty_inconsistent);
    mutate(replace(base, "\"untrusted\":false", "\"untrusted\":true"),
           RpcError::untrusted_response);
    mutate(replace(base, "\"status\":\"OK\"", "\"status\":\"BUSY\""),
           RpcError::node_busy);
    mutate(replace(base, "\"status\":\"OK\"", "\"status\":\"ERROR\""),
           RpcError::status_not_ok);
    mutate(replace(base, "\"difficulty\":2", "\"difficulty\":\"2\""),
           RpcError::response_field_type);
    mutate(replace(base, "\"difficulty\":2", "\"difficulty\":2.0"),
           RpcError::response_field_bounds);
    mutate(replace(base, "\"top_block_hash\":\"" + std::string(64, 'c') + "\"",
                   "\"top_block_hash\":\"" + std::string(64, 'C') + "\""),
           RpcError::invalid_hash_hex);

    // Offline is a valid status indicator for the bridge policy layer.
    {
        GetInfoResult offline;
        const auto body = jsonrpc_result(
            "\"" + id + "\"",
            get_info_result_json(10, std::string(64, 'd'), 2, 0, true));
        const auto ok = parse_get_info_response(body, id, limits, offline);
        MP_CHECK(test, bool(ok));
        MP_CHECK(test, offline.offline);
    }

    // Wide difficulty exact boundary values inside JSON response.
    {
        const std::string top64 = "18446744073709551616"; // 2^64
        std::string body = jsonrpc_result(
            "\"" + id + "\"",
            get_info_result_json(10, std::string(64, 'e')));
        body = replace(body, "\"difficulty\":2", "\"difficulty\":0");
        body = replace(body, "\"difficulty_top64\":0", "\"difficulty_top64\":1");
        body = replace(body, "\"wide_difficulty\":\"0x2\"",
                       "\"wide_difficulty\":\"0x10000000000000000\"");
        GetInfoResult wide;
        const auto ok = parse_get_info_response(body, id, limits, wide);
        MP_CHECK(test, bool(ok));
        MP_EQ_STRING(test, format_uint128_decimal(wide.difficulty), top64);

        std::string max_body = jsonrpc_result(
            "\"" + id + "\"",
            get_info_result_json(10, std::string(64, 'f')));
        max_body = replace(max_body, "\"difficulty\":2",
                           "\"difficulty\":18446744073709551615");
        max_body = replace(max_body, "\"difficulty_top64\":0",
                           "\"difficulty_top64\":18446744073709551615");
        max_body = replace(max_body,
                           "\"wide_difficulty\":\"0x2\"",
                           "\"wide_difficulty\":\"0xffffffffffffffffffffffffffffffff\"");
        GetInfoResult max_result;
        const auto max_ok = parse_get_info_response(max_body, id, limits, max_result);
        MP_CHECK(test, bool(max_ok));
        MP_EQ_STRING(test, format_uint128_decimal(max_result.difficulty),
                     "340282366920938463463374607431768211455");
        std::string overflow_body = replace(max_body,
            "\"wide_difficulty\":\"0xffffffffffffffffffffffffffffffff\"",
            "\"wide_difficulty\":\"0x1ffffffffffffffffffffffffffffffff\"");
        mutate(overflow_body, RpcError::difficulty_overflow);
    }
}

void test_template_and_header_parsing(mp_test::Runner& test, const FixtureData& fixture) {
    DaemonRpcLimits limits;
    const auto templ_fixture = make_template_fixture(fixture);
    const auto id = make_rpc_request_id(1, 2, RpcOperation::get_block_template);
    GetBlockTemplateRequestParams request;
    request.wallet_address = "mock-wallet-address";
    const auto body = jsonrpc_result(
        "\"" + id + "\"",
        block_template_result_json(templ_fixture.height, templ_fixture.prev_hash_hex,
                                   hex_bytes(templ_fixture.block),
                                   hex_bytes(templ_fixture.hashing_blob)));
    GetBlockTemplateResult parsed;
    auto result = parse_get_block_template_response(body, id, request, limits, parsed);
    MP_CHECK(test, bool(result));
    MP_CHECK(test, parsed.snapshot != nullptr);
    if (parsed.snapshot) {
        MP_CHECK(test, parsed.snapshot->validated());
        MP_EQ(test, parsed.snapshot->height(), templ_fixture.height);
        MP_CHECK(test, parsed.snapshot->previous_hash() == templ_fixture.prev_hash);
    }
    MP_EQ(test, parsed.height, templ_fixture.height);
    MP_EQ(test, parsed.seed_height, 0u);
    MP_CHECK(test, parsed.template_id.rfind("swapd-", 0) == 0);

    auto mutate = [&](std::string mutated, RpcError expected) {
        GetBlockTemplateResult out;
        const auto err = parse_get_block_template_response(mutated, id, request,
                                                           limits, out);
        MP_EQ(test, static_cast<int>(err.error), static_cast<int>(expected));
    };
    auto replace = [](std::string text, std::string_view from, std::string_view to) {
        const auto pos = text.find(from);
        if (pos != std::string::npos) text.replace(pos, from.size(), to);
        return text;
    };
    // Mismatched hashing blob fails full template admission.
    Bytes bad_hashing = templ_fixture.hashing_blob;
    bad_hashing[0] ^= 0x55;
    mutate(jsonrpc_result("\"" + id + "\"",
                          block_template_result_json(
                              templ_fixture.height, templ_fixture.prev_hash_hex,
                              hex_bytes(templ_fixture.block), hex_bytes(bad_hashing))),
           RpcError::template_validation_failed);
    mutate(replace(body, "\"status\":\"OK\"", "\"status\":\"BUSY\""),
           RpcError::node_busy);
    // Official v3.4.1: an unsynchronized core answers getblocktemplate with
    // JSON-RPC error -9 "Core is busy" (core_rpc_server.cpp on_getblocktemplate),
    // which must classify as core-busy, not as a generic RPC error.
    mutate(jsonrpc_error("\"" + id + "\"", -9, "Core is busy"), RpcError::node_busy);
    {
        GetBlockTemplateResult out;
        const auto busy = parse_get_block_template_response(
            jsonrpc_error("\"" + id + "\"", -9, "Core is busy"), id, request, limits, out);
        MP_EQ(test, busy.rpc_error_code, -9);
    }
    // Other daemon errors stay generic rpc_error (wrong address -4, etc.).
    mutate(jsonrpc_error("\"" + id + "\"", -4, "Failed to parse wallet address"),
           RpcError::rpc_error);
    mutate(jsonrpc_error("\"" + id + "\"", -12, "Mining to subaddress is not supported yet"),
           RpcError::rpc_error);
    mutate(replace(body, "\"status\":\"OK\"", "\"status\":\"ERROR\""),
           RpcError::status_not_ok);
    mutate(replace(body, "\"untrusted\":false", "\"untrusted\":true"),
           RpcError::untrusted_response);
    mutate(replace(body, "\"difficulty\":2", "\"difficulty\":0"),
           RpcError::difficulty_zero);
    mutate(replace(body, "\"wide_difficulty\":\"0x2\"",
                   "\"wide_difficulty\":\"0x3\""),
           RpcError::difficulty_inconsistent);
    mutate(replace(body, "\"height\":" + std::to_string(templ_fixture.height),
                   "\"height\":0"),
           RpcError::response_field_bounds);
    mutate(replace(body, "\"reserved_offset\":0", "\"reserved_offset\":99999999"),
           RpcError::response_field_bounds);
    mutate(replace(body, "\"blockhashing_blob\":\"" +
                             hex_bytes(templ_fixture.hashing_blob) + "\"",
                   "\"blockhashing_blob\":\"zz\""),
           RpcError::invalid_blob_hex);
    mutate(replace(body, "\"prev_hash\":\"" + templ_fixture.prev_hash_hex + "\"",
                   "\"prev_hash\":\"" + std::string(64, 'A') + "\""),
           RpcError::invalid_hash_hex);
    mutate(jsonrpc_error("\"" + id + "\"", -5, "Internal error"),
           RpcError::rpc_error);
    mutate("{\"jsonrpc\":\"2.0\",\"id\":\"" + id + "\",\"result\":{\"status\":\"OK\"}}",
           RpcError::response_missing_field);
    mutate(std::string("{\"a\":1}"), RpcError::response_unexpected_structure);
    // Duplicate JSON key and deep nesting bounds.
    mutate(replace(body, "\"seed_height\":0", "\"seed_height\":0,\"seed_height\":0"),
           RpcError::json_duplicate_key);
    {
        std::string deep = "{\"jsonrpc\":\"2.0\",\"id\":\"" + id + "\",\"result\":";
        for (int i = 0; i < 40; ++i) deep += "[";
        for (int i = 0; i < 40; ++i) deep += "]";
        deep += "}";
        mutate(deep, RpcError::json_bounds);
    }

    // Header query parsing and strict validation.
    const auto hid = make_rpc_request_id(1, 3, RpcOperation::get_block_header_by_height);
    const std::string hash_hex(64, '1');
    const std::string prev_hex(64, '2');
    const auto header_body = jsonrpc_result(
        "\"" + hid + "\"",
        block_header_result_json("", templ_fixture.height - 1, hash_hex, prev_hex));
    BlockHeaderResult header;
    auto header_result = parse_get_block_header_response(header_body, hid, limits, header);
    MP_CHECK(test, bool(header_result));
    if (header_result) {
        MP_EQ(test, header.height, templ_fixture.height - 1);
        MP_EQ_STRING(test, header.hash_hex, hash_hex);
        MP_EQ_STRING(test, header.prev_hash_hex, prev_hex);
        MP_CHECK(test, !header.orphan_status);
    }
    auto header_mutate = [&](std::string mutated, RpcError expected) {
        BlockHeaderResult out;
        const auto err = parse_get_block_header_response(mutated, hid, limits, out);
        MP_EQ(test, static_cast<int>(err.error), static_cast<int>(expected));
    };
    header_mutate(replace(header_body, "\"orphan_status\":false",
                          "\"orphan_status\":true"), RpcError::none);
    header_mutate(replace(header_body, "\"hash\":\"" + hash_hex + "\"",
                          "\"hash\":\"abc\""), RpcError::invalid_hash_hex);
    header_mutate(replace(header_body, "\"status\":\"OK\"", "\"status\":\"BUSY\""),
                  RpcError::node_busy);
    header_mutate(replace(header_body, "\"block_headers\":[]",
                          "\"block_headers\":[{}]"),
                  RpcError::response_unexpected_structure);
    header_mutate(replace(header_body, "\"unexpected\":1", ""), RpcError::none);
    (void)replace;
}

} // namespace

int main(int argc, char** argv) {
    mp_test::Runner test("mp-daemon-rpc-tests");
    try {
        if (argc < 3) throw std::invalid_argument("expected fixture txt and block");
        const auto fixture = load_fixture(argv[1], argv[2]);
        test_wide_difficulty_boundaries(test);
        test_http_parser_bounds(test);
        test_request_builders(test);
        test_get_info_parsing(test);
        test_template_and_header_parsing(test, fixture);
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << error.what() << '\n';
        return 1;
    }
    return test.finish();
}
