"""Windows/Wine 接管实例的内存枚举、寄存器快照与仿真续行。"""

import ctypes
import pickle
import struct
import subprocess
import sys
import tempfile
import unittest
from concurrent.futures import ThreadPoolExecutor
from contextlib import closing
from ctypes import wintypes
from pathlib import Path

from unicorn import (Uc, UcError, UC_ARCH_X86, UC_ERR_EXCEPTION, UC_HOOK_CODE, UC_HOOK_INSN_INVALID,
                     UC_HOOK_MEM_READ, UC_HOOK_MEM_WRITE, UC_MODE_32, UC_MODE_64,
                     UC_PROT_EXEC, UC_PROT_READ, UC_PROT_WRITE, UC_QUERY_MODE)
from unicorn import x86_const as x86


MODE = UC_MODE_64 if struct.calcsize("P") == 8 else UC_MODE_32
PC = x86.UC_X86_REG_RIP if MODE == UC_MODE_64 else x86.UC_X86_REG_EIP
PAGE = 0x1000


# 安装虚拟 x86/AMD64 用户代码段并返回对应选择子。
# uc 为待配置的实例，address 为已映射的 GDT 地址。
def install_code_segments(uc, address):
    # 虚拟表的两个用户代码段分别设置 D 和 L。选择子仅引用这张表。
    table = struct.pack("<3Q", 0, 0x00CFFB000000FFFF, 0x00AFFB000000FFFF)
    uc.mem_write(address, table)
    uc.reg_write(x86.UC_X86_REG_GDTR, (0, address, len(table) - 1, 0))
    return (1 << 3) | 3, (2 << 3) | 3


# 在子进程中触发 AMD64 HOST 高地址复制的硬件访问故障。
def amd64_high_copy_fault():
    from unicorn.unicorn_py3.unicorn import uclib

    # Let the child exit without displaying the system crash dialog.
    ctypes.windll.kernel32.SetErrorMode(0x0002)  # SEM_NOGPFAULTERRORBOX
    address = 0x241000000
    with closing(Uc(UC_ARCH_X86, UC_MODE_32)) as uc:
        uc.mem_map(address, PAGE, UC_PROT_READ)
        # Exercise a hardware fault inside the AMD64 copy with a null output buffer.
        uclib.uc_mem_read(uc._uch, address, None, 8)


class TestUcState(unittest.TestCase):
    # 覆盖跨 region 的指令写入重试及后续访存钩子。
    def test_cross_region_store_retries_with_memory_hooks(self):
        base = 0x25000000
        boundary = base + PAGE
        entry = boundary - 12
        destination = boundary - 1
        writes = []
        reads = []
        with closing(Uc(UC_ARCH_X86, MODE)) as uc:
            uc.mem_map(base, PAGE)
            uc.mem_map(boundary, PAGE, UC_PROT_READ | UC_PROT_WRITE)
            # Write across the boundary, then write and read one byte on the second page.
            uc.mem_write(entry, bytes.fromhex("66 89 02 88 42 08 8a 4a 08 90 90 90"))
            uc.reg_write(x86.UC_X86_REG_EDX if MODE == UC_MODE_32 else x86.UC_X86_REG_RDX,
                         destination)
            uc.reg_write(x86.UC_X86_REG_AX, 0x5A90)
            # 写回调记录地址 address 和字节数 size。实例、access、value、data 按钩子 ABI 传入。
            uc.hook_add(UC_HOOK_MEM_WRITE,
                        lambda _, access, address, size, value, data: writes.append((address, size)))
            # 读回调记录地址 address 和字节数 size。实例、access、value、data 不参与记录。
            uc.hook_add(UC_HOOK_MEM_READ,
                        lambda _, access, address, size, value, data: reads.append((address, size)))
            uc.emu_start(entry, boundary)
            self.assertEqual(writes, [(destination, 2), (destination, 2), (destination + 8, 1)])
            self.assertEqual(reads, [(destination + 8, 1)])
            self.assertEqual(uc.reg_read(x86.UC_X86_REG_CL), 0x90)
            self.assertEqual(uc.mem_read(destination, 2), b"\x90\x5a")

    # 覆盖正常、非法与过长指令的 CODE 钩子长度。
    def test_code_hook_length_on_decode_exits(self):
        base = 0x25000000

        # 保存译码长度并在当前指令前停止。
        # uc 为当前实例，size 为指令字节数，lengths 接收长度；address 为未使用的指令地址。
        def stop_at_code(uc, address, size, lengths):
            lengths.append(size)
            uc.emu_stop()

        with closing(Uc(UC_ARCH_X86, MODE)) as uc:
            uc.mem_map(base, PAGE)
            uc.mem_write(base, b"\xb8\x2a\x00\x00\x00" + b"\x0f\x0b" + b"\x66" * 16)
            lengths = []
            uc.hook_add(UC_HOOK_CODE, stop_at_code, lengths)
            for offset in (0, 5, 7):
                uc.emu_start(base + offset, base + PAGE)
            self.assertEqual(lengths, [5, 2, 0])

    # 覆盖不支持的 VEX 指令交付原非法指令钩子。
    def test_unsupported_vex_uses_invalid_instruction_hook(self):
        base = 0x25000000
        lengths = []
        invalid = []

        # 记下非法指令 PC，停止并报告已消费该事件。
        # uc 为当前实例，data 为未使用的钩子用户数据。
        def stop_at_invalid(uc, data):
            invalid.append(uc.reg_read(PC))
            uc.emu_stop()
            return True

        with closing(Uc(UC_ARCH_X86, MODE)) as uc:
            uc.mem_map(base, PAGE)
            # vaddps xmm0, xmm0, xmm1
            uc.mem_write(base, bytes.fromhex("c5 f8 58 c1"))
            # CODE 回调收集 size 指令字节数，实例、address 和 data 不参与记录。
            uc.hook_add(UC_HOOK_CODE, lambda _, address, size, data: lengths.append(size))
            uc.hook_add(UC_HOOK_INSN_INVALID, stop_at_invalid)
            uc.emu_start(base, base + 4)
            self.assertEqual(invalid, [base])
            self.assertEqual(lengths, [3])

    # 覆盖在非法指令钩子里停止后再次执行原生调用。
    def test_invalid_instruction_stop_does_not_deliver_fault_on_next_native_call(self):
        base = 0x25000000
        resume = base + 0x10
        get_pid = ctypes.windll.kernel32.GetCurrentProcessId
        target = ctypes.cast(get_pid, ctypes.c_void_p).value
        if MODE == UC_MODE_64:
            # Reserve shadow space, call the native function, and restore RSP.
            code = b"\x48\x83\xec\x20\x48\xb8" + struct.pack("<Q", target) + b"\xff\xd0\x48\x83\xc4\x20"
        else:
            code = b"\xb8" + struct.pack("<I", target) + b"\xff\xd0"
        stopped = []

        # 记下非法指令 PC 后请求停止，返回未消费标记。
        # uc 为当前实例，data 为未使用的钩子用户数据。
        def stop_at_invalid(uc, data):
            stopped.append(uc.reg_read(PC))
            uc.emu_stop()
            return False

        with closing(Uc(UC_ARCH_X86, MODE)) as uc:
            uc.mem_map(base, PAGE)
            # The unsupported VEX instruction exits the inner execution loop.
            uc.mem_write(base, bytes.fromhex("c5 f8 58 c1"))
            uc.mem_write(resume, code)
            uc.hook_add(UC_HOOK_INSN_INVALID, stop_at_invalid)
            uc.emu_start(base, base + 4)
            self.assertEqual(stopped, [base])
            uc.reg_write(PC, resume)
            uc.emu_start(uc.reg_read(PC), resume + len(code))
            self.assertEqual(uc.reg_read_batch((PC, x86.UC_X86_REG_EAX)),
                             (resume + len(code), get_pid()))
            self.assertEqual(stopped, [base])

    # 覆盖 AMD64 线程首次进入受管页时保留入口参数。
    @unittest.skipUnless(MODE == UC_MODE_64, "requires the native AMD64 backend")
    def test_first_native_nx_preserves_amd64_entry_arguments(self):
        kernel32 = ctypes.WinDLL("kernel32", use_last_error=True)
        kernel32.CreateThread.argtypes = (
            ctypes.c_void_p, ctypes.c_size_t, ctypes.c_void_p, ctypes.c_void_p,
            wintypes.DWORD, ctypes.POINTER(wintypes.DWORD),
        )
        kernel32.CreateThread.restype = wintypes.HANDLE
        kernel32.WaitForSingleObject.argtypes = (wintypes.HANDLE, wintypes.DWORD)
        kernel32.WaitForSingleObject.restype = wintypes.DWORD
        kernel32.GetExitCodeThread.argtypes = (wintypes.HANDLE, ctypes.POINTER(wintypes.DWORD))
        kernel32.GetExitCodeThread.restype = wintypes.BOOL
        kernel32.CloseHandle.argtypes = (wintypes.HANDLE,)

        entry = 0x241000000
        with closing(Uc(UC_ARCH_X86, UC_MODE_64)) as uc:
            uc.mem_map(entry, PAGE)
            # mov rax, rcx; shr rax, 32; ret
            uc.mem_write(entry, bytes.fromhex("48 89 c8 48 c1 e8 20 c3"))
            thread = kernel32.CreateThread(None, 0, entry, 0x12345678ABCDEF00, 0, None)
            if not thread:
                raise ctypes.WinError(ctypes.get_last_error())
            try:
                self.assertEqual(kernel32.WaitForSingleObject(thread, 0xffffffff), 0)
                exit_code = wintypes.DWORD()
                if not kernel32.GetExitCodeThread(thread, ctypes.byref(exit_code)):
                    raise ctypes.WinError(ctypes.get_last_error())
                self.assertEqual(exit_code.value, 0x12345678)
            finally:
                kernel32.CloseHandle(thread)

    # 覆盖 run 目标经 loader 返回落点正常结束。
    def test_run_completes_through_loader_continuation(self):
        base = 0x30000000
        if MODE == UC_MODE_64:
            code = bytes.fromhex("8d 04 11 c3")  # lea eax, [rcx+rdx]; ret
        else:
            code = bytes.fromhex("8b 44 24 04 03 44 24 08 c3")
        with closing(Uc(UC_ARCH_X86, MODE)) as uc:
            uc.mem_map(base, PAGE)
            uc.mem_write(base, code)
            self.assertTrue(uc.run(entry=base, args=(7, 11), init=False))
            self.assertEqual(uc.reg_read(x86.UC_X86_REG_EAX), 18)

    # 覆盖样本初始浮点控制状态。
    def test_guest_float_state_at_startup(self):
        base = 0x30000000
        mxcsr = x86.UC_X86_REG_MXCSR
        registers = (x86.UC_X86_REG_FPCW, x86.UC_X86_REG_FPSW,
                     x86.UC_X86_REG_FPTAG, mxcsr)
        # Load 1.0f into XMM0, divide by a zero XMM1 and return the bits in EAX.
        code = bytes.fromhex("b8 00 00 80 3f 66 0f 6e c0 66 0f ef c9 f3 0f 5e c1 66 0f 7e c0 c3")
        with closing(Uc(UC_ARCH_X86, MODE)) as uc:
            self.assertEqual(uc.reg_read_batch(registers), (0x027f, 0, 0xffff, 0x1f80))
            uc.mem_map(base, PAGE)
            uc.mem_write(base, code)
            self.assertTrue(uc.run(entry=base, init=False))
            self.assertEqual(uc.reg_read(x86.UC_X86_REG_EAX), 0x7f800000)
            self.assertEqual(uc.reg_read(mxcsr), 0x1f84)

    # 覆盖原始二进制的 run 参数按当前构建 ABI 传递。
    @unittest.skipUnless(MODE == UC_MODE_32, "PE32 新 RUN 从 AMD64 逻辑模式重新入场")
    def test_raw_run_uses_build_abi(self):
        code = bytes.fromhex("8b 44 24 04 03 44 24 08 c3")
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "sum.bin"
            path.write_bytes(code)
            with closing(Uc(UC_ARCH_X86, MODE, path=path, base=0x241000000)) as uc:
                self.assertLess(uc.win_info.image_base, 1 << 32)
                table = 0x30000000
                uc.mem_map(table, PAGE)
                _, amd64_cs = install_code_segments(uc, table)
                uc.reg_write(x86.UC_X86_REG_CS, amd64_cs)
                self.assertTrue(uc.run(args=(7, 11)))
                self.assertEqual(uc.reg_read(x86.UC_X86_REG_EAX), 18)

    # 覆盖固定映射以空地址请求时的结果。
    def test_fixed_map_rejects_null_address(self):
        from unicorn import UC_ERR_MAP

        writable = UC_PROT_READ | UC_PROT_WRITE
        base = 0x30000000
        with closing(Uc(UC_ARCH_X86, MODE)) as uc:
            with self.assertRaises(UcError) as failure:
                uc.mem_map(0, PAGE, writable)
            self.assertEqual(failure.exception.errno, UC_ERR_MAP)

            uc.mem_map(base, PAGE, writable)
            self.assertIn((base, base + PAGE - 1, writable), list(uc.mem_regions()))

    # 覆盖 Windows 指针映射与 MMIO 接口返回可直接访问的真实内存。
    def test_pointer_and_mmio_methods_allocate_real_memory(self):
        # 收到 MMIO 读写回调时立即令用例失败。
        # args 为任一 MMIO 钩子原型传入的参数。
        def reject_callback(*args):
            self.fail("Windows MMIO mapping must use the allocated bytes")

        writable = UC_PROT_READ | UC_PROT_WRITE
        with closing(Uc(UC_ARCH_X86, MODE)) as uc:
            first = uc.mem_map_ptr(0, PAGE, writable, 0)
            fallback = uc.mem_map_ptr(first, PAGE, UC_PROT_READ, 0)
            mmio = uc.mmio_map(0, PAGE)
            mmio_with_callbacks = uc.mmio_map(0, PAGE, reject_callback, None, reject_callback, None)
            self.assertNotEqual(first, fallback)
            uc.mem_write(first, b"pointer")
            uc.mem_write(mmio, b"mmio")
            uc.mem_write(mmio_with_callbacks, b"mmio")
            self.assertEqual(uc.mem_read(first, 7), b"pointer")
            self.assertEqual(uc.mem_read(mmio, 4), b"mmio")
            self.assertEqual(uc.mem_read(mmio_with_callbacks, 4), b"mmio")
            perms = {region[0]: region[2] for region in uc.mem_regions()}
            self.assertEqual(perms[first], writable)
            self.assertEqual(perms[fallback], UC_PROT_READ)
            self.assertEqual(perms[mmio], writable)

    # 覆盖 CODE 钩子恢复 PC 后重新译码，以及仅改操作数时继续当前指令。
    def test_hook_restore_pc_and_registers(self):
        base = 0x30000000
        acc = x86.UC_X86_REG_EAX
        seen = []

        # 在第一次命中恢复目标快照，随后改写当前指令的操作数。
        # uc 为当前实例，address 为已译码地址，snapshot 为目标快照，size 为未使用的指令字节数。
        def restore(uc, address, size, snapshot):
            seen.append(address)
            if address == base:
                uc.context_restore(snapshot)
            elif len(seen) == 2:
                # 只改操作数时，已译码的指令直接消费新值。
                current = uc.context_save()
                current.reg_write(acc, 20)
                uc.context_restore(current)

        with closing(Uc(UC_ARCH_X86, MODE)) as uc:
            uc.mem_map(base, PAGE)
            # 跳过 add eax, 1，只执行 add eax, 5。
            uc.mem_write(base, bytes.fromhex("83 c0 01 83 c0 05 90"))
            saved = uc.context_save()
            saved.reg_write(PC, base + 3)
            uc.hook_add(UC_HOOK_CODE, restore, saved)
            uc.emu_start(base, base + 7, count=1)
            self.assertEqual(seen, [base, base + 3])
            self.assertEqual(uc.reg_read_batch((PC, acc)), (base + 6, 25))

    # 断言 CODE 钩子改写当前指令后重新译码并执行替换指令。
    # write 接收当前实例、目标地址和替换字节，可在同线程或工作线程执行写入。
    def assert_hook_redecodes_after_write(self, write):
        base = 0x30000000
        original = bytes.fromhex("b8 07 00 00 00 90 90")
        replacement = bytes.fromhex("83 c0 03 90 90")
        first_sizes = []
        second_sizes = []

        # 记录当前译码长度并在首次命中改写指令。
        # uc 和 address 标识改写位置，size 为译码长度，_data 为未使用的钩子数据。
        def replace_instruction(uc, address, size, _data):
            first_sizes.append(size)
            if len(first_sizes) == 1:
                write(uc, address, replacement)

        # 记录同一位置重新译码后交付给后续钩子的长度。
        # size 为指令字节数；_uc、_address 和 _data 为未使用的实例、指令地址和用户数据。
        def observe_instruction(_uc, _address, size, _data):
            second_sizes.append(size)

        with closing(Uc(UC_ARCH_X86, MODE)) as uc:
            uc.mem_map(base, PAGE)
            uc.mem_write(base, original)
            uc.reg_write(x86.UC_X86_REG_EAX, 11)
            uc.hook_add(UC_HOOK_CODE, replace_instruction, begin=base, end=base)
            uc.hook_add(UC_HOOK_CODE, observe_instruction, begin=base, end=base)
            uc.emu_start(base, base + len(original), timeout=4_000_000, count=1)
            self.assertEqual(first_sizes, [5, 3])
            self.assertEqual(second_sizes, [3])
            self.assertEqual(uc.reg_read_batch((PC, x86.UC_X86_REG_EAX)), (base + 3, 14))

    # 覆盖同一 Uc 改写代码时自动发布和显式清空翻译缓存的两种路径。
    def test_hook_redecodes_after_cache_change(self):
        for flush in (False, True):
            with self.subTest(flush=flush):
                # 向原 Uc 写入指令，并按子用例决定是否显式清空翻译缓存。
                # uc 为目标 Uc，address 为起始地址，content 为要写入的字节。
                def write(uc, address, content):
                    uc.mem_write(address, content)
                    if flush:
                        uc.ctl_flush_tb()

                self.assert_hook_redecodes_after_write(write)

    # 覆盖工作线程里的另一个 Uc 写入代码后，原 Uc 重新译码。
    def test_hook_redecodes_after_write_from_another_uc(self):
        # 从工作线程上的临时 Uc 写入共享地址空间。
        # address 为写入起点，content 为待写字节。
        def write_from_worker(address, content):
            with closing(Uc(UC_ARCH_X86, MODE)) as other:
                other.reg_read(PC)
                other.mem_write(address, content)

        with ThreadPoolExecutor(max_workers=1) as worker:
            # 提交跨线程代码写入并等待该次写入返回。
            # address 和 content 为写入位置与字节，_uc 为未使用的原 Uc。
            def write(_uc, address, content):
                worker.submit(write_from_worker, address, content).result(timeout=4)

            self.assert_hook_redecodes_after_write(write)

    # 覆盖 CODE 钩子改变 GUEST 模式后在同一 PC 重新译码。
    @unittest.skipUnless(MODE == UC_MODE_32, "PE32 在同一 PC 改变译码模式")
    def test_hook_change_decode_mode(self):
        base = 0x30000000
        cs, pc, acc = x86.UC_X86_REG_CS, x86.UC_X86_REG_RIP, x86.UC_X86_REG_RAX

        # 记下译码位置和长度，并在首次命中时切到目标逻辑模式。
        # uc 为当前实例，address 和 size 为指令地址与字节数，data 含记录列表、目标 CS 和可选快照。
        def change_mode(uc, address, size, data):
            seen, target, saved = data
            seen.append((address, size))
            if len(seen) == 1:
                if saved is None:
                    uc.reg_write(cs, target)
                else:
                    uc.context_restore(saved)

        for use_snapshot in (False, True):
            with self.subTest(snapshot=use_snapshot), closing(Uc(UC_ARCH_X86, MODE)) as uc:
                uc.mem_map(base, PAGE)
                compat, long_code = install_code_segments(uc, base + 0x100)
                uc.mem_write(base, bytes.fromhex("48 83 c0 01 90"))
                uc.reg_write_batch(((cs, compat), (pc, base), (acc, 0xffffffff)))
                saved = None
                if use_snapshot:
                    saved = uc.context_save()
                    saved.reg_write(cs, long_code)
                seen = []
                uc.hook_add(UC_HOOK_CODE, change_mode, (seen, long_code, saved))
                uc.emu_start(base, base + 5, count=1)
                self.assertEqual(seen, [(base, 1), (base, 4)])
                self.assertEqual(uc.reg_read_batch((cs, pc, acc)), (long_code, base + 4, 1 << 32))

    # 覆盖快照恢复后继续使用 XMM、YMM 和 x87 状态。
    def test_vector_and_x87_resume(self):
        base = 0x30000000
        xmm, ymm, st = x86.UC_X86_REG_XMM15, x86.UC_X86_REG_YMM15, x86.UC_X86_REG_ST0
        upper = (1 << 255) | (7 << 128)
        lanes = (5 << 64) | 3
        one = (0x3fff << 64) | (1 << 63)
        two = (0x4000 << 64) | (1 << 63)
        with closing(Uc(UC_ARCH_X86, MODE)) as uc:
            uc.mem_map(base, PAGE)
            if MODE == UC_MODE_32:
                compat, long_code = install_code_segments(uc, base + 0x100)
                uc.reg_write(x86.UC_X86_REG_CS, long_code)
            # fld1 / paddq xmm15, xmm15 / fadd st(0), st(0)
            uc.mem_write(base, bytes.fromhex("d9 e8 66 45 0f d4 ff d8 c0 90"))
            uc.reg_write(ymm, upper | lanes)
            uc.emu_start(base, base + 2)
            saved = uc.context_save()
            self.assertEqual(saved.reg_read_batch((xmm, ymm, st)), (lanes, upper | lanes, one))
            if MODE == UC_MODE_32:
                uc.reg_write(x86.UC_X86_REG_CS, compat)
            uc.reg_write(ymm, 0)
            uc.reg_write(st, 0)
            uc.context_restore(saved)
            uc.emu_start(uc.reg_read(x86.UC_X86_REG_RIP), base + 9)
            self.assertEqual(uc.reg_read_batch((xmm, ymm, st)), (2 * lanes, upper | (2 * lanes), two))

    # 覆盖写入 CS 后按新模式译码以及切回原模式后的续行。
    @unittest.skipUnless(MODE == UC_MODE_32, "PE32 同一 Uc 的跨模式译码")
    def test_cs_decode_and_resume(self):
        cs, pc, acc = x86.UC_X86_REG_CS, x86.UC_X86_REG_RIP, x86.UC_X86_REG_RAX
        base = 0x30000000
        with closing(Uc(UC_ARCH_X86, MODE)) as uc:
            uc.mem_map(base, PAGE)
            compat, long_code = install_code_segments(uc, base + 0x100)
            # 同一地址的 48 在 x86 是 dec eax，在 AMD64 是 REX.W。
            uc.mem_write(base, bytes.fromhex("48 83 c0 01 48 83 c0 01 90"))
            uc.reg_write(cs, compat)
            uc.reg_write(acc, 7)
            uc.emu_start(base, base + 4)
            self.assertEqual(uc.reg_read_batch((cs, pc, acc)), (compat, base + 4, 7))
            x86_saved = uc.context_save()

            uc.reg_write(cs, long_code)
            uc.reg_write(acc, 0xffffffff)
            uc.emu_start(base, base + 4)
            self.assertEqual(uc.reg_read_batch((cs, pc, acc)), (long_code, base + 4, 1 << 32))
            self.assertEqual(uc.query(UC_QUERY_MODE), UC_MODE_32)
            self.assertEqual(uc.ctl_get_mode(), UC_MODE_32)
            amd64_saved = pickle.loads(pickle.dumps(uc.context_save()))

            uc.context_restore(x86_saved)
            uc.emu_start(uc.reg_read(pc), base + 8)
            self.assertEqual(uc.reg_read_batch((cs, acc)), (compat, 7))
            uc.context_restore(amd64_saved)
            uc.emu_start(uc.reg_read(pc), base + 8)
            self.assertEqual(uc.reg_read_batch((cs, acc)), (long_code, (1 << 32) + 1))

            amd64_saved.reg_write(cs, compat)
            self.assertEqual(uc.reg_read(cs), long_code)
            uc.context_restore(amd64_saved)
            uc.emu_start(uc.reg_read(pc), base + 8)
            self.assertEqual(uc.reg_read_batch((cs, x86.UC_X86_REG_EAX)), (compat, 0))

    # 覆盖 PE32 的 AMD64 指令钩子停止与继续。
    @unittest.skipUnless(MODE == UC_MODE_32, "PE32 在 AMD64 指令前停止")
    def test_amd64_hook_stop(self):
        base = 0x30000000
        seen = []

        # 记录 AMD64 指令的位置与长度后请求停止。
        # uc 为当前实例，address 和 size 为指令地址与字节数，data 为未使用的钩子数据。
        def stop(uc, address, size, data):
            seen.append((address, size))
            uc.emu_stop()

        with closing(Uc(UC_ARCH_X86, MODE)) as uc:
            uc.mem_map(base, PAGE)
            _, long_code = install_code_segments(uc, base + 0x100)
            uc.reg_write(x86.UC_X86_REG_CS, long_code)
            uc.reg_write(x86.UC_X86_REG_R15, 1 << 40)
            uc.mem_write(base, bytes.fromhex("49 83 c7 01 49 83 c7 02 90"))
            hook = uc.hook_add(UC_HOOK_CODE, stop, begin=base + 4, end=base + 4)
            uc.emu_start(base, base + 8)
            self.assertEqual(seen, [(base + 4, 4)])
            regs = (x86.UC_X86_REG_RIP, x86.UC_X86_REG_R15)
            self.assertEqual(uc.reg_read_batch(regs), (base + 4, (1 << 40) + 1))
            uc.hook_del(hook)
            uc.emu_start(uc.reg_read(x86.UC_X86_REG_RIP), base + 8)
            self.assertEqual(uc.reg_read_batch(regs), (base + 8, (1 << 40) + 3))

    # 覆盖仿真远跳按虚拟代码段改变 GUEST 译码模式。
    @unittest.skipUnless(MODE == UC_MODE_32, "PE32 虚拟代码段之间的远转移")
    def test_emulated_far_jumps(self):
        base = 0x30000000
        middle, last = base + 0x20, base + 0x40
        regs = (x86.UC_X86_REG_CS, x86.UC_X86_REG_RIP, x86.UC_X86_REG_R15,
                x86.UC_X86_REG_EAX)
        with closing(Uc(UC_ARCH_X86, MODE)) as uc:
            uc.mem_map(base, PAGE)
            compat, long_code = install_code_segments(uc, base + 0x100)
            # 仿真器内的三段算术。首尾各 inc eax，中间 add r15, 5。
            uc.mem_write(base, b"\x40\xea" + struct.pack("<IH", middle, long_code))
            uc.mem_write(middle, bytes.fromhex("49 83 c7 05 48 ff 2d 00 00 00 00")
                         + struct.pack("<QH", last, compat))
            uc.mem_write(last, b"\x40\x90")
            start = 1 << 40
            uc.reg_write_batch(tuple(zip(regs, (compat, base, start, 10))))
            uc.emu_start(base, last + 1)
            self.assertEqual(uc.reg_read_batch(regs), (compat, last + 1, start + 5, 12))

            uc.emu_start(base, middle + 4)
            self.assertEqual(uc.reg_read_batch(regs), (long_code, middle + 4, start + 10, 13))
            saved = uc.context_save()
            uc.emu_start(uc.reg_read(x86.UC_X86_REG_RIP), last + 1)
            self.assertEqual(uc.reg_read_batch(regs), (compat, last + 1, start + 10, 14))
            uc.context_restore(saved)
            uc.emu_start(uc.reg_read(x86.UC_X86_REG_RIP), last + 1)
            self.assertEqual(uc.reg_read_batch(regs), (compat, last + 1, start + 10, 14))

    # 覆盖高地址外部 GDT 在读写寄存器及快照恢复时保留地址。
    @unittest.skipUnless(MODE == UC_MODE_32, "PE32 在高地址外部 GDT 中加载段描述符")
    def test_high_external_gdt_round_trip(self):
        base, table = 0x30000000, 0x241000000
        target = base + 0x40
        cs, gdtr = x86.UC_X86_REG_CS, x86.UC_X86_REG_GDTR
        with closing(Uc(UC_ARCH_X86, MODE)) as uc:
            uc.mem_map(base, PAGE)
            uc.mem_map(table, PAGE, UC_PROT_READ | UC_PROT_WRITE)
            _, long_code = install_code_segments(uc, base + 0x100)
            low_gdtr = uc.reg_read(gdtr)
            uc.reg_write(cs, long_code)
            compat, _ = install_code_segments(uc, table)
            self.assertEqual(uc.reg_read(gdtr)[1:3], (table, 23))

            saved = pickle.loads(pickle.dumps(uc.context_save()))
            self.assertEqual(saved.reg_read(gdtr)[1:3], (table, 23))
            saved.reg_write(cs, compat)
            uc.reg_write(gdtr, low_gdtr)
            uc.context_restore(saved)
            self.assertEqual(uc.reg_read(gdtr)[1:3], (table, 23))
            self.assertEqual(uc.reg_read(cs), compat)
            uc.reg_write(cs, long_code)

            uc.mem_write(base, b"\x48\xff\x2d\x00\x00\x00\x00" + struct.pack("<QH", target, compat))
            uc.mem_write(target, b"\x40")
            uc.reg_write(x86.UC_X86_REG_EAX, 7)
            uc.emu_start(base, target + 1)
            self.assertEqual(uc.reg_read_batch((cs, x86.UC_X86_REG_EAX)), (compat, 8))

            uc.mem_write(table + (long_code & ~7), bytes(8))
            with self.assertRaises(UcError) as error:
                uc.reg_write(cs, long_code)
            self.assertEqual(error.exception.errno, UC_ERR_EXCEPTION)
            self.assertEqual(uc.reg_read(cs), compat)

    # 覆盖受管内存枚举快照独立于后续范围变更。
    def test_region_snapshot(self):
        with closing(Uc(UC_ARCH_X86, MODE, cpu=x86.UC_CPU_X86_WESTMERE)) as uc:
            self.assertEqual(list(uc.mem_regions()), [])
            # CPU 初始化后不能再设置型号。
            uc.ctl_set_cpu_model(x86.UC_CPU_X86_HASWELL)
            self.assertEqual(uc.ctl_get_cpu_model(), x86.UC_CPU_X86_HASWELL)

            low = 0x31000000
            upper = 0x241000000 if MODE == UC_MODE_64 else 0x35000000
            rw = UC_PROT_READ | UC_PROT_WRITE
            uc.mem_map(upper, PAGE, rw)
            with closing(uc.mem_regions()) as regions:
                uc.mem_map(low, PAGE, UC_PROT_READ)
                first = (low, low + PAGE - 1, UC_PROT_READ)
                self.assertEqual(next(regions), first)
                uc.mem_unmap(upper, PAGE)
                self.assertEqual(list(uc.mem_regions()), [first])
                self.assertEqual(list(regions), [(upper, upper + PAGE - 1, rw)])

    # 覆盖 PE32 下高地址内存映射、访存、执行、原子操作和回收。
    @unittest.skipUnless(MODE == UC_MODE_32, "PE32 的 AMD64 HOST 高地址访存")
    def test_amd64_high_memory_round_trip(self):
        low, high = 0x30000000, 0x241000000
        data = high + PAGE
        landing, returned = low + 0x20, low + 0x40
        rw = UC_PROT_READ | UC_PROT_WRITE
        rx = UC_PROT_READ | UC_PROT_EXEC
        with closing(Uc(UC_ARCH_X86, MODE, cpu=x86.UC_CPU_X86_WESTMERE)) as uc:
            uc.mem_map(low, PAGE)
            uc.mem_map(high, PAGE, rw)
            uc.mem_map(data, PAGE, rw)
            compat, long_code = install_code_segments(uc, low + 0x100)
            uc.mem_write(low, b"\xea" + struct.pack("<IH", landing, long_code))
            uc.mem_write(landing, b"\x49\xbb" + struct.pack("<Q", high) + b"\x41\xff\xe3")
            uc.mem_write(returned, b"\x90\x90")
            # Read and update high data, then jump back to the x86 code segment.
            body = (b"\x48\xbf" + struct.pack("<Q", data) +
                    bytes.fromhex("b8 03 00 00 00 f0 48 0f c1 07 4c 8b 07 4c 89 47 08 48 ff 2d 00 00 00 00") +
                    struct.pack("<QH", returned, compat))
            uc.mem_write(high, body)
            uc.mem_write(data, struct.pack("<Q", 10))
            uc.mem_protect(high, PAGE, rx)
            self.assertEqual(uc.mem_read(high, len(body)), body)
            uc.reg_write(x86.UC_X86_REG_CS, compat)
            self.assertFalse(any(begin >= high for begin, _, _ in uc.mem_regions()))

            uc.emu_start(low, high)
            self.assertEqual(uc.reg_read(x86.UC_X86_REG_CS), long_code)
            self.assertIn((high, high + PAGE - 1, rx), list(uc.mem_regions()))
            uc.emu_start(high, returned + 1)
            self.assertEqual(uc.reg_read_batch((x86.UC_X86_REG_CS, x86.UC_X86_REG_RAX,
                                               x86.UC_X86_REG_R8)), (compat, 10, 13))
            self.assertEqual(uc.mem_read(data, 16), struct.pack("<QQ", 13, 13))

            # Temporarily write through RX and run from the same cached address.
            uc.mem_write(high + 11, b"\x05")
            uc.emu_start(low, returned + 1)
            self.assertEqual(uc.mem_read(data, 16), struct.pack("<QQ", 18, 18))

            cas = high + 0x100
            uc.mem_write(cas, bytes.fromhex("f0 48 0f c7 0f 90"))  # lock cmpxchg16b [rdi]
            uc.reg_write_batch(((x86.UC_X86_REG_CS, long_code), (x86.UC_X86_REG_RDI, data),
                                (x86.UC_X86_REG_RAX, 18), (x86.UC_X86_REG_RDX, 18),
                                (x86.UC_X86_REG_RBX, 21), (x86.UC_X86_REG_RCX, 22)))
            uc.emu_start(cas, cas + 5)
            self.assertEqual(uc.mem_read(data, 16), struct.pack("<QQ", 21, 22))

            uc.mem_unmap(data, PAGE)
            with self.assertRaises(UcError):
                uc.mem_read(data, 8)
        with closing(Uc(UC_ARCH_X86, MODE)) as uc:
            uc.mem_map(high, PAGE, rw)

    # 覆盖 AMD64 HOST 高地址复制故障由系统处理并终止子进程。
    @unittest.skipUnless(MODE == UC_MODE_32, "PE32 AMD64 HOST 复制的系统异常处理")
    def test_amd64_high_copy_fault(self):
        probe = ("import runpy, sys\n"
                 f"sys.path[:] = {sys.path!r}\n"
                 f"runpy.run_path({__file__!r})['amd64_high_copy_fault']()\n")
        result = subprocess.run([sys.executable, "-B", "-c", probe], capture_output=True)
        self.assertEqual(result.returncode, 0xc0000005, result.stderr.decode(errors="replace"))

    # 覆盖 PE32 中 AMD64 GUEST 原生函数调用与仿真返回。
    @unittest.skipUnless(MODE == UC_MODE_32, "PE32 AMD64 GUEST 原生返回到受管页")
    def test_amd64_native_call_round_trip(self):
        kernel32 = ctypes.windll.kernel32
        kernel32.VirtualAlloc.restype = ctypes.c_void_p
        kernel32.VirtualAlloc.argtypes = (ctypes.c_void_p, ctypes.c_size_t,
                                         ctypes.c_ulong, ctypes.c_ulong)
        kernel32.VirtualFree.argtypes = (ctypes.c_void_p, ctypes.c_size_t, ctypes.c_ulong)
        kernel32.FlushInstructionCache.argtypes = (ctypes.c_void_p, ctypes.c_void_p, ctypes.c_size_t)
        native = kernel32.VirtualAlloc(None, PAGE, 0x3000, 0x40)
        self.assertTrue(native)
        try:
            # Read the actual return address, stack pointer and XMM15 before returning the sum.
            routine = bytes.fromhex("4c 8b 14 24 49 89 e3 66 4d 0f 7e f9 48 8d 04 11 c3")
            ctypes.memmove(native, routine, len(routine))
            self.assertTrue(kernel32.FlushInstructionCache(ctypes.c_void_p(-1), native, len(routine)))
            low = 0x30000000
            entry64, returned, gdt = low + 0x20, low + 0x100, low + 0x200
            compat, amd64 = 0x23, 0x33
            for landing in (low + 0x40, 0x241000000):
                with self.subTest(landing=landing), closing(Uc(UC_ARCH_X86, MODE)) as uc:
                    uc.mem_map(low, PAGE)
                    if landing > 0xffffffff:
                        uc.mem_map(landing, PAGE)
                    descriptors = bytearray(7 * 8)
                    struct.pack_into("<Q", descriptors, compat & ~7, 0x00CFFB000000FFFF)
                    struct.pack_into("<Q", descriptors, amd64 & ~7, 0x00AFFB000000FFFF)
                    uc.mem_write(gdt, bytes(descriptors))
                    uc.reg_write(x86.UC_X86_REG_GDTR, (0, gdt, len(descriptors) - 1, 0))
                    uc.reg_write(x86.UC_X86_REG_CS, compat)
                    rsp = uc.reg_read(x86.UC_X86_REG_RSP)
                    vector = (3 << 64) | (1 << 48)
                    uc.reg_write(x86.UC_X86_REG_XMM15, vector)
                    uc.mem_write(low, b"\xea" + struct.pack("<IH", entry64, amd64))
                    uc.mem_write(entry64, b"\x49\xb9" + struct.pack("<Q", landing) + b"\x41\xff\xe1")
                    left, right = 1 << 40, 17
                    call = (b"\x48\xb9" + struct.pack("<Q", left) +
                            b"\x48\xba" + struct.pack("<Q", right) +
                            b"\x48\x83\xec\x20\x48\xb8" + struct.pack("<Q", native) + b"\xff\xd0")
                    return_pc = landing + len(call)
                    uc.mem_write(landing, call + bytes.fromhex("48 83 c4 20 48 ff 2d 00 00 00 00") +
                                 struct.pack("<QH", returned, compat))
                    uc.mem_write(returned, b"\x90\x90")
                    executed = []
                    # CODE 回调收集命中地址 address，_uc、_size 和 _data 不参与记录。
                    uc.hook_add(UC_HOOK_CODE, lambda _uc, address, _size, _data: executed.append(address))
                    for _ in range(2):
                        uc.emu_start(low, returned + 1)
                        registers = (x86.UC_X86_REG_CS, x86.UC_X86_REG_RAX, x86.UC_X86_REG_RSP,
                                     x86.UC_X86_REG_R10, x86.UC_X86_REG_R11,
                                     x86.UC_X86_REG_R9, x86.UC_X86_REG_XMM15)
                        self.assertEqual(uc.reg_read_batch(registers),
                                         (compat, left + right, rsp, return_pc, rsp - 0x28, 1 << 48, vector))
                    self.assertNotIn(native, executed)
                    self.assertIn(return_pc, executed)
        finally:
            kernel32.VirtualFree(native, 0, 0x8000)

    # 覆盖寄存器批量读写与 CPU 快照的独立状态。
    def test_register_snapshot(self):
        regs = (x86.UC_X86_REG_RAX, x86.UC_X86_REG_R15, x86.UC_X86_REG_XMM14,
                x86.UC_X86_REG_YMM15, x86.UC_X86_REG_ST0)
        values = (0xFEDCBA9876543210, 0x8123456789ABCDEF, (1 << 127) | 11,
                  (1 << 255) | 13, (0x3FFF << 64) | (1 << 63))
        with closing(Uc(UC_ARCH_X86, MODE)) as uc:
            uc.reg_write_batch(tuple(zip(regs, values)))
            self.assertEqual(uc.reg_read_batch(regs), values)
            saved = uc.context_save()
            uc.reg_write_batch([(reg, 0) for reg in regs])
            self.assertEqual(uc.reg_read_batch(regs), (0,) * len(regs))
            self.assertEqual(saved.reg_read_batch(regs), values)
            uc.context_restore(saved)
            self.assertEqual(uc.reg_read_batch(regs), values)

        offline = pickle.loads(pickle.dumps(saved))
        self.assertEqual(offline.reg_read_batch(regs), values)

        with closing(Uc(UC_ARCH_X86, MODE)) as uc:
            uc.context_restore(saved)
            uc.reg_write(x86.UC_X86_REG_RAX, 42)
            uc.context_update(offline)
            offline.reg_write_batch(((x86.UC_X86_REG_R15, 99), (x86.UC_X86_REG_XMM14, 7)))
            uc.context_restore(offline)
            self.assertEqual(uc.reg_read_batch(regs), (42, 99, 7, values[3], values[4]))
            self.assertEqual(saved.reg_read_batch(regs), values)

    # 覆盖 x86 PC 寄存器别名及不同宽度读写。
    @unittest.skipUnless(MODE == UC_MODE_32, "x86 的 EIP 和 IP 写入语义")
    def test_x86_pc_aliases(self):
        rip, eip, ip = x86.UC_X86_REG_RIP, x86.UC_X86_REG_EIP, x86.UC_X86_REG_IP
        full = 0xFEDCBA9876543210
        with closing(Uc(UC_ARCH_X86, MODE)) as uc:
            uc.reg_write(rip, full)
            self.assertEqual(uc.reg_read_batch((rip, eip, ip)), (full, 0x76543210, 0x3210))
            saved = uc.context_save()
            uc.reg_write(eip, 0x89ABCDEF)
            self.assertEqual(uc.reg_read(rip), 0x89ABCDEF)

        self.assertEqual(saved.reg_read(rip), full)
        saved.reg_write(ip, 0xFEDC)
        self.assertEqual(saved.reg_read(rip), 0xFEDC)

    # 覆盖 x87 TOP 改变后 ST 与 FP 寄存器的映射。
    def test_x87_stack_top(self):
        fp3 = (0xC000000000000000, 0x3FFF)  # 1.5
        bits = (fp3[1] << 64) | fp3[0]
        with closing(Uc(UC_ARCH_X86, MODE)) as uc:
            uc.reg_write(x86.UC_X86_REG_FP3, fp3)
            uc.reg_write(x86.UC_X86_REG_FPSW, 3 << 11)
            self.assertEqual(uc.reg_read(x86.UC_X86_REG_ST0), bits)
            saved = uc.context_save()

        saved.reg_write(x86.UC_X86_REG_FPSW, 2 << 11)
        self.assertEqual(saved.reg_read(x86.UC_X86_REG_ST1), bits)
        self.assertEqual(saved.reg_read(x86.UC_X86_REG_FP3), fp3)
        saved.reg_write(x86.UC_X86_REG_ST1, (0x4000 << 64) | (1 << 63))  # 2.0
        self.assertEqual(saved.reg_read(x86.UC_X86_REG_FP3), (1 << 63, 0x4000))

    # 覆盖自有 GDTR 快照恢复时的寻址与所有权。
    def test_gdtr_snapshot_ownership(self):
        gdtr = x86.UC_X86_REG_GDTR
        table = ctypes.create_string_buffer(16)
        external = (0, ctypes.addressof(table), len(table) - 1, 0)
        with closing(Uc(UC_ARCH_X86, MODE)) as uc:
            saved = uc.context_save()
            clone = pickle.loads(pickle.dumps(saved))
            _, base, limit, _ = saved.reg_read(gdtr)
            _, moved, moved_limit, _ = clone.reg_read(gdtr)
            self.assertNotIn(moved, (0, base, uc.reg_read(gdtr)[1]))
            self.assertEqual(moved_limit, limit)

            clone.reg_write(gdtr, external)
            uc.context_restore(pickle.loads(pickle.dumps(clone)))
            self.assertEqual(uc.reg_read(gdtr), external)
            uc.context_restore(saved)
            _, restored, restored_limit, _ = uc.reg_read(gdtr)
            self.assertNotIn(restored, (0, base, external[1]))
            self.assertEqual(restored_limit, limit)

    # 覆盖从保存的 CPU 快照继续执行现有映射中的指令。
    def test_resume_from_snapshot(self):
        base = 0x30000000
        regs = (PC, x86.UC_X86_REG_EAX)
        with closing(Uc(UC_ARCH_X86, MODE)) as uc:
            uc.mem_map(base, PAGE)
            # nop / add eax, 5 / sub eax, 2 / nop
            uc.mem_write(base, bytes.fromhex("90 83 C0 05 83 E8 02 90"))
            uc.reg_write(x86.UC_X86_REG_EAX, 10)
            uc.emu_start(base, base + 4)
            self.assertEqual(uc.reg_read_batch(regs), (base + 4, 15))
            saved = uc.context_save()

            uc.reg_write(x86.UC_X86_REG_EAX, 50)
            uc.emu_start(uc.reg_read(PC), base + 7)
            self.assertEqual(uc.reg_read_batch(regs), (base + 7, 48))
            uc.context_restore(saved)
            uc.emu_start(uc.reg_read(PC), base + 7)
            self.assertEqual(uc.reg_read_batch(regs), (base + 7, 13))

    # 子进程执行到 VA 0 时产生原生取指异常，显式多出口可在取指前停止。
    def test_zero_until_allows_fetch_at_zero(self):
        probe = ("import ctypes, sys\n"
                 f"sys.path[:] = {sys.path!r}\n"
                 "from unicorn import Uc, UC_ARCH_X86\n"
                 "ctypes.windll.kernel32.SetErrorMode(0x0002)\n"
                 f"uc = Uc(UC_ARCH_X86, {MODE})\n"
                 "base = 0x30000000\n"
                 f"uc.mem_map(base, {PAGE})\n"
                 # xor eax, eax / jmp rax (AMD64) or jmp eax (x86)
                 "uc.mem_write(base, bytes.fromhex('31 c0 ff e0'))\n")
        cases = (
            ("emu_start", "uc.emu_start(base, 0)\n", 0xc0000005),
            ("run", "uc.run(entry=base, init=False, until=0)\n", 0xc0000005),
            ("multiple exits", "uc.ctl_exits_enabled(True)\nuc.ctl_set_exits([0])\n"
             f"uc.emu_start(base, 0)\nassert uc.reg_read({PC}) == 0\n", 0),
        )
        for name, operation, status in cases:
            with self.subTest(name=name), tempfile.TemporaryDirectory() as directory:
                result = subprocess.run([sys.executable, "-B", "-c", probe + operation],
                                        cwd=directory, capture_output=True)
                self.assertEqual(result.returncode, status, result.stderr.decode(errors="replace"))

    # 覆盖从已缓存翻译块中移动停止地址后按新边界退出。
    def test_move_exit_inside_cached_block(self):
        base = 0x241000000 if MODE == UC_MODE_64 else 0x30000000
        acc = x86.UC_X86_REG_EAX
        with closing(Uc(UC_ARCH_X86, MODE)) as uc:
            uc.mem_map(base, PAGE)
            # 先连续执行四次 add eax, 1，再把出口移到已翻译的指令之间。
            uc.mem_write(base, bytes.fromhex("83 c0 01") * 4)
            uc.reg_write(acc, 0)
            uc.emu_start(base, base + 12)
            self.assertEqual(uc.reg_read_batch((PC, acc)), (base + 12, 4))
            uc.ctl_exits_enabled(True)
            uc.ctl_set_exits([base + 9, base + 6])
            uc.emu_start(base, base + 3)
            self.assertEqual(uc.reg_read_batch((PC, acc)), (base + 6, 6))
            uc.ctl_exits_enabled(False)
            uc.emu_start(base, base + 3)
            self.assertEqual(uc.reg_read_batch((PC, acc)), (base + 3, 7))
            uc.emu_start(uc.reg_read(PC), base + 12)
            self.assertEqual(uc.reg_read_batch((PC, acc)), (base + 12, 10))

    # 覆盖 CODE 钩子把停止地址移进当前翻译块。
    def test_code_hook_moves_exit_inside_current_block(self):
        base = 0x30000000
        acc = x86.UC_X86_REG_EAX
        changed = False

        # 首次命中时调整当前翻译块的停止地址。
        # uc 为当前实例，address、size 和 data 为未使用的指令地址、字节数和用户数据。
        def move_exit(uc, address, size, data):
            nonlocal changed
            if not changed:
                changed = True
                uc.ctl_set_exits([base + 6])

        with closing(Uc(UC_ARCH_X86, MODE)) as uc:
            uc.mem_map(base, PAGE)
            uc.mem_write(base, bytes.fromhex("83 c0 01") * 4)
            uc.reg_write(acc, 0)
            uc.ctl_exits_enabled(True)
            uc.ctl_set_exits([base + 12])
            uc.hook_add(UC_HOOK_CODE, move_exit, begin=base, end=base)
            uc.emu_start(base, 0)
            self.assertEqual(uc.reg_read_batch((PC, acc)), (base + 6, 2))


if __name__ == "__main__":
    unittest.main()
