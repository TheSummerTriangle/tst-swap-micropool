// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Swap MicroPool contributors
#pragma once

#include "tst/micropool/block_template.hpp"
#include "tst/micropool/integer.hpp"
#include "tst/micropool/limits.hpp"
#include "tst/micropool/types.hpp"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

namespace tst::micropool {

class TemplateSnapshot;

// Bounded JSON-RPC envelope/document limits for daemon responses.
struct DaemonRpcLimits {
    std::size_t max_response_bytes = 4 * 1024 * 1024;
    std::size_t max_json_arena_bytes = 8 * 1024 * 1024;
    std::size_t max_json_depth = 16;
    std::size_t max_json_tokens = 2048;
    std::size_t max_json_fields = 96;
    std::size_t max_string_bytes = 2 * max_block_template_bytes;
};

enum class RpcOperation : std::uint8_t {
    get_info,
    get_block_template,
    get_block_header_by_height,
    get_block_header_by_hash,
    submit_block,
};

std::string_view describe(RpcOperation operation) noexcept;

// Explicit client-side RPC/transport error classification. Each category is
// counted separately in bridge telemetry; raw response bodies and credentials
// are never included in error detail strings.
enum class RpcError {
    none,
    invalid_endpoint,
    connect_refused,
    connect_timeout,
    connection_reset,
    timeout,
    transport_io,
    cancelled,
    http_status,
    http_header_bounds,
    http_malformed,
    http_unsupported_encoding,
    http_unsupported_content_type,
    http_body_too_large,
    http_truncated,
    json_malformed,
    json_bounds,
    json_duplicate_key,
    json_root_not_object,
    jsonrpc_invalid,
    response_id_mismatch,
    rpc_error,
    response_unexpected_structure,
    response_missing_field,
    response_field_type,
    response_field_bounds,
    difficulty_zero,
    difficulty_overflow,
    difficulty_inconsistent,
    invalid_hash_hex,
    invalid_blob_hex,
    blob_too_large,
    untrusted_response,
    status_not_ok,
    node_busy,
    template_validation_failed,
    authorization_denied,
    stop_requested,
};

std::string_view describe(RpcError error) noexcept;
bool rpc_error_is_transport(RpcError error) noexcept;
bool rpc_error_is_http(RpcError error) noexcept;
bool rpc_error_is_json(RpcError error) noexcept;
bool rpc_error_is_protocol(RpcError error) noexcept;

struct GetInfoResult {
    bool untrusted = false;
    bool offline = false;
    bool mainnet = false;
    bool testnet = false;
    bool stagenet = false;
    std::uint64_t height = 0;
    std::uint64_t target_height = 0;
    std::uint64_t outgoing_connections_count = 0;
    std::uint64_t incoming_connections_count = 0;
    UInt128 difficulty{};
    std::string nettype;
    Hash32 top_block_hash{};
    std::string top_block_hash_hex;
    std::string version;
};

// Official Swap v3.4.1 get_info synchronization semantics. target_height is
// a sync-progress target, not a readiness flag: upstream initializes it to 0,
// sets it only when a peer reports a higher height, and can reset it to 0
// when no synchronizing connection remains. A fully synchronized node can
// therefore report target_height == 0 while holding a peer at the same tip.
// A positive target must be reached, and normal connected-network mining
// requires at least one connected peer independently of target_height; a zero
// target additionally requires a coherent positive-height chain. Only an
// explicitly opted-in isolated single-node testnet/fakechain daemon may
// authorize work without peers (while still requiring a positive target to be
// reached).
// Presentation/status classification of a validated get_info result. It is
// derived from the same predicate as daemon_status_synchronized(): only
// `synchronized` authorizes work; the other categories let operators
// distinguish an unreachable/unusable daemon, a peerless node and active
// synchronization without changing the admission decision.
enum class DaemonStatusCategory : std::uint8_t {
    synchronized,
    daemon_unavailable,
    missing_peers,
    synchronizing,
    unsynchronized,
};

std::string_view describe(DaemonStatusCategory category) noexcept;

DaemonStatusCategory classify_daemon_status(
    const GetInfoResult& info, bool isolated_single_node = false) noexcept;

bool daemon_status_synchronized(const GetInfoResult& info,
                                bool isolated_single_node = false) noexcept;

struct GetBlockTemplateResult {
    bool untrusted = false;
    std::uint64_t height = 0;
    std::uint64_t reserved_offset = 0;
    std::uint64_t expected_reward = 0;
    std::uint64_t seed_height = 0;
    UInt128 difficulty{};
    Hash32 prev_hash{};
    std::string prev_hash_hex;
    std::string seed_hash;
    std::string next_seed_hash;
    Bytes block_template_blob;
    Bytes block_hashing_blob;
    std::string template_id;
    std::shared_ptr<const TemplateSnapshot> snapshot;
    std::uint64_t validation_ns = 0;
};

struct BlockHeaderResult {
    bool untrusted = false;
    std::uint64_t height = 0;
    std::uint64_t depth = 0;
    std::uint64_t timestamp = 0;
    std::uint8_t major_version = 0;
    std::uint8_t minor_version = 0;
    bool orphan_status = false;
    UInt128 difficulty{};
    Hash32 prev_hash{};
    Hash32 hash{};
    std::string prev_hash_hex;
    std::string hash_hex;
};

struct SubmitBlockResult {
    bool untrusted = false;
    std::string status;
};

struct GetBlockTemplateRequestParams {
    std::uint64_t reserve_size = 0;
    std::string wallet_address;
    std::string prev_block;
    std::string extra_nonce;
};

std::string make_rpc_request_id(std::uint64_t session_id, std::uint64_t generation,
                                RpcOperation operation);
std::string build_get_info_request(std::string_view id);
std::string build_get_block_template_request(
    std::string_view id, const GetBlockTemplateRequestParams& params);
std::string build_get_block_header_by_height_request(std::string_view id,
                                                     std::uint64_t height);
std::string build_get_block_header_by_hash_request(std::string_view id,
                                                   std::string_view hash_hex);
std::string build_submit_block_request(std::string_view id,
                                       std::string_view block_hex);

// Exact wide-difficulty triple validation: difficulty (low 64 decimal),
// difficulty_top64 (high 64 decimal), and wide_difficulty ("0x" lowercase hex,
// canonical no leading zeroes). All three fields must be present, exact, agree
// bit-for-bit, and be nonzero.
struct WideDifficultyFields {
    std::uint64_t low64 = 0;
    std::uint64_t top64 = 0;
    std::string wide_hex;
    UInt128 value{};
};

// Parses wide_difficulty text plus low/top decimal uint64 values. `low_text`
// and `top_text` are exact decimal lexemes (normally captured raw JSON
// numbers); zero, overflow and inconsistent representations are rejected.
RpcError parse_wide_difficulty(std::string_view low_text, std::string_view top_text,
                               std::string_view wide_hex, WideDifficultyFields& out,
                               std::string& detail);
RpcError parse_wide_difficulty_fields(std::string_view wide_hex, std::uint64_t low64,
                                      std::uint64_t top64, WideDifficultyFields& out,
                                      std::string& detail);

std::string format_wide_difficulty_hex(const UInt128& value);

struct RpcParseOutcome {
    RpcError error = RpcError::none;
    std::string detail;
    std::int64_t rpc_error_code = 0;

    explicit operator bool() const noexcept { return error == RpcError::none; }
};

RpcParseOutcome parse_get_info_response(std::string_view body,
                                        std::string_view expected_id,
                                        const DaemonRpcLimits& limits,
                                        GetInfoResult& result);

RpcParseOutcome parse_get_block_template_response(
    std::string_view body, std::string_view expected_id,
    const GetBlockTemplateRequestParams& request,
    const DaemonRpcLimits& limits, GetBlockTemplateResult& result);

RpcParseOutcome parse_get_block_header_response(
    std::string_view body, std::string_view expected_id,
    const DaemonRpcLimits& limits, BlockHeaderResult& result);

// Parses the official submitblock acknowledgement envelope. A JSON-RPC error
// is returned as RpcError::rpc_error with rpc_error_code; malformed/wrong-id
// acknowledgements return other protocol errors and must not be classified as
// a definite rejection.
RpcParseOutcome parse_submit_block_response(std::string_view body,
                                            std::string_view expected_id,
                                            const DaemonRpcLimits& limits,
                                            SubmitBlockResult& result);

// Decodes/validates a JSON-RPC response envelope and exposes the result object
// for schema-specific parsing. Used internally and by tests.
struct RpcEnvelopeView {
    std::string_view id;
    bool numeric_id = false;
    bool has_error = false;
    std::int64_t error_code = 0;
    std::string error_message;
    std::string_view result_json;
};

} // namespace tst::micropool
