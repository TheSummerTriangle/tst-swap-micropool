// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Swap MicroPool contributors
#include "test_support.hpp"
#include "tst/micropool/jobs.hpp"
#include "tst/micropool/server.hpp"
#include "tst/micropool/template_source.hpp"

#include <chrono>
#include <cstdint>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

using namespace tst::micropool;

namespace {

class ExistingSink final : public CandidateSink {
public:
    explicit ExistingSink(std::shared_ptr<const TemplateSnapshot> snapshot)
        : snapshot_(std::move(snapshot)) {}
    CandidateAdmissionResult admit(const CandidateRecord&) override { return {}; }
    std::size_t admitted_count() const noexcept override { return 1; }
    std::size_t capacity() const noexcept override { return 1; }
    std::vector<std::shared_ptr<const TemplateSnapshot>> retained_template_refs()
        const override {
        return {snapshot_};
    }

private:
    std::shared_ptr<const TemplateSnapshot> snapshot_;
};

void check_preexisting_sink(mp_test::Runner& test, const std::string& txt,
                            const std::string& block, bool custom) {
    auto old = load_fixture_template(txt, block, "existing-template");
    auto next = load_fixture_template(txt, block, "incoming-template");
    MP_CHECK(test, old.ok && next.ok);
    if (!old.ok || !next.ok) return;
    const auto snapshot = admit_block_template(
        old.publication.template_id, old.publication.block_template_blob,
        old.publication.block_hashing_blob, old.publication.metadata);
    MP_CHECK(test, static_cast<bool>(snapshot));
    if (!snapshot) return;
    const auto budget = snapshot.snapshot->retained_bytes();
    std::unique_ptr<CandidateSink> sink;
    if (custom) {
        sink = std::make_unique<ExistingSink>(snapshot.snapshot);
    } else {
        auto mock = std::make_unique<MockCandidateSink>(4);
        CandidateRecord record;
        record.original_template = snapshot.snapshot;
        MP_CHECK(test, mock->admit(record).status ==
                           CandidateAdmissionStatus::admitted);
        sink = std::move(mock);
    }
    auto source = std::make_unique<MockTemplateSource>();
    MP_CHECK(test, source->publish(std::move(next.publication)));
    ServerConfig config;
    config.mock_mode = true;
    config.nonce_epoch = 0;
    config.nonce_first_sequence = 176515;
    config.max_aggregate_template_bytes = budget;
    config.log_level = LogLevel::info;
    bool finished = false;
    Server* server_pointer = nullptr;
    Server server(config, std::move(source), std::move(sink),
                  [&](LogLevel, std::string_view line) {
                      if (line.find("\"event\":\"template_rejected\"") !=
                              std::string_view::npos ||
                          line.find("\"event\":\"template_published\"") !=
                              std::string_view::npos) {
                          finished = true;
                          if (server_pointer) server_pointer->wake();
                      }
                  });
    server_pointer = &server;
    std::string error;
    MP_CHECK(test, server.start(error));
    if (!error.empty()) return;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    server.run([&] {
        return finished || std::chrono::steady_clock::now() >= deadline;
    });
    const auto metrics = server.metrics();
    MP_CHECK(test, finished);
    MP_EQ(test, metrics.template_publications, std::uint64_t{0});
    MP_EQ(test, metrics.template_memory_budget_rejections, std::uint64_t{1});
    MP_EQ(test, metrics.aggregate_template_bytes,
          static_cast<std::uint64_t>(budget));
    MP_EQ(test, metrics.unique_templates_accounted, std::uint64_t{1});
}

void check_shared_sink_and_internal_snapshot(mp_test::Runner& test,
                                             const std::string& txt,
                                             const std::string& block,
                                             bool custom) {
    auto loaded = load_fixture_template(txt, block, "shared-template");
    MP_CHECK(test, loaded.ok);
    if (!loaded.ok) return;
    const auto snapshot = admit_block_template(
        loaded.publication.template_id, loaded.publication.block_template_blob,
        loaded.publication.block_hashing_blob, loaded.publication.metadata);
    MP_CHECK(test, static_cast<bool>(snapshot));
    if (!snapshot) return;
    const auto budget = snapshot.snapshot->retained_bytes();
    std::unique_ptr<CandidateSink> sink;
    if (custom) {
        sink = std::make_unique<ExistingSink>(snapshot.snapshot);
    } else {
        auto mock = std::make_unique<MockCandidateSink>(4);
        CandidateRecord record;
        record.original_template = snapshot.snapshot;
        MP_CHECK(test, mock->admit(record).status ==
                           CandidateAdmissionStatus::admitted);
        sink = std::move(mock);
    }
    auto publication = loaded.publication;
    publication.admitted_snapshot = snapshot.snapshot;
    auto source = std::make_unique<MockTemplateSource>();
    MP_CHECK(test, source->publish(std::move(publication)));
    ServerConfig config;
    config.mock_mode = true;
    config.nonce_epoch = 0;
    config.nonce_first_sequence = 176515;
    config.max_aggregate_template_bytes = budget;
    config.log_level = LogLevel::info;
    bool finished = false;
    Server* server_pointer = nullptr;
    Server server(config, std::move(source), std::move(sink),
                  [&](LogLevel, std::string_view line) {
                      if (line.find("\"event\":\"template_rejected\"") !=
                              std::string_view::npos ||
                          line.find("\"event\":\"template_published\"") !=
                              std::string_view::npos) {
                          finished = true;
                          if (server_pointer) server_pointer->wake();
                      }
                  });
    server_pointer = &server;
    std::string error;
    MP_CHECK(test, server.start(error));
    if (!error.empty()) return;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    server.run([&] {
        return finished || std::chrono::steady_clock::now() >= deadline;
    });
    const auto metrics = server.metrics();
    MP_CHECK(test, finished);
    MP_EQ(test, metrics.template_publications, std::uint64_t{1});
    MP_EQ(test, metrics.template_memory_budget_rejections, std::uint64_t{0});
    MP_EQ(test, metrics.aggregate_template_bytes,
          static_cast<std::uint64_t>(budget));
    MP_EQ(test, metrics.unique_templates_accounted, std::uint64_t{1});
}

} // namespace

int main(int argc, char** argv) {
    mp_test::Runner test("mp-server-retained-sink-tests");
    if (argc != 3) {
        std::cerr << "expected fixture txt/block pair\n";
        return 2;
    }
    try {
        check_preexisting_sink(test, argv[1], argv[2], false);
        check_preexisting_sink(test, argv[1], argv[2], true);
        check_shared_sink_and_internal_snapshot(test, argv[1], argv[2], false);
        check_shared_sink_and_internal_snapshot(test, argv[1], argv[2], true);
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << error.what() << '\n';
        return 1;
    }
    return test.finish();
}
