// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Swap MicroPool contributors
//
// MP-008B: replay of responses CAPTURED FROM A REAL official Swap v3.4.1
// daemon (commit 0e0cad7ed34420fb7132f1f100d0d42ddd6f1b6e, built offline, run
// as `swapd --regtest --offline` / `--testnet` in an isolated loopback-only
// container). Unlike live_isolated_wire_tests.cpp (MP-008A, source-derived
// bytes) every fixture here is the verbatim HTTP response the daemon wrote,
// headers included. Provenance, request bytes and SHA-256 values:
// tests/fixtures/swapd-v3.4.1/README.md.
#include "oracle.hpp"
#include "test_support.hpp"
#include "tst/micropool/daemon_http.hpp"
#include "tst/micropool/daemon_rpc.hpp"
#include "tst/micropool/jobs.hpp"

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

using namespace tst::micropool;

namespace {

std::vector<std::uint8_t> read_file(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) throw std::runtime_error("cannot read fixture " + path.string());
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

struct Captured {
    HttpResponse http;
    std::string body;
};

Captured load_response(const std::filesystem::path& dir, const std::string& name) {
    const auto raw = read_file(dir / name);
    const auto parsed = parse_http_response(raw, HttpLimits{});
    if (!parsed)
        throw std::runtime_error("fixture " + name + " is not a valid HTTP response: " +
                                 parsed.detail);
    Captured out;
    out.http = parsed.value;
    out.body.assign(parsed.value.body.begin(), parsed.value.body.end());
    return out;
}

std::string request_params_wallet(const std::filesystem::path& dir, const std::string& name) {
    const auto raw = read_file(dir / name);
    const std::string text(raw.begin(), raw.end());
    const std::string key = "\"wallet_address\":\"";
    const auto at = text.find(key);
    if (at == std::string::npos) throw std::runtime_error("no wallet_address in " + name);
    const auto begin = at + key.size();
    return text.substr(begin, text.find('"', begin) - begin);
}

GetBlockTemplateRequestParams template_request(const std::filesystem::path& dir,
                                               const std::string& request_name,
                                               std::uint64_t reserve) {
    GetBlockTemplateRequestParams params;
    params.reserve_size = reserve;
    params.wallet_address = request_params_wallet(dir, request_name);
    return params;
}

const DaemonRpcLimits limits{};

std::string hash_hex(const Hash32& hash) {
    static const char digits[] = "0123456789abcdef";
    std::string out;
    for (const auto byte : hash) {
        out.push_back(digits[byte >> 4]);
        out.push_back(digits[byte & 0x0f]);
    }
    return out;
}

// Transaction ids of a captured get_transaction_pool reply (legacy route,
// bare JSON body: `"id_hash": "<64 hex>"` once per transaction).
std::vector<std::string> pool_tx_ids(const std::filesystem::path& dir, const std::string& name) {
    const auto captured = load_response(dir, name);
    std::vector<std::string> ids;
    const std::string key = "\"id_hash\": \"";
    // spent_key_images entries also use id_hash (a key image); transaction
    // entries are the ones followed by "kept_by_block". Take the objects
    // inside the "transactions" array only.
    const auto start = captured.body.find("\"transactions\"");
    if (start == std::string::npos) return ids;
    for (auto at = captured.body.find(key, start); at != std::string::npos;
         at = captured.body.find(key, at + key.size())) {
        const auto begin = at + key.size();
        ids.push_back(captured.body.substr(begin, 64));
    }
    return ids;
}

void check_template(mp_test::Runner& test, const std::filesystem::path& dir,
                    const std::string& response, const std::string& request,
                    std::uint64_t height, const UInt128& difficulty,
                    const std::vector<std::string>* expected_tx_hashes = nullptr) {
    const auto captured = load_response(dir, response);
    MP_EQ(test, captured.http.head.status_code, 200);
    GetBlockTemplateResult result;
    const auto outcome = parse_get_block_template_response(
        captured.body, "0", template_request(dir, request, 8), limits, result);
    MP_CHECK(test, bool(outcome));
    if (!outcome) {
        std::cerr << response << ": " << outcome.detail << '\n';
        return;
    }
    MP_EQ(test, result.height, height);
    MP_CHECK(test, result.difficulty == difficulty);
    MP_CHECK(test, result.snapshot && result.snapshot->validated());
    if (result.snapshot) {
        const auto* full = result.snapshot->full_template();
        MP_CHECK(test, full != nullptr);
        if (full) {
            // A genuine v11 coinbase-only template: one transaction (the
            // miner tx), no extra hashes, canonical tree root == miner hash.
            MP_EQ(test, full->header.major_version, 11u);
            const std::size_t extra = expected_tx_hashes ? expected_tx_hashes->size() : 0u;
            MP_EQ(test, full->tx_hashes.size(), extra);
            MP_EQ(test, full->coinbase_height, height);
            if (extra == 0) {
                MP_CHECK(test, full->transaction_tree_root == full->miner_tx_hash);
            } else {
                // With extra transactions the root is a real Merkle root that
                // differs from the miner transaction hash (admission already
                // proved it equals the root inside the daemon's hashing blob).
                MP_CHECK(test, full->transaction_tree_root != full->miner_tx_hash);
            }
        }
        MP_CHECK(test, result.snapshot->network_difficulty() == difficulty);
    }
}

} // namespace

int main(int argc, char** argv) {
    mp_test::Runner test("mp-live-daemon-fixture-tests");
    try {
        if (argc < 2) throw std::invalid_argument("expected fixture directory");
        const std::filesystem::path dir = argv[1];

        // 1. get_info from a real regtest daemon. The strict parser accepts
        // the genuine field set and reports the facts the bridge relies on.
        {
            const auto captured = load_response(dir, "get_info.regtest-d10.response.http");
            MP_EQ(test, captured.http.head.status_code, 200);
            GetInfoResult info;
            const auto outcome = parse_get_info_response(captured.body, "0", limits, info);
            MP_CHECK(test, bool(outcome));
            MP_EQ_STRING(test, info.nettype, "fakechain");
            MP_CHECK(test, info.offline);
            MP_CHECK(test, !info.mainnet && !info.testnet && !info.stagenet);
            MP_EQ(test, info.height, 1u);
            MP_EQ(test, info.target_height, 0u);
            MP_CHECK(test, info.difficulty == UInt128::from_u64(10));
            // The daemon's self-reported version is NOT the release tag: the
            // v3.4.1 source tree still embeds "3.4.0" (src/version.cpp.in).
            MP_EQ_STRING(test, info.version, "3.4.0-release");
        }
        // A real testnet daemon without peers: not offline, target_height 0.
        {
            const auto captured =
                load_response(dir, "get_info.testnet-no-peers.response.http");
            GetInfoResult info;
            MP_CHECK(test, bool(parse_get_info_response(captured.body, "0", limits, info)));
            MP_EQ_STRING(test, info.nettype, "testnet");
            MP_CHECK(test, info.testnet && !info.offline);
            MP_EQ(test, info.target_height, 0u);
        }

        // 2. A genuine coinbase-only v11 template at difficulty 10. Admission
        // inside the parser re-derives the hashing blob and tree root and
        // compares them with the bytes the daemon produced.
        check_template(test, dir, "getblocktemplate.regtest-d10-h1.response.http",
                       "getblocktemplate.regtest-d10-h1.request.http", 1,
                       UInt128::from_u64(10));

        // 3. Genuine 128-bit network difficulty. The daemon accepts
        // --fixed-difficulty as a uint128 and serializes the low word,
        // difficulty_top64 and wide_difficulty itself.
        {
            UInt128 two64p7{};
            two64p7.words = {7u, 0u, 1u, 0u}; // 2^64 + 7 (little-endian 32-bit words)
            check_template(test, dir, "getblocktemplate.wide-2p64p7.response.http",
                           "getblocktemplate.wide-2p64p7.request.http", 1, two64p7);
            UInt128 two100{};
            two100.words = {0u, 0u, 0u, 1u << 4}; // 2^100: low 64 bits ZERO, top64 = 2^36
            check_template(test, dir, "getblocktemplate.wide-2p100.response.http",
                           "getblocktemplate.wide-2p100.request.http", 1, two100);
            UInt128 max128{};
            max128.words = {0xffffffffu, 0xffffffffu, 0xffffffffu, 0xffffffffu};
            check_template(test, dir, "getblocktemplate.wide-max128.response.http",
                           "getblocktemplate.wide-max128.request.http", 1, max128);
        }

        // 4. Genesis header from the real daemon.
        {
            const auto captured =
                load_response(dir, "getblockheaderbyheight.genesis.response.http");
            BlockHeaderResult header;
            const auto outcome = parse_get_block_header_response(captured.body, "0", limits, header);
            MP_CHECK(test, bool(outcome));
            if (!outcome) std::cerr << "genesis header: " << outcome.detail << '\n';
            MP_EQ(test, header.height, 0u);
            MP_CHECK(test, !header.orphan_status);
        }

        // 5. The daemon's real error replies are classified as documented.
        {
            struct Case { const char* file; std::int64_t code; RpcError expect; };
            const Case cases[] = {
                {"error.getblocktemplate.bad-address-minus4.response.http", -4, RpcError::rpc_error},
                {"error.getblocktemplate.subaddress-minus12.response.http", -12, RpcError::rpc_error},
                {"error.getblocktemplate.reserve-size-minus3.response.http", -3, RpcError::rpc_error},
                // MP-008A G-3: not-ready is a JSON-RPC error -9, not status BUSY.
                {"error.getblocktemplate.core-busy-minus9.response.http", -9, RpcError::node_busy},
            };
            for (const auto& item : cases) {
                const auto captured = load_response(dir, item.file);
                MP_EQ(test, captured.http.head.status_code, 200);
                GetBlockTemplateResult result;
                const auto outcome = parse_get_block_template_response(
                    captured.body, "0",
                    template_request(dir, "getblocktemplate.regtest-d10-h1.request.http", 8),
                    limits, result);
                MP_CHECK(test, !outcome);
                MP_CHECK(test, outcome.error == item.expect);
                MP_EQ(test, outcome.rpc_error_code, item.code);
            }
            const auto captured =
                load_response(dir, "error.getblockheaderbyheight.above-tip-minus2.response.http");
            BlockHeaderResult header;
            const auto outcome = parse_get_block_header_response(captured.body, "0", limits, header);
            MP_CHECK(test, !outcome);
            MP_EQ(test, outcome.rpc_error_code, -2);
        }

        // 6. A daemon with --rpc-login answers 401 with two digest challenges
        // and an HTML body. The HTTP layer must refuse it with the explicit
        // authentication message (MP-008A G-6), never parse the HTML as JSON.
        {
            const auto raw = read_file(dir / "error.get_info.rpc-login-401.response.http");
            const auto parsed = parse_http_response(raw, HttpLimits{});
            MP_CHECK(test, !parsed);
            MP_CHECK(test, parsed.detail.find("401") != std::string::npos);
            MP_CHECK(test, parsed.detail.find("--rpc-login") != std::string::npos);
        }
        // 7. Genuine MULTI-transaction templates. The daemon's mempool held
        // 0..3 real wallet-created transactions (ring size 11, 2570/1756-byte
        // RingCT) and the daemon itself built each template. Admission
        // re-derives the transaction tree root from [miner_tx_hash,
        // tx_hashes...] and compares it with the root inside the daemon's own
        // hashing blob, so a pass proves the parser's multi-tx tree
        // construction matches the real daemon, not only a source-derived model.
        {
            // Ground truth independent of the daemon's reply: the hashes the
            // throwaway wallet printed when it created the three transfers
            // (evidence/multitx make_pool_txs.log).
            const std::string wallet_tx1 =
                "5fba4ddc305c72d4792ea4f17e674364d2811d5a0dbd466fd66b767741ab3162";
            const std::string wallet_tx2 =
                "0c4942b7abea0e99158c37955b5d9cb62533b59233c8328ed4b6b89fdb9fc9d2";
            const std::string wallet_tx3 =
                "99b3859242f9dea5619b099d10c0ad8390d29473628be032826f5b2b217eaeac";
            const std::vector<std::vector<std::string>> wallet_sets = {
                {}, {wallet_tx1}, {wallet_tx1, wallet_tx2}, {wallet_tx1, wallet_tx2, wallet_tx3}};
            const UInt128 d1 = UInt128::from_u64(1);
            std::vector<std::string> previous_digest;
            for (std::size_t n = 0; n < wallet_sets.size(); ++n) {
                const std::string stem =
                    "getblocktemplate.regtest-d1-h74-pool" + std::to_string(n);
                std::vector<std::string> pool;
                if (n > 0)
                    pool = pool_tx_ids(dir, "get_transaction_pool.regtest-h74-pool" +
                                                std::to_string(n) + ".response.http");
                // Pool reply and wallet agree on the SET of transactions.
                MP_EQ(test, pool.size(), wallet_sets[n].size());
                for (const auto& id : wallet_sets[n]) {
                    bool found = false;
                    for (const auto& have : pool) found = found || have == id;
                    MP_CHECK(test, found);
                }
                check_template(test, dir, stem + ".response.http", stem + ".request.http", 74, d1,
                               &pool);
                // Every template really contains exactly those transactions,
                // in the daemon's own (fee-ordered, not pool-listing) order.
                const auto captured = load_response(dir, stem + ".response.http");
                GetBlockTemplateResult result;
                const auto outcome = parse_get_block_template_response(
                    captured.body, "0", template_request(dir, stem + ".request.http", 8), limits,
                    result);
                MP_CHECK(test, bool(outcome));
                const auto* full = result.snapshot ? result.snapshot->full_template() : nullptr;
                MP_CHECK(test, full != nullptr);
                if (full) {
                    MP_EQ(test, full->tx_hashes.size(), n);
                    MP_EQ(test, full->header.major_version, 11u);
                    // Official-source oracle (unmodified v3.4.1 tree-hash.c):
                    // the root and hashing blob of a REAL daemon template.
                    std::vector<Hash32> leaves{full->miner_tx_hash};
                    leaves.insert(leaves.end(), full->tx_hashes.begin(), full->tx_hashes.end());
                    MP_CHECK(test, oracle::tree_hash(leaves) == full->transaction_tree_root);
                    const tst::c29s::Header header{full->header.major_version,
                                                   full->header.minor_version,
                                                   full->header.timestamp,
                                                   full->header.previous_hash,
                                                   full->header.nonce8};
                    MP_CHECK(test, oracle::hashing_blob(header, full->transaction_tree_root,
                                                        full->transaction_count()) ==
                                       full->hashing_blob);
                    for (const auto& id : pool) {
                        bool found = false;
                        for (const auto& hash : full->tx_hashes)
                            found = found || hash_hex(hash) == id;
                        MP_CHECK(test, found);
                    }
                }
            }
            // The tip never moved while the pool grew, so each template is a
            // distinct content digest at the same height and prev hash.
            const auto empty = load_response(dir, "getblocktemplate.regtest-d1-h74-pool0.response.http");
            const auto three = load_response(dir, "getblocktemplate.regtest-d1-h74-pool3.response.http");
            GetBlockTemplateResult a, b;
            MP_CHECK(test, bool(parse_get_block_template_response(
                               empty.body, "0",
                               template_request(dir, "getblocktemplate.regtest-d1-h74-pool0.request.http", 8),
                               limits, a)));
            MP_CHECK(test, bool(parse_get_block_template_response(
                               three.body, "0",
                               template_request(dir, "getblocktemplate.regtest-d1-h74-pool3.request.http", 8),
                               limits, b)));
            MP_CHECK(test, a.snapshot && b.snapshot);
            if (a.snapshot && b.snapshot) {
                MP_CHECK(test, a.snapshot->previous_hash() == b.snapshot->previous_hash());
                MP_CHECK(test, a.snapshot->content_digest() != b.snapshot->content_digest());
            }
            // get_info at the same moment reports the matured chain.
            const auto info_http = load_response(dir, "get_info.regtest-d1-h74-pool3.response.http");
            GetInfoResult info;
            MP_CHECK(test, bool(parse_get_info_response(info_http.body, "0", limits, info)));
            MP_EQ(test, info.height, 74u);
            MP_EQ_STRING(test, info.nettype, "fakechain");
            MP_CHECK(test, info.difficulty == d1);
        }
        // 8. Real tip and parent headers (the replies the bridge's ancestry
        // check consumes) captured from the same daemon after a one-block
        // pop. Reply shape is `block_header` only (MP-008B D-3): a parser that
        // demands `block_headers` rejects every one of these.
        {
            const char* tip_hash =
                "889fad9fbfb56cb7880bada9681d2124cd7a225dc0f2f636c9d239af971efd11";
            const char* parent_hash =
                "219953faa8bc9793982f61215f51335ed8ce0855fdbea2e7d71792a38af2ec87";
            BlockHeaderResult tip, last, parent;
            MP_CHECK(test, bool(parse_get_block_header_response(
                               load_response(dir, "getblockheaderbyheight.regtest-h72-tip.response.http").body,
                               "0", limits, tip)));
            MP_CHECK(test, bool(parse_get_block_header_response(
                               load_response(dir, "get_last_block_header.regtest-h72.response.http").body,
                               "0", limits, last)));
            MP_CHECK(test, bool(parse_get_block_header_response(
                               load_response(dir, "getblockheaderbyheight.regtest-h71-parent.response.http").body,
                               "0", limits, parent)));
            MP_EQ(test, tip.height, 72u);
            MP_EQ(test, last.height, 72u);
            MP_EQ(test, parent.height, 71u);
            MP_EQ_STRING(test, tip.hash_hex, tip_hash);
            MP_EQ_STRING(test, last.hash_hex, tip_hash);
            MP_EQ_STRING(test, tip.prev_hash_hex, parent_hash);
            MP_EQ_STRING(test, parent.hash_hex, parent_hash); // chain linkage h71 -> h72
            MP_CHECK(test, tip.prev_hash == parent.hash);
            MP_CHECK(test, !tip.orphan_status && !last.orphan_status && !parent.orphan_status);
            MP_EQ(test, tip.major_version, 11u);
            MP_CHECK(test, tip.difficulty == UInt128::from_u64(1));
        }
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << error.what() << '\n';
        return 1;
    }
    return test.finish();
}
