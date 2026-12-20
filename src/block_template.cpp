// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Swap MicroPool contributors
#include "tst/micropool/block_template.hpp"

#include "tst/micropool/consensus/cuckaroo29s.hpp"
#include "tst/micropool/consensus/keccak.hpp"

#include <algorithm>
#include <array>
#include <limits>
#include <stdexcept>

namespace tst::micropool {
namespace {

constexpr std::uint8_t txin_tag_to_script = 0x00;
constexpr std::uint8_t txin_tag_to_scripthash = 0x01;
constexpr std::uint8_t txin_tag_to_key = 0x02;
constexpr std::uint8_t txin_tag_gen = 0xff;
constexpr std::uint8_t txout_tag_to_script = 0x00;
constexpr std::uint8_t txout_tag_to_scripthash = 0x01;
constexpr std::uint8_t txout_tag_to_key = 0x02;
constexpr std::size_t signature_bytes = 64;

struct Reader {
    std::span<const std::uint8_t> data;
    std::size_t position = 0;

    std::size_t remaining() const noexcept { return data.size() - position; }
};

TemplateError read_varint(Reader& reader, unsigned bits, std::uint64_t& value) {
    value = 0;
    unsigned shift = 0;
    unsigned bytes = 0;
    while (true) {
        if (reader.position >= reader.data.size()) return TemplateError::truncated;
        const auto byte = reader.data[reader.position++];
        ++bytes;
        if (bytes > 10) return TemplateError::varint_overflow;
        if (shift >= 64) return TemplateError::varint_overflow;
        if (byte == 0 && shift != 0) return TemplateError::varint_noncanonical;
        if (shift + 7 >= bits) {
            const unsigned available = bits - shift;
            if (available < 8 &&
                static_cast<unsigned>(byte) >= (unsigned{1} << available))
                return TemplateError::varint_overflow;
        }
        value |= static_cast<std::uint64_t>(byte & 0x7fu) << shift;
        if ((byte & 0x80u) == 0) return TemplateError::none;
        shift += 7;
    }
}

TemplateError read_u8(Reader& reader, std::uint8_t& value) {
    if (reader.position >= reader.data.size()) return TemplateError::truncated;
    value = reader.data[reader.position++];
    return TemplateError::none;
}

TemplateError read_raw(Reader& reader, std::size_t size,
                       std::span<const std::uint8_t>& out) {
    if (size > reader.remaining()) return TemplateError::truncated;
    out = reader.data.subspan(reader.position, size);
    reader.position += size;
    return TemplateError::none;
}

TemplateError skip_bytes(Reader& reader, std::size_t size) {
    if (size > reader.remaining()) return TemplateError::truncated;
    reader.position += size;
    return TemplateError::none;
}

std::uint64_t load_le(std::span<const std::uint8_t> bytes) {
    std::uint64_t value = 0;
    for (std::size_t i = 0; i < bytes.size(); ++i)
        value |= static_cast<std::uint64_t>(bytes[i]) << (8 * i);
    return value;
}

Hash32 read_hash(Reader& reader, TemplateError& error) {
    std::span<const std::uint8_t> bytes;
    error = read_raw(reader, 32, bytes);
    Hash32 out{};
    if (error == TemplateError::none)
        std::copy(bytes.begin(), bytes.end(), out.begin());
    return out;
}

TemplateError read_byte_vector(Reader& reader) {
    std::uint64_t count = 0;
    const auto error = read_varint(reader, 64, count);
    if (error != TemplateError::none) return error;
    if (count > reader.remaining()) return TemplateError::truncated;
    return skip_bytes(reader, static_cast<std::size_t>(count));
}

TemplateError read_hash_vector(Reader& reader, std::size_t element_bytes) {
    std::uint64_t count = 0;
    const auto error = read_varint(reader, 64, count);
    if (error != TemplateError::none) return error;
    if (count > reader.remaining()) return TemplateError::truncated;
    if (count > reader.remaining() / element_bytes)
        return TemplateError::truncated;
    return skip_bytes(reader, static_cast<std::size_t>(count) * element_bytes);
}

TemplateError read_script(Reader& reader) {
    auto error = read_hash_vector(reader, 32);
    if (error != TemplateError::none) return error;
    return read_byte_vector(reader);
}

TemplateError read_transaction(Reader& reader, std::uint64_t& coinbase_height,
                               std::uint64_t& unlock_time_out,
                               std::size_t& prefix_end, std::size_t& transaction_end,
                               Hash32& transaction_hash) {
    const std::size_t start = reader.position;

    std::uint64_t version = 0;
    auto error = read_varint(reader, 64, version);
    if (error != TemplateError::none) return error;
    if (version == 0 || version > 2)
        return TemplateError::unsupported_transaction_version;

    std::uint64_t unlock_time = 0;
    error = read_varint(reader, 64, unlock_time);
    if (error != TemplateError::none) return error;
    unlock_time_out = unlock_time;

    std::uint64_t vin_count = 0;
    error = read_varint(reader, 64, vin_count);
    if (error != TemplateError::none) return error;
    if (vin_count == 0 || vin_count > max_template_transaction_items)
        return TemplateError::malformed_coinbase;
    if (vin_count > reader.remaining()) return TemplateError::truncated;

    std::vector<std::uint64_t> signature_sizes;
    signature_sizes.reserve(static_cast<std::size_t>(vin_count));
    bool first_is_gen = false;
    for (std::uint64_t i = 0; i < vin_count; ++i) {
        std::uint8_t tag = 0;
        error = read_u8(reader, tag);
        if (error != TemplateError::none) return error;
        switch (tag) {
        case txin_tag_gen: {
            std::uint64_t height = 0;
            error = read_varint(reader, 64, height);
            if (error != TemplateError::none) return error;
            if (i == 0) {
                first_is_gen = true;
                coinbase_height = height;
            }
            signature_sizes.push_back(0);
            break;
        }
        case txin_tag_to_script: {
            error = skip_bytes(reader, 32);
            if (error != TemplateError::none) return error;
            std::uint64_t prevout = 0;
            error = read_varint(reader, 64, prevout);
            if (error != TemplateError::none) return error;
            error = read_byte_vector(reader);
            if (error != TemplateError::none) return error;
            signature_sizes.push_back(0);
            break;
        }
        case txin_tag_to_scripthash: {
            error = skip_bytes(reader, 32);
            if (error != TemplateError::none) return error;
            std::uint64_t prevout = 0;
            error = read_varint(reader, 64, prevout);
            if (error != TemplateError::none) return error;
            error = read_script(reader);
            if (error != TemplateError::none) return error;
            error = read_byte_vector(reader);
            if (error != TemplateError::none) return error;
            signature_sizes.push_back(0);
            break;
        }
        case txin_tag_to_key: {
            std::uint64_t amount = 0;
            error = read_varint(reader, 64, amount);
            if (error != TemplateError::none) return error;
            std::uint64_t offsets = 0;
            error = read_varint(reader, 64, offsets);
            if (error != TemplateError::none) return error;
            if (offsets > max_template_transaction_items)
                return TemplateError::malformed_transaction;
            if (offsets > reader.remaining()) return TemplateError::truncated;
            for (std::uint64_t j = 0; j < offsets; ++j) {
                std::uint64_t offset = 0;
                error = read_varint(reader, 64, offset);
                if (error != TemplateError::none) return error;
            }
            error = skip_bytes(reader, 32);
            if (error != TemplateError::none) return error;
            signature_sizes.push_back(offsets);
            break;
        }
        default:
            return TemplateError::malformed_transaction;
        }
    }

    if (!first_is_gen || vin_count != 1)
        return TemplateError::malformed_coinbase;

    std::uint64_t vout_count = 0;
    error = read_varint(reader, 64, vout_count);
    if (error != TemplateError::none) return error;
    if (vout_count == 0 || vout_count > max_template_transaction_items)
        return TemplateError::malformed_transaction;
    if (vout_count > reader.remaining()) return TemplateError::truncated;
    for (std::uint64_t i = 0; i < vout_count; ++i) {
        std::uint64_t amount = 0;
        error = read_varint(reader, 64, amount);
        if (error != TemplateError::none) return error;
        std::uint8_t target = 0;
        error = read_u8(reader, target);
        if (error != TemplateError::none) return error;
        switch (target) {
        case txout_tag_to_script:
            error = read_script(reader);
            if (error != TemplateError::none) return error;
            break;
        case txout_tag_to_scripthash:
            error = skip_bytes(reader, 32);
            if (error != TemplateError::none) return error;
            break;
        case txout_tag_to_key:
            error = skip_bytes(reader, 32);
            if (error != TemplateError::none) return error;
            break;
        default:
            return TemplateError::malformed_transaction;
        }
    }

    error = read_byte_vector(reader); // extra
    if (error != TemplateError::none) return error;
    prefix_end = reader.position;

    if (version == 1) {
        for (const auto count : signature_sizes) {
            if (count > max_template_transaction_signatures)
                return TemplateError::malformed_transaction;
            if (count > reader.remaining() / signature_bytes)
                return TemplateError::truncated;
            error = skip_bytes(reader, static_cast<std::size_t>(count) * signature_bytes);
            if (error != TemplateError::none) return error;
        }
        transaction_end = reader.position;
        const auto bytes = reader.data.subspan(start, transaction_end - start);
        transaction_hash = consensus::keccak256(bytes);
        return TemplateError::none;
    }

    std::uint8_t rct_type = 0;
    error = read_u8(reader, rct_type);
    if (error != TemplateError::none) return error;
    if (rct_type != 0) return TemplateError::unsupported_transaction_layout;
    transaction_end = reader.position;

    const auto prefix = reader.data.subspan(start, prefix_end - start);
    const auto base = reader.data.subspan(prefix_end, transaction_end - prefix_end);
    std::array<Hash32, 3> hashes{};
    hashes[0] = consensus::keccak256(prefix);
    hashes[1] = consensus::keccak256(base);
    hashes[2].fill(0);
    std::array<std::uint8_t, 96> concatenated{};
    for (std::size_t i = 0; i < 3; ++i)
        std::copy(hashes[i].begin(), hashes[i].end(),
                  concatenated.begin() + static_cast<std::ptrdiff_t>(i * 32));
    transaction_hash = consensus::keccak256(concatenated);
    return TemplateError::none;
}

void append_varint(Bytes& out, std::uint64_t value) {
    do {
        auto byte = static_cast<std::uint8_t>(value & 0x7fu);
        value >>= 7;
        out.push_back(static_cast<std::uint8_t>(byte | (value ? 0x80u : 0u)));
    } while (value != 0);
}

} // namespace

TemplateParseResult parse_block_template(std::span<const std::uint8_t> blob) {
    if (blob.empty()) return {TemplateError::input_empty, {}};
    if (blob.size() > max_block_template_bytes) return {TemplateError::input_too_large, {}};

    Reader reader{blob};
    ParsedBlockTemplate parsed;
    parsed.original_blob.assign(blob.begin(), blob.end());

    std::uint64_t major = 0;
    auto error = read_varint(reader, 8, major);
    if (error != TemplateError::none) return {error, {}};
    if (major != 10 && major != 11) return {TemplateError::unsupported_version, {}};
    parsed.header.major_version = static_cast<std::uint8_t>(major);

    std::uint64_t minor = 0;
    error = read_varint(reader, 8, minor);
    if (error != TemplateError::none) return {error, {}};
    parsed.header.minor_version = static_cast<std::uint8_t>(minor);

    error = read_varint(reader, 64, parsed.header.timestamp);
    if (error != TemplateError::none) return {error, {}};

    parsed.header.previous_hash = read_hash(reader, error);
    if (error != TemplateError::none) return {error, {}};

    if (parsed.header.major_version >= 11) {
        std::span<const std::uint8_t> nonce_bytes;
        error = read_raw(reader, 8, nonce_bytes);
        if (error != TemplateError::none) return {error, {}};
        parsed.header.nonce8 = load_le(nonce_bytes);
    }

    {
        std::span<const std::uint8_t> nonce_bytes;
        error = read_raw(reader, 4, nonce_bytes);
        if (error != TemplateError::none) return {error, {}};
        parsed.header.search_nonce = static_cast<std::uint32_t>(load_le(nonce_bytes));
    }

    if (parsed.header.major_version >= 10) {
        std::span<const std::uint8_t> cycle_bytes;
        error = read_raw(reader, 128, cycle_bytes);
        if (error != TemplateError::none) return {error, {}};
        for (std::size_t i = 0; i < parsed.header.proof.size(); ++i)
            parsed.header.proof[i] =
                static_cast<std::uint32_t>(load_le(cycle_bytes.subspan(i * 4, 4)));
    }

    if (parsed.header.major_version != 11)
        return {TemplateError::unsupported_template_version, {}};

    const std::size_t body_start = reader.position;
    std::size_t prefix_end = 0;
    std::size_t transaction_end = 0;
    error = read_transaction(reader, parsed.coinbase_height,
                             parsed.miner_tx_unlock_time, prefix_end,
                             transaction_end, parsed.miner_tx_hash);
    if (error != TemplateError::none) return {error, {}};
    (void)prefix_end;
    (void)transaction_end;
    parsed.miner_tx.assign(blob.begin() + static_cast<std::ptrdiff_t>(body_start),
                           blob.begin() + static_cast<std::ptrdiff_t>(reader.position));

    std::uint64_t tx_hash_count = 0;
    error = read_varint(reader, 64, tx_hash_count);
    if (error != TemplateError::none) return {error, {}};
    if (tx_hash_count > max_template_tx_hashes)
        return {TemplateError::transaction_count_exceeded, {}};
    if (tx_hash_count > reader.remaining() / 32)
        return {TemplateError::truncated, {}};
    parsed.tx_hashes.resize(static_cast<std::size_t>(tx_hash_count));
    for (auto& hash : parsed.tx_hashes) {
        hash = read_hash(reader, error);
        if (error != TemplateError::none) return {error, {}};
    }
    if (reader.position != blob.size()) return {TemplateError::trailing_data, {}};

    parsed.body.assign(blob.begin() + static_cast<std::ptrdiff_t>(body_start), blob.end());

    std::vector<Hash32> tree_inputs;
    tree_inputs.reserve(parsed.tx_hashes.size() + 1);
    tree_inputs.push_back(parsed.miner_tx_hash);
    for (const auto& hash : parsed.tx_hashes) tree_inputs.push_back(hash);
    parsed.transaction_tree_root = consensus::tree_hash(tree_inputs);

    tst::c29s::Header header{};
    header.major = parsed.header.major_version;
    header.minor = parsed.header.minor_version;
    header.timestamp = parsed.header.timestamp;
    header.previous = parsed.header.previous_hash;
    header.nonce8 = parsed.header.nonce8;
    parsed.hashing_blob = tst::c29s::hashing_blob(
        header, parsed.transaction_tree_root, parsed.transaction_count());

    return {TemplateError::none, std::move(parsed)};
}

TemplateBindingResult bind_template_consistency(const ParsedBlockTemplate& parsed,
                                                std::span<const std::uint8_t> provided_hashing_blob,
                                                const TemplateMetadata& metadata) {
    if (parsed.header.major_version != 11)
        return {TemplateError::unsupported_template_version, {}};
    if (metadata.network_difficulty.is_zero())
        return {TemplateError::zero_network_difficulty, {}};
    if (metadata.height != parsed.coinbase_height)
        return {TemplateError::metadata_height_mismatch, {}};
    if (metadata.previous_hash != parsed.header.previous_hash)
        return {TemplateError::metadata_previous_hash_mismatch, {}};
    if (provided_hashing_blob.empty())
        return {TemplateError::hashing_blob_mismatch, {}};
    if (provided_hashing_blob.size() != parsed.hashing_blob.size() ||
        !std::equal(provided_hashing_blob.begin(), provided_hashing_blob.end(),
                    parsed.hashing_blob.begin()))
        return {TemplateError::hashing_blob_mismatch, {}};

    if (provided_hashing_blob.size() <= nonce8_bytes)
        return {TemplateError::invalid_pre_pow_prefix, {}};
    const auto nonce_offset = provided_hashing_blob.size() - nonce8_bytes;
    if (load_le(provided_hashing_blob.subspan(nonce_offset, nonce8_bytes)) !=
        parsed.header.nonce8)
        return {TemplateError::template_nonce8_mismatch, {}};
    if (nonce_offset > max_pre_pow_prefix_bytes)
        return {TemplateError::invalid_pre_pow_prefix, {}};

    TemplateBinding binding;
    binding.hashing_blob.assign(provided_hashing_blob.begin(), provided_hashing_blob.end());
    binding.pre_pow_prefix.assign(provided_hashing_blob.begin(),
                                  provided_hashing_blob.begin() +
                                      static_cast<std::ptrdiff_t>(nonce_offset));
    return {TemplateError::none, std::move(binding)};
}

BlockBuildResult build_block_candidate(const ParsedBlockTemplate& parsed,
                                       std::uint64_t assigned_nonce8,
                                       std::uint32_t search_nonce,
                                       const ProofEdges& proof,
                                       std::span<const std::uint8_t> expected_pre_pow) {
    if (parsed.header.major_version != 11)
        return {TemplateError::unsupported_template_version, {}};

    for (const auto edge : proof)
        if (edge > swap_edge_mask)
            return {TemplateError::invalid_proof_encoding, {}};

    tst::c29s::Header header{};
    header.major = parsed.header.major_version;
    header.minor = parsed.header.minor_version;
    header.timestamp = parsed.header.timestamp;
    header.previous = parsed.header.previous_hash;
    header.nonce8 = assigned_nonce8;

    const auto hashing_blob = tst::c29s::hashing_blob(
        header, parsed.transaction_tree_root, parsed.transaction_count());
    if (expected_pre_pow.size() != hashing_blob.size() ||
        !std::equal(expected_pre_pow.begin(), expected_pre_pow.end(), hashing_blob.begin()))
        return {TemplateError::pre_pow_mismatch, {}};

    Bytes header_bytes;
    try {
        header_bytes = tst::c29s::serialize_block_header(
            header, search_nonce, std::span<const std::uint32_t>(proof.data(), proof.size()));
    } catch (const std::invalid_argument&) {
        return {TemplateError::invalid_proof_encoding, {}};
    }

    BlockBuildResult result;
    result.value.serialized_block = std::move(header_bytes);
    result.value.serialized_block.insert(result.value.serialized_block.end(),
                                         parsed.body.begin(), parsed.body.end());
    result.value.hashing_blob = hashing_blob;
    result.value.cycle_digest = tst::c29s::cycle_hash(
        std::span<const std::uint32_t>(proof.data(), proof.size()));
    result.value.pow_hash = tst::c29s::node_hash(result.value.cycle_digest);

    Bytes block_hash_input;
    append_varint(block_hash_input, static_cast<std::uint64_t>(hashing_blob.size()));
    block_hash_input.insert(block_hash_input.end(), hashing_blob.begin(), hashing_blob.end());
    result.value.block_hash = consensus::keccak256(block_hash_input);
    result.error = TemplateError::none;
    return result;
}

std::string_view describe(TemplateError error) noexcept {
    switch (error) {
    case TemplateError::none: return "ok";
    case TemplateError::input_empty: return "block template input is empty";
    case TemplateError::input_too_large: return "block template exceeds size bound";
    case TemplateError::truncated: return "truncated block template serialization";
    case TemplateError::varint_overflow: return "varint overflow";
    case TemplateError::varint_noncanonical: return "noncanonical varint";
    case TemplateError::unsupported_version: return "unsupported block header version";
    case TemplateError::unsupported_template_version:
        return "unsupported live block template version";
    case TemplateError::unsupported_transaction_version:
        return "unsupported transaction version";
    case TemplateError::unsupported_transaction_layout:
        return "unsupported transaction layout";
    case TemplateError::malformed_transaction: return "malformed transaction";
    case TemplateError::malformed_coinbase: return "malformed coinbase transaction";
    case TemplateError::transaction_count_exceeded:
        return "transaction count exceeds parser bound";
    case TemplateError::trailing_data: return "trailing bytes after block template";
    case TemplateError::metadata_height_mismatch:
        return "template metadata height mismatch";
    case TemplateError::metadata_previous_hash_mismatch:
        return "template metadata previous hash mismatch";
    case TemplateError::zero_network_difficulty: return "zero network difficulty";
    case TemplateError::hashing_blob_mismatch:
        return "hashing blob inconsistent with full block template";
    case TemplateError::invalid_pre_pow_prefix: return "invalid pre_pow prefix";
    case TemplateError::template_nonce8_mismatch:
        return "hashing blob template nonce8 mismatch";
    case TemplateError::invalid_proof_encoding: return "invalid proof encoding";
    case TemplateError::pre_pow_mismatch: return "assigned pre_pow does not match template";
    case TemplateError::binding_mismatch: return "job/template binding mismatch";
    case TemplateError::invalid_template_id: return "invalid template identifier";
    case TemplateError::invalid_template_content: return "invalid template snapshot content";
    }
    return "unknown template error";
}

} // namespace tst::micropool
