// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Swap MicroPool contributors
#pragma once

#include "tst/micropool/integer.hpp"
#include "tst/micropool/limits.hpp"
#include "tst/micropool/types.hpp"

#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>
#include <vector>

namespace tst::micropool {

inline constexpr std::size_t max_block_template_bytes = 1024 * 1024;
inline constexpr std::size_t max_template_tx_hashes = 65536;
inline constexpr std::size_t max_template_transaction_items = 65536;
inline constexpr std::size_t max_template_transaction_signatures = 65536;

// Structured fields parsed from the version-11 Swap block header. The search
// nonce and proof occupy the template placeholder positions in a daemon
// template and are replaced with miner values only during block construction.
struct BlockHeaderFields {
    std::uint8_t major_version = 0;
    std::uint8_t minor_version = 0;
    std::uint64_t timestamp = 0;
    Hash32 previous_hash{};
    std::uint64_t nonce8 = 0;
    std::uint32_t search_nonce = 0;
    ProofEdges proof{};

    friend bool operator==(const BlockHeaderFields&, const BlockHeaderFields&) = default;
};

enum class TemplateError {
    none,
    input_empty,
    input_too_large,
    truncated,
    varint_overflow,
    varint_noncanonical,
    unsupported_version,
    unsupported_template_version,
    unsupported_transaction_version,
    unsupported_transaction_layout,
    malformed_transaction,
    malformed_coinbase,
    transaction_count_exceeded,
    trailing_data,
    metadata_height_mismatch,
    metadata_previous_hash_mismatch,
    zero_network_difficulty,
    hashing_blob_mismatch,
    invalid_pre_pow_prefix,
    template_nonce8_mismatch,
    invalid_proof_encoding,
    pre_pow_mismatch,
    binding_mismatch,
    invalid_template_id,
    invalid_template_content,
};

struct ParsedBlockTemplate {
    BlockHeaderFields header{};
    std::uint64_t coinbase_height = 0;
    std::uint64_t miner_tx_unlock_time = 0;
    Bytes original_blob;
    Bytes body;
    Bytes miner_tx;
    Hash32 miner_tx_hash{};
    std::vector<Hash32> tx_hashes;
    Hash32 transaction_tree_root{};
    Bytes hashing_blob;

    std::uint64_t transaction_count() const noexcept {
        return static_cast<std::uint64_t>(tx_hashes.size()) + 1U;
    }
};

struct TemplateParseResult {
    TemplateError error = TemplateError::none;
    ParsedBlockTemplate value{};

    explicit operator bool() const noexcept { return error == TemplateError::none; }
};

TemplateParseResult parse_block_template(std::span<const std::uint8_t> blob);

struct TemplateMetadata {
    std::uint64_t height = 0;
    Hash32 previous_hash{};
    UInt128 network_difficulty{};
};

struct TemplateBinding {
    Bytes hashing_blob;
    Bytes pre_pow_prefix;
};

struct TemplateBindingResult {
    TemplateError error = TemplateError::none;
    TemplateBinding value{};

    explicit operator bool() const noexcept { return error == TemplateError::none; }
};

// Validates the supplied daemon hashing blob and metadata against the parsed
// full block template, including transaction tree root, transaction count,
// exact pre_pow prefix and assigned-template nonce8.
TemplateBindingResult bind_template_consistency(const ParsedBlockTemplate& parsed,
                                                std::span<const std::uint8_t> provided_hashing_blob,
                                                const TemplateMetadata& metadata);

struct BlockCandidate {
    Bytes serialized_block;
    Bytes hashing_blob;
    Hash32 cycle_digest{};
    Hash32 pow_hash{};
    Hash32 block_hash{};
};

struct BlockBuildResult {
    TemplateError error = TemplateError::none;
    BlockCandidate value{};

    explicit operator bool() const noexcept { return error == TemplateError::none; }
};

// Serialization-only low-level helper: builds the exact full block
// serialization for a version-11 template by replacing the nonce8, search
// nonce and proof in the parsed header and preserving the original serialized
// transaction body and hash list verbatim. It does NOT validate the proof,
// cycle, share/network target or job/template authority; callers must not use
// the result as proof of consensus validity or authorization to submit a block.
// Authoritative verified construction uses construct_block_from_receipt.
BlockBuildResult build_block_candidate(const ParsedBlockTemplate& parsed,
                                       std::uint64_t assigned_nonce8,
                                       std::uint32_t search_nonce,
                                       const ProofEdges& proof,
                                       std::span<const std::uint8_t> expected_pre_pow);

std::string_view describe(TemplateError error) noexcept;

} // namespace tst::micropool
