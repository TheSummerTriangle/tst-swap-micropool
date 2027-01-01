// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Swap MicroPool contributors
// MP-006-R2 persistent nonce initialization, open-mode, strict SQL state and
// durable intention uniqueness schema regressions.
#include "block_submission_test_support.hpp"

#include "tst/micropool/persistence.hpp"
#include "tst/micropool/recovery_data.hpp"
#include "alternative_proof_fixture.hpp"

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>

#include <sqlite3.h>

#include <atomic>
#include <chrono>
#include <future>
#include <mutex>
#include <optional>
#include <thread>

namespace fs = std::filesystem;
using namespace tst::micropool;
using namespace mp_block_test;

static mp_server_test::FixtureData fixture;

namespace {
int checks = 0;
void check(bool ok, const std::string& why) {
    ++checks;
    if (!ok) throw std::runtime_error("FAIL: " + why);
}

void remove_db(const std::string& path) {
    std::error_code ec;
    fs::remove(path, ec);
    fs::remove(path + "-wal", ec);
    fs::remove(path + "-shm", ec);
}

bool sql_exec(const std::string& path, const std::string& sql, std::string& error) {
    sqlite3* db = nullptr;
    if (sqlite3_open_v2(path.c_str(), &db,
                        SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, nullptr) != SQLITE_OK) {
        error = db ? sqlite3_errmsg(db) : "open failed";
        if (db) sqlite3_close(db);
        return false;
    }
    char* errmsg = nullptr;
    const int rc = sqlite3_exec(db, sql.c_str(), nullptr, nullptr, &errmsg);
    if (rc != SQLITE_OK) {
        error = errmsg ? errmsg : "sql failed";
        if (errmsg) sqlite3_free(errmsg);
    }
    sqlite3_close(db);
    return rc == SQLITE_OK;
}

std::string sql_scalar(const std::string& path, const std::string& sql) {
    sqlite3* db = nullptr;
    if (sqlite3_open_v2(path.c_str(), &db, SQLITE_OPEN_READWRITE, nullptr) != SQLITE_OK) {
        if (db) sqlite3_close(db);
        return {};
    }
    sqlite3_stmt* stmt = nullptr;
    std::string out;
    if (sqlite3_prepare_v2(db, sql.c_str(), -1, &stmt, nullptr) == SQLITE_OK) {
        if (sqlite3_step(stmt) == SQLITE_ROW) {
            const unsigned char* text = sqlite3_column_text(stmt, 0);
            if (text) out = reinterpret_cast<const char*>(text);
        }
    }
    if (stmt) sqlite3_finalize(stmt);
    sqlite3_close(db);
    return out;
}

PersistenceConfig config_for(const std::string& path, PersistenceOpenMode mode) {
    PersistenceConfig config;
    config.database_path = path;
    config.open_mode = mode;
    config.integrity_check_on_open = true;
    return config;
}

void expect_failure(const std::string& path, PersistenceOpenMode mode,
                    RecoveryStatus expected, const std::string& needle,
                    const std::string& why) {
    Persistence p(config_for(path, mode));
    const auto result = p.initialize();
    check(result.status == expected, why + ": expected failure status");
    check(result.error.find(needle) != std::string::npos,
          why + ": actionable diagnostic contains '" + needle + "', got '" +
              result.error + "'");
}
} // namespace

int main(int argc, char** argv) {
    try {
        if (argc < 3) throw std::runtime_error("expected fixture txt/block");
    const std::string base =
        (fs::temp_directory_path() / "mp006_r2_persistence_test").string();
    const std::string path = base + ".db";
    remove_db(path);

    // Explicit creation vs reopen vs uninitialized existing file.
    {
        RecoveryResult result;
        {
            Persistence p(config_for(path, PersistenceOpenMode::create_new));
            result = p.initialize();
            check(result.status == RecoveryStatus::clean_start,
                  "create_new missing database initializes cleanly");
            check(result.nonce_epoch.epoch == 0 && result.nonce_epoch.next_sequence == 1,
                  "initial epoch reserved atomically with schema");
            p.shutdown();
        }
        check(sql_scalar(path, "SELECT epoch FROM nonce_epoch WHERE key='current';") == "0",
              "initial nonce epoch committed in same initialization");
        check(sql_scalar(path, "SELECT value FROM metadata WHERE key='schema_version';") == "6",
              "schema version 6 committed");
        check(sql_scalar(path, "SELECT value FROM metadata WHERE key='database_provenance';") ==
                  "native-r4",
              "fresh database carries native R4 nonce provenance");
        check(sql_scalar(path, "SELECT COUNT(*) FROM safety_state WHERE id=1;") == "1",
              "safety_state row initialized");
        check(sql_scalar(path,
                  "SELECT COUNT(*) FROM sqlite_master WHERE type='index' "
                  "AND name='idx_submission_intentions_canonical_unique';") == "1",
              "canonical intention unique index present");
        check(sql_scalar(path,
                  "SELECT COUNT(*) FROM sqlite_master WHERE type='index' "
                  "AND name='idx_candidate_tombstones_sequence';") == "1",
              "tombstone sequence unique index present");
    }
    expect_failure(path, PersistenceOpenMode::create_new,
                   RecoveryStatus::open_mode_mismatch, "already exists",
                   "create_new refuses existing database");
    // R4 / N-01: an R3-era database (schema v3, no provenance marker) must be
    // refused before any epoch is reserved or work can be issued. A supported
    // upgrade requires both the acknowledgement and an explicit nonce floor.
    {
        const std::string legacy_path = base + "_legacy_v3.db";
        remove_db(legacy_path);
        {
            Persistence p(config_for(legacy_path, PersistenceOpenMode::create_new));
            check(p.initialize().status == RecoveryStatus::clean_start,
                  "legacy v3 base initialized");
            p.shutdown();
        }
        std::string error;
        check(sql_exec(legacy_path, "DROP TABLE candidate_tombstones;", error),
              "legacy v3: drop v4 tombstone table");
        check(sql_exec(legacy_path,
                       "DELETE FROM metadata WHERE key IN "
                       "('database_provenance','database_nonce_floor');", error),
              "legacy v3: remove provenance marker");
        check(sql_exec(legacy_path,
                       "ALTER TABLE chain_evidence DROP COLUMN replacement_hash;", error),
              "legacy v3: remove v6 replacement column");
        check(sql_exec(legacy_path,
                       "UPDATE metadata SET value='3' WHERE key='schema_version';", error),
              "legacy v3: downgrade schema marker");
        expect_failure(legacy_path, PersistenceOpenMode::open_existing,
                       RecoveryStatus::unsafe_migration_refused,
                       "no trustworthy nonce provenance",
                       "legacy v3 refused without explicit nonce provenance");
        {
            PersistenceConfig ack = config_for(legacy_path, PersistenceOpenMode::open_existing);
            ack.legacy_migration_acknowledged = true;
            ack.legacy_migration_nonce_floor = 7;
            Persistence p(ack);
            const auto result = p.initialize();
            check(result.status == RecoveryStatus::recovered_from_crash,
                  "legacy v3 migrates with acknowledgement and floor: " + result.error);
            check(result.nonce_epoch.epoch == 7,
                  "legacy v3 migration reserves at least the declared floor");
            p.shutdown();
        }
        check(sql_scalar(legacy_path,
                  "SELECT value FROM metadata WHERE key='schema_version';") == "6",
              "legacy v3 migrated to schema 6");
        check(sql_scalar(legacy_path,
                  "SELECT value FROM metadata WHERE key='database_provenance';") ==
                  "legacy-v3-acknowledged",
              "legacy v3 provenance recorded");
        {
            Persistence p(config_for(legacy_path, PersistenceOpenMode::open_existing));
            const auto result = p.initialize();
            check(result.status == RecoveryStatus::recovered_from_crash &&
                      result.nonce_epoch.epoch == 8,
                  "migrated legacy database reopens without repeating the acknowledgement");
            p.shutdown();
        }
        PersistenceConfig bad = config_for(legacy_path, PersistenceOpenMode::open_existing);
        bad.legacy_migration_acknowledged = true;
        check(!validate_persistence_config(bad).empty(),
              "acknowledgement without a floor is refused by configuration validation");
        remove_db(legacy_path);
    }

    {
        Persistence p(config_for(path, PersistenceOpenMode::open_existing));
        const auto result = p.initialize();
        check(result.status == RecoveryStatus::recovered_from_crash,
              "open_existing reopens valid database");
        check(result.nonce_epoch.epoch == 1 && result.nonce_epoch.next_sequence == 1,
              "reopen reserves fresh disjoint epoch");
        p.shutdown();
    }
    expect_failure(path + ".missing", PersistenceOpenMode::open_existing,
                   RecoveryStatus::open_mode_mismatch, "does not exist",
                   "open_existing rejects missing database");

    const std::string empty_path = base + "_empty.db";
    remove_db(empty_path);
    { std::ofstream out(empty_path, std::ios::binary); out << ""; }
    expect_failure(empty_path, PersistenceOpenMode::open_existing,
                   RecoveryStatus::open_mode_mismatch, "no schema",
                   "open_existing rejects uninitialized existing database");
    {
        Persistence p(config_for(empty_path, PersistenceOpenMode::open_or_create));
        const auto result = p.initialize();
        check(result.status == RecoveryStatus::interrupted_initialization,
              "existing uninitialized file classified as interrupted initialization");
        check(result.nonce_epoch.epoch == 0,
              "interrupted initialization reserves epoch 0 after atomic commit");
        p.shutdown();
    }
    remove_db(empty_path);

    // Missing previously initialized allocation state fails closed.
    const std::string corrupt_path = base + "_corrupt.db";
    remove_db(corrupt_path);
    {
        Persistence p(config_for(corrupt_path, PersistenceOpenMode::create_new));
        check(p.initialize().status == RecoveryStatus::clean_start,
              "corruption base database initialized");
        p.shutdown();
    }
    {
        std::string error;
        check(sql_exec(corrupt_path,
                       "DELETE FROM nonce_epoch WHERE key='current';", error),
              "delete nonce row fixture");
        expect_failure(corrupt_path, PersistenceOpenMode::open_existing,
                       RecoveryStatus::database_corrupt,
                       "missing its nonce allocation state",
                       "missing nonce_epoch row fails closed");
        check(sql_scalar(corrupt_path,
                  "SELECT COUNT(*) FROM nonce_epoch WHERE key='current';") == "0",
              "failed recovery did not silently recreate nonce row");
    }
    auto reset_base = [&]() {
        remove_db(corrupt_path);
        Persistence p(config_for(corrupt_path, PersistenceOpenMode::create_new));
        if (p.initialize().status != RecoveryStatus::clean_start)
            throw std::runtime_error("reset base failed");
        p.shutdown();
    };
    {
        reset_base();
        std::string error;
        check(sql_exec(corrupt_path,
                       "UPDATE nonce_epoch SET next_sequence=0 WHERE key='current';",
                       error), "corrupt sequence zero");
        expect_failure(corrupt_path, PersistenceOpenMode::open_existing,
                       RecoveryStatus::database_corrupt,
                       "corrupted nonce allocation state",
                       "zero next_sequence fails closed");
    }
    {
        reset_base();
        std::string error;
        check(sql_exec(corrupt_path,
                       "UPDATE nonce_epoch SET epoch=-1 WHERE key='current';",
                       error), "corrupt negative epoch");
        expect_failure(corrupt_path, PersistenceOpenMode::open_existing,
                       RecoveryStatus::database_corrupt,
                       "corrupted nonce allocation state",
                       "negative epoch fails closed");
    }
    {
        reset_base();
        std::string error;
        check(sql_exec(corrupt_path,
                       "UPDATE nonce_epoch SET epoch=4294967296 WHERE key='current';",
                       error), "corrupt oversized epoch");
        expect_failure(corrupt_path, PersistenceOpenMode::open_existing,
                       RecoveryStatus::database_corrupt,
                       "corrupted nonce allocation state",
                       "epoch beyond uint32 fails closed");
    }
    {
        reset_base();
        std::string error;
        check(sql_exec(corrupt_path,
                       "UPDATE nonce_epoch SET epoch='not-an-integer' WHERE key='current';",
                       error), "corrupt text epoch");
        expect_failure(corrupt_path, PersistenceOpenMode::open_existing,
                       RecoveryStatus::database_corrupt,
                       "corrupted nonce allocation state",
                       "wrong SQLite storage class fails closed");
    }
    {
        reset_base();
        std::string error;
        check(sql_exec(corrupt_path,
                       "UPDATE nonce_epoch SET epoch=4294967295 WHERE key='current';",
                       error), "set max epoch");
        // R3: epochs >= 2^31 belong to volatile runs; a persistent row there
        // is an inconsistent namespace.
        expect_failure(corrupt_path, PersistenceOpenMode::open_existing,
                       RecoveryStatus::nonce_namespace_inconsistent,
                       "outside the persistent namespace",
                       "volatile-range epoch in a persistent database fails closed");
    }
    {
        reset_base();
        std::string error;
        check(sql_exec(corrupt_path,
                       "UPDATE nonce_epoch SET epoch=2147483647 WHERE key='current';",
                       error), "set max persistent epoch");
        expect_failure(corrupt_path, PersistenceOpenMode::open_existing,
                       RecoveryStatus::nonce_namespace_exhausted,
                       "nonce epoch overflow",
                       "epoch overflow fails closed");
        check(sql_scalar(corrupt_path,
                  "SELECT epoch FROM nonce_epoch WHERE key='current';") == "2147483647",
              "overflow failure did not wrap/modify persisted epoch");
    }
    {
        reset_base();
        std::string error;
        check(sql_exec(corrupt_path,
                       "DELETE FROM safety_state WHERE id=1;", error),
              "delete safety state fixture");
        expect_failure(corrupt_path, PersistenceOpenMode::open_existing,
                       RecoveryStatus::database_corrupt,
                       "missing safety_state row",
                       "missing safety_state fails closed");
    }
    {
        reset_base();
        std::string error;
        check(sql_exec(corrupt_path,
                       "UPDATE safety_state SET storage_saturated=2 WHERE id=1;",
                       error), "corrupt safety bool");
        expect_failure(corrupt_path, PersistenceOpenMode::open_existing,
                       RecoveryStatus::database_corrupt,
                       "corrupted safety state",
                       "non-boolean safety latch fails closed");
    }
    {
        reset_base();
        std::string error;
        check(sql_exec(corrupt_path,
                       "DELETE FROM metadata WHERE key='schema_version';", error),
              "delete schema version fixture");
        expect_failure(corrupt_path, PersistenceOpenMode::open_existing,
                       RecoveryStatus::database_corrupt,
                       "missing schema_version",
                       "missing schema_version fails closed");
    }
    {
        reset_base();
        std::string error;
        check(sql_exec(corrupt_path,
                       "UPDATE metadata SET value='99' WHERE key='schema_version';",
                       error), "set future schema");
        expect_failure(corrupt_path, PersistenceOpenMode::open_existing,
                       RecoveryStatus::unsupported_schema_version,
                       "schema version 99",
                       "unsupported newer schema rejected");
    }
    {
        reset_base();
        std::string error;
        check(sql_exec(corrupt_path, "DROP TABLE templates;", error),
              "drop templates fixture");
        expect_failure(corrupt_path, PersistenceOpenMode::open_existing,
                       RecoveryStatus::database_corrupt,
                       "missing required table: templates",
                       "missing required schema table fails closed");
    }
    // Runtime SQLite capacity exhaustion: recovery opens, then the first
    // authoritative admission transaction fails SQLITE_FULL and the worker's
    // critical failure handler is invoked immediately without partial commit.
    {
        const std::string full_path = base + "_full.db";
        remove_db(full_path);
        {
            Persistence p(config_for(full_path, PersistenceOpenMode::create_new));
            check(p.initialize().status == RecoveryStatus::clean_start,
                  "capacity runtime base initialized");
            p.shutdown();
        }
        {
            sqlite3* db = nullptr;
            check(sqlite3_open_v2(full_path.c_str(), &db,
                              SQLITE_OPEN_READWRITE, nullptr) == SQLITE_OK,
                  "capacity filler open");
            char* msg = nullptr;
            const std::string setup_sql =
                "CREATE TABLE filler(x BLOB);"
                "CREATE TRIGGER capacity_guard AFTER INSERT ON candidates "
                "BEGIN INSERT INTO filler VALUES (zeroblob(1048576)); END;";
            const int sql_rc = sqlite3_exec(db, setup_sql.c_str(), nullptr,
                                            nullptr, &msg);
            if (sql_rc != SQLITE_OK && msg) sqlite3_free(msg);
            check(sql_rc == SQLITE_OK, "capacity guard trigger created");
            sqlite3_close(db);
        }
        std::uint64_t pages = 0;
        {
            sqlite3* db = nullptr;
            check(sqlite3_open_v2(full_path.c_str(), &db,
                              SQLITE_OPEN_READWRITE, nullptr) == SQLITE_OK,
                  "capacity page count open");
            sqlite3_stmt* stmt = nullptr;
            check(sqlite3_prepare_v2(db, "PRAGMA page_count;", -1, &stmt, nullptr) == SQLITE_OK,
                  "capacity page count prepared");
            check(sqlite3_step(stmt) == SQLITE_ROW &&
                      sqlite3_column_int64(stmt, 0) > 0,
                  "capacity page count readable");
            pages = static_cast<std::uint64_t>(sqlite3_column_int64(stmt, 0));
            sqlite3_finalize(stmt);
            sqlite3_close(db);
        }
        PersistenceConfig full_config = config_for(full_path, PersistenceOpenMode::open_existing);
        full_config.max_page_count = pages;
        {
        Persistence p(std::move(full_config));
        const auto init_result = p.initialize();
        check(init_result.status == RecoveryStatus::recovered_from_crash,
              "capacity runtime base reopens before exhaustion");
        std::atomic<bool> handler_called{false};
        std::string handler_reason;
        std::mutex handler_mutex;
        p.set_critical_failure_handler(
            [&](const std::string& reason) {
                {
                    std::lock_guard<std::mutex> lock(handler_mutex);
                    handler_reason = reason;
                }
                handler_called.store(true, std::memory_order_release);
            });
        fixture = mp_server_test::load_fixture(argv[1], argv[2]);
        CandidateSetup setup(fixture);
        CandidateAdmissionGate gate(*setup.registry);
        const auto outcome = gate.admit(*setup.receipt, setup.built, setup.chain,
                                        2000, 1,
                                        std::optional<Hash32>{setup.expected_hash});
        check(outcome.ok && outcome.candidate, "capacity runtime candidate constructed");
        // R3-C: SQLITE_FULL is a classified, non-critical storage-bound
        // rejection: the transaction rolls back, the store stays healthy and
        // the caller decides (the controller records saturation evidence).
        std::promise<PersistenceWriteResult> completion_promise;
        auto completion_future = completion_promise.get_future();
        PersistenceCommand cmd;
        cmd.type = PersistenceCommandType::admit_candidate;
        cmd.admitted_candidate = outcome.candidate;
        cmd.candidate_admission_sequence = outcome.candidate->admission_sequence();
        cmd.result_completion = [&](const PersistenceWriteResult& r) {
            completion_promise.set_value(r);
        };
        check(p.submit_command(std::move(cmd)), "capacity runtime command submitted");
        for (int i = 0; i < 200; ++i) {
            p.poll_completions();
            if (completion_future.wait_for(std::chrono::milliseconds(5)) ==
                std::future_status::ready)
                break;
        }
        const PersistenceWriteResult r = completion_future.get();
        check(r.status == PersistenceWriteStatus::rejected_storage_bound,
              "capacity runtime admission rejected as storage bound on SQLITE_FULL: " +
                  std::string(describe(r.status)) + " " + r.error);
        check(r.error.find("full") != std::string::npos ||
                  r.error.find("FULL") != std::string::npos ||
                  r.error.find("database") != std::string::npos,
              "capacity runtime actionable SQLITE_FULL reason");
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        check(!handler_called.load(std::memory_order_acquire),
              "capacity runtime: storage bound is not a critical failure");
        check(p.healthy(), "capacity runtime persistence stays healthy");
        check(p.metrics().rejected_writes >= 1,
              "capacity runtime rejection counted");
        p.shutdown();
        }
        check(sql_scalar(full_path, "SELECT COUNT(*) FROM candidates;") == "0",
              "capacity runtime admission transaction rolled back atomically");
        check(sql_scalar(full_path, "SELECT COUNT(*) FROM templates;") == "0",
              "capacity runtime template insert rolled back atomically");
        remove_db(full_path);
    }

    // MP-008D1 O-2: an alternative valid proof for the same canonical block
    // identity is classified as an alternative in the controller and is also
    // rejected as a durable duplicate by the SQLite canonical-hash constraint;
    // the first candidate row and its proof remain intact after recovery.
    {
        const std::string alt_path = base + "_altproof.db";
        remove_db(alt_path);
        fixture = mp_server_test::load_fixture(argv[1], argv[2]);
        CandidateSetup setup(fixture);
        CandidateAdmissionGate gate(*setup.registry);
        const auto first = gate.admit(*setup.receipt, setup.built, setup.chain,
                                      2000, 1,
                                      std::optional<Hash32>{setup.expected_hash});
        check(first.ok && first.candidate, "altproof first candidate admitted");
        SubmissionRequest alt_request;
        alt_request.session = setup.receipt->session();
        alt_request.wire_id = setup.receipt->wire_id();
        alt_request.height = setup.receipt->height();
        alt_request.nonce = mp_test::fixture22_alternative_nonce;
        alt_request.proof = mp_test::fixture22_alternative_proof;
        const auto alt_receipt =
            begin_and_evaluate_submission(*setup.registry, alt_request);
        check(alt_receipt.network_candidate(),
              "altproof second proof is network candidate");
        const auto alt_built =
            construct_block_from_receipt(*setup.registry, alt_receipt);
        check(bool(alt_built), "altproof second block constructed");
        const auto second = gate.admit(alt_receipt, alt_built, setup.chain,
                                       2000, 2,
                                       std::optional<Hash32>{setup.expected_hash});
        check(second.ok && second.candidate, "altproof second candidate admitted");
        check(first.candidate->canonical_block_hash() ==
                  second.candidate->canonical_block_hash(),
              "altproof shares canonical block identity");
        check(first.candidate->serialized_block() !=
                  second.candidate->serialized_block(),
              "altproof serialized blocks differ");
        check(first.candidate->pow_hash() != second.candidate->pow_hash(),
              "altproof pow hashes differ");

        {
            Persistence p(config_for(alt_path, PersistenceOpenMode::create_new));
            const auto init = p.initialize();
            check(init.status == RecoveryStatus::clean_start,
                  "altproof durable store initialized");
            auto write = [&](const std::shared_ptr<const AdmittedCandidate>& candidate) {
                std::promise<PersistenceWriteResult> promise;
                auto future = promise.get_future();
                PersistenceCommand cmd;
                cmd.type = PersistenceCommandType::admit_candidate;
                cmd.admitted_candidate = candidate;
                cmd.candidate_admission_sequence = candidate->admission_sequence();
                cmd.result_completion = [&](const PersistenceWriteResult& r) {
                    promise.set_value(r);
                };
                check(p.submit_command(std::move(cmd)),
                      "altproof admission command submitted");
                for (int i = 0; i < 1000 && future.wait_for(std::chrono::milliseconds(0)) !=
                                              std::future_status::ready;
                     ++i) {
                    p.poll_completions();
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
                }
                return future.get();
            };
            const auto first_write = write(first.candidate);
            check(first_write.status == PersistenceWriteStatus::committed,
                  "altproof first candidate committed");
            const auto second_write = write(second.candidate);
            check(second_write.status == PersistenceWriteStatus::rejected_duplicate,
                  "altproof alternative rejected as durable duplicate: " +
                      std::string(describe(second_write.status)) + " " +
                      second_write.error);
            check(p.healthy(), "altproof store healthy after duplicate refusal");
            p.shutdown();
        }
        check(sql_scalar(alt_path, "SELECT COUNT(*) FROM candidates;") == "1",
              "altproof durable candidate row count remains one");
        {
            Persistence p(config_for(alt_path, PersistenceOpenMode::open_existing));
            const auto recovered = p.initialize();
            check(recovered.status == RecoveryStatus::recovered_from_crash,
                  "altproof store reopens recovered");
            const RecoveryData rd = build_recovery_data(recovered);
            check(rd.ok(), "altproof recovered data validates: " + rd.error());
            check(rd.candidates().size() == 1,
                  "altproof recovery returns one durable candidate");
            if (rd.candidates().size() == 1) {
                const auto& candidate = *rd.candidates()[0].candidate();
                check(candidate.search_nonce() == fixture.nonce,
                      "altproof durable row keeps first search nonce");
                check(candidate.proof() == fixture.proof,
                      "altproof durable row keeps first proof");
                check(candidate.pow_hash() == first.candidate->pow_hash(),
                      "altproof durable row keeps first pow hash");
            }
            p.shutdown();
        }
        remove_db(alt_path);
    }

    remove_db(corrupt_path);
    remove_db(path);

    std::cout << "mp006-r2-persistence: " << checks << " checks passed\n";
    return 0;
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
