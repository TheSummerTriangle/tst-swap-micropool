// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Swap MicroPool contributors
#include "daemon_test_support.hpp"
#include "tst/micropool/daemon_bridge.hpp"
#include "test_support.hpp"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <iostream>
#include <memory>
#include <string>
#include <thread>
#include <vector>

using namespace tst::micropool;
using namespace mp_daemon_test;

namespace {

std::uint64_t now_ms() {
    return static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now().time_since_epoch())
            .count());
}

DaemonBridgeConfig source_config(std::uint16_t port,
                                 std::uint64_t outage_ms = 250,
                                 std::uint64_t freshness_ms = 1000,
                                 std::uint64_t timeout_ms = 100) {
    DaemonBridgeConfig config;
    config.host = "127.0.0.1";
    config.port = port;
    config.wallet_address = "mock-wallet-address";
    config.tip_poll_interval_ms = 20;
    config.template_poll_interval_ms = 20;
    config.request_timeout_ms = timeout_ms;
    config.connect_timeout_ms = 50;
    config.status_stale_ms = 100;
    config.template_freshness_ms = freshness_ms;
    config.outage_invalidate_ms = outage_ms;
    // MP-008B: these tests force a same-parent republish with a timestamp-only
    // variant, so they pin the tolerance to 0 (MP-004 behaviour). The default
    // refresh behaviour is covered by test_timestamp_only_refresh.
    config.template_timestamp_tolerance_ms = 0;
    config.retry_initial_ms = 10;
    config.retry_max_ms = 80;
    config.max_pending_template_bytes = 8 * 1024 * 1024;
    return config;
}

class SourcePump {
public:
    explicit SourcePump(DaemonBridgeConfig config)
        : source_(std::move(config)) {}
    ~SourcePump() { source_.begin_shutdown(); }
    SourcePump(const SourcePump&) = delete;
    SourcePump& operator=(const SourcePump&) = delete;

    DaemonTemplateSource& source() { return source_; }
    std::vector<TemplateSourceEvent>& events() { return events_; }
    void clear_events() { events_.clear(); }

    void pump_once() {
        TemplateSourceEvent event;
        for (int i = 0; i < 64; ++i) {
            if (!source_.poll(event)) break;
            events_.push_back(std::move(event));
        }
    }

    template <typename Predicate>
    bool wait_until(Predicate&& predicate, int timeout_ms = 3000) {
        const auto deadline = std::chrono::steady_clock::now() +
                              std::chrono::milliseconds(timeout_ms);
        while (std::chrono::steady_clock::now() < deadline) {
            pump_once();
            if (predicate()) return true;
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        pump_once();
        return predicate();
    }

    bool has_event(TemplateSourceEventKind kind, std::string_view reason = {}) {
        for (const auto& event : events_) {
            if (event.kind != kind) continue;
            if (reason.empty() || event.reason.find(reason) != std::string::npos)
                return true;
        }
        return false;
    }

    const TemplateSourceEvent* find_event(TemplateSourceEventKind kind,
                                          std::string_view reason = {}) {
        for (const auto& event : events_) {
            if (event.kind != kind) continue;
            if (reason.empty() || event.reason.find(reason) != std::string::npos)
                return &event;
        }
        return nullptr;
    }

    DaemonBridgeTelemetry telemetry() {
        return source_.state().telemetry(now_ms());
    }

private:
    DaemonTemplateSource source_;
    std::vector<TemplateSourceEvent> events_;
};

HttpRequestOptions http_options(std::uint16_t port) {
    HttpRequestOptions options;
    options.host = "127.0.0.1";
    options.port = port;
    options.path = "/json_rpc";
    options.body = "{\"jsonrpc\":\"2.0\",\"id\":\"probe\",\"method\":\"get_info\",\"params\":{}}";
    options.connect_timeout_ms = 100;
    options.request_timeout_ms = 300;
    return options;
}

void test_http_client_faults(mp_test::Runner& test) {
    auto probe = [&](MockRpcHandler handler, int timeout_ms = 300,
                     std::size_t max_body = 4096,
                     std::size_t max_header = 16 * 1024) {
        MockSwapRpcServer server(std::move(handler));
        auto options = http_options(server.port());
        options.request_timeout_ms = static_cast<std::uint64_t>(timeout_ms);
        options.limits.max_body_bytes = max_body;
        options.limits.max_header_bytes = max_header;
        return http_post_once(options);
    };
    auto simple_handler = [](const MockRpcRequest&) {
        MockHttpSpec spec;
        spec.kind = MockHttpSpec::Kind::raw_response;
        spec.raw = http_response(200, "{\"ok\":true}");
        return spec;
    };
    auto good = probe(simple_handler);
    MP_CHECK(test, bool(good));
    if (good) {
        MP_EQ(test, good.status_code, 200);
        MP_EQ_STRING(test, std::string(good.body.begin(), good.body.end()),
                     "{\"ok\":true}");
        MP_CHECK(test, good.response_bytes == 11u);
    }
    auto raw_handler = [](std::string raw) {
        return [raw = std::move(raw)](const MockRpcRequest&) {
            MockHttpSpec spec;
            spec.kind = MockHttpSpec::Kind::raw_response;
            spec.raw = raw;
            return spec;
        };
    };
    auto expect = [&](MockRpcHandler handler, HttpTransportError expected,
                      int timeout_ms = 300, std::size_t max_body = 4096,
                      std::size_t max_header = 16 * 1024) {
        const auto result = probe(std::move(handler), timeout_ms, max_body,
                                  max_header);
        MP_EQ(test, static_cast<int>(result.error), static_cast<int>(expected));
    };
    expect(raw_handler(http_response(500, "{}")), HttpTransportError::status_not_200);
    expect(raw_handler("HTTP/1.1 200 OK\r\nContent-Type: application/json\r\n"
                       "Content-Length: 1000\r\nConnection: close\r\n\r\n{}"),
           HttpTransportError::body_too_large, 300, 64);
    expect(raw_handler("HTTP/1.1 200 OK\r\nContent-Type: application/json\r\n"
                       "Transfer-Encoding: chunked\r\n\r\n0\r\n\r\n"),
           HttpTransportError::unsupported_encoding);
    expect(raw_handler("HTTP/1.1 200 OK\r\nContent-Type: application/json\r\n"
                       "Content-Encoding: gzip\r\nContent-Length: 2\r\n\r\n{}"),
           HttpTransportError::unsupported_encoding);
    expect(raw_handler("HTTP/1.1 200 OK\r\nContent-Type: text/plain\r\n"
                       "Content-Length: 2\r\n\r\n{}"),
           HttpTransportError::unsupported_encoding);
    expect(raw_handler("HTTP/1.1 200 OK\r\nContent-Type: application/json\r\n\r\n{}"),
           HttpTransportError::malformed_headers);
    expect(raw_handler("HTTP/1.1 200 OK\r\nContent-Type: application/json\r\n"
                       "Content-Length: 50\r\n\r\n{}"),
           HttpTransportError::truncated_body);
    expect(raw_handler("HTTP/1.1 200 OK\r\nContent-Type: application/json\r\n"
                       "X-Pad: " + std::string(2000, 'a') +
                       "\r\nContent-Length: 2\r\n\r\n{}"),
           HttpTransportError::header_too_large, 300, 4096, 512);

    // Partial response, reset, close/no response, timeout and cancellation.
    expect([](const MockRpcRequest&) {
               MockHttpSpec spec;
               spec.kind = MockHttpSpec::Kind::partial_then_close;
               spec.raw = "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\n"
                          "Content-Length: 50\r\n\r\n{\"json";
               return spec;
           },
           HttpTransportError::truncated_body);
    expect([](const MockRpcRequest&) {
               MockHttpSpec spec;
               spec.kind = MockHttpSpec::Kind::close_without_response;
               return spec;
           },
           HttpTransportError::truncated_body);
    {
        MockSwapRpcServer server([](const MockRpcRequest&) {
            MockHttpSpec spec;
            spec.kind = MockHttpSpec::Kind::reset_connection;
            return spec;
        });
        auto options = http_options(server.port());
        auto result = http_post_once(options);
        MP_CHECK(test, result.error == HttpTransportError::connection_reset ||
                           result.error == HttpTransportError::truncated_body ||
                           result.error == HttpTransportError::io_error);
    }
    {
        MockSwapRpcServer server([](const MockRpcRequest&) {
            MockHttpSpec spec;
            spec.kind = MockHttpSpec::Kind::raw_response;
            spec.raw = http_response(200, "{\"ok\":true}");
            spec.delay_ms = 200;
            return spec;
        });
        auto options = http_options(server.port());
        options.request_timeout_ms = 30;
        const auto start = std::chrono::steady_clock::now();
        auto result = http_post_once(options);
        const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - start).count();
        MP_EQ(test, static_cast<int>(result.error),
              static_cast<int>(HttpTransportError::timeout));
        MP_CHECK(test, elapsed < 150);
    }
    {
        MockSwapRpcServer server(simple_handler);
        auto options = http_options(server.port());
        std::atomic<bool> cancel{true};
        options.cancel_flag = &cancel;
        auto result = http_post_once(options);
        MP_EQ(test, static_cast<int>(result.error),
              static_cast<int>(HttpTransportError::cancelled));
    }
    // Connection refused after the mock daemon stops.
    {
        MockSwapRpcServer server(simple_handler);
        const auto port = server.port();
        server.stop();
        auto options = http_options(port);
        options.connect_timeout_ms = 50;
        auto result = http_post_once(options);
        MP_EQ(test, static_cast<int>(result.error),
              static_cast<int>(HttpTransportError::connect_refused));
    }
    // Invalid endpoint and header injection rejection.
    {
        auto options = http_options(1);
        options.host = "192.168.1.1";
        auto result = http_post_once(options);
        MP_EQ(test, static_cast<int>(result.error),
              static_cast<int>(HttpTransportError::invalid_endpoint));
        MP_CHECK(test, build_http_post_request("127.0.0.1", 1, "/bad path", "{}").empty());
        MP_CHECK(test, build_http_post_request("127.0.0.1", 1, "/json_rpc\r\nX: y", "{}").empty());
    }
}

void test_source_normal_transitions(mp_test::Runner& test,
                                    const FixtureData& fixture22,
                                    const FixtureData& fixture23) {
    auto node = std::make_shared<MockSwapNode>(make_template_fixture(fixture22));
    MockSwapRpcServer server([node](const MockRpcRequest& request) {
        return node->handle(request);
    });
    SourcePump pump(source_config(server.port()));
    MP_CHECK(test, pump.wait_until([&] {
        return pump.has_event(TemplateSourceEventKind::publish);
    }));
    const auto* initial = pump.find_event(TemplateSourceEventKind::publish);
    MP_CHECK(test, initial != nullptr);
    if (initial) {
        MP_CHECK(test, initial->publication.admitted_snapshot != nullptr);
        MP_CHECK(test, initial->publication.admitted_snapshot &&
                           initial->publication.admitted_snapshot->validated());
        MP_EQ(test, initial->publication.metadata.height, 16276122u);
    }
    auto json = pump.source().telemetry_json();
    MP_CHECK(test, json.find("\"state\":\"ready\"") != std::string::npos);
    MP_CHECK(test, json.find("\"template_available\":true") != std::string::npos);
    MP_CHECK(test, json.find("\"template_publishes\":1") != std::string::npos);

    // Same-parent template update.
    pump.clear_events();
    const auto same_parent = make_same_parent_variant(
        make_template_fixture(fixture22), 1);
    node->set_template_preserve_status(same_parent);
    MP_CHECK(test, pump.wait_until([&] {
        return pump.has_event(TemplateSourceEventKind::publish);
    }));
    const auto* same_event = pump.find_event(TemplateSourceEventKind::publish);
    MP_CHECK(test, same_event != nullptr);
    if (same_event) {
        MP_CHECK(test, same_event->transition ==
                               TemplateTransition::same_parent_new_template);
        MP_CHECK(test, same_event->publication.admitted_snapshot != nullptr);
        MP_EQ(test, same_event->publication.metadata.height, 16276122u);
    }

    // Normal height advancement.
    pump.clear_events();
    node->set_template(make_template_fixture(fixture23));
    MP_CHECK(test, pump.wait_until([&] {
        return pump.has_event(TemplateSourceEventKind::publish);
    }));
    const auto* advance_event = pump.find_event(TemplateSourceEventKind::publish);
    MP_CHECK(test, advance_event != nullptr);
    if (advance_event) {
        MP_CHECK(test, advance_event->transition ==
                               TemplateTransition::height_advance);
        MP_EQ(test, advance_event->publication.metadata.height, 16276123u);
    }
    MP_CHECK(test, pump.wait_until([&] {
        return pump.telemetry().template_id.size() > 0 &&
               pump.telemetry().observed_height ==
                   std::optional<std::uint64_t>{16276123};
    }));

    // Same-height parent change requires and obtains header verification.
    pump.clear_events();
    const auto base23 = make_template_fixture(fixture23);
    const auto parent_variant = make_parent_variant(base23, 0x42);
    node->set_template_preserve_status(parent_variant);
    node->set_status(16276123, parent_variant.prev_hash_hex, 16276123);
    node->set_header_override(parent_variant.prev_hash_hex);
    MP_CHECK(test, pump.wait_until([&] {
        return pump.has_event(TemplateSourceEventKind::publish);
    }, 4000));
    const auto* parent_event = pump.find_event(TemplateSourceEventKind::publish);
    MP_CHECK(test, parent_event != nullptr);
    if (parent_event) {
        MP_CHECK(test, parent_event->transition ==
                               TemplateTransition::same_height_parent_change);
    }
    MP_CHECK(test, node->header_requests() >= 1u);
    json = pump.source().telemetry_json();
    MP_CHECK(test, json.find("\"reorganizations\":") != std::string::npos);

    // Lower-height chain transition also verifies ancestry and recovers.
    pump.clear_events();
    node->set_header_override(std::nullopt);
    node->set_template(make_template_fixture(fixture22));
    MP_CHECK(test, pump.wait_until([&] {
        return pump.has_event(TemplateSourceEventKind::publish);
    }, 4000));
    const auto* lower_event = pump.find_event(TemplateSourceEventKind::publish);
    MP_CHECK(test, lower_event != nullptr);
    if (lower_event) {
        MP_CHECK(test, lower_event->transition ==
                               TemplateTransition::lower_height_chain_transition);
        MP_EQ(test, lower_event->publication.metadata.height, 16276122u);
    }
}

void test_source_fault_injection_recovery(mp_test::Runner& test,
                                          const FixtureData& fixture) {
    auto node = std::make_shared<MockSwapNode>(make_template_fixture(fixture));
    MockSwapRpcServer server([node](const MockRpcRequest& request) {
        return node->handle(request);
    });
    SourcePump pump(source_config(server.port(), 80, 1000, 100));
    MP_CHECK(test, pump.wait_until([&] {
        return pump.has_event(TemplateSourceEventKind::publish);
    }));

    const std::vector<std::string> faults = {
        "wrong_id", "rpc_error", "malformed_json", "http_500", "oversized",
        "chunked", "gzip", "partial", "truncated", "reset", "close"};
    for (const auto& mode : faults) {
        pump.clear_events();
        node->set_mode(mode);
        const bool faulted = pump.wait_until([&] {
            return pump.has_event(TemplateSourceEventKind::unavailable);
        }, 4000);
        MP_CHECK(test, faulted);
        const auto during = pump.telemetry();
        MP_CHECK(test, !during.template_available);
        node->set_mode("none");
        pump.clear_events();
        const bool recovered = pump.wait_until([&] {
            return pump.has_event(TemplateSourceEventKind::publish);
        }, 4000);
        MP_CHECK(test, recovered);
    }

    // Unsynchronized, busy, invalid difficulty and invalid template responses.
    pump.clear_events();
    node->set_mode("unsync");
    MP_CHECK(test, pump.wait_until([&] {
        return pump.has_event(TemplateSourceEventKind::unavailable);
    }));
    MP_CHECK(test, pump.telemetry().state == DaemonSyncState::unsynchronized);
    node->set_mode("none");
    pump.clear_events();
    MP_CHECK(test, pump.wait_until([&] {
        return pump.has_event(TemplateSourceEventKind::publish);
    }));

    pump.clear_events();
    node->set_mode("busy");
    MP_CHECK(test, pump.wait_until([&] {
        return pump.has_event(TemplateSourceEventKind::unavailable,
                              "template_core_busy");
    }));
    MP_CHECK(test, pump.telemetry().state == DaemonSyncState::unsynchronized);
    node->set_mode("none");
    pump.clear_events();
    MP_CHECK(test, pump.wait_until([&] {
        return pump.has_event(TemplateSourceEventKind::publish);
    }));

    pump.clear_events();
    node->set_mode("info_invalid_difficulty");
    MP_CHECK(test, pump.wait_until([&] {
        return pump.has_event(TemplateSourceEventKind::unavailable);
    }));
    MP_CHECK(test, pump.telemetry().difficulty_errors >= 1u);
    node->set_mode("none");
    pump.clear_events();
    MP_CHECK(test, pump.wait_until([&] {
        return pump.has_event(TemplateSourceEventKind::publish);
    }));

    for (const std::string mode : {"bad_hashing", "template_invalid_difficulty"}) {
        pump.clear_events();
        node->set_mode(mode);
        MP_CHECK(test, pump.wait_until([&] {
            return pump.has_event(TemplateSourceEventKind::rejected);
        }));
        const auto during = pump.telemetry();
        MP_CHECK(test, during.invalid_templates >= 1u);
        MP_CHECK(test, during.template_available);
        MP_CHECK(test, !pump.has_event(TemplateSourceEventKind::publish));
        node->set_mode("none");
        pump.clear_events();
        MP_CHECK(test, pump.wait_until([&] {
            return pump.has_event(TemplateSourceEventKind::publish) ||
                   pump.has_event(TemplateSourceEventKind::refresh);
        }));
    }

    // Header verification mismatch fails closed, then recovers when the parent
    // header becomes consistent.
    pump.clear_events();
    const auto base = make_template_fixture(fixture);
    const auto variant = make_parent_variant(base, 0x42);
    node->set_template_preserve_status(variant);
    node->set_status(16276122, variant.prev_hash_hex, 16276122);
    node->set_header_override(std::string(64, 'e'));
    MP_CHECK(test, pump.wait_until([&] {
        return pump.has_event(TemplateSourceEventKind::unavailable,
                              "chain_verification_failed");
    }, 4000));
    MP_CHECK(test, pump.telemetry().chain_verification_failures >= 1u);
    MP_CHECK(test, !pump.has_event(TemplateSourceEventKind::publish));
    node->set_header_override(variant.prev_hash_hex);
    pump.clear_events();
    MP_CHECK(test, pump.wait_until([&] {
        return pump.has_event(TemplateSourceEventKind::publish);
    }, 4000));
}

void test_source_status_timeout_grace_and_template_timeout(mp_test::Runner& test,
                                                           const FixtureData& fixture) {
    // Brief status timeout retains existing work and recovers without outage.
    {
        auto node = std::make_shared<MockSwapNode>(make_template_fixture(fixture));
        MockSwapRpcServer server([node](const MockRpcRequest& request) {
            return node->handle(request);
        });
        SourcePump pump(source_config(server.port(), 500, 2000, 80));
        MP_CHECK(test, pump.wait_until([&] {
            return pump.has_event(TemplateSourceEventKind::publish);
        }));
        pump.clear_events();
        node->set_status_delay_ms(140);
        MP_CHECK(test, pump.wait_until([&] {
            return pump.telemetry().timeouts >= 1u;
        }, 4000));
        const auto during = pump.telemetry();
        MP_CHECK(test, during.template_available);
        MP_CHECK(test, !pump.has_event(TemplateSourceEventKind::unavailable));
        node->set_status_delay_ms(0);
        MP_CHECK(test, pump.wait_until([&] {
            const auto telemetry = pump.telemetry();
            return telemetry.template_available &&
                   telemetry.status_trusted &&
                   telemetry.timeouts >= 1u;
        }, 4000));
        MP_CHECK(test, !pump.has_event(TemplateSourceEventKind::unavailable));
    }
    // Template request timeout before any template: no work until recovery.
    {
        auto node = std::make_shared<MockSwapNode>(make_template_fixture(fixture));
        MockSwapRpcServer server([node](const MockRpcRequest& request) {
            return node->handle(request);
        });
        SourcePump pump(source_config(server.port(), 500, 2000, 60));
        node->set_template_delay_ms(130);
        MP_CHECK(test, pump.wait_until([&] {
            return pump.telemetry().timeouts >= 1u;
        }, 4000));
        MP_CHECK(test, pump.telemetry().template_polls >= 1u);
        MP_CHECK(test, !pump.telemetry().template_available);
        MP_CHECK(test, !pump.has_event(TemplateSourceEventKind::publish));
        node->set_template_delay_ms(0);
        MP_CHECK(test, pump.wait_until([&] {
            return pump.has_event(TemplateSourceEventKind::publish);
        }, 4000));
    }
}

std::uint16_t reserve_free_port() {
    MockSwapRpcServer probe([](const MockRpcRequest&) {
        return MockHttpSpec{};
    });
    const auto port = probe.port();
    probe.stop();
    return port;
}

void test_source_daemon_disappearance_and_refusal(mp_test::Runner& test,
                                                  const FixtureData& fixture22,
                                                  const FixtureData& fixture23) {
    // Initial connection refusal, then daemon appears at the fixed port.
    {
        const auto port = reserve_free_port();
        auto node = std::make_shared<MockSwapNode>(make_template_fixture(fixture22));
        SourcePump pump(source_config(port, 200, 2000, 100));
        MP_CHECK(test, pump.wait_until([&] {
            const auto telemetry = pump.telemetry();
            return telemetry.connect_errors >= 1u ||
                   telemetry.timeouts >= 1u;
        }, 4000));
        MP_CHECK(test, !pump.telemetry().template_available);
        MockSwapRpcServer server([node](const MockRpcRequest& request) {
            return node->handle(request);
        }, port);
        MP_CHECK(test, pump.wait_until([&] {
            return pump.has_event(TemplateSourceEventKind::publish);
        }, 4000));
        MP_CHECK(test, pump.telemetry().reconnects >= 1u);
    }
    // Daemon disappears, current work invalidates, daemon recovers on new tip.
    {
        auto node = std::make_shared<MockSwapNode>(make_template_fixture(fixture22));
        auto server = std::make_unique<MockSwapRpcServer>(
            [node](const MockRpcRequest& request) { return node->handle(request); });
        const auto port = server->port();
        SourcePump pump(source_config(port, 150, 2000, 100));
        MP_CHECK(test, pump.wait_until([&] {
            return pump.has_event(TemplateSourceEventKind::publish);
        }));
        pump.clear_events();
        server->stop();
        server.reset();
        MP_CHECK(test, pump.wait_until([&] {
            return pump.has_event(TemplateSourceEventKind::unavailable,
                                  "daemon_outage");
        }, 4000));
        const auto down = pump.telemetry();
        MP_CHECK(test, !down.template_available);
        MP_CHECK(test, down.outage_invalidations >= 1u);
        auto node2 = std::make_shared<MockSwapNode>(make_template_fixture(fixture23));
        MockSwapRpcServer recovered([node2](const MockRpcRequest& request) {
            return node2->handle(request);
        }, port);
        pump.clear_events();
        MP_CHECK(test, pump.wait_until([&] {
            return pump.has_event(TemplateSourceEventKind::publish);
        }, 4000));
        const auto* publish = pump.find_event(TemplateSourceEventKind::publish);
        MP_CHECK(test, publish != nullptr);
        if (publish) MP_EQ(test, publish->publication.metadata.height, 16276123u);
        const auto up = pump.telemetry();
        MP_CHECK(test, up.template_available);
        MP_CHECK(test, up.reconnects >= 1u);
    }
}

} // namespace

int main(int argc, char** argv) {
    mp_test::Runner test("mp-daemon-rpc-fault-tests");
    try {
        if (argc < 5) throw std::invalid_argument("expected two fixture txt/block pairs");
        const auto fixture22 = load_fixture(argv[1], argv[2]);
        const auto fixture23 = load_fixture(argv[3], argv[4]);
        test_http_client_faults(test);
        test_source_normal_transitions(test, fixture22, fixture23);
        test_source_fault_injection_recovery(test, fixture22);
        test_source_status_timeout_grace_and_template_timeout(test, fixture22);
        test_source_daemon_disappearance_and_refusal(test, fixture22, fixture23);
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << error.what() << '\n';
        return 1;
    }
    return test.finish();
}
