"""Exercise AMD64 NT thread control for a PE32 worker running in Unicorn."""

import ctypes
import runpy
import struct
import subprocess
import sys
import time
import unittest
from contextlib import closing
from ctypes import wintypes
from pathlib import Path

from unicorn import Uc, UC_ARCH_X86, UC_MODE_32


def movabs(opcode, value):
    return bytes.fromhex(opcode) + struct.pack("<Q", value)


def enter_amd64(address):
    return b"\xea" + struct.pack("<IH", address, 0x33)


def return_to_x86(address):
    return bytes.fromhex("48 ff 2d 00 00 00 00") + struct.pack("<QH", address, 0x23)


@unittest.skipUnless(struct.calcsize("P") == 4, "requires Windows PE32 on AMD64")
class TestWow64ThreadControl(unittest.TestCase):
    def test_ordinary_nt_thread_control(self):
        self.run_thread_control(direct=False)

    def test_instruction_nt_thread_control(self):
        self.run_thread_control(direct=True)

    def run_thread_control(self, direct):
        probe = ("import runpy, sys\n"
                 f"sys.path[:] = {sys.path!r}\n"
                 f"runpy.run_path({__file__!r})['TestWow64ThreadControl']()"
                 f".exercise_thread_control({direct!r})\n")
        result = subprocess.run([sys.executable, "-B", "-c", probe],
                                capture_output=True, timeout=20)
        self.assertEqual(result.returncode, 0, result.stderr.decode(errors="replace"))

    def exercise_thread_control(self, direct):
        kernel32 = ctypes.WinDLL("kernel32", use_last_error=True)
        kernel32.CreateThread.argtypes = (
            ctypes.c_void_p, ctypes.c_size_t, ctypes.c_void_p, ctypes.c_void_p,
            wintypes.DWORD, ctypes.POINTER(wintypes.DWORD),
        )
        kernel32.CreateThread.restype = wintypes.HANDLE
        kernel32.WaitForSingleObject.argtypes = (wintypes.HANDLE, wintypes.DWORD)
        kernel32.WaitForSingleObject.restype = wintypes.DWORD
        kernel32.CloseHandle.argtypes = (wintypes.HANDLE,)

        observation = Path(__file__).with_name("test_wow64_nt_observation.py")
        native_ntdll_address = runpy.run_path(str(observation))["native_ntdll_address"]
        targets = {name: native_ntdll_address(name) for name in (
            "NtSuspendThread", "NtGetContextThread", "NtSetContextThread", "NtResumeThread",
        )}
        base, context = 0x30000000, 0x241000000
        worker64, worker_return = base + 0x20, base + 0x60
        shared, second_shared = base + 0x800, base + 0x840
        saved_errors = shared + 40
        guest_error, guest_status = 0x13572468, 0x24681357
        old_r12, new_r12 = 0x1122334455667788, 0x7766554433221100
        new_dr0 = context + 0x14
        old_mxcsr, new_mxcsr = 0x1f80, 0x3f80

        with closing(Uc(UC_ARCH_X86, UC_MODE_32)) as uc:
            def run_calls(pc, handle, calls):
                entry, finish = pc + 0x20, pc + 0xf0
                uc.mem_write(pc, bytes.fromhex("64 c7 05 34 00 00 00") + struct.pack("<I", guest_error)
                             + bytes.fromhex("64 c7 05 f4 0b 00 00") + struct.pack("<I", guest_status)
                             + enter_amd64(entry))
                code = bytearray(bytes.fromhex("48 83 ec 20"))  # Shadow space.
                for name, output, result in calls:
                    code += movabs("49 ba" if direct else "48 b9", handle)
                    code += movabs("48 ba", output)
                    if direct:
                        stub = uc.mem_read(targets[name], 8)
                        self.assertEqual(stub[:4], bytes.fromhex("4c 8b d1 b8"))
                        code += stub[3:] + b"\x0f\x05"
                    else:
                        code += movabs("48 b8", targets[name]) + b"\xff\xd0"
                    code += movabs("49 bb", result) + bytes.fromhex("41 89 03")
                code += bytes.fromhex("48 83 c4 20") + return_to_x86(finish)
                uc.mem_write(entry, bytes(code))
                # Read the caller's TEB32 after the AMD64 handler returns.
                read_errors = (bytes.fromhex("64 a1 34 00 00 00 a3") + struct.pack("<I", saved_errors)
                               + bytes.fromhex("64 a1 f4 0b 00 00 a3") + struct.pack("<I", saved_errors + 4))
                uc.mem_write(finish, read_errors)
                uc.emu_start(pc, finish + len(read_errors))
                statuses = tuple(struct.unpack("<i", uc.mem_read(result, 4))[0]
                                 for _, _, result in calls)
                self.assertEqual(statuses, (0,) * len(calls))
                return struct.unpack("<II", uc.mem_read(saved_errors, 8))

            def read_word(address):
                return struct.unpack("<Q", uc.mem_read(address, 8))[0]

            def start_worker(address):
                uc.mem_write(address + 36, struct.pack("<I", old_mxcsr))
                worker = kernel32.CreateThread(None, 0, base, address, 0, None)
                if not worker:
                    raise ctypes.WinError(ctypes.get_last_error())
                return worker

            def wait_for_worker(address):
                deadline = time.monotonic() + 5
                while not read_word(address) and time.monotonic() < deadline:
                    time.sleep(0.001)
                self.assertEqual(read_word(address), 1)

            uc.mem_map(base, 0x1000)
            uc.mem_map(context, 0x1000)
            uc.mem_write(base, enter_amd64(worker64))
            uc.mem_write(worker64, movabs("49 bc", old_r12) + bytes.fromhex("8b 5c 24 04")  # Thread parameter.
                         + bytes.fromhex("0f ae 53 24")  # LDMXCSR [RBX + 36].
                         + bytes.fromhex("c7 03 01 00 00 00")  # Announce the worker's logical state.
                         + bytes.fromhex("83 7b 04 00 74 fa")  # Wait for the controller in Unicorn.
                         + bytes.fromhex("4c 89 63 08 31 c0")  # Store R12 after restoration.
                         + bytes.fromhex("0f ae 5b 20")  # STMXCSR [RBX + 32].
                         + return_to_x86(worker_return))
            uc.mem_write(worker_return, bytes.fromhex("c2 04 00"))
            thread = start_worker(shared)
            second = None
            try:
                wait_for_worker(shared)
                # The later registration is compared before the original worker.
                second = start_worker(second_shared)
                wait_for_worker(second_shared)
                # AMD64 CONTEXT_INTEGER | CONTEXT_FLOATING_POINT | CONTEXT_DEBUG_REGISTERS.
                uc.mem_write(context + 0x30, struct.pack("<I", 0x10001a))
                get_errors = run_calls(base + 0x100, thread,
                                       (("NtSuspendThread", shared + 24, shared + 16),
                                        ("NtGetContextThread", context, shared + 20)))
                self.assertEqual(read_word(context + 0xd8), old_r12)
                self.assertEqual(read_word(context + 0x48), 0)
                self.assertEqual(uc.mem_read(context + 0x34, 4), struct.pack("<I", old_mxcsr))
                uc.mem_write(context + 0xd8, struct.pack("<Q", new_r12))
                uc.mem_write(context + 0x48, struct.pack("<Q", new_dr0))
                uc.mem_write(context + 0x34, struct.pack("<I", new_mxcsr))
                uc.mem_write(context + 0x118, struct.pack("<I", new_mxcsr))
                set_errors = run_calls(base + 0x300, thread,
                                       (("NtSetContextThread", context, shared + 16),
                                        ("NtGetContextThread", context, shared + 20),
                                        ("NtResumeThread", shared + 24, shared + 28)))
                self.assertEqual(read_word(context + 0xd8), new_r12)
                self.assertEqual(read_word(context + 0x48), new_dr0)
                self.assertEqual(uc.mem_read(context + 0x34, 4), struct.pack("<I", new_mxcsr))
                self.assertEqual(uc.mem_read(context + 0x118, 4), struct.pack("<I", new_mxcsr))
                uc.mem_write(shared + 4, struct.pack("<I", 1))
                uc.mem_write(second_shared + 4, struct.pack("<I", 1))
                self.assertEqual(kernel32.WaitForSingleObject(thread, 5000), 0)
                self.assertEqual(kernel32.WaitForSingleObject(second, 5000), 0)
                self.assertEqual(read_word(shared + 8), new_r12)
                self.assertEqual(uc.mem_read(shared + 32, 4), struct.pack("<I", new_mxcsr))
                self.assertEqual(get_errors, (guest_error, guest_status))
                self.assertEqual(set_errors, (guest_error, guest_status))
            finally:
                if second:
                    kernel32.CloseHandle(second)
                kernel32.CloseHandle(thread)


if __name__ == "__main__":
    unittest.main()
