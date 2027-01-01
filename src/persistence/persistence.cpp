// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Swap MicroPool contributors
//
// MP-006-R3 durable persistence.
//
//  * One exclusively locked SQLite database per pool (WAL, synchronous=FULL,
//    locking_mode=EXCLUSIVE, DEFENSIVE, trusted_schema=OFF).
//  * One worker thread executes one BEGIN IMMEDIATE transaction per command.
//  * Every write is classified (committed / rejected_* / critical_failure).
//    A rejected write is rolled back and never latches a critical failure.
//  * Durable storage bounds are enforced inside the transaction, so nothing
//    the same configuration would refuse to recover is ever committed.
//  * Each process lifetime durably reserves a fresh nonce epoch (the only
//    namespace its allocator may use) in the same transaction as the schema
//    creation / migration / recovery validation.
//  * Chain evidence is ordered by a durable per-candidate evidence_index;
//    monotonic timestamps are informational and tagged with their lifetime
//    (clock domain); wall clock is display-only.
#include "tst/micropool/persistence.hpp"
#include "tst/micropool/recovery_data.hpp"
#include "tst/micropool/recovery_shared.hpp"
#include "tst/micropool/block_template.hpp"
#include "tst/micropool/chain_rules.hpp"
#include "tst/micropool/crash_boundary.hpp"
#include "tst/micropool/jobs.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <future>
#include <limits>
#include <mutex>
#include <queue>
#include <set>
#include <sqlite3.h>
#include <string_view>
#include <sys/stat.h>
#include <thread>
#include <utility>

#if defined(MP_TEST_HOOKS)
#include "tst/micropool/test_support.hpp"
#endif

namespace tst::micropool {

std::string_view describe(RecoveryStatus status) noexcept {
    switch (status) {
    case RecoveryStatus::clean_start: return "clean_start";
    case RecoveryStatus::interrupted_initialization: return "interrupted_initialization";
    case RecoveryStatus::recovered_from_crash: return "recovered_from_crash";
    case RecoveryStatus::database_corrupt: return "database_corrupt";
    case RecoveryStatus::schema_mismatch: return "schema_mismatch";
    case RecoveryStatus::unsupported_schema_version: return "unsupported_schema_version";
    case RecoveryStatus::lock_contention: return "lock_contention";
    case RecoveryStatus::permission_denied: return "permission_denied";
    case RecoveryStatus::disk_full: return "disk_full";
    case RecoveryStatus::io_error: return "io_error";
    case RecoveryStatus::open_mode_mismatch: return "open_mode_mismatch";
    case RecoveryStatus::storage_bound_exceeded: return "storage_bound_exceeded";
    case RecoveryStatus::nonce_namespace_exhausted: return "nonce_namespace_exhausted";
    case RecoveryStatus::nonce_namespace_inconsistent: return "nonce_namespace_inconsistent";
    case RecoveryStatus::configuration_invalid: return "configuration_invalid";
    case RecoveryStatus::unsafe_migration_refused: return "unsafe_migration_refused";
    }
    return "unknown";
}

bool recovery_status_is_fatal(RecoveryStatus status) noexcept {
    return status != RecoveryStatus::clean_start &&
           status != RecoveryStatus::interrupted_initialization &&
           status != RecoveryStatus::recovered_from_crash;
}

std::string_view describe(PersistenceWriteStatus status) noexcept {
    switch (status) {
    case PersistenceWriteStatus::committed: return "committed";
    case PersistenceWriteStatus::not_enqueued_backpressure: return "not_enqueued_backpressure";
    case PersistenceWriteStatus::rejected_duplicate: return "rejected_duplicate";
    case PersistenceWriteStatus::rejected_storage_bound: return "rejected_storage_bound";
    case PersistenceWriteStatus::rejected_invalid_candidate: return "rejected_invalid_candidate";
    case PersistenceWriteStatus::rejected_precondition: return "rejected_precondition";
    case PersistenceWriteStatus::critical_failure: return "critical_failure";
    }
    return "unknown";
}

bool persistence_command_is_critical(PersistenceCommandType type) noexcept {
    switch (type) {
    case PersistenceCommandType::admit_candidate:
    case PersistenceCommandType::record_submission_intention:
    case PersistenceCommandType::record_submission_outcome:
    case PersistenceCommandType::record_chain_evidence:
    case PersistenceCommandType::record_storage_saturation:
    case PersistenceCommandType::shutdown:
        return true;
    case PersistenceCommandType::update_candidate_lifecycle:
    case PersistenceCommandType::reserve_nonce_epoch:
    case PersistenceCommandType::archive_candidate:
    case PersistenceCommandType::checkpoint:
    case PersistenceCommandType::integrity_check:
        return false;
    }
    return false;
}

namespace {

using Clock = std::chrono::steady_clock;
using SystemClock = std::chrono::system_clock;

std::uint64_t steady_now_ms() noexcept {
    return static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(
            Clock::now().time_since_epoch()).count());
}

std::uint64_t steady_now_ns() noexcept {
    return static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(
            Clock::now().time_since_epoch()).count());
}

std::uint64_t wall_now_ms() noexcept {
    return static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(
            SystemClock::now().time_since_epoch()).count());
}

std::string read_boot_id() {
    std::ifstream in("/proc/sys/kernel/random/boot_id");
    std::string id;
    if (in) std::getline(in, id);
    if (id.size() > 64) id.resize(64);
    for (const char c : id) {
        const bool ok = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || c == '-';
        if (!ok) return "unknown";
    }
    return id.empty() ? std::string("unknown") : id;
}

// RAII prepared statement.
class Stmt {
public:
    Stmt() = default;
    ~Stmt() { reset(); }
    Stmt(const Stmt&) = delete;
    Stmt& operator=(const Stmt&) = delete;
    void reset() noexcept {
        if (stmt_ != nullptr) sqlite3_finalize(stmt_);
        stmt_ = nullptr;
    }
    sqlite3_stmt** out() noexcept { reset(); return &stmt_; }
    sqlite3_stmt* get() const noexcept { return stmt_; }
    operator sqlite3_stmt*() const noexcept { return stmt_; }

private:
    sqlite3_stmt* stmt_ = nullptr;
};

std::string format_error(sqlite3* db, int rc, const char* context) {
    const char* msg = db ? sqlite3_errmsg(db) : "no database handle";
    return std::string(context) + ": " + msg + " (code " + std::to_string(rc) + ")";
}

int primary_code(int rc) noexcept { return rc & 0xff; }

bool is_busy(int rc) noexcept {
    return primary_code(rc) == SQLITE_BUSY || primary_code(rc) == SQLITE_LOCKED;
}

bool prepare(sqlite3* db, const char* sql, Stmt& stmt, std::string& error,
             const char* context, int* rc_out = nullptr) {
    const int rc = sqlite3_prepare_v2(db, sql, -1, stmt.out(), nullptr);
    if (rc_out) *rc_out = rc;
    if (rc != SQLITE_OK) {
        error = format_error(db, rc, context);
        return false;
    }
    return true;
}

bool execute_sql(sqlite3* db, const char* sql, std::string& error, int* rc_out = nullptr) {
    char* errmsg = nullptr;
    const int rc = sqlite3_exec(db, sql, nullptr, nullptr, &errmsg);
    if (rc_out) *rc_out = rc;
    if (rc != SQLITE_OK) {
        error = std::string(errmsg ? errmsg : "unknown error") + " (code " +
                std::to_string(rc) + ")";
        sqlite3_free(errmsg);
        return false;
    }
    return true;
}

void bind_u64(sqlite3_stmt* stmt, int index, std::uint64_t value) {
    // Durable integer columns are signed 64-bit. Values >= 2^63 (possible
    // only for nonce8 with epochs >= 2^31, which persistent mode never
    // reserves) round-trip by two's-complement reinterpretation.
    sqlite3_bind_int64(stmt, index, static_cast<sqlite3_int64>(value));
}

void bind_text(sqlite3_stmt* stmt, int index, const std::string& text) {
    sqlite3_bind_text(stmt, index, text.c_str(), static_cast<int>(text.size()),
                      SQLITE_TRANSIENT);
}

void bind_uint128(sqlite3_stmt* stmt, int index, const UInt128& value) {
    const std::string dec = format_uint128_decimal(value);
    bind_text(stmt, index, dec);
}

void bind_hash32(sqlite3_stmt* stmt, int index, const Hash32& hash) {
    sqlite3_bind_blob(stmt, index, hash.data(), static_cast<int>(hash.size()), SQLITE_TRANSIENT);
}

void bind_bytes(sqlite3_stmt* stmt, int index, const Bytes& bytes) {
    static const std::uint8_t empty = 0;
    sqlite3_bind_blob(stmt, index, bytes.empty() ? &empty : bytes.data(),
                      static_cast<int>(bytes.size()), SQLITE_TRANSIENT);
}

void bind_proof(sqlite3_stmt* stmt, int index, const ProofEdges& proof) {
    sqlite3_bind_blob(stmt, index, proof.data(), static_cast<int>(sizeof(proof)),
                      SQLITE_TRANSIENT);
}

// Strict PRAGMA verification: exactly one row, a non-NULL value and an exact
// (case-insensitive for keywords) match. Missing, NULL or extra rows fail.
bool verify_pragma(sqlite3* db, const char* pragma, const char* expected,
                   std::string& error, int* rc_out = nullptr) {
    Stmt stmt;
    const std::string query = "PRAGMA " + std::string(pragma) + ";";
    if (!prepare(db, query.c_str(), stmt, error, "prepare pragma verify", rc_out))
        return false;
    int rc = sqlite3_step(stmt);
    if (rc_out) *rc_out = rc;
    if (rc != SQLITE_ROW) {
        error = std::string("PRAGMA ") + pragma + " returned no result (code " +
                std::to_string(rc) + ")";
        return false;
    }
    if (sqlite3_column_type(stmt, 0) == SQLITE_NULL) {
        error = std::string("PRAGMA ") + pragma + " returned NULL";
        return false;
    }
    const unsigned char* raw = sqlite3_column_text(stmt, 0);
    if (raw == nullptr) {
        error = std::string("PRAGMA ") + pragma + " returned no value";
        return false;
    }
    std::string value(reinterpret_cast<const char*>(raw));
    std::string lower = value;
    std::transform(lower.begin(), lower.end(), lower.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (lower != expected) {
        error = std::string("PRAGMA ") + pragma + " = " + value + ", expected " + expected;
        return false;
    }
    rc = sqlite3_step(stmt);
    if (rc != SQLITE_DONE) {
        error = std::string("PRAGMA ") + pragma + " returned more than one row";
        return false;
    }
    return true;
}

bool valid_archive_reason(std::string_view reason) {
    return !reason.empty() && reason.size() <= 64 &&
           std::none_of(reason.begin(), reason.end(), [](unsigned char c) {
               return c < 0x20 || c == 0x7f;
           });
}

// ---------------------------------------------------------------------------
// Strict column decoding helpers. Every persisted field is untrusted input.
// ---------------------------------------------------------------------------

bool require_type(sqlite3_stmt* stmt, int col, int expected, const char* field,
                  std::string& error) {
    const int actual = sqlite3_column_type(stmt, col);
    if (actual != expected) {
        error = std::string("field ") + field + " has SQLite type " +
                std::to_string(actual) + ", expected " + std::to_string(expected);
        return false;
    }
    return true;
}

bool read_u64(sqlite3_stmt* stmt, int col, const char* field, std::uint64_t& out,
              std::string& error) {
    if (!require_type(stmt, col, SQLITE_INTEGER, field, error)) return false;
    const sqlite3_int64 raw = sqlite3_column_int64(stmt, col);
    if (raw < 0) {
        error = std::string("field ") + field + " is negative";
        return false;
    }
    out = static_cast<std::uint64_t>(raw);
    return true;
}

// Full-width 64-bit value stored by two's-complement reinterpretation.
bool read_bits64(sqlite3_stmt* stmt, int col, const char* field, std::uint64_t& out,
                 std::string& error) {
    if (!require_type(stmt, col, SQLITE_INTEGER, field, error)) return false;
    out = static_cast<std::uint64_t>(sqlite3_column_int64(stmt, col));
    return true;
}

bool read_u32(sqlite3_stmt* stmt, int col, const char* field, std::uint32_t& out,
              std::string& error) {
    std::uint64_t value = 0;
    if (!read_u64(stmt, col, field, value, error)) return false;
    if (value > std::numeric_limits<std::uint32_t>::max()) {
        error = std::string("field ") + field + " exceeds uint32 range";
        return false;
    }
    out = static_cast<std::uint32_t>(value);
    return true;
}

bool read_i64(sqlite3_stmt* stmt, int col, const char* field, std::int64_t& out,
              std::string& error) {
    if (!require_type(stmt, col, SQLITE_INTEGER, field, error)) return false;
    out = static_cast<std::int64_t>(sqlite3_column_int64(stmt, col));
    return true;
}

bool read_bool(sqlite3_stmt* stmt, int col, const char* field, bool& out,
               std::string& error) {
    std::uint64_t value = 0;
    if (!read_u64(stmt, col, field, value, error)) return false;
    if (value > 1) {
        error = std::string("field ") + field + " is not a boolean 0/1 value";
        return false;
    }
    out = value != 0;
    return true;
}

bool read_text(sqlite3_stmt* stmt, int col, const char* field, std::string& out,
               std::string& error, std::size_t max_size = 1024 * 1024) {
    if (!require_type(stmt, col, SQLITE_TEXT, field, error)) return false;
    const unsigned char* raw = sqlite3_column_text(stmt, col);
    const int bytes = sqlite3_column_bytes(stmt, col);
    if (bytes < 0 || static_cast<std::size_t>(bytes) > max_size) {
        error = std::string("field ") + field + " exceeds text bound";
        return false;
    }
    if (raw == nullptr && bytes != 0) {
        error = std::string("field ") + field + " has missing text bytes";
        return false;
    }
    out.assign(raw == nullptr ? "" : reinterpret_cast<const char*>(raw),
               static_cast<std::size_t>(bytes));
    return true;
}

bool read_blob(sqlite3_stmt* stmt, int col, const char* field, Bytes& out,
               std::string& error, std::size_t max_size = 8 * 1024 * 1024) {
    if (!require_type(stmt, col, SQLITE_BLOB, field, error)) return false;
    const void* raw = sqlite3_column_blob(stmt, col);
    const int bytes = sqlite3_column_bytes(stmt, col);
    if (bytes < 0 || static_cast<std::size_t>(bytes) > max_size) {
        error = std::string("field ") + field + " exceeds blob bound";
        return false;
    }
    if (raw == nullptr && bytes != 0) {
        error = std::string("field ") + field + " has missing blob bytes";
        return false;
    }
    out.clear();
    if (bytes > 0) {
        const auto* begin = static_cast<const std::uint8_t*>(raw);
        out.assign(begin, begin + bytes);
    }
    return true;
}

bool read_hash32(sqlite3_stmt* stmt, int col, const char* field, Hash32& out,
                 std::string& error) {
    if (!require_type(stmt, col, SQLITE_BLOB, field, error)) return false;
    const void* raw = sqlite3_column_blob(stmt, col);
    const int bytes = sqlite3_column_bytes(stmt, col);
    if (raw == nullptr || bytes != 32) {
        error = std::string("field ") + field + " is not exactly 32 bytes (got " +
                std::to_string(bytes) + ")";
        return false;
    }
    std::memcpy(out.data(), raw, 32);
    return true;
}

bool read_proof(sqlite3_stmt* stmt, int col, const char* field, ProofEdges& out,
                std::string& error) {
    if (!require_type(stmt, col, SQLITE_BLOB, field, error)) return false;
    const void* raw = sqlite3_column_blob(stmt, col);
    const int bytes = sqlite3_column_bytes(stmt, col);
    if (raw == nullptr || bytes != static_cast<int>(sizeof(ProofEdges))) {
        error = std::string("field ") + field + " is not exactly 128 bytes (got " +
                std::to_string(bytes) + ")";
        return false;
    }
    std::memcpy(out.data(), raw, sizeof(ProofEdges));
    return true;
}

bool read_uint128(sqlite3_stmt* stmt, int col, const char* field, UInt128& out,
                  std::string& error) {
    std::string text;
    if (!read_text(stmt, col, field, text, error, 64)) return false;
    const auto parsed = parse_uint128_decimal(text);
    if (!parsed) {
        error = std::string("field ") + field + " is not a valid UInt128 decimal: " +
                std::string(describe(parsed.error));
        return false;
    }
    if (format_uint128_decimal(parsed.value) != text) {
        error = std::string("field ") + field + " is not a canonical decimal encoding";
        return false;
    }
    out = parsed.value;
    return true;
}

bool read_enum(sqlite3_stmt* stmt, int col, const char* field, int min_value,
               int max_value, int& out, std::string& error) {
    std::int64_t value = 0;
    if (!read_i64(stmt, col, field, value, error)) return false;
    if (value < min_value || value > max_value) {
        error = std::string("field ") + field + " enum value " +
                std::to_string(value) + " out of range";
        return false;
    }
    out = static_cast<int>(value);
    return true;
}

Bytes pack_tx_hashes(const std::vector<Hash32>& hashes) {
    Bytes out;
    out.reserve(hashes.size() * 32);
    for (const auto& hash : hashes)
        out.insert(out.end(), hash.begin(), hash.end());
    return out;
}

bool unpack_tx_hashes(const Bytes& packed, std::uint64_t transaction_count,
                      std::vector<Hash32>& out, std::string& error) {
    if (transaction_count == 0 ||
        transaction_count > max_template_transaction_items + 1) {
        error = "template transaction_count out of bounds";
        return false;
    }
    const std::uint64_t hash_count = transaction_count - 1;
    if (packed.size() != hash_count * 32) {
        error = "packed transaction hashes do not match transaction_count";
        return false;
    }
    out.clear();
    out.reserve(static_cast<std::size_t>(hash_count));
    for (std::uint64_t i = 0; i < hash_count; ++i) {
        Hash32 hash{};
        std::memcpy(hash.data(), packed.data() + i * 32, 32);
        out.push_back(hash);
    }
    return true;
}

std::uint32_t nonce8_epoch(std::uint64_t nonce8) noexcept {
    return static_cast<std::uint32_t>(nonce8 >> 32);
}

// States a durable row may be archived from. Chain/terminal states require a
// durable intention; the pre-submission states (abandoned stale candidates)
// require that no intention exists.
bool state_archivable_with_intention(BlockState s) noexcept {
    return s == BlockState::matured || s == BlockState::orphaned ||
           s == BlockState::rejected || s == BlockState::submission_not_sent ||
           s == BlockState::confirmed;
}

bool state_archivable_without_intention(BlockState s) noexcept {
    return s == BlockState::admitted || s == BlockState::awaiting_eligibility;
}

// ---------------------------------------------------------------------------
// Schema DDL
// ---------------------------------------------------------------------------

// v2 DDL (verbatim MP-006-R2 layout). A fresh v3 database is created by
// running the v2 DDL and then the v2->v3 migration in one transaction, so
// fresh and migrated databases have an identical schema.
constexpr const char* SCHEMA_V2_DDL = R"(
    CREATE TABLE metadata (
        key TEXT PRIMARY KEY,
        value TEXT NOT NULL
    );
    CREATE TABLE templates (
        content_digest BLOB(32) PRIMARY KEY,
        template_id TEXT NOT NULL,
        height INTEGER NOT NULL,
        previous_hash BLOB(32) NOT NULL,
        network_difficulty TEXT NOT NULL,
        pre_pow_prefix BLOB NOT NULL,
        original_blob BLOB NOT NULL,
        hashing_blob BLOB NOT NULL,
        header_major_version INTEGER NOT NULL,
        header_minor_version INTEGER NOT NULL,
        header_timestamp INTEGER NOT NULL,
        header_previous_hash BLOB(32) NOT NULL,
        header_nonce8 INTEGER NOT NULL,
        header_search_nonce INTEGER NOT NULL,
        header_proof BLOB(128) NOT NULL,
        coinbase_height INTEGER NOT NULL,
        miner_tx_unlock_time INTEGER NOT NULL,
        miner_tx BLOB NOT NULL,
        miner_tx_hash BLOB(32) NOT NULL,
        transaction_count INTEGER NOT NULL,
        tx_hashes_blob BLOB NOT NULL,
        transaction_tree_root BLOB(32) NOT NULL
    );
    CREATE TABLE candidates (
        admission_sequence INTEGER PRIMARY KEY,
        canonical_block_hash BLOB(32) NOT NULL UNIQUE,
        pow_hash BLOB(32) NOT NULL,
        cycle_digest BLOB(32) NOT NULL,
        height INTEGER NOT NULL,
        previous_hash BLOB(32) NOT NULL,
        template_id TEXT NOT NULL,
        template_content_digest BLOB(32) NOT NULL,
        nonce8 INTEGER NOT NULL,
        search_nonce INTEGER NOT NULL,
        proof BLOB(128) NOT NULL,
        share_difficulty TEXT NOT NULL,
        network_difficulty TEXT NOT NULL,
        pre_pow BLOB NOT NULL,
        serialized_block BLOB NOT NULL,
        hashing_blob BLOB NOT NULL,
        miner_tx_unlock_time INTEGER NOT NULL,
        session INTEGER NOT NULL,
        job_generation INTEGER NOT NULL,
        wire_id_numeric INTEGER NOT NULL,
        wire_id_text TEXT NOT NULL,
        admission_parent_class INTEGER NOT NULL,
        authority_generation INTEGER NOT NULL,
        daemon_generation INTEGER NOT NULL,
        admitted_ms INTEGER NOT NULL,
        lifecycle_state INTEGER NOT NULL,
        submission_attempts INTEGER NOT NULL DEFAULT 0,
        confirmations INTEGER NOT NULL DEFAULT 0,
        chain_height INTEGER NOT NULL DEFAULT 0,
        canonical INTEGER NOT NULL DEFAULT 0,
        matured INTEGER NOT NULL DEFAULT 0,
        eligibility_failed INTEGER NOT NULL DEFAULT 0,
        last_eligibility_failure TEXT NOT NULL DEFAULT '',
        last_observation INTEGER NOT NULL DEFAULT 0
    );
    CREATE INDEX idx_candidates_height ON candidates(height);
    CREATE INDEX idx_candidates_lifecycle ON candidates(lifecycle_state);
    CREATE INDEX idx_candidates_canonical ON candidates(canonical);
    CREATE INDEX idx_candidates_session ON candidates(session);
    CREATE TABLE submission_intentions (
        id INTEGER PRIMARY KEY AUTOINCREMENT,
        candidate_admission_sequence INTEGER NOT NULL,
        canonical_block_hash BLOB(32) NOT NULL,
        attempt_generation INTEGER NOT NULL,
        controller_lifetime INTEGER NOT NULL,
        transport_lifetime INTEGER NOT NULL,
        height INTEGER NOT NULL,
        parent_hash BLOB(32) NOT NULL,
        network_difficulty TEXT NOT NULL,
        authority_generation INTEGER NOT NULL,
        deadline_ms INTEGER NOT NULL,
        gate_epoch INTEGER NOT NULL,
        created_ms INTEGER NOT NULL,
        FOREIGN KEY(candidate_admission_sequence) REFERENCES candidates(admission_sequence)
    );
    CREATE UNIQUE INDEX idx_submission_intentions_unique ON submission_intentions(candidate_admission_sequence, attempt_generation);
    CREATE UNIQUE INDEX idx_submission_intentions_canonical_unique ON submission_intentions(canonical_block_hash);
    CREATE INDEX idx_submission_intentions_candidate ON submission_intentions(candidate_admission_sequence);
    CREATE INDEX idx_submission_intentions_generation ON submission_intentions(attempt_generation);
    CREATE TABLE submission_attempts (
        id INTEGER PRIMARY KEY AUTOINCREMENT,
        candidate_admission_sequence INTEGER NOT NULL,
        attempt_generation INTEGER NOT NULL,
        started_ms INTEGER NOT NULL,
        finished_ms INTEGER NOT NULL,
        outcome INTEGER NOT NULL,
        request_fully_sent INTEGER NOT NULL,
        response_received INTEGER NOT NULL,
        transmission_started INTEGER NOT NULL,
        request_bytes_sent INTEGER NOT NULL,
        response_bytes INTEGER NOT NULL,
        rpc_error_code INTEGER NOT NULL,
        status TEXT NOT NULL,
        detail TEXT NOT NULL,
        late INTEGER NOT NULL,
        controller_lifetime INTEGER NOT NULL,
        transport_lifetime INTEGER NOT NULL,
        FOREIGN KEY(candidate_admission_sequence) REFERENCES candidates(admission_sequence)
    );
    CREATE UNIQUE INDEX idx_submission_attempts_unique ON submission_attempts(candidate_admission_sequence, attempt_generation);
    CREATE INDEX idx_submission_attempts_candidate ON submission_attempts(candidate_admission_sequence);
    CREATE INDEX idx_submission_attempts_generation ON submission_attempts(attempt_generation);
    CREATE TABLE chain_evidence (
        id INTEGER PRIMARY KEY AUTOINCREMENT,
        candidate_admission_sequence INTEGER NOT NULL,
        observed_ms INTEGER NOT NULL,
        chain_height INTEGER NOT NULL,
        top_hash BLOB(32) NOT NULL,
        candidate_hash BLOB(32) NOT NULL,
        candidate_height INTEGER NOT NULL,
        orphan_status INTEGER NOT NULL,
        canonical INTEGER NOT NULL,
        confirmations INTEGER NOT NULL,
        depth INTEGER NOT NULL,
        unlock_time INTEGER NOT NULL,
        matured INTEGER NOT NULL,
        state_before INTEGER NOT NULL,
        state_after INTEGER NOT NULL,
        event TEXT NOT NULL,
        observation INTEGER NOT NULL,
        FOREIGN KEY(candidate_admission_sequence) REFERENCES candidates(admission_sequence)
    );
    CREATE INDEX idx_chain_evidence_candidate ON chain_evidence(candidate_admission_sequence);
    CREATE INDEX idx_chain_evidence_observed ON chain_evidence(observed_ms);
    CREATE TABLE nonce_epoch (
        key TEXT PRIMARY KEY,
        epoch INTEGER NOT NULL,
        next_sequence INTEGER NOT NULL,
        allocated_count INTEGER NOT NULL,
        reserved_at_ms INTEGER NOT NULL,
        process_start_ms INTEGER NOT NULL
    );
    CREATE TABLE safety_state (
        id INTEGER PRIMARY KEY CHECK (id = 1),
        storage_saturated INTEGER NOT NULL,
        storage_saturation_reason TEXT NOT NULL,
        observed_ms INTEGER NOT NULL
    );
    INSERT INTO metadata (key, value) VALUES ('schema_version', '2');
    INSERT INTO safety_state (id, storage_saturated, storage_saturation_reason, observed_ms)
        VALUES (1, 0, '', 0);
)";

// v2 -> v3: purely additive. The durable per-candidate evidence order is
// derived from the AUTOINCREMENT insertion id (the only reboot-safe order in
// a v2 database); legacy rows are tagged with lifetime 0 (legacy clock domain).
constexpr const char* MIGRATION_V2_TO_V3_DDL = R"(
    ALTER TABLE candidates ADD COLUMN admitted_lifetime INTEGER NOT NULL DEFAULT 0;
    ALTER TABLE candidates ADD COLUMN admitted_wall_ms INTEGER NOT NULL DEFAULT 0;
    ALTER TABLE candidates ADD COLUMN archived INTEGER NOT NULL DEFAULT 0 CHECK (archived IN (0, 1));
    ALTER TABLE candidates ADD COLUMN archive_reason TEXT NOT NULL DEFAULT '';
    ALTER TABLE candidates ADD COLUMN archived_lifetime INTEGER NOT NULL DEFAULT 0;
    CREATE INDEX idx_candidates_archived ON candidates(archived, admission_sequence);
    CREATE INDEX idx_candidates_template ON candidates(template_content_digest, archived);

    ALTER TABLE submission_intentions ADD COLUMN lifetime INTEGER NOT NULL DEFAULT 0;
    ALTER TABLE submission_intentions ADD COLUMN created_wall_ms INTEGER NOT NULL DEFAULT 0;

    ALTER TABLE submission_attempts ADD COLUMN lifetime INTEGER NOT NULL DEFAULT 0;
    ALTER TABLE submission_attempts ADD COLUMN finished_wall_ms INTEGER NOT NULL DEFAULT 0;

    ALTER TABLE chain_evidence ADD COLUMN evidence_index INTEGER NOT NULL DEFAULT 0;
    ALTER TABLE chain_evidence ADD COLUMN lifetime INTEGER NOT NULL DEFAULT 0;
    ALTER TABLE chain_evidence ADD COLUMN observed_wall_ms INTEGER NOT NULL DEFAULT 0;
    UPDATE chain_evidence SET evidence_index = (
        SELECT COUNT(*) FROM chain_evidence AS e2
        WHERE e2.candidate_admission_sequence = chain_evidence.candidate_admission_sequence
          AND e2.id <= chain_evidence.id);
    DROP INDEX idx_chain_evidence_observed;
    CREATE UNIQUE INDEX idx_chain_evidence_order ON chain_evidence(candidate_admission_sequence, evidence_index);

    ALTER TABLE nonce_epoch ADD COLUMN lifetime_seq INTEGER NOT NULL DEFAULT 0;
    CREATE TABLE process_lifetimes (
        lifetime_seq INTEGER PRIMARY KEY,
        nonce_epoch INTEGER NOT NULL UNIQUE,
        first_sequence INTEGER NOT NULL,
        started_wall_ms INTEGER NOT NULL,
        monotonic_at_start_ms INTEGER NOT NULL,
        boot_id TEXT NOT NULL
    );
    UPDATE metadata SET value = '3' WHERE key = 'schema_version';
)";

// v3 -> v4: R4 provenance and retired-identity tombstones. Existing archived
// rows become tombstones before they can ever be pruned. Active capacity
// stops counting retired rows; retired rows are bounded by
// max_archived_candidates and pruned oldest-first in the archive transaction.
constexpr const char* MIGRATION_V3_TO_V4_DDL = R"(
    CREATE TABLE candidate_tombstones (
        canonical_block_hash BLOB(32) PRIMARY KEY,
        admission_sequence INTEGER NOT NULL,
        height INTEGER NOT NULL,
        nonce8 INTEGER NOT NULL,
        epoch INTEGER NOT NULL,
        retired_ms INTEGER NOT NULL,
        reason TEXT NOT NULL
    ) WITHOUT ROWID;
    CREATE INDEX idx_candidate_tombstones_epoch ON candidate_tombstones(epoch);
    INSERT OR IGNORE INTO candidate_tombstones
        (canonical_block_hash, admission_sequence, height, nonce8, epoch, retired_ms, reason)
        SELECT canonical_block_hash, admission_sequence, height, nonce8,
               (nonce8 >> 32), 0, archive_reason
        FROM candidates WHERE archived = 1;
    UPDATE metadata SET value = '4' WHERE key = 'schema_version';
)";

constexpr const char* MIGRATION_V4_TO_V5_DDL = R"(
    CREATE UNIQUE INDEX idx_candidate_tombstones_sequence
        ON candidate_tombstones(admission_sequence);
    UPDATE metadata SET value = '5' WHERE key = 'schema_version';
)";

// v5 -> v6: MP-011A-R4D additive canonical-replacement evidence identity.
// Existing rows receive the all-zero hash, which is valid only for legacy
// (non-canonical_replaced) evidence observations.
constexpr const char* MIGRATION_V5_TO_V6_DDL = R"(
    ALTER TABLE chain_evidence ADD COLUMN replacement_hash BLOB(32) NOT NULL
        DEFAULT X'0000000000000000000000000000000000000000000000000000000000000000';
    UPDATE metadata SET value = '6' WHERE key = 'schema_version';
)";

constexpr const char* MIGRATION_V1_TO_V2_DDL = R"(
    CREATE TABLE templates (
        content_digest BLOB(32) PRIMARY KEY,
        template_id TEXT NOT NULL,
        height INTEGER NOT NULL,
        previous_hash BLOB(32) NOT NULL,
        network_difficulty TEXT NOT NULL,
        pre_pow_prefix BLOB NOT NULL,
        original_blob BLOB NOT NULL,
        hashing_blob BLOB NOT NULL,
        header_major_version INTEGER NOT NULL,
        header_minor_version INTEGER NOT NULL,
        header_timestamp INTEGER NOT NULL,
        header_previous_hash BLOB(32) NOT NULL,
        header_nonce8 INTEGER NOT NULL,
        header_search_nonce INTEGER NOT NULL,
        header_proof BLOB(128) NOT NULL,
        coinbase_height INTEGER NOT NULL,
        miner_tx_unlock_time INTEGER NOT NULL,
        miner_tx BLOB NOT NULL,
        miner_tx_hash BLOB(32) NOT NULL,
        transaction_count INTEGER NOT NULL,
        tx_hashes_blob BLOB NOT NULL,
        transaction_tree_root BLOB(32) NOT NULL
    );
    ALTER TABLE submission_intentions ADD COLUMN canonical_block_hash BLOB(32);
    CREATE UNIQUE INDEX idx_submission_intentions_canonical_unique ON submission_intentions(canonical_block_hash);
    CREATE UNIQUE INDEX idx_submission_attempts_unique ON submission_attempts(candidate_admission_sequence, attempt_generation);
    CREATE TABLE safety_state (
        id INTEGER PRIMARY KEY CHECK (id = 1),
        storage_saturated INTEGER NOT NULL,
        storage_saturation_reason TEXT NOT NULL,
        observed_ms INTEGER NOT NULL
    );
    INSERT INTO safety_state (id, storage_saturated, storage_saturation_reason, observed_ms)
        VALUES (1, 0, '', 0);
    UPDATE metadata SET value = '2' WHERE key = 'schema_version';
)";

// Internal classified command result.
struct CmdResult {
    PersistenceWriteStatus status = PersistenceWriteStatus::committed;
    std::string error;
    // Durable count deltas applied only after COMMIT.
    std::int64_t d_candidates = 0;
    std::int64_t d_hot = 0;
    std::int64_t d_archived = 0;
    std::int64_t d_tombstones = 0;
    std::int64_t d_templates = 0;
    std::int64_t d_attempts = 0;
    std::int64_t d_active_attempts = 0;
    std::int64_t d_evidence = 0;
    std::int64_t d_active_evidence = 0;
    std::int64_t d_intentions = 0;
    std::int64_t d_active_intentions = 0;
    std::vector<std::uint64_t> pruned_archived_sequences;
    bool ok() const noexcept { return status == PersistenceWriteStatus::committed; }
};

CmdResult critical(std::string error) {
    CmdResult r;
    r.status = PersistenceWriteStatus::critical_failure;
    r.error = std::move(error);
    return r;
}

CmdResult rejected(PersistenceWriteStatus status, std::string error) {
    CmdResult r;
    r.status = status;
    r.error = std::move(error);
    return r;
}

// A failed step inside a transaction: SQLITE_FULL is a storage bound (the
// transaction is rolled back and the database stays recoverable); anything
// else is a storage/integrity failure.
CmdResult step_failure(sqlite3* db, int rc, const char* context) {
    if (primary_code(rc) == SQLITE_FULL)
        return rejected(PersistenceWriteStatus::rejected_storage_bound,
                        format_error(db, rc, context));
    return critical(format_error(db, rc, context));
}

struct Reservation {
    std::uint64_t candidates = 0;
    std::uint64_t templates = 0;
    std::uint64_t evidence = 0;
};

Reservation reservation_for(const PersistenceCommand& cmd) {
    Reservation r;
    if (cmd.type == PersistenceCommandType::admit_candidate) {
        r.candidates = 1;
        r.templates = 1;
    } else if (cmd.type == PersistenceCommandType::record_chain_evidence) {
        r.evidence = 1;
    }
    return r;
}

struct QueuedCommand {
    PersistenceCommand command;
    Reservation reservation;
};

} // namespace

struct Persistence::Impl {
    PersistenceConfig config;
    sqlite3* db = nullptr;
    std::thread worker_thread;
    std::atomic<bool> worker_stop{false};
    std::atomic<bool> worker_started{false};
    std::atomic<bool> critical_failure{false};
    std::mutex handler_mutex;
    std::function<void(const std::string&)> critical_failure_handler;

    // Queue state, reservations and durable counters (owner reads, worker
    // writes) are guarded by queue_mutex.
    mutable std::mutex queue_mutex;
    std::condition_variable queue_cv;
    std::deque<QueuedCommand> command_queue;
    std::size_t outstanding = 0;
    Reservation reserved{};
    PersistenceCounters durable{};
    std::uint64_t durable_intentions = 0;
    std::uint64_t durable_active_intentions = 0;
    std::uint64_t page_size = 0;
    std::uint64_t backpressure_refusals = 0;
    std::uint64_t rejected_writes = 0;

    std::mutex completion_mutex;
    std::deque<std::function<void()>> completion_queue;
    OwnerWakeHook owner_wake;

    std::atomic<std::uint32_t> current_epoch{0};
    std::atomic<std::uint32_t> first_sequence{1};
    std::atomic<std::uint64_t> lifetime_seq{0};
    const std::uint64_t process_start_wall_ms;
    const std::uint64_t process_start_steady_ms;

    mutable std::mutex metrics_mutex;
    PersistenceMetrics metrics;
    std::string critical_failure_reason;
    std::vector<std::uint64_t> commit_latencies_ns;
    std::vector<std::uint64_t> intention_commit_latencies_ns;
    static constexpr std::size_t LATENCY_SAMPLE_LIMIT = 4096;

    // Worker-thread only.
    std::uint64_t completed_commands = 0;

#if defined(MP_TEST_HOOKS)
    std::mutex test_pause_mutex;
    std::condition_variable test_pause_cv;
    bool test_pause_requested = false;
    bool test_worker_parked = false;
    // AUD-P3-03: lets a recovery test plant a relationally consistent but
    // cryptographically invalid candidate on disk (the write path would
    // otherwise refuse it). Instrumented build only.
    std::atomic<bool> test_skip_write_revalidation{false};
#endif

    explicit Impl(PersistenceConfig cfg)
        : config(std::move(cfg)),
          process_start_wall_ms(wall_now_ms()),
          process_start_steady_ms(steady_now_ms()) {}

    ~Impl() {
        request_shutdown();
        if (worker_thread.joinable()) worker_thread.join();
        if (db) sqlite3_close(db);
    }

    void request_shutdown() {
#if defined(MP_TEST_HOOKS)
        {
            std::lock_guard<std::mutex> lock(test_pause_mutex);
            test_pause_requested = false;
        }
        test_pause_cv.notify_all();
#endif
        {
            std::lock_guard<std::mutex> lock(queue_mutex);
            worker_stop.store(true, std::memory_order_relaxed);
        }
        queue_cv.notify_all();
    }

    std::uint64_t effective_max_candidates() const noexcept {
        // Each candidate can produce at most one durable submission attempt
        // (one intention per canonical identity), so reserving one attempt
        // per admitted identity guarantees an outcome record is never refused
        // by the attempt bound.
        return std::min<std::uint64_t>(config.max_candidates,
                                       config.max_total_submission_attempts);
    }

    void notify_critical_failure(const std::string& reason) {
        std::function<void(const std::string&)> handler;
        {
            std::lock_guard<std::mutex> lock(handler_mutex);
            handler = critical_failure_handler;
        }
        if (handler) handler(reason);
    }

    void latch_critical(const std::string& reason) {
        const bool was = critical_failure.exchange(true, std::memory_order_acq_rel);
        {
            std::lock_guard<std::mutex> lock(metrics_mutex);
            metrics.commit_errors++;
            if (!was) critical_failure_reason = reason;
            metrics.healthy = false;
            metrics.mining_pause_reason = "persistence_critical_failure: " + reason;
        }
        if (!was) {
            notify_critical_failure(reason);
            owner_wake.notify();
        }
    }

    void record_commit_latency(std::uint64_t ns, bool is_intention) {
        std::lock_guard<std::mutex> lock(metrics_mutex);
        auto& samples = is_intention ? intention_commit_latencies_ns : commit_latencies_ns;
        samples.push_back(ns);
        if (samples.size() > LATENCY_SAMPLE_LIMIT) samples.erase(samples.begin());
        auto pct = [](std::vector<std::uint64_t> sorted, std::uint64_t& p50,
                      std::uint64_t& p95, std::uint64_t& p99) {
            if (sorted.empty()) return;
            std::sort(sorted.begin(), sorted.end());
            auto at = [&](double p) {
                return sorted[static_cast<std::size_t>(
                    p * static_cast<double>(sorted.size() - 1))];
            };
            p50 = at(0.50);
            p95 = at(0.95);
            p99 = at(0.99);
        };
        pct(commit_latencies_ns, metrics.commit_latency_p50_ns,
            metrics.commit_latency_p95_ns, metrics.commit_latency_p99_ns);
        pct(intention_commit_latencies_ns, metrics.intention_commit_latency_p50_ns,
            metrics.intention_commit_latency_p95_ns,
            metrics.intention_commit_latency_p99_ns);
    }

    std::uint64_t query_page_count() {
        Stmt stmt;
        std::string ignored;
        if (!prepare(db, "PRAGMA page_count;", stmt, ignored, "page_count")) return 0;
        if (sqlite3_step(stmt) != SQLITE_ROW) return 0;
        const sqlite3_int64 raw = sqlite3_column_int64(stmt, 0);
        return raw > 0 ? static_cast<std::uint64_t>(raw) : 0;
    }

    // ------------------------------------------------------------------
    // Worker
    // ------------------------------------------------------------------

    void worker_loop() {
        worker_started.store(true, std::memory_order_release);
        while (true) {
            QueuedCommand queued;
            {
                std::unique_lock<std::mutex> lock(queue_mutex);
                queue_cv.wait(lock, [this] {
                    return worker_stop.load(std::memory_order_relaxed) ||
                           !command_queue.empty();
                });
                if (command_queue.empty()) {
                    if (worker_stop.load(std::memory_order_relaxed)) break;
                    continue;
                }
                queued = std::move(command_queue.front());
                command_queue.pop_front();
            }
#if defined(MP_TEST_HOOKS)
            {
                std::unique_lock<std::mutex> lock(test_pause_mutex);
                if (test_pause_requested) {
                    test_worker_parked = true;
                    test_pause_cv.notify_all();
                    test_pause_cv.wait(lock, [this] { return !test_pause_requested; });
                    test_worker_parked = false;
                }
            }
            if (const std::uint64_t delay = MP_TEST_PERSISTENCE_DELAY_MS(); delay > 0)
                std::this_thread::sleep_for(std::chrono::milliseconds(delay));
#endif
            PersistenceCommand& cmd = queued.command;
            const auto start_ns = steady_now_ns();
            const bool is_intention =
                cmd.type == PersistenceCommandType::record_submission_intention;
            CmdResult res = execute(cmd);
            const auto end_ns = steady_now_ns();

            const bool counted_write =
                cmd.type != PersistenceCommandType::checkpoint &&
                cmd.type != PersistenceCommandType::integrity_check &&
                cmd.type != PersistenceCommandType::shutdown;
            std::uint64_t page_count = 0;
            if (res.ok() && counted_write) page_count = query_page_count();
            {
                std::lock_guard<std::mutex> lock(queue_mutex);
                reserved.candidates -= queued.reservation.candidates;
                reserved.templates -= queued.reservation.templates;
                reserved.evidence -= queued.reservation.evidence;
                if (res.ok()) {
                    auto apply = [](std::uint64_t& v, std::int64_t d) {
                        if (d >= 0) v += static_cast<std::uint64_t>(d);
                        else v -= std::min<std::uint64_t>(v, static_cast<std::uint64_t>(-d));
                    };
                    apply(durable.candidates, res.d_candidates);
                    apply(durable.hot_candidates, res.d_hot);
                    apply(durable.archived_candidates, res.d_archived);
                    apply(durable.tombstones, res.d_tombstones);
                    apply(durable.templates, res.d_templates);
                    apply(durable.attempts, res.d_attempts);
                    apply(durable.active_attempts, res.d_active_attempts);
                    apply(durable.evidence, res.d_evidence);
                    apply(durable.active_evidence, res.d_active_evidence);
                    apply(durable_intentions, res.d_intentions);
                    apply(durable_active_intentions, res.d_active_intentions);
                    if (counted_write) durable.page_count = page_count;
                } else if (res.status != PersistenceWriteStatus::critical_failure) {
                    ++rejected_writes;
                }
            }
            if (res.ok()) {
                if (counted_write) {
                    ++completed_commands;
                    record_commit_latency(end_ns - start_ns, is_intention);
                }
                std::lock_guard<std::mutex> lock(metrics_mutex);
                metrics.last_successful_commit_ms = wall_now_ms();
            } else if (res.status == PersistenceWriteStatus::critical_failure) {
                latch_critical(res.error);
            }

            const bool success = res.ok();
            if (cmd.sync_completion) {
                cmd.sync_completion(success, res.error);
                cmd.sync_completion = {};
            }
            const bool has_async = static_cast<bool>(cmd.completion) ||
                                   static_cast<bool>(cmd.result_completion);
            if (has_async) {
                PersistenceWriteResult result{res.status, res.error};
                result.pruned_archived_sequences = std::move(res.pruned_archived_sequences);
                std::lock_guard<std::mutex> lock(completion_mutex);
                completion_queue.push_back(
                    [legacy = std::move(cmd.completion),
                     classified = std::move(cmd.result_completion),
                     result = std::move(result)]() mutable {
                        if (classified) classified(result);
                        if (legacy) legacy(result.committed(), result.error);
                    });
            } else {
                std::lock_guard<std::mutex> lock(queue_mutex);
                if (outstanding > 0) --outstanding;
            }
            // P1-A: the completion (or the released slot that may unblock a
            // deferred write) is now visible; wake the owner loop.
            owner_wake.notify();
        }
    }

    CmdResult execute(PersistenceCommand& cmd) {
        switch (cmd.type) {
        case PersistenceCommandType::checkpoint: {
            std::string error;
            return cmd_checkpoint(error) ? CmdResult{} : critical(error);
        }
        case PersistenceCommandType::integrity_check: {
            std::string error;
            return cmd_integrity_check(error) ? CmdResult{} : critical(error);
        }
        case PersistenceCommandType::shutdown:
            worker_stop.store(true, std::memory_order_relaxed);
            return CmdResult{};
        default:
            break;
        }
        const int fault_after = MP_PERSISTENCE_FAULT_AFTER();
        if (fault_after >= 0 && completed_commands >= static_cast<std::uint64_t>(fault_after))
            return critical("injected_persistence_storage_failure");

        std::string error;
        int rc = SQLITE_OK;
        if (!execute_sql(db, "BEGIN IMMEDIATE;", error, &rc))
            return critical("BEGIN IMMEDIATE failed: " + error);

        CmdResult res;
        switch (cmd.type) {
        case PersistenceCommandType::admit_candidate:
            res = cmd_admit_candidate(cmd);
            break;
        case PersistenceCommandType::record_submission_intention:
            res = cmd_record_submission_intention(cmd);
            break;
        case PersistenceCommandType::record_submission_outcome:
            res = cmd_record_submission_outcome(cmd);
            break;
        case PersistenceCommandType::record_chain_evidence:
            res = cmd_record_chain_evidence(cmd);
            break;
        case PersistenceCommandType::update_candidate_lifecycle:
            res = cmd_update_candidate_lifecycle(cmd);
            break;
        case PersistenceCommandType::reserve_nonce_epoch:
            res = cmd_reserve_nonce_epoch(cmd);
            break;
        case PersistenceCommandType::record_storage_saturation:
            res = cmd_record_storage_saturation(cmd);
            break;
        case PersistenceCommandType::archive_candidate:
            res = cmd_archive_candidate(cmd);
            break;
        default:
            res = critical("unreachable control command in transaction");
            break;
        }
        if (!res.ok()) {
            if (!execute_sql(db, "ROLLBACK;", error))
                return critical("ROLLBACK after " + res.error + " failed: " + error);
            return res;
        }
        // MP-006-R3 (AUD-P3-03): crash boundaries after every statement of
        // the transaction has executed, immediately before COMMIT. The
        // before_*_commit boundaries fire at command entry; these prove that
        // a crash with partial writes inside an open multi-statement
        // transaction leaves no trace after restart.
        switch (cmd.type) {
        case PersistenceCommandType::admit_candidate:
            MP_CRASH_BOUNDARY("admission_after_writes_before_commit");
            break;
        case PersistenceCommandType::record_submission_intention:
            MP_CRASH_BOUNDARY("intention_after_writes_before_commit");
            break;
        case PersistenceCommandType::record_submission_outcome:
            MP_CRASH_BOUNDARY("outcome_after_writes_before_commit");
            break;
        case PersistenceCommandType::record_chain_evidence:
            MP_CRASH_BOUNDARY("chain_evidence_after_writes_before_commit");
            break;
        case PersistenceCommandType::archive_candidate:
            MP_CRASH_BOUNDARY("archive_after_writes_before_commit");
            break;
        default:
            break;
        }
        if (!execute_sql(db, "COMMIT;", error, &rc)) {
            std::string rb;
            execute_sql(db, "ROLLBACK;", rb);
            if (primary_code(rc) == SQLITE_FULL)
                return rejected(PersistenceWriteStatus::rejected_storage_bound,
                                "COMMIT failed (storage full): " + error);
            return critical("COMMIT failed: " + error);
        }
        // Post-commit publication and crash boundaries.
        switch (cmd.type) {
        case PersistenceCommandType::admit_candidate:
            MP_CRASH_BOUNDARY("after_admission_commit");
            break;
        case PersistenceCommandType::record_submission_intention:
            MP_CRASH_BOUNDARY("after_intention_commit_before_transmission");
            break;
        case PersistenceCommandType::reserve_nonce_epoch:
            current_epoch.store(cmd.new_epoch, std::memory_order_release);
            first_sequence.store(cmd.first_sequence, std::memory_order_release);
            {
                std::lock_guard<std::mutex> lock(metrics_mutex);
                metrics.current_nonce_epoch = cmd.new_epoch;
                metrics.nonce_first_sequence = cmd.first_sequence;
            }
            MP_CRASH_BOUNDARY("after_epoch_reservation_commit");
            break;
        case PersistenceCommandType::record_submission_outcome:
            MP_CRASH_BOUNDARY("after_outcome_commit");
            break;
        case PersistenceCommandType::record_chain_evidence:
            MP_CRASH_BOUNDARY("after_chain_evidence_commit");
            break;
        case PersistenceCommandType::archive_candidate:
            MP_CRASH_BOUNDARY("after_archive_commit");
            break;
        case PersistenceCommandType::record_storage_saturation: {
            std::lock_guard<std::mutex> lock(metrics_mutex);
            metrics.storage_saturated_latch = cmd.storage_saturated;
            break;
        }
        default:
            break;
        }
        return res;
    }

    // ------------------------------------------------------------------
    // Relational invariant check of one durable candidate row (write path).
    // ------------------------------------------------------------------

    CmdResult verify_candidate_row(std::uint64_t seq) {
        CandidateStateFacts f;
        std::string error;
        {
            Stmt stmt;
            if (!prepare(db,
                    "SELECT lifecycle_state, canonical, confirmations, matured, "
                    "submission_attempts, archived FROM candidates WHERE admission_sequence = ?;",
                    stmt, error, "prepare row verify"))
                return critical(error);
            bind_u64(stmt, 1, seq);
            if (sqlite3_step(stmt) != SQLITE_ROW)
                return rejected(PersistenceWriteStatus::rejected_precondition,
                                "candidate row missing for admission_sequence=" +
                                    std::to_string(seq));
            int state = 0;
            if (!read_enum(stmt, 0, "candidates.lifecycle_state", 0, 14, state, error) ||
                !read_bool(stmt, 1, "candidates.canonical", f.canonical, error) ||
                !read_u64(stmt, 2, "candidates.confirmations", f.confirmations, error) ||
                !read_bool(stmt, 3, "candidates.matured", f.matured, error) ||
                !read_u64(stmt, 4, "candidates.submission_attempts", f.submission_attempts, error) ||
                !read_bool(stmt, 5, "candidates.archived", f.archived, error))
                return critical("malformed durable candidate row: " + error);
            f.state = static_cast<BlockState>(state);
        }
        {
            Stmt stmt;
            if (!prepare(db,
                    "SELECT COUNT(*) FROM submission_intentions WHERE candidate_admission_sequence = ?;",
                    stmt, error, "prepare intention count"))
                return critical(error);
            bind_u64(stmt, 1, seq);
            std::uint64_t n = 0;
            if (sqlite3_step(stmt) != SQLITE_ROW || !read_u64(stmt, 0, "count", n, error))
                return critical("intention count failed: " + error);
            f.has_intention = n != 0;
        }
        {
            Stmt stmt;
            if (!prepare(db,
                    "SELECT outcome FROM submission_attempts WHERE candidate_admission_sequence = ?;",
                    stmt, error, "prepare attempt scan"))
                return critical(error);
            bind_u64(stmt, 1, seq);
            int rc = SQLITE_OK;
            while ((rc = sqlite3_step(stmt)) == SQLITE_ROW) {
                int outcome = 0;
                if (!read_enum(stmt, 0, "submission_attempts.outcome", 0, 3, outcome, error))
                    return critical("malformed attempt row: " + error);
                ++f.attempt_count;
                switch (static_cast<SubmissionTransportOutcome>(outcome)) {
                case SubmissionTransportOutcome::accepted: f.any_accepted = true; break;
                case SubmissionTransportOutcome::rejected: f.any_rejected = true; break;
                case SubmissionTransportOutcome::unknown: f.any_unknown = true; break;
                case SubmissionTransportOutcome::not_submitted: f.any_not_submitted = true; break;
                }
            }
            if (rc != SQLITE_DONE) return critical(format_error(db, rc, "attempt scan"));
        }
        {
            Stmt stmt;
            if (!prepare(db,
                    "SELECT evidence_index, state_before, state_after, canonical FROM chain_evidence "
                    "WHERE candidate_admission_sequence = ? ORDER BY evidence_index;",
                    stmt, error, "prepare evidence scan"))
                return critical(error);
            bind_u64(stmt, 1, seq);
            int rc = SQLITE_OK;
            std::uint64_t expected_index = 1;
            BlockState previous_after = BlockState::discovered;
            while ((rc = sqlite3_step(stmt)) == SQLITE_ROW) {
                std::uint64_t index = 0;
                int before = 0, after = 0;
                bool canonical = false;
                if (!read_u64(stmt, 0, "chain_evidence.evidence_index", index, error) ||
                    !read_enum(stmt, 1, "chain_evidence.state_before", 0, 14, before, error) ||
                    !read_enum(stmt, 2, "chain_evidence.state_after", 0, 14, after, error) ||
                    !read_bool(stmt, 3, "chain_evidence.canonical", canonical, error))
                    return critical("malformed evidence row: " + error);
                if (index != expected_index)
                    return rejected(PersistenceWriteStatus::rejected_precondition,
                                    "evidence_index not contiguous");
                if (expected_index == 1) {
                    f.first_evidence_before = static_cast<BlockState>(before);
                } else if (static_cast<BlockState>(before) != previous_after) {
                    return rejected(PersistenceWriteStatus::rejected_precondition,
                                    "chain evidence transitions are discontinuous");
                }
                previous_after = static_cast<BlockState>(after);
                f.last_evidence_after = previous_after;
                f.last_evidence_canonical = canonical;
                ++expected_index;
            }
            if (rc != SQLITE_DONE) return critical(format_error(db, rc, "evidence scan"));
            f.evidence_count = expected_index - 1;
        }
        const std::string problem = check_candidate_state_facts(f);
        if (!problem.empty())
            return rejected(PersistenceWriteStatus::rejected_precondition,
                            "write would leave an unrecoverable row: " + problem);
        return CmdResult{};
    }

    CmdResult update_lifecycle_fields(std::uint64_t seq, BlockState state,
                                      std::uint64_t confirmations,
                                      std::uint64_t chain_height, bool canonical,
                                      bool matured) {
        Stmt stmt;
        std::string error;
        if (!prepare(db,
                "UPDATE candidates SET lifecycle_state = ?, confirmations = ?, "
                "chain_height = ?, canonical = ?, matured = ? WHERE admission_sequence = ?;",
                stmt, error, "prepare update_lifecycle"))
            return critical(error);
        sqlite3_bind_int(stmt, 1, static_cast<int>(state));
        bind_u64(stmt, 2, confirmations);
        bind_u64(stmt, 3, chain_height);
        sqlite3_bind_int(stmt, 4, canonical ? 1 : 0);
        sqlite3_bind_int(stmt, 5, matured ? 1 : 0);
        bind_u64(stmt, 6, seq);
        const int rc = sqlite3_step(stmt);
        if (rc != SQLITE_DONE) return step_failure(db, rc, "step update_lifecycle");
        if (sqlite3_changes(db) != 1)
            return rejected(PersistenceWriteStatus::rejected_precondition,
                            "candidate record not found for admission_sequence=" +
                                std::to_string(seq));
        return CmdResult{};
    }

    // ------------------------------------------------------------------
    // Commands
    // ------------------------------------------------------------------

    CmdResult insert_template_if_new(const PersistedTemplate& pt, bool& inserted) {
        std::string error;
        inserted = false;
        {
            Stmt stmt;
            if (!prepare(db, "SELECT template_id FROM templates WHERE content_digest = ?;",
                         stmt, error, "prepare template lookup"))
                return critical(error);
            bind_hash32(stmt, 1, pt.content_digest);
            const int rc = sqlite3_step(stmt);
            if (rc == SQLITE_ROW) {
                std::string existing;
                if (!read_text(stmt, 0, "templates.template_id", existing, error, 256) ||
                    existing != pt.template_id)
                    return rejected(PersistenceWriteStatus::rejected_invalid_candidate,
                                    "template content digest already stored with conflicting identity");
                return CmdResult{};
            }
            if (rc != SQLITE_DONE) return critical(format_error(db, rc, "template lookup"));
        }
        if (durable.templates >= config.max_templates)
            return rejected(PersistenceWriteStatus::rejected_storage_bound,
                            "durable template bound reached (" +
                                std::to_string(config.max_templates) + ")");
        const Bytes packed = pack_tx_hashes(pt.tx_hashes);
        Stmt stmt;
        if (!prepare(db, R"(
                INSERT INTO templates (
                    content_digest, template_id, height, previous_hash,
                    network_difficulty, pre_pow_prefix, original_blob, hashing_blob,
                    header_major_version, header_minor_version, header_timestamp,
                    header_previous_hash, header_nonce8, header_search_nonce,
                    header_proof, coinbase_height, miner_tx_unlock_time, miner_tx,
                    miner_tx_hash, transaction_count, tx_hashes_blob,
                    transaction_tree_root
                ) VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?);)",
                stmt, error, "prepare insert template"))
            return critical(error);
        int idx = 1;
        bind_hash32(stmt, idx++, pt.content_digest);
        bind_text(stmt, idx++, pt.template_id);
        bind_u64(stmt, idx++, pt.height);
        bind_hash32(stmt, idx++, pt.previous_hash);
        bind_uint128(stmt, idx++, pt.network_difficulty);
        bind_bytes(stmt, idx++, pt.pre_pow_prefix);
        bind_bytes(stmt, idx++, pt.original_blob);
        bind_bytes(stmt, idx++, pt.hashing_blob);
        sqlite3_bind_int(stmt, idx++, static_cast<int>(pt.header.major_version));
        sqlite3_bind_int(stmt, idx++, static_cast<int>(pt.header.minor_version));
        bind_u64(stmt, idx++, pt.header.timestamp);
        bind_hash32(stmt, idx++, pt.header.previous_hash);
        bind_u64(stmt, idx++, pt.header.nonce8);
        bind_u64(stmt, idx++, pt.header.search_nonce);
        bind_proof(stmt, idx++, pt.header.proof);
        bind_u64(stmt, idx++, pt.coinbase_height);
        bind_u64(stmt, idx++, pt.miner_tx_unlock_time);
        bind_bytes(stmt, idx++, pt.miner_tx);
        bind_hash32(stmt, idx++, pt.miner_tx_hash);
        bind_u64(stmt, idx++, pt.tx_hashes.size() + 1U);
        bind_bytes(stmt, idx++, packed);
        bind_hash32(stmt, idx++, pt.transaction_tree_root);
        const int rc = sqlite3_step(stmt);
        if (rc != SQLITE_DONE) return step_failure(db, rc, "step insert template");
        inserted = true;
        return CmdResult{};
    }

    CmdResult cmd_admit_candidate(const PersistenceCommand& cmd) {
        MP_CRASH_BOUNDARY("before_admission_commit");
        using WS = PersistenceWriteStatus;
        if (!cmd.admitted_candidate)
            return rejected(WS::rejected_invalid_candidate, "admit_candidate: missing candidate");
        const AdmittedCandidate& c = *cmd.admitted_candidate;
        const auto snap = c.original_template();
        if (!snap || !snap->validated() || !snap->has_full_template() ||
            snap->full_template() == nullptr)
            return rejected(WS::rejected_invalid_candidate,
                            "admit_candidate: original immutable template snapshot missing or invalid");
        const ParsedBlockTemplate* parsed = snap->full_template();
        if (parsed->header.major_version != 11 ||
            parsed->coinbase_height != c.height() ||
            parsed->header.previous_hash != c.previous_hash() ||
            parsed->miner_tx_unlock_time != c.miner_tx_unlock_time() ||
            !swap_coinbase_unlock_time_consensus_valid(c.height(), c.miner_tx_unlock_time()))
            return rejected(WS::rejected_invalid_candidate,
                            "admit_candidate: coinbase/consensus binding mismatch");
        // Independent durable write-path validation (trust boundary): reuse
        // the qualified primitives (template binding, exact nonce8 insertion,
        // C29s cycle + network target, exact block reconstruction and
        // canonical hash) before anything is committed.
        bool skip_revalidation = false;
#if defined(MP_TEST_HOOKS)
        skip_revalidation = test_skip_write_revalidation.load(std::memory_order_acquire);
#endif
        if (!skip_revalidation) {
            std::string why;
            if (!revalidate_admitted_candidate(c, why))
                return rejected(WS::rejected_invalid_candidate,
                                "admit_candidate: write-path validation failed: " + why);
        }
        if (c.admission_sequence() == 0)
            return rejected(WS::rejected_invalid_candidate, "admit_candidate: zero admission sequence");
        if (nonce8_epoch(c.nonce8()) > current_epoch.load(std::memory_order_acquire))
            return rejected(WS::rejected_invalid_candidate,
                            "admit_candidate: nonce8 epoch " +
                                std::to_string(nonce8_epoch(c.nonce8())) +
                                " is outside the reserved nonce namespace (current epoch " +
                                std::to_string(current_epoch.load()) + ")");
        std::string error;
        {
            Stmt stmt;
            if (!prepare(db,
                    "SELECT 1 FROM candidates WHERE canonical_block_hash = ?1 "
                    "UNION ALL SELECT 1 FROM candidate_tombstones WHERE canonical_block_hash = ?1 "
                    "LIMIT 1;",
                    stmt, error, "prepare duplicate lookup"))
                return critical(error);
            bind_hash32(stmt, 1, c.canonical_block_hash());
            const int rc = sqlite3_step(stmt);
            if (rc == SQLITE_ROW)
                return rejected(WS::rejected_duplicate,
                                "admit_candidate: canonical block identity already durable "
                                "(active or retired tombstone)");
            if (rc != SQLITE_DONE) return critical(format_error(db, rc, "duplicate lookup"));
        }
        {
            Stmt stmt;
            if (!prepare(db,
                         "SELECT 1 FROM candidates WHERE admission_sequence = ?1 "
                         "UNION ALL SELECT 1 FROM candidate_tombstones WHERE admission_sequence = ?1 "
                         "LIMIT 1;",
                         stmt, error, "prepare sequence lookup"))
                return critical(error);
            bind_u64(stmt, 1, c.admission_sequence());
            const int rc = sqlite3_step(stmt);
            if (rc == SQLITE_ROW)
                return rejected(WS::rejected_precondition,
                                "admit_candidate: admission sequence already used");
            if (rc != SQLITE_DONE) return critical(format_error(db, rc, "sequence lookup"));
        }
        if (durable.hot_candidates >= effective_max_candidates())
            return rejected(WS::rejected_storage_bound,
                            "durable active candidate identity bound reached (" +
                                std::to_string(effective_max_candidates()) +
                                "); retired rows do not consume active capacity");

        PersistedTemplate pt;
        pt.template_id = snap->template_id();
        pt.content_digest = snap->content_digest();
        pt.height = snap->height();
        pt.previous_hash = snap->previous_hash();
        pt.network_difficulty = snap->network_difficulty();
        pt.pre_pow_prefix = snap->pre_pow_prefix();
        pt.original_blob = parsed->original_blob;
        pt.hashing_blob = parsed->hashing_blob;
        pt.header = parsed->header;
        pt.coinbase_height = parsed->coinbase_height;
        pt.miner_tx_unlock_time = parsed->miner_tx_unlock_time;
        pt.miner_tx = parsed->miner_tx;
        pt.miner_tx_hash = parsed->miner_tx_hash;
        pt.tx_hashes = parsed->tx_hashes;
        pt.transaction_tree_root = parsed->transaction_tree_root;
        bool template_inserted = false;
        if (CmdResult t = insert_template_if_new(pt, template_inserted); !t.ok()) return t;

        Stmt stmt;
        if (!prepare(db, R"(
                INSERT INTO candidates (
                    admission_sequence, canonical_block_hash, pow_hash, cycle_digest,
                    height, previous_hash, template_id, template_content_digest,
                    nonce8, search_nonce, proof, share_difficulty, network_difficulty,
                    pre_pow, serialized_block, hashing_blob, miner_tx_unlock_time,
                    session, job_generation, wire_id_numeric, wire_id_text,
                    admission_parent_class, authority_generation, daemon_generation,
                    admitted_ms, lifecycle_state, submission_attempts, confirmations,
                    chain_height, canonical, matured, eligibility_failed,
                    last_eligibility_failure, last_observation,
                    admitted_lifetime, admitted_wall_ms, archived, archive_reason,
                    archived_lifetime
                ) VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?,
                          ?, ?, ?, ?, ?, ?, 0, 0, 0, 0, 0, 0, '', ?, ?, ?, 0, '', 0);)",
                stmt, error, "prepare admit_candidate"))
            return critical(error);
        int idx = 1;
        bind_u64(stmt, idx++, c.admission_sequence());
        bind_hash32(stmt, idx++, c.canonical_block_hash());
        bind_hash32(stmt, idx++, c.pow_hash());
        bind_hash32(stmt, idx++, c.cycle_digest());
        bind_u64(stmt, idx++, c.height());
        bind_hash32(stmt, idx++, c.previous_hash());
        bind_text(stmt, idx++, c.template_id());
        bind_hash32(stmt, idx++, c.template_content_digest());
        bind_u64(stmt, idx++, c.nonce8());
        bind_u64(stmt, idx++, c.search_nonce());
        bind_proof(stmt, idx++, c.proof());
        bind_uint128(stmt, idx++, c.share_difficulty());
        bind_uint128(stmt, idx++, c.network_difficulty());
        bind_bytes(stmt, idx++, c.pre_pow());
        bind_bytes(stmt, idx++, c.serialized_block());
        bind_bytes(stmt, idx++, c.hashing_blob());
        bind_u64(stmt, idx++, c.miner_tx_unlock_time());
        bind_u64(stmt, idx++, c.session().value);
        bind_u64(stmt, idx++, c.job_generation());
        sqlite3_bind_int(stmt, idx++, c.wire_id().numeric ? 1 : 0);
        bind_text(stmt, idx++, c.wire_id().text);
        sqlite3_bind_int(stmt, idx++, static_cast<int>(c.admission_parent_class()));
        bind_u64(stmt, idx++, c.authority_generation());
        bind_u64(stmt, idx++, c.daemon_generation());
        bind_u64(stmt, idx++, c.admitted_ms());
        sqlite3_bind_int(stmt, idx++, static_cast<int>(BlockState::admitted));
        sqlite3_bind_int(stmt, idx++, static_cast<int>(ReconciliationObservation::none));
        bind_u64(stmt, idx++, lifetime_seq.load(std::memory_order_acquire));
        bind_u64(stmt, idx++, wall_now_ms());
        const int rc = sqlite3_step(stmt);
        if (rc != SQLITE_DONE) return step_failure(db, rc, "step admit_candidate");
        CmdResult res;
        res.d_candidates = 1;
        res.d_hot = 1;
        res.d_templates = template_inserted ? 1 : 0;
        return res;
    }

    CmdResult cmd_record_submission_intention(const PersistenceCommand& cmd) {
        MP_CRASH_BOUNDARY("before_intention_commit");
        using WS = PersistenceWriteStatus;
        if (cmd.candidate_admission_sequence == 0 || cmd.attempt_generation == 0 ||
            cmd.deadline_ms == 0)
            return rejected(WS::rejected_precondition,
                            "record_submission_intention: invalid intention identity/deadline");
        std::string error;
        Hash32 canonical{};
        std::uint64_t height = 0;
        Hash32 previous{};
        UInt128 difficulty{};
        int lifecycle_raw = 0;
        bool archived = false;
        {
            Stmt lookup;
            if (!prepare(db,
                    "SELECT canonical_block_hash, height, previous_hash, network_difficulty, "
                    "lifecycle_state, archived FROM candidates WHERE admission_sequence = ?;",
                    lookup, error, "prepare intention candidate lookup"))
                return critical(error);
            bind_u64(lookup, 1, cmd.candidate_admission_sequence);
            if (sqlite3_step(lookup) != SQLITE_ROW)
                return rejected(WS::rejected_precondition,
                                "record_submission_intention: candidate not found for admission_sequence=" +
                                    std::to_string(cmd.candidate_admission_sequence));
            if (!read_hash32(lookup, 0, "candidates.canonical_block_hash", canonical, error) ||
                !read_u64(lookup, 1, "candidates.height", height, error) ||
                !read_hash32(lookup, 2, "candidates.previous_hash", previous, error) ||
                !read_uint128(lookup, 3, "candidates.network_difficulty", difficulty, error) ||
                !read_enum(lookup, 4, "candidates.lifecycle_state", 0, 14, lifecycle_raw, error) ||
                !read_bool(lookup, 5, "candidates.archived", archived, error))
                return critical("record_submission_intention: malformed candidate row: " + error);
        }
        if (archived)
            return rejected(WS::rejected_precondition,
                            "record_submission_intention: archived candidates never regain submission authority");
        // R3-C: the total attempt bound is enforced here, before any byte can
        // be transmitted. Each candidate has at most one intention and at most
        // one attempt row, so attempts <= intentions <= bound and the outcome
        // of a transmitted block is never refused by a storage bound.
        if (durable_active_intentions >= config.max_total_submission_attempts)
            return rejected(WS::rejected_storage_bound,
                            "total active submission attempt bound reached (intention refused "
                            "before transmission); retired intentions do not consume capacity");
        if (cmd.height != height || cmd.parent_hash != previous ||
            !(cmd.network_difficulty == difficulty))
            return rejected(WS::rejected_precondition,
                            "record_submission_intention: eligibility metadata does not match durable candidate binding");
        const auto lifecycle_state = static_cast<BlockState>(lifecycle_raw);
        if (lifecycle_state != BlockState::admitted &&
            lifecycle_state != BlockState::awaiting_eligibility)
            return rejected(WS::rejected_precondition,
                            "record_submission_intention: candidate lifecycle state " +
                                std::string(describe(lifecycle_state)) +
                                " does not permit a durable intention");
        {
            // At most one durable intention per canonical identity, ever.
            Stmt stmt;
            if (!prepare(db,
                    "SELECT COUNT(*) FROM submission_intentions WHERE candidate_admission_sequence = ? "
                    "OR canonical_block_hash = ?;",
                    stmt, error, "prepare intention uniqueness"))
                return critical(error);
            bind_u64(stmt, 1, cmd.candidate_admission_sequence);
            bind_hash32(stmt, 2, canonical);
            std::uint64_t n = 0;
            if (sqlite3_step(stmt) != SQLITE_ROW || !read_u64(stmt, 0, "count", n, error))
                return critical("intention uniqueness query failed: " + error);
            if (n != 0)
                return critical("record_submission_intention: a durable intention already exists "
                                "for this canonical identity (at-most-one invariant)");
        }
        Stmt stmt;
        if (!prepare(db, R"(
                INSERT INTO submission_intentions (
                    candidate_admission_sequence, canonical_block_hash,
                    attempt_generation, controller_lifetime,
                    transport_lifetime, height, parent_hash, network_difficulty,
                    authority_generation, deadline_ms, gate_epoch, created_ms,
                    lifetime, created_wall_ms
                ) VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?);)",
                stmt, error, "prepare submission_intention"))
            return critical(error);
        int idx = 1;
        bind_u64(stmt, idx++, cmd.candidate_admission_sequence);
        bind_hash32(stmt, idx++, canonical);
        bind_u64(stmt, idx++, cmd.attempt_generation);
        bind_u64(stmt, idx++, cmd.controller_lifetime);
        bind_u64(stmt, idx++, cmd.transport_lifetime);
        bind_u64(stmt, idx++, cmd.height);
        bind_hash32(stmt, idx++, cmd.parent_hash);
        bind_uint128(stmt, idx++, cmd.network_difficulty);
        bind_u64(stmt, idx++, cmd.authority_generation);
        bind_u64(stmt, idx++, cmd.deadline_ms);
        bind_u64(stmt, idx++, cmd.gate_epoch);
        bind_u64(stmt, idx++, std::max<std::uint64_t>(1, steady_now_ms()));
        bind_u64(stmt, idx++, lifetime_seq.load(std::memory_order_acquire));
        bind_u64(stmt, idx++, wall_now_ms());
        int rc = sqlite3_step(stmt);
        if (rc != SQLITE_DONE) {
            if (primary_code(rc) == SQLITE_FULL) return step_failure(db, rc, "step intention");
            return critical("record_submission_intention: durable intention uniqueness or storage failure: " +
                            format_error(db, rc, "step intention"));
        }
        {
            Stmt update;
            if (!prepare(db,
                    "UPDATE candidates SET lifecycle_state = ?, submission_attempts = submission_attempts + 1 "
                    "WHERE admission_sequence = ?;",
                    update, error, "prepare intention lifecycle update"))
                return critical(error);
            sqlite3_bind_int(update, 1, static_cast<int>(BlockState::submission_attempted));
            bind_u64(update, 2, cmd.candidate_admission_sequence);
            rc = sqlite3_step(update);
            if (rc != SQLITE_DONE) return step_failure(db, rc, "step intention lifecycle update");
            if (sqlite3_changes(db) != 1)
                return critical("record_submission_intention: candidate lifecycle update affected no row");
        }
        if (CmdResult v = verify_candidate_row(cmd.candidate_admission_sequence); !v.ok())
            return v;
        CmdResult res;
        res.d_intentions = 1;
        res.d_active_intentions = 1;
        return res;
    }

    CmdResult cmd_record_submission_outcome(const PersistenceCommand& cmd) {
        MP_CRASH_BOUNDARY("before_outcome_commit");
        using WS = PersistenceWriteStatus;
        if (!cmd.attempt_evidence)
            return rejected(WS::rejected_precondition, "record_submission_outcome: missing attempt_evidence");
        PersistedSubmissionAttempt a = *cmd.attempt_evidence;
        a.lifetime = lifetime_seq.load(std::memory_order_acquire);
        a.finished_wall_ms = a.finished_ms != 0 ? wall_now_ms() : 0;
        std::string error;
        std::uint64_t intention_controller = 0;
        std::uint64_t intention_transport = 0;
        {
            Stmt stmt;
            if (!prepare(db,
                    "SELECT controller_lifetime, transport_lifetime FROM submission_intentions "
                    "WHERE candidate_admission_sequence = ? AND attempt_generation = ?;",
                    stmt, error, "prepare outcome intention lookup"))
                return critical(error);
            bind_u64(stmt, 1, a.candidate_admission_sequence);
            bind_u64(stmt, 2, a.attempt_generation);
            if (sqlite3_step(stmt) != SQLITE_ROW)
                return rejected(WS::rejected_precondition,
                                "record_submission_outcome: no matching durable submission intention");
            if (!read_u64(stmt, 0, "submission_intentions.controller_lifetime", intention_controller, error) ||
                !read_u64(stmt, 1, "submission_intentions.transport_lifetime", intention_transport, error))
                return critical("malformed intention row: " + error);
        }
        if (const std::string why = check_attempt_record(a, intention_controller, intention_transport);
            !why.empty())
            return rejected(WS::rejected_precondition, "record_submission_outcome: " + why);
        {
            Stmt stmt;
            if (!prepare(db,
                    "SELECT COUNT(*) FROM submission_attempts WHERE candidate_admission_sequence = ? "
                    "AND attempt_generation <> ?;",
                    stmt, error, "prepare attempt bound"))
                return critical(error);
            bind_u64(stmt, 1, a.candidate_admission_sequence);
            bind_u64(stmt, 2, a.attempt_generation);
            std::uint64_t others = 0;
            if (sqlite3_step(stmt) != SQLITE_ROW || !read_u64(stmt, 0, "count", others, error))
                return critical("attempt bound query failed: " + error);
            if (others + 1 > config.max_submission_attempts_per_candidate)
                return rejected(WS::rejected_storage_bound, "per-candidate attempt bound reached");
        }
        bool exists = false;
        {
            Stmt stmt;
            if (!prepare(db,
                    "SELECT 1 FROM submission_attempts WHERE candidate_admission_sequence = ? "
                    "AND attempt_generation = ?;",
                    stmt, error, "prepare attempt exists"))
                return critical(error);
            bind_u64(stmt, 1, a.candidate_admission_sequence);
            bind_u64(stmt, 2, a.attempt_generation);
            exists = sqlite3_step(stmt) == SQLITE_ROW;
        }
        // No storage-bound refusal here: capacity for this row was enforced
        // when the (unique) intention committed. Refusing a completion would
        // discard the outcome of a block that may have been transmitted.
        Stmt stmt;
        if (!prepare(db, R"(
                INSERT INTO submission_attempts (
                    candidate_admission_sequence, attempt_generation, started_ms, finished_ms,
                    outcome, request_fully_sent, response_received, transmission_started,
                    request_bytes_sent, response_bytes, rpc_error_code, status, detail,
                    late, controller_lifetime, transport_lifetime, lifetime, finished_wall_ms
                ) VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)
                ON CONFLICT(candidate_admission_sequence, attempt_generation) DO UPDATE SET
                    started_ms = excluded.started_ms,
                    finished_ms = excluded.finished_ms,
                    outcome = excluded.outcome,
                    request_fully_sent = excluded.request_fully_sent,
                    response_received = excluded.response_received,
                    transmission_started = excluded.transmission_started,
                    request_bytes_sent = excluded.request_bytes_sent,
                    response_bytes = excluded.response_bytes,
                    rpc_error_code = excluded.rpc_error_code,
                    status = excluded.status,
                    detail = excluded.detail,
                    late = excluded.late,
                    controller_lifetime = excluded.controller_lifetime,
                    transport_lifetime = excluded.transport_lifetime,
                    lifetime = excluded.lifetime,
                    finished_wall_ms = excluded.finished_wall_ms;)",
                stmt, error, "prepare submission_outcome"))
            return critical(error);
        int idx = 1;
        bind_u64(stmt, idx++, a.candidate_admission_sequence);
        bind_u64(stmt, idx++, a.attempt_generation);
        bind_u64(stmt, idx++, a.started_ms);
        bind_u64(stmt, idx++, a.finished_ms);
        sqlite3_bind_int(stmt, idx++, static_cast<int>(a.outcome));
        sqlite3_bind_int(stmt, idx++, a.request_fully_sent ? 1 : 0);
        sqlite3_bind_int(stmt, idx++, a.response_received ? 1 : 0);
        sqlite3_bind_int(stmt, idx++, a.transmission_started ? 1 : 0);
        bind_u64(stmt, idx++, a.request_bytes_sent);
        bind_u64(stmt, idx++, a.response_bytes);
        sqlite3_bind_int64(stmt, idx++, a.rpc_error_code);
        bind_text(stmt, idx++, a.status);
        bind_text(stmt, idx++, a.detail);
        sqlite3_bind_int(stmt, idx++, a.late ? 1 : 0);
        bind_u64(stmt, idx++, a.controller_lifetime);
        bind_u64(stmt, idx++, a.transport_lifetime);
        bind_u64(stmt, idx++, a.lifetime);
        bind_u64(stmt, idx++, a.finished_wall_ms);
        const int rc = sqlite3_step(stmt);
        if (rc != SQLITE_DONE) return step_failure(db, rc, "step submission_outcome");
        if (CmdResult u = update_lifecycle_fields(a.candidate_admission_sequence, cmd.new_state,
                                                  cmd.confirmations, cmd.chain_height,
                                                  cmd.canonical, cmd.matured);
            !u.ok())
            return u;
        if (CmdResult v = verify_candidate_row(a.candidate_admission_sequence); !v.ok())
            return v;
        CmdResult res;
        res.d_attempts = exists ? 0 : 1;
        res.d_active_attempts = exists ? 0 : 1;
        return res;
    }

    CmdResult cmd_record_chain_evidence(const PersistenceCommand& cmd) {
        using WS = PersistenceWriteStatus;
        if (!cmd.chain_evidence)
            return rejected(WS::rejected_precondition, "record_chain_evidence: missing chain_evidence");
        const PersistedChainEvidence& e = *cmd.chain_evidence;
        const std::uint64_t seq = e.candidate_admission_sequence;
        std::string error;
        Hash32 hash{};
        std::uint64_t height = 0;
        std::uint64_t unlock = 0;
        bool archived = false;
        {
            Stmt stmt;
            if (!prepare(db,
                    "SELECT canonical_block_hash, height, miner_tx_unlock_time, archived "
                    "FROM candidates WHERE admission_sequence = ?;",
                    stmt, error, "prepare evidence candidate lookup"))
                return critical(error);
            bind_u64(stmt, 1, seq);
            if (sqlite3_step(stmt) != SQLITE_ROW)
                return rejected(WS::rejected_precondition,
                                "record_chain_evidence: candidate not found");
            if (!read_hash32(stmt, 0, "candidates.canonical_block_hash", hash, error) ||
                !read_u64(stmt, 1, "candidates.height", height, error) ||
                !read_u64(stmt, 2, "candidates.miner_tx_unlock_time", unlock, error) ||
                !read_bool(stmt, 3, "candidates.archived", archived, error))
                return critical("malformed candidate row: " + error);
        }
        if (const std::string why = check_chain_evidence_record(e, hash, height, unlock);
            !why.empty())
            return rejected(WS::rejected_precondition, "record_chain_evidence: " + why);
        if (e.state_after != cmd.new_state)
            return rejected(WS::rejected_precondition,
                            "record_chain_evidence: lifecycle state does not match evidence transition");
        std::uint64_t count = 0;
        {
            Stmt stmt;
            if (!prepare(db,
                    "SELECT COALESCE(MAX(evidence_index), 0) FROM chain_evidence "
                    "WHERE candidate_admission_sequence = ?;",
                    stmt, error, "prepare evidence index"))
                return critical(error);
            bind_u64(stmt, 1, seq);
            if (sqlite3_step(stmt) != SQLITE_ROW || !read_u64(stmt, 0, "max_index", count, error))
                return critical("evidence index query failed: " + error);
        }
        if (count >= config.max_chain_evidence_per_candidate)
            return rejected(WS::rejected_storage_bound,
                            "per-candidate chain evidence bound reached (" +
                                std::to_string(config.max_chain_evidence_per_candidate) + ")");
        if (archived) {
            // Archived reconciliation has its own bound: archive capacity
            // times the per-candidate evidence limit. It must not consume or
            // be refused by active evidence capacity.
            const std::uint64_t archived_limit =
                static_cast<std::uint64_t>(config.max_archived_candidates) *
                static_cast<std::uint64_t>(config.max_chain_evidence_per_candidate);
            const std::uint64_t archived_total =
                durable.evidence >= durable.active_evidence
                    ? durable.evidence - durable.active_evidence
                    : 0;
            if (archived_total >= archived_limit)
                return rejected(WS::rejected_storage_bound,
                                "archived chain evidence capacity reached (" +
                                    std::to_string(archived_limit) +
                                    "); raise --persistence-max-archived-candidates or "
                                    "--persistence-max-chain-evidence-per-candidate");
        } else if (durable.active_evidence >= config.max_total_chain_evidence) {
            return rejected(WS::rejected_storage_bound,
                            "total active chain evidence bound reached (" +
                                std::to_string(config.max_total_chain_evidence) +
                                "); retired evidence does not consume active capacity");
        }
        Stmt stmt;
        if (!prepare(db, R"(
                INSERT INTO chain_evidence (
                    candidate_admission_sequence, observed_ms, chain_height, top_hash,
                    candidate_hash, candidate_height, orphan_status, canonical,
                    confirmations, depth, unlock_time, matured, state_before,
                    state_after, event, observation, replacement_hash,
                    evidence_index, lifetime, observed_wall_ms
                ) VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?);)",
                stmt, error, "prepare chain_evidence"))
            return critical(error);
        int idx = 1;
        bind_u64(stmt, idx++, seq);
        bind_u64(stmt, idx++, e.observed_ms);
        bind_u64(stmt, idx++, e.chain_height);
        bind_hash32(stmt, idx++, e.top_hash);
        bind_hash32(stmt, idx++, e.candidate_hash);
        bind_u64(stmt, idx++, e.candidate_height);
        sqlite3_bind_int(stmt, idx++, e.orphan_status ? 1 : 0);
        sqlite3_bind_int(stmt, idx++, e.canonical ? 1 : 0);
        bind_u64(stmt, idx++, e.confirmations);
        bind_u64(stmt, idx++, e.depth);
        bind_u64(stmt, idx++, e.unlock_time);
        sqlite3_bind_int(stmt, idx++, e.matured ? 1 : 0);
        sqlite3_bind_int(stmt, idx++, static_cast<int>(e.state_before));
        sqlite3_bind_int(stmt, idx++, static_cast<int>(e.state_after));
        bind_text(stmt, idx++, e.event);
        sqlite3_bind_int(stmt, idx++, static_cast<int>(e.observation));
        bind_hash32(stmt, idx++, e.replacement_hash);
        bind_u64(stmt, idx++, count + 1);
        bind_u64(stmt, idx++, lifetime_seq.load(std::memory_order_acquire));
        bind_u64(stmt, idx++, wall_now_ms());
        const int rc = sqlite3_step(stmt);
        if (rc != SQLITE_DONE) return step_failure(db, rc, "step chain_evidence");
        if (CmdResult u = update_lifecycle_fields(seq, cmd.new_state, cmd.confirmations,
                                                  cmd.chain_height, cmd.canonical,
                                                  cmd.matured);
            !u.ok())
            return u;
        if (CmdResult v = verify_candidate_row(seq); !v.ok()) return v;
        CmdResult res;
        res.d_evidence = 1;
        if (!archived) res.d_active_evidence = 1;
        return res;
    }

    CmdResult cmd_update_candidate_lifecycle(const PersistenceCommand& cmd) {
        if (cmd.expected_state) {
            Stmt stmt;
            std::string error;
            if (!prepare(db, "SELECT lifecycle_state FROM candidates WHERE admission_sequence = ?;",
                         stmt, error, "prepare lifecycle precondition"))
                return critical(error);
            bind_u64(stmt, 1, cmd.candidate_admission_sequence);
            int state = 0;
            if (sqlite3_step(stmt) != SQLITE_ROW ||
                !read_enum(stmt, 0, "candidates.lifecycle_state", 0, 14, state, error))
                return rejected(PersistenceWriteStatus::rejected_precondition,
                                "lifecycle precondition: candidate missing");
            if (static_cast<BlockState>(state) != *cmd.expected_state)
                return rejected(PersistenceWriteStatus::rejected_precondition,
                                "lifecycle precondition: durable state differs");
        }
        if (CmdResult u = update_lifecycle_fields(cmd.candidate_admission_sequence,
                                                  cmd.new_state, cmd.confirmations,
                                                  cmd.chain_height, cmd.canonical,
                                                  cmd.matured);
            !u.ok())
            return u;
        return verify_candidate_row(cmd.candidate_admission_sequence);
    }

    CmdResult cmd_archive_candidate(const PersistenceCommand& cmd) {
        MP_CRASH_BOUNDARY("before_archive_commit");
        using WS = PersistenceWriteStatus;
        const std::uint64_t seq = cmd.candidate_admission_sequence;
        std::string error;
        int state_raw = 0;
        bool archived = false;
        Hash32 template_digest{};
        Hash32 canonical{};
        std::uint64_t height = 0;
        std::uint64_t nonce8 = 0;
        std::uint64_t intentions = 0;
        std::uint64_t attempts = 0;
        std::uint64_t evidence = 0;
        {
            Stmt stmt;
            if (!prepare(db,
                    "SELECT lifecycle_state, archived, template_content_digest, "
                    "canonical_block_hash, height, nonce8, "
                    "(SELECT COUNT(*) FROM submission_intentions WHERE candidate_admission_sequence = ?1), "
                    "(SELECT COUNT(*) FROM submission_attempts WHERE candidate_admission_sequence = ?1), "
                    "(SELECT COUNT(*) FROM chain_evidence WHERE candidate_admission_sequence = ?1) "
                    "FROM candidates WHERE admission_sequence = ?1;",
                    stmt, error, "prepare archive lookup"))
                return critical(error);
            bind_u64(stmt, 1, seq);
            if (sqlite3_step(stmt) != SQLITE_ROW)
                return rejected(WS::rejected_precondition, "archive: candidate not found");
            if (!read_enum(stmt, 0, "candidates.lifecycle_state", 0, 14, state_raw, error) ||
                !read_bool(stmt, 1, "candidates.archived", archived, error) ||
                !read_hash32(stmt, 2, "candidates.template_content_digest", template_digest, error) ||
                !read_hash32(stmt, 3, "candidates.canonical_block_hash", canonical, error) ||
                !read_u64(stmt, 4, "candidates.height", height, error) ||
                !read_bits64(stmt, 5, "candidates.nonce8", nonce8, error) ||
                !read_u64(stmt, 6, "intention_count", intentions, error) ||
                !read_u64(stmt, 7, "attempt_count", attempts, error) ||
                !read_u64(stmt, 8, "evidence_count", evidence, error))
                return critical("malformed candidate row: " + error);
        }
        const auto state = static_cast<BlockState>(state_raw);
        if (archived) return rejected(WS::rejected_precondition, "archive: already archived");
        if (cmd.expected_state && *cmd.expected_state != state)
            return rejected(WS::rejected_precondition, "archive: durable state differs from expected");
        const bool allowed = intentions != 0 ? state_archivable_with_intention(state)
                                             : state_archivable_without_intention(state);
        if (!allowed)
            return rejected(WS::rejected_precondition,
                            "archive: state " + std::string(describe(state)) +
                                " is unresolved or not archivable");
        if (!valid_archive_reason(cmd.archive_reason))
            return rejected(WS::rejected_precondition, "archive: invalid archive reason");
        // Canonical identity is retired into a compact tombstone in the same
        // transaction. Tombstones are a separate lifetime capacity: fail
        // closed with an explicit diagnostic rather than losing duplicate
        // protection.
        {
            Stmt stmt;
            if (!prepare(db,
                    "SELECT COUNT(*) FROM candidate_tombstones WHERE canonical_block_hash = ?;",
                    stmt, error, "prepare tombstone lookup"))
                return critical(error);
            bind_hash32(stmt, 1, canonical);
            std::uint64_t existing = 0;
            if (sqlite3_step(stmt) != SQLITE_ROW ||
                !read_u64(stmt, 0, "tombstone_count", existing, error))
                return critical("tombstone lookup failed: " + error);
            if (existing == 0 && durable.tombstones >= config.max_candidate_tombstones)
                return rejected(WS::rejected_storage_bound,
                                "candidate tombstone capacity reached (" +
                                    std::to_string(config.max_candidate_tombstones) +
                                    "); archival would lose durable duplicate protection. "
                                    "Raise --persistence-max-candidate-tombstones; never "
                                    "delete tombstones or reset nonce state.");
        }
        {
            Stmt stmt;
            if (!prepare(db,
                    "INSERT INTO candidate_tombstones "
                    "(canonical_block_hash, admission_sequence, height, nonce8, epoch, "
                    " retired_ms, reason) VALUES (?, ?, ?, ?, ?, ?, ?);",
                    stmt, error, "prepare tombstone insert"))
                return critical(error);
            bind_hash32(stmt, 1, canonical);
            bind_u64(stmt, 2, seq);
            bind_u64(stmt, 3, height);
            bind_u64(stmt, 4, nonce8);
            bind_u64(stmt, 5, nonce8_epoch(nonce8));
            bind_u64(stmt, 6, wall_now_ms());
            bind_text(stmt, 7, cmd.archive_reason);
            const int rc = sqlite3_step(stmt);
            if (rc != SQLITE_DONE) return step_failure(db, rc, "step tombstone insert");
        }
        const std::int64_t tombstone_added = sqlite3_changes(db);
        {
            Stmt stmt;
            if (!prepare(db,
                    "UPDATE candidates SET archived = 1, archive_reason = ?, archived_lifetime = ?, "
                    "pre_pow = X'', serialized_block = X'', hashing_blob = X'' "
                    "WHERE admission_sequence = ? AND archived = 0;",
                    stmt, error, "prepare archive update"))
                return critical(error);
            bind_text(stmt, 1, cmd.archive_reason);
            bind_u64(stmt, 2, lifetime_seq.load(std::memory_order_acquire));
            bind_u64(stmt, 3, seq);
            const int rc = sqlite3_step(stmt);
            if (rc != SQLITE_DONE) return step_failure(db, rc, "step archive update");
            if (sqlite3_changes(db) != 1)
                return rejected(WS::rejected_precondition, "archive: row changed concurrently");
        }
        std::int64_t templates_removed = 0;
        {
            Stmt stmt;
            if (!prepare(db,
                    "DELETE FROM templates WHERE content_digest = ?1 AND NOT EXISTS ("
                    "SELECT 1 FROM candidates WHERE template_content_digest = ?1 AND archived = 0);",
                    stmt, error, "prepare template compaction"))
                return critical(error);
            bind_hash32(stmt, 1, template_digest);
            const int rc = sqlite3_step(stmt);
            if (rc != SQLITE_DONE) return step_failure(db, rc, "step template compaction");
            templates_removed = sqlite3_changes(db);
        }
        // The newly archived row must survive its own retention transaction:
        // verify it before selecting any prune victim, and never select this
        // admission sequence as a victim. Candidate 2 may retire before
        // candidate 1; when candidate 1 later retires it must prune the older
        // archived row (2), not itself.
        if (CmdResult v = verify_candidate_row(seq); !v.ok()) return v;
        std::int64_t pruned_candidates = 0;
        std::int64_t pruned_attempts = 0;
        std::int64_t pruned_evidence = 0;
        std::int64_t pruned_intentions = 0;
        std::vector<std::uint64_t> pruned_sequences;
        std::uint64_t archived_count = 0;
        if (!count_query("SELECT COUNT(*) FROM candidates WHERE archived = 1;", archived_count,
                         error))
            return critical(error);
        while (archived_count > config.max_archived_candidates) {
            std::uint64_t victim = 0;
            {
                Stmt stmt;
                // MP-011A-R2: canonical confirmed-immature archived rows are
                // protected reconciliation records. Never prune them to make
                // room; fail closed with an explicit operator diagnostic when
                // only protected rows remain.
                if (!prepare(db,
                        "SELECT admission_sequence FROM candidates WHERE archived = 1 "
                        "AND admission_sequence <> ? AND lifecycle_state <> ? "
                        "ORDER BY admission_sequence ASC LIMIT 1;",
                        stmt, error, "prepare archive prune lookup"))
                    return critical(error);
                bind_u64(stmt, 1, seq);
                sqlite3_bind_int(stmt, 2, static_cast<int>(BlockState::confirmed));
                if (sqlite3_step(stmt) != SQLITE_ROW) {
                    std::uint64_t protected_archived = 0;
                    {
                        Stmt count_stmt;
                        if (!prepare(db,
                                "SELECT COUNT(*) FROM candidates WHERE archived = 1 "
                                "AND lifecycle_state = ?;",
                                count_stmt, error, "prepare protected archive count"))
                            return critical(error);
                        sqlite3_bind_int(count_stmt, 1,
                                         static_cast<int>(BlockState::confirmed));
                        if (sqlite3_step(count_stmt) != SQLITE_ROW ||
                            !read_u64(count_stmt, 0, "protected_archived",
                                      protected_archived, error))
                            return critical("protected archive count failed: " + error);
                    }
                    return rejected(
                        WS::rejected_storage_bound,
                        "protected confirmed-immature archive capacity exhausted (" +
                            std::to_string(protected_archived) +
                            " protected archived rows, " +
                            std::to_string(archived_count) + " total, limit " +
                            std::to_string(config.max_archived_candidates) +
                            "); refusing to prune immature confirmed candidates. "
                            "Raise --persistence-max-archived-candidates or wait for "
                            "maturity/reorganization; never delete tombstones or reset "
                            "nonce state.");
                }
                if (!read_u64(stmt, 0, "admission_sequence", victim, error))
                    return critical("archive prune: " + error);
                if (victim == seq)
                    return critical("archive prune: refusing to prune the newly archived row");
            }
            auto delete_children = [&](const char* table, std::int64_t& delta) -> bool {
                Stmt stmt;
                const std::string sql = std::string("DELETE FROM ") + table +
                                        " WHERE candidate_admission_sequence = ?;";
                if (!prepare(db, sql.c_str(), stmt, error, "prepare archive prune children"))
                    return false;
                bind_u64(stmt, 1, victim);
                const int rc = sqlite3_step(stmt);
                if (rc != SQLITE_DONE) {
                    error = format_error(db, rc, "step archive prune children");
                    return false;
                }
                delta += sqlite3_changes(db);
                return true;
            };
            if (!delete_children("chain_evidence", pruned_evidence) ||
                !delete_children("submission_attempts", pruned_attempts) ||
                !delete_children("submission_intentions", pruned_intentions))
                return critical("archive prune failed: " + error);
            {
                Stmt stmt;
                if (!prepare(db,
                        "DELETE FROM candidates WHERE admission_sequence = ? AND archived = 1;",
                        stmt, error, "prepare archive prune candidate"))
                    return critical(error);
                bind_u64(stmt, 1, victim);
                const int rc = sqlite3_step(stmt);
                if (rc != SQLITE_DONE) return step_failure(db, rc, "step archive prune candidate");
                if (sqlite3_changes(db) != 1)
                    return rejected(WS::rejected_precondition,
                                    "archive prune: archived row changed concurrently");
            }
            ++pruned_candidates;
            pruned_sequences.push_back(victim);
            --archived_count;
        }
        CmdResult res;
        res.d_hot = -1;
        res.d_archived = 1 - pruned_candidates;
        res.d_tombstones = tombstone_added;
        res.d_templates = -templates_removed;
        res.d_active_intentions = -static_cast<std::int64_t>(intentions);
        res.d_active_attempts = -static_cast<std::int64_t>(attempts);
        res.d_active_evidence = -static_cast<std::int64_t>(evidence);
        res.d_candidates = -pruned_candidates;
        res.d_attempts = -pruned_attempts;
        res.d_evidence = -pruned_evidence;
        res.d_intentions = -pruned_intentions;
        res.pruned_archived_sequences = std::move(pruned_sequences);
        return res;
    }

    CmdResult cmd_reserve_nonce_epoch(const PersistenceCommand& cmd) {
        MP_CRASH_BOUNDARY("before_epoch_reservation_commit");
        using WS = PersistenceWriteStatus;
        const std::uint32_t current = current_epoch.load(std::memory_order_acquire);
        if (cmd.first_sequence == 0)
            return rejected(WS::rejected_precondition, "reserve_nonce_epoch: first_sequence must be >= 1");
        if (cmd.new_epoch <= current || cmd.new_epoch > MAX_PERSISTENT_NONCE_EPOCH)
            return rejected(WS::rejected_precondition,
                            "reserve_nonce_epoch: the nonce namespace only advances (current " +
                                std::to_string(current) + ", requested " +
                                std::to_string(cmd.new_epoch) + ")");
        Stmt stmt;
        std::string error;
        if (!prepare(db,
                "UPDATE nonce_epoch SET epoch = ?, next_sequence = ?, allocated_count = 0, "
                "reserved_at_ms = ?, process_start_ms = ? WHERE key = 'current' AND epoch = ?;",
                stmt, error, "prepare reserve_epoch"))
            return critical(error);
        bind_u64(stmt, 1, cmd.new_epoch);
        bind_u64(stmt, 2, cmd.first_sequence);
        bind_u64(stmt, 3, steady_now_ms());
        bind_u64(stmt, 4, process_start_wall_ms);
        bind_u64(stmt, 5, current);
        const int rc = sqlite3_step(stmt);
        if (rc != SQLITE_DONE) return step_failure(db, rc, "step reserve_epoch");
        if (sqlite3_changes(db) != 1)
            return critical("reserve_nonce_epoch: durable allocation row missing or diverged");
        return CmdResult{};
    }

    CmdResult cmd_record_storage_saturation(const PersistenceCommand& cmd) {
        Stmt stmt;
        std::string error;
        if (!prepare(db,
                "UPDATE safety_state SET storage_saturated = ?, storage_saturation_reason = ?, "
                "observed_ms = ? WHERE id = 1;",
                stmt, error, "prepare record_storage_saturation"))
            return critical(error);
        std::string reason = cmd.storage_saturation_reason;
        if (reason.size() > 1024) reason.resize(1024);
        sqlite3_bind_int(stmt, 1, cmd.storage_saturated ? 1 : 0);
        bind_text(stmt, 2, reason);
        bind_u64(stmt, 3, wall_now_ms());
        const int rc = sqlite3_step(stmt);
        if (rc != SQLITE_DONE) return step_failure(db, rc, "step record_storage_saturation");
        if (sqlite3_changes(db) != 1)
            return critical("record_storage_saturation: safety state row missing");
        return CmdResult{};
    }

    bool cmd_checkpoint(std::string& error) {
        const int rc = sqlite3_wal_checkpoint_v2(db, nullptr, SQLITE_CHECKPOINT_PASSIVE,
                                                 nullptr, nullptr);
        if (rc == SQLITE_OK || is_busy(rc)) return true;
        error = "wal_checkpoint failed: " + std::string(sqlite3_errmsg(db));
        return false;
    }

    bool cmd_integrity_check(std::string& error) {
        Stmt stmt;
        if (!prepare(db, "PRAGMA integrity_check;", stmt, error, "prepare integrity_check"))
            return false;
        const int rc = sqlite3_step(stmt);
        bool ok = false;
        if (rc == SQLITE_ROW && sqlite3_column_type(stmt, 0) == SQLITE_TEXT) {
            const char* result = reinterpret_cast<const char*>(sqlite3_column_text(stmt, 0));
            ok = result != nullptr && std::strcmp(result, "ok") == 0 &&
                 sqlite3_step(stmt) == SQLITE_DONE;
            if (!ok) error = result ? result : "integrity check failed";
        } else {
            error = "integrity_check: no result";
        }
        std::lock_guard<std::mutex> lock(metrics_mutex);
        metrics.last_integrity_check_ok = ok;
        return ok;
    }

    // ------------------------------------------------------------------
    // Recovery: loading (all reads happen inside the recovery transaction)
    // ------------------------------------------------------------------

    bool query_app_tables(std::set<std::string>& tables, std::string& error, int* rc_out) {
        Stmt stmt;
        if (!prepare(db,
                "SELECT name FROM sqlite_schema WHERE type='table' AND name NOT LIKE 'sqlite_%';",
                stmt, error, "prepare table listing", rc_out))
            return false;
        int rc = SQLITE_OK;
        while ((rc = sqlite3_step(stmt)) == SQLITE_ROW) {
            std::string name;
            if (!read_text(stmt, 0, "sqlite_schema.name", name, error, 256)) return false;
            tables.insert(std::move(name));
        }
        if (rc_out) *rc_out = rc;
        if (rc != SQLITE_DONE) {
            error = format_error(db, rc, "step table listing");
            return false;
        }
        return true;
    }

    struct TombstoneSequenceIndex {
        bool exists = false;
        bool unique = false;
        bool partial = false;
        bool sole_admission_sequence = false;
    };

    bool query_tombstone_sequence_index(TombstoneSequenceIndex& out,
                                        std::string& error) {
        out = TombstoneSequenceIndex{};
        Stmt stmt;
        if (!prepare(db, "PRAGMA index_list('candidate_tombstones');", stmt, error,
                     "prepare index_list"))
            return false;
        int rc = SQLITE_OK;
        while ((rc = sqlite3_step(stmt)) == SQLITE_ROW) {
            std::string name;
            bool is_unique = false;
            bool is_partial = false;
            if (!read_text(stmt, 1, "index_list.name", name, error, 256) ||
                !read_bool(stmt, 2, "index_list.unique", is_unique, error) ||
                !read_bool(stmt, 4, "index_list.partial", is_partial, error))
                return false;
            if (name == "idx_candidate_tombstones_sequence") {
                out.exists = true;
                out.unique = is_unique;
                out.partial = is_partial;
            }
        }
        if (rc != SQLITE_DONE) {
            error = format_error(db, rc, "step index_list");
            return false;
        }
        if (!out.exists) return true;

        Stmt xinfo;
        if (!prepare(db,
                     "PRAGMA index_xinfo('idx_candidate_tombstones_sequence');",
                     xinfo, error, "prepare index_xinfo"))
            return false;
        std::size_t key_columns = 0;
        bool sole_matches = true;
        rc = SQLITE_OK;
        while ((rc = sqlite3_step(xinfo)) == SQLITE_ROW) {
            bool key = false;
            if (!read_bool(xinfo, 5, "index_xinfo.key", key, error)) return false;
            if (!key) continue;
            ++key_columns;
            if (sqlite3_column_type(xinfo, 2) != SQLITE_TEXT) {
                sole_matches = false;
                continue;
            }
            std::string column;
            if (!read_text(xinfo, 2, "index_xinfo.name", column, error, 256))
                return false;
            if (column != "admission_sequence") sole_matches = false;
        }
        if (rc != SQLITE_DONE) {
            error = format_error(db, rc, "step index_xinfo");
            return false;
        }
        out.sole_admission_sequence = key_columns == 1 && sole_matches;
        return true;
    }

    bool query_schema_version(int& version, bool& exists, std::string& error) {
        version = 0;
        exists = false;
        Stmt stmt;
        if (!prepare(db, "SELECT value FROM metadata WHERE key = 'schema_version';", stmt,
                     error, "prepare schema version query"))
            return false;
        const int rc = sqlite3_step(stmt);
        if (rc == SQLITE_ROW) {
            std::string text;
            if (!read_text(stmt, 0, "metadata.schema_version", text, error, 32)) return false;
            const auto parsed = parse_uint32_decimal(text);
            if (!parsed || format_uint128_decimal(UInt128::from_u64(parsed.value)) != text) {
                error = "metadata.schema_version is not a canonical integer: " + text;
                return false;
            }
            version = static_cast<int>(parsed.value);
            exists = true;
            if (sqlite3_step(stmt) != SQLITE_DONE) {
                error = "metadata has multiple schema_version rows";
                return false;
            }
        } else if (rc != SQLITE_DONE) {
            error = format_error(db, rc, "step schema version query");
            return false;
        }
        return true;
    }

    bool query_metadata_text(const char* key, std::string& out, bool& exists,
                             std::string& error) {
        out.clear();
        exists = false;
        Stmt stmt;
        if (!prepare(db, "SELECT value FROM metadata WHERE key = ?;", stmt,
                     error, "prepare metadata query"))
            return false;
        bind_text(stmt, 1, key);
        const int rc = sqlite3_step(stmt);
        if (rc == SQLITE_ROW) {
            if (!read_text(stmt, 0, "metadata.value", out, error, 256)) return false;
            exists = true;
            if (sqlite3_step(stmt) != SQLITE_DONE) {
                error = std::string("metadata has multiple rows for key: ") + key;
                return false;
            }
        } else if (rc != SQLITE_DONE) {
            error = format_error(db, rc, "step metadata query");
            return false;
        }
        return true;
    }

    bool write_metadata_text(const char* key, std::string_view value,
                             std::string& error, int& rc_out) {
        Stmt stmt;
        if (!prepare(db,
                "INSERT INTO metadata (key, value) VALUES (?, ?) "
                "ON CONFLICT(key) DO UPDATE SET value = excluded.value;",
                stmt, error, "prepare metadata write", &rc_out))
            return false;
        bind_text(stmt, 1, key);
        bind_text(stmt, 2, std::string(value));
        const int rc = sqlite3_step(stmt);
        rc_out = rc;
        if (rc != SQLITE_DONE) {
            error = format_error(db, rc, "step metadata write");
            return false;
        }
        return true;
    }

    bool count_query(const char* sql, std::uint64_t& out, std::string& error) {
        Stmt stmt;
        if (!prepare(db, sql, stmt, error, "prepare count")) return false;
        if (sqlite3_step(stmt) != SQLITE_ROW) {
            error = std::string("count query returned no row: ") + sql;
            return false;
        }
        if (sqlite3_column_type(stmt, 0) == SQLITE_NULL) {
            out = 0;
            return true;
        }
        return read_u64(stmt, 0, sql, out, error);
    }

    bool load_nonce_row(PersistedNonceEpoch& out, std::string& error) {
        std::uint64_t rows = 0;
        if (!count_query("SELECT COUNT(*) FROM nonce_epoch;", rows, error)) return false;
        if (rows == 0) {
            error = "committed initialized database is missing its nonce allocation state (nonce_epoch row absent)";
            return false;
        }
        if (rows != 1) {
            error = "corrupted nonce allocation state: unexpected nonce_epoch rows";
            return false;
        }
        Stmt stmt;
        if (!prepare(db,
                "SELECT epoch, next_sequence, allocated_count, reserved_at_ms, process_start_ms, "
                "lifetime_seq FROM nonce_epoch WHERE key = 'current';",
                stmt, error, "prepare nonce_epoch query"))
            return false;
        if (sqlite3_step(stmt) != SQLITE_ROW) {
            error = "committed initialized database is missing its nonce allocation state (nonce_epoch 'current' row absent)";
            return false;
        }
        PersistedNonceEpoch n;
        if (!read_u32(stmt, 0, "nonce_epoch.epoch", n.epoch, error) ||
            !read_u32(stmt, 1, "nonce_epoch.next_sequence", n.next_sequence, error) ||
            !read_u64(stmt, 2, "nonce_epoch.allocated_count", n.allocated_count, error) ||
            !read_u64(stmt, 3, "nonce_epoch.reserved_at_ms", n.reserved_at_ms, error) ||
            !read_u64(stmt, 4, "nonce_epoch.process_start_ms", n.process_start_ms, error) ||
            !read_u64(stmt, 5, "nonce_epoch.lifetime_seq", n.lifetime_seq, error)) {
            error = "corrupted nonce allocation state: " + error;
            return false;
        }
        if (n.next_sequence == 0) {
            error = "corrupted nonce allocation state: next_sequence must be in [1, 2^32-1]";
            return false;
        }
        out = n;
        return true;
    }

    bool load_safety_state(bool& saturated, std::string& reason, std::string& error) {
        std::uint64_t rows = 0;
        if (!count_query("SELECT COUNT(*) FROM safety_state;", rows, error)) return false;
        if (rows != 1) {
            error = "committed initialized database is missing safety_state row";
            return false;
        }
        Stmt stmt;
        if (!prepare(db,
                "SELECT storage_saturated, storage_saturation_reason, observed_ms "
                "FROM safety_state WHERE id = 1;",
                stmt, error, "prepare safety_state query"))
            return false;
        if (sqlite3_step(stmt) != SQLITE_ROW) {
            error = "committed initialized database is missing safety_state row";
            return false;
        }
        std::uint64_t observed = 0;
        if (!read_bool(stmt, 0, "safety_state.storage_saturated", saturated, error) ||
            !read_text(stmt, 1, "safety_state.storage_saturation_reason", reason, error, 4096) ||
            !read_u64(stmt, 2, "safety_state.observed_ms", observed, error)) {
            error = "corrupted safety state: " + error;
            return false;
        }
        return true;
    }

    // Durable counts and bound verification (read-only).
    bool load_counts(RecoveryResult& result, RecoveryStatus& status, std::string& error) {
        PersistenceCounters c;
        std::uint64_t intentions = 0;
        std::uint64_t active_intentions = 0;
        std::uint64_t active_attempts = 0;
        std::uint64_t active_evidence = 0;
        std::uint64_t max_seq = 0;
        std::uint64_t max_evidence_per = 0;
        std::uint64_t max_attempts_per = 0;
        if (!count_query("SELECT COUNT(*) FROM candidates;", c.candidates, error) ||
            !count_query("SELECT COUNT(*) FROM candidates WHERE archived = 0;", c.hot_candidates, error) ||
            !count_query("SELECT COUNT(*) FROM candidate_tombstones;", c.tombstones, error) ||
            !count_query("SELECT COUNT(*) FROM templates;", c.templates, error) ||
            !count_query("SELECT COUNT(*) FROM submission_attempts;", c.attempts, error) ||
            !count_query("SELECT COUNT(*) FROM submission_attempts a JOIN candidates c "
                         "ON c.admission_sequence = a.candidate_admission_sequence "
                         "WHERE c.archived = 0;", active_attempts, error) ||
            !count_query("SELECT COUNT(*) FROM chain_evidence;", c.evidence, error) ||
            !count_query("SELECT COUNT(*) FROM chain_evidence e JOIN candidates c "
                         "ON c.admission_sequence = e.candidate_admission_sequence "
                         "WHERE c.archived = 0;", active_evidence, error) ||
            !count_query("SELECT COUNT(*) FROM submission_intentions;", intentions, error) ||
            !count_query("SELECT COUNT(*) FROM submission_intentions i JOIN candidates c "
                         "ON c.admission_sequence = i.candidate_admission_sequence "
                         "WHERE c.archived = 0;", active_intentions, error) ||
            !count_query("SELECT MAX(v) FROM ("
                         "SELECT (SELECT MAX(admission_sequence) FROM candidates) AS v "
                         "UNION ALL SELECT (SELECT MAX(admission_sequence) FROM candidate_tombstones));",
                         max_seq, error) ||
            !count_query("SELECT MAX(n) FROM (SELECT COUNT(*) AS n FROM chain_evidence "
                         "GROUP BY candidate_admission_sequence);", max_evidence_per, error) ||
            !count_query("SELECT MAX(n) FROM (SELECT COUNT(*) AS n FROM submission_attempts "
                         "GROUP BY candidate_admission_sequence);", max_attempts_per, error)) {
            status = RecoveryStatus::database_corrupt;
            return false;
        }
        c.archived_candidates = c.candidates - c.hot_candidates;
        c.active_attempts = active_attempts;
        c.active_evidence = active_evidence;
        const std::uint64_t archived_evidence =
            c.evidence >= active_evidence ? c.evidence - active_evidence : 0;
        const std::uint64_t archived_evidence_limit =
            static_cast<std::uint64_t>(config.max_archived_candidates) *
            static_cast<std::uint64_t>(config.max_chain_evidence_per_candidate);
        c.page_count = query_page_count();
        result.durable_counts = c;
        result.max_admission_sequence = max_seq;
        durable_intentions = intentions;
        durable_active_intentions = active_intentions;
        struct Bound {
            const char* name;
            std::uint64_t value;
            std::uint64_t limit;
        };
        const Bound bounds[] = {
            {"active candidates", c.hot_candidates, effective_max_candidates()},
            {"archived candidates", c.archived_candidates, config.max_archived_candidates},
            {"candidate tombstones", c.tombstones, config.max_candidate_tombstones},
            {"templates", c.templates, config.max_templates},
            {"active submission attempts", active_attempts, config.max_total_submission_attempts},
            {"active chain evidence", active_evidence, config.max_total_chain_evidence},
            {"archived chain evidence", archived_evidence, archived_evidence_limit},
            {"active submission intentions", active_intentions,
             config.max_total_submission_attempts},
            {"chain_evidence_per_candidate", max_evidence_per, config.max_chain_evidence_per_candidate},
            {"submission_attempts_per_candidate", max_attempts_per,
             config.max_submission_attempts_per_candidate},
        };
        for (const auto& b : bounds) {
            if (b.value > b.limit) {
                status = RecoveryStatus::storage_bound_exceeded;
                error = std::string("durable ") + b.name + " count " + std::to_string(b.value) +
                        " exceeds the configured bound " + std::to_string(b.limit) +
                        "; the database was not modified. Restore (raise) the bound to recover; "
                        "never delete the database or reset nonce state.";
                return false;
            }
        }
        // Referential integrity (dangling evidence/intention/attempt rows).
        {
            Stmt stmt;
            if (!prepare(db, "PRAGMA foreign_key_check;", stmt, error, "prepare foreign_key_check")) {
                status = RecoveryStatus::database_corrupt;
                return false;
            }
            const int rc = sqlite3_step(stmt);
            if (rc == SQLITE_ROW) {
                status = RecoveryStatus::database_corrupt;
                error = "persisted rows reference missing candidate records (foreign_key_check)";
                return false;
            }
            if (rc != SQLITE_DONE) {
                status = RecoveryStatus::database_corrupt;
                error = format_error(db, rc, "foreign_key_check");
                return false;
            }
        }
        // Durable evidence order: per candidate the evidence_index values are
        // exactly 1..n (hot and archived candidates).
        std::uint64_t bad_groups = 0;
        if (!count_query("SELECT COUNT(*) FROM (SELECT COUNT(*) AS n, MIN(evidence_index) AS lo, "
                         "MAX(evidence_index) AS hi FROM chain_evidence "
                         "GROUP BY candidate_admission_sequence) WHERE lo <> 1 OR hi <> n;",
                         bad_groups, error)) {
            status = RecoveryStatus::database_corrupt;
            return false;
        }
        if (bad_groups != 0) {
            status = RecoveryStatus::database_corrupt;
            error = "durable chain evidence order (evidence_index) is not contiguous for " +
                    std::to_string(bad_groups) + " candidate(s)";
            return false;
        }
        return true;
    }

    bool load_hot_rows(RecoveryResult& result, std::string& error) {
        // Templates referenced by hot (non-archived) candidates.
        {
            Stmt stmt;
            if (!prepare(db,
                    "SELECT content_digest, template_id, height, previous_hash, "
                    "network_difficulty, pre_pow_prefix, original_blob, hashing_blob, "
                    "header_major_version, header_minor_version, header_timestamp, "
                    "header_previous_hash, header_nonce8, header_search_nonce, "
                    "header_proof, coinbase_height, miner_tx_unlock_time, miner_tx, "
                    "miner_tx_hash, transaction_count, tx_hashes_blob, "
                    "transaction_tree_root FROM templates WHERE content_digest IN "
                    "(SELECT template_content_digest FROM candidates WHERE archived = 0) "
                    "ORDER BY content_digest;",
                    stmt, error, "prepare templates query"))
                return false;
            int rc = SQLITE_OK;
            while ((rc = sqlite3_step(stmt)) == SQLITE_ROW) {
                PersistedTemplate pt;
                int major = 0, minor = 0;
                std::uint32_t search_nonce = 0;
                std::uint64_t transaction_count = 0;
                Bytes packed_hashes;
                std::string e;
                bool ok =
                    read_hash32(stmt, 0, "templates.content_digest", pt.content_digest, e) &&
                    read_text(stmt, 1, "templates.template_id", pt.template_id, e, 256) &&
                    read_u64(stmt, 2, "templates.height", pt.height, e) &&
                    read_hash32(stmt, 3, "templates.previous_hash", pt.previous_hash, e) &&
                    read_uint128(stmt, 4, "templates.network_difficulty", pt.network_difficulty, e) &&
                    read_blob(stmt, 5, "templates.pre_pow_prefix", pt.pre_pow_prefix, e, max_pre_pow_prefix_bytes) &&
                    read_blob(stmt, 6, "templates.original_blob", pt.original_blob, e, max_block_template_bytes) &&
                    read_blob(stmt, 7, "templates.hashing_blob", pt.hashing_blob, e, max_pre_pow_bytes) &&
                    read_enum(stmt, 8, "templates.header_major_version", 0, 255, major, e) &&
                    read_enum(stmt, 9, "templates.header_minor_version", 0, 255, minor, e) &&
                    read_u64(stmt, 10, "templates.header_timestamp", pt.header.timestamp, e) &&
                    read_hash32(stmt, 11, "templates.header_previous_hash", pt.header.previous_hash, e) &&
                    read_bits64(stmt, 12, "templates.header_nonce8", pt.header.nonce8, e) &&
                    read_u32(stmt, 13, "templates.header_search_nonce", search_nonce, e) &&
                    read_proof(stmt, 14, "templates.header_proof", pt.header.proof, e) &&
                    read_u64(stmt, 15, "templates.coinbase_height", pt.coinbase_height, e) &&
                    read_u64(stmt, 16, "templates.miner_tx_unlock_time", pt.miner_tx_unlock_time, e) &&
                    read_blob(stmt, 17, "templates.miner_tx", pt.miner_tx, e, max_block_template_bytes) &&
                    read_hash32(stmt, 18, "templates.miner_tx_hash", pt.miner_tx_hash, e) &&
                    read_u64(stmt, 19, "templates.transaction_count", transaction_count, e) &&
                    read_blob(stmt, 20, "templates.tx_hashes_blob", packed_hashes, e, 4 * 1024 * 1024) &&
                    read_hash32(stmt, 21, "templates.transaction_tree_root", pt.transaction_tree_root, e);
                if (ok) {
                    pt.header.major_version = static_cast<std::uint8_t>(major);
                    pt.header.minor_version = static_cast<std::uint8_t>(minor);
                    pt.header.search_nonce = search_nonce;
                    ok = unpack_tx_hashes(packed_hashes, transaction_count, pt.tx_hashes, e);
                }
                if (!ok) {
                    error = "malformed persisted template record: " + e;
                    return false;
                }
                result.recovered_templates.push_back(std::move(pt));
            }
            if (rc != SQLITE_DONE) {
                error = format_error(db, rc, "step templates query");
                return false;
            }
        }
        // Hot candidates.
        {
            Stmt stmt;
            if (!prepare(db,
                    "SELECT admission_sequence, canonical_block_hash, pow_hash, cycle_digest, "
                    "height, previous_hash, template_id, template_content_digest, nonce8, "
                    "search_nonce, proof, share_difficulty, network_difficulty, pre_pow, "
                    "serialized_block, hashing_blob, miner_tx_unlock_time, session, "
                    "job_generation, wire_id_numeric, wire_id_text, admission_parent_class, "
                    "authority_generation, daemon_generation, admitted_ms, lifecycle_state, "
                    "submission_attempts, confirmations, chain_height, canonical, matured, "
                    "eligibility_failed, last_eligibility_failure, last_observation, "
                    "admitted_lifetime, admitted_wall_ms "
                    "FROM candidates WHERE archived = 0 ORDER BY admission_sequence;",
                    stmt, error, "prepare candidates query"))
                return false;
            int rc = SQLITE_OK;
            while ((rc = sqlite3_step(stmt)) == SQLITE_ROW) {
                PersistedCandidate pc;
                int parent_class = 0, lifecycle = 0, observation = 0;
                std::string e;
                bool ok =
                    read_u64(stmt, 0, "candidates.admission_sequence", pc.admission_sequence, e) &&
                    read_hash32(stmt, 1, "candidates.canonical_block_hash", pc.canonical_block_hash, e) &&
                    read_hash32(stmt, 2, "candidates.pow_hash", pc.pow_hash, e) &&
                    read_hash32(stmt, 3, "candidates.cycle_digest", pc.cycle_digest, e) &&
                    read_u64(stmt, 4, "candidates.height", pc.height, e) &&
                    read_hash32(stmt, 5, "candidates.previous_hash", pc.previous_hash, e) &&
                    read_text(stmt, 6, "candidates.template_id", pc.template_id, e, 256) &&
                    read_hash32(stmt, 7, "candidates.template_content_digest", pc.template_content_digest, e) &&
                    read_bits64(stmt, 8, "candidates.nonce8", pc.nonce8, e) &&
                    read_u32(stmt, 9, "candidates.search_nonce", pc.search_nonce, e) &&
                    read_proof(stmt, 10, "candidates.proof", pc.proof, e) &&
                    read_uint128(stmt, 11, "candidates.share_difficulty", pc.share_difficulty, e) &&
                    read_uint128(stmt, 12, "candidates.network_difficulty", pc.network_difficulty, e) &&
                    read_blob(stmt, 13, "candidates.pre_pow", pc.pre_pow, e, max_pre_pow_bytes) &&
                    read_blob(stmt, 14, "candidates.serialized_block", pc.serialized_block, e, max_block_template_bytes) &&
                    read_blob(stmt, 15, "candidates.hashing_blob", pc.hashing_blob, e, max_pre_pow_bytes) &&
                    read_u64(stmt, 16, "candidates.miner_tx_unlock_time", pc.miner_tx_unlock_time, e) &&
                    read_u64(stmt, 17, "candidates.session", pc.session.value, e) &&
                    read_u64(stmt, 18, "candidates.job_generation", pc.job_generation, e) &&
                    read_bool(stmt, 19, "candidates.wire_id_numeric", pc.wire_id.numeric, e) &&
                    read_text(stmt, 20, "candidates.wire_id_text", pc.wire_id.text, e, 1024) &&
                    read_enum(stmt, 21, "candidates.admission_parent_class", 0, 3, parent_class, e) &&
                    read_u64(stmt, 22, "candidates.authority_generation", pc.authority_generation, e) &&
                    read_u64(stmt, 23, "candidates.daemon_generation", pc.daemon_generation, e) &&
                    read_u64(stmt, 24, "candidates.admitted_ms", pc.admitted_ms, e) &&
                    read_enum(stmt, 25, "candidates.lifecycle_state", 0, 14, lifecycle, e) &&
                    read_u64(stmt, 26, "candidates.submission_attempts", pc.submission_attempts, e) &&
                    read_u64(stmt, 27, "candidates.confirmations", pc.confirmations, e) &&
                    read_u64(stmt, 28, "candidates.chain_height", pc.chain_height, e) &&
                    read_bool(stmt, 29, "candidates.canonical", pc.canonical, e) &&
                    read_bool(stmt, 30, "candidates.matured", pc.matured, e) &&
                    read_bool(stmt, 31, "candidates.eligibility_failed", pc.eligibility_failed, e) &&
                    read_text(stmt, 32, "candidates.last_eligibility_failure", pc.last_eligibility_failure, e, 4096) &&
                    read_enum(stmt, 33, "candidates.last_observation", 0, 7, observation, e) &&
                    read_u64(stmt, 34, "candidates.admitted_lifetime", pc.admitted_lifetime, e) &&
                    read_u64(stmt, 35, "candidates.admitted_wall_ms", pc.admitted_wall_ms, e);
                if (!ok) {
                    error = "malformed persisted candidate record: " + e;
                    return false;
                }
                pc.admission_parent_class = static_cast<CandidateParentClass>(parent_class);
                pc.lifecycle_state = static_cast<BlockState>(lifecycle);
                pc.last_observation = static_cast<ReconciliationObservation>(observation);
                result.recovered_candidates.push_back(std::move(pc));
            }
            if (rc != SQLITE_DONE) {
                error = format_error(db, rc, "step candidates query");
                return false;
            }
        }
        // Intentions of hot candidates.
        {
            Stmt stmt;
            if (!prepare(db,
                    "SELECT i.candidate_admission_sequence, i.canonical_block_hash, i.attempt_generation, "
                    "i.controller_lifetime, i.transport_lifetime, i.height, i.parent_hash, "
                    "i.network_difficulty, i.authority_generation, i.deadline_ms, i.gate_epoch, "
                    "i.created_ms, i.lifetime, i.created_wall_ms FROM submission_intentions i "
                    "JOIN candidates c ON c.admission_sequence = i.candidate_admission_sequence "
                    "WHERE c.archived = 0 ORDER BY i.candidate_admission_sequence, i.attempt_generation, i.id;",
                    stmt, error, "prepare submission_intentions query"))
                return false;
            int rc = SQLITE_OK;
            while ((rc = sqlite3_step(stmt)) == SQLITE_ROW) {
                PersistedSubmissionIntention pi;
                std::string e;
                const bool ok =
                    read_u64(stmt, 0, "submission_intentions.candidate_admission_sequence", pi.candidate_admission_sequence, e) &&
                    read_hash32(stmt, 1, "submission_intentions.canonical_block_hash", pi.canonical_block_hash, e) &&
                    read_u64(stmt, 2, "submission_intentions.attempt_generation", pi.attempt_generation, e) &&
                    read_u64(stmt, 3, "submission_intentions.controller_lifetime", pi.controller_lifetime, e) &&
                    read_u64(stmt, 4, "submission_intentions.transport_lifetime", pi.transport_lifetime, e) &&
                    read_u64(stmt, 5, "submission_intentions.height", pi.height, e) &&
                    read_hash32(stmt, 6, "submission_intentions.parent_hash", pi.parent_hash, e) &&
                    read_uint128(stmt, 7, "submission_intentions.network_difficulty", pi.network_difficulty, e) &&
                    read_u64(stmt, 8, "submission_intentions.authority_generation", pi.authority_generation, e) &&
                    read_u64(stmt, 9, "submission_intentions.deadline_ms", pi.deadline_ms, e) &&
                    read_u64(stmt, 10, "submission_intentions.gate_epoch", pi.gate_epoch, e) &&
                    read_u64(stmt, 11, "submission_intentions.created_ms", pi.created_ms, e) &&
                    read_u64(stmt, 12, "submission_intentions.lifetime", pi.lifetime, e) &&
                    read_u64(stmt, 13, "submission_intentions.created_wall_ms", pi.created_wall_ms, e);
                if (!ok) {
                    error = "malformed persisted submission intention record: " + e;
                    return false;
                }
                result.recovered_intentions.push_back(std::move(pi));
            }
            if (rc != SQLITE_DONE) {
                error = format_error(db, rc, "step submission_intentions query");
                return false;
            }
        }
        // Attempts of hot candidates.
        {
            Stmt stmt;
            if (!prepare(db,
                    "SELECT a.candidate_admission_sequence, a.attempt_generation, a.started_ms, "
                    "a.finished_ms, a.outcome, a.request_fully_sent, a.response_received, "
                    "a.transmission_started, a.request_bytes_sent, a.response_bytes, "
                    "a.rpc_error_code, a.status, a.detail, a.late, a.controller_lifetime, "
                    "a.transport_lifetime, a.lifetime, a.finished_wall_ms FROM submission_attempts a "
                    "JOIN candidates c ON c.admission_sequence = a.candidate_admission_sequence "
                    "WHERE c.archived = 0 ORDER BY a.candidate_admission_sequence, a.attempt_generation, a.id;",
                    stmt, error, "prepare submission_attempts query"))
                return false;
            int rc = SQLITE_OK;
            while ((rc = sqlite3_step(stmt)) == SQLITE_ROW) {
                PersistedSubmissionAttempt pa;
                int outcome = 0;
                std::string e;
                const bool ok =
                    read_u64(stmt, 0, "submission_attempts.candidate_admission_sequence", pa.candidate_admission_sequence, e) &&
                    read_u64(stmt, 1, "submission_attempts.attempt_generation", pa.attempt_generation, e) &&
                    read_u64(stmt, 2, "submission_attempts.started_ms", pa.started_ms, e) &&
                    read_u64(stmt, 3, "submission_attempts.finished_ms", pa.finished_ms, e) &&
                    read_enum(stmt, 4, "submission_attempts.outcome", 0, 3, outcome, e) &&
                    read_bool(stmt, 5, "submission_attempts.request_fully_sent", pa.request_fully_sent, e) &&
                    read_bool(stmt, 6, "submission_attempts.response_received", pa.response_received, e) &&
                    read_bool(stmt, 7, "submission_attempts.transmission_started", pa.transmission_started, e) &&
                    read_u64(stmt, 8, "submission_attempts.request_bytes_sent", pa.request_bytes_sent, e) &&
                    read_u64(stmt, 9, "submission_attempts.response_bytes", pa.response_bytes, e) &&
                    read_i64(stmt, 10, "submission_attempts.rpc_error_code", pa.rpc_error_code, e) &&
                    read_text(stmt, 11, "submission_attempts.status", pa.status, e, 4096) &&
                    read_text(stmt, 12, "submission_attempts.detail", pa.detail, e, 16384) &&
                    read_bool(stmt, 13, "submission_attempts.late", pa.late, e) &&
                    read_u64(stmt, 14, "submission_attempts.controller_lifetime", pa.controller_lifetime, e) &&
                    read_u64(stmt, 15, "submission_attempts.transport_lifetime", pa.transport_lifetime, e) &&
                    read_u64(stmt, 16, "submission_attempts.lifetime", pa.lifetime, e) &&
                    read_u64(stmt, 17, "submission_attempts.finished_wall_ms", pa.finished_wall_ms, e);
                if (!ok) {
                    error = "malformed persisted submission attempt record: " + e;
                    return false;
                }
                pa.outcome = static_cast<SubmissionTransportOutcome>(outcome);
                result.recovered_attempts.push_back(std::move(pa));
            }
            if (rc != SQLITE_DONE) {
                error = format_error(db, rc, "step submission_attempts query");
                return false;
            }
        }
        // Evidence of hot candidates in DURABLE order (never timestamp order).
        {
            Stmt stmt;
            if (!prepare(db,
                    "SELECT e.candidate_admission_sequence, e.id, e.evidence_index, e.observed_ms, "
                    "e.lifetime, e.observed_wall_ms, e.chain_height, e.top_hash, e.candidate_hash, "
                    "e.candidate_height, e.orphan_status, e.canonical, e.confirmations, e.depth, "
                    "e.unlock_time, e.matured, e.state_before, e.state_after, e.event, e.observation, "
                    "e.replacement_hash "
                    "FROM chain_evidence e JOIN candidates c "
                    "ON c.admission_sequence = e.candidate_admission_sequence "
                    "WHERE c.archived = 0 ORDER BY e.candidate_admission_sequence, e.evidence_index;",
                    stmt, error, "prepare chain_evidence query"))
                return false;
            int rc = SQLITE_OK;
            while ((rc = sqlite3_step(stmt)) == SQLITE_ROW) {
                PersistedChainEvidence pe;
                int before = 0, after = 0, observation = 0;
                std::string e;
                const bool ok =
                    read_u64(stmt, 0, "chain_evidence.candidate_admission_sequence", pe.candidate_admission_sequence, e) &&
                    read_u64(stmt, 1, "chain_evidence.id", pe.row_id, e) &&
                    read_u64(stmt, 2, "chain_evidence.evidence_index", pe.evidence_index, e) &&
                    read_u64(stmt, 3, "chain_evidence.observed_ms", pe.observed_ms, e) &&
                    read_u64(stmt, 4, "chain_evidence.lifetime", pe.lifetime, e) &&
                    read_u64(stmt, 5, "chain_evidence.observed_wall_ms", pe.observed_wall_ms, e) &&
                    read_u64(stmt, 6, "chain_evidence.chain_height", pe.chain_height, e) &&
                    read_hash32(stmt, 7, "chain_evidence.top_hash", pe.top_hash, e) &&
                    read_hash32(stmt, 8, "chain_evidence.candidate_hash", pe.candidate_hash, e) &&
                    read_u64(stmt, 9, "chain_evidence.candidate_height", pe.candidate_height, e) &&
                    read_bool(stmt, 10, "chain_evidence.orphan_status", pe.orphan_status, e) &&
                    read_bool(stmt, 11, "chain_evidence.canonical", pe.canonical, e) &&
                    read_u64(stmt, 12, "chain_evidence.confirmations", pe.confirmations, e) &&
                    read_u64(stmt, 13, "chain_evidence.depth", pe.depth, e) &&
                    read_u64(stmt, 14, "chain_evidence.unlock_time", pe.unlock_time, e) &&
                    read_bool(stmt, 15, "chain_evidence.matured", pe.matured, e) &&
                    read_enum(stmt, 16, "chain_evidence.state_before", 0, 14, before, e) &&
                    read_enum(stmt, 17, "chain_evidence.state_after", 0, 14, after, e) &&
                    read_text(stmt, 18, "chain_evidence.event", pe.event, e, 128) &&
                    read_enum(stmt, 19, "chain_evidence.observation", 0, 7, observation, e) &&
                    read_hash32(stmt, 20, "chain_evidence.replacement_hash",
                                pe.replacement_hash, e);
                if (!ok) {
                    error = "malformed persisted chain evidence record: " + e;
                    return false;
                }
                pe.state_before = static_cast<BlockState>(before);
                pe.state_after = static_cast<BlockState>(after);
                pe.observation = static_cast<ReconciliationObservation>(observation);
                result.recovered_evidence.push_back(std::move(pe));
            }
            if (rc != SQLITE_DONE) {
                error = format_error(db, rc, "step chain_evidence query");
                return false;
            }
        }
        return true;
    }

    bool load_archived(RecoveryResult& result, std::string& error) {
        Stmt stmt;
        if (!prepare(db, R"(
                SELECT c.admission_sequence, c.canonical_block_hash, c.height, c.previous_hash,
                       c.nonce8, c.miner_tx_unlock_time, c.lifecycle_state, c.confirmations,
                       c.chain_height, c.canonical, c.matured, c.archive_reason,
                       c.archived_lifetime, c.submission_attempts,
                       length(c.pre_pow) + length(c.serialized_block) + length(c.hashing_blob),
                       (SELECT COUNT(*) FROM submission_intentions i
                          WHERE i.candidate_admission_sequence = c.admission_sequence),
                       (SELECT COUNT(*) FROM submission_attempts a
                          WHERE a.candidate_admission_sequence = c.admission_sequence),
                       (SELECT a.outcome FROM submission_attempts a
                          WHERE a.candidate_admission_sequence = c.admission_sequence
                          ORDER BY a.attempt_generation DESC LIMIT 1),
                       (SELECT COUNT(*) FROM chain_evidence e
                          WHERE e.candidate_admission_sequence = c.admission_sequence),
                       (SELECT e.state_before FROM chain_evidence e
                          WHERE e.candidate_admission_sequence = c.admission_sequence
                          ORDER BY e.evidence_index ASC LIMIT 1),
                       (SELECT e.state_after FROM chain_evidence e
                          WHERE e.candidate_admission_sequence = c.admission_sequence
                          ORDER BY e.evidence_index DESC LIMIT 1),
                       (SELECT e.canonical FROM chain_evidence e
                          WHERE e.candidate_admission_sequence = c.admission_sequence
                          ORDER BY e.evidence_index DESC LIMIT 1)
                FROM candidates c WHERE c.archived = 1 ORDER BY c.admission_sequence;)",
                stmt, error, "prepare archived query"))
            return false;
        int rc = SQLITE_OK;
        while ((rc = sqlite3_step(stmt)) == SQLITE_ROW) {
            PersistedArchivedCandidate a;
            int state = 0;
            std::uint64_t intentions = 0;
            std::string e;
            bool ok =
                read_u64(stmt, 0, "candidates.admission_sequence", a.admission_sequence, e) &&
                read_hash32(stmt, 1, "candidates.canonical_block_hash", a.canonical_block_hash, e) &&
                read_u64(stmt, 2, "candidates.height", a.height, e) &&
                read_hash32(stmt, 3, "candidates.previous_hash", a.previous_hash, e) &&
                read_bits64(stmt, 4, "candidates.nonce8", a.nonce8, e) &&
                read_u64(stmt, 5, "candidates.miner_tx_unlock_time", a.miner_tx_unlock_time, e) &&
                read_enum(stmt, 6, "candidates.lifecycle_state", 0, 14, state, e) &&
                read_u64(stmt, 7, "candidates.confirmations", a.confirmations, e) &&
                read_u64(stmt, 8, "candidates.chain_height", a.chain_height, e) &&
                read_bool(stmt, 9, "candidates.canonical", a.canonical, e) &&
                read_bool(stmt, 10, "candidates.matured", a.matured, e) &&
                read_text(stmt, 11, "candidates.archive_reason", a.archive_reason, e, 64) &&
                read_u64(stmt, 12, "candidates.archived_lifetime", a.archived_lifetime, e) &&
                read_u64(stmt, 13, "candidates.submission_attempts", a.submission_attempts, e) &&
                read_u64(stmt, 14, "compacted_bytes", a.compacted_bytes_remaining, e) &&
                read_u64(stmt, 15, "intention_count", intentions, e) &&
                read_u64(stmt, 16, "attempt_count", a.attempt_count, e) &&
                read_u64(stmt, 18, "evidence_count", a.evidence_count, e);
            if (ok) {
                a.lifecycle_state = static_cast<BlockState>(state);
                a.had_intention = intentions != 0;
                a.has_attempt = a.attempt_count != 0;
                if (sqlite3_column_type(stmt, 17) != SQLITE_NULL) {
                    int outcome = 0;
                    ok = read_enum(stmt, 17, "attempt_outcome", 0, 3, outcome, e);
                    a.attempt_outcome = static_cast<SubmissionTransportOutcome>(outcome);
                }
                if (ok && a.evidence_count != 0) {
                    int before = 0, after = 0;
                    ok = read_enum(stmt, 19, "first_evidence_state_before", 0, 14, before, e) &&
                         read_enum(stmt, 20, "last_evidence_state_after", 0, 14, after, e) &&
                         read_bool(stmt, 21, "last_evidence_canonical", a.last_evidence_canonical, e);
                    a.first_evidence_state_before = static_cast<BlockState>(before);
                    a.last_evidence_state_after = static_cast<BlockState>(after);
                }
            }
            if (!ok) {
                error = "malformed archived candidate record: " + e;
                return false;
            }
            result.archived_candidates.push_back(std::move(a));
        }
        if (rc != SQLITE_DONE) {
            error = format_error(db, rc, "step archived query");
            return false;
        }
        return true;
    }

    // ------------------------------------------------------------------
    // Nonce namespace reservation (inside the open recovery transaction)
    // ------------------------------------------------------------------

    bool write_reservation(const PersistedNonceEpoch& reservation, bool insert_row,
                           std::string& error, int& rc_out) {
        {
            Stmt stmt;
            const char* sql = insert_row
                ? "INSERT INTO nonce_epoch (key, epoch, next_sequence, allocated_count, "
                  "reserved_at_ms, process_start_ms, lifetime_seq) VALUES ('current', ?, ?, 0, ?, ?, ?);"
                : "UPDATE nonce_epoch SET epoch = ?, next_sequence = ?, allocated_count = 0, "
                  "reserved_at_ms = ?, process_start_ms = ?, lifetime_seq = ? WHERE key = 'current';";
            if (!prepare(db, sql, stmt, error, "prepare nonce reservation", &rc_out)) return false;
            bind_u64(stmt, 1, reservation.epoch);
            bind_u64(stmt, 2, reservation.next_sequence);
            bind_u64(stmt, 3, reservation.reserved_at_ms);
            bind_u64(stmt, 4, reservation.process_start_ms);
            bind_u64(stmt, 5, reservation.lifetime_seq);
            rc_out = sqlite3_step(stmt);
            if (rc_out != SQLITE_DONE) {
                error = format_error(db, rc_out, "step nonce reservation");
                return false;
            }
            if (sqlite3_changes(db) != 1) {
                error = "nonce reservation affected no nonce_epoch row";
                return false;
            }
        }
        {
            Stmt stmt;
            if (!prepare(db,
                    "INSERT INTO process_lifetimes (lifetime_seq, nonce_epoch, first_sequence, "
                    "started_wall_ms, monotonic_at_start_ms, boot_id) VALUES (?, ?, ?, ?, ?, ?);",
                    stmt, error, "prepare lifetime record", &rc_out))
                return false;
            bind_u64(stmt, 1, reservation.lifetime_seq);
            bind_u64(stmt, 2, reservation.epoch);
            bind_u64(stmt, 3, reservation.next_sequence);
            bind_u64(stmt, 4, process_start_wall_ms);
            bind_u64(stmt, 5, process_start_steady_ms);
            bind_text(stmt, 6, read_boot_id());
            rc_out = sqlite3_step(stmt);
            if (rc_out != SQLITE_DONE) {
                error = format_error(db, rc_out,
                                     "step lifetime record (a nonce epoch may never be reserved twice)");
                return false;
            }
        }
        if (reservation.lifetime_seq > config.max_lifetime_records) {
            Stmt stmt;
            if (!prepare(db, "DELETE FROM process_lifetimes WHERE lifetime_seq <= ?;", stmt,
                         error, "prepare lifetime prune", &rc_out))
                return false;
            bind_u64(stmt, 1, reservation.lifetime_seq - config.max_lifetime_records);
            rc_out = sqlite3_step(stmt);
            if (rc_out != SQLITE_DONE) {
                error = format_error(db, rc_out, "step lifetime prune");
                return false;
            }
        }
        return true;
    }

    void publish_reservation(const PersistedNonceEpoch& reservation, const RecoveryResult& result) {
        current_epoch.store(reservation.epoch, std::memory_order_release);
        first_sequence.store(reservation.next_sequence, std::memory_order_release);
        lifetime_seq.store(reservation.lifetime_seq, std::memory_order_release);
        {
            std::lock_guard<std::mutex> lock(queue_mutex);
            durable = result.durable_counts;
        }
        std::lock_guard<std::mutex> lock(metrics_mutex);
        metrics.recovery_status = static_cast<std::uint64_t>(result.status);
        metrics.recovery_latency_ms = result.recovery_duration_ms;
        metrics.current_nonce_epoch = reservation.epoch;
        metrics.nonce_first_sequence = reservation.next_sequence;
        metrics.lifetime_seq = reservation.lifetime_seq;
        metrics.allocation_high_water_mark =
            reservation.next_sequence > 1 ? reservation.next_sequence - 1 : 0;
        metrics.storage_saturated_latch = result.storage_saturated_latch;
    }

    static RecoveryStatus classify_rc(int rc, RecoveryStatus fallback) noexcept {
        switch (primary_code(rc)) {
        case SQLITE_BUSY:
        case SQLITE_LOCKED: return RecoveryStatus::lock_contention;
        case SQLITE_FULL: return RecoveryStatus::disk_full;
        case SQLITE_PERM:
        case SQLITE_AUTH:
        case SQLITE_READONLY: return RecoveryStatus::permission_denied;
        case SQLITE_CORRUPT:
        case SQLITE_NOTADB: return RecoveryStatus::database_corrupt;
        case SQLITE_IOERR:
        case SQLITE_CANTOPEN: return RecoveryStatus::io_error;
        default: return fallback;
        }
    }

    RecoveryResult fail_recovery(RecoveryResult result, RecoveryStatus status,
                                 std::string error, bool rollback) {
        if (rollback) {
            std::string ignored;
            execute_sql(db, "ROLLBACK;", ignored);
        }
        result.status = status;
        result.error = std::move(error);
        return result;
    }

    // Validate every retired identity, including history whose candidate row
    // has already been pruned. Both joins use the retained candidate keys.
    bool validate_tombstones(RecoveryResult& result, std::string& error) {
        Stmt stmt;
        if (!prepare(db, R"(
                SELECT t.canonical_block_hash, t.admission_sequence, t.height,
                       t.nonce8, t.epoch, t.retired_ms, t.reason,
                       CASE
                           WHEN s.admission_sequence IS NULL AND h.admission_sequence IS NULL THEN 0
                           WHEN s.admission_sequence = h.admission_sequence
                                AND s.archived = 1 AND s.height = t.height
                                AND s.nonce8 = t.nonce8 AND s.archive_reason = t.reason THEN 1
                           ELSE 2
                       END
                FROM candidate_tombstones t
                LEFT JOIN candidates s ON s.admission_sequence = t.admission_sequence
                LEFT JOIN candidates h ON h.canonical_block_hash = t.canonical_block_hash
                ORDER BY t.admission_sequence;)",
                stmt, error, "prepare tombstone validation"))
            return false;

        std::uint64_t previous_sequence = 0;
        std::size_t matched_archived = 0;
        int rc = SQLITE_OK;
        while ((rc = sqlite3_step(stmt)) == SQLITE_ROW) {
            Hash32 hash{};
            std::uint64_t sequence = 0, height = 0, nonce8 = 0, retired_ms = 0;
            std::uint32_t epoch = 0;
            std::string reason;
            int match = 0;
            if (!read_hash32(stmt, 0, "tombstone.canonical_block_hash", hash, error) ||
                !read_u64(stmt, 1, "tombstone.admission_sequence", sequence, error) ||
                !read_u64(stmt, 2, "tombstone.height", height, error) ||
                !read_bits64(stmt, 3, "tombstone.nonce8", nonce8, error) ||
                !read_u32(stmt, 4, "tombstone.epoch", epoch, error) ||
                !read_u64(stmt, 5, "tombstone.retired_ms", retired_ms, error) ||
                !read_text(stmt, 6, "tombstone.reason", reason, error, 64) ||
                !read_enum(stmt, 7, "tombstone.retained_match", 0, 2, match, error))
                return false;
            if (sequence <= previous_sequence || epoch != nonce8_epoch(nonce8) ||
                epoch > MAX_PERSISTENT_NONCE_EPOCH || !valid_archive_reason(reason)) {
                error = "invalid tombstone fields or duplicate admission sequence " +
                        std::to_string(sequence);
                return false;
            }
            if (match == 2) {
                error = "tombstone conflicts with retained candidate at admission sequence " +
                        std::to_string(sequence);
                return false;
            }
            if (match == 1) ++matched_archived;
            previous_sequence = sequence;
            result.any_candidate = true;
            result.max_candidate_epoch = std::max(result.max_candidate_epoch, epoch);
        }
        if (rc != SQLITE_DONE) {
            error = format_error(db, rc, "step tombstone validation");
            return false;
        }
        if (matched_archived != result.archived_candidates.size()) {
            error = "retained archived candidate is missing its matching tombstone";
            return false;
        }
        return true;
    }

    RecoveryResult recover(bool existed_before) {
        RecoveryResult result;
        const auto start = steady_now_ms();
        std::string error;
        int rc = SQLITE_OK;

        std::set<std::string> tables;
        if (!query_app_tables(tables, error, &rc))
            return fail_recovery(std::move(result),
                                 classify_rc(rc, RecoveryStatus::database_corrupt),
                                 "failed to classify database schema: " + error, false);

        if (tables.empty()) {
            if (config.open_mode == PersistenceOpenMode::open_existing)
                return fail_recovery(std::move(result), RecoveryStatus::open_mode_mismatch,
                                     "expected an existing initialized database, but no schema is present",
                                     false);
            result.status = existed_before ? RecoveryStatus::interrupted_initialization
                                           : RecoveryStatus::clean_start;
            if (!execute_sql(db, "BEGIN IMMEDIATE;", error, &rc))
                return fail_recovery(std::move(result),
                                     classify_rc(rc, RecoveryStatus::io_error),
                                     "BEGIN IMMEDIATE for schema initialization failed: " + error,
                                     false);
            MP_CRASH_BOUNDARY("during_schema_init");
            if (!execute_sql(db, SCHEMA_V2_DDL, error, &rc) ||
                !execute_sql(db, MIGRATION_V2_TO_V3_DDL, error, &rc) ||
                !execute_sql(db, MIGRATION_V3_TO_V4_DDL, error, &rc) ||
                !execute_sql(db, MIGRATION_V4_TO_V5_DDL, error, &rc) ||
                !execute_sql(db, MIGRATION_V5_TO_V6_DDL, error, &rc))
                return fail_recovery(std::move(result),
                                     classify_rc(rc, RecoveryStatus::database_corrupt),
                                     "schema initialization failed: " + error, true);
            if (!write_metadata_text("database_provenance", "native-r4", error, rc) ||
                !write_metadata_text("database_nonce_floor",
                                     std::to_string(config.nonce_epoch_floor), error, rc))
                return fail_recovery(std::move(result),
                                     classify_rc(rc, RecoveryStatus::database_corrupt),
                                     "schema provenance write failed: " + error, true);
            PersistedNonceEpoch reservation;
            reservation.epoch = config.nonce_epoch_floor;
            reservation.next_sequence = config.nonce_first_sequence;
            reservation.reserved_at_ms = steady_now_ms();
            reservation.process_start_ms = process_start_wall_ms;
            reservation.lifetime_seq = 1;
            if (!write_reservation(reservation, true, error, rc))
                return fail_recovery(std::move(result),
                                     classify_rc(rc, RecoveryStatus::database_corrupt),
                                     "initial nonce namespace reservation failed: " + error, true);
            MP_CRASH_BOUNDARY("during_schema_init_before_commit");
            MP_CRASH_BOUNDARY("before_epoch_reservation_commit");
            if (!execute_sql(db, "COMMIT;", error, &rc))
                return fail_recovery(std::move(result),
                                     classify_rc(rc, RecoveryStatus::io_error),
                                     "schema initialization COMMIT failed: " + error, true);
            MP_CRASH_BOUNDARY("after_epoch_reservation_commit");
            result.nonce_epoch = reservation;
            result.lifetime_seq = reservation.lifetime_seq;
            result.durable_counts.page_count = query_page_count();
            result.recovery_duration_ms = steady_now_ms() - start;
            publish_reservation(reservation, result);
            return result;
        }

        if (tables.count("metadata") == 0)
            return fail_recovery(std::move(result), RecoveryStatus::database_corrupt,
                                 "initialized database is missing metadata table", false);
        int version = 0;
        bool version_exists = false;
        if (!query_schema_version(version, version_exists, error))
            return fail_recovery(std::move(result), RecoveryStatus::database_corrupt,
                                 "invalid schema metadata: " + error, false);
        if (!version_exists)
            return fail_recovery(std::move(result), RecoveryStatus::database_corrupt,
                                 "initialized database metadata is missing schema_version", false);
        if (version > CURRENT_SCHEMA_VERSION)
            return fail_recovery(std::move(result), RecoveryStatus::unsupported_schema_version,
                                 "database schema version " + std::to_string(version) +
                                     " > supported " + std::to_string(CURRENT_SCHEMA_VERSION),
                                 false);
        if (version < 1)
            return fail_recovery(std::move(result), RecoveryStatus::database_corrupt,
                                 "database schema version " + std::to_string(version) + " is invalid",
                                 false);

        // One transaction: provenance check, migration, validation and the
        // new reservation. Any failure rolls back, leaving the database
        // exactly as found. No epoch is reserved and no work can be issued
        // unless the nonce provenance is trustworthy.
        if (!execute_sql(db, "BEGIN IMMEDIATE;", error, &rc))
            return fail_recovery(std::move(result), classify_rc(rc, RecoveryStatus::io_error),
                                 "BEGIN IMMEDIATE for recovery failed: " + error, false);

        std::string provenance;
        bool provenance_exists = false;
        if (!query_metadata_text("database_provenance", provenance, provenance_exists, error))
            return fail_recovery(std::move(result), RecoveryStatus::database_corrupt,
                                 "invalid provenance metadata: " + error, true);
        const bool provenance_recognized =
            provenance == "native-r4" || provenance == "legacy-v1-acknowledged" ||
            provenance == "legacy-v2-acknowledged" || provenance == "legacy-v3-acknowledged";
        const int original_version = version;
        if (version >= 4 && !provenance_recognized)
            return fail_recovery(std::move(result), RecoveryStatus::unsafe_migration_refused,
                                 "schema v" + std::to_string(version) +
                                     " database has no recognized nonce provenance marker; "
                                     "refuse to open instead of risking nonce reuse",
                                 true);
        if (version < 4 && !provenance_recognized) {
            if (!config.legacy_migration_acknowledged ||
                !config.legacy_migration_nonce_floor)
                return fail_recovery(std::move(result), RecoveryStatus::unsafe_migration_refused,
                                     "schema v" + std::to_string(version) +
                                         " database has no trustworthy nonce provenance (R2/R3 "
                                         "issued epochs were not durably recorded); refusing "
                                         "migration. Supply --persistence-acknowledge-legacy-"
                                         "migration and --persistence-legacy-migration-nonce-"
                                         "floor E with E strictly above every epoch ever used "
                                         "by this database.",
                                     true);
            if (*config.legacy_migration_nonce_floor > MAX_PERSISTENT_NONCE_EPOCH)
                return fail_recovery(std::move(result), RecoveryStatus::configuration_invalid,
                                     "legacy migration nonce floor exceeds the persistent "
                                     "namespace [0, 2^31-1]",
                                     true);
        }

        std::uint32_t migration_floor = config.nonce_epoch_floor;
        std::string recorded_floor;
        bool recorded_floor_exists = false;
        if (!query_metadata_text("database_nonce_floor", recorded_floor, recorded_floor_exists,
                                 error))
            return fail_recovery(std::move(result), RecoveryStatus::database_corrupt,
                                 "invalid provenance floor metadata: " + error, true);
        if (recorded_floor_exists) {
            const auto parsed = parse_uint32_decimal(recorded_floor);
            if (!parsed)
                return fail_recovery(std::move(result), RecoveryStatus::database_corrupt,
                                     "database_nonce_floor is not a canonical integer: " +
                                         recorded_floor,
                                     true);
            migration_floor = std::max(migration_floor, parsed.value);
        }
        if (config.legacy_migration_nonce_floor)
            migration_floor = std::max(migration_floor, *config.legacy_migration_nonce_floor);

        bool migrated = false;
        if (version == 1) {
            const char* names[] = {"candidates", "submission_intentions",
                                   "submission_attempts", "chain_evidence"};
            for (const char* name : names) {
                std::uint64_t count = 0;
                const std::string sql = std::string("SELECT COUNT(*) FROM ") + name + ";";
                if (!count_query(sql.c_str(), count, error))
                    return fail_recovery(std::move(result), RecoveryStatus::schema_mismatch,
                                         "schema v1 inspection failed: " + error, true);
                if (count != 0)
                    return fail_recovery(std::move(result), RecoveryStatus::schema_mismatch,
                                         std::string("schema v1 -> v2 migration refused: schema v1 database contains ") +
                                             name + " records that lack immutable template snapshots; "
                                             "fail closed instead of migrating untrusted records",
                                         true);
            }
            if (!execute_sql(db, MIGRATION_V1_TO_V2_DDL, error, &rc))
                return fail_recovery(std::move(result), RecoveryStatus::schema_mismatch,
                                     "schema v1 -> v2 migration failed: " + error, true);
            version = 2;
            migrated = true;
        }
        if (version == 2) {
            if (!execute_sql(db, MIGRATION_V2_TO_V3_DDL, error, &rc))
                return fail_recovery(std::move(result), RecoveryStatus::schema_mismatch,
                                     "schema v2 -> v3 migration failed: " + error, true);
            version = 3;
            migrated = true;
        }
        if (version == 3) {
            if (!execute_sql(db, MIGRATION_V3_TO_V4_DDL, error, &rc))
                return fail_recovery(std::move(result), RecoveryStatus::schema_mismatch,
                                     "schema v3 -> v4 migration failed: " + error, true);
            version = 4;
            migrated = true;
        }
        if (version == 4) {
            if (original_version >= 4 && tables.count("candidate_tombstones") == 0)
                return fail_recovery(std::move(result), RecoveryStatus::database_corrupt,
                                     "initialized database is missing required table: candidate_tombstones",
                                     true);
            if (!execute_sql(db, MIGRATION_V4_TO_V5_DDL, error, &rc)) {
                const bool duplicate = primary_code(rc) == SQLITE_CONSTRAINT;
                return fail_recovery(std::move(result),
                                     duplicate ? RecoveryStatus::database_corrupt
                                               : RecoveryStatus::schema_mismatch,
                                     duplicate
                                         ? "schema v4 -> v5 migration refused: duplicate candidate "
                                           "tombstone admission_sequence: " + error
                                         : "schema v4 -> v5 migration failed: " + error,
                                     true);
            }
            version = 5;
            migrated = true;
        }
        if (version == 5) {
            if (!execute_sql(db, MIGRATION_V5_TO_V6_DDL, error, &rc))
                return fail_recovery(std::move(result), RecoveryStatus::schema_mismatch,
                                     "schema v5 -> v6 migration failed: " + error, true);
            version = 6;
            migrated = true;
        }
        if (migrated) {
            if (original_version < 4) {
                if (!write_metadata_text("database_provenance",
                                         "legacy-v" + std::to_string(original_version) +
                                             "-acknowledged",
                                         error, rc) ||
                    !write_metadata_text("database_nonce_floor",
                                         std::to_string(migration_floor), error, rc))
                    return fail_recovery(std::move(result), classify_rc(rc, RecoveryStatus::io_error),
                                         "migration provenance write failed: " + error, true);
            }
            MP_CRASH_BOUNDARY("during_migration_before_commit");
            tables.clear();
            if (!query_app_tables(tables, error, &rc))
                return fail_recovery(std::move(result), RecoveryStatus::database_corrupt,
                                     "failed to refresh schema after migration: " + error, true);
        }
        const char* required[] = {"metadata", "templates", "candidates", "submission_intentions",
                                  "submission_attempts", "chain_evidence", "nonce_epoch",
                                  "safety_state", "process_lifetimes", "candidate_tombstones"};
        for (const char* table : required) {
            if (tables.count(table) == 0)
                return fail_recovery(std::move(result), RecoveryStatus::database_corrupt,
                                     std::string("initialized database is missing required table: ") + table,
                                     true);
        }
        if (version >= 5) {
            TombstoneSequenceIndex index;
            if (!query_tombstone_sequence_index(index, error))
                return fail_recovery(std::move(result), RecoveryStatus::database_corrupt,
                                     "failed to validate schema index: " + error, true);
            if (!index.exists)
                return fail_recovery(std::move(result), RecoveryStatus::database_corrupt,
                                     "schema v5 database is missing required index: "
                                     "idx_candidate_tombstones_sequence",
                                     true);
            if (!index.unique)
                return fail_recovery(std::move(result), RecoveryStatus::database_corrupt,
                                     "schema v5 index idx_candidate_tombstones_sequence is not UNIQUE",
                                     true);
            if (index.partial)
                return fail_recovery(std::move(result), RecoveryStatus::database_corrupt,
                                     "schema v5 index idx_candidate_tombstones_sequence must be non-partial",
                                     true);
            if (!index.sole_admission_sequence)
                return fail_recovery(std::move(result), RecoveryStatus::database_corrupt,
                                     "schema v5 index idx_candidate_tombstones_sequence must have "
                                     "admission_sequence as its sole key column",
                                     true);
        }
        result.status = RecoveryStatus::recovered_from_crash;

        PersistedNonceEpoch previous;
        if (!load_nonce_row(previous, error))
            return fail_recovery(std::move(result), RecoveryStatus::database_corrupt, error, true);
        result.previous_nonce_epoch = previous;

        bool saturated = false;
        std::string saturation_reason;
        if (!load_safety_state(saturated, saturation_reason, error))
            return fail_recovery(std::move(result), RecoveryStatus::database_corrupt, error, true);
        if (saturated && config.acknowledge_storage_saturation) {
            if (!execute_sql(db,
                    "UPDATE safety_state SET storage_saturated = 0, storage_saturation_reason = '', "
                    "observed_ms = 0 WHERE id = 1;",
                    error, &rc))
                return fail_recovery(std::move(result), classify_rc(rc, RecoveryStatus::io_error),
                                     "storage saturation acknowledgement failed: " + error, true);
            result.storage_saturation_acknowledged = true;
            result.storage_saturation_reason = saturation_reason;
            saturated = false;
        } else {
            result.storage_saturation_reason = saturation_reason;
        }
        result.storage_saturated_latch = saturated;

        RecoveryStatus bound_status = RecoveryStatus::database_corrupt;
        if (!load_counts(result, bound_status, error))
            return fail_recovery(std::move(result), bound_status, error, true);
        if (!load_hot_rows(result, error) || !load_archived(result, error) ||
            !validate_tombstones(result, error))
            return fail_recovery(std::move(result), RecoveryStatus::database_corrupt, error, true);

        // Nonce namespace consistency: every persisted candidate (hot and
        // archived), including pruned tombstones, must lie inside an epoch
        // the persisted reservation covers.
        for (const auto& c : result.recovered_candidates) {
            result.any_candidate = true;
            result.max_candidate_epoch = std::max(result.max_candidate_epoch, nonce8_epoch(c.nonce8));
        }
        for (const auto& c : result.archived_candidates) {
            result.any_candidate = true;
            result.max_candidate_epoch = std::max(result.max_candidate_epoch, nonce8_epoch(c.nonce8));
        }
        if (previous.epoch > MAX_PERSISTENT_NONCE_EPOCH)
            return fail_recovery(std::move(result), RecoveryStatus::nonce_namespace_inconsistent,
                                 "persisted nonce epoch " + std::to_string(previous.epoch) +
                                     " is outside the persistent namespace [0, 2^31-1]",
                                 true);
        if (result.any_candidate && result.max_candidate_epoch > previous.epoch)
            return fail_recovery(std::move(result), RecoveryStatus::nonce_namespace_inconsistent,
                                 "persisted candidate nonce epoch " +
                                     std::to_string(result.max_candidate_epoch) +
                                     " exceeds the persisted reservation " +
                                     std::to_string(previous.epoch) +
                                     " (database rollback, cloning or forgery suspected)",
                                 true);
        if (previous.epoch >= MAX_PERSISTENT_NONCE_EPOCH)
            return fail_recovery(std::move(result), RecoveryStatus::nonce_namespace_exhausted,
                                 "nonce epoch overflow: the persistent namespace is exhausted", true);

        PersistedNonceEpoch reservation;
        reservation.epoch = std::max<std::uint32_t>(migration_floor, previous.epoch + 1);
        reservation.next_sequence = config.nonce_first_sequence;
        reservation.reserved_at_ms = steady_now_ms();
        reservation.process_start_ms = process_start_wall_ms;
        reservation.lifetime_seq = previous.lifetime_seq + 1;
        result.nonce_floor_superseded = previous.epoch + 1 > migration_floor;
        result.nonce_epoch = reservation;
        result.lifetime_seq = reservation.lifetime_seq;

        // Independent validation of every untrusted record before the new
        // allocation commitment.
        RecoveryData validated = validate_recovery_result(result);
        if (!validated.ok())
            return fail_recovery(std::move(result), RecoveryStatus::database_corrupt,
                                 "persisted recovery validation failed: " +
                                     (validated.error().empty() ? std::string("unknown validation error")
                                                                : validated.error()),
                                 true);

        MP_CRASH_BOUNDARY("before_epoch_reservation_commit");
        if (!write_reservation(reservation, false, error, rc))
            return fail_recovery(std::move(result), classify_rc(rc, RecoveryStatus::database_corrupt),
                                 "nonce namespace reservation failed: " + error, true);
        MP_CRASH_BOUNDARY("epoch_reservation_after_writes_before_commit");
        if (!execute_sql(db, "COMMIT;", error, &rc))
            return fail_recovery(std::move(result), classify_rc(rc, RecoveryStatus::io_error),
                                 "COMMIT for recovery reservation failed: " + error, true);
        MP_CRASH_BOUNDARY("after_epoch_reservation_commit");
        result.durable_counts.page_count = query_page_count();
        result.recovery_duration_ms = steady_now_ms() - start;
        publish_reservation(reservation, result);
        return result;
    }

    RecoveryResult open_and_recover(bool existed_before) {
        RecoveryResult failure;
        std::string error;
        int rc = SQLITE_OK;
        auto fail = [&](RecoveryStatus status, std::string message) {
            failure.status = status;
            failure.error = std::move(message);
            return failure;
        };

        int flags = SQLITE_OPEN_READWRITE | SQLITE_OPEN_FULLMUTEX | SQLITE_OPEN_NOFOLLOW;
        if (config.open_mode != PersistenceOpenMode::open_existing) flags |= SQLITE_OPEN_CREATE;
        rc = sqlite3_open_v2(config.database_path.c_str(), &db, flags, nullptr);
        if (rc != SQLITE_OK) {
            const std::string message = std::string("sqlite3_open failed: ") +
                                        (db ? sqlite3_errmsg(db) : "out of memory");
            if (db) {
                sqlite3_close(db);
                db = nullptr;
            }
            return fail(classify_rc(rc, RecoveryStatus::io_error), message);
        }
        sqlite3_extended_result_codes(db, 1);
        // Busy timeout first: every later lock-sensitive step honours it.
        sqlite3_busy_timeout(db, static_cast<int>(std::min<std::uint64_t>(
                                     config.busy_timeout_ms,
                                     static_cast<std::uint64_t>(std::numeric_limits<int>::max()))));
        // Hardening: defensive mode (no schema/shadow-table corruption via
        // SQL), untrusted schema, no double-quoted string literals.
        struct DbFlag {
            int op;
            int value;
            const char* name;
        };
        const DbFlag db_flags[] = {
            {SQLITE_DBCONFIG_DEFENSIVE, 1, "DEFENSIVE"},
            {SQLITE_DBCONFIG_TRUSTED_SCHEMA, 0, "TRUSTED_SCHEMA"},
            {SQLITE_DBCONFIG_DQS_DML, 0, "DQS_DML"},
            {SQLITE_DBCONFIG_DQS_DDL, 0, "DQS_DDL"},
            {SQLITE_DBCONFIG_ENABLE_LOAD_EXTENSION, 0, "ENABLE_LOAD_EXTENSION"},
        };
        for (const auto& f : db_flags) {
            int actual = -1;
            if (sqlite3_db_config(db, f.op, f.value, &actual) != SQLITE_OK || actual != f.value)
                return fail(RecoveryStatus::configuration_invalid,
                            std::string("sqlite3_db_config ") + f.name + " could not be enforced");
        }

        // Acquire and hold the exclusive lock BEFORE any recovery read or
        // nonce allocation. BUSY/LOCKED => lock_contention.
        if (!execute_sql(db, "PRAGMA locking_mode = EXCLUSIVE;", error, &rc))
            return fail(classify_rc(rc, RecoveryStatus::io_error),
                        "PRAGMA locking_mode = EXCLUSIVE failed: " + error);
        if (!execute_sql(db, "BEGIN EXCLUSIVE; COMMIT;", error, &rc)) {
            std::string ignored;
            execute_sql(db, "ROLLBACK;", ignored);
            return fail(classify_rc(rc, RecoveryStatus::io_error),
                        "failed to acquire exclusive database lock: " + error);
        }
        if (!execute_sql(db, "PRAGMA journal_mode = WAL;", error, &rc))
            return fail(classify_rc(rc, RecoveryStatus::io_error),
                        "PRAGMA journal_mode = WAL failed: " + error);
        const std::string autocheckpoint =
            "PRAGMA wal_autocheckpoint = " + std::to_string(config.wal_autocheckpoint_pages) + ";";
        if (!execute_sql(db, "PRAGMA synchronous = FULL;", error, &rc) ||
            !execute_sql(db, "PRAGMA foreign_keys = ON;", error, &rc) ||
            !execute_sql(db, "PRAGMA trusted_schema = OFF;", error, &rc) ||
            !execute_sql(db, autocheckpoint.c_str(), error, &rc))
            return fail(classify_rc(rc, RecoveryStatus::io_error), "PRAGMA setup failed: " + error);
        const std::string expected_autocheckpoint = std::to_string(config.wal_autocheckpoint_pages);
        if (!verify_pragma(db, "locking_mode", "exclusive", error, &rc) ||
            !verify_pragma(db, "journal_mode", "wal", error, &rc) ||
            !verify_pragma(db, "synchronous", "2", error, &rc) ||
            !verify_pragma(db, "foreign_keys", "1", error, &rc) ||
            !verify_pragma(db, "trusted_schema", "0", error, &rc) ||
            !verify_pragma(db, "wal_autocheckpoint", expected_autocheckpoint.c_str(), error, &rc))
            return fail(is_busy(rc) ? RecoveryStatus::lock_contention
                                    : RecoveryStatus::configuration_invalid,
                        "PRAGMA verification failed: " + error);
        if (config.max_page_count > 0) {
            const std::string sql =
                "PRAGMA max_page_count = " + std::to_string(config.max_page_count) + ";";
            if (!execute_sql(db, sql.c_str(), error, &rc))
                return fail(classify_rc(rc, RecoveryStatus::io_error),
                            "PRAGMA max_page_count failed: " + error);
            // SQLite never lowers max_page_count below the current page count.
            std::uint64_t effective = 0;
            if (!count_query("PRAGMA max_page_count;", effective, error) ||
                effective < config.max_page_count)
                return fail(RecoveryStatus::configuration_invalid,
                            "PRAGMA max_page_count could not be verified");
            if (effective != config.max_page_count)
                return fail(RecoveryStatus::storage_bound_exceeded,
                            "database already exceeds the configured max_page_count; raise the bound");
        }
        {
            std::uint64_t ps = 0;
            if (count_query("PRAGMA page_size;", ps, error)) {
                std::lock_guard<std::mutex> lock(queue_mutex);
                page_size = ps;
            }
        }
        if (config.integrity_check_on_open && !cmd_integrity_check(error))
            return fail(RecoveryStatus::database_corrupt, "integrity check failed: " + error);
        return recover(existed_before);
    }
};

Persistence::Persistence(PersistenceConfig config)
    : impl_(std::make_unique<Impl>(std::move(config))) {}

Persistence::~Persistence() = default;

std::string validate_persistence_config(const PersistenceConfig& c) {
    if (!c.wal_mode) return "WAL journal mode is mandatory";
    if (!c.synchronous_full) return "synchronous=FULL is mandatory";
    if (c.database_path.empty()) return "database path is empty";
    if (c.nonce_first_sequence == 0) return "nonce first sequence must be >= 1";
    if (c.nonce_epoch_floor > MAX_PERSISTENT_NONCE_EPOCH)
        return "nonce epoch floor exceeds the persistent namespace [0, 2^31-1]";
    if (c.max_candidates == 0 || c.max_templates == 0 ||
        c.max_total_submission_attempts == 0 || c.max_total_chain_evidence == 0 ||
        c.max_archived_candidates == 0 || c.max_candidate_tombstones == 0)
        return "durable storage bounds must be positive";
    if (c.legacy_migration_acknowledged && !c.legacy_migration_nonce_floor)
        return "legacy migration acknowledgement requires an explicit nonce floor";
    if (!c.legacy_migration_acknowledged && c.legacy_migration_nonce_floor)
        return "legacy migration nonce floor requires the acknowledgement flag";
    if (c.legacy_migration_nonce_floor &&
        *c.legacy_migration_nonce_floor > MAX_PERSISTENT_NONCE_EPOCH)
        return "legacy migration nonce floor exceeds the persistent namespace [0, 2^31-1]";
    if (c.max_submission_attempts_per_candidate == 0)
        return "max_submission_attempts_per_candidate must be >= 1";
    if (c.max_chain_evidence_per_candidate < MIN_CHAIN_EVIDENCE_PER_CANDIDATE)
        return "max_chain_evidence_per_candidate must be >= " +
               std::to_string(MIN_CHAIN_EVIDENCE_PER_CANDIDATE) +
               " (a block lifecycle needs confirm/mature evidence plus reorganization headroom)";
    if (c.admission_reserve == 0) return "admission_reserve must be >= 1";
    // A configuration whose soft limits are reached on an empty database
    // could never issue work: refuse it at startup instead of pausing forever.
    if (c.max_candidates <= c.admission_reserve || c.max_templates <= c.admission_reserve ||
        c.max_total_submission_attempts <= c.admission_reserve)
        return "durable candidate/template/attempt bounds must exceed admission_reserve";
    if (c.max_total_chain_evidence <=
        c.admission_reserve * PERSISTENCE_EVIDENCE_RESERVE_PER_CANDIDATE)
        return "max_total_chain_evidence must exceed admission_reserve * " +
               std::to_string(PERSISTENCE_EVIDENCE_RESERVE_PER_CANDIDATE);
    if (c.critical_reserve < 4) return "critical_reserve must be >= 4";
    if (c.max_pending_commands <= c.critical_reserve ||
        c.max_pending_completions <= c.critical_reserve)
        return "queue bounds must exceed the critical reserve";
    if (c.max_lifetime_records == 0) return "max_lifetime_records must be >= 1";
    if (c.busy_timeout_ms == 0) return "busy timeout must be positive";
    return {};
}

RecoveryResult Persistence::initialize() {
    if (const std::string problem = validate_persistence_config(impl_->config); !problem.empty()) {
        RecoveryResult result;
        result.status = RecoveryStatus::configuration_invalid;
        result.error = "invalid persistence configuration: " + problem;
        return result;
    }
    struct stat st {};
    const bool existed_before = ::stat(impl_->config.database_path.c_str(), &st) == 0;
    if (impl_->config.open_mode == PersistenceOpenMode::create_new && existed_before) {
        RecoveryResult result;
        result.status = RecoveryStatus::open_mode_mismatch;
        result.error = "create_new requested but database path already exists: " +
                       impl_->config.database_path;
        return result;
    }
    if (impl_->config.open_mode == PersistenceOpenMode::open_existing && !existed_before) {
        RecoveryResult result;
        result.status = RecoveryStatus::open_mode_mismatch;
        result.error = "open_existing requested but database path does not exist: " +
                       impl_->config.database_path;
        return result;
    }
    RecoveryResult result = impl_->open_and_recover(existed_before);
    if (recovery_status_is_fatal(result.status)) {
        if (impl_->db) {
            sqlite3_close(impl_->db);
            impl_->db = nullptr;
        }
        return result;
    }
    impl_->worker_thread = std::thread([this] { impl_->worker_loop(); });
    while (!impl_->worker_started.load(std::memory_order_acquire)) std::this_thread::yield();
    {
        std::lock_guard<std::mutex> lock(impl_->metrics_mutex);
        impl_->metrics.startup_latency_ms = steady_now_ms() - impl_->process_start_steady_ms;
        impl_->metrics.schema_version = CURRENT_SCHEMA_VERSION;
        impl_->metrics.healthy = true;
    }
    return result;
}

void Persistence::set_owner_wake(std::function<void()> notify) {
    impl_->owner_wake.set(std::move(notify));
}

void Persistence::set_critical_failure_handler(std::function<void(const std::string&)> handler) {
    std::string existing_reason;
    std::function<void(const std::string&)> installed;
    bool invoke = false;
    {
        std::lock_guard<std::mutex> lock(impl_->handler_mutex);
        impl_->critical_failure_handler = std::move(handler);
        installed = impl_->critical_failure_handler;
        if (impl_->critical_failure.load(std::memory_order_acquire)) {
            std::lock_guard<std::mutex> metrics_lock(impl_->metrics_mutex);
            existing_reason = impl_->critical_failure_reason;
            invoke = true;
        }
    }
    if (invoke && installed) installed(existing_reason);
}

bool Persistence::submit_command(PersistenceCommand&& command) {
    if (impl_->critical_failure.load(std::memory_order_acquire)) return false;
    if (!impl_->worker_started.load(std::memory_order_acquire)) return false;
    const bool critical = persistence_command_is_critical(command.type);
    const std::size_t reserve = critical ? 0 : impl_->config.critical_reserve;
    std::lock_guard<std::mutex> lock(impl_->queue_mutex);
    if (impl_->worker_stop.load(std::memory_order_relaxed)) return false;
    if (impl_->command_queue.size() + reserve >= impl_->config.max_pending_commands ||
        impl_->outstanding + reserve >= impl_->config.max_pending_completions) {
        ++impl_->backpressure_refusals;
        return false;
    }
    QueuedCommand queued;
    queued.reservation = reservation_for(command);
    queued.command = std::move(command);
    impl_->reserved.candidates += queued.reservation.candidates;
    impl_->reserved.templates += queued.reservation.templates;
    impl_->reserved.evidence += queued.reservation.evidence;
    ++impl_->outstanding;
    impl_->command_queue.push_back(std::move(queued));
    impl_->queue_cv.notify_one();
    return true;
}

std::size_t Persistence::available_slots(PersistencePriority priority) const noexcept {
    const std::size_t reserve =
        priority == PersistencePriority::critical ? 0 : impl_->config.critical_reserve;
    std::lock_guard<std::mutex> lock(impl_->queue_mutex);
    const std::size_t used_q = impl_->command_queue.size() + reserve;
    const std::size_t used_o = impl_->outstanding + reserve;
    const std::size_t free_q =
        used_q >= impl_->config.max_pending_commands ? 0 : impl_->config.max_pending_commands - used_q;
    const std::size_t free_o = used_o >= impl_->config.max_pending_completions
                                   ? 0
                                   : impl_->config.max_pending_completions - used_o;
    return std::min(free_q, free_o);
}

PersistenceCapacity Persistence::capacity() const {
    PersistenceCapacity c;
    c.available = true;
    c.healthy = !impl_->critical_failure.load(std::memory_order_acquire);
    c.critical_slots = available_slots(PersistencePriority::critical);
    c.normal_slots = available_slots(PersistencePriority::normal);
    const auto& cfg = impl_->config;
    std::lock_guard<std::mutex> lock(impl_->queue_mutex);
    auto remaining = [](std::uint64_t limit, std::uint64_t used) {
        return used >= limit ? 0 : limit - used;
    };
    c.candidates_remaining = remaining(impl_->effective_max_candidates(),
                                       impl_->durable.hot_candidates + impl_->reserved.candidates);
    c.templates_remaining = remaining(cfg.max_templates,
                                      impl_->durable.templates + impl_->reserved.templates);
    c.evidence_remaining = remaining(cfg.max_total_chain_evidence,
                                     impl_->durable.active_evidence + impl_->reserved.evidence);
    c.attempts_remaining = remaining(cfg.max_total_submission_attempts,
                                     impl_->durable_active_intentions);
    c.archived_remaining = remaining(cfg.max_archived_candidates,
                                     impl_->durable.archived_candidates);
    c.tombstones_remaining = remaining(cfg.max_candidate_tombstones,
                                       impl_->durable.tombstones);
    const std::uint64_t archived_evidence_limit =
        static_cast<std::uint64_t>(cfg.max_archived_candidates) *
        static_cast<std::uint64_t>(cfg.max_chain_evidence_per_candidate);
    const std::uint64_t archived_evidence =
        impl_->durable.evidence >= impl_->durable.active_evidence
            ? impl_->durable.evidence - impl_->durable.active_evidence
            : 0;
    c.archived_evidence_remaining = remaining(archived_evidence_limit, archived_evidence);
    c.evidence_per_candidate_limit = cfg.max_chain_evidence_per_candidate;
    const std::uint64_t reserve = cfg.admission_reserve;
    if (c.candidates_remaining <= reserve) {
        c.soft_limit_reached = true;
        c.soft_limit_reason = "durable_candidate_capacity_reserve";
    } else if (c.templates_remaining <= reserve) {
        c.soft_limit_reached = true;
        c.soft_limit_reason = "durable_template_capacity_reserve";
    } else if (c.attempts_remaining <= reserve) {
        c.soft_limit_reached = true;
        c.soft_limit_reason = "durable_attempt_capacity_reserve";
    } else if (c.evidence_remaining <= reserve * PERSISTENCE_EVIDENCE_RESERVE_PER_CANDIDATE) {
        c.soft_limit_reached = true;
        c.soft_limit_reason = "durable_evidence_capacity_reserve";
    } else if (c.tombstones_remaining <= reserve) {
        c.soft_limit_reached = true;
        c.soft_limit_reason = "candidate_tombstone_capacity_reserve";
    } else if (cfg.max_page_count > 0) {
        const std::uint64_t page_reserve =
            std::max<std::uint64_t>(64, cfg.max_page_count / 20);
        if (impl_->durable.page_count + page_reserve >= cfg.max_page_count) {
            c.soft_limit_reached = true;
            c.soft_limit_reason = "database_page_capacity_reserve";
        }
    }
    return c;
}

std::size_t Persistence::poll_completions() {
    std::size_t processed = 0;
    while (true) {
        std::function<void()> completion;
        {
            std::lock_guard<std::mutex> lock(impl_->completion_mutex);
            if (impl_->completion_queue.empty()) break;
            completion = std::move(impl_->completion_queue.front());
            impl_->completion_queue.pop_front();
        }
        {
            // The slot is released before the callback so that a completion
            // may submit its follow-up command (e.g. intention -> outcome).
            std::lock_guard<std::mutex> lock(impl_->queue_mutex);
            if (impl_->outstanding > 0) --impl_->outstanding;
        }
        completion();
        ++processed;
    }
    return processed;
}

bool Persistence::checkpoint(std::uint64_t timeout_ms) {
    auto promise = std::make_shared<std::promise<bool>>();
    auto future = promise->get_future();
    PersistenceCommand cmd;
    cmd.type = PersistenceCommandType::checkpoint;
    cmd.sync_completion = [promise](bool success, std::string) { promise->set_value(success); };
    if (!submit_command(std::move(cmd))) return false;
    return future.wait_for(std::chrono::milliseconds(timeout_ms)) == std::future_status::ready &&
           future.get();
}

bool Persistence::set_storage_saturation_async(bool storage_saturated, const std::string& reason,
                                               PersistenceCompletion completion) {
    PersistenceCommand cmd;
    cmd.type = PersistenceCommandType::record_storage_saturation;
    cmd.storage_saturated = storage_saturated;
    cmd.storage_saturation_reason = reason;
    cmd.result_completion = std::move(completion);
    return submit_command(std::move(cmd));
}

bool Persistence::integrity_check(std::string& error) {
    auto promise = std::make_shared<std::promise<std::pair<bool, std::string>>>();
    auto future = promise->get_future();
    PersistenceCommand cmd;
    cmd.type = PersistenceCommandType::integrity_check;
    cmd.sync_completion = [promise](bool success, std::string err) {
        promise->set_value({success, std::move(err)});
    };
    if (!submit_command(std::move(cmd))) {
        error = "integrity check could not be enqueued";
        return false;
    }
    auto [ok, err] = future.get();
    if (!ok) error = std::move(err);
    return ok;
}

PersistenceCounters Persistence::counters() const {
    std::lock_guard<std::mutex> lock(impl_->queue_mutex);
    return impl_->durable;
}

PersistenceMetrics Persistence::metrics() const {
    PersistenceMetrics m;
    {
        std::lock_guard<std::mutex> lock(impl_->metrics_mutex);
        m = impl_->metrics;
    }
    m.healthy = healthy();
    {
        std::lock_guard<std::mutex> lock(impl_->queue_mutex);
        m.command_queue_depth = impl_->command_queue.size();
        m.outstanding_commands = impl_->outstanding;
        m.backpressure_refusals = impl_->backpressure_refusals;
        m.rejected_writes = impl_->rejected_writes;
        m.persisted_candidates = impl_->durable.candidates;
        m.hot_candidates = impl_->durable.hot_candidates;
        m.archived_candidates = impl_->durable.archived_candidates;
        m.persisted_tombstones = impl_->durable.tombstones;
        m.persisted_templates = impl_->durable.templates;
        m.persisted_attempts = impl_->durable.attempts;
        m.active_attempts = impl_->durable.active_attempts;
        m.persisted_evidence = impl_->durable.evidence;
        m.active_evidence = impl_->durable.active_evidence;
        m.persisted_submission_intentions = impl_->durable_intentions;
        m.active_submission_intentions = impl_->durable_active_intentions;
        m.page_count = impl_->durable.page_count;
        m.database_size_bytes = impl_->durable.page_count * impl_->page_size;
    }
    {
        std::lock_guard<std::mutex> lock(impl_->completion_mutex);
        m.completion_queue_depth = impl_->completion_queue.size();
    }
    const PersistenceCapacity cap = capacity();
    m.storage_soft_limit_reached = cap.soft_limit_reached;
    const std::string wal_path = impl_->config.database_path + "-wal";
    struct stat st {};
    if (::stat(wal_path.c_str(), &st) == 0) m.wal_size_bytes = static_cast<std::uint64_t>(st.st_size);
    return m;
}

void Persistence::shutdown() {
    if (impl_->worker_thread.joinable()) {
        PersistenceCommand cmd;
        cmd.type = PersistenceCommandType::shutdown;
        if (!submit_command(std::move(cmd))) impl_->request_shutdown();
        impl_->worker_thread.join();
    }
}

bool Persistence::healthy() const noexcept {
    return !impl_->critical_failure.load(std::memory_order_acquire);
}

std::uint32_t Persistence::current_nonce_epoch() const noexcept {
    return impl_->current_epoch.load(std::memory_order_acquire);
}

std::uint32_t Persistence::next_nonce_sequence() const noexcept {
    return impl_->first_sequence.load(std::memory_order_acquire);
}

std::uint64_t Persistence::current_lifetime() const noexcept {
    return impl_->lifetime_seq.load(std::memory_order_acquire);
}

#if defined(MP_TEST_HOOKS)
namespace test_support {

void PersistenceProbe::pause_worker(Persistence& persistence) {
    std::lock_guard<std::mutex> lock(persistence.impl_->test_pause_mutex);
    persistence.impl_->test_pause_requested = true;
}

bool PersistenceProbe::wait_worker_parked(Persistence& persistence, std::uint64_t timeout_ms) {
    std::unique_lock<std::mutex> lock(persistence.impl_->test_pause_mutex);
    return persistence.impl_->test_pause_cv.wait_for(
        lock, std::chrono::milliseconds(timeout_ms),
        [&] { return persistence.impl_->test_worker_parked; });
}

void PersistenceProbe::resume_worker(Persistence& persistence) {
    {
        std::lock_guard<std::mutex> lock(persistence.impl_->test_pause_mutex);
        persistence.impl_->test_pause_requested = false;
    }
    persistence.impl_->test_pause_cv.notify_all();
}

sqlite3* PersistenceProbe::raw_handle(Persistence& persistence) {
    return persistence.impl_->db;
}

void PersistenceProbe::skip_write_revalidation(Persistence& persistence, bool skip) {
    persistence.impl_->test_skip_write_revalidation.store(skip, std::memory_order_release);
}

} // namespace test_support
#endif

} // namespace tst::micropool
