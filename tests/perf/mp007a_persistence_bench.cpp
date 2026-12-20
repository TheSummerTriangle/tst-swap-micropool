// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Swap MicroPool contributors
//
// MP-007A baseline: SQLite admission and recovery cost as the retired-identity
// tombstone table grows (audit finding O4-1). Author: claude/mp-007a.
//
// CPU-only, local SSD, no network. Measures the real persistence worker
// (production library) on the three retained genuine fixtures. Tombstones are
// seeded on a CLOSED database with synthetic pruned-history rows (random
// 32-byte identities, strictly increasing sequences 1..N, epoch 0, reason
// "matured"); recovery's validate_tombstones() accepts them as pruned
// history (no retained candidate row), which is the steady state the O4-1
// lookup scans. A seeded row is not a claim about real block-find rates.
//
// Output: one JSON document on stdout.
//
// Usage: mp007a-persistence-bench <fixture-dir> <work-dir> [N,N,...] [reps]
#include "block_submission_test_support.hpp"

#include "tst/micropool/candidate_admission.hpp"
#include "tst/micropool/persistence.hpp"

#include "sqlite3.h"

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <iostream>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

namespace fs = std::filesystem;
using namespace tst::micropool;
using namespace mp_block_test;
using WS = PersistenceWriteStatus;
using Clock = std::chrono::steady_clock;

namespace {

std::string g_fixture_dir;

std::uint64_t ns_between(Clock::time_point a, Clock::time_point b) {
    return static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(b - a).count());
}

struct Summary {
    std::size_t n = 0;
    std::uint64_t min = 0, p50 = 0, p95 = 0, p99 = 0, max = 0;
    double mean = 0;
};

Summary summarize(std::vector<std::uint64_t> v) {
    Summary s;
    if (v.empty()) return s;
    std::sort(v.begin(), v.end());
    s.n = v.size();
    s.min = v.front();
    s.max = v.back();
    auto at = [&](double q) {
        std::size_t i = static_cast<std::size_t>(q * static_cast<double>(v.size() - 1) + 0.5);
        return v[std::min(i, v.size() - 1)];
    };
    s.p50 = at(0.50);
    s.p95 = at(0.95);
    s.p99 = at(0.99);
    long double total = 0;
    for (auto x : v) total += x;
    s.mean = static_cast<double>(total / v.size());
    return s;
}

std::string json(const Summary& s) {
    std::ostringstream o;
    o << "{\"samples\":" << s.n << ",\"min_ns\":" << s.min << ",\"p50_ns\":" << s.p50
      << ",\"p95_ns\":" << s.p95 << ",\"p99_ns\":" << s.p99 << ",\"max_ns\":" << s.max
      << ",\"mean_ns\":" << static_cast<std::uint64_t>(s.mean) << "}";
    return o.str();
}

void remove_db(const std::string& path) {
    std::error_code ec;
    fs::remove(path, ec);
    fs::remove(path + "-wal", ec);
    fs::remove(path + "-shm", ec);
}

struct Genuine {
    std::unique_ptr<CandidateSetup> setup;
    std::shared_ptr<const AdmittedCandidate> candidate;
};

Genuine make_genuine(std::uint64_t height, std::uint32_t sequence, std::uint64_t admission_seq) {
    const std::string stem = g_fixture_dir + "/swap-mainnet-" + std::to_string(height);
    const auto fixture = mp_server_test::load_fixture(stem + ".txt", stem + ".block");
    Genuine g;
    g.setup = std::make_unique<CandidateSetup>(fixture, sequence,
                                               "mp007a-" + std::to_string(height) + "-" +
                                                   std::to_string(admission_seq));
    CandidateAdmissionGate gate(*g.setup->registry);
    const auto out = gate.admit(*g.setup->receipt, g.setup->built, g.setup->chain, 1000,
                                admission_seq, g.setup->expected_hash);
    if (!out.ok || !out.candidate)
        throw std::runtime_error("genuine admission failed: " + out.error);
    g.candidate = out.candidate;
    return g;
}

PersistenceConfig config_for(const std::string& path, bool integrity) {
    PersistenceConfig c;
    c.database_path = path;
    c.integrity_check_on_open = integrity;
    c.max_candidate_tombstones = 1000000; // shipped default
    return c;
}

// Submit and busy-poll for the completion: wall time from submit to the
// owner-side completion callback (includes worker queue hop + validation +
// BEGIN IMMEDIATE ... COMMIT with synchronous=FULL).
std::pair<PersistenceWriteResult, std::uint64_t> timed_write(Persistence& p, PersistenceCommand cmd) {
    PersistenceWriteResult out;
    out.status = WS::critical_failure;
    bool done = false;
    Clock::time_point end;
    cmd.result_completion = [&](const PersistenceWriteResult& r) {
        end = Clock::now();
        out = r;
        done = true;
    };
    const auto start = Clock::now();
    if (!p.submit_command(std::move(cmd))) throw std::runtime_error("submit refused");
    const auto deadline = start + std::chrono::seconds(60);
    while (!done) {
        p.poll_completions();
        if (!done) {
            if (Clock::now() > deadline) throw std::runtime_error("completion timeout");
            std::this_thread::yield();
        }
    }
    return {out, ns_between(start, end)};
}

PersistenceCommand admit_cmd(const Genuine& g) {
    PersistenceCommand c;
    c.type = PersistenceCommandType::admit_candidate;
    c.admitted_candidate = g.candidate;
    c.candidate_admission_sequence = g.candidate->admission_sequence();
    return c;
}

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
    std::string plan(const std::string& sql) {
        sqlite3_stmt* s = nullptr;
        if (sqlite3_prepare_v2(db, ("EXPLAIN QUERY PLAN " + sql).c_str(), -1, &s, nullptr) != SQLITE_OK)
            throw std::runtime_error("plan prepare failed");
        std::string out;
        while (sqlite3_step(s) == SQLITE_ROW) {
            if (!out.empty()) out += " | ";
            out += reinterpret_cast<const char*>(sqlite3_column_text(s, 3));
        }
        sqlite3_finalize(s);
        return out;
    }
    // Times the exact N3-01 sequence lookup statement for an absent sequence.
    Summary time_lookup(const char* sql, std::uint64_t seq, int iters) {
        sqlite3_stmt* s = nullptr;
        if (sqlite3_prepare_v2(db, sql, -1, &s, nullptr) != SQLITE_OK)
            throw std::runtime_error("lookup prepare failed");
        std::vector<std::uint64_t> v;
        for (int i = 0; i < iters; ++i) {
            sqlite3_bind_int64(s, 1, static_cast<sqlite3_int64>(seq));
            const auto a = Clock::now();
            const int rc = sqlite3_step(s);
            const auto b = Clock::now();
            if (rc != SQLITE_DONE) throw std::runtime_error("lookup unexpectedly found a row");
            sqlite3_reset(s);
            v.push_back(ns_between(a, b));
        }
        sqlite3_finalize(s);
        return summarize(std::move(v));
    }
};

constexpr const char* SEQ_LOOKUP =
    "SELECT 1 FROM candidates WHERE admission_sequence = ?1 "
    "UNION ALL SELECT 1 FROM candidate_tombstones WHERE admission_sequence = ?1 "
    "LIMIT 1;";

void seed(const std::string& path, std::uint64_t n) {
    remove_db(path);
    {
        Persistence p(config_for(path, true));
        const auto r = p.initialize();
        if (r.status != RecoveryStatus::clean_start)
            throw std::runtime_error("seed init failed: " + r.error);
        p.shutdown();
    }
    if (n == 0) return;
    Raw raw(path);
    raw.exec("BEGIN;");
    raw.exec("WITH RECURSIVE c(x) AS (SELECT 1 UNION ALL SELECT x + 1 FROM c WHERE x < " +
             std::to_string(n) +
             ") INSERT INTO candidate_tombstones (canonical_block_hash, admission_sequence, "
             "height, nonce8, epoch, retired_ms, reason) SELECT randomblob(32), x, 16000000, x, "
             "0, 1, 'matured' FROM c;");
    raw.exec("COMMIT;");
}

std::uint64_t file_bytes(const std::string& path) {
    std::error_code ec;
    auto s = fs::file_size(path, ec);
    return ec ? 0 : static_cast<std::uint64_t>(s);
}

} // namespace

int main(int argc, char** argv) {
    try {
        if (argc < 3) throw std::invalid_argument("usage: <fixture-dir> <work-dir> [N,...] [reps]");
        g_fixture_dir = argv[1];
        const std::string work = argv[2];
        fs::create_directories(work);
        std::vector<std::uint64_t> sizes{0, 1000, 10000, 100000, 1000000};
        if (argc > 3) {
            sizes.clear();
            std::stringstream ss(argv[3]);
            std::string tok;
            while (std::getline(ss, tok, ',')) sizes.push_back(std::stoull(tok));
        }
        const int reps = argc > 4 ? std::stoi(argv[4]) : 7;
        const std::uint64_t heights[3] = {16276122, 16276123, 16276124};
        const std::uint32_t nseq[3] = {176515, 176518, 176521};

        std::cout << "{\"measurement_type\":\"mp007a_persistence_tombstone_scaling\","
                     "\"scope\":\"CPU-only, local SSD, no network; synthetic pruned-history "
                     "tombstones seeded on a closed DB; genuine fixtures 16276122/3/4\","
                     "\"reps\":" << reps << ",\"results\":[";
        bool first = true;
        for (const auto n : sizes) {
            const std::string seed_path = work + "/seed_" + std::to_string(n) + ".db";
            const auto seed_start = Clock::now();
            seed(seed_path, n);
            const auto seed_ns = ns_between(seed_start, Clock::now());
            const auto db_bytes = file_bytes(seed_path);

            // 1. Recovery/open latency, with and without integrity_check.
            std::vector<std::uint64_t> open_ic, open_noic, recovery_reported_ms;
            for (int r = 0; r < reps; ++r) {
                for (bool ic : {true, false}) {
                    Persistence p(config_for(seed_path, ic));
                    const auto a = Clock::now();
                    const auto res = p.initialize();
                    const auto b = Clock::now();
                    if (res.status != RecoveryStatus::recovered_from_crash &&
                        res.status != RecoveryStatus::clean_start)
                        throw std::runtime_error("recovery failed at N=" + std::to_string(n) +
                                                 ": " + res.error);
                    if (res.durable_counts.tombstones != n)
                        throw std::runtime_error("tombstone count mismatch after recovery");
                    (ic ? open_ic : open_noic).push_back(ns_between(a, b));
                    if (ic) recovery_reported_ms.push_back(res.recovery_duration_ms * 1000000ull); // ms -> ns (ms resolution)
                    p.shutdown();
                }
            }

            // 2. End-to-end durable admission through the real worker. Each
            //    rep copies the seeded DB and admits three distinct genuine
            //    candidates with fresh sequences above the tombstone range.
            std::vector<std::uint64_t> admit_ns, admit_first_ns, worker_p50, refuse_ns;
            for (int r = 0; r < reps; ++r) {
                const std::string path = work + "/run_" + std::to_string(n) + ".db";
                remove_db(path);
                fs::copy_file(seed_path, path, fs::copy_options::overwrite_existing);
                Persistence p(config_for(path, false));
                const auto res = p.initialize();
                if (res.status != RecoveryStatus::recovered_from_crash &&
                    res.status != RecoveryStatus::clean_start)
                    throw std::runtime_error("admission open failed: " + res.error);
                for (int k = 0; k < 3; ++k) {
                    // k=2 on a seeded DB reuses a tombstoned (pruned) sequence:
                    // the N3-01 refusal path, which must still reject.
                    const bool reuse = (k == 2 && n > 0);
                    const std::uint64_t seq = reuse ? n / 2 + 1 : n + 1 + static_cast<std::uint64_t>(k);
                    Genuine g = make_genuine(heights[k], nseq[k], seq);
                    auto [wr, ns] = timed_write(p, admit_cmd(g));
                    if (reuse) {
                        if (wr.status != WS::rejected_precondition)
                            throw std::runtime_error("tombstoned sequence not refused (N3-01 regression): " +
                                                     std::string(describe(wr.status)));
                        refuse_ns.push_back(ns);
                        continue;
                    }
                    if (wr.status != WS::committed)
                        throw std::runtime_error("admission not committed at N=" + std::to_string(n) +
                                                 ": " + wr.error);
                    admit_ns.push_back(ns);
                    if (k == 0) admit_first_ns.push_back(ns);
                }
                worker_p50.push_back(p.metrics().commit_latency_p50_ns);
                p.shutdown();
                remove_db(path);
            }

            // 3. Isolated SQL cost of the N3-01 statement, before and after a
            //    candidate index (on a scratch copy only; no source change).
            std::string plan_before, plan_after;
            Summary lookup_before, lookup_after;
            std::uint64_t index_build_ns = 0, db_bytes_indexed = 0;
            {
                const std::string path = work + "/sql_" + std::to_string(n) + ".db";
                remove_db(path);
                fs::copy_file(seed_path, path, fs::copy_options::overwrite_existing);
                {
                    Raw raw(path);
                    plan_before = raw.plan(SEQ_LOOKUP);
                    lookup_before = raw.time_lookup(SEQ_LOOKUP, n + 1000, n >= 1000000 ? 50 : 200);
                    const auto a = Clock::now();
                    raw.exec("CREATE UNIQUE INDEX mp007a_tombstone_seq ON "
                             "candidate_tombstones(admission_sequence);");
                    index_build_ns = ns_between(a, Clock::now());
                    plan_after = raw.plan(SEQ_LOOKUP);
                    lookup_after = raw.time_lookup(SEQ_LOOKUP, n + 1000, 2000);
                }
                db_bytes_indexed = file_bytes(path);
                remove_db(path);
            }
            remove_db(seed_path);

            if (!first) std::cout << ",";
            first = false;
            std::cout << "{\"tombstones\":" << n << ",\"seed_ns\":" << seed_ns
                      << ",\"db_bytes\":" << db_bytes
                      << ",\"open_with_integrity_check\":" << json(summarize(open_ic))
                      << ",\"open_without_integrity_check\":" << json(summarize(open_noic))
                      << ",\"recovery_duration_ms_reported\":" << json(summarize(recovery_reported_ms))
                      << ",\"admit_end_to_end\":" << json(summarize(admit_ns))
                      << ",\"admit_first_after_open\":" << json(summarize(admit_first_ns))
                      << ",\"admit_refused_tombstoned_sequence\":" << json(summarize(refuse_ns))
                      << ",\"worker_commit_p50_ns_per_rep\":" << json(summarize(worker_p50))
                      << ",\"seq_lookup_sql_unindexed\":" << json(lookup_before)
                      << ",\"seq_lookup_sql_indexed\":" << json(lookup_after)
                      << ",\"index_build_ns\":" << index_build_ns
                      << ",\"db_bytes_with_index\":" << db_bytes_indexed
                      << ",\"plan_unindexed\":\"" << plan_before << "\""
                      << ",\"plan_indexed\":\"" << plan_after << "\"}";
            std::cout.flush();
            std::cerr << "done N=" << n << "\n";
        }
        std::cout << "]}\n";
    } catch (const std::exception& e) {
        std::cerr << "bench failure: " << e.what() << "\n";
        return 1;
    }
    return 0;
}
