"""Windows/Wine 指令的访存、hook 与浮点异常提交边界。"""

import ctypes
import struct
import unittest
from contextlib import closing

from unicorn import (Uc, UC_ARCH_X86, UC_HOOK_INTR, UC_HOOK_MEM_READ,
                     UC_HOOK_MEM_READ_AFTER, UC_HOOK_MEM_WRITE,
                     UC_HOOK_MEM_WRITE_PROT, UC_HOOK_MEM_WRITE_UNMAPPED,
                     UC_MODE_32, UC_MODE_64, UC_PROT_READ, UC_PROT_WRITE)
from unicorn import x86_const as x86
from unicorn.unicorn_py3.unicorn import HOOK_MEM_ACCESS_CFUNC

MODE = UC_MODE_64 if ctypes.sizeof(ctypes.c_void_p) == 8 else UC_MODE_32
PC = x86.UC_X86_REG_RIP if MODE == UC_MODE_64 else x86.UC_X86_REG_EIP
DX = x86.UC_X86_REG_RDX if MODE == UC_MODE_64 else x86.UC_X86_REG_EDX
SP = x86.UC_X86_REG_RSP if MODE == UC_MODE_64 else x86.UC_X86_REG_ESP
BASE, DATA, PAGE = 0x25000000, 0x25002000, 0x1000
ONE = (0x3fff << 64) | (1 << 63)
THIRD = (0x3ffd << 64) | 0xaaaaaaaaaaaaa800


def install(uc, code):
    uc.mem_map(BASE, PAGE)
    uc.mem_write(BASE, code)
    uc.mem_map(DATA, PAGE, UC_PROT_READ | UC_PROT_WRITE)
    uc.reg_write(DX, DATA)


def read_after(uc, callback):
    # Python 3 未开放此类型；经现有 C 注册入口使用同一访存回调 ABI。
    native = HOOK_MEM_ACCESS_CFUNC(lambda *args: callback(uc, *args[1:]))
    uc._Uc__do_hook_add(UC_HOOK_MEM_READ_AFTER, native, 1, 0)
    return native  # 调用方持有至执行结束。


class TestInstructionCommit(unittest.TestCase):
    def test_cross_page_store_stops_before_first_byte(self):
        for protected in (False, True):
            with self.subTest(protected=protected), closing(Uc(UC_ARCH_X86, MODE)) as uc:
                install(uc, bytes.fromhex('8902'))
                if protected:
                    uc.mem_map(DATA + PAGE, PAGE, UC_PROT_READ)
                uc.mem_write(DATA + PAGE - 1, b'\x11')
                uc.reg_write(DX, DATA + PAGE - 1)
                uc.reg_write(x86.UC_X86_REG_EAX, 0x443322aa)
                events = []

                def fault(u, event, address, size, value, unused):
                    events.append((address, size, value, u.mem_read(DATA + PAGE - 1, 1)))
                    u.emu_stop()
                    return True

                uc.hook_add(UC_HOOK_MEM_WRITE_PROT if protected else UC_HOOK_MEM_WRITE_UNMAPPED, fault)
                uc.emu_start(BASE, BASE + 2)
                self.assertEqual(events, [(DATA + PAGE - 1, 4, 0x443322aa, b'\x11')])
                self.assertEqual(uc.mem_read(DATA + PAGE - 1, 1), b'\x11')
                self.assertEqual(uc.reg_read(PC), BASE)

    def test_cross_page_store_retries_whole_operand(self):
        with closing(Uc(UC_ARCH_X86, MODE)) as uc:
            install(uc, bytes.fromhex('8902'))
            uc.mem_write(DATA + PAGE - 1, b'\x11')
            uc.reg_write(DX, DATA + PAGE - 1)
            uc.reg_write(x86.UC_X86_REG_EAX, 0x443322aa)
            before = []

            def repair(u, *unused):
                before.append(u.mem_read(DATA + PAGE - 1, 1))
                u.mem_map(DATA + PAGE, PAGE, UC_PROT_READ | UC_PROT_WRITE)
                return True

            uc.hook_add(UC_HOOK_MEM_WRITE_UNMAPPED, repair)
            uc.emu_start(BASE, BASE + 2)
            self.assertEqual(before, [b'\x11'])
            self.assertEqual(uc.mem_read(DATA + PAGE - 1, 4), bytes.fromhex('aa223344'))

    def test_invalid_hook_rewrite_cancels_remaining_events(self):
        with closing(Uc(UC_ARCH_X86, MODE)) as uc:
            install(uc, bytes.fromhex('8902'))
            uc.reg_write(DX, DATA + PAGE - 1)
            uc.mem_write(DATA + PAGE - 1, b'\x11')
            later = []

            def replace(u, *unused):
                u.mem_write(BASE, b'\x90\x90')
                return False

            uc.hook_add(UC_HOOK_MEM_WRITE_UNMAPPED, replace)
            uc.hook_add(UC_HOOK_MEM_WRITE_UNMAPPED, lambda *unused: later.append(True))
            uc.emu_start(BASE, BASE + 2, count=2)
            self.assertEqual(later, [])
            self.assertEqual(uc.mem_read(DATA + PAGE - 1, 1), b'\x11')

    def test_read_before_rewrite_cancels_remaining_events(self):
        with closing(Uc(UC_ARCH_X86, MODE)) as uc:
            install(uc, bytes.fromhex('8b029090'))
            later = []
            uc.hook_add(UC_HOOK_MEM_READ, lambda u, *unused: u.mem_write(BASE, b'\x90\x90'))
            uc.hook_add(UC_HOOK_MEM_READ, lambda *unused: later.append(True))
            uc.emu_start(BASE, BASE + 4, count=4)
            self.assertEqual(later, [])
            self.assertEqual(uc.reg_read(PC), BASE + 4)

    def test_read_after_rewrite_commits_once(self):
        for flush in (False, True):
            with self.subTest(flush=flush), closing(Uc(UC_ARCH_X86, MODE)) as uc:
                install(uc, bytes.fromhex('8b02bb0100000090'))
                uc.mem_write(DATA, struct.pack('<I', 42))
                observed = []

                def after(u, event, address, size, value, unused):
                    observed.append(value)
                    u.mem_write(BASE + 2, bytes.fromhex('bb02000000'))
                    u.mem_write(DATA, struct.pack('<I', 99))
                    if flush:
                        u.ctl_flush_tb()

                callback = read_after(uc, after)
                uc.emu_start(BASE, BASE + 8, count=2)
                self.assertEqual(observed, [42])
                self.assertEqual(uc.reg_read(x86.UC_X86_REG_EAX), 42)
                self.assertEqual(uc.reg_read(x86.UC_X86_REG_EBX), 2)
                self.assertEqual(uc.reg_read(PC), BASE + 7)

    def test_read_after_stop_commits_result(self):
        with closing(Uc(UC_ARCH_X86, MODE)) as uc:
            install(uc, bytes.fromhex('8b02bb01000000'))
            uc.mem_write(DATA, struct.pack('<I', 42))
            callback = read_after(uc, lambda u, *unused: u.emu_stop())
            uc.emu_start(BASE, BASE + 7)
            self.assertEqual(uc.reg_read(x86.UC_X86_REG_EAX), 42)
            self.assertEqual(uc.reg_read(PC), BASE + 2)

    def test_read_after_stop_finishes_read_modify_write(self):
        with closing(Uc(UC_ARCH_X86, MODE)) as uc:
            install(uc, bytes.fromhex('0102bb01000000'))  # add [dx],eax; mov ebx,1
            uc.mem_write(DATA, struct.pack('<I', 41))
            uc.reg_write(x86.UC_X86_REG_EAX, 1)
            callback = read_after(uc, lambda u, *unused: u.emu_stop())
            uc.emu_start(BASE, BASE + 7)
            self.assertEqual(uc.mem_read(DATA, 4), struct.pack('<I', 42))
            self.assertEqual(uc.reg_read(PC), BASE + 2)

    def test_read_after_explicit_pc_survives_completion(self):
        for code in (bytes.fromhex('8b02'), bytes.fromhex('ff22')):
            with self.subTest(code=code.hex()), closing(Uc(UC_ARCH_X86, MODE)) as uc:
                install(uc, code)
                width = 8 if MODE == UC_MODE_64 else 4
                uc.mem_write(DATA, (BASE + 0x20).to_bytes(width, 'little'))
                uc.mem_write(BASE + 0x40, bytes.fromhex('bb02000000'))
                callback = read_after(uc, lambda u, *unused: u.reg_write(PC, BASE + 0x40))
                uc.emu_start(BASE, BASE + 0x45)
                self.assertEqual(uc.reg_read(x86.UC_X86_REG_EBX), 2)

    def test_read_after_indirect_jump_and_return(self):
        for code in (bytes.fromhex('ff22'), b'\xc3'):
            with self.subTest(code=code.hex()), closing(Uc(UC_ARCH_X86, MODE)) as uc:
                install(uc, code)
                width = 8 if MODE == UC_MODE_64 else 4
                uc.mem_write(DATA, (BASE + 0x20).to_bytes(width, 'little'))
                uc.reg_write(SP, DATA)
                uc.mem_write(BASE + 0x20, bytes.fromhex('bb01000000'))
                seen = []

                def after(u, *unused):
                    seen.append(True)
                    u.mem_write(BASE + 0x20, bytes.fromhex('bb02000000'))

                callback = read_after(uc, after)
                uc.emu_start(BASE, BASE + 0x25)
                self.assertEqual(seen, [True])
                self.assertEqual(uc.reg_read(x86.UC_X86_REG_EBX), 2)
                if code == b'\xc3':
                    self.assertEqual(uc.reg_read(SP), DATA + width)

    def test_simd_comparison_denormal(self):
        for opcode in ('0f2fc1', '0f2ec1', '660f2fc1', '660f2ec1'):
            for mxcsr in (0x1f80, 0x1e80, 0x1fc0):
                with self.subTest(opcode=opcode, mxcsr=hex(mxcsr)), closing(Uc(UC_ARCH_X86, MODE)) as uc:
                    code = bytes.fromhex(opcode)
                    install(uc, code)
                    uc.reg_write(x86.UC_X86_REG_XMM0, 1)
                    uc.reg_write(x86.UC_X86_REG_XMM1, 0)
                    uc.reg_write(x86.UC_X86_REG_MXCSR, mxcsr)
                    uc.reg_write(x86.UC_X86_REG_EFLAGS, 0x247)
                    seen = []

                    def intr(u, vector, unused):
                        seen.append(vector)
                        u.emu_stop()

                    uc.hook_add(UC_HOOK_INTR, intr)
                    uc.emu_start(BASE, BASE + len(code))
                    self.assertEqual(uc.reg_read(x86.UC_X86_REG_MXCSR), mxcsr | (0 if mxcsr & 0x40 else 2))
                    self.assertEqual(seen, [19] if mxcsr == 0x1e80 else [])
                    if seen:
                        self.assertEqual(uc.reg_read(x86.UC_X86_REG_EFLAGS) & 0x8d5, 0x247 & 0x8d5)

    def test_x87_precision_commits_result_and_waits(self):
        with closing(Uc(UC_ARCH_X86, MODE)) as uc:
            install(uc, bytes.fromhex('d9e8dc329b'))  # fld1; fdiv [dx]; fwait
            uc.mem_write(DATA, struct.pack('<d', 3.0))
            uc.reg_write(x86.UC_X86_REG_FPCW, 0x025f)
            uc.emu_start(BASE, BASE + 4)
            self.assertEqual(uc.reg_read(x86.UC_X86_REG_ST0), THIRD)
            self.assertEqual(uc.reg_read(x86.UC_X86_REG_FPSW), 0xb8a0)
            seen = []
            uc.hook_add(UC_HOOK_INTR, lambda u, vector, unused: (seen.append(vector), u.emu_stop()))
            uc.emu_start(BASE + 4, BASE + 5)
            self.assertEqual(seen, [16])

    def test_x87_divide_pop_by_exception_class(self):
        for value, control, pop in ((3.0, 0x025f, True), (0.0, 0x027b, False)):
            with self.subTest(value=value), closing(Uc(UC_ARCH_X86, MODE)) as uc:
                install(uc, bytes.fromhex('d9e8dd02def9'))  # fld1; fld [dx]; fdivp st1,st0
                uc.mem_write(DATA, struct.pack('<d', value))
                uc.reg_write(x86.UC_X86_REG_FPCW, control)
                uc.emu_start(BASE, BASE + 6)
                self.assertEqual((uc.reg_read(x86.UC_X86_REG_FPSW) >> 11) & 7, 7 if pop else 6)
                self.assertEqual(uc.reg_read(x86.UC_X86_REG_ST0 if pop else x86.UC_X86_REG_ST1), THIRD if pop else ONE)

    def test_x87_store_pop_by_exception_class(self):
        for value, control, pop in ((1.5, 0x025f, True), (float('nan'), 0x027e, False)):
            with self.subTest(value=value), closing(Uc(UC_ARCH_X86, MODE)) as uc:
                install(uc, bytes.fromhex('dd02db5a10'))  # fld [dx]; fistp dword [dx+16]
                uc.mem_write(DATA, struct.pack('<d', value))
                uc.mem_write(DATA + 16, b'\x55' * 4)
                uc.reg_write(x86.UC_X86_REG_FPCW, control)
                uc.emu_start(BASE, BASE + 5)
                self.assertEqual(uc.mem_read(DATA + 16, 4), struct.pack('<I', 2) if pop else b'\x55' * 4)
                self.assertEqual((uc.reg_read(x86.UC_X86_REG_FPSW) >> 11) & 7, 0 if pop else 7)
                if pop:
                    self.assertEqual(uc.reg_read(x86.UC_X86_REG_FPSW) & 0x2a0, 0x2a0)

    def test_x87_unmasked_range_wraps_exponent(self):
        for exponent, second, control, expected, cause in (
                (0x7ffe, 0x4000, 0x0277, 0x1fff, 8),
                (1, 0x3ffe, 0x026f, 0x6000, 16)):
            with self.subTest(control=hex(control)), closing(Uc(UC_ARCH_X86, MODE)) as uc:
                install(uc, bytes.fromhex('d8c9'))  # fmul st0,st1
                uc.reg_write(x86.UC_X86_REG_ST0, (exponent << 64) | (1 << 63))
                uc.reg_write(x86.UC_X86_REG_ST1, (second << 64) | (1 << 63))
                uc.reg_write(x86.UC_X86_REG_FPCW, control)
                uc.emu_start(BASE, BASE + 2)
                self.assertEqual(uc.reg_read(x86.UC_X86_REG_ST0), (expected << 64) | (1 << 63))
                self.assertEqual(uc.reg_read(x86.UC_X86_REG_FPSW) & 0x80bf, 0x8080 | cause)

    def test_x87_invalid_compare_preserves_flags_and_top(self):
        with closing(Uc(UC_ARCH_X86, MODE)) as uc:
            code = bytes.fromhex('b8ffffff7f83c001dff1')
            install(uc, code)
            uc.reg_write(x86.UC_X86_REG_ST0, (0x7fff << 64) | 0xc000000000000000)
            uc.reg_write(x86.UC_X86_REG_ST1, ONE)
            uc.reg_write(x86.UC_X86_REG_FPCW, 0x027e)
            uc.emu_start(BASE, BASE + len(code))
            self.assertEqual(uc.reg_read(x86.UC_X86_REG_EFLAGS) & 0x8d5, 0x894)
            self.assertEqual((uc.reg_read(x86.UC_X86_REG_FPSW) >> 11) & 7, 0)


if __name__ == '__main__':
    unittest.main()
