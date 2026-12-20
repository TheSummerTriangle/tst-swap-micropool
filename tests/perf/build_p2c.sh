#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# MP-007B P2-C bench build: links against the PRODUCTION library of a Release
# CMake build tree.
# usage: build_p2c.sh <src-tree> <release-build-dir> <out-dir>
set -e
SRC=$1; B=$2; OUT=$3
mkdir -p "$OUT"
FLAGS="-O3 -DNDEBUG -std=c++20 -Wall -Wextra -I$SRC/tests -I$SRC/include -I$SRC/third_party/yyjson -I$SRC/third_party/sqlite"
LIBS="$B/libtst_micropool.a $B/libtst_micropool_yyjson.a $B/libtst_micropool_blake2.a $B/libtst_micropool_sqlite.a -lpthread"
c++ $FLAGS "$SRC/tests/perf/mp007b_p2c_micro.cpp" -o "$OUT/mp007b-p2c-micro" $LIBS
c++ $FLAGS "$SRC/tests/perf/mp007b_p2c_phases.cpp" -o "$OUT/mp007b-p2c-phases" $LIBS
