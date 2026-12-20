#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# MP-007A bench build: links against the PRODUCTION library (no MP_TEST_HOOKS)
# of an existing Release CMake build tree.
# usage: build.sh <src-tree> <release-build-dir> <out-dir>
set -e
SRC=$1; B=$2; OUT=$3
mkdir -p "$OUT"
FLAGS="-O3 -DNDEBUG -std=c++20 -Wall -Wextra -I$SRC/tests -I$SRC/include -I$SRC/third_party/yyjson -I$SRC/third_party/sqlite"
LIBS="$B/libtst_micropool.a $B/libtst_micropool_yyjson.a $B/libtst_micropool_blake2.a $B/libtst_micropool_sqlite.a -lpthread"
c++ $FLAGS "$SRC/tests/perf/mp007a_persistence_bench.cpp" -o "$OUT/mp007a-persistence-bench" $LIBS
c++ $FLAGS "$SRC/tests/perf/mp007a_server_bench.cpp" -o "$OUT/mp007a-server-bench" $LIBS
