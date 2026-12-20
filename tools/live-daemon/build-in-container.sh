#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-or-later
set -euo pipefail
cd /work/build
cmake -S /work/src -B . -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTS=OFF -DBUILD_GUI_DEPS=OFF \
  -DSTATIC=OFF -DARCH=x86-64 -DUSE_DEVICE_TREZOR=OFF -DCMAKE_POLICY_VERSION_MINIMUM=3.5 -DMANUAL_SUBMODULES=1 -G "Unix Makefiles"
nice -n 15 make -j4 daemon simplewallet wallet_rpc_server
echo BUILD_DONE
