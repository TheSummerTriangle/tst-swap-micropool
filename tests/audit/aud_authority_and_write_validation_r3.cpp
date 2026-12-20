// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Swap MicroPool contributors
//
// ADOPTED (MP-006-R3) port of the MP-006-AUDIT-001 regression
// aud_authority_and_write_validation.cpp (audit commit 57c1268; upstream
// SHA-256 in tests/audit/UPSTREAM-SHA256SUMS). The upstream file does not
// compile against R3: the public setters, public constructors and
// `validated` flags it uses no longer exist (AUD-P1-03a/b; proven by
// tests/check_negative_compile.py). The write-path half (AUD-P2-01) is
// ported here: deliberately invalid candidates are produced only through
// the instrumented test_support::CandidateForge seam (absent from the
// distribution build) with every byte-level binding recomputed, so only the
// cryptographic proof or the network-target relation is wrong.
//
// Required R3 behavior: the durable admission write path refuses each
// forged candidate BEFORE commit (rejected_invalid_candidate), the database
// stays recoverable, and the genuine control round-trips.
//
// AUD-P3-03 (adopted in-tree): the two relationally consistent but
// cryptographically incorrect mutations the audit applied on disk (flipped
// proof edge with every hash recomputed; template at network difficulty
// 2^128-1 with a consistent digest) are planted through the instrumented
// PersistenceProbe::skip_write_revalidation seam; recovery must refuse each
// one and must not commit a new nonce reservation.
// Exit 0 = no defect; 1 = defect reproduced; 2 = control failure.
#include "block_submission_test_support.hpp"

#include "tst/micropool/candidate_admission.hpp"
#include "tst/micropool/persistence.hpp"
#include "tst/micropool/recovery_data.hpp"
#include "tst/micropool/test_support.hpp"

#include "sqlite3.h"

#include <chrono>
#include <filesystem>
#include <iostream>
#include <memory>
#include <string>
#include <thread>

namespace fs = std::filesystem;
using namespace tst::micropool;
using namespace mp_block_test;

namespace {
int defects = 0;
int control_failures = 0;
int checks = 0;

void report(const char* id, bool reproduced, const std::string& detail) {
    ++checks;
    std::cout << (reproduced ? "REPRODUCED " : "not-reproduced ") << id << ": " << detail << "\n";
    if (reproduced) ++defects;
}
void control(const char* id, bool ok, const std::string& detail) {
    ++checks;
    std::cout << (ok ? "control-ok " : "CONTROL-FAILED ") << id << ": " << detail << "\n";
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

PersistenceWriteResult persist_admission(const std::string& path,
                                         const std::shared_ptr<const AdmittedCandidate>& candidate,
                                         bool plant_without_revalidation = false) {
    PersistenceWriteResult out;
    out.status = PersistenceWriteStatus::critical_failure;
    Persistence p(cfg(path));
    const auto init = p.initialize();
    if (init.status != RecoveryStatus::clean_start &&
        init.status != RecoveryStatus::recovered_from_crash) {
        out.error = "init failed: " + init.error;
        return out;
    }
    if (plant_without_revalidation) test_support::PersistenceProbe::skip_write_revalidation(p, true);
    bool done = false;
    PersistenceCommand cmd;
    cmd.type = PersistenceCommandType::admit_candidate;
    cmd.admitted_candidate = candidate;
    cmd.candidate_admission_sequence = candidate->admission_sequence();
    cmd.result_completion = [&](const PersistenceWriteResult& r) {
        out = r;
        done = true;
    };
    if (!p.submit_command(std::move(cmd))) {
        out.error = "submit refused";
        return out;
    }
    for (int i = 0; i < 1000 && !done; ++i) {
        p.poll_completions();
        if (!done) std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    p.shutdown();
    return out;
}

// Read-only probe of the committed nonce reservation (no Persistence open).
std::uint32_t durable_epoch(const std::string& path) {
    std::uint32_t epoch = 0;
    sqlite3* raw = nullptr;
    if (sqlite3_open_v2(path.c_str(), &raw, SQLITE_OPEN_READONLY, nullptr) == SQLITE_OK) {
        sqlite3_stmt* st = nullptr;
        if (sqlite3_prepare_v2(raw, "SELECT epoch FROM nonce_epoch WHERE key='current';", -1, &st,
                               nullptr) == SQLITE_OK &&
            sqlite3_step(st) == SQLITE_ROW)
            epoch = static_cast<std::uint32_t>(sqlite3_column_int64(st, 0));
        sqlite3_finalize(st);
    }
    sqlite3_close(raw);
    return epoch;
}

RecoveryResult reopen(const std::string& path) {
    Persistence p(cfg(path));
    auto r = p.initialize();
    p.shutdown();
    return r;
}
} // namespace

int main(int argc, char** argv) {
    if (argc < 3) {
        std::cerr << "usage: <fixture.txt> <fixture.block>\n";
        return 2;
    }
    const auto fixture = mp_server_test::load_fixture(argv[1], argv[2]);
    const std::string base =
        (fs::temp_directory_path() / ("mp006_r3_authority_" + std::to_string(mp_net::process_id()))).string();

    CandidateSetup setup(fixture);
    CandidateAdmissionGate gate(*setup.registry);
    const auto genuine =
        gate.admit(*setup.receipt, setup.built, setup.chain, 1000, 1, setup.expected_hash);
    control("genuine gate admission", genuine.ok && genuine.candidate != nullptr,
            genuine.ok ? "gate admitted historical fixture" : genuine.error);
    if (!genuine.ok) return 2;

    {
        const std::string path = base + "_genuine.db";
        remove_db(path);
        const auto w = persist_admission(path, genuine.candidate);
        const auto r = reopen(path);
        const RecoveryData rd = build_recovery_data(r);
        control("genuine candidate durable admission + validated reopen",
                w.status == PersistenceWriteStatus::committed &&
                    r.status == RecoveryStatus::recovered_from_crash && rd.ok() &&
                    rd.candidates().size() == 1,
                std::string("write=") + std::string(describe(w.status)) + " reopen=" + r.error);
        remove_db(path);
    }

    auto expect_refused = [&](const char* id, const test_support::CandidateForge::Mutation& m,
                              const char* what) {
        const auto forged = test_support::CandidateForge::forge(*genuine.candidate, m);
        std::string reval;
        const bool invalid = forged && !revalidate_admitted_candidate(*forged, reval);
        control((std::string(id) + " forged candidate is invalid").c_str(), invalid,
                "revalidate: " + reval);
        if (!forged) return;
        const std::string path = base + "_" + id + ".db";
        remove_db(path);
        const auto w = persist_admission(path, forged);
        const bool committed = w.status == PersistenceWriteStatus::committed;
        report(id, committed || w.status != PersistenceWriteStatus::rejected_invalid_candidate,
               std::string(what) + ": write status=" + std::string(describe(w.status)) + " " +
                   w.error);
        const auto r = reopen(path);
        const RecoveryData rd = build_recovery_data(r);
        report((std::string(id) + " database unrecoverable afterwards").c_str(),
               !(r.status == RecoveryStatus::recovered_from_crash && rd.ok() &&
                 rd.candidates().empty()),
               "reopen status=" + std::string(describe(r.status)) + " " + r.error);
        remove_db(path);
    };

    {
        test_support::CandidateForge::Mutation m;
        ProofEdges proof = genuine.candidate->proof();
        proof[0] ^= 1u; // in range, no longer a valid cycle
        m.proof = proof;
        m.recompute_bytes = true;
        expect_refused("AUD-P2-01a", m, "invalid cycle with recomputed hashes/serialization");
    }
    {
        test_support::CandidateForge::Mutation m;
        const auto huge = parse_uint128_decimal("340282366920938463463374607431768211455");
        m.rebind_network_difficulty = huge.value;
        expect_refused("AUD-P2-01c", m, "candidate below its (raised) network target");
    }
    {
        test_support::CandidateForge::Mutation m;
        Hash32 h = genuine.candidate->canonical_block_hash();
        h[0] ^= 0xff;
        m.canonical_block_hash = h;
        expect_refused("AUD-P2-01d", m, "canonical hash not bound to serialized block");
    }

    // AUD-P3-03: relationally consistent, cryptographically invalid rows
    // already on disk (planted through the instrumented-only bypass of the
    // write-path revalidation) must be refused by recovery validation, before
    // any new nonce reservation is committed.
    auto expect_recovery_refuses = [&](const char* id, const test_support::CandidateForge::Mutation& m,
                                       const char* what) {
        const auto forged = test_support::CandidateForge::forge(*genuine.candidate, m);
        control((std::string(id) + " forged candidate built").c_str(), forged != nullptr, what);
        if (!forged) return;
        const std::string path = base + "_" + id + ".db";
        remove_db(path);
        const auto w = persist_admission(path, forged, true);
        control((std::string(id) + " forged rows planted on disk").c_str(),
                w.status == PersistenceWriteStatus::committed,
                std::string("write status=") + std::string(describe(w.status)) + " " + w.error);
        const std::uint32_t epoch_before = durable_epoch(path);
        const auto r = reopen(path);
        const RecoveryData rd = build_recovery_data(r);
        const bool recovered = r.status == RecoveryStatus::recovered_from_crash && rd.ok();
        report((std::string(id) + " recovery accepted forged rows").c_str(), recovered,
               std::string(what) + ": reopen status=" + std::string(describe(r.status)) + " " +
                   r.error);
        const std::uint32_t epoch_after = durable_epoch(path);
        report((std::string(id) + " refused recovery committed a new reservation").c_str(),
               epoch_after != epoch_before,
               "epoch before=" + std::to_string(epoch_before) + " after=" + std::to_string(epoch_after));
        remove_db(path);
    };
    {
        test_support::CandidateForge::Mutation m;
        ProofEdges proof = genuine.candidate->proof();
        proof[0] ^= 1u;
        m.proof = proof;
        m.recompute_bytes = true;
        expect_recovery_refuses("AUD-P3-03-v1", m,
                                "flipped proof edge, block/hashing blob/hashes recomputed");
    }
    {
        test_support::CandidateForge::Mutation m;
        const auto huge = parse_uint128_decimal("340282366920938463463374607431768211455");
        m.rebind_network_difficulty = huge.value;
        expect_recovery_refuses("AUD-P3-03-v2", m,
                                "template re-admitted at network difficulty 2^128-1 (consistent digest)");
    }

    std::cout << "SUMMARY defects_reproduced=" << defects
              << " control_failures=" << control_failures << "\n";
    if (control_failures) return 2;
    if (defects) return 1;
    std::cout << "aud-authority-write-validation-r3: " << checks << " checks passed\n";
    return 0;
}
