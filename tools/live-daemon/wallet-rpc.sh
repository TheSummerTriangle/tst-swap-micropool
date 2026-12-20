#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-or-later
# MP-008B: call the throwaway wallet-RPC inside the isolated daemon container.
#   wallet-rpc.sh <method> [json-params]
set -euo pipefail
method=$1
params=${2:-}
if [ -z "$params" ]; then params='{}'; fi
exec podman exec mp008b-daemon curl -s --max-time 180 http://127.0.0.1:18960/json_rpc \
  -d "{\"jsonrpc\":\"2.0\",\"id\":\"0\",\"method\":\"${method}\",\"params\":${params}}"
