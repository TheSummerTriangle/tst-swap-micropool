// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Swap MicroPool contributors
#define main aud3_probe_main_unused
#include "audit/aud3_persistence_closure.cpp"
#undef main

namespace {

struct Snapshot {
    std::string schema;
    std::string provenance;
    std::string floor;
    std::string index_sql;
    std::string nonce_epoch;
    std::string lifetimes;
    std::string tombstones;
    std::string candidates;
    std::string templates;
    std::string journal_mode;
    std::string integrity;
};

Snapshot snapshot(const std::string& path) {
    checkpoint(path);
    Raw raw(path);
    Snapshot s;
    s.schema = raw.scalar("SELECT value FROM metadata WHERE key='schema_version';");
    s.provenance = raw.scalar("SELECT value FROM metadata WHERE key='database_provenance';");
    s.floor = raw.scalar("SELECT value FROM metadata WHERE key='database_nonce_floor';");
    s.index_sql = raw.scalar(
        "SELECT COALESCE((SELECT sql FROM sqlite_master WHERE type='index' "
        "AND name='idx_candidate_tombstones_sequence'), '<missing>');");
    s.nonce_epoch = raw.scalar(
        "SELECT epoch||'/'||next_sequence||'/'||allocated_count||'/'||lifetime_seq "
        "FROM nonce_epoch WHERE key='current';");
    s.lifetimes = raw.scalar("SELECT COUNT(*) FROM process_lifetimes;");
    s.tombstones = raw.scalar(
        "SELECT COALESCE(group_concat(hex(canonical_block_hash)||':'||admission_sequence||':'||"
        "height||':'||nonce8||':'||epoch||':'||reason, ','), '') FROM "
        "(SELECT * FROM candidate_tombstones ORDER BY admission_sequence);");
    s.candidates = raw.scalar(
        "SELECT COUNT(*)||'/'||COALESCE(SUM(archived),0) FROM candidates;");
    s.templates = raw.scalar("SELECT COUNT(*) FROM templates;");
    s.journal_mode = raw.scalar("PRAGMA journal_mode;");
    s.integrity = raw.scalar("PRAGMA integrity_check;");
    return s;
}

void check(const std::string& id, bool ok, const std::string& detail) {
    record("REQUIRED", ok, id, detail);
}

void downgrade_v4(const std::string& path, const char* provenance = nullptr,
                  const char* floor = nullptr, const char* version = "4") {
    Raw raw(path);
    raw.exec("ALTER TABLE chain_evidence DROP COLUMN replacement_hash;");
    raw.exec("DROP INDEX idx_candidate_tombstones_sequence;");
    if (provenance)
        raw.exec(std::string("UPDATE metadata SET value='") + provenance +
                 "' WHERE key='database_provenance';");
    if (floor)
        raw.exec(std::string("UPDATE metadata SET value='") + floor +
                 "' WHERE key='database_nonce_floor';");
    raw.exec(std::string("UPDATE metadata SET value='") + version +
             "' WHERE key='schema_version';");
}

std::string query_plan(const std::string& path, const std::string& sql) {
    sqlite3* db = nullptr;
    if (sqlite3_open_v2(path.c_str(), &db, SQLITE_OPEN_READWRITE, nullptr) != SQLITE_OK)
        throw std::runtime_error("plan open failed");
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(db, ("EXPLAIN QUERY PLAN " + sql).c_str(), -1, &stmt, nullptr) !=
        SQLITE_OK) {
        sqlite3_close(db);
        throw std::runtime_error("plan prepare failed");
    }
    std::string out;
    while (sqlite3_step(stmt) == SQLITE_ROW) {
        const unsigned char* t = sqlite3_column_text(stmt, 3);
        if (!out.empty()) out += " | ";
        out += t ? reinterpret_cast<const char*>(t) : "";
    }
    sqlite3_finalize(stmt);
    sqlite3_close(db);
    return out;
}

constexpr const char* SEQ_LOOKUP =
    "SELECT 1 FROM candidates WHERE admission_sequence = ?1 "
    "UNION ALL SELECT 1 FROM candidate_tombstones WHERE admission_sequence = ?1 "
    "LIMIT 1;";

void expect_v4_failure(const std::string& path, const PersistenceConfig& cfg,
                       const std::string& tamper_sql, const std::string& id,
                       const std::string& needle) {
    {
        Raw raw(path);
        raw.exec(tamper_sql);
    }
    const Snapshot before = snapshot(path);
    const std::string bytes_before = file_digest(path);
    const RecoveryResult r = open_once(cfg);
    const Snapshot after = snapshot(path);
    const std::string bytes_after = file_digest(path);
    check(id + "a", r.status == RecoveryStatus::database_corrupt,
          id + ": v4 migration refused with database_corrupt: " + st(r.status) + " " + r.error);
    check(id + "b", r.error.find(needle) != std::string::npos,
          id + ": diagnostic contains '" + needle + "': " + r.error);
    check(id + "c", bytes_after == bytes_before,
          id + ": failed migration left database bytes unchanged");
    check(id + "d",
          after.schema == "4" && after.index_sql == "<missing>" &&
              after.provenance == before.provenance && after.floor == before.floor &&
              after.nonce_epoch == before.nonce_epoch && after.lifetimes == before.lifetimes &&
              after.tombstones == before.tombstones && after.candidates == before.candidates &&
              after.templates == before.templates,
          id + ": failed migration preserved schema, metadata, rows and reservation");
    check(id + "e", after.integrity == "ok",
          id + ": database remains structurally intact: " + after.integrity);
}

void build_v4_with_tombstones(const std::string& path, PersistenceConfig& cfg) {
    remove_db(path);
    cfg.database_path = path;
    Genuine c1 = make_genuine(16276122, 176515, 1);
    Genuine c2 = make_genuine(16276123, 176518, 2);
    {
        Store s(cfg);
        if (!s.ok()) throw std::runtime_error("fixture store open failed: " + s.init().error);
        if (retire(s, c1).status != WS::committed || retire(s, c2).status != WS::committed)
            throw std::runtime_error("fixture retirement failed");
    }
    downgrade_v4(path);
}

void probe_successful_migration() {
    std::cout << "\n== P1-D migration success and invariants\n";
    const std::string path = fresh("p1d_migrate_ok");
    PersistenceConfig cfg = base_config(path);
    cfg.max_candidates = 4;
    cfg.max_archived_candidates = 8;
    cfg.nonce_epoch_floor = 11;
    remove_db(path);
    cfg.database_path = path;
    Genuine c1 = make_genuine(16276122, 176515, 1);
    Genuine c2 = make_genuine(16276123, 176518, 2);
    Genuine c3 = make_genuine(16276124, 176521, 3);
    {
        Store s(cfg);
        check("S0", s.ok(), "fresh v5 database opens: " + s.init().error);
        if (!s.ok()) return;
        check("S0b", s.write(admit_cmd(c3)).status == WS::committed,
              "hot candidate seq 3 admitted");
        check("S0c", retire(s, c2).status == WS::committed &&
                         retire(s, c1).status == WS::committed,
              "candidates seq 1 and 2 archived with tombstones");
        check("S0d", s.p().counters().hot_candidates == 1 &&
                         s.p().counters().archived_candidates == 2 &&
                         s.p().counters().tombstones == 2,
              "pre-migration counts: hot=1 archived=2 tombstones=2");
    }
    downgrade_v4(path);
    const Snapshot before = snapshot(path);
    check("S1", before.schema == "4" && before.index_sql == "<missing>",
          "faithful v4 fixture has schema 4 without sequence index");
    const RecoveryResult r = open_once(cfg);
    Snapshot after = snapshot(path);
    check("S2", r.status == RecoveryStatus::recovered_from_crash,
          "v4 -> v5 migration recovers: " + st(r.status) + " " + r.error);
    check("S3", r.nonce_epoch.epoch == 12 &&
                    r.durable_counts.candidates == 3 &&
                    r.durable_counts.hot_candidates == 1 &&
                    r.durable_counts.archived_candidates == 2 &&
                    r.durable_counts.tombstones == 2 &&
                    r.max_admission_sequence == 3,
          "post-migration recovery identity/counts preserved: epoch=" +
              std::to_string(r.nonce_epoch.epoch));
    check("S4", after.schema == "6" &&
                    after.index_sql.find("CREATE UNIQUE INDEX") != std::string::npos &&
                    after.index_sql.find("candidate_tombstones(admission_sequence)") !=
                        std::string::npos,
          "migrated schema is v6 with UNIQUE admission_sequence index: " + after.index_sql);
    check("S5", after.provenance == "native-r4" && after.floor == "11",
          "nonce provenance and floor preserved: " + after.provenance + "/" + after.floor);
    check("S6", after.tombstones == before.tombstones &&
                    after.candidates == before.candidates &&
                    after.templates == before.templates,
          "candidate/template/tombstone rows unchanged by migration");
    check("S7", after.nonce_epoch != before.nonce_epoch &&
                    std::stoll(after.lifetimes) == std::stoll(before.lifetimes) + 1 &&
                    after.journal_mode == "wal" && after.integrity == "ok",
          "reservation advanced once, WAL retained, integrity ok: " + after.nonce_epoch + "/" +
              after.lifetimes + "/" + after.journal_mode);
    const std::string plan = query_plan(path, SEQ_LOOKUP);
    check("S8", plan.find("SEARCH candidate_tombstones USING COVERING INDEX "
                          "idx_candidate_tombstones_sequence") != std::string::npos,
          "admission sequence lookup uses covering index: " + plan);

    {
        Store s(cfg);
        check("S9", s.ok(), "migrated database reopens: " + s.init().error);
        if (s.ok()) {
            const auto dup = s.write(admit_cmd(c1));
            check("S9a", dup.status == WS::rejected_duplicate,
                  "migrated tombstone identity still rejected as duplicate: " + st(dup.status));
            const auto fresh3 = s.write(admit_cmd(c3));
            check("S9b", fresh3.status != WS::committed,
                  "already-admitted hot identity stays rejected");
        }
    }
    after = snapshot(path);
    check("S10", after.schema == "6" && after.integrity == "ok" &&
                     after.journal_mode == "wal",
          "post-migration reopen keeps schema/durability: " + after.integrity);
}

void probe_sequence_refusal() {
    std::cout << "\n== P1-D migrated v5 refuses reused tombstoned sequence\n";
    const std::string path = fresh("p1d_seq_refuse");
    PersistenceConfig cfg = base_config(path);
    cfg.max_candidates = 4;
    cfg.max_archived_candidates = 1;
    remove_db(path);
    cfg.database_path = path;
    Genuine c1 = make_genuine(16276122, 176515, 1);
    Genuine c2 = make_genuine(16276123, 176518, 2);
    Genuine c3_pruned = make_genuine(16276124, 176521, 2);
    Genuine c3_next = make_genuine(16276124, 176521, 3);
    {
        Store s(cfg);
        check("R0", s.ok() && retire(s, c2).status == WS::committed &&
                        retire(s, c1).status == WS::committed,
              "candidate seq 2 archived then pruned to tombstone");
    }
    downgrade_v4(path);
    const RecoveryResult r = open_once(cfg);
    check("R1", r.status == RecoveryStatus::recovered_from_crash,
          "v4 -> v5 migration with pruned tombstone succeeds: " + st(r.status) + " " + r.error);
    {
        Store s(cfg);
        check("R2", s.ok(), "migrated store opens: " + s.init().error);
        if (!s.ok()) return;
        const auto reuse = s.write(admit_cmd(c3_pruned));
        check("R3", reuse.status == WS::rejected_precondition && s.p().healthy(),
              "new identity at tombstoned sequence 2 refused non-latching: " +
                  st(reuse.status) + " " + reuse.error);
        const auto next = s.write(admit_cmd(c3_next));
        check("R4", next.status == WS::committed,
              "fresh sequence 3 commits: " + st(next.status) + " " + next.error);
        const auto dup = s.write(admit_cmd(c2));
        check("R5", dup.status == WS::rejected_duplicate && s.p().healthy(),
              "pruned canonical identity remains duplicate: " + st(dup.status));
    }
}

void probe_provenance_preserved() {
    std::cout << "\n== P1-D legacy provenance preserved across v4 -> v5\n";
    const std::string path = fresh("p1d_provenance");
    PersistenceConfig create = base_config(path);
    create.nonce_epoch_floor = 37;
    remove_db(path);
    create.database_path = path;
    {
        Persistence p(create);
        const auto r = p.initialize();
        check("P0", r.status == RecoveryStatus::clean_start && r.nonce_epoch.epoch == 37,
              "fresh fixture reserves floor epoch 37: " + st(r.status));
        p.shutdown();
    }
    downgrade_v4(path, "legacy-v2-acknowledged", "37");
    const Snapshot before = snapshot(path);
    PersistenceConfig cfg = base_config(path);
    cfg.nonce_epoch_floor = 0;
    const RecoveryResult r = open_once(cfg);
    const Snapshot after = snapshot(path);
    check("P1", r.status == RecoveryStatus::recovered_from_crash && r.nonce_epoch.epoch == 38,
          "legacy v4 migrates without acknowledgement and advances epoch: " + st(r.status) +
              " " + r.error);
    check("P2", after.schema == "6" &&
                    after.provenance == "legacy-v2-acknowledged" && after.floor == "37" &&
                    before.provenance == "legacy-v2-acknowledged",
          "legacy provenance and floor preserved verbatim: " + after.provenance + "/" + after.floor);
    const RecoveryResult reopen = open_once(cfg);
    check("P3", reopen.status == RecoveryStatus::recovered_from_crash &&
                    reopen.nonce_epoch.epoch == 39,
          "migrated legacy database reopens without flags: " + st(reopen.status) + " " +
              reopen.error);
}

void probe_migration_failures() {
    std::cout << "\n== P1-D duplicate/corrupt v4 migration refusal and rollback\n";
    struct Case {
        const char* id;
        const char* tamper;
        const char* needle;
    };
    const std::vector<Case> cases = {
        {"F1", "INSERT INTO candidate_tombstones VALUES (CAST(zeroblob(31)||x'ee' AS BLOB), "
               "2, 16276124, 5, 0, 0, 'matured');",
         "duplicate candidate tombstone admission_sequence"},
        {"F2", "UPDATE candidate_tombstones SET reason='' WHERE admission_sequence=2;",
         "invalid tombstone"},
        {"F3", "UPDATE candidate_tombstones SET epoch=epoch+7 WHERE admission_sequence=2;",
         "invalid tombstone"},
        {"F4", "UPDATE candidate_tombstones SET height=1 WHERE admission_sequence=1;",
         "conflicts with retained candidate"},
        {"F5", "DELETE FROM candidate_tombstones WHERE admission_sequence=1;",
         "missing its matching tombstone"},
        {"F6", "UPDATE candidate_tombstones SET admission_sequence=0 WHERE admission_sequence=2;",
         "invalid tombstone"},
    };
    for (const auto& c : cases) {
        const std::string path = fresh(std::string("p1d_fail_") + c.id);
        PersistenceConfig cfg = base_config(path);
        cfg.max_candidates = 4;
        cfg.max_archived_candidates = 8;
        build_v4_with_tombstones(path, cfg);
        expect_v4_failure(path, cfg, c.tamper, c.id, c.needle);
    }

    {
        const std::string path = fresh("p1d_fail_server");
        PersistenceConfig cfg = base_config(path);
        cfg.max_candidates = 4;
        cfg.max_archived_candidates = 8;
        build_v4_with_tombstones(path, cfg);
        {
            Raw raw(path);
            raw.exec("INSERT INTO candidate_tombstones VALUES "
                     "(CAST(zeroblob(31)||x'ef' AS BLOB), 2, 16276124, 5, 0, 0, 'matured');");
        }
        const Snapshot before = snapshot(path);
        const bool refused = server_refuses(cfg, RecoveryStatus::database_corrupt);
        const Snapshot after = snapshot(path);
        check("F7", refused && after.schema == "4" && after.index_sql == "<missing>" &&
                        after.nonce_epoch == before.nonce_epoch &&
                        after.lifetimes == before.lifetimes &&
                        after.tombstones == before.tombstones,
              "server refuses duplicate v4 before listener/reservation and leaves it unchanged");
    }

    struct IndexCase {
        const char* id;
        const char* what;
        const char* sql;
        const char* needle;
    };
    const std::vector<IndexCase> index_cases = {
        {"F8", "missing required index",
         "DROP INDEX idx_candidate_tombstones_sequence;",
         "missing required index"},
        {"F9", "wrong definition: non-unique index",
         "DROP INDEX idx_candidate_tombstones_sequence; "
         "CREATE INDEX idx_candidate_tombstones_sequence "
         "ON candidate_tombstones(admission_sequence);",
         "is not UNIQUE"},
        {"F10", "wrong definition: unique index on wrong column",
         "DROP INDEX idx_candidate_tombstones_sequence; "
         "CREATE UNIQUE INDEX idx_candidate_tombstones_sequence "
         "ON candidate_tombstones(height);",
         "admission_sequence as its sole key column"},
        {"F11", "partial unique index on admission_sequence",
         "DROP INDEX idx_candidate_tombstones_sequence; "
         "CREATE UNIQUE INDEX idx_candidate_tombstones_sequence "
         "ON candidate_tombstones(admission_sequence) WHERE admission_sequence > 0;",
         "must be non-partial"},
        {"F12", "composite unique index starting with admission_sequence",
         "DROP INDEX idx_candidate_tombstones_sequence; "
         "CREATE UNIQUE INDEX idx_candidate_tombstones_sequence "
         "ON candidate_tombstones(admission_sequence, height);",
         "admission_sequence as its sole key column"},
    };
    for (const auto& c : index_cases) {
        const std::string path = fresh(std::string("p1d_index_") + c.id);
        PersistenceConfig cfg = base_config(path);
        remove_db(path);
        cfg.database_path = path;
        { Store s(cfg); }
        {
            Raw raw(path);
            raw.exec(c.sql);
        }
        const Snapshot before = snapshot(path);
        const std::string bytes_before = file_digest(path);
        const RecoveryResult r = open_once(cfg);
        const Snapshot after = snapshot(path);
        check(c.id, r.status == RecoveryStatus::database_corrupt &&
                        r.error.find(c.needle) != std::string::npos &&
                        file_digest(path) == bytes_before &&
                        after.schema == "6" && after.index_sql == before.index_sql &&
                        after.nonce_epoch == before.nonce_epoch &&
                        after.lifetimes == before.lifetimes &&
                        after.tombstones == before.tombstones,
              std::string(c.what) + " fails closed unchanged: " + st(r.status) + " " + r.error);
    }
}

} // namespace

int main(int argc, char** argv) {
    try {
        if (argc < 2) throw std::runtime_error("usage: mp007d-schema-v5-tests <fixture-dir>");
        g_fixture_dir = argv[1];
        g_base = (fs::temp_directory_path() / ("mp007d_v5_" + std::to_string(mp_net::process_id()))).string();
        probe_successful_migration();
        probe_sequence_refusal();
        probe_provenance_preserved();
        probe_migration_failures();
        std::cout << "\nmp007d-schema-v5: " << passes << " passed, " << failures
                  << " failed\n";
        for (auto& e : fs::directory_iterator(fs::temp_directory_path()))
            if (e.path().filename().string().rfind(
                    "mp007d_v5_" + std::to_string(mp_net::process_id()), 0) == 0) {
                std::error_code ec;
                fs::remove(e.path(), ec);
            }
        return failures > 125 ? 125 : failures;
    } catch (const std::exception& ex) {
        std::cerr << "mp007d-schema-v5 aborted: " << ex.what() << '\n';
        return 126;
    }
}
