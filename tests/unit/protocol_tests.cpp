// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Swap MicroPool contributors
#include "tst/micropool/jobs.hpp"
#include "tst/micropool/protocol.hpp"
#include "test_support.hpp"

#include <fstream>
#include <limits>
#include <sstream>
#include <stdexcept>
#include <string>
#include <variant>
#include <vector>

using namespace tst::micropool;

namespace {

const WireRequest* as_request(const RequestParseResult& result) {
    return std::get_if<WireRequest>(&result);
}

ProtocolError error_of(const RequestParseResult& result) {
    if (const auto* error = std::get_if<ParseError>(&result)) return error->code;
    return ProtocolError::none;
}

std::string pow_array(std::string_view value) {
    std::string out = "[";
    for (std::size_t i = 0; i < swap_edges; ++i) {
        if (i != 0) out += ',';
        out += value;
    }
    out += ']';
    return out;
}

std::string submit_frame(std::string_view fields) {
    return "{\"jsonrpc\":\"2.0\",\"id\":\"9\",\"method\":\"submit\",\"params\":{" +
           std::string(fields) + "}}";
}

} // namespace

int main(int argc, char** argv) {
    mp_test::Runner test("mp-protocol-tests");

    {
        const auto result = parse_request(
            "{\"jsonrpc\":\"2.0\",\"id\":\"1\",\"method\":\"login\","
            "\"params\":{\"login\":\"worker.100\",\"pass\":\"rig\",\"agent\":\"TST/Swap\"}}");
        const auto* request = as_request(result);
        MP_CHECK(test, request != nullptr);
        if (request != nullptr) {
            MP_CHECK(test, request->id == (WireId{false, "1"}));
            MP_CHECK(test, request->method == Method::login);
            const auto& params = std::get<LoginParams>(request->params);
            MP_EQ_STRING(test, params.raw_login, "worker.100");
            MP_EQ_STRING(test, params.login, "worker");
            MP_EQ_STRING(test, params.pass, "rig");
            MP_EQ_STRING(test, params.agent, "TST/Swap");
            MP_CHECK(test, params.fixed_difficulty);
            MP_EQ_STRING(test, format_uint128_decimal(params.difficulty), "100");
        }
    }

    {
        const auto result = parse_request(
            "{\"id\":7,\"method\":\"login\",\"params\":{\"login\":\"alice\"}}");
        const auto* request = as_request(result);
        MP_CHECK(test, request != nullptr);
        if (request != nullptr) {
            MP_CHECK(test, request->id == (WireId{true, "7"}));
            const auto& params = std::get<LoginParams>(request->params);
            MP_EQ_STRING(test, params.login, "alice");
            MP_CHECK(test, !params.fixed_difficulty);
            MP_EQ_STRING(test, format_uint128_decimal(params.difficulty), "1");
            MP_EQ_STRING(test, params.pass, "");
            MP_EQ_STRING(test, params.agent, "");
        }
    }

    {
        const auto large = parse_request(
            "{\"id\":\"1\",\"method\":\"login\",\"params\":{\"login\":\"w."
            "340282366920938463463374607431768211455\"}}");
        const auto* request = as_request(large);
        MP_CHECK(test, request != nullptr);
        if (request != nullptr) {
            const auto& params = std::get<LoginParams>(request->params);
            MP_CHECK(test, params.fixed_difficulty);
            MP_EQ_STRING(test, format_uint128_decimal(params.difficulty),
                         "340282366920938463463374607431768211455");
        }
    }

    {
        MP_CHECK(test,
                 error_of(parse_request(
                     "{\"id\":\"1\",\"method\":\"login\",\"params\":{\"login\":\".1\"}}")) ==
                     ProtocolError::invalid_login);
        MP_CHECK(test,
                 error_of(parse_request(
                     "{\"id\":\"1\",\"method\":\"login\",\"params\":{\"login\":\"w.\"}}")) ==
                     ProtocolError::invalid_login);
        MP_CHECK(test,
                 error_of(parse_request(
                     "{\"id\":\"1\",\"method\":\"login\",\"params\":{\"login\":\"w.0\"}}")) ==
                     ProtocolError::invalid_difficulty);
        MP_CHECK(test,
                 error_of(parse_request(
                     "{\"id\":\"1\",\"method\":\"login\",\"params\":{\"login\":\"w.1.5\"}}")) ==
                     ProtocolError::invalid_difficulty);
        MP_CHECK(test,
                 error_of(parse_request(
                     "{\"id\":\"1\",\"method\":\"login\",\"params\":{\"login\":\"w.1e3\"}}")) ==
                     ProtocolError::invalid_difficulty);
        MP_CHECK(test,
                 error_of(parse_request(
                     "{\"id\":\"1\",\"method\":\"login\",\"params\":{\"login\":\"w."
                     "340282366920938463463374607431768211456\"}}")) ==
                     ProtocolError::invalid_difficulty);
        MP_CHECK(test,
                 error_of(parse_request(
                     "{\"id\":\"1\",\"method\":\"login\",\"params\":{\"login\":\"w."
                     "0000000000000000000000000000000000000001\"}}")) ==
                     ProtocolError::invalid_difficulty);
        MP_CHECK(test,
                 error_of(parse_request(
                     "{\"id\":\"1\",\"method\":\"login\",\"params\":{\"login\":\"\"}}")) ==
                     ProtocolError::invalid_login);
        MP_CHECK(test,
                 error_of(parse_request(
                     "{\"id\":\"1\",\"method\":\"login\",\"params\":{}}")) ==
                     ProtocolError::missing_field);
        MP_CHECK(test,
                 error_of(parse_request(
                     "{\"id\":\"1\",\"method\":\"login\",\"params\":{\"login\":\"a\\u0001\"}}")) ==
                     ProtocolError::invalid_login);
        MP_CHECK(test,
                 error_of(parse_request(
                     "{\"id\":\"1\",\"method\":\"login\",\"params\":{\"login\":\"a\",\"pass\":null}}")) ==
                     ProtocolError::invalid_field_type);
        MP_CHECK(test,
                 error_of(parse_request(
                     "{\"id\":\"1\",\"method\":\"login\",\"params\":{\"login\":\"a\",\"agent\":7}}")) ==
                     ProtocolError::invalid_field_type);
        MP_CHECK(test,
                 error_of(parse_request("{\"id\":\"1\",\"method\":\"login\",\"params\":[]}")) ==
                     ProtocolError::invalid_params);
        MP_CHECK(test,
                 error_of(parse_request("{\"id\":\"1\",\"method\":\"login\"}")) ==
                     ProtocolError::missing_field);
        std::string long_login = "{\"id\":\"1\",\"method\":\"login\",\"params\":{\"login\":\"";
        long_login += std::string(max_login_bytes + 1, 'a');
        long_login += "\"}}";
        MP_CHECK(test, error_of(parse_request(long_login)) == ProtocolError::invalid_login);
    }

    {
        const auto result = parse_request("{\"id\":2,\"method\":\"getjobtemplate\"}");
        const auto* request = as_request(result);
        MP_CHECK(test, request != nullptr);
        if (request != nullptr) MP_CHECK(test, request->method == Method::getjobtemplate);
        MP_CHECK(test, as_request(parse_request(
                         "{\"id\":\"2\",\"method\":\"getjobtemplate\",\"params\":{}}")) != nullptr);
        MP_CHECK(test, error_of(parse_request(
                         "{\"id\":\"2\",\"method\":\"getjobtemplate\",\"params\":null}")) ==
                         ProtocolError::invalid_params);
        MP_CHECK(test, error_of(parse_request(
                         "{\"id\":\"2\",\"method\":\"getjobtemplate\",\"params\":[]}")) ==
                         ProtocolError::invalid_params);
    }

    {
        const auto result = parse_request(
            "{\"jsonrpc\":\"2.0\",\"id\":\"3\",\"method\":\"submit\",\"params\":{"
            "\"height\":16276148,\"job_id\":\"1199556709\",\"edge_bits\":29,"
            "\"nonce\":4294967295,\"pow\":" + pow_array("0") + "}}");
        const auto* request = as_request(result);
        MP_CHECK(test, request != nullptr);
        if (request != nullptr) {
            MP_CHECK(test, request->method == Method::submit);
            const auto& params = std::get<SubmitParams>(request->params);
            MP_EQ(test, params.height, 16276148u);
            MP_CHECK(test, params.job_id == (WireId{false, "1199556709"}));
            MP_EQ(test, params.nonce, 4294967295u);
            MP_EQ(test, params.proof[0], 0u);
            MP_EQ(test, params.proof[31], 0u);
            MP_CHECK(test, params.has_edge_bits);
            MP_EQ(test, params.edge_bits, 29u);
        }
    }

    {
        const auto result = parse_request(submit_frame(
            "\"height\":\"42\",\"job_id\":123,\"nonce\":\"7\",\"pow\":" +
            pow_array("536870911")));
        const auto* request = as_request(result);
        MP_CHECK(test, request != nullptr);
        if (request != nullptr) {
            const auto& params = std::get<SubmitParams>(request->params);
            MP_EQ(test, params.height, 42u);
            MP_CHECK(test, params.job_id == (WireId{true, "123"}));
            MP_EQ(test, params.nonce, 7u);
            MP_CHECK(test, !params.has_edge_bits);
            MP_EQ(test, params.edge_bits, 29u);
            MP_EQ(test, params.proof[0], 536870911u);
            MP_EQ(test, params.proof[31], 536870911u);
        }
        const auto string_edges = parse_request(submit_frame(
            "\"height\":1,\"job_id\":1,\"nonce\":1,\"pow\":" + pow_array("\"5\"")));
        MP_CHECK(test, as_request(string_edges) != nullptr);
    }

    {
        const std::string base = "\"height\":1,\"job_id\":\"j\",\"nonce\":1,\"pow\":";
        MP_CHECK(test, error_of(parse_request(submit_frame(base + pow_array("536870912")))) ==
                             ProtocolError::invalid_proof);
        MP_CHECK(test, error_of(parse_request(submit_frame(base + pow_array("-1")))) ==
                             ProtocolError::invalid_proof);
        MP_CHECK(test, error_of(parse_request(submit_frame(base + pow_array("1.0")))) ==
                             ProtocolError::invalid_proof);
        MP_CHECK(test, error_of(parse_request(submit_frame(base + pow_array("true")))) ==
                             ProtocolError::invalid_proof);
        std::string short_pow = "[";
        for (std::size_t i = 0; i < 31; ++i) short_pow += i == 0 ? "0" : ",0";
        short_pow += ']';
        MP_CHECK(test, error_of(parse_request(submit_frame(base + short_pow))) ==
                             ProtocolError::invalid_proof);
        std::string long_pow = pow_array("0");
        long_pow.insert(long_pow.size() - 1, ",0");
        MP_CHECK(test, error_of(parse_request(submit_frame(base + long_pow))) ==
                             ProtocolError::invalid_proof);
        MP_CHECK(test, error_of(parse_request(submit_frame(
                             "\"height\":1,\"job_id\":\"j\",\"nonce\":4294967296,\"pow\":0"))) !=
                             ProtocolError::none);
        MP_CHECK(test, error_of(parse_request(submit_frame(
                             "\"height\":1,\"job_id\":\"j\",\"nonce\":1,\"pow\":" +
                             pow_array("0") + ",\"edge_bits\":28"))) ==
                             ProtocolError::unsupported_edge_bits);
        MP_CHECK(test, error_of(parse_request(submit_frame(
                             "\"height\":1,\"job_id\":\"j\",\"nonce\":1,\"pow\":" +
                             pow_array("0") + ",\"edge_bits\":null"))) ==
                             ProtocolError::invalid_integer);
        MP_CHECK(test, error_of(parse_request(submit_frame(
                             "\"height\":18446744073709551616,\"job_id\":\"j\",\"nonce\":1,\"pow\":" +
                             pow_array("0")))) == ProtocolError::invalid_integer);
        MP_CHECK(test, error_of(parse_request(submit_frame(
                             "\"height\":1,\"job_id\":\"j\",\"nonce\":1"))) ==
                             ProtocolError::missing_field);
        MP_CHECK(test, error_of(parse_request(submit_frame(
                             "\"height\":1,\"job_id\":\"j\",\"nonce\":1,\"pow\":[0]"))) ==
                             ProtocolError::invalid_proof);
        MP_CHECK(test, error_of(parse_request("{\"id\":\"1\",\"method\":\"submit\"}")) ==
                             ProtocolError::missing_field);
        MP_CHECK(test, as_request(parse_request(submit_frame(
                             "\"height\":1,\"job_id\":\"j\",\"nonce\":1,\"extra\":true,\"pow\":" +
                             pow_array("0")))) != nullptr);
    }

    {
        MP_CHECK(test, error_of(parse_request("")) == ProtocolError::malformed_json);
        MP_CHECK(test, error_of(parse_request("{")) == ProtocolError::malformed_json);
        MP_CHECK(test, error_of(parse_request("null")) == ProtocolError::root_not_object);
        MP_CHECK(test, error_of(parse_request("[]")) == ProtocolError::root_not_object);
        MP_CHECK(test, error_of(parse_request(
                         "{\"id\":\"1\",\"id\":\"2\",\"method\":\"getjobtemplate\"}")) ==
                         ProtocolError::duplicate_key);
        MP_CHECK(test, error_of(parse_request(
                         "{\"id\":\"1\",\"method\":\"getjobtemplate\"} trailing")) ==
                         ProtocolError::malformed_json);
        MP_CHECK(test, error_of(parse_request(
                         "{\"id\":\"1\",\"method\":\"unknown\"}")) == ProtocolError::unknown_method);
        MP_CHECK(test, error_of(parse_request("{\"method\":\"getjobtemplate\"}")) ==
                         ProtocolError::invalid_id);
        MP_CHECK(test, error_of(parse_request(
                         "{\"id\":null,\"method\":\"getjobtemplate\"}")) ==
                         ProtocolError::invalid_id);
        MP_CHECK(test, error_of(parse_request(
                         "{\"id\":1.5,\"method\":\"getjobtemplate\"}")) ==
                         ProtocolError::invalid_id);
        MP_CHECK(test, error_of(parse_request(
                         "{\"id\":-1,\"method\":\"getjobtemplate\"}")) ==
                         ProtocolError::invalid_id);
        MP_CHECK(test, error_of(parse_request(
                         "{\"id\":\"\",\"method\":\"getjobtemplate\"}")) ==
                         ProtocolError::invalid_id);
        MP_CHECK(test, error_of(parse_request(
                         "{\"id\":\"1\",\"method\":7}")) == ProtocolError::invalid_method);
        MP_CHECK(test, error_of(parse_request(
                         "{\"id\":\"1\",\"method\":\"getjobtemplate\",\"jsonrpc\":\"1.0\"}")) ==
                         ProtocolError::invalid_jsonrpc);
        MP_CHECK(test, error_of(parse_request(
                         "{\"id\":\"1\",\"method\":\"getjobtemplate\",\"jsonrpc\":null}")) ==
                         ProtocolError::invalid_jsonrpc);
        MP_CHECK(test, error_of(parse_request(
                         "{\"id\":\"1\",\"method\":\"getjobtemplate\",\"x\":\xff}")) ==
                         ProtocolError::malformed_json);
        std::string depth = "{\"id\":\"1\",\"method\":\"getjobtemplate\",\"extra\":";
        for (int i = 0; i < 17; ++i) depth += '[';
        depth += '0';
        for (int i = 0; i < 17; ++i) depth += ']';
        depth += '}';
        MP_CHECK(test, error_of(parse_request(depth)) == ProtocolError::json_bounds);
        std::string fields = "{\"id\":\"1\",\"method\":\"getjobtemplate\"";
        for (int i = 0; i < 64; ++i) {
            fields += ",\"k";
            fields += std::to_string(i);
            fields += "\":0";
        }
        fields += '}';
        MP_CHECK(test, error_of(parse_request(fields)) == ProtocolError::json_bounds);
        std::string tokens = "{\"id\":\"1\",\"method\":\"getjobtemplate\",\"extra\":[";
        for (int i = 0; i < 1024; ++i) {
            if (i != 0) tokens += ',';
            tokens += '0';
        }
        tokens += "]}";
        MP_CHECK(test, error_of(parse_request(tokens)) == ProtocolError::json_bounds);
        MP_CHECK(test, error_of(parse_request(
                         "{\"id\":01,\"method\":\"getjobtemplate\"}")) ==
                         ProtocolError::malformed_json);
        MP_CHECK(test, error_of(parse_request(
                         "{\"id\":1.0e3,\"method\":\"getjobtemplate\"}")) ==
                         ProtocolError::invalid_id);
        MP_CHECK(test, error_of(parse_request(
                         "{\"id\":\"a\\u0000b\",\"method\":\"getjobtemplate\"}")) ==
                         ProtocolError::invalid_id);
        MP_CHECK(test, error_of(parse_request(
                         "{\"id\":\"1\",\"method\":\"login\","
                         "\"params\":{\"login\":\"a\",\"login\":\"b\"}}")) ==
                         ProtocolError::duplicate_key);
        MP_CHECK(test, error_of(parse_request(
                         "{\"id\":\"1\",\"method\":\"login\","
                         "\"params\":{\"login\":\"a.+5\"}}")) ==
                         ProtocolError::invalid_difficulty);
        MP_CHECK(test, error_of(parse_request(std::string(max_frame_bytes + 1, ' '))) ==
                         ProtocolError::frame_too_large);
        MP_CHECK(test, error_of(parse_request(std::string(max_frame_bytes, ' '))) ==
                         ProtocolError::malformed_json);
    }

    {
        const auto numeric = parse_request(
            "{\"id\":18446744073709551615,\"method\":\"getjobtemplate\"}");
        const auto* request = as_request(numeric);
        MP_CHECK(test, request != nullptr);
        if (request != nullptr)
            MP_CHECK(test, request->id == (WireId{true, "18446744073709551615"}));
        const auto string_id = parse_request(
            "{\"id\":\"18446744073709551615\",\"method\":\"getjobtemplate\"}");
        const auto* string_request = as_request(string_id);
        MP_CHECK(test, string_request != nullptr);
        if (string_request != nullptr)
            MP_CHECK(test, string_request->id == (WireId{false, "18446744073709551615"}));
        MP_CHECK(test, error_of(parse_request(
                         "{\"id\":18446744073709551616,\"method\":\"getjobtemplate\"}")) ==
                         ProtocolError::invalid_id);
    }

    {
        MP_EQ_STRING(test, encode_login_ok(WireId{false, "1"}),
                     "{\"id\":\"1\",\"jsonrpc\":\"2.0\",\"method\":\"login\","
                     "\"result\":\"ok\",\"error\":null}\n");
        MP_EQ_STRING(test, encode_login_ok(WireId{true, "1"}),
                     "{\"id\":1,\"jsonrpc\":\"2.0\",\"method\":\"login\","
                     "\"result\":\"ok\",\"error\":null}\n");
        MP_EQ_STRING(test, encode_login_error(WireId{false, "2"}, -32600, "bad \"login\"\n"),
                     "{\"id\":\"2\",\"jsonrpc\":\"2.0\",\"method\":\"login\","
                     "\"result\":null,\"error\":{\"code\":-32600,\"message\":"
                     "\"bad \\\"login\\\"\\n\"}}\n");
        MP_EQ_STRING(test, encode_submit_response(WireId{false, "3"}, SubmitOutcome::accepted),
                     "{\"id\":\"3\",\"jsonrpc\":\"2.0\",\"method\":\"submit\","
                     "\"result\":\"ok\",\"error\":null}\n");
        MP_EQ_STRING(test, encode_submit_response(WireId{false, "3"}, SubmitOutcome::stale),
                     "{\"id\":\"3\",\"jsonrpc\":\"2.0\",\"method\":\"submit\","
                     "\"result\":\"stale\",\"error\":null}\n");
        MP_EQ_STRING(test,
                     encode_submit_response(WireId{false, "3"}, SubmitOutcome::rejected, -32502,
                                            "wrong hash"),
                     "{\"id\":\"3\",\"jsonrpc\":\"2.0\",\"method\":\"submit\","
                     "\"result\":null,\"error\":{\"code\":-32502,\"message\":"
                     "\"wrong hash\"}}\n");
        bool threw = false;
        try {
            (void)encode_login_error(WireId{false, "1"}, -1,
                                     std::string(max_error_message_bytes + 1, 'x'));
        } catch (const std::invalid_argument&) {
            threw = true;
        }
        MP_CHECK(test, threw);
        threw = false;
        try {
            (void)encode_login_ok(WireId{true, "01"});
        } catch (const std::invalid_argument&) {
            threw = true;
        }
        MP_CHECK(test, threw);
    }

    {
        Job job;
        job.wire_id = WireId{false, "job-1"};
        job.share_difficulty = parse_uint128_decimal(
            "340282366920938463463374607431768211455").value;
        job.height = 16276148;
        job.pre_pow = {0x0b, 0x0b, 0xde, 0xad};
        const std::string encoded = encode_job_response(WireId{false, "2"}, job);
        MP_EQ_STRING(test, encoded,
                     "{\"id\":\"2\",\"jsonrpc\":\"2.0\",\"method\":\"getjobtemplate\","
                     "\"result\":{\"algo\":\"cuckaroo\",\"edgebits\":29,\"proofsize\":32,"
                     "\"noncebytes\":4,\"difficulty\":"
                     "340282366920938463463374607431768211455,\"height\":16276148,"
                     "\"job_id\":\"job-1\",\"pre_pow\":\"0b0bdead\"},\"error\":null}\n");
        MP_CHECK(test, as_request(parse_request(encoded.substr(0, encoded.size() - 1))) !=
                             nullptr);
        job.wire_id = WireId{true, "42"};
        const std::string numeric = encode_job_response(WireId{false, "2"}, job);
        MP_CHECK(test, numeric.find("\"job_id\":42,") != std::string::npos);
        job.pre_pow.assign(max_pre_pow_bytes + 1, 0);
        bool threw = false;
        try {
            (void)encode_job_response(WireId{false, "2"}, job);
        } catch (const std::invalid_argument&) {
            threw = true;
        }
        MP_CHECK(test, threw);
    }

    {
        TemplateSnapshot::Spec spec;
        spec.template_id = "job-cache";
        spec.height = 16276148;
        spec.network_difficulty = UInt128::from_u64(1000);
        spec.pre_pow_prefix = {0x0b, 0x0b, 0xde, 0xad};
        const auto snapshot = TemplateSnapshot::freeze(spec);
        Job job;
        job.wire_id = WireId{false, "job-cache-1"};
        job.share_difficulty = parse_uint128_decimal(
            "340282366920938463463374607431768211455").value;
        job.height = 16276148;
        const Bytes prefix = spec.pre_pow_prefix;
        job.template_ref = snapshot;
        job.pre_pow = prefix;
        job.pre_pow.insert(job.pre_pow.end(),
                           {1, 2, 3, 4, 5, 6, 7, 8});
        const auto cached = encode_job_response(WireId{false, "2"}, job);
        const auto cached_numeric = encode_job_response(WireId{true, "7"}, job);
        MP_CHECK(test, as_request(parse_request(cached)) != nullptr);
        job.template_ref.reset();
        const auto fallback = encode_job_response(WireId{false, "2"}, job);
        const auto fallback_numeric = encode_job_response(WireId{true, "7"}, job);
        MP_EQ_STRING(test, cached, fallback);
        MP_EQ_STRING(test, cached_numeric, fallback_numeric);
        job.template_ref = snapshot;
        job.pre_pow[0] ^= 0xff;
        const auto mismatched = encode_job_response(WireId{false, "2"}, job);
        job.template_ref.reset();
        const auto mismatched_fallback = encode_job_response(WireId{false, "2"}, job);
        MP_EQ_STRING(test, mismatched, mismatched_fallback);
        job.template_ref = snapshot;
        job.pre_pow = prefix;
        job.pre_pow.insert(job.pre_pow.end(), {1, 2, 3, 4, 5, 6, 7, 8});
        job.height = 16276149;
        const auto height_mismatch = encode_job_response(WireId{false, "2"}, job);
        MP_CHECK(test, height_mismatch.find("\"height\":16276149,") !=
                             std::string::npos);
        job.template_ref.reset();
        const auto height_mismatch_fallback =
            encode_job_response(WireId{false, "2"}, job);
        MP_EQ_STRING(test, height_mismatch, height_mismatch_fallback);
    }

    {
        MP_EQ_STRING(test, encode_hex(std::vector<std::uint8_t>{0x00, 0xab, 0xff}),
                     "00abff");
        const auto decoded = decode_hex("00ABff", 3);
        MP_CHECK(test, decoded.has_value());
        if (decoded) MP_EQ(test, decoded->size(), 3u);
        MP_CHECK(test, !decode_hex("0", 3).has_value());
        MP_CHECK(test, !decode_hex("0g", 3).has_value());
        MP_CHECK(test, !decode_hex("0000", 1).has_value());
        MP_CHECK(test, decode_hex("", 0).has_value());
    }

    if (argc > 1) {
        std::ifstream input(argv[1]);
        MP_CHECK(test, input.good());
        std::vector<std::string> lines;
        std::string line;
        while (std::getline(input, line)) lines.push_back(line);
        MP_EQ(test, lines.size(), 6u);
        if (lines.size() == 6) {
            const auto login_result = parse_request(lines[0]);
            const auto* login = as_request(login_result);
            MP_CHECK(test, login != nullptr);
            if (login) {
                const auto& params = std::get<LoginParams>(login->params);
                MP_EQ_STRING(test, params.login, "tst-wire-fixture");
                MP_EQ_STRING(test, params.pass, "x");
                MP_EQ_STRING(test, params.agent, "TST-Miner/Swap");
                MP_CHECK(test, params.fixed_difficulty);
                MP_EQ_STRING(test, format_uint128_decimal(params.difficulty), "1");
            }
            const auto getjob_result = parse_request(lines[2]);
            const auto* getjob = as_request(getjob_result);
            MP_CHECK(test, getjob != nullptr);
            if (getjob) MP_CHECK(test, getjob->method == Method::getjobtemplate);
            const auto submit_result = parse_request(lines[4]);
            const auto* submit = as_request(submit_result);
            MP_CHECK(test, submit != nullptr);
            if (submit) {
                const auto& params = std::get<SubmitParams>(submit->params);
                MP_EQ(test, params.height, 16276148u);
                MP_CHECK(test, params.job_id == (WireId{false, "1199556709"}));
                MP_EQ(test, params.nonce, 4294967295u);
                MP_EQ(test, params.proof[0], 0u);
            }
        }
    }

    return test.finish();
}
