"""RUN returns the actual target state for emulated and native calls."""

import ctypes
import struct
import unittest
from contextlib import closing

from unicorn import UC_ARCH_X86, UC_HOOK_CODE, UC_MODE_32, UC_MODE_64, Uc
from unicorn import x86_const as x86


MODE = UC_MODE_64 if struct.calcsize("P") == 8 else UC_MODE_32
PC = x86.UC_X86_REG_RIP if MODE == UC_MODE_64 else x86.UC_X86_REG_EIP
CODE = 0x25000000
INITIAL = 0x11223344


class TestRunReturn(unittest.TestCase):
    def test_emulated_target_returns_registers_and_flags(self):
        with closing(Uc(UC_ARCH_X86, MODE)) as uc:
            uc.mem_map(CODE, 0x1000)
            # Set integer return registers, XMM0 and carry just before returning.
            uc.mem_write(CODE, bytes.fromhex("b8 78 56 34 12 ba 21 43 65 87 66 0f 76 c0 f9 c3"))
            self.assertTrue(uc.run(entry=CODE, init=False))
            self.assertEqual(uc.reg_read(x86.UC_X86_REG_EAX), 0x12345678)
            self.assertEqual(uc.reg_read(x86.UC_X86_REG_EDX), 0x87654321)
            self.assertEqual(uc.reg_read(x86.UC_X86_REG_XMM0), (1 << 128) - 1)
            self.assertEqual(uc.reg_read(x86.UC_X86_REG_EFLAGS) & 1, 1)

    def test_native_target_returns_to_loader(self):
        get_pid = ctypes.windll.kernel32.GetCurrentProcessId
        target = ctypes.cast(get_pid, ctypes.c_void_p).value
        with closing(Uc(UC_ARCH_X86, MODE)) as uc:
            uc.reg_write(x86.UC_X86_REG_EAX, INITIAL)
            self.assertTrue(uc.run(entry=target, init=False))
            self.assertEqual(uc.reg_read(x86.UC_X86_REG_EAX), get_pid())

    def test_tail_jump_to_native_target_returns_to_loader(self):
        get_pid = ctypes.windll.kernel32.GetCurrentProcessId
        target = ctypes.cast(get_pid, ctypes.c_void_p).value
        if MODE == UC_MODE_64:
            jump = b"\x49\xbb" + struct.pack("<Q", target) + b"\x41\xff\xe3"
        else:
            jump = b"\xb9" + struct.pack("<I", target) + b"\xff\xe1"
        with closing(Uc(UC_ARCH_X86, MODE)) as uc:
            uc.mem_map(CODE, 0x1000)
            uc.mem_write(CODE, b"\xb8" + struct.pack("<I", INITIAL) + jump)
            self.assertTrue(uc.run(entry=CODE, init=False))
            self.assertEqual(uc.reg_read(x86.UC_X86_REG_EAX), get_pid())

    def test_stopped_run_can_deliver_its_return_when_resumed(self):
        def stop(uc, address, size, data):
            uc.emu_stop()

        with closing(Uc(UC_ARCH_X86, MODE)) as uc:
            uc.mem_map(CODE, 0x1000)
            uc.mem_write(CODE, bytes.fromhex("b8 78 56 34 12 ba 21 43 65 87 c3"))
            hook = uc.hook_add(UC_HOOK_CODE, stop)
            self.assertFalse(uc.run(entry=CODE, init=False))
            self.assertEqual(uc.reg_read(PC), CODE)
            uc.hook_del(hook)
            uc.emu_start(uc.reg_read(PC), 0)
            self.assertEqual(uc.reg_read_batch((x86.UC_X86_REG_EAX, x86.UC_X86_REG_EDX)),
                             (0x12345678, 0x87654321))


if __name__ == "__main__":
    unittest.main()
