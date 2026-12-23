"""Run both code modes on a WoW64 thread started at a managed x86 entry."""

import ctypes
import re
import struct
import subprocess
import sys
import tempfile
import unittest
from contextlib import closing
from ctypes import wintypes
from pathlib import Path

from unicorn import Uc, UC_ARCH_X86, UC_MODE_32


@unittest.skipUnless(struct.calcsize("P") == 4, "requires Windows PE32 on AMD64")
class TestWow64ThreadStart(unittest.TestCase):
    def test_managed_thread_uses_both_default_code_segments(self):
        result = self.run_thread_probe()
        self.assertEqual(result.returncode, 0, result.stderr.decode(errors="replace"))

    def test_native_x86_fault_reaches_thread_notification(self):
        with tempfile.TemporaryDirectory() as directory:
            result = self.run_thread_probe(fault=True, cwd=directory)
            self.assertNotEqual(result.returncode, 0)
            output = result.stdout.decode(errors="replace")
            log_name = re.search(r"^thread-log=(\d+-\d+)\r?$", output, re.MULTILINE)
            self.assertIsNotNone(log_name, output)
            log = (Path(directory) / "trace" / f"{log_name[1]}.log").read_text(encoding="utf-8")
            self.assertIn("未处理异常：ExceptionCode=0xe0001234", log)

    def run_thread_probe(self, fault=False, cwd=None):
        probe = ("import runpy, sys\n"
                 f"sys.path[:] = {sys.path!r}\n"
                 f"runpy.run_path({__file__!r})['TestWow64ThreadStart']()"
                 f".exercise_thread_start({fault!r})\n")
        return subprocess.run([sys.executable, "-B", "-c", probe],
                              capture_output=True, timeout=20, cwd=cwd)

    def exercise_thread_start(self, fault):
        kernel32 = ctypes.WinDLL("kernel32", use_last_error=True)
        kernel32.SetErrorMode(0x0002)  # SEM_NOGPFAULTERRORBOX
        kernel32.CreateThread.argtypes = (
            ctypes.c_void_p, ctypes.c_size_t, ctypes.c_void_p, ctypes.c_void_p,
            wintypes.DWORD, ctypes.POINTER(wintypes.DWORD),
        )
        kernel32.CreateThread.restype = wintypes.HANDLE
        kernel32.WaitForSingleObject.argtypes = (wintypes.HANDLE, wintypes.DWORD)
        kernel32.WaitForSingleObject.restype = wintypes.DWORD
        kernel32.ResumeThread.argtypes = (wintypes.HANDLE,)
        kernel32.ResumeThread.restype = wintypes.DWORD
        kernel32.GetExitCodeThread.argtypes = (wintypes.HANDLE, ctypes.POINTER(wintypes.DWORD))
        kernel32.GetExitCodeThread.restype = wintypes.BOOL
        kernel32.CloseHandle.argtypes = (wintypes.HANDLE,)

        entry = 0x30000000
        entry64, return32 = entry + 0x20, entry + 0x40
        x86_cs, amd64_cs = 0x23, 0x33
        with closing(Uc(UC_ARCH_X86, UC_MODE_32)) as uc:
            uc.mem_map(entry, 0x1000)
            if fault:
                raise_pc = ctypes.cast(kernel32.RaiseException, ctypes.c_void_p).value
                arguments = bytes.fromhex("6a 00 6a 00 6a 00 68 34 12 00 e0")
                uc.mem_write(entry, arguments + b"\xb8" + struct.pack("<I", raise_pc)
                             + bytes.fromhex("ff d0 31 c0 c2 04 00"))
            else:
                # Read the x86 thread argument and far jump to the default AMD64 code segment.
                uc.mem_write(entry, bytes.fromhex("8b 44 24 04 ea") + struct.pack("<IH", entry64, amd64_cs))
                # Add seven through R8D, then far jump back for the original stdcall return.
                uc.mem_write(entry64, bytes.fromhex("41 b8 07 00 00 00 44 01 c0 48 ff 2d 00 00 00 00")
                             + struct.pack("<QH", return32, x86_cs))
                uc.mem_write(return32, bytes.fromhex("c2 04 00"))
            thread_id = wintypes.DWORD()
            flags = 0x0004 if fault else 0  # CREATE_SUSPENDED lets the probe identify its trace first.
            thread = kernel32.CreateThread(None, 0, entry, 35, flags, ctypes.byref(thread_id))
            if not thread:
                raise ctypes.WinError(ctypes.get_last_error())
            try:
                if fault:
                    print(f"thread-log={kernel32.GetCurrentProcessId()}-{thread_id.value}", flush=True)
                    self.assertEqual(kernel32.ResumeThread(thread), 1)
                self.assertEqual(kernel32.WaitForSingleObject(thread, 0xffffffff), 0)
                if fault:
                    return  # The parent will reject a successful probe exit.
                status = wintypes.DWORD()
                if not kernel32.GetExitCodeThread(thread, ctypes.byref(status)):
                    raise ctypes.WinError(ctypes.get_last_error())
                self.assertEqual(status.value, 42)
            finally:
                kernel32.CloseHandle(thread)


if __name__ == "__main__":
    unittest.main()
