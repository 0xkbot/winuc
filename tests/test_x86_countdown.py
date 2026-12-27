"""Compare x86 countdown execution on the original and optimized WinUc builds."""

import ctypes
import os
import struct
import unittest
from contextlib import closing

from unicorn import (Uc, UC_ARCH_X86, UC_HOOK_BLOCK, UC_HOOK_CODE, UC_HOOK_INTR,
                     UC_MODE_32, UC_MODE_64)
from unicorn import x86_const as x86


MODE = UC_MODE_64 if struct.calcsize("P") == 8 else UC_MODE_32
WIDTHS = (False, True) if MODE == UC_MODE_64 else (False,)
BASE = 0x28000000
TAIL = BASE + 0x1100
CF = 1
TF = 0x100
FLAGS = x86.UC_X86_REG_EFLAGS


class Countdown:
    # 把倒数循环布置到指定 Uc 中，并确定 PC 和累加器读写宽度。
    # uc 为测试实例，wide 选择 64 位操作数，split 决定是否把循环放到两个页。
    def __init__(self, uc, wide, split):
        self.uc = uc
        self.pc = x86.UC_X86_REG_RIP if wide or MODE == UC_MODE_64 else x86.UC_X86_REG_EIP
        self.reg = x86.UC_X86_REG_RAX if wide else x86.UC_X86_REG_EAX
        self.bits = 64 if wide else 32
        rex = b"\x48" if wide else b""
        uc.mem_map(BASE, 0x2000)
        if split:
            self.first = rex + b"\xff\xc8"  # dec (r/e)ax
            jump_end = BASE + len(self.first) + 5
            self.end = TAIL + 6
            uc.mem_write(BASE, self.first + b"\xe9" + struct.pack("<i", TAIL - jump_end))
            uc.mem_write(TAIL, b"\x0f\x85" + struct.pack("<i", BASE - self.end))
        else:
            self.first = rex + b"\x8d\x40\xff"  # lea (r/e)ax, [(r/e)ax - 1]
            body = self.first + rex + b"\x85\xc0"
            self.end = BASE + len(body) + 2
            uc.mem_write(BASE, body + b"\x75" + struct.pack("<b", BASE - self.end))
        self.next = BASE + len(self.first)

    # 从给定状态运行循环，返回停止时的 PC、累加器和标志。
    # initial 为初始计数，flags 为额外标志位，until 为可选停止地址，limits 转交 emu_start。
    def run(self, initial, flags=0, until=None, **limits):
        self.uc.reg_write_batch(((self.reg, initial), (FLAGS, 0x202 | flags)))
        self.uc.emu_start(BASE, self.end if until is None else until, **limits)
        return self.uc.reg_read_batch((self.pc, self.reg, FLAGS))


class TestCountdown(unittest.TestCase):
    # 覆盖计数限制、停止地址和循环结束时的标志。
    def test_exit_flags_count_and_until(self):
        for wide in WIDTHS:
            for split in (False, True):
                with self.subTest(wide=wide, split=split), closing(Uc(UC_ARCH_X86, MODE)) as uc:
                    loop = Countdown(uc, wide, split)
                    for carry in (0, CF):
                        for initial in (1, 100):
                            flags = 0x246 | (carry if split else 0)
                            self.assertEqual(loop.run(initial, carry), (loop.end, 0, flags))
                    for stop in ({"count": 1}, {"until": loop.next}):
                        pc, value, flags = loop.run(0, CF, **stop)
                        self.assertEqual((pc, value, flags),
                                         (loop.next, (1 << loop.bits) - 1, 0x297 if split else 0x203))
                        pc, value, _ = loop.run(100, **stop)
                        self.assertEqual((pc, value), (loop.next, 99))
                    uc.ctl_exits_enabled(True)
                    uc.ctl_set_exits([loop.next, loop.end])
                    self.assertEqual(loop.run(100)[:2], (loop.next, 99))

    # 覆盖受限 BLOCK 和 CODE 钩子观察每次循环迭代。
    def test_bounded_hooks_observe_each_iteration(self):
        for hook_type in (UC_HOOK_CODE, UC_HOOK_BLOCK):
            for split in (False, True):
                with self.subTest(hook=hook_type, split=split), closing(Uc(UC_ARCH_X86, MODE)) as uc:
                    loop = Countdown(uc, MODE == UC_MODE_64, split)
                    observed = []
                    address = TAIL if split else (loop.next if hook_type == UC_HOOK_CODE else BASE)

                    # 读取每次命中的计数值，第二次命中时请求停止。
                    # engine 为当前实例，pc、size 和 data 为未使用的地址、字节数和用户数据。
                    def observe(engine, pc, size, data):
                        observed.append(engine.reg_read(loop.reg))
                        if len(observed) == 2:
                            engine.emu_stop()

                    uc.hook_add(hook_type, observe, begin=address, end=address)
                    self.assertEqual(loop.run(100)[:2], (address, 98 if address != BASE else 99))
                    self.assertEqual(observed, [99, 98] if address != BASE else [100, 99])

    # 覆盖陷阱标志在第一条指令后触发单步退出。
    def test_trap_flag_stops_after_first_instruction(self):
        for split in (False, True):
            with self.subTest(split=split), closing(Uc(UC_ARCH_X86, MODE)) as uc:
                loop = Countdown(uc, MODE == UC_MODE_64, split)
                self.assertEqual(loop.run(100)[:2], (loop.end, 0))
                vectors = []

                # 记录中断向量并在当前续行位置请求停止。
                # engine 为当前实例，vector 为中断向量，data 为未使用的用户数据。
                def trap(engine, vector, data):
                    vectors.append(vector)
                    engine.emu_stop()

                uc.hook_add(UC_HOOK_INTR, trap)
                self.assertEqual(loop.run(100, TF)[:2], (loop.next, 99))
                self.assertEqual(vectors, [1])

    # 覆盖修改任一参与循环的页面后已缓存循环重新译码。
    def test_each_page_can_change_a_warm_loop(self):
        for wide in WIDTHS:
            for rewrite_head in (False, True):
                with self.subTest(wide=wide, head=rewrite_head), closing(Uc(UC_ARCH_X86, MODE)) as uc:
                    loop = Countdown(uc, wide, True)
                    self.assertEqual(loop.run(100, CF), (loop.end, 0, 0x247))
                    if rewrite_head:
                        uc.mem_write(loop.next - 1, b"\xc0")  # DEC becomes INC
                        self.assertEqual(loop.run((1 << loop.bits) - 1, CF, timeout=1_000_000),
                                         (loop.end, 0, 0x257))
                    else:
                        uc.mem_write(TAIL + 1, b"\x84")  # JNZ becomes JZ
                        self.assertEqual(loop.run(3, CF, timeout=1_000_000),
                                         (loop.end, 2, 0x203))

    # 覆盖倒数循环结束后原生 API 真实返回。
    def test_native_api_returns_after_countdown(self):
        alloc = ctypes.cast(ctypes.windll.kernel32.VirtualAlloc, ctypes.c_void_p).value
        with closing(Uc(UC_ARCH_X86, MODE)) as uc:
            loop = Countdown(uc, False, False)
            entry = BASE + 0x100
            uc.mem_write(entry, b"\xb8\x64\x00\x00\x00\xe9" + struct.pack("<i", BASE - entry - 10))
            if MODE == UC_MODE_64:
                caller = (bytes.fromhex("48 83 ec 28 31 c9 ba 00 10 00 00"
                                        "41 b8 00 30 00 00 41 b9 04 00 00 00 48 b8")
                          + struct.pack("<Q", alloc) + bytes.fromhex("ff d0 48 83 c4 28 c3"))
                result = x86.UC_X86_REG_RAX
            else:
                caller = (bytes.fromhex("6a 04 68 00 30 00 00 68 00 10 00 00 6a 00 b8")
                          + struct.pack("<I", alloc) + bytes.fromhex("ff d0 c3"))
                result = x86.UC_X86_REG_EAX
            uc.mem_write(loop.end, caller)
            self.assertTrue(uc.run(entry=entry, init=False))
            address = uc.reg_read(result)
            self.assertNotEqual(address, 0)
            self.assertEqual(uc.mem_read(address, 16), bytes(16))

    # 覆盖在同一地址以 x86 与 AMD64 模式运行循环。
    @unittest.skipUnless(MODE == UC_MODE_32, "同一 PE32 Uc 的代码段切换")
    def test_modes_at_the_same_address(self):
        with closing(Uc(UC_ARCH_X86, MODE)) as uc:
            loop = Countdown(uc, False, False)
            table = struct.pack("<3Q", 0, 0x00CFFB000000FFFF, 0x00AFFB000000FFFF)
            uc.mem_write(TAIL, table)
            uc.reg_write(x86.UC_X86_REG_GDTR, (0, TAIL, len(table) - 1, 0))
            for cs in (0x0B, 0x13, 0x0B):
                uc.reg_write(x86.UC_X86_REG_CS, cs)
                self.assertEqual(loop.run(100), (loop.end, 0, 0x246))
                if cs == 0x13:
                    uc.reg_write(x86.UC_X86_REG_RAX, 0x1122334400000064)
                    uc.emu_start(BASE, loop.end)
                    self.assertEqual(uc.reg_read(x86.UC_X86_REG_RAX), 0)
            uc.reg_write(x86.UC_X86_REG_CS, 0x13)
            uc.mem_write(BASE, bytes.fromhex("48 8d 40 ff 48 85 c0 75 f7"))
            initial = (1 << 40) if os.environ.get("WINUC_EXPECT_COUNTDOWN") else 100
            uc.reg_write(x86.UC_X86_REG_RAX, initial)
            uc.emu_start(BASE, BASE + 9, timeout=2_000_000)
            self.assertEqual(uc.reg_read_batch((x86.UC_X86_REG_RIP, x86.UC_X86_REG_RAX)),
                             (BASE + 9, 0))

    # 覆盖大计数循环在真实超时预算内完成。
    @unittest.skipUnless(os.environ.get("WINUC_EXPECT_COUNTDOWN"), "需要启用倒数合并的构建")
    def test_large_count_finishes_with_real_timeout(self):
        for wide in WIDTHS:
            for split in (False, True):
                with self.subTest(wide=wide, split=split), closing(Uc(UC_ARCH_X86, MODE)) as uc:
                    loop = Countdown(uc, wide, split)
                    for initial in (1 << (loop.bits - 1), 0):
                        self.assertEqual(loop.run(initial, CF, timeout=2_000_000),
                                         (loop.end, 0, 0x247 if split else 0x246))


if __name__ == "__main__":
    unittest.main()
