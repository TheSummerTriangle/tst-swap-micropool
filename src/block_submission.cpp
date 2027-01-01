// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Swap MicroPool contributors
#include "tst/micropool/block_submission.hpp"
#include "tst/micropool/recovery_types.hpp"
#include "tst/micropool/crash_boundary.hpp"
#include "tst/micropool/persistence.hpp"
#include "tst/micropool/recovery_data.hpp"

#include "tst/micropool/chain_rules.hpp"
#include "tst/micropool/consensus/keccak.hpp"
#include "tst/micropool/daemon_http.hpp"
#include "tst/micropool/protocol.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <limits>
#include <set>
#include <stdexcept>
#include <sstream>
#include <utility>

namespace tst::micropool {
namespace {

using Clock = std::chrono::steady_clock;

std::uint64_t steady_now_ns() noexcept {
    return static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(
            Clock::now().time_since_epoch())
            .count());
}

std::uint64_t steady_now_ms() noexcept {
    return static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(
            Clock::now().time_since_epoch())
            .count());
}

std::uint64_t add_ms(std::uint64_t now, std::uint64_t delta) noexcept {
    if (delta > std::numeric_limits<std::uint64_t>::max() - now)
        return std::numeric_limits<std::uint64_t>::max();
    return now + delta;
}

std::string hex_hash(const Hash32& hash) {
    return encode_hex(std::span<const std::uint8_t>(hash.data(), hash.size()));
}

bool parse_hash_hex(const std::string& text, Hash32& out) noexcept {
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

Hash32 hash_from_hex(const char* text) {
    Hash32 out{};
    if (!parse_hash_hex(text == nullptr ? std::string{} : std::string(text), out))
        throw std::runtime_error("invalid pinned approved fixture hash");
    return out;
}

bool contains_ci(std::string_view haystack, std::string_view needle) noexcept {
    if (needle.empty()) return true;
    if (needle.size() > haystack.size()) return false;
    auto lower = [](char c) {
        return static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    };
    for (std::size_t i = 0; i + needle.size() <= haystack.size(); ++i) {
        bool match = true;
        for (std::size_t j = 0; j < needle.size(); ++j) {
            if (lower(haystack[i + j]) != lower(needle[j])) {
                match = false;
                break;
            }
        }
        if (match) return true;
    }
    return false;
}

bool network_identity_consistent(const GetInfoResult& info,
                                 std::string_view expected) noexcept {
    const bool flags_consistent =
        info.nettype == "mainnet"
            ? (info.mainnet && !info.testnet && !info.stagenet)
            : info.nettype == "testnet"
                  ? (info.testnet && !info.mainnet && !info.stagenet)
                  : info.nettype == "fakechain"
                        ? (!info.testnet && !info.mainnet && !info.stagenet)
                        : info.nettype == "stagenet"
                              ? (info.stagenet && !info.mainnet && !info.testnet)
                              : false;
    return flags_consistent &&
           (expected.empty() || info.nettype == expected);
}

std::string json_quote(std::string_view text) {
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

RpcError map_transport_error(HttpTransportError error) noexcept {
    switch (error) {
    case HttpTransportError::none: return RpcError::none;
    case HttpTransportError::invalid_endpoint: return RpcError::invalid_endpoint;
    case HttpTransportError::connect_refused: return RpcError::connect_refused;
    case HttpTransportError::connect_timeout: return RpcError::connect_timeout;
    case HttpTransportError::connection_reset: return RpcError::connection_reset;
    case HttpTransportError::timeout: return RpcError::timeout;
    case HttpTransportError::io_error: return RpcError::transport_io;
    case HttpTransportError::cancelled: return RpcError::cancelled;
    case HttpTransportError::authorization_denied:
        return RpcError::authorization_denied;
    case HttpTransportError::unsupported_encoding:
        return RpcError::http_unsupported_encoding;
    case HttpTransportError::status_not_200: return RpcError::http_status;
    case HttpTransportError::malformed_response: return RpcError::http_malformed;
    case HttpTransportError::body_too_large: return RpcError::http_body_too_large;
    case HttpTransportError::truncated_body: return RpcError::http_truncated;
    case HttpTransportError::header_too_large: return RpcError::http_header_bounds;
    case HttpTransportError::malformed_headers: return RpcError::http_malformed;
    }
    return RpcError::http_malformed;
}

bool is_timeout_error(RpcError error) noexcept {
    return error == RpcError::timeout || error == RpcError::connect_timeout ||
           error == RpcError::transport_io || error == RpcError::connection_reset ||
           error == RpcError::http_truncated || error == RpcError::http_body_too_large;
}

std::string make_request_id(std::uint64_t session, std::uint64_t generation,
                            SubmissionRpcKind kind) {
    const char* suffix = "i";
    switch (kind) {
    case SubmissionRpcKind::submit_block: suffix = "s"; break;
    case SubmissionRpcKind::get_info: suffix = "i"; break;
    case SubmissionRpcKind::get_block_header_by_hash: suffix = "b"; break;
    case SubmissionRpcKind::get_block_header_by_height: suffix = "h"; break;
    }
    return "mp005-" + std::to_string(session) + "-" +
           std::to_string(generation) + "-" + suffix;
}

std::uint64_t next_transport_session() noexcept {
    static std::atomic<std::uint64_t> counter{0};
    return ++counter;
}

bool is_documented_submit_rejection_code(std::int64_t code) noexcept {
    switch (code) {
    case -1:  // WRONG_PARAM
    case -6:  // WRONG_BLOCKBLOB
    case -7:  // BLOCK_NOT_ACCEPTED
    case -10: // WRONG_BLOCKBLOB_SIZE
        return true;
    default:
        return false;
    }
}

bool same_fixture(const ApprovedMockFixture& a,
                  const ApprovedMockFixture& b) noexcept {
    return a.height == b.height &&
           a.canonical_block_hash == b.canonical_block_hash &&
           a.serialized_block_digest == b.serialized_block_digest &&
           a.serialized_block_bytes == b.serialized_block_bytes;
}

enum class CandidateIdentityRelation : std::uint8_t {
    identical_duplicate,
    alternative_proof,
    conflict,
};

// MP-008D1: distinguish an exact duplicate, a valid alternative proof of the
// same canonical block identity (same block/template metadata, different
// search nonce or proof), and conflicting metadata. The canonical block hash
// covers hashing_blob only, so search nonce/proof are not part of the identity.
CandidateIdentityRelation compare_candidate_identity(
    const AdmittedCandidate& existing, const AdmittedCandidate& incoming) {
    if (!(existing.canonical_block_hash() == incoming.canonical_block_hash()))
        return CandidateIdentityRelation::conflict;
    if (existing.height() != incoming.height() ||
        existing.previous_hash() != incoming.previous_hash() ||
        existing.template_id() != incoming.template_id() ||
        existing.template_content_digest() != incoming.template_content_digest() ||
        existing.hashing_blob() != incoming.hashing_blob() ||
        existing.nonce8() != incoming.nonce8() ||
        existing.network_difficulty() != incoming.network_difficulty() ||
        existing.share_difficulty() != incoming.share_difficulty() ||
        existing.miner_tx_unlock_time() != incoming.miner_tx_unlock_time())
        return CandidateIdentityRelation::conflict;
    const bool same_proof_identity =
        existing.search_nonce() == incoming.search_nonce() &&
        existing.proof() == incoming.proof();
    if (same_proof_identity) {
        if (existing.pow_hash() == incoming.pow_hash() &&
            existing.cycle_digest() == incoming.cycle_digest() &&
            existing.serialized_block() == incoming.serialized_block())
            return CandidateIdentityRelation::identical_duplicate;
        return CandidateIdentityRelation::conflict;
    }
    const auto old_parsed = parse_block_template(existing.serialized_block());
    const auto new_parsed = parse_block_template(incoming.serialized_block());
    if (!old_parsed || !new_parsed) return CandidateIdentityRelation::conflict;
    const auto& a = old_parsed.value;
    const auto& b = new_parsed.value;
    if (a.header.major_version != b.header.major_version ||
        a.header.minor_version != b.header.minor_version ||
        a.header.timestamp != b.header.timestamp ||
        a.header.previous_hash != b.header.previous_hash ||
        a.header.nonce8 != b.header.nonce8 ||
        a.coinbase_height != b.coinbase_height ||
        a.miner_tx_unlock_time != b.miner_tx_unlock_time ||
        a.miner_tx != b.miner_tx ||
        a.miner_tx_hash != b.miner_tx_hash ||
        a.tx_hashes != b.tx_hashes ||
        a.transaction_tree_root != b.transaction_tree_root ||
        a.body != b.body ||
        a.hashing_blob != b.hashing_blob ||
        a.original_blob == b.original_blob)
        return CandidateIdentityRelation::conflict;
    return CandidateIdentityRelation::alternative_proof;
}

} // namespace

std::uint64_t BlockSubmissionController::generate_transport_session_id() noexcept {
    return next_transport_session();
}

// ---------------------------------------------------------------------------
// Approved historical mock fixtures
// ---------------------------------------------------------------------------

const std::vector<ApprovedMockFixture>& approved_mock_fixtures() noexcept {
    static const std::vector<ApprovedMockFixture> fixtures = {
        ApprovedMockFixture{
            "swap-mainnet-16276122", 16276122,
            hash_from_hex("20e4418abdcfe8fbd23f161fda472625ad9e060b5a51cdf7885480e1a59ddd0e"),
            hash_from_hex("51bc426d7459bfc593019b7292f2b4e085ba4a8c999127ea8cd3e6a1f395c3b8"),
            266,
            "20e4418abdcfe8fbd23f161fda472625ad9e060b5a51cdf7885480e1a59ddd0e",
            "51bc426d7459bfc593019b7292f2b4e085ba4a8c999127ea8cd3e6a1f395c3b8"},
        ApprovedMockFixture{
            "swap-mainnet-16276123", 16276123,
            hash_from_hex("a44b70e207837a733f6519804460736c73d951066972dbe6ce66b7cd1c4808ba"),
            hash_from_hex("11e218da5677b4080613e589b16bcd18db3b0303f7bc59e00b6ee0c0ce915ceb"),
            266,
            "a44b70e207837a733f6519804460736c73d951066972dbe6ce66b7cd1c4808ba",
            "11e218da5677b4080613e589b16bcd18db3b0303f7bc59e00b6ee0c0ce915ceb"},
        ApprovedMockFixture{
            "swap-mainnet-16276124", 16276124,
            hash_from_hex("3fd0d1c3a9ba1500667faea25a6f1a23bb456df6a4c1c52f699737179b4ea3cb"),
            hash_from_hex("8ac1dabd6acc99a06736ad5ec25ef1f0f9b265384a19c5b0193949fd4733592c"),
            266,
            "3fd0d1c3a9ba1500667faea25a6f1a23bb456df6a4c1c52f699737179b4ea3cb",
            "8ac1dabd6acc99a06736ad5ec25ef1f0f9b265384a19c5b0193949fd4733592c"},
    };
    return fixtures;
}

const ApprovedMockFixture* find_approved_mock_fixture(
    const Hash32& canonical_block_hash) noexcept {
    for (const auto& fixture : approved_mock_fixtures()) {
        if (fixture.canonical_block_hash == canonical_block_hash)
            return &fixture;
    }
    return nullptr;
}

const ApprovedMockFixture* find_approved_mock_fixture_by_hex(
    std::string_view canonical_hash_hex) noexcept {
    Hash32 hash{};
    if (!parse_hash_hex(std::string(canonical_hash_hex), hash)) return nullptr;
    return find_approved_mock_fixture(hash);
}

// ---------------------------------------------------------------------------
// Transport validation / classification / authorization gate
// ---------------------------------------------------------------------------

MockSubmissionConfigValidation validate_mock_submission_config(
    const MockSubmissionConfig& config) {
    auto fail = [](std::string message) {
        return MockSubmissionConfigValidation{false, std::move(message)};
    };
    if (!config.mock_mode)
        return fail("mock submission requires explicit --mock-mode isolation");
    if (!is_loopback_ipv4_literal(config.host))
        return fail("mock submission host must be a literal IPv4 loopback address");
    if (config.port == 0)
        return fail("mock submission port must be nonzero");
    if (config.port == 14650 || config.port == 14651 || config.port == 19950 ||
        config.port == 29950 || config.port == 39950)
        return fail("mock submission port must not be a production/default service port");
    if (find_approved_mock_fixture_by_hex(config.expected_block_hash_hex) == nullptr)
        return fail("mock submission must select one of the independently pinned approved historical fixtures");
    if (config.request_timeout_ms == 0 || config.connect_timeout_ms == 0 ||
        config.request_timeout_ms > 300000 || config.connect_timeout_ms > 300000)
        return fail("mock submission timeouts must be bounded positive values");
    if (config.max_request_body_bytes < 1024 ||
        config.max_request_body_bytes > 8 * 1024 * 1024)
        return fail("max_request_body_bytes must be between 1 KiB and 8 MiB");
    if (config.max_response_bytes < 1024 || config.max_response_bytes > 16 * 1024 * 1024)
        return fail("max_response_bytes must be between 1 KiB and 16 MiB");
    if (config.max_http_header_bytes < 256 || config.max_http_header_bytes > 1024 * 1024)
        return fail("max_http_header_bytes out of bounds");
    if (config.max_http_header_lines == 0 || config.max_http_header_lines > 4096)
        return fail("max_http_header_lines out of bounds");
    if (config.max_http_header_line_bytes < 64 ||
        config.max_http_header_line_bytes > config.max_http_header_bytes)
        return fail("max_http_header_line_bytes out of bounds");
    if (config.max_json_arena_bytes < config.max_response_bytes ||
        config.max_json_arena_bytes > 64 * 1024 * 1024)
        return fail("max_json_arena_bytes must be >= max_response_bytes and <= 64 MiB");
    if (config.max_pending_commands == 0 || config.max_pending_commands > 64)
        return fail("max_pending_commands must be between 1 and 64");
    if (config.max_pending_results == 0 || config.max_pending_results > 256)
        return fail("max_pending_results must be between 1 and 256");
    if (config.live_isolated)
        return fail("mock submission cannot select live-isolated mode");
    return MockSubmissionConfigValidation{true, {}};
}

MockSubmissionConfigValidation validate_live_submission_config(
    const MockSubmissionConfig& config) {
    auto fail = [](std::string message) {
        return MockSubmissionConfigValidation{false, std::move(message)};
    };
    if (!config.live_isolated)
        return fail("live submission requires explicit --live-isolated isolation");
    if (config.mock_mode)
        return fail("live submission cannot be enabled in mock mode");
    if (!is_loopback_ipv4_literal(config.host))
        return fail("live submission host must be a literal IPv4 loopback address");
    if (config.port == 0)
        return fail("live submission port must be nonzero");
    const bool mainnet_default_rpc =
        config.mainnet_opt_in && config.expected_nettype == "mainnet" &&
        config.port == 19950;
    if (!mainnet_default_rpc &&
        (config.port == 14650 || config.port == 14651 || config.port == 14652 ||
         config.port == 18960 || config.port == 19949 || config.port == 19950 ||
         config.port == 19951 || config.port == 29949 || config.port == 29950 ||
         config.port == 29952 || config.port == 39949 || config.port == 39950)) {
        return fail("live submission port must not be a production/default service port");
    }
    if (config.expected_nettype == "mainnet") {
        if (!config.mainnet_opt_in)
            return fail("live submission mainnet requires explicit mainnet opt-in");
        if (config.isolated_single_node)
            return fail("isolated single-node is only valid in testnet/fakechain mode");
    } else if (config.expected_nettype != "testnet" &&
               config.expected_nettype != "fakechain") {
        return fail("live submission requires expected nettype testnet, fakechain, "
                    "or explicitly opted-in mainnet");
    }
    if (!config.expected_block_hash_hex.empty())
        return fail("live submission does not select a mock fixture identity");
    if (config.request_timeout_ms == 0 || config.connect_timeout_ms == 0 ||
        config.request_timeout_ms > 300000 || config.connect_timeout_ms > 300000)
        return fail("live submission timeouts must be bounded positive values");
    if (config.max_request_body_bytes < 1024 ||
        config.max_request_body_bytes > 8 * 1024 * 1024)
        return fail("max_request_body_bytes must be between 1 KiB and 8 MiB");
    if (config.max_response_bytes < 1024 || config.max_response_bytes > 16 * 1024 * 1024)
        return fail("max_response_bytes must be between 1 KiB and 16 MiB");
    if (config.max_http_header_bytes < 256 || config.max_http_header_bytes > 1024 * 1024)
        return fail("max_http_header_bytes out of bounds");
    if (config.max_http_header_lines == 0 || config.max_http_header_lines > 4096)
        return fail("max_http_header_lines out of bounds");
    if (config.max_http_header_line_bytes < 64 ||
        config.max_http_header_line_bytes > config.max_http_header_bytes)
        return fail("max_http_header_line_bytes out of bounds");
    if (config.max_json_arena_bytes < config.max_response_bytes ||
        config.max_json_arena_bytes > 64 * 1024 * 1024)
        return fail("max_json_arena_bytes must be >= max_response_bytes and <= 64 MiB");
    if (config.max_pending_commands == 0 || config.max_pending_commands > 64)
        return fail("max_pending_commands must be between 1 and 64");
    if (config.max_pending_results == 0 || config.max_pending_results > 256)
        return fail("max_pending_results must be between 1 and 256");
    return MockSubmissionConfigValidation{true, {}};
}

bool mock_submission_isolation_valid(const MockSubmissionConfig& config,
                                     std::string* error) noexcept {
    const auto validation = validate_mock_submission_config(config);
    if (!validation.ok) {
        if (error) *error = validation.error;
        return false;
    }
    return true;
}

bool submission_transport_isolation_valid(const MockSubmissionConfig& config,
                                          std::string* error) noexcept {
    const auto validation = config.live_isolated
                                ? validate_live_submission_config(config)
                                : validate_mock_submission_config(config);
    if (!validation.ok) {
        if (error) *error = validation.error;
        return false;
    }
    return true;
}

std::string_view describe(SubmissionTransportOutcome outcome) noexcept {
    switch (outcome) {
    case SubmissionTransportOutcome::not_submitted: return "not_submitted";
    case SubmissionTransportOutcome::accepted: return "accepted";
    case SubmissionTransportOutcome::rejected: return "rejected";
    case SubmissionTransportOutcome::unknown: return "unknown";
    }
    return "unknown";
}

std::string_view describe(SubmissionRpcKind kind) noexcept {
    switch (kind) {
    case SubmissionRpcKind::submit_block: return "submitblock";
    case SubmissionRpcKind::get_info: return "get_info";
    case SubmissionRpcKind::get_block_header_by_hash:
        return "getblockheaderbyhash";
    case SubmissionRpcKind::get_block_header_by_height:
        return "getblockheaderbyheight";
    }
    return "unknown";
}

SubmissionTransportOutcome classify_submit_block_exchange(
    const HttpTransportError transport_error, bool request_fully_sent,
    bool response_received, std::uint64_t request_bytes_sent,
    const RpcParseOutcome& parse_outcome, bool untrusted,
    std::string_view result_status) noexcept {
    (void)response_received;
    if (transport_error != HttpTransportError::none) {
        if (!request_fully_sent && request_bytes_sent == 0)
            return SubmissionTransportOutcome::not_submitted;
        return SubmissionTransportOutcome::unknown;
    }
    if (!parse_outcome) {
        if (parse_outcome.error == RpcError::rpc_error &&
            is_documented_submit_rejection_code(parse_outcome.rpc_error_code))
            return SubmissionTransportOutcome::rejected;
        return SubmissionTransportOutcome::unknown;
    }
    if (untrusted) return SubmissionTransportOutcome::unknown;
    if (result_status == "OK") return SubmissionTransportOutcome::accepted;
    if (result_status == "BUSY") return SubmissionTransportOutcome::rejected;
    if (contains_ci(result_status, "duplicate") ||
        contains_ci(result_status, "already"))
        return SubmissionTransportOutcome::unknown;
    return SubmissionTransportOutcome::unknown;
}

SubmissionAuthorizationGate::SubmissionAuthorizationGate(
    std::uint64_t controller_lifetime, bool live_isolated)
    : controller_lifetime_(controller_lifetime),
      live_isolated_(live_isolated) {}

SubmissionAuthorizationGate::~SubmissionAuthorizationGate() { shutdown(); }

void SubmissionAuthorizationGate::update_lease(const FreshChainState& chain,
                                               std::uint64_t now_ms,
                                               bool authoritative) {
    (void)now_ms;
    std::lock_guard<std::mutex> lock(mutex_);
    if (!authoritative) {
        if (lease_valid_) {
            lease_valid_ = false;
            ++gate_epoch_;
        }
        return;
    }
    const bool changed =
        !lease_valid_ || lease_parent_ != chain.top_hash ||
        lease_height_ != chain.tip_height ||
        !(lease_difficulty_ == chain.next_difficulty) ||
        lease_authority_generation_ != chain.authority_generation;
    if (changed) {
        lease_valid_ = true;
        lease_parent_ = chain.top_hash;
        lease_height_ = chain.tip_height;
        lease_difficulty_ = chain.next_difficulty;
        lease_authority_generation_ = chain.authority_generation;
        ++gate_epoch_;
    }
    lease_deadline_ms_ =
        chain.has_tip_deadline ? chain.tip_deadline_ms
                               : std::numeric_limits<std::uint64_t>::max();
}

void SubmissionAuthorizationGate::revoke() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (lease_valid_) {
        lease_valid_ = false;
        ++gate_epoch_;
    }
}

void SubmissionAuthorizationGate::shutdown() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!shutdown_) {
        shutdown_ = true;
        lease_valid_ = false;
        ++gate_epoch_;
    }
}

std::shared_ptr<SubmissionAttemptAuthorization>
SubmissionAuthorizationGate::authorize_attempt(
    const Hash32& candidate_hash, std::uint64_t candidate_key,
    std::uint64_t generation, std::uint64_t transport_lifetime,
    std::uint64_t height, const Hash32& parent_hash, const UInt128& difficulty,
    std::uint64_t authority_generation, const ApprovedMockFixture* fixture,
    std::uint64_t deadline_ms, std::uint64_t now_ms) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (revoked_ || shutdown_ || !lease_valid_)
        return nullptr;
    if ((live_isolated_ && fixture != nullptr) ||
        (!live_isolated_ && fixture == nullptr))
        return nullptr;
    if (now_ms >= deadline_ms || now_ms >= lease_deadline_ms_)
        return nullptr;
    if (parent_hash != lease_parent_ || height != lease_height_ ||
        !(difficulty == lease_difficulty_) ||
        authority_generation != lease_authority_generation_)
        return nullptr;
    auto attempt = std::make_shared<SubmissionAttemptAuthorization>();
    attempt->controller_lifetime = controller_lifetime_;
    attempt->transport_lifetime = transport_lifetime;
    attempt->attempt_generation = generation;
    attempt->candidate_key = candidate_key;
    attempt->candidate_hash = candidate_hash;
    attempt->parent_hash = parent_hash;
    attempt->network_difficulty = difficulty;
    attempt->height = height;
    attempt->authority_generation = authority_generation;
    attempt->deadline_ms = deadline_ms;
    attempt->gate_epoch = gate_epoch_;
    attempt->approved_fixture = fixture;
    attempt->live_isolated = live_isolated_;
    attempt->state = SubmissionAttemptAuthorization::State::queued;
    return attempt;
}

bool SubmissionAuthorizationGate::validate(
    const std::shared_ptr<SubmissionAttemptAuthorization>& attempt,
    std::uint64_t now_ms, std::string* reason) const noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    auto fail = [&](const char* why) {
        if (reason) *reason = why;
        return false;
    };
    if (!attempt) return fail("missing_attempt_authorization");
    if (attempt->controller_lifetime != controller_lifetime_)
        return fail("controller_lifetime_mismatch");
    if (revoked_) return fail("authorization_revoked");
    if (shutdown_) return fail("authorization_shutdown");
    if (!lease_valid_) return fail("authority_lease_invalid");
    if (attempt->gate_epoch != gate_epoch_)
        return fail("authorization_superseded");
    if (attempt->live_isolated != live_isolated_)
        return fail("submission_mode_mismatch");
    if (live_isolated_) {
        if (attempt->approved_fixture != nullptr)
            return fail("live_fixture_must_be_absent");
    } else if (attempt->approved_fixture == nullptr) {
        return fail("approved_fixture_missing");
    }
    if (attempt->parent_hash != lease_parent_ ||
        attempt->height != lease_height_ ||
        !(attempt->network_difficulty == lease_difficulty_) ||
        attempt->authority_generation != lease_authority_generation_)
        return fail("authority_identity_mismatch");
    if (now_ms >= attempt->deadline_ms)
        return fail("authorization_deadline_expired");
    if (now_ms >= lease_deadline_ms_)
        return fail("authority_lease_deadline_expired");
    if (attempt->state != SubmissionAttemptAuthorization::State::queued)
        return fail("attempt_not_queued");
    return true;
}

bool SubmissionAuthorizationGate::try_begin_transmission(
    const std::shared_ptr<SubmissionAttemptAuthorization>& attempt,
    std::uint64_t now_ms, std::string* reason) noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    auto fail = [&](const char* why) {
        if (reason) *reason = why;
        return false;
    };
    if (!attempt) return fail("missing_attempt_authorization");
    if (attempt->controller_lifetime != controller_lifetime_)
        return fail("controller_lifetime_mismatch");
    if (revoked_) return fail("authorization_revoked");
    if (shutdown_) return fail("authorization_shutdown");
    if (!lease_valid_) return fail("authority_lease_invalid");
    if (attempt->gate_epoch != gate_epoch_)
        return fail("authorization_superseded");
    if (attempt->live_isolated != live_isolated_)
        return fail("submission_mode_mismatch");
    if (live_isolated_) {
        if (attempt->approved_fixture != nullptr)
            return fail("live_fixture_must_be_absent");
    } else if (attempt->approved_fixture == nullptr) {
        return fail("approved_fixture_missing");
    }
    if (attempt->parent_hash != lease_parent_ ||
        attempt->height != lease_height_ ||
        !(attempt->network_difficulty == lease_difficulty_) ||
        attempt->authority_generation != lease_authority_generation_)
        return fail("authority_identity_mismatch");
    if (now_ms >= attempt->deadline_ms)
        return fail("authorization_deadline_expired");
    if (now_ms >= lease_deadline_ms_)
        return fail("authority_lease_deadline_expired");
    if (attempt->state != SubmissionAttemptAuthorization::State::queued)
        return fail("attempt_not_queued");
    attempt->state = SubmissionAttemptAuthorization::State::transmission_started;
    return true;
}

bool SubmissionAuthorizationGate::cancel_if_not_started(
    const std::shared_ptr<SubmissionAttemptAuthorization>& attempt) noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!attempt) return false;
    if (attempt->state == SubmissionAttemptAuthorization::State::queued) {
        attempt->state = SubmissionAttemptAuthorization::State::cancelled;
        return true;
    }
    return attempt->state == SubmissionAttemptAuthorization::State::cancelled;
}

bool SubmissionAuthorizationGate::is_transmission_started(
    const std::shared_ptr<SubmissionAttemptAuthorization>& attempt) const noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!attempt) return false;
    return attempt->state == SubmissionAttemptAuthorization::State::transmission_started ||
           attempt->state == SubmissionAttemptAuthorization::State::finished;
}

void SubmissionAuthorizationGate::mark_finished(
    const std::shared_ptr<SubmissionAttemptAuthorization>& attempt) noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!attempt) return;
    if (attempt->state == SubmissionAttemptAuthorization::State::transmission_started ||
        attempt->state == SubmissionAttemptAuthorization::State::queued)
        attempt->state = SubmissionAttemptAuthorization::State::finished;
}

std::uint64_t SubmissionAuthorizationGate::current_epoch() const noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    return gate_epoch_;
}

SubmissionPermit::SubmissionPermit(
    std::shared_ptr<SubmissionAuthorizationGate> gate,
    std::shared_ptr<SubmissionAttemptAuthorization> attempt)
    : gate_(std::move(gate)), attempt_(std::move(attempt)) {}

MockSubmissionTransport::MockSubmissionTransport(MockSubmissionConfig config)
    : config_(std::move(config)),
      session_id_(next_transport_session()),
      approved_fixture_(config_.live_isolated
                            ? nullptr
                            : find_approved_mock_fixture_by_hex(
                                  config_.expected_block_hash_hex)),
      worker_([this] { worker_loop(); }) {}

MockSubmissionTransport::~MockSubmissionTransport() {
    request_stop();
    if (worker_.joinable()) worker_.join();
}

std::uint64_t MockSubmissionTransport::now_ms() const {
    return config_.clock ? config_.clock() : steady_now_ms();
}

void MockSubmissionTransport::request_stop() noexcept {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        stop_requested_.store(true, std::memory_order_relaxed);
        commands_.clear();
    }
    command_ready_.notify_all();
}

bool MockSubmissionTransport::validate_submission_command(
    const SubmissionRpcCommand& command, std::string& error) const {
    if (command.kind != SubmissionRpcKind::submit_block) return true;
    if (!command.permit || !command.permit->gate_ || !command.permit->attempt_) {
        error = "fabricated_or_missing_submission_permit";
        return false;
    }
    const auto& gate = *command.permit->gate_;
    const auto& attempt = *command.permit->attempt_;
    if (gate.controller_lifetime() != attempt.controller_lifetime ||
        attempt.controller_lifetime != command.controller_lifetime) {
        error = "controller_lifetime_mismatch";
        return false;
    }
    if (command.session_id != session_id_ ||
        attempt.transport_lifetime != session_id_) {
        error = "transport_lifetime_mismatch";
        return false;
    }
    if (attempt.attempt_generation != command.generation ||
        attempt.candidate_key != command.candidate_key ||
        attempt.candidate_hash != command.candidate_hash ||
        attempt.height != command.height ||
        !(attempt.candidate_hash == command.candidate_hash)) {
        error = "candidate_or_attempt_identity_mismatch";
        return false;
    }
    if (attempt.live_isolated != config_.live_isolated) {
        error = "submission_mode_mismatch";
        return false;
    }
    if (config_.live_isolated) {
        if (approved_fixture_ != nullptr || attempt.approved_fixture != nullptr) {
            error = "live_fixture_isolation_mismatch";
            return false;
        }
        const auto bytes = decode_hex(command.block_hex, max_block_template_bytes);
        if (!bytes || bytes->empty()) {
            error = "invalid_or_oversized_live_block_hex";
            return false;
        }
        if (encode_hex(*bytes) != command.block_hex) {
            error = "noncanonical_live_block_hex";
            return false;
        }
        const auto parsed = parse_block_template(*bytes);
        if (!parsed) {
            error = "live_block_parse_failed";
            return false;
        }
        if (parsed.value.coinbase_height != command.height ||
            parsed.value.coinbase_height != attempt.height ||
            parsed.value.header.previous_hash != attempt.parent_hash ||
            !swap_coinbase_unlock_time_consensus_valid(
                parsed.value.coinbase_height, parsed.value.miner_tx_unlock_time)) {
            error = "live_block_height_parent_or_unlock_mismatch";
            return false;
        }
        const Hash32 canonical =
            compute_canonical_block_hash(parsed.value.hashing_blob);
        if (canonical != command.candidate_hash ||
            canonical != attempt.candidate_hash) {
            error = "live_block_canonical_identity_mismatch";
            return false;
        }
        return true;
    }
    if (approved_fixture_ == nullptr || attempt.approved_fixture == nullptr ||
        !same_fixture(*approved_fixture_, *attempt.approved_fixture)) {
        error = "approved_fixture_isolation_mismatch";
        return false;
    }
    if (command.candidate_hash != approved_fixture_->canonical_block_hash)
        return false;
    const auto bytes = decode_hex(command.block_hex, max_block_template_bytes);
    if (!bytes || bytes->empty()) {
        error = "invalid_or_oversized_approved_block_hex";
        return false;
    }
    if (encode_hex(*bytes) != command.block_hex) {
        error = "noncanonical_approved_block_hex";
        return false;
    }
    if (bytes->size() != approved_fixture_->serialized_block_bytes) {
        error = "approved_fixture_byte_length_mismatch";
        return false;
    }
    if (consensus::keccak256(*bytes) != approved_fixture_->serialized_block_digest) {
        error = "approved_fixture_exact_bytes_mismatch";
        return false;
    }
    const auto parsed = parse_block_template(*bytes);
    if (!parsed) {
        error = "approved_fixture_block_parse_failed";
        return false;
    }
    if (parsed.value.coinbase_height != approved_fixture_->height ||
        !swap_coinbase_unlock_time_consensus_valid(
            parsed.value.coinbase_height, parsed.value.miner_tx_unlock_time)) {
        error = "approved_fixture_height_or_unlock_mismatch";
        return false;
    }
    const Hash32 canonical = compute_canonical_block_hash(parsed.value.hashing_blob);
    if (canonical != approved_fixture_->canonical_block_hash ||
        canonical != attempt.candidate_hash) {
        error = "approved_fixture_canonical_identity_mismatch";
        return false;
    }
    return true;
}

bool MockSubmissionTransport::enqueue(const SubmissionRpcCommand& command,
                                      std::string& error) {
    if (!submission_transport_isolation_valid(config_, &error)) return false;
    if (command.kind == SubmissionRpcKind::submit_block) {
        if (!validate_submission_command(command, error)) return false;
    } else {
        if (command.session_id != session_id_ ||
            command.controller_lifetime == 0) {
            error = "invalid_read_query_identity";
            return false;
        }
    }
    if (config_.test_boundary_hook)
        config_.test_boundary_hook(SubmissionBoundary::enqueue);
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (stop_requested_.load(std::memory_order_relaxed)) {
            error = "mock submission transport stopping";
            return false;
        }
        if (commands_.size() >= config_.max_pending_commands) {
            error = "mock submission command queue full";
            return false;
        }
        commands_.push_back(command);
    }
    command_ready_.notify_one();
    return true;
}

bool MockSubmissionTransport::drain_results(std::vector<SubmissionRpcResult>& out) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (results_.empty()) return false;
    while (!results_.empty()) {
        out.push_back(std::move(results_.front()));
        results_.pop_front();
    }
    return true;
}

std::uint64_t MockSubmissionTransport::executed_requests() const noexcept {
    return executed_requests_.load(std::memory_order_relaxed);
}

std::uint64_t MockSubmissionTransport::dropped_results() const noexcept {
    return dropped_results_.load(std::memory_order_relaxed);
}

void MockSubmissionTransport::worker_loop() {
    while (true) {
        SubmissionRpcCommand command;
        {
            std::unique_lock<std::mutex> lock(mutex_);
            command_ready_.wait(lock, [this] {
                return stop_requested_.load(std::memory_order_relaxed) ||
                       !commands_.empty();
            });
            if (stop_requested_.load(std::memory_order_relaxed)) break;
            command = std::move(commands_.front());
            commands_.pop_front();
        }
        if (config_.test_boundary_hook)
            config_.test_boundary_hook(SubmissionBoundary::dequeue);
        auto result = execute(command);
        executed_requests_.fetch_add(1, std::memory_order_relaxed);
        bool queued = false;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (stop_requested_.load(std::memory_order_relaxed)) break;
            if (results_.size() < config_.max_pending_results) {
                results_.push_back(std::move(result));
                queued = true;
            } else {
                dropped_results_.fetch_add(1, std::memory_order_relaxed);
            }
        }
        // P1-A: wake the owner loop once the result is visible.
        if (queued) wake_.notify();
    }
}

SubmissionRpcResult MockSubmissionTransport::execute(
    const SubmissionRpcCommand& command) {
    const auto started = steady_now_ns();
    SubmissionRpcResult result;
    result.session_id = command.session_id;
    result.controller_lifetime = command.controller_lifetime;
    result.generation = command.generation;
    result.candidate_key = command.candidate_key;
    result.stage = command.stage;
    result.kind = command.kind;
    result.candidate_hash = command.candidate_hash;
    if (stop_requested_.load(std::memory_order_relaxed)) {
        result.error = RpcError::cancelled;
        result.detail = "mock submission transport stopping";
        if (command.kind == SubmissionRpcKind::submit_block)
            result.submission_outcome = SubmissionTransportOutcome::not_submitted;
        return result;
    }
    std::string request_body;
    std::string path = "/json_rpc";
    HttpRequestOptions http;
    std::string auth_reason;

    if (command.kind == SubmissionRpcKind::submit_block) {
        std::string validation_error;
        if (!submission_transport_isolation_valid(config_, &validation_error) ||
            !validate_submission_command(command, validation_error)) {
            result.error = RpcError::authorization_denied;
            result.detail = "submission_rejected_at_transport_boundary:" +
                            validation_error;
            result.submission_outcome = SubmissionTransportOutcome::not_submitted;
            return result;
        }
        if (!command.permit || !command.permit->gate_ ||
            !command.permit->attempt_) {
            result.error = RpcError::authorization_denied;
            result.detail = "missing_submission_permit";
            result.submission_outcome = SubmissionTransportOutcome::not_submitted;
            return result;
        }
        const auto gate = command.permit->gate_;
        const auto attempt = command.permit->attempt_;
        if (!gate->validate(attempt, now_ms(), &auth_reason)) {
            result.error = RpcError::authorization_denied;
            result.detail = "authorization_denied_before_execution:" + auth_reason;
            result.submission_outcome = SubmissionTransportOutcome::not_submitted;
            return result;
        }
        request_body = build_submit_block_request(command.request_id,
                                                  command.block_hex);
        if (config_.live_isolated) {
            // MP-008D2: fresh transmission-time daemon check before any write
            // capable request. The isolated daemon's own get_info must still
            // report the declared testnet/fakechain, the exact candidate
            // parent/height and the authorized network difficulty.
            const std::string preflight_id = make_request_id(
                command.session_id, command.generation,
                SubmissionRpcKind::get_info);
            HttpRequestOptions preflight;
            preflight.host = config_.host;
            preflight.port = config_.port;
            preflight.path = "/json_rpc";
            preflight.body = build_get_info_request(preflight_id);
            preflight.limits.max_header_bytes = config_.max_http_header_bytes;
            preflight.limits.max_header_lines = config_.max_http_header_lines;
            preflight.limits.max_header_line_bytes =
                config_.max_http_header_line_bytes;
            preflight.limits.max_body_bytes = config_.max_response_bytes;
            preflight.connect_timeout_ms = config_.connect_timeout_ms;
            preflight.request_timeout_ms = config_.request_timeout_ms;
            preflight.max_request_body_bytes = config_.max_request_body_bytes;
            preflight.cancel_flag = &stop_requested_;
            const auto pre = http_post_once(preflight);
            auto fail_preflight = [&](const std::string& detail,
                                      RpcError err = RpcError::authorization_denied) {
                result.error = err;
                result.detail = "live_preflight_rejected:" + detail;
                result.submission_outcome =
                    SubmissionTransportOutcome::not_submitted;
                return result;
            };
            if (!pre) {
                result.error = map_transport_error(pre.error);
                result.detail = std::string("live_preflight_transport:") +
                                (pre.detail.empty()
                                     ? std::string(describe(result.error))
                                     : pre.detail);
                result.submission_outcome =
                    SubmissionTransportOutcome::not_submitted;
                return result;
            }
            DaemonRpcLimits preflight_limits;
            preflight_limits.max_response_bytes = config_.max_response_bytes;
            preflight_limits.max_json_arena_bytes = config_.max_json_arena_bytes;
            preflight_limits.max_string_bytes =
                std::max<std::size_t>(config_.max_response_bytes,
                                      2 * max_block_template_bytes);
            const std::string_view pre_body(
                reinterpret_cast<const char*>(pre.body.data()), pre.body.size());
            GetInfoResult pre_info;
            const auto pre_parsed = parse_get_info_response(
                pre_body, preflight_id, preflight_limits, pre_info);
            if (!pre_parsed)
                return fail_preflight("get_info_failed:" + pre_parsed.detail);
            if (pre_info.untrusted)
                return fail_preflight("untrusted_get_info");
            if (!network_identity_consistent(pre_info, config_.expected_nettype))
                return fail_preflight("nettype_mismatch");
            if (!daemon_status_synchronized(
                    pre_info, config_.isolated_single_node &&
                                   config_.expected_nettype != "mainnet"))
                return fail_preflight("daemon_not_synchronized");
            if (pre_info.height != command.height ||
                pre_info.height != attempt->height ||
                pre_info.top_block_hash != attempt->parent_hash)
                return fail_preflight("parent_or_height_changed");
            if (!(pre_info.difficulty == attempt->network_difficulty) ||
                pre_info.difficulty.is_zero())
                return fail_preflight("difficulty_changed");
            if (!gate->validate(attempt, now_ms(), &auth_reason)) {
                result.error = RpcError::authorization_denied;
                result.detail = "authorization_denied_before_transmission:" +
                                auth_reason;
                result.submission_outcome =
                    SubmissionTransportOutcome::not_submitted;
                return result;
            }
            // Official isolated daemon RPC route; mock mode never reaches this.
            path = "/json_rpc";
        } else {
            // Dedicated mock-exclusive route: never the ordinary /json_rpc route.
            path = "/mock_submitblock";
        }
        http.authorize_after_connect = [this, command, gate, attempt,
                                        &auth_reason]() {
            if (config_.test_boundary_hook)
                config_.test_boundary_hook(SubmissionBoundary::after_connect);
            if (stop_requested_.load(std::memory_order_relaxed)) {
                auth_reason = "authorization_shutdown";
                return false;
            }
            std::string validation_error;
            if (!validate_submission_command(command, validation_error)) {
                auth_reason = validation_error;
                return false;
            }
            return gate->validate(attempt, now_ms(), &auth_reason);
        };
        http.authorize_pre_write = [this, command, gate, attempt,
                                    &auth_reason]() {
            if (config_.test_boundary_hook)
                config_.test_boundary_hook(SubmissionBoundary::before_write);
            if (stop_requested_.load(std::memory_order_relaxed)) {
                auth_reason = "authorization_shutdown";
                return false;
            }
            std::string validation_error;
            if (!validate_submission_command(command, validation_error)) {
                auth_reason = validation_error;
                return false;
            }
            if (!gate->try_begin_transmission(attempt, now_ms(), &auth_reason))
                return false;
            if (config_.test_boundary_hook)
                config_.test_boundary_hook(SubmissionBoundary::transmission_started);
            return true;
        };
    } else if (command.kind == SubmissionRpcKind::get_info) {
        request_body = build_get_info_request(command.request_id);
    } else if (command.kind == SubmissionRpcKind::get_block_header_by_hash) {
        request_body = build_get_block_header_by_hash_request(
            command.request_id, hex_hash(command.block_hash));
    } else {
        request_body = build_get_block_header_by_height_request(
            command.request_id, command.height);
    }

    http.host = config_.host;
    http.port = config_.port;
    http.path = path;
    http.body = request_body;
    http.limits.max_header_bytes = config_.max_http_header_bytes;
    http.limits.max_header_lines = config_.max_http_header_lines;
    http.limits.max_header_line_bytes = config_.max_http_header_line_bytes;
    http.limits.max_body_bytes = config_.max_response_bytes;
    http.connect_timeout_ms = config_.connect_timeout_ms;
    http.request_timeout_ms = config_.request_timeout_ms;
    http.max_request_body_bytes = config_.max_request_body_bytes;
    http.cancel_flag = &stop_requested_;

    MP_CRASH_BOUNDARY("during_mock_transmit");
    const auto transport = http_post_once(http);
    result.request_fully_sent = transport.request_fully_sent;
    result.request_bytes_sent = transport.request_bytes_sent;
    result.response_received = transport.response_received;
    result.transmission_started = transport.transmission_started;
    result.response_bytes = transport.response_bytes;
    result.latency_ns = steady_now_ns() - started;
    if (!transport) {
        result.error = map_transport_error(transport.error);
        result.detail = transport.detail.empty()
                            ? std::string(describe(result.error))
                            : transport.detail;
        if (!auth_reason.empty()) result.detail += ":" + auth_reason;
        if (command.kind == SubmissionRpcKind::submit_block) {
            RpcParseOutcome none;
            result.submission_outcome = classify_submit_block_exchange(
                transport.error, transport.request_fully_sent,
                transport.response_received, transport.request_bytes_sent,
                none, false, {});
            result.detail = std::string(describe(result.submission_outcome)) +
                            ":" + result.detail;
        }
        return result;
    }

    DaemonRpcLimits limits;
    limits.max_response_bytes = config_.max_response_bytes;
    limits.max_json_arena_bytes = config_.max_json_arena_bytes;
    limits.max_string_bytes =
        std::max<std::size_t>(config_.max_response_bytes, 2 * max_block_template_bytes);
    const std::string_view body(
        reinterpret_cast<const char*>(transport.body.data()), transport.body.size());
    if (command.kind == SubmissionRpcKind::submit_block) {
        SubmitBlockResult parsed_result;
        auto parsed = parse_submit_block_response(body, command.request_id,
                                                  limits, parsed_result);
        if (!parsed) {
            result.error = parsed.error;
            result.detail = parsed.detail;
            result.rpc_error_code = parsed.rpc_error_code;
            result.submission_outcome = classify_submit_block_exchange(
                HttpTransportError::none, transport.request_fully_sent,
                transport.response_received, transport.request_bytes_sent,
                parsed, false, {});
        } else {
            result.submit_status = parsed_result.status;
            result.untrusted = parsed_result.untrusted;
            RpcParseOutcome ok;
            result.submission_outcome = classify_submit_block_exchange(
                HttpTransportError::none, transport.request_fully_sent,
                transport.response_received, transport.request_bytes_sent,
                ok, parsed_result.untrusted, parsed_result.status);
        }
        return result;
    }
    if (command.kind == SubmissionRpcKind::get_info) {
        GetInfoResult parsed_info;
        auto parsed = parse_get_info_response(body, command.request_id, limits,
                                              parsed_info);
        if (!parsed) {
            result.error = parsed.error;
            result.detail = parsed.detail;
            result.rpc_error_code = parsed.rpc_error_code;
        } else {
            result.info = std::move(parsed_info);
        }
        return result;
    }
    BlockHeaderResult parsed_header;
    auto parsed = parse_get_block_header_response(body, command.request_id, limits,
                                                  parsed_header);
    if (!parsed) {
        result.error = parsed.error;
        result.detail = parsed.detail;
        result.rpc_error_code = parsed.rpc_error_code;
    } else {
        result.header = std::move(parsed_header);
    }
    return result;
}

// ---------------------------------------------------------------------------
// Authoritative candidate ledger + lifecycle controller
// ---------------------------------------------------------------------------

std::string_view describe(CandidateLedgerStatus status) noexcept {
    switch (status) {
    case CandidateLedgerStatus::admitted: return "admitted";
    case CandidateLedgerStatus::duplicate: return "duplicate";
    case CandidateLedgerStatus::alternative_proof: return "alternative_proof";
    case CandidateLedgerStatus::identity_conflict: return "identity_conflict";
    case CandidateLedgerStatus::invalid_receipt: return "invalid_receipt";
    case CandidateLedgerStatus::capacity_saturated: return "capacity_saturated";
    case CandidateLedgerStatus::dedup_capacity_saturated:
        return "dedup_capacity_saturated";
    case CandidateLedgerStatus::serialized_bytes_saturated:
        return "serialized_bytes_saturated";
    case CandidateLedgerStatus::missing_transport_isolation:
        return "missing_transport_isolation";
    }
    return "invalid_receipt";
}

std::string_view describe(ReconciliationObservation observation) noexcept {
    switch (observation) {
    case ReconciliationObservation::none: return "none";
    case ReconciliationObservation::not_observable: return "not_observable";
    case ReconciliationObservation::alternative_chain: return "alternative_chain";
    case ReconciliationObservation::canonical: return "canonical";
    case ReconciliationObservation::inconclusive_contradictory:
        return "inconclusive_contradictory";
    case ReconciliationObservation::stale_chain_changed:
        return "stale_chain_changed";
    case ReconciliationObservation::inconclusive_timeout:
        return "inconclusive_timeout";
    case ReconciliationObservation::canonical_replaced:
        return "canonical_replaced";
    }
    return "none";
}

namespace {

bool archived_state_is_protected(BlockState state) noexcept {
    return state == BlockState::confirmed;
}

} // namespace

std::string format_block_lifecycle_metrics(const BlockLifecycleMetrics& m) {
    std::ostringstream out;
    const auto& c = m.cumulative;
    const auto& s = m.current;
    out << "{\"measurement\":\""
        << (m.mock ? "mock_block_lifecycle"
                   : (m.mainnet ? "mainnet_block_lifecycle"
                                : "live_isolated_block_lifecycle"))
        << "\",\"mock\":" << (m.mock ? "true" : "false")
        << ",\"mainnet\":" << (m.mainnet ? "true" : "false")
        << ",\"cumulative\":{"
        << "\"candidates_discovered\":" << c.candidates_discovered
        << ",\"candidates_verified\":" << c.candidates_verified
        << ",\"candidates_constructed\":" << c.candidates_constructed
        << ",\"candidates_admitted\":" << c.candidates_admitted
        << ",\"submission_attempts\":" << c.submission_attempts
        << ",\"submission_not_sent\":" << c.submission_not_sent
        << ",\"daemon_accepted\":" << c.daemon_accepted
        << ",\"daemon_rejected\":" << c.daemon_rejected
        << ",\"unknown_outcomes\":" << c.unknown_outcomes
        << ",\"confirmed_blocks\":" << c.confirmed_blocks
        << ",\"matured_blocks\":" << c.matured_blocks
        << ",\"maturity_revocations\":" << c.maturity_revocations
        << ",\"orphaned_blocks\":" << c.orphaned_blocks
        << ",\"restored_blocks\":" << c.restored_blocks
        << ",\"duplicate_candidates\":" << c.duplicate_candidates
        << ",\"alternative_proofs\":" << c.alternative_proofs
        << ",\"eligibility_failures\":" << c.eligibility_failures
        << ",\"eligibility_evaluations\":" << c.eligibility_evaluations
        << ",\"identity_conflicts\":" << c.identity_conflicts
        << ",\"late_acknowledgements\":" << c.late_acknowledgements
        << ",\"out_of_order_results\":" << c.out_of_order_results
        << ",\"reconciliation_queries\":" << c.reconciliation_queries
        << ",\"reconciliation_absences\":" << c.reconciliation_absences
        << ",\"reconciliation_timeouts\":" << c.reconciliation_timeouts
        << ",\"reconciliation_contradictions\":" << c.reconciliation_contradictions
        << ",\"reconciliation_errors\":" << c.reconciliation_errors
        << ",\"reconciliation_plan_timeouts\":"
        << c.reconciliation_plan_timeouts
        << ",\"stale_reconciliation_observations\":"
        << c.stale_reconciliation_observations
        << ",\"storage_saturation_rejections\":" << c.storage_saturation_rejections
        << ",\"dedup_capacity_rejections\":" << c.dedup_capacity_rejections
        << ",\"pending_submission_rejections\":" << c.pending_submission_rejections
        << ",\"unknown_outcome_capacity_rejections\":"
        << c.unknown_outcome_capacity_rejections
        << ",\"reconciliation_capacity_rejections\":"
        << c.reconciliation_capacity_rejections
        << ",\"shutdown_inflight_unknown\":" << c.shutdown_inflight_unknown
        << ",\"repeated_reconciliation_requests\":"
        << c.repeated_reconciliation_requests
        << ",\"candidates_archived\":" << c.candidates_archived
        << ",\"durable_duplicates\":" << c.durable_duplicates
        << ",\"durable_write_rejections\":" << c.durable_write_rejections
        << ",\"persistence_deferrals\":" << c.persistence_deferrals
        << ",\"intention_not_enqueued\":" << c.intention_not_enqueued
        << ",\"intention_rejected\":" << c.intention_rejected
        << ",\"abandoned_after_intention\":" << c.abandoned_after_intention
        << ",\"archived_reconciliations\":" << c.archived_reconciliations
        << ",\"archived_transitions\":" << c.archived_transitions
        << ",\"evidence_bound_refusals\":" << c.evidence_bound_refusals
        << ",\"admission_backpressure_pauses\":" << c.admission_backpressure_pauses
        << "},\"current_states\":{"
        << "\"discovered\":" << s.discovered
        << ",\"verified\":" << s.verified
        << ",\"constructed\":" << s.constructed
        << ",\"awaiting_eligibility\":" << s.awaiting_eligibility
        << ",\"admitted\":" << s.admitted
        << ",\"submission_pending\":" << s.submission_pending
        << ",\"submission_attempted\":" << s.submission_attempted
        << ",\"submission_not_sent\":" << s.submission_not_sent
        << ",\"daemon_accepted\":" << s.daemon_accepted
        << ",\"daemon_rejected\":" << s.daemon_rejected
        << ",\"unknown_outcome\":" << s.unknown_outcome
        << ",\"confirmed\":" << s.confirmed
        << ",\"matured\":" << s.matured
        << ",\"orphaned\":" << s.orphaned
        << ",\"total_candidates\":" << s.total_candidates
        << ",\"archived_total\":" << s.archived_total
        << ",\"archived_confirmed\":" << s.archived_confirmed
        << ",\"archived_matured\":" << s.archived_matured
        << ",\"archived_orphaned\":" << s.archived_orphaned
        << ",\"archived_rejected\":" << s.archived_rejected
        << ",\"archived_not_sent\":" << s.archived_not_sent
        << ",\"archived_abandoned_stale\":" << s.archived_abandoned_stale
        << "},\"current_gauges\":{"
        << "\"pending_reconciliation\":" << s.pending_reconciliation
        << ",\"unresolved_reconciliation_failures\":"
        << s.unresolved_reconciliation_failures
        << ",\"genuine_reconciliation_failures\":"
        << s.genuine_reconciliation_failures
        << ",\"unresolved_absence_reconciliation\":"
        << s.unresolved_absence_reconciliation
        << ",\"pending_canonical_replacement\":"
        << s.pending_canonical_replacement
        << ",\"current_eligibility_failures\":"
        << s.current_eligibility_failures
        << ",\"genuine_eligibility_failures\":"
        << s.genuine_eligibility_failures
        << ",\"pending_submissions\":" << s.pending_submissions
        << ",\"unknown_outcomes\":" << s.unknown_outcomes
        << ",\"reconciliation_work\":" << s.reconciliation_work
        << ",\"dedup_identities\":" << s.dedup_identities
        << ",\"serialized_block_bytes\":" << s.serialized_block_bytes
        << ",\"storage_saturated\":" << s.storage_saturated
        << ",\"mining_paused\":" << s.mining_paused
        << ",\"persistence_failed\":" << s.persistence_failed
        << ",\"hot_capacity\":" << s.hot_capacity
        << ",\"archived_summaries\":" << s.archived_summaries
        << ",\"deferred_persistence_writes\":" << s.deferred_persistence_writes
        << ",\"persistence_backpressure\":" << s.persistence_backpressure
        << ",\"abandoned_after_intention\":" << s.abandoned_after_intention
        << "}}";
    return out.str();
}

BlockSubmissionController::BlockSubmissionController(
    const JobRegistry& registry, BlockLifecycleLimits limits,
    bool submission_enabled, SubmissionCommandSink command_sink,
    BlockLifecycleLogSink log_sink, std::uint64_t transport_lifetime_id,
    std::string selected_fixture_hash_hex, BlockPersistenceHooks persistence,
    std::function<std::uint64_t()> owner_clock,
    bool live_isolated_submission,
    std::string expected_nettype,
    std::function<std::uint64_t()> owner_wall_clock,
    bool isolated_single_node)
    : registry_(&registry),
      gate_(registry),
      limits_(limits),
      submission_enabled_(submission_enabled),
      command_sink_(std::move(command_sink)),
      log_sink_(std::move(log_sink)),
      selected_fixture_hash_hex_(std::move(selected_fixture_hash_hex)),
      live_isolated_submission_(live_isolated_submission),
      isolated_single_node_(isolated_single_node),
      expected_nettype_(std::move(expected_nettype)),
      controller_lifetime_(next_transport_session()),
      transport_lifetime_id_(transport_lifetime_id == 0
                               ? next_transport_session()
                               : transport_lifetime_id),
      authorization_gate_(std::make_shared<SubmissionAuthorizationGate>(
          controller_lifetime_, live_isolated_submission)),
      persistence_(std::move(persistence)),
      owner_clock_(std::move(owner_clock)),
      owner_wall_clock_(std::move(owner_wall_clock)) {
    if (!live_isolated_submission_ && !selected_fixture_hash_hex_.empty())
        selected_fixture_ =
            find_approved_mock_fixture_by_hex(selected_fixture_hash_hex_);
}

BlockSubmissionController::~BlockSubmissionController() {
    authorization_gate_->shutdown();
}

void BlockSubmissionController::note_candidate_template_retained(
    const ManagedCandidate& record) const {
    if (template_observer_ && record.candidate &&
        record.candidate->original_template())
        template_observer_(record.candidate->original_template().get(), true);
}

void BlockSubmissionController::note_candidate_template_released(
    const ManagedCandidate& record) const {
    if (template_observer_ && record.candidate &&
        record.candidate->original_template())
        template_observer_(record.candidate->original_template().get(), false);
}

void BlockSubmissionController::apply_owner_authority(
    const FreshChainState& chain, std::uint64_t now_ms, bool authoritative) {
    authorization_gate_->update_lease(chain, now_ms, authoritative);
    const bool authority_lost =
        latest_chain_set_ && latest_authority_ && !authoritative;
    const bool chain_rolled_back =
        latest_chain_set_ && latest_chain_.tip_known && chain.tip_known &&
        (chain.tip_height < latest_chain_.tip_height ||
         (chain.tip_height == latest_chain_.tip_height &&
          chain.top_hash != latest_chain_.top_hash));
    if (authority_lost || chain_rolled_back) reset_all_replacement_pending();
    latest_chain_ = chain;
    latest_authority_ = authoritative;
    latest_chain_set_ = true;
    owner_now_ms_ = now_ms;
}

bool BlockSubmissionController::storage_healthy() const {
    if (persistence_failed_ || async_storage_failure_.load(std::memory_order_acquire))
        return false;
    if (persistence_.healthy && !persistence_.healthy()) return false;
    return true;
}

std::uint64_t BlockSubmissionController::current_owner_now_ms() const {
    if (owner_clock_) return owner_clock_();
    return owner_now_ms_;
}

std::uint64_t BlockSubmissionController::current_owner_wall_ms() const {
    if (owner_wall_clock_) return owner_wall_clock_();
    return static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::system_clock::now().time_since_epoch())
            .count());
}

bool BlockSubmissionController::current_eligibility_ok(
    const ManagedCandidate& record, std::uint64_t now_ms,
    std::string& reason) const {
    if (!record.candidate) {
        reason = "missing_candidate_record";
        return false;
    }
    if (!latest_chain_set_ || !latest_authority_) {
        reason = "current_owner_authority_unavailable";
        return false;
    }
    std::string authority_reason;
    if (!fresh_chain_is_authoritative(latest_chain_, now_ms, &authority_reason)) {
        reason = authority_reason.empty() ? "tip_not_authorized" : authority_reason;
        return false;
    }
    std::string integrity_error;
    if (!revalidate_admitted_candidate(*record.candidate, integrity_error)) {
        reason = integrity_error;
        return false;
    }
    const auto parent = classify_parent(*record.candidate, latest_chain_, now_ms);
    if (parent == CandidateParentClass::unknown_parent ||
        parent == CandidateParentClass::incompatible_parent) {
        reason = parent == CandidateParentClass::unknown_parent
                     ? "unknown_parent"
                     : "incompatible_parent";
        return false;
    }
    if (record.candidate->network_difficulty() != latest_chain_.next_difficulty ||
        latest_chain_.next_difficulty.is_zero()) {
        reason = "network_difficulty_mismatch";
        return false;
    }
    if (!live_isolated_submission_) {
        const ApprovedMockFixture* fixture =
            selected_fixture_ != nullptr
                ? selected_fixture_
                : find_approved_mock_fixture(record.candidate->canonical_block_hash());
        if (fixture == nullptr ||
            fixture->canonical_block_hash != record.candidate->canonical_block_hash() ||
            (selected_fixture_ != nullptr &&
             !same_fixture(*fixture, *selected_fixture_))) {
            reason = "unapproved_mock_fixture";
            return false;
        }
        if (record.candidate->height() != fixture->height) {
            reason = "approved_fixture_height_mismatch";
            return false;
        }
    }
    return true;
}

// ---------------------------------------------------------------------------
// Durable write plumbing (R3-C / R3-I)
// ---------------------------------------------------------------------------

bool BlockSubmissionController::persist_now(PersistenceCommand&& command) {
    if (!persistence_.submit) return false;
    return persistence_.submit(std::move(command));
}

bool BlockSubmissionController::persist(PersistenceCommand&& command,
                                        std::uint64_t now_ms) {
    if (!persistence_configured()) return false;
    if (persistence_failed_ || async_storage_failure_.load(std::memory_order_acquire)) {
        // Fail-closed: nothing further can commit in this lifetime; the
        // durable state already recorded is what recovery will see.
        note_log("persistence_write_skipped_after_failure",
                 "\"command\":" + std::to_string(static_cast<int>(command.type)));
        return false;
    }
    // Preserve per-candidate write order: once anything is deferred, every
    // later write queues behind it.
    if (deferred_.empty() && persist_now(PersistenceCommand(command))) return true;
    if (persistence_.healthy && !persistence_.healthy()) {
        on_persistence_failure("persistence_unhealthy_on_submit", now_ms);
        return false;
    }
    if (deferred_.size() >= limits_.max_deferred_persistence_writes) {
        on_persistence_failure("deferred_persistence_write_bound_exceeded", now_ms);
        return false;
    }
    auto shared = std::make_shared<PersistenceCommand>(std::move(command));
    deferred_.push_back([this, shared] { return persist_now(PersistenceCommand(*shared)); });
    ++cumulative_.persistence_deferrals;
    persistence_backpressure_ = true;
    note_log("persistence_write_deferred",
             "\"command\":" + std::to_string(static_cast<int>(shared->type)) +
                 ",\"deferred\":" + std::to_string(deferred_.size()));
    refresh_saturation();
    return true;
}

void BlockSubmissionController::drain_deferred(std::uint64_t now_ms) {
    while (!deferred_.empty()) {
        if (persistence_failed_ || async_storage_failure_.load(std::memory_order_acquire))
            return;
        if (!deferred_.front()()) {
            if (persistence_.healthy && !persistence_.healthy())
                on_persistence_failure("persistence_unhealthy_on_deferred_submit", now_ms);
            return;
        }
        deferred_.pop_front();
    }
    persistence_backpressure_ = false;
}

std::size_t BlockSubmissionController::free_critical_slots() const {
    if (!persistence_configured()) return std::numeric_limits<std::size_t>::max();
    if (!persistence_.capacity) return std::numeric_limits<std::size_t>::max();
    return persistence_.capacity().critical_slots;
}

bool BlockSubmissionController::persistence_admission_room(std::string& reason) const {
    if (!persistence_configured()) return true;
    if (!deferred_.empty()) {
        reason = "persistence_writes_deferred";
        return false;
    }
    if (persistence_.capacity) {
        const PersistenceCapacity c = persistence_.capacity();
        if (!c.healthy) {
            reason = "persistence_unhealthy";
            return false;
        }
        if (c.critical_slots < persistence_tier_admission) {
            reason = "persistence_queue_backpressure";
            return false;
        }
        if (c.soft_limit_reached) {
            reason = c.soft_limit_reason.empty() ? std::string("durable_storage_soft_limit")
                                                 : c.soft_limit_reason;
            return false;
        }
    }
    return true;
}

void BlockSubmissionController::handle_write_failure(const PersistenceWriteResult& result,
                                                     const std::string& operation,
                                                     std::uint64_t now_ms) {
    if (result.status == PersistenceWriteStatus::critical_failure) {
        on_persistence_failure(operation + ":" + result.error, now_ms);
        return;
    }
    ++cumulative_.durable_write_rejections;
    note_log("persistence_write_rejected",
             "\"operation\":" + json_quote(operation) + ",\"status\":" +
                 json_quote(std::string(describe(result.status))) +
                 ",\"error\":" + json_quote(result.error));
}

void BlockSubmissionController::persist_lifecycle(const ManagedCandidate& record,
                                                  std::optional<BlockState> expected_state,
                                                  std::uint64_t now_ms) {
    if (!persistence_configured() || !record.candidate) return;
    PersistenceCommand cmd;
    cmd.type = PersistenceCommandType::update_candidate_lifecycle;
    cmd.candidate_admission_sequence = record.key;
    cmd.new_state = record.lifecycle.state();
    cmd.expected_state = expected_state;
    cmd.confirmations = record.confirmations;
    cmd.chain_height = record.chain_height;
    cmd.canonical = record.canonical;
    cmd.matured = record.matured;
    const std::uint64_t key = record.key;
    cmd.result_completion = [this, key](const PersistenceWriteResult& r) {
        if (r.committed()) return;
        handle_write_failure(r, "lifecycle seq=" + std::to_string(key),
                             current_owner_now_ms());
    };
    persist(std::move(cmd), now_ms);
}

void BlockSubmissionController::latch_storage_saturation(
    const std::string& reason, std::uint64_t now_ms) {
    const bool was_latched = storage_saturated_;
    storage_saturated_ = true;
    if (!was_latched && persistence_configured()) {
        saturation_latch_pending_ = true;
        saturation_latch_reason_ = reason;
    }
    if (saturation_latch_pending_ && !saturation_latch_in_flight_ &&
        free_critical_slots() >= persistence_tier_saturation &&
        !(persistence_failed_ || async_storage_failure_.load(std::memory_order_acquire))) {
        PersistenceCommand cmd;
        cmd.type = PersistenceCommandType::record_storage_saturation;
        cmd.storage_saturated = true;
        cmd.storage_saturation_reason = saturation_latch_reason_;
        cmd.result_completion = [this](const PersistenceWriteResult& r) {
            saturation_latch_in_flight_ = false;
            if (r.committed()) {
                saturation_latch_pending_ = false;
                note_log("storage_saturation_latch_committed",
                         "\"reason\":" + json_quote(saturation_latch_reason_));
                return;
            }
            // Not committed: retried from tick() unless the store failed.
            handle_write_failure(r, "storage_saturation_latch", current_owner_now_ms());
        };
        if (persist_now(std::move(cmd))) saturation_latch_in_flight_ = true;
    }
    refresh_saturation();
    (void)now_ms;
}

void BlockSubmissionController::note_log(const std::string& event,
                                         const std::string& fields) const {
    if (!log_sink_) return;
    log_sink_(event, fields);
}

std::uint64_t BlockSubmissionController::next_generation() {
    return ++generation_counter_;
}

std::uint64_t BlockSubmissionController::next_key() {
    return ++candidate_key_counter_;
}

BlockSubmissionController::ManagedCandidate*
BlockSubmissionController::find_by_key(std::uint64_t key) {
    for (auto& record : candidates_) {
        if (record.key == key) return &record;
    }
    return nullptr;
}

const BlockSubmissionController::ManagedCandidate*
BlockSubmissionController::find_by_key(std::uint64_t key) const {
    for (const auto& record : candidates_) {
        if (record.key == key) return &record;
    }
    return nullptr;
}

BlockSubmissionController::ManagedCandidate*
BlockSubmissionController::find_by_hash(const Hash32& hash) {
    const auto it = dedup_index_.find(hash);
    if (it == dedup_index_.end()) return nullptr;
    return find_by_key(it->second);
}

bool BlockSubmissionController::apply_event(ManagedCandidate& record,
                                            BlockEvent event) {
    // R3: lifecycle changes are made durable explicitly by the operation that
    // causes them (admission, intention, outcome, evidence, abandonment);
    // apply_event itself never writes. Pre-intention admitted<->awaiting
    // eligibility toggles are informational and are not persisted.
    const BlockState before = record.lifecycle.state();
    const bool result = record.lifecycle.apply(event);
    if (result && before != record.lifecycle.state())
        record.state_entered_ms = current_owner_now_ms();
    return result;
}

std::uint64_t BlockSubmissionController::current_unknown_count() const {
    std::uint64_t count = 0;
    for (const auto& record : candidates_) {
        if (record.lifecycle.state() == BlockState::unknown_outcome) ++count;
    }
    return count;
}

std::uint64_t BlockSubmissionController::current_pending_submission_count() const {
    std::uint64_t count = 0;
    for (const auto& record : candidates_) {
        const auto state = record.lifecycle.state();
        if (state == BlockState::submission_pending ||
            state == BlockState::submission_attempted)
            ++count;
    }
    return count;
}

std::uint64_t BlockSubmissionController::current_reconciliation_demand() const {
    std::uint64_t count = 0;
    for (const auto& record : candidates_) {
        const auto state = record.lifecycle.state();
        if (state == BlockState::accepted ||
            state == BlockState::unknown_outcome ||
            state == BlockState::confirmed ||
            state == BlockState::matured ||
            state == BlockState::orphaned ||
            state == BlockState::rejected ||
            state == BlockState::submission_not_sent)
            ++count;
    }
    return count;
}

std::size_t BlockSubmissionController::effective_hot_capacity() const noexcept {
    return std::min(limits_.max_candidates, limits_.max_dedup_identities);
}

std::size_t BlockSubmissionController::hot_soft_limit() const noexcept {
    const std::size_t n = effective_hot_capacity();
    const std::size_t reserve = n == 0 ? 0 : std::min(limits_.admission_reserve, n - 1);
    return n - reserve;
}

void BlockSubmissionController::refresh_saturation() {
    // R3-E: the mining pause is dynamic. It reflects current capacity and
    // clears when archival or reconciliation frees room. The durable
    // storage-saturation latch remains an operator-visible alarm (metrics,
    // logs) until explicitly acknowledged; it does not by itself pause mining.
    std::string reason;
    std::uint64_t serialized_bytes = 0;
    for (const auto& record : candidates_) {
        if (record.candidate) serialized_bytes += record.candidate->serialized_block().size();
    }
    const std::uint64_t byte_reserve =
        static_cast<std::uint64_t>(largest_block_bytes_) *
        std::max<std::uint64_t>(1, limits_.admission_reserve);
    std::string persistence_reason;
    if (persistence_failed_ || async_storage_failure_.load(std::memory_order_acquire)) {
        reason = "persistence_failed";
    } else if (candidates_.size() >= hot_soft_limit()) {
        // Pending or eligible archival is not reclaimed capacity. Mining
        // pauses at the soft limit to preserve admission headroom until the
        // durable archive commit actually frees a hot slot.
        reason = "hot_ledger_capacity";
    } else if (largest_block_bytes_ != 0 &&
               serialized_bytes + byte_reserve > limits_.max_serialized_block_bytes) {
        reason = "serialized_block_capacity";
    } else if (current_unknown_count() >= limits_.max_unknown_outcomes) {
        reason = "unknown_outcome_capacity";
    } else if (current_reconciliation_demand() >= limits_.max_reconciliation_work) {
        reason = "reconciliation_work_capacity";
    } else if (!persistence_admission_room(persistence_reason)) {
        reason = persistence_reason;
    }
    if (!reason.empty() && !mining_paused_) {
        if (reason.rfind("persistence_", 0) == 0) ++cumulative_.admission_backpressure_pauses;
        note_log("mining_paused", "\"reason\":" + json_quote(reason));
    } else if (reason.empty() && mining_paused_) {
        note_log("mining_resumed", "\"previous_reason\":" + json_quote(pause_reason_));
    }
    mining_paused_ = !reason.empty();
    pause_reason_ = reason;
}

bool BlockSubmissionController::has_reclaimable_terminal_candidate(
    std::uint64_t now_ms) const {
    // Archive scheduling backoff: never spin on persistence backpressure or
    // a rejected archive write.
    if (now_ms < retention_retry_after_ms_) return false;
    if (!deferred_.empty() || persistence_backpressure_) return false;
    if (persistence_failed_ || async_storage_failure_.load(std::memory_order_acquire))
        return false;
    if (persistence_configured() && persistence_.capacity) {
        const PersistenceCapacity capacity = persistence_.capacity();
        if (capacity.available && !capacity.healthy) return false;
        // Archival retires a canonical identity into a durable tombstone; do
        // not treat a candidate as reclaimable when the archive transaction
        // would refuse for lack of tombstone capacity (fail closed, pause).
        if (capacity.available && capacity.tombstones_remaining == 0)
            return false;
    }
    for (const auto& record : candidates_) {
        if (!record.candidate) continue;
        // Pending archival is not reclaimed capacity.
        if (record.archive_in_flight || record.replacement_transition_in_flight ||
            !record.durable_admitted) continue;
        if (intention_in_flight_.count(record.key) != 0) continue;
        if (pending_ && pending_->candidate_key == record.key) continue;
        if (reconcile_.active && !reconcile_.archived &&
            reconcile_.candidate_key == record.key)
            continue;
        if (archive_reason_for(record, now_ms, true) != nullptr) return true;
    }
    return false;
}

void BlockSubmissionController::record_saturated_candidate(
    const AdmittedCandidate& candidate, std::uint64_t now_ms,
    std::string reason) {
    if (saturation_evidence_.size() >= limits_.max_saturated_candidate_evidence) {
        if (saturation_evidence_.empty()) {
            ++saturation_evidence_dropped_;
            return;
        }
        saturation_evidence_.erase(saturation_evidence_.begin());
        ++saturation_evidence_dropped_;
    }
    SaturatedCandidateEvidence ev;
    ev.sequence = static_cast<std::uint64_t>(saturation_evidence_.size() + 1 +
                                             saturation_evidence_dropped_);
    ev.observed_ms = now_ms;
    ev.canonical_block_hash = candidate.canonical_block_hash();
    ev.pow_hash = candidate.pow_hash();
    ev.height = candidate.height();
    ev.previous_hash = candidate.previous_hash();
    ev.template_id = candidate.template_id();
    ev.reason = std::move(reason);
    saturation_evidence_.push_back(ev);
    note_log("candidate_storage_saturation_evidence",
             "\"block_hash\":\"" + hex_hash(ev.canonical_block_hash) +
                 "\",\"height\":" + std::to_string(ev.height) +
                 ",\"reason\":" + json_quote(ev.reason) +
                 ",\"evidence_sequence\":" + std::to_string(ev.sequence));
}

void BlockSubmissionController::add_evidence(
    ManagedCandidate& record, const ChainTransitionEvidence& evidence) {
    if (record.evidence.size() >= limits_.max_evidence_records_per_candidate) {
        if (record.evidence.empty()) {
            ++record.evidence_dropped;
            return;
        }
        record.evidence.erase(record.evidence.begin());
        ++record.evidence_dropped;
        note_log("candidate_evidence_trimmed",
                 "\"block_hash\":\"" + hex_hash(record.candidate->canonical_block_hash()) +
                     "\",\"dropped\":" + std::to_string(record.evidence_dropped));
    }
    record.evidence.push_back(evidence);
}

void BlockSubmissionController::finalize_admission(std::uint64_t key,
                                                   std::uint64_t now_ms) {
    ManagedCandidate* record = find_by_key(key);
    if (record == nullptr || !record->candidate) return;
    if (record->lifecycle.state() != BlockState::pending_durable_admission) return;
    record->durable_admitted = true;
    if (apply_event(*record, BlockEvent::admitted)) {
        ++cumulative_.candidates_admitted;
        if (apply_event(*record, BlockEvent::awaiting_eligibility))
            record->next_eligibility_ms = now_ms;
    }
    note_log(persistence_configured() ? "candidate_durable_admission_confirmed"
                                      : "candidate_admitted",
             "\"block_hash\":\"" + hex_hash(record->candidate->canonical_block_hash()) +
                 "\",\"height\":" + std::to_string(record->candidate->height()) +
                 ",\"pow_hash\":\"" + hex_hash(record->candidate->pow_hash()) +
                 "\",\"admission_sequence\":" + std::to_string(key));
    refresh_saturation();
}

void BlockSubmissionController::remember_archived_identity(const Hash32& hash) {
    // In-memory dedup window for archived identities, bounded by the room the
    // hot ledger leaves inside max_dedup_identities. Durable deduplication
    // (unique canonical identity across hot and archived rows) is the
    // authoritative backstop when persistence is configured.
    const std::size_t room = limits_.max_dedup_identities > candidates_.size()
                                 ? limits_.max_dedup_identities - candidates_.size()
                                 : 0;
    if (archived_identities_.count(hash) != 0) return;
    while (!archived_identity_order_.empty() && archived_identity_order_.size() >= room) {
        archived_identities_.erase(archived_identity_order_.front());
        archived_identity_order_.pop_front();
    }
    if (room == 0) return;
    archived_identity_order_.push_back(hash);
    archived_identities_[hash] = 0;
}

CandidateLedgerResult BlockSubmissionController::admit_candidate(
    const VerificationReceipt& receipt,
    const CandidateBlockResult& constructed,
    const FreshChainState& chain,
    std::uint64_t now_ms,
    const std::optional<Hash32>& expected_block_hash) {
    CandidateLedgerResult result;
    ++cumulative_.candidates_discovered;
    CandidateAdmissionOutcome outcome = gate_.admit(
        receipt, constructed, chain, now_ms, next_key(), expected_block_hash);
    if (!outcome.ok || !outcome.candidate) {
        result.status = CandidateLedgerStatus::invalid_receipt;
        result.error = outcome.error.empty() ? "invalid_receipt" : outcome.error;
        note_log("candidate_admission_rejected",
                 "\"error\":" + json_quote(result.error));
        return result;
    }
    const auto& admitted = *outcome.candidate;
    largest_block_bytes_ = std::max(largest_block_bytes_, admitted.serialized_block().size());
    const auto existing_it = dedup_index_.find(admitted.canonical_block_hash());
    if (existing_it != dedup_index_.end()) {
        const auto* existing = find_by_key(existing_it->second);
        const CandidateIdentityRelation relation =
            existing != nullptr && existing->candidate
                ? compare_candidate_identity(*existing->candidate, admitted)
                : CandidateIdentityRelation::conflict;
        if (relation == CandidateIdentityRelation::alternative_proof) {
            // Preserve the first admitted candidate and its durable row. The
            // alternative valid proof is recognized, counted and logged, but
            // never replaces it, deduplicates as a second identity, or
            // schedules another submission attempt.
            ++cumulative_.alternative_proofs;
            result.status = CandidateLedgerStatus::alternative_proof;
            result.admission_sequence = existing_it->second;
            result.error = "alternative_valid_proof_for_canonical_block_identity";
            note_log("candidate_alternative_proof",
                     "\"block_hash\":\"" +
                         hex_hash(admitted.canonical_block_hash()) +
                         "\",\"existing_admission_sequence\":" +
                         std::to_string(existing_it->second) +
                         ",\"pow_hash\":\"" + hex_hash(admitted.pow_hash()) + "\"");
            return result;
        }
        if (relation == CandidateIdentityRelation::conflict) {
            ++cumulative_.identity_conflicts;
            result.status = CandidateLedgerStatus::identity_conflict;
            result.error = "conflicting_metadata_for_canonical_block_identity";
            note_log("candidate_identity_conflict",
                     "\"block_hash\":\"" +
                         hex_hash(admitted.canonical_block_hash()) + "\"");
            return result;
        }
        ++cumulative_.duplicate_candidates;
        result.status = CandidateLedgerStatus::duplicate;
        result.admission_sequence = existing_it->second;
        note_log("candidate_duplicate",
                 "\"block_hash\":\"" +
                     hex_hash(admitted.canonical_block_hash()) +
                     "\",\"height\":" + std::to_string(admitted.height()));
        return result;
    }
    if (archived_identities_.count(admitted.canonical_block_hash()) != 0) {
        ++cumulative_.duplicate_candidates;
        result.status = CandidateLedgerStatus::duplicate;
        note_log("candidate_duplicate_archived",
                 "\"block_hash\":\"" + hex_hash(admitted.canonical_block_hash()) + "\"");
        return result;
    }

    std::uint64_t serialized_bytes = 0;
    for (const auto& record : candidates_) {
        if (record.candidate)
            serialized_bytes += record.candidate->serialized_block().size();
    }
    if (dedup_index_.size() >= limits_.max_dedup_identities) {
        ++cumulative_.dedup_capacity_rejections;
        ++cumulative_.storage_saturation_rejections;
        record_saturated_candidate(admitted, now_ms,
                                   "dedup_identity_capacity_exhausted");
        latch_storage_saturation("dedup_identity_capacity_exhausted", now_ms);
        result.status = CandidateLedgerStatus::dedup_capacity_saturated;
        result.error = "dedup_identity_capacity_exhausted";
        return result;
    }
    if (candidates_.size() >= limits_.max_candidates) {
        ++cumulative_.storage_saturation_rejections;
        record_saturated_candidate(admitted, now_ms,
                                   "candidate_record_capacity_exhausted");
        latch_storage_saturation("candidate_record_capacity_exhausted", now_ms);
        result.status = CandidateLedgerStatus::capacity_saturated;
        result.error = "candidate_record_capacity_exhausted";
        return result;
    }
    if (serialized_bytes + admitted.serialized_block().size() >
        limits_.max_serialized_block_bytes) {
        ++cumulative_.storage_saturation_rejections;
        record_saturated_candidate(admitted, now_ms,
                                   "serialized_block_storage_capacity_exhausted");
        latch_storage_saturation("serialized_block_storage_capacity_exhausted", now_ms);
        result.status = CandidateLedgerStatus::serialized_bytes_saturated;
        result.error = "serialized_block_storage_capacity_exhausted";
        return result;
    }

    ManagedCandidate record;
    record.candidate = outcome.candidate;
    record.key = admitted.admission_sequence();
    record.admitted_ms = now_ms;
    record.admitted_wall_ms = current_owner_wall_ms();
    record.state_entered_ms = now_ms;
    record.next_eligibility_ms = now_ms;
    record.next_reconcile_ms = add_ms(now_ms, limits_.reconciliation_interval_ms);
    (void)apply_event(record, BlockEvent::locally_verified);
    (void)apply_event(record, BlockEvent::constructed);
    (void)apply_event(record, BlockEvent::pending_durable_admission);
    ++cumulative_.candidates_verified;
    ++cumulative_.candidates_constructed;
    const Hash32 hash = admitted.canonical_block_hash();
    const std::uint64_t key = record.key;
    dedup_index_[hash] = key;
    candidates_.push_back(std::move(record));
    note_candidate_template_retained(candidates_.back());
    result.status = CandidateLedgerStatus::admitted;
    result.admission_sequence = key;
    note_log("candidate_pending_durable_admission",
             "\"block_hash\":\"" + hex_hash(hash) + "\",\"height\":" +
                  std::to_string(admitted.height()) + ",\"pow_hash\":\"" +
                  hex_hash(admitted.pow_hash()) + "\"");
    if (!persistence_configured()) {
        finalize_admission(key, now_ms);
        return result;
    }
    // Durable admission: the candidate stays pending_durable_admission (no
    // submission authority) until the admission transaction commits. A
    // command that cannot be enqueued is deferred, never dropped.
    PersistenceCommand cmd;
    cmd.type = PersistenceCommandType::admit_candidate;
    cmd.admitted_candidate = outcome.candidate;
    cmd.candidate_admission_sequence = key;
    cmd.result_completion = [this, key, hash, candidate = outcome.candidate](
                                const PersistenceWriteResult& r) {
        const std::uint64_t completed_now = current_owner_now_ms();
        if (r.committed()) {
            finalize_admission(key, completed_now);
            return;
        }
        // Not committed: the in-memory pending record is withdrawn.
        for (auto it = candidates_.begin(); it != candidates_.end(); ++it) {
            if (it->key == key &&
                it->lifecycle.state() == BlockState::pending_durable_admission) {
                note_candidate_template_released(*it);
                candidates_.erase(it);
                break;
            }
        }
        const auto dit = dedup_index_.find(hash);
        if (dit != dedup_index_.end() && dit->second == key) dedup_index_.erase(dit);
        switch (r.status) {
        case PersistenceWriteStatus::rejected_duplicate:
            // Historical (archived or earlier-lifetime) identity: durable
            // deduplication; nothing is lost.
            ++cumulative_.durable_duplicates;
            ++cumulative_.duplicate_candidates;
            remember_archived_identity(hash);
            note_log("candidate_duplicate_durable",
                     "\"block_hash\":\"" + hex_hash(hash) + "\",\"detail\":" +
                         json_quote(r.error));
            break;
        case PersistenceWriteStatus::rejected_storage_bound:
            ++cumulative_.storage_saturation_rejections;
            record_saturated_candidate(*candidate, completed_now,
                                       "durable_storage_bound:" + r.error);
            latch_storage_saturation("durable_storage_bound", completed_now);
            break;
        default:
            note_log("candidate_durable_admission_failed",
                     "\"block_hash\":\"" + hex_hash(hash) + "\",\"status\":" +
                         json_quote(std::string(describe(r.status))) +
                         ",\"error\":" + json_quote(r.error));
            handle_write_failure(r, "admit_candidate", completed_now);
            break;
        }
        refresh_saturation();
    };
    persist(std::move(cmd), now_ms);
    refresh_saturation();
    return result;
}

namespace {

// MP-REL-002R1: normal chain/authority deferrals resolve by themselves (or by
// stale archival) and are presented as pending. Everything else (candidate
// integrity, fixture/configuration, or a same-parent difficulty
// inconsistency) is a genuine failure; unknown reasons fail closed to genuine.
// A restored row with no recorded reason is re-evaluated immediately, so it is
// treated as pending.
bool is_deferred_eligibility_reason(const std::string& reason) noexcept {
    if (reason.empty()) return true;
    return reason == "tip_unknown" || reason == "tip_not_authorized" ||
           reason == "tip_authority_expired" || reason == "tip_height_zero" ||
           reason == "unknown_parent" || reason == "incompatible_parent";
}

} // namespace

BlockSubmissionController::EligibilityContext
BlockSubmissionController::eligibility_context_for(
    const FreshChainState& chain, std::uint64_t now_ms) const noexcept {
    EligibilityContext context;
    context.tip_known = chain.tip_known;
    context.tip_authorized = chain.tip_authorized;
    context.synchronized = chain.synchronized;
    context.authoritative = fresh_chain_is_authoritative(chain, now_ms);
    context.tip_height = chain.tip_height;
    context.top_hash = chain.top_hash;
    context.next_difficulty = chain.next_difficulty;
    context.authority_generation = chain.authority_generation;
    return context;
}

bool BlockSubmissionController::eligibility_retry_due(
    const ManagedCandidate& record, std::uint64_t now_ms,
    const FreshChainState& chain) const noexcept {
    if (record.eligibility_failed) {
        return !record.eligibility_context_valid ||
               !(record.eligibility_context ==
                 eligibility_context_for(chain, now_ms));
    }
    return record.next_eligibility_ms <= now_ms;
}

bool BlockSubmissionController::submission_work_due(
    std::uint64_t now_ms, const FreshChainState& chain) const {
    if (!submission_enabled_ || shutdown_) return false;
    for (const auto& record : candidates_) {
        const auto state = record.lifecycle.state();
        if ((state == BlockState::admitted ||
             state == BlockState::awaiting_eligibility) &&
            eligibility_retry_due(record, now_ms, chain))
            return true;
    }
    return false;
}

bool BlockSubmissionController::reconciliation_due(std::uint64_t now_ms) const {
    if (reconcile_.active) return true;
    for (const auto& record : candidates_) {
        const auto state = record.lifecycle.state();
        if ((state == BlockState::accepted ||
             state == BlockState::unknown_outcome ||
             state == BlockState::confirmed ||
             state == BlockState::matured ||
             state == BlockState::orphaned ||
             state == BlockState::rejected ||
             state == BlockState::submission_not_sent) &&
            record.next_reconcile_ms <= now_ms && !record.archive_in_flight &&
            !record.replacement_transition_in_flight)
            return true;
    }
    for (const auto& archived : archived_) {
        if (!archived.snapshot.had_intention ||
            archived.transition_in_flight || archived.next_reconcile_ms > now_ms)
            continue;
        if (!archived_state_is_protected(archived.snapshot.state) &&
            latest_chain_set_ && latest_chain_.tip_height > archived.snapshot.height &&
            latest_chain_.tip_height - archived.snapshot.height >
                limits_.archived_reconcile_window_blocks)
            continue;
        return true;
    }
    return false;
}

bool BlockSubmissionController::schedule_submission(const FreshChainState& chain,
                                                    std::uint64_t now_ms) {
    if (!submission_enabled_ || shutdown_ || !command_sink_ || persistence_failed_ ||
        async_storage_failure_.load(std::memory_order_acquire))
        return false;
    std::string chain_authority_reason;
    const bool authoritative =
        fresh_chain_is_authoritative(chain, now_ms, &chain_authority_reason);
    const EligibilityContext context = eligibility_context_for(chain, now_ms);
    for (auto& record : candidates_) {
        const auto state = record.lifecycle.state();
        if (state != BlockState::admitted &&
            state != BlockState::awaiting_eligibility)
            continue;
        // R3-J: only a candidate with no durable intention may ever receive a
        // (first and only) intention; an intention in flight is never
        // duplicated.
        if (record.has_intention || record.archive_in_flight) continue;
        if (intention_in_flight_.count(record.key) != 0) continue;
        if (record.lifecycle.submission_attempts() != 0) continue;
        if (!eligibility_retry_due(record, now_ms, chain)) continue;
        if (current_pending_submission_count() + intention_in_flight_.size() >=
            limits_.max_pending_submissions) {
            ++cumulative_.pending_submission_rejections;
            return false;
        }
        if (current_unknown_count() >= limits_.max_unknown_outcomes) {
            ++cumulative_.unknown_outcome_capacity_rejections;
            note_log("submission_deferred_capacity",
                     "\"reason\":\"unknown_outcome_capacity\"");
            return false;
        }
        if (current_reconciliation_demand() >= limits_.max_reconciliation_work) {
            ++cumulative_.reconciliation_capacity_rejections;
            note_log("submission_deferred_capacity",
                     "\"reason\":\"reconciliation_work_capacity\"");
            return false;
        }
        ++cumulative_.eligibility_evaluations;
        auto ineligible = [&](const std::string& reason) {
            const bool new_failure_episode =
                !record.eligibility_failed || !record.eligibility_context_valid ||
                record.last_eligibility_failure != reason;
            if (record.lifecycle.state() == BlockState::admitted)
                (void)apply_event(record, BlockEvent::awaiting_eligibility);
            record.eligibility_failed = true;
            record.last_eligibility_failure = reason;
            record.eligibility_context = context;
            record.eligibility_context_valid = true;
            record.next_eligibility_ms = add_ms(now_ms, limits_.eligibility_retry_ms);
            if (!new_failure_episode) return;
            ++cumulative_.eligibility_failures;
            note_log("candidate_eligibility_failed",
                     "\"block_hash\":\"" +
                         hex_hash(record.candidate->canonical_block_hash()) +
                         "\",\"reason\":" + json_quote(reason));
        };
        std::string integrity_error;
        if (!revalidate_admitted_candidate(*record.candidate, integrity_error)) {
            ineligible(integrity_error);
            continue;
        }
        if (!authoritative) {
            ineligible(chain_authority_reason.empty() ? "tip_not_authorized"
                                                      : chain_authority_reason);
            continue;
        }
        const auto parent = classify_parent(*record.candidate, chain, now_ms);
        if (parent == CandidateParentClass::unknown_parent ||
            parent == CandidateParentClass::incompatible_parent) {
            ineligible(parent == CandidateParentClass::unknown_parent
                           ? "unknown_parent"
                           : "incompatible_parent");
            continue;
        }
        if (record.candidate->network_difficulty() != chain.next_difficulty ||
            chain.next_difficulty.is_zero()) {
            ineligible("network_difficulty_mismatch");
            continue;
        }
        const ApprovedMockFixture* fixture = nullptr;
        if (!live_isolated_submission_) {
            fixture = selected_fixture_ != nullptr
                ? selected_fixture_
                : find_approved_mock_fixture(record.candidate->canonical_block_hash());
            if (fixture == nullptr ||
                fixture->canonical_block_hash != record.candidate->canonical_block_hash() ||
                (selected_fixture_ != nullptr &&
                 !same_fixture(*fixture, *selected_fixture_))) {
                ineligible("unapproved_mock_fixture");
                continue;
            }
            if (record.candidate->height() != fixture->height) {
                ineligible("approved_fixture_height_mismatch");
                continue;
            }
        }
        record.eligibility_failed = false;
        record.last_eligibility_failure.clear();
        record.eligibility_context_valid = false;
        if (record.lifecycle.state() == BlockState::awaiting_eligibility)
            (void)apply_event(record, BlockEvent::admitted);

        const std::uint64_t generation = next_generation();
        std::uint64_t deadline = add_ms(now_ms, limits_.submission_owner_deadline_ms);
        if (chain.has_tip_deadline && chain.tip_deadline_ms < deadline)
            deadline = chain.tip_deadline_ms;

        if (persistence_configured()) {
            // R3-J: the in-memory lifecycle stays admitted until the durable
            // intention commits (the intention transaction itself records
            // submission_attempted). The intention carries immutable
            // eligibility metadata only, never executable authorization.
            if (!deferred_.empty() ||
                free_critical_slots() < persistence_tier_intention) {
                ++cumulative_.intention_not_enqueued;
                record.next_eligibility_ms = add_ms(now_ms, limits_.eligibility_retry_ms);
                return false;
            }
            const std::uint64_t token = ++intention_token_counter_;
            const Hash32 candidate_hash = record.candidate->canonical_block_hash();
            PersistenceCommand cmd;
            cmd.type = PersistenceCommandType::record_submission_intention;
            cmd.candidate_admission_sequence = record.key;
            cmd.attempt_generation = generation;
            cmd.controller_lifetime = controller_lifetime_;
            cmd.transport_lifetime = transport_lifetime_id_;
            cmd.height = record.candidate->height();
            cmd.parent_hash = record.candidate->previous_hash();
            cmd.network_difficulty = record.candidate->network_difficulty();
            cmd.authority_generation = chain.authority_generation;
            cmd.deadline_ms = deadline;
            cmd.gate_epoch = authorization_gate_->current_epoch();
            cmd.result_completion =
                [this, key = record.key, generation, token, candidate_hash, deadline,
                 lifetime = controller_lifetime_](const PersistenceWriteResult& r) {
                    const auto inflight = intention_in_flight_.find(key);
                    if (inflight == intention_in_flight_.end() ||
                        inflight->second.generation != generation ||
                        inflight->second.token != token ||
                        !(inflight->second.candidate_hash == candidate_hash) ||
                        lifetime != controller_lifetime_) {
                        note_log("submission_completion_ignored",
                                 "\"reason\":\"stale_duplicate_or_foreign_completion\",\"candidate_key\":" +
                                     std::to_string(key));
                        return;
                    }
                    intention_in_flight_.erase(inflight);
                    ManagedCandidate* record_ptr = find_by_key(key);
                    if (!record_ptr || !record_ptr->candidate ||
                        !(record_ptr->candidate->canonical_block_hash() == candidate_hash))
                        return;
                    ManagedCandidate& rec = *record_ptr;
                    const std::uint64_t completed_now = current_owner_now_ms();
                    const std::string hash_hex_text = hex_hash(candidate_hash);
                    if (!r.committed()) {
                        // No durable intention exists: the candidate keeps its
                        // pre-submission state and may receive a fresh first
                        // intention later (never a second one).
                        ++cumulative_.intention_rejected;
                        rec.next_eligibility_ms =
                            add_ms(completed_now, limits_.eligibility_retry_ms);
                        note_log("submission_intention_not_committed",
                                 "\"block_hash\":\"" + hash_hex_text + "\",\"status\":" +
                                     json_quote(std::string(describe(r.status))) +
                                     ",\"error\":" + json_quote(r.error));
                        handle_write_failure(r, "record_submission_intention", completed_now);
                        refresh_saturation();
                        return;
                    }
                    // Durable intention committed: mirror the durable
                    // submission_attempted state.
                    rec.has_intention = true;
                    if (rec.lifecycle.state() == BlockState::awaiting_eligibility)
                        (void)apply_event(rec, BlockEvent::admitted);
                    const bool mirrored =
                        apply_event(rec, BlockEvent::submission_pending) &&
                        apply_event(rec, BlockEvent::submission_attempted);
                    if (!mirrored) {
                        on_persistence_failure("intention_commit_contradicts_memory_state",
                                               completed_now);
                        return;
                    }
                    ++cumulative_.submission_attempts;
                    // Committed but not (or no longer) authorized: conservative,
                    // explicit, persisted abandonment. Never retried.
                    auto abandon = [&](const char* reason, const std::string& detail) {
                        (void)apply_event(rec, BlockEvent::submission_not_sent);
                        rec.abandoned_after_intention = true;
                        rec.next_reconcile_ms =
                            add_ms(completed_now, limits_.reconciliation_interval_ms);
                        ++cumulative_.submission_not_sent;
                        ++cumulative_.abandoned_after_intention;
                        note_log("submission_abandoned_after_intention",
                                 "\"block_hash\":\"" + hash_hex_text +
                                     "\",\"reason\":" + json_quote(reason) +
                                     ",\"detail\":" + json_quote(detail));
                        persist_lifecycle(rec, BlockState::submission_attempted, completed_now);
                        refresh_saturation();
                    };
                    std::string health_reason;
                    if (!storage_healthy()) {
                        health_reason = "storage_unhealthy_after_intention";
                    } else if (shutdown_) {
                        health_reason = "shutdown_after_intention";
                    } else if (completed_now >= deadline) {
                        health_reason = "intention_deadline_expired_before_completion";
                    } else {
                        std::string eligibility_error;
                        if (!current_eligibility_ok(rec, completed_now, eligibility_error))
                            health_reason = "authority_invalid_after_intention:" +
                                            eligibility_error;
                    }
                    if (!health_reason.empty()) {
                        abandon("post_commit_authorization_failed", health_reason);
                        return;
                    }
                    std::uint64_t effective_deadline = deadline;
                    if (latest_chain_.has_tip_deadline &&
                        latest_chain_.tip_deadline_ms < effective_deadline)
                        effective_deadline = latest_chain_.tip_deadline_ms;
                    if (completed_now >= effective_deadline) {
                        abandon("post_commit_deadline_expired", "owner_or_tip_deadline_expired");
                        return;
                    }
                    const ApprovedMockFixture* approved = nullptr;
                    if (!live_isolated_submission_) {
                        approved = selected_fixture_ != nullptr
                            ? selected_fixture_
                            : find_approved_mock_fixture(candidate_hash);
                        if (approved == nullptr) {
                            abandon("post_commit_authorization_failed",
                                    "approved_fixture_missing");
                            return;
                        }
                    }
                    auto attempt = authorization_gate_->authorize_attempt(
                        candidate_hash, rec.key, generation, transport_lifetime_id_,
                        rec.candidate->height(), rec.candidate->previous_hash(),
                        rec.candidate->network_difficulty(),
                        latest_chain_.authority_generation, approved,
                        effective_deadline, completed_now);
                    if (!attempt) {
                        abandon("post_commit_authorization_failed", "authorization_gate_rejected");
                        return;
                    }
                    if (!storage_healthy()) {
                        authorization_gate_->mark_finished(attempt);
                        abandon("post_commit_authorization_failed",
                                "storage_failed_after_authorization");
                        return;
                    }
                    SubmissionRpcCommand command;
                    command.kind = SubmissionRpcKind::submit_block;
                    command.session_id = transport_lifetime_id_;
                    command.controller_lifetime = controller_lifetime_;
                    command.generation = generation;
                    command.request_id =
                        make_request_id(transport_lifetime_id_, generation, command.kind);
                    command.block_hex = encode_hex(rec.candidate->serialized_block());
                    command.candidate_hash = candidate_hash;
                    command.height = rec.candidate->height();
                    command.candidate_key = rec.key;
                    command.stage = 0;
                    command.permit = SubmissionPermit(authorization_gate_, attempt);
                    MP_CRASH_BOUNDARY("after_permit_created_before_transmission");
                    PendingCommand pending;
                    pending.kind = command.kind;
                    pending.generation = command.generation;
                    pending.candidate_key = rec.key;
                    pending.stage = 0;
                    pending.started_ms = completed_now;
                    pending.deadline_ms = effective_deadline;
                    pending.candidate_hash = candidate_hash;
                    pending.attempt = attempt;
                    rec.last_attempt_generation = command.generation;
                    rec.attempt_started_ms = completed_now;
                    attempt_generation_index_[command.generation] = rec.key;
                    std::string enqueue_error;
                    if (!command_sink_(command, enqueue_error)) {
                        SubmissionRpcResult result;
                        result.session_id = transport_lifetime_id_;
                        result.controller_lifetime = controller_lifetime_;
                        result.generation = command.generation;
                        result.candidate_key = rec.key;
                        result.stage = 0;
                        result.kind = command.kind;
                        result.candidate_hash = command.candidate_hash;
                        result.submission_outcome = SubmissionTransportOutcome::not_submitted;
                        result.detail = "enqueue_failed:" + enqueue_error;
                        handle_submission_result(result, completed_now, rec.key, attempt, false);
                        return;
                    }
                    pending_ = pending;
                    last_scheduled_kind_ = 1;
                    note_log("submission_attempted",
                             "\"block_hash\":\"" + hash_hex_text + "\",\"height\":" +
                                 std::to_string(rec.candidate->height()) +
                                 ",\"generation\":" + std::to_string(command.generation));
                };
            intention_in_flight_[record.key] = IntentionInFlight{generation, token, candidate_hash};
            if (!persist_now(std::move(cmd))) {
                intention_in_flight_.erase(record.key);
                ++cumulative_.intention_not_enqueued;
                record.next_eligibility_ms = add_ms(now_ms, limits_.eligibility_retry_ms);
                if (!storage_healthy())
                    on_persistence_failure("persistence_unhealthy_on_intention", now_ms);
                return false;
            }
            return false;
        }

        // Volatile path (explicitly authorized volatile submission only):
        // fresh local eligibility was evaluated against the current owner
        // chain and time above; authorize one-shot transmission now.
        if (!(apply_event(record, BlockEvent::submission_pending) &&
              apply_event(record, BlockEvent::submission_attempted)))
            continue;
        ++cumulative_.submission_attempts;
        auto attempt = authorization_gate_->authorize_attempt(
            record.candidate->canonical_block_hash(), record.key, generation,
            transport_lifetime_id_, record.candidate->height(),
            record.candidate->previous_hash(),
            record.candidate->network_difficulty(),
            chain.authority_generation, fixture, deadline, now_ms);
        if (!attempt) {
            (void)apply_event(record, BlockEvent::submission_not_sent);
            ++cumulative_.submission_not_sent;
            note_log("submission_not_sent",
                     "\"block_hash\":\"" +
                     hex_hash(record.candidate->canonical_block_hash()) +
                     "\",\"reason\":\"authorization_gate_rejected\"");
            continue;
        }
        SubmissionRpcCommand command;
        command.kind = SubmissionRpcKind::submit_block;
        command.session_id = transport_lifetime_id_;
        command.controller_lifetime = controller_lifetime_;
        command.generation = generation;
        command.request_id = make_request_id(transport_lifetime_id_, generation,
                                             command.kind);
        command.block_hex = encode_hex(record.candidate->serialized_block());
        command.candidate_hash = record.candidate->canonical_block_hash();
        command.height = record.candidate->height();
        command.candidate_key = record.key;
        command.stage = 0;
        command.permit = SubmissionPermit(authorization_gate_, attempt);
        MP_CRASH_BOUNDARY("after_permit_created_before_transmission");
        PendingCommand pending;
        pending.kind = command.kind;
        pending.generation = command.generation;
        pending.candidate_key = record.key;
        pending.stage = 0;
        pending.started_ms = now_ms;
        pending.deadline_ms = deadline;
        pending.candidate_hash = record.candidate->canonical_block_hash();
        pending.attempt = attempt;
        record.last_attempt_generation = command.generation;
        record.attempt_started_ms = now_ms;
        attempt_generation_index_[command.generation] = record.key;
        std::string error;
        const bool enqueued = command_sink_(command, error);
        if (!enqueued) {
            SubmissionRpcResult result;
            result.session_id = transport_lifetime_id_;
            result.controller_lifetime = controller_lifetime_;
            result.generation = command.generation;
            result.candidate_key = record.key;
            result.stage = 0;
            result.kind = command.kind;
            result.candidate_hash = command.candidate_hash;
            result.submission_outcome = SubmissionTransportOutcome::not_submitted;
            result.detail = "enqueue_failed:" + error;
            handle_submission_result(result, now_ms, record.key, attempt, false);
            continue;
        }
        pending_ = pending;
        last_scheduled_kind_ = 1;
        note_log("submission_attempted",
                 "\"block_hash\":\"" +
                     hex_hash(record.candidate->canonical_block_hash()) +
                     "\",\"height\":" +
                     std::to_string(record.candidate->height()) +
                     ",\"generation\":" + std::to_string(command.generation));
        return true;
    }
    return false;
}

bool BlockSubmissionController::schedule_reconciliation(std::uint64_t now_ms) {
    if (shutdown_ || !command_sink_) return false;
    if (!reconciliation_prerequisite_available(now_ms)) return false;
    auto note_timeout_on_target = [&]() {
        if (reconcile_.archived) {
            if (auto* archived = find_archived(reconcile_.candidate_key)) {
                reset_replacement_pending(nullptr, archived);
                archived->snapshot.last_observation =
                    ReconciliationObservation::inconclusive_timeout;
                archived->next_reconcile_ms =
                    add_ms(now_ms, limits_.archived_reconcile_interval_ms);
            }
        } else if (auto* record = find_by_key(reconcile_.candidate_key)) {
            reset_replacement_pending(record, nullptr);
            record->last_observation = ReconciliationObservation::inconclusive_timeout;
            record->next_reconcile_ms = add_ms(now_ms, limits_.reconciliation_interval_ms);
        }
    };
    if (reconcile_.active && now_ms >= reconcile_.deadline_ms) {
        ++cumulative_.reconciliation_plan_timeouts;
        ++cumulative_.stale_reconciliation_observations;
        note_timeout_on_target();
        note_log("reconciliation_plan_deadline_expired",
                 "\"candidate_key\":" + std::to_string(reconcile_.candidate_key));
        reconcile_ = ReconcilePlan{};
    }
    if (!reconcile_.active) {
        // MP-011A-R4A: choose the earliest-due eligible target across the hot
        // and archived ledgers together. Hot rows always being due must not
        // starve archived maturity/reorganization checks. Ties prefer the
        // archived target, then the lowest admission sequence, so arbitration
        // is deterministic and a continuously due hot queue cannot hold an
        // equally due archived row behind it.
        ManagedCandidate* chosen = nullptr;
        ArchivedRecord* chosen_archived = nullptr;
        std::uint64_t chosen_due = 0;
        std::uint64_t chosen_sequence = 0;
        bool have_choice = false;
        auto consider_hot = [&](ManagedCandidate& record) {
            if (!have_choice || record.next_reconcile_ms < chosen_due ||
                (record.next_reconcile_ms == chosen_due &&
                 chosen_archived == nullptr && record.key < chosen_sequence)) {
                have_choice = true;
                chosen = &record;
                chosen_archived = nullptr;
                chosen_due = record.next_reconcile_ms;
                chosen_sequence = record.key;
            }
        };
        auto consider_archived = [&](ArchivedRecord& archived) {
            if (!have_choice || archived.next_reconcile_ms < chosen_due ||
                (archived.next_reconcile_ms == chosen_due &&
                 (chosen_archived == nullptr ||
                  archived.snapshot.admission_sequence < chosen_sequence))) {
                have_choice = true;
                chosen = nullptr;
                chosen_archived = &archived;
                chosen_due = archived.next_reconcile_ms;
                chosen_sequence = archived.snapshot.admission_sequence;
            }
        };
        for (auto& record : candidates_) {
            const auto state = record.lifecycle.state();
            if (state != BlockState::accepted &&
                state != BlockState::unknown_outcome &&
                state != BlockState::confirmed &&
                state != BlockState::matured &&
                state != BlockState::orphaned &&
                state != BlockState::rejected &&
                state != BlockState::submission_not_sent)
                continue;
            if (record.archive_in_flight || record.replacement_transition_in_flight) continue;
            if (record.next_reconcile_ms > now_ms) continue;
            consider_hot(record);
        }
        // Archived candidates (maturity is not finality): low-frequency
        // re-reconciliation while within the configured depth window.
        for (auto& archived : archived_) {
            if (!archived.snapshot.had_intention) continue;
            if (archived.transition_in_flight) continue;
            if (archived.next_reconcile_ms > now_ms) continue;
            if (!archived_state_is_protected(archived.snapshot.state) &&
                latest_chain_set_ && latest_chain_.tip_height > archived.snapshot.height &&
                latest_chain_.tip_height - archived.snapshot.height >
                    limits_.archived_reconcile_window_blocks)
                continue;
            consider_archived(archived);
        }
        if (!have_choice) return false;
        reconcile_ = ReconcilePlan{};
        reconcile_.active = true;
        reconcile_.stage = 0;
        reconcile_.started_ms = now_ms;
        reconcile_.deadline_ms =
            add_ms(now_ms, limits_.reconciliation_plan_deadline_ms);
        if (chosen_archived == nullptr) {
            reconcile_.candidate_key = chosen->key;
            reconcile_.candidate_hash = chosen->candidate->canonical_block_hash();
            reconcile_.candidate_height = chosen->candidate->height();
        } else {
            reconcile_.archived = true;
            reconcile_.candidate_key = chosen_archived->snapshot.admission_sequence;
            reconcile_.candidate_hash = chosen_archived->snapshot.block_hash;
            reconcile_.candidate_height = chosen_archived->snapshot.height;
            ++cumulative_.archived_reconciliations;
        }
        ++cumulative_.repeated_reconciliation_requests;
    }
    if (now_ms >= reconcile_.deadline_ms) {
        ++cumulative_.reconciliation_plan_timeouts;
        ++cumulative_.stale_reconciliation_observations;
        note_timeout_on_target();
        reconcile_ = ReconcilePlan{};
        return false;
    }
    const bool target_present =
        reconcile_.archived ? find_archived(reconcile_.candidate_key) != nullptr
                            : (find_by_key(reconcile_.candidate_key) != nullptr &&
                               find_by_key(reconcile_.candidate_key)->candidate);
    if (!target_present) {
        reconcile_ = ReconcilePlan{};
        return false;
    }
    SubmissionRpcCommand command;
    command.session_id = transport_lifetime_id_;
    command.controller_lifetime = controller_lifetime_;
    command.generation = next_generation();
    command.candidate_key = reconcile_.candidate_key;
    command.stage = reconcile_.stage;
    command.candidate_hash = reconcile_.candidate_hash;
    if (reconcile_.stage == 0 || reconcile_.stage == 3) {
        command.kind = SubmissionRpcKind::get_info;
    } else if (reconcile_.stage == 1) {
        command.kind = SubmissionRpcKind::get_block_header_by_hash;
        command.block_hash = command.candidate_hash;
    } else {
        command.kind = SubmissionRpcKind::get_block_header_by_height;
        command.height = reconcile_.candidate_height;
    }
    command.request_id = make_request_id(transport_lifetime_id_,
                                         command.generation, command.kind);
    PendingCommand pending;
    pending.kind = command.kind;
    pending.generation = command.generation;
    pending.candidate_key = reconcile_.candidate_key;
    pending.stage = command.stage;
    pending.started_ms = now_ms;
    pending.deadline_ms = reconcile_.deadline_ms;
    pending.candidate_hash = command.candidate_hash;
    std::string error;
    if (!command_sink_(command, error)) {
        ++cumulative_.reconciliation_errors;
        if (reconcile_.archived) {
            if (auto* archived = find_archived(reconcile_.candidate_key)) {
                reset_replacement_pending(nullptr, archived);
                archived->snapshot.last_observation =
                    ReconciliationObservation::inconclusive_contradictory;
                archived->snapshot.inconclusive_cause =
                    InconclusiveCause::internal_failure;
                archived->next_reconcile_ms =
                    add_ms(now_ms, limits_.archived_reconcile_interval_ms);
            }
        } else if (auto* record = find_by_key(reconcile_.candidate_key)) {
            reset_replacement_pending(record, nullptr);
            record->last_observation = ReconciliationObservation::inconclusive_contradictory;
            record->inconclusive_cause = InconclusiveCause::internal_failure;
            record->next_reconcile_ms = add_ms(now_ms, limits_.reconciliation_interval_ms);
        }
        reconcile_ = ReconcilePlan{};
        note_log("reconciliation_enqueue_failed",
                 "\"error\":" + json_quote(error));
        return false;
    }
    pending_ = pending;
    last_scheduled_kind_ = 2;
    ++cumulative_.reconciliation_queries;
    return true;
}

void BlockSubmissionController::note_reconcile_timeout(std::uint64_t now_ms) {
    if (reconcile_.archived) {
        if (auto* archived = find_archived(reconcile_.candidate_key)) {
            reset_replacement_pending(nullptr, archived);
            archived->snapshot.last_observation =
                ReconciliationObservation::inconclusive_timeout;
            archived->next_reconcile_ms =
                add_ms(now_ms, limits_.archived_reconcile_interval_ms);
        }
        return;
    }
    if (auto* record = find_by_key(reconcile_.candidate_key)) {
        reset_replacement_pending(record, nullptr);
        record->last_observation = ReconciliationObservation::inconclusive_timeout;
        record->next_reconcile_ms = add_ms(now_ms, limits_.reconciliation_interval_ms);
    }
}

void BlockSubmissionController::expire_pending(std::uint64_t now_ms) {
    if (!pending_) return;
    const PendingCommand pending = *pending_;
    pending_.reset();
    if (pending.kind == SubmissionRpcKind::submit_block) {
        SubmissionRpcResult result;
        result.session_id = transport_lifetime_id_;
        result.controller_lifetime = controller_lifetime_;
        result.generation = pending.generation;
        result.candidate_key = pending.candidate_key;
        result.stage = pending.stage;
        result.kind = pending.kind;
        result.candidate_hash = pending.candidate_hash;
        bool started = false;
        if (pending.attempt) {
            if (authorization_gate_->cancel_if_not_started(pending.attempt)) {
                result.detail = "owner_deadline_before_transmission";
                result.submission_outcome =
                    SubmissionTransportOutcome::not_submitted;
            } else if (authorization_gate_->is_transmission_started(pending.attempt)) {
                started = true;
                result.detail = "owner_deadline_after_transmission";
                result.submission_outcome = SubmissionTransportOutcome::unknown;
                result.transmission_started = true;
            } else {
                result.detail = "owner_deadline_attempt_finalized";
                result.submission_outcome =
                    SubmissionTransportOutcome::not_submitted;
            }
            authorization_gate_->mark_finished(pending.attempt);
        }
        (void)started;
        handle_submission_result(result, now_ms, pending.candidate_key,
                                 pending.attempt, false);
    } else {
        ++cumulative_.reconciliation_timeouts;
        ++cumulative_.reconciliation_plan_timeouts;
        ++cumulative_.stale_reconciliation_observations;
        note_reconcile_timeout(now_ms);
        reconcile_ = ReconcilePlan{};
        note_log("reconciliation_timeout",
                 "\"generation\":" + std::to_string(pending.generation));
    }
}

void BlockSubmissionController::tick(std::uint64_t now_ms,
                                     const FreshChainState& chain,
                                     bool allow_submission) {
    if (shutdown_) return;
    if (async_storage_failure_.load(std::memory_order_acquire) &&
        !persistence_failed_) {
        std::string reason;
        {
            std::lock_guard<std::mutex> lock(async_failure_mutex_);
            reason = async_failure_reason_.empty()
                         ? std::string("persistence_critical_failure")
                         : async_failure_reason_;
        }
        on_persistence_failure(reason, now_ms);
    }
    trim_archived_summaries();
    // Durable writes held under backpressure are retried first, in order.
    drain_deferred(now_ms);
    if (saturation_latch_pending_ && !saturation_latch_in_flight_)
        latch_storage_saturation(saturation_latch_reason_, now_ms);
    if (pending_ && now_ms >= pending_->deadline_ms) expire_pending(now_ms);
    const bool authoritative = fresh_chain_is_authoritative(chain, now_ms);
    authorization_gate_->update_lease(chain, now_ms, authoritative);
    const bool authority_lost =
        latest_chain_set_ && latest_authority_ && !authoritative;
    const bool chain_rolled_back =
        latest_chain_set_ && latest_chain_.tip_known && chain.tip_known &&
        (chain.tip_height < latest_chain_.tip_height ||
         (chain.tip_height == latest_chain_.tip_height &&
          chain.top_hash != latest_chain_.top_hash));
    if (authority_lost || chain_rolled_back) reset_all_replacement_pending();
    latest_chain_ = chain;
    latest_authority_ = authoritative;
    latest_chain_set_ = true;
    owner_now_ms_ = now_ms;
    if (pending_ && pending_->kind == SubmissionRpcKind::submit_block &&
        pending_->attempt &&
        !authorization_gate_->is_transmission_started(pending_->attempt)) {
        std::string reason;
        if (!authorization_gate_->validate(pending_->attempt, now_ms, &reason)) {
            const PendingCommand pending = *pending_;
            pending_.reset();
            if (authorization_gate_->cancel_if_not_started(pending.attempt)) {
                SubmissionRpcResult result;
                result.session_id = transport_lifetime_id_;
                result.controller_lifetime = controller_lifetime_;
                result.generation = pending.generation;
                result.candidate_key = pending.candidate_key;
                result.stage = pending.stage;
                result.kind = pending.kind;
                result.candidate_hash = pending.candidate_hash;
                result.detail = "authorization_revoked_before_transmission:" +
                                reason;
                result.submission_outcome =
                    SubmissionTransportOutcome::not_submitted;
                authorization_gate_->mark_finished(pending.attempt);
                handle_submission_result(result, now_ms,
                                         pending.candidate_key,
                                         pending.attempt, false);
            } else {
                pending_ = pending;
            }
        }
    }
    if (!pending_ && reconcile_.active && now_ms >= reconcile_.deadline_ms) {
        ++cumulative_.reconciliation_plan_timeouts;
        ++cumulative_.stale_reconciliation_observations;
        note_reconcile_timeout(now_ms);
        note_log("reconciliation_plan_deadline_expired",
                 "\"candidate_key\":" + std::to_string(reconcile_.candidate_key));
        reconcile_ = ReconcilePlan{};
    }
    for (std::size_t scheduled = 0; scheduled < 2 && !pending_; ++scheduled) {
        const bool reconcile_ready =
            reconciliation_prerequisite_available(now_ms) &&
            reconciliation_due(now_ms);
        const bool submission_ready =
            allow_submission && submission_work_due(now_ms, chain);
        bool did = false;
        if (reconcile_ready && submission_ready) {
            if (last_scheduled_kind_ == 1)
                did = schedule_reconciliation(now_ms);
            else
                did = schedule_submission(chain, now_ms);
            if (!did) {
                if (last_scheduled_kind_ == 1)
                    did = schedule_submission(chain, now_ms);
                else
                    did = schedule_reconciliation(now_ms);
            }
        } else if (submission_ready) {
            did = schedule_submission(chain, now_ms);
        } else if (reconcile_ready) {
            did = schedule_reconciliation(now_ms);
        }
        if (!did) break;
    }
    run_retention(now_ms);
    refresh_saturation();
}

bool BlockSubmissionController::attempt_already_finalized(
    const ManagedCandidate& record, const SubmissionRpcResult& result) const {
    for (const auto& attempt : record.attempts) {
        if (attempt.generation == result.generation &&
            attempt.finished_ms != 0) {
            return true;
        }
    }
    return false;
}

void BlockSubmissionController::handle_submission_result(
    const SubmissionRpcResult& result, std::uint64_t now_ms,
    std::uint64_t candidate_key,
    std::shared_ptr<SubmissionAttemptAuthorization> attempt, bool late) {
    ManagedCandidate* record = find_by_key(candidate_key);
    if (record == nullptr || !record->candidate ||
        result.stage != 0 ||
        result.candidate_hash != record->candidate->canonical_block_hash()) {
        ++cumulative_.out_of_order_results;
        return;
    }
    const auto outcome = result.submission_outcome;
    SubmissionAttemptEvidence ev;
    ev.generation = result.generation;
    // R3: the attempt start is the actual start of this attempt in this
    // controller's clock domain (never the admission time).
    ev.started_ms = record->attempt_started_ms != 0 ? record->attempt_started_ms : now_ms;
    ev.finished_ms = std::max(now_ms, ev.started_ms);
    ev.outcome = outcome;
    ev.request_fully_sent = result.request_fully_sent;
    ev.response_received = result.response_received;
    ev.transmission_started = result.transmission_started;
    ev.request_bytes_sent = result.request_bytes_sent;
    ev.response_bytes = result.response_bytes;
    ev.rpc_error_code = result.rpc_error_code;
    ev.status = result.submit_status;
    ev.detail = result.detail;
    ev.late = late;

    auto update_evidence = [&]() {
        for (auto& existing : record->attempts) {
            if (existing.generation == result.generation) {
                existing = ev;
                return;
            }
        }
        record->attempts.push_back(ev);
    };

    bool persist_outcome = false;
    auto apply_outcome_event = [&](BlockEvent event) -> bool {
        return apply_event(*record, event);
    };
    const auto state = record->lifecycle.state();
    const Hash32 hash = record->candidate->canonical_block_hash();
    if (outcome == SubmissionTransportOutcome::not_submitted) {
        if (state == BlockState::submission_attempted) {
            if (apply_outcome_event(BlockEvent::submission_not_sent)) {
                ++cumulative_.submission_not_sent;
                record->next_reconcile_ms =
                    add_ms(now_ms, limits_.reconciliation_interval_ms);
                update_evidence();
                persist_outcome = true;
                note_log("submission_not_sent",
                         "\"block_hash\":\"" + hex_hash(hash) +
                             "\",\"detail\":" + json_quote(result.detail));
            } else {
                ++cumulative_.out_of_order_results;
            }
        } else if (state == BlockState::submission_not_sent) {
            if (!attempt_already_finalized(*record, result)) {
                update_evidence();
                persist_outcome = true;
            }
        } else {
            ++cumulative_.out_of_order_results;
        }
    } else if (outcome == SubmissionTransportOutcome::accepted) {
        if (state == BlockState::submission_attempted) {
            if (apply_outcome_event(BlockEvent::submission_accepted)) {
                ++cumulative_.daemon_accepted;
                record->next_reconcile_ms = now_ms;
                update_evidence();
                persist_outcome = true;
                note_log("daemon_accepted",
                         "\"block_hash\":\"" + hex_hash(hash) +
                             "\",\"height\":" +
                             std::to_string(record->candidate->height()) +
                             ",\"status\":" + json_quote(result.submit_status));
            } else {
                ++cumulative_.out_of_order_results;
            }
        } else if (state == BlockState::unknown_outcome) {
            if (apply_outcome_event(BlockEvent::submission_accepted)) {
                ++cumulative_.daemon_accepted;
                ++cumulative_.late_acknowledgements;
                record->next_reconcile_ms = now_ms;
                update_evidence();
                persist_outcome = true;
                note_log("late_daemon_accepted",
                         "\"block_hash\":\"" + hex_hash(hash) +
                             "\",\"height\":" +
                             std::to_string(record->candidate->height()));
            } else {
                ++cumulative_.out_of_order_results;
            }
        } else if (state == BlockState::accepted || state == BlockState::confirmed ||
                   state == BlockState::matured || state == BlockState::orphaned) {
            bool existing_match = false;
            for (const auto& existing : record->attempts) {
                if (existing.generation == result.generation &&
                    existing.outcome == SubmissionTransportOutcome::accepted)
                    existing_match = true;
            }
            if (!existing_match) ++cumulative_.out_of_order_results;
        } else {
            ++cumulative_.out_of_order_results;
        }
    } else if (outcome == SubmissionTransportOutcome::rejected) {
        if (state == BlockState::submission_attempted) {
            if (apply_outcome_event(BlockEvent::submission_rejected)) {
                ++cumulative_.daemon_rejected;
                record->next_reconcile_ms =
                    add_ms(now_ms, limits_.reconciliation_interval_ms);
                update_evidence();
                persist_outcome = true;
                note_log("daemon_rejected",
                         "\"block_hash\":\"" + hex_hash(hash) +
                             "\",\"rpc_code\":" +
                             std::to_string(result.rpc_error_code) +
                             ",\"status\":" + json_quote(result.submit_status));
            } else {
                ++cumulative_.out_of_order_results;
            }
        } else if (state == BlockState::unknown_outcome) {
            if (apply_outcome_event(BlockEvent::submission_rejected)) {
                ++cumulative_.daemon_rejected;
                ++cumulative_.late_acknowledgements;
                record->next_reconcile_ms =
                    add_ms(now_ms, limits_.reconciliation_interval_ms);
                update_evidence();
                persist_outcome = true;
                note_log("late_daemon_rejected",
                         "\"block_hash\":\"" + hex_hash(hash) +
                             "\",\"rpc_code\":" +
                             std::to_string(result.rpc_error_code));
            } else {
                ++cumulative_.out_of_order_results;
            }
        } else if (state == BlockState::rejected ||
                   state == BlockState::confirmed ||
                   state == BlockState::orphaned ||
                   state == BlockState::matured) {
            bool existing_match = false;
            for (const auto& existing : record->attempts) {
                if (existing.generation == result.generation &&
                    existing.outcome == SubmissionTransportOutcome::rejected)
                    existing_match = true;
            }
            if (!existing_match) ++cumulative_.out_of_order_results;
        } else {
            ++cumulative_.out_of_order_results;
        }
    } else {
        if (state == BlockState::submission_attempted) {
            if (apply_outcome_event(BlockEvent::submission_outcome_unknown)) {
                ++cumulative_.unknown_outcomes;
                record->next_reconcile_ms = now_ms;
                update_evidence();
                persist_outcome = true;
                note_log("submission_outcome_unknown",
                         "\"block_hash\":\"" + hex_hash(hash) +
                             "\",\"detail\":" + json_quote(result.detail));
            } else {
                ++cumulative_.out_of_order_results;
            }
        } else if (state == BlockState::unknown_outcome) {
            if (!attempt_already_finalized(*record, result)) {
                update_evidence();
                persist_outcome = true;
            }
        } else {
            ++cumulative_.out_of_order_results;
        }
    }
    // Attempt evidence and the resulting lifecycle state commit in one
    // persistence transaction so interruption cannot leave contradictory
    // state. The write is critical and never dropped (deferred on
    // backpressure). Only candidates with a committed durable intention have
    // durable attempts.
    if (persist_outcome && persistence_configured() && record->has_intention) {
        PersistenceCommand cmd;
        cmd.type = PersistenceCommandType::record_submission_outcome;
        cmd.candidate_admission_sequence = record->key;
        cmd.new_state = record->lifecycle.state();
        cmd.confirmations = record->confirmations;
        cmd.chain_height = record->chain_height;
        cmd.canonical = record->canonical;
        cmd.matured = record->matured;
        PersistedSubmissionAttempt pa;
        pa.candidate_admission_sequence = record->key;
        pa.attempt_generation = ev.generation;
        pa.started_ms = ev.started_ms;
        pa.finished_ms = ev.finished_ms;
        pa.outcome = ev.outcome;
        pa.request_fully_sent = ev.request_fully_sent;
        pa.response_received = ev.response_received;
        pa.transmission_started = ev.transmission_started;
        pa.request_bytes_sent = ev.request_bytes_sent;
        pa.response_bytes = ev.response_bytes;
        pa.rpc_error_code = ev.rpc_error_code;
        pa.status = ev.status;
        pa.detail = ev.detail;
        pa.late = ev.late;
        pa.controller_lifetime = controller_lifetime_;
        pa.transport_lifetime = transport_lifetime_id_;
        cmd.attempt_evidence = std::move(pa);
        const std::uint64_t key = record->key;
        cmd.result_completion = [this, key](const PersistenceWriteResult& r) {
            if (r.committed()) return;
            handle_write_failure(r, "record_submission_outcome seq=" + std::to_string(key),
                                 current_owner_now_ms());
        };
        persist(std::move(cmd), now_ms);
    }
    if (attempt) authorization_gate_->mark_finished(attempt);
    refresh_saturation();
}

void BlockSubmissionController::note_chain_stale(
    const SubmissionRpcResult& result, std::uint64_t now_ms) {
    (void)now_ms;
    note_log("reconciliation_stale_or_contradictory",
             "\"candidate_key\":" + std::to_string(result.candidate_key) +
                 ",\"stage\":" + std::to_string(result.stage) +
                 ",\"detail\":" + json_quote(result.detail));
}

bool BlockSubmissionController::reconciliation_prerequisite_available(
    std::uint64_t now_ms) const noexcept {
    return now_ms >= reconciliation_prerequisite_retry_after_ms_;
}

void BlockSubmissionController::note_reconciliation_diagnostic(
    const Hash32& candidate_hash, const char* reason,
    bool shared_prerequisite) {
    std::string key = shared_prerequisite
                          ? std::string("shared:daemon_authority")
                          : std::string(reason) + ":" + hex_hash(candidate_hash);
    if (!reconciliation_diagnostic_keys_.insert(std::move(key)).second)
        return;
    note_log("reconciliation_inconclusive",
             "\"block_hash\":\"" + hex_hash(candidate_hash) +
                 "\",\"reason\":" + json_quote(reason));
}

void BlockSubmissionController::clear_reconciliation_diagnostics() {
    reconciliation_diagnostic_keys_.clear();
}

void BlockSubmissionController::on_result(const SubmissionRpcResult& result,
                                          std::uint64_t now_ms) {
    if (result.controller_lifetime != controller_lifetime_ ||
        result.session_id != transport_lifetime_id_) {
        ++cumulative_.out_of_order_results;
        return;
    }
    if (pending_ && result.session_id == transport_lifetime_id_ &&
        result.controller_lifetime == controller_lifetime_ &&
        result.generation == pending_->generation &&
        result.kind == pending_->kind &&
        result.candidate_key == pending_->candidate_key &&
        result.stage == pending_->stage &&
        result.candidate_hash == pending_->candidate_hash) {
        const PendingCommand finished = *pending_;
        if (finished.kind == SubmissionRpcKind::submit_block) {
            if (now_ms >= finished.deadline_ms) {
                expire_pending(now_ms);
                MP_CRASH_BOUNDARY("after_ack_before_outcome");
                handle_submission_result(result, now_ms,
                                         finished.candidate_key,
                                         finished.attempt, true);
            } else {
                pending_.reset();
                MP_CRASH_BOUNDARY("after_ack_before_outcome");
                handle_submission_result(result, now_ms,
                                         finished.candidate_key,
                                         finished.attempt, false);
            }
        } else {
            if (now_ms >= finished.deadline_ms) {
                ++cumulative_.stale_reconciliation_observations;
                expire_pending(now_ms);
                note_chain_stale(result, now_ms);
                return;
            }
            pending_.reset();
            handle_reconciliation_result(result, now_ms);
        }
        return;
    }
    if (result.kind == SubmissionRpcKind::submit_block) {
        if (result.stage != 0) {
            ++cumulative_.out_of_order_results;
            return;
        }
        const auto attempt = attempt_generation_index_.find(result.generation);
        if (attempt != attempt_generation_index_.end()) {
            ManagedCandidate* record = find_by_key(attempt->second);
            if (record != nullptr && record->candidate &&
                result.candidate_key == record->key &&
                result.candidate_hash ==
                    record->candidate->canonical_block_hash()) {
                bool has_attempt = false;
                for (const auto& ev : record->attempts) {
                    if (ev.generation == result.generation) has_attempt = true;
                }
                if (!has_attempt && record->last_attempt_generation != result.generation) {
                    ++cumulative_.out_of_order_results;
                    return;
                }
                if (result.submission_outcome ==
                        SubmissionTransportOutcome::accepted ||
                    result.submission_outcome ==
                        SubmissionTransportOutcome::rejected) {
                    if (record->lifecycle.state() == BlockState::unknown_outcome) {
                        handle_submission_result(result, now_ms, attempt->second,
                                                 nullptr, true);
                        return;
                    }
                }
                if (attempt_already_finalized(*record, result)) return;
            }
        }
    }
    ++cumulative_.out_of_order_results;
}

void BlockSubmissionController::handle_reconciliation_result(
    const SubmissionRpcResult& result, std::uint64_t now_ms) {
    MP_CRASH_BOUNDARY("during_reconciliation");
    ManagedCandidate* record = nullptr;
    ArchivedRecord* archived = nullptr;
    if (reconcile_.active) {
        if (reconcile_.archived)
            archived = find_archived(reconcile_.candidate_key);
        else
            record = find_by_key(reconcile_.candidate_key);
    }
    if ((record == nullptr || !record->candidate) && archived == nullptr) {
        ++cumulative_.out_of_order_results;
        reconcile_ = ReconcilePlan{};
        return;
    }
    const Hash32 candidate_hash = reconcile_.candidate_hash;
    const std::uint64_t candidate_height = reconcile_.candidate_height;
    auto set_observation = [&](ReconciliationObservation observation,
                               InconclusiveCause cause =
                                   InconclusiveCause::unclassified) {
        if (record != nullptr) {
            record->last_observation = observation;
            record->inconclusive_cause = cause;
            record->next_reconcile_ms = add_ms(now_ms, limits_.reconciliation_interval_ms);
        } else {
            archived->snapshot.last_observation = observation;
            archived->snapshot.inconclusive_cause = cause;
            archived->next_reconcile_ms =
                add_ms(now_ms, limits_.archived_reconcile_interval_ms);
        }
    };
    const auto abort_plan = [&](const char* reason,
                                ReconciliationObservation observation,
                                bool count_contradiction,
                                InconclusiveCause cause =
                                    InconclusiveCause::transient,
                                bool shared_prerequisite = false) {
        if (count_contradiction)
            ++cumulative_.reconciliation_contradictions;
        if (shared_prerequisite) {
            const std::uint64_t base_interval =
                std::min(limits_.reconciliation_interval_ms,
                         limits_.archived_reconcile_interval_ms);
            reconciliation_prerequisite_retry_after_ms_ =
                add_ms(now_ms, base_interval);
        }
        reset_replacement_pending(record, archived);
        set_observation(observation, cause);
        reconcile_ = ReconcilePlan{};
        note_reconciliation_diagnostic(candidate_hash, reason,
                                       shared_prerequisite);
    };

    if (reconcile_.stage == 0) {
        if (result.error != RpcError::none || !result.info) {
            reset_all_replacement_pending();
            if (is_timeout_error(result.error)) {
                ++cumulative_.reconciliation_timeouts;
                abort_plan("status_query_timeout",
                           ReconciliationObservation::inconclusive_timeout, false,
                           InconclusiveCause::transient, true);
            } else {
                ++cumulative_.reconciliation_errors;
                abort_plan("status_query_failed",
                           ReconciliationObservation::inconclusive_contradictory,
                           false, InconclusiveCause::transient, true);
            }
            return;
        }
        const auto& info = *result.info;
        bool status_usable = false;
        if (live_isolated_submission_) {
            // Isolated testnet/fakechain single-node daemons may report
            // offline=true and target_height=0 only with the explicit opt-in;
            // mainnet always requires synchronized status with a live peer.
            status_usable =
                network_identity_consistent(info, expected_nettype_) &&
                daemon_status_synchronized(
                    info, isolated_single_node_ &&
                              expected_nettype_ != "mainnet");
        } else {
            status_usable = daemon_status_synchronized(info, false);
        }
        if (!status_usable) {
            reset_all_replacement_pending();
            ++cumulative_.reconciliation_errors;
            abort_plan("status_untrusted_or_unsynchronized",
                       ReconciliationObservation::inconclusive_contradictory,
                       false, InconclusiveCause::transient, true);
            return;
        }
        if (latest_chain_set_ && latest_chain_.tip_known &&
            (info.height < latest_chain_.tip_height ||
             (info.height == latest_chain_.tip_height &&
              info.top_block_hash != latest_chain_.top_hash)))
            reset_all_replacement_pending();
        reconcile_.chain_height = info.height;
        reconcile_.top_hash = info.top_block_hash;
        reconcile_.next_difficulty = info.difficulty;
        reconcile_.nettype = info.nettype;
        reconcile_.stage = 1;
        return;
    }

    if (reconcile_.stage == 1) {
        if (result.error != RpcError::none || !result.header) {
            if (result.error == RpcError::rpc_error &&
                result.rpc_error_code == -5) {
                ++cumulative_.reconciliation_absences;
                reconcile_.observation_absent = true;
                reconcile_.observation_ready = true;
                const BlockState state =
                    record != nullptr ? record->lifecycle.state()
                                      : archived->snapshot.state;
                if (state == BlockState::confirmed ||
                    state == BlockState::matured) {
                    // MP-011A-R4D: absence alone never orphans. Probe the
                    // canonical header at the candidate height in this same
                    // fenced plan.
                    reconcile_.replacement_probe = true;
                    reconcile_.stage = 2;
                } else {
                    reconcile_.stage = 3;
                }
                return;
            }
            if (is_timeout_error(result.error)) {
                ++cumulative_.reconciliation_timeouts;
                abort_plan("header_query_timeout",
                           ReconciliationObservation::inconclusive_timeout, false);
            } else {
                ++cumulative_.reconciliation_errors;
                abort_plan("header_query_failed",
                           ReconciliationObservation::inconclusive_contradictory,
                           false);
            }
            return;
        }
        const auto& header = *result.header;
        if (header.untrusted || header.hash != candidate_hash ||
            header.height != candidate_height) {
            ++cumulative_.reconciliation_contradictions;
            abort_plan("header_identity_mismatch",
                       ReconciliationObservation::inconclusive_contradictory,
                       false, InconclusiveCause::contradictory_evidence);
            return;
        }
        if (header.orphan_status) {
            reconcile_.header_found = true;
            reconcile_.header_orphan = true;
            reconcile_.header_height = header.height;
            reconcile_.header_depth = header.depth;
            reconcile_.header_hash = header.hash;
            reconcile_.observation_orphan = true;
            reconcile_.observation_ready = true;
            reconcile_.stage = 3;
            return;
        }
        if (reconcile_.chain_height <= candidate_height) {
            ++cumulative_.reconciliation_contradictions;
            abort_plan("canonical_header_above_chain_height",
                       ReconciliationObservation::inconclusive_contradictory,
                       false, InconclusiveCause::contradictory_evidence);
            return;
        }
        if (header.depth > std::numeric_limits<std::uint64_t>::max() -
                                header.height - 1 ||
            header.depth + header.height + 1 != reconcile_.chain_height) {
            ++cumulative_.stale_reconciliation_observations;
            abort_plan("chain_changed_during_reconciliation",
                       ReconciliationObservation::stale_chain_changed, false);
            return;
        }
        reconcile_.header_found = true;
        reconcile_.header_orphan = false;
        reconcile_.header_depth = header.depth;
        reconcile_.header_height = header.height;
        reconcile_.header_hash = header.hash;
        reconcile_.stage = 2;
        return;
    }

    if (reconcile_.stage == 2) {
        if (result.error != RpcError::none || !result.header) {
            if (reconcile_.replacement_probe &&
                result.error == RpcError::rpc_error &&
                result.rpc_error_code == -2) {
                // Chain rollback or lagging daemon: the candidate height is
                // at/above the daemon tip. Never orphan; reset hysteresis for
                // every pending record because the chain view regressed.
                reset_all_replacement_pending();
                ++cumulative_.stale_reconciliation_observations;
                abort_plan("canonical_replacement_height_above_chain",
                           ReconciliationObservation::stale_chain_changed, false);
            } else if (is_timeout_error(result.error)) {
                ++cumulative_.reconciliation_timeouts;
                abort_plan("header_by_height_timeout",
                           ReconciliationObservation::inconclusive_timeout, false);
            } else {
                ++cumulative_.reconciliation_errors;
                abort_plan("header_by_height_failed",
                           ReconciliationObservation::inconclusive_contradictory,
                           false);
            }
            return;
        }
        const auto& header = *result.header;
        if (reconcile_.replacement_probe) {
            if (header.untrusted || header.orphan_status ||
                header.height != candidate_height ||
                header.hash == candidate_hash || header.hash == Hash32{}) {
                ++cumulative_.reconciliation_contradictions;
                abort_plan("header_by_height_contradicts_canonical_absence",
                           ReconciliationObservation::inconclusive_contradictory,
                           false, InconclusiveCause::contradictory_evidence);
                return;
            }
            if (reconcile_.chain_height <= candidate_height) {
                reset_all_replacement_pending();
                ++cumulative_.stale_reconciliation_observations;
                abort_plan("canonical_replacement_header_above_chain_height",
                           ReconciliationObservation::stale_chain_changed, false);
                return;
            }
        } else if (header.untrusted || header.orphan_status ||
                   header.height != candidate_height ||
                   header.hash != candidate_hash) {
            ++cumulative_.reconciliation_contradictions;
            abort_plan("header_by_height_contradicts_header_by_hash",
                       ReconciliationObservation::inconclusive_contradictory,
                       false, InconclusiveCause::contradictory_evidence);
            return;
        }
        if (header.depth > std::numeric_limits<std::uint64_t>::max() -
                                header.height - 1 ||
            header.depth + header.height + 1 != reconcile_.chain_height) {
            ++cumulative_.stale_reconciliation_observations;
            abort_plan("chain_changed_during_reconciliation",
                       ReconciliationObservation::stale_chain_changed, false);
            return;
        }
        reconcile_.header_depth = header.depth;
        reconcile_.header_height = header.height;
        reconcile_.header_hash = header.hash;
        if (reconcile_.replacement_probe) {
            reconcile_.replacement_hash = header.hash;
            reconcile_.observation_replacement = true;
        } else {
            reconcile_.height_hash_matches = true;
            reconcile_.observation_canonical = true;
        }
        reconcile_.observation_ready = true;
        reconcile_.stage = 3;
        return;
    }

    // Stage 3: final fresh status consistency check before any transition.
    if (result.error != RpcError::none || !result.info) {
        reset_all_replacement_pending();
        if (is_timeout_error(result.error)) {
            ++cumulative_.reconciliation_timeouts;
            abort_plan("final_status_timeout",
                       ReconciliationObservation::inconclusive_timeout, false,
                       InconclusiveCause::transient, true);
        } else {
            ++cumulative_.reconciliation_errors;
            abort_plan("final_status_failed",
                       ReconciliationObservation::inconclusive_contradictory,
                       false, InconclusiveCause::transient, true);
        }
        return;
    }
    const auto& info = *result.info;
    bool final_status_usable = false;
    if (live_isolated_submission_) {
        final_status_usable =
            network_identity_consistent(info, expected_nettype_) &&
            daemon_status_synchronized(
                info, isolated_single_node_ && expected_nettype_ != "mainnet");
    } else {
        final_status_usable = daemon_status_synchronized(info, false);
    }
    if (!final_status_usable) {
        reset_all_replacement_pending();
        ++cumulative_.reconciliation_errors;
        abort_plan("final_status_untrusted",
                   ReconciliationObservation::inconclusive_contradictory,
                   false, InconclusiveCause::transient, true);
        return;
    }
    if (info.height < reconcile_.chain_height ||
        (info.height == reconcile_.chain_height &&
         info.top_block_hash != reconcile_.top_hash))
        reset_all_replacement_pending();
    if (info.height != reconcile_.chain_height ||
        info.top_block_hash != reconcile_.top_hash ||
        !(info.difficulty == reconcile_.next_difficulty) ||
        info.nettype != reconcile_.nettype) {
        ++cumulative_.stale_reconciliation_observations;
        abort_plan("chain_changed_during_reconciliation",
                   ReconciliationObservation::stale_chain_changed, false);
        return;
    }
    if (reconcile_.observation_absent) {
        if (reconcile_.replacement_probe) {
            if (!reconcile_.observation_replacement ||
                reconcile_.replacement_hash == Hash32{} ||
                reconcile_.replacement_hash == candidate_hash ||
                reconcile_.header_hash != reconcile_.replacement_hash ||
                reconcile_.header_height != candidate_height) {
                ++cumulative_.reconciliation_contradictions;
                abort_plan("incomplete_canonical_replacement_evidence",
                           ReconciliationObservation::inconclusive_contradictory,
                           false, InconclusiveCause::contradictory_evidence);
                return;
            }
            clear_reconciliation_diagnostics();
            handle_canonical_replacement(
                record, archived, now_ms, reconcile_.chain_height,
                reconcile_.top_hash, candidate_hash, candidate_height,
                reconcile_.replacement_hash, reconcile_.header_depth);
            reconcile_ = ReconcilePlan{};
            return;
        }
        reset_replacement_pending(record, archived);
        clear_reconciliation_diagnostics();
        set_observation(ReconciliationObservation::not_observable);
        reconcile_ = ReconcilePlan{};
        note_log("reconciliation_not_observable",
                 "\"block_hash\":\"" + hex_hash(candidate_hash) + "\"");
        return;
    }
    if (reconcile_.observation_orphan) {
        if (reconcile_.header_hash != candidate_hash ||
            reconcile_.header_height != candidate_height) {
            ++cumulative_.reconciliation_contradictions;
            abort_plan("alternative_header_identity_mismatch",
                       ReconciliationObservation::inconclusive_contradictory,
                       false, InconclusiveCause::contradictory_evidence);
            return;
        }
        reset_replacement_pending(record, archived);
        if (record != nullptr) {
            apply_chain_observation(
                *record, now_ms, reconcile_.chain_height, reconcile_.top_hash,
                false, true, reconcile_.header_height, reconcile_.header_hash,
                reconcile_.header_depth, false,
                ReconciliationObservation::alternative_chain);
        } else {
            apply_archived_observation(*archived, now_ms, reconcile_.chain_height,
                                       reconcile_.top_hash, false, true,
                                       reconcile_.header_depth,
                                       ReconciliationObservation::alternative_chain);
        }
        clear_reconciliation_diagnostics();
        set_observation(ReconciliationObservation::alternative_chain);
        reconcile_ = ReconcilePlan{};
        return;
    }
    if (reconcile_.observation_canonical && reconcile_.height_hash_matches) {
        const std::uint64_t chain_height = reconcile_.chain_height;
        const Hash32 top_hash = reconcile_.top_hash;
        reset_replacement_pending(record, archived);
        if (record != nullptr) {
            const bool matured_condition =
                swap_tx_spendtime_unlocked(record->candidate->miner_tx_unlock_time(),
                                           chain_height, 0);
            apply_chain_observation(
                *record, now_ms, chain_height, top_hash, true, false,
                reconcile_.header_height, reconcile_.header_hash,
                reconcile_.header_depth, matured_condition,
                ReconciliationObservation::canonical);
        } else {
            apply_archived_observation(*archived, now_ms, chain_height, top_hash, true,
                                       false, reconcile_.header_depth,
                                       ReconciliationObservation::canonical);
        }
        clear_reconciliation_diagnostics();
        set_observation(ReconciliationObservation::canonical);
        reconcile_ = ReconcilePlan{};
        return;
    }
    ++cumulative_.reconciliation_contradictions;
    abort_plan("incomplete_reconciliation_evidence",
               ReconciliationObservation::inconclusive_contradictory, false, InconclusiveCause::contradictory_evidence);
}

void BlockSubmissionController::reset_replacement_pending(ManagedCandidate* record,
                                                          ArchivedRecord* archived) {
    if (record != nullptr) {
        record->replacement_streak = 0;
        record->replacement_hash = Hash32{};
    }
    if (archived != nullptr) {
        archived->replacement_streak = 0;
        archived->replacement_hash = Hash32{};
    }
}

void BlockSubmissionController::reset_all_replacement_pending() {
    for (auto& record : candidates_) {
        record.replacement_streak = 0;
        record.replacement_hash = Hash32{};
    }
    for (auto& archived : archived_) {
        archived.replacement_streak = 0;
        archived.replacement_hash = Hash32{};
    }
}

void BlockSubmissionController::commit_hot_canonical_replacement(
    ManagedCandidate& record, BlockState before, std::uint64_t now_ms,
    std::uint64_t chain_height, const Hash32& top_hash,
    const Hash32& candidate_hash, std::uint64_t candidate_height,
    const Hash32& replacement_hash, std::uint64_t replacement_depth) {
    if (!record.candidate || record.lifecycle.state() != before) return;
    ChainTransitionEvidence ev;
    ev.observed_ms = now_ms;
    ev.chain_height = chain_height;
    ev.top_hash = top_hash;
    ev.candidate_hash = candidate_hash;
    ev.candidate_height = candidate_height;
    ev.replacement_hash = replacement_hash;
    ev.orphan_status = false;
    ev.canonical = false;
    ev.confirmations = 0;
    ev.depth = replacement_depth;
    ev.unlock_time = record.candidate->miner_tx_unlock_time();
    ev.matured = false;
    ev.state_before = before;
    ev.state_after = BlockState::orphaned;
    ev.event = "block_reorganized_out";
    ev.observation = ReconciliationObservation::canonical_replaced;
    if (!apply_event(record, BlockEvent::block_reorganized_out)) return;
    record.canonical = false;
    record.confirmations = 0;
    record.chain_height = chain_height;
    record.matured = false;
    record.last_observation = ReconciliationObservation::canonical_replaced;
    record.inconclusive_cause = InconclusiveCause::unclassified;
    record.next_reconcile_ms = add_ms(now_ms, limits_.reconciliation_interval_ms);
    record.replacement_streak = 0;
    record.replacement_hash = Hash32{};
    add_evidence(record, ev);
    ++cumulative_.orphaned_blocks;
    note_log("block_reorganized_out",
             "\"block_hash\":\"" + hex_hash(candidate_hash) +
                 "\",\"replacement_hash\":\"" + hex_hash(replacement_hash) +
                 "\",\"chain_height\":" + std::to_string(chain_height) +
                 ",\"confirmations\":0,\"top_hash\":\"" + hex_hash(top_hash) + "\"");
    refresh_saturation();
}

void BlockSubmissionController::handle_canonical_replacement(
    ManagedCandidate* record, ArchivedRecord* archived, std::uint64_t now_ms,
    std::uint64_t chain_height, const Hash32& top_hash,
    const Hash32& candidate_hash, std::uint64_t candidate_height,
    const Hash32& replacement_hash, std::uint64_t replacement_depth) {
    const BlockState current_state =
        record != nullptr ? record->lifecycle.state() : archived->snapshot.state;
    if (current_state != BlockState::confirmed &&
        current_state != BlockState::matured) {
        reset_replacement_pending(record, archived);
        return;
    }
    auto set_observation = [&](ReconciliationObservation observation,
                               InconclusiveCause cause) {
        if (record != nullptr) {
            record->last_observation = observation;
            record->inconclusive_cause = cause;
            record->next_reconcile_ms =
                add_ms(now_ms, limits_.reconciliation_interval_ms);
        } else {
            archived->snapshot.last_observation = observation;
            archived->snapshot.inconclusive_cause = cause;
            archived->next_reconcile_ms =
                add_ms(now_ms, limits_.archived_reconcile_interval_ms);
        }
    };
    std::uint32_t& streak =
        record != nullptr ? record->replacement_streak : archived->replacement_streak;
    Hash32& stored =
        record != nullptr ? record->replacement_hash : archived->replacement_hash;
    if (streak == 0) {
        streak = 1;
        stored = replacement_hash;
        set_observation(ReconciliationObservation::canonical_replaced,
                        InconclusiveCause::unclassified);
        note_log("reconciliation_canonical_replacement_pending",
                 "\"block_hash\":\"" + hex_hash(candidate_hash) +
                     "\",\"replacement_hash\":\"" + hex_hash(replacement_hash) +
                     "\",\"chain_height\":" + std::to_string(chain_height) +
                     ",\"depth\":" + std::to_string(replacement_depth) +
                     ",\"streak\":1");
        return;
    }
    if (!(stored == replacement_hash)) {
        const Hash32 previous = stored;
        reset_replacement_pending(record, archived);
        ++cumulative_.reconciliation_contradictions;
        set_observation(ReconciliationObservation::inconclusive_contradictory,
                        InconclusiveCause::contradictory_evidence);
        note_reconciliation_diagnostic(candidate_hash,
                                       "canonical_replacement_hash_changed", false);
        note_log("reconciliation_canonical_replacement_changed",
                 "\"block_hash\":\"" + hex_hash(candidate_hash) +
                     "\",\"previous_replacement_hash\":\"" + hex_hash(previous) +
                     "\",\"replacement_hash\":\"" + hex_hash(replacement_hash) + "\"");
        return;
    }
    if (streak < 2) streak = 2;
    set_observation(ReconciliationObservation::canonical_replaced,
                    InconclusiveCause::unclassified);
    if (archived != nullptr) {
        apply_archived_observation(
            *archived, now_ms, chain_height, top_hash, false, false,
            replacement_depth, ReconciliationObservation::canonical_replaced,
            replacement_hash);
        return;
    }
    if (record == nullptr || !record->candidate) return;
    const bool durable = persistence_configured() && record->has_intention;
    const BlockState before = record->lifecycle.state();
    if (durable && persistence_.capacity) {
        const PersistenceCapacity c = persistence_.capacity();
        const bool refuse =
            c.evidence_remaining == 0 ||
            (c.evidence_per_candidate_limit != 0 &&
             record->durable_evidence_count + 1 > c.evidence_per_candidate_limit);
        if (refuse) {
            ++cumulative_.evidence_bound_refusals;
            record->evidence_bound_reached = true;
            note_log("chain_evidence_bound_reached",
                     "\"block_hash\":\"" + hex_hash(candidate_hash) +
                         "\",\"event\":\"block_reorganized_out\"");
            return;
        }
    }
    if (!durable) {
        commit_hot_canonical_replacement(
            *record, before, now_ms, chain_height, top_hash, candidate_hash,
            candidate_height, replacement_hash, replacement_depth);
        return;
    }
    PersistenceCommand cmd;
    cmd.type = PersistenceCommandType::record_chain_evidence;
    cmd.candidate_admission_sequence = record->key;
    cmd.new_state = BlockState::orphaned;
    cmd.confirmations = 0;
    cmd.chain_height = chain_height;
    cmd.canonical = false;
    cmd.matured = false;
    PersistedChainEvidence pe;
    pe.candidate_admission_sequence = record->key;
    pe.observed_ms = now_ms;
    pe.chain_height = chain_height;
    pe.top_hash = top_hash;
    pe.candidate_hash = candidate_hash;
    pe.candidate_height = candidate_height;
    pe.replacement_hash = replacement_hash;
    pe.orphan_status = false;
    pe.canonical = false;
    pe.confirmations = 0;
    pe.depth = replacement_depth;
    pe.unlock_time = record->candidate->miner_tx_unlock_time();
    pe.matured = false;
    pe.state_before = before;
    pe.state_after = BlockState::orphaned;
    pe.event = "block_reorganized_out";
    pe.observation = ReconciliationObservation::canonical_replaced;
    cmd.chain_evidence = std::move(pe);
    const std::uint64_t key = record->key;
    cmd.result_completion =
        [this, key, before, now_ms, chain_height, top_hash, candidate_hash,
         candidate_height, replacement_hash,
         replacement_depth](const PersistenceWriteResult& r) {
            ManagedCandidate* rec = find_by_key(key);
            if (!r.committed()) {
                if (rec != nullptr) {
                    if (rec->durable_evidence_count != 0)
                        --rec->durable_evidence_count;
                    rec->replacement_transition_in_flight = false;
                }
                handle_write_failure(
                    r, "record_chain_evidence canonical_replacement seq=" +
                           std::to_string(key),
                    current_owner_now_ms());
                return;
            }
            if (rec == nullptr) return;
            rec->replacement_transition_in_flight = false;
            commit_hot_canonical_replacement(
                *rec, before, now_ms, chain_height, top_hash, candidate_hash,
                candidate_height, replacement_hash, replacement_depth);
        };
    record->replacement_transition_in_flight = true;
    ++record->durable_evidence_count;
    if (!persist(std::move(cmd), now_ms)) {
        record->replacement_transition_in_flight = false;
        if (record->durable_evidence_count != 0)
            --record->durable_evidence_count;
    }
}

void BlockSubmissionController::apply_chain_observation(
    ManagedCandidate& record, std::uint64_t now_ms, std::uint64_t chain_height,
    const Hash32& top_hash, bool canonical, bool orphan_status,
    std::uint64_t header_height, const Hash32& header_hash, std::uint64_t depth,
    bool matured_condition, ReconciliationObservation observation) {
    if (!record.candidate) return;
    if (observation != ReconciliationObservation::canonical_replaced) {
        record.replacement_streak = 0;
        record.replacement_hash = Hash32{};
    }
    const BlockState state_before = record.lifecycle.state();
    record.chain_height = chain_height;
    record.canonical = canonical;
    record.last_observation = observation;
    record.confirmations = canonical && chain_height > record.candidate->height()
                               ? chain_height - record.candidate->height()
                               : 0;
    ChainTransitionEvidence base;
    base.observed_ms = now_ms;
    base.chain_height = chain_height;
    base.top_hash = top_hash;
    base.candidate_hash = record.candidate->canonical_block_hash();
    base.candidate_height = record.candidate->height();
    base.orphan_status = orphan_status;
    base.canonical = canonical;
    base.confirmations = record.confirmations;
    base.depth = depth;
    base.unlock_time = record.candidate->miner_tx_unlock_time();
    base.matured = matured_condition;
    (void)header_height;
    (void)header_hash;

    const std::uint64_t saved_confirmations = record.confirmations;
    const std::uint64_t saved_chain_height = record.chain_height;
    const bool saved_canonical = record.canonical;
    bool any_applied = false;
    auto record_transition = [&](BlockEvent event, const char* name) {
        const BlockState before = record.lifecycle.state();
        const bool durable = persistence_configured() && record.has_intention;
        if (durable) {
            // R3-C: never apply a transition whose evidence the durable store
            // would refuse; memory and disk must not diverge.
            bool refuse = false;
            if (persistence_.capacity) {
                const PersistenceCapacity c = persistence_.capacity();
                refuse = c.evidence_remaining == 0 ||
                         (c.evidence_per_candidate_limit != 0 &&
                          record.durable_evidence_count + 1 > c.evidence_per_candidate_limit);
            }
            if (refuse) {
                ++cumulative_.evidence_bound_refusals;
                record.evidence_bound_reached = true;
                if (!any_applied) {
                    record.confirmations = saved_confirmations;
                    record.chain_height = saved_chain_height;
                    record.canonical = saved_canonical;
                }
                note_log("chain_evidence_bound_reached",
                         "\"block_hash\":\"" +
                             hex_hash(record.candidate->canonical_block_hash()) +
                             "\",\"event\":" + json_quote(name));
                return false;
            }
        }
        const bool applied = apply_event(record, event);
        if (!applied) return false;
        any_applied = true;
        record.matured = record.lifecycle.state() == BlockState::matured;
        ChainTransitionEvidence ev = base;
        ev.state_before = before;
        ev.state_after = record.lifecycle.state();
        ev.event = name;
        ev.observation = observation;
        add_evidence(record, ev);
        // Lifecycle state and its chain evidence commit atomically.
        if (durable) {
            PersistenceCommand cmd;
            cmd.type = PersistenceCommandType::record_chain_evidence;
            cmd.candidate_admission_sequence = record.key;
            cmd.new_state = record.lifecycle.state();
            cmd.confirmations = record.confirmations;
            cmd.chain_height = record.chain_height;
            cmd.canonical = record.canonical;
            cmd.matured = record.matured;
            PersistedChainEvidence pe;
            pe.candidate_admission_sequence = record.key;
            pe.observed_ms = ev.observed_ms;
            pe.chain_height = ev.chain_height;
            pe.top_hash = ev.top_hash;
            pe.candidate_hash = ev.candidate_hash;
            pe.candidate_height = ev.candidate_height;
            pe.replacement_hash = ev.replacement_hash;
            pe.orphan_status = ev.orphan_status;
            pe.canonical = ev.canonical;
            pe.confirmations = ev.confirmations;
            pe.depth = ev.depth;
            pe.unlock_time = ev.unlock_time;
            pe.matured = ev.matured;
            pe.state_before = ev.state_before;
            pe.state_after = ev.state_after;
            pe.event = ev.event;
            pe.observation = ev.observation;
            cmd.chain_evidence = std::move(pe);
            ++record.durable_evidence_count;
            const std::uint64_t key = record.key;
            cmd.result_completion = [this, key](const PersistenceWriteResult& r) {
                if (r.committed()) return;
                if (ManagedCandidate* rec = find_by_key(key);
                    rec != nullptr && rec->durable_evidence_count != 0)
                    --rec->durable_evidence_count;
                handle_write_failure(r, "record_chain_evidence seq=" + std::to_string(key),
                                     current_owner_now_ms());
            };
            persist(std::move(cmd), now_ms);
        }
        note_log(name,
                 "\"block_hash\":\"" +
                     hex_hash(record.candidate->canonical_block_hash()) +
                     "\",\"chain_height\":" + std::to_string(chain_height) +
                     ",\"confirmations\":" + std::to_string(ev.confirmations) +
                     ",\"top_hash\":\"" + hex_hash(top_hash) + "\"");
        return true;
    };

    if (canonical) {
        if (state_before == BlockState::accepted ||
            state_before == BlockState::unknown_outcome) {
            if (record_transition(BlockEvent::block_confirmed, "block_confirmed"))
                ++cumulative_.confirmed_blocks;
            if (matured_condition &&
                record_transition(BlockEvent::block_matured, "block_matured"))
                ++cumulative_.matured_blocks;
        } else if (state_before == BlockState::orphaned ||
                   state_before == BlockState::rejected ||
                   state_before == BlockState::submission_not_sent) {
            if (record_transition(BlockEvent::block_canonical_restored,
                                  "block_canonical_restored")) {
                if (state_before == BlockState::orphaned)
                    ++cumulative_.restored_blocks;
                ++cumulative_.confirmed_blocks;
            }
            if (matured_condition &&
                record_transition(BlockEvent::block_matured, "block_matured"))
                ++cumulative_.matured_blocks;
        } else if (state_before == BlockState::confirmed) {
            if (matured_condition &&
                record_transition(BlockEvent::block_matured, "block_matured"))
                ++cumulative_.matured_blocks;
        } else if (state_before == BlockState::matured) {
            if (!matured_condition &&
                record_transition(BlockEvent::block_maturity_revoked,
                                  "block_maturity_revoked"))
                ++cumulative_.maturity_revocations;
        }
    } else {
        if (state_before == BlockState::accepted ||
            state_before == BlockState::unknown_outcome ||
            state_before == BlockState::confirmed ||
            state_before == BlockState::matured) {
            if (record_transition(BlockEvent::block_reorganized_out,
                                  "block_reorganized_out"))
                ++cumulative_.orphaned_blocks;
        }
    }
    record.matured = record.lifecycle.state() == BlockState::matured;
}

void BlockSubmissionController::begin_shutdown(std::uint64_t now_ms) {
    if (shutdown_) return;
    shutdown_ = true;
    authorization_gate_->shutdown();
    if (pending_) {
        const PendingCommand pending = *pending_;
        pending_.reset();
        if (pending.kind == SubmissionRpcKind::submit_block) {
            SubmissionRpcResult result;
            result.session_id = transport_lifetime_id_;
            result.controller_lifetime = controller_lifetime_;
            result.generation = pending.generation;
            result.candidate_key = pending.candidate_key;
            result.stage = pending.stage;
            result.kind = pending.kind;
            result.candidate_hash = pending.candidate_hash;
            if (pending.attempt &&
                authorization_gate_->cancel_if_not_started(pending.attempt)) {
                result.detail = "shutdown_before_transmission";
                result.submission_outcome =
                    SubmissionTransportOutcome::not_submitted;
            } else if (pending.attempt &&
                       authorization_gate_->is_transmission_started(
                           pending.attempt)) {
                ++cumulative_.shutdown_inflight_unknown;
                result.detail = "shutdown_during_submission";
                result.submission_outcome = SubmissionTransportOutcome::unknown;
                result.transmission_started = true;
            } else {
                result.detail = "shutdown_before_transmission";
                result.submission_outcome =
                    SubmissionTransportOutcome::not_submitted;
            }
            if (pending.attempt) authorization_gate_->mark_finished(pending.attempt);
            handle_submission_result(result, now_ms, pending.candidate_key,
                                     pending.attempt, false);
        } else {
            ++cumulative_.reconciliation_plan_timeouts;
            ++cumulative_.stale_reconciliation_observations;
        }
    }
    reconcile_ = ReconcilePlan{};
}

void BlockSubmissionController::on_persistence_failure_threadsafe(
    const std::string& reason) noexcept {
    async_storage_failure_.store(true, std::memory_order_release);
    {
        std::lock_guard<std::mutex> lock(async_failure_mutex_);
        if (async_failure_reason_.empty()) async_failure_reason_ = reason;
    }
    if (authorization_gate_) authorization_gate_->revoke();
}

void BlockSubmissionController::on_persistence_failure(const std::string& reason,
                                                       std::uint64_t now_ms) {
    if (persistence_failed_) return;
    persistence_failed_ = true;
    persistence_failure_reason_ = reason;
    async_storage_failure_.store(true, std::memory_order_release);
    {
        std::lock_guard<std::mutex> lock(async_failure_mutex_);
        if (async_failure_reason_.empty()) async_failure_reason_ = reason;
    }
    // Revoke all queued submit-block permits (fail closed).
    authorization_gate_->revoke();
    // Cancel an owner-side pending submission that has not yet begun
    // transmission. If transmission already started, the outcome is
    // conservatively unknown.
    if (pending_ && pending_->kind == SubmissionRpcKind::submit_block &&
        pending_->attempt) {
        const PendingCommand pending = *pending_;
        if (!authorization_gate_->is_transmission_started(pending.attempt)) {
            pending_.reset();
            SubmissionRpcResult result;
            result.session_id = transport_lifetime_id_;
            result.controller_lifetime = controller_lifetime_;
            result.generation = pending.generation;
            result.candidate_key = pending.candidate_key;
            result.stage = pending.stage;
            result.kind = pending.kind;
            result.candidate_hash = pending.candidate_hash;
            if (authorization_gate_->cancel_if_not_started(pending.attempt)) {
                result.submission_outcome = SubmissionTransportOutcome::not_submitted;
                result.detail = "persistence_critical_failure:" + reason;
            } else if (authorization_gate_->is_transmission_started(pending.attempt)) {
                result.submission_outcome = SubmissionTransportOutcome::unknown;
                result.detail = "persistence_critical_failure_after_transmission:" + reason;
                result.transmission_started = true;
            } else {
                result.submission_outcome = SubmissionTransportOutcome::not_submitted;
                result.detail = "persistence_critical_failure:" + reason;
            }
            authorization_gate_->mark_finished(pending.attempt);
            handle_submission_result(result, now_ms, pending.candidate_key,
                                     pending.attempt, false);
        }
    }
    refresh_saturation();
    note_log("persistence_critical_failure",
             "\"reason\":" + json_quote(reason) +
             ",\"persistence_failed\":true,\"mining_paused\":true");
}

BlockLifecycleMetrics BlockSubmissionController::metrics() const {
    BlockLifecycleMetrics out;
    out.mock = !live_isolated_submission_;
    out.mainnet = live_isolated_submission_ && expected_nettype_ == "mainnet";
    out.cumulative = cumulative_;
    auto& s = out.current;
    std::uint64_t serialized_bytes = 0;
    for (const auto& record : candidates_) {
        const auto state = record.lifecycle.state();
        switch (state) {
        case BlockState::discovered: ++s.discovered; break;
        case BlockState::locally_verified: ++s.verified; break;
        case BlockState::constructed: ++s.constructed; break;
        case BlockState::pending_durable_admission: ++s.awaiting_eligibility; break;
        case BlockState::awaiting_eligibility: ++s.awaiting_eligibility; break;
        case BlockState::admitted: ++s.admitted; break;
        case BlockState::submission_pending: ++s.submission_pending; break;
        case BlockState::submission_attempted: ++s.submission_attempted; break;
        case BlockState::submission_not_sent: ++s.submission_not_sent; break;
        case BlockState::accepted: ++s.daemon_accepted; break;
        case BlockState::rejected: ++s.daemon_rejected; break;
        case BlockState::unknown_outcome: ++s.unknown_outcome; break;
        case BlockState::confirmed: ++s.confirmed; break;
        case BlockState::matured: ++s.matured; break;
        case BlockState::orphaned: ++s.orphaned; break;
        }
        if (record.candidate)
            serialized_bytes += record.candidate->serialized_block().size();
        if (record.eligibility_failed) {
            ++s.current_eligibility_failures;
            if (!is_deferred_eligibility_reason(record.last_eligibility_failure))
                ++s.genuine_eligibility_failures;
        }
        if (state == BlockState::submission_pending ||
            state == BlockState::submission_attempted)
            ++s.pending_submissions;
        if (state == BlockState::unknown_outcome)
            ++s.unknown_outcomes;
        if (state == BlockState::accepted ||
            state == BlockState::unknown_outcome ||
            state == BlockState::confirmed ||
            state == BlockState::matured ||
            state == BlockState::orphaned ||
            state == BlockState::rejected ||
            state == BlockState::submission_not_sent)
            ++s.pending_reconciliation;
        const auto observation = record.last_observation;
        const bool reconcilable =
            state == BlockState::accepted ||
            state == BlockState::unknown_outcome ||
            state == BlockState::confirmed ||
            state == BlockState::matured ||
            state == BlockState::orphaned ||
            state == BlockState::rejected ||
            state == BlockState::submission_not_sent;
        if (!record.archive_in_flight && reconcilable &&
            (observation == ReconciliationObservation::inconclusive_contradictory ||
             observation == ReconciliationObservation::inconclusive_timeout)) {
            ++s.unresolved_reconciliation_failures;
            if (observation == ReconciliationObservation::inconclusive_contradictory &&
                is_genuine_reconciliation_failure(record.inconclusive_cause))
                ++s.genuine_reconciliation_failures;
        }
        if (!record.archive_in_flight && reconcilable &&
            observation == ReconciliationObservation::not_observable) {
            ++s.unresolved_absence_reconciliation;
        }
        if ((state == BlockState::confirmed || state == BlockState::matured) &&
            record.replacement_streak != 0) {
            ++s.pending_canonical_replacement;
        }
    }
    auto count_archived_state = [&](BlockState state) {
        switch (state) {
        case BlockState::confirmed: ++s.archived_confirmed; break;
        case BlockState::matured: ++s.archived_matured; break;
        case BlockState::orphaned: ++s.archived_orphaned; break;
        case BlockState::rejected: ++s.archived_rejected; break;
        case BlockState::submission_not_sent: ++s.archived_not_sent; break;
        case BlockState::admitted:
        case BlockState::awaiting_eligibility: ++s.archived_abandoned_stale; break;
        default: break;
        }
    };
    if (persistence_configured()) {
        s.archived_total = archived_states_.size();
        for (const auto& [sequence, state] : archived_states_) {
            (void)sequence;
            count_archived_state(state);
        }
    } else {
        // No durable history exists without persistence: the bounded
        // in-memory summary set is the complete retained archived ledger.
        s.archived_total = archived_.size();
        for (const auto& archived : archived_)
            count_archived_state(archived.snapshot.state);
    }
    for (const auto& archived : archived_) {
        const auto& snap = archived.snapshot;
        if (!snap.had_intention) continue;
        if (!archived_state_is_protected(snap.state) &&
            latest_chain_set_ && latest_chain_.tip_height > snap.height &&
            latest_chain_.tip_height - snap.height >
                limits_.archived_reconcile_window_blocks)
            continue;
        if (snap.last_observation == ReconciliationObservation::inconclusive_contradictory ||
            snap.last_observation == ReconciliationObservation::inconclusive_timeout) {
            ++s.unresolved_reconciliation_failures;
            if (snap.last_observation == ReconciliationObservation::inconclusive_contradictory &&
                is_genuine_reconciliation_failure(snap.inconclusive_cause))
                ++s.genuine_reconciliation_failures;
        }
        if (snap.last_observation == ReconciliationObservation::not_observable)
            ++s.unresolved_absence_reconciliation;
        if ((snap.state == BlockState::confirmed ||
             snap.state == BlockState::matured) &&
            archived.replacement_streak != 0)
            ++s.pending_canonical_replacement;
    }
    s.total_candidates = candidates_.size();
    s.dedup_identities = dedup_index_.size() + archived_identities_.size();
    s.hot_capacity = effective_hot_capacity();
    s.archived_summaries = archived_.size();
    s.deferred_persistence_writes = deferred_.size();
    s.persistence_backpressure = persistence_backpressure_ || !deferred_.empty() ? 1 : 0;
    for (const auto& record : candidates_)
        if (record.abandoned_after_intention) ++s.abandoned_after_intention;
    s.serialized_block_bytes = serialized_bytes;
    s.reconciliation_work = reconcile_.active ? 1 : 0;
    s.storage_saturated = storage_saturated_ ? 1 : 0;
    s.mining_paused = mining_paused_ ? 1 : 0;
    s.persistence_failed = persistence_failed_ ? 1 : 0;
    return out;
}

std::vector<CandidateSnapshot> BlockSubmissionController::snapshots() const {
    std::vector<CandidateSnapshot> out;
    out.reserve(candidates_.size());
    for (const auto& record : candidates_) {
        if (!record.candidate) continue;
        CandidateSnapshot s;
        s.admission_sequence = record.candidate->admission_sequence();
        s.block_hash = record.candidate->canonical_block_hash();
        s.pow_hash = record.candidate->pow_hash();
        s.cycle_digest = record.candidate->cycle_digest();
        s.height = record.candidate->height();
        s.admitted_wall_ms = record.admitted_wall_ms;
        s.previous_hash = record.candidate->previous_hash();
        s.template_id = record.candidate->template_id();
        s.nonce8 = record.candidate->nonce8();
        s.search_nonce = record.candidate->search_nonce();
        s.session = record.candidate->session();
        s.job_generation = record.candidate->job_generation();
        s.miner_tx_unlock_time = record.candidate->miner_tx_unlock_time();
        s.state = record.lifecycle.state();
        s.submission_attempts = record.lifecycle.submission_attempts();
        s.confirmations = record.confirmations;
        s.chain_height = record.chain_height;
        s.canonical = record.canonical;
        s.matured = record.matured;
        s.eligibility_failed = record.eligibility_failed;
        s.last_eligibility_failure = record.last_eligibility_failure;
        s.last_observation = record.last_observation;
        s.attempts = record.attempts;
        s.evidence = record.evidence;
        s.evidence_dropped = record.evidence_dropped;
        out.push_back(std::move(s));
    }
    return out;
}

std::vector<SaturatedCandidateEvidence>
BlockSubmissionController::saturation_evidence() const {
    return saturation_evidence_;
}

std::vector<std::shared_ptr<const TemplateSnapshot>>
BlockSubmissionController::retained_template_refs() const {
    std::vector<std::shared_ptr<const TemplateSnapshot>> out;
    std::set<const TemplateSnapshot*> seen;
    for (const auto& record : candidates_) {
        if (record.candidate && record.candidate->original_template() &&
            seen.insert(record.candidate->original_template().get()).second)
            out.push_back(record.candidate->original_template());
    }
    return out;
}

std::uint64_t BlockSubmissionController::next_wake_ms(std::uint64_t now_ms) const {
    std::uint64_t next = std::numeric_limits<std::uint64_t>::max();
    auto consider = [&](std::uint64_t deadline) {
        if (deadline < next) next = deadline;
    };
    if (pending_) consider(pending_->deadline_ms);
    if (reconcile_.active) consider(reconcile_.deadline_ms);
    for (const auto& record : candidates_) {
        const auto state = record.lifecycle.state();
        if (state == BlockState::admitted ||
            state == BlockState::awaiting_eligibility) {
            // Context-gated eligibility failures wake on a changed chain or
            // authority state, not on a polling timer.
            if (!record.eligibility_failed) {
                consider(record.next_eligibility_ms);
            } else if (latest_chain_set_ && latest_authority_ &&
                       latest_chain_.has_tip_deadline) {
                // Authority expiry is a genuine context transition even with
                // an unchanged tip: wake at the lease deadline so the failure
                // reason is re-evaluated (and never silently stale).
                consider(latest_chain_.tip_deadline_ms);
            }
        }
        if (state == BlockState::accepted ||
            state == BlockState::unknown_outcome ||
            state == BlockState::confirmed ||
            state == BlockState::matured ||
            state == BlockState::orphaned ||
            state == BlockState::rejected ||
            state == BlockState::submission_not_sent) {
            if (!record.archive_in_flight && !record.replacement_transition_in_flight) {
                const std::uint64_t due =
                    std::max(record.next_reconcile_ms,
                             reconciliation_prerequisite_retry_after_ms_);
                consider(due);
            }
        }
        // Retention: archive_reason_for() archives terminal attempted
        // candidates once the hold elapses (run_retention on tick). Only a
        // future hold expiry is a wake: an elapsed hold that is still
        // blocked (intention/archive in flight, deferred writes, pending
        // command) is unblocked by a signalled completion or result, so it
        // must not turn into an immediate-poll spin.
        if ((state == BlockState::confirmed || state == BlockState::matured ||
             state == BlockState::orphaned || state == BlockState::rejected ||
             state == BlockState::submission_not_sent) &&
            record.lifecycle.submission_attempts() != 0 && !record.archive_in_flight &&
            !record.replacement_transition_in_flight) {
            if (candidates_.size() >= hot_soft_limit()) {
                if (deferred_.empty() && has_reclaimable_terminal_candidate(now_ms)) {
                    consider(now_ms);
                } else if (deferred_.empty() && retention_retry_after_ms_ > now_ms &&
                           !persistence_failed_ &&
                           !async_storage_failure_.load(std::memory_order_acquire)) {
                    consider(retention_retry_after_ms_);
                }
            } else {
                const std::uint64_t hold_end =
                    add_ms(record.state_entered_ms, limits_.archive_hold_ms);
                if (hold_end > now_ms) consider(hold_end);
            }
        }
    }
    for (const auto& archived : archived_) {
        if (!archived.snapshot.had_intention || archived.transition_in_flight)
            continue;
        consider(std::max(archived.next_reconcile_ms,
                          reconciliation_prerequisite_retry_after_ms_));
    }
    return next;
}

namespace {

// Rebuild an in-memory lifecycle that ends in `target` by replaying the only
// legal event path; returns false for states a durable row can never hold.
bool replay_lifecycle(BlockState target, BlockLifecycle& out) {
    BlockLifecycle l;
    auto step = [&](BlockEvent e) { return l.apply(e); };
    bool ok = step(BlockEvent::locally_verified) && step(BlockEvent::constructed) &&
              step(BlockEvent::pending_durable_admission) && step(BlockEvent::admitted);
    switch (target) {
    case BlockState::admitted:
        break;
    case BlockState::awaiting_eligibility:
        ok = ok && step(BlockEvent::awaiting_eligibility);
        break;
    case BlockState::submission_attempted:
        ok = ok && step(BlockEvent::submission_pending) && step(BlockEvent::submission_attempted);
        break;
    case BlockState::submission_not_sent:
        ok = ok && step(BlockEvent::submission_pending) &&
             step(BlockEvent::submission_attempted) && step(BlockEvent::submission_not_sent);
        break;
    case BlockState::accepted:
        ok = ok && step(BlockEvent::submission_pending) &&
             step(BlockEvent::submission_attempted) && step(BlockEvent::submission_accepted);
        break;
    case BlockState::rejected:
        ok = ok && step(BlockEvent::submission_pending) &&
             step(BlockEvent::submission_attempted) && step(BlockEvent::submission_rejected);
        break;
    case BlockState::unknown_outcome:
        ok = ok && step(BlockEvent::submission_pending) &&
             step(BlockEvent::submission_attempted) &&
             step(BlockEvent::submission_outcome_unknown);
        break;
    case BlockState::confirmed:
        ok = ok && step(BlockEvent::submission_pending) &&
             step(BlockEvent::submission_attempted) &&
             step(BlockEvent::submission_accepted) && step(BlockEvent::block_confirmed);
        break;
    case BlockState::orphaned:
        ok = ok && step(BlockEvent::submission_pending) &&
             step(BlockEvent::submission_attempted) &&
             step(BlockEvent::submission_accepted) && step(BlockEvent::block_orphaned);
        break;
    case BlockState::matured:
        ok = ok && step(BlockEvent::submission_pending) &&
             step(BlockEvent::submission_attempted) &&
             step(BlockEvent::submission_accepted) && step(BlockEvent::block_confirmed) &&
             step(BlockEvent::block_matured);
        break;
    default:
        return false;
    }
    if (!ok || l.state() != target) return false;
    out = l;
    return true;
}

} // namespace

bool BlockSubmissionController::restore_from_recovery(const RecoveryData& recovery,
                                                      std::uint64_t now_ms) {
    owner_now_ms_ = now_ms;
    auto fail_closed = [&](const std::string& reason) {
        // Never clears a latched failure; only adds one.
        on_persistence_failure(reason, now_ms);
        storage_saturated_ = true;
        refresh_saturation();
        return false;
    };
    if (restored_ || !candidates_.empty() || !archived_.empty() || pending_ ||
        !intention_in_flight_.empty())
        return fail_closed("restore_on_non_fresh_controller");
    restored_ = true;
    if (!recovery.ok()) return fail_closed("invalid_recovery_data");

    // Admission sequences continue strictly above every durable sequence
    // (hot and archived), so identities are never reused.
    candidate_key_counter_ = std::max(candidate_key_counter_, recovery.max_admission_sequence());

    std::vector<ManagedCandidate> restored;
    restored.reserve(recovery.candidates().size());
    std::uint64_t uncertain = 0;
    for (const auto& rc : recovery.candidates()) {
        ManagedCandidate record;
        record.candidate = rc.candidate();
        record.key = rc.admission_sequence();
        if (!record.candidate || record.key > candidate_key_counter_)
            return fail_closed("recovered_candidate_identity_invalid");
        if (!replay_lifecycle(rc.lifecycle_state(), record.lifecycle))
            return fail_closed("recovered_lifecycle_state_not_replayable");
        record.durable_admitted = true;
        record.has_intention = rc.has_intention();
        // Durable timestamps belong to a previous clock domain; local timing
        // restarts in this lifetime's monotonic domain.
        record.admitted_ms = now_ms;
        record.admitted_wall_ms = rc.admitted_wall_ms();
        record.state_entered_ms = now_ms;
        record.next_eligibility_ms = now_ms;
        record.next_reconcile_ms = add_ms(now_ms, limits_.reconciliation_interval_ms);
        record.confirmations = rc.confirmations();
        record.chain_height = rc.chain_height();
        record.canonical = rc.canonical();
        record.matured = rc.matured();
        record.eligibility_failed = rc.eligibility_failed();
        record.last_eligibility_failure = rc.last_eligibility_failure();
        record.last_observation = rc.last_observation();
        for (const auto& ev : rc.attempts()) {
            record.attempts.push_back(ev);
            record.last_attempt_generation = std::max(record.last_attempt_generation, ev.generation);
            generation_counter_ = std::max(generation_counter_, ev.generation);
        }
        for (const auto& pi : rc.unresolved_intentions())
            generation_counter_ = std::max(generation_counter_, pi.attempt_generation);
        for (const auto& ev : rc.evidence()) add_evidence(record, ev);
        record.durable_evidence_count = rc.evidence().size();
        record.abandoned_after_intention =
            rc.lifecycle_state() == BlockState::submission_not_sent && rc.has_intention() &&
            rc.attempts().empty();
        // R3-J: a durable intention without a finalized outcome whose
        // transmission status is unknowable (process ended between intention
        // commit and outcome) is treated as an uncertain submission: it is
        // reconciled, never retransmitted. Candidates without an intention
        // keep admitted/awaiting state and re-enter normal eligibility.
        if (record.lifecycle.state() == BlockState::submission_attempted) {
            if (!record.lifecycle.apply(BlockEvent::submission_outcome_unknown))
                return fail_closed("recovered_uncertain_submission_not_replayable");
            record.next_reconcile_ms = now_ms;
            ++uncertain;
        }
        largest_block_bytes_ = std::max(largest_block_bytes_, record.candidate->serialized_block().size());
        restored.push_back(std::move(record));
    }
    for (auto& record : restored) {
        dedup_index_[record.candidate->canonical_block_hash()] = record.key;
        candidates_.push_back(std::move(record));
        note_candidate_template_retained(candidates_.back());
    }
    // Archived summaries: every protected canonical confirmed-immature row is
    // retained in addition to the configured unprotected summary budget. Only
    // unprotected summaries consume max_archived_summaries, newest first. All
    // archived identities feed the bounded dedup window.
    const auto& archived = recovery.archived();
    std::size_t protected_archived = 0;
    for (const auto& a : archived)
        if (archived_state_is_protected(a.lifecycle_state())) ++protected_archived;
    const std::size_t unprotected_keep = limits_.max_archived_summaries;
    std::size_t unprotected_total = archived.size() - protected_archived;
    std::size_t unprotected_skip =
        unprotected_total > unprotected_keep ? unprotected_total - unprotected_keep : 0;
    for (std::size_t i = 0; i < archived.size(); ++i) {
        const auto& a = archived[i];
        remember_archived_identity(a.canonical_block_hash());
        if (persistence_configured())
            archived_states_[a.admission_sequence()] = a.lifecycle_state();
        if (!archived_state_is_protected(a.lifecycle_state()) && unprotected_skip > 0) {
            --unprotected_skip;
            continue;
        }
        ArchivedRecord r;
        r.snapshot.admission_sequence = a.admission_sequence();
        r.snapshot.block_hash = a.canonical_block_hash();
        r.snapshot.height = a.height();
        r.snapshot.previous_hash = a.previous_hash();
        r.snapshot.miner_tx_unlock_time = a.miner_tx_unlock_time();
        r.snapshot.state = a.lifecycle_state();
        r.snapshot.confirmations = a.confirmations();
        r.snapshot.chain_height = a.chain_height();
        r.snapshot.canonical = a.canonical();
        r.snapshot.matured = a.matured();
        r.snapshot.had_intention = a.had_intention();
        r.snapshot.evidence_count = a.evidence_count();
        r.snapshot.archive_reason = a.archive_reason();
        r.next_reconcile_ms = add_ms(now_ms, limits_.archived_reconcile_interval_ms);
        archived_.push_back(std::move(r));
    }
    // The durable saturation latch is an operator alarm restored verbatim; it
    // is cleared only by explicit acknowledgement at open, never here.
    storage_saturated_ = storage_saturated_ || recovery.storage_saturated_latch();
    if (uncertain != 0)
        note_log("recovered_uncertain_submissions",
                 "\"count\":" + std::to_string(uncertain));
    refresh_saturation();
    return true;
}

BlockSubmissionController::ArchivedRecord*
BlockSubmissionController::find_archived(std::uint64_t sequence) {
    for (auto& archived : archived_) {
        if (archived.snapshot.admission_sequence == sequence) return &archived;
    }
    return nullptr;
}

const char* BlockSubmissionController::archive_reason_for(const ManagedCandidate& record,
                                                          std::uint64_t now_ms,
                                                          bool allow_early) const {
    if (!record.candidate) return nullptr;
    const BlockState state = record.lifecycle.state();
    const bool held = now_ms >= record.state_entered_ms &&
                      now_ms - record.state_entered_ms >= limits_.archive_hold_ms;
    const bool terminal_window = held || allow_early;
    const bool attempted = record.lifecycle.submission_attempts() != 0;
    switch (state) {
    case BlockState::confirmed: {
        // MP-011A-R2: canonical confirmed but immature candidates may leave
        // the hot ledger under pressure or after the hold. The durable row is
        // protected from pruning and retained for reconciliation coverage
        // until maturity or reorganization makes it terminal.
        if (!record.canonical || record.matured || !attempted) return nullptr;
        if (persistence_configured() && !record.has_intention) return nullptr;
        return terminal_window ? "confirmed_immature" : nullptr;
    }
    case BlockState::matured:
        return terminal_window && attempted ? "matured" : nullptr;
    case BlockState::orphaned:
        return terminal_window && attempted ? "orphaned" : nullptr;
    case BlockState::rejected:
        return terminal_window && attempted ? "rejected" : nullptr;
    case BlockState::submission_not_sent:
        return terminal_window && attempted ? "not_sent" : nullptr;
    case BlockState::admitted:
    case BlockState::awaiting_eligibility:
        if (attempted || record.has_intention) return nullptr;
        if (!latest_chain_set_ || !latest_authority_) return nullptr;
        if (latest_chain_.tip_height > record.candidate->height() &&
            latest_chain_.tip_height - record.candidate->height() > limits_.stale_candidate_depth)
            return "abandoned_stale";
        return nullptr;
    default:
        // accepted, unknown_outcome, submission_attempted and pre-admission
        // states are unresolved: never archived.
        return nullptr;
    }
}

void BlockSubmissionController::run_retention(std::uint64_t now_ms) {
    if (shutdown_ || persistence_failed_ ||
        async_storage_failure_.load(std::memory_order_acquire))
        return;
    if (now_ms < retention_retry_after_ms_) return;
    const bool hot_pressure = candidates_.size() >= hot_soft_limit();
    if (hot_pressure && !deferred_.empty()) {
        // Ordered durability drains first; schedule a bounded retry instead of
        // immediately re-waking on every owner-loop pass.
        retention_retry_after_ms_ =
            add_ms(now_ms, std::max<std::uint64_t>(1, limits_.eligibility_retry_ms));
        return;
    }
    std::vector<std::pair<std::uint64_t, const char*>> due;
    for (const auto& record : candidates_) {
        if (record.archive_in_flight || record.replacement_transition_in_flight ||
            !record.durable_admitted) continue;
        if (intention_in_flight_.count(record.key) != 0) continue;
        if (pending_ && pending_->candidate_key == record.key) continue;
        if (reconcile_.active && !reconcile_.archived && reconcile_.candidate_key == record.key)
            continue;
        if (const char* reason = archive_reason_for(record, now_ms, hot_pressure))
            due.emplace_back(record.key, reason);
    }
    // MP-011A-R4A: while archive capacity is refusing writes, only one probe
    // is issued per backoff window. A refusal then stops the pass instead of
    // retrying every due row in a write/log storm. The backoff resets as soon
    // as archived contents change (maturity/reorganization/prune/commit).
    const bool probe_only = archive_backoff_active_;
    for (const auto& [key, reason] : due) {
        ManagedCandidate* record = find_by_key(key);
        if (record == nullptr) continue;
        if (!persistence_configured()) {
            complete_archive(key, reason, now_ms);
            if (probe_only) return;
            continue;
        }
        if (!deferred_.empty()) return; // archive only after ordered writes drain
        PersistenceCommand cmd;
        cmd.type = PersistenceCommandType::archive_candidate;
        cmd.candidate_admission_sequence = key;
        cmd.archive_reason = reason;
        // Chain/terminal states must match the durable row exactly; the
        // pre-intention toggle (admitted/awaiting) is not persisted, so the
        // durable archival rules alone decide there.
        if (record->has_intention) cmd.expected_state = record->lifecycle.state();
        const std::string reason_text = reason;
        cmd.result_completion = [this, key, reason_text](const PersistenceWriteResult& r) {
            const std::uint64_t completed_now = current_owner_now_ms();
            ManagedCandidate* rec = find_by_key(key);
            if (rec != nullptr) rec->archive_in_flight = false;
            if (r.committed()) {
                reset_archive_capacity_backoff();
                complete_archive(key, reason_text, completed_now,
                                 r.pruned_archived_sequences);
                return;
            }
            if (rec != nullptr) rec->state_entered_ms = completed_now; // back off
            if (r.status == PersistenceWriteStatus::rejected_storage_bound) {
                note_archive_capacity_refusal(completed_now);
                latch_storage_saturation(
                    "durable_storage_bound:archive_candidate seq=" +
                        std::to_string(key) + ":" + r.error,
                    completed_now);
            } else {
                retention_retry_after_ms_ =
                    add_ms(completed_now,
                           std::max<std::uint64_t>(1, limits_.eligibility_retry_ms));
            }
            handle_write_failure(r, "archive_candidate seq=" + std::to_string(key), completed_now);
        };
        if (!persist_now(std::move(cmd))) {
            retention_retry_after_ms_ =
                add_ms(now_ms,
                       std::max<std::uint64_t>(1, limits_.eligibility_retry_ms));
            return; // persistence backpressure: bounded retry, no busy loop
        }
        record->archive_in_flight = true;
        if (probe_only) return;
    }
}

void BlockSubmissionController::note_archive_capacity_refusal(std::uint64_t now_ms) {
    const std::uint64_t base =
        std::max<std::uint64_t>(1, limits_.eligibility_retry_ms);
    const std::uint64_t cap = std::max<std::uint64_t>(base, 30000);
    if (!archive_backoff_active_) {
        archive_backoff_active_ = true;
        archive_backoff_delay_ms_ = base;
    } else if (now_ms >= retention_retry_after_ms_) {
        archive_backoff_delay_ms_ =
            archive_backoff_delay_ms_ > cap / 2 ? cap : archive_backoff_delay_ms_ * 2;
    }
    retention_retry_after_ms_ = add_ms(now_ms, archive_backoff_delay_ms_);
}

void BlockSubmissionController::reset_archive_capacity_backoff() {
    if (!archive_backoff_active_) return;
    archive_backoff_active_ = false;
    archive_backoff_delay_ms_ = 0;
    retention_retry_after_ms_ = 0;
}

void BlockSubmissionController::complete_archive(std::uint64_t key, const std::string& reason,
                                                 std::uint64_t now_ms,
                                                 const std::vector<std::uint64_t>& pruned_sequences) {
    auto it = std::find_if(candidates_.begin(), candidates_.end(),
                           [key](const ManagedCandidate& r) { return r.key == key; });
    if (it == candidates_.end() || !it->candidate) return;
    ArchivedRecord archived;
    auto& s = archived.snapshot;
    s.admission_sequence = it->key;
    s.block_hash = it->candidate->canonical_block_hash();
    s.height = it->candidate->height();
    s.admitted_wall_ms = it->admitted_wall_ms;
    s.previous_hash = it->candidate->previous_hash();
    s.miner_tx_unlock_time = it->candidate->miner_tx_unlock_time();
    s.state = it->lifecycle.state();
    s.confirmations = it->confirmations;
    s.chain_height = it->chain_height;
    s.canonical = it->canonical;
    s.matured = it->matured;
    s.had_intention = it->has_intention || it->lifecycle.submission_attempts() != 0;
    s.evidence_count = persistence_configured()
                           ? it->durable_evidence_count
                           : it->evidence.size() + it->evidence_dropped;
    s.archive_reason = reason;
    s.last_observation = it->last_observation;
    s.inconclusive_cause = it->inconclusive_cause;
    archived.replacement_streak = it->replacement_streak;
    archived.replacement_hash = it->replacement_hash;
    archived.next_reconcile_ms = add_ms(now_ms, limits_.archived_reconcile_interval_ms);
    const Hash32 hash = s.block_hash;
    for (auto g = attempt_generation_index_.begin(); g != attempt_generation_index_.end();) {
        if (g->second == key) g = attempt_generation_index_.erase(g);
        else ++g;
    }
    dedup_index_.erase(hash);
    note_candidate_template_released(*it);
    if (persistence_configured()) archived_states_[key] = s.state;
    candidates_.erase(it);
    remember_archived_identity(hash);
    archived_.push_back(std::move(archived));
    // Pruned durable rows must leave memory before summary trimming so a
    // dead summary cannot consume a slot and evict a live one.
    for (const std::uint64_t pruned : pruned_sequences) forget_archived(pruned);
    trim_archived_summaries();
    ++cumulative_.candidates_archived;
    note_log("candidate_archived",
             "\"block_hash\":\"" + hex_hash(hash) + "\",\"admission_sequence\":" +
                 std::to_string(key) + ",\"reason\":" + json_quote(reason));
    refresh_saturation();
}

void BlockSubmissionController::trim_archived_summaries() {
    std::size_t unprotected_archived = 0;
    for (const auto& archived : archived_)
        if (!archived_state_is_protected(archived.snapshot.state)) ++unprotected_archived;
    while (unprotected_archived > limits_.max_archived_summaries) {
        bool removed = false;
        for (auto it = archived_.begin(); it != archived_.end(); ++it) {
            if (archived_state_is_protected(it->snapshot.state)) continue;
            if (reconcile_.active && reconcile_.archived &&
                reconcile_.candidate_key == it->snapshot.admission_sequence)
                continue;
            if (pending_ && pending_->candidate_key == it->snapshot.admission_sequence &&
                pending_->kind != SubmissionRpcKind::submit_block)
                continue;
            if (it->transition_in_flight) continue;
            archived_.erase(it);
            --unprotected_archived;
            removed = true;
            break;
        }
        if (!removed) break;
    }
}

void BlockSubmissionController::forget_archived(std::uint64_t sequence) {
    // Durable retention pruned this archived row (and its children). Remove
    // the in-memory summary and abandon any reconciliation work that still
    // targets it. The durable tombstone keeps canonical deduplication.
    archived_states_.erase(sequence);
    archived_.erase(std::remove_if(archived_.begin(), archived_.end(),
                                   [sequence](const ArchivedRecord& r) {
                                       return r.snapshot.admission_sequence == sequence;
                                   }),
                    archived_.end());
    if (reconcile_.active && reconcile_.archived && reconcile_.candidate_key == sequence)
        reconcile_ = ReconcilePlan{};
    if (pending_ && pending_->candidate_key == sequence &&
        pending_->kind != SubmissionRpcKind::submit_block)
        pending_.reset();
    reset_archive_capacity_backoff();
    note_log("archived_pruned",
             "\"admission_sequence\":" + std::to_string(sequence));
}

void BlockSubmissionController::apply_archived_observation(
    ArchivedRecord& archived, std::uint64_t now_ms, std::uint64_t chain_height,
    const Hash32& top_hash, bool canonical, bool orphan_status, std::uint64_t depth,
    ReconciliationObservation observation, const Hash32& replacement_hash) {
    auto& s = archived.snapshot;
    if (archived.transition_in_flight) return;
    if (observation != ReconciliationObservation::canonical_replaced) {
        archived.replacement_streak = 0;
        archived.replacement_hash = Hash32{};
    }
    const bool matured_condition =
        canonical && swap_tx_spendtime_unlocked(s.miner_tx_unlock_time, chain_height, 0);
    const std::uint64_t confirmations =
        canonical && chain_height > s.height ? chain_height - s.height : 0;

    std::string event;
    BlockState after = s.state;
    if (canonical) {
        if (s.state == BlockState::orphaned || s.state == BlockState::rejected ||
            s.state == BlockState::submission_not_sent) {
            event = "block_canonical_restored";
            after = BlockState::confirmed;
        } else if (s.state == BlockState::confirmed && matured_condition) {
            event = "block_matured";
            after = BlockState::matured;
        } else if (s.state == BlockState::matured && !matured_condition) {
            event = "block_maturity_revoked";
            after = BlockState::confirmed;
        }
    } else if (s.state == BlockState::confirmed ||
               s.state == BlockState::matured) {
        event = "block_reorganized_out";
        after = BlockState::orphaned;
    }

    if (event.empty()) {
        // No lifecycle transition: refresh observation progress so archived
        // confirmation counts, canonical status and chain height do not stay
        // frozen at archival time.
        s.canonical = canonical;
        s.confirmations = canonical ? confirmations : 0;
        s.chain_height = chain_height;
        s.matured = s.state == BlockState::matured;
        if (persistence_configured())
            archived_states_[s.admission_sequence] = s.state;
        return;
    }
    if (!chain_evidence_transition_valid(event, s.state, after)) return;

    const bool durable = persistence_configured() && s.had_intention;
    if (durable && persistence_.capacity) {
        const PersistenceCapacity c = persistence_.capacity();
        // Archived reconciliation has its own total headroom. Active evidence
        // capacity belongs to hot candidates and must not gate or be consumed
        // by retired history.
        if (c.archived_evidence_remaining == 0 ||
            (c.evidence_per_candidate_limit != 0 &&
             s.evidence_count + 1 > c.evidence_per_candidate_limit)) {
            ++cumulative_.evidence_bound_refusals;
            note_log("chain_evidence_bound_reached",
                     "\"block_hash\":\"" + hex_hash(s.block_hash) +
                         "\",\"event\":" + json_quote(event) + ",\"archived\":true");
            return;
        }
    }

    const BlockState before = s.state;
    const std::uint64_t seq = s.admission_sequence;
    const Hash32 block_hash = s.block_hash;
    const std::uint64_t block_height = s.height;
    const std::uint64_t unlock_time = s.miner_tx_unlock_time;
    const std::uint64_t settled_confirmations = canonical ? confirmations : 0;
    const bool settled_matured = after == BlockState::matured;
    const bool followup_maturity =
        canonical && event == "block_canonical_restored" && matured_condition;

    ChainTransitionEvidence ev;
    ev.observed_ms = now_ms;
    ev.chain_height = chain_height;
    ev.top_hash = top_hash;
    ev.candidate_hash = block_hash;
    ev.candidate_height = block_height;
    ev.replacement_hash = replacement_hash;
    ev.orphan_status = orphan_status;
    ev.canonical = canonical;
    ev.confirmations = confirmations;
    ev.depth = depth;
    ev.unlock_time = unlock_time;
    ev.matured = settled_matured;
    ev.state_before = before;
    ev.state_after = after;
    ev.event = event;
    ev.observation = observation;

    // Apply the in-memory lifecycle state only when the corresponding durable
    // evidence transaction commits (or immediately when no durable evidence
    // is required). A refusal therefore leaves memory equal to the durable
    // row and the next reconciliation observation can retry cleanly.
    auto commit_transition = [this, seq, event, before, after, canonical,
                              settled_confirmations, chain_height, top_hash,
                              now_ms, depth, observation, followup_maturity,
                              replacement_hash]() {
        ArchivedRecord* row = find_archived(seq);
        if (row == nullptr) return;
        auto& snap = row->snapshot;
        snap.state = after;
        if (persistence_configured()) archived_states_[seq] = after;
        reset_archive_capacity_backoff();
        snap.canonical = canonical;
        snap.confirmations = settled_confirmations;
        snap.chain_height = chain_height;
        snap.matured = after == BlockState::matured;
        ++snap.evidence_count;
        ++cumulative_.archived_transitions;
        if (event == "block_canonical_restored") {
            if (before == BlockState::orphaned) ++cumulative_.restored_blocks;
            ++cumulative_.confirmed_blocks;
        } else if (event == "block_matured") {
            ++cumulative_.matured_blocks;
        } else if (event == "block_maturity_revoked") {
            ++cumulative_.maturity_revocations;
        } else if (event == "block_reorganized_out") {
            ++cumulative_.orphaned_blocks;
        }
        if (observation == ReconciliationObservation::canonical_replaced) {
            row->replacement_streak = 0;
            row->replacement_hash = Hash32{};
        }
        note_log(event, "\"block_hash\":\"" + hex_hash(snap.block_hash) +
                            "\",\"archived\":true,\"chain_height\":" +
                            std::to_string(chain_height) + ",\"confirmations\":" +
                            std::to_string(snap.confirmations) +
                            (observation == ReconciliationObservation::canonical_replaced
                                 ? ",\"replacement_hash\":\"" +
                                       hex_hash(replacement_hash) + "\""
                                 : std::string{}));
        if (followup_maturity) {
            // The same coherent observation proved canonical restoration and
            // maturity; continue through the legal confirmed -> matured step.
            apply_archived_observation(*row, now_ms, chain_height, top_hash,
                                       true, false, depth, observation);
        }
    };

    if (!durable) {
        commit_transition();
        return;
    }

    PersistenceCommand cmd;
    cmd.type = PersistenceCommandType::record_chain_evidence;
    cmd.candidate_admission_sequence = seq;
    cmd.new_state = after;
    cmd.confirmations = settled_confirmations;
    cmd.chain_height = chain_height;
    cmd.canonical = canonical;
    cmd.matured = settled_matured;
    PersistedChainEvidence pe;
    pe.candidate_admission_sequence = seq;
    pe.observed_ms = ev.observed_ms;
    pe.chain_height = ev.chain_height;
    pe.top_hash = ev.top_hash;
    pe.candidate_hash = ev.candidate_hash;
    pe.candidate_height = ev.candidate_height;
    pe.replacement_hash = ev.replacement_hash;
    pe.orphan_status = ev.orphan_status;
    pe.canonical = ev.canonical;
    pe.confirmations = ev.confirmations;
    pe.depth = ev.depth;
    pe.unlock_time = ev.unlock_time;
    pe.matured = ev.matured;
    pe.state_before = ev.state_before;
    pe.state_after = ev.state_after;
    pe.event = ev.event;
    pe.observation = ev.observation;
    cmd.chain_evidence = std::move(pe);
    cmd.result_completion =
        [this, seq, commit = std::move(commit_transition)](
            const PersistenceWriteResult& r) {
            ArchivedRecord* row = find_archived(seq);
            if (row != nullptr) row->transition_in_flight = false;
            if (!r.committed()) {
                handle_write_failure(
                    r, "record_chain_evidence archived seq=" + std::to_string(seq),
                    current_owner_now_ms());
                return;
            }
            commit();
        };
    archived.transition_in_flight = true;
    if (!persist(std::move(cmd), now_ms)) {
        archived.transition_in_flight = false;
    }
}

std::vector<ArchivedCandidateSnapshot> BlockSubmissionController::archived_snapshots() const {
    std::vector<ArchivedCandidateSnapshot> out;
    out.reserve(archived_.size());
    for (const auto& a : archived_) out.push_back(a.snapshot);
    return out;
}

} // namespace tst::micropool
