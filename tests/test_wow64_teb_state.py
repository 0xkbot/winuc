"""AMD64 GUEST TEB fields survive native round trips independently of HOST."""

import ctypes
import struct
import unittest
from contextlib import closing

from unicorn import Uc, UC_ARCH_X86, UC_HOOK_CODE, UC_MODE_32
from unicorn import x86_const as x86


@unittest.skipUnless(struct.calcsize("P") == 4, "requires the PE32 WoW64 backend")
class TestWow64TebState(unittest.TestCase):
    # 覆盖 AMD64 原生往返时 GUEST 与 HOST 各自的 TEB 字段。
    def test_guest_fields_follow_native_round_trip(self):
        page = 0x1000
        kernel32 = ctypes.windll.kernel32
        kernel32.VirtualAlloc.restype = ctypes.c_void_p
        kernel32.VirtualProtect.argtypes = (ctypes.c_void_p, ctypes.c_size_t, ctypes.c_ulong, ctypes.c_void_p)
        kernel32.VirtualFree.argtypes = (ctypes.c_void_p, ctypes.c_size_t, ctypes.c_ulong)
        kernel32.FlushInstructionCache.argtypes = (ctypes.c_void_p, ctypes.c_void_p, ctypes.c_size_t)

        guest_error, native_error, native_status, host_error = 0x13572468, 0x24681357, 0x3456789A, 0xAABB55CC
        # Record real RSP, LastErrorValue and StackBase, then update the GUEST error fields.
        routine = (
            bytes.fromhex("49 89 e1 65 8b 04 25 68 00 00 00 65 4c 8b 1c 25 08 00 00 00")
            + bytes.fromhex("65 c7 04 25 68 00 00 00") + struct.pack("<I", native_error)
            + bytes.fromhex("65 c7 04 25 50 12 00 00") + struct.pack("<I", native_status) + b"\xc3"
        )
        native = kernel32.VirtualAlloc(None, page, 0x3000, 0x04)
        self.assertTrue(native)
        try:
            ctypes.memmove(native, routine, len(routine))
            old = ctypes.c_ulong()
            self.assertTrue(kernel32.VirtualProtect(native, page, 0x20, ctypes.byref(old)))
            self.assertTrue(kernel32.FlushInstructionCache(ctypes.c_void_p(-1), native, len(routine)))

            with closing(Uc(UC_ARCH_X86, UC_MODE_32)) as uc:
                base, compat, amd64 = 0x30000000, 0x23, 0x33
                entry, gdt = base + 0x20, base + 0x200
                uc.mem_map(base, page)
                descriptors = bytearray(7 * 8)
                struct.pack_into("<Q", descriptors, compat & ~7, 0x00CFFB000000FFFF)
                struct.pack_into("<Q", descriptors, amd64 & ~7, 0x00AFFB000000FFFF)
                uc.mem_write(gdt, bytes(descriptors))
                uc.reg_write(x86.UC_X86_REG_GDTR, (0, gdt, len(descriptors) - 1, 0))
                uc.reg_write(x86.UC_X86_REG_CS, compat)
                teb32 = uc.reg_read(x86.UC_X86_REG_FS_BASE)
                teb64 = uc.reg_read(x86.UC_X86_REG_GS_BASE)
                self.assertEqual(uc.mem_read(teb64 + 0x30, 8), struct.pack("<Q", teb64))
                host_stack = int.from_bytes(uc.mem_read(teb64 + 8, 8), "little")
                guest_rsp = uc.reg_read(x86.UC_X86_REG_RSP)
                edited_stack = host_stack + page
                # Read TEB32.StackBase through FS before entering AMD64 mode.
                uc.mem_write(base, bytes.fromhex("64 8b 1d 04 00 00 00 ea") + struct.pack("<IH", entry, amd64))

                # Temporarily update only the GUEST TEB64 StackBase, and read it in R15.
                edit_stack = (
                    bytes.fromhex("65 4c 8b 2c 25 08 00 00 00 49 be") + struct.pack("<Q", edited_stack)
                    + bytes.fromhex("65 4c 89 34 25 08 00 00 00")
                    + bytes.fromhex("65 4c 8b 3c 25 08 00 00 00")
                )
                restore = entry + len(edit_stack)
                real_during_edit = []

                # 在指定指令地址读取真实 HOST TEB64 的 StackBase。
                # engine 用于读内存，address 用于识别观察点，_size 和 _data 为未使用的指令字节数及用户数据。
                def observe_host_stack(engine, address, _size, _data):
                    if address == restore:
                        real_during_edit.append(int.from_bytes(engine.mem_read(teb64 + 8, 8), "little"))

                uc.hook_add(UC_HOOK_CODE, observe_host_stack)
                code = edit_stack + (
                    bytes.fromhex("65 4c 89 2c 25 08 00 00 00")  # Restore the GUEST TEB64 stack bound.
                    # Store GUEST LastErrorValue before the first native switch.
                    + bytes.fromhex("65 c7 04 25 68 00 00 00") + struct.pack("<I", guest_error)
                    + bytes.fromhex("48 83 ec 20 49 ba") + struct.pack("<Q", native) + bytes.fromhex("41 ff d2")
                    + bytes.fromhex("65 8b 14 25 68 00 00 00 65 8b 0c 25 50 12 00 00")
                    + bytes.fromhex("65 4c 8b 14 25 08 00 00 00 48 83 c4 20")
                )
                uc.mem_write(entry, code)

                # WoW64 can copy the HOST TEB32 error to TEB64 on a HOST syscall.
                host_error32 = ctypes.c_uint32.from_address(teb32 + 0x34)
                host_error64 = ctypes.c_uint32.from_address(teb64 + 0x68)
                host_error32.value = host_error64.value = host_error
                uc.emu_start(base, entry + len(code))
                self.assertEqual((host_error32.value, host_error64.value), (host_error, host_error))
                registers = (x86.UC_X86_REG_RAX, x86.UC_X86_REG_RDX, x86.UC_X86_REG_RCX)
                from_native, after_return, status = uc.reg_read_batch(registers)
                self.assertEqual((from_native, after_return, status), (guest_error, native_error, native_status))
                self.assertEqual(uc.reg_read(x86.UC_X86_REG_R9), guest_rsp - 0x28)
                guest_stack32 = uc.reg_read(x86.UC_X86_REG_EBX)
                self.assertGreater(guest_stack32, guest_rsp)
                self.assertNotEqual(guest_stack32, host_stack)
                stack64_registers = (x86.UC_X86_REG_R13, x86.UC_X86_REG_R11, x86.UC_X86_REG_R10)
                self.assertEqual(uc.reg_read_batch(stack64_registers), (host_stack, host_stack, host_stack))
                self.assertEqual(uc.reg_read(x86.UC_X86_REG_R15), edited_stack)
                self.assertEqual(real_during_edit, [host_stack])
                self.assertEqual(uc.mem_read(teb64 + 8, 8), struct.pack("<Q", host_stack))
        finally:
            kernel32.VirtualFree(native, 0, 0x8000)


if __name__ == "__main__":
    unittest.main()
