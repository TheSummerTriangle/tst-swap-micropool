// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Swap MicroPool contributors
#pragma once

#include "tst/micropool/integer.hpp"
#include "tst/micropool/limits.hpp"
#include "tst/micropool/types.hpp"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace tst::micropool {

inline constexpr std::size_t max_wire_id_string_bytes = 128;
inline constexpr std::size_t max_login_bytes = 256;
inline constexpr std::size_t max_pass_bytes = 128;
inline constexpr std::size_t max_agent_bytes = 128;
inline constexpr std::size_t max_error_message_bytes = 512;

enum class ProtocolError {
    none,
    frame_too_large,
    malformed_json,
    json_bounds,
    duplicate_key,
    root_not_object,
    invalid_jsonrpc,
    missing_field,
    invalid_field_type,
    invalid_id,
    missing_method,
    invalid_method,
    unknown_method,
    invalid_params,
    invalid_integer,
    invalid_difficulty,
    invalid_login,
    invalid_proof,
    unsupported_edge_bits,
};

struct ParseError {
    ProtocolError code = ProtocolError::none;
    std::string detail;

    explicit operator bool() const noexcept { return code != ProtocolError::none; }
};

enum class Method {
    login,
    getjobtemplate,
    submit,
};

struct LoginParams {
    std::string raw_login;
    std::string login; // worker label before an optional fixed-difficulty '.'
    std::string pass;
    std::string agent;
    UInt128 difficulty = UInt128::from_u64(1);
    bool fixed_difficulty = false;
};

struct GetJobTemplateParams {};

struct SubmitParams {
    std::uint64_t height = 0;
    WireId job_id;
    std::uint32_t nonce = 0;
    ProofEdges proof{};
    bool has_edge_bits = false;
    std::uint32_t edge_bits = swap_edge_bits;
};

struct WireRequest {
    WireId id;
    Method method = Method::login;
    std::variant<LoginParams, GetJobTemplateParams, SubmitParams> params;
};

using RequestParseResult = std::variant<WireRequest, ParseError>;

// Offline wire primitives. These parse and validate one JSON-RPC request frame
// without sockets, authentication state, job state or proof verification.
RequestParseResult parse_request(std::string_view frame);

enum class SubmitOutcome {
    accepted,
    stale,
    rejected,
};

// Newline-terminated response encoders matching the legacy Swap JSON-RPC
// shapes. The caller owns dispatch, request correlation and state transitions.
std::string encode_login_ok(const WireId& id);
std::string encode_login_error(const WireId& id, int code, std::string_view message);
std::string encode_job_error(const WireId& id, int code, std::string_view message);
std::string encode_submit_response(const WireId& id, SubmitOutcome outcome,
                                   int error_code = 0, std::string_view message = {});

struct Job;
std::string encode_job_response(const WireId& id, const Job& job);

std::string encode_hex(std::span<const std::uint8_t> bytes);
std::optional<Bytes> decode_hex(std::string_view text, std::size_t max_bytes);

std::string_view describe(ProtocolError error) noexcept;

} // namespace tst::micropool
