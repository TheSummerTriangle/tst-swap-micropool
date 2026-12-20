// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Swap MicroPool contributors
// MP-008C: independent re-verification of proofs a MicroPool accepted, using
// the unmodified official Swap v3.4.1 Cuckaroo29S verifier and difficulty
// check (tests/oracle). Test tooling only; it is not linked into the server.
//
// stdin, one proof per line:  <pre_pow hex> <nonce> <edge0> ... <edge31>
// argv[1]: difficulty (decimal uint64)
// stdout per line: <verify rc> <node-form digest hex> <meets difficulty 0|1>
// rc 0 means the official verifier accepted the 32-edge cycle.
#include "oracle.hpp"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <sstream>
#include <string>

namespace {
oracle::Bytes from_hex(const std::string& hex) {
    oracle::Bytes out;
    for (std::size_t i = 0; i + 1 < hex.size(); i += 2)
        out.push_back(static_cast<std::uint8_t>(std::stoul(hex.substr(i, 2), nullptr, 16)));
    return out;
}
} // namespace

int main(int argc, char** argv) {
    const std::uint64_t difficulty = argc > 1 ? std::strtoull(argv[1], nullptr, 10) : 1;
    std::string line;
    while (std::getline(std::cin, line)) {
        std::istringstream in(line);
        std::string pre_pow_hex;
        std::uint32_t nonce = 0;
        oracle::Proof proof{};
        if (!(in >> pre_pow_hex >> nonce)) continue;
        for (auto& edge : proof) in >> edge;
        oracle::Hash digest{};
        const int rc = oracle::verify(from_hex(pre_pow_hex), nonce, proof, digest);
        // oracle::verify yields the node-form hash (what the node feeds to
        // check_hash); oracle::difficulty64 takes the raw cycle digest and
        // reverses it itself (see consensus_tests), so undo that reversal.
        oracle::Hash raw{};
        std::copy(digest.rbegin(), digest.rend(), raw.begin());
        std::printf("%d ", rc);
        for (auto byte : digest) std::printf("%02x", byte);
        std::printf(" %d\n", oracle::difficulty64(raw, difficulty) ? 1 : 0);
    }
    return 0;
}
