// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Swap MicroPool contributors
#include "server_test_support.hpp"
#include "alternative_proof_fixture.hpp"
#include "tst/micropool/block_template.hpp"
#include "tst/micropool/server.hpp"
#include "test_support.hpp"

#include <chrono>
#include <cstdint>
#include <deque>
#include <iostream>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

using namespace tst::micropool;
using namespace mp_server_test;

namespace {

class ManualTemplateSource final : public TemplateSource {
public:
    explicit ManualTemplateSource(std::size_t capacity) : capacity_(capacity) {}
    bool enqueue(TemplateSourceEvent event) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (queue_.size() >= capacity_) return false;
        queue_.push_back(std::move(event));
        return true;
    }
    bool poll(TemplateSourceEvent& event) override {
        std::lock_guard<std::mutex> lock(mutex_);
        if (queue_.empty()) return false;
        event = std::move(queue_.front());
        queue_.pop_front();
        return true;
    }
private:
    std::size_t capacity_;
    mutable std::mutex mutex_;
    std::deque<TemplateSourceEvent> queue_;
};

std::shared_ptr<const TemplateSnapshot> admitted_fixture(const FixtureData& fixture,
                                                         const std::string& id) {
    auto parsed = parse_block_template(fixture.block);
    if (!parsed) throw std::runtime_error("fixture parse failed");
    TemplateMetadata metadata;
    metadata.height = parsed.value.coinbase_height;
    metadata.previous_hash = parsed.value.header.previous_hash;
    metadata.network_difficulty = fixture.difficulty;
    auto admitted = admit_block_template(id, fixture.block, fixture.hashing_blob,
                                         metadata);
    if (!admitted) throw std::runtime_error("fixture admission failed");
    return admitted.snapshot;
}

std::shared_ptr<const TemplateSnapshot> admitted_publication(
    const TemplatePublication& publication) {
    auto admitted = admit_block_template(
        publication.template_id, publication.block_template_blob,
        publication.block_hashing_blob, publication.metadata);
    if (!admitted) throw std::runtime_error("publication admission failed");
    return admitted.snapshot;
}

TemplateSourceEvent publish_event(const std::shared_ptr<const TemplateSnapshot>& snapshot,
                                  const std::string& id, std::uint64_t tip_deadline,
                                  std::uint64_t work_deadline) {
    TemplateSourceEvent event;
    event.kind = TemplateSourceEventKind::publish;
    event.publication.template_id = id;
    event.publication.metadata.height = snapshot->height();
    event.publication.metadata.previous_hash = snapshot->previous_hash();
    event.publication.metadata.network_difficulty = snapshot->network_difficulty();
    event.publication.admitted_snapshot = snapshot;
    event.has_authority = true;
    event.tip_authorized = true;
    event.tip_authority_deadline_ms = tip_deadline;
    event.work_deadline_ms = work_deadline;
    event.work_template = TemplateLeaseIdentity{
        snapshot->template_id(), snapshot->content_digest()};
    event.invalidate_work = false;
    ChainTipObservation tip;
    tip.height = snapshot->height();
    tip.top_hash = snapshot->previous_hash();
    tip.next_difficulty = snapshot->network_difficulty();
    tip.generation = 1;
    event.tip = tip;
    return event;
}

TemplateSourceEvent refresh_event(const std::shared_ptr<const TemplateSnapshot>& snapshot,
                                  std::uint64_t tip_deadline,
                                  std::uint64_t work_deadline) {
    auto event = publish_event(snapshot, snapshot->template_id(), tip_deadline,
                               work_deadline);
    event.kind = TemplateSourceEventKind::refresh;
    event.reason = "authoritative_template_refresh";
    return event;
}

TemplateSourceEvent authority_status_event(
    const std::shared_ptr<const TemplateSnapshot>& snapshot,
    const std::optional<TemplateLeaseIdentity>& lease,
    std::uint64_t tip_deadline, std::uint64_t work_deadline) {
    TemplateSourceEvent event;
    event.kind = TemplateSourceEventKind::authority_state;
    event.reason = "status_refresh";
    event.has_authority = true;
    event.tip_authorized = true;
    event.tip_authority_deadline_ms = tip_deadline;
    event.work_deadline_ms = work_deadline;
    event.work_template = lease;
    event.invalidate_work = false;
    ChainTipObservation tip;
    tip.height = snapshot->height();
    tip.top_hash = snapshot->previous_hash();
    tip.next_difficulty = snapshot->network_difficulty();
    tip.generation = 1;
    event.tip = tip;
    return event;
}

void sync_source_events(TcpClient& client, const std::string& id) {
    client.send_all(job_request(id));
    const auto line = read_line_required(client, 3000);
    JsonDoc doc(line);
    if (jstring(doc.root(), "id") != std::optional<std::string>{id})
        throw std::runtime_error("unexpected sync reply: " + line);
}

class AuthorityHarness {
public:
    AuthorityHarness(ServerConfig config, FakeClock& clock,
                     ServerTestHooks hooks = {})
        : config_(std::move(config)), clock_fn_(clock.function()),
          hooks_(std::move(hooks)) {}
    ~AuthorityHarness() { stop(); }

    void start() {
        auto source = std::make_unique<ManualTemplateSource>(64);
        source_raw_ = source.get();
        sink_ = new MockCandidateSink(config_.max_candidate_sink_capacity);
        std::unique_ptr<CandidateSink> sink_owner(sink_);
        server_ = std::make_unique<Server>(
            config_, std::move(source), std::move(sink_owner),
            [this](LogLevel, std::string_view line) {
                std::lock_guard<std::mutex> lock(log_mutex_);
                logs_.emplace_back(line);
            },
            clock_fn_, hooks_);
        std::string error;
        if (!server_->start(error))
            throw std::runtime_error("server start failed: " + error);
        port_ = server_->bound_port();
        thread_ = std::thread([this] { server_->run(); });
    }
    void stop() {
        if (server_) server_->request_stop();
        if (thread_.joinable()) thread_.join();
    }
    bool enqueue(TemplateSourceEvent event) {
        return source_raw_ && source_raw_->enqueue(std::move(event));
    }
    TcpClient connect_client() {
        TcpClient client;
        if (!client.connect(port_, 1500)) throw std::runtime_error("connect failed");
        return client;
    }
    bool wait_for_log(std::string_view needle, int timeout_ms = 4000) {
        return wait_until([&] {
            std::lock_guard<std::mutex> lock(log_mutex_);
            for (const auto& line : logs_)
                if (line.find(needle) != std::string::npos) return true;
            return false;
        }, timeout_ms);
    }
    std::size_t log_count(std::string_view needle) const {
        std::lock_guard<std::mutex> lock(log_mutex_);
        std::size_t count = 0;
        for (const auto& line : logs_)
            if (line.find(needle) != std::string::npos) ++count;
        return count;
    }
    bool wait_until(const std::function<bool()>& predicate, int timeout_ms = 4000) {
        const auto deadline = std::chrono::steady_clock::now() +
                              std::chrono::milliseconds(timeout_ms);
        while (std::chrono::steady_clock::now() < deadline) {
            if (predicate()) return true;
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        return predicate();
    }
    MockCandidateSink& sink() { return *sink_; }
    ServerMetrics metrics() { return server_->metrics(); }
    Server& server() { return *server_; }
private:
    ServerConfig config_;
    ServerMonotonicClock clock_fn_;
    ServerTestHooks hooks_;
    ManualTemplateSource* source_raw_ = nullptr;
    MockCandidateSink* sink_ = nullptr;
    std::unique_ptr<Server> server_;
    std::thread thread_;
    std::uint16_t port_ = 0;
    mutable std::mutex log_mutex_;
    std::vector<std::string> logs_;
};

ServerConfig auth_config() {
    ServerConfig config;
    config.mock_mode = true;
    config.nonce_epoch = 0; // historical fixture namespace (explicit volatile epoch)
    config.nonce_first_sequence = 176515;
    config.job_ttl_ms = 0;
    config.template_ttl_ms = 0;
    config.log_level = LogLevel::info;
    config.max_connections = 8;
    config.max_authenticated_sessions = 8;
    config.max_history = 64;
    return config;
}

struct JobInfo {
    std::string id;
    std::uint64_t height = 0;
    Bytes pre_pow;
};

JobInfo parse_job(const std::string& line) {
    JsonDoc doc(line);
    auto* result = jfield(doc.root(), "result");
    if (!result || !yyjson_is_obj(result)) throw std::runtime_error("job missing");
    JobInfo job;
    auto* id = jfield(result, "job_id");
    if (!id) throw std::runtime_error("job id missing");
    if (yyjson_is_str(id)) job.id.assign(yyjson_get_str(id), yyjson_get_len(id));
    else job.id.assign(yyjson_get_raw(id), yyjson_get_len(id));
    const auto height = juint(result, "height");
    if (!height) throw std::runtime_error("height missing");
    job.height = *height;
    const auto pre = jstring(result, "pre_pow");
    const auto decoded = pre ? decode_hex(*pre, max_pre_pow_bytes) : std::nullopt;
    if (!decoded) throw std::runtime_error("pre_pow invalid");
    job.pre_pow = *decoded;
    return job;
}

JobInfo login_and_get_job(TcpClient& client, const std::string& label,
                          const std::string& prefix = "a") {
    client.send_all(login_request(prefix + "-login", label));
    auto login_line = read_line_required(client);
    JsonDoc login_doc(login_line);
    if (jstring(login_doc.root(), "result") != std::optional<std::string>{"ok"})
        throw std::runtime_error("login failed for " + label + ": " + login_line);
    client.send_all(job_request(prefix + "-job"));
    return parse_job(read_line_required(client));
}

void expect_submit_result(TcpClient& client, const std::string& id,
                          std::uint64_t height, const std::string& job_id,
                          std::uint32_t nonce, const ProofEdges& proof,
                          std::string_view expected) {
    client.send_all(submit_request(id, height, "\"" + job_id + "\"", nonce, proof));
    const auto line = read_line_required(client);
    JsonDoc doc(line);
    if (jstring(doc.root(), "id") != std::optional<std::string>{id} ||
        jstring(doc.root(), "result") != std::optional<std::string>{expected} ||
        !jnull(doc.root(), "error"))
        throw std::runtime_error("unexpected submit reply: " + line);
}

void expect_submit_error(TcpClient& client, const std::string& id,
                         std::uint64_t height, const std::string& job_id,
                         std::uint32_t nonce, const ProofEdges& proof,
                         std::int64_t expected_code) {
    client.send_all(submit_request(id, height, "\"" + job_id + "\"", nonce, proof));
    const auto line = read_line_required(client);
    JsonDoc doc(line);
    if (jstring(doc.root(), "id") != std::optional<std::string>{id} ||
        jerror_code(doc.root()) != std::optional<std::int64_t>{expected_code} ||
        !jnull(doc.root(), "result"))
        throw std::runtime_error("unexpected submit error reply: " + line);
}

void test_exact_deadline_and_grace(mp_test::Runner& test,
                                   const FixtureData& fixture) {
    const auto snapshot = admitted_fixture(fixture, "tpl-authority");

    // Tip authority expires before work deadline: ordinary work remains in
    // degraded grace, but candidate parent eligibility is unknown-parent and
    // requires canonical-chain verification.
    {
        constexpr std::uint64_t t0 = 1'000'000;
        FakeClock clock(t0);
        AuthorityHarness harness(auth_config(), clock);
        harness.start();
        MP_CHECK(test, harness.enqueue(publish_event(
            snapshot, "tpl-authority", t0 + 1000, t0 + 2000)));
        MP_CHECK(test, harness.wait_for_log("template_published"));
        TcpClient client = harness.connect_client();
        const auto job = login_and_get_job(client, "grace.1");
        MP_CHECK(test, job.pre_pow == fixture.hashing_blob);
        clock.set(t0 + 1500);
        expect_submit_result(client, "grace-submit", job.height, job.id,
                             fixture.nonce, fixture.proof, "ok");
        MP_CHECK(test, harness.wait_until([&] {
            return harness.sink().admitted_count() == 1u;
        }));
        const auto records = harness.sink().records();
        MP_EQ(test, records.size(), 1u);
        if (records.size() == 1) {
            MP_CHECK(test, records[0].original_template == snapshot);
            MP_CHECK(test, records[0].serialized_block == fixture.block);
            MP_CHECK(test, records[0].parent_eligibility ==
                               ParentEligibility::unknown_parent);
            MP_CHECK(test, records[0].requires_canonical_chain_check);
        }
        harness.stop();
        const auto metrics = harness.metrics();
        MP_EQ(test, metrics.accepted_shares, 1u);
        MP_CHECK(test, metrics.tip_authority_expirations >= 1u);
        MP_CHECK(test, metrics.candidate_parent_unknown >= 1u);
        MP_EQ(test, metrics.candidate_parent_current_eligible, 0u);
        MP_EQ(test, metrics.bridge_work_deadline_expirations, 0u);
    }
    // Request queued immediately before work deadline and processed after:
    // no ordinary share credit, stale network candidate preserved with
    // original template and canonical-check requirement.
    {
        constexpr std::uint64_t t0 = 1'100'000;
        FakeClock clock(t0);
        HookGate gate;
        ServerTestHooks hooks;
        hooks.before_frame_dispatch = [&gate] { gate.hook(); };
        AuthorityHarness harness(auth_config(), clock, hooks);
        harness.start();
        MP_CHECK(test, harness.enqueue(publish_event(
            snapshot, "tpl-authority", t0 + 5000, t0 + 2000)));
        MP_CHECK(test, harness.wait_for_log("template_published"));
        TcpClient client = harness.connect_client();
        const auto job = login_and_get_job(client, "queued.1");
        clock.set(t0 + 1999);
        gate.arm();
        client.send_all(submit_request("queued-expiry", job.height,
                                       "\"" + job.id + "\"", fixture.nonce,
                                       fixture.proof));
        MP_CHECK(test, gate.wait_reached(2000));
        clock.set(t0 + 2000);
        gate.release();
        expect_submit_result(client, "queued-expiry", job.height, job.id,
                             fixture.nonce, fixture.proof, "stale");
        MP_CHECK(test, harness.wait_until([&] {
            return harness.sink().admitted_count() == 1u;
        }));
        const auto records = harness.sink().records();
        MP_EQ(test, records.size(), 1u);
        if (records.size() == 1) {
            MP_CHECK(test, records[0].serialized_block == fixture.block);
            MP_CHECK(test, records[0].original_template == snapshot);
            MP_CHECK(test, records[0].parent_eligibility ==
                               ParentEligibility::same_parent_superseded);
            MP_CHECK(test, records[0].requires_canonical_chain_check);
            MP_CHECK(test, !records[0].source_job_active);
        }
        harness.stop();
        const auto metrics = harness.metrics();
        MP_EQ(test, metrics.accepted_shares, 0u);
        MP_CHECK(test, metrics.stale_shares >= 1u);
        MP_CHECK(test, metrics.bridge_work_deadline_expirations >= 1u);
        MP_CHECK(test, metrics.jobs_expired >= 1u);
    }
    // Valid historical proof submitted exactly at bridge work deadline: stale.
    {
        constexpr std::uint64_t t0 = 1'200'000;
        FakeClock clock(t0);
        AuthorityHarness harness(auth_config(), clock);
        harness.start();
        MP_CHECK(test, harness.enqueue(publish_event(
            snapshot, "tpl-authority", t0 + 5000, t0 + 2000)));
        MP_CHECK(test, harness.wait_for_log("template_published"));
        TcpClient client = harness.connect_client();
        const auto job = login_and_get_job(client, "exact.1");
        clock.set(t0 + 2000);
        expect_submit_result(client, "exact-submit", job.height, job.id,
                             fixture.nonce, fixture.proof, "stale");
        MP_CHECK(test, harness.wait_until([&] {
            return harness.sink().admitted_count() == 1u;
        }));
        const auto records = harness.sink().records();
        MP_EQ(test, records.size(), 1u);
        if (records.size() == 1) {
            MP_CHECK(test, records[0].serialized_block == fixture.block);
            MP_CHECK(test, records[0].original_template == snapshot);
            MP_CHECK(test, records[0].parent_eligibility ==
                               ParentEligibility::same_parent_superseded);
            MP_CHECK(test, records[0].requires_canonical_chain_check);
        }
        harness.stop();
        const auto metrics = harness.metrics();
        MP_EQ(test, metrics.accepted_shares, 0u);
        MP_CHECK(test, metrics.stale_shares >= 1u);
        MP_CHECK(test, metrics.bridge_work_deadline_expirations >= 1u);
    }
}

void test_retained_candidate_after_tip_authority_expiry(
    mp_test::Runner& test, const FixtureData& fixture) {
    const auto snapshot = admitted_fixture(fixture, "tpl-candidate");
    constexpr std::uint64_t t0 = 1'250'000;
    FakeClock clock(t0);
    AuthorityHarness harness(auth_config(), clock);
    harness.start();
    MP_CHECK(test, harness.enqueue(publish_event(
        snapshot, "tpl-candidate", t0 + 1000, t0 + 3000)));
    MP_CHECK(test, harness.wait_for_log("template_published"));
    TcpClient client = harness.connect_client();
    const auto job = login_and_get_job(client, "cand.1");
    expect_submit_result(client, "cand-submit", job.height, job.id,
                         fixture.nonce, fixture.proof, "ok");
    MP_CHECK(test, harness.wait_until([&] {
        return harness.sink().admitted_count() == 1u;
    }));
    {
        const auto records = harness.sink().records();
        MP_EQ(test, records.size(), 1u);
        if (records.size() == 1) {
            MP_CHECK(test, records[0].parent_eligibility ==
                               ParentEligibility::current_parent_eligible);
            MP_CHECK(test, !records[0].requires_canonical_chain_check);
            MP_CHECK(test, records[0].original_template == snapshot);
        }
    }
    // Tip authority expires while work remains in grace: retained candidate
    // must no longer carry unexpired submission eligibility, but its exact
    // original template/block data is preserved.
    clock.set(t0 + 1000);
    MP_CHECK(test, harness.wait_until([&] {
        const auto records = harness.sink().records();
        return records.size() == 1u &&
               records[0].parent_eligibility ==
                   ParentEligibility::unknown_parent &&
               records[0].requires_canonical_chain_check;
    }));
    {
        const auto records = harness.sink().records();
        if (records.size() == 1) {
            MP_CHECK(test, records[0].serialized_block == fixture.block);
            MP_CHECK(test, records[0].original_template == snapshot);
            MP_CHECK(test, records[0].independently_verified);
            MP_CHECK(test, records[0].correctly_constructed);
            MP_CHECK(test, records[0].mock_admitted);
        }
    }
    harness.stop();
    const auto metrics = harness.metrics();
    MP_EQ(test, metrics.accepted_shares, 1u);
    MP_CHECK(test, metrics.tip_authority_expirations >= 1u);
    MP_CHECK(test, metrics.candidate_record_bytes > 0u);
    MP_CHECK(test, metrics.candidate_record_bytes_high_water ==
                       metrics.candidate_record_bytes);
}

void test_conflicting_template_event_fails_closed(
    mp_test::Runner& test, const FixtureData& fixture) {
    const auto snapshot = admitted_fixture(fixture, "tpl-conflict-server");
    constexpr std::uint64_t t0 = 1'275'000;
    FakeClock clock(t0);
    AuthorityHarness harness(auth_config(), clock);
    harness.start();
    MP_CHECK(test, harness.enqueue(publish_event(
        snapshot, "tpl-conflict-server", t0 + 5000, t0 + 5000)));
    MP_CHECK(test, harness.wait_for_log("template_published"));
    TcpClient client = harness.connect_client();
    const auto job = login_and_get_job(client, "conflict.1");
    expect_submit_result(client, "pre-conflict", job.height, job.id,
                         fixture.nonce, fixture.proof, "ok");
    MP_CHECK(test, harness.wait_until([&] {
        return harness.sink().admitted_count() == 1u;
    }));
    // Bridge reports valid conflicting template evidence before the previous
    // work freshness window; server must invalidate work and reclassify the
    // retained candidate immediately.
    TemplateSourceEvent conflict;
    conflict.kind = TemplateSourceEventKind::rejected;
    conflict.transition = TemplateTransition::unknown_parent_ancestry;
    conflict.reason = "template_parent_or_height_or_difficulty_mismatch";
    conflict.has_authority = true;
    conflict.tip_authorized = false;
    conflict.invalidate_work = true;
    MP_CHECK(test, harness.enqueue(std::move(conflict)));
    MP_CHECK(test, harness.wait_for_log("template_rejected"));
    expect_submit_result(client, "post-conflict-stale", job.height, job.id,
                         fixture.nonce, fixture.proof, "stale");
    MP_CHECK(test, harness.wait_until([&] {
        const auto records = harness.sink().records();
        return records.size() == 1u &&
               records[0].parent_eligibility ==
                   ParentEligibility::unknown_parent &&
               records[0].requires_canonical_chain_check;
    }));
    {
        const auto records = harness.sink().records();
        if (records.size() == 1) {
            MP_CHECK(test, records[0].original_template == snapshot);
            MP_CHECK(test, records[0].serialized_block == fixture.block);
        }
    }
    harness.stop();
    const auto metrics = harness.metrics();
    MP_EQ(test, metrics.accepted_shares, 1u);
    MP_CHECK(test, metrics.stale_shares >= 1u);
    MP_CHECK(test, metrics.jobs_invalidated >= 1u);
    MP_CHECK(test, metrics.template_rejections >= 1u);
    MP_CHECK(test, metrics.authority_tip_withdrawals >= 1u);
}

void test_work_lease_identity_binding_and_refresh(
    mp_test::Runner& test, const FixtureData& fixture) {
    const auto snapshot = admitted_fixture(fixture, "tpl-lease-a");
    const auto other = admitted_fixture(fixture, "tpl-lease-b");
    MP_CHECK(test, !(snapshot->content_digest() == other->content_digest()));

    // Status-only refresh with matching template identity extends the exact
    // lease it authorizes; ordinary share credit works within that deadline.
    {
        constexpr std::uint64_t t0 = 1'350'000;
        FakeClock clock(t0);
        AuthorityHarness harness(auth_config(), clock);
        harness.start();
        MP_CHECK(test, harness.enqueue(publish_event(
            snapshot, snapshot->template_id(), t0 + 5000, t0 + 1000)));
        MP_CHECK(test, harness.wait_for_log("template_published"));
        TcpClient client = harness.connect_client();
        const auto job = login_and_get_job(client, "lease-match.1");
        clock.set(t0 + 500);
        const TemplateLeaseIdentity identity{snapshot->template_id(),
                                             snapshot->content_digest()};
        MP_CHECK(test, harness.enqueue(authority_status_event(
            snapshot, identity, t0 + 5500, t0 + 1500)));
        sync_source_events(client, "lease-match-sync");
        clock.set(t0 + 1200);
        expect_submit_result(client, "lease-match-submit", job.height, job.id,
                             fixture.nonce, fixture.proof, "ok");
        MP_CHECK(test, harness.wait_until([&] {
            return harness.sink().admitted_count() == 1u;
        }));
        harness.stop();
        const auto metrics = harness.metrics();
        MP_EQ(test, metrics.accepted_shares, 1u);
        MP_EQ(test, metrics.work_lease_identity_mismatches, 0u);
        MP_EQ(test, metrics.bridge_work_deadline_expirations, 0u);
    }

    // Status-only refresh carrying a different template identity cannot extend
    // A's lease; A expires at its original hard deadline.
    {
        constexpr std::uint64_t t0 = 1'360'000;
        FakeClock clock(t0);
        AuthorityHarness harness(auth_config(), clock);
        harness.start();
        MP_CHECK(test, harness.enqueue(publish_event(
            snapshot, snapshot->template_id(), t0 + 5000, t0 + 1000)));
        MP_CHECK(test, harness.wait_for_log("template_published"));
        TcpClient client = harness.connect_client();
        const auto job = login_and_get_job(client, "lease-mismatch.1");
        clock.set(t0 + 500);
        const TemplateLeaseIdentity other_identity{other->template_id(),
                                                   other->content_digest()};
        MP_CHECK(test, harness.enqueue(authority_status_event(
            snapshot, other_identity, t0 + 5500, t0 + 2000)));
        sync_source_events(client, "lease-mismatch-sync");
        clock.set(t0 + 1000);
        expect_submit_result(client, "lease-mismatch-submit", job.height,
                             job.id, fixture.nonce, fixture.proof, "stale");
        MP_CHECK(test, harness.wait_until([&] {
            return harness.sink().admitted_count() == 1u;
        }));
        harness.stop();
        const auto metrics = harness.metrics();
        MP_EQ(test, metrics.accepted_shares, 0u);
        MP_CHECK(test, metrics.work_lease_identity_mismatches >= 1u);
        MP_CHECK(test, metrics.bridge_work_deadline_expirations >= 1u);
    }

    // Identical independently revalidated template publication refreshes its
    // own lease and permits ordinary credit within the refreshed deadline.
    {
        constexpr std::uint64_t t0 = 1'370'000;
        FakeClock clock(t0);
        AuthorityHarness harness(auth_config(), clock);
        harness.start();
        MP_CHECK(test, harness.enqueue(publish_event(
            snapshot, snapshot->template_id(), t0 + 5000, t0 + 1000)));
        MP_CHECK(test, harness.wait_for_log("template_published"));
        TcpClient client = harness.connect_client();
        const auto job = login_and_get_job(client, "lease-refresh.1");
        clock.set(t0 + 500);
        MP_CHECK(test, harness.enqueue(refresh_event(
            snapshot, t0 + 5500, t0 + 1500)));
        MP_CHECK(test, harness.wait_for_log("template_refreshed"));
        clock.set(t0 + 1200);
        expect_submit_result(client, "lease-refresh-submit", job.height,
                             job.id, fixture.nonce, fixture.proof, "ok");
        MP_CHECK(test, harness.wait_until([&] {
            return harness.sink().admitted_count() == 1u;
        }));
        harness.stop();
        const auto metrics = harness.metrics();
        MP_EQ(test, metrics.accepted_shares, 1u);
        MP_CHECK(test, metrics.template_refreshes >= 1u);
        MP_EQ(test, metrics.work_lease_identity_mismatches, 0u);
    }

    // Expired work cannot be resurrected by a later status-only control event,
    // even with matching identity/deadline; no old work is pushed or reissued.
    {
        constexpr std::uint64_t t0 = 1'380'000;
        FakeClock clock(t0);
        AuthorityHarness harness(auth_config(), clock);
        harness.start();
        MP_CHECK(test, harness.enqueue(publish_event(
            snapshot, snapshot->template_id(), t0 + 5000, t0 + 1000)));
        MP_CHECK(test, harness.wait_for_log("template_published"));
        TcpClient client = harness.connect_client();
        client.send_all(login_request("lease-expired-login", "lease-expired.1"));
        JsonDoc login_doc(read_line_required(client));
        MP_CHECK(test, jstring(login_doc.root(), "result") ==
                           std::optional<std::string>{"ok"});
        client.send_all(job_request("lease-expired-job"));
        const auto job = parse_job(read_line_required(client));
        clock.set(t0 + 1000);
        MP_CHECK(test, harness.wait_for_log("bridge_work_deadline_expired"));
        const TemplateLeaseIdentity identity{snapshot->template_id(),
                                             snapshot->content_digest()};
        MP_CHECK(test, harness.enqueue(authority_status_event(
            snapshot, identity, t0 + 5500, t0 + 5000)));
        MP_CHECK(test, harness.wait_for_log("work_lease_ignored"));
        auto absent = client.read_line(200);
        MP_CHECK(test, !absent.got);
        expect_submit_result(client, "lease-expired-submit", job.height,
                             job.id, fixture.nonce, fixture.proof, "stale");
        MP_CHECK(test, harness.wait_until([&] {
            return harness.sink().admitted_count() == 1u;
        }));
        const auto records = harness.sink().records();
        MP_EQ(test, records.size(), 1u);
        if (records.size() == 1) {
            MP_CHECK(test, records[0].serialized_block == fixture.block);
            MP_CHECK(test, records[0].original_template == snapshot);
            MP_CHECK(test, records[0].parent_eligibility ==
                               ParentEligibility::same_parent_superseded);
            MP_CHECK(test, records[0].requires_canonical_chain_check);
        }
        harness.stop();
        const auto metrics = harness.metrics();
        MP_EQ(test, metrics.accepted_shares, 0u);
        MP_CHECK(test, metrics.bridge_work_deadline_expirations >= 1u);
        MP_CHECK(test, metrics.template_publications == 1u);
        MP_CHECK(test, metrics.job_broadcasts == 0u);
    }
}

void test_expired_job_push_and_recovery(mp_test::Runner& test,
                                        const FixtureData& fixture) {
    const auto snapshot = admitted_fixture(fixture, "tpl-push");
    constexpr std::uint64_t t0 = 1'300'000;
    FakeClock clock(t0);
    HookGate gate;
    ServerTestHooks hooks;
    hooks.after_template_dispatch = [&gate] { gate.hook(); };
    AuthorityHarness harness(auth_config(), clock, hooks);
    harness.start();
    TcpClient client = harness.connect_client();
    client.send_all(login_request("push-login", "push.1"));
    JsonDoc login_doc(read_line_required(client));
    MP_CHECK(test, jstring(login_doc.root(), "result") ==
                       std::optional<std::string>{"ok"});
    // No template yet: request establishes persistent work subscription.
    client.send_all(job_request("push-nojob"));
    {
        JsonDoc doc(read_line_required(client));
        MP_CHECK(test, jerror_code(doc.root()) ==
                           std::optional<std::int64_t>{-32506});
    }
    gate.arm();
    MP_CHECK(test, harness.enqueue(publish_event(
        snapshot, "tpl-push", t0 + 5000, t0 + 1000)));
    MP_CHECK(test, gate.wait_reached(2000));
    clock.set(t0 + 1000);
    gate.release();
    // Expired unsent job push must not reach the client.
    auto absent = client.read_line(250);
    MP_CHECK(test, !absent.got);
    // Fresh recovery publication automatically pushes work without polling.
    MP_CHECK(test, harness.enqueue(publish_event(
        snapshot, "tpl-push", t0 + 8000, t0 + 6000)));
    const auto line = read_line_required(client, 3000);
    JsonDoc doc(line);
    MP_CHECK(test, jstring(doc.root(), "id") ==
                       std::optional<std::string>{"Stratum"});
    const auto recovered = parse_job(line);
    MP_CHECK(test, !recovered.id.empty());
    MP_EQ(test, recovered.height, snapshot->height());
    harness.stop();
    const auto metrics = harness.metrics();
    MP_CHECK(test, metrics.bridge_work_deadline_expirations >= 1u);
    MP_CHECK(test, metrics.jobs_expired >= 1u);
    MP_CHECK(test, metrics.job_broadcasts >= 1u);
    MP_EQ(test, metrics.accepted_shares, 0u);
}

void test_timestamp_refresh_predecessor_credit(mp_test::Runner& test,
                                               const FixtureData& fixture) {
    const auto snapshot_a = admitted_fixture(fixture, "tpl-ts-a");
    const auto snapshot_b = admitted_publication(
        timestamp_variant_publication(fixture, "tpl-ts-b", 60));

    // Within bounded grace a timestamp-refresh predecessor share is credited
    // for its owning session only, replay-protected, with the immutable old
    // template and candidate preserved. After the grace it is stale again.
    {
        constexpr std::uint64_t t0 = 1'500'000;
        FakeClock clock(t0);
        auto config = auth_config();
        config.timestamp_refresh_grace_ms = 5000;
        AuthorityHarness harness(config, clock);
        harness.start();
        MP_CHECK(test, harness.enqueue(publish_event(
            snapshot_a, "tpl-ts-a", t0 + 100000, t0 + 100000)));
        MP_CHECK(test, harness.wait_for_log("template_published"));
        TcpClient client = harness.connect_client();
        const auto job_a = login_and_get_job(client, "ts.1");
        MP_CHECK(test, job_a.pre_pow == fixture.hashing_blob);

        MP_CHECK(test, harness.enqueue(publish_event(
            snapshot_b, "tpl-ts-b", t0 + 100000, t0 + 100000)));
        MP_CHECK(test, harness.wait_until([&] {
            return harness.log_count("\"event\":\"template_published\"") >= 2u;
        }));
        const auto push_line = read_line_required(client, 3000);
        JsonDoc push_doc(push_line);
        MP_CHECK(test, jstring(push_doc.root(), "id") ==
                           std::optional<std::string>{"Stratum"});
        const auto job_b = parse_job(push_line);
        MP_CHECK(test, job_b.id != job_a.id);
        MP_EQ(test, job_b.height, job_a.height);
        MP_CHECK(test, job_b.pre_pow != job_a.pre_pow);

        clock.set(t0 + 1000);
        expect_submit_result(client, "pred-credit", job_a.height, job_a.id,
                             fixture.nonce, fixture.proof, "ok");
        MP_CHECK(test, harness.wait_until([&] {
            return harness.sink().admitted_count() == 1u;
        }));
        {
            const auto records = harness.sink().records();
            MP_EQ(test, records.size(), 1u);
            if (records.size() == 1) {
                MP_CHECK(test, records[0].original_template == snapshot_a);
                MP_CHECK(test, records[0].serialized_block == fixture.block);
                MP_CHECK(test, records[0].source_job_active == false);
                MP_CHECK(test, records[0].parent_eligibility ==
                                   ParentEligibility::same_parent_superseded);
                MP_CHECK(test, records[0].requires_canonical_chain_check);
            }
        }
        expect_submit_error(client, "pred-dup", job_a.height, job_a.id,
                            fixture.nonce, fixture.proof, -32503);

        // Another session cannot credit the predecessor job identity.
        TcpClient other = harness.connect_client();
        const auto other_job = login_and_get_job(other, "ts-other", "b");
        auto other_request = submit_request("pred-other", job_a.height,
                                            "\"" + job_a.id + "\"",
                                            fixture.nonce, fixture.proof);
        other.send_all(other_request);
        {
            JsonDoc doc(read_line_required(other));
            MP_CHECK(test, jstring(doc.root(), "result") ==
                               std::optional<std::string>{"stale"});
        }
        (void)other_job;

        // Advance to the bounded grace deadline: slot/replay map expired and
        // the same old-job proof is stale again, with no second candidate.
        clock.set(t0 + 5000);
        MP_CHECK(test, harness.wait_for_log("timestamp_predecessor_expired"));
        expect_submit_result(client, "pred-expired", job_a.height, job_a.id,
                             fixture.nonce, fixture.proof, "stale");
        MP_CHECK(test, harness.wait_until([&] {
            return harness.sink().duplicate_count() >= 1u;
        }));
        harness.stop();
        const auto metrics = harness.metrics();
        MP_EQ(test, metrics.accepted_shares, 1u);
        MP_EQ(test, metrics.timestamp_predecessor_credits, 1u);
        MP_CHECK(test, metrics.timestamp_predecessor_expirations >= 1u);
        MP_CHECK(test, metrics.stale_shares >= 1u);
        MP_EQ(test, metrics.candidate_discoveries, 2u);
        MP_EQ(test, harness.sink().admitted_count(), 1u);
    }

    // Current-parent authority invalidation (same-height parent change) clears
    // the predecessor immediately; an unexpired old-job proof cannot be
    // credited after the reorg.
    {
        const auto snapshot_c = admitted_publication(
            variant_publication(fixture, "tpl-ts-parent-c", 0x5a));
        constexpr std::uint64_t t0 = 1'600'000;
        FakeClock clock(t0);
        auto config = auth_config();
        config.timestamp_refresh_grace_ms = 5000;
        AuthorityHarness harness(config, clock);
        harness.start();
        MP_CHECK(test, harness.enqueue(publish_event(
            snapshot_a, snapshot_a->template_id(), t0 + 100000, t0 + 100000)));
        MP_CHECK(test, harness.wait_for_log("template_published"));
        TcpClient client = harness.connect_client();
        const auto job_a = login_and_get_job(client, "tsp.1");
        MP_CHECK(test, harness.enqueue(publish_event(
            snapshot_b, snapshot_b->template_id(), t0 + 100000, t0 + 100000)));
        MP_CHECK(test, harness.wait_until([&] {
            return harness.log_count("\"event\":\"template_published\"") >= 2u;
        }));
        (void)read_line_required(client, 3000); // job B push
        MP_CHECK(test, harness.enqueue(publish_event(
            snapshot_c, snapshot_c->template_id(), t0 + 100000, t0 + 100000)));
        MP_CHECK(test, harness.wait_until([&] {
            return harness.log_count("\"event\":\"template_published\"") >= 3u;
        }));
        (void)read_line_required(client, 3000); // job C push
        clock.set(t0 + 1000);
        expect_submit_result(client, "pred-parent-stale", job_a.height, job_a.id,
                             fixture.nonce, fixture.proof, "stale");
        harness.stop();
        const auto metrics = harness.metrics();
        MP_EQ(test, metrics.accepted_shares, 0u);
        MP_EQ(test, metrics.timestamp_predecessor_credits, 0u);
        MP_CHECK(test, metrics.stale_shares >= 1u);
        MP_CHECK(test, metrics.jobs_invalidated >= 1u);
    }
}

void test_alternative_proof_candidate_identity(mp_test::Runner& test,
                                               const FixtureData& fixture) {
    // MP-008D1 O-2: two valid proofs on the same job/template share the
    // canonical block identity. The first remains the sole authoritative
    // candidate; the alternative is recognized and never creates a second
    // mock-sink record or submission path.
    const auto snapshot = admitted_fixture(fixture, "tpl-alt-proof");
    constexpr std::uint64_t t0 = 1'700'000;
    FakeClock clock(t0);
    AuthorityHarness harness(auth_config(), clock);
    harness.start();
    MP_CHECK(test, harness.enqueue(publish_event(
        snapshot, "tpl-alt-proof", t0 + 100000, t0 + 100000)));
    MP_CHECK(test, harness.wait_for_log("template_published"));
    TcpClient client = harness.connect_client();
    const auto job = login_and_get_job(client, "alt.1");
    clock.set(t0 + 1000);
    expect_submit_result(client, "alt-first", job.height, job.id,
                         fixture.nonce, fixture.proof, "ok");
    MP_CHECK(test, harness.wait_until([&] {
        return harness.sink().admitted_count() == 1u;
    }));
    expect_submit_result(client, "alt-second", job.height, job.id,
                         mp_test::fixture22_alternative_nonce,
                         mp_test::fixture22_alternative_proof, "ok");
    MP_CHECK(test, harness.wait_for_log("candidate_alternative_proof"));
    harness.stop();
    const auto lifecycle = harness.server().block_lifecycle_metrics();
    MP_EQ(test, lifecycle.cumulative.alternative_proofs, 1u);
    MP_EQ(test, lifecycle.cumulative.identity_conflicts, 0u);
    MP_EQ(test, lifecycle.cumulative.duplicate_candidates, 0u);
    MP_EQ(test, lifecycle.cumulative.candidates_admitted, 1u);
    MP_EQ(test, lifecycle.current.total_candidates, 1u);
    const auto snapshots = harness.server().block_candidate_snapshots();
    MP_EQ(test, snapshots.size(), 1u);
    if (snapshots.size() == 1)
        MP_EQ(test, snapshots[0].search_nonce, fixture.nonce);
    MP_EQ(test, harness.sink().admitted_count(), 1u);
    MP_CHECK(test, harness.sink().duplicate_count() >= 1u);
    const auto metrics = harness.metrics();
    MP_EQ(test, metrics.accepted_shares, 2u);
    MP_EQ(test, metrics.stale_shares, 0u);
}

} // namespace

int main(int argc, char** argv) {
    mp_test::Runner test("mp-server-authority-deadline-tests");
    try {
        if (argc < 3) throw std::invalid_argument("expected fixture txt and block");
        const auto fixture = load_fixture(argv[1], argv[2]);
        test_exact_deadline_and_grace(test, fixture);
        test_retained_candidate_after_tip_authority_expiry(test, fixture);
        test_conflicting_template_event_fails_closed(test, fixture);
        test_work_lease_identity_binding_and_refresh(test, fixture);
        test_expired_job_push_and_recovery(test, fixture);
        test_timestamp_refresh_predecessor_credit(test, fixture);
        test_alternative_proof_candidate_identity(test, fixture);
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << error.what() << '\n';
        return 1;
    }
    return test.finish();
}
