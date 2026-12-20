// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Swap MicroPool contributors
#include "tst/micropool/protocol.hpp"

#include "tst/micropool/jobs.hpp"
#include "yyjson.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstring>
#include <limits>
#include <memory>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace tst::micropool {
namespace {

constexpr std::size_t json_arena_bytes = 256 * 1024;
constexpr unsigned max_json_depth = 16;
constexpr unsigned max_json_tokens = 1024;
constexpr std::size_t max_json_fields = 64;

ParseError make_error(ProtocolError code, std::string detail) {
    return ParseError{code, std::move(detail)};
}

RequestParseResult parse_failure(ProtocolError code, std::string detail) {
    return make_error(code, std::move(detail));
}

bool validate_json_value(yyjson_val* value, unsigned depth, unsigned& tokens,
                         ParseError& error) {
    if (value == nullptr) {
        error = make_error(ProtocolError::malformed_json, "null value pointer");
        return false;
    }
    if (depth > max_json_depth || ++tokens > max_json_tokens) {
        error = make_error(ProtocolError::json_bounds, "JSON depth/token bound exceeded");
        return false;
    }
    if (yyjson_is_obj(value)) {
        std::set<std::string_view> keys;
        yyjson_obj_iter iterator = yyjson_obj_iter_with(value);
        while (yyjson_val* key = yyjson_obj_iter_next(&iterator)) {
            const std::string_view name{yyjson_get_str(key), yyjson_get_len(key)};
            if (!keys.emplace(name).second) {
                error = make_error(ProtocolError::duplicate_key, "duplicate JSON key");
                return false;
            }
            if (keys.size() > max_json_fields) {
                error = make_error(ProtocolError::json_bounds, "too many JSON object fields");
                return false;
            }
            if (!validate_json_value(yyjson_obj_iter_get_val(key), depth + 1, tokens, error))
                return false;
        }
    } else if (yyjson_is_arr(value)) {
        yyjson_arr_iter iterator = yyjson_arr_iter_with(value);
        while (yyjson_val* item = yyjson_arr_iter_next(&iterator)) {
            if (!validate_json_value(item, depth + 1, tokens, error)) return false;
        }
    }
    return true;
}

class JsonDocument {
public:
    JsonDocument() = default;
    ~JsonDocument() {
        if (document_ != nullptr) yyjson_doc_free(document_);
    }
    JsonDocument(const JsonDocument&) = delete;
    JsonDocument& operator=(const JsonDocument&) = delete;

    bool open(std::string_view frame, ParseError& error) {
        if (frame.empty()) {
            error = make_error(ProtocolError::malformed_json, "empty frame");
            return false;
        }
        if (frame.size() > max_frame_bytes) {
            error = make_error(ProtocolError::frame_too_large, "frame exceeds 16 KiB boundary");
            return false;
        }
        arena_ = std::make_unique<std::max_align_t[]>(
            json_arena_bytes / sizeof(std::max_align_t));
        yyjson_alc allocator{};
        if (!yyjson_alc_pool_init(&allocator, arena_.get(), json_arena_bytes)) {
            error = make_error(ProtocolError::json_bounds, "JSON allocator initialisation failed");
            return false;
        }
        document_ = yyjson_read_opts(const_cast<char*>(frame.data()), frame.size(),
                                     YYJSON_READ_NUMBER_AS_RAW, &allocator, nullptr);
        if (document_ == nullptr) {
            error = make_error(ProtocolError::malformed_json,
                               "malformed JSON or parser arena exhausted");
            return false;
        }
        unsigned tokens = 0;
        if (!validate_json_value(root(), 0, tokens, error)) return false;
        if (!yyjson_is_obj(root())) {
            error = make_error(ProtocolError::root_not_object, "RPC frame must be an object");
            return false;
        }
        return true;
    }

    yyjson_val* root() const noexcept { return yyjson_doc_get_root(document_); }

private:
    std::unique_ptr<std::max_align_t[]> arena_;
    yyjson_doc* document_ = nullptr;
};

yyjson_val* field(yyjson_val* object, const char* name) {
    return yyjson_obj_get(object, name);
}

bool has_control(std::string_view text) {
    for (const char raw : text) {
        const auto c = static_cast<unsigned char>(raw);
        if (c < 0x20 || c == 0x7f) return true;
    }
    return false;
}

bool read_string(yyjson_val* value, std::size_t limit, bool allow_empty,
                 std::string& out, ProtocolError& error) {
    if (value == nullptr) {
        error = ProtocolError::missing_field;
        return false;
    }
    if (!yyjson_is_str(value)) {
        error = ProtocolError::invalid_field_type;
        return false;
    }
    const std::string_view text{yyjson_get_str(value), yyjson_get_len(value)};
    if ((!allow_empty && text.empty()) || text.size() > limit || has_control(text)) {
        error = ProtocolError::invalid_field_type;
        return false;
    }
    out.assign(text);
    return true;
}

bool scalar_decimal_text(yyjson_val* value, std::string_view& out) {
    if (value == nullptr) return false;
    if (yyjson_is_str(value)) {
        out = {yyjson_get_str(value), yyjson_get_len(value)};
        return true;
    }
    if (yyjson_is_raw(value)) {
        out = {yyjson_get_raw(value), yyjson_get_len(value)};
        return true;
    }
    return false;
}

bool parse_wire_id(yyjson_val* value, WireId& out, ProtocolError& error) {
    if (value == nullptr) {
        error = ProtocolError::missing_field;
        return false;
    }
    if (yyjson_is_str(value)) {
        std::string text;
        if (!read_string(value, max_wire_id_string_bytes, false, text, error)) {
            error = ProtocolError::invalid_id;
            return false;
        }
        out = WireId{false, std::move(text)};
        return true;
    }
    if (yyjson_is_raw(value)) {
        const std::string_view raw{yyjson_get_raw(value), yyjson_get_len(value)};
        const auto parsed = parse_uint64_decimal(raw);
        if (!parsed) {
            error = ProtocolError::invalid_id;
            return false;
        }
        out = WireId{true, std::string(raw)};
        return true;
    }
    error = ProtocolError::invalid_id;
    return false;
}

bool parse_u32_value(yyjson_val* value, std::uint32_t& out, ProtocolError& error) {
    std::string_view text;
    if (!scalar_decimal_text(value, text)) {
        error = ProtocolError::invalid_integer;
        return false;
    }
    const auto parsed = parse_uint32_decimal(text);
    if (!parsed) {
        error = ProtocolError::invalid_integer;
        return false;
    }
    out = parsed.value;
    return true;
}

bool parse_u64_value(yyjson_val* value, std::uint64_t& out, ProtocolError& error) {
    std::string_view text;
    if (!scalar_decimal_text(value, text)) {
        error = ProtocolError::invalid_integer;
        return false;
    }
    const auto parsed = parse_uint64_decimal(text);
    if (!parsed) {
        error = ProtocolError::invalid_integer;
        return false;
    }
    out = parsed.value;
    return true;
}


bool parse_login_params(yyjson_val* params, LoginParams& out, ParseError& error) {
    if (params == nullptr) {
        error = make_error(ProtocolError::missing_field, "login params");
        return false;
    }
    if (!yyjson_is_obj(params)) {
        error = make_error(ProtocolError::invalid_params, "login params must be an object");
        return false;
    }
    ProtocolError code = ProtocolError::none;
    if (!read_string(field(params, "login"), max_login_bytes, false, out.raw_login, code)) {
        error = make_error(code == ProtocolError::missing_field ? ProtocolError::missing_field
                                                                 : ProtocolError::invalid_login,
                           "login must be a bounded nonempty string");
        return false;
    }
    if (has_control(out.raw_login)) {
        error = make_error(ProtocolError::invalid_login, "login contains control byte");
        return false;
    }
    const auto dot = out.raw_login.find('.');
    if (dot == std::string::npos) {
        out.login = out.raw_login;
        out.difficulty = UInt128::from_u64(1);
        out.fixed_difficulty = false;
    } else {
        out.login = out.raw_login.substr(0, dot);
        const std::string_view suffix = std::string_view(out.raw_login).substr(dot + 1);
        if (out.login.empty() || suffix.empty()) {
            error = make_error(ProtocolError::invalid_login, "empty worker or difficulty suffix");
            return false;
        }
        const auto parsed = parse_uint128_decimal(suffix);
        if (!parsed || parsed.value.is_zero()) {
            error = make_error(ProtocolError::invalid_difficulty,
                               "fixed difficulty must be a positive 128-bit decimal integer");
            return false;
        }
        out.difficulty = parsed.value;
        out.fixed_difficulty = true;
    }

    out.pass.clear();
    out.agent.clear();
    if (auto* pass = field(params, "pass")) {
        if (!read_string(pass, max_pass_bytes, true, out.pass, code)) {
            error = make_error(ProtocolError::invalid_field_type,
                               "pass must be a bounded string");
            return false;
        }
    }
    if (auto* agent = field(params, "agent")) {
        if (!read_string(agent, max_agent_bytes, true, out.agent, code)) {
            error = make_error(ProtocolError::invalid_field_type,
                               "agent must be a bounded string");
            return false;
        }
    }
    return true;
}

bool parse_getjobtemplate_params(yyjson_val* params, ParseError& error) {
    if (params != nullptr && !yyjson_is_obj(params)) {
        error = make_error(ProtocolError::invalid_params,
                           "getjobtemplate params must be an object when present");
        return false;
    }
    return true;
}

bool parse_submit_params(yyjson_val* params, SubmitParams& out, ParseError& error) {
    if (params == nullptr) {
        error = make_error(ProtocolError::missing_field, "submit params");
        return false;
    }
    if (!yyjson_is_obj(params)) {
        error = make_error(ProtocolError::invalid_params, "submit params must be an object");
        return false;
    }
    ProtocolError code = ProtocolError::none;
    if (!parse_u64_value(field(params, "height"), out.height, code)) {
        error = make_error(code, "height must be an exact uint64 decimal integer");
        return false;
    }
    if (!parse_wire_id(field(params, "job_id"), out.job_id, code)) {
        error = make_error(code, "job_id must be a string or exact integer");
        return false;
    }
    if (!parse_u32_value(field(params, "nonce"), out.nonce, code)) {
        error = make_error(code, "nonce must be an exact uint32 decimal integer");
        return false;
    }

    yyjson_val* pow = field(params, "pow");
    if (pow == nullptr) {
        error = make_error(ProtocolError::missing_field, "pow");
        return false;
    }
    if (!yyjson_is_arr(pow) || yyjson_arr_size(pow) != swap_edges) {
        error = make_error(ProtocolError::invalid_proof, "pow must contain exactly 32 edges");
        return false;
    }
    std::size_t index = 0;
    std::size_t max = 0;
    yyjson_val* item = nullptr;
    yyjson_arr_foreach(pow, index, max, item) {
        (void)max;
        if (!parse_u32_value(item, out.proof[index], code) || out.proof[index] > swap_edge_mask) {
            error = make_error(ProtocolError::invalid_proof,
                               "pow edge must be an unsigned 29-bit decimal integer");
            return false;
        }
    }

    if (auto* edge_bits = field(params, "edge_bits"); edge_bits != nullptr) {
        std::uint32_t parsed = 0;
        if (!parse_u32_value(edge_bits, parsed, code)) {
            error = make_error(ProtocolError::invalid_integer,
                               "edge_bits must be an exact uint32 decimal integer");
            return false;
        }
        if (parsed != swap_edge_bits) {
            error = make_error(ProtocolError::unsupported_edge_bits,
                               "only Swap 29-bit edge graphs are supported");
            return false;
        }
        out.has_edge_bits = true;
        out.edge_bits = parsed;
    }
    return true;
}

void append_quoted_json(std::string& out, std::string_view text) {
    static constexpr char digits[] = "0123456789abcdef";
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
}

std::string quote_json(std::string_view text) {
    std::string out;
    out.reserve(text.size() + 2);
    append_quoted_json(out, text);
    return out;
}

void append_wire_id_checked(std::string& out, const WireId& id) {
    if (id.numeric) {
        if (id.text.empty() || id.text.size() > 20 ||
            (id.text.size() > 1 && id.text[0] == '0')) {
            throw std::invalid_argument("invalid numeric wire id for encoding");
        }
        if (!parse_uint64_decimal(id.text))
            throw std::invalid_argument("numeric wire id exceeds uint64");
        out += id.text;
        return;
    }
    if (id.text.empty() || id.text.size() > max_wire_id_string_bytes || has_control(id.text))
        throw std::invalid_argument("invalid string wire id for encoding");
    append_quoted_json(out, id.text);
}

std::string encode_wire_id_checked(const WireId& id) {
    std::string out;
    append_wire_id_checked(out, id);
    return out;
}

void append_uint128_decimal(std::string& out, const UInt128& input) {
    if (input.is_zero()) {
        out.push_back('0');
        return;
    }
    UInt128 value = input;
    char digits[39];
    std::size_t count = 0;
    while (!value.is_zero()) {
        std::uint64_t remainder = 0;
        for (std::size_t i = 4; i-- > 0;) {
            const std::uint64_t word = (remainder << 32) | value.words[i];
            value.words[i] = static_cast<std::uint32_t>(word / 10u);
            remainder = word % 10u;
        }
        digits[count++] = static_cast<char>('0' + remainder);
    }
    while (count > 0) out.push_back(digits[--count]);
}

std::string encode_error_body(const WireId& id, const char* method, int code,
                              std::string_view message) {
    if (message.size() > max_error_message_bytes)
        throw std::invalid_argument("error message exceeds bound");
    std::string out;
    out.reserve(128 + message.size());
    out += "{\"id\":";
    out += encode_wire_id_checked(id);
    out += ",\"jsonrpc\":\"2.0\",\"method\":\"";
    out += method;
    out += "\",\"result\":null,\"error\":{\"code\":";
    out += std::to_string(code);
    out += ",\"message\":";
    out += quote_json(message);
    out += "}}\n";
    return out;
}

} // namespace

RequestParseResult parse_request(std::string_view frame) {
    JsonDocument document;
    ParseError error;
    if (!document.open(frame, error)) return error;
    yyjson_val* root = document.root();

    ProtocolError code = ProtocolError::none;
    if (yyjson_val* jsonrpc = field(root, "jsonrpc"); jsonrpc != nullptr) {
        std::string version;
        if (!read_string(jsonrpc, 16, false, version, code) || version != "2.0")
            return parse_failure(ProtocolError::invalid_jsonrpc,
                                 "jsonrpc must be the string \"2.0\" when present");
    }

    WireRequest request;
    if (!parse_wire_id(field(root, "id"), request.id, code))
        return parse_failure(ProtocolError::invalid_id,
                             "id must be a nonempty string or exact uint64 integer");

    yyjson_val* method_value = field(root, "method");
    if (method_value == nullptr) return parse_failure(ProtocolError::missing_method, "method");
    std::string method;
    if (!read_string(method_value, 32, false, method, code))
        return parse_failure(ProtocolError::invalid_method, "method must be a bounded string");
    if (method == "login") {
        request.method = Method::login;
    } else if (method == "getjobtemplate") {
        request.method = Method::getjobtemplate;
    } else if (method == "submit") {
        request.method = Method::submit;
    } else {
        return parse_failure(ProtocolError::unknown_method, "unknown RPC method");
    }

    yyjson_val* params = field(root, "params");
    if (request.method == Method::login) {
        LoginParams parsed;
        if (!parse_login_params(params, parsed, error)) return error;
        request.params = std::move(parsed);
    } else if (request.method == Method::getjobtemplate) {
        if (!parse_getjobtemplate_params(params, error)) return error;
        request.params = GetJobTemplateParams{};
    } else {
        SubmitParams parsed;
        if (!parse_submit_params(params, parsed, error)) return error;
        request.params = std::move(parsed);
    }
    return request;
}

std::string encode_login_ok(const WireId& id) {
    std::string out;
    out.reserve(96);
    out += "{\"id\":";
    out += encode_wire_id_checked(id);
    out += ",\"jsonrpc\":\"2.0\",\"method\":\"login\",\"result\":\"ok\",\"error\":null}\n";
    return out;
}

std::string encode_login_error(const WireId& id, int code, std::string_view message) {
    return encode_error_body(id, "login", code, message);
}

std::string encode_job_error(const WireId& id, int code, std::string_view message) {
    return encode_error_body(id, "getjobtemplate", code, message);
}

std::string encode_submit_response(const WireId& id, SubmitOutcome outcome,
                                   int error_code, std::string_view message) {
    if (outcome == SubmitOutcome::rejected)
        return encode_error_body(id, "submit", error_code, message);
    std::string out;
    out.reserve(96);
    out += "{\"id\":";
    out += encode_wire_id_checked(id);
    out += ",\"jsonrpc\":\"2.0\",\"method\":\"submit\",\"result\":";
    out += outcome == SubmitOutcome::accepted ? "\"ok\"" : "\"stale\"";
    out += ",\"error\":null}\n";
    return out;
}

void append_hex_lower(std::string& out, std::span<const std::uint8_t> bytes) {
    static constexpr char digits[] = "0123456789abcdef";
    for (const std::uint8_t byte : bytes) {
        out.push_back(digits[byte >> 4]);
        out.push_back(digits[byte & 0x0f]);
    }
}

std::string encode_job_response(const WireId& id, const Job& job) {
    if (job.pre_pow.empty() || job.pre_pow.size() > max_pre_pow_bytes)
        throw std::invalid_argument("job pre_pow exceeds supported bound");
    if (job.wire_id.text.empty())
        throw std::invalid_argument("job has empty wire identity");
    const TemplateSnapshot* tmpl = job.template_ref.get();
    const bool shared =
        tmpl != nullptr && !tmpl->pre_pow_prefix_hex().empty() &&
        tmpl->height() == job.height &&
        tmpl->pre_pow_prefix().size() + nonce8_bytes == job.pre_pow.size() &&
        std::equal(tmpl->pre_pow_prefix().begin(), tmpl->pre_pow_prefix().end(),
                   job.pre_pow.begin());
    std::string out;
    out.reserve(256 + job.pre_pow.size() * 2);
    out += "{\"id\":";
    append_wire_id_checked(out, id);
    out += ",\"jsonrpc\":\"2.0\",\"method\":\"getjobtemplate\",\"result\":{\"algo\":\"cuckaroo\",\"edgebits\":";
    out += std::to_string(swap_edge_bits);
    out += ",\"proofsize\":";
    out += std::to_string(swap_edges);
    out += ",\"noncebytes\":4,\"difficulty\":";
    append_uint128_decimal(out, job.share_difficulty);
    if (shared) {
        out += tmpl->job_fields_prefix();
        append_wire_id_checked(out, job.wire_id);
        out += ",\"pre_pow\":\"";
        out += tmpl->pre_pow_prefix_hex();
        append_hex_lower(out, std::span<const std::uint8_t>(
                                  job.pre_pow.data() + tmpl->pre_pow_prefix().size(),
                                  nonce8_bytes));
    } else {
        out += ",\"height\":";
        out += std::to_string(job.height);
        out += ",\"job_id\":";
        append_wire_id_checked(out, job.wire_id);
        out += ",\"pre_pow\":\"";
        append_hex_lower(out, job.pre_pow);
    }
    out += "\"},\"error\":null}\n";
    return out;
}

std::string encode_hex(std::span<const std::uint8_t> bytes) {
    std::string out;
    out.reserve(bytes.size() * 2);
    append_hex_lower(out, bytes);
    return out;
}

std::optional<Bytes> decode_hex(std::string_view text, std::size_t max_bytes) {
    if (text.size() % 2 != 0 || text.size() / 2 > max_bytes) return std::nullopt;
    auto nybble = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    };
    Bytes out;
    out.reserve(text.size() / 2);
    for (std::size_t i = 0; i < text.size(); i += 2) {
        const int high = nybble(text[i]);
        const int low = nybble(text[i + 1]);
        if (high < 0 || low < 0) return std::nullopt;
        out.push_back(static_cast<std::uint8_t>((high << 4) | low));
    }
    return out;
}

std::string_view describe(ProtocolError error) noexcept {
    switch (error) {
    case ProtocolError::none: return "ok";
    case ProtocolError::frame_too_large: return "frame exceeds 16 KiB boundary";
    case ProtocolError::malformed_json: return "malformed JSON";
    case ProtocolError::json_bounds: return "JSON depth/token/field bound exceeded";
    case ProtocolError::duplicate_key: return "duplicate JSON key";
    case ProtocolError::root_not_object: return "RPC frame must be an object";
    case ProtocolError::invalid_jsonrpc: return "invalid jsonrpc version";
    case ProtocolError::missing_field: return "missing required field";
    case ProtocolError::invalid_field_type: return "invalid field type or string bound";
    case ProtocolError::invalid_id: return "invalid request or job id";
    case ProtocolError::missing_method: return "missing RPC method";
    case ProtocolError::invalid_method: return "invalid RPC method";
    case ProtocolError::unknown_method: return "unknown RPC method";
    case ProtocolError::invalid_params: return "invalid params object";
    case ProtocolError::invalid_integer: return "invalid exact integer";
    case ProtocolError::invalid_difficulty: return "invalid positive 128-bit difficulty";
    case ProtocolError::invalid_login: return "invalid login";
    case ProtocolError::invalid_proof: return "invalid 32-edge proof payload";
    case ProtocolError::unsupported_edge_bits: return "unsupported edge_bits value";
    }
    return "unknown protocol error";
}

} // namespace tst::micropool
