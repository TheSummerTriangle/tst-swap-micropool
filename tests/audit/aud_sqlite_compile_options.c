// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Swap MicroPool contributors
// MP-006-AUDIT-001: print effective SQLite compile options of the vendored
// static library and probe whether FTS5 / R-Tree / JSON / concat_ws are
// compiled in despite CMakeLists.txt SQLITE_ENABLE_FTS5=0 / RTREE=0 / JSON1=0.
// Build: gcc -I<src>/third_party/sqlite -DSQLITE_THREADSAFE=1 aud_sqlite_compile_options.c
//        -L<build> -ltst_micropool_sqlite -lpthread -lm
#include <stdio.h>
#include "sqlite3.h"
int main(void){sqlite3*db;sqlite3_stmt*s;sqlite3_open(":memory:",&db);sqlite3_prepare_v2(db,"PRAGMA compile_options",-1,&s,0);while(sqlite3_step(s)==SQLITE_ROW)printf("%s\n",sqlite3_column_text(s,0));sqlite3_finalize(s);
const char*q[]={"CREATE VIRTUAL TABLE f USING fts5(x)","CREATE VIRTUAL TABLE r USING rtree(id,a,b)","SELECT json('{}')","SELECT concat_ws(',',1,2)"};for(int i=0;i<4;i++){char*e=0;int rc=sqlite3_exec(db,q[i],0,0,&e);printf("probe[%s] rc=%d %s\n",q[i],rc,e?e:"");sqlite3_free(e);}
printf("version=%s\n",sqlite3_libversion());sqlite3_close(db);return 0;}
