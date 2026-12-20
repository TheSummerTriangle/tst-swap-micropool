// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Swap MicroPool contributors
#include "server_test_support.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

using namespace tst::micropool;
using namespace mp_server_test;
using Clock = std::chrono::steady_clock;

namespace {

std::uint64_t ns_between(Clock::time_point a, Clock::time_point b) {
    return static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(b - a).count());
}

struct Summary {
    std::size_t n = 0;
    std::uint64_t min = 0, p50 = 0, p95 = 0, p99 = 0, max = 0, mean = 0;
};

Summary summarize(std::vector<std::uint64_t> v) {
    Summary s;
    if (v.empty()) return s;
    std::sort(v.begin(), v.end());
    s.n = v.size();
    s.min = v.front();
    s.max = v.back();
    auto at = [&](double q) {
        return v[std::min(v.size() - 1,
                          static_cast<std::size_t>(q * (v.size() - 1) + 0.5))];
    };
    s.p50 = at(0.50);
    s.p95 = at(0.95);
    s.p99 = at(0.99);
    unsigned __int128 total = 0;
    for (auto x : v) total += x;
    s.mean = static_cast<std::uint64_t>(total / v.size());
    return s;
}

std::string json(const Summary& s) {
    std::ostringstream o;
    o << "{\"samples\":" << s.n << ",\"min_ns\":" << s.min
      << ",\"p50_ns\":" << s.p50 << ",\"p95_ns\":" << s.p95
      << ",\"p99_ns\":" << s.p99 << ",\"max_ns\":" << s.max
      << ",\"mean_ns\":" << s.mean << "}";
    return o.str();
}

} // namespace

int main(int argc, char** argv) {
    try {
        if (argc < 3) {
            std::cerr << "usage: mp007b-p2c-micro <fixture.txt> <fixture.block>\n";
            return 2;
        }
        const FixtureData fixture = load_fixture(argv[1], argv[2]);
        auto publication = fixture_publication(fixture, "micro-0");
        auto admitted = admit_block_template(publication.template_id,
                                             publication.block_template_blob,
                                             publication.block_hashing_blob,
                                             publication.metadata);
        if (!admitted) throw std::runtime_error("fixture admission failed");
        const auto base_snapshot = admitted.snapshot;

        constexpr int kSessions = 32;
        constexpr int kPublications = 200;
        JobRegistryConfig config;
        config.max_sessions = 64;
        Nonce8Allocator allocator(0, 176515);
        JobRegistry registry(allocator, config);
        std::vector<SessionId> sessions;
        for (int i = 0; i < kSessions; ++i) {
            auto opened = registry.open_session("w" + std::to_string(i) + ".1");
            if (opened.status != SessionOpenStatus::opened)
                throw std::runtime_error("session open failed");
            sessions.push_back(opened.session);
        }

        std::vector<std::uint64_t> construction, encoding_shared, encoding_fallback;
        for (int p = 1; p <= kPublications; ++p) {
            TemplateSnapshot::Spec spec;
            spec.template_id = "micro-" + std::to_string(p);
            spec.height = base_snapshot->height();
            spec.previous_hash = base_snapshot->previous_hash();
            spec.network_difficulty = base_snapshot->network_difficulty();
            spec.pre_pow_prefix = base_snapshot->pre_pow_prefix();
            spec.full_template = *base_snapshot->full_template();
            const auto snapshot = TemplateSnapshot::freeze(spec);
            for (int i = 0; i < kSessions; ++i) {
                IssueJobRequest request;
                request.session = sessions[static_cast<std::size_t>(i)];
                request.template_ref = snapshot;
                request.share_difficulty = UInt128::from_u64(1);
                request.issued_unix_ms = static_cast<std::uint64_t>(1000 + p);
                const auto a = Clock::now();
                const auto old_job = registry.active_job(request.session);
                (void)old_job;
                auto issued = registry.issue(request);
                const auto b = Clock::now();
                if (issued.status != IssueStatus::issued || !issued.job)
                    throw std::runtime_error("job issue failed");
                construction.push_back(ns_between(a, b));
                const auto c = Clock::now();
                const auto shared_line =
                    encode_job_response(WireId{false, "Stratum"}, *issued.job);
                const auto d = Clock::now();
                encoding_shared.push_back(ns_between(c, d));
                Job fallback_job = *issued.job;
                fallback_job.template_ref.reset();
                const auto e = Clock::now();
                const auto fallback_line =
                    encode_job_response(WireId{false, "Stratum"}, fallback_job);
                const auto f = Clock::now();
                encoding_fallback.push_back(ns_between(e, f));
                if (shared_line != fallback_line)
                    throw std::runtime_error("shared encoding mismatch");
            }
        }
        const auto construction_summary = summarize(construction);
        const auto shared_summary = summarize(encoding_shared);
        const auto fallback_summary = summarize(encoding_fallback);
        std::cout << "{\"measurement_type\":\"mp007b_p2c_micro\""
                  << ",\"scope\":\"CPU-only in-process JobRegistry::issue + "
                     "encode_job_response, fixture 16276122; paired source benchmark\""
                  << ",\"sessions\":" << kSessions
                  << ",\"publications\":" << kPublications
                  << ",\"prefix_bytes\":" << base_snapshot->pre_pow_prefix().size()
                  << ",\"pre_pow_bytes\":" << fixture.hashing_blob.size()
                  << ",\"per_session_job_construction\":"
                  << json(construction_summary)
                  << ",\"json_encoding_job_template_ref\":"
                  << json(shared_summary)
                  << ",\"json_encoding_no_template_ref\":"
                  << json(fallback_summary) << "}\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "micro failure: " << error.what() << '\n';
        return 1;
    }
}
