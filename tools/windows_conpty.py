# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 TST Swap MicroPool contributors
"""Minimal Windows ConPTY harness for native console regression tests (stdlib only)."""
import ctypes
import ctypes.wintypes as wt
import os
import re
import subprocess
import threading
import time

if os.name == "nt":
    kernel32 = ctypes.WinDLL("kernel32", use_last_error=True)
else:
    kernel32 = None

PROC_THREAD_ATTRIBUTE_PSEUDOCONSOLE = 0x00020016
EXTENDED_STARTUPINFO_PRESENT = 0x00080000
CREATE_UNICODE_ENVIRONMENT = 0x00000400
WAIT_OBJECT_0 = 0
WAIT_TIMEOUT = 0x00000102
STILL_ACTIVE = 259


class COORD(ctypes.Structure):
    _fields_ = [("X", ctypes.c_short), ("Y", ctypes.c_short)]


class STARTUPINFOW(ctypes.Structure):
    _fields_ = [
        ("cb", wt.DWORD),
        ("lpReserved", wt.LPWSTR),
        ("lpDesktop", wt.LPWSTR),
        ("lpTitle", wt.LPWSTR),
        ("dwX", wt.DWORD),
        ("dwY", wt.DWORD),
        ("dwXSize", wt.DWORD),
        ("dwYSize", wt.DWORD),
        ("dwXCountChars", wt.DWORD),
        ("dwYCountChars", wt.DWORD),
        ("dwFillAttribute", wt.DWORD),
        ("dwFlags", wt.DWORD),
        ("wShowWindow", wt.WORD),
        ("cbReserved2", wt.WORD),
        ("lpReserved2", ctypes.POINTER(ctypes.c_byte)),
        ("hStdInput", wt.HANDLE),
        ("hStdOutput", wt.HANDLE),
        ("hStdError", wt.HANDLE),
    ]


class STARTUPINFOEXW(ctypes.Structure):
    _fields_ = [
        ("StartupInfo", STARTUPINFOW),
        ("lpAttributeList", ctypes.c_void_p),
    ]


class PROCESS_INFORMATION(ctypes.Structure):
    _fields_ = [
        ("hProcess", wt.HANDLE),
        ("hThread", wt.HANDLE),
        ("dwProcessId", wt.DWORD),
        ("dwThreadId", wt.DWORD),
    ]


if os.name == "nt":
    kernel32.CreatePipe.argtypes = [
        ctypes.POINTER(wt.HANDLE), ctypes.POINTER(wt.HANDLE),
        ctypes.c_void_p, wt.DWORD,
    ]
    kernel32.CreatePipe.restype = wt.BOOL
    kernel32.CreatePseudoConsole.argtypes = [
        COORD, wt.HANDLE, wt.HANDLE, wt.DWORD, ctypes.POINTER(ctypes.c_void_p),
    ]
    kernel32.CreatePseudoConsole.restype = ctypes.c_long
    kernel32.ClosePseudoConsole.argtypes = [ctypes.c_void_p]
    kernel32.ClosePseudoConsole.restype = None
    kernel32.InitializeProcThreadAttributeList.argtypes = [
        ctypes.c_void_p, wt.DWORD, wt.DWORD, ctypes.POINTER(ctypes.c_size_t),
    ]
    kernel32.InitializeProcThreadAttributeList.restype = wt.BOOL
    kernel32.UpdateProcThreadAttribute.argtypes = [
        ctypes.c_void_p, wt.DWORD, ctypes.c_size_t, ctypes.c_void_p,
        ctypes.c_size_t, ctypes.c_void_p, ctypes.c_void_p,
    ]
    kernel32.UpdateProcThreadAttribute.restype = wt.BOOL
    kernel32.DeleteProcThreadAttributeList.argtypes = [ctypes.c_void_p]
    kernel32.DeleteProcThreadAttributeList.restype = None
    kernel32.CreateProcessW.argtypes = [
        wt.LPCWSTR, wt.LPWSTR, ctypes.c_void_p, ctypes.c_void_p, wt.BOOL,
        wt.DWORD, ctypes.c_void_p, wt.LPCWSTR,
        ctypes.POINTER(STARTUPINFOEXW), ctypes.POINTER(PROCESS_INFORMATION),
    ]
    kernel32.CreateProcessW.restype = wt.BOOL
    kernel32.CloseHandle.argtypes = [wt.HANDLE]
    kernel32.CloseHandle.restype = wt.BOOL
    kernel32.ReadFile.argtypes = [
        wt.HANDLE, ctypes.c_void_p, wt.DWORD, ctypes.POINTER(wt.DWORD),
        ctypes.c_void_p,
    ]
    kernel32.ReadFile.restype = wt.BOOL
    kernel32.WriteFile.argtypes = [
        wt.HANDLE, ctypes.c_void_p, wt.DWORD, ctypes.POINTER(wt.DWORD),
        ctypes.c_void_p,
    ]
    kernel32.WriteFile.restype = wt.BOOL
    kernel32.WaitForSingleObject.argtypes = [wt.HANDLE, wt.DWORD]
    kernel32.WaitForSingleObject.restype = wt.DWORD
    kernel32.GetExitCodeProcess.argtypes = [wt.HANDLE, ctypes.POINTER(wt.DWORD)]
    kernel32.GetExitCodeProcess.restype = wt.BOOL
    kernel32.TerminateProcess.argtypes = [wt.HANDLE, wt.UINT]
    kernel32.TerminateProcess.restype = wt.BOOL


def _check(ok, what):
    if not ok:
        raise OSError("%s failed: %d" % (what, ctypes.get_last_error()))


class ConPtyProcess:
    def __init__(self, argv, cwd=None, env=None, cols=120, rows=30):
        if os.name != "nt":
            raise OSError("ConPTY is only available on Windows")
        self._input = None
        self._output = None
        self._hpc = None
        self._process = None
        self._thread_handle = None
        self._reader = None
        self._buffer = bytearray()
        self._lock = threading.Lock()
        self._closed = False

        in_read = wt.HANDLE()
        in_write = wt.HANDLE()
        out_read = wt.HANDLE()
        out_write = wt.HANDLE()
        _check(kernel32.CreatePipe(ctypes.byref(in_read),
                                   ctypes.byref(in_write), None, 0),
               "CreatePipe(input)")
        _check(kernel32.CreatePipe(ctypes.byref(out_read),
                                   ctypes.byref(out_write), None, 0),
               "CreatePipe(output)")

        hpc = ctypes.c_void_p()
        hr = kernel32.CreatePseudoConsole(COORD(cols, rows), in_read, out_write,
                                          0, ctypes.byref(hpc))
        if hr != 0:
            for handle in (in_read, in_write, out_read, out_write):
                kernel32.CloseHandle(handle)
            raise OSError("CreatePseudoConsole failed: 0x%08x" % (hr & 0xFFFFFFFF))
        kernel32.CloseHandle(in_read)
        kernel32.CloseHandle(out_write)
        self._input = in_write
        self._output = out_read
        self._hpc = hpc

        attribute_size = ctypes.c_size_t(0)
        kernel32.InitializeProcThreadAttributeList(None, 1, 0,
                                                   ctypes.byref(attribute_size))
        self._attributes = ctypes.create_string_buffer(attribute_size.value)
        _check(kernel32.InitializeProcThreadAttributeList(
            self._attributes, 1, 0, ctypes.byref(attribute_size)),
            "InitializeProcThreadAttributeList")
        _check(kernel32.UpdateProcThreadAttribute(
            self._attributes, 0, PROC_THREAD_ATTRIBUTE_PSEUDOCONSOLE,
            hpc, ctypes.sizeof(ctypes.c_void_p), None, None),
            "UpdateProcThreadAttribute")

        startup = STARTUPINFOEXW()
        startup.StartupInfo.cb = ctypes.sizeof(STARTUPINFOEXW)
        startup.StartupInfo.dwFlags = 0x00000100  # STARTF_USESTDHANDLES
        startup.StartupInfo.hStdInput = None
        startup.StartupInfo.hStdOutput = None
        startup.StartupInfo.hStdError = None
        startup.lpAttributeList = ctypes.cast(self._attributes, ctypes.c_void_p)
        info = PROCESS_INFORMATION()
        command_line = ctypes.create_unicode_buffer(subprocess.list2cmdline(argv))
        env_block = None
        env_pointer = None
        flags = EXTENDED_STARTUPINFO_PRESENT
        if env is not None:
            entries = "\0".join("%s=%s" % (key, value) for key, value in sorted(
                env.items(), key=lambda item: item[0].upper()))
            env_block = ctypes.create_unicode_buffer(entries + "\0")
            env_pointer = ctypes.cast(env_block, ctypes.c_void_p)
            flags |= CREATE_UNICODE_ENVIRONMENT
        current_dir = str(cwd) if cwd else None
        ok = kernel32.CreateProcessW(
            None, command_line, None, None, False, flags, env_pointer,
            current_dir, ctypes.byref(startup), ctypes.byref(info))
        kernel32.DeleteProcThreadAttributeList(self._attributes)
        if not ok:
            error = ctypes.get_last_error()
            kernel32.ClosePseudoConsole(self._hpc)
            self._hpc = None
            kernel32.CloseHandle(self._input)
            kernel32.CloseHandle(self._output)
            raise OSError("CreateProcessW failed: %d" % error)
        self._process = info.hProcess
        self._thread_handle = info.hThread
        self._reader = threading.Thread(target=self._pump, daemon=True)
        self._reader.start()

    def _pump(self):
        buffer = ctypes.create_string_buffer(4096)
        read = wt.DWORD(0)
        while True:
            ok = kernel32.ReadFile(self._output,
                                   ctypes.cast(buffer, ctypes.c_void_p),
                                   len(buffer), ctypes.byref(read), None)
            if not ok or read.value == 0:
                break
            with self._lock:
                self._buffer.extend(buffer.raw[:read.value])

    def output(self):
        with self._lock:
            return bytes(self._buffer)

    def text(self):
        return self.output().decode("utf-8", "replace")

    def clean_text(self):
        text = self.text()
        text = re.sub(r"\x1b\][^\x07\x1b]*(?:\x07|\x1b\\)", "", text)
        text = re.sub(r"\x1b\[[0-9;?]*[ -/]*[@-~]", "", text)
        return text.replace("\x07", "")

    def wait_for(self, needle, timeout=10.0):
        deadline = time.time() + timeout
        while time.time() < deadline:
            if needle in self.text() or needle in self.clean_text():
                return True
            if self.exit_code() is not None:
                return needle in self.text() or needle in self.clean_text()
            time.sleep(0.05)
        return needle in self.text() or needle in self.clean_text()

    def write(self, data):
        if isinstance(data, str):
            data = data.encode("ascii")
        written = wt.DWORD(0)
        buffer = ctypes.create_string_buffer(data, len(data))
        _check(kernel32.WriteFile(self._input,
                                  ctypes.cast(buffer, ctypes.c_void_p),
                                  len(data), ctypes.byref(written), None),
               "WriteFile")

    def exit_code(self):
        if self._process is None:
            return None
        code = wt.DWORD(0)
        if not kernel32.GetExitCodeProcess(self._process, ctypes.byref(code)):
            return None
        return None if code.value == STILL_ACTIVE else int(code.value)

    def wait_exit(self, timeout=10.0):
        if self._process is None:
            return None
        result = kernel32.WaitForSingleObject(self._process,
                                              int(timeout * 1000))
        if result != WAIT_OBJECT_0:
            return None
        return self.exit_code()

    def drain(self, timeout=2.0, quiet=0.25):
        """Wait (bounded) for output written before exit to reach the buffer.

        ConPTY has no EOF while the pseudoconsole is open, so the reader
        thread can still be delivering the final bytes after the process has
        exited. Returns once the buffer has been unchanged for `quiet` seconds
        or `timeout` elapses.
        """
        deadline = time.time() + timeout
        last = len(self.output())
        stable_since = time.time()
        while time.time() < deadline:
            time.sleep(0.02)
            size = len(self.output())
            if size != last:
                last = size
                stable_since = time.time()
            elif time.time() - stable_since >= quiet:
                break
        return self.output()

    def terminate(self):
        if self._process is not None and self.exit_code() is None:
            kernel32.TerminateProcess(self._process, 1)
            kernel32.WaitForSingleObject(self._process, 5000)

    def close(self):
        if self._closed:
            return
        self._closed = True
        self.terminate()
        if self._hpc is not None:
            kernel32.ClosePseudoConsole(self._hpc)
            self._hpc = None
        if self._input is not None:
            kernel32.CloseHandle(self._input)
            self._input = None
        if self._reader is not None:
            self._reader.join(timeout=3)
            self._reader = None
        if self._output is not None:
            kernel32.CloseHandle(self._output)
            self._output = None
        if self._process is not None:
            kernel32.CloseHandle(self._process)
            self._process = None
        if self._thread_handle is not None:
            kernel32.CloseHandle(self._thread_handle)
            self._thread_handle = None

    def __enter__(self):
        return self

    def __exit__(self, exc_type, exc, tb):
        self.close()
        return False
