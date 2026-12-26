"""Run real WoW64 threads entering managed x86 and AMD64 code."""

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
    # 覆盖受管线程启动后可使用两种默认代码段。
    def test_managed_thread_uses_both_default_code_segments(self):
        result = self.run_thread_probe()
        self.assertEqual(result.returncode, 0, result.stderr.decode(errors="replace"))

    # 覆盖首次由 AMD64 NX 进入受管执行时使用原 Windows 线程帧。
    def test_first_managed_nx_from_amd64_uses_the_original_thread_frame(self):
        result = self.run_thread_probe(first_amd64=True)
        self.assertEqual(result.returncode, 0, result.stderr.decode(errors="replace"))

    # 覆盖旧 Uc 关闭后 AMD64 NX 复用线程配对。
    def test_amd64_nx_reuses_the_pair_after_its_previous_uc_is_closed(self):
        result = self.run_thread_probe(first_amd64=True, paired=True)
        self.assertEqual(result.returncode, 0, result.stderr.decode(errors="replace"))

    # 覆盖首次 AMD64 受管 NX 交付 AVX 状态。
    def test_first_managed_nx_from_amd64_preserves_avx(self):
        get_features = ctypes.windll.kernel32.GetEnabledXStateFeatures
        get_features.restype = ctypes.c_uint64
        if not get_features() & (1 << 2):
            self.skipTest("requires AVX XSTATE")
        result = self.run_thread_probe(first_amd64=True, avx=True)
        self.assertEqual(result.returncode, 0, result.stderr.decode(errors="replace"))

    # 覆盖 x86 工作线程原生异常到达线程未处理通知。
    def test_native_x86_fault_reaches_thread_notification(self):
        with tempfile.TemporaryDirectory() as directory:
            result = self.run_thread_probe(fault=True, cwd=directory)
            self.assertNotEqual(result.returncode, 0)
            output = result.stdout.decode(errors="replace")
            log_name = re.search(r"^thread-log=(\d+-\d+)\r?$", output, re.MULTILINE)
            self.assertIsNotNone(log_name, output)
            log = (Path(directory) / "trace" / f"{log_name[1]}.log").read_text(encoding="utf-8")
            self.assertIn("未处理异常：ExceptionCode=0xe0001234", log)

    # 在独立进程运行线程启动探针，返回含退出状态和输出的进程结果。
    # fault 选择故障场景，cwd 为子进程工作目录，first_amd64 选择首次 AMD64 NX。
    # paired 选择预先配对并关闭旧 Uc，avx 选择传递 AVX 状态。
    def run_thread_probe(self, fault=False, cwd=None, first_amd64=False, paired=False, avx=False):
        probe = ("import runpy, sys\n"
                 f"sys.path[:] = {sys.path!r}\n"
                 f"runpy.run_path({__file__!r})['TestWow64ThreadStart']()"
                 f".exercise_thread_start({fault!r}, {first_amd64!r}, {paired!r}, {avx!r})\n")
        return subprocess.run([sys.executable, "-B", "-c", probe],
                              capture_output=True, timeout=20, cwd=cwd)

    # 启动测试线程并观察首次接入及返回结果。
    # fault 决定是否触发故障，first_amd64 决定首次 NX 的模式，paired 启用预先配对，avx 启用 AVX 现场测试。
    def exercise_thread_start(self, fault, first_amd64, paired, avx):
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
        pair_completed = []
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
                x86_code = b""
                if paired:
                    pair_target = entry + 7
                    pair_code = bytes.fromhex("65 8b 04 25 68 00 00 00")
                    uc.mem_write(entry, b"\xea" + struct.pack("<IH", pair_target, amd64_cs) + pair_code)

                    # 在目标线程建立配对并关闭临时 Uc，保留线程级资源。
                    @ctypes.WINFUNCTYPE(None)
                    def pair_thread():
                        # A GUEST TEB64.LastErrorValue read creates the AMD64 environment.
                        with closing(Uc(UC_ARCH_X86, UC_MODE_32)) as previous:
                            previous.emu_start(entry, pair_target + len(pair_code))
                        pair_completed.append(True)

                    x86_code = b"\xb8" + struct.pack("<I", ctypes.cast(pair_thread, ctypes.c_void_p).value)
                    x86_code += bytes.fromhex("ff d0")

                # The real thread starts outside user-code regions, then enters the managed AMD64 page.
                amd64_code = bytes.fromhex("44 8b 4c 24 04")  # Load the original thread argument into R9D.
                if avx:
                    avx_source = ctypes.create_string_buffer(bytes.fromhex("18fe4761b3c28a4524f18a681794d298"), 16)
                    avx_result = ctypes.create_string_buffer(16)
                    amd64_code += b"\x48\xb8" + struct.pack("<Q", ctypes.addressof(avx_source))
                    amd64_code += bytes.fromhex("c4 63 05 18 38 01")  # VINSERTF128 YMM15,YMM15,[RAX],1.
                    amd64_code += b"\x49\xba" + struct.pack("<Q", ctypes.addressof(avx_result))
                jump = bytes.fromhex("41 ff e3")  # JMP R11.
                amd64_code += b"\x49\xbb" + struct.pack("<Q", high) + jump
                native = kernel32.VirtualAlloc(None, 0x1000, 0x3000, 0x04)
                if not native:
                    raise ctypes.WinError(ctypes.get_last_error())
                trampoline = (x86_code + b"\xea" + struct.pack("<IH", native + len(x86_code) + 7, amd64_cs)
                              + amd64_code)
                guest_code = bytes.fromhex("44 89 c8 83 c0 07")
                far_return = bytes.fromhex("48 ff 2d 00 00 00 00") + struct.pack("<QH", return32, x86_cs)
                if avx:
                    # The real AMD64 continuation observes YMM15 after the Uc has run.
                    guest_code += b"\x49\xbb" + struct.pack("<Q", native + len(trampoline)) + jump
                    trampoline += bytes.fromhex("c4 43 7d 19 3a 01")  # VEXTRACTF128 [R10],YMM15,1.
                    # Return to the original x86 caller through the adjacent native RET 4.
                    trampoline += bytes.fromhex("6a 23 4c 8d 1d 04 00 00 00 41 53 48 cb c2 04 00")
                else:
                    guest_code += far_return
                uc.mem_write(high, guest_code)
                ctypes.memmove(native, trampoline, len(trampoline))
                old = wintypes.DWORD()
                if not kernel32.VirtualProtect(native, 0x1000, 0x20, ctypes.byref(old)):
                    raise ctypes.WinError(ctypes.get_last_error())
                if not kernel32.FlushInstructionCache(kernel32.GetCurrentProcess(), native, len(trampoline)):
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
                if paired:
                    self.assertEqual(pair_completed, [True])
                if avx:
                    self.assertEqual(avx_result.raw, avx_source.raw)
            finally:
                kernel32.CloseHandle(thread)
                if native:
                    kernel32.VirtualFree(native, 0, 0x8000)


if __name__ == "__main__":
    unittest.main()
