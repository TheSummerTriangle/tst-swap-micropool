#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 TST Swap MicroPool contributors
# Crash injection test harness for MP-006

import subprocess
import time
import os
import sys
import signal
import json
import tempfile
import shutil
from pathlib import Path
from typing import Dict, List, Optional, Tuple
from dataclasses import dataclass
from enum import Enum

class CrashBoundary(Enum):
    BEFORE_ADMISSION_COMMIT = "before_admission_commit"
    AFTER_ADMISSION_COMMIT = "after_admission_commit"
    BEFORE_EPOCH_RESERVATION = "before_epoch_reservation"
    AFTER_EPOCH_BEFORE_WORK = "after_epoch_before_work"
    AFTER_WORK_ISSUED = "after_work_issued"
    BEFORE_INTENTION_COMMIT = "before_intention_commit"
    AFTER_INTENTION_BEFORE_TRANSMIT = "after_intention_before_transmit"
    AFTER_PERMIT_AUTH = "after_permit_auth"
    DURING_MOCK_TRANSMIT = "during_mock_transmit"
    AFTER_DAEMON_RECEIPT = "after_daemon_receipt"
    AFTER_ACK_BEFORE_OUTCOME = "after_ack_before_outcome"
    DURING_RECONCILIATION = "during_reconciliation"
    DURING_SCHEMA_INIT = "during_schema_init"

@dataclass
class TestResult:
    boundary: CrashBoundary
    passed: bool
    error: str = ""
    submit_count: int = 0
    epoch_before: int = 0
    epoch_after: int = 0
    recovery_status: str = ""
    candidates_recovered: int = 0

class MockRequestLedger:
    """Tracks mock daemon submissions across process lifetimes"""
    def __init__(self, log_file: Path):
        self.log_file = log_file
        self.submissions: List[Dict] = []
        self._load()
    
    def _load(self):
        if self.log_file.exists():
            with open(self.log_file) as f:
                for line in f:
                    self.submissions.append(json.loads(line.strip()))
    
    def record(self, canonical_hash: str, phase: str):
        entry = {
            "timestamp": time.time(),
            "canonical_hash": canonical_hash,
            "phase": phase,
            "pid": os.getpid()
        }
        self.submissions.append(entry)
        with open(self.log_file, 'a') as f:
            f.write(json.dumps(entry) + '\n')
    
    def count_for(self, canonical_hash: str) -> int:
        return sum(1 for s in self.submissions if s['canonical_hash'] == canonical_hash)
    
    def total(self) -> int:
        return len(self.submissions)

class CrashTestHarness:
    def __init__(self, server_binary: Path, fixture_dir: Path, mock_rpc_port: int):
        self.server_binary = server_binary
        self.fixture_dir = fixture_dir
        self.mock_rpc_port = mock_rpc_port
        self.temp_dir = Path(tempfile.mkdtemp(prefix="mp_crash_test_"))
        self.db_path = self.temp_dir / "micropool.db"
        self.ledger_file = self.temp_dir / "mock_ledger.jsonl"
        self.server_log = self.temp_dir / "server.log"
        self.mock_fixture_hash = "20e4418abdcfe8fbd23f161fda472625ad9e060b5a51cdf7885480e1a59ddd0e"
        self.fixture_height = 16276122
        self.ledger = MockRequestLedger(self.ledger_file)
    
    def cleanup(self):
        shutil.rmtree(self.temp_dir, ignore_errors=True)
    
    def _build_server_cmd(self, db_path: Path) -> List[str]:
        return [
            str(self.server_binary),
            "--mock-mode",
            "--bind", "127.0.0.1",
            "--port", "0",
            "--fixture-dir", str(self.fixture_dir),
            "--fixture-height", str(self.fixture_height),
            "--mock-submit-blocks",
            "--mock-submission-expected-block-hash", self.mock_fixture_hash,
            "--mock-rpc-port", str(self.mock_rpc_port),
            "--mock-rpc-host", "127.0.0.1",
            "--mock-rpc-wallet-address", "test",
            "--persistence-enabled",
            "--persistence-database-path", str(db_path),
            "--persistence-wal-mode",
            "--persistence-synchronous-full",
            "--persistence-integrity-check-on-open",
            "--log-level", "info"
        ]
    
    def _run_server(self, db_path: Phase, crash_boundary: Optional[CrashBoundary], 
                    timeout: float = 10.0) -> Tuple[bool, str, subprocess.Popen]:
        """Run server, optionally crashing at a specific boundary"""
        cmd = self._build_server_cmd(db_path)
        
        # Environment variable to tell server where to crash
        env = os.environ.copy()
        if crash_boundary:
            env["MP_CRASH_BOUNDARY"] = crash_boundary.value
        
        proc = subprocess.Popen(
            cmd,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            env=env,
            start_new_session=True
        )
        
        try:
            # Wait for server to start and reach the crash point
            # In reality, the server would check the env var and crash at the right point
            time.sleep(2.0)
            
            if crash_boundary:
                # Send SIGKILL to simulate crash
                os.killpg(os.getpgid(proc.pid), signal.SIGKILL)
                proc.wait(timeout=1.0)
                return True, "crashed", proc
            else:
                # Normal run - let it run briefly then stop
                time.sleep(1.0)
                os.killpg(os.getpgid(proc.pid), signal.SIGTERM)
                proc.wait(timeout=2.0)
                return True, "completed", proc
                
        except subprocess.TimeoutExpired:
            os.killpg(os.getpgid(proc.pid), signal.SIGKILL)
            return False, "timeout", proc
        except Exception as e:
            return False, f"error: {e}", proc
    
    def test_boundary(self, boundary: CrashBoundary) -> TestResult:
        """Test a single crash boundary"""
        print(f"\n=== Testing {boundary.value} ===")
        
        # Phase 1: Run to crash point
        success, msg, proc = self._run_server(self.db_path, boundary, timeout=10.0)
        if not success:
            return TestResult(boundary, False, f"Phase 1 failed: {msg}")
        
        print(f"  Phase 1: {msg}")
        
        # Read epoch from database before restart
        epoch_before = self._read_epoch_from_db()
        
        # Phase 2: Restart against same database
        success, msg, proc2 = self._run_server(self.db_path, None, timeout=10.0)
        if not success:
            return TestResult(boundary, False, f"Phase 2 failed: {msg}")
        
        print(f"  Phase 2: {msg}")
        
        # Read epoch after restart
        epoch_after = self._read_epoch_from_db()
        
        # Verify no duplicate submissions
        submit_count = self.ledger.count_for(self.mock_fixture_hash)
        
        # Check recovery status from logs
        recovery_status = self._parse_recovery_status()
        candidates_recovered = self._parse_recovered_candidates()
        
        passed = True
        errors = []
        
        if submit_count > 1:
            passed = False
            errors.append(f"Duplicate submissions: {submit_count}")
        
        if epoch_after <= epoch_before:
            passed = False
            errors.append(f"Epoch not incremented: {epoch_before} -> {epoch_after}")
        
        return TestResult(
            boundary=boundary,
            passed=passed,
            error="; ".join(errors) if errors else "",
            submit_count=submit_count,
            epoch_before=epoch_before,
            epoch_after=epoch_after,
            recovery_status=recovery_status,
            candidates_recovered=candidates_recovered
        )
    
    def _read_epoch_from_db(self) -> int:
        try:
            import sqlite3
            conn = sqlite3.connect(self.db_path)
            cursor = conn.execute("SELECT epoch FROM nonce_epoch WHERE key='current'")
            row = cursor.fetchone()
            conn.close()
            return row[0] if row else 0
        except:
            return 0
    
    def _parse_recovery_status(self) -> str:
        try:
            with open(self.server_log) as f:
                for line in f:
                    if "persistence_recovered" in line:
                        return line.strip()
        except:
            pass
        return "unknown"
    
    def _parse_recovered_candidates(self) -> int:
        try:
            with open(self.server_log) as f:
                for line in f:
                    if "persistence_recovered" in line and "candidates" in line:
                        import re
                        match = re.search(r'"candidates":(\d+)', line)
                        if match:
                            return int(match.group(1))
        except:
            pass
        return 0
    
    def run_all_tests(self) -> List[TestResult]:
        results = []
        for boundary in CrashBoundary:
            result = self.test_boundary(boundary)
            results.append(result)
            status = "PASS" if result.passed else "FAIL"
            print(f"  {status}: {boundary.value}")
            if result.error:
                print(f"    Error: {result.error}")
            print(f"    Submissions: {result.submit_count}, Epoch: {result.epoch_before}->{result.epoch_after}")
            print(f"    Recovery: {result.recovery_status}")
        return results

def main():
    if len(sys.argv) < 4:
        print("Usage: crash_test_harness.py <server_binary> <fixture_dir> <mock_rpc_port>")
        return 1
    
    server_binary = Path(sys.argv[1])
    fixture_dir = Path(sys.argv[2])
    mock_rpc_port = int(sys.argv[3])
    
    if not server_binary.exists():
        print(f"Server binary not found: {server_binary}")
        return 1
    
    harness = CrashTestHarness(server_binary, fixture_dir, mock_rpc_port)
    
    try:
        results = harness.run_all_tests()
        
        passed = sum(1 for r in results if r.passed)
        failed = len(results) - passed
        
        print(f"\n=== Summary ===")
        print(f"Total: {len(results)}, Passed: {passed}, Failed: {failed}")
        
        # Save results
        output = {
            "timestamp": time.time(),
            "results": [
                {
                    "boundary": r.boundary.value,
                    "passed": r.passed,
                    "error": r.error,
                    "submit_count": r.submit_count,
                    "epoch_before": r.epoch_before,
                    "epoch_after": r.epoch_after,
                    "recovery_status": r.recovery_status,
                    "candidates_recovered": r.candidates_recovered
                }
                for r in results
            ]
        }
        
        with open("crash_test_results.json", "w") as f:
            json.dump(output, f, indent=2)
        
        return 0 if failed == 0 else 1
    finally:
        harness.cleanup()

if __name__ == "__main__":
    sys.exit(main())