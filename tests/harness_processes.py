# SPDX-License-Identifier: GPL-3.0-or-later
"""Child-process registry for offline test harnesses (MP-006-R3, brief §16).

Every server process a harness starts is launched through spawn(), which
places it in its own session/process group and records it. reap_all() runs
at interpreter exit (normal exit, uncaught exception, sys.exit) and on
SIGTERM/SIGINT/SIGHUP delivered to the harness, and terminates each
recorded process group individually: SIGTERM, a bounded wait, then SIGKILL.
Nothing outside the registry is ever signalled (no killall/pkill).

The registry also writes an optional cleanup ledger (MP_HARNESS_CLEANUP_LOG)
so receipts can show that every started process was accounted for.
"""

import atexit
import json
import os
import signal
import subprocess
import sys
import time

_children = []
_ledger_path = os.environ.get("MP_HARNESS_CLEANUP_LOG")


def _ledger(event, **fields):
    if not _ledger_path:
        return
    try:
        with open(_ledger_path, "a") as f:
            f.write(json.dumps({"event": event, "harness_pid": os.getpid(), **fields}) + "\n")
    except OSError:
        pass


def spawn(args, **kwargs):
    """Start a child in its own process group and register it."""
    kwargs["start_new_session"] = True
    proc = subprocess.Popen(args, **kwargs)
    _children.append(proc)
    _ledger("spawned", pid=proc.pid, exe=str(args[0]))
    return proc


def _signal_group(proc, sig):
    try:
        os.killpg(proc.pid, sig)  # pgid == pid because of start_new_session
    except ProcessLookupError:
        pass
    except PermissionError:
        pass


def reap(proc, wait=3.0):
    """Terminate one registered child (and its group); idempotent."""
    if proc.poll() is None:
        _signal_group(proc, signal.SIGTERM)
        try:
            proc.wait(timeout=wait)
        except subprocess.TimeoutExpired:
            _signal_group(proc, signal.SIGKILL)
            try:
                proc.wait(timeout=wait)
            except subprocess.TimeoutExpired:
                pass
    else:
        # The leader exited; make sure nothing else survived in its group.
        _signal_group(proc, signal.SIGKILL)
    _ledger("reaped", pid=proc.pid, returncode=proc.returncode)


def reap_all():
    while _children:
        reap(_children.pop())


def alive_children():
    return [p.pid for p in _children if p.poll() is None]


def _on_signal(signum, _frame):
    reap_all()
    _ledger("harness_signalled", signal=signum)
    sys.exit(128 + signum)


atexit.register(reap_all)
for _sig in (signal.SIGTERM, signal.SIGINT, signal.SIGHUP):
    try:
        signal.signal(_sig, _on_signal)
    except (ValueError, OSError):
        pass
