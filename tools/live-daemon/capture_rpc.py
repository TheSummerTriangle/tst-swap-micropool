#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 TST Swap MicroPool contributors
"""MP-008B: capture exact HTTP request/response bytes from an isolated daemon.

Loopback only. Read-side methods only: get_info, getblocktemplate and
getblockheaderbyheight are what the bridge uses; get_transaction_pool and
get_block are read-only evidence helpers. There is no submit method here.

  capture_rpc.py <port> <outdir> <name> <method> [json-params]

Writes <outdir>/<name>.request.http and <name>.response.http (verbatim bytes,
headers included) and prints one JSON summary line with the SHA-256 of each.
"""
import hashlib
import json
import pathlib
import socket
import sys

ALLOWED = {"get_info", "getblocktemplate", "getblockheaderbyheight",
           "get_block_header_by_hash", "get_last_block_header", "get_block",
           "get_transaction_pool"}
# Read-only methods the daemon serves on their own URI instead of /json_rpc.
LEGACY_ROUTES = {"get_transaction_pool"}


def roundtrip(port, request, timeout=60.0):
    sock = socket.create_connection(("127.0.0.1", port), timeout=timeout)
    try:
        sock.sendall(request)
        chunks = []
        while True:
            data = sock.recv(65536)
            if not data:
                break
            chunks.append(data)
            joined = b"".join(chunks)
            head, sep, body = joined.partition(b"\r\n\r\n")
            if sep:
                length = None
                for line in head.split(b"\r\n")[1:]:
                    if line.lower().startswith(b"content-length:"):
                        length = int(line.split(b":", 1)[1])
                if length is not None and len(body) >= length:
                    break
        return b"".join(chunks)
    finally:
        sock.close()


def build_request(method, params):
    if method in LEGACY_ROUTES:
        body = b"{}"
        head = (("POST /%s HTTP/1.1\r\nHost: 127.0.0.1\r\n"
                 "Content-Type: application/json\r\nContent-Length: 2\r\n"
                 "Connection: close\r\n\r\n") % method).encode()
        return head + body
    body = json.dumps({"jsonrpc": "2.0", "id": "0", "method": method,
                       "params": params}, separators=(",", ":")).encode()
    head = (b"POST /json_rpc HTTP/1.1\r\nHost: 127.0.0.1\r\n"
            b"Content-Type: application/json\r\nContent-Length: "
            + str(len(body)).encode() + b"\r\nConnection: close\r\n\r\n")
    return head + body


def main():
    port, outdir, name, method = int(sys.argv[1]), pathlib.Path(sys.argv[2]), sys.argv[3], sys.argv[4]
    params = json.loads(sys.argv[5]) if len(sys.argv) > 5 else {}
    if method not in ALLOWED:
        sys.exit("refusing non-read-side method: " + method)
    outdir.mkdir(parents=True, exist_ok=True)
    request = build_request(method, params)
    response = roundtrip(port, request)
    (outdir / f"{name}.request.http").write_bytes(request)
    (outdir / f"{name}.response.http").write_bytes(response)
    print(json.dumps({"name": name, "method": method,
                      "request_sha256": hashlib.sha256(request).hexdigest(),
                      "response_sha256": hashlib.sha256(response).hexdigest(),
                      "response_bytes": len(response)}))


if __name__ == "__main__":
    main()
