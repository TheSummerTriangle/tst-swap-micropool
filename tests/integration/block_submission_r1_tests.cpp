// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Swap MicroPool contributors
#include "block_submission_test_support.hpp"
#include "test_support.hpp"

#include "tst/micropool/block_submission.hpp"
#include "tst/micropool/mock_chain.hpp"
#include "tst/micropool/server.hpp"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <iostream>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <vector>

using namespace tst::micropool;
using namespace mp_block_test;

namespace {

using Clock = std::chrono::steady_clock;

std::string g_fixture_dir;

FixtureData load_numbered_fixture(int height) {
    const std::string base = g_fixture_dir + "/swap-mainnet-" +
                             std::to_string(height);
    return load_fixture(base + ".txt", base + ".block");
}

bool settle_rig(AuthorizedTransportRig& rig, std::uint64_t now_ms,
                int duration_ms = 180) {
    bool got_result = false;
    const auto deadline =
        Clock::now() + std::chrono::milliseconds(duration_ms);
    while (Clock::now() < deadline) {
        auto results = rig.drain_raw();
        if (!results.empty()) {
            got_result = true;
            for (const auto& result : results)
                rig.controller().on_result(result, now_ms);
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    return got_result;
}

struct BoundaryEnv {
    std::atomic<std::uint64_t> clock_ms{1000};
    std::shared_ptr<MockChainRpcNode> node;
    std::unique_ptr<MockSwapRpcServer> rpc;
    SubmissionBoundaryBarrier barrier;
    CandidateSetup setup;
    MockSubmissionConfig config;
    std::unique_ptr<AuthorizedTransportRig> rig;

    BoundaryEnv(const FixtureData& fixture, SubmissionBoundary target,
                const char* mode = "normal")
        : node(std::make_shared<MockChainRpcNode>(make_template_fixture(fixture))),
          rpc(std::make_unique<MockSwapRpcServer>(
              [this](const MockRpcRequest& request) {
                  return node->handle(request);
              })),
          barrier(target),
          setup(fixture) {
        node->set_mode(mode);
        config = mock_config_for(rpc->port(), setup.expected_hash,
                                 [this] { return clock_ms.load(); });
        config.test_boundary_hook = barrier.hook();
        rig = std::make_unique<AuthorizedTransportRig>(setup, config);
    }

    ~BoundaryEnv() {
        if (rig) rig->transport().request_stop();
        rig.reset();
        if (rpc) rpc->stop();
    }
};

std::string correlated_line(TcpClient& client, const std::string& id) {
    const auto deadline = Clock::now() + std::chrono::seconds(4);
    while (Clock::now() < deadline) {
        const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(
            deadline - Clock::now()).count();
        if (remaining <= 0) break;
        auto read = client.read_line(static_cast<int>(remaining));
        if (!read.got) break;
        JsonDoc doc(read.line);
        const auto response_id = jstring(doc.root(), "id");
        if (response_id == std::optional<std::string>{id}) return read.line;
        if (response_id == std::optional<std::string>{"Stratum"}) continue;
    }
    throw std::runtime_error("timeout waiting for correlated response: " + id);
}

void client_login(TcpClient& client, const std::string& label) {
    client.send_all(login_request("l1", label));
    JsonDoc doc(correlated_line(client, "l1"));
    if (jstring(doc.root(), "result") != std::optional<std::string>{"ok"})
        throw std::runtime_error("client login failed");
}

struct JobRef {
    std::string id;
    std::uint64_t height = 0;
    Bytes pre_pow;
};

JobRef parse_job_ref(const std::string& line) {
    JsonDoc doc(line);
    auto* result = jfield(doc.root(), "result");
    if (!result || !yyjson_is_obj(result))
        throw std::runtime_error("missing job result: " + line);
    JobRef job;
    auto* id = jfield(result, "job_id");
    if (!id) throw std::runtime_error("missing job id");
    if (yyjson_is_str(id))
        job.id.assign(yyjson_get_str(id), yyjson_get_len(id));
    else
        job.id.assign(yyjson_get_raw(id), yyjson_get_len(id));
    const auto height = juint(result, "height");
    if (!height) throw std::runtime_error("missing job height");
    job.height = *height;
    const auto pre = jstring(result, "pre_pow");
    if (!pre) throw std::runtime_error("missing pre_pow");
    const auto decoded = decode_hex(*pre, max_pre_pow_bytes);
    if (!decoded) throw std::runtime_error("bad pre_pow");
    job.pre_pow = *decoded;
    return job;
}

JobRef request_job(TcpClient& client, const std::string& id) {
    client.send_all(job_request(id));
    return parse_job_ref(correlated_line(client, id));
}

[[maybe_unused]] JobRef read_push_job(TcpClient& client, int timeout_ms = 4000) {
    const auto deadline = Clock::now() + std::chrono::milliseconds(timeout_ms);
    while (Clock::now() < deadline) {
        const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(
            deadline - Clock::now()).count();
        if (remaining <= 0) break;
        auto read = client.read_line(static_cast<int>(remaining));
        if (!read.got) break;
        JsonDoc doc(read.line);
        if (jstring(doc.root(), "id") == std::optional<std::string>{"Stratum"})
            return parse_job_ref(read.line);
    }
    throw std::runtime_error("timeout waiting for job push");
}

std::string submit_line(TcpClient& client, const std::string& id,
                        std::uint64_t height, const std::string& job_id,
                        std::uint32_t nonce, const ProofEdges& proof) {
    client.send_all(submit_request(id, height, "\"" + job_id + "\"", nonce, proof));
    return correlated_line(client, id);
}

void expect_submit_ok(TcpClient& client, const std::string& id,
                      const JobRef& job, const FixtureData& fixture) {
    const auto line = submit_line(client, id, job.height, job.id,
                                  fixture.nonce, fixture.proof);
    JsonDoc doc(line);
    if (jstring(doc.root(), "result") != std::optional<std::string>{"ok"})
        throw std::runtime_error("submit not accepted: " + line);
}

void expect_submit_result(TcpClient& client, const std::string& id,
                          const JobRef& job, const FixtureData& fixture,
                          std::string_view expected) {
    const auto line = submit_line(client, id, job.height, job.id,
                                  fixture.nonce, fixture.proof);
    JsonDoc doc(line);
    if (jstring(doc.root(), "result") !=
        std::optional<std::string>{std::string(expected)})
        throw std::runtime_error("unexpected submit result: " + line);
}

void test_structural_mock_isolation(mp_test::Runner& test,
                                    const FixtureData& fixture) {
    // 1. Ordinary daemon-shaped service on a nondefault loopback port receives
    //    zero submitblock calls; transport uses mock-exclusive route.
    {
        std::atomic<int> ordinary_submit_calls{0};
        std::vector<std::string> paths;
        MockSwapRpcServer rpc([&](const MockRpcRequest& request) {
            if (request.path != "/json_rpc") {
                MockHttpSpec spec;
                spec.kind = MockHttpSpec::Kind::raw_response;
                spec.raw =
                    "HTTP/1.1 404 Not Found\r\nContent-Type: application/json\r\n"
                    "Content-Length: 0\r\nConnection: close\r\n\r\n";
                return spec;
            }
            if (request.method == "submitblock" ||
                request.method == "submit_block")
                ordinary_submit_calls.fetch_add(1);
            MockHttpSpec spec;
            spec.kind = MockHttpSpec::Kind::raw_response;
            spec.raw = http_response(
                200, jsonrpc_result(request.id_json,
                                    "{\"status\":\"OK\",\"untrusted\":false}"));
            return spec;
        });
        CandidateSetup setup(fixture);
        auto config = mock_config_for(rpc.port(), setup.expected_hash,
                                      [] { return std::uint64_t{1000}; });
        AuthorizedTransportRig rig(setup, std::move(config));
        rig.admit(1000);
        rig.tick(1000, setup.chain);
        const auto got = settle_rig(rig, 1000, 120);
        MP_CHECK(test, got);
        MP_EQ(test, ordinary_submit_calls.load(), 0);
        const auto requests = rpc.requests();
        MP_EQ(test, requests.size(), 1u);
        if (!requests.empty()) {
            MP_CHECK(test, requests[0].path == "/mock_submitblock");
            MP_CHECK(test, requests[0].path != "/json_rpc");
        }
        MP_EQ(test, rig.controller().metrics().cumulative.submission_attempts, 1u);
        // A 404 after complete transmission is ambiguous/unknown, never a
        // definite rejection and never retried.
        MP_CHECK(test, rig.controller().snapshots()[0].state ==
                           BlockState::unknown_outcome);
    }
    // 2. Fabricated low-level submission command is rejected without a permit.
    {
        CandidateSetup setup(fixture);
        auto config = mock_config_for(12345, setup.expected_hash);
        MockSubmissionTransport transport(config);
        SubmissionRpcCommand fabricated;
        fabricated.kind = SubmissionRpcKind::submit_block;
        fabricated.session_id = transport.session_id();
        fabricated.controller_lifetime = 1;
        fabricated.generation = 1;
        fabricated.request_id = "fabricated-1";
        fabricated.block_hex = encode_hex(fixture.block);
        fabricated.candidate_hash = setup.expected_hash;
        fabricated.candidate_key = 1;
        fabricated.height = setup.height;
        std::string error;
        MP_CHECK(test, !transport.enqueue(fabricated, error));
        MP_CHECK(test, error.find("permit") != std::string::npos);
        SubmissionRpcCommand random_hex = fabricated;
        random_hex.block_hex = "00" + random_hex.block_hex.substr(2);
        MP_CHECK(test, !transport.enqueue(random_hex, error));
        // Arbitrary/unapproved fixture identity is rejected by config validation.
        MockSubmissionConfig unapproved = config;
        unapproved.expected_block_hash_hex = std::string(64, 'a');
        MP_CHECK(test, !validate_mock_submission_config(unapproved).ok);
        unapproved.expected_block_hash_hex.clear();
        MP_CHECK(test, !validate_mock_submission_config(unapproved).ok);
        unapproved.expected_block_hash_hex = "not-hex";
        MP_CHECK(test, !validate_mock_submission_config(unapproved).ok);
    }
    // 3. Valid authorized command succeeds through the dedicated route; modified
    //    block bytes / identity are rejected at the final transport boundary.
    {
        CandidateSetup setup(fixture);
        auto node = std::make_shared<MockChainRpcNode>(make_template_fixture(fixture));
        MockSwapRpcServer rpc([node](const MockRpcRequest& req) {
            return node->handle(req);
        });
        auto config = mock_config_for(rpc.port(), setup.expected_hash,
                                      [] { return std::uint64_t{1000}; });
        MockSubmissionTransport transport(config);
        std::vector<SubmissionRpcCommand> captured;
        BlockSubmissionController controller(
            *setup.registry, BlockLifecycleLimits{}, true,
            [&](const SubmissionRpcCommand& command, std::string&) {
                captured.push_back(command);
                return true;
            },
            BlockLifecycleLogSink{}, transport.session_id(),
            hash_hex(setup.expected_hash));
        MP_CHECK(test, controller.admit_candidate(
            *setup.receipt, setup.built, setup.chain, 1000,
            std::optional<Hash32>{setup.expected_hash}).status ==
            CandidateLedgerStatus::admitted);
        controller.tick(1000, setup.chain);
        MP_EQ(test, captured.size(), 1u);
        if (captured.size() != 1u) return;
        const auto valid_command = captured.front();
        auto modified_bytes = valid_command;
        modified_bytes.block_hex[0] = modified_bytes.block_hex[0] == '0' ? '1' : '0';
        std::string error;
        MP_CHECK(test, !transport.enqueue(modified_bytes, error));
        auto modified_identity = valid_command;
        modified_identity.candidate_hash[0] ^= 0x55;
        MP_CHECK(test, !transport.enqueue(modified_identity, error));
        auto modified_generation = valid_command;
        modified_generation.generation += 1;
        MP_CHECK(test, !transport.enqueue(modified_generation, error));
        MP_EQ(test, node->submit_requests(), 0u);
        MP_CHECK(test, transport.enqueue(valid_command, error));
        SubmissionRpcResult result;
        const auto deadline = Clock::now() + std::chrono::seconds(3);
        while (Clock::now() < deadline) {
            std::vector<SubmissionRpcResult> results;
            if (transport.drain_results(results) && !results.empty()) {
                result = results.front();
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        MP_CHECK(test, result.submission_outcome ==
                           SubmissionTransportOutcome::accepted);
        MP_CHECK(test, result.request_fully_sent && result.transmission_started);
        MP_EQ(test, node->submit_requests(), 1u);
        MP_EQ(test, node->chain_height(), setup.height + 1u);
        MP_CHECK(test, node->chain_view().is_canonical(setup.expected_hash,
                                                       setup.height));
        const auto requests = rpc.requests();
        MP_EQ(test, requests.size(), 1u);
        if (!requests.empty()) MP_CHECK(test, requests[0].path == "/mock_submitblock");
    }
    // 4. Unapproved fixture cannot be submitted through an approved-config
    //    transport/controller pair (fixture selected at config/controller).
    {
        const FixtureData fixture23 = load_numbered_fixture(16276123);
        CandidateSetup setup(fixture);
        const auto parsed23 = parse_block_template(fixture23.block);
        if (!parsed23) throw std::runtime_error("fixture23 parse failed");
        const Hash32 hash23 = compute_canonical_block_hash(fixture23.hashing_blob);
        auto config = mock_config_for(12345, hash23,
                                      [] { return std::uint64_t{1000}; });
        MockSubmissionTransport transport(config);
        std::vector<SubmissionRpcCommand> commands;
        BlockSubmissionController controller(
            *setup.registry, BlockLifecycleLimits{}, true,
            [&](const SubmissionRpcCommand& command, std::string&) {
                commands.push_back(command);
                return true;
            },
            BlockLifecycleLogSink{}, transport.session_id(),
            hash_hex(hash23));
        MP_CHECK(test, controller.admit_candidate(
            *setup.receipt, setup.built, setup.chain, 1000,
            std::optional<Hash32>{setup.expected_hash}).status ==
            CandidateLedgerStatus::admitted);
        controller.tick(1000, setup.chain);
        MP_CHECK(test, commands.empty());
        MP_CHECK(test, controller.snapshots()[0].last_eligibility_failure ==
                           "unapproved_mock_fixture");
        MP_EQ(test, controller.metrics().cumulative.submission_attempts, 0u);
    }
}

void test_transmission_authorization_boundaries(mp_test::Runner& test,
                                                const FixtureData& fixture) {
    // Normal execution records all deterministic boundary hooks.
    {
        CandidateSetup setup(fixture);
        auto node = std::make_shared<MockChainRpcNode>(make_template_fixture(fixture));
        MockSwapRpcServer rpc([node](const MockRpcRequest& req) {
            return node->handle(req);
        });
        std::array<std::atomic<std::size_t>, 5> counts{};
        auto config = mock_config_for(rpc.port(), setup.expected_hash,
                                      [] { return std::uint64_t{1000}; });
        config.test_boundary_hook = [&](SubmissionBoundary boundary) {
            counts[static_cast<std::size_t>(boundary)].fetch_add(1);
        };
        AuthorizedTransportRig rig(setup, std::move(config));
        rig.admit(1000);
        rig.tick(1000, setup.chain);
        MP_CHECK(test, settle_rig(rig, 1000, 180));
        MP_CHECK(test, counts[0].load() >= 1u); // enqueue
        MP_CHECK(test, counts[1].load() >= 1u); // dequeue
        MP_CHECK(test, counts[2].load() >= 1u); // after_connect
        MP_CHECK(test, counts[3].load() >= 1u); // before_write
        MP_CHECK(test, counts[4].load() >= 1u); // transmission_started
        MP_EQ(test, node->submit_requests(), 1u);
        MP_CHECK(test, rig.controller().snapshots()[0].state ==
                           BlockState::accepted);
    }
    // Deterministic enqueue barrier: while owner is paused at enqueue no
    // request is sent; after release the approved fixture completes once.
    {
        BoundaryEnv env(fixture, SubmissionBoundary::enqueue);
        env.rig->admit(1000);
        env.barrier.arm();
        std::thread owner([&] { env.rig->tick(1000, env.setup.chain); });
        MP_CHECK(test, env.barrier.wait_reached());
        MP_EQ(test, env.node->submit_requests(), 0u);
        env.barrier.release();
        owner.join();
        MP_CHECK(test, settle_rig(*env.rig, 1000, 220));
        MP_EQ(test, env.node->submit_requests(), 1u);
        MP_CHECK(test, env.barrier.count(SubmissionBoundary::enqueue) >= 1u);
        MP_CHECK(test, env.rig->controller().snapshots()[0].state ==
                           BlockState::accepted);
    }
    // Tip change after enqueue (paused at dequeue), revoked before transmission.
    {
        BoundaryEnv env(fixture, SubmissionBoundary::dequeue);
        env.rig->admit(1000);
        env.barrier.arm();
        env.rig->tick(1000, env.setup.chain);
        MP_CHECK(test, env.barrier.wait_reached());
        auto moved = env.setup.chain;
        moved.tip_height += 1;
        moved.top_hash[0] ^= 0x33;
        moved.authority_generation += 1;
        env.clock_ms.store(1001);
        env.rig->tick(1001, moved);
        env.barrier.release();
        settle_rig(*env.rig, 1001, 80);
        MP_EQ(test, env.node->submit_requests(), 0u);
        MP_CHECK(test, env.rig->controller().snapshots()[0].state ==
                           BlockState::submission_not_sent);
        MP_EQ(test, env.rig->controller().metrics().cumulative.submission_attempts, 1u);
        MP_EQ(test, env.rig->controller().metrics().cumulative.submission_not_sent, 1u);
    }
    // Authority withdrawal before transmission (paused at dequeue).
    {
        BoundaryEnv env(fixture, SubmissionBoundary::dequeue);
        env.rig->admit(1000);
        env.barrier.arm();
        env.rig->tick(1000, env.setup.chain);
        MP_CHECK(test, env.barrier.wait_reached());
        auto withdrawn = env.setup.chain;
        withdrawn.tip_authorized = false;
        withdrawn.synchronized = false;
        env.clock_ms.store(1001);
        env.rig->tick(1001, withdrawn);
        env.barrier.release();
        settle_rig(*env.rig, 1001, 80);
        MP_EQ(test, env.node->submit_requests(), 0u);
        MP_CHECK(test, env.rig->controller().snapshots()[0].state ==
                           BlockState::submission_not_sent);
    }
    // Deadline expiry while queued (paused at dequeue).
    {
        BoundaryEnv env(fixture, SubmissionBoundary::dequeue);
        env.rig->admit(1000);
        env.barrier.arm();
        env.rig->tick(1000, env.setup.chain);
        MP_CHECK(test, env.barrier.wait_reached());
        env.clock_ms.store(3000);
        env.rig->tick(3000, env.setup.chain);
        env.barrier.release();
        settle_rig(*env.rig, 3000, 80);
        MP_EQ(test, env.node->submit_requests(), 0u);
        MP_CHECK(test, env.rig->controller().snapshots()[0].state ==
                           BlockState::submission_not_sent);
    }
    // Deadline expiry during connection establishment (paused after connect).
    {
        BoundaryEnv env(fixture, SubmissionBoundary::after_connect);
        env.rig->admit(1000);
        env.barrier.arm();
        env.rig->tick(1000, env.setup.chain);
        MP_CHECK(test, env.barrier.wait_reached());
        env.clock_ms.store(3000);
        env.rig->tick(3000, env.setup.chain);
        env.barrier.release();
        settle_rig(*env.rig, 3000, 80);
        MP_EQ(test, env.node->submit_requests(), 0u);
        MP_CHECK(test, env.rpc->requests().empty());
        MP_CHECK(test, env.rig->controller().snapshots()[0].state ==
                           BlockState::submission_not_sent);
        MP_EQ(test, env.rig->controller().metrics().cumulative.submission_attempts, 1u);
    }
    // Deadline expiry at the pre-write boundary (paused before first write).
    {
        BoundaryEnv env(fixture, SubmissionBoundary::before_write);
        env.rig->admit(1000);
        env.barrier.arm();
        env.rig->tick(1000, env.setup.chain);
        MP_CHECK(test, env.barrier.wait_reached());
        env.clock_ms.store(3000);
        env.rig->tick(3000, env.setup.chain);
        env.barrier.release();
        settle_rig(*env.rig, 3000, 80);
        MP_EQ(test, env.node->submit_requests(), 0u);
        MP_CHECK(test, env.rpc->requests().empty());
        MP_CHECK(test, env.rig->controller().snapshots()[0].state ==
                           BlockState::submission_not_sent);
        const auto snaps = env.rig->controller().snapshots();
        MP_CHECK(test, snaps[0].attempts[0].request_bytes_sent == 0u);
        MP_CHECK(test, !snaps[0].attempts[0].transmission_started);
    }
    // Shutdown before transmission: zero requests, definitely not transmitted.
    {
        BoundaryEnv env(fixture, SubmissionBoundary::after_connect);
        env.rig->admit(1000);
        env.barrier.arm();
        env.rig->tick(1000, env.setup.chain);
        MP_CHECK(test, env.barrier.wait_reached());
        env.rig->controller().begin_shutdown(1001);
        env.rig->transport().request_stop();
        env.barrier.release();
        settle_rig(*env.rig, 1001, 60);
        MP_EQ(test, env.node->submit_requests(), 0u);
        MP_CHECK(test, env.rpc->requests().empty());
        MP_CHECK(test, env.rig->controller().snapshots()[0].state ==
                           BlockState::submission_not_sent);
        MP_EQ(test, env.rig->controller().metrics().cumulative.shutdown_inflight_unknown, 0u);
    }
    // Cancellation after transmission begins: conservative unknown, actual
    // request may reach daemon once, at-most-once retained, no retry.
    {
        BoundaryEnv env(fixture, SubmissionBoundary::transmission_started,
                        "lost_ack");
        env.rig->admit(1000);
        env.barrier.arm();
        env.rig->tick(1000, env.setup.chain);
        MP_CHECK(test, env.barrier.wait_reached());
        env.clock_ms.store(1001);
        env.rig->controller().begin_shutdown(1001);
        MP_CHECK(test, env.rig->controller().snapshots()[0].state ==
                           BlockState::unknown_outcome);
        MP_EQ(test, env.rig->controller().metrics().cumulative.shutdown_inflight_unknown, 1u);
        env.barrier.release();
        MP_CHECK(test, settle_rig(*env.rig, 1001, 220));
        MP_EQ(test, env.node->submit_requests(), 1u);
        auto ledger = env.node->submit_ledger();
        MP_EQ(test, ledger.size(), 1u);
        if (!ledger.empty()) MP_EQ_STRING(test, ledger[0].outcome, "accepted");
        MP_CHECK(test, env.rig->controller().snapshots()[0].state ==
                           BlockState::unknown_outcome);
        MP_EQ(test, env.rig->controller().metrics().cumulative.submission_attempts, 1u);
        env.rig->tick(1200, env.setup.chain);
        MP_EQ(test, env.node->submit_requests(), 1u);
    }
}

void test_http_transmission_evidence_and_classification(mp_test::Runner& test) {
    // Zero-byte failure (connection refused).
    {
        std::uint16_t closed_port = 0;
        {
            MockSwapRpcServer probe([](const MockRpcRequest&) {
                MockHttpSpec spec;
                spec.kind = MockHttpSpec::Kind::raw_response;
                spec.raw = http_response(200, "{}");
                return spec;
            });
            closed_port = probe.port();
        }
        HttpRequestOptions options;
        options.host = "127.0.0.1";
        options.port = closed_port;
        options.path = "/mock_submitblock";
        options.body = "{\"jsonrpc\":\"2.0\"}";
        options.connect_timeout_ms = 100;
        options.request_timeout_ms = 200;
        const auto result = http_post_once(options);
        MP_CHECK(test, result.error == HttpTransportError::connect_refused);
        MP_EQ(test, result.request_bytes_sent, 0u);
        MP_EQ(test, result.request_fully_sent, false);
        MP_EQ(test, result.transmission_started, false);
        MP_EQ(test, result.response_received, false);
    }
    // Partial request transmission preserves positive byte count (never
    // represented as zero-byte) and is conservatively unknown.
    {
        MockSwapRpcServer rpc([](const MockRpcRequest&) {
            MockHttpSpec spec;
            spec.kind = MockHttpSpec::Kind::raw_response;
            spec.raw = http_response(200, "{}");
            return spec;
        });
        rpc.set_connection_fault(
            MockSwapRpcServer::ConnectionFault::partial_request_close);
        HttpRequestOptions options;
        options.host = "127.0.0.1";
        options.port = rpc.port();
        options.path = "/mock_submitblock";
        options.body.assign(4 * 1024 * 1024, 'x');
        options.max_request_body_bytes = 8 * 1024 * 1024;
        options.connect_timeout_ms = 200;
        options.request_timeout_ms = 400;
        const auto result = http_post_once(options);
        MP_CHECK(test, result.error != HttpTransportError::none);
        MP_CHECK(test, result.request_bytes_sent > 0u);
        MP_CHECK(test, !result.request_fully_sent);
        MP_CHECK(test, result.request_bytes_sent <
                           build_http_post_request(
                               options.host, options.port, options.path,
                               options.body, options.max_request_body_bytes).size());
        MP_CHECK(test, result.transmission_started);
        MP_CHECK(test, !result.response_received);
        RpcParseOutcome none;
        MP_CHECK(test, classify_submit_block_exchange(
                           result.error, result.request_fully_sent,
                           result.response_received, result.request_bytes_sent,
                           none, false, {}) ==
                       SubmissionTransportOutcome::unknown);
        const auto partial_deadline = Clock::now() + std::chrono::seconds(1);
        while (rpc.partial_request_count() < 1u &&
               Clock::now() < partial_deadline)
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        MP_CHECK(test, rpc.partial_request_count() >= 1u);
    }
    // Complete write + response timeout preserves full transmission evidence.
    {
        MockSwapRpcServer rpc([](const MockRpcRequest& request) {
            MockHttpSpec spec;
            spec.kind = MockHttpSpec::Kind::raw_response;
            spec.raw = http_response(
                200, jsonrpc_result(request.id_json,
                                    "{\"status\":\"OK\",\"untrusted\":false}"));
            spec.delay_ms = 250;
            return spec;
        });
        HttpRequestOptions options;
        options.host = "127.0.0.1";
        options.port = rpc.port();
        options.path = "/mock_submitblock";
        options.body = "{\"jsonrpc\":\"2.0\"}";
        options.connect_timeout_ms = 100;
        options.request_timeout_ms = 60;
        const auto request = build_http_post_request(
            options.host, options.port, options.path, options.body, 1024 * 1024);
        const auto result = http_post_once(options);
        MP_CHECK(test, result.error == HttpTransportError::timeout);
        MP_EQ(test, result.request_bytes_sent, request.size());
        MP_CHECK(test, result.request_fully_sent);
        MP_CHECK(test, result.transmission_started);
    }
    // Malformed acknowledgment after complete transmission retains full
    // request evidence and is classified unknown (never definite rejection).
    {
        auto node = std::make_shared<MockChainRpcNode>(
            make_template_fixture(load_numbered_fixture(16276122)));
        node->set_mode("malformed_json");
        MockSwapRpcServer rpc([node](const MockRpcRequest& req) {
            return node->handle(req);
        });
        CandidateSetup setup(load_numbered_fixture(16276122));
        auto config = mock_config_for(rpc.port(), setup.expected_hash,
                                      [] { return std::uint64_t{1000}; });
        AuthorizedTransportRig rig(setup, std::move(config));
        rig.admit(1000);
        rig.tick(1000, setup.chain);
        SubmissionRpcResult result;
        const auto deadline = Clock::now() + std::chrono::seconds(3);
        while (Clock::now() < deadline) {
            auto results = rig.drain_raw();
            if (!results.empty()) {
                result = results.front();
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        MP_CHECK(test, result.submission_outcome ==
                           SubmissionTransportOutcome::unknown);
        MP_CHECK(test, result.request_fully_sent);
        MP_CHECK(test, result.request_bytes_sent > 0u);
        MP_CHECK(test, result.response_received);
        MP_CHECK(test, result.transmission_started);
        MP_EQ(test, node->submit_requests(), 1u);
    }
    // Classification policy for documented vs unknown errors/statuses.
    {
        RpcParseOutcome rpc_unknown;
        rpc_unknown.error = RpcError::rpc_error;
        rpc_unknown.rpc_error_code = -5;
        MP_CHECK(test, classify_submit_block_exchange(
                           HttpTransportError::none, true, true, 100,
                           rpc_unknown, false, {}) ==
                       SubmissionTransportOutcome::unknown);
        rpc_unknown.rpc_error_code = -32603;
        MP_CHECK(test, classify_submit_block_exchange(
                           HttpTransportError::none, true, true, 100,
                           rpc_unknown, false, {}) ==
                       SubmissionTransportOutcome::unknown);
        RpcParseOutcome ok;
        MP_CHECK(test, classify_submit_block_exchange(
                           HttpTransportError::none, true, true, 100, ok,
                           false, "UNEXPECTED") ==
                       SubmissionTransportOutcome::unknown);
        MP_CHECK(test, classify_submit_block_exchange(
                           HttpTransportError::none, true, true, 100, ok,
                           false, "Already known") ==
                       SubmissionTransportOutcome::unknown);
        MP_CHECK(test, classify_submit_block_exchange(
                           HttpTransportError::none, true, true, 100, ok,
                           false, "BUSY") ==
                       SubmissionTransportOutcome::rejected);
        MP_CHECK(test, classify_submit_block_exchange(
                           HttpTransportError::connection_reset, false, false,
                           10, ok, false, "OK") ==
                       SubmissionTransportOutcome::unknown);
    }
}

void test_server_storage_saturation_pause_enforcement(mp_test::Runner& test) {
    const FixtureData fixture22 = load_numbered_fixture(16276122);
    const FixtureData fixture23 = load_numbered_fixture(16276123);
    const FixtureData fixture24 = load_numbered_fixture(16276124);
    ServerConfig config;
    config.mock_mode = true;
    config.nonce_epoch = 0;
    config.nonce_first_sequence = 176515;
    config.auth_timeout_ms = 10000;
    config.idle_timeout_ms = 30000;
    config.job_ttl_ms = 0;
    config.template_ttl_ms = 0;
    config.log_level = LogLevel::info;
    config.max_connections = 16;
    config.max_authenticated_sessions = 16;
    config.max_history = 64;
    config.max_candidate_sink_capacity = 8;
    config.max_block_candidates = 8;
    config.max_dedup_identities = 16;
    config.max_candidate_serialized_block_bytes = 300;
    config.max_saturation_evidence = 2;
    ServerHarness harness(config);
    harness.set_initial_publication(fixture_publication(fixture22, "sat-22"));
    harness.start();
    auto wait_until = [&](const std::function<bool()>& predicate,
                          int timeout_ms) {
        const auto deadline = Clock::now() + std::chrono::milliseconds(timeout_ms);
        while (Clock::now() < deadline) {
            if (predicate()) return true;
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        return predicate();
    };
    MP_CHECK(test, harness.wait_for_log("template_published"));

    TcpClient a = harness.connect_client();
    TcpClient b = harness.connect_client();
    TcpClient d = harness.connect_client();
    client_login(a, "sat-a.1");
    client_login(b, "sat-b.1");
    client_login(d, "sat-d.1");
    const JobRef job_a1 = request_job(a, "ja1");
    const JobRef job_b1 = request_job(b, "jb1");
    const JobRef job_d1 = request_job(d, "jd1");
    MP_EQ(test, job_a1.height, 16276122u);
    MP_EQ(test, job_b1.height, 16276122u);
    MP_EQ(test, job_d1.height, 16276122u);
    MP_CHECK(test, job_a1.pre_pow == fixture22.hashing_blob);
    expect_submit_ok(a, "sa1", job_a1, fixture22);
    MP_CHECK(test, wait_until(
        [&] { return harness.sink().admitted_count() == 1u; }, 3000));
    // MP-006-R3 (R3-E): the pause is dynamic and pre-emptive. Remaining
    // serialized-byte capacity (300 - 266) cannot hold admission_reserve more
    // blocks, so mining pauses right after the first admission instead of
    // issuing work whose found block would have to be refused (R2 lost such
    // a block and latched a permanent pause, AUD-P1-04).
    MP_CHECK(test, harness.wait_for_log(
        "mining_paused_block_storage_saturation", 3000));
    {
        bool reason_logged = false;
        for (const auto& entry : harness.logs())
            if (entry.line.find("mining_paused_block_storage_saturation") != std::string::npos &&
                entry.line.find("\"reason\":\"serialized_block_capacity\"") != std::string::npos)
                reason_logged = true;
        MP_CHECK(test, reason_logged);
    }
    // Repeated getjobtemplate cannot return existing/active job or issue new one.
    for (int i = 0; i < 3; ++i) {
        a.send_all(job_request("paused-" + std::to_string(i)));
        JsonDoc doc(correlated_line(a, "paused-" + std::to_string(i)));
        MP_EQ(test, jerror_code(doc.root()), std::optional<std::int64_t>{-32508});
    }
    // Existing work was retired by the enforcement: no ordinary share credit.
    expect_submit_result(b, "sb-stale", job_b1, fixture22, "stale");
    // Fresh template publication cannot bypass the pause or issue pushes.
    harness.source().publish(fixture_publication(fixture23, "sat-23"));
    MP_CHECK(test, harness.wait_for_log(
        "template_broadcast_skipped_mining_paused", 3000));
    auto read = a.read_line(100);
    if (read.got) {
        JsonDoc doc(read.line);
        MP_CHECK(test, jstring(doc.root(), "id") !=
                           std::optional<std::string>{"Stratum"});
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(120));
    a.send_all(job_request("paused-after-template"));
    JsonDoc after_doc(correlated_line(a, "paused-after-template"));
    MP_EQ(test, jerror_code(after_doc.root()), std::optional<std::int64_t>{-32508});
    // Duplicate submit after pause cannot bypass/share-credit or lose records.
    expect_submit_result(a, "sa1-again", job_a1, fixture22, "stale");
    harness.stop();
    const auto lifecycle = harness.server().block_lifecycle_metrics();
    const auto evidence = harness.server().block_saturation_evidence();
    const auto snaps = harness.server().block_candidate_snapshots();
    MP_EQ(test, lifecycle.current.total_candidates, 1u);
    MP_EQ(test, lifecycle.current.serialized_block_bytes, 266u);
    MP_EQ(test, lifecycle.current.mining_paused, 1u);
    // No authoritative candidate was refused, so no loss evidence and no
    // durable saturation alarm.
    MP_EQ(test, lifecycle.current.storage_saturated, 0u);
    MP_EQ(test, lifecycle.cumulative.storage_saturation_rejections, 0u);
    MP_CHECK(test, evidence.empty());
    MP_EQ(test, lifecycle.cumulative.candidates_admitted, 1u);
    MP_EQ(test, lifecycle.cumulative.submission_attempts, 0u);
    MP_EQ(test, snaps.size(), 1u);
    if (!snaps.empty()) {
        MP_CHECK(test, snaps[0].block_hash ==
                           compute_canonical_block_hash(fixture22.hashing_blob));
    }
    const auto metrics = harness.metrics();
    MP_EQ(test, metrics.accepted_shares, 1u);
    MP_CHECK(test, metrics.stale_shares >= 2u);
    MP_CHECK(test, metrics.jobs_invalidated >= 1u);
    (void)fixture24;
    (void)job_d1;
}

} // namespace

int main(int argc, char** argv) {
    mp_test::Runner test("mp-block-submission-r1-tests");
    try {
        if (argc < 3)
            throw std::invalid_argument("expected fixture txt/block");
        const std::string fixture_txt_path = argv[1];
        const auto slash = fixture_txt_path.find_last_of('/');
        g_fixture_dir = slash == std::string::npos
                            ? std::string{"."}
                            : fixture_txt_path.substr(0, slash);
        const auto fixture = load_fixture(argv[1], argv[2]);
        test_structural_mock_isolation(test, fixture);
        test_transmission_authorization_boundaries(test, fixture);
        test_http_transmission_evidence_and_classification(test);
        test_server_storage_saturation_pause_enforcement(test);
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << error.what() << '\n';
        return 1;
    }
    return test.finish();
}
