/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 TST Swap MicroPool contributors
 *
 * MP-006-R3 / R3-G (AUD-P2 SQLite findings): compile-options regression for
 * the vendored SQLite static library. R2 defined SQLITE_ENABLE_FTS5=0 etc.,
 * which SQLite treats as "defined" (feature ENABLED). This test fails if any
 * unwanted feature is compiled in, if a required hardening option is missing,
 * or if the version differs from the provenance record.
 */
#include <stdio.h>
#include <string.h>

#include "sqlite3.h"

static int checks = 0;
static int failures = 0;

static void check(int ok, const char* why) {
    ++checks;
    if (!ok) {
        ++failures;
        fprintf(stderr, "FAIL: %s\n", why);
    }
}

static int has_option(sqlite3* db, const char* name) {
    sqlite3_stmt* s = NULL;
    int found = 0;
    if (sqlite3_prepare_v2(db, "PRAGMA compile_options", -1, &s, NULL) != SQLITE_OK) return -1;
    while (sqlite3_step(s) == SQLITE_ROW) {
        const char* opt = (const char*)sqlite3_column_text(s, 0);
        if (opt && strcmp(opt, name) == 0) found = 1;
    }
    sqlite3_finalize(s);
    return found;
}

static int has_option_prefix(sqlite3* db, const char* prefix) {
    sqlite3_stmt* s = NULL;
    int found = 0;
    if (sqlite3_prepare_v2(db, "PRAGMA compile_options", -1, &s, NULL) != SQLITE_OK) return -1;
    while (sqlite3_step(s) == SQLITE_ROW) {
        const char* opt = (const char*)sqlite3_column_text(s, 0);
        if (opt && strncmp(opt, prefix, strlen(prefix)) == 0) found = 1;
    }
    sqlite3_finalize(s);
    return found;
}

static int exec_fails(sqlite3* db, const char* sql) {
    char* err = NULL;
    const int rc = sqlite3_exec(db, sql, NULL, NULL, &err);
    sqlite3_free(err);
    return rc != SQLITE_OK;
}

int main(void) {
    sqlite3* db = NULL;
    if (sqlite3_open(":memory:", &db) != SQLITE_OK) {
        fprintf(stderr, "FAIL: open\n");
        return 1;
    }
    /* Version pinned by third_party/README.md and docs/PROVENANCE.md. */
    check(strcmp(sqlite3_libversion(), "3.55.0") == 0, "SQLite version is 3.55.0");
    check(strcmp(sqlite3_libversion(), SQLITE_VERSION) == 0, "header and library versions match");

    /* Required hardening / configuration. */
    check(has_option(db, "THREADSAFE=1") == 1, "THREADSAFE=1");
    check(has_option(db, "DEFAULT_MEMSTATUS=0") == 1, "DEFAULT_MEMSTATUS=0");
    check(has_option(db, "DQS=0") == 1, "DQS=0 (no double-quoted string literals)");
    /* SQLITE_TRUSTED_SCHEMA=0 is not listed by PRAGMA compile_options in
     * 3.55.0; verify the effective compile-time default on a fresh
     * connection instead (the store also sets and verifies it at runtime). */
    {
        sqlite3_stmt* s = NULL;
        int trusted = -1;
        if (sqlite3_prepare_v2(db, "PRAGMA trusted_schema", -1, &s, NULL) == SQLITE_OK &&
            sqlite3_step(s) == SQLITE_ROW)
            trusted = sqlite3_column_int(s, 0);
        sqlite3_finalize(s);
        check(trusted == 0, "compile-time default trusted_schema=OFF (SQLITE_TRUSTED_SCHEMA=0)");
    }
    check(has_option(db, "DEFAULT_FOREIGN_KEYS") == 1, "DEFAULT_FOREIGN_KEYS");
    check(has_option(db, "OMIT_LOAD_EXTENSION") == 1, "OMIT_LOAD_EXTENSION");
    check(has_option(db, "OMIT_JSON") == 1, "OMIT_JSON");
    check(has_option(db, "OMIT_DEPRECATED") == 1, "OMIT_DEPRECATED");
    check(has_option(db, "OMIT_SHARED_CACHE") == 1, "OMIT_SHARED_CACHE");
    check(has_option(db, "MAX_MMAP_SIZE=0") == 1, "MAX_MMAP_SIZE=0");

    /* Unwanted features must be absent: no ENABLE_* for them at all (the R2
     * defect was ENABLE_FTS5=0 etc., reported as present by SQLite). */
    check(has_option_prefix(db, "ENABLE_FTS") == 0, "no ENABLE_FTS* compile option");
    check(has_option_prefix(db, "ENABLE_RTREE") == 0, "no ENABLE_RTREE compile option");
    check(has_option_prefix(db, "ENABLE_JSON") == 0, "no ENABLE_JSON* compile option");
    check(has_option_prefix(db, "ENABLE_GEOPOLY") == 0, "no ENABLE_GEOPOLY compile option");
    check(has_option_prefix(db, "ENABLE_LOAD_EXTENSION") == 0, "no ENABLE_LOAD_EXTENSION");

    /* Behavioral probes: the features are really absent. */
    check(exec_fails(db, "CREATE VIRTUAL TABLE f USING fts5(x)"), "FTS5 unavailable");
    check(exec_fails(db, "CREATE VIRTUAL TABLE f4 USING fts4(x)"), "FTS4 unavailable");
    check(exec_fails(db, "CREATE VIRTUAL TABLE r USING rtree(id,a,b)"), "R-Tree unavailable");
    check(exec_fails(db, "SELECT json('{}')"), "JSON functions unavailable");
    check(exec_fails(db, "SELECT load_extension('x')"), "load_extension unavailable");
    /* Control: ordinary SQL still works. */
    check(!exec_fails(db, "CREATE TABLE t(a INTEGER PRIMARY KEY, b TEXT); INSERT INTO t(b) VALUES('x');"),
          "control: ordinary SQL works");

    /* DEFENSIVE can be enabled and is reported back. */
    int defensive = -1;
    check(sqlite3_db_config(db, SQLITE_DBCONFIG_DEFENSIVE, 1, &defensive) == SQLITE_OK && defensive == 1,
          "SQLITE_DBCONFIG_DEFENSIVE enables");
    check(exec_fails(db, "PRAGMA writable_schema=ON; UPDATE sqlite_schema SET sql=sql;"),
          "DEFENSIVE blocks direct schema writes");

    sqlite3_close(db);
    if (failures) {
        fprintf(stderr, "sqlite-compile-options: %d of %d checks failed\n", failures, checks);
        return 1;
    }
    printf("sqlite-compile-options: %d checks passed\n", checks);
    return 0;
}
