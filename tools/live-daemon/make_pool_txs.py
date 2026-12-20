#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 TST Swap MicroPool contributors
"""MP-008B: put real transactions into the isolated daemon's mempool and
capture the daemon's own templates as it grows.

Runs on the host; the throwaway wallet-RPC is reached with `podman exec`
inside the daemon container. Read-side captures only (via capture_rpc.py);
the transactions are created and relayed by the throwaway wallet to the
isolated regtest daemon, exactly as a user would.

  make_pool_txs.py <rpc-port> <outdir> <wallet-address> <tx-count>
"""
import json
import pathlib
import subprocess
import sys
import time

HERE = pathlib.Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import capture_rpc  # noqa: E402


def wallet(method, params=None):
    body = json.dumps({"jsonrpc": "2.0", "id": "0", "method": method,
                       "params": params or {}})
    out = subprocess.run(
        ["podman", "exec", "mp008b-daemon", "curl", "-s", "--max-time", "300",
         "http://127.0.0.1:18960/json_rpc", "-d", body],
        check=True, capture_output=True, text=True).stdout
    return json.loads(out)


def main():
    port, outdir, address, count = int(sys.argv[1]), pathlib.Path(sys.argv[2]), sys.argv[3], int(sys.argv[4])
    outdir.mkdir(parents=True, exist_ok=True)

    def capture(name, method, params=None):
        request = capture_rpc.build_request(method, params or {})
        response = capture_rpc.roundtrip(port, request)
        (outdir / f"{name}.request.http").write_bytes(request)
        (outdir / f"{name}.response.http").write_bytes(response)
        return json.loads(response.split(b"\r\n\r\n", 1)[1])

    wallet("open_wallet", {"filename": "w1", "password": ""})
    wallet("refresh")
    balance = wallet("get_balance", {"account_index": 0})["result"]
    print("balance", {k: balance[k] for k in ("balance", "unlocked_balance")}, flush=True)

    capture("00-pool-empty-gbt", "getblocktemplate", {"wallet_address": address, "reserve_size": 8})
    for n in range(1, count + 1):
        reply = wallet("transfer", {"destinations": [{"amount": 1000000000, "address": address}],
                                    "priority": 1, "get_tx_key": False, "do_not_relay": False})
        if "error" in reply:
            print("transfer", n, "failed:", json.dumps(reply["error"]), flush=True)
            break
        print("transfer", n, "tx", reply["result"]["tx_hash"], flush=True)
        time.sleep(2)
        pool = capture(f"{n:02d}-txpool-{n}", "get_transaction_pool")
        capture(f"{n:02d}-get_info-pool-{n}", "get_info")
        tpl = capture(f"{n:02d}-gbt-pool-{n}", "getblocktemplate",
                      {"wallet_address": address, "reserve_size": 8})
        print("pool tx:", len(pool.get("transactions", [])),
              "template ok:", "result" in tpl, flush=True)


if __name__ == "__main__":
    main()
