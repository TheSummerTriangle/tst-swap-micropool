// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Swap MicroPool contributors
#include "daemon_test_support.hpp"
#include "tst/micropool/daemon_bridge.hpp"
#include "test_support.hpp"

#include <iostream>
#include <memory>
#include <string>
#include <vector>

using namespace tst::micropool;
using namespace mp_daemon_test;

namespace {

Hash32 hash32_from_hex(std::string_view hex) {
    const auto bytes = hex_or_throw(hex);
    if (bytes.size() != 32) throw std::runtime_error("bad hash hex length");
    Hash32 out{};
    for (std::size_t i = 0; i < out.size(); ++i) out[i] = bytes[i];
    return out;
}

struct AdmittedTemplate {
    TemplateFixture fixture;
    std::shared_ptr<const TemplateSnapshot> snapshot;
};

AdmittedTemplate admit_fixture(const FixtureData& fixture_data,
                               std::string template_id = {}) {
    AdmittedTemplate out;
    out.fixture = make_template_fixture(fixture_data);
    if (template_id.empty()) template_id = "test-template";
    TemplateMetadata metadata;
    metadata.height = out.fixture.height;
    metadata.previous_hash = out.fixture.prev_hash;
    metadata.network_difficulty = out.fixture.difficulty;
    auto admitted = admit_block_template(template_id, out.fixture.block,
                                         out.fixture.hashing_blob, metadata);
    if (!admitted) throw std::runtime_error("admit fixture failed");
    out.snapshot = admitted.snapshot;
    return out;
}

AdmittedTemplate admit_variant(const AdmittedTemplate& base,
                               const std::string& template_id,
                               bool change_parent) {
    AdmittedTemplate out;
    out.fixture = change_parent ? make_parent_variant(base.fixture, 0x42)
                                : make_same_parent_variant(base.fixture, 1);
    TemplateMetadata metadata;
    metadata.height = out.fixture.height;
    metadata.previous_hash = out.fixture.prev_hash;
    metadata.network_difficulty = out.fixture.difficulty;
    auto admitted = admit_block_template(template_id, out.fixture.block,
                                         out.fixture.hashing_blob, metadata);
    if (!admitted) throw std::runtime_error("admit variant failed");
    out.snapshot = admitted.snapshot;
    return out;
}

DaemonBridgeConfig test_config() {
    DaemonBridgeConfig config;
    config.host = "127.0.0.1";
    config.port = 1;
    config.wallet_address = "mock-wallet-address";
    config.tip_poll_interval_ms = 1000;
    config.template_poll_interval_ms = 1000;
    config.request_timeout_ms = 500;
    config.connect_timeout_ms = 200;
    config.status_stale_ms = 2000;
    config.template_freshness_ms = 5000;
    config.outage_invalidate_ms = 3000;
    config.retry_initial_ms = 100;
    config.retry_max_ms = 800;
    config.max_pending_template_bytes = 8 * 1024 * 1024;
    return config;
}

RpcRequestCommand require_command(DaemonBridgeState& state, std::uint64_t now,
                                  RpcOperation expected,
                                  std::vector<BridgeEvent>& events) {
    auto command = state.next_command(now, events);
    if (!command) throw std::runtime_error(
        "expected command not scheduled op=" + std::string(describe(expected)) +
        " now=" + std::to_string(now));
    if (command->operation != expected)
        throw std::runtime_error("unexpected command operation");
    return *command;
}

RpcResponseEnvelope make_envelope(const RpcRequestCommand& command) {
    RpcResponseEnvelope envelope;
    envelope.session_id = command.session_id;
    envelope.generation = command.generation;
    envelope.operation = command.operation;
    envelope.latency_ns = 1000;
    return envelope;
}

GetInfoResult make_info(std::uint64_t height, const std::string& top_hash_hex,
                        std::uint64_t target_height = 0,
                        bool offline = false) {
    GetInfoResult info;
    info.height = height;
    info.target_height = target_height == 0 ? height : target_height;
    info.outgoing_connections_count = 4;
    info.top_block_hash = hash32_from_hex(top_hash_hex);
    info.top_block_hash_hex = top_hash_hex;
    info.difficulty = UInt128::from_u64(2);
    info.nettype = "mainnet";
    info.version = "3.4.1";
    info.mainnet = true;
    info.offline = offline;
    return info;
}

GetBlockTemplateResult make_template(const AdmittedTemplate& admitted) {
    GetBlockTemplateResult templ;
    templ.snapshot = admitted.snapshot;
    templ.template_id = admitted.snapshot->template_id();
    templ.height = admitted.snapshot->height();
    templ.prev_hash = admitted.snapshot->previous_hash();
    templ.prev_hash_hex = encode_hex(templ.prev_hash);
    templ.difficulty = admitted.snapshot->network_difficulty();
    templ.expected_reward = 100'000'000ULL;
    templ.validation_ns = 1234;
    return templ;
}

BlockHeaderResult make_header(std::uint64_t height, const Hash32& hash,
                              bool orphan = false) {
    BlockHeaderResult header;
    header.height = height;
    header.hash = hash;
    header.hash_hex = encode_hex(hash);
    header.orphan_status = orphan;
    header.difficulty = UInt128::from_u64(2);
    return header;
}

void publish_initial(DaemonBridgeState& state, const AdmittedTemplate& admitted,
                     std::uint64_t t0, std::vector<BridgeEvent>& events) {
    auto status_cmd = require_command(state, t0, RpcOperation::get_info, events);
    auto status_env = make_envelope(status_cmd);
    status_env.info = make_info(admitted.fixture.height,
                                admitted.fixture.prev_hash_hex);
    state.on_result(status_env, t0 + 1, events);
    auto template_cmd = require_command(state, t0 + 1,
                                        RpcOperation::get_block_template, events);
    auto templ_env = make_envelope(template_cmd);
    templ_env.templ = make_template(admitted);
    state.on_result(templ_env, t0 + 2, events);
}

const BridgeEvent* find_event(const std::vector<BridgeEvent>& events,
                              BridgeEventKind kind) {
    for (const auto& event : events)
        if (event.kind == kind) return &event;
    return nullptr;
}

void test_validation(mp_test::Runner& test) {
    auto config = test_config();
    MP_CHECK(test, validate_daemon_bridge_config(config).ok);
    config.host = "0.0.0.0";
    MP_CHECK(test, !validate_daemon_bridge_config(config).ok);
    config = test_config();
    config.port = 0;
    MP_CHECK(test, !validate_daemon_bridge_config(config).ok);
    config = test_config();
    config.wallet_address.clear();
    MP_CHECK(test, !validate_daemon_bridge_config(config).ok);
    config = test_config();
    config.reserve_size = 256;
    MP_CHECK(test, !validate_daemon_bridge_config(config).ok);
    config = test_config();
    config.retry_initial_ms = 1000;
    config.retry_max_ms = 100;
    MP_CHECK(test, !validate_daemon_bridge_config(config).ok);
    config = test_config();
    config.tip_poll_interval_ms = 0;
    MP_CHECK(test, !validate_daemon_bridge_config(config).ok);
    config = test_config();
    config.max_json_arena_bytes = config.max_rpc_response_bytes - 1;
    MP_CHECK(test, !validate_daemon_bridge_config(config).ok);
}

void test_normal_lifecycle_and_refresh(mp_test::Runner& test,
                                       const FixtureData& fixture) {
    const auto admitted = admit_fixture(fixture, "tpl-a");
    auto config = test_config();
    DaemonBridgeState state(config, 1000);
    MP_EQ(test, state.session_id(), 1000u);
    constexpr std::uint64_t t0 = 10'000;
    std::vector<BridgeEvent> events;
    auto status_cmd = require_command(state, t0, RpcOperation::get_info, events);
    MP_EQ(test, status_cmd.session_id, 1000u);
    MP_EQ(test, status_cmd.generation, 1u);
    MP_EQ_STRING(test, status_cmd.request_id, "mp004-1000-1-i");
    MP_CHECK(test, !state.next_command(t0, events).has_value());

    auto status_env = make_envelope(status_cmd);
    status_env.info = make_info(admitted.fixture.height,
                                admitted.fixture.prev_hash_hex);
    state.on_result(status_env, t0 + 1, events);
    const auto* tip_event = find_event(events, BridgeEventKind::tip_changed);
    MP_CHECK(test, tip_event != nullptr);
    if (tip_event) {
        MP_CHECK(test, tip_event->tip.has_value());
        MP_EQ(test, tip_event->tip->height, admitted.fixture.height);
        MP_CHECK(test, tip_event->tip->top_hash == admitted.fixture.prev_hash);
    }
    auto template_cmd = require_command(state, t0 + 1,
                                        RpcOperation::get_block_template, events);
    MP_EQ(test, template_cmd.status_generation, 1u);
    MP_EQ_STRING(test, template_cmd.wallet_address, "mock-wallet-address");
    MP_EQ(test, static_cast<unsigned>(template_cmd.reserve_size), 0u);

    auto templ_env = make_envelope(template_cmd);
    templ_env.templ = make_template(admitted);
    state.on_result(templ_env, t0 + 2, events);
    const auto* publish = find_event(events, BridgeEventKind::template_publish);
    MP_CHECK(test, publish != nullptr);
    if (publish) {
        MP_CHECK(test, publish->snapshot == admitted.snapshot);
        MP_EQ_STRING(test, publish->template_id, "tpl-a");
        MP_CHECK(test, publish->transition == TemplateTransition::initial_publication);
        MP_CHECK(test, publish->tip.has_value());
        MP_CHECK(test, publish->expected_reward ==
                           std::optional<std::uint64_t>{100'000'000ULL});
    }
    auto snapshot = state.telemetry(t0 + 2);
    MP_CHECK(test, snapshot.state == DaemonSyncState::ready);
    MP_CHECK(test, snapshot.status_trusted && snapshot.status_fresh);
    MP_CHECK(test, snapshot.template_available && snapshot.template_fresh);
    MP_CHECK(test, snapshot.connected);
    MP_CHECK(test, snapshot.observed_height == std::optional<std::uint64_t>{
                       admitted.fixture.height});
    MP_EQ_STRING(test, snapshot.parent_hash, admitted.fixture.prev_hash_hex);
    MP_EQ_STRING(test, snapshot.template_id, "tpl-a");
    MP_CHECK(test, snapshot.template_age_ms == std::optional<std::uint64_t>{0});
    MP_EQ(test, snapshot.status_polls, 1u);
    MP_EQ(test, snapshot.template_polls, 1u);
    MP_EQ(test, snapshot.template_publishes, 1u);
    MP_EQ(test, snapshot.template_refreshes, 0u);
    MP_EQ(test, snapshot.rpc_latency_samples, 2u);
    MP_EQ(test, snapshot.reorganizations, 0u);
    MP_EQ(test, snapshot.template_transitions, 1u);

    // Identical template response with fresh authoritative status is a
    // refresh (no new template publication/transition), extending freshness.
    events.clear();
    const auto refresh_status =
        require_command(state, t0 + 1001, RpcOperation::get_info, events);
    auto refresh_status_env = make_envelope(refresh_status);
    refresh_status_env.info = make_info(admitted.fixture.height,
                                        admitted.fixture.prev_hash_hex);
    state.on_result(refresh_status_env, t0 + 1002, events);
    MP_CHECK(test, find_event(events, BridgeEventKind::tip_changed) == nullptr);
    const auto refresh_template_cmd = require_command(
        state, t0 + 1002, RpcOperation::get_block_template, events);
    const auto admitted_again = admit_fixture(fixture, "tpl-a");
    auto refresh_env = make_envelope(refresh_template_cmd);
    refresh_env.templ = make_template(admitted_again);
    refresh_env.templ->expected_reward = 200'000'000ULL;
    state.on_result(refresh_env, t0 + 1003, events);
    const auto* refresh = find_event(events, BridgeEventKind::template_refresh);
    MP_CHECK(test, refresh != nullptr);
    if (refresh) {
        MP_CHECK(test, refresh->transition == TemplateTransition::identical_template);
        MP_CHECK(test, refresh->snapshot == admitted_again.snapshot);
        MP_CHECK(test, refresh->expected_reward ==
                           std::optional<std::uint64_t>{200'000'000ULL});
    }
    const auto after_refresh = state.telemetry(t0 + 1003);
    MP_EQ(test, after_refresh.template_publishes, 1u);
    MP_EQ(test, after_refresh.template_refreshes, 1u);
    MP_CHECK(test, after_refresh.template_age_ms == std::optional<std::uint64_t>{0});
}

void test_generation_fencing(mp_test::Runner& test, const FixtureData& fixture) {
    const auto admitted = admit_fixture(fixture, "tpl-fence");
    auto config = test_config();
    DaemonBridgeState state(config, 2000);
    constexpr std::uint64_t t0 = 20'000;
    std::vector<BridgeEvent> events;
    publish_initial(state, admitted, t0, events);
    events.clear();

    // A response from a superseded bridge instance is discarded without
    // disturbing the current in-flight request.
    const auto status_cmd =
        require_command(state, t0 + 1001, RpcOperation::get_info, events);
    auto wrong_instance = make_envelope(status_cmd);
    wrong_instance.session_id = 2001;
    wrong_instance.info = make_info(admitted.fixture.height + 5,
                                    std::string(64, '9'));
    state.on_result(wrong_instance, t0 + 1002, events);
    MP_CHECK(test, events.empty());
    const auto after_wrong = state.telemetry(t0 + 1002);
    MP_EQ(test, after_wrong.superseded_instance_responses, 1u);
    MP_CHECK(test, after_wrong.observed_height ==
                       std::optional<std::uint64_t>{admitted.fixture.height});

    // Out-of-order/wrong generation while a request is in flight is discarded;
    // the actual correlated response still completes normally.
    auto wrong_generation = make_envelope(status_cmd);
    wrong_generation.generation = status_cmd.generation - 1;
    wrong_generation.info = make_info(admitted.fixture.height + 9,
                                      std::string(64, '8'));
    state.on_result(wrong_generation, t0 + 1002, events);
    MP_CHECK(test, events.empty());
    MP_EQ(test, state.telemetry(t0 + 1002).stale_responses, 1u);
    auto good_status = make_envelope(status_cmd);
    good_status.info = make_info(admitted.fixture.height,
                                 admitted.fixture.prev_hash_hex);
    state.on_result(good_status, t0 + 1003, events);
    MP_CHECK(test, events.size() == 1u &&
                       events[0].kind == BridgeEventKind::authority_state);
    MP_EQ(test, state.telemetry(t0 + 1003).stale_responses, 1u);

    // Timeout + late response: the response must not restore a tip or extend
    // template freshness.
    const auto template_cmd = require_command(
        state, t0 + 1003, RpcOperation::get_block_template, events);
    const auto deadline = t0 + 1003 + config.request_timeout_ms;
    events.clear();
    MP_CHECK(test, !state.next_command(deadline, events).has_value());
    const auto timed = state.telemetry(deadline);
    MP_EQ(test, timed.timeouts, 1u);
    MP_CHECK(test, timed.consecutive_failures >= 1u);
    MP_CHECK(test, timed.template_available);
    auto late_template = make_envelope(template_cmd);
    late_template.templ = make_template(admit_fixture(fixture, "tpl-late"));
    const auto before_late = state.telemetry(deadline);
    state.on_result(late_template, deadline + 1, events);
    const auto after_late = state.telemetry(deadline + 1);
    MP_EQ(test, after_late.late_responses, 1u);
    MP_EQ(test, after_late.template_id, before_late.template_id);
    MP_CHECK(test, events.empty());

    // After retry backoff a new request can be issued; delivering an old
    // generation while the newer request is in flight is fenced.
    const auto retry_at = deadline + config.retry_initial_ms;
    const auto next_cmd = require_command(state, retry_at,
                                          RpcOperation::get_block_template,
                                          events);
    MP_CHECK(test, next_cmd.generation > template_cmd.generation);
    auto old_again = make_envelope(template_cmd);
    old_again.templ = make_template(admit_fixture(fixture, "tpl-old"));
    state.on_result(old_again, retry_at + 1, events);
    MP_CHECK(test, events.empty());
    MP_EQ(test, state.telemetry(retry_at + 1).stale_responses, 2u);
    auto fresh = make_envelope(next_cmd);
    fresh.templ = make_template(admitted);
    state.on_result(fresh, retry_at + 2, events);
    MP_CHECK(test, find_event(events, BridgeEventKind::template_refresh) != nullptr);
    MP_EQ_STRING(test, state.telemetry(retry_at + 2).template_id, "tpl-fence");

    // Shutdown fences and discards responses during shutdown.
    events.clear();
    state.begin_shutdown(retry_at + 3, events);
    MP_CHECK(test, events.empty());
    MP_CHECK(test, !state.next_command(retry_at + 4, events).has_value());
    MP_CHECK(test, state.telemetry(retry_at + 4).state == DaemonSyncState::stopping);
    auto shutdown_result = make_envelope(next_cmd);
    shutdown_result.info = make_info(1, std::string(64, '1'));
    state.on_result(shutdown_result, retry_at + 4, events);
    MP_EQ(test, state.telemetry(retry_at + 4).shutdown_discarded_responses, 1u);
    MP_CHECK(test, events.empty());
}

void test_freshness_outage_and_recovery(mp_test::Runner& test,
                                        const FixtureData& fixture) {
    const auto admitted = admit_fixture(fixture, "tpl-fresh");
    auto config = test_config();
    DaemonBridgeState state(config, 3000);
    constexpr std::uint64_t t0 = 30'000;
    std::vector<BridgeEvent> events;
    publish_initial(state, admitted, t0, events);
    events.clear();

    // Brief RPC timeout: work/template retained, no invalidation yet.
    const auto status_cmd =
        require_command(state, t0 + 1001, RpcOperation::get_info, events);
    const auto deadline = t0 + 1001 + config.request_timeout_ms;
    MP_CHECK(test, !state.next_command(deadline, events).has_value());
    const auto brief = state.telemetry(deadline);
    MP_EQ(test, brief.timeouts, 1u);
    MP_CHECK(test, brief.template_available);
    MP_CHECK(test, brief.state == DaemonSyncState::degraded ||
                       brief.state == DaemonSyncState::disconnected);
    MP_CHECK(test, events.empty());

    // Sustained outage invalidates current work at outage threshold and
    // schedules a bounded retry.
    const auto outage_at = t0 + 1 + config.outage_invalidate_ms;
    auto outage_cmd = state.next_command(outage_at, events);
    const auto* unavailable = find_event(events, BridgeEventKind::unavailable);
    MP_CHECK(test, unavailable != nullptr);
    if (unavailable) {
        MP_CHECK(test, !unavailable->tip.has_value());
        MP_EQ_STRING(test, unavailable->reason, "daemon_outage");
    }
    const auto after_outage = state.telemetry(outage_at);
    MP_EQ(test, after_outage.outage_invalidations, 1u);
    MP_CHECK(test, !after_outage.template_available);
    MP_CHECK(test, outage_cmd.has_value());
    if (!outage_cmd) return;

    events.clear();
    auto recovery_env = make_envelope(*outage_cmd);
    recovery_env.info = make_info(admitted.fixture.height,
                                  admitted.fixture.prev_hash_hex);
    state.on_result(recovery_env, outage_at + 1, events);
    MP_CHECK(test, find_event(events, BridgeEventKind::tip_changed) != nullptr);
    const auto recovery_template = require_command(
        state, outage_at + 1, RpcOperation::get_block_template, events);
    auto templ_env = make_envelope(recovery_template);
    templ_env.templ = make_template(admitted);
    state.on_result(templ_env, outage_at + 2, events);
    MP_CHECK(test, find_event(events, BridgeEventKind::template_publish) != nullptr);
    const auto recovered = state.telemetry(outage_at + 2);
    MP_CHECK(test, recovered.state == DaemonSyncState::ready);
    MP_CHECK(test, recovered.template_available);
    MP_CHECK(test, recovered.reconnects >= 1u);
    MP_EQ(test, recovered.template_publishes, 2u);
}

void test_invalid_template_and_sync_states(mp_test::Runner& test,
                                           const FixtureData& fixture) {
    const auto admitted = admit_fixture(fixture, "tpl-invalid");
    auto config = test_config();
    DaemonBridgeState state(config, 3100);
    constexpr std::uint64_t t0 = 40'000;
    std::vector<BridgeEvent> events;
    publish_initial(state, admitted, t0, events);
    events.clear();

    // Repeated invalid template response does not extend template freshness.
    auto status_cmd =
        require_command(state, t0 + 1001, RpcOperation::get_info, events);
    auto status_env = make_envelope(status_cmd);
    status_env.info = make_info(admitted.fixture.height,
                                admitted.fixture.prev_hash_hex);
    state.on_result(status_env, t0 + 1002, events);
    auto templ_cmd = require_command(state, t0 + 1002,
                                     RpcOperation::get_block_template, events);
    auto invalid_env = make_envelope(templ_cmd);
    invalid_env.error = RpcError::template_validation_failed;
    invalid_env.detail = "template admission failed";
    state.on_result(invalid_env, t0 + 1003, events);
    const auto* invalid = find_event(events, BridgeEventKind::template_invalid);
    MP_CHECK(test, invalid != nullptr);
    if (invalid) MP_EQ_STRING(test, invalid->reason, "template validation failed");
    const auto after_invalid = state.telemetry(t0 + 1003);
    MP_CHECK(test, after_invalid.template_available);
    MP_CHECK(test, after_invalid.invalid_templates >= 1u);
    MP_CHECK(test, after_invalid.template_age_ms ==
                       std::optional<std::uint64_t>{1001});

    events.clear();
    status_cmd = require_command(state, t0 + 2002, RpcOperation::get_info, events);
    status_env = make_envelope(status_cmd);
    status_env.info = make_info(admitted.fixture.height,
                                admitted.fixture.prev_hash_hex);
    state.on_result(status_env, t0 + 2003, events);
    templ_cmd = require_command(state, t0 + 2003,
                                RpcOperation::get_block_template, events);
    invalid_env = make_envelope(templ_cmd);
    invalid_env.error = RpcError::template_validation_failed;
    state.on_result(invalid_env, t0 + 2004, events);
    MP_CHECK(test, state.telemetry(t0 + 2004).template_age_ms ==
                       std::optional<std::uint64_t>{2002});
    MP_CHECK(test, state.telemetry(t0 + 2004).invalid_templates >= 2u);

    // Freshness expires at the original template observation deadline even
    // though status polls succeeded later.
    events.clear();
    auto expired_cmd = state.next_command(t0 + 5002, events);
    const auto* expired = find_event(events, BridgeEventKind::unavailable);
    MP_CHECK(test, expired != nullptr);
    if (expired) MP_EQ_STRING(test, expired->reason, "template_freshness_expired");
    const auto after_expiry = state.telemetry(t0 + 5002);
    MP_EQ(test, after_expiry.freshness_expirations, 1u);
    MP_CHECK(test, !after_expiry.template_available);
    (void)expired_cmd;

    // Unsynchronized -> synchronizing -> synced status transitions.
    DaemonBridgeState sync_state(config, 3101);
    constexpr std::uint64_t st0 = 50'000;
    std::vector<BridgeEvent> sync_events;
    auto cmd = require_command(sync_state, st0, RpcOperation::get_info, sync_events);
    auto env = make_envelope(cmd);
    env.info = make_info(16276122, std::string(64, 'a'), 16276124);
    sync_state.on_result(env, st0 + 1, sync_events);
    MP_CHECK(test, sync_state.telemetry(st0 + 1).state ==
                       DaemonSyncState::unsynchronized);
    MP_CHECK(test, !sync_state.telemetry(st0 + 1).synchronized);
    MP_EQ(test, sync_state.telemetry(st0 + 1).unsynchronized_observations, 1u);
    cmd = require_command(sync_state, st0 + 1001, RpcOperation::get_info, sync_events);
    env = make_envelope(cmd);
    env.info = make_info(16276123, std::string(64, 'b'), 16276124);
    sync_state.on_result(env, st0 + 1002, sync_events);
    MP_CHECK(test, sync_state.telemetry(st0 + 1002).state ==
                       DaemonSyncState::synchronizing);
    MP_EQ(test, sync_state.telemetry(st0 + 1002).unsynchronized_observations, 2u);
    cmd = require_command(sync_state, st0 + 2002, RpcOperation::get_info, sync_events);
    env = make_envelope(cmd);
    env.info = make_info(16276124, std::string(64, 'c'), 16276124);
    sync_state.on_result(env, st0 + 2003, sync_events);
    MP_CHECK(test, sync_state.telemetry(st0 + 2003).synchronized);
    MP_CHECK(test, find_event(sync_events, BridgeEventKind::tip_changed) != nullptr);
    MP_CHECK(test, require_command(sync_state, st0 + 2003,
                                   RpcOperation::get_block_template, sync_events)
                       .operation == RpcOperation::get_block_template);

    // Template core BUSY immediately invalidates trusted work.
    DaemonBridgeState busy_state(config, 3102);
    constexpr std::uint64_t b0 = 60'000;
    std::vector<BridgeEvent> busy_events;
    publish_initial(busy_state, admitted, b0, busy_events);
    busy_events.clear();
    auto busy_status = require_command(busy_state, b0 + 1001,
                                       RpcOperation::get_info, busy_events);
    auto busy_status_env = make_envelope(busy_status);
    busy_status_env.info = make_info(admitted.fixture.height,
                                     admitted.fixture.prev_hash_hex);
    busy_state.on_result(busy_status_env, b0 + 1002, busy_events);
    auto busy_templ = require_command(busy_state, b0 + 1002,
                                      RpcOperation::get_block_template,
                                      busy_events);
    auto busy_env = make_envelope(busy_templ);
    busy_env.error = RpcError::node_busy;
    busy_state.on_result(busy_env, b0 + 1003, busy_events);
    const auto* busy_unavailable =
        find_event(busy_events, BridgeEventKind::unavailable);
    MP_CHECK(test, busy_unavailable != nullptr);
    if (busy_unavailable)
        MP_EQ_STRING(test, busy_unavailable->reason, "template_core_busy");
    const auto after_busy = busy_state.telemetry(b0 + 1003);
    MP_CHECK(test, after_busy.state == DaemonSyncState::unsynchronized);
    MP_CHECK(test, !after_busy.template_available);
    MP_CHECK(test, after_busy.unsynchronized_observations >= 1u);
}

void test_chain_transitions(mp_test::Runner& test, const FixtureData& fixture22,
                            const FixtureData& fixture23) {
    const auto admitted22 = admit_fixture(fixture22, "tpl-22");
    const auto admitted23 = admit_fixture(fixture23, "tpl-23");
    auto config = test_config();
    // The same-parent variant below differs only by timestamp. MP-008B made
    // that a refresh by default; tolerance 0 keeps exercising the republish
    // path here (the default is covered by test_timestamp_only_refresh).
    config.template_timestamp_tolerance_ms = 0;
    std::vector<BridgeEvent> events;

    // Same-parent template update.
    {
        DaemonBridgeState state(config, 4000);
        constexpr std::uint64_t t0 = 70'000;
        events.clear();
        publish_initial(state, admitted22, t0, events);
        events.clear();
        auto status_cmd =
            require_command(state, t0 + 1001, RpcOperation::get_info, events);
        auto status_env = make_envelope(status_cmd);
        status_env.info = make_info(admitted22.fixture.height,
                                    admitted22.fixture.prev_hash_hex);
        state.on_result(status_env, t0 + 1002, events);
        auto templ_cmd = require_command(state, t0 + 1002,
                                         RpcOperation::get_block_template, events);
        const auto variant = admit_variant(admitted22, "tpl-22-same-parent", false);
        auto templ_env = make_envelope(templ_cmd);
        templ_env.templ = make_template(variant);
        state.on_result(templ_env, t0 + 1003, events);
        const auto* publish = find_event(events, BridgeEventKind::template_publish);
        MP_CHECK(test, publish != nullptr);
        const TemplateLeaseIdentity variant_identity{
            variant.snapshot->template_id(), variant.snapshot->content_digest()};
        if (publish) {
            MP_CHECK(test, publish->transition ==
                               TemplateTransition::same_parent_new_template);
            MP_EQ_STRING(test, publish->template_id, "tpl-22-same-parent");
            MP_CHECK(test, publish->work_template ==
                               std::optional<TemplateLeaseIdentity>{variant_identity});
            MP_CHECK(test, !publish->work_template ||
                               publish->work_template->content_digest !=
                                   admitted22.snapshot->content_digest());
        }
        events.clear();
        auto status2_cmd =
            require_command(state, t0 + 2004, RpcOperation::get_info, events);
        auto status2_env = make_envelope(status2_cmd);
        status2_env.info = make_info(admitted22.fixture.height,
                                     admitted22.fixture.prev_hash_hex);
        state.on_result(status2_env, t0 + 2005, events);
        const auto* authority = find_event(events, BridgeEventKind::authority_state);
        MP_CHECK(test, authority != nullptr);
        if (authority) {
            MP_CHECK(test, authority->work_template ==
                               std::optional<TemplateLeaseIdentity>{variant_identity});
        }
        const auto telemetry = state.telemetry(t0 + 1003);
        MP_EQ(test, telemetry.template_publishes, 2u);
        MP_EQ_STRING(test, telemetry.parent_hash, admitted22.fixture.prev_hash_hex);
    }

    // Normal height advancement.
    {
        DaemonBridgeState state(config, 4001);
        constexpr std::uint64_t t0 = 80'000;
        events.clear();
        publish_initial(state, admitted22, t0, events);
        events.clear();
        auto status_cmd =
            require_command(state, t0 + 1001, RpcOperation::get_info, events);
        auto status_env = make_envelope(status_cmd);
        status_env.info = make_info(admitted23.fixture.height,
                                    admitted23.fixture.prev_hash_hex);
        state.on_result(status_env, t0 + 1002, events);
        const auto* tip = find_event(events, BridgeEventKind::tip_changed);
        MP_CHECK(test, tip != nullptr);
        if (tip) {
            MP_CHECK(test, tip->tip.has_value());
            MP_CHECK(test, tip->transition == TemplateTransition::height_advance);
        }
        MP_CHECK(test, !state.telemetry(t0 + 1002).chain_verification_pending);
        MP_CHECK(test, !state.telemetry(t0 + 1002).template_available);
        auto templ_cmd = require_command(state, t0 + 1002,
                                         RpcOperation::get_block_template, events);
        auto templ_env = make_envelope(templ_cmd);
        templ_env.templ = make_template(admitted23);
        state.on_result(templ_env, t0 + 1003, events);
        const auto* publish = find_event(events, BridgeEventKind::template_publish);
        MP_CHECK(test, publish != nullptr);
        if (publish) {
            MP_CHECK(test, publish->transition == TemplateTransition::height_advance);
            MP_EQ_STRING(test, publish->template_id, "tpl-23");
        }
        const auto telemetry = state.telemetry(t0 + 1003);
        MP_CHECK(test, telemetry.state == DaemonSyncState::ready);
        MP_CHECK(test, telemetry.template_available);
        MP_EQ_STRING(test, telemetry.template_id, "tpl-23");
        MP_EQ(test, telemetry.template_publishes, 2u);
        // A late old-tip status envelope cannot restore the older tip/template.
        events.clear();
        RpcResponseEnvelope late_old;
        late_old.session_id = state.session_id();
        late_old.generation = 1;
        late_old.operation = RpcOperation::get_info;
        late_old.info = make_info(admitted22.fixture.height,
                                  admitted22.fixture.prev_hash_hex);
        state.on_result(late_old, t0 + 1004, events);
        MP_CHECK(test, events.empty());
        const auto after_late = state.telemetry(t0 + 1004);
        MP_EQ(test, after_late.late_responses, 1u);
        MP_EQ_STRING(test, after_late.template_id, "tpl-23");
        MP_CHECK(test, after_late.observed_height ==
                           std::optional<std::uint64_t>{admitted23.fixture.height});
    }

    // Same-height parent change requires header ancestry verification.
    {
        DaemonBridgeState state(config, 4002);
        constexpr std::uint64_t t0 = 90'000;
        events.clear();
        publish_initial(state, admitted22, t0, events);
        events.clear();
        const auto variant = admit_variant(admitted22, "tpl-22-new-parent", true);
        auto status_cmd =
            require_command(state, t0 + 1001, RpcOperation::get_info, events);
        auto status_env = make_envelope(status_cmd);
        status_env.info = make_info(admitted22.fixture.height,
                                    variant.fixture.prev_hash_hex);
        state.on_result(status_env, t0 + 1002, events);
        const auto* tip = find_event(events, BridgeEventKind::tip_changed);
        MP_CHECK(test, tip != nullptr);
        if (tip) {
            MP_CHECK(test, !tip->tip.has_value());
            MP_CHECK(test, tip->transition ==
                               TemplateTransition::same_height_parent_change);
            MP_EQ_STRING(test, tip->reason, "requires_ancestry_verification");
        }
        auto telemetry = state.telemetry(t0 + 1002);
        MP_CHECK(test, telemetry.chain_verification_pending);
        MP_CHECK(test, !telemetry.template_available);
        MP_EQ(test, telemetry.reorganizations, 1u);
        auto header_cmd = require_command(state, t0 + 1002,
                                          RpcOperation::get_block_header_by_height,
                                          events);
        MP_EQ(test, header_cmd.header_height, admitted22.fixture.height - 1);
        // Wrong parent header fails closed.
        auto header_env = make_envelope(header_cmd);
        header_env.header = make_header(admitted22.fixture.height - 1,
                                        hash32_from_hex(std::string(64, 'e')));
        events.clear();
        state.on_result(header_env, t0 + 1003, events);
        const auto* failed = find_event(events, BridgeEventKind::unavailable);
        MP_CHECK(test, failed != nullptr);
        if (failed) MP_EQ_STRING(test, failed->reason, "chain_verification_failed");
        telemetry = state.telemetry(t0 + 1003);
        MP_EQ(test, telemetry.chain_verification_failures, 1u);
        MP_CHECK(test, telemetry.chain_verification_pending);
        MP_CHECK(test, !state.next_command(t0 + 1003, events).has_value());
        const auto retry_at = t0 + 1003 + config.retry_initial_ms;
        header_cmd = require_command(state, retry_at,
                                     RpcOperation::get_block_header_by_height,
                                     events);
        header_env = make_envelope(header_cmd);
        header_env.header = make_header(admitted22.fixture.height - 1,
                                        variant.fixture.prev_hash);
        events.clear();
        state.on_result(header_env, retry_at + 1, events);
        const auto* verified_tip = find_event(events, BridgeEventKind::tip_changed);
        MP_CHECK(test, verified_tip != nullptr);
        if (verified_tip) {
            MP_CHECK(test, verified_tip->tip.has_value());
            MP_CHECK(test, verified_tip->transition ==
                                   TemplateTransition::same_height_parent_change);
            MP_EQ_STRING(test, verified_tip->reason, "ancestry_verified");
        }
        MP_CHECK(test, !state.telemetry(retry_at + 1).chain_verification_pending);
        auto templ_cmd = require_command(state, retry_at + 1,
                                         RpcOperation::get_block_template,
                                         events);
        auto templ_env = make_envelope(templ_cmd);
        templ_env.templ = make_template(variant);
        events.clear();
        state.on_result(templ_env, retry_at + 2, events);
        const auto* publish = find_event(events, BridgeEventKind::template_publish);
        MP_CHECK(test, publish != nullptr);
        if (publish) {
            MP_CHECK(test, publish->transition ==
                                   TemplateTransition::same_height_parent_change);
            MP_EQ_STRING(test, publish->template_id, "tpl-22-new-parent");
        }
        telemetry = state.telemetry(retry_at + 2);
        MP_CHECK(test, telemetry.state == DaemonSyncState::ready);
        MP_EQ(test, telemetry.template_publishes, 2u);
    }

    // Lower-height chain transition requires ancestry verification too.
    {
        DaemonBridgeState state(config, 4003);
        constexpr std::uint64_t t0 = 100'000;
        events.clear();
        publish_initial(state, admitted23, t0, events);
        events.clear();
        auto status_cmd =
            require_command(state, t0 + 1001, RpcOperation::get_info, events);
        auto status_env = make_envelope(status_cmd);
        status_env.info = make_info(admitted22.fixture.height,
                                    admitted22.fixture.prev_hash_hex);
        state.on_result(status_env, t0 + 1002, events);
        const auto* tip = find_event(events, BridgeEventKind::tip_changed);
        MP_CHECK(test, tip != nullptr);
        if (tip) {
            MP_CHECK(test, !tip->tip.has_value());
            MP_CHECK(test, tip->transition ==
                                   TemplateTransition::lower_height_chain_transition);
        }
        MP_CHECK(test, state.telemetry(t0 + 1002).chain_verification_pending);
        auto header_cmd = require_command(state, t0 + 1002,
                                          RpcOperation::get_block_header_by_height,
                                          events);
        MP_EQ(test, header_cmd.header_height, admitted22.fixture.height - 1);
        auto header_env = make_envelope(header_cmd);
        header_env.header = make_header(admitted22.fixture.height - 1,
                                        admitted22.fixture.prev_hash);
        events.clear();
        state.on_result(header_env, t0 + 1003, events);
        const auto* verified_tip = find_event(events, BridgeEventKind::tip_changed);
        MP_CHECK(test, verified_tip != nullptr);
        if (verified_tip) {
            MP_CHECK(test, verified_tip->tip.has_value());
            MP_CHECK(test, verified_tip->transition ==
                                   TemplateTransition::lower_height_chain_transition);
        }
        auto templ_cmd = require_command(state, t0 + 1003,
                                         RpcOperation::get_block_template, events);
        auto templ_env = make_envelope(templ_cmd);
        templ_env.templ = make_template(admitted22);
        events.clear();
        state.on_result(templ_env, t0 + 1004, events);
        const auto* publish = find_event(events, BridgeEventKind::template_publish);
        MP_CHECK(test, publish != nullptr);
        if (publish) {
            MP_CHECK(test, publish->transition ==
                                   TemplateTransition::lower_height_chain_transition);
            MP_EQ_STRING(test, publish->template_id, "tpl-22");
        }
        const auto telemetry = state.telemetry(t0 + 1004);
        MP_CHECK(test, telemetry.state == DaemonSyncState::ready);
        MP_CHECK(test, telemetry.reorganizations >= 1u);
    }

    // Unknown parent ancestry (template does not match authoritative tip) fails
    // closed without replacing the current template.
    {
        DaemonBridgeState state(config, 4004);
        constexpr std::uint64_t t0 = 110'000;
        events.clear();
        publish_initial(state, admitted22, t0, events);
        events.clear();
        auto status_cmd =
            require_command(state, t0 + 1001, RpcOperation::get_info, events);
        auto status_env = make_envelope(status_cmd);
        status_env.info = make_info(admitted22.fixture.height,
                                    admitted22.fixture.prev_hash_hex);
        state.on_result(status_env, t0 + 1002, events);
        auto templ_cmd = require_command(state, t0 + 1002,
                                         RpcOperation::get_block_template, events);
        const auto mismatch = admit_variant(admitted22, "tpl-mismatch", true);
        auto templ_env = make_envelope(templ_cmd);
        templ_env.templ = make_template(mismatch);
        state.on_result(templ_env, t0 + 1003, events);
        const auto* invalid = find_event(events, BridgeEventKind::template_invalid);
        MP_CHECK(test, invalid != nullptr);
        if (invalid) {
            MP_CHECK(test, invalid->transition ==
                                   TemplateTransition::unknown_parent_ancestry);
            MP_EQ_STRING(test, invalid->reason,
                         "template_parent_or_height_or_difficulty_mismatch");
        }
        MP_CHECK(test, find_event(events, BridgeEventKind::template_publish) ==
                           nullptr);
        const auto telemetry = state.telemetry(t0 + 1003);
        MP_EQ(test, telemetry.unknown_ancestry_failures, 1u);
        MP_EQ_STRING(test, telemetry.template_id, "tpl-22");
    }
}

void test_backoff_and_telemetry(mp_test::Runner& test,
                                const FixtureData& fixture) {
    auto config = test_config();
    DaemonBridgeState state(config, 5000);
    std::vector<BridgeEvent> events;
    std::uint64_t now = 120'000;
    std::uint64_t attempts = 0;
    std::uint64_t previous_backoff = 0;
    std::uint64_t total_wait = 0;
    while (attempts < 30 && total_wait < 5'000) {
        auto command = state.next_command(now, events);
        if (!command) {
            ++now;
            ++total_wait;
            continue;
        }
        ++attempts;
        auto envelope = make_envelope(*command);
        envelope.error = RpcError::connect_refused;
        envelope.detail = "connection refused";
        state.on_result(envelope, now + 1, events);
        const auto telemetry = state.telemetry(now + 1);
        MP_CHECK(test, telemetry.next_retry_backoff_ms >= previous_backoff);
        MP_CHECK(test, telemetry.next_retry_backoff_ms <= config.retry_max_ms);
        MP_CHECK(test, telemetry.next_retry_backoff_ms >= config.retry_initial_ms);
        MP_CHECK(test, telemetry.consecutive_failures == attempts);
        MP_CHECK(test, telemetry.connect_errors >= attempts);
        MP_CHECK(test, telemetry.request_retries == attempts);
        MP_CHECK(test, !state.next_command(now + 1, events).has_value());
        previous_backoff = telemetry.next_retry_backoff_ms;
        now = now + 1 + telemetry.next_retry_backoff_ms;
        total_wait += 1 + telemetry.next_retry_backoff_ms;
    }
    MP_CHECK(test, attempts >= 3u);
    MP_CHECK(test, attempts <= 10u);
    MP_EQ(test, previous_backoff, config.retry_max_ms);

    // Recovery resets bounded failure/backoff state.
    events.clear();
    const auto recovery = require_command(state, now, RpcOperation::get_info, events);
    auto recovery_env = make_envelope(recovery);
    recovery_env.info = make_info(16276122, std::string(64, 'a'));
    state.on_result(recovery_env, now + 1, events);
    const auto recovered = state.telemetry(now + 1);
    MP_EQ(test, recovered.consecutive_failures, 0u);
    MP_EQ(test, recovered.next_retry_backoff_ms, 0u);
    MP_CHECK(test, recovered.reconnects >= 1u);
    MP_CHECK(test, recovered.observed_height ==
                       std::optional<std::uint64_t>{16276122});
    MP_CHECK(test, find_event(events, BridgeEventKind::tip_changed) != nullptr);
    const auto json = format_bridge_telemetry(recovered);
    MP_CHECK(test, json.find("\"state\":\"unavailable\"") != std::string::npos);
    MP_CHECK(test, json.find("\"observed_height\":16276122") != std::string::npos);
    MP_CHECK(test, json.find("\"template_age_ms\":null") != std::string::npos);
    MP_CHECK(test, json.find("\"pending_template_bytes\":0") != std::string::npos);
    MP_CHECK(test, json.find("\"rpc_latency_samples\":") != std::string::npos);
    MP_CHECK(test, json.find("mock-wallet-address") == std::string::npos);

    // Pending template byte budget is a fail-closed admission rejection.
    auto budget_config = test_config();
    const auto admitted = admit_fixture(fixture, "tpl-budget");
    if (admitted.snapshot->retained_bytes() > 0)
        budget_config.max_pending_template_bytes =
            admitted.snapshot->retained_bytes() - 1;
    else
        budget_config.max_pending_template_bytes = 1;
    DaemonBridgeState budget_state(budget_config, 5001);
    constexpr std::uint64_t bt0 = 140'000;
    std::vector<BridgeEvent> budget_events;
    auto status_cmd =
        require_command(budget_state, bt0, RpcOperation::get_info, budget_events);
    auto status_env = make_envelope(status_cmd);
    status_env.info = make_info(admitted.fixture.height,
                                admitted.fixture.prev_hash_hex);
    budget_state.on_result(status_env, bt0 + 1, budget_events);
    auto templ_cmd = require_command(budget_state, bt0 + 1,
                                     RpcOperation::get_block_template,
                                     budget_events);
    auto templ_env = make_envelope(templ_cmd);
    templ_env.templ = make_template(admitted);
    budget_state.on_result(templ_env, bt0 + 2, budget_events);
    const auto* rejected = find_event(budget_events, BridgeEventKind::template_invalid);
    MP_CHECK(test, rejected != nullptr);
    if (rejected) MP_EQ_STRING(test, rejected->reason,
                               "pending_template_budget_rejected");
    const auto budget_telemetry = budget_state.telemetry(bt0 + 2);
    MP_CHECK(test, !budget_telemetry.template_available);
    MP_EQ(test, budget_telemetry.pending_event_rejections, 1u);
    MP_EQ(test, budget_telemetry.invalid_templates, 1u);
    MP_CHECK(test, find_event(budget_events, BridgeEventKind::template_publish) ==
                       nullptr);
}

DaemonBridgeConfig authority_config() {
    auto config = test_config();
    config.tip_poll_interval_ms = 1000;
    config.template_poll_interval_ms = 1000;
    config.status_stale_ms = 1000;
    config.template_freshness_ms = 5000;
    config.outage_invalidate_ms = 3000;
    config.retry_initial_ms = 100;
    config.retry_max_ms = 800;
    return config;
}


void test_tip_authority_lifetime(mp_test::Runner& test,
                                 const FixtureData& fixture) {
    const auto admitted = admit_fixture(fixture, "tpl-auth");
    std::vector<BridgeEvent> events;

    // Valid tip observation -> failed initial template retrieval -> sustained
    // outage: tip authority must withdraw independently of template flags.
    {
        auto config = authority_config();
        DaemonBridgeState state(config, 6000);
        constexpr std::uint64_t t0 = 200'000;
        events.clear();
        auto status_cmd = require_command(state, t0, RpcOperation::get_info, events);
        auto status_env = make_envelope(status_cmd);
        status_env.info = make_info(admitted.fixture.height,
                                    admitted.fixture.prev_hash_hex);
        state.on_result(status_env, t0 + 1, events);
        const auto* tip_ev = find_event(events, BridgeEventKind::tip_changed);
        MP_CHECK(test, tip_ev != nullptr);
        if (tip_ev) {
            MP_CHECK(test, tip_ev->has_authority && tip_ev->tip_authorized);
            MP_CHECK(test, tip_ev->tip_authority_deadline_ms ==
                               std::optional<std::uint64_t>{t0 + 1 + 1000});
        }
        MP_CHECK(test, state.telemetry(t0 + 1).tip_authorized);
        MP_CHECK(test, !state.telemetry(t0 + 1).template_available);
        events.clear();
        // At exact status_stale deadline tip lease expires; no template exists.
        const auto tip_expiry = t0 + 1 + config.status_stale_ms;
        (void)state.next_command(tip_expiry, events);
        const auto* withdrawn = find_event(events, BridgeEventKind::tip_withdrawn);
        MP_CHECK(test, withdrawn != nullptr);
        if (withdrawn) {
            MP_CHECK(test, withdrawn->has_authority);
            MP_CHECK(test, !withdrawn->tip_authorized);
            MP_CHECK(test, !withdrawn->invalidate_work);
            MP_CHECK(test, withdrawn->reason == "status_stale");
        }
        const auto after_tip = state.telemetry(tip_expiry);
        MP_CHECK(test, !after_tip.tip_authorized);
        MP_CHECK(test, !after_tip.template_available);
        // Sustained outage marks disconnected and counts independently.
        const auto outage_at = t0 + 1 + config.outage_invalidate_ms;
        events.clear();
        (void)state.next_command(outage_at, events);
        const auto down = state.telemetry(outage_at);
        MP_CHECK(test, down.outage_invalidations == 1u);
        MP_CHECK(test, down.state == DaemonSyncState::disconnected);
        MP_CHECK(test, !down.tip_authorized);
    }
    // Fresh tip then direct outage (without a separate stale tick) still
    // withdraws tip authority with no template present.
    {
        auto config = authority_config();
        DaemonBridgeState state(config, 6001);
        constexpr std::uint64_t t0 = 205'000;
        events.clear();
        auto status_cmd = require_command(state, t0, RpcOperation::get_info, events);
        auto status_env = make_envelope(status_cmd);
        status_env.info = make_info(admitted.fixture.height,
                                    admitted.fixture.prev_hash_hex);
        state.on_result(status_env, t0 + 1, events);
        events.clear();
        const auto outage_at = t0 + 1 + config.outage_invalidate_ms;
        (void)state.next_command(outage_at, events);
        const auto* unavailable = find_event(events, BridgeEventKind::unavailable);
        MP_CHECK(test, unavailable != nullptr);
        if (unavailable) {
            MP_CHECK(test, unavailable->has_authority);
            MP_CHECK(test, !unavailable->tip_authorized);
            MP_CHECK(test, unavailable->invalidate_work);
        }
        const auto telemetry = state.telemetry(outage_at);
        MP_CHECK(test, !telemetry.tip_authorized);
        MP_CHECK(test, !telemetry.template_available);
        MP_CHECK(test, telemetry.outage_invalidations == 1u);
    }
    // Template freshness expiry while status is fresh retains tip authority;
    // later status staleness then withdraws it, then outage marks disconnected.
    {
        auto config = authority_config();
        config.status_stale_ms = 2000;
        config.template_freshness_ms = 1000;
        config.outage_invalidate_ms = 3000;
        DaemonBridgeState state(config, 6002);
        constexpr std::uint64_t t0 = 210'000;
        events.clear();
        publish_initial(state, admitted, t0, events);
        events.clear();
        const auto freshness_deadline = t0 + 2 + config.template_freshness_ms;
        (void)state.next_command(freshness_deadline, events);
        const auto* expired = find_event(events, BridgeEventKind::unavailable);
        MP_CHECK(test, expired != nullptr);
        if (expired) {
            MP_CHECK(test, expired->has_authority);
            MP_CHECK(test, expired->tip_authorized);
            MP_CHECK(test, expired->invalidate_work);
            MP_CHECK(test, expired->tip.has_value());
        }
        auto telemetry = state.telemetry(freshness_deadline);
        MP_CHECK(test, telemetry.template_available == false);
        MP_CHECK(test, telemetry.tip_authorized);
        events.clear();
        const auto tip_expiry = t0 + 1 + config.status_stale_ms;
        (void)state.next_command(tip_expiry, events);
        const auto* withdrawn = find_event(events, BridgeEventKind::tip_withdrawn);
        MP_CHECK(test, withdrawn != nullptr);
        if (withdrawn) {
            MP_CHECK(test, !withdrawn->tip_authorized);
            MP_CHECK(test, !withdrawn->invalidate_work);
        }
        telemetry = state.telemetry(tip_expiry);
        MP_CHECK(test, !telemetry.tip_authorized);
        const auto outage_at = t0 + 1 + config.outage_invalidate_ms;
        events.clear();
        (void)state.next_command(outage_at, events);
        telemetry = state.telemetry(outage_at);
        MP_CHECK(test, telemetry.outage_invalidations == 1u);
        MP_CHECK(test, telemetry.state == DaemonSyncState::disconnected ||
                           telemetry.state == DaemonSyncState::connecting);
    }
    // Work deadline is min(template freshness, status outage); fresh status
    // authority refresh extends deadlines via authority_state.
    {
        auto config = authority_config();
        config.status_stale_ms = 2000;
        config.template_freshness_ms = 5000;
        config.outage_invalidate_ms = 3000;
        DaemonBridgeState state(config, 6003);
        constexpr std::uint64_t t0 = 220'000;
        events.clear();
        publish_initial(state, admitted, t0, events);
        const auto* pub = find_event(events, BridgeEventKind::template_publish);
        MP_CHECK(test, pub != nullptr);
        if (pub) {
            MP_CHECK(test, pub->has_authority && pub->tip_authorized);
            MP_CHECK(test, pub->tip_authority_deadline_ms ==
                               std::optional<std::uint64_t>{t0 + 1 + 2000});
            MP_CHECK(test, pub->work_deadline_ms ==
                               std::optional<std::uint64_t>{t0 + 1 + 3000});
        }
        events.clear();
        auto status_cmd = require_command(state, t0 + 1001, RpcOperation::get_info,
                                          events);
        auto status_env = make_envelope(status_cmd);
        status_env.info = make_info(admitted.fixture.height,
                                    admitted.fixture.prev_hash_hex);
        state.on_result(status_env, t0 + 1002, events);
        const auto* ref = find_event(events, BridgeEventKind::authority_state);
        MP_CHECK(test, ref != nullptr);
        if (ref) {
            MP_CHECK(test, ref->has_authority && ref->tip_authorized);
            MP_CHECK(test, ref->tip_authority_deadline_ms ==
                               std::optional<std::uint64_t>{t0 + 1002 + 2000});
            MP_CHECK(test, ref->work_deadline_ms ==
                               std::optional<std::uint64_t>{t0 + 1002 + 3000});
        }
        const auto telemetry = state.telemetry(t0 + 1002);
        MP_CHECK(test, telemetry.tip_authority_deadline_ms ==
                           std::optional<std::uint64_t>{t0 + 1002 + 2000});
        MP_CHECK(test, telemetry.work_deadline_ms ==
                           std::optional<std::uint64_t>{t0 + 1002 + 3000});
    }
}

void test_header_and_conflict_authority(mp_test::Runner& test,
                                        const FixtureData& fixture) {
    const auto admitted = admit_fixture(fixture, "tpl-auth-conf");
    auto config = authority_config();
    std::vector<BridgeEvent> events;

    // Header request initiated under fresh status but completed after status
    // expiry must not restore authority; fresh status + header required.
    {
        auto header_config = config;
        header_config.request_timeout_ms = 2000;
        DaemonBridgeState state(header_config, 6100);
        constexpr std::uint64_t t0 = 230'000;
        events.clear();
        publish_initial(state, admitted, t0, events);
        events.clear();
        const auto variant = admit_variant(admitted, "tpl-new-parent", true);
        auto status_cmd = require_command(state, t0 + 1001, RpcOperation::get_info,
                                          events);
        auto status_env = make_envelope(status_cmd);
        status_env.info = make_info(admitted.fixture.height,
                                    variant.fixture.prev_hash_hex);
        state.on_result(status_env, t0 + 1002, events);
        MP_CHECK(test, state.telemetry(t0 + 1002).chain_verification_pending);
        MP_CHECK(test, !state.telemetry(t0 + 1002).tip_authorized);
        events.clear();
        auto header_cmd = require_command(state, t0 + 1002,
                                          RpcOperation::get_block_header_by_height,
                                          events);
        auto header_env = make_envelope(header_cmd);
        header_env.header = make_header(admitted.fixture.height - 1,
                                        variant.fixture.prev_hash);
        const auto expired_completion =
            t0 + 1002 + header_config.status_stale_ms;
        events.clear();
        state.on_result(header_env, expired_completion, events);
        MP_CHECK(test, find_event(events, BridgeEventKind::tip_changed) == nullptr);
        auto telemetry = state.telemetry(expired_completion);
        MP_CHECK(test, telemetry.chain_verification_pending);
        MP_CHECK(test, !telemetry.tip_authorized);
        // Next command must be a fresh status inquiry, not template.
        auto fresh_status = require_command(state, expired_completion,
                                            RpcOperation::get_info, events);
        auto fresh_env = make_envelope(fresh_status);
        fresh_env.info = make_info(admitted.fixture.height,
                                   variant.fixture.prev_hash_hex);
        events.clear();
        state.on_result(fresh_env, expired_completion + 1, events);
        MP_CHECK(test, state.telemetry(expired_completion + 1).chain_verification_pending);
        header_cmd = require_command(state, expired_completion + 1,
                                     RpcOperation::get_block_header_by_height,
                                     events);
        header_env = make_envelope(header_cmd);
        header_env.header = make_header(admitted.fixture.height - 1,
                                        variant.fixture.prev_hash);
        events.clear();
        state.on_result(header_env, expired_completion + 2, events);
        const auto* verified = find_event(events, BridgeEventKind::tip_changed);
        MP_CHECK(test, verified != nullptr);
        if (verified) {
            MP_CHECK(test, verified->has_authority && verified->tip_authorized);
            MP_CHECK(test, verified->tip.has_value());
        }
        telemetry = state.telemetry(expired_completion + 2);
        MP_CHECK(test, !telemetry.chain_verification_pending);
        MP_CHECK(test, telemetry.tip_authorized);
        const auto templ_cmd = require_command(state, expired_completion + 2,
                                               RpcOperation::get_block_template,
                                               events);
        (void)templ_cmd;
    }
    // Valid template conflicting with previously trusted status promptly
    // invalidates authority/work and triggers fresh status inquiry.
    {
        DaemonBridgeState state(config, 6101);
        constexpr std::uint64_t t0 = 240'000;
        events.clear();
        publish_initial(state, admitted, t0, events);
        events.clear();
        auto status_cmd = require_command(state, t0 + 1001, RpcOperation::get_info,
                                          events);
        auto status_env = make_envelope(status_cmd);
        status_env.info = make_info(admitted.fixture.height,
                                    admitted.fixture.prev_hash_hex);
        state.on_result(status_env, t0 + 1002, events);
        auto templ_cmd = require_command(state, t0 + 1002,
                                         RpcOperation::get_block_template, events);
        const auto conflict = admit_variant(admitted, "tpl-conflict", true);
        auto templ_env = make_envelope(templ_cmd);
        templ_env.templ = make_template(conflict);
        events.clear();
        state.on_result(templ_env, t0 + 1003, events);
        const auto* invalid = find_event(events, BridgeEventKind::template_invalid);
        MP_CHECK(test, invalid != nullptr);
        if (invalid) {
            MP_CHECK(test, invalid->has_authority);
            MP_CHECK(test, !invalid->tip_authorized);
            MP_CHECK(test, invalid->invalidate_work);
            MP_CHECK(test, invalid->reason ==
                               "template_parent_or_height_or_difficulty_mismatch");
        }
        auto telemetry = state.telemetry(t0 + 1003);
        MP_CHECK(test, !telemetry.tip_authorized);
        MP_CHECK(test, !telemetry.template_available);
        MP_CHECK(test, !telemetry.status_trusted);
        MP_CHECK(test, telemetry.unknown_ancestry_failures == 1u);
        // Retry must begin with fresh status inquiry.
        const auto retry_at = t0 + 1003 + config.retry_initial_ms;
        auto fresh_status = require_command(state, retry_at, RpcOperation::get_info,
                                            events);
        auto fresh_env = make_envelope(fresh_status);
        fresh_env.info = make_info(admitted.fixture.height,
                                   admitted.fixture.prev_hash_hex);
        events.clear();
        state.on_result(fresh_env, retry_at + 1, events);
        MP_CHECK(test, find_event(events, BridgeEventKind::tip_changed) != nullptr);
        const auto recovery_templ = require_command(state, retry_at + 1,
                                                    RpcOperation::get_block_template,
                                                    events);
        auto recovery_env = make_envelope(recovery_templ);
        recovery_env.templ = make_template(admitted);
        events.clear();
        state.on_result(recovery_env, retry_at + 2, events);
        MP_CHECK(test, find_event(events, BridgeEventKind::template_publish) != nullptr);
        telemetry = state.telemetry(retry_at + 2);
        MP_CHECK(test, telemetry.tip_authorized);
        MP_CHECK(test, telemetry.template_available);
    }
    // Delayed template result after status expiry/newer tip withdrawal is stale
    // and must not publish or restore authority; fresh evidence recovers.
    {
        auto delayed_config = config;
        delayed_config.request_timeout_ms = 2000;
        DaemonBridgeState state(delayed_config, 6102);
        constexpr std::uint64_t t0 = 250'000;
        events.clear();
        auto status_cmd = require_command(state, t0, RpcOperation::get_info, events);
        auto status_env = make_envelope(status_cmd);
        status_env.info = make_info(admitted.fixture.height,
                                    admitted.fixture.prev_hash_hex);
        state.on_result(status_env, t0 + 1, events);
        auto templ_cmd = require_command(state, t0 + 1,
                                         RpcOperation::get_block_template, events);
        auto templ_env = make_envelope(templ_cmd);
        templ_env.templ = make_template(admitted);
        const auto after_status_expiry =
            t0 + 1 + delayed_config.status_stale_ms;
        events.clear();
        state.on_result(templ_env, after_status_expiry, events);
        MP_CHECK(test, find_event(events, BridgeEventKind::template_publish) == nullptr);
        MP_CHECK(test, find_event(events, BridgeEventKind::tip_withdrawn) != nullptr);
        auto telemetry = state.telemetry(after_status_expiry);
        MP_CHECK(test, !telemetry.tip_authorized);
        MP_CHECK(test, !telemetry.template_available);
        MP_CHECK(test, telemetry.template_publishes == 0u);
        // Fresh status + template restore work.
        auto retry_at = after_status_expiry + 1;
        auto fresh_status = require_command(state, retry_at, RpcOperation::get_info,
                                            events);
        auto fresh_env = make_envelope(fresh_status);
        fresh_env.info = make_info(admitted.fixture.height,
                                   admitted.fixture.prev_hash_hex);
        events.clear();
        state.on_result(fresh_env, retry_at + 1, events);
        MP_CHECK(test, find_event(events, BridgeEventKind::tip_changed) != nullptr);
        auto fresh_template = require_command(state, retry_at + 1,
                                              RpcOperation::get_block_template,
                                              events);
        auto fresh_templ_env = make_envelope(fresh_template);
        fresh_templ_env.templ = make_template(admitted);
        events.clear();
        state.on_result(fresh_templ_env, retry_at + 2, events);
        MP_CHECK(test, find_event(events, BridgeEventKind::template_publish) != nullptr);
        telemetry = state.telemetry(retry_at + 2);
        MP_CHECK(test, telemetry.tip_authorized);
        MP_CHECK(test, telemetry.template_available);
    }
}

void test_bridge_event_queue_integrity(mp_test::Runner& test,
                                       const FixtureData& fixture) {
    const auto admitted = admit_fixture(fixture, "tpl-queue");
    const auto bytes = admitted.snapshot->retained_bytes();
    BridgeEvent publish;
    publish.kind = BridgeEventKind::template_publish;
    publish.snapshot = admitted.snapshot;
    publish.template_id = admitted.snapshot->template_id();
    publish.has_authority = true;
    publish.tip_authorized = true;
    publish.tip_authority_deadline_ms = 5000;
    publish.work_deadline_ms = 6000;
    publish.work_template = TemplateLeaseIdentity{
        admitted.snapshot->template_id(), admitted.snapshot->content_digest()};
    ChainTipObservation tip;
    tip.height = admitted.fixture.height;
    tip.top_hash = admitted.fixture.prev_hash;
    tip.next_difficulty = admitted.fixture.difficulty;
    publish.tip = tip;

    // Publication competing with invalidation at minimal capacity: control
    // wins, obsolete publication is superseded, no restore.
    {
        BridgeEventQueue queue(1, bytes);
        MP_CHECK(test, queue.push(publish));
        BridgeEvent withdraw;
        withdraw.kind = BridgeEventKind::tip_withdrawn;
        withdraw.has_authority = true;
        withdraw.tip_authorized = false;
        withdraw.invalidate_work = false;
        withdraw.work_deadline_ms = 6000;
        withdraw.work_template = publish.work_template;
        withdraw.reason = "status_stale";
        MP_CHECK(test, queue.push(withdraw));
        MP_CHECK(test, queue.pending_count() == 1u);
        MP_CHECK(test, queue.pending_bytes() == 0u);
        MP_CHECK(test, queue.superseded() >= 1u);
        TemplateSourceEvent event;
        MP_CHECK(test, queue.pop(event));
        MP_CHECK(test, event.kind == TemplateSourceEventKind::tip_withdrawn);
        MP_CHECK(test, event.has_authority && !event.tip_authorized);
        MP_CHECK(test, event.work_template == publish.work_template);
        MP_CHECK(test, !queue.pop(event));
        // Recovery publication can be delivered after control drained.
        MP_CHECK(test, queue.push(publish));
        MP_CHECK(test, queue.pop(event));
        MP_CHECK(test, event.kind == TemplateSourceEventKind::publish);
        MP_CHECK(test, event.publication.admitted_snapshot == admitted.snapshot);
    }
    // Multiple critical controls coalesce into one final authority state with
    // cumulative work invalidation; no critical transition disappears.
    {
        BridgeEventQueue queue(1, bytes);
        BridgeEvent invalidate;
        invalidate.kind = BridgeEventKind::tip_changed;
        invalidate.transition = TemplateTransition::unknown_parent_ancestry;
        invalidate.has_authority = true;
        invalidate.tip_authorized = false;
        invalidate.invalidate_work = true;
        invalidate.reason = "withdraw";
        MP_CHECK(test, queue.push(invalidate));
        BridgeEvent grant;
        grant.kind = BridgeEventKind::authority_state;
        grant.has_authority = true;
        grant.tip_authorized = true;
        grant.tip = tip;
        grant.tip_authority_deadline_ms = 7000;
        grant.work_deadline_ms = std::nullopt;
        grant.reason = "fresh_status";
        MP_CHECK(test, queue.push(grant));
        MP_CHECK(test, queue.overflows() >= 1u);
        TemplateSourceEvent event;
        MP_CHECK(test, queue.pop(event));
        MP_CHECK(test, event.has_authority);
        MP_CHECK(test, event.invalidate_work);
        MP_CHECK(test, event.tip_authorized);
        MP_CHECK(test, event.tip.has_value());
        MP_CHECK(test, event.tip_authority_deadline_ms ==
                           std::optional<std::uint64_t>{7000});
        MP_CHECK(test, !queue.pop(event));
    }
    // Latest template publication is retained when capacity/bytes are full;
    // oversized pending rejections are explicit.
    {
        BridgeEventQueue queue(1, bytes);
        MP_CHECK(test, queue.push(publish));
        const auto second = admit_fixture(fixture, "tpl-queue2");
        BridgeEvent publish2 = publish;
        publish2.snapshot = second.snapshot;
        publish2.template_id = second.snapshot->template_id();
        publish2.work_template = TemplateLeaseIdentity{
            second.snapshot->template_id(), second.snapshot->content_digest()};
        MP_CHECK(test, queue.push(publish2));
        MP_CHECK(test, queue.pending_bytes() == second.snapshot->retained_bytes());
        TemplateSourceEvent event;
        MP_CHECK(test, queue.pop(event));
        MP_CHECK(test, event.publication.admitted_snapshot == second.snapshot);
        MP_CHECK(test, event.work_template == publish2.work_template);
        BridgeEventQueue tiny(1, bytes - 1);
        MP_CHECK(test, !tiny.push(publish));
        MP_CHECK(test, tiny.rejections() == 1u);
        BridgeEvent control;
        control.kind = BridgeEventKind::tip_withdrawn;
        control.has_authority = true;
        control.tip_authorized = false;
        MP_CHECK(test, tiny.push(control));
        MP_CHECK(test, tiny.pop(event));
        MP_CHECK(test, event.kind == TemplateSourceEventKind::tip_withdrawn);
    }
}

} // namespace

// ---- MP-008A live-isolated policy ------------------------------------------

DaemonSyncState sync_state_of(const DaemonBridgeState& state) {
    return state.telemetry(10'000'000).state;
}

GetInfoResult make_live_info(const AdmittedTemplate& admitted,
                             const std::string& nettype) {
    auto info = make_info(admitted.fixture.height, admitted.fixture.prev_hash_hex);
    info.nettype = nettype;
    info.mainnet = nettype == "mainnet";
    info.testnet = nettype == "testnet";
    info.stagenet = nettype == "stagenet";
    return info;
}

void test_live_isolated_validation(mp_test::Runner& test) {
    auto config = test_config();
    config.expected_nettype = "testnet";
    MP_CHECK(test, validate_daemon_bridge_config(config).ok);
    config.expected_nettype = "fakechain";
    MP_CHECK(test, validate_daemon_bridge_config(config).ok);
    config.isolated_single_node = true;
    MP_CHECK(test, validate_daemon_bridge_config(config).ok);
    // Never accepted: mainnet, stagenet (shares the mainnet address prefix),
    // or any unknown/mis-cased value.
    for (const char* bad : {"mainnet", "stagenet", "Testnet", "regtest", " testnet"}) {
        config = test_config();
        config.expected_nettype = bad;
        MP_CHECK(test, !validate_daemon_bridge_config(config).ok);
    }
    // MP-010A: mainnet is accepted only with explicit opt-in, including the
    // standard mainnet daemon RPC port; without opt-in it stays refused.
    config = test_config();
    config.expected_nettype = "mainnet";
    config.port = 19950;
    MP_CHECK(test, !validate_daemon_bridge_config(config).ok);
    config.mainnet_opt_in = true;
    MP_CHECK(test, validate_daemon_bridge_config(config).ok);
    config.port = 14650;
    MP_CHECK(test, !validate_daemon_bridge_config(config).ok);
    config.port = 19950;
    config.expected_nettype = "stagenet";
    MP_CHECK(test, !validate_daemon_bridge_config(config).ok);
    config.expected_nettype = "mainnet";
    config.isolated_single_node = true;
    MP_CHECK(test, validate_daemon_bridge_config(config).ok);
    // Single-node tolerance needs an explicit declared network.
    config = test_config();
    config.isolated_single_node = true;
    MP_CHECK(test, !validate_daemon_bridge_config(config).ok);
    // Official default daemon RPC ports are never accepted, in any mode.
    for (const unsigned port_value : {14650u, 14651u, 19950u, 29950u, 39950u}) {
        const auto port = static_cast<std::uint16_t>(port_value);
        config = test_config();
        config.expected_nettype = "testnet";
        config.port = port;
        MP_CHECK(test, !validate_daemon_bridge_config(config).ok);
    }
    config = test_config();
    config.expected_nettype = "testnet";
    config.host = "192.168.1.10";
    MP_CHECK(test, !validate_daemon_bridge_config(config).ok);
}

void test_live_isolated_nettype_enforcement(mp_test::Runner& test,
                                            const FixtureData& fixture) {
    const auto admitted = admit_fixture(fixture, "tpl-live-nettype");
    auto config = test_config();
    config.expected_nettype = "testnet";
    DaemonBridgeState state(config, 6100);
    constexpr std::uint64_t t0 = 80'000;
    std::vector<BridgeEvent> events;

    // A mainnet daemon never gains tip authority and never receives a
    // template request, on every poll.
    for (int round = 0; round < 3; ++round) {
        const std::uint64_t now = t0 + static_cast<std::uint64_t>(round) * 1001;
        auto cmd = require_command(state, now, RpcOperation::get_info, events);
        auto env = make_envelope(cmd);
        env.info = make_live_info(admitted, "mainnet");
        state.on_result(env, now + 1, events);
        const auto telemetry = state.telemetry(now + 1);
        MP_EQ(test, telemetry.nettype_mismatches,
              static_cast<std::uint64_t>(round + 1));
        MP_CHECK(test, !telemetry.tip_authorized);
        MP_CHECK(test, !telemetry.synchronized || !telemetry.template_available);
        MP_CHECK(test, !telemetry.template_available);
        MP_EQ_STRING(test, telemetry.observed_nettype, "mainnet");
        MP_EQ_STRING(test, telemetry.expected_nettype, "testnet");
        MP_CHECK(test, telemetry.last_error.find("nettype_mismatch") !=
                           std::string::npos);
        MP_CHECK(test, sync_state_of(state) == DaemonSyncState::unavailable);
        // No template command may be scheduled while mismatched.
        auto next = state.next_command(now + 2, events);
        MP_CHECK(test, !next.has_value());
    }

    // nettype string right but flags contradictory: not an official daemon.
    {
        const std::uint64_t now = t0 + 10'000;
        auto cmd = require_command(state, now, RpcOperation::get_info, events);
        auto env = make_envelope(cmd);
        env.info = make_live_info(admitted, "testnet");
        env.info->mainnet = true;
        state.on_result(env, now + 1, events);
        MP_CHECK(test, !state.telemetry(now + 1).tip_authorized);
        MP_CHECK(test, state.telemetry(now + 1).last_error.find("inconsistent") !=
                           std::string::npos);
    }

    // The declared network is accepted, and work then flows normally.
    {
        const std::uint64_t now = t0 + 20'000;
        auto cmd = require_command(state, now, RpcOperation::get_info, events);
        auto env = make_envelope(cmd);
        env.info = make_live_info(admitted, "testnet");
        state.on_result(env, now + 1, events);
        auto template_cmd = require_command(
            state, now + 1, RpcOperation::get_block_template, events);
        auto template_env = make_envelope(template_cmd);
        template_env.templ = make_template(admitted);
        state.on_result(template_env, now + 2, events);
        const auto telemetry = state.telemetry(now + 2);
        MP_CHECK(test, telemetry.tip_authorized);
        MP_CHECK(test, telemetry.template_available);
        MP_CHECK(test, sync_state_of(state) == DaemonSyncState::ready);
    }

    // A network switch after readiness (daemon restarted as another net)
    // withdraws authority and work immediately.
    {
        events.clear();
        const std::uint64_t now = t0 + 21'500;
        auto cmd = require_command(state, now, RpcOperation::get_info, events);
        auto env = make_envelope(cmd);
        env.info = make_live_info(admitted, "mainnet");
        state.on_result(env, now + 1, events);
        const auto telemetry = state.telemetry(now + 1);
        MP_CHECK(test, !telemetry.tip_authorized);
        MP_CHECK(test, !telemetry.template_available);
        MP_CHECK(test, find_event(events, BridgeEventKind::unavailable) != nullptr ||
                           find_event(events, BridgeEventKind::template_invalid) != nullptr);
    }

    // MP-010A mainnet: explicit opt-in validates the nettype and consistent
    // mainnet flag, and an offline mainnet daemon never gains authority.
    {
        auto config = test_config();
        config.expected_nettype = "mainnet";
        config.mainnet_opt_in = true;
        DaemonBridgeState state(config, 6300);
        events.clear();
        const std::uint64_t now = t0 + 30'000;
        auto cmd = require_command(state, now, RpcOperation::get_info, events);
        auto env = make_envelope(cmd);
        env.info = make_live_info(admitted, "mainnet");
        env.info->offline = true;
        state.on_result(env, now + 1, events);
        MP_CHECK(test, !state.telemetry(now + 1).tip_authorized);
        MP_CHECK(test, !state.telemetry(now + 1).template_available);

        const std::uint64_t later = now + 2'001;
        auto cmd2 = require_command(state, later, RpcOperation::get_info, events);
        auto env2 = make_envelope(cmd2);
        env2.info = make_live_info(admitted, "mainnet");
        env2.info->mainnet = false;
        state.on_result(env2, later + 1, events);
        MP_CHECK(test, !state.telemetry(later + 1).tip_authorized);
        MP_CHECK(test, state.telemetry(later + 1).last_error.find("inconsistent") !=
                           std::string::npos);

        const std::uint64_t ready_time = later + 2'001;
        auto cmd3 = require_command(state, ready_time, RpcOperation::get_info, events);
        auto env3 = make_envelope(cmd3);
        env3.info = make_live_info(admitted, "mainnet");
        state.on_result(env3, ready_time + 1, events);
        auto template_cmd = require_command(
            state, ready_time + 1, RpcOperation::get_block_template, events);
        auto template_env = make_envelope(template_cmd);
        template_env.templ = make_template(admitted);
        state.on_result(template_env, ready_time + 2, events);
        MP_CHECK(test, state.telemetry(ready_time + 2).tip_authorized);
        MP_CHECK(test, state.telemetry(ready_time + 2).template_available);
        MP_CHECK(test, sync_state_of(state) == DaemonSyncState::ready);
    }
}

void test_live_isolated_single_node(mp_test::Runner& test,
                                    const FixtureData& fixture) {
    const auto admitted = admit_fixture(fixture, "tpl-live-single");
    constexpr std::uint64_t t0 = 120'000;

    auto single_node_info = [&](bool offline, std::uint64_t target) {
        auto info = make_live_info(admitted, "fakechain");
        info.offline = offline;
        info.target_height = target;
        return info;
    };

    // Without the explicit single-node declaration, a peerless --offline
    // daemon (offline=true, target_height=0) is unusable: unchanged policy.
    {
        auto config = test_config();
        config.expected_nettype = "fakechain";
        DaemonBridgeState state(config, 6200);
        std::vector<BridgeEvent> events;
        auto cmd = require_command(state, t0, RpcOperation::get_info, events);
        auto env = make_envelope(cmd);
        env.info = single_node_info(true, 0);
        state.on_result(env, t0 + 1, events);
        MP_CHECK(test, sync_state_of(state) == DaemonSyncState::unavailable);
        MP_CHECK(test, !state.telemetry(t0 + 1).tip_authorized);
        MP_CHECK(test, !state.next_command(t0 + 2, events).has_value());
    }

    // With --daemon-single-node, offline/target 0 proceeds to a template
    // request; the daemon's own getblocktemplate gate stays authoritative.
    for (bool offline : {true, false}) {
        auto config = test_config();
        config.expected_nettype = "fakechain";
        config.isolated_single_node = true;
        DaemonBridgeState state(config, 6201);
        std::vector<BridgeEvent> events;
        auto cmd = require_command(state, t0, RpcOperation::get_info, events);
        auto env = make_envelope(cmd);
        env.info = single_node_info(offline, 0);
        state.on_result(env, t0 + 1, events);
        auto template_cmd = require_command(
            state, t0 + 1, RpcOperation::get_block_template, events);
        auto template_env = make_envelope(template_cmd);
        template_env.templ = make_template(admitted);
        state.on_result(template_env, t0 + 2, events);
        const auto telemetry = state.telemetry(t0 + 2);
        MP_CHECK(test, telemetry.synchronized);
        MP_CHECK(test, telemetry.tip_authorized);
        MP_CHECK(test, telemetry.template_available);
        MP_CHECK(test, telemetry.daemon_offline == offline);
        MP_CHECK(test, sync_state_of(state) == DaemonSyncState::ready);
    }

    // Single-node tolerance does not hide a real sync gap: with a target
    // above the current height the daemon is still behind.
    {
        auto config = test_config();
        config.expected_nettype = "fakechain";
        config.isolated_single_node = true;
        DaemonBridgeState state(config, 6202);
        std::vector<BridgeEvent> events;
        auto cmd = require_command(state, t0, RpcOperation::get_info, events);
        auto env = make_envelope(cmd);
        env.info = single_node_info(false, admitted.fixture.height + 5);
        state.on_result(env, t0 + 1, events);
        MP_CHECK(test, sync_state_of(state) == DaemonSyncState::unsynchronized ||
                           sync_state_of(state) == DaemonSyncState::synchronizing);
        MP_CHECK(test, !state.telemetry(t0 + 1).tip_authorized);
    }

    // getblocktemplate BUSY (daemon not synchronized by its own check) still
    // fails closed even in single-node mode.
    {
        auto config = test_config();
        config.expected_nettype = "fakechain";
        config.isolated_single_node = true;
        DaemonBridgeState state(config, 6203);
        std::vector<BridgeEvent> events;
        auto cmd = require_command(state, t0, RpcOperation::get_info, events);
        auto env = make_envelope(cmd);
        env.info = single_node_info(false, 0);
        state.on_result(env, t0 + 1, events);
        auto template_cmd = require_command(
            state, t0 + 1, RpcOperation::get_block_template, events);
        auto busy = make_envelope(template_cmd);
        busy.error = RpcError::node_busy;
        busy.detail = "daemon reported BUSY";
        state.on_result(busy, t0 + 2, events);
        const auto telemetry = state.telemetry(t0 + 2);
        MP_CHECK(test, !telemetry.template_available);
        MP_CHECK(test, !telemetry.tip_authorized || sync_state_of(state) == DaemonSyncState::unsynchronized);
        MP_CHECK(test, sync_state_of(state) == DaemonSyncState::unsynchronized);
    }
}

void test_live_isolated_last_error(mp_test::Runner& test) {
    auto config = test_config();
    config.expected_nettype = "testnet";
    DaemonBridgeState state(config, 6300);
    std::vector<BridgeEvent> events;
    constexpr std::uint64_t t0 = 160'000;
    auto cmd = require_command(state, t0, RpcOperation::get_info, events);
    auto env = make_envelope(cmd);
    env.error = RpcError::http_status;
    env.detail = "HTTP 401: daemon requires RPC authentication "
                 "(--rpc-login digest is not supported)";
    state.on_result(env, t0 + 1, events);
    const auto telemetry = state.telemetry(t0 + 1);
    MP_CHECK(test, telemetry.last_error.find("HTTP 401") != std::string::npos);
    MP_CHECK(test, telemetry.last_error.find("get_info") != std::string::npos);
    const auto json = format_bridge_telemetry(telemetry);
    MP_CHECK(test, json.find("\"last_error\":\"get_info:") != std::string::npos);
    MP_CHECK(test, json.find("\"expected_nettype\":\"testnet\"") != std::string::npos);
    MP_CHECK(test, json.find("\"nettype_mismatches\":0") != std::string::npos);
    // Bounded: an oversized detail is truncated and never echoes unboundedly.
    auto cmd2 = require_command(state, t0 + 1500, RpcOperation::get_info, events);
    auto env2 = make_envelope(cmd2);
    env2.error = RpcError::http_malformed;
    env2.detail = std::string(5000, 'x');
    state.on_result(env2, t0 + 1501, events);
    MP_CHECK(test, state.telemetry(t0 + 1501).last_error.size() < 200u);
}

// MP-008B: a genuine daemon rebuilds the template on every poll and stamps the
// current second into the header. Timestamp-only differences within the
// tolerance must re-confirm the PUBLISHED work instead of republishing it.
TemplateFixture make_extra_tx_variant(const TemplateFixture& base) {
    Bytes synthetic(base.block.begin(), base.block.end() - 1);
    synthetic.push_back(0x01);
    Hash32 extra{};
    for (std::size_t i = 0; i < extra.size(); ++i)
        extra[i] = static_cast<std::uint8_t>(i * 7 + 3);
    synthetic.insert(synthetic.end(), extra.begin(), extra.end());
    const auto parsed = parse_block_template(synthetic);
    if (!parsed) throw std::runtime_error("extra-tx variant parse failed");
    tst::c29s::Header header{};
    header.major = parsed.value.header.major_version;
    header.minor = parsed.value.header.minor_version;
    header.timestamp = parsed.value.header.timestamp;
    header.previous = parsed.value.header.previous_hash;
    header.nonce8 = parsed.value.header.nonce8;
    TemplateFixture out = base;
    out.block = synthetic;
    out.hashing_blob = tst::c29s::hashing_blob(
        header, parsed.value.transaction_tree_root, parsed.value.transaction_count());
    return out;
}

AdmittedTemplate admit_template_fixture(const TemplateFixture& fixture,
                                        const std::string& template_id) {
    AdmittedTemplate out;
    out.fixture = fixture;
    TemplateMetadata metadata;
    metadata.height = fixture.height;
    metadata.previous_hash = fixture.prev_hash;
    metadata.network_difficulty = fixture.difficulty;
    auto admitted = admit_block_template(template_id, fixture.block,
                                         fixture.hashing_blob, metadata);
    if (!admitted) throw std::runtime_error("admit template fixture failed");
    out.snapshot = admitted.snapshot;
    return out;
}

// One authoritative poll (status then template) delivering `incoming`.
void poll_with(DaemonBridgeState& state, const AdmittedTemplate& incoming,
               std::uint64_t now, std::vector<BridgeEvent>& events) {
    events.clear();
    const auto status_cmd = require_command(state, now, RpcOperation::get_info, events);
    auto status_env = make_envelope(status_cmd);
    status_env.info = make_info(incoming.fixture.height, incoming.fixture.prev_hash_hex);
    state.on_result(status_env, now + 1, events);
    const auto template_cmd =
        require_command(state, now + 1, RpcOperation::get_block_template, events);
    auto templ_env = make_envelope(template_cmd);
    templ_env.templ = make_template(incoming);
    state.on_result(templ_env, now + 2, events);
}

void test_timestamp_only_refresh(mp_test::Runner& test, const FixtureData& fixture) {
    const auto published = admit_fixture(fixture, "tpl-published");
    {
        // Within tolerance: refresh of the published snapshot, no new job.
        auto config = test_config();
        config.template_timestamp_tolerance_ms = 15000;
        DaemonBridgeState state(config, 2000);
        std::vector<BridgeEvent> events;
        constexpr std::uint64_t t0 = 10'000;
        publish_initial(state, published, t0, events);
        const auto first = admit_variant(published, "tpl-poll-1", false); // +1 s
        poll_with(state, first, t0 + 1001, events);
        MP_CHECK(test, find_event(events, BridgeEventKind::template_publish) == nullptr);
        const auto* refresh = find_event(events, BridgeEventKind::template_refresh);
        MP_CHECK(test, refresh != nullptr);
        if (refresh) {
            MP_CHECK(test, refresh->transition == TemplateTransition::identical_template);
            MP_CHECK(test, refresh->snapshot == published.snapshot);
            MP_EQ_STRING(test, refresh->template_id, "tpl-published");
        }
        const auto telemetry = state.telemetry(t0 + 1004);
        MP_EQ(test, telemetry.template_publishes, 1u);
        MP_EQ(test, telemetry.template_refreshes, 1u);
        MP_EQ(test, telemetry.template_timestamp_refreshes, 1u);
        MP_EQ_STRING(test, telemetry.template_id, "tpl-published");
        MP_CHECK(test, telemetry.template_age_ms == std::optional<std::uint64_t>{0} ||
                           telemetry.template_age_ms.has_value());

        // Later polls whose timestamp is still within 15 s of the PUBLISHED
        // one keep refreshing the same work.
        auto later = make_same_parent_variant(published.fixture, 15);
        poll_with(state, admit_template_fixture(later, "tpl-poll-15"), t0 + 2002, events);
        MP_CHECK(test, find_event(events, BridgeEventKind::template_publish) == nullptr);
        MP_CHECK(test, find_event(events, BridgeEventKind::template_refresh) != nullptr);

        // One second past the tolerance relative to the published template:
        // genuinely new work, published with the same-parent transition.
        auto beyond = make_same_parent_variant(published.fixture, 16);
        const auto beyond_admitted = admit_template_fixture(beyond, "tpl-poll-16");
        poll_with(state, beyond_admitted, t0 + 3003, events);
        const auto* publish = find_event(events, BridgeEventKind::template_publish);
        MP_CHECK(test, publish != nullptr);
        if (publish) {
            MP_CHECK(test, publish->transition ==
                               TemplateTransition::same_parent_new_template);
            MP_EQ_STRING(test, publish->template_id, "tpl-poll-16");
        }
        MP_EQ(test, state.telemetry(t0 + 3010).template_publishes, 2u);
    }
    {
        // A different transaction set is never "timestamp only".
        auto config = test_config();
        DaemonBridgeState state(config, 2000);
        std::vector<BridgeEvent> events;
        constexpr std::uint64_t t0 = 20'000;
        publish_initial(state, published, t0, events);
        const auto with_tx = admit_template_fixture(
            make_extra_tx_variant(published.fixture), "tpl-with-tx");
        poll_with(state, with_tx, t0 + 1001, events);
        const auto* publish = find_event(events, BridgeEventKind::template_publish);
        MP_CHECK(test, publish != nullptr);
        if (publish)
            MP_CHECK(test, publish->transition ==
                               TemplateTransition::same_parent_new_template);
        MP_EQ(test, state.telemetry(t0 + 1010).template_timestamp_refreshes, 0u);
    }
    {
        // Negative control: tolerance 0 restores the MP-004 behaviour.
        auto config = test_config();
        config.template_timestamp_tolerance_ms = 0;
        DaemonBridgeState state(config, 2000);
        std::vector<BridgeEvent> events;
        constexpr std::uint64_t t0 = 30'000;
        publish_initial(state, published, t0, events);
        poll_with(state, admit_variant(published, "tpl-poll-1", false), t0 + 1001, events);
        MP_CHECK(test, find_event(events, BridgeEventKind::template_publish) != nullptr);
        MP_EQ(test, state.telemetry(t0 + 1010).template_timestamp_refreshes, 0u);
    }
    {
        auto config = test_config();
        config.template_timestamp_tolerance_ms = 120001;
        MP_CHECK(test, !validate_daemon_bridge_config(config).ok);
        config.template_timestamp_tolerance_ms = 120000;
        MP_CHECK(test, validate_daemon_bridge_config(config).ok);
    }
}


void test_zero_target_synchronization_semantics(mp_test::Runner& test,
                                                const FixtureData& fixture) {
    const auto admitted = admit_fixture(fixture, "tpl-zero-target");
    auto config = test_config();
    config.expected_nettype = "mainnet";
    config.mainnet_opt_in = true;
    config.port = 19950;
    constexpr std::uint64_t t0 = 140'000;

    auto observed_status = [&]() {
        // Exact observed v3.4.1 condition: daemon reports synchronized with an
        // advancing chain, one connected peer, offline=false, and
        // target_height=0 (upstream leaves the sync target at 0 when a peer
        // reports the same top height on handshake).
        auto info = make_info(admitted.fixture.height,
                              admitted.fixture.prev_hash_hex);
        info.target_height = 0;
        info.offline = false;
        info.outgoing_connections_count = 1;
        info.incoming_connections_count = 0;
        info.nettype = "mainnet";
        info.mainnet = true;
        info.testnet = false;
        info.stagenet = false;
        return info;
    };

    {
        DaemonBridgeState state(config, 7000);
        std::vector<BridgeEvent> events;
        auto cmd = require_command(state, t0, RpcOperation::get_info, events);
        auto env = make_envelope(cmd);
        env.info = observed_status();
        state.on_result(env, t0 + 1, events);
        MP_CHECK(test, state.telemetry(t0 + 1).status_trusted);
        MP_CHECK(test, state.telemetry(t0 + 1).synchronized);
        MP_CHECK(test, state.telemetry(t0 + 1).tip_authorized);
        MP_EQ(test, state.telemetry(t0 + 1).unsynchronized_observations, 0u);
        MP_CHECK(test, find_event(events, BridgeEventKind::tip_changed) != nullptr);
        auto template_cmd =
            require_command(state, t0 + 1, RpcOperation::get_block_template, events);
        auto template_env = make_envelope(template_cmd);
        template_env.templ = make_template(admitted);
        state.on_result(template_env, t0 + 2, events);
        MP_CHECK(test, state.telemetry(t0 + 2).template_available);
        MP_CHECK(test, state.telemetry(t0 + 2).tip_authorized);
        MP_CHECK(test, sync_state_of(state) == DaemonSyncState::ready);
        // Zero target never bypasses the status lease: authority expires.
        MP_CHECK(test, !state.telemetry(t0 + 1 + config.status_stale_ms).tip_authorized);
    }

    // Negative controls: zero target without proof is never blindly accepted.
    auto expect_rejected = [&](const GetInfoResult& info,
                               DaemonSyncState expected_state,
                               bool increments_unsynchronized = true) {
        DaemonBridgeState state(config, 7100);
        std::vector<BridgeEvent> events;
        auto cmd = require_command(state, t0, RpcOperation::get_info, events);
        auto env = make_envelope(cmd);
        env.info = info;
        state.on_result(env, t0 + 1, events);
        const auto telemetry = state.telemetry(t0 + 1);
        MP_CHECK(test, telemetry.state == expected_state);
        MP_CHECK(test, !telemetry.synchronized);
        MP_CHECK(test, !telemetry.tip_authorized);
        if (increments_unsynchronized)
            MP_CHECK(test, telemetry.unsynchronized_observations >= 1u);
        MP_CHECK(test, !state.next_command(t0 + 1, events).has_value());
    };
    {
        // Unknown/isolated peerless node: target absent and no connected peer.
        auto info = observed_status();
        info.outgoing_connections_count = 0;
        info.incoming_connections_count = 0;
        expect_rejected(info, DaemonSyncState::unsynchronized);
    }
    {
        // Offline node must fail closed even if a stale peer count is shown.
        auto info = observed_status();
        info.offline = true;
        expect_rejected(info, DaemonSyncState::unavailable, false);
    }
    {
        // A zero target with no coherent chain tip is not proof of sync.
        auto info = observed_status();
        info.top_block_hash = Hash32{};
        info.top_block_hash_hex = std::string(64, '0');
        expect_rejected(info, DaemonSyncState::unsynchronized);
    }
    {
        // Positive target still fails when the node is behind.
        auto info = observed_status();
        info.target_height = info.height + 5;
        expect_rejected(info, DaemonSyncState::unsynchronized);
    }
    {
        // Incoming-only peer evidence is also a live network connection.
        DaemonBridgeState state(config, 7200);
        std::vector<BridgeEvent> events;
        auto cmd = require_command(state, t0, RpcOperation::get_info, events);
        auto env = make_envelope(cmd);
        auto info = observed_status();
        info.outgoing_connections_count = 0;
        info.incoming_connections_count = 1;
        env.info = info;
        state.on_result(env, t0 + 1, events);
        MP_CHECK(test, state.telemetry(t0 + 1).synchronized);
        MP_CHECK(test, state.telemetry(t0 + 1).tip_authorized);
    }
}

void test_network_suspension_and_recovery(mp_test::Runner& test,
                                          const FixtureData& fixture) {
    const auto admitted = admit_fixture(fixture, "tpl-network");
    auto config = test_config();
    constexpr std::uint64_t t0 = 300'000;
    DaemonBridgeState state(config, 8000);
    std::vector<BridgeEvent> events;

    auto info = make_info(admitted.fixture.height,
                          admitted.fixture.prev_hash_hex);
    info.target_height = 0;
    info.outgoing_connections_count = 1;
    info.incoming_connections_count = 0;
    auto status_cmd = require_command(state, t0, RpcOperation::get_info, events);
    auto status_env = make_envelope(status_cmd);
    status_env.info = info;
    state.on_result(status_env, t0 + 1, events);
    MP_CHECK(test, state.telemetry(t0 + 1).synchronized);
    MP_EQ_STRING(test, state.telemetry(t0 + 1).sync_reason, "synchronized");
    MP_EQ(test, state.telemetry(t0 + 1).outgoing_connections, 1u);
    auto templ_cmd = require_command(state, t0 + 1,
                                     RpcOperation::get_block_template, events);
    auto templ_env = make_envelope(templ_cmd);
    templ_env.templ = make_template(admitted);
    state.on_result(templ_env, t0 + 2, events);
    MP_CHECK(test, sync_state_of(state) == DaemonSyncState::ready);
    MP_EQ_STRING(test, state.telemetry(t0 + 2).sync_reason, "synchronized");

    // Peer loss with target_height=0 invalidates work immediately and stops
    // template polling; status polling remains on the configured cadence.
    events.clear();
    status_cmd = require_command(state, t0 + 1001, RpcOperation::get_info, events);
    status_env = make_envelope(status_cmd);
    info.outgoing_connections_count = 0;
    info.incoming_connections_count = 0;
    status_env.info = info;
    state.on_result(status_env, t0 + 1002, events);
    const auto* unavailable = find_event(events, BridgeEventKind::unavailable);
    MP_CHECK(test, unavailable != nullptr);
    if (unavailable) {
        MP_CHECK(test, unavailable->has_authority);
        MP_CHECK(test, !unavailable->tip_authorized);
        MP_CHECK(test, unavailable->invalidate_work);
        MP_EQ_STRING(test, unavailable->reason, "daemon_unsynchronized");
    }
    auto lost = state.telemetry(t0 + 1002);
    MP_CHECK(test, lost.state == DaemonSyncState::unsynchronized);
    MP_CHECK(test, !lost.synchronized);
    MP_CHECK(test, !lost.template_available);
    MP_CHECK(test, !lost.tip_authorized);
    MP_EQ_STRING(test, lost.sync_reason, "missing_peers");
    MP_EQ(test, lost.outgoing_connections, 0u);
    MP_CHECK(test, !state.next_command(t0 + 1002, events).has_value());
    MP_CHECK(test, !state.next_command(t0 + 1003, events).has_value());
    status_cmd = require_command(state, t0 + 2002, RpcOperation::get_info, events);

    // Peer restoration resumes automatically once a fresh template matches the
    // trusted status, without any miner polling.
    events.clear();
    status_env = make_envelope(status_cmd);
    info.outgoing_connections_count = 1;
    status_env.info = info;
    state.on_result(status_env, t0 + 2003, events);
    MP_CHECK(test, find_event(events, BridgeEventKind::tip_changed) != nullptr);
    templ_cmd = require_command(state, t0 + 2003,
                                RpcOperation::get_block_template, events);
    templ_env = make_envelope(templ_cmd);
    templ_env.templ = make_template(admitted);
    events.clear();
    state.on_result(templ_env, t0 + 2004, events);
    MP_CHECK(test, find_event(events, BridgeEventKind::template_publish) != nullptr);
    const auto recovered = state.telemetry(t0 + 2004);
    MP_CHECK(test, recovered.state == DaemonSyncState::ready);
    MP_CHECK(test, recovered.synchronized && recovered.template_available);
    MP_CHECK(test, recovered.tip_authorized);
    MP_EQ_STRING(test, recovered.sync_reason, "synchronized");

    // A reached nonzero target_height still requires a live peer: peer loss
    // suspends work and peer restoration recovers automatically.
    events.clear();
    status_cmd = require_command(state, t0 + 3004, RpcOperation::get_info,
                                 events);
    status_env = make_envelope(status_cmd);
    info.target_height = info.height;
    info.outgoing_connections_count = 0;
    info.incoming_connections_count = 0;
    status_env.info = info;
    state.on_result(status_env, t0 + 3005, events);
    const auto* target_peer_lost =
        find_event(events, BridgeEventKind::unavailable);
    MP_CHECK(test, target_peer_lost != nullptr);
    if (target_peer_lost) {
        MP_CHECK(test, target_peer_lost->has_authority);
        MP_CHECK(test, !target_peer_lost->tip_authorized);
        MP_CHECK(test, target_peer_lost->invalidate_work);
    }
    const auto nonzero_peer_loss = state.telemetry(t0 + 3005);
    MP_CHECK(test, !nonzero_peer_loss.synchronized);
    MP_CHECK(test, !nonzero_peer_loss.template_available);
    MP_CHECK(test, !nonzero_peer_loss.tip_authorized);
    MP_EQ_STRING(test, nonzero_peer_loss.sync_reason, "missing_peers");
    MP_CHECK(test, !state.next_command(t0 + 3005, events).has_value());
    status_cmd = require_command(state, t0 + 4005, RpcOperation::get_info,
                                 events);
    status_env = make_envelope(status_cmd);
    info.outgoing_connections_count = 1;
    status_env.info = info;
    state.on_result(status_env, t0 + 4006, events);
    templ_cmd = require_command(state, t0 + 4006,
                                RpcOperation::get_block_template, events);
    templ_env = make_envelope(templ_cmd);
    templ_env.templ = make_template(admitted);
    state.on_result(templ_env, t0 + 4007, events);
    const auto nonzero_recovered = state.telemetry(t0 + 4007);
    MP_CHECK(test, nonzero_recovered.state == DaemonSyncState::ready);
    MP_CHECK(test, nonzero_recovered.synchronized &&
                       nonzero_recovered.template_available &&
                       nonzero_recovered.tip_authorized);
    MP_EQ_STRING(test, nonzero_recovered.sync_reason, "synchronized");

    // Active synchronization is distinguished from missing peers and also
    // suspends work immediately; reaching the target restores it.
    events.clear();
    status_cmd = require_command(state, t0 + 5006, RpcOperation::get_info,
                                 events);
    status_env = make_envelope(status_cmd);
    info.target_height = info.height + 5;
    status_env.info = info;
    state.on_result(status_env, t0 + 5007, events);
    const auto* syncing_unavailable =
        find_event(events, BridgeEventKind::unavailable);
    MP_CHECK(test, syncing_unavailable != nullptr);
    if (syncing_unavailable) MP_CHECK(test, syncing_unavailable->invalidate_work);
    const auto syncing = state.telemetry(t0 + 5007);
    MP_CHECK(test, !syncing.synchronized);
    MP_CHECK(test, !syncing.template_available);
    MP_EQ_STRING(test, syncing.sync_reason, "synchronizing");
    MP_CHECK(test, !state.next_command(t0 + 5007, events).has_value());
    status_cmd = require_command(state, t0 + 6007, RpcOperation::get_info,
                                 events);
    status_env = make_envelope(status_cmd);
    info.target_height = info.height;
    status_env.info = info;
    state.on_result(status_env, t0 + 6008, events);
    templ_cmd = require_command(state, t0 + 6008,
                                RpcOperation::get_block_template, events);
    templ_env = make_envelope(templ_cmd);
    templ_env.templ = make_template(admitted);
    state.on_result(templ_env, t0 + 6009, events);
    MP_CHECK(test, sync_state_of(state) == DaemonSyncState::ready);

    // Isolated single-node mode retains its explicit zero-target permission.
    auto single_config = config;
    single_config.expected_nettype = "fakechain";
    single_config.isolated_single_node = true;
    DaemonBridgeState single_state(single_config, 8001);
    std::vector<BridgeEvent> single_events;
    auto single_info = make_info(admitted.fixture.height,
                                 admitted.fixture.prev_hash_hex, 0, true);
    single_info.target_height = 0;
    single_info.outgoing_connections_count = 0;
    single_info.incoming_connections_count = 0;
    single_info.nettype = "fakechain";
    single_info.mainnet = false;
    auto single_cmd = require_command(single_state, t0, RpcOperation::get_info,
                                      single_events);
    auto single_env = make_envelope(single_cmd);
    single_env.info = single_info;
    single_state.on_result(single_env, t0 + 1, single_events);
    MP_CHECK(test, single_state.telemetry(t0 + 1).synchronized);
    MP_EQ_STRING(test, single_state.telemetry(t0 + 1).sync_reason,
                 "synchronized");
    auto single_templ = require_command(single_state, t0 + 1,
                                        RpcOperation::get_block_template,
                                        single_events);
    auto single_templ_env = make_envelope(single_templ);
    single_templ_env.templ = make_template(admitted);
    single_state.on_result(single_templ_env, t0 + 2, single_events);
    MP_CHECK(test, sync_state_of(single_state) == DaemonSyncState::ready);
}

int main(int argc, char** argv) {
    mp_test::Runner test("mp-daemon-bridge-state-tests");
    try {
        if (argc < 5)
            throw std::invalid_argument("expected three fixture txt/block pairs");
        const auto fixture22 = load_fixture(argv[1], argv[2]);
        const auto fixture23 = load_fixture(argv[3], argv[4]);
        test_validation(test);
        test_normal_lifecycle_and_refresh(test, fixture22);
        test_generation_fencing(test, fixture22);
        test_freshness_outage_and_recovery(test, fixture22);
        test_invalid_template_and_sync_states(test, fixture22);
        test_chain_transitions(test, fixture22, fixture23);
        test_backoff_and_telemetry(test, fixture22);
        test_tip_authority_lifetime(test, fixture22);
        test_header_and_conflict_authority(test, fixture22);
        test_bridge_event_queue_integrity(test, fixture22);
        test_live_isolated_validation(test);
        test_live_isolated_nettype_enforcement(test, fixture22);
        test_live_isolated_single_node(test, fixture22);
        test_live_isolated_last_error(test);
        test_timestamp_only_refresh(test, fixture22);
        test_zero_target_synchronization_semantics(test, fixture22);
        test_network_suspension_and_recovery(test, fixture22);
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << error.what() << '\n';
        return 1;
    }
    return test.finish();
}
