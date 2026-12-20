#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 TST Swap MicroPool contributors
"""Independent Python reference checks for MP-002 consensus fixtures."""

import hashlib
import subprocess
import sys

MASK64 = (1 << 64) - 1
MASK29 = (1 << 29) - 1
EDGE_MASK = MASK29


class Checker:
    def __init__(self):
        self.checks = 0

    def check(self, condition, message):
        self.checks += 1
        if not condition:
            raise AssertionError(message)


def rotl64(value, bits):
    return ((value << bits) | (value >> (64 - bits))) & MASK64


def sip_round(state):
    v0, v1, v2, v3 = state
    v0 = (v0 + v1) & MASK64
    v2 = (v2 + v3) & MASK64
    v1 = rotl64(v1, 13)
    v3 = rotl64(v3, 16)
    v1 ^= v0
    v3 ^= v2
    v0 = rotl64(v0, 32)
    v2 = (v2 + v1) & MASK64
    v0 = (v0 + v3) & MASK64
    v1 = rotl64(v1, 17)
    v3 = rotl64(v3, 21)
    v1 ^= v2
    v3 ^= v0
    v2 = rotl64(v2, 32)
    return [v0, v1, v2, v3]


def sipblock64(keys, first_edge):
    state = list(keys)
    output = []
    for i in range(64):
        index = (first_edge + i) & MASK64
        state[3] ^= index
        state = sip_round(sip_round(state))
        state[0] ^= index
        state[2] ^= 0xFF
        for _ in range(4):
            state = sip_round(state)
        output.append(state[0] ^ state[1] ^ state[2] ^ state[3])
    last = output[63]
    for i in range(63):
        output[i] ^= last
    return output


def graph_edge(keys, edge):
    block = sipblock64(keys, edge & ~63)
    return block[edge & 63]


def derive_keys(hashing_blob, nonce):
    digest = hashlib.blake2b(
        hashing_blob + nonce.to_bytes(4, "big"), digest_size=32
    ).digest()
    return [int.from_bytes(digest[8 * i : 8 * i + 8], "little") for i in range(4)]


def validate_cycle(keys, edges):
    if len(edges) != 32:
        return False, "proof_size"
    endpoints = []
    for i, edge in enumerate(edges):
        if edge < 0 or edge > EDGE_MASK:
            return False, "edge_range"
        if i and edge <= edges[i - 1]:
            return False, "edge_order"
        value = graph_edge(keys, edge)
        endpoints.extend([value & EDGE_MASK, (value >> 32) & EDGE_MASK])
    xor_u = 0
    xor_v = 0
    for i in range(32):
        xor_u ^= endpoints[2 * i]
        xor_v ^= endpoints[2 * i + 1]
    if xor_u or xor_v:
        return False, "endpoints"
    cursor = 0
    traversed = 0
    while True:
        match = None
        k = (cursor + 2) % 64
        while k != cursor:
            if endpoints[k] == endpoints[cursor]:
                if match is not None:
                    return False, "branch"
                match = k
            k = (k + 2) % 64
        if match is None:
            return False, "dead_end"
        cursor = match ^ 1
        traversed += 1
        if cursor == 0:
            break
    return traversed == 32, "ok"


def pack_proof(edges):
    data = bytearray(116)
    position = 0
    for edge in edges:
        for bit in range(29):
            if (edge >> bit) & 1:
                data[position // 8] |= 1 << (position % 8)
            position += 1
    return bytes(data)


# Compact independent legacy Keccak-256 for transaction/tree/block hashes.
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


def keccak_f(state):
    for round_index in range(24):
        columns = [
            state[x] ^ state[x + 5] ^ state[x + 10] ^ state[x + 15] ^ state[x + 20]
            for x in range(5)
        ]
        for x in range(5):
            delta = columns[(x + 4) % 5] ^ rotl64(columns[(x + 1) % 5], 1)
            for y in range(5):
                state[x + 5 * y] ^= delta
        rotated = [0] * 25
        for x in range(5):
            for y in range(5):
                rotated[y + 5 * ((2 * x + 3 * y) % 5)] = rotl64(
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
                data[offset + 8 * i : offset + 8 * i + 8], "little"
            )
        keccak_f(state)
        offset += rate
    block = bytearray(rate)
    remaining = data[offset:]
    block[: len(remaining)] = remaining
    block[len(remaining)] = 0x01
    block[rate - 1] |= 0x80
    for i in range(rate // 8):
        state[i] ^= int.from_bytes(block[8 * i : 8 * i + 8], "little")
    keccak_f(state)
    return b"".join(
        (state[i] & MASK64).to_bytes(8, "little") for i in range(4)
    )


def read_varint(data, offset, bits=64):
    value = 0
    shift = 0
    while True:
        if offset >= len(data):
            raise AssertionError("truncated varint")
        byte = data[offset]
        offset += 1
        if byte == 0 and shift != 0:
            raise AssertionError("noncanonical varint")
        if shift + 7 >= bits:
            available = bits - shift
            if available < 8 and byte >= (1 << available):
                raise AssertionError("varint overflow")
        value |= (byte & 0x7F) << shift
        if not (byte & 0x80):
            return value, offset
        shift += 7
        if shift >= 64:
            raise AssertionError("varint overflow")


def tree_hash(hashes):
    if len(hashes) == 1:
        return hashes[0]
    if len(hashes) == 2:
        return keccak256(hashes[0] + hashes[1])
    count = 2
    while count < len(hashes):
        count <<= 1
    count >>= 1
    level = [b"\x00" * 32] * count
    initial = 2 * count - len(hashes)
    for i in range(initial):
        level[i] = hashes[i]
    source = initial
    for target in range(initial, count):
        level[target] = keccak256(hashes[source] + hashes[source + 1])
        source += 2
    while count > 2:
        count >>= 1
        for i in range(count):
            level[i] = keccak256(level[2 * i] + level[2 * i + 1])
    return keccak256(level[0] + level[1])


def encode_varint(value):
    out = bytearray()
    while value >= 0x80:
        out.append((value & 0x7F) | 0x80)
        value >>= 7
    out.append(value)
    return bytes(out)


def parse_block(blob):
    header = {}
    offset = 0
    major, offset = read_varint(blob, offset, 8)
    minor, offset = read_varint(blob, offset, 8)
    timestamp, offset = read_varint(blob, offset, 64)
    previous = blob[offset : offset + 32]
    offset += 32
    if major >= 11:
        nonce8 = int.from_bytes(blob[offset : offset + 8], "little")
        offset += 8
    else:
        nonce8 = 0
    nonce = int.from_bytes(blob[offset : offset + 4], "little")
    offset += 4
    cycle = [
        int.from_bytes(blob[offset + 4 * i : offset + 4 * i + 4], "little")
        for i in range(32)
    ]
    offset += 128
    header.update(
        major=major,
        minor=minor,
        timestamp=timestamp,
        previous=previous,
        nonce8=nonce8,
        nonce=nonce,
        cycle=cycle,
        header_end=offset,
    )
    return header


EXPECTED_FIXTURE_SHA256 = {
    "swap-mainnet-16276122.txt": "eb2e71d38432383ae7bc7e5c03dfe0e9b875d4be3397580cb47a18d5d8ffc368",
    "swap-mainnet-16276122.block": "1252a2eb07c57dfaf49a301c93c8c6413e8368d0151425996372a84fb56fc220",
    "swap-mainnet-16276123.txt": "cd55663f82edd5ecbc5f68907c6455905b3f691a35d3bf0f440a9bc24841edb0",
    "swap-mainnet-16276123.block": "190543a3f731a502da190f904120fed14c0ace18880f134ef46fabad505c8c02",
    "swap-mainnet-16276124.txt": "475ee1cba7a0507b76aba88d650d2301a3fba7dd5153beb3faf4310880503def",
    "swap-mainnet-16276124.block": "90ef62e8749116af49dc87a4c0ce90df197fb98aa83d2f43dbf4909960a1fbf5",
}
EXPECTED_MAINNET = {
    16276122: {
        "difficulty": 2, "nonce": 717566131, "timestamp": 1797116540,
        "pow_hash": "00d658dd113c87f9bdcfb40f8c83c46fcb5483e8af16a23c27545387e19c7f65",
        "block_hash": "20e4418abdcfe8fbd23f161fda472625ad9e060b5a51cdf7885480e1a59ddd0e",
    },
    16276123: {
        "difficulty": 2, "nonce": 82587852, "timestamp": 1797116558,
        "pow_hash": "79e68e036ca11fe6d588e6449ef2b61c23a9a9059138b1aff08a85fd4b54575e",
        "block_hash": "a44b70e207837a733f6519804460736c73d951066972dbe6ce66b7cd1c4808ba",
    },
    16276124: {
        "difficulty": 2, "nonce": 3490656537, "timestamp": 1797116566,
        "pow_hash": "1f3b0182c46b019bc7381907cedffcfc0dd16994e2890cae6c525f6f1c35122c",
        "block_hash": "3fd0d1c3a9ba1500667faea25a6f1a23bb456df6a4c1c52f699737179b4ea3cb",
    },
}


def verify_fixture(checker, fixture_path, block_path):
    import os
    for path in (fixture_path, block_path):
        name = os.path.basename(path)
        expected_sha = EXPECTED_FIXTURE_SHA256.get(name)
        if expected_sha is not None:
            checker.check(
                hashlib.sha256(open(path, "rb").read()).hexdigest() == expected_sha,
                f"fixture sha256 mismatch: {name}",
            )
    lines = open(fixture_path, encoding="ascii").read().splitlines()
    checker.check(len(lines) == 7, "fixture line count")
    hashing_blob = bytes.fromhex(lines[0])
    nonce = int(lines[1])
    edges = [int(value) for value in lines[2].split(",")]
    fixture_difficulty = int(lines[3])
    pow_hash = bytes.fromhex(lines[4])
    serialized_header = bytes.fromhex(lines[5])
    miner_tx_hash = bytes.fromhex(lines[6])
    checker.check(len(edges) == 32 and len(hashing_blob) == 83, "fixture shape")
    checker.check(hashing_blob[0] == 11 and hashing_blob[1] == 11, "fixture version")

    # Independent BLAKE2b cycle digest, packing and node byte order.
    digest = hashlib.blake2b(pack_proof(edges), digest_size=32).digest()
    checker.check(digest[::-1] == pow_hash, "independent cycle digest / node order")

    # Independent graph-key derivation and full cycle traversal.
    keys = derive_keys(hashing_blob, nonce)
    ok, reason = validate_cycle(keys, edges)
    checker.check(ok, f"independent cycle validation failed: {reason}")

    # Independent transaction hash, tree root, hashing blob and canonical block hash.
    block = bytes.fromhex(open(block_path, encoding="ascii").read().strip())
    parsed = parse_block(block)
    checker.check(parsed["major"] == 11 and parsed["minor"] == 11, "block version")
    checker.check(parsed["cycle"] == edges, "block proof edges")
    checker.check(parsed["nonce"] == nonce, "block search nonce LE")
    rebuilt_header = (
        encode_varint(parsed["major"])
        + encode_varint(parsed["minor"])
        + encode_varint(parsed["timestamp"])
        + parsed["previous"]
        + parsed["nonce8"].to_bytes(8, "little")
        + parsed["nonce"].to_bytes(4, "little")
        + b"".join(edge.to_bytes(4, "little") for edge in parsed["cycle"])
    )
    checker.check(rebuilt_header == serialized_header,
                  "independent serialized header reconstruction")
    checker.check(serialized_header == block[: parsed["header_end"]],
                  "serialized header exact match")
    tx_start = parsed["header_end"]

    # Miner transaction is version 2, RCTTypeNull, single gen input.
    version, tx_off = read_varint(block, tx_start, 64)
    checker.check(version == 2, "miner tx version")
    _, tx_off = read_varint(block, tx_off, 64)  # unlock_time
    vin_count, tx_off = read_varint(block, tx_off, 64)
    checker.check(vin_count == 1, "miner vin count")
    checker.check(block[tx_off] == 0xFF, "miner gen input tag")
    tx_off += 1
    coinbase_height, tx_off = read_varint(block, tx_off, 64)
    vout_count, tx_off = read_varint(block, tx_off, 64)
    checker.check(vout_count >= 1, "miner vout count")
    for _ in range(vout_count):
        _, tx_off = read_varint(block, tx_off, 64)
        checker.check(block[tx_off] == 0x02, "miner output key tag")
        tx_off += 1 + 32
    extra_len, tx_off = read_varint(block, tx_off, 64)
    tx_off += extra_len
    prefix = block[tx_start:tx_off]
    rct_type = block[tx_off]
    checker.check(rct_type == 0, "miner rct type")
    tx_off += 1
    checker.check(tx_off == len(block) - 1, "tx hash list follows miner tx")
    tx_hash = keccak256(
        keccak256(prefix) + keccak256(bytes([rct_type])) + b"\x00" * 32
    )
    checker.check(tx_hash == miner_tx_hash, "miner tx hash")
    checker.check(block[len(block) - 1] == 0, "empty tx hash list")

    tree_root = tree_hash([tx_hash])
    checker.check(tree_root == miner_tx_hash, "single-tx tree root")
    checker.check(hashing_blob[42:74] == tree_root, "hashing blob root")
    checker.check(hashing_blob[74] == 1, "hashing blob tx count varint")
    checker.check(
        parsed["nonce8"].to_bytes(8, "little") == hashing_blob[75:83],
        "nonce8 LE in hashing blob",
    )
    checker.check(parsed["previous"] == hashing_blob[10:42], "previous hash")
    timestamp_bytes = parsed["timestamp"].to_bytes(8, "little")
    checker.check(timestamp_bytes == hashing_blob[2:10], "timestamp LE")
    expected_hashing_blob = (
        bytes([parsed["major"], parsed["minor"]])
        + timestamp_bytes
        + parsed["previous"]
        + tree_root
        + b"\x01"
        + parsed["nonce8"].to_bytes(8, "little")
    )
    checker.check(expected_hashing_blob == hashing_blob,
                  "independent hashing blob construction")
    block_hash = keccak256(bytes([len(hashing_blob)]) + hashing_blob)
    checker.check(coinbase_height in EXPECTED_MAINNET, "known fixture height")
    if coinbase_height in EXPECTED_MAINNET:
        expected = EXPECTED_MAINNET[coinbase_height]
        checker.check(fixture_difficulty == expected["difficulty"],
                      "expected fixture difficulty")
        checker.check(nonce == expected["nonce"], "expected fixture nonce")
        checker.check(parsed["timestamp"] == expected["timestamp"],
                      "expected fixture timestamp")
        checker.check(pow_hash.hex() == expected["pow_hash"],
                      "expected fixture PoW hash")
        checker.check(block_hash.hex() == expected["block_hash"],
                      "canonical block hash")


def difficulty_reference(digest, difficulty):
    if difficulty == 0:
        return False
    if digest == b"\xff" * 32 and difficulty <= (1 << 64) - 1:
        return False
    return int.from_bytes(digest, "big") * difficulty <= (1 << 256) - 1


def check_difficulty(checker, binary):
    digests = [
        b"\x00" * 32,
        b"\xff" * 32,
        b"\xff" * 31 + b"\xfe",
        (1).to_bytes(32, "big"),
        ((1 << 255) - 1).to_bytes(32, "big"),
        (1 << 255).to_bytes(32, "big"),
        (1 << 256) - 1 - 1,
    ]
    digests = [d if isinstance(d, bytes) else d.to_bytes(32, "big") for d in digests]
    # Deterministic pseudo-random digests and boundary digests.
    for seed in range(16):
        digests.append(
            hashlib.blake2b(
                f"mp002-difficulty-{seed}".encode(), digest_size=32
            ).digest()
        )
    difficulties = [
        0, 1, 2, 3, 5, 7,
        (1 << 53) - 1, 1 << 53, (1 << 53) + 1,
        (1 << 64) - 1, 1 << 64, (1 << 64) + 1,
        (1 << 127) - 1, 1 << 127, (1 << 128) - 2, (1 << 128) - 1,
    ]
    for digest in digests:
        for difficulty in difficulties:
            expected = difficulty_reference(digest, difficulty)
            result = subprocess.run(
                [binary, "--difficulty", digest.hex(), str(difficulty)],
                check=True,
                capture_output=True,
                text=True,
            )
            actual = result.stdout.strip()
            checker.check(
                actual == ("1" if expected else "0"),
                f"difficulty differential digest={digest.hex()} difficulty={difficulty} "
                f"expected={expected} actual={actual}",
            )
        # Exact boundary values around floor(max / hash)-style thresholds.
        value = int.from_bytes(digest, "big")
        if value > 0:
            threshold = ((1 << 256) - 1) // value
            for candidate in {threshold, threshold + 1}:
                if 0 <= candidate <= (1 << 128) - 1:
                    expected = difficulty_reference(digest, candidate)
                    result = subprocess.run(
                        [binary, "--difficulty", digest.hex(), str(candidate)],
                        check=True,
                        capture_output=True,
                        text=True,
                    )
                    checker.check(
                        result.stdout.strip() == ("1" if expected else "0"),
                        f"boundary differential difficulty={candidate}",
                    )


def main():
    if len(sys.argv) < 4 or (len(sys.argv) - 2) % 2 != 0:
        print("usage: check_consensus.py BINARY FIXTURE BLOCK [FIXTURE BLOCK ...]",
              file=sys.stderr)
        return 2
    checker = Checker()
    binary = sys.argv[1]
    for index in range(2, len(sys.argv), 2):
        verify_fixture(checker, sys.argv[index], sys.argv[index + 1])
    check_difficulty(checker, binary)
    print(f"mp-consensus-differential: {checker.checks} checks passed")
    return 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except Exception as error:  # noqa: BLE001
        print(f"mp-consensus-differential: FAIL: {error}", file=sys.stderr)
        sys.exit(1)
