// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Swap MicroPool contributors
//
// MP-006-AUDIT-003 — independent adversarial regressions for the R4/R4.1/R4.2
// persistence closure (source 89c2a2f). Author: claude/micropool-audit-003.
// Adopted from PR #15 at 0404cae for R4.3; stronger refusal and rollback assertions.
//
// Every probe runs against the real persistence worker (instrumented build,
// MP_TEST_HOOKS) with the three retained genuine fixtures
// (16276122/3/4), in an isolated temporary directory on local SSD. Direct
// SQLite access is used only on a closed database, to construct legacy
// schemas and to tamper with rows the way a rollback, clone or hostile
// operator could.
//
// Each check is classified:
//   REQUIRED  — a closure property the R4.x receipts claim; failure = defect.
//   EXPECTED  — a property the audit brief asks for (defence in depth);
//               failure = finding.
//   OBSERVE   — recorded behaviour, no verdict by itself.
// Exit code: number of REQUIRED + EXPECTED failures (0 = all hold).
//
// The Store/Genuine/command helpers are adapted from
// tests/unit/mp006_r3_bounds_tests.cpp at 89c2a2f (same project, GPL-3.0+).
#include "block_submission_test_support.hpp"

#include "tst/micropool/block_submission.hpp"
#include "tst/micropool/candidate_admission.hpp"
#include "tst/micropool/persistence.hpp"
#include "tst/micropool/recovery_data.hpp"
#include "tst/micropool/test_support.hpp"

#include "sqlite3.h"

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

namespace fs = std::filesystem;
using namespace tst::micropool;
using namespace mp_block_test;
using WS = PersistenceWriteStatus;

namespace {

int failures = 0;
int passes = 0;
void record(const char* cls, bool ok, const std::string& id, const std::string& detail) {
    const bool counts = std::string(cls) != "OBSERVE";
    std::cout << (ok ? "PASS " : (counts ? "FAIL " : "NOTE ")) << cls << " " << id << " — "
              << detail << "\n";
    if (ok) ++passes;
    else if (counts) ++failures;
}
#define REQUIRED(id, cond, detail) record("REQUIRED", (cond), id, detail)
#define EXPECTED(id, cond, detail) record("EXPECTED", (cond), id, detail)
#define OBSERVE(id, cond, detail) record("OBSERVE", (cond), id, detail)

std::string g_fixture_dir;
std::string g_base;

void remove_db(const std::string& path) {
    std::error_code ec;
    fs::remove(path, ec);
    fs::remove(path + "-wal", ec);
    fs::remove(path + "-shm", ec);
}

std::string fresh(const std::string& name) {
    const std::string path = g_base + "_" + name + ".db";
    remove_db(path);
    return path;
}

struct Genuine {
    std::unique_ptr<CandidateSetup> setup;
    std::shared_ptr<const AdmittedCandidate> candidate;
};

Genuine make_genuine(std::uint64_t height, std::uint32_t sequence, std::uint64_t admission_seq) {
    const std::string stem = g_fixture_dir + "/swap-mainnet-" + std::to_string(height);
    const auto fixture = mp_server_test::load_fixture(stem + ".txt", stem + ".block");
    Genuine g;
    g.setup = std::make_unique<CandidateSetup>(fixture, sequence, "aud3-" + std::to_string(height) +
                                                                      "-" + std::to_string(admission_seq));
    CandidateAdmissionGate gate(*g.setup->registry);
    const auto out = gate.admit(*g.setup->receipt, g.setup->built, g.setup->chain, 1000,
                                admission_seq, g.setup->expected_hash);
    if (!out.ok || !out.candidate)
        throw std::runtime_error("genuine admission failed for " + std::to_string(height) + ": " +
                                 out.error);
    g.candidate = out.candidate;
    return g;
}

PersistenceConfig base_config(const std::string& path) {
    PersistenceConfig c;
    c.database_path = path;
    c.integrity_check_on_open = true;
    c.admission_reserve = 1;
    c.max_chain_evidence_per_candidate = MIN_CHAIN_EVIDENCE_PER_CANDIDATE;
    c.max_candidates = 4;
    c.max_archived_candidates = 8;
    c.max_candidate_tombstones = 16;
    return c;
}

class Store {
public:
    explicit Store(PersistenceConfig cfg) : p_(std::move(cfg)) {
        init_ = p_.initialize();
        ok_ = init_.status == RecoveryStatus::clean_start ||
              init_.status == RecoveryStatus::recovered_from_crash;
    }
    ~Store() { p_.shutdown(); }
    bool ok() const { return ok_; }
    Persistence& p() { return p_; }
    const RecoveryResult& init() const { return init_; }

    PersistenceWriteResult write(PersistenceCommand cmd) {
        PersistenceWriteResult out;
        out.status = WS::critical_failure;
        bool done = false;
        cmd.result_completion = [&](const PersistenceWriteResult& r) {
            out = r;
            done = true;
        };
        if (!p_.submit_command(std::move(cmd))) {
            out.status = WS::not_enqueued_backpressure;
            return out;
        }
        for (int i = 0; i < 4000 && !done; ++i) {
            p_.poll_completions();
            if (!done) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        if (!done) throw std::runtime_error("write completion timeout");
        return out;
    }

private:
    Persistence p_;
    RecoveryResult init_;
    bool ok_ = false;
};

RecoveryResult open_once(const PersistenceConfig& cfg) {
    Persistence p(cfg);
    RecoveryResult r = p.initialize();
    p.shutdown();
    return r;
}

// R4 (185b8a6) predates PersistenceWriteResult::pruned_archived_sequences;
// build the negative control with -DAUD3_NO_PRUNED_LIST.
bool pruned_is(const PersistenceWriteResult& r, std::vector<std::uint64_t> want) {
#if defined(AUD3_NO_PRUNED_LIST)
    (void)r; (void)want;
    return true;
#else
    return r.pruned_archived_sequences == want;
#endif
}

std::string st(RecoveryStatus s) { return std::string(describe(s)); }
std::string st(WS s) { return std::string(describe(s)); }

constexpr std::uint64_t kControllerLifetime = 77;
constexpr std::uint64_t kTransportLifetime = 88;

PersistenceCommand admit_cmd(const Genuine& g) {
    PersistenceCommand c;
    c.type = PersistenceCommandType::admit_candidate;
    c.admitted_candidate = g.candidate;
    c.candidate_admission_sequence = g.candidate->admission_sequence();
    return c;
}

PersistenceCommand intention_cmd(const Genuine& g) {
    const auto& c = *g.candidate;
    PersistenceCommand cmd;
    cmd.type = PersistenceCommandType::record_submission_intention;
    cmd.candidate_admission_sequence = c.admission_sequence();
    cmd.attempt_generation = 1;
    cmd.controller_lifetime = kControllerLifetime;
    cmd.transport_lifetime = kTransportLifetime;
    cmd.height = c.height();
    cmd.parent_hash = c.previous_hash();
    cmd.network_difficulty = c.network_difficulty();
    cmd.authority_generation = c.authority_generation();
    cmd.deadline_ms = 5000;
    cmd.gate_epoch = 1;
    return cmd;
}

PersistenceCommand accepted_outcome_cmd(const Genuine& g) {
    PersistenceCommand cmd;
    cmd.type = PersistenceCommandType::record_submission_outcome;
    cmd.candidate_admission_sequence = g.candidate->admission_sequence();
    cmd.attempt_generation = 1;
    PersistedSubmissionAttempt a;
    a.candidate_admission_sequence = g.candidate->admission_sequence();
    a.attempt_generation = 1;
    a.started_ms = 100;
    a.finished_ms = 110;
    a.outcome = SubmissionTransportOutcome::accepted;
    a.request_fully_sent = true;
    a.response_received = true;
    a.transmission_started = true;
    a.request_bytes_sent = 700;
    a.response_bytes = 40;
    a.status = "OK";
    a.controller_lifetime = kControllerLifetime;
    a.transport_lifetime = kTransportLifetime;
    cmd.attempt_evidence = a;
    cmd.new_state = BlockState::accepted;
    return cmd;
}

PersistenceCommand evidence_cmd(const Genuine& g, BlockState before, BlockState after) {
    const auto& c = *g.candidate;
    PersistenceCommand cmd;
    cmd.type = PersistenceCommandType::record_chain_evidence;
    cmd.candidate_admission_sequence = c.admission_sequence();
    PersistedChainEvidence e;
    e.candidate_admission_sequence = c.admission_sequence();
    e.observed_ms = 1000;
    e.candidate_hash = c.canonical_block_hash();
    e.candidate_height = c.height();
    e.unlock_time = c.miner_tx_unlock_time();
    e.state_before = before;
    e.state_after = after;
    if (after == BlockState::confirmed) {
        e.event = before == BlockState::orphaned ? "block_canonical_restored" : "block_confirmed";
        e.canonical = true;
        e.chain_height = c.height() + 2;
        e.confirmations = 2;
        e.depth = 1;
    } else {
        e.event = "block_reorganized_out";
        e.orphan_status = true;
        e.chain_height = c.height() + 2;
    }
    cmd.chain_evidence = e;
    cmd.new_state = after;
    cmd.canonical = e.canonical;
    cmd.confirmations = e.confirmations;
    cmd.chain_height = e.chain_height;
    return cmd;
}

PersistenceCommand archive_cmd(const Genuine& g, BlockState expected, const char* reason) {
    PersistenceCommand cmd;
    cmd.type = PersistenceCommandType::archive_candidate;
    cmd.candidate_admission_sequence = g.candidate->admission_sequence();
    cmd.expected_state = expected;
    cmd.archive_reason = reason;
    return cmd;
}

bool to_accepted(Store& s, const Genuine& g) {
    return s.write(admit_cmd(g)).status == WS::committed &&
           s.write(intention_cmd(g)).status == WS::committed &&
           s.write(accepted_outcome_cmd(g)).status == WS::committed;
}

// accepted -> confirmed -> orphaned (two evidence rows), then archive.
PersistenceWriteResult retire(Store& s, const Genuine& g) {
    PersistenceWriteResult bad;
    bad.status = WS::critical_failure;
    if (!to_accepted(s, g)) {
        bad.error = "to_accepted failed";
        return bad;
    }
    if (s.write(evidence_cmd(g, BlockState::accepted, BlockState::confirmed)).status != WS::committed ||
        s.write(evidence_cmd(g, BlockState::confirmed, BlockState::orphaned)).status != WS::committed) {
        bad.error = "evidence failed";
        return bad;
    }
    return s.write(archive_cmd(g, BlockState::orphaned, "matured"));
}

// ---- raw SQLite helpers (database closed by the store first) --------------
struct Raw {
    sqlite3* db = nullptr;
    explicit Raw(const std::string& path) {
        if (sqlite3_open_v2(path.c_str(), &db, SQLITE_OPEN_READWRITE, nullptr) != SQLITE_OK)
            throw std::runtime_error("raw open failed");
    }
    ~Raw() {
        sqlite3_exec(db, "PRAGMA wal_checkpoint(TRUNCATE);", nullptr, nullptr, nullptr);
        sqlite3_close(db);
    }
    void exec(const std::string& sql) {
        char* err = nullptr;
        if (sqlite3_exec(db, sql.c_str(), nullptr, nullptr, &err) != SQLITE_OK) {
            std::string e = err ? err : "?";
            sqlite3_free(err);
            throw std::runtime_error("raw exec failed: " + e + " :: " + sql);
        }
    }
    std::string scalar(const std::string& sql) {
        sqlite3_stmt* s = nullptr;
        if (sqlite3_prepare_v2(db, sql.c_str(), -1, &s, nullptr) != SQLITE_OK)
            throw std::runtime_error("raw prepare failed: " + sql);
        std::string out = "<none>";
        if (sqlite3_step(s) == SQLITE_ROW) {
            const unsigned char* t = sqlite3_column_text(s, 0);
            out = t ? reinterpret_cast<const char*>(t) : "NULL";
        }
        sqlite3_finalize(s);
        return out;
    }
    std::int64_t num(const std::string& sql) { return std::stoll(scalar(sql)); }
};

std::string file_digest(const std::string& path) {
    // FNV-1a 64 over the main file (WAL is checkpointed/truncated by Raw).
    std::ifstream in(path, std::ios::binary);
    std::uint64_t h = 1469598103934665603ULL;
    char c;
    while (in.get(c)) {
        h ^= static_cast<unsigned char>(c);
        h *= 1099511628211ULL;
    }
    std::error_code ec;
    const auto wal = fs::exists(path + "-wal", ec) ? fs::file_size(path + "-wal", ec) : 0;
    std::ostringstream o;
    o << std::hex << h << "/wal=" << std::dec << wal;
    return o.str();
}

void checkpoint(const std::string& path) { Raw r(path); }

// ===========================================================================
// A. Tombstone integrity: reuse of a retired (pruned) admission sequence with
//    a different canonical identity, at the durable store boundary.
// ===========================================================================
void probe_sequence_reuse() {
    std::cout << "\n== A. retired-sequence reuse with a different canonical identity\n";
    const std::string path = fresh("seq_reuse");
    PersistenceConfig cfg = base_config(path);
    cfg.max_candidates = 2;
    cfg.max_archived_candidates = 1;
    Genuine c1 = make_genuine(16276122, 176515, 1);
    Genuine c2 = make_genuine(16276123, 176518, 2);
    Genuine c3_live = make_genuine(16276124, 176521, 1);   // control: live sequence
    Genuine c3_pruned = make_genuine(16276124, 176521, 2); // probe: pruned sequence
    {
        Store s(cfg);
        REQUIRED("A0", s.ok(), "fresh store opens");
        const auto r2 = retire(s, c2);
        REQUIRED("A1", r2.status == WS::committed, "candidate seq 2 retires first: " + st(r2.status));
        const auto r1 = retire(s, c1);
        REQUIRED("A2", r1.status == WS::committed &&
                           pruned_is(r1, {2}),
                 "candidate seq 1 retires second and prunes seq 2 (out-of-order, atomic): " +
                     st(r1.status) + " " + r1.error);
        REQUIRED("A3", s.p().counters().tombstones == 2 && s.p().counters().archived_candidates == 1,
                 "both identities tombstoned, one archived row retained");

        const auto live = s.write(admit_cmd(c3_live));
        REQUIRED("A4", live.status == WS::rejected_precondition,
                 "control: new identity with LIVE sequence 1 refused: " + st(live.status) + " " +
                     live.error);
        const auto dup = s.write(admit_cmd(c2));
        REQUIRED("A5", dup.status == WS::rejected_duplicate,
                 "pruned canonical identity (seq 2) still a durable duplicate: " + st(dup.status));
        const auto reuse = s.write(admit_cmd(c3_pruned));
        EXPECTED("A6", reuse.status == WS::rejected_precondition,
                 "new identity with PRUNED (tombstoned) sequence 2 refused by the durable store: got " +
                     st(reuse.status) + (reuse.error.empty() ? "" : " " + reuse.error));
        if (reuse.status == WS::committed) {
            // Follow the consequence: retire it too and inspect history.
            if (s.write(intention_cmd(c3_pruned)).status == WS::committed &&
                s.write(accepted_outcome_cmd(c3_pruned)).status == WS::committed &&
                s.write(evidence_cmd(c3_pruned, BlockState::accepted, BlockState::confirmed)).status ==
                    WS::committed &&
                s.write(evidence_cmd(c3_pruned, BlockState::confirmed, BlockState::orphaned)).status ==
                    WS::committed) {
                const auto a = s.write(archive_cmd(c3_pruned, BlockState::orphaned, "matured"));
                OBSERVE("A7", a.status != WS::committed,
                        "archive of the reused-sequence candidate: " + st(a.status) + " " + a.error);
            }
        }
    }
    if (fs::exists(path)) {
        checkpoint(path);
        Raw raw(path);
        const auto dupseq = raw.num(
            "SELECT COUNT(*) FROM (SELECT admission_sequence FROM candidate_tombstones "
            "GROUP BY admission_sequence HAVING COUNT(*) > 1);");
        const auto distinct2 = raw.num(
            "SELECT COUNT(DISTINCT canonical_block_hash) FROM ("
            "SELECT canonical_block_hash FROM candidates WHERE admission_sequence = 2 UNION ALL "
            "SELECT canonical_block_hash FROM candidate_tombstones WHERE admission_sequence = 2);");
        EXPECTED("A8", distinct2 == 1 && dupseq == 0,
                 "admission sequence 2 names at most one canonical identity in durable history: "
                 "identities=" + std::to_string(distinct2) +
                     ", duplicated tombstone sequences=" + std::to_string(dupseq));
    }
    const auto rr = open_once(cfg);
    REQUIRED("A9", rr.status == RecoveryStatus::recovered_from_crash,
            "recovery verdict on the resulting database: " + st(rr.status) + " " + rr.error);
}

// ===========================================================================
// B. Admission-sequence continuity across pruning and restart (R4.2).
//    On R4.1 (1c8f729) this is the defect-sensitive negative control.
// ===========================================================================
void probe_high_water() {
    std::cout << "\n== B. admission high-water across pruning and restart\n";
    const std::string path = fresh("high_water");
    PersistenceConfig cfg = base_config(path);
    cfg.max_candidates = 2;
    cfg.max_archived_candidates = 1;
    Genuine c1 = make_genuine(16276122, 176515, 1);
    Genuine c2 = make_genuine(16276123, 176518, 2);
    {
        Store s(cfg);
        REQUIRED("B0", retire(s, c2).status == WS::committed && retire(s, c1).status == WS::committed,
                 "seq 2 then seq 1 retire; seq 2 pruned");
    }
    for (int lifetime = 1; lifetime <= 3; ++lifetime) {
        Persistence p(cfg);
        const auto r = p.initialize();
        const RecoveryData rd = build_recovery_data(r);
        REQUIRED(("B" + std::to_string(lifetime)).c_str(),
                 r.status == RecoveryStatus::recovered_from_crash && rd.ok() &&
                     r.max_admission_sequence == 2,
                 "restart " + std::to_string(lifetime) + ": recovered high-water " +
                     std::to_string(r.max_admission_sequence) + " (want 2, tombstone-inclusive)");
        if (lifetime == 3 && rd.ok()) {
            Genuine c3 = make_genuine(16276124, 176521, 99); // setup only; controller assigns seq
            BlockLifecycleLimits limits;
            BlockSubmissionController ctrl(
                *c3.setup->registry, limits, false,
                [](const SubmissionRpcCommand&, std::string&) { return true; });
            const bool restored = ctrl.restore_from_recovery(rd, 1000);
            const auto next = ctrl.admit_candidate(*c3.setup->receipt, c3.setup->built,
                                                   c3.setup->chain, 1001,
                                                   std::optional<Hash32>{c3.setup->expected_hash});
            REQUIRED("B4", restored && next.status == CandidateLedgerStatus::admitted &&
                               next.admission_sequence == 3,
                     "controller continues at sequence 3 after restore (got " +
                         std::to_string(next.admission_sequence) + ")");
        }
        p.shutdown();
    }
}

// ===========================================================================
// C. Recovery-side tombstone integrity under tampering (rollback / clone /
//    hostile edit). R3 recovery refuses forged on-disk rows; does R4 treat
//    the new table the same way?
// ===========================================================================
void build_pruned_db(const std::string&, const PersistenceConfig& cfg, Hash32& h1, Hash32& h2) {
    Genuine c1 = make_genuine(16276122, 176515, 1);
    Genuine c2 = make_genuine(16276123, 176518, 2);
    h1 = c1.candidate->canonical_block_hash();
    h2 = c2.candidate->canonical_block_hash();
    Store s(cfg);
    if (retire(s, c2).status != WS::committed || retire(s, c1).status != WS::committed)
        throw std::runtime_error("build_pruned_db failed");
}

bool server_refuses(const PersistenceConfig& cfg, RecoveryStatus want) {
    ServerConfig config;
    config.mock_mode = true;
    config.persistence_enabled = true;
    config.persistence_database_path = cfg.database_path;
    config.persistence_max_archived_candidates = cfg.max_archived_candidates;
    config.persistence_max_candidate_tombstones = cfg.max_candidate_tombstones;
    config.log_level = LogLevel::info;
    bool reserved = false;
    Server server(config, std::make_unique<MockTemplateSource>(),
                  std::make_unique<MockCandidateSink>(16),
                  [&](LogLevel, std::string_view line) {
                      if (line.find("nonce_reservation") != std::string_view::npos)
                          reserved = true;
                  });
    std::string error;
    const bool started = server.start(error);
    return !started && !server.listening() && server.bound_port() == 0 &&
           !reserved && error.find(describe(want)) != std::string::npos;
}

void probe_tombstone_tamper() {
    std::cout << "\n== C. recovery verdict on tampered tombstones\n";
    PersistenceConfig cfg = base_config("");
    cfg.max_candidates = 2;
    cfg.max_archived_candidates = 1;
    struct Case {
        const char* id;
        const char* what;
        std::string sql;
        RecoveryStatus want;
    };
    const std::vector<Case> cases = {
        {"C1", "tombstone reuses retained candidate's sequence 1 with a foreign hash",
         "UPDATE candidate_tombstones SET canonical_block_hash = CAST(zeroblob(31)||x'01' AS BLOB) "
         "WHERE admission_sequence = 1;",
         RecoveryStatus::database_corrupt},
        {"C2", "two tombstones share pruned sequence 2 (different hashes) in a v4 database",
         "DROP INDEX idx_candidate_tombstones_sequence; "
         "UPDATE metadata SET value = '4' WHERE key = 'schema_version'; "
         "INSERT INTO candidate_tombstones VALUES (CAST(zeroblob(31)||x'02' AS BLOB), 2, 16276124, 5, 0, 0, 'matured');",
         RecoveryStatus::database_corrupt},
        {"C3", "tombstone epoch column disagrees with nonce8 >> 32",
         "UPDATE candidate_tombstones SET epoch = epoch + 7 WHERE admission_sequence = 2;", RecoveryStatus::database_corrupt},
        {"C4", "tombstone epoch above the persisted nonce reservation (rollback signal)",
         "UPDATE candidate_tombstones SET epoch = 1000000, nonce8 = (1000000 << 32) "
         "WHERE admission_sequence = 2;",
         RecoveryStatus::nonce_namespace_inconsistent},
        {"C5", "tombstone height disagrees with the retained candidate it names",
         "UPDATE candidate_tombstones SET height = 1 WHERE admission_sequence = 1;", RecoveryStatus::database_corrupt},
        {"C7", "retained archived candidate has lost its tombstone",
         "DELETE FROM candidate_tombstones WHERE admission_sequence = 1;", RecoveryStatus::database_corrupt},
        {"C8", "retained hash has a different tombstone sequence",
         "UPDATE candidate_tombstones SET admission_sequence = 3 WHERE admission_sequence = 1;", RecoveryStatus::database_corrupt},
        {"C9", "negative retirement time",
         "UPDATE candidate_tombstones SET retired_ms = -1 WHERE admission_sequence = 2;", RecoveryStatus::database_corrupt},
        {"C10", "volatile namespace epoch",
         "UPDATE candidate_tombstones SET epoch = 2147483648, nonce8 = -9223372036854775808 WHERE admission_sequence = 2;", RecoveryStatus::database_corrupt},
        {"C11", "empty retirement reason",
         "UPDATE candidate_tombstones SET reason = '' WHERE admission_sequence = 2;", RecoveryStatus::database_corrupt},
        {"C12", "zero admission sequence",
         "UPDATE candidate_tombstones SET admission_sequence = 0 WHERE admission_sequence = 2;", RecoveryStatus::database_corrupt},
        {"C13", "malformed canonical hash",
         "UPDATE candidate_tombstones SET canonical_block_hash = x'01' WHERE admission_sequence = 2;", RecoveryStatus::database_corrupt},
        {"C14", "negative height",
         "UPDATE candidate_tombstones SET height = -1 WHERE admission_sequence = 2;", RecoveryStatus::database_corrupt},
    };
    for (const auto& c : cases) {
        const std::string path = fresh(std::string("tamper_") + c.id);
        cfg.database_path = path;
        Hash32 h1{}, h2{};
        build_pruned_db(path, cfg, h1, h2);
        {
            Raw raw(path);
            raw.exec(c.sql);
        }
        const auto before = file_digest(path);
        const auto r = open_once(cfg);
        checkpoint(path);
        const bool server_rejected = server_refuses(cfg, c.want);
        checkpoint(path);
        EXPECTED(c.id, r.status == c.want && server_rejected && file_digest(path) == before,
                 std::string(c.what) + ": recovery " + st(r.status) + " " + r.error);

    }

    // C6: consistent partial rollback of the nonce reservation (nonce_epoch
    // row and process_lifetimes) below the epoch of a PRUNED candidate. The
    // retained rows carry epoch 0 (historical fixtures), so only the
    // tombstone epoch column records the higher epoch.
    {
        const std::string path = fresh("tamper_C6");
        cfg.database_path = path;
        Hash32 h1{}, h2{};
        build_pruned_db(path, cfg, h1, h2);
        for (int i = 0; i < 3; ++i) (void)open_once(cfg); // advance the reservation
        std::int64_t reserved = 0;
        {
            Raw raw(path);
            reserved = raw.num("SELECT epoch FROM nonce_epoch;");
            raw.exec("UPDATE candidate_tombstones SET epoch = " + std::to_string(reserved) +
                     ", nonce8 = (" + std::to_string(reserved) + " << 32) | 7 WHERE admission_sequence = 2;");
        }
        const auto base = open_once(cfg);
        REQUIRED("C6a", base.status == RecoveryStatus::recovered_from_crash,
                "consistent baseline: tombstone epoch " + std::to_string(reserved) +
                    " within reservation: " + st(base.status) + " " + base.error);
        const std::int64_t target = reserved - 2;
        std::string lifetimes;
        {
            Raw raw(path);
            lifetimes = raw.scalar("SELECT group_concat(lifetime_seq||':'||nonce_epoch, ',') FROM process_lifetimes;");
            raw.exec("DELETE FROM process_lifetimes WHERE nonce_epoch > " + std::to_string(target) + ";");
            raw.exec("UPDATE nonce_epoch SET epoch = " + std::to_string(target) +
                     ", lifetime_seq = (SELECT COALESCE(MAX(lifetime_seq),0) FROM process_lifetimes);");
        }
        const auto before = file_digest(path);
        const auto r = open_once(cfg);
        checkpoint(path);
        const bool refused = r.status == RecoveryStatus::nonce_namespace_inconsistent;
        const bool server_rejected = server_refuses(cfg, RecoveryStatus::nonce_namespace_inconsistent);
        checkpoint(path);
        EXPECTED("C6", refused && server_rejected && file_digest(path) == before,
                 "reservation rolled back to " + std::to_string(target) +
                     " while a tombstone records epoch " + std::to_string(reserved) + " (lifetimes " +
                     lifetimes + "): recovery " + st(r.status) + ", new epoch " +
                     std::to_string(r.nonce_epoch.epoch) +
                     (refused ? " (" + r.error + ")"
                              : (r.nonce_epoch.epoch <= static_cast<std::uint32_t>(reserved)
                                     ? " — re-enters the pruned candidate's recorded epoch"
                                     : "")));
    }
}

// ===========================================================================
// D. Atomic pruning: a fault inside the prune step rolls back archival,
//    tombstone, compaction and every deletion.
// ===========================================================================
void probe_atomic_prune() {
    std::cout << "\n== D. atomic archive+prune under an injected SQLite fault\n";
    const std::string path = fresh("atomic_prune");
    PersistenceConfig cfg = base_config(path);
    cfg.max_candidates = 2;
    cfg.max_archived_candidates = 1;
    Genuine c1 = make_genuine(16276122, 176515, 1);
    Genuine c2 = make_genuine(16276123, 176518, 2);
    {
        Store s(cfg);
        REQUIRED("D0", retire(s, c2).status == WS::committed, "seq 2 archived");
        REQUIRED("D0b", to_accepted(s, c1) &&
                            s.write(evidence_cmd(c1, BlockState::accepted, BlockState::confirmed)).status ==
                                WS::committed &&
                            s.write(evidence_cmd(c1, BlockState::confirmed, BlockState::orphaned)).status ==
                                WS::committed,
                 "seq 1 orphaned and archivable");
    }
    std::string before;
    {
        Raw raw(path);
        raw.exec("CREATE TRIGGER aud3_block_prune BEFORE DELETE ON submission_attempts "
                 "BEGIN SELECT RAISE(ABORT, 'aud3 injected prune fault'); END;");
    }
    checkpoint(path);
    {
        Raw raw(path);
        before = raw.scalar(
            "SELECT (SELECT COUNT(*) FROM candidates WHERE archived=1)||'/'||"
            "(SELECT COUNT(*) FROM candidates WHERE archived=0)||'/'||"
            "(SELECT COUNT(*) FROM candidate_tombstones)||'/'||"
            "(SELECT COUNT(*) FROM chain_evidence)||'/'||(SELECT COUNT(*) FROM submission_attempts)||'/'||"
            "(SELECT COUNT(*) FROM templates)");
    }
    {
        Store s(cfg);
        OBSERVE("D1", s.ok(), "store opens with the injected trigger present: " + st(s.init().status) +
                                  " " + s.init().error);
        if (s.ok()) {
            const auto a = s.write(archive_cmd(c1, BlockState::orphaned, "matured"));
            REQUIRED("D2", a.status != WS::committed,
                     "archive whose prune step faults is not committed: " + st(a.status) + " " + a.error);
        }
    }
    std::string after;
    {
        Raw raw(path);
        after = raw.scalar(
            "SELECT (SELECT COUNT(*) FROM candidates WHERE archived=1)||'/'||"
            "(SELECT COUNT(*) FROM candidates WHERE archived=0)||'/'||"
            "(SELECT COUNT(*) FROM candidate_tombstones)||'/'||"
            "(SELECT COUNT(*) FROM chain_evidence)||'/'||(SELECT COUNT(*) FROM submission_attempts)||'/'||"
            "(SELECT COUNT(*) FROM templates)");
        raw.exec("DROP TRIGGER aud3_block_prune;");
    }
    REQUIRED("D3", before == after,
             "archived/hot/tombstones/evidence/attempts/templates unchanged by the faulted "
             "transaction: before=" + before + " after=" + after);
    {
        Store s(cfg);
        REQUIRED("D4", s.ok() && build_recovery_data(s.init()).ok(),
                 "store recovers after the fault: " + st(s.init().status));
        const auto a = s.write(archive_cmd(c1, BlockState::orphaned, "matured"));
        REQUIRED("D5", a.status == WS::committed &&
                           pruned_is(a, {2}) &&
                           s.p().counters().tombstones == 2 && s.p().counters().archived_candidates == 1,
                 "retry commits and prunes seq 2: " + st(a.status));
    }
}

// ===========================================================================
// E. N-01 legacy migration refusal and provenance, using a faithful v3
//    database (v4 minus the v3->v4 delta) and tamper variants of v4.
// ===========================================================================
void downgrade_to_v3(const std::string& path) {
    Raw raw(path);
    raw.exec("DROP TABLE candidate_tombstones;");
    raw.exec("DELETE FROM metadata WHERE key IN ('database_provenance','database_nonce_floor');");
    raw.exec("ALTER TABLE chain_evidence DROP COLUMN replacement_hash;");
    raw.exec("UPDATE metadata SET value = '3' WHERE key = 'schema_version';");
}

void probe_migration() {
    std::cout << "\n== E. N-01 legacy migration refusal and provenance\n";
    const std::string path = fresh("legacy_v3");
    PersistenceConfig cfg = base_config(path);
    cfg.max_candidates = 4;
    cfg.max_archived_candidates = 8;
    cfg.nonce_epoch_floor = 3;
    Genuine c1 = make_genuine(16276122, 176515, 1);
    Genuine c2 = make_genuine(16276123, 176518, 2);
    Genuine c3 = make_genuine(16276124, 176521, 3);
    std::uint32_t legacy_epoch = 0;
    {
        Store s(cfg);
        REQUIRED("E0", retire(s, c1).status == WS::committed && retire(s, c2).status == WS::committed &&
                           retire(s, c3).status == WS::committed,
                 "three candidates archived in the source database");
        legacy_epoch = s.init().nonce_epoch.epoch;
    }
    downgrade_to_v3(path);
    checkpoint(path);
    const std::string v3digest = file_digest(path);
    std::int64_t v3epoch = 0;
    {
        Raw raw(path);
        v3epoch = raw.num("SELECT epoch FROM nonce_epoch;");
    }

    PersistenceConfig plain = cfg;
    plain.nonce_epoch_floor = 0;
    auto r = open_once(plain);
    checkpoint(path);
    REQUIRED("E1", r.status == RecoveryStatus::unsafe_migration_refused && file_digest(path) == v3digest,
             "v3 without acknowledgement refused before any reservation; file unchanged: " + st(r.status));

    PersistenceConfig ack_small = plain;
    ack_small.legacy_migration_acknowledged = true;
    ack_small.legacy_migration_nonce_floor = 50;
    ack_small.max_archived_candidates = 1; // below the legacy archived count (3)
    r = open_once(ack_small);
    checkpoint(path);
    REQUIRED("E2", r.status != RecoveryStatus::recovered_from_crash && file_digest(path) == v3digest,
             "acknowledged migration whose archived history exceeds the archive bound fails closed "
             "and rolls back the migration: " + st(r.status));
    OBSERVE("E2b", r.status == RecoveryStatus::storage_bound_exceeded,
            "diagnostic: " + r.error);

    PersistenceConfig ack = ack_small;
    ack.max_archived_candidates = 3;
    r = open_once(ack);
    REQUIRED("E3", r.status == RecoveryStatus::recovered_from_crash && r.nonce_epoch.epoch == 50 &&
                       r.durable_counts.tombstones == 3 && r.max_admission_sequence == 3,
             "acknowledged migration: epoch " + std::to_string(r.nonce_epoch.epoch) +
                 " (floor 50 > legacy " + std::to_string(v3epoch) + "), tombstones " +
                 std::to_string(r.durable_counts.tombstones) + ", high-water " +
                 std::to_string(r.max_admission_sequence) + ": " + st(r.status) + " " + r.error);
    {
        Raw raw(path);
        const auto prov = raw.scalar("SELECT value FROM metadata WHERE key='database_provenance';");
        const auto floor = raw.scalar("SELECT value FROM metadata WHERE key='database_nonce_floor';");
        REQUIRED("E4", prov == "legacy-v3-acknowledged" && floor == "50",
                 "provenance recorded durably: " + prov + ", floor " + floor);
    }
    PersistenceConfig after = ack;
    after.legacy_migration_acknowledged = false;
    after.legacy_migration_nonce_floor.reset();
    r = open_once(after);
    REQUIRED("E5", r.status == RecoveryStatus::recovered_from_crash && r.nonce_epoch.epoch == 51,
             "reopen without flags continues monotonically: epoch " +
                 std::to_string(r.nonce_epoch.epoch) + " " + st(r.status));
    PersistenceConfig lower = after;
    lower.max_archived_candidates = 1;
    r = open_once(lower);
    OBSERVE("E6", r.status == RecoveryStatus::recovered_from_crash,
            "operator lowers the archive bound below the retained archived count: " + st(r.status) +
                " — no prune-on-open path");
    {
        Raw raw(path);
        raw.exec("UPDATE candidate_tombstones SET epoch = epoch;"); // no-op touch
    }
    // Duplicate protection for the migrated identities.
    {
        Store s(after);
        const auto d = s.write(admit_cmd(c1));
        REQUIRED("E7", s.ok() && d.status == WS::rejected_duplicate,
                 "migrated archived identity is a durable duplicate: " + st(d.status));
    }

    // Tamper variants on a native v4 database.
    struct T {
        const char* id;
        const char* what;
        const char* sql;
        RecoveryStatus want;
    };
    const std::vector<T> tamper = {
        {"E8", "v4 with provenance row deleted",
         "DELETE FROM metadata WHERE key='database_provenance';", RecoveryStatus::unsafe_migration_refused},
        {"E9", "v4 with unknown provenance value",
         "UPDATE metadata SET value='native-r9' WHERE key='database_provenance';",
         RecoveryStatus::unsafe_migration_refused},
        {"E10", "v4 with non-numeric nonce floor",
         "UPDATE metadata SET value='abc' WHERE key='database_nonce_floor';",
         RecoveryStatus::database_corrupt},
        {"E10b", "v4 with nonce floor in the volatile namespace (2^31)",
         "UPDATE metadata SET value='2147483648' WHERE key='database_nonce_floor';",
         RecoveryStatus::database_corrupt},
        {"E10c", "v4 with zero-padded nonce floor '007'",
         "UPDATE metadata SET value='007' WHERE key='database_nonce_floor';",
         RecoveryStatus::database_corrupt},
        {"E11", "v3 with forged native-r4 provenance (operator copies marker)",
         "DROP TABLE candidate_tombstones; UPDATE metadata SET value='3' WHERE key='schema_version';",
         RecoveryStatus::unsafe_migration_refused},
    };
    for (const auto& t : tamper) {
        const std::string tp = fresh(std::string("prov_") + t.id);
        PersistenceConfig tc = base_config(tp);
        { Store s(tc); }
        {
            Raw raw(tp);
            raw.exec(t.sql);
        }
        checkpoint(tp);
        const std::string d0 = file_digest(tp);
        const auto tr = open_once(tc);
        checkpoint(tp);
        const bool unchanged = file_digest(tp) == d0;
        if (std::string(t.id) == "E10c")
            OBSERVE(t.id, tr.status == t.want,
                    std::string(t.what) + ": " + st(tr.status) + " (schema_version uses a canonical "
                    "round-trip check; the floor parser does not)");
        else if (std::string(t.id) == "E10b")
            REQUIRED(t.id, tr.status != RecoveryStatus::recovered_from_crash && unchanged,
                     std::string(t.what) + ": " + st(tr.status) + (unchanged ? ", file unchanged" : ", FILE CHANGED") +
                     " " + tr.error);
        else if (std::string(t.id) == "E11")
            OBSERVE(t.id, tr.status == t.want,
                    std::string(t.what) + ": " + st(tr.status) + " (provenance marker is not bound to "
                    "the schema version; see report)");
        else
            REQUIRED(t.id, tr.status == t.want && unchanged,
                     std::string(t.what) + ": " + st(tr.status) + (unchanged ? ", file unchanged" : ", FILE CHANGED"));
    }

    // Configuration pairing.
    PersistenceConfig v = base_config(fresh("cfg"));
    v.legacy_migration_acknowledged = true;
    const std::string e1 = validate_persistence_config(v);
    v.legacy_migration_acknowledged = false;
    v.legacy_migration_nonce_floor = 4;
    const std::string e2 = validate_persistence_config(v);
    v.legacy_migration_acknowledged = true;
    v.legacy_migration_nonce_floor = 0x80000000u;
    const std::string e3 = validate_persistence_config(v);
    REQUIRED("E12", !e1.empty() && !e2.empty() && !e3.empty(),
             "flag pairing and floor range validated: [" + e1 + "] [" + e2 + "] [" + e3 + "]");
    (void)legacy_epoch;
}

// ===========================================================================
// F. Independent active/archived evidence capacity at N / N+1, and the
//    archive transition never exceeding the archived evidence bound.
// ===========================================================================
void probe_evidence_capacity() {
    std::cout << "\n== F. archived evidence bound at N / N+1 and recovery under the same config\n";
    const std::string path = fresh("archived_evidence_bound");
    PersistenceConfig cfg = base_config(path);
    cfg.max_candidates = 2;
    cfg.max_archived_candidates = 1;
    cfg.max_chain_evidence_per_candidate = 16;
    cfg.max_total_chain_evidence = 64;
    Genuine c1 = make_genuine(16276122, 176515, 1);
    {
        Store s(cfg);
        REQUIRED("F0", retire(s, c1).status == WS::committed, "seq 1 archived with 2 evidence rows");
        BlockState state = BlockState::orphaned;
        std::size_t committed = 0;
        PersistenceWriteResult last{};
        for (int i = 0; i < 20; ++i) {
            const BlockState next = state == BlockState::orphaned ? BlockState::confirmed : BlockState::orphaned;
            last = s.write(evidence_cmd(c1, state, next));
            if (last.status != WS::committed) break;
            state = next;
            ++committed;
        }
        REQUIRED("F1", committed == 14 && last.status == WS::rejected_storage_bound &&
                           s.p().counters().active_evidence == 0 && s.p().healthy(),
                 "archived evidence fills to 16 (N) then N+1 refused as storage bound; active gauge 0: "
                 "committed=" + std::to_string(committed) + " last=" + st(last.status));
    }
    const auto r = open_once(cfg);
    REQUIRED("F2", r.status == RecoveryStatus::recovered_from_crash && build_recovery_data(r).ok(),
             "same configuration recovers the archived-evidence-full state: " + st(r.status) + " " + r.error);
}

} // namespace

int main(int argc, char** argv) {
    try {
        if (argc < 2) throw std::runtime_error("usage: aud3 <fixture-dir> [probe...]");
        g_fixture_dir = argv[1];
        g_base = (fs::temp_directory_path() / ("aud3_" + std::to_string(mp_net::process_id()))).string();
        std::vector<std::string> only(argv + 2, argv + argc);
        auto want = [&](const char* n) {
            if (only.empty()) return true;
            for (auto& o : only) if (o == n) return true;
            return false;
        };
        if (want("A")) probe_sequence_reuse();
        if (want("B")) probe_high_water();
        if (want("C")) probe_tombstone_tamper();
        if (want("D")) probe_atomic_prune();
        if (want("E")) probe_migration();
        if (want("F")) probe_evidence_capacity();
        std::cout << "\naud3: " << passes << " passed, " << failures << " failed (REQUIRED+EXPECTED)\n";
        for (auto& e : fs::directory_iterator(fs::temp_directory_path())) {
            if (e.path().filename().string().rfind("aud3_" + std::to_string(mp_net::process_id()), 0) == 0) {
                std::error_code ec;
                fs::remove(e.path(), ec);
            }
        }
        return failures > 125 ? 125 : failures;
    } catch (const std::exception& ex) {
        std::cerr << "aud3 aborted: " << ex.what() << '\n';
        return 126;
    }
}
