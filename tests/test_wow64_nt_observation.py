"""Observe real read-only NT calls made by a PE32 Unicorn guest."""

import ctypes
import struct
import unittest
from contextlib import closing
from pathlib import Path

from unicorn import Uc, UC_ARCH_X86, UC_HOOK_CODE, UC_MODE_32, UC_PROT_READ, UC_PROT_WRITE
from unicorn import x86_const as x86


# 从本进程加载的 AMD64 ntdll 导出表取得函数真实地址。
# name 为待查导出名。
def native_ntdll_address(name):
    kernel32 = ctypes.WinDLL("kernel32", use_last_error=True)
    kernel32.OpenProcess.argtypes = (ctypes.c_ulong, ctypes.c_int, ctypes.c_ulong)
    kernel32.OpenProcess.restype = ctypes.c_void_p
    kernel32.CloseHandle.argtypes = (ctypes.c_void_p,)
    process = kernel32.OpenProcess(0x0410, False, kernel32.GetCurrentProcessId())
    if not process:
        raise ctypes.WinError(ctypes.get_last_error())
    try:
        return _native_ntdll_address(process, name)
    finally:
        kernel32.CloseHandle(process)


# 在借用的进程句柄所指地址空间内定位 AMD64 ntdll 导出。
# process 为目标进程句柄，name 为待查导出名。
def _native_ntdll_address(process, name):
    ntdll = ctypes.windll.ntdll
    query = ntdll.NtWow64QueryInformationProcess64
    query.argtypes = (ctypes.c_void_p, ctypes.c_ulong, ctypes.c_void_p, ctypes.c_ulong, ctypes.c_void_p)
    read = ntdll.NtWow64ReadVirtualMemory64
    read.argtypes = (ctypes.c_void_p, ctypes.c_uint64, ctypes.c_void_p, ctypes.c_uint64, ctypes.c_void_p)

    # 从进程的原生地址空间读取 PE32+ 模块数据。
    # address 为完整地址，size 为读入字节数。
    def read_native(address, size):
        data = ctypes.create_string_buffer(size)
        status = read(process, address, data, size, None)
        if status != 0:
            raise OSError(f"NtWow64ReadVirtualMemory64 returned {status & 0xffffffff:#x}")
        return data.raw

    # 读取原生地址空间中的小端无符号整数。
    # address 为起始地址，size 为整数的字节宽度。
    def integer(address, size):
        return int.from_bytes(read_native(address, size), "little")

    basic_info = ctypes.create_string_buffer(48)
    status = query(process, 0, basic_info, len(basic_info), None)
    if status != 0:
        raise OSError(f"NtWow64QueryInformationProcess64 returned {status & 0xffffffff:#x}")

    # Locate this process's native ntdll in the AMD64 loader list.
    peb = struct.unpack_from("<Q", basic_info.raw, 8)[0]
    head = integer(peb + 0x18, 8) + 0x20
    entry = integer(head, 8)
    while entry != head:
        length = integer(entry + 0x38, 2)
        path = read_native(integer(entry + 0x40, 8), length).decode("utf-16-le")
        if path.lower().endswith("\\ntdll.dll"):
            base = integer(entry + 0x20, 8)
            break
        entry = integer(entry, 8)
    else:
        raise LookupError("AMD64 ntdll is absent from the current process")

    pe = base + integer(base + 0x3c, 4)
    export = base + integer(pe + 0x88, 4)
    _, count, functions, names, ordinals = struct.unpack("<5I", read_native(export + 20, 20))
    key = name.encode("ascii") + b"\0"
    for index, (rva,) in enumerate(struct.iter_unpack("<I", read_native(base + names, count * 4))):
        if read_native(base + rva, len(key)) == key:
            ordinal = integer(base + ordinals + index * 2, 2)
            return base + integer(base + functions + ordinal * 4, 4)
    raise LookupError(f"{name} is absent from AMD64 ntdll")


@unittest.skipUnless(struct.calcsize("P") == 4, "requires Windows PE32 on AMD64")
class TestWow64NTObservation(unittest.TestCase):
    # 覆盖 x86 NT 普通调用返回时保持调用方的原栈。
    def test_x86_nt_call_returns_to_caller_with_original_stack(self):
        kernel32 = ctypes.windll.kernel32
        process_id = kernel32.GetCurrentProcessId()
        trace = Path("trace") / f"{process_id}-{kernel32.GetCurrentThreadId()}.log"
        start = len(trace.read_text(encoding="utf-8").splitlines()) if trace.exists() else 0
        function = ctypes.windll.ntdll.NtQueryInformationProcess
        target = ctypes.cast(function, ctypes.c_void_p).value
        base, information, returned_size = 0x30000000, 0x30000200, 0x30000218
        call = (b"\x68" + struct.pack("<I", returned_size) + b"\x6a\x18"
                + b"\x68" + struct.pack("<I", information) + b"\x6a\x00\x6a\xff"
                + b"\xb8" + struct.pack("<I", target) + b"\xff\xd0")
        return_pc = base + len(call)
        with closing(Uc(UC_ARCH_X86, UC_MODE_32)) as uc:
            uc.mem_map(base, 0x1000)
            uc.mem_write(base, call + b"\x90")
            initial_sp = uc.reg_read(x86.UC_X86_REG_ESP)
            returned = []

            # 在 x86 调用实际返回地址记录返回现场。
            # engine 和 address 为当前实例及指令地址，_size 和 _data 为未使用的指令字节数及用户数据。
            def observe_return(engine, address, _size, _data):
                if address == return_pc:
                    returned.append(engine.reg_read_batch((x86.UC_X86_REG_EAX, x86.UC_X86_REG_ESP)))

            uc.hook_add(UC_HOOK_CODE, observe_return)
            uc.emu_start(base, return_pc + 1)
            self.assertEqual(returned, [(0, initial_sp)])
            self.assertEqual(int.from_bytes(uc.mem_read(information + 16, 4), "little"), process_id)
            self.assertEqual(int.from_bytes(uc.mem_read(returned_size, 4), "little"), 24)
            lines = trace.read_text(encoding="utf-8").splitlines()[start:]
            matching = [line for line in lines if "NtQueryInformationProcess(" in line]
            self.assertEqual(len(matching), 1, lines)
            self.assertIn(f"0x{information:x}", matching[0])
            self.assertTrue(matching[0].endswith(", 0x18) 返回=0x00000000"), matching[0])

    # 覆盖 AMD64 无签名普通调用在实际返回时记录名称。
    def test_native_call_without_signature_logs_name_at_return(self):
        target = native_ntdll_address("NtYieldExecution")
        kernel32 = ctypes.windll.kernel32
        trace = Path("trace") / f"{kernel32.GetCurrentProcessId()}-{kernel32.GetCurrentThreadId()}.log"
        start = len(trace.read_text(encoding="utf-8").splitlines()) if trace.exists() else 0
        base, entry = 0x30000000, 0x30000020
        with closing(Uc(UC_ARCH_X86, UC_MODE_32)) as uc:
            uc.mem_map(base, 0x1000)
            uc.mem_write(base, b"\xea" + struct.pack("<IH", entry, 0x33))
            code = (bytes.fromhex("48 83 ec 20 48 b8") + struct.pack("<Q", target)
                    + bytes.fromhex("ff d0 48 83 c4 20 90"))
            uc.mem_write(entry, code)
            uc.emu_start(base, entry + len(code))
            self.assertIn(uc.reg_read(x86.UC_X86_REG_EAX), (0, 0x40000024))
            lines = trace.read_text(encoding="utf-8").splitlines()[start:]
            matching = [line.split("] ", 1)[1] for line in lines if "NtYieldExecution" in line]
            self.assertEqual(matching, ["NtYieldExecution"])

    # 覆盖 AMD64 普通调用读写高地址实参并返回实际结果。
    def test_actual_nt_return_with_high_address_arguments(self):
        self.exercise_nt_process_call(direct=False)

    # 覆盖受监控的 AMD64 直接系统调用使用指令 ABI。
    def test_monitored_native_syscall_uses_instruction_abi(self):
        self.exercise_nt_process_call(direct=True)

    # 运行 AMD64 进程信息查询，观察高地址实参、结果及日志。
    # direct 选择服务号入口或真实函数地址入口。
    def exercise_nt_process_call(self, direct):
        target = native_ntdll_address("NtQueryInformationProcess")
        low, high = 0x30000000, 0x241000000
        entry64, finished, gdt = low + 0x20, low + 0x100, low + 0x200
        compat, amd64 = 0x23, 0x33

        # 拼接携带 64 位地址立即数的指令。
        # opcode 为十六进制指令前缀，address 为立即数地址值。
        def immediate(opcode, address):
            return bytes.fromhex(opcode) + struct.pack("<Q", address)

        kernel32 = ctypes.windll.kernel32
        process_id = kernel32.GetCurrentProcessId()
        trace = Path("trace") / f"{process_id}-{kernel32.GetCurrentThreadId()}.log"
        start = len(trace.read_text(encoding="utf-8").splitlines()) if trace.exists() else 0
        with closing(Uc(UC_ARCH_X86, UC_MODE_32)) as uc:
            uc.mem_map(low, 0x1000)
            uc.mem_map(high, 0x1000, UC_PROT_READ | UC_PROT_WRITE)
            descriptors = bytearray(7 * 8)
            struct.pack_into("<Q", descriptors, compat & ~7, 0x00CFFB000000FFFF)
            struct.pack_into("<Q", descriptors, amd64 & ~7, 0x00AFFB000000FFFF)
            uc.mem_write(gdt, bytes(descriptors))
            uc.reg_write(x86.UC_X86_REG_GDTR, (0, gdt, len(descriptors) - 1, 0))
            uc.reg_write(x86.UC_X86_REG_CS, compat)
            uc.mem_write(low, b"\xea" + struct.pack("<IH", entry64, amd64))

            if direct:
                stub = uc.mem_read(target, 8)
                self.assertEqual(stub[:4], bytes.fromhex("4c 8b d1 b8"))
                setup = bytes.fromhex("49 83 ca ff 31 c9")        # R10 = current process, RCX is unused.
                stack_slot = bytes.fromhex("48 89 44 24 28")
                invoke = bytes(stub[3:]) + bytes.fromhex("0f 05")
            else:
                setup = bytes.fromhex("48 83 c9 ff")              # RCX = current process.
                stack_slot = bytes.fromhex("48 89 44 24 20")
                invoke = immediate("48 b8", target) + bytes.fromhex("ff d0")
            call = (
                bytes.fromhex("48 83 ec 30")                       # Shadow space plus two stack slots.
                + setup + bytes.fromhex("31 d2")                   # ProcessBasicInformation.
                + immediate("49 b8", high)                         # R8 = 48-byte process information.
                + bytes.fromhex("41 b9 30 00 00 00")                # R9 = output capacity.
                + immediate("48 b8", high + 48) + stack_slot       # Fifth argument = return length.
                + invoke
            )
            return_pc = entry64 + len(call)
            uc.mem_write(entry64, call + bytes.fromhex("48 83 c4 30 48 ff 2d 00 00 00 00")
                         + struct.pack("<QH", finished, compat))
            uc.mem_write(finished, b"\x90\x90")
            returned = []

            # 在 AMD64 真实返回地址记录 RAX。
            # engine 和 address 为当前实例及指令地址，_size 和 _data 为未使用的指令字节数及用户数据。
            def observe_return(engine, address, _size, _data):
                if address == return_pc:
                    returned.append(engine.reg_read(x86.UC_X86_REG_RAX))

            uc.hook_add(UC_HOOK_CODE, observe_return)
            uc.emu_start(low, finished + 1)
            self.assertEqual(returned, [0])
            self.assertEqual(struct.unpack("<Q", uc.mem_read(high + 32, 8))[0], process_id)
            self.assertEqual(struct.unpack("<I", uc.mem_read(high + 48, 4))[0], 48)
            lines = trace.read_text(encoding="utf-8").splitlines()[start:]
            matching = [line for line in lines if "NtQueryInformationProcess(" in line]
            self.assertEqual(len(matching), 1, lines)
            self.assertIn(f"0x{high:x}", matching[0])
            self.assertTrue(matching[0].endswith(", 0x30) 返回=0x00000000"), matching[0])

    # 覆盖未监控的 AMD64 直接系统调用返回原高地址续行。
    def test_unmonitored_native_syscall_resumes_at_original_high_address(self):
        # Compare the two fixed limits against the actual system API in this process.
        ulong = ctypes.c_ulong
        query = ctypes.windll.ntdll.NtQueryTimerResolution
        query.argtypes = (ctypes.POINTER(ulong),) * 3
        expected = (ulong(), ulong(), ulong())
        self.assertEqual(query(*(ctypes.byref(value) for value in expected)), 0)

        target = native_ntdll_address("NtQueryTimerResolution")
        low, high = 0x30000000, 0x241000000
        buffer = high + 0x200
        amd64_entry = low + 0x20
        with closing(Uc(UC_ARCH_X86, UC_MODE_32)) as uc:
            uc.mem_map(low, 0x1000)
            uc.mem_map(high, 0x1000)
            stub = uc.mem_read(target, 8)
            self.assertEqual(stub[:4], bytes.fromhex("4c 8b d1 b8"))
            uc.mem_write(low, b"\xea" + struct.pack("<IH", amd64_entry, 0x33))
            uc.mem_write(amd64_entry, b"\x48\xb8" + struct.pack("<Q", high) + b"\xff\xe0")
            code = (b"\x49\xba" + struct.pack("<Q", buffer)
                    + b"\x48\xba" + struct.pack("<Q", buffer + 4)
                    + b"\x49\xb8" + struct.pack("<Q", buffer + 8)
                    + stub[3:] + b"\x0f\x05")
            next_pc = high + len(code)
            uc.mem_write(high, bytes(code) + b"\x90")
            sp = uc.reg_read(x86.UC_X86_REG_RSP)
            uc.emu_start(low, next_pc + 1)

            self.assertEqual(uc.reg_read(x86.UC_X86_REG_RIP), next_pc + 1)
            self.assertEqual(uc.reg_read(x86.UC_X86_REG_RCX), next_pc)
            self.assertEqual(uc.reg_read(x86.UC_X86_REG_RSP), sp)
            self.assertEqual(uc.reg_read(x86.UC_X86_REG_EAX), 0)
            minimum, maximum, current = struct.unpack("<3I", uc.mem_read(buffer, 12))
            self.assertEqual((minimum, maximum), (expected[0].value, expected[1].value))
            self.assertGreater(current, 0)

    # 覆盖原生系统查询以 AMD64 结构体布局写出拓扑记录。
    def test_native_system_query_writes_amd64_topology_records(self):
        target = native_ntdll_address("NtQuerySystemInformation")
        low, high = 0x30000000, 0x241000000
        entry = low + 0x20
        returned_length = high + 0x1000
        with closing(Uc(UC_ARCH_X86, UC_MODE_32)) as uc:
            uc.mem_map(low, 0x1000)
            uc.mem_map(high, 0x2000, UC_PROT_READ | UC_PROT_WRITE)
            uc.mem_write(low, b"\xea" + struct.pack("<IH", entry, 0x33))
            code = (
                bytes.fromhex("48 83 ec 20 b9 49 00 00 00")  # SystemLogicalProcessorInformation
                + b"\x48\xba" + struct.pack("<Q", high)
                + bytes.fromhex("41 b8 00 10 00 00")
                + b"\x49\xb9" + struct.pack("<Q", returned_length)
                + b"\x48\xb8" + struct.pack("<Q", target) + b"\xff\xd0"
                + bytes.fromhex("48 83 c4 20 90")
            )
            uc.mem_write(entry, code)
            uc.emu_start(low, entry + len(code))

            self.assertEqual(uc.reg_read(x86.UC_X86_REG_EAX), 0)
            length, = struct.unpack("<I", uc.mem_read(returned_length, 4))
            # SYSTEM_LOGICAL_PROCESSOR_INFORMATION uses an eight-byte mask and a
            # 16-byte union in the AMD64 ABI. Compare masks with the fixed 8P+8E profile.
            records = list(struct.iter_unpack("<QI4x16x", uc.mem_read(high, length)))
            core_masks = [mask for mask, relation in records if relation == 0]
            self.assertEqual(core_masks, [3 << (2 * i) for i in range(8)]
                             + [1 << (16 + i) for i in range(8)])

    # 覆盖 AMD64 原生时间查询和等待共用时间视图。
    def test_native_nt_time_calls_share_the_virtual_clock(self):
        query_time = native_ntdll_address("NtQuerySystemTime")
        delay = native_ntdll_address("NtDelayExecution")
        kernel32 = ctypes.windll.kernel32
        trace = Path("trace") / f"{kernel32.GetCurrentProcessId()}-{kernel32.GetCurrentThreadId()}.log"
        start = len(trace.read_text(encoding="utf-8").splitlines()) if trace.exists() else 0
        low, high = 0x30000000, 0x241000000
        entry = low + 0x20
        delay_ticks = 10_000_000

        # 生成通过 RAX 间接调用真实目标的 AMD64 指令。
        # target 为目标函数的 64 位地址。
        def ordinary_call(target):
            return b"\x48\xb8" + struct.pack("<Q", target) + b"\xff\xd0"

        with closing(Uc(UC_ARCH_X86, UC_MODE_32)) as uc:
            uc.mem_map(low, 0x1000)
            uc.mem_map(high, 0x1000, UC_PROT_READ | UC_PROT_WRITE)
            uc.mem_write(low, b"\xea" + struct.pack("<IH", entry, 0x33))
            uc.mem_write(high + 8, struct.pack("<q", -delay_ticks))
            code = (
                bytes.fromhex("48 83 ec 20")
                + b"\x48\xb9" + struct.pack("<Q", high) + ordinary_call(query_time)
                + b"\x31\xc9\x48\xba" + struct.pack("<Q", high + 8) + ordinary_call(delay)
                + b"\x48\xb9" + struct.pack("<Q", high + 16) + ordinary_call(query_time)
                + bytes.fromhex("48 83 c4 20 90")
            )
            uc.mem_write(entry, code)
            uc.emu_start(low, entry + len(code))

            self.assertEqual(uc.reg_read(x86.UC_X86_REG_EAX), 0)
            before, _, after = struct.unpack("<qqq", uc.mem_read(high, 24))
            self.assertGreater(before, 0)
            self.assertGreaterEqual(after - before, delay_ticks)
            self.assertTrue(any("NtDelayExecution 延时改写" in line
                                for line in trace.read_text(encoding="utf-8").splitlines()[start:]))


if __name__ == "__main__":
    unittest.main()
