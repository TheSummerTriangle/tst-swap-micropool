// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Swap MicroPool contributors
//
// MP-007B P1-D: transactional v4 -> v5 migration and indexed tombstone
// admission scaling. CPU-only, local SSD, no network. Output: one JSON
// document on stdout.
//
// Usage: mp007d-persistence-bench <fixture-dir> <work-dir> [N,N,...] [reps]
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
                                               "mp007d-" + std::to_string(height) + "-" +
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
    c.max_candidate_tombstones = 1000000;
    return c;
}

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
    std::string plan(const std::string& sql) {
        sqlite3_stmt* s = nullptr;
        if (sqlite3_prepare_v2(db, ("EXPLAIN QUERY PLAN " + sql).c_str(), -1, &s, nullptr) !=
            SQLITE_OK)
            throw std::runtime_error("plan prepare failed");
        std::string out;
        while (sqlite3_step(s) == SQLITE_ROW) {
            if (!out.empty()) out += " | ";
            const unsigned char* t = sqlite3_column_text(s, 3);
            out += t ? reinterpret_cast<const char*>(t) : "";
        }
        sqlite3_finalize(s);
        return out;
    }
};

constexpr const char* SEQ_LOOKUP =
    "SELECT 1 FROM candidates WHERE admission_sequence = ?1 "
    "UNION ALL SELECT 1 FROM candidate_tombstones WHERE admission_sequence = ?1 "
    "LIMIT 1;";

constexpr const char* MAX_HIGH_WATER =
    "SELECT MAX(v) FROM ("
    "SELECT (SELECT MAX(admission_sequence) FROM candidates) AS v "
    "UNION ALL SELECT (SELECT MAX(admission_sequence) FROM candidate_tombstones));";

void seed_v4(const std::string& path, std::uint64_t n) {
    remove_db(path);
    {
        Persistence p(config_for(path, true));
        const auto r = p.initialize();
        if (r.status != RecoveryStatus::clean_start)
            throw std::runtime_error("seed init failed: " + r.error);
        p.shutdown();
    }
    {
        Raw raw(path);
        raw.exec("DROP INDEX idx_candidate_tombstones_sequence;");
        raw.exec("UPDATE metadata SET value='4' WHERE key='schema_version';");
        if (n != 0) {
            raw.exec("BEGIN; WITH RECURSIVE c(x) AS (SELECT 1 UNION ALL SELECT x + 1 FROM c WHERE x < " +
                     std::to_string(n) +
                     ") INSERT INTO candidate_tombstones (canonical_block_hash, admission_sequence, "
                     "height, nonce8, epoch, retired_ms, reason) SELECT randomblob(32), x, 16000000, x, "
                     "0, 1, 'matured' FROM c; COMMIT;");
        }
    }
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
        std::vector<std::uint64_t> sizes{0, 10000, 100000, 1000000};
        if (argc > 3) {
            sizes.clear();
            std::stringstream ss(argv[3]);
            std::string tok;
            while (std::getline(ss, tok, ',')) sizes.push_back(std::stoull(tok));
        }
        const int reps = argc > 4 ? std::stoi(argv[4]) : 7;
        const std::uint64_t heights[3] = {16276122, 16276123, 16276124};
        const std::uint32_t nseq[3] = {176515, 176518, 176521};

        std::cout << "{\"measurement_type\":\"mp007d_v4_to_v5_migration_and_admission\","
                     "\"scope\":\"CPU-only, local SSD, no network; synthetic pruned-history "
                     "tombstones seeded in v4; genuine fixtures 16276122/3/4\","
                     "\"reps\":" << reps << ",\"results\":[";
        bool first = true;
        for (const auto n : sizes) {
            const std::string seed_path = work + "/v4_seed_" + std::to_string(n) + ".db";
            const auto seed_start = Clock::now();
            seed_v4(seed_path, n);
            const auto seed_ns = ns_between(seed_start, Clock::now());
            const auto db_v4_bytes = file_bytes(seed_path);
            std::string schema_before, index_before;
            {
                Raw raw(seed_path);
                schema_before = raw.scalar("SELECT value FROM metadata WHERE key='schema_version';");
                index_before = raw.scalar(
                    "SELECT COALESCE((SELECT sql FROM sqlite_master WHERE type='index' "
                    "AND name='idx_candidate_tombstones_sequence'), '<missing>');");
            }

            std::vector<std::uint64_t> migration_ns, admit_ns, admit_first_ns, refuse_ns;
            std::uint64_t db_v5_bytes = 0;
            std::string plan_after, max_plan;
            for (int r = 0; r < reps; ++r) {
                const std::string path = work + "/run_" + std::to_string(n) + ".db";
                remove_db(path);
                fs::copy_file(seed_path, path, fs::copy_options::overwrite_existing);
                {
                    Persistence p(config_for(path, true));
                    const auto a = Clock::now();
                    const auto res = p.initialize();
                    const auto b = Clock::now();
                    if (res.status != RecoveryStatus::recovered_from_crash)
                        throw std::runtime_error("migration failed at N=" + std::to_string(n) +
                                                 ": " + res.error);
                    if (res.durable_counts.tombstones != n)
                        throw std::runtime_error("tombstone count mismatch after migration");
                    migration_ns.push_back(ns_between(a, b));
                    p.shutdown();
                }
                {
                    Raw raw(path);
                    const auto schema = raw.scalar("SELECT value FROM metadata WHERE key='schema_version';");
                    const auto idx = raw.scalar(
                        "SELECT COALESCE((SELECT sql FROM sqlite_master WHERE type='index' "
                        "AND name='idx_candidate_tombstones_sequence'), '<missing>');");
                    if (schema != "5" || idx.find("CREATE UNIQUE INDEX") == std::string::npos)
                        throw std::runtime_error("post-migration schema/index verification failed");
                    if (plan_after.empty()) {
                        plan_after = raw.plan(SEQ_LOOKUP);
                        max_plan = raw.plan(MAX_HIGH_WATER);
                    }
                }
                db_v5_bytes = file_bytes(path);
                {
                    Persistence p(config_for(path, false));
                    const auto res = p.initialize();
                    if (res.status != RecoveryStatus::recovered_from_crash)
                        throw std::runtime_error("admission open failed: " + res.error);
                    for (int k = 0; k < 3; ++k) {
                        const bool reuse = (k == 2 && n > 0);
                        const std::uint64_t seq =
                            reuse ? n / 2 + 1 : n + 1 + static_cast<std::uint64_t>(k);
                        Genuine g = make_genuine(heights[k], nseq[k], seq);
                        auto [wr, ns] = timed_write(p, admit_cmd(g));
                        if (reuse) {
                            if (wr.status != WS::rejected_precondition)
                                throw std::runtime_error(
                                    "tombstoned sequence not refused (N3-01 regression): " +
                                    std::string(describe(wr.status)));
                            refuse_ns.push_back(ns);
                            continue;
                        }
                        if (wr.status != WS::committed)
                            throw std::runtime_error("admission not committed at N=" +
                                                     std::to_string(n) + ": " + wr.error);
                        admit_ns.push_back(ns);
                        if (k == 0) admit_first_ns.push_back(ns);
                    }
                    p.shutdown();
                }
                remove_db(path);
            }
            remove_db(seed_path);

            if (!first) std::cout << ",";
            first = false;
            std::cout << "{\"tombstones\":" << n << ",\"seed_v4_ns\":" << seed_ns
                      << ",\"db_bytes_v4\":" << db_v4_bytes
                      << ",\"db_bytes_v5\":" << db_v5_bytes
                      << ",\"schema_before\":\"" << schema_before << "\""
                      << ",\"index_before\":\"" << index_before << "\""
                      << ",\"migration_open\":" << json(summarize(migration_ns))
                      << ",\"admit_end_to_end\":" << json(summarize(admit_ns))
                      << ",\"admit_first_after_open\":" << json(summarize(admit_first_ns))
                      << ",\"admit_refused_tombstoned_sequence\":"
                      << json(summarize(refuse_ns))
                      << ",\"plan_seq_lookup\":\"" << plan_after << "\""
                      << ",\"plan_max_high_water\":\"" << max_plan << "\"}";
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
