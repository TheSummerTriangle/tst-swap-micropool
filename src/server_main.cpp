// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Swap MicroPool contributors
#include "tst/micropool/candidate_sink.hpp"
#include "tst/micropool/daemon_bridge.hpp"
#include "tst/micropool/server.hpp"
#include "tst/micropool/server_config.hpp"
#include "tst/micropool/template_source.hpp"

#include <atomic>
#include <csignal>
#include <cstdint>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

namespace {

volatile std::sig_atomic_t signal_stop = 0;

// MP-007B P1-A: the owner loop no longer polls every 20 ms, and on a
// multi-threaded process the signal may be delivered to a worker thread, so
// the handler wakes the owner loop explicitly (Server::wake() is
// async-signal-safe: one lock-free atomic exchange and one write()).
std::atomic<tst::micropool::Server*> signal_server{nullptr};
static_assert(std::atomic<tst::micropool::Server*>::is_always_lock_free);

void handle_signal(int) {
    signal_stop = 1;
    if (auto* server = signal_server.load(std::memory_order_acquire)) server->wake();
}

#if defined(_WIN32)
BOOL WINAPI handle_console_ctrl(DWORD type) {
    switch (type) {
    case CTRL_C_EVENT:
    case CTRL_BREAK_EVENT:
    case CTRL_CLOSE_EVENT:
    case CTRL_LOGOFF_EVENT:
    case CTRL_SHUTDOWN_EVENT:
        handle_signal(0);
        return TRUE;
    default:
        return FALSE;
    }
}
#endif

void print_help() {
    std::cout
        << "TST Swap MicroPool headless server (mock, isolated testnet/fakechain, or opt-in mainnet)\n"
        << "Requires exactly one of --mock-mode, --live-isolated or --mainnet.\n"
        << "Loopback is the safe default bind; mock/live-isolated use ephemeral port 0.\n"
        << "Usage: mp-micropool-server (--mock-mode | --live-isolated | --mainnet) [options]\n"
        << "  --mainnet                   explicit opt-in self-hosted mainnet solo pool\n"
        << "  --bind ADDRESS              literal IPv4 loopback (default 127.0.0.1); mainnet also\n"
        << "                              accepts explicit RFC1918 private LAN with --allow-private-lan\n"
        << "  --allow-private-lan         deliberate private LAN listener opt-in (mainnet only)\n"
        << "  --port N                    persistent mainnet listening port (nonzero);\n"
        << "                              mock/live-isolated require ephemeral port 0\n"
        << "  --fixture-dir PATH          retained MP-002 fixture directory\n"
        << "  --fixture-height N          historical fixture height for mock template\n"
        << "  --nonce-epoch N --nonce-first-sequence N\n"
        << "  --max-connections N --max-authenticated-sessions N\n"
        << "  --max-frame-bytes N --max-read-chunk-bytes N\n"
        << "  --max-pending-frames N --max-pending-output-bytes N --max-global-output-bytes N\n"
        << "  --max-requests-per-iteration N --max-requests-per-connection N\n"
        << "  --max-template-events N\n"
        << "  --auth-timeout-ms N --idle-timeout-ms N --job-ttl-ms N --template-ttl-ms N\n"
        << "  --max-replay-entries N --max-history N --max-retained-templates N\n"
        << "  --candidate-sink-capacity N --max-outstanding-receipts N\n"
        << "  --verification-window-ms N --max-verifications-per-connection N\n"
        << "  --max-limited-replies-per-connection N\n"
        << "  --max-verifications-global N --max-verifications-per-iteration N\n"
        << "  --protocol-error-limit N\n"
        << "  --initial-session-counter N --initial-generation-counter N --initial-wire-counter N\n"
        << "  --max-aggregate-template-bytes N\n"
        << "  --mock-rpc-port N --mock-rpc-host 127.0.0.1 --mock-rpc-wallet-address LABEL\n"
        << "  --live-isolated (read-side bridge to an isolated testnet/regtest daemon)\n"
        << "  --live-submit-blocks                     explicit opt-in to submit blocks to that isolated daemon\n"
        << "                                           (requires --live-isolated, testnet/fakechain, persistence)\n"
        << "  --daemon-rpc-port N --daemon-rpc-host 127.0.0.1 --daemon-wallet-address ADDR\n"
        << "  --daemon-expected-nettype testnet|fakechain|mainnet [--daemon-single-node]\n"
        << "                              mainnet requires --mainnet and validates daemon nettype/flags\n"
        << "  --tip-poll-interval-ms N --template-poll-interval-ms N\n"
        << "  --rpc-timeout-ms N --rpc-connect-timeout-ms N\n"
        << "  --status-stale-ms N --template-freshness-ms N --outage-invalidate-ms N\n"
        << "  --template-timestamp-tolerance-ms N   (default 15000; 0 = republish on every timestamp change)\n"
        << "  --timestamp-refresh-grace-ms N        (default 30000; 0 = disable predecessor credit)\n"
        << "  --retry-initial-ms N --retry-max-ms N\n"
        << "  --max-rpc-response-bytes N --max-json-arena-bytes N\n"
        << "  --max-http-header-bytes N --max-http-header-lines N --max-http-header-line-bytes N\n"
        << "  --max-pending-bridge-events N --max-pending-template-bytes N\n"
        << "  --mock-submit-blocks --mock-submission-expected-block-hash HEX\n"
        << "  --volatile-mock-submission               authorize mock submission without persistence\n"
        << "                                           (no restart-safe nonce/at-most-once guarantee)\n"
        << "  --candidate-admission-reserve N --archive-hold-ms N\n"
        << "  --stale-candidate-depth N --max-archived-summaries N\n"
        << "  --archived-reconcile-interval-ms N --archived-reconcile-window-blocks N\n"
        << "  --reconciliation-interval-ms N --eligibility-retry-ms N\n"
        << "  --submission-owner-deadline-ms N\n"
        << "  --max-block-candidates N --max-pending-submissions N\n"
        << "  --max-unknown-outcomes N --max-reconciliation-work N\n"
        << "  --max-dedup-identities N --max-candidate-serialized-block-bytes N\n"
        << "  --max-evidence-records N --max-saturation-evidence N\n"
        << "  --max-submission-request-body-bytes N\n"
        << "  --max-submission-response-bytes N\n"
        << "  --log-level off|error|warn|info|debug\n"
        << "  --config PATH                           local JSON config (schema v1; flags after override)\n"
        << "  --telemetry-snapshot PATH               optional local read-only telemetry snapshot file\n"
        << "  --telemetry-snapshot-interval-ms N      snapshot interval (100..3600000 ms; default 1000)\n"
        << "  --persistence-enabled                    enable SQLite persistence\n"
        << "  --persistence-database-path PATH         database file (default: micropool.db)\n"
        << "  --persistence-create-new                 require creating a brand-new database\n"
        << "  --persistence-open-existing              require reopening an initialized database\n"
        << "  --persistence-open-or-create             explicit open-or-create mode (default)\n"
        << "  --persistence-wal-mode                   enable WAL mode (default: on)\n"
        << "  --persistence-synchronous-full           synchronous=FULL (default: on)\n"
        << "  --persistence-wal-autocheckpoint-pages N WAL checkpoint threshold (default: 1000)\n"
        << "  --persistence-max-pending-commands N     worker command queue (default: 256)\n"
        << "  --persistence-max-pending-completions N  worker completion queue (default: 256)\n"
        << "  --persistence-max-candidates N           max admitted candidates (default: 10000)\n"
        << "  --persistence-max-templates N            max deduplicated templates (default: 10000)\n"
        << "  --persistence-max-submission-attempts-per-candidate N  (default: 32)\n"
        << "  --persistence-max-chain-evidence-per-candidate N  (default: 64)\n"
        << "  --persistence-max-total-submission-attempts N  (default: 100000)\n"
        << "  --persistence-max-total-chain-evidence N  (default: 200000)\n"
        << "  --persistence-integrity-check-on-open    run integrity_check on start (default: on)\n"
        << "  --persistence-busy-timeout-ms N          SQLite busy timeout ms (default: 5000)\n"
        << "  --persistence-max-page-count N           0=SQLite default; bounded page cap\n"
        << "  --persistence-critical-reserve N         queue slots reserved for critical writes (default: 16)\n"
        << "  --persistence-admission-reserve N        durable rows kept for in-flight finds (default: 2)\n"
        << "  --persistence-acknowledge-saturation     clear a durable saturation latch at open\n"
        << "Default --live-isolated and --mainnet are read-only. Mock submission stays isolated\n"
        << "to loopback mock fixtures with an explicit expected block hash; live submission\n"
        << "requires --live-submit-blocks, persistence and a matching daemon network identity.\n"
        << "Mainnet always requires persistence and a persistent listening port.\n";
}

} // namespace

int main(int argc, char** argv) {
    using namespace tst::micropool;
    ServerConfig config;
    bool help = false;
    std::string error;
    if (!parse_server_config(argc, argv, config, help, error)) {
        std::cerr << "config error: " << error << '\n';
        return 2;
    }
    if (help) {
        print_help();
        return 0;
    }
    const auto validation = validate_server_config(config);
    if (!validation.ok) {
        std::cerr << "config error: " << validation.error << '\n';
        return 2;
    }

    std::unique_ptr<TemplateSource> source;
    std::string source_mode = "fixture";
    DaemonBridgeConfig bridge_config;
    if (make_daemon_bridge_config(config, bridge_config)) {
        try {
            source = std::make_unique<DaemonTemplateSource>(std::move(bridge_config));
        } catch (const std::exception& error) {
            std::cerr << "bridge config error: " << error.what() << '\n';
            return 2;
        }
        source_mode = config.mainnet
                          ? "mainnet_bridge"
                          : (config.live_isolated ? "live_isolated_bridge"
                                                  : "mock_rpc_bridge");
    } else {
        const std::string base = config.fixture_dir + "/swap-mainnet-" +
                                 std::to_string(config.fixture_height);
        const auto loaded = load_fixture_template(
            base + ".txt", base + ".block",
            "mock-fixture-" + std::to_string(config.fixture_height));
        if (!loaded.ok) {
            std::cerr << "fixture error: " << loaded.error << '\n';
            return 2;
        }
        auto mock_source = std::make_unique<MockTemplateSource>(16);
        if (!mock_source->publish(loaded.publication)) {
            std::cerr << "fixture error: mock template queue is full\n";
            return 2;
        }
        source = std::move(mock_source);
    }
    auto sink = std::make_unique<MockCandidateSink>(config.max_candidate_sink_capacity);
    Server server(config, std::move(source), std::move(sink),
                  [](LogLevel level, std::string_view line) {
                      std::cerr << describe(level) << ' ' << line << '\n';
                  });
    if (!server.start(error)) {
        std::cerr << "start error: " << error << '\n';
        return 2;
    }
    std::cout << "{\"event\":\"listening\",\"address\":\"" << config.bind_address
              << "\",\"port\":" << server.bound_port()
              << ",\"mode\":\""
              << (config.mainnet
                      ? "mainnet"
                      : (config.live_isolated ? "live_isolated" : "mock"))
              << "\",\"template_source\":\"" << source_mode
              << "\",\"daemon_submission\":"
              << (config.mock_submit_blocks
                      ? "\"mock_fixture_only\""
                      : (config.live_submit_blocks
                             ? (config.mainnet ? "\"mainnet_opt_in\""
                                               : "\"live_isolated_opt_in\"")
                             : "false"))
              << ",\"block_lifecycle_measurement\":\""
              << (config.mainnet
                      ? "mainnet"
                      : (config.live_isolated ? "live_isolated" : "mock"))
              << "\"}" << std::endl;

    signal_server.store(&server, std::memory_order_release);
    std::signal(SIGINT, handle_signal);
    std::signal(SIGTERM, handle_signal);
#if defined(_WIN32)
    SetConsoleCtrlHandler(handle_console_ctrl, TRUE);
#endif
    server.run([] { return signal_stop != 0; });
#if defined(_WIN32)
    SetConsoleCtrlHandler(handle_console_ctrl, FALSE);
#endif
    // run() has returned; later signals only set the flag. The server (and
    // its wake handle) outlives this point until main() returns.
    signal_server.store(nullptr, std::memory_order_release);
    const char* const measurement_prefix =
        config.mainnet ? "mainnet" : (config.live_isolated ? "live_isolated" : "mock");
    std::cerr << "{\"event\":\"metrics\",\"measurement\":\"" << measurement_prefix << "_server\",\"data\":"
              << format_server_metrics(server.metrics()) << "}\n";
    const auto bridge_json = server.bridge_telemetry_json();
    if (!bridge_json.empty()) {
        std::cerr << "{\"event\":\"bridge_telemetry\",\"measurement\":\"" << source_mode << "\",\"data\":"
                  << bridge_json << "}\n";
    }
    std::cerr << "{\"event\":\"block_lifecycle_metrics\",\"measurement\":\"" << measurement_prefix << "_block_lifecycle\",\"data\":"
              << server.block_lifecycle_metrics_json() << "}\n";
    return 0;
}
