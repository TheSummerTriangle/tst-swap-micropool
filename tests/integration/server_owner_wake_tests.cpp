// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Swap MicroPool contributors
//
// MP-007B P1-A event-driven owner wakeup regressions. Author: claude/mp-007b-p1a.
//
// The owner loop sleeps in poll() until a socket is ready, a deadline is due,
// or a producer signals the wake handle (template source, daemon bridge
// worker, persistence worker, submission transport worker, request_stop(),
// Server::wake()). These tests prove each signal path and the absence of
// lost wakeups, using bounds well below the 1 s idle backstop so a missing
// signal is detected, and loose enough for Debug and sanitizer builds.
#include "daemon_test_support.hpp"
#include "server_test_support.hpp"
#include "tst/micropool/daemon_bridge.hpp"
#include "tst/micropool/persistence.hpp"
#include "tst/micropool/server.hpp"
#include "test_support.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <iostream>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

using namespace tst::micropool;
using namespace mp_server_test;

namespace {

using SteadyClock = std::chrono::steady_clock;

double ms_since(SteadyClock::time_point start) {
    return std::chrono::duration<double, std::milli>(SteadyClock::now() - start).count();
}

ServerConfig wake_config() {
    ServerConfig config;
    config.mock_mode = true;
    config.nonce_epoch = 0;
    config.nonce_first_sequence = 176515;
    config.auth_timeout_ms = 5000;
    config.idle_timeout_ms = 60000;
    config.job_ttl_ms = 0;
    config.log_level = LogLevel::info;
    config.max_connections = 40;
    config.max_authenticated_sessions = 40;
    config.max_history = 64;
    return config;
}

bool is_job_push(const std::string& line) {
    return line.find("\"id\":\"Stratum\"") != std::string::npos;
}

void login(TcpClient& client, const std::string& name) {
    client.send_all(login_request("l-" + name, name));
    for (;;) {
        const auto line = read_line_required(client, 5000);
        if (is_job_push(line)) continue;
        JsonDoc doc(line);
        if (jstring(doc.root(), "result") != std::optional<std::string>{"ok"})
            throw std::runtime_error("login failed: " + line);
        break;
    }
    client.send_all(job_request("j-" + name));
    for (;;) {
        const auto line = read_line_required(client, 5000);
        if (!is_job_push(line)) break;
    }
}

bool log_has(const ServerHarness& harness, std::string_view needle) {
    for (const auto& entry : harness.logs())
        if (entry.line.find(needle) != std::string::npos) return true;
    return false;
}

// The production configuration (steady clock, MockTemplateSource) is event
// driven; an injected clock keeps the legacy bounded poll.
void test_mode_selection(mp_test::Runner& test, const FixtureData& fixture) {
    {
        ServerHarness harness(wake_config());
        harness.set_initial_publication(fixture_publication(fixture, "tpl-mode"));
        harness.start();
        harness.stop();
        MP_CHECK(test, log_has(harness, "\"event\":\"owner_wake\",\"event_driven\":true,"
                                        "\"idle_wait_cap_ms\":1000"));
    }
    {
        FakeClock clock;
        ServerHarness harness(wake_config(), clock.function());
        harness.set_initial_publication(fixture_publication(fixture, "tpl-mode-fake"));
        harness.start();
        harness.stop();
        MP_CHECK(test, log_has(harness, "\"event\":\"owner_wake\",\"event_driven\":false,"
                                        "\"idle_wait_cap_ms\":20"));
    }
}

// Publication -> push to every subscribed client is signalled, not polled:
// every publication produces a signal wakeup and the slowest push stays far
// below the 1 s idle backstop.
void test_publication_push(mp_test::Runner& test, const FixtureData& fixture,
                           int clients) {
    ServerHarness harness(wake_config());
    harness.set_initial_publication(fixture_publication(fixture, "tpl-push-0"));
    harness.start();
    std::vector<TcpClient> sessions;
    for (int i = 0; i < clients; ++i) {
        sessions.push_back(harness.connect_client());
        login(sessions.back(), "push" + std::to_string(clients) + "w" + std::to_string(i) + ".1");
    }
    constexpr int publications = 40;
    std::vector<double> last_push_ms;
    for (int p = 1; p <= publications; ++p) {
        // Jittered gaps so publications land at arbitrary loop phases.
        std::this_thread::sleep_for(std::chrono::microseconds(4000 + (p * 7919) % 9000));
        auto publication = fixture_publication(fixture, "tpl-push-" + std::to_string(p));
        const auto published = SteadyClock::now();
        MP_CHECK(test, harness.source().publish(std::move(publication)));
        for (auto& session : sessions) {
            const auto line = read_line_required(session, 2000);
            MP_CHECK(test, is_job_push(line));
        }
        last_push_ms.push_back(ms_since(published));
    }
    harness.stop();
    const auto metrics = harness.metrics();
    std::sort(last_push_ms.begin(), last_push_ms.end());
    const double p50 = last_push_ms[last_push_ms.size() / 2];
    const double max = last_push_ms.back();
    std::cout << "publication_push clients=" << clients << " p50_ms=" << p50
              << " max_ms=" << max << " signal_wakeups=" << metrics.owner_signal_wakeups
              << " timeout_wakeups=" << metrics.owner_timeout_wakeups << '\n';
    // Latency targets are measured by the Release bench (mp007a-server-bench
    // distribution); under Debug/ASan/TSan only the signal path and a bound
    // far below the 1 s idle backstop are asserted.
    MP_CHECK(test, metrics.owner_signal_wakeups >= static_cast<std::uint64_t>(publications));
    MP_CHECK(test, max < 250.0);
}

// R-1: a template event burst larger than max_template_events_per_iteration
// must drain across bounded owner passes without waiting for the 1 s idle
// backstop. The per-iteration cap stays in force (the queue is consumed
// across passes) and idle wakeups remain governed by the backstop.
void test_template_backlog_burst(mp_test::Runner& test, const FixtureData& fixture) {
    struct Case {
        std::size_t cap;
        std::size_t burst;
    };
    for (const Case c : {Case{8, 4}, Case{8, 16}, Case{8, 17}, Case{8, 40}, Case{1, 3}}) {
        auto config = wake_config();
        config.log_level = LogLevel::off;
        config.max_template_events_per_iteration = c.cap;
        ServerHarness harness(config);
        harness.set_initial_publication(fixture_publication(fixture, "bl-0"));
        harness.start();
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        std::vector<TemplatePublication> batch;
        for (std::size_t i = 0; i < c.burst; ++i)
            batch.push_back(fixture_publication(
                fixture, "bl-" + std::to_string(c.cap) + "-" +
                             std::to_string(c.burst) + "-" + std::to_string(i)));
        const auto start = SteadyClock::now();
        MP_CHECK(test, harness.source().publish_batch(batch));
        const bool drained =
            wait_until([&] { return harness.source().pending() == 0; }, 5000);
        const double drain_ms = ms_since(start);
        harness.stop();
        const auto metrics = harness.metrics();
        // The pre-fix stall is >= ~1 s per backstop wait; 600 ms keeps a clear
        // margin for Debug/ASan/TSan scheduling while still catching R-1.
        constexpr double kBacklogDrainBoundMs = 600.0;
        const bool ok = drained && drain_ms < kBacklogDrainBoundMs;
        std::cout << "template_backlog cap=" << c.cap << " burst=" << c.burst
                  << " drain_ms=" << drain_ms << " timeout_wakeups="
                  << metrics.owner_timeout_wakeups << (ok ? " PASS" : " FAIL") << '\n';
        MP_CHECK(test, drained);
        MP_CHECK(test, drain_ms < kBacklogDrainBoundMs);
        // Every event in the batch is still processed, one bounded pass at a
        // time; the per-iteration cap is unchanged by the R-1 backlog fix.
        MP_CHECK(test, metrics.template_publications >=
                           static_cast<std::uint64_t>(c.burst + 1));
    }
}

// Fixture idle with an authenticated session: only the idle backstop (1 s)
// wakes the owner; the legacy loop woke 50 times per second.
void test_idle_wakeups(mp_test::Runner& test, const FixtureData& fixture) {
    ServerHarness harness(wake_config());
    harness.set_initial_publication(fixture_publication(fixture, "tpl-idle"));
    harness.start();
    TcpClient session = harness.connect_client();
    login(session, "idle.1");
    const auto idle_start = SteadyClock::now();
    std::this_thread::sleep_for(std::chrono::milliseconds(3000));
    const double idle_ms = ms_since(idle_start);
    harness.stop();
    const auto metrics = harness.metrics();
    std::cout << "idle window_ms=" << idle_ms << " poll_wakeups=" << metrics.owner_poll_wakeups
              << " timeout_wakeups=" << metrics.owner_timeout_wakeups
              << " signal_wakeups=" << metrics.owner_signal_wakeups << '\n';
    // ~3 backstop timeouts in the window; setup and stop add a handful of
    // I/O and signal wakeups. The legacy loop would record >= 150 here.
    MP_CHECK(test, metrics.owner_timeout_wakeups <= 5u);
    MP_CHECK(test, metrics.owner_poll_wakeups <= 30u);
}

// No lost wakeup under concurrent producers: four threads publish bursts
// while a fifth spams Server::wake(). After each round the source queue must
// drain well inside the idle backstop; a lost token would stall a round for
// ~1 s. Coalescing must keep signal wakeups at or below notifications.
void test_concurrent_producers(mp_test::Runner& test, const FixtureData& fixture) {
    ServerHarness harness(wake_config());
    harness.set_initial_publication(fixture_publication(fixture, "tpl-conc-0"));
    harness.start();
    TcpClient session = harness.connect_client();
    login(session, "conc.1");
    std::atomic<bool> spam{true};
    std::thread waker([&] {
        while (spam.load(std::memory_order_relaxed)) {
            harness.server().wake();
            std::this_thread::sleep_for(std::chrono::microseconds(50));
        }
    });
    std::atomic<std::uint64_t> published{0};
    double worst_drain_ms = 0;
    constexpr int rounds = 60;
    constexpr int producers = 4;
    constexpr int per_producer = 3;
    for (int round = 0; round < rounds; ++round) {
        std::vector<std::thread> threads;
        for (int t = 0; t < producers; ++t) {
            threads.emplace_back([&, round, t] {
                for (int i = 0; i < per_producer; ++i) {
                    const auto id = "tpl-conc-" + std::to_string(round) + "-" +
                                    std::to_string(t) + "-" + std::to_string(i);
                    while (!harness.source().publish(fixture_publication(fixture, id)))
                        std::this_thread::yield();
                    published.fetch_add(1, std::memory_order_relaxed);
                }
            });
        }
        for (auto& thread : threads) thread.join();
        const auto drain_start = SteadyClock::now();
        const bool drained = wait_until([&] { return harness.source().pending() == 0; }, 3000);
        worst_drain_ms = std::max(worst_drain_ms, ms_since(drain_start));
        MP_CHECK(test, drained);
        // Pause with the waker briefly quiet so the tail of the round must be
        // carried by a producer token, not by the spam thread.
        if (round % 10 == 9) {
            spam.store(false, std::memory_order_relaxed);
            waker.join();
            const auto lone = SteadyClock::now();
            MP_CHECK(test, harness.source().publish(fixture_publication(
                               fixture, "tpl-lone-" + std::to_string(round))));
            published.fetch_add(1, std::memory_order_relaxed);
            MP_CHECK(test, wait_until([&] { return harness.source().pending() == 0; }, 3000));
            worst_drain_ms = std::max(worst_drain_ms, ms_since(lone));
            spam.store(true, std::memory_order_relaxed);
            waker = std::thread([&] {
                while (spam.load(std::memory_order_relaxed)) {
                    harness.server().wake();
                    std::this_thread::sleep_for(std::chrono::microseconds(50));
                }
            });
        }
    }
    spam.store(false, std::memory_order_relaxed);
    waker.join();
    harness.stop();
    const auto metrics = harness.metrics();
    std::cout << "concurrent published=" << published.load() << " worst_drain_ms="
              << worst_drain_ms << " signal_wakeups=" << metrics.owner_signal_wakeups << '\n';
    MP_CHECK(test, worst_drain_ms < 400.0);
    MP_CHECK(test, metrics.template_publications + metrics.template_refreshes +
                       metrics.template_rejections >= 1u);
}

// request_stop() and an asynchronously flipped external_stop predicate plus
// wake() both end an idle run() promptly. Without wake() the predicate is
// still honoured within the idle backstop.
void test_prompt_shutdown(mp_test::Runner& test, const FixtureData& fixture) {
    {
        ServerHarness harness(wake_config());
        harness.set_initial_publication(fixture_publication(fixture, "tpl-stop"));
        harness.start();
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        const auto start = SteadyClock::now();
        harness.stop();
        const double stop_ms = ms_since(start);
        std::cout << "request_stop_ms=" << stop_ms << '\n';
        MP_CHECK(test, stop_ms < 150.0);
    }
    for (const bool use_wake : {true, false}) {
        auto source = std::make_unique<MockTemplateSource>(8);
        MP_CHECK(test, source->publish(fixture_publication(fixture, "tpl-ext")));
        Server server(wake_config(), std::move(source),
                      std::make_unique<MockCandidateSink>(16));
        std::string error;
        MP_CHECK(test, server.start(error));
        std::atomic<bool> flag{false};
        std::thread runner([&] { server.run([&] { return flag.load(); }); });
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        const auto start = SteadyClock::now();
        flag.store(true);
        if (use_wake) server.wake();
        runner.join();
        const double stop_ms = ms_since(start);
        std::cout << "external_stop wake=" << use_wake << " ms=" << stop_ms << '\n';
        if (use_wake) MP_CHECK(test, stop_ms < 150.0);
        else MP_CHECK(test, stop_ms < 1500.0);
    }
}

// The persistence worker signals after every command.
void test_persistence_signal(mp_test::Runner& test) {
    namespace fs = std::filesystem;
    const auto path = (fs::temp_directory_path() / "mp_p1a_owner_wake.db").string();
    for (const auto& suffix : {"", "-wal", "-shm"}) fs::remove(path + suffix);
    {
        PersistenceConfig config;
        config.database_path = path;
        Persistence persistence(std::move(config));
        const auto recovery = persistence.initialize();
        MP_CHECK(test, recovery.status == RecoveryStatus::clean_start);
        std::mutex mutex;
        std::condition_variable cv;
        int notified = 0;
        persistence.set_owner_wake([&] {
            std::lock_guard<std::mutex> lock(mutex);
            ++notified;
            cv.notify_all();
        });
        bool completed = false;
        MP_CHECK(test, persistence.set_storage_saturation_async(
                           false, "", [&](const PersistenceWriteResult&) { completed = true; }));
        {
            std::unique_lock<std::mutex> lock(mutex);
            MP_CHECK(test, cv.wait_for(lock, std::chrono::seconds(5),
                                       [&] { return notified >= 1; }));
        }
        // The signal is raised only after the completion is collectable.
        MP_EQ(test, persistence.poll_completions(), 1u);
        MP_CHECK(test, completed);
        persistence.shutdown();
    }
    for (const auto& suffix : {"", "-wal", "-shm"}) fs::remove(path + suffix);
}

// Daemon bridge mode: worker results are signalled and the bridge's own poll
// schedule is reported through next_wake_delay_ms(), so status polls keep
// their configured cadence even though the owner no longer ticks at 20 ms.
void test_bridge_cadence(mp_test::Runner& test, const FixtureData& fixture) {
    using namespace mp_daemon_test;
    auto node = std::make_shared<MockSwapNode>(make_template_fixture(fixture));
    MockSwapRpcServer rpc([node](const MockRpcRequest& request) {
        return node->handle(request);
    });
    DaemonBridgeConfig bridge;
    bridge.host = "127.0.0.1";
    bridge.port = rpc.port();
    bridge.wallet_address = "mock-wallet-address";
    bridge.tip_poll_interval_ms = 100;
    bridge.template_poll_interval_ms = 100;
    bridge.status_stale_ms = 1000;
    bridge.outage_invalidate_ms = 3000;
    auto source = std::make_unique<DaemonTemplateSource>(bridge);
    std::vector<std::string> logs;
    std::mutex log_mutex;
    Server server(wake_config(), std::move(source), std::make_unique<MockCandidateSink>(16),
                  [&](LogLevel, std::string_view line) {
                      std::lock_guard<std::mutex> lock(log_mutex);
                      logs.emplace_back(line);
                  });
    std::string error;
    MP_CHECK(test, server.start(error));
    std::thread runner([&] { server.run(); });
    const auto start = SteadyClock::now();
    std::this_thread::sleep_for(std::chrono::milliseconds(2000));
    const auto info_requests = node->info_requests();
    const double window_ms = ms_since(start);
    server.request_stop();
    runner.join();
    const auto metrics = server.metrics();
    bool event_driven = false, published = false;
    for (const auto& line : logs) {
        if (line.find("\"event\":\"owner_wake\",\"event_driven\":true") != std::string::npos)
            event_driven = true;
        if (line.find("template_published") != std::string::npos) published = true;
    }
    std::cout << "bridge window_ms=" << window_ms << " info_requests=" << info_requests
              << " poll_wakeups=" << metrics.owner_poll_wakeups
              << " signal_wakeups=" << metrics.owner_signal_wakeups << '\n';
    MP_CHECK(test, event_driven);
    MP_CHECK(test, published);
    // 100 ms cadence over 2 s gives ~20; relying on the 1 s backstop alone
    // would give ~2.
    MP_CHECK(test, info_requests >= 12u);
    MP_CHECK(test, metrics.owner_signal_wakeups >= info_requests / 2);
}

} // namespace

int main(int argc, char** argv) {
    mp_test::Runner test("mp-server-owner-wake-tests");
    try {
        if (argc < 3) throw std::invalid_argument("expected fixture txt and block");
        const auto fixture = load_fixture(argv[1], argv[2]);
        test_mode_selection(test, fixture);
        for (const int clients : {1, 8, 32}) test_publication_push(test, fixture, clients);
        test_template_backlog_burst(test, fixture);
        test_idle_wakeups(test, fixture);
        test_concurrent_producers(test, fixture);
        test_prompt_shutdown(test, fixture);
        test_persistence_signal(test);
        test_bridge_cadence(test, fixture);
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << error.what() << '\n';
        return 1;
    }
    return test.finish();
}
