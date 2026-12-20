// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Swap MicroPool contributors
#include "server_test_support.hpp"
#include "tst/micropool/block_template.hpp"
#include "tst/micropool/candidate_sink.hpp"
#include "tst/micropool/jobs.hpp"
#include "tst/micropool/server.hpp"
#include "tst/micropool/server_config.hpp"
#include "tst/micropool/template_source.hpp"
#include "test_support.hpp"

#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

using namespace tst::micropool;
using namespace mp_server_test;

namespace {

ServerConfig valid_config() {
    ServerConfig config;
    config.mock_mode = true;
    config.auth_timeout_ms = 1000;
    config.idle_timeout_ms = 2000;
    return config;
}

void test_config_validation(mp_test::Runner& test) {
    auto valid = valid_config();
    MP_CHECK(test, validate_server_config(valid).ok);
    MP_CHECK(test, is_loopback_ipv4("127.0.0.1"));
    MP_CHECK(test, is_loopback_ipv4("127.255.0.1"));
    MP_CHECK(test, !is_loopback_ipv4("0.0.0.0"));
    MP_CHECK(test, !is_loopback_ipv4("192.168.1.1"));
    MP_CHECK(test, !is_loopback_ipv4("localhost"));
    MP_CHECK(test, !is_loopback_ipv4("127.0.0.256"));
    MP_CHECK(test, !is_loopback_ipv4("127.0.0"));
    MP_CHECK(test, !is_loopback_ipv4("127.0.0.1.1"));
    MP_CHECK(test, !is_loopback_ipv4("127.0.0.1\x01"));
    MP_CHECK(test, is_private_lan_ipv4("10.0.0.5"));
    MP_CHECK(test, is_private_lan_ipv4("172.16.4.9"));
    MP_CHECK(test, is_private_lan_ipv4("172.31.255.254"));
    MP_CHECK(test, is_private_lan_ipv4("192.168.1.50"));
    MP_CHECK(test, !is_private_lan_ipv4("172.15.4.9"));
    MP_CHECK(test, !is_private_lan_ipv4("172.32.4.9"));
    MP_CHECK(test, !is_private_lan_ipv4("192.169.1.50"));
    MP_CHECK(test, !is_private_lan_ipv4("8.8.8.8"));
    MP_CHECK(test, !is_private_lan_ipv4("0.0.0.0"));
    MP_CHECK(test, !is_private_lan_ipv4("127.0.0.1"));
    MP_CHECK(test, !is_private_lan_ipv4("localhost"));

    auto expect_bad = [&](auto mutate, const char* why) {
        auto config = valid_config();
        mutate(config);
        const auto result = validate_server_config(config);
        if (result.ok) {
            std::cerr << "expected config rejection: " << why << '\n';
            MP_CHECK(test, false);
        } else {
            MP_CHECK(test, !result.error.empty());
        }
    };
    expect_bad([](ServerConfig& c) { c.mock_mode = false; }, "missing mock mode");
    expect_bad([](ServerConfig& c) { c.bind_address = "0.0.0.0"; }, "wildcard bind");
    expect_bad([](ServerConfig& c) { c.bind_address = "192.168.0.5"; }, "lan bind");
    expect_bad([](ServerConfig& c) { c.bind_address = "localhost"; }, "hostname bind");
    expect_bad([](ServerConfig& c) { c.port = 14650; }, "production port");
    expect_bad([](ServerConfig& c) { c.port = 1; }, "non-ephemeral port");
    expect_bad([](ServerConfig& c) { c.max_connections = 0; }, "zero connections");
    expect_bad([](ServerConfig& c) { c.max_connections = 5000; }, "connection cap");
    expect_bad([](ServerConfig& c) { c.max_authenticated_sessions = 0; }, "zero sessions");
    expect_bad([](ServerConfig& c) { c.max_frame_bytes = 0; }, "zero frame");
    expect_bad([](ServerConfig& c) { c.max_frame_bytes = 16385; }, "frame over legacy");
    expect_bad([](ServerConfig& c) { c.max_read_chunk_bytes = 0; }, "zero chunk");
    expect_bad([](ServerConfig& c) { c.max_pending_frames_per_connection = 0; }, "zero pending");
    expect_bad([](ServerConfig& c) { c.max_pending_output_bytes = 0; }, "zero output");
    expect_bad([](ServerConfig& c) {
        c.max_pending_output_bytes = 100;
        c.max_global_output_bytes = 50;
    }, "global output smaller than per-connection");
    expect_bad([](ServerConfig& c) { c.max_requests_per_iteration = 0; }, "zero iteration budget");
    expect_bad([](ServerConfig& c) {
        c.max_requests_per_iteration = 2;
        c.max_requests_per_connection_per_iteration = 3;
    }, "per-connection budget larger than global");
    expect_bad([](ServerConfig& c) { c.max_template_events_per_iteration = 0; }, "zero template events");
    expect_bad([](ServerConfig& c) { c.auth_timeout_ms = 0; }, "zero auth timeout");
    expect_bad([](ServerConfig& c) { c.idle_timeout_ms = 0; }, "zero idle timeout");
    expect_bad([](ServerConfig& c) { c.timestamp_refresh_grace_ms = 600001; },
               "timestamp refresh grace cap");
    expect_bad([](ServerConfig& c) { c.max_replay_entries_per_job = 0; }, "zero replay");
    expect_bad([](ServerConfig& c) { c.max_history = 0; }, "zero history");
    expect_bad([](ServerConfig& c) { c.max_retained_templates = 0; }, "zero templates");
    expect_bad([](ServerConfig& c) { c.max_candidate_sink_capacity = 0; }, "zero sink");
    expect_bad([](ServerConfig& c) { c.max_outstanding_receipts = 0; }, "zero receipts");
    expect_bad([](ServerConfig& c) { c.verification_window_ms = 0; }, "zero window");
    expect_bad([](ServerConfig& c) { c.max_verifications_per_connection_per_window = 0; },
               "zero per-connection verification");
    expect_bad([](ServerConfig& c) { c.max_verifications_global_per_window = 0; },
               "zero global verification");
    expect_bad([](ServerConfig& c) {
        c.max_requests_per_iteration = 2;
        c.max_verifications_per_iteration = 3;
    }, "verification iteration budget");
    expect_bad([](ServerConfig& c) { c.max_limited_replies_per_connection_per_window = 0; },
               "zero limited reply allowance");
    expect_bad([](ServerConfig& c) { c.protocol_error_limit = 0; }, "zero protocol errors");
    expect_bad([](ServerConfig& c) { c.fixture_height = 0; }, "zero fixture height");
    expect_bad([](ServerConfig& c) { c.fixture_dir.clear(); }, "empty fixture dir");
    MP_CHECK(test, describe(LogLevel::info) == "info");
    MP_CHECK(test, describe(LogLevel::off) == "off");
}


void test_mainnet_config(mp_test::Runner& test) {
    auto mainnet_valid = [] {
        ServerConfig config;
        config.mainnet = true;
        config.bind_address = "127.0.0.1";
        config.port = 14650;
        config.daemon_rpc_host = "127.0.0.1";
        config.daemon_rpc_port = 19950;
        config.daemon_wallet_address = "public-mainnet-address-for-tests";
        config.daemon_expected_nettype = "mainnet";
        config.live_submit_blocks = true;
        config.persistence_enabled = true;
        config.persistence_database_path = "/tmp/mp010a-mainnet-config-test.db";
        return config;
    };
    MP_CHECK(test, validate_server_config(mainnet_valid()).ok);
    {
        auto config = mainnet_valid();
        config.live_submit_blocks = false;
        MP_CHECK(test, validate_server_config(config).ok);
    }
    {
        auto config = mainnet_valid();
        config.bind_address = "192.168.1.50";
        config.allow_private_lan = true;
        config.port = 14660;
        MP_CHECK(test, validate_server_config(config).ok);
    }
    auto expect_bad = [&](auto mutate, const char* needle) {
        auto config = mainnet_valid();
        mutate(config);
        const auto result = validate_server_config(config);
        if (result.ok) {
            std::cerr << "expected mainnet rejection: " << needle << '\n';
            MP_CHECK(test, false);
        } else {
            MP_CHECK(test, result.error.find(needle) != std::string::npos);
        }
    };
    expect_bad([](ServerConfig& c) { c.mock_mode = true; }, "mutually exclusive");
    expect_bad([](ServerConfig& c) { c.live_isolated = true; }, "mutually exclusive");
    expect_bad([](ServerConfig& c) { c.daemon_expected_nettype = "testnet"; },
               "mainnet");
    expect_bad([](ServerConfig& c) { c.daemon_expected_nettype.clear(); },
               "mainnet");
    expect_bad([](ServerConfig& c) { c.daemon_wallet_address.clear(); },
               "wallet");
    expect_bad([](ServerConfig& c) { c.persistence_enabled = false; },
               "persistence");
    expect_bad([](ServerConfig& c) { c.port = 0; }, "persistent --port");
    expect_bad([](ServerConfig& c) { c.bind_address = "0.0.0.0"; }, "loopback");
    expect_bad([](ServerConfig& c) { c.bind_address = "203.0.113.5"; }, "loopback");
    expect_bad([](ServerConfig& c) { c.bind_address = "192.168.1.50"; },
               "loopback");
    expect_bad([](ServerConfig& c) {
        c.bind_address = "8.8.8.8";
        c.allow_private_lan = true;
    }, "loopback");
    expect_bad([](ServerConfig& c) { c.daemon_rpc_port = 14650; },
               "default service port");
    expect_bad([](ServerConfig& c) { c.daemon_rpc_port = 0; }, "daemon-rpc-port");
    expect_bad([](ServerConfig& c) { c.daemon_single_node = true; },
               "single-node");
    expect_bad([](ServerConfig& c) { c.mock_submit_blocks = true; },
               "mock submission");
    expect_bad([](ServerConfig& c) {
        c.mock_mode = true;
        c.mainnet = false;
        c.allow_private_lan = true;
    }, "allow-private-lan");
    {
        auto config = mainnet_valid();
        config.live_isolated = true;
        config.mainnet = false;
        config.daemon_expected_nettype = "mainnet";
        config.persistence_enabled = false;
        const auto result = validate_server_config(config);
        MP_CHECK(test, !result.ok);
        MP_CHECK(test, result.error.find("mainnet") != std::string::npos);
    }
    {
        auto config = mainnet_valid();
        config.bind_address = "192.168.1.50";
        config.allow_private_lan = false;
        config.mock_mode = true;
        config.mainnet = false;
        const auto result = validate_server_config(config);
        MP_CHECK(test, !result.ok);
    }
}

void test_live_submission_config(mp_test::Runner& test) {
    auto live_valid = [] {
        ServerConfig config;
        config.live_isolated = true;
        config.daemon_rpc_host = "127.0.0.1";
        config.daemon_rpc_port = 12345;
        config.daemon_wallet_address = "throwaway-public-address-for-tests";
        config.daemon_expected_nettype = "fakechain";
        config.daemon_single_node = true;
        config.live_submit_blocks = true;
        config.persistence_enabled = true;
        config.persistence_database_path = "/tmp/mp-live-submit-config-test.db";
        return config;
    };
    MP_CHECK(test, validate_server_config(live_valid()).ok);
    auto expect_live_bad = [&](auto mutate, const char* needles) {
        auto config = live_valid();
        mutate(config);
        const auto result = validate_server_config(config);
        if (result.ok) {
            std::cerr << "expected live config rejection: " << needles << '\n';
            MP_CHECK(test, false);
        } else {
            MP_CHECK(test, result.error.find(needles) != std::string::npos);
        }
    };
    expect_live_bad([](ServerConfig& c) { c.live_isolated = false; c.mock_mode = true; },
                    "--live-isolated");
    expect_live_bad([](ServerConfig& c) { c.mock_mode = true; },
                    "mutually exclusive");
    expect_live_bad([](ServerConfig& c) { c.persistence_enabled = false; },
                    "persistence");
    expect_live_bad([](ServerConfig& c) { c.daemon_expected_nettype = "mainnet"; },
                    "mainnet");
    expect_live_bad([](ServerConfig& c) { c.daemon_expected_nettype = "stagenet"; },
                    "mainnet");
    expect_live_bad([](ServerConfig& c) { c.daemon_expected_nettype = "regtest"; },
                    "testnet or fakechain");
    expect_live_bad([](ServerConfig& c) { c.daemon_rpc_host = "0.0.0.0"; },
                    "loopback");
    expect_live_bad([](ServerConfig& c) { c.daemon_rpc_port = 19950; },
                    "default service port");
    expect_live_bad([](ServerConfig& c) { c.mock_submit_blocks = true; },
                    "mock submission is not available");
    {
        auto config = live_valid();
        config.daemon_expected_nettype = "testnet";
        config.daemon_rpc_port = 23456;
        MP_CHECK(test, validate_server_config(config).ok);
    }
}

void test_cli_parsing(mp_test::Runner& test) {
    ServerConfig config;
    bool help = false;
    std::string error;
    std::vector<std::string> args{"mp-micropool-server", "--mock-mode",
                                  "--bind", "127.0.0.1", "--port", "0",
                                  "--auth-timeout-ms", "250",
                                  "--timestamp-refresh-grace-ms", "1234",
                                  "--max-verifications-global", "9",
                                  "--max-limited-replies-per-connection", "7",
                                  "--log-level", "debug"};
    std::vector<char*> argv;
    for (auto& arg : args) argv.push_back(arg.data());
    MP_CHECK(test, parse_server_config(static_cast<int>(argv.size()), argv.data(),
                                       config, help, error));
    MP_CHECK(test, !help && error.empty() && config.mock_mode);
    MP_CHECK(test, config.auth_timeout_ms == 250u);
    MP_CHECK(test, config.timestamp_refresh_grace_ms == 1234u);
    // MP-008C regression: the legacy protocol has no keepalive and a working
    // miner is silent between shares, so the default idle timeout must be far
    // longer than a realistic share interval (30 s dropped a CPU miner).
    MP_CHECK(test, config.idle_timeout_ms >= 300000u);
    MP_CHECK(test, config.max_verifications_global_per_window == 9u);
    MP_CHECK(test, config.max_limited_replies_per_connection_per_window == 7u);
    MP_CHECK(test, config.log_level == LogLevel::debug);
    MP_CHECK(test, validate_server_config(config).ok);

    std::vector<std::string> live_args{
        "mp-micropool-server", "--live-isolated", "--live-submit-blocks",
        "--daemon-rpc-port", "23456",
        "--daemon-wallet-address", "throwaway-public-address-for-tests",
        "--daemon-expected-nettype", "fakechain",
        "--persistence-enabled", "--persistence-database-path",
        "/tmp/mp-live-submit-parse-test.db"};
    argv.clear();
    for (auto& arg : live_args) argv.push_back(arg.data());
    ServerConfig live_config;
    MP_CHECK(test, parse_server_config(static_cast<int>(argv.size()), argv.data(),
                                       live_config, help, error));
    MP_CHECK(test, live_config.live_isolated && live_config.live_submit_blocks);
    MP_CHECK(test, live_config.daemon_rpc_port == 23456u);
    MP_CHECK(test, validate_server_config(live_config).ok);

    std::vector<std::string> mainnet_args{
        "mp-micropool-server", "--mainnet", "--daemon-rpc-port", "19950",
        "--daemon-wallet-address", "public-mainnet-address-for-tests",
        "--daemon-expected-nettype", "mainnet", "--port", "14650",
        "--live-submit-blocks", "--persistence-enabled",
        "--persistence-database-path", "/tmp/mp010a-mainnet-parse-test.db"};
    argv.clear();
    for (auto& arg : mainnet_args) argv.push_back(arg.data());
    ServerConfig mainnet_config;
    MP_CHECK(test, parse_server_config(static_cast<int>(argv.size()), argv.data(),
                                       mainnet_config, help, error));
    MP_CHECK(test, mainnet_config.mainnet && !mainnet_config.mock_mode &&
                     !mainnet_config.live_isolated);
    MP_CHECK(test, mainnet_config.allow_private_lan == false);
    MP_CHECK(test, mainnet_config.daemon_expected_nettype == "mainnet");
    MP_CHECK(test, validate_server_config(mainnet_config).ok);

    std::vector<std::string> mainnet_lan_args{
        "mp-micropool-server", "--mainnet", "--allow-private-lan",
        "--bind", "192.168.1.50", "--port", "14650",
        "--daemon-rpc-port", "19950",
        "--daemon-wallet-address", "public-mainnet-address-for-tests",
        "--daemon-expected-nettype", "mainnet", "--persistence-enabled",
        "--persistence-database-path", "/tmp/mp010a-mainnet-parse-test.db"};
    argv.clear();
    for (auto& arg : mainnet_lan_args) argv.push_back(arg.data());
    ServerConfig lan_config;
    MP_CHECK(test, parse_server_config(static_cast<int>(argv.size()), argv.data(),
                                       lan_config, help, error));
    MP_CHECK(test, lan_config.mainnet && lan_config.allow_private_lan);
    MP_CHECK(test, validate_server_config(lan_config).ok);

    std::vector<std::string> bad{"mp-micropool-server", "--mock-mode", "--port", "x"};
    argv.clear();
    for (auto& arg : bad) argv.push_back(arg.data());
    MP_CHECK(test, !parse_server_config(static_cast<int>(argv.size()), argv.data(),
                                        config, help, error));
    MP_CHECK(test, !error.empty());

    std::vector<std::string> unknown{"mp-micropool-server", "--unknown"};
    argv.clear();
    for (auto& arg : unknown) argv.push_back(arg.data());
    MP_CHECK(test, !parse_server_config(static_cast<int>(argv.size()), argv.data(),
                                        config, help, error));

    std::vector<std::string> help_args{"mp-micropool-server", "--help"};
    argv.clear();
    for (auto& arg : help_args) argv.push_back(arg.data());
    MP_CHECK(test, parse_server_config(static_cast<int>(argv.size()), argv.data(),
                                       config, help, error));
    MP_CHECK(test, help && error.empty());
}

void test_sources_and_sink(mp_test::Runner& test) {
    MockTemplateSource source(2);
    TemplateSourceEvent event;
    MP_CHECK(test, !source.poll(event));
    TemplatePublication pub;
    pub.template_id = "a";
    MP_CHECK(test, source.publish(pub));
    pub.template_id = "b";
    MP_CHECK(test, source.publish(std::move(pub)));
    MP_CHECK(test, !source.publish(TemplatePublication{}));
    MP_CHECK(test, source.pending() == 2u);
    MP_CHECK(test, source.poll(event));
    MP_CHECK(test, event.kind == TemplateSourceEventKind::publish);
    MP_CHECK(test, event.publication.template_id == "a");
    MP_CHECK(test, source.poll(event));
    MP_CHECK(test, event.kind == TemplateSourceEventKind::publish);
    MP_CHECK(test, event.publication.template_id == "b");
    MP_CHECK(test, !source.poll(event));
    MP_CHECK(test, source.unavailable());
    MP_CHECK(test, source.expire());
    MP_CHECK(test, source.poll(event));
    MP_CHECK(test, event.kind == TemplateSourceEventKind::unavailable);
    MP_CHECK(test, source.poll(event));
    MP_CHECK(test, event.kind == TemplateSourceEventKind::expire);
    MP_CHECK(test, !source.poll(event));
    std::vector<TemplatePublication> batch(2);
    batch[0].template_id = "batch-a";
    batch[1].template_id = "batch-b";
    MP_CHECK(test, source.publish_batch(batch));
    MP_CHECK(test, !source.publish(TemplatePublication{}));
    MP_CHECK(test, source.poll(event));
    MP_CHECK(test, event.publication.template_id == "batch-a");
    MP_CHECK(test, source.poll(event));
    MP_CHECK(test, event.publication.template_id == "batch-b");
    MP_CHECK(test, !source.poll(event));

    MockCandidateSink sink(2);
    CandidateRecord a;
    a.block_hash.fill(1);
    a.pow_hash.fill(2);
    CandidateRecord b = a;
    b.block_hash.fill(3);
    CandidateRecord c = a;
    c.block_hash.fill(4);
    const auto first = sink.admit(a);
    MP_CHECK(test, first.status == CandidateAdmissionStatus::admitted);
    MP_CHECK(test, first.admission_sequence == 1u);
    const auto dup = sink.admit(a);
    MP_CHECK(test, dup.status == CandidateAdmissionStatus::duplicate);
    const auto second = sink.admit(b);
    MP_CHECK(test, second.status == CandidateAdmissionStatus::admitted);
    MP_CHECK(test, second.admission_sequence == 2u);
    const auto full = sink.admit(c);
    MP_CHECK(test, full.status == CandidateAdmissionStatus::capacity_exhausted);
    MP_CHECK(test, sink.admitted_count() == 2u);
    MP_CHECK(test, sink.capacity() == 2u);
    MP_CHECK(test, sink.duplicate_count() == 1u);
    MP_CHECK(test, sink.capacity_rejection_count() == 1u);
    MP_CHECK(test, sink.records().size() == 2u);
}

void test_immutable_validation_and_exhaustion(mp_test::Runner& test,
                                              const FixtureData& fixture) {
    // Admission validates once and seals the immutable snapshot; caller-created
    // tampered specs fail closed and cannot bypass validation.
    const auto admitted = admit_block_template("sealed", fixture.block,
                                               fixture.hashing_blob,
                                               TemplateMetadata{16276122,
                                                   parse_block_template(fixture.block).value.header.previous_hash,
                                                   UInt128::from_u64(2)});
    MP_CHECK(test, bool(admitted));
    if (admitted) {
        MP_CHECK(test, admitted.snapshot->validated());
        Nonce8Allocator allocator(0, 176515);
        JobRegistry registry(allocator);
        const auto session = registry.open_session("worker").session;
        const auto first = registry.issue(IssueJobRequest{
            session, admitted.snapshot, UInt128::from_u64(1), 1});
        const auto second = registry.issue(IssueJobRequest{
            session, admitted.snapshot, UInt128::from_u64(1), 2});
        MP_CHECK(test, first.status == IssueStatus::issued);
        MP_CHECK(test, second.status == IssueStatus::duplicate_active);
        MP_CHECK(test, first.job && second.job == first.job);
    }

    auto parsed = parse_block_template(fixture.block);
    MP_CHECK(test, bool(parsed));
    TemplateSnapshot::Spec spec;
    spec.template_id = "tampered";
    spec.height = parsed.value.coinbase_height;
    spec.previous_hash = parsed.value.header.previous_hash;
    spec.network_difficulty = fixture.difficulty;
    spec.pre_pow_prefix.assign(fixture.hashing_blob.begin(), fixture.hashing_blob.end() - 8);
    spec.full_template = parsed.value;
    auto tampered = std::move(spec);
    tampered.full_template->hashing_blob[0] ^= 0xff;
    const auto bad = TemplateSnapshot::freeze(tampered);
    MP_CHECK(test, !bad->validated());
    Nonce8Allocator allocator(0, 1);
    JobRegistry registry(allocator);
    const auto session = registry.open_session("worker").session;
    MP_CHECK(test, registry.issue(IssueJobRequest{
        session, bad, UInt128::from_u64(1), 1}).status == IssueStatus::invalid_request);

    // Monotonic counter exhaustion fail-closed paths and monotonic expiry helpers.
    {
        JobRegistryConfig config;
        config.initial_session_counter = std::numeric_limits<std::uint64_t>::max();
        Nonce8Allocator a(0, 1);
        JobRegistry r(a, config);
        MP_CHECK(test, r.open_session("worker").status == SessionOpenStatus::session_id_exhausted);
    }
    {
        JobRegistryConfig config;
        config.initial_wire_counter = std::numeric_limits<std::uint64_t>::max();
        Nonce8Allocator a(0, 1);
        JobRegistry r(a, config);
        const auto s = r.open_session("worker").session;
        TemplateSnapshot::Spec ts;
        ts.template_id = "wire-ex";
        ts.height = 1;
        ts.previous_hash.fill(1);
        ts.network_difficulty = UInt128::from_u64(2);
        ts.pre_pow_prefix = {1, 2};
        const auto snap = TemplateSnapshot::freeze(ts);
        MP_CHECK(test, r.issue(IssueJobRequest{s, snap, UInt128::from_u64(1), 1}).status ==
                            IssueStatus::wire_id_exhausted);
    }
    {
        JobRegistryConfig config;
        config.initial_generation_counter = std::numeric_limits<std::uint64_t>::max();
        Nonce8Allocator a(0, 1);
        JobRegistry r(a, config);
        const auto s = r.open_session("worker").session;
        TemplateSnapshot::Spec ts;
        ts.template_id = "gen-ex";
        ts.height = 1;
        ts.previous_hash.fill(1);
        ts.network_difficulty = UInt128::from_u64(2);
        ts.pre_pow_prefix = {1, 2};
        const auto snap = TemplateSnapshot::freeze(ts);
        MP_CHECK(test, r.issue(IssueJobRequest{s, snap, UInt128::from_u64(1), 1}).status ==
                            IssueStatus::generation_exhausted);
    }
    {
        Nonce8Allocator a(0, std::numeric_limits<std::uint32_t>::max());
        JobRegistryConfig config;
        config.max_history = 4;
        JobRegistry r(a, config);
        const auto s = r.open_session("worker").session;
        TemplateSnapshot::Spec ts;
        ts.template_id = "exp";
        ts.height = 10;
        ts.previous_hash.fill(1);
        ts.network_difficulty = UInt128::from_u64(2);
        ts.pre_pow_prefix = {1, 2};
        const auto snap = TemplateSnapshot::freeze(ts);
        const auto first = r.issue(IssueJobRequest{s, snap, UInt128::from_u64(1), 1});
        MP_CHECK(test, first.status == IssueStatus::issued);
        MP_CHECK(test, r.expire_active_job(s));
        MP_CHECK(test, !r.expire_active_job(s));
        if (first.job) MP_CHECK(test, first.job->state == JobState::expired);
        const auto second = r.issue(IssueJobRequest{s, snap, UInt128::from_u64(1), 2});
        MP_CHECK(test, second.status == IssueStatus::nonce_exhausted);
        // Old job is already expired; no credit path.
        MP_CHECK(test, r.active_job(s) == nullptr);
    }
}

void test_timeout_telemetry_counts_each_closure_once(mp_test::Runner& test) {
    // MP-008D1 O-3: the owner loop calls handle_timers multiple times per
    // iteration; a hard-closed connection must contribute exactly one timeout.
    {
        ServerConfig config = valid_config();
        config.auth_timeout_ms = 5000;
        config.idle_timeout_ms = 500;
        FakeClock clock(1'000'000);
        ServerHarness harness(config, clock.function());
        harness.start();
        TcpClient client = harness.connect_client();
        client.send_all(login_request("login", "timeout-idle.1"));
        JsonDoc login_doc(read_line_required(client));
        MP_CHECK(test, jstring(login_doc.root(), "result") ==
                           std::optional<std::string>{"ok"});
        clock.set(1'000'500);
        MP_CHECK(test, client.wait_eof(2000));
        harness.stop();
        const auto metrics = harness.metrics();
        MP_EQ(test, metrics.idle_timeouts, 1u);
        MP_EQ(test, metrics.auth_timeouts, 0u);
        MP_EQ(test, metrics.connections_closed, 1u);
    }
    {
        ServerConfig config = valid_config();
        config.auth_timeout_ms = 500;
        config.idle_timeout_ms = 5000;
        FakeClock clock(2'000'000);
        ServerHarness harness(config, clock.function());
        harness.start();
        TcpClient client = harness.connect_client();
        // A malformed frame forces a response, proving the server has accepted
        // the connection and stamped its accepted_ms before the clock moves.
        client.send_all("not json\n");
        JsonDoc error_doc(read_line_required(client));
        MP_EQ(test, jerror_code(error_doc.root()),
              std::optional<std::int64_t>{-32700});
        clock.set(2'000'500);
        MP_CHECK(test, client.wait_eof(2000));
        harness.stop();
        const auto metrics = harness.metrics();
        MP_EQ(test, metrics.auth_timeouts, 1u);
        MP_EQ(test, metrics.idle_timeouts, 0u);
        MP_EQ(test, metrics.connections_closed, 1u);
    }
}

void test_listener_start_restrictions(mp_test::Runner& test) {
    auto make_source = [] {
        auto source = std::make_unique<MockTemplateSource>(4);
        return source;
    };
    {
        auto config = valid_config();
        config.mock_mode = false;
        Server server(config, make_source(), std::make_unique<MockCandidateSink>(2));
        std::string error;
        MP_CHECK(test, !server.start(error));
        MP_CHECK(test, error.find("mock-mode") != std::string::npos);
        MP_CHECK(test, !server.listening() && server.bound_port() == 0);
    }
    {
        auto config = valid_config();
        config.bind_address = "0.0.0.0";
        Server server(config, make_source(), std::make_unique<MockCandidateSink>(2));
        std::string error;
        MP_CHECK(test, !server.start(error));
        MP_CHECK(test, error.find("loopback") != std::string::npos);
    }
    {
        auto config = valid_config();
        config.port = 14650;
        Server server(config, make_source(), std::make_unique<MockCandidateSink>(2));
        std::string error;
        MP_CHECK(test, !server.start(error));
        MP_CHECK(test, error.find("ephemeral") != std::string::npos);
    }
    {
        auto config = valid_config();
        Server server(config, nullptr, std::make_unique<MockCandidateSink>(2));
        std::string error;
        MP_CHECK(test, !server.start(error));
    }
    {
        auto config = valid_config();
        Server server(config, make_source(), nullptr);
        std::string error;
        MP_CHECK(test, !server.start(error));
    }
    {
        auto config = valid_config();
        Server server(config, make_source(), std::make_unique<MockCandidateSink>(2));
        std::string error;
        MP_CHECK(test, server.start(error));
        MP_CHECK(test, server.listening());
        MP_CHECK(test, server.bound_port() > 0);
        server.request_stop();
        server.run();
        MP_CHECK(test, !server.listening());
        MP_CHECK(test, server.metrics().uptime_ms <= 10000u);
    }
}

} // namespace

int main(int argc, char** argv) {
    mp_test::Runner test("mp-server-core-tests");
    try {
        if (argc < 3) throw std::invalid_argument("expected fixture txt and block paths");
        const auto fixture = mp_server_test::load_fixture(argv[1], argv[2]);
        test_config_validation(test);
        test_mainnet_config(test);
    test_live_submission_config(test);
        test_cli_parsing(test);
        test_sources_and_sink(test);
        test_immutable_validation_and_exhaustion(test, fixture);
        test_timeout_telemetry_counts_each_closure_once(test);
        test_listener_start_restrictions(test);
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << error.what() << '\n';
        return 1;
    }
    return test.finish();
}
