#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 TST Swap MicroPool contributors
"""Deterministic isolated mock Swap daemon JSON-RPC service (stdlib only).

Used only with loopback ephemeral listeners for MP-004/MP-005 CLI/observations
and mock qualification. No live Swap daemon, wallet or network service is
contacted. The deterministic mock chain is isolated test infrastructure and
does not claim live consensus validity beyond exact expected fixture bytes.
"""
import hashlib
import http.server
import json
import pathlib
import socket
import struct
import threading
import time


# Compact independent legacy Keccak-256 (same authored reference as
# tests/check_consensus.py) for canonical block hash identity.
MASK64 = (1 << 64) - 1
KECCAK_ROT = [
    [0, 36, 3, 41, 18],
    [1, 44, 10, 45, 2],
    [62, 6, 43, 15, 61],
    [28, 55, 25, 21, 56],
    [27, 20, 39, 8, 14],
]
KECCAK_RC = [
    0x0000000000000001, 0x0000000000008082, 0x800000000000808A,
    0x8000000080008000, 0x000000000000808B, 0x0000000080000001,
    0x8000000080008081, 0x8000000000008009, 0x000000000000008A,
    0x0000000000000088, 0x0000000080008009, 0x000000008000000A,
    0x000000008000808B, 0x800000000000008B, 0x8000000000008089,
    0x8000000000008003, 0x8000000000008002, 0x8000000000000080,
    0x000000000000800A, 0x800000008000000A, 0x8000000080008081,
    0x8000000000008080, 0x0000000080000001, 0x8000000080008008,
]


def _rotl64(value, bits):
    return ((value << bits) | (value >> (64 - bits))) & MASK64


def _keccak_f(state):
    for round_index in range(24):
        columns = [
            state[x] ^ state[x + 5] ^ state[x + 10] ^ state[x + 15] ^ state[x + 20]
            for x in range(5)
        ]
        for x in range(5):
            delta = columns[(x + 4) % 5] ^ _rotl64(columns[(x + 1) % 5], 1)
            for y in range(5):
                state[x + 5 * y] ^= delta
        rotated = [0] * 25
        for x in range(5):
            for y in range(5):
                rotated[y + 5 * ((2 * x + 3 * y) % 5)] = _rotl64(
                    state[x + 5 * y], KECCAK_ROT[x][y]
                )
        for y in range(5):
            for x in range(5):
                state[x + 5 * y] = rotated[x + 5 * y] ^ (
                    (~rotated[(x + 1) % 5 + 5 * y] & MASK64)
                    & rotated[(x + 2) % 5 + 5 * y]
                )
        state[0] ^= KECCAK_RC[round_index]


def keccak256(data):
    state = [0] * 25
    rate = 136
    offset = 0
    while len(data) - offset >= rate:
        for i in range(rate // 8):
            state[i] ^= int.from_bytes(
                data[offset + 8 * i: offset + 8 * i + 8], "little"
            )
        _keccak_f(state)
        offset += rate
    block = bytearray(rate)
    remaining = data[offset:]
    block[: len(remaining)] = remaining
    block[len(remaining)] = 0x01
    block[rate - 1] |= 0x80
    for i in range(rate // 8):
        state[i] ^= int.from_bytes(block[8 * i: 8 * i + 8], "little")
    _keccak_f(state)
    return b"".join(
        (state[i] & MASK64).to_bytes(8, "little") for i in range(4)
    )


def _encode_varint(value):
    out = bytearray()
    while True:
        byte = value & 0x7f
        value >>= 7
        if value:
            out.append(byte | 0x80)
        else:
            out.append(byte)
            return bytes(out)


def _read_varint(data, pos):
    value = 0
    shift = 0
    while True:
        byte = data[pos]
        pos += 1
        value |= (byte & 0x7f) << shift
        if not (byte & 0x80):
            return value, pos
        shift += 7
        if shift > 63:
            raise ValueError("varint overflow")


def canonical_block_hash_from_hashing_hex(hashing_hex):
    hashing = bytes.fromhex(hashing_hex)
    return keccak256(_encode_varint(len(hashing)) + hashing).hex()


def load_template_fixture(fixtures_dir, height):
    fixtures = pathlib.Path(fixtures_dir)
    lines = (fixtures / f"swap-mainnet-{height}.txt").read_text().splitlines()
    hashing_hex = lines[0].strip()
    block_hex = (fixtures / f"swap-mainnet-{height}.block").read_text().strip()
    block = bytes.fromhex(block_hex)
    _, pos = _read_varint(block, 0)
    _, pos = _read_varint(block, pos)
    _, pos = _read_varint(block, pos)
    prev_hash = block[pos:pos + 32].hex()
    if len(prev_hash) != 64:
        raise ValueError("fixture previous hash missing")
    return {
        "height": height,
        "block_hex": block_hex,
        "hashing_hex": hashing_hex,
        "prev_hash": prev_hash,
        "nonce": int(lines[1].strip()),
        "proof": lines[2].strip(),
        "difficulty": int(lines[3].strip()),
        "difficulty_low": int(lines[3].strip()),
        "difficulty_high": 0,
        "block_hash": canonical_block_hash_from_hashing_hex(hashing_hex),
    }


def make_same_parent_variant(template):
    """Creates a valid version-11 template with same parent/height, new timestamp."""
    block = bytearray.fromhex(template["block_hex"])
    hashing = bytearray.fromhex(template["hashing_hex"])
    _, pos = _read_varint(block, 0)  # major
    _, pos = _read_varint(block, pos)  # minor
    ts_start = pos
    timestamp, pos = _read_varint(block, ts_start)
    ts_end = pos
    new_timestamp = timestamp + 1
    encoded = _encode_varint(new_timestamp)
    if len(encoded) != ts_end - ts_start:
        new_timestamp = timestamp - 1
        encoded = _encode_varint(new_timestamp)
    if len(encoded) != ts_end - ts_start:
        raise ValueError("cannot create same-width timestamp variant")
    block[ts_start:ts_end] = encoded
    hashing[2:10] = new_timestamp.to_bytes(8, "little")
    variant = dict(template)
    variant["block_hex"] = bytes(block).hex()
    variant["hashing_hex"] = bytes(hashing).hex()
    variant["block_hash"] = canonical_block_hash_from_hashing_hex(
        variant["hashing_hex"])
    return variant


def _wide(low, high):
    value = (high << 64) | low
    return "0x" + format(value, "x")


def get_info_result(height, top_hash, difficulty_low=2, difficulty_high=0,
                    offline=False, target_height=None, nettype="mainnet",
                    outgoing_connections_count=4,
                    incoming_connections_count=0):
    if target_height is None:
        target_height = height
    wide = _wide(difficulty_low, difficulty_high)
    return {
        "status": "OK",
        "untrusted": False,
        "credits": 0,
        "top_hash": "",
        "height": height,
        "target_height": target_height,
        "difficulty": difficulty_low,
        "wide_difficulty": wide,
        "difficulty_top64": difficulty_high,
        "target": 120,
        "tx_count": 0,
        "tx_pool_size": 0,
        "alt_blocks_count": 0,
        "outgoing_connections_count": outgoing_connections_count,
        "incoming_connections_count": incoming_connections_count,
        "rpc_connections_count": 1,
        "white_peerlist_size": 0,
        "grey_peerlist_size": 0,
        "mainnet": nettype == "mainnet",
        "testnet": nettype == "testnet",
        "stagenet": nettype == "stagenet",
        "nettype": nettype,
        "top_block_hash": top_hash,
        "cumulative_difficulty": 40654348822082,
        "wide_cumulative_difficulty": "0x24f994052642",
        "cumulative_difficulty_top64": 0,
        "block_size_limit": 1000000,
        "block_size_median": 1000000,
        "start_time": 1700000000,
        "free_space": 1000000000,
        "offline": offline,
        "bootstrap_daemon_address": "",
        "height_without_bootstrap": height,
        "was_bootstrap_ever_used": False,
        "database_size": 1000,
        "update_available": False,
        "version": "3.4.1",
    }


def block_template_result(template, difficulty_low=None, difficulty_high=None,
                          hashing_hex=None, status="OK"):
    low = template["difficulty_low"] if difficulty_low is None else difficulty_low
    high = template["difficulty_high"] if difficulty_high is None else difficulty_high
    return {
        "status": status,
        "untrusted": False,
        "difficulty": low,
        "wide_difficulty": _wide(low, high),
        "difficulty_top64": high,
        "height": template["height"],
        "reserved_offset": 0,
        "expected_reward": 100000000,
        "prev_hash": template["prev_hash"],
        "seed_height": 0,
        "seed_hash": "",
        "next_seed_hash": "",
        "blocktemplate_blob": template["block_hex"],
        "blockhashing_blob": template["hashing_hex"] if hashing_hex is None else hashing_hex,
    }


def block_header_result(height, hash_hex, prev_hash="0" * 64,
                        orphan_status=False, depth=1):
    return {
        "status": "OK",
        "untrusted": False,
        "credits": 0,
        "top_hash": "",
        "block_header": {
            "major_version": 11,
            "minor_version": 11,
            "timestamp": 1797116540,
            "prev_hash": prev_hash,
            "nonce": 12345,
            "orphan_status": orphan_status,
            "height": height,
            "depth": depth,
            "hash": hash_hex,
            "difficulty": 2,
            "wide_difficulty": "0x2",
            "difficulty_top64": 0,
            "cumulative_difficulty": 100,
            "wide_cumulative_difficulty": "0x64",
            "cumulative_difficulty_top64": 0,
            "reward": 1,
            "block_size": 100,
            "block_weight": 100,
            "num_txes": 0,
            "pow_hash": "",
            "long_term_weight": 100,
            "miner_tx_hash": "0" * 64,
        },
        "block_headers": [],
    }


class MockSwapNode:
    def __init__(self, template):
        self.lock = threading.Lock()
        self.template = dict(template)
        self.bridge_template = dict(template)
        self.height = template["height"]
        self.target_height = template["height"]
        self.outgoing_connections_count = 4
        self.incoming_connections_count = 0
        self.top_hash = template["prev_hash"]
        self.offline = False
        self.nettype = "mainnet"  # MP-008A: tests may declare testnet/fakechain
        self.json_rpc_submit_attempts = 0  # submit sent to the read-side route
        self.mode = "normal"
        self.status_delay_ms = 0
        self.template_delay_ms = 0
        self.submit_mode = "normal"
        self.submit_delay_ms = 0
        self.connection_fault = None
        self.contradictory = False
        self.hidden_hashes = set()
        self.expected_block_hex = template["block_hex"]
        self.expected_hashing_hex = template["hashing_hex"]
        self.expected_block_hash = template.get(
            "block_hash", canonical_block_hash_from_hashing_hex(
                template["hashing_hex"]))
        self.canonical = {
            self.height - 1: {
                "height": self.height - 1,
                "hash": self.top_hash,
                "prev_hash": "0" * 64,
                "unlock_time": 0,
                "synthetic": False,
            }
        }
        self.alternative = {}
        self.submit_ledger = []
        self.method_ledger = []
        self.submit_requests = 0
        self.partial_requests = 0
        # Requests whose body ended (EOF) before Content-Length: produced by a
        # POOL-side partial write (MP-006-R3 R3-H), recorded with byte counts.
        self.truncated_requests = []
        self.transcript = []
        self.info_requests = 0
        self.template_requests = 0
        self.header_requests = 0
        self.header_by_height_requests = 0
        self.header_by_hash_requests = 0
        self._ledger_sequence = 0

    def _sync_anchor_locked(self):
        top_height = self.height - 1
        for key in [k for k in self.canonical if k > top_height]:
            del self.canonical[key]
        self.canonical[top_height] = {
            "height": top_height,
            "hash": self.top_hash,
            "prev_hash": self.canonical.get(top_height, {}).get("prev_hash",
                                                                "0" * 64),
            "unlock_time": 0,
            "synthetic": False,
        }

    def set_template(self, template):
        with self.lock:
            self.template = dict(template)
            self.bridge_template = dict(template)
            self.height = template["height"]
            self.target_height = template["height"]
            self.top_hash = template["prev_hash"]
            self.expected_block_hex = template["block_hex"]
            self.expected_hashing_hex = template["hashing_hex"]
            self.expected_block_hash = canonical_block_hash_from_hashing_hex(
                template["hashing_hex"])
            self._sync_anchor_locked()

    def set_template_preserve_status(self, template):
        with self.lock:
            self.template = dict(template)
            self.bridge_template = dict(template)

    def set_bridge_template(self, template):
        with self.lock:
            self.bridge_template = dict(template)

    def set_mode(self, mode):
        with self.lock:
            self.mode = mode

    def set_submit_mode(self, mode):
        with self.lock:
            self.submit_mode = mode

    def set_submit_delay_ms(self, delay):
        with self.lock:
            self.submit_delay_ms = int(delay)

    def set_connection_fault(self, fault):
        with self.lock:
            self.connection_fault = fault

    def set_status_delay_ms(self, delay):
        with self.lock:
            self.status_delay_ms = int(delay)

    def set_template_delay_ms(self, delay):
        with self.lock:
            self.template_delay_ms = int(delay)

    def set_status(self, height, top_hash, target_height=None, offline=False):
        with self.lock:
            self.height = height
            self.top_hash = top_hash
            self.target_height = height if target_height is None else target_height
            self.offline = offline
            self._sync_anchor_locked()

    def set_target_height_exact(self, target_height):
        with self.lock:
            self.target_height = int(target_height)

    def set_connected_peers(self, outgoing, incoming=0):
        with self.lock:
            self.outgoing_connections_count = int(outgoing)
            self.incoming_connections_count = int(incoming)

    def advance_synthetic(self, count, seed=1):
        added = []
        with self.lock:
            for index in range(count):
                block_height = self.height
                prev = self.top_hash
                digest = hashlib.sha256(
                    f"mp005-mock-chain:{block_height}:{seed + index}:{prev}".encode()
                ).hexdigest()
                block = {
                    "height": block_height,
                    "hash": digest,
                    "prev_hash": prev,
                    "unlock_time": block_height + 60,
                    "synthetic": True,
                }
                self.canonical[block_height] = block
                self.height = block_height + 1
                self.top_hash = digest
                added.append(block)
        return added

    def reorganize_from(self, fork_height, new_hashes):
        with self.lock:
            if self.connection_fault is not None:
                pass
            for key in [k for k in self.canonical if k >= fork_height]:
                # Pop first: the right-hand side of an assignment is evaluated
                # before the subscript target (MP-006-R3 fix; the previous
                # one-liner raised KeyError).
                block = self.canonical.pop(key)
                self.alternative[block["hash"]] = block
            prev = "0" * 64
            if fork_height > 0 and (fork_height - 1) in self.canonical:
                prev = self.canonical[fork_height - 1]["hash"]
            height = fork_height
            for digest in new_hashes:
                block = {
                    "height": height,
                    "hash": digest,
                    "prev_hash": prev,
                    "unlock_time": height + 60,
                    "synthetic": False,
                }
                self.alternative.pop(digest, None)
                self.canonical[height] = block
                prev = digest
                height += 1
            if new_hashes:
                self.height = height
                self.top_hash = new_hashes[-1]
            else:
                self.height = fork_height if fork_height > 0 else 1
                self.top_hash = self.canonical.get(self.height - 1, {}).get(
                    "hash", "0" * 64)

    def restore_alternative(self, digest):
        with self.lock:
            block = self.alternative.get(digest)
            if block is None:
                return False
            parent = self.canonical.get(block["height"] - 1)
            if parent is None or parent["hash"] != block["prev_hash"]:
                return False
        self.reorganize_from(block["height"], [digest])
        return True

    def _lookup_hash_locked(self, digest):
        if digest in self.hidden_hashes:
            return None
        for block in self.canonical.values():
            if block["hash"] == digest:
                depth = max(0, self.height - block["height"] - 1)
                return (False, block, depth)
        block = self.alternative.get(digest)
        if block is not None:
            depth = max(0, self.height - block["height"] - 1)
            return (True, block, depth)
        return None

    def _lookup_height_locked(self, height):
        block = self.canonical.get(height)
        if block is None or height >= self.height:
            return None
        depth = max(0, self.height - height - 1)
        return (block, depth)

    def handle(self, request):
        with self.lock:
            method = request.get("method")
            request_id = request.get("id")
            self.method_ledger.append(method)
            try:
                result, action = self._result_locked(method, request)
                error = None
            except LookupError:
                result = None
                action = None
                error = {"code": -32601, "message": "Method not found"}
            delay_ms = 0
            if method == "get_info":
                self.info_requests += 1
                delay_ms = self.status_delay_ms
            elif method == "getblocktemplate":
                self.template_requests += 1
                delay_ms = self.template_delay_ms
            elif method == "getblockheaderbyheight":
                self.header_requests += 1
                self.header_by_height_requests += 1
            elif method == "getblockheaderbyhash":
                self.header_by_hash_requests += 1
            elif method in ("submitblock", "submit_block"):
                self.submit_requests += 1
                delay_ms = self.submit_delay_ms
            if action == "error":
                payload = {"jsonrpc": "2.0", "id": request_id, "error": result}
                action = None
            else:
                payload = {"jsonrpc": "2.0", "id": request_id}
                if error is not None:
                    payload["error"] = error
                else:
                    payload["result"] = result
            if isinstance(action, str) and action.startswith("id="):
                payload["id"] = action[3:]
                action = None
            body = (action[6:] if isinstance(action, str) and action.startswith("raw:")
                    else json.dumps(payload, separators=(",", ":")).encode())
            self.transcript.append({
                "method": method,
                "id": request_id,
                "response_kind": "error" if error else "result",
                "response_bytes": len(body),
                "rpc_error_code": error["code"] if error else None,
            })
            return body, delay_ms, action

    def _record_submit_locked(self, request_id, block_hex, outcome,
                              response_kind, block_hash="", height=0):
        self._ledger_sequence += 1
        self.submit_ledger.append({
            "sequence": self._ledger_sequence,
            "request_id": request_id,
            "block_hash": block_hash,
            "height": height,
            "outcome": outcome,
            "response_kind": response_kind,
            "request_bytes": len(block_hex) // 2,
        })

    def _submit_locked(self, request_id, params):
        mode = self.submit_mode
        if not isinstance(params, list) or len(params) != 1 or not isinstance(params[0], str):
            self._record_submit_locked(request_id, "", "invalid_params", "error")
            return {"code": -1, "message": "Wrong param"}, "error"
        block_hex = params[0]
        try:
            block_bytes = bytes.fromhex(block_hex)
        except ValueError:
            self._record_submit_locked(request_id, block_hex, "invalid_blob", "error")
            return {"code": -6, "message": "Wrong block blob"}, "error"
        height = self.template["height"]
        block_hash = self.expected_block_hash
        if mode == "reject_consensus":
            self._record_submit_locked(request_id, block_hex,
                                       "rejected_consensus", "error",
                                       block_hash, height)
            return {"code": -7, "message": "Block not accepted"}, "error"
        if mode == "duplicate_response":
            self._record_submit_locked(request_id, block_hex, "duplicate",
                                       "result", block_hash, height)
            return {"status": "DUPLICATE", "untrusted": False}, None
        if block_hex.lower() != self.expected_block_hex.lower():
            self._record_submit_locked(request_id, block_hex,
                                       "rejected_unexpected_fixture", "error",
                                       block_hash, height)
            return {"code": -7, "message": "Block not accepted"}, "error"
        if mode == "alternative_chain":
            self.alternative[block_hash] = {
                "height": height,
                "hash": block_hash,
                "prev_hash": self.template["prev_hash"],
                "unlock_time": height + 60,
                "synthetic": False,
            }
            self._record_submit_locked(request_id, block_hex,
                                       "accepted_alternative", "result",
                                       block_hash, height)
            return {"status": "OK", "untrusted": False}, None
        if self.canonical.get(height, {}).get("hash") == block_hash:
            self._record_submit_locked(request_id, block_hex, "duplicate",
                                       "result", block_hash, height)
            return {"status": "DUPLICATE", "untrusted": False}, None
        if height != self.height or self.template["prev_hash"] != self.top_hash:
            self._record_submit_locked(request_id, block_hex,
                                       "rejected_stale_parent", "error",
                                       block_hash, height)
            return {"code": -7, "message": "Block not accepted"}, "error"
        block = {
            "height": height,
            "hash": block_hash,
            "prev_hash": self.template["prev_hash"],
            "unlock_time": height + 60,
            "synthetic": False,
        }
        self.canonical[height] = block
        self.height = height + 1
        self.top_hash = block_hash
        if mode == "lost_ack":
            self._record_submit_locked(request_id, block_hex, "accepted",
                                       "close", block_hash, height)
            return {"status": "OK", "untrusted": False}, "close"
        if mode == "reset_after_receipt":
            self._record_submit_locked(request_id, block_hex, "accepted",
                                       "reset", block_hash, height)
            return {"status": "OK", "untrusted": False}, "reset"
        if mode == "wrong_id":
            self._record_submit_locked(request_id, block_hex, "accepted",
                                       "wrong_id", block_hash, height)
            return {"status": "OK", "untrusted": False}, "id=\"wrong-id\""
        if mode == "malformed_json":
            self._record_submit_locked(request_id, block_hex, "accepted",
                                       "malformed_json", block_hash, height)
            return {"status": "OK", "untrusted": False}, "raw:{not-json"
        if mode == "timeout":
            self.submit_delay_ms = max(self.submit_delay_ms, 400)
            self._record_submit_locked(request_id, block_hex, "accepted",
                                       "timeout", block_hash, height)
            return {"status": "OK", "untrusted": False}, None
        if mode == "delayed_accept":
            if self.submit_delay_ms == 0:
                self.submit_delay_ms = 30
            self._record_submit_locked(request_id, block_hex, "accepted",
                                       "delayed", block_hash, height)
            return {"status": "OK", "untrusted": False}, None
        self._record_submit_locked(request_id, block_hex, "accepted",
                                   "result", block_hash, height)
        return {"status": "OK", "untrusted": False}, None

    def _result_locked(self, method, request):
        if method == "get_info":
            height = self.height
            target = self.target_height
            if self.mode == "unsync":
                height = 10
                target = 20
            return get_info_result(
                height, self.top_hash, offline=self.offline,
                target_height=target, nettype=self.nettype,
                outgoing_connections_count=self.outgoing_connections_count,
                incoming_connections_count=self.incoming_connections_count), None
        if method == "getblocktemplate":
            if self.mode == "busy":
                return block_template_result(self.bridge_template,
                                             status="BUSY"), None
            if self.height != self.bridge_template["height"] or \
                    self.top_hash != self.bridge_template["prev_hash"]:
                return block_template_result(self.bridge_template,
                                             status="BUSY"), None
            if self.mode == "bad_hashing":
                hashing = bytearray.fromhex(self.bridge_template["hashing_hex"])
                hashing[0] ^= 0x55
                return block_template_result(self.bridge_template,
                                             hashing_hex=hashing.hex()), None
            if self.mode == "invalid_difficulty":
                return block_template_result(
                    self.bridge_template, difficulty_low=2, difficulty_high=0,
                    hashing_hex=self.bridge_template["hashing_hex"]), None
            return block_template_result(self.bridge_template), None
        if method == "getblockheaderbyheight":
            params = request.get("params") or {}
            height = int(params.get("height", max(0, self.height - 1)))
            lookup = self._lookup_height_locked(height)
            if lookup is None:
                if height >= self.height:
                    return {"code": -2, "message": "Requested block height too big"}, "error"
                return {"code": -5, "message": "Internal error: can't get block by height"}, "error"
            block, depth = lookup
            if self.contradictory:
                depth += 1
            return block_header_result(block["height"], block["hash"],
                                       block["prev_hash"], False, depth), None
        if method == "getblockheaderbyhash":
            params = request.get("params") or {}
            digest = params.get("hash", "")
            if not isinstance(digest, str) or len(digest) != 64:
                return {"code": -1, "message": "Failed to parse hash"}, "error"
            lookup = self._lookup_hash_locked(digest)
            if lookup is None:
                return {"code": -5, "message": "Internal error: can't get block by hash"}, "error"
            orphan, block, depth = lookup
            if self.contradictory:
                orphan = not orphan
                depth += 1
            return block_header_result(block["height"], digest,
                                       block["prev_hash"], orphan, depth), None
        if method in ("submitblock", "submit_block"):
            return self._submit_locked(request.get("id"),
                                       request.get("params"))
        raise LookupError(method)


class _ThreadingServer(http.server.ThreadingHTTPServer):
    daemon_threads = True
    allow_reuse_address = True


def start_mock_server(node, port=0):
    class Handler(http.server.BaseHTTPRequestHandler):
        protocol_version = "HTTP/1.1"

        def log_message(self, *args):
            pass

        def do_POST(self):
            if self.path not in ("/json_rpc", "/mock_submitblock"):
                self.send_error(404)
                return
            length = int(self.headers.get("Content-Length", "0"))
            with node.lock:
                fault = node.connection_fault
            if fault in ("partial_request_close", "partial_request_reset"):
                with node.lock:
                    node.partial_requests += 1
                try:
                    self.rfile.read(max(1, min(64, length // 3 + 1)))
                except OSError:
                    pass
                if fault == "partial_request_reset":
                    try:
                        self.connection.setsockopt(
                            socket.SOL_SOCKET, socket.SO_LINGER,
                            struct.pack("ii", 1, 0))
                    except OSError:
                        pass
                self.close_connection = True
                return
            raw = self.rfile.read(length)
            if len(raw) < length:
                with node.lock:
                    node.truncated_requests.append(
                        {"path": self.path, "content_length": length,
                         "body_bytes_received": len(raw)})
                self.close_connection = True
                return
            try:
                request = json.loads(raw)
            except ValueError:
                self.send_error(400)
                return
            method = request.get("method")
            if self.path == "/json_rpc" and method in ("submitblock", "submit_block"):
                with node.lock:
                    node.json_rpc_submit_attempts += 1
                self.send_error(404)
                return
            if self.path == "/mock_submitblock" and method not in (
                    "submitblock", "submit_block"):
                self.send_error(404)
                return
            request["_mock_http_path"] = self.path
            body, delay_ms, action = node.handle(request)
            if delay_ms > 0:
                time.sleep(delay_ms / 1000.0)
            if action == "close":
                self.close_connection = True
                return
            if action == "reset":
                try:
                    self.connection.setsockopt(
                        socket.SOL_SOCKET, socket.SO_LINGER,
                        struct.pack("ii", 1, 0))
                except OSError:
                    pass
                self.close_connection = True
                return
            try:
                self.send_response(200)
                self.send_header("Content-Type", "application/json")
                self.send_header("Content-Length", str(len(body)))
                self.send_header("Connection", "close")
                self.end_headers()
                self.wfile.write(body)
            except OSError:
                pass

    server = _ThreadingServer(("127.0.0.1", port), Handler)
    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()
    return server, thread, server.server_address[1]


def stop_mock_server(server, thread):
    try:
        server.shutdown()
        server.server_close()
    except OSError:
        pass
    thread.join(timeout=3)
