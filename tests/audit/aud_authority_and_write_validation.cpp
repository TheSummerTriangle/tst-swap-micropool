// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Swap MicroPool contributors
//
// MP-006-AUDIT-001 audit-only regression (not part of the qualified build).
//
// AUD-P1-03  AdmittedCandidate (MP-005 opaque admission authority) is publicly
//            default-constructible and mutable in R2; RecoveryData /
//            RecoveredCandidate carry a public `validated` flag. A forged
//            RecoveryData is accepted by restore_from_recovery.
// AUD-P2-01  The durable admission write path (cmd_admit_candidate) does not
//            verify proof/hash/serialization; a relationally consistent but
//            cryptographically invalid candidate commits successfully and the
//            database then fails closed on every subsequent start.
// Positive   R2-B recovery validation rejects both relationally consistent
//            mutations (invalid cycle with recomputed hashes; raised network
//            target with recomputed template digest).
//
// Build (out of tree, against the R2 tested-source library):
//   g++ -std=c++20 -I<src>/include -I<src>/tests -I<src>/third_party/sqlite -I<src>/third_party/yyjson -I<src>/third_party/blake2
//       aud_authority_and_write_validation.cpp -L<build> -ltst_micropool
//       -ltst_micropool_yyjson -ltst_micropool_blake2 -ltst_micropool_sqlite -lpthread
// Run: ./a.out <fixture.txt> <fixture.block>
// Exit 0 = no defect reproduced; 1 = at least one defect reproduced;
// 2 = control failure.

#include "block_submission_test_support.hpp"
#include "net_support.hpp"

#include "tst/micropool/candidate_admission.hpp"
#include "tst/micropool/persistence.hpp"
#include "tst/micropool/recovery_data.hpp"

#include <chrono>
#include <filesystem>
#include <iostream>
#include <memory>
#include <string>
#include <thread>
#include <type_traits>

namespace fs = std::filesystem;
using namespace tst::micropool;
using namespace mp_block_test;

namespace {

int defects = 0;
int control_failures = 0;

void report(const char* id, bool reproduced, const std::string& detail) {
    std::cout << (reproduced ? "REPRODUCED " : "not-reproduced ") << id << ": "
              << detail << "\n";
    if (reproduced) ++defects;
}

void control(const char* id, bool ok, const std::string& detail) {
    std::cout << (ok ? "control-ok " : "CONTROL-FAILED ") << id << ": " << detail
              << "\n";
    if (!ok) ++control_failures;
}

void remove_db(const std::string& path) {
    std::error_code ec;
    fs::remove(path, ec);
    fs::remove(path + "-wal", ec);
    fs::remove(path + "-shm", ec);
}

PersistenceConfig cfg(const std::string& path) {
    PersistenceConfig c;
    c.database_path = path;
    c.integrity_check_on_open = true;
    return c;
}

// Durably admit through the real worker and wait for the completion.
bool persist_admission(const std::string& path,
                       const std::shared_ptr<const AdmittedCandidate>& candidate,
                       std::string& error) {
    Persistence p(cfg(path));
    const auto init = p.initialize();
    if (init.status != RecoveryStatus::clean_start &&
        init.status != RecoveryStatus::recovered_from_crash) {
        error = "init failed: " + init.error;
        return false;
    }
    bool done = false;
    bool ok = false;
    PersistenceCommand cmd;
    cmd.type = PersistenceCommandType::admit_candidate;
    cmd.admitted_candidate = candidate;
    cmd.completion = [&](bool success, std::string err) {
        done = true;
        ok = success;
        error = std::move(err);
    };
    if (!p.submit_command(std::move(cmd))) {
        error = "submit rejected";
        return false;
    }
    for (int i = 0; i < 500 && !done; ++i) {
        p.poll_completions();
        if (!done) std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    p.shutdown();
    return done && ok;
}

RecoveryResult reopen(const std::string& path) {
    Persistence p(cfg(path));
    auto r = p.initialize();
    p.shutdown();
    return r;
}

// Copy every field of a genuine admitted candidate into a publicly
// constructed instance (only possible because R2 made the type mutable).
std::shared_ptr<AdmittedCandidate> clone_via_public_setters(const AdmittedCandidate& g) {
    auto c = std::make_shared<AdmittedCandidate>();
    c->set_admission_sequence(g.admission_sequence());
    c->set_block_hash(g.canonical_block_hash());
    c->set_pow_hash(g.pow_hash());
    c->set_cycle_digest(g.cycle_digest());
    c->set_height(g.height());
    c->set_previous_hash(g.previous_hash());
    c->set_template_id(g.template_id());
    c->set_template_content_digest(g.template_content_digest());
    c->set_nonce8(g.nonce8());
    c->set_search_nonce(g.search_nonce());
    c->set_proof(g.proof());
    c->set_share_difficulty(g.share_difficulty());
    c->set_network_difficulty(g.network_difficulty());
    c->set_pre_pow(g.pre_pow());
    c->set_serialized_block(g.serialized_block());
    c->set_hashing_blob(g.hashing_blob());
    c->set_miner_tx_unlock_time(g.miner_tx_unlock_time());
    c->set_session(g.session());
    c->set_job_generation(g.job_generation());
    c->set_wire_id(g.wire_id());
    c->set_original_template(g.original_template());
    c->set_admission_parent_class(g.admission_parent_class());
    c->set_authority_generation(g.authority_generation());
    c->set_daemon_generation(g.daemon_generation());
    c->set_admitted_ms(g.admitted_ms());
    return c;
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 3) {
        std::cerr << "usage: <fixture.txt> <fixture.block>\n";
        return 2;
    }
    const auto fixture = mp_server_test::load_fixture(argv[1], argv[2]);
    const std::string base = (fs::temp_directory_path() /
                              ("mp006_audit_authority_" + std::to_string(mp_net::process_id()))).string();

    // ---------------- AUD-P1-03 (type-level authority) ----------------
    report("AUD-P1-03a AdmittedCandidate publicly default-constructible",
           std::is_default_constructible_v<AdmittedCandidate>,
           "std::is_default_constructible_v<AdmittedCandidate> == " +
               std::string(std::is_default_constructible_v<AdmittedCandidate> ? "true" : "false") +
               " (MP-005 baseline: private, friend CandidateAdmissionGate only)");

    CandidateSetup setup(fixture);
    CandidateAdmissionGate gate(*setup.registry);
    const auto genuine = gate.admit(*setup.receipt, setup.built, setup.chain, 1000, 1,
                                    setup.expected_hash);
    control("genuine gate admission", genuine.ok && genuine.candidate != nullptr,
            genuine.ok ? "gate admitted historical fixture" : genuine.error);
    if (!genuine.ok) return 2;

    {
        BlockLifecycleLimits limits;
        BlockSubmissionController controller(*setup.registry, limits, false, {}, {});
        RecoveryData forged;
        forged.status = RecoveryStatus::recovered_from_crash;
        forged.validated = true;  // public flag: no validation was performed
        RecoveredCandidate rc{};
        rc.admission_sequence = 4242;
        rc.canonical_block_hash.fill(0xAA);
        rc.serialized_block = Bytes{0xde, 0xad, 0xbe, 0xef};
        rc.template_id = "forged-without-validation";
        rc.height = 1;
        rc.lifecycle_state = BlockState::accepted;
        rc.validated = true;  // public flag
        forged.candidates.push_back(std::move(rc));
        controller.restore_from_recovery(forged, 1000);
        bool present = false;
        for (const auto& s : controller.snapshots())
            if (s.admission_sequence == 4242 && s.state == BlockState::accepted)
                present = true;
        report("AUD-P1-03b forged RecoveryData accepted by restore_from_recovery",
               present && !controller.persistence_failed(),
               std::string("forged candidate 4242 restored as accepted=") +
                   (present ? "yes" : "no") + ", persistence_failed=" +
                   (controller.persistence_failed() ? "true" : "false"));
    }

    // ---------------- Control: genuine candidate round trip ----------------
    {
        const std::string path = base + "_genuine.db";
        remove_db(path);
        std::string err;
        const bool ok = persist_admission(path, genuine.candidate, err);
        const auto r = reopen(path);
        control("genuine candidate durable admission + validated reopen",
                ok && r.status == RecoveryStatus::recovered_from_crash &&
                    r.recovered_candidates.size() == 1,
                "commit=" + std::string(ok ? "ok" : err) + " reopen_status=" +
                    std::to_string(static_cast<int>(r.status)) + " " + r.error);
        remove_db(path);
    }

    const ParsedBlockTemplate* parsed = genuine.candidate->original_template()->full_template();

    // ---------------- AUD-P2-01 variant 1: invalid cycle, consistent hashes -------
    {
        auto forged = clone_via_public_setters(*genuine.candidate);
        ProofEdges proof = forged->proof();
        proof[0] ^= 1u;  // still in range; no longer a valid 42->32 cycle
        const auto rebuilt = build_block_candidate(*parsed, forged->nonce8(),
                                                   forged->search_nonce(), proof,
                                                   forged->pre_pow());
        control("variant1 reconstruction", static_cast<bool>(rebuilt), "build_block_candidate");
        forged->set_proof(proof);
        forged->set_serialized_block(rebuilt.value.serialized_block);
        forged->set_hashing_blob(rebuilt.value.hashing_blob);
        forged->set_block_hash(rebuilt.value.block_hash);
        forged->set_pow_hash(rebuilt.value.pow_hash);
        forged->set_cycle_digest(rebuilt.value.cycle_digest);
        std::string reval;
        const bool reval_ok = revalidate_admitted_candidate(*forged, reval);
        control("variant1 is cryptographically invalid", !reval_ok, "revalidate: " + reval);

        const std::string path = base + "_invalid_cycle.db";
        remove_db(path);
        std::string err;
        const bool committed = persist_admission(path, forged, err);
        const auto r = reopen(path);
        report("AUD-P2-01a durable admission commits cryptographically invalid candidate",
               committed, committed ? "cmd_admit_candidate COMMIT succeeded" : "rejected: " + err);
        const bool rejected = r.status == RecoveryStatus::database_corrupt;
        std::cout << (rejected ? "positive " : "NEGATIVE ")
                  << "R2-B recovery rejects invalid-cycle candidate: status="
                  << static_cast<int>(r.status) << " error=" << r.error << "\n";
        if (!rejected) ++defects;
        report("AUD-P2-01b single unverified admission makes database unrecoverable",
               committed && rejected,
               "every subsequent start returns database_corrupt");
        remove_db(path);
    }

    // ---------------- variant 2: raised network target, consistent digest ------
    {
        TemplatePublication pub = fixture_publication(fixture, "audit-raised-target");
        TemplateMetadata md = pub.metadata;
        const auto huge = parse_uint128_decimal("340282366920938463463374607431768211455");
        md.network_difficulty = huge.value;
        const auto admitted_t = admit_block_template(pub.template_id, pub.block_template_blob,
                                                     pub.block_hashing_blob, md);
        control("variant2 raised-target template admitted", static_cast<bool>(admitted_t),
                admitted_t ? "ok" : std::string(describe(admitted_t.error)));
        if (admitted_t) {
            auto forged = clone_via_public_setters(*genuine.candidate);
            forged->set_original_template(admitted_t.snapshot);
            forged->set_template_id(admitted_t.snapshot->template_id());
            forged->set_template_content_digest(admitted_t.snapshot->content_digest());
            forged->set_network_difficulty(md.network_difficulty);
            const std::string path = base + "_raised_target.db";
            remove_db(path);
            std::string err;
            const bool committed = persist_admission(path, forged, err);
            const auto r = reopen(path);
            report("AUD-P2-01c durable admission commits candidate below its network target",
                   committed, committed ? "COMMIT succeeded" : "rejected: " + err);
            const bool rejected = r.status == RecoveryStatus::database_corrupt;
            std::cout << (rejected ? "positive " : "NEGATIVE ")
                      << "R2-B recovery rejects raised-target candidate: status="
                      << static_cast<int>(r.status) << " error=" << r.error << "\n";
            if (!rejected) ++defects;
            remove_db(path);
        }
    }

    std::cout << "SUMMARY defects_reproduced=" << defects
              << " control_failures=" << control_failures << "\n";
    if (control_failures) return 2;
    return defects ? 1 : 0;
}
