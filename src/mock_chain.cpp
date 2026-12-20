// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Swap MicroPool contributors
#include "tst/micropool/mock_chain.hpp"

#include "tst/micropool/block_template.hpp"
#include "tst/micropool/candidate_admission.hpp"
#include "tst/micropool/consensus/keccak.hpp"

#include <algorithm>
#include <cstring>

namespace tst::micropool {
namespace {

Hash32 synthetic_hash(std::uint64_t height, std::uint64_t seed,
                      const Hash32& previous) {
    Bytes input;
    input.reserve(32);
    const char tag[] = "mp005-mock-chain";
    input.insert(input.end(), reinterpret_cast<const std::uint8_t*>(tag),
                 reinterpret_cast<const std::uint8_t*>(tag) + sizeof(tag) - 1);
    for (unsigned shift = 0; shift < 64; shift += 8) {
        input.push_back(static_cast<std::uint8_t>((height >> shift) & 0xffu));
        input.push_back(static_cast<std::uint8_t>((seed >> shift) & 0xffu));
    }
    input.insert(input.end(), previous.begin(), previous.end());
    return consensus::keccak256(input);
}

void rebuild_ordered(MockChain& chain, std::uint64_t top_height,
                     const std::map<std::uint64_t, MockChainBlock>& canonical,
                     std::vector<MockChainBlock>& out) {
    (void)chain;
    out.clear();
    for (const auto& [height, block] : canonical) {
        if (height <= top_height) out.push_back(block);
    }
}

} // namespace

std::string_view describe(MockChainSubmitResult result) noexcept {
    switch (result) {
    case MockChainSubmitResult::accepted: return "accepted";
    case MockChainSubmitResult::duplicate: return "duplicate";
    case MockChainSubmitResult::rejected_stale_parent: return "rejected_stale_parent";
    case MockChainSubmitResult::rejected_invalid_block: return "rejected_invalid_block";
    case MockChainSubmitResult::rejected_unexpected_fixture:
        return "rejected_unexpected_fixture";
    }
    return "rejected_invalid_block";
}

MockChain::MockChain(std::uint64_t next_height, const Hash32& top_hash,
                     UInt128 difficulty) {
    if (next_height == 0) next_height = 1;
    top_height_ = next_height - 1;
    anchor_height_ = top_height_;
    anchor_hash_ = top_hash;
    has_anchor_ = true;
    status_.chain_height = next_height;
    status_.target_height = next_height;
    status_.top_hash = top_hash;
    status_.difficulty = difficulty;
    status_.chain_time_seconds = 1797116540;
    MockChainBlock anchor;
    anchor.height = anchor_height_;
    anchor.hash = top_hash;
    anchor.previous_hash.fill(0);
    canonical_[anchor_height_] = anchor;
    rebuild_ordered(*this, top_height_, canonical_, canonical_ordered_);
}

Hash32 MockChain::top_hash() const noexcept {
    const auto it = canonical_.find(top_height_);
    if (it != canonical_.end()) return it->second.hash;
    return status_.top_hash;
}

void MockChain::set_difficulty(const UInt128& difficulty) noexcept {
    status_.difficulty = difficulty;
}

void MockChain::set_status_height_and_top(std::uint64_t next_height,
                                          const Hash32& top_hash) {
    if (next_height == 0) next_height = 1;
    const auto new_top = next_height - 1;
    canonical_.erase(canonical_.upper_bound(new_top), canonical_.end());
    if (canonical_.find(new_top) == canonical_.end()) {
        MockChainBlock block;
        block.height = new_top;
        block.hash = top_hash;
        block.previous_hash = new_top == 0 ? Hash32{} : (canonical_.count(new_top - 1)
            ? canonical_.at(new_top - 1).hash : Hash32{});
        canonical_[new_top] = block;
    } else {
        canonical_[new_top].hash = top_hash;
    }
    top_height_ = new_top;
    status_.chain_height = next_height;
    status_.top_hash = top_hash;
    rebuild_ordered(*this, top_height_, canonical_, canonical_ordered_);
}

MockChainSubmitResult MockChain::submit_block_bytes(
    const std::vector<std::uint8_t>& block_bytes,
    const std::optional<std::vector<std::uint8_t>>& expected_block_bytes,
    const std::optional<Hash32>& expected_block_hash) {
    if (expected_block_bytes &&
        (expected_block_bytes->size() != block_bytes.size() ||
         !std::equal(expected_block_bytes->begin(), expected_block_bytes->end(),
                     block_bytes.begin())))
        return MockChainSubmitResult::rejected_unexpected_fixture;
    const auto parsed = parse_block_template(block_bytes);
    if (!parsed) return MockChainSubmitResult::rejected_invalid_block;
    if (!swap_coinbase_unlock_time_consensus_valid(
            parsed.value.coinbase_height, parsed.value.miner_tx_unlock_time))
        return MockChainSubmitResult::rejected_invalid_block;
    const Hash32 canonical =
        compute_canonical_block_hash(parsed.value.hashing_blob);
    if (expected_block_hash && canonical != *expected_block_hash)
        return MockChainSubmitResult::rejected_unexpected_fixture;
    const auto height = parsed.value.coinbase_height;
    const Hash32 prev = parsed.value.header.previous_hash;
    if (const auto it = canonical_.find(height);
        it != canonical_.end() && it->second.hash == canonical)
        return MockChainSubmitResult::duplicate;
    if (alternative_.count(canonical))
        return MockChainSubmitResult::duplicate;
    if (height != chain_height() || prev != top_hash())
        return MockChainSubmitResult::rejected_stale_parent;
    MockChainBlock block;
    block.height = height;
    block.hash = canonical;
    block.previous_hash = prev;
    block.unlock_time = parsed.value.miner_tx_unlock_time;
    canonical_[height] = block;
    top_height_ = height;
    status_.chain_height = height + 1;
    status_.top_hash = canonical;
    ++status_.chain_time_seconds;
    rebuild_ordered(*this, top_height_, canonical_, canonical_ordered_);
    return MockChainSubmitResult::accepted;
}

void MockChain::add_alternative_block(const MockChainBlock& block) {
    alternative_[block.hash] = block;
    alternative_by_height_[block.height] = block;
}

std::vector<MockChainBlock> MockChain::advance_synthetic_blocks(
    std::uint64_t count, std::uint64_t seed) {
    std::vector<MockChainBlock> out;
    out.reserve(static_cast<std::size_t>(std::min<std::uint64_t>(count, 4096)));
    for (std::uint64_t i = 0; i < count; ++i) {
        MockChainBlock block;
        block.height = top_height_ + 1;
        block.previous_hash = top_hash();
        block.hash = synthetic_hash(block.height, seed + i, block.previous_hash);
        block.unlock_time = block.height + swap_coinbase_unlock_window;
        block.synthetic = true;
        canonical_[block.height] = block;
        top_height_ = block.height;
        status_.chain_height = block.height + 1;
        status_.top_hash = block.hash;
        ++status_.chain_time_seconds;
        out.push_back(block);
    }
    rebuild_ordered(*this, top_height_, canonical_, canonical_ordered_);
    return out;
}

void MockChain::reorganize_from(std::uint64_t fork_height,
                                const std::vector<Hash32>& new_block_hashes) {
    // Move old canonical blocks at or above fork_height to the alternative set.
    for (auto it = canonical_.lower_bound(fork_height); it != canonical_.end();) {
        if (it->first < anchor_height_) {
            ++it;
            continue;
        }
        alternative_[it->second.hash] = it->second;
        alternative_by_height_[it->second.height] = it->second;
        it = canonical_.erase(it);
    }
    Hash32 prev{};
    if (fork_height == 0) {
        prev.fill(0);
    } else if (const auto it = canonical_.find(fork_height - 1); it != canonical_.end()) {
        prev = it->second.hash;
    } else {
        prev = anchor_hash_;
    }
    std::uint64_t height = fork_height;
    for (const auto& hash : new_block_hashes) {
        MockChainBlock block;
        block.height = height;
        block.hash = hash;
        block.previous_hash = prev;
        block.unlock_time = height + swap_coinbase_unlock_window;
        alternative_.erase(hash);
        canonical_[height] = block;
        prev = hash;
        ++height;
    }
    if (new_block_hashes.empty()) {
        top_height_ = fork_height == 0 ? 0 : fork_height - 1;
        if (canonical_.empty()) {
            MockChainBlock anchor;
            anchor.height = top_height_;
            anchor.hash = anchor_hash_;
            canonical_[anchor.height] = anchor;
        }
    } else {
        top_height_ = height - 1;
    }
    status_.chain_height = top_height_ + 1;
    status_.top_hash = top_hash();
    rebuild_ordered(*this, top_height_, canonical_, canonical_ordered_);
}

bool MockChain::restore_alternative_block(const Hash32& block_hash) {
    const auto it = alternative_.find(block_hash);
    if (it == alternative_.end()) return false;
    const MockChainBlock block = it->second;
    if (block.height == 0) return false;
    const auto prev_it = canonical_.find(block.height - 1);
    if (prev_it == canonical_.end() || prev_it->second.hash != block.previous_hash)
        return false;
    reorganize_from(block.height, {block_hash});
    return true;
}

MockChainHeaderLookup MockChain::find_header_by_hash(const Hash32& hash) const {
    MockChainHeaderLookup out;
    for (const auto& [height, block] : canonical_) {
        if (height <= top_height_ && block.hash == hash) {
            out.found = true;
            out.orphan_status = false;
            out.block = block;
            out.depth = chain_height() > height ? chain_height() - height - 1 : 0;
            return out;
        }
    }
    const auto alt = alternative_.find(hash);
    if (alt != alternative_.end()) {
        out.found = true;
        out.orphan_status = true;
        out.block = alt->second;
        out.depth = chain_height() > alt->second.height
                        ? chain_height() - alt->second.height - 1
                        : 0;
    }
    return out;
}

MockChainHeaderLookup MockChain::find_header_by_height(std::uint64_t height) const {
    MockChainHeaderLookup out;
    const auto it = canonical_.find(height);
    if (it == canonical_.end() || height > top_height_) return out;
    out.found = true;
    out.orphan_status = false;
    out.block = it->second;
    out.depth = chain_height() > height ? chain_height() - height - 1 : 0;
    return out;
}

bool MockChain::is_canonical(const Hash32& hash, std::uint64_t height) const {
    const auto it = canonical_.find(height);
    return it != canonical_.end() && height <= top_height_ && it->second.hash == hash;
}

std::uint64_t MockChain::confirmations_for(const Hash32& hash,
                                           std::uint64_t height) const {
    if (!is_canonical(hash, height)) return 0;
    return chain_height() - height;
}

bool MockChain::is_matured(const Hash32& hash, std::uint64_t height,
                           std::uint64_t unlock_time) const {
    if (!is_canonical(hash, height)) return false;
    return swap_tx_spendtime_unlocked(unlock_time, chain_height(),
                                      status_.chain_time_seconds);
}

} // namespace tst::micropool
