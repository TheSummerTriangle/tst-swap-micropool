// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Swap MicroPool contributors
#include "tst/micropool/daemon_rpc.hpp"

#include "tst/micropool/consensus/keccak.hpp"
#include "tst/micropool/jobs.hpp"
#include "tst/micropool/protocol.hpp"
#include "yyjson.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace tst::micropool {
namespace {

constexpr std::size_t max_hash_hex_bytes = 64;
constexpr std::size_t max_short_string_bytes = 256;
constexpr std::size_t max_error_message_bytes = 1024;
constexpr std::size_t max_raw_number_bytes = 64;

bool has_control(std::string_view text) noexcept {
    for (const char raw : text) {
        const auto c = static_cast<unsigned char>(raw);
        if (c < 0x20 || c == 0x7f) return true;
    }
    return false;
}

std::string quote_json(std::string_view text) {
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

bool valid_plain_string(std::string_view text, std::size_t max_len,
                        bool allow_empty) noexcept {
    if ((!allow_empty && text.empty()) || text.size() > max_len) return false;
    return !has_control(text);
}

RpcParseOutcome failure(RpcError error, std::string detail,
                        std::int64_t rpc_error_code = 0) {
    RpcParseOutcome out;
    out.error = error;
    out.detail = std::move(detail);
    out.rpc_error_code = rpc_error_code;
    return out;
}

RpcParseOutcome success() {
    return RpcParseOutcome{};
}

bool validate_json_value(yyjson_val* value, unsigned depth, unsigned& tokens,
                         const DaemonRpcLimits& limits, RpcParseOutcome& error) {
    if (value == nullptr) {
        error = failure(RpcError::json_malformed, "null JSON value");
        return false;
    }
    if (depth > limits.max_json_depth || ++tokens > limits.max_json_tokens) {
        error = failure(RpcError::json_bounds, "JSON depth/token bound exceeded");
        return false;
    }
    if (yyjson_is_obj(value)) {
        std::set<std::string_view> keys;
        yyjson_obj_iter iterator = yyjson_obj_iter_with(value);
        while (yyjson_val* key = yyjson_obj_iter_next(&iterator)) {
            const std::string_view name{yyjson_get_str(key), yyjson_get_len(key)};
            if (name.size() > 128 || has_control(name)) {
                error = failure(RpcError::json_bounds, "JSON key bound exceeded");
                return false;
            }
            if (!keys.emplace(name).second) {
                error = failure(RpcError::json_duplicate_key, "duplicate JSON key");
                return false;
            }
            if (keys.size() > limits.max_json_fields) {
                error = failure(RpcError::json_bounds, "too many JSON object fields");
                return false;
            }
            if (!validate_json_value(yyjson_obj_iter_get_val(key), depth + 1, tokens,
                                     limits, error))
                return false;
        }
    } else if (yyjson_is_arr(value)) {
        yyjson_arr_iter iterator = yyjson_arr_iter_with(value);
        while (yyjson_val* item = yyjson_arr_iter_next(&iterator)) {
            if (!validate_json_value(item, depth + 1, tokens, limits, error))
                return false;
        }
    } else if (yyjson_is_str(value)) {
        if (yyjson_get_len(value) > limits.max_string_bytes) {
            error = failure(RpcError::json_bounds, "JSON string exceeds configured bound");
            return false;
        }
    } else if (yyjson_is_raw(value)) {
        if (yyjson_get_len(value) > max_raw_number_bytes) {
            error = failure(RpcError::json_bounds, "JSON number lexeme exceeds bound");
            return false;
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

    bool open(std::string_view body, const DaemonRpcLimits& limits,
              RpcParseOutcome& error) {
        if (body.empty()) {
            error = failure(RpcError::json_malformed, "empty response body");
            return false;
        }
        if (body.size() > limits.max_response_bytes) {
            error = failure(RpcError::http_body_too_large,
                            "response body exceeds configured bound");
            return false;
        }
        if (limits.max_json_arena_bytes < sizeof(std::max_align_t)) {
            error = failure(RpcError::json_bounds, "invalid JSON arena bound");
            return false;
        }
        const std::size_t arena_count =
            (limits.max_json_arena_bytes + sizeof(std::max_align_t) - 1) /
            sizeof(std::max_align_t);
        arena_ = std::make_unique_for_overwrite<std::max_align_t[]>(arena_count);
        yyjson_alc allocator{};
        if (!yyjson_alc_pool_init(&allocator, arena_.get(),
                                  arena_count * sizeof(std::max_align_t))) {
            error = failure(RpcError::json_bounds, "JSON allocator initialisation failed");
            return false;
        }
        document_ = yyjson_read_opts(const_cast<char*>(body.data()), body.size(),
                                     YYJSON_READ_NUMBER_AS_RAW, &allocator, nullptr);
        if (document_ == nullptr) {
            error = failure(RpcError::json_malformed,
                            "malformed JSON or parser arena exhausted");
            return false;
        }
        unsigned tokens = 0;
        if (!validate_json_value(root(), 0, tokens, limits, error)) return false;
        if (!yyjson_is_obj(root())) {
            error = failure(RpcError::json_root_not_object,
                            "JSON-RPC response must be an object");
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
    return object == nullptr ? nullptr : yyjson_obj_get(object, name);
}

bool object_has_only_fields(yyjson_val* object,
                            std::initializer_list<std::string_view> allowed,
                            std::string& bad_field) {
    if (object == nullptr || !yyjson_is_obj(object)) return true;
    std::set<std::string_view> allowed_set(allowed);
    yyjson_obj_iter iterator = yyjson_obj_iter_with(object);
    while (yyjson_val* key = yyjson_obj_iter_next(&iterator)) {
        const std::string_view name{yyjson_get_str(key), yyjson_get_len(key)};
        if (!allowed_set.contains(name)) {
            bad_field.assign(name);
            return false;
        }
    }
    return true;
}

bool parse_uint64_raw_value(yyjson_val* value, std::uint64_t& out) noexcept {
    if (value == nullptr || !yyjson_is_raw(value)) return false;
    const std::string_view text{yyjson_get_raw(value), yyjson_get_len(value)};
    if (text.empty() || (text.size() > 1 && text[0] == '0')) return false;
    const auto parsed = parse_uint64_decimal(text);
    if (!parsed) return false;
    out = parsed.value;
    return true;
}

RpcParseOutcome read_u64_field(yyjson_val* object, const char* name,
                               std::uint64_t& out, bool required = true) {
    yyjson_val* value = field(object, name);
    if (value == nullptr) {
        if (!required) return success();
        return failure(RpcError::response_missing_field,
                       std::string("missing field: ") + name);
    }
    if (!yyjson_is_raw(value))
        return failure(RpcError::response_field_type,
                       std::string("field must be exact uint64 number: ") + name);
    if (!parse_uint64_raw_value(value, out))
        return failure(RpcError::response_field_bounds,
                       std::string("invalid uint64 decimal: ") + name);
    return success();
}

RpcParseOutcome read_u32_field(yyjson_val* object, const char* name,
                               std::uint32_t& out) {
    std::uint64_t value = 0;
    auto result = read_u64_field(object, name, value);
    if (!result) return result;
    if (value > std::numeric_limits<std::uint32_t>::max())
        return failure(RpcError::response_field_bounds,
                       std::string("uint32 overflow: ") + name);
    out = static_cast<std::uint32_t>(value);
    return success();
}

RpcParseOutcome read_bool_field(yyjson_val* object, const char* name,
                                bool& out, bool required = true) {
    yyjson_val* value = field(object, name);
    if (value == nullptr) {
        if (!required) return success();
        return failure(RpcError::response_missing_field,
                       std::string("missing field: ") + name);
    }
    if (!yyjson_is_bool(value))
        return failure(RpcError::response_field_type,
                       std::string("field must be bool: ") + name);
    out = yyjson_get_bool(value);
    return success();
}

RpcParseOutcome read_string_field(yyjson_val* object, const char* name,
                                  std::string& out, std::size_t max_len,
                                  bool allow_empty = true, bool required = true) {
    yyjson_val* value = field(object, name);
    if (value == nullptr) {
        if (!required) return success();
        return failure(RpcError::response_missing_field,
                       std::string("missing field: ") + name);
    }
    if (!yyjson_is_str(value))
        return failure(RpcError::response_field_type,
                       std::string("field must be string: ") + name);
    const std::string_view text{yyjson_get_str(value), yyjson_get_len(value)};
    if (!valid_plain_string(text, max_len, allow_empty))
        return failure(RpcError::response_field_bounds,
                       std::string("invalid string field: ") + name);
    out.assign(text);
    return success();
}

int hex_nybble(char c) noexcept {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

RpcParseOutcome parse_hash_hex(std::string_view text, Hash32& out,
                               bool require_lowercase = true) {
    if (text.size() != max_hash_hex_bytes)
        return failure(RpcError::invalid_hash_hex,
                       "hash must be exactly 64 hex characters");
    for (std::size_t i = 0; i < text.size(); ++i) {
        const char c = text[i];
        if (require_lowercase && c >= 'A' && c <= 'F')
            return failure(RpcError::invalid_hash_hex,
                           "hash must use canonical lowercase hex");
        if (hex_nybble(c) < 0)
            return failure(RpcError::invalid_hash_hex,
                           "hash contains non-hex data");
    }
    for (std::size_t i = 0; i < out.size(); ++i) {
        const int high = hex_nybble(text[i * 2]);
        const int low = hex_nybble(text[i * 2 + 1]);
        out[i] = static_cast<std::uint8_t>((high << 4) | low);
    }
    return success();
}

RpcParseOutcome read_hash_field(yyjson_val* object, const char* name,
                                Hash32& out, std::string& hex_out) {
    yyjson_val* value = field(object, name);
    if (value == nullptr)
        return failure(RpcError::response_missing_field,
                       std::string("missing field: ") + name);
    if (!yyjson_is_str(value))
        return failure(RpcError::response_field_type,
                       std::string("field must be string: ") + name);
    const std::string_view text{yyjson_get_str(value), yyjson_get_len(value)};
    auto result = parse_hash_hex(text, out);
    if (!result) return result;
    hex_out.assign(text);
    return success();
}

RpcError parse_wide_hex(std::string_view wide_hex, UInt128& out,
                        std::string& detail) {
    if (wide_hex.size() < 3 || wide_hex[0] != '0' || wide_hex[1] != 'x') {
        detail = "wide_difficulty must be canonical 0x lowercase hex";
        return RpcError::difficulty_inconsistent;
    }
    const auto digits = wide_hex.substr(2);
    if (digits.empty() || (digits.size() > 1 && digits[0] == '0')) {
        detail = "wide_difficulty must not have leading zeroes";
        return RpcError::difficulty_inconsistent;
    }
    for (const char c : digits) {
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) {
            detail = "wide_difficulty must be lowercase hexadecimal";
            return RpcError::difficulty_inconsistent;
        }
    }
    if (digits.size() > 32) {
        detail = "wide_difficulty exceeds 128 bits";
        return RpcError::difficulty_overflow;
    }
    UInt128 value{};
    std::size_t nibble_index = 0;
    for (auto it = digits.rbegin(); it != digits.rend(); ++it, ++nibble_index) {
        const int nybble = hex_nybble(*it);
        if (nybble < 0) {
            detail = "wide_difficulty contains non-hex data";
            return RpcError::difficulty_overflow;
        }
        const std::size_t word_index = nibble_index / 8;
        const unsigned shift = static_cast<unsigned>((nibble_index % 8) * 4);
        value.words[word_index] |= static_cast<std::uint32_t>(nybble) << shift;
    }
    out = value;
    return RpcError::none;
}

RpcParseOutcome read_wide_difficulty_fields_impl(
    yyjson_val* object, std::string_view low_field, std::string_view top_field,
    std::string_view wide_field, bool require_nonzero,
    WideDifficultyFields& out) {
    yyjson_val* low_value = field(object, std::string(low_field).c_str());
    yyjson_val* top_value = field(object, std::string(top_field).c_str());
    yyjson_val* wide_value = field(object, std::string(wide_field).c_str());
    if (low_value == nullptr || top_value == nullptr || wide_value == nullptr)
        return failure(RpcError::response_missing_field,
                       "missing wide difficulty field");
    if (!yyjson_is_raw(low_value) || !yyjson_is_raw(top_value))
        return failure(RpcError::response_field_type,
                       "difficulty low/top fields must be exact numbers");
    if (!yyjson_is_str(wide_value))
        return failure(RpcError::response_field_type,
                       "wide difficulty field must be a string");
    const std::string_view low_text{yyjson_get_raw(low_value), yyjson_get_len(low_value)};
    const std::string_view top_text{yyjson_get_raw(top_value), yyjson_get_len(top_value)};
    const std::string_view wide_text{yyjson_get_str(wide_value), yyjson_get_len(wide_value)};
    auto canonical_decimal = [](std::string_view text) {
        if (text.empty() || (text.size() > 1 && text[0] == '0')) return false;
        for (const char c : text) {
            if (c < '0' || c > '9') return false;
        }
        return true;
    };
    if (!canonical_decimal(low_text) || !canonical_decimal(top_text))
        return failure(RpcError::response_field_bounds,
                       "difficulty low/top fields must be canonical unsigned decimals");
    WideDifficultyFields parsed;
    std::string detail;
    const RpcError error = parse_wide_difficulty(low_text, top_text, wide_text,
                                                 parsed, detail);
    if (error != RpcError::none)
        return failure(error, detail.empty() ? "invalid wide difficulty fields" : detail);
    if (require_nonzero && parsed.value.is_zero())
        return failure(RpcError::difficulty_zero, "zero network difficulty");
    out = std::move(parsed);
    return success();
}

RpcParseOutcome parse_envelope(yyjson_val* root, std::string_view expected_id,
                               std::int64_t& rpc_error_code,
                               yyjson_val*& result_or_null, bool& is_error) {
    std::string bad_field;
    if (!object_has_only_fields(root, {"jsonrpc", "id", "result", "error"},
                                bad_field))
        return failure(RpcError::response_unexpected_structure,
                       "unexpected top-level response field: " + bad_field);
    std::string version;
    auto version_result = read_string_field(root, "jsonrpc", version, 16, false);
    if (!version_result) return version_result;
    if (version != "2.0")
        return failure(RpcError::jsonrpc_invalid, "jsonrpc must be \"2.0\"");
    yyjson_val* id_value = field(root, "id");
    if (id_value == nullptr)
        return failure(RpcError::response_missing_field, "missing response id");
    if (!yyjson_is_str(id_value) || yyjson_is_raw(id_value))
        return failure(RpcError::response_id_mismatch,
                       "response id must be the exact string request id");
    const std::string_view id_text{yyjson_get_str(id_value), yyjson_get_len(id_value)};
    if (id_text != expected_id)
        return failure(RpcError::response_id_mismatch,
                       "response id does not match request id");
    yyjson_val* result = field(root, "result");
    yyjson_val* error = field(root, "error");
    if (result != nullptr && error != nullptr)
        return failure(RpcError::response_unexpected_structure,
                       "response contains both result and error");
    if (error != nullptr) {
        is_error = true;
        if (!yyjson_is_obj(error))
            return failure(RpcError::response_field_type, "error must be object");
        if (!object_has_only_fields(error, {"code", "message"}, bad_field))
            return failure(RpcError::response_unexpected_structure,
                           "unexpected error field: " + bad_field);
        std::int64_t code = 0;
        yyjson_val* code_value = field(error, "code");
        if (code_value == nullptr)
            return failure(RpcError::response_missing_field, "missing error code");
        if (!yyjson_is_raw(code_value))
            return failure(RpcError::response_field_type,
                           "error code must be exact integer");
        const std::string_view code_text{yyjson_get_raw(code_value),
                                         yyjson_get_len(code_value)};
        if (code_text.empty())
            return failure(RpcError::response_field_bounds, "empty error code");
        std::size_t position = 0;
        bool negative = false;
        if (code_text[0] == '-') {
            negative = true;
            position = 1;
        }
        if (position >= code_text.size() ||
            code_text.size() - position > 19 ||
            (code_text.size() - position > 1 && code_text[position] == '0'))
            return failure(RpcError::response_field_bounds, "invalid error code");
        std::uint64_t magnitude = 0;
        for (std::size_t i = position; i < code_text.size(); ++i) {
            const char c = code_text[i];
            if (c < '0' || c > '9')
                return failure(RpcError::response_field_bounds, "invalid error code");
            magnitude = magnitude * 10 + static_cast<std::uint64_t>(c - '0');
        }
        if (magnitude > static_cast<std::uint64_t>(
                            std::numeric_limits<std::int64_t>::max()))
            return failure(RpcError::response_field_bounds, "error code overflow");
        code = negative ? -static_cast<std::int64_t>(magnitude)
                        : static_cast<std::int64_t>(magnitude);
        std::string message;
        auto message_result = read_string_field(error, "message", message,
                                                max_error_message_bytes, true);
        if (!message_result) return message_result;
        rpc_error_code = code;
        result_or_null = nullptr;
        return failure(RpcError::rpc_error, "daemon returned JSON-RPC error",
                       code);
    }
    if (result == nullptr)
        return failure(RpcError::response_missing_field, "missing result field");
    result_or_null = result;
    return success();
}

std::string template_id_for(const Bytes& template_blob, const Bytes& hashing_blob,
                            const TemplateMetadata& metadata) {
    Bytes input;
    input.reserve(16 + template_blob.size() + hashing_blob.size());
    for (unsigned shift = 0; shift < 64; shift += 8)
        input.push_back(static_cast<std::uint8_t>((metadata.height >> shift) & 0xffu));
    input.insert(input.end(), metadata.previous_hash.begin(), metadata.previous_hash.end());
    const std::string diff = format_uint128_decimal(metadata.network_difficulty);
    input.insert(input.end(), diff.begin(), diff.end());
    input.insert(input.end(), template_blob.begin(), template_blob.end());
    input.insert(input.end(), hashing_blob.begin(), hashing_blob.end());
    const auto digest = consensus::keccak256(input);
    return "swapd-" + encode_hex(digest);
}

} // namespace

std::string_view describe(RpcOperation operation) noexcept {
    switch (operation) {
    case RpcOperation::get_info: return "get_info";
    case RpcOperation::get_block_template: return "getblocktemplate";
    case RpcOperation::get_block_header_by_height: return "getblockheaderbyheight";
    case RpcOperation::get_block_header_by_hash: return "getblockheaderbyhash";
    case RpcOperation::submit_block: return "submitblock";
    }
    return "unknown";
}

std::string_view describe(RpcError error) noexcept {
    switch (error) {
    case RpcError::none: return "ok";
    case RpcError::invalid_endpoint: return "invalid endpoint";
    case RpcError::connect_refused: return "connection refused";
    case RpcError::connect_timeout: return "connect timeout";
    case RpcError::connection_reset: return "connection reset";
    case RpcError::timeout: return "request timeout";
    case RpcError::transport_io: return "transport I/O error";
    case RpcError::cancelled: return "cancelled";
    case RpcError::http_status: return "HTTP status not 200";
    case RpcError::http_header_bounds: return "HTTP header bound exceeded";
    case RpcError::http_malformed: return "malformed HTTP response";
    case RpcError::http_unsupported_encoding: return "unsupported HTTP encoding";
    case RpcError::http_unsupported_content_type: return "unsupported Content-Type";
    case RpcError::http_body_too_large: return "HTTP body too large";
    case RpcError::http_truncated: return "truncated HTTP response";
    case RpcError::json_malformed: return "malformed JSON";
    case RpcError::json_bounds: return "JSON bound exceeded";
    case RpcError::json_duplicate_key: return "duplicate JSON key";
    case RpcError::json_root_not_object: return "JSON root not object";
    case RpcError::jsonrpc_invalid: return "invalid jsonrpc version";
    case RpcError::response_id_mismatch: return "response id mismatch";
    case RpcError::rpc_error: return "daemon JSON-RPC error";
    case RpcError::response_unexpected_structure: return "unexpected response structure";
    case RpcError::response_missing_field: return "missing required field";
    case RpcError::response_field_type: return "wrong field type";
    case RpcError::response_field_bounds: return "field value out of bounds";
    case RpcError::difficulty_zero: return "zero difficulty";
    case RpcError::difficulty_overflow: return "difficulty overflow";
    case RpcError::difficulty_inconsistent: return "inconsistent wide difficulty";
    case RpcError::invalid_hash_hex: return "invalid hash hex";
    case RpcError::invalid_blob_hex: return "invalid blob hex";
    case RpcError::blob_too_large: return "blob exceeds bound";
    case RpcError::untrusted_response: return "untrusted daemon response";
    case RpcError::status_not_ok: return "daemon status is not OK";
    case RpcError::node_busy: return "daemon core busy/unsynchronized";
    case RpcError::template_validation_failed: return "template validation failed";
    case RpcError::authorization_denied: return "transmission authorization denied";
    case RpcError::stop_requested: return "bridge stopping";
    }
    return "unknown RPC error";
}

bool rpc_error_is_transport(RpcError error) noexcept {
    switch (error) {
    case RpcError::invalid_endpoint:
    case RpcError::connect_refused:
    case RpcError::connect_timeout:
    case RpcError::connection_reset:
    case RpcError::timeout:
    case RpcError::transport_io:
    case RpcError::cancelled:
    case RpcError::authorization_denied:
    case RpcError::http_status:
    case RpcError::http_header_bounds:
    case RpcError::http_malformed:
    case RpcError::http_unsupported_encoding:
    case RpcError::http_unsupported_content_type:
    case RpcError::http_body_too_large:
    case RpcError::http_truncated:
        return true;
    default:
        return false;
    }
}

bool rpc_error_is_http(RpcError error) noexcept {
    return error == RpcError::http_status || error == RpcError::http_header_bounds ||
           error == RpcError::http_malformed ||
           error == RpcError::http_unsupported_encoding ||
           error == RpcError::http_unsupported_content_type ||
           error == RpcError::http_body_too_large ||
           error == RpcError::http_truncated;
}

bool rpc_error_is_json(RpcError error) noexcept {
    return error == RpcError::json_malformed || error == RpcError::json_bounds ||
           error == RpcError::json_duplicate_key ||
           error == RpcError::json_root_not_object ||
           error == RpcError::jsonrpc_invalid ||
           error == RpcError::response_id_mismatch ||
           error == RpcError::response_unexpected_structure ||
           error == RpcError::response_missing_field ||
           error == RpcError::response_field_type ||
           error == RpcError::response_field_bounds;
}

bool rpc_error_is_protocol(RpcError error) noexcept {
    return rpc_error_is_json(error) || error == RpcError::rpc_error ||
           error == RpcError::difficulty_zero ||
           error == RpcError::difficulty_overflow ||
           error == RpcError::difficulty_inconsistent ||
           error == RpcError::invalid_hash_hex ||
           error == RpcError::invalid_blob_hex ||
           error == RpcError::blob_too_large ||
           error == RpcError::untrusted_response ||
           error == RpcError::status_not_ok ||
           error == RpcError::node_busy ||
           error == RpcError::template_validation_failed;
}

RpcError parse_wide_difficulty_fields(std::string_view wide_hex, std::uint64_t low64,
                                      std::uint64_t top64, WideDifficultyFields& out,
                                      std::string& detail) {
    UInt128 wide_value{};
    const auto hex_error = parse_wide_hex(wide_hex, wide_value, detail);
    if (hex_error != RpcError::none) return hex_error;
    UInt128 combined{};
    combined.words[0] = static_cast<std::uint32_t>(low64 & 0xffffffffu);
    combined.words[1] = static_cast<std::uint32_t>(low64 >> 32);
    combined.words[2] = static_cast<std::uint32_t>(top64 & 0xffffffffu);
    combined.words[3] = static_cast<std::uint32_t>(top64 >> 32);
    if (combined.is_zero()) {
        detail = "zero difficulty";
        return RpcError::difficulty_zero;
    }
    if (wide_value != combined) {
        detail = "wide_difficulty disagrees with low/top difficulty fields";
        return RpcError::difficulty_inconsistent;
    }
    out.low64 = low64;
    out.top64 = top64;
    out.wide_hex.assign(wide_hex);
    out.value = combined;
    return RpcError::none;
}

RpcError parse_wide_difficulty(std::string_view low_text, std::string_view top_text,
                               std::string_view wide_hex, WideDifficultyFields& out,
                               std::string& detail) {
    if (low_text.empty() || (low_text.size() > 1 && low_text[0] == '0')) {
        detail = "difficulty low field is not canonical unsigned decimal";
        return RpcError::difficulty_inconsistent;
    }
    if (top_text.empty() || (top_text.size() > 1 && top_text[0] == '0')) {
        detail = "difficulty_top64 is not canonical unsigned decimal";
        return RpcError::difficulty_inconsistent;
    }
    const auto low = parse_uint64_decimal(low_text);
    if (!low) {
        detail = "difficulty low field is not exact uint64";
        return low.error == NumberError::overflow ? RpcError::difficulty_overflow
                                                  : RpcError::difficulty_inconsistent;
    }
    const auto top = parse_uint64_decimal(top_text);
    if (!top) {
        detail = "difficulty_top64 is not exact uint64";
        return top.error == NumberError::overflow ? RpcError::difficulty_overflow
                                                  : RpcError::difficulty_inconsistent;
    }
    return parse_wide_difficulty_fields(wide_hex, low.value, top.value, out, detail);
}

std::string format_wide_difficulty_hex(const UInt128& value) {
    static constexpr char digits[] = "0123456789abcdef";
    if (value.is_zero()) return "0x0";
    std::string hex;
    hex.reserve(32);
    bool started = false;
    for (int word_index = 3; word_index >= 0; --word_index) {
        const auto word = value.words[static_cast<std::size_t>(word_index)];
        for (int shift = 28; shift >= 0; shift -= 4) {
            const auto digit = static_cast<unsigned>((word >> shift) & 0xfu);
            if (!started && digit == 0) continue;
            started = true;
            hex.push_back(digits[digit]);
        }
    }
    if (hex.empty()) hex = "0";
    return "0x" + hex;
}

std::string make_rpc_request_id(std::uint64_t session_id, std::uint64_t generation,
                                RpcOperation operation) {
    std::string op;
    switch (operation) {
    case RpcOperation::get_info: op = "i"; break;
    case RpcOperation::get_block_template: op = "t"; break;
    case RpcOperation::get_block_header_by_height: op = "h"; break;
    case RpcOperation::get_block_header_by_hash: op = "b"; break;
    case RpcOperation::submit_block: op = "s"; break;
    }
    return "mp004-" + std::to_string(session_id) + "-" +
           std::to_string(generation) + "-" + op;
}

std::string build_get_info_request(std::string_view id) {
    return "{\"jsonrpc\":\"2.0\",\"id\":" + quote_json(id) +
           ",\"method\":\"get_info\",\"params\":{\"client\":\"\"}}";
}

std::string build_get_block_template_request(
    std::string_view id, const GetBlockTemplateRequestParams& params) {
    return "{\"jsonrpc\":\"2.0\",\"id\":" + quote_json(id) +
           ",\"method\":\"getblocktemplate\",\"params\":{\"reserve_size\":" +
           std::to_string(params.reserve_size) + ",\"wallet_address\":" +
           quote_json(params.wallet_address) + ",\"prev_block\":" +
           quote_json(params.prev_block) + ",\"extra_nonce\":" +
           quote_json(params.extra_nonce) + "}}";
}

std::string build_get_block_header_by_height_request(std::string_view id,
                                                     std::uint64_t height) {
    return "{\"jsonrpc\":\"2.0\",\"id\":" + quote_json(id) +
           ",\"method\":\"getblockheaderbyheight\",\"params\":{\"client\":\"\",\"height\":" +
           std::to_string(height) + ",\"fill_pow_hash\":false}}";
}

std::string build_get_block_header_by_hash_request(std::string_view id,
                                                   std::string_view hash_hex) {
    return "{\"jsonrpc\":\"2.0\",\"id\":" + quote_json(id) +
           ",\"method\":\"getblockheaderbyhash\",\"params\":{\"client\":\"\",\"hash\":" +
           quote_json(hash_hex) + ",\"hashes\":[],\"fill_pow_hash\":false}}";
}

std::string build_submit_block_request(std::string_view id,
                                       std::string_view block_hex) {
    return "{\"jsonrpc\":\"2.0\",\"id\":" + quote_json(id) +
           ",\"method\":\"submitblock\",\"params\":[" + quote_json(block_hex) + "]}";
}

std::string_view describe(DaemonStatusCategory category) noexcept {
    switch (category) {
    case DaemonStatusCategory::synchronized: return "synchronized";
    case DaemonStatusCategory::daemon_unavailable: return "daemon_unavailable";
    case DaemonStatusCategory::missing_peers: return "missing_peers";
    case DaemonStatusCategory::synchronizing: return "synchronizing";
    case DaemonStatusCategory::unsynchronized: return "unsynchronized";
    }
    return "unsynchronized";
}

DaemonStatusCategory classify_daemon_status(
    const GetInfoResult& info, bool isolated_single_node) noexcept {
    if (info.untrusted || info.height == 0)
        return DaemonStatusCategory::daemon_unavailable;
    if (info.offline && !isolated_single_node)
        return DaemonStatusCategory::daemon_unavailable;
    if (info.target_height != 0) {
        if (info.height < info.target_height)
            return DaemonStatusCategory::synchronizing;
        // Reaching a sync target is not peer evidence: normal connected-network
        // mining still requires at least one peer.
        if (isolated_single_node) return DaemonStatusCategory::synchronized;
        if (info.outgoing_connections_count == 0 &&
            info.incoming_connections_count == 0)
            return DaemonStatusCategory::missing_peers;
        return DaemonStatusCategory::synchronized;
    }
    if (isolated_single_node) return DaemonStatusCategory::synchronized;
    // target_height == 0 is legitimate on a synced daemon only when a peer
    // connection exists and the status describes a real chain tip.
    if (info.top_block_hash == Hash32{})
        return DaemonStatusCategory::unsynchronized;
    if (info.outgoing_connections_count == 0 &&
        info.incoming_connections_count == 0)
        return DaemonStatusCategory::missing_peers;
    return DaemonStatusCategory::synchronized;
}

bool daemon_status_synchronized(const GetInfoResult& info,
                                bool isolated_single_node) noexcept {
    return classify_daemon_status(info, isolated_single_node) ==
           DaemonStatusCategory::synchronized;
}

RpcParseOutcome parse_get_info_response(std::string_view body,
                                        std::string_view expected_id,
                                        const DaemonRpcLimits& limits,
                                        GetInfoResult& result) {
    JsonDocument document;
    RpcParseOutcome parse_error;
    if (!document.open(body, limits, parse_error)) return parse_error;
    yyjson_val* result_value = nullptr;
    bool is_error = false;
    std::int64_t rpc_code = 0;
    auto envelope = parse_envelope(document.root(), expected_id, rpc_code,
                                   result_value, is_error);
    if (!envelope) return envelope;
    if (!yyjson_is_obj(result_value))
        return failure(RpcError::response_field_type, "result must be object");
    std::string bad_field;
    static constexpr const char* allowed[] = {
        "status", "untrusted", "credits", "top_hash", "height", "target_height",
        "difficulty", "wide_difficulty", "difficulty_top64", "target", "tx_count",
        "tx_pool_size", "alt_blocks_count", "outgoing_connections_count",
        "incoming_connections_count", "rpc_connections_count", "white_peerlist_size",
        "grey_peerlist_size", "mainnet", "testnet", "stagenet", "nettype",
        "top_block_hash", "cumulative_difficulty", "wide_cumulative_difficulty",
        "cumulative_difficulty_top64", "block_size_limit", "block_weight_limit",
        "block_size_median", "block_weight_median", "start_time", "free_space",
        "offline", "bootstrap_daemon_address", "height_without_bootstrap",
        "was_bootstrap_ever_used", "database_size", "update_available", "version"};
    std::set<std::string_view> allowed_set;
    for (const char* name : allowed) allowed_set.emplace(name);
    yyjson_obj_iter iterator = yyjson_obj_iter_with(result_value);
    while (yyjson_val* key = yyjson_obj_iter_next(&iterator)) {
        const std::string_view name{yyjson_get_str(key), yyjson_get_len(key)};
        if (!allowed_set.contains(name))
            return failure(RpcError::response_unexpected_structure,
                           "unexpected get_info field: " + std::string(name));
    }
    static constexpr const char* required[] = {
        "status", "untrusted", "credits", "top_hash", "height", "target_height",
        "difficulty", "wide_difficulty", "difficulty_top64", "target", "tx_count",
        "tx_pool_size", "alt_blocks_count", "outgoing_connections_count",
        "incoming_connections_count", "rpc_connections_count", "white_peerlist_size",
        "grey_peerlist_size", "mainnet", "testnet", "stagenet", "nettype",
        "top_block_hash", "cumulative_difficulty", "wide_cumulative_difficulty",
        "cumulative_difficulty_top64", "block_size_limit", "block_size_median",
        "start_time", "free_space", "offline", "bootstrap_daemon_address",
        "height_without_bootstrap", "was_bootstrap_ever_used", "database_size",
        "update_available", "version"};
    for (const char* name : required) {
        if (field(result_value, name) == nullptr)
            return failure(RpcError::response_missing_field,
                           std::string("missing get_info field: ") + name);
    }
    std::string status;
    auto result_status = read_string_field(result_value, "status", status, 64, false);
    if (!result_status) return result_status;
    if (status == "BUSY") return failure(RpcError::node_busy, "get_info status BUSY");
    if (status != "OK") return failure(RpcError::status_not_ok, "get_info status not OK");
    bool untrusted = false;
    auto untrusted_result = read_bool_field(result_value, "untrusted", untrusted);
    if (!untrusted_result) return untrusted_result;
    if (untrusted) return failure(RpcError::untrusted_response, "get_info untrusted response");
    std::uint64_t ignored_u64 = 0;
    for (const char* name : {"credits", "target", "tx_count", "tx_pool_size",
                             "alt_blocks_count", "rpc_connections_count",
                             "white_peerlist_size", "grey_peerlist_size",
                             "block_size_limit", "block_size_median", "start_time",
                             "free_space", "height_without_bootstrap", "database_size"}) {
        auto parsed = read_u64_field(result_value, name, ignored_u64);
        if (!parsed) return parsed;
    }
    auto outgoing = read_u64_field(result_value, "outgoing_connections_count",
                                   result.outgoing_connections_count);
    if (!outgoing) return outgoing;
    auto incoming = read_u64_field(result_value, "incoming_connections_count",
                                   result.incoming_connections_count);
    if (!incoming) return incoming;
    for (const char* name : {"block_weight_limit", "block_weight_median"}) {
        auto parsed = read_u64_field(result_value, name, ignored_u64, false);
        if (!parsed) return parsed;
    }
    for (const char* name : {"mainnet", "testnet", "stagenet", "offline",
                             "was_bootstrap_ever_used", "update_available"}) {
        bool flag = false;
        auto parsed = read_bool_field(result_value, name, flag);
        if (!parsed) return parsed;
        if (std::string_view(name) == "mainnet") result.mainnet = flag;
        else if (std::string_view(name) == "testnet") result.testnet = flag;
        else if (std::string_view(name) == "stagenet") result.stagenet = flag;
        else if (std::string_view(name) == "offline") result.offline = flag;
    }
    auto nettype_result = read_string_field(result_value, "nettype", result.nettype, 32, false);
    if (!nettype_result) return nettype_result;
    std::string version;
    auto version_result = read_string_field(result_value, "version", result.version, 128, true);
    if (!version_result) return version_result;
    std::string top_hash_text;
    auto top_hash_result = read_hash_field(result_value, "top_block_hash",
                                           result.top_block_hash, top_hash_text);
    if (!top_hash_result) return top_hash_result;
    result.top_block_hash_hex = std::move(top_hash_text);
    std::string base_top_hash;
    auto base_top_result = read_string_field(result_value, "top_hash", base_top_hash, 256, true);
    if (!base_top_result) return base_top_result;
    std::string bootstrap_address;
    auto bootstrap_result = read_string_field(result_value, "bootstrap_daemon_address",
                                              bootstrap_address, 256, true);
    if (!bootstrap_result) return bootstrap_result;
    WideDifficultyFields diff;
    auto diff_result = read_wide_difficulty_fields_impl(
        result_value, "difficulty", "difficulty_top64", "wide_difficulty", true, diff);
    if (!diff_result) return diff_result;
    result.difficulty = diff.value;
    auto cum_result = read_wide_difficulty_fields_impl(
        result_value, "cumulative_difficulty", "cumulative_difficulty_top64",
        "wide_cumulative_difficulty", true, diff);
    if (!cum_result) return cum_result;
    std::uint64_t height = 0;
    auto height_result = read_u64_field(result_value, "height", height);
    if (!height_result) return height_result;
    std::uint64_t target_height = 0;
    auto target_result = read_u64_field(result_value, "target_height", target_height);
    if (!target_result) return target_result;
    if (height == 0)
        return failure(RpcError::response_field_bounds, "get_info height must be positive");
    result.height = height;
    result.target_height = target_height;
    result.untrusted = false;
    (void)bad_field;
    return success();
}

RpcParseOutcome parse_get_block_template_response(
    std::string_view body, std::string_view expected_id,
    const GetBlockTemplateRequestParams& request,
    const DaemonRpcLimits& limits, GetBlockTemplateResult& result) {
    JsonDocument document;
    RpcParseOutcome parse_error;
    if (!document.open(body, limits, parse_error)) return parse_error;
    yyjson_val* result_value = nullptr;
    bool is_error = false;
    std::int64_t rpc_code = 0;
    auto envelope = parse_envelope(document.root(), expected_id, rpc_code,
                                   result_value, is_error);
    if (!envelope) {
        // Official v3.4.1 on_getblocktemplate answers a not-yet-synchronized
        // core with JSON-RPC error -9 CORE_BUSY ("Core is busy",
        // core_rpc_server.cpp 1705-1710), not a BUSY result status (that form
        // belongs to submitblock/generateblocks via CHECK_CORE_READY). Both
        // must classify as core-busy so work is withdrawn immediately.
        if (envelope.error == RpcError::rpc_error && rpc_code == -9)
            return failure(RpcError::node_busy, "getblocktemplate core busy (-9)", -9);
        return envelope;
    }
    if (!yyjson_is_obj(result_value))
        return failure(RpcError::response_field_type, "result must be object");
    static constexpr const char* allowed[] = {
        "status", "untrusted", "difficulty", "wide_difficulty", "difficulty_top64",
        "height", "reserved_offset", "expected_reward", "prev_hash", "seed_height",
        "seed_hash", "next_seed_hash", "blocktemplate_blob", "blockhashing_blob"};
    std::set<std::string_view> allowed_set;
    for (const char* name : allowed) allowed_set.emplace(name);
    yyjson_obj_iter iterator = yyjson_obj_iter_with(result_value);
    while (yyjson_val* key = yyjson_obj_iter_next(&iterator)) {
        const std::string_view name{yyjson_get_str(key), yyjson_get_len(key)};
        if (!allowed_set.contains(name))
            return failure(RpcError::response_unexpected_structure,
                           "unexpected getblocktemplate field: " + std::string(name));
    }
    for (const char* name : allowed) {
        if (field(result_value, name) == nullptr)
            return failure(RpcError::response_missing_field,
                           std::string("missing getblocktemplate field: ") + name);
    }
    std::string status;
    auto status_result = read_string_field(result_value, "status", status, 64, false);
    if (!status_result) return status_result;
    if (status == "BUSY") return failure(RpcError::node_busy, "getblocktemplate core busy");
    if (status != "OK")
        return failure(RpcError::status_not_ok, "getblocktemplate status not OK");
    bool untrusted = false;
    auto untrusted_result = read_bool_field(result_value, "untrusted", untrusted);
    if (!untrusted_result) return untrusted_result;
    if (untrusted)
        return failure(RpcError::untrusted_response,
                       "getblocktemplate untrusted response");
    WideDifficultyFields diff;
    auto diff_result = read_wide_difficulty_fields_impl(
        result_value, "difficulty", "difficulty_top64", "wide_difficulty", true, diff);
    if (!diff_result) return diff_result;
    GetBlockTemplateResult parsed;
    parsed.difficulty = diff.value;
    auto height_result = read_u64_field(result_value, "height", parsed.height);
    if (!height_result) return height_result;
    if (parsed.height == 0)
        return failure(RpcError::response_field_bounds,
                       "getblocktemplate height must be positive");
    auto reserved_result = read_u64_field(result_value, "reserved_offset",
                                          parsed.reserved_offset);
    if (!reserved_result) return reserved_result;
    auto reward_result = read_u64_field(result_value, "expected_reward",
                                        parsed.expected_reward);
    if (!reward_result) return reward_result;
    auto seed_height_result = read_u64_field(result_value, "seed_height",
                                             parsed.seed_height);
    if (!seed_height_result) return seed_height_result;
    auto prev_result = read_hash_field(result_value, "prev_hash", parsed.prev_hash,
                                       parsed.prev_hash_hex);
    if (!prev_result) return prev_result;
    auto seed_hash_result = read_string_field(result_value, "seed_hash",
                                              parsed.seed_hash, 128, true);
    if (!seed_hash_result) return seed_hash_result;
    auto next_seed_result = read_string_field(result_value, "next_seed_hash",
                                              parsed.next_seed_hash, 128, true);
    if (!next_seed_result) return next_seed_result;
    yyjson_val* template_value = field(result_value, "blocktemplate_blob");
    if (!yyjson_is_str(template_value))
        return failure(RpcError::response_field_type,
                       "blocktemplate_blob must be a string");
    const std::string_view template_hex{yyjson_get_str(template_value),
                                        yyjson_get_len(template_value)};
    if (template_hex.size() > max_block_template_bytes * 2)
        return failure(RpcError::blob_too_large, "blocktemplate_blob exceeds 1 MiB");
    auto template_blob = decode_hex(template_hex, max_block_template_bytes);
    if (!template_blob || template_blob->empty())
        return failure(RpcError::invalid_blob_hex, "invalid blocktemplate_blob hex");
    yyjson_val* hashing_value = field(result_value, "blockhashing_blob");
    if (!yyjson_is_str(hashing_value))
        return failure(RpcError::response_field_type,
                       "blockhashing_blob must be a string");
    const std::string_view hashing_hex{yyjson_get_str(hashing_value),
                                       yyjson_get_len(hashing_value)};
    if (hashing_hex.size() > max_pre_pow_bytes * 2)
        return failure(RpcError::blob_too_large, "blockhashing_blob exceeds bound");
    auto hashing_blob = decode_hex(hashing_hex, max_pre_pow_bytes);
    if (!hashing_blob || hashing_blob->empty())
        return failure(RpcError::invalid_blob_hex, "invalid blockhashing_blob hex");
    if (parsed.reserved_offset > template_blob->size())
        return failure(RpcError::response_field_bounds,
                       "reserved_offset exceeds blocktemplate_blob");
    if (request.reserve_size > 0) {
        if (parsed.reserved_offset == 0 ||
            parsed.reserved_offset > template_blob->size() ||
            request.reserve_size > template_blob->size() - parsed.reserved_offset)
            return failure(RpcError::response_field_bounds,
                           "reserved_offset/reserve_size outside blocktemplate_blob");
    }
    TemplateMetadata metadata;
    metadata.height = parsed.height;
    metadata.previous_hash = parsed.prev_hash;
    metadata.network_difficulty = parsed.difficulty;
    parsed.template_id = template_id_for(*template_blob, *hashing_blob, metadata);
    const auto validation_start = std::chrono::steady_clock::now();
    auto admitted = admit_block_template(parsed.template_id, *template_blob,
                                         *hashing_blob, metadata);
    const auto validation_end = std::chrono::steady_clock::now();
    parsed.validation_ns = static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(
            validation_end - validation_start)
            .count());
    if (!admitted) {
        return failure(RpcError::template_validation_failed,
                       std::string("template admission failed: ") +
                           std::string(describe(admitted.error)));
    }
    parsed.block_template_blob = std::move(*template_blob);
    parsed.block_hashing_blob = std::move(*hashing_blob);
    parsed.snapshot = std::move(admitted.snapshot);
    parsed.untrusted = false;
    result = std::move(parsed);
    return success();
}

RpcParseOutcome parse_get_block_header_response(
    std::string_view body, std::string_view expected_id,
    const DaemonRpcLimits& limits, BlockHeaderResult& result) {
    JsonDocument document;
    RpcParseOutcome parse_error;
    if (!document.open(body, limits, parse_error)) return parse_error;
    yyjson_val* result_value = nullptr;
    bool is_error = false;
    std::int64_t rpc_code = 0;
    auto envelope = parse_envelope(document.root(), expected_id, rpc_code,
                                   result_value, is_error);
    if (!envelope) return envelope;
    if (!yyjson_is_obj(result_value))
        return failure(RpcError::response_field_type, "result must be object");
    std::set<std::string_view> allowed_set = {
        "status", "untrusted", "credits", "top_hash", "block_header", "block_headers"};
    yyjson_obj_iter iter = yyjson_obj_iter_with(result_value);
    while (yyjson_val* key = yyjson_obj_iter_next(&iter)) {
        const std::string_view name{yyjson_get_str(key), yyjson_get_len(key)};
        if (!allowed_set.contains(name))
            return failure(RpcError::response_unexpected_structure,
                           "unexpected header response field: " + std::string(name));
    }
    // MP-008B: `block_headers` is part of the by-hash reply only. A real
    // v3.4.1 daemon's getblockheaderbyheight and get_last_block_header
    // replies carry just `block_header` (core_rpc_server_commands_defs.h
    // COMMAND_RPC_GET_BLOCK_HEADER_BY_HEIGHT), so it is optional here.
    for (const char* name : {"status", "untrusted", "credits", "top_hash",
                             "block_header"}) {
        if (field(result_value, name) == nullptr)
            return failure(RpcError::response_missing_field,
                           std::string("missing header response field: ") + name);
    }
    std::string status;
    auto status_result = read_string_field(result_value, "status", status, 64, false);
    if (!status_result) return status_result;
    if (status == "BUSY") return failure(RpcError::node_busy, "header core busy");
    if (status != "OK") return failure(RpcError::status_not_ok, "header status not OK");
    bool untrusted = false;
    auto untrusted_result = read_bool_field(result_value, "untrusted", untrusted);
    if (!untrusted_result) return untrusted_result;
    if (untrusted) return failure(RpcError::untrusted_response, "untrusted header");
    std::uint64_t ignored = 0;
    auto credits_result = read_u64_field(result_value, "credits", ignored);
    if (!credits_result) return credits_result;
    std::string base_top;
    auto base_top_result = read_string_field(result_value, "top_hash", base_top, 256, true);
    if (!base_top_result) return base_top_result;
    yyjson_val* headers = field(result_value, "block_headers");
    if (headers != nullptr && (!yyjson_is_arr(headers) || yyjson_arr_size(headers) != 0))
        return failure(RpcError::response_unexpected_structure,
                       "block_headers must be empty for single-header query");
    yyjson_val* header = field(result_value, "block_header");
    if (!yyjson_is_obj(header))
        return failure(RpcError::response_field_type, "block_header must be object");
    static constexpr const char* header_allowed[] = {
        "major_version", "minor_version", "timestamp", "prev_hash", "nonce",
        "orphan_status", "height", "depth", "hash", "difficulty",
        "wide_difficulty", "difficulty_top64", "cumulative_difficulty",
        "wide_cumulative_difficulty", "cumulative_difficulty_top64", "reward",
        "block_size", "block_weight", "num_txes", "pow_hash", "long_term_weight",
        "miner_tx_hash"};
    std::set<std::string_view> header_allowed_set;
    for (const char* name : header_allowed) header_allowed_set.emplace(name);
    yyjson_obj_iter header_iter = yyjson_obj_iter_with(header);
    while (yyjson_val* key = yyjson_obj_iter_next(&header_iter)) {
        const std::string_view name{yyjson_get_str(key), yyjson_get_len(key)};
        if (!header_allowed_set.contains(name))
            return failure(RpcError::response_unexpected_structure,
                           "unexpected block_header field: " + std::string(name));
    }
    for (const char* name : {"major_version", "minor_version", "timestamp",
                             "prev_hash", "nonce", "orphan_status", "height",
                             "depth", "hash", "difficulty", "wide_difficulty",
                             "difficulty_top64", "cumulative_difficulty",
                             "wide_cumulative_difficulty",
                             "cumulative_difficulty_top64", "reward", "block_size",
                             "num_txes", "pow_hash", "miner_tx_hash"}) {
        if (field(header, name) == nullptr)
            return failure(RpcError::response_missing_field,
                           std::string("missing block_header field: ") + name);
    }
    BlockHeaderResult parsed;
    std::uint32_t major = 0;
    std::uint32_t minor = 0;
    auto major_result = read_u32_field(header, "major_version", major);
    if (!major_result) return major_result;
    auto minor_result = read_u32_field(header, "minor_version", minor);
    if (!minor_result) return minor_result;
    if (major > 255 || minor > 255)
        return failure(RpcError::response_field_bounds, "header version exceeds uint8");
    parsed.major_version = static_cast<std::uint8_t>(major);
    parsed.minor_version = static_cast<std::uint8_t>(minor);
    auto timestamp_result = read_u64_field(header, "timestamp", parsed.timestamp);
    if (!timestamp_result) return timestamp_result;
    std::uint32_t nonce = 0;
    auto nonce_result = read_u32_field(header, "nonce", nonce);
    if (!nonce_result) return nonce_result;
    auto orphan_result = read_bool_field(header, "orphan_status", parsed.orphan_status);
    if (!orphan_result) return orphan_result;
    auto height_result = read_u64_field(header, "height", parsed.height);
    if (!height_result) return height_result;
    auto depth_result = read_u64_field(header, "depth", parsed.depth);
    if (!depth_result) return depth_result;
    auto prev_result = read_hash_field(header, "prev_hash", parsed.prev_hash,
                                       parsed.prev_hash_hex);
    if (!prev_result) return prev_result;
    auto hash_result = read_hash_field(header, "hash", parsed.hash, parsed.hash_hex);
    if (!hash_result) return hash_result;
    WideDifficultyFields diff;
    auto diff_result = read_wide_difficulty_fields_impl(
        header, "difficulty", "difficulty_top64", "wide_difficulty", true, diff);
    if (!diff_result) return diff_result;
    parsed.difficulty = diff.value;
    auto cum_result = read_wide_difficulty_fields_impl(
        header, "cumulative_difficulty", "cumulative_difficulty_top64",
        "wide_cumulative_difficulty", true, diff);
    if (!cum_result) return cum_result;
    for (const char* name : {"reward", "block_size", "num_txes"}) {
        auto parsed_u64 = read_u64_field(header, name, ignored);
        if (!parsed_u64) return parsed_u64;
    }
    for (const char* name : {"block_weight", "long_term_weight"}) {
        auto parsed_u64 = read_u64_field(header, name, ignored, false);
        if (!parsed_u64) return parsed_u64;
    }
    std::string pow_hash;
    auto pow_result = read_string_field(header, "pow_hash", pow_hash, 128, true);
    if (!pow_result) return pow_result;
    if (!pow_hash.empty()) {
        Hash32 ignored_hash{};
        auto pow_hash_result = parse_hash_hex(pow_hash, ignored_hash);
        if (!pow_hash_result) return pow_hash_result;
    }
    Hash32 miner_tx_hash{};
    std::string miner_tx_hex;
    auto miner_result = read_hash_field(header, "miner_tx_hash", miner_tx_hash,
                                        miner_tx_hex);
    if (!miner_result) return miner_result;
    parsed.untrusted = false;
    result = std::move(parsed);
    return success();
}

RpcParseOutcome parse_submit_block_response(std::string_view body,
                                            std::string_view expected_id,
                                            const DaemonRpcLimits& limits,
                                            SubmitBlockResult& result) {
    JsonDocument document;
    RpcParseOutcome parse_error;
    if (!document.open(body, limits, parse_error)) return parse_error;
    yyjson_val* result_value = nullptr;
    bool is_error = false;
    std::int64_t rpc_code = 0;
    auto envelope = parse_envelope(document.root(), expected_id, rpc_code,
                                   result_value, is_error);
    if (!envelope) return envelope;
    if (!yyjson_is_obj(result_value))
        return failure(RpcError::response_field_type, "result must be object");
    std::string bad_field;
    if (!object_has_only_fields(result_value, {"status", "untrusted"}, bad_field))
        return failure(RpcError::response_unexpected_structure,
                       "unexpected submitblock field: " + bad_field);
    if (field(result_value, "status") == nullptr ||
        field(result_value, "untrusted") == nullptr)
        return failure(RpcError::response_missing_field,
                       "missing submitblock status/untrusted field");
    SubmitBlockResult parsed;
    auto status_result = read_string_field(result_value, "status", parsed.status,
                                           64, false);
    if (!status_result) return status_result;
    auto untrusted_result = read_bool_field(result_value, "untrusted",
                                            parsed.untrusted);
    if (!untrusted_result) return untrusted_result;
    result = std::move(parsed);
    return success();
}

} // namespace tst::micropool
