#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 TST Swap MicroPool contributors
"""MP-006 Audit H: characterize the R2 "actual partial HTTP transmission"
scenario. The mock daemon reads <=64 bytes of the /mock_submitblock request
body and then closes (or RSTs) the connection. This records what the pool's
transport actually observed (request_fully_sent / request_bytes_sent /
transmission_started / response_received / outcome) to determine whether the
pool sent a partial request or a complete request that the daemon only
partially consumed.

ADOPTED (MP-006-R3) from audit commit 57c1268; see audit_support.py for the
only adaptations. Upstream SHA-256 in tests/audit/UPSTREAM-SHA256SUMS.

Usage: aud_partial_http_characterization.py <server> <tests/fixtures> <repo/tests>
Always exits 0 (characterization); prints RESULT line.
"""
import pathlib
import sys

sys.path.insert(0, sys.argv[3])
sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import mock_swap_rpc  # noqa: E402
import audit_support as A  # noqa: E402

A.configure(sys.argv[1], sys.argv[2])


def run(mode):
    node = mock_swap_rpc.MockSwapNode(A.fixture)
    hs, ht, rpc_port = mock_swap_rpc.start_mock_server(node, 0)
    pool = A.Pool("partial_" + mode)
    try:
        before = pool.listening_count()
        proc = pool.start(rpc_port)
        assert pool.wait_listening(before)
        miner = A.Miner(pool.listening_port())
        job = miner.job()
        node.set_connection_fault(mode)
        miner.submit_fixture(job)
        settled = A.wait_for(lambda: any('"event":"%s"' % e in pool.text() for e in (
            "submission_outcome_unknown", "daemon_accepted", "daemon_rejected", "submission_not_sent")), 10.0)
        assert settled, pool.text()[-1500:]
        node.set_connection_fault(None)
        miner.close()
        pool.stop(proc)
        row = pool.rows(
            "SELECT outcome, request_fully_sent, request_bytes_sent, transmission_started, "
            "response_received, detail FROM submission_attempts")
        block_hex_len = len(A.fixture["block_hex"])
        return {"mode": mode, "attempt": row, "partial_requests_seen_by_mock": node.partial_requests,
                "mock_submit_ledger": len(node.submit_ledger),
                "approx_body_bytes_lower_bound": block_hex_len}
    finally:
        A.kill_all_children()
        mock_swap_rpc.stop_mock_server(hs, ht)
        pool.cleanup()


def main():
    results = [run("partial_request_close"), run("partial_request_reset")]
    for r in results:
        print(r)
    fully = [r["attempt"][0][1] if r["attempt"] else None for r in results]
    print(f"RESULT request_fully_sent_flags={fully} "
          f"(1 = pool wrote the complete request; mock consumed only a prefix)")
    return 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    finally:
        A.kill_all_children()
