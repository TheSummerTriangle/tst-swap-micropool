// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Swap MicroPool contributors
#include "daemon_test_support.hpp"
#include "server_test_support.hpp"
#include "test_support.hpp"

#include "tst/micropool/block_submission.hpp"
#include "tst/micropool/daemon_bridge.hpp"
#include "tst/micropool/mock_chain.hpp"
#include "tst/micropool/server.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <iostream>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

using namespace tst::micropool;
using namespace mp_daemon_test;
using namespace mp_server_test;

namespace {

using Clock = std::chrono::steady_clock;

std::uint64_t ns_since(Clock::time_point start) {
    return static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - start)
            .count());
}

struct LatencySummary {
    std::uint64_t samples = 0;
    std::uint64_t min_ns = 0;
    std::uint64_t median_ns = 0;
    std::uint64_t p95_ns = 0;
    std::uint64_t max_ns = 0;
};

LatencySummary summarize(std::vector<std::uint64_t> values) {
    if (values.empty()) return {};
    std::sort(values.begin(), values.end());
    LatencySummary out;
    out.samples = values.size();
    out.min_ns = values.front();
    out.median_ns = values[values.size() / 2];
    out.p95_ns = values[(values.size() * 95) / 100];
    out.max_ns = values.back();
    return out;
}

void print_latency(const char* name, const LatencySummary& value) {
    std::cout << "\"" << name << "\":{\"samples\":" << value.samples
              << ",\"min_ns\":" << value.min_ns
              << ",\"p50_ns\":" << value.median_ns
              << ",\"p95_ns\":" << value.p95_ns
              << ",\"max_ns\":" << value.max_ns << "}";
}

ServerConfig base_config(const Hash32& expected_hash) {
    ServerConfig config;
    config.mock_mode = true;
    config.mock_rpc_host = "127.0.0.1";
    config.mock_rpc_wallet_address = "mock-wallet-address";
    config.mock_submit_blocks = true;
    config.volatile_mock_submission = !config.persistence_enabled;
    config.mock_submission_expected_block_hash = encode_hex(
        std::span<const std::uint8_t>(expected_hash.data(), expected_hash.size()));
    config.nonce_epoch = 0;
    config.nonce_first_sequence = 176515;
    config.auth_timeout_ms = 5000;
    config.idle_timeout_ms = 30000;
    config.job_ttl_ms = 0;
    config.template_ttl_ms = 0;
    config.log_level = LogLevel::info;
    config.max_connections = 16;
    config.max_authenticated_sessions = 16;
    config.max_history = 64;
    config.tip_poll_interval_ms = 20;
    config.template_poll_interval_ms = 20;
    config.rpc_timeout_ms = 120;
    config.rpc_connect_timeout_ms = 50;
    config.status_stale_ms = 1200;
    config.template_freshness_ms = 5000;
    config.outage_invalidate_ms = 1500;
    config.retry_initial_ms = 10;
    config.retry_max_ms = 80;
    config.reconciliation_interval_ms = 20;
    config.eligibility_retry_ms = 20;
    config.submission_owner_deadline_ms = 500;
    config.max_pending_template_bytes = 8 * 1024 * 1024;
    return config;
}

DaemonBridgeConfig bridge_from(const ServerConfig& c) {
    DaemonBridgeConfig bridge;
    bridge.host = c.mock_rpc_host;
    bridge.port = c.mock_rpc_port;
    bridge.wallet_address = c.mock_rpc_wallet_address;
    bridge.tip_poll_interval_ms = c.tip_poll_interval_ms;
    bridge.template_poll_interval_ms = c.template_poll_interval_ms;
    bridge.request_timeout_ms = c.rpc_timeout_ms;
    bridge.connect_timeout_ms = c.rpc_connect_timeout_ms;
    bridge.status_stale_ms = c.status_stale_ms;
    bridge.template_freshness_ms = c.template_freshness_ms;
    bridge.outage_invalidate_ms = c.outage_invalidate_ms;
    bridge.retry_initial_ms = c.retry_initial_ms;
    bridge.retry_max_ms = c.retry_max_ms;
    bridge.max_rpc_response_bytes = c.max_rpc_response_bytes;
    bridge.max_json_arena_bytes = c.max_json_arena_bytes;
    bridge.max_http_header_bytes = c.max_http_header_bytes;
    bridge.max_http_header_lines = c.max_http_header_lines;
    bridge.max_http_header_line_bytes = c.max_http_header_line_bytes;
    bridge.max_pending_events = c.max_pending_bridge_events;
    bridge.max_pending_template_bytes = c.max_pending_template_bytes;
    return bridge;
}

class ObsServerHarness {
public:
    ObsServerHarness(ServerConfig config, ServerTestHooks hooks = {})
        : config_(std::move(config)), hooks_(std::move(hooks)) {}
    ~ObsServerHarness() { stop(); }

    void start() {
        source_ = std::make_unique<DaemonTemplateSource>(bridge_from(config_));
        sink_ = new MockCandidateSink(config_.max_candidate_sink_capacity);
        std::unique_ptr<CandidateSink> sink_owner(sink_);
        server_ = std::make_unique<Server>(
            config_, std::move(source_), std::move(sink_owner),
            [this](LogLevel, std::string_view line) {
                std::lock_guard<std::mutex> lock(log_mutex_);
                logs_.push_back({Clock::now(), std::string(line)});
            },
            ServerMonotonicClock{}, hooks_);
        std::string error;
        if (!server_->start(error))
            throw std::runtime_error("observation server start failed: " + error);
        port_ = server_->bound_port();
        thread_ = std::thread([this] { server_->run(); });
    }

    void stop() {
        if (server_) server_->request_stop();
        if (thread_.joinable()) thread_.join();
    }

    TcpClient connect_client() {
        TcpClient client;
        if (!client.connect(port_, 1500))
            throw std::runtime_error("observation client connect failed");
        return client;
    }

    bool wait_for_log(std::string_view needle, Clock::time_point* at = nullptr,
                      int timeout_ms = 5000) {
        const auto deadline = Clock::now() + std::chrono::milliseconds(timeout_ms);
        while (Clock::now() < deadline) {
            {
                std::lock_guard<std::mutex> lock(log_mutex_);
                for (const auto& entry : logs_) {
                    if (entry.line.find(needle) != std::string::npos) {
                        if (at) *at = entry.time;
                        return true;
                    }
                }
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        return false;
    }

    bool wait_until(const std::function<bool()>& predicate, int timeout_ms = 5000) {
        const auto deadline = Clock::now() + std::chrono::milliseconds(timeout_ms);
        while (Clock::now() < deadline) {
            if (predicate()) return true;
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        return predicate();
    }

    bool has_state(BlockState state) {
        for (const auto& snap : server_->block_candidate_snapshots()) {
            if (snap.state == state) return true;
        }
        return false;
    }

    Server& server() { return *server_; }
    BlockLifecycleMetrics lifecycle() { return server_->block_lifecycle_metrics(); }

private:
    struct LogEntry {
        Clock::time_point time;
        std::string line;
    };
    ServerConfig config_;
    ServerTestHooks hooks_;
    std::unique_ptr<DaemonTemplateSource> source_;
    MockCandidateSink* sink_ = nullptr;
    std::unique_ptr<Server> server_;
    std::thread thread_;
    std::uint16_t port_ = 0;
    mutable std::mutex log_mutex_;
    std::vector<LogEntry> logs_;
};

struct JobInfo {
    std::string id;
    std::uint64_t height = 0;
};

JobInfo parse_job(const std::string& line) {
    JsonDoc doc(line);
    auto* result = jfield(doc.root(), "result");
    JobInfo out;
    auto* id = jfield(result, "job_id");
    if (!id) throw std::runtime_error("missing job id");
    if (yyjson_is_str(id)) out.id.assign(yyjson_get_str(id), yyjson_get_len(id));
    else out.id.assign(yyjson_get_raw(id), yyjson_get_len(id));
    const auto height = juint(result, "height");
    if (!height) throw std::runtime_error("missing job height");
    out.height = *height;
    return out;
}

std::string read_correlated(TcpClient& client, const std::string& id) {
    while (true) {
        const auto line = read_line_required(client, 4000);
        JsonDoc doc(line);
        if (jstring(doc.root(), "id") == std::optional<std::string>{id}) return line;
        if (jstring(doc.root(), "id") == std::optional<std::string>{"Stratum"})
            continue;
    }
}

void login_and_job(TcpClient& client, const std::string& label, JobInfo& job) {
    client.send_all(login_request("l1", label));
    JsonDoc login(read_correlated(client, "l1"));
    if (jstring(login.root(), "result") != std::optional<std::string>{"ok"})
        throw std::runtime_error("observation login failed");
    client.send_all(job_request("j1"));
    job = parse_job(read_correlated(client, "j1"));
}

void submit_ok(TcpClient& client, const JobInfo& job, const FixtureData& fixture) {
    client.send_all(submit_request("s1", job.height, "\"" + job.id + "\"",
                                   fixture.nonce, fixture.proof));
    JsonDoc doc(read_correlated(client, "s1"));
    if (jstring(doc.root(), "result") != std::optional<std::string>{"ok"})
        throw std::runtime_error("observation submit failed");
}

struct SubmitSetup {
    std::unique_ptr<Nonce8Allocator> allocator;
    std::unique_ptr<JobRegistry> registry;
    std::shared_ptr<const TemplateSnapshot> snapshot;
    std::optional<VerificationReceipt> receipt;
    CandidateBlockResult built;
    FreshChainState chain;
    Hash32 expected_hash{};
    std::uint64_t height = 0;
    Hash32 previous_hash{};

    explicit SubmitSetup(const FixtureData& fixture) {
        allocator = std::make_unique<Nonce8Allocator>(0, 176515);
        registry = std::make_unique<JobRegistry>(*allocator);
        const auto parsed = parse_block_template(fixture.block);
        if (!parsed) throw std::runtime_error("observation fixture parse failed");
        height = parsed.value.coinbase_height;
        previous_hash = parsed.value.header.previous_hash;
        TemplatePublication pub = fixture_publication(fixture, "obs-mp005");
        const auto admitted = admit_block_template(
            pub.template_id, pub.block_template_blob, pub.block_hashing_blob,
            pub.metadata);
        if (!admitted) throw std::runtime_error("observation template admission failed");
        snapshot = admitted.snapshot;
        auto opened = registry->open_session("obs-worker");
        if (opened.status != SessionOpenStatus::opened)
            throw std::runtime_error("observation open_session failed");
        IssueJobRequest issue;
        issue.session = opened.session;
        issue.template_ref = snapshot;
        issue.share_difficulty = fixture.difficulty;
        issue.issued_unix_ms = 1;
        auto issued = registry->issue(issue);
        if (issued.status != IssueStatus::issued || !issued.job)
            throw std::runtime_error("observation issue failed");
        SubmissionRequest submit;
        submit.session = opened.session;
        submit.wire_id = issued.job->wire_id;
        submit.height = height;
        submit.nonce = fixture.nonce;
        submit.proof = fixture.proof;
        receipt.emplace(begin_and_evaluate_submission(*registry, submit));
        if (!receipt->network_candidate())
            throw std::runtime_error("observation proof not network candidate");
        built = construct_block_from_receipt(*registry, *receipt);
        if (!built) throw std::runtime_error("observation construction failed");
        expected_hash = built.value.block_hash;
        chain.tip_known = true;
        chain.tip_authorized = true;
        chain.synchronized = true;
        chain.tip_height = height;
        chain.top_hash = previous_hash;
        chain.next_difficulty = fixture.difficulty;
        chain.observed_ms = 1000;
        chain.has_tip_deadline = true;
        chain.tip_deadline_ms = 1000000;
        chain.authority_generation = 1;
        chain.daemon_generation = 1;
        chain.current_template = TemplateLeaseIdentity{
            snapshot->template_id(), snapshot->content_digest()};
    }
};

} // namespace

int main(int argc, char** argv) {
    try {
        if (argc < 3) throw std::invalid_argument("expected fixture txt/block");
        const auto fixture = load_fixture(argv[1], argv[2]);
        SubmitSetup setup(fixture);
        const Hash32 expected = setup.expected_hash;

        // Candidate construction latency.
        std::vector<std::uint64_t> construction_ns;
        for (int i = 0; i < 100; ++i) {
            const auto start = Clock::now();
            auto built = construct_block_from_receipt(*setup.registry, *setup.receipt);
            const auto elapsed = ns_since(start);
            if (!built) throw std::runtime_error("construction observation failed");
            construction_ns.push_back(elapsed);
        }
        const auto construction = summarize(std::move(construction_ns));

        // Candidate admission latency.
        CandidateAdmissionGate gate(*setup.registry);
        std::vector<std::uint64_t> admission_ns;
        for (int i = 0; i < 100; ++i) {
            const auto start = Clock::now();
            auto outcome = gate.admit(*setup.receipt, setup.built, setup.chain,
                                      2000, static_cast<std::uint64_t>(i + 1),
                                      std::optional<Hash32>{expected});
            const auto elapsed = ns_since(start);
            if (!outcome.ok) throw std::runtime_error("admission observation failed");
            admission_ns.push_back(elapsed);
        }
        const auto admission = summarize(std::move(admission_ns));

        // Duplicate detection overhead (controller ledger lookup) and storage.
        std::vector<std::uint64_t> duplicate_ns;
        std::uint64_t storage_bytes = 0;
        {
            BlockSubmissionController controller(
                *setup.registry, BlockLifecycleLimits{}, true,
                [](const SubmissionRpcCommand&, std::string&) { return false; },
                BlockLifecycleLogSink{}, 99);
            const auto first = controller.admit_candidate(
                *setup.receipt, setup.built, setup.chain, 2000,
                std::optional<Hash32>{expected});
            if (first.status != CandidateLedgerStatus::admitted)
                throw std::runtime_error("duplicate observation first admit failed");
            for (int i = 0; i < 1000; ++i) {
                const auto start = Clock::now();
                const auto dup = controller.admit_candidate(
                    *setup.receipt, setup.built, setup.chain, 2000,
                    std::optional<Hash32>{expected});
                const auto elapsed = ns_since(start);
                if (dup.status != CandidateLedgerStatus::duplicate)
                    throw std::runtime_error("duplicate observation expected duplicate");
                duplicate_ns.push_back(elapsed);
            }
            storage_bytes = controller.metrics().current.serialized_block_bytes;
        }
        const auto duplicate = summarize(std::move(duplicate_ns));

        // Mock loopback RPC response latency (read-only get_info queries through
        // the bounded mock transport worker; no write capability).
        std::vector<std::uint64_t> mock_rpc_ns;
        {
            const auto parsed_fixture = parse_block_template(fixture.block);
            if (!parsed_fixture) throw std::runtime_error("observation parse failed");
            const std::string top_hex = encode_hex(
                std::span<const std::uint8_t>(
                    parsed_fixture.value.header.previous_hash.data(),
                    parsed_fixture.value.header.previous_hash.size()));
            std::atomic<std::uint64_t> responses{0};
            MockSwapRpcServer rpc([&](const MockRpcRequest& request) {
                responses.fetch_add(1);
                MockHttpSpec spec;
                spec.kind = MockHttpSpec::Kind::raw_response;
                const std::string id = request.id_json.empty() ? "null"
                                                               : request.id_json;
                spec.raw = http_response(
                    200,
                    jsonrpc_result(
                        id, get_info_result_json(setup.height, top_hex)));
                return spec;
            });
            MockSubmissionConfig config;
            config.mock_mode = true;
            config.host = "127.0.0.1";
            config.port = rpc.port();
            config.expected_block_hash_hex = encode_hex(
                std::span<const std::uint8_t>(expected.data(), expected.size()));
            config.request_timeout_ms = 500;
            config.connect_timeout_ms = 100;
            config.max_request_body_bytes = 4 * 1024 * 1024;
            MockSubmissionTransport transport(config);
            for (int i = 0; i < 30; ++i) {
                SubmissionRpcCommand command;
                command.kind = SubmissionRpcKind::get_info;
                command.session_id = transport.session_id();
                command.controller_lifetime = 1;
                command.generation = static_cast<std::uint64_t>(i + 1);
                command.request_id = "mp005-obs-" + std::to_string(i + 1) + "-i";
                const auto start = Clock::now();
                std::string error;
                if (!transport.enqueue(command, error))
                    throw std::runtime_error("observation enqueue failed");
                std::vector<SubmissionRpcResult> results;
                while (true) {
                    if (transport.drain_results(results) && !results.empty()) break;
                    if (ns_since(start) > 2'000'000'000ull)
                        throw std::runtime_error("observation RPC timeout");
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
                }
                mock_rpc_ns.push_back(ns_since(start));
            }
            if (responses.load() != 30u)
                throw std::runtime_error("observation RPC count mismatch");
        }
        const auto mock_rpc_response = summarize(std::move(mock_rpc_ns));

        // Confirmation/maturity reconciliation latency in isolated e2e.
        std::vector<std::uint64_t> confirmation_ns;
        std::vector<std::uint64_t> maturity_ns;
        std::vector<std::uint64_t> submission_attempt_ns;
        std::uint64_t e2e_storage_bytes = 0;
        std::uint64_t fixture_block_bytes = fixture.block.size();
        {
            auto node = std::make_shared<MockChainRpcNode>(make_template_fixture(fixture));
            auto rpc = std::make_unique<MockSwapRpcServer>(
                [node](const MockRpcRequest& req) { return node->handle(req); });
            ServerConfig config = base_config(expected);
            config.mock_rpc_port = rpc->port();
            ObsServerHarness harness(config);
            harness.start();
            if (!harness.wait_for_log("template_published"))
                throw std::runtime_error("observation server template missing");
            TcpClient client = harness.connect_client();
            JobInfo job;
            login_and_job(client, "obs-e2e", job);
            submit_ok(client, job, fixture);
            Clock::time_point attempted_at;
            Clock::time_point accepted_at;
            Clock::time_point confirmed_at;
            if (!harness.wait_for_log("submission_attempted", &attempted_at))
                throw std::runtime_error("observation submission_attempted missing");
            if (!harness.wait_for_log("daemon_accepted", &accepted_at))
                throw std::runtime_error("observation daemon_accepted missing");
            if (accepted_at >= attempted_at)
                submission_attempt_ns.push_back(static_cast<std::uint64_t>(
                    std::chrono::duration_cast<std::chrono::nanoseconds>(
                        accepted_at - attempted_at).count()));
            if (!harness.wait_for_log("block_confirmed", &confirmed_at))
                throw std::runtime_error("observation block_confirmed missing");
            if (confirmed_at >= accepted_at)
                confirmation_ns.push_back(static_cast<std::uint64_t>(
                    std::chrono::duration_cast<std::chrono::nanoseconds>(
                        confirmed_at - accepted_at).count()));
            const auto advance_at = Clock::now();
            node->advance_synthetic(59, 5);
            Clock::time_point matured_at;
            if (!harness.wait_for_log("block_matured", &matured_at))
                throw std::runtime_error("observation block_matured missing");
            if (matured_at >= advance_at)
                maturity_ns.push_back(static_cast<std::uint64_t>(
                    std::chrono::duration_cast<std::chrono::nanoseconds>(
                        matured_at - advance_at).count()));
            e2e_storage_bytes = harness.lifecycle().current.serialized_block_bytes;
            harness.stop();
            rpc->stop();
            rpc.reset();
        }
        const auto submission_attempt = summarize(std::move(submission_attempt_ns));
        const auto confirmation = summarize(std::move(confirmation_ns));
        const auto maturity = summarize(std::move(maturity_ns));

        // Miner-facing responsiveness while a delayed submission RPC is in flight.
        std::vector<std::uint64_t> miner_responsiveness_ns;
        {
            auto node = std::make_shared<MockChainRpcNode>(make_template_fixture(fixture));
            node->set_mode("delayed_accept");
            node->set_delay_ms(250);
            auto rpc = std::make_unique<MockSwapRpcServer>(
                [node](const MockRpcRequest& req) { return node->handle(req); });
            ServerConfig config = base_config(expected);
            config.mock_rpc_port = rpc->port();
            config.rpc_timeout_ms = 600;
            config.submission_owner_deadline_ms = 900;
            ObsServerHarness harness(config);
            harness.start();
            if (!harness.wait_for_log("template_published"))
                throw std::runtime_error("responsive template missing");
            TcpClient client = harness.connect_client();
            JobInfo job;
            login_and_job(client, "obs-resp", job);
            submit_ok(client, job, fixture);
            if (!harness.wait_for_log("submission_attempted"))
                throw std::runtime_error("responsive submission not attempted");
            for (int i = 0; i < 20; ++i) {
                const auto start = Clock::now();
                client.send_all(job_request("rq" + std::to_string(i)));
                (void)read_correlated(client, "rq" + std::to_string(i));
                miner_responsiveness_ns.push_back(ns_since(start));
            }
            harness.stop();
            rpc->stop();
            rpc.reset();
        }
        const auto miner_responsiveness =
            summarize(std::move(miner_responsiveness_ns));

        // Template acquisition responsiveness while reconciliation RPC is delayed.
        std::vector<std::uint64_t> template_responsiveness_ns;
        {
            auto node = std::make_shared<MockChainRpcNode>(make_template_fixture(fixture));
            node->set_mode("alternative_chain");
            std::atomic<bool> delay_header{true};
            auto rpc = std::make_unique<MockSwapRpcServer>(
                [node, &delay_header](const MockRpcRequest& req) {
                    auto spec = node->handle(req);
                    if (delay_header.load() &&
                        (req.method == "getblockheaderbyhash" ||
                         req.method == "getblockheaderbyheight"))
                        spec.delay_ms += 250;
                    return spec;
                });
            ServerConfig config = base_config(expected);
            config.mock_rpc_port = rpc->port();
            ObsServerHarness harness(config);
            harness.start();
            if (!harness.wait_for_log("template_published"))
                throw std::runtime_error("template responsiveness initial missing");
            TcpClient client = harness.connect_client();
            JobInfo job;
            login_and_job(client, "obs-tmpl", job);
            submit_ok(client, job, fixture);
            if (!harness.wait_for_log("daemon_accepted"))
                throw std::runtime_error("template responsiveness accept missing");
            // Wait until a reconciliation header query is likely in flight.
            std::this_thread::sleep_for(std::chrono::milliseconds(80));
            const auto variant = make_same_parent_variant(
                make_template_fixture(fixture), 1);
            const auto start = Clock::now();
            node->set_bridge_template(variant);
            Clock::time_point published_at;
            if (!harness.wait_for_log("same_parent_new_template", &published_at, 3000))
                throw std::runtime_error("template responsiveness refresh missing");
            template_responsiveness_ns.push_back(static_cast<std::uint64_t>(
                std::chrono::duration_cast<std::chrono::nanoseconds>(
                    published_at - start).count()));
            delay_header.store(false);
            harness.stop();
            rpc->stop();
            rpc.reset();
        }
        const auto template_responsiveness =
            summarize(std::move(template_responsiveness_ns));

        std::cout << "{\"measurement_type\":\"mp005_development_observations\","
                     "\"scope\":\"CPU-only isolated loopback mock RPC; preliminary "
                     "development observations, not MP-007 qualification or "
                     "production targets\",";
        print_latency("candidate_construction", construction);
        std::cout << ",";
        print_latency("candidate_admission", admission);
        std::cout << ",";
        print_latency("duplicate_detection", duplicate);
        std::cout << ",";
        print_latency("mock_rpc_response", mock_rpc_response);
        std::cout << ",";
        print_latency("mock_submission_attempt_to_ack", submission_attempt);
        std::cout << ",";
        print_latency("confirmation_reconciliation", confirmation);
        std::cout << ",";
        print_latency("maturity_reconciliation", maturity);
        std::cout << ",";
        print_latency("miner_job_responsiveness_during_delayed_submission",
                      miner_responsiveness);
        std::cout << ",";
        print_latency("template_acquisition_during_delayed_reconciliation",
                      template_responsiveness);
        std::cout << ",\"candidate_storage\":{\"fixture_serialized_block_bytes\":"
                  << fixture_block_bytes
                  << ",\"controller_candidate_serialized_block_bytes\":"
                  << storage_bytes
                  << ",\"e2e_candidate_serialized_block_bytes\":"
                  << e2e_storage_bytes
                  << ",\"candidate_record_overhead_note\":\"serialized block bytes "
                     "reported separately from retained immutable template snapshot "
                     "budget; one candidate identity retained in dedup ledger\"}}"
                  << std::endl;
    } catch (const std::exception& error) {
        std::cerr << "observations failed: " << error.what() << '\n';
        return 1;
    }
    return 0;
}
