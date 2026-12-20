#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 TST Swap MicroPool contributors
"""AUD-P1-01 regression: chain evidence recorded across a host reboot makes
the database permanently unrecoverable.

chain_evidence.observed_ms is the owner loop's steady_clock (CLOCK_MONOTONIC,
boot-relative). Recovery loads evidence ORDER BY observed_ms and then requires
the first row to start from a submission outcome state and every row to be
continuous. Evidence written after a reboot has smaller observed_ms than
evidence written before it, so it sorts first and validation fails closed.

The reboot is simulated faithfully with an unprivileged Linux time namespace
(unshare --time --monotonic): lifetime 1 sees a long-uptime boot clock,
lifetime 2 sees the real (shorter) clock, exactly as after a reboot. The
server binary and database are unmodified; no row is edited.

ADOPTED (MP-006-R3) from audit commit 57c1268; see audit_support.py for the
only adaptations. Upstream SHA-256 in tests/audit/UPSTREAM-SHA256SUMS.

Usage: aud_reboot_evidence_order.py <mp-micropool-server> <tests/fixtures> <repo/tests>
Exit 0 = defect NOT present, 1 = defect reproduced, 2 = control/infra failure.
"""
import pathlib
import shutil
import sys

sys.path.insert(0, sys.argv[3])
sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import mock_swap_rpc  # noqa: E402
import audit_support as A  # noqa: E402

A.configure(sys.argv[1], sys.argv[2])
UNSHARE = shutil.which("unshare")
OFFSET_SECONDS = 5_000_000  # ~58 days of uptime before the simulated reboot


class TimeShiftedPool(A.Pool):
    def __init__(self, name):
        super().__init__(name)
        self.shift = False

    def args(self, rpc_port, extra=None, first_sequence="176515"):
        base = super().args(rpc_port, extra, first_sequence)
        if self.shift:
            return [UNSHARE, "--user", "--map-root-user", "--time",
                    "--monotonic", str(OFFSET_SECONDS)] + base
        return base


def scenario(label, simulate_reboot):
    node = mock_swap_rpc.MockSwapNode(A.fixture)
    hs, ht, rpc_port = mock_swap_rpc.start_mock_server(node, 0)
    pool = TimeShiftedPool(label)
    out = {}
    try:
        # Lifetime 1 (pre-reboot boot when simulate_reboot): find, submit,
        # accept and confirm the historical fixture block.
        pool.shift = simulate_reboot
        before = pool.listening_count()
        proc = pool.start(rpc_port)
        assert pool.wait_listening(before), pool.text()[-2000:]
        miner = A.Miner(pool.listening_port())
        job = miner.job()
        assert job is not None
        miner.submit_fixture(job)
        assert A.wait_for(lambda: "block_confirmed" in pool.text(), 10.0), \
            "lifetime 1 never confirmed:\n" + pool.text()[-3000:]
        miner.close()
        pool.stop(proc)
        out["l1_state"] = pool.scalar("SELECT lifecycle_state FROM candidates")
        out["l1_evidence"] = pool.rows(
            "SELECT id, event, state_before, state_after, observed_ms FROM chain_evidence ORDER BY id")
        out["submits_after_l1"] = len(node.submit_ledger)

        # Lifetime 2 (post-reboot boot): chain advances past unlock height.
        pool.shift = False
        before = pool.listening_count()
        proc = pool.start(rpc_port)
        assert pool.wait_listening(before), pool.text()[-2000:]
        node.advance_synthetic(61)
        matured = A.wait_for(lambda: pool.text().count("block_matured") >= 1, 10.0)
        pool.stop(proc)
        out["l2_matured_logged"] = matured
        out["l2_state"] = pool.scalar("SELECT lifecycle_state FROM candidates")
        out["l2_evidence"] = pool.rows(
            "SELECT id, event, state_before, state_after, observed_ms FROM chain_evidence ORDER BY id")

        # Lifetime 3: ordinary restart on the same host/boot.
        before = pool.listening_count()
        proc = pool.start(rpc_port)
        listened = pool.wait_listening(before, 6.0)
        rc = proc.poll()
        if listened:
            pool.stop(proc)
        else:
            try:
                rc = proc.wait(timeout=5)
            except Exception:
                rc = None
        out["l3_listened"] = listened
        out["l3_rc"] = rc
        tail = [l for l in A.read_lines(pool.log) if "start error" in l or "validation failed" in l]
        out["l3_diagnostic"] = tail[-1] if tail else ""
        out["submits_total"] = len(node.submit_ledger)
        return out
    finally:
        A.kill_all_children()
        mock_swap_rpc.stop_mock_server(hs, ht)
        pool.cleanup()


def main():
    if UNSHARE is None:
        print("BLOCKED: unshare not available (adopted: reported as skip 77)")
        return 77
    ctl = scenario("control_same_boot", simulate_reboot=False)
    print("CONTROL (no reboot):", ctl)
    bug = scenario("reboot_between_confirm_and_mature", simulate_reboot=True)
    print("PROBE (reboot simulated):", bug)
    if not ctl["l3_listened"] or ctl["l2_state"] != 14:
        print("CONTROL FAILED")
        return 2
    if bug["l2_state"] != 14:
        print("PROBE setup did not reach matured state")
        return 2
    reproduced = not bug["l3_listened"]
    print(f"RESULT control_restart_ok={ctl['l3_listened']} "
          f"probe_restart_ok={bug['l3_listened']} reproduced={reproduced}")
    return 1 if reproduced else 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    finally:
        A.kill_all_children()
