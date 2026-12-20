#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-or-later
# MP-008B: start the isolated official-daemon container.
#   run-daemon.sh <workdir> <host-rpc-port> <fixed-difficulty> [--keep-fakechain]
# The daemon runs --regtest --offline inside a private container network
# namespace. Only its RPC port is published, and only on 127.0.0.1.
# Data lives in <workdir>/data and is disposable. No production path is mounted.
set -euo pipefail
work=$1; port=$2; diff=$3; shift 3
extra=("$@")
case "$port" in 14650|14651|19950|29950|39950|19949|19951) echo "refusing default service port $port" >&2; exit 2;; esac
mkdir -p "$work/data"
exec podman run -d --name mp008b-daemon --replace \
  --memory ${MP_DAEMON_MEM:-2g} --cpus 2 --pids-limit 512 \
  -p "127.0.0.1:${port}:18950" \
  -v "$work/build/bin:/opt/swap:ro,Z" -v "$work/data:/data:Z" \
  localhost/mp008b-swap-build:ubuntu22.04 \
  /opt/swap/swapd --regtest --offline --non-interactive \
    --fixed-difficulty "$diff" "${extra[@]}" \
    --data-dir /data/chain --log-file /data/swapd.log --log-level 1 \
    --rpc-bind-ip 0.0.0.0 --rpc-bind-port 18950 --confirm-external-bind \
    --p2p-bind-ip 127.0.0.1 --p2p-bind-port 18949 --no-igd --hide-my-port --no-zmq
