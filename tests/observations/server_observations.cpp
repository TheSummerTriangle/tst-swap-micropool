// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Swap MicroPool contributors
#include "server_test_support.hpp"
#include "tst/micropool/verification.hpp"
#include "test_support.hpp"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <iomanip>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

using namespace tst::micropool;
using namespace mp_server_test;

namespace {

using Clock = std::chrono::steady_clock;

std::uint64_t ns_since(Clock::time_point start) {
    return static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - start).count());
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

std::string job_id_of(const std::string& line) {
    JsonDoc doc(line);
    auto* id = jfield(jfield(doc.root(), "result"), "job_id");
    if (!id) throw std::runtime_error("missing job_id");
    if (yyjson_is_str(id)) return std::string(yyjson_get_str(id), yyjson_get_len(id));
    return std::string(yyjson_get_raw(id), yyjson_get_len(id));
}

ServerConfig observation_config() {
    ServerConfig config;
    config.mock_mode = true;
    config.nonce_epoch = 0;
    config.nonce_first_sequence = 176515;
    config.auth_timeout_ms = 10000;
    config.idle_timeout_ms = 30000;
    config.job_ttl_ms = 0;
    config.log_level = LogLevel::off;
    config.max_connections = 16;
    config.max_authenticated_sessions = 16;
    config.max_requests_per_iteration = 64;
    config.max_requests_per_connection_per_iteration = 16;
    config.verification_window_ms = 1000000;
    config.max_verifications_per_connection_per_window = 100000;
    config.max_verifications_global_per_window = 1000000;
    config.max_verifications_per_iteration = 16;
    config.max_replay_entries_per_job = 4096;
    return config;
}

} // namespace

int main(int argc, char** argv) {
    try {
        if (argc < 3) throw std::invalid_argument("expected fixture txt and block");
        const auto fixture = load_fixture(argv[1], argv[2]);

        // Pure CPU consensus verification latency on the historical fixture.
        std::vector<std::uint64_t> consensus_ns;
        for (int i = 0; i < 200; ++i) {
            const auto start = Clock::now();
            const auto evaluation = evaluate_proof(
                fixture.hashing_blob, fixture.nonce, fixture.proof,
                UInt128::from_u64(1), UInt128::from_u64(2));
            const auto elapsed = ns_since(start);
            if (evaluation.outcome != VerificationOutcome::network_block_candidate)
                throw std::runtime_error("consensus fixture unexpected outcome");
            consensus_ns.push_back(elapsed);
        }
        const auto consensus = summarize(std::move(consensus_ns));

        // Mock template publication -> job queue latency (server owner metric).
        ServerConfig config = observation_config();
        ServerHarness harness(config);
        harness.set_initial_publication(fixture_publication(fixture, "obs-0"));
        harness.start();
        TcpClient client = harness.connect_client();
        client.send_all(login_request("o1", "obs1"));
        JsonDoc login_doc(read_line_required(client));
        if (jstring(login_doc.root(), "result") != std::optional<std::string>{"ok"})
            throw std::runtime_error("observation login failed");
        client.send_all(job_request("o2"));
        const auto first_job_line = read_line_required(client);
        (void)job_id_of(first_job_line);
        constexpr int publish_count = 20;
        std::vector<std::uint64_t> publish_to_client_ns;
        for (int i = 1; i <= publish_count; ++i) {
            const auto start = Clock::now();
            const auto pub = fixture_publication(fixture, "obs-" + std::to_string(i));
            if (!harness.source().publish(pub)) throw std::runtime_error("publish queue full");
            const auto push = read_line_required(client);
            JsonDoc doc(push);
            if (jstring(doc.root(), "id") != std::optional<std::string>{"Stratum"})
                throw std::runtime_error("push id mismatch");
            publish_to_client_ns.push_back(ns_since(start));
        }
        harness.stop();
        const auto publish_metrics = harness.metrics();
        const auto publish_to_client = summarize(std::move(publish_to_client_ns));

        // Multi-client job response responsiveness (8 simultaneous clients).
        std::vector<std::uint64_t> multi_client_ns;
        {
            ServerConfig mc = observation_config();
            ServerHarness mc_harness(mc);
            mc_harness.set_initial_publication(fixture_publication(fixture, "obs-mc-0"));
            mc_harness.start();
            std::vector<TcpClient> clients;
            for (int i = 0; i < 8; ++i) {
                TcpClient c = mc_harness.connect_client();
                c.send_all(login_request("ml" + std::to_string(i), "mcworker" + std::to_string(i)));
                JsonDoc doc(read_line_required(c));
                if (jstring(doc.root(), "result") != std::optional<std::string>{"ok"})
                    throw std::runtime_error("multi-client login failed");
                c.send_all(job_request("mj" + std::to_string(i)));
                (void)read_line_required(c);
                clients.push_back(std::move(c));
            }
            const auto start = Clock::now();
            for (int i = 0; i < 8; ++i) clients[static_cast<std::size_t>(i)].send_all(job_request("mr" + std::to_string(i)));
            for (int i = 0; i < 8; ++i) {
                const auto line = read_line_required(clients[static_cast<std::size_t>(i)]);
                JsonDoc doc(line);
                if (jstring(doc.root(), "id") != std::optional<std::string>{"mr" + std::to_string(i)})
                    throw std::runtime_error("multi-client response id mismatch");
                multi_client_ns.push_back(ns_since(start));
            }
            mc_harness.stop();
        }
        // Each sample above is cumulative; convert to approximate max arrival.
        const auto multi_client = summarize(std::move(multi_client_ns));

        // Slow-client bounded output queue high-water observation.
        {
            ServerConfig slow = observation_config();
            slow.max_pending_output_bytes = 2048;
            slow.max_global_output_bytes = 8192;
            slow.max_pending_frames_per_connection = 512;
            slow.max_requests_per_iteration = 32;
            slow.max_requests_per_connection_per_iteration = 8;
            ServerHarness slow_harness(slow);
            slow_harness.set_initial_publication(fixture_publication(fixture, "obs-slow-0"));
            slow_harness.start();
            TcpClient slow_client = slow_harness.connect_client(1024);
            slow_client.send_all(login_request("s1", "slowobserver"));
            JsonDoc doc(read_line_required(slow_client));
            if (jstring(doc.root(), "result") != std::optional<std::string>{"ok"})
                throw std::runtime_error("slow login failed");
            std::string burst;
            for (int i = 0; i < 200; ++i) burst += job_request("q" + std::to_string(i));
            slow_client.send_all(burst);
            std::this_thread::sleep_for(std::chrono::milliseconds(300));
            slow_harness.stop();
            const auto metrics = slow_harness.metrics();
            std::cout << "{\"measurement_type\":\"mp003_development_observations\","
                         "\"scope\":\"CPU-only isolated loopback; not MP-007 qualification\",";
            print_latency("pure_consensus_verification", consensus);
            std::cout << ",";
            print_latency("mock_template_publish_to_client", publish_to_client);
            std::cout << ",\"mock_template_publish_to_job_queue\":{\"samples\":" << publish_metrics.mock_template_latency_samples
                      << ",\"last_ns\":" << publish_metrics.mock_template_latency_last_ns
                      << ",\"max_ns\":" << publish_metrics.mock_template_latency_max_ns
                      << ",\"avg_ns\":" << (publish_metrics.mock_template_latency_samples
                              ? publish_metrics.mock_template_latency_total_ns /
                                    publish_metrics.mock_template_latency_samples
                              : 0u)
                      << "},";
            print_latency("multi_client_job_response_cumulative_arrival", multi_client);
            std::cout << ",\"slow_client_bounds\":{\"pending_frames_high_water\":"
                      << metrics.pending_frames_high_water
                      << ",\"output_queue_high_water_bytes\":" << metrics.output_queue_high_water_bytes
                      << ",\"global_output_high_water_bytes\":" << metrics.global_output_high_water_bytes
                      << ",\"queue_saturation_events\":" << metrics.queue_saturation
                      << ",\"connections_closed\":" << metrics.connections_closed
                      << "}"
                      << "}\n";
        }
    } catch (const std::exception& error) {
        std::cerr << "observation failure: " << error.what() << '\n';
        return 1;
    }
    return 0;
}
