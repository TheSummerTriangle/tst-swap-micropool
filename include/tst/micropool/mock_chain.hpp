// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Swap MicroPool contributors
#pragma once

#include "tst/micropool/chain_rules.hpp"
#include "tst/micropool/integer.hpp"
#include "tst/micropool/types.hpp"

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace tst::micropool {

// Isolated deterministic mock Swap chain used only by loopback mock RPC
// services, tests and development observations. It is not a live node or a
// consensus engine; block acceptance still relies on separately verified
// historical fixture bytes/identities supplied by tests.
struct MockChainBlock {
    std::uint64_t height = 0;
    Hash32 hash{};
    Hash32 previous_hash{};
    std::uint64_t unlock_time = 0;
    bool synthetic = false;
};

struct MockChainStatus {
    std::uint64_t chain_height = 0; // next block height / get_info.height
    std::uint64_t target_height = 0;
    Hash32 top_hash{};
    UInt128 difficulty{};
    bool offline = false;
    bool untrusted = false;
    std::uint64_t outgoing_connections_count = 4;
    std::uint64_t incoming_connections_count = 0;
    std::string nettype = "mainnet";
    std::uint64_t chain_time_seconds = 0;
};

struct MockChainHeaderLookup {
    bool found = false;
    bool orphan_status = false;
    MockChainBlock block{};
    std::uint64_t depth = 0;
};

enum class MockChainSubmitResult : std::uint8_t {
    accepted,
    duplicate,
    rejected_stale_parent,
    rejected_invalid_block,
    rejected_unexpected_fixture,
};

std::string_view describe(MockChainSubmitResult result) noexcept;

class MockChain {
public:
    // next_height matches get_info.height semantics: the canonical tip is at
    // next_height - 1 with top_hash (for a historical fixture this is the
    // fixture's previous_hash).
    MockChain(std::uint64_t next_height, const Hash32& top_hash,
              UInt128 difficulty = UInt128::from_u64(2));

    std::uint64_t chain_height() const noexcept { return top_height_ + 1; }
    std::uint64_t top_height() const noexcept { return top_height_; }
    Hash32 top_hash() const noexcept;
    const MockChainStatus& status() const noexcept { return status_; }
    MockChainStatus& mutable_status() noexcept { return status_; }

    void set_difficulty(const UInt128& difficulty) noexcept;
    void set_offline(bool offline) noexcept { status_.offline = offline; }
    void set_untrusted(bool untrusted) noexcept { status_.untrusted = untrusted; }
    void set_target_height(std::uint64_t target_height) noexcept {
        status_.target_height = target_height;
    }
    void set_status_height_and_top(std::uint64_t next_height,
                                   const Hash32& top_hash);

    // Independently parses the submitted block bytes (version-11 header/body),
    // computes its canonical block hash from the parsed hashing blob, checks
    // the official coinbase unlock-time rule and optional expected fixture
    // bytes/hash, then advances the canonical chain when the parent matches.
    MockChainSubmitResult submit_block_bytes(
        const std::vector<std::uint8_t>& block_bytes,
        const std::optional<std::vector<std::uint8_t>>& expected_block_bytes,
        const std::optional<Hash32>& expected_block_hash);

    // Records a block only on an alternative chain (observable by hash with
    // orphan_status=true, never canonical).
    void add_alternative_block(const MockChainBlock& block);

    // Appends synthetic canonical blocks; used for confirmation growth and
    // maturity tests without claiming physical mining or proof validity.
    std::vector<MockChainBlock> advance_synthetic_blocks(
        std::uint64_t count, std::uint64_t seed);

    // Replaces canonical entries from fork_height onward with the supplied
    // block hashes (prev pointers are chained automatically). Old canonical
    // entries >= fork_height move to the alternative set; replaced hashes are
    // removed from the alternative set. An empty vector at fork_height lowers
    // the chain to top = fork_height - 1.
    void reorganize_from(std::uint64_t fork_height,
                         const std::vector<Hash32>& new_block_hashes);

    // Restores an existing alternative block at its recorded height (used for
    // orphaned-block restoration after a reorganization).
    bool restore_alternative_block(const Hash32& block_hash);

    MockChainHeaderLookup find_header_by_hash(const Hash32& hash) const;
    MockChainHeaderLookup find_header_by_height(std::uint64_t height) const;
    bool is_canonical(const Hash32& hash, std::uint64_t height) const;
    std::uint64_t confirmations_for(const Hash32& hash, std::uint64_t height) const;
    bool is_matured(const Hash32& hash, std::uint64_t height,
                    std::uint64_t unlock_time) const;

    const std::vector<MockChainBlock>& canonical_chain() const noexcept {
        return canonical_ordered_;
    }
    const std::map<Hash32, MockChainBlock>& alternative_blocks() const noexcept {
        return alternative_;
    }

private:
    std::uint64_t top_height_ = 0;
    MockChainStatus status_{};
    std::map<std::uint64_t, MockChainBlock> canonical_;
    std::map<std::uint64_t, MockChainBlock> alternative_by_height_;
    std::map<Hash32, MockChainBlock> alternative_;
    std::vector<MockChainBlock> canonical_ordered_;
    Hash32 anchor_hash_{};
    std::uint64_t anchor_height_ = 0;
    bool has_anchor_ = false;
};

} // namespace tst::micropool
