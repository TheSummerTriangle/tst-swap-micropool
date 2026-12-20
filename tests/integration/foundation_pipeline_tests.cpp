// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Swap MicroPool contributors
#include "tst/micropool/framing.hpp"
#include "tst/micropool/jobs.hpp"
#include "tst/micropool/protocol.hpp"
#include "test_support.hpp"

#include <fstream>
#include <memory>
#include <string>
#include <variant>
#include <vector>

using namespace tst::micropool;

int main(int argc, char** argv) {
    mp_test::Runner test("mp-foundation-pipeline-tests");
    MP_CHECK(test, argc > 1);
    if (argc <= 1) return test.finish();

    std::ifstream input(argv[1]);
    MP_CHECK(test, input.good());
    std::vector<std::string> lines;
    std::string line;
    while (std::getline(input, line)) lines.push_back(line);
    MP_EQ(test, lines.size(), 6u);
    if (lines.size() != 6) return test.finish();

    FrameDecoder inbound;
    std::vector<std::string> frames;
    const std::string& login_line = lines[0];
    for (const char c : login_line) MP_CHECK(test, inbound.feed(std::string_view(&c, 1), frames));
    MP_CHECK(test, inbound.feed("\n", frames));
    MP_EQ(test, frames.size(), 1u);
    MP_CHECK(test, inbound.finish() == EofStatus::clean);
    const auto login_result = parse_request(frames[0]);
    const auto* login_request = std::get_if<WireRequest>(&login_result);
    MP_CHECK(test, login_request != nullptr);
    if (login_request == nullptr) return test.finish();
    MP_CHECK(test, login_request->method == Method::login);
    const auto& login = std::get<LoginParams>(login_request->params);
    MP_EQ_STRING(test, login.login, "tst-wire-fixture");
    MP_EQ_STRING(test, format_uint128_decimal(login.difficulty), "1");

    const auto job_result = parse_request(lines[2]);
    const auto* job_request = std::get_if<WireRequest>(&job_result);
    MP_CHECK(test, job_request != nullptr);
    if (job_request == nullptr) return test.finish();
    MP_CHECK(test, job_request->method == Method::getjobtemplate);

    const std::string& job_line = lines[3];
    const std::string marker = "\"pre_pow\":\"";
    const auto marker_pos = job_line.find(marker);
    MP_CHECK(test, marker_pos != std::string::npos);
    if (marker_pos == std::string::npos) return test.finish();
    const auto hex_start = marker_pos + marker.size();
    const auto hex_end = job_line.find('"', hex_start);
    MP_CHECK(test, hex_end != std::string::npos);
    const auto fixture_pre_pow =
        decode_hex(job_line.substr(hex_start, hex_end - hex_start), max_pre_pow_bytes);
    MP_CHECK(test, fixture_pre_pow.has_value());
    if (!fixture_pre_pow) return test.finish();
    MP_EQ(test, fixture_pre_pow->size(), 83u);
    MP_CHECK(test, fixture_pre_pow->size() > nonce8_bytes);

    Nonce8Allocator allocator(0x1234, 1);
    JobRegistryConfig config;
    config.max_history = 8;
    config.max_replay_entries_per_job = 4;
    JobRegistry registry(allocator, config);
    const auto opened = registry.open_session(login.login);
    MP_CHECK(test, opened.status == SessionOpenStatus::opened);

    TemplateSnapshot::Spec spec;
    spec.template_id = "captured-micropool-template";
    spec.height = 16276148;
    spec.previous_hash.fill(0x5a);
    spec.network_difficulty = UInt128::from_u64(2);
    spec.pre_pow_prefix.assign(
        fixture_pre_pow->begin(),
        fixture_pre_pow->end() - static_cast<std::ptrdiff_t>(nonce8_bytes));
    const auto snapshot = TemplateSnapshot::freeze(std::move(spec));
    const auto issued = registry.issue(
        IssueJobRequest{opened.session, snapshot, login.difficulty, 1000});
    MP_CHECK(test, issued.status == IssueStatus::issued);
    MP_CHECK(test, issued.job != nullptr);
    if (!issued.job) return test.finish();
    MP_EQ(test, issued.job->pre_pow.size(), 83u);
    MP_CHECK(test, issued.job->nonce8 == ((static_cast<std::uint64_t>(0x1234) << 32) | 1ULL));
    MP_CHECK(test, issued.job->wire_id == (WireId{false, "1"}));
    for (std::size_t i = 0; i < snapshot->pre_pow_prefix().size(); ++i)
        MP_EQ(test, issued.job->pre_pow[i], snapshot->pre_pow_prefix()[i]);
    const auto nonce_bytes = encode_nonce8_le(issued.job->nonce8);
    for (std::size_t i = 0; i < nonce_bytes.size(); ++i)
        MP_EQ(test, issued.job->pre_pow[snapshot->pre_pow_prefix().size() + i], nonce_bytes[i]);

    const auto encoded_job = encode_job_response(job_request->id, *issued.job);
    FrameDecoder outbound;
    std::vector<std::string> out_frames;
    MP_CHECK(test, outbound.feed(encoded_job, out_frames));
    MP_EQ(test, out_frames.size(), 1u);
    const auto reparsed = parse_request(out_frames[0]);
    const auto* job_notice = std::get_if<WireRequest>(&reparsed);
    MP_CHECK(test, job_notice != nullptr);
    if (job_notice) {
        MP_CHECK(test, job_notice->method == Method::getjobtemplate);
        MP_CHECK(test, job_notice->id == job_request->id);
    }
    MP_CHECK(test, encoded_job.find("\"pre_pow\":\"" + encode_hex(issued.job->pre_pow) + "\"") !=
                         std::string::npos);
    MP_CHECK(test, encoded_job.find("\"job_id\":\"1\"") != std::string::npos);

    const auto submit_result = parse_request(lines[4]);
    const auto* submit_request = std::get_if<WireRequest>(&submit_result);
    MP_CHECK(test, submit_request != nullptr);
    if (submit_request == nullptr) return test.finish();
    const auto& submit = std::get<SubmitParams>(submit_request->params);
    MP_EQ(test, submit.height, 16276148u);
    MP_CHECK(test, submit.job_id == (WireId{false, "1199556709"}));
    MP_EQ(test, submit.nonce, 4294967295u);
    MP_EQ(test, submit.proof[0], 0u);

    SubmissionRequest resolution_request;
    resolution_request.session = opened.session;
    resolution_request.wire_id = submit.job_id;
    resolution_request.height = submit.height;
    resolution_request.nonce = submit.nonce;
    resolution_request.proof = submit.proof;
    const auto wrong_job = registry.begin_submission(resolution_request);
    MP_CHECK(test, wrong_job.disposition == SubmissionDisposition::unknown_job);
    MP_CHECK(test, wrong_job.job == nullptr);

    resolution_request.wire_id = WireId{true, issued.job->wire_id.text};
    const auto wrong_type = registry.begin_submission(resolution_request);
    MP_CHECK(test, wrong_type.disposition == SubmissionDisposition::job_id_mismatch);

    resolution_request.wire_id = issued.job->wire_id;
    const auto reserved = registry.begin_submission(resolution_request);
    MP_CHECK(test, reserved.disposition == SubmissionDisposition::reserved);
    MP_CHECK(test, reserved.job == issued.job);
    MP_CHECK(test, registry.settle_submission(opened.session, issued.generation,
                                              resolution_request,
                                              SubmissionVerdict::rejected) ==
                         SettleStatus::recorded);

    const auto accepted = encode_submit_response(submit_request->id, SubmitOutcome::accepted);
    MP_CHECK(test, accepted.find("\"result\":\"ok\"") != std::string::npos);
    const auto rejected =
        encode_submit_response(submit_request->id, SubmitOutcome::rejected, -32502, "wrong hash");
    MP_EQ_STRING(test, rejected, lines[5] + "\n");

    const auto stale = encode_submit_response(submit_request->id, SubmitOutcome::stale);
    MP_CHECK(test, stale.find("\"result\":\"stale\"") != std::string::npos);

    return test.finish();
}
