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

    def test_first_managed_nx_from_amd64_uses_the_original_thread_frame(self):
        result = self.run_thread_probe(first_amd64=True)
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

    def run_thread_probe(self, fault=False, cwd=None, first_amd64=False):
        probe = ("import runpy, sys\n"
                 f"sys.path[:] = {sys.path!r}\n"
                 f"runpy.run_path({__file__!r})['TestWow64ThreadStart']()"
                 f".exercise_thread_start({fault!r}, {first_amd64!r})\n")
        return subprocess.run([sys.executable, "-B", "-c", probe],
                              capture_output=True, timeout=20, cwd=cwd)

    def exercise_thread_start(self, fault, first_amd64):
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
        kernel32.VirtualAlloc.argtypes = (ctypes.c_void_p, ctypes.c_size_t, wintypes.DWORD, wintypes.DWORD)
        kernel32.VirtualAlloc.restype = ctypes.c_void_p
        kernel32.VirtualProtect.argtypes = (ctypes.c_void_p, ctypes.c_size_t, wintypes.DWORD,
                                            ctypes.POINTER(wintypes.DWORD))
        kernel32.VirtualFree.argtypes = (ctypes.c_void_p, ctypes.c_size_t, wintypes.DWORD)
        kernel32.GetCurrentProcess.restype = wintypes.HANDLE
        kernel32.FlushInstructionCache.argtypes = (wintypes.HANDLE, ctypes.c_void_p, ctypes.c_size_t)

        entry = 0x30000000
        entry64, return32 = entry + 0x20, entry + 0x40
        x86_cs, amd64_cs = 0x23, 0x33
        with closing(Uc(UC_ARCH_X86, UC_MODE_32)) as uc:
            uc.mem_map(entry, 0x1000)
            native = None
            if fault:
                raise_pc = ctypes.cast(kernel32.RaiseException, ctypes.c_void_p).value
                arguments = bytes.fromhex("6a 00 6a 00 6a 00 68 34 12 00 e0")
                uc.mem_write(entry, arguments + b"\xb8" + struct.pack("<I", raise_pc)
                             + bytes.fromhex("ff d0 31 c0 c2 04 00"))
            elif first_amd64:
                high = 0x241000000
                uc.mem_map(high, 0x1000)
                uc.mem_write(return32, bytes.fromhex("c2 04 00"))
                uc.mem_write(high, bytes.fromhex("44 89 c8 83 c0 07 48 ff 2d 00 00 00 00")
                             + struct.pack("<QH", return32, x86_cs))
                native = kernel32.VirtualAlloc(None, 0x1000, 0x3000, 0x04)
                if not native:
                    raise ctypes.WinError(ctypes.get_last_error())
                # The real thread starts outside user-code regions, then enters the managed AMD64 page.
                amd64 = (bytes.fromhex("44 8b 4c 24 04 49 bb") + struct.pack("<Q", high)
                         + bytes.fromhex("41 ff e3"))
                ctypes.memmove(native, b"\xea" + struct.pack("<IH", native + 7, amd64_cs) + amd64,
                               7 + len(amd64))
                old = wintypes.DWORD()
                if not kernel32.VirtualProtect(native, 0x1000, 0x20, ctypes.byref(old)):
                    raise ctypes.WinError(ctypes.get_last_error())
                if not kernel32.FlushInstructionCache(kernel32.GetCurrentProcess(), native, 7 + len(amd64)):
                    raise ctypes.WinError(ctypes.get_last_error())
            else:
                # Read the x86 thread argument and far jump to the default AMD64 code segment.
                uc.mem_write(entry, bytes.fromhex("8b 44 24 04 ea") + struct.pack("<IH", entry64, amd64_cs))
                # Add seven through R8D, then far jump back for the original stdcall return.
                uc.mem_write(entry64, bytes.fromhex("41 b8 07 00 00 00 44 01 c0 48 ff 2d 00 00 00 00")
                             + struct.pack("<QH", return32, x86_cs))
                uc.mem_write(return32, bytes.fromhex("c2 04 00"))
            thread_id = wintypes.DWORD()
            flags = 0x0004 if fault else 0  # CREATE_SUSPENDED lets the probe identify its trace first.
            thread = kernel32.CreateThread(None, 0, native if first_amd64 else entry, 35, flags,
                                           ctypes.byref(thread_id))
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
                if native:
                    kernel32.VirtualFree(native, 0, 0x8000)


if __name__ == "__main__":
    unittest.main()
