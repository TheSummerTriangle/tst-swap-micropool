#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 TST Swap MicroPool contributors
"""MP-008B: bootstrap a DISPOSABLE regtest chain on the isolated daemon.

This is test-chain scaffolding, not MicroPool functionality and not a miner.
The MicroPool server never calls submitblock (it is structurally absent from
--live-isolated). Here the harness itself plays the part of a block finder so
that the throwaway chain has spendable outputs and mempool transactions.

Why this exists: on the official v3.4.1 daemon `generateblocks` cannot work in
regtest (every regtest block after genesis is v11 and needs a genuine
Cuckaroo29S cycle; `generateblocks` hashes an all-zero cycle forever), so each
block needs a real 32-edge proof. The CPU solver is loaded through ctypes from
a library built from the TST CPU-RP research sources (see the receipts README
for hashes); it is research code and is not part of this repository.

Guards: loopback only; refuses default service ports; refuses to act unless
get_info says nettype == "fakechain".

  bootstrap_chain.py <rpc-port> <solver.so> <wallet-address> <target-height> [threads]
"""
import ctypes
import json
import socket
import sys
import time

DEFAULT_PORTS = {14650, 14651, 19949, 19950, 19951, 29949, 29950, 29952, 39949, 39950}


def rpc(port, method, params=None, timeout=120):
    body = json.dumps({"jsonrpc": "2.0", "id": "0", "method": method,
                       "params": params if params is not None else {}}).encode()
    request = (b"POST /json_rpc HTTP/1.1\r\nHost: 127.0.0.1\r\nContent-Type: application/json\r\n"
               b"Content-Length: " + str(len(body)).encode() + b"\r\nConnection: close\r\n\r\n" + body)
    sock = socket.create_connection(("127.0.0.1", port), timeout=timeout)
    sock.sendall(request)
    data = b""
    while True:
        chunk = sock.recv(1 << 16)
        if not chunk:
            break
        data += chunk
    sock.close()
    return json.loads(data.split(b"\r\n\r\n", 1)[1])


def read_varint(buf, pos):
    shift = value = 0
    while True:
        byte = buf[pos]
        pos += 1
        value |= (byte & 0x7F) << shift
        if not byte & 0x80:
            return value, pos
        shift += 7


def main():
    port, solver_path, address, target = int(sys.argv[1]), sys.argv[2], sys.argv[3], int(sys.argv[4])
    threads = int(sys.argv[5]) if len(sys.argv) > 5 else 6
    if port in DEFAULT_PORTS:
        sys.exit("refusing default service port")
    info = rpc(port, "get_info")["result"]
    if info.get("nettype") != "fakechain":
        sys.exit("refusing: daemon nettype is %r, not fakechain" % info.get("nettype"))

    lib = ctypes.CDLL(solver_path)
    lib.xwp_solver_create.restype = ctypes.c_void_p
    lib.xwp_solver_create.argtypes = [ctypes.c_uint32, ctypes.c_uint32]
    lib.xwp_solver_set_headernonce.argtypes = [ctypes.c_void_p, ctypes.c_char_p, ctypes.c_size_t, ctypes.c_uint32]
    lib.xwp_solver_solve.argtypes = [ctypes.c_void_p]
    lib.xwp_solver_get_proof.argtypes = [ctypes.c_void_p, ctypes.c_int, ctypes.POINTER(ctypes.c_uint32)]
    lib.xwp_solver_shared_bytes.restype = ctypes.c_uint64
    lib.xwp_solver_shared_bytes.argtypes = [ctypes.c_void_p]
    solver = lib.xwp_solver_create(threads, 0)
    print("solver threads=%d shared_bytes=%d" % (threads, lib.xwp_solver_shared_bytes(solver)), flush=True)

    graphs = 0
    started = time.time()
    while True:
        height = rpc(port, "get_info")["result"]["height"]
        if height >= target:
            break
        tpl = rpc(port, "getblocktemplate", {"wallet_address": address, "reserve_size": 0})["result"]
        hashing = bytes.fromhex(tpl["blockhashing_blob"])
        blob = bytearray.fromhex(tpl["blocktemplate_blob"])
        # blob: major, minor, timestamp varint, prev(32), nonce8(8), nonce(4), cycle(128)
        pos = 2
        _, pos = read_varint(blob, pos)
        nonce_off = pos + 32 + 8
        nonce = 0
        done = False
        while not done:
            lib.xwp_solver_set_headernonce(solver, hashing, len(hashing), nonce)
            count = lib.xwp_solver_solve(solver)
            graphs += 1
            for index in range(max(count, 0)):
                edges = (ctypes.c_uint32 * 32)()
                if lib.xwp_solver_get_proof(solver, index, edges) != 0:
                    continue
                blob[nonce_off:nonce_off + 4] = nonce.to_bytes(4, "little")
                for i, edge in enumerate(edges):
                    blob[nonce_off + 4 + 4 * i:nonce_off + 8 + 4 * i] = int(edge).to_bytes(4, "little")
                reply = rpc(port, "submitblock", [bytes(blob).hex()])
                if reply.get("result", {}).get("status") == "OK":
                    done = True
                    break
                print("submit rejected:", json.dumps(reply)[:200], flush=True)
            nonce += 1
            if nonce % 20 == 0:
                tip = rpc(port, "get_info")["result"]["height"]
                if tip != height:
                    break
        now = rpc(port, "get_info")["result"]["height"]
        print("height=%d graphs=%d elapsed=%.0fs" % (now, graphs, time.time() - started), flush=True)
    print("DONE height=%d graphs=%d" % (rpc(port, "get_info")["result"]["height"], graphs))


if __name__ == "__main__":
    main()
