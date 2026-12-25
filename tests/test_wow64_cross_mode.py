"""Paired WoW64 GUEST returns through real NX from both CPU modes."""

import ctypes
import struct
import unittest
from contextlib import closing

from unicorn import Uc, UC_ARCH_X86, UC_HOOK_CODE, UC_MODE_32, x86_const as x86


@unittest.skipUnless(struct.calcsize("P") == 4, "requires the PE32 WoW64 backend")
class TestWow64CrossMode(unittest.TestCase):
    def test_real_compat_and_amd64_nx_share_the_original_uc(self):
        kernel32 = ctypes.windll.kernel32
        kernel32.VirtualAlloc.restype = ctypes.c_void_p
        kernel32.VirtualAlloc.argtypes = (ctypes.c_void_p, ctypes.c_size_t, ctypes.c_ulong, ctypes.c_ulong)
        kernel32.VirtualProtect.argtypes = (
            ctypes.c_void_p, ctypes.c_size_t, ctypes.c_ulong, ctypes.POINTER(ctypes.c_ulong))
        kernel32.VirtualFree.argtypes = (ctypes.c_void_p, ctypes.c_size_t, ctypes.c_ulong)
        kernel32.GetCurrentProcess.restype = ctypes.c_void_p
        kernel32.FlushInstructionCache.argtypes = (ctypes.c_void_p, ctypes.c_void_p, ctypes.c_size_t)
        query_counter = ctypes.windll.ntdll.NtQueryPerformanceCounter
        query_counter.argtypes = (ctypes.POINTER(ctypes.c_int64), ctypes.POINTER(ctypes.c_int64))
        query_counter.restype = ctypes.c_long

        page, low, high = 0x1000, 0x30000000, 0x241000000
        compat, amd64 = 0x23, 0x33
        landing32, gdt = low + 0x40, low + 0x200
        native = kernel32.VirtualAlloc(None, page, 0x3000, 0x04)
        self.assertTrue(native)
        try:
            native64, native_return64, native_return32 = native + 0x20, native + 0x60, native + 0x90
            wide_result, low_result, r9 = 0x1234567801020304, 0xabcdefff, 0x1020304050607080

            # The AMD64 GUEST hits NX while R14 holds a GUEST value.
            ctypes.memmove(native, b"\xea" + struct.pack("<IH", native64, amd64), 7)
            code = (bytes.fromhex("4d 89 f2 4d 31 f6")  # mov r10, r14; xor r14, r14
                    + b"\x48\xb8" + struct.pack("<Q", wide_result) + b"\x49\xb9" + struct.pack("<Q", r9)
                    + b"\x49\xbb" + struct.pack("<Q", high) + b"\x41\xff\xe3")
            ctypes.memmove(native64, code, len(code))

            # The next native target returns to compatibility mode on the same GUEST stack.
            code = (b"\x6a" + bytes([compat]) + b"\x41\xbb" + struct.pack("<I", native_return32)
                    + b"\x41\x53\x48\xcb")
            ctypes.memmove(native_return64, code, len(code))
            code = b"\xb8" + struct.pack("<I", low_result) + b"\xba" + struct.pack("<I", landing32) + b"\xff\xe2"
            ctypes.memmove(native_return32, code, len(code))

            protection = ctypes.c_ulong()
            self.assertTrue(kernel32.VirtualProtect(native, page, 0x20, ctypes.byref(protection)))
            self.assertTrue(kernel32.FlushInstructionCache(kernel32.GetCurrentProcess(), native, page))
            with closing(Uc(UC_ARCH_X86, UC_MODE_32)) as uc:
                uc.mem_map(low, page)
                uc.mem_map(high, page)
                descriptors = bytearray(7 * 8)
                struct.pack_into("<Q", descriptors, compat & ~7, 0x00CFFB000000FFFF)
                struct.pack_into("<Q", descriptors, amd64 & ~7, 0x00AFFB000000FFFF)
                uc.mem_write(gdt, bytes(descriptors))
                uc.reg_write(x86.UC_X86_REG_GDTR, (0, gdt, len(descriptors) - 1, 0))
                uc.reg_write(x86.UC_X86_REG_CS, compat)
                uc.mem_write(low, b"\xb8" + struct.pack("<I", native) + b"\xff\xe0")
                uc.mem_write(high, b"\x4d\x89\xd6"  # mov r14, r10
                             + b"\x49\xbb" + struct.pack("<Q", native_return64) + b"\x41\xff\xe3")
                uc.mem_write(landing32, b"\x90\x90")

                registers = (x86.UC_X86_REG_CS, x86.UC_X86_REG_RSP, x86.UC_X86_REG_RAX, x86.UC_X86_REG_R9)
                initial_sp = uc.reg_read(x86.UC_X86_REG_RSP)
                observed = []

                def observe(engine, address, _size, _data):
                    if address == high:
                        # The x86 HOST must enter WoW64 using its original work stack.
                        self.assertEqual(query_counter(ctypes.byref(ctypes.c_int64()), None), 0)
                    if address in (high, landing32):
                        self.assertIs(engine, uc)
                        observed.append((address, engine.reg_read_batch(registers)))

                uc.hook_add(UC_HOOK_CODE, observe)
                uc.emu_start(low, landing32 + 1)
                self.assertEqual(observed, [
                    (high, (amd64, initial_sp, wide_result, r9)),
                    (landing32, (compat, initial_sp, (wide_result & ~0xffffffff) | low_result, r9)),
                ])
        finally:
            kernel32.VirtualFree(native, 0, 0x8000)


if __name__ == "__main__":
    unittest.main()
