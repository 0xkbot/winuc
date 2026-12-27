"""Emulation faults delivered through the system dispatcher in the guest ABI."""

import ctypes
import runpy
import struct
import subprocess
import sys
import unittest
from contextlib import closing
from pathlib import Path

from unicorn import Uc, UC_ARCH_X86, UC_HOOK_CODE, UC_MODE_32, UC_MODE_64, UC_PROT_EXEC, UC_PROT_READ, UC_PROT_WRITE
from unicorn import x86_const as x86


BASE = 0x30000000
HIGH = 0x241000000
PAGE = 0x1000
DIVIDE_BY_ZERO = bytes.fromhex("31 c9 31 d2 b8 01 00 00 00 48 f7 f1")
DIVIDE_BY_ZERO_X86 = bytes.fromhex("31 c9 31 d2 b8 01 00 00 00 f7 f1")


# 在隔离 Python 进程中加载当前模块并执行探针。
# expression 为在 probes 命名空间执行的代码；返回包含退出状态和输出的进程结果。
def run_probe(expression):
    probe = ("import runpy, sys\n"
             f"sys.path[:] = {sys.path!r}\n"
             f"probes = runpy.run_path({__file__!r})\n"
             f"{expression}\n")
    return subprocess.run([sys.executable, "-B", "-c", probe], capture_output=True)


# 为 PE32 受管测试安装代码段和远跳入口，返回 AMD64 入口地址。
# uc 为待建立映射及代码段的实例。
def install_sample_entry(uc):
    entry64, gdt = BASE + 0x20, BASE + 0x100
    compat, amd64 = 0x23, 0x33
    uc.mem_map(BASE, PAGE)
    descriptors = bytearray(7 * 8)
    struct.pack_into("<Q", descriptors, compat & ~7, 0x00CFFB000000FFFF)
    struct.pack_into("<Q", descriptors, amd64 & ~7, 0x00AFFB000000FFFF)
    uc.mem_write(gdt, bytes(descriptors))
    uc.reg_write(x86.UC_X86_REG_GDTR, (0, gdt, len(descriptors) - 1, 0))
    uc.reg_write(x86.UC_X86_REG_CS, compat)
    uc.mem_write(BASE, b"\xea" + struct.pack("<IH", entry64, amd64))
    return entry64


# 从 AMD64 GUEST 高地址触发一项未处理的测试故障。
# fetch_fault 为真时触发不可执行页取指故障，为假时执行除零指令。
def run_fault(fetch_fault):
    ctypes.windll.kernel32.SetErrorMode(0x0002)  # SEM_NOGPFAULTERRORBOX
    with closing(Uc(UC_ARCH_X86, UC_MODE_32)) as uc:
        entry64 = install_sample_entry(uc)
        uc.mem_write(entry64, b"\x49\xb9" + struct.pack("<Q", HIGH) + b"\x41\xff\xe1")
        perms = UC_PROT_READ | UC_PROT_WRITE
        if not fetch_fault:
            perms |= UC_PROT_EXEC
        uc.mem_map(HIGH, PAGE, perms)
        uc.mem_write(HIGH, b"\x90" if fetch_fault else DIVIDE_BY_ZERO)
        uc.emu_start(BASE, HIGH + PAGE)


# 生成记录 AMD64 除零现场并写入除数后重试的处理器指令。
# output 为写入异常地址及 RIP 的 GUEST 地址。
def divide_fault_handler(output):
    # AMD64 EXCEPTION_POINTERS: copy ExceptionRecord->ExceptionAddress and ContextRecord->Rip.
    handle = (bytes.fromhex("48 8b 51 08 49 b8") + struct.pack("<Q", output)
              + bytes.fromhex("4c 8b 48 10 4d 89 08 4c 8b 8a f8 00 00 00 4d 89 48 08")
              # Supply the divisor in ContextRecord->Rcx and request retry at the original RIP.
              + bytes.fromhex("48 c7 82 80 00 00 00 01 00 00 00 b8 ff ff ff ff c3"))
    return (bytes.fromhex("48 8b 01 81 38 94 00 00 c0 75") + bytes([len(handle)])
            + handle + bytes.fromhex("31 c0 c3"))


# 生成记录实际 guard 页访问地址及命中次数的处理器指令。
# output 为两个结果字段的 GUEST 起始地址。
def guard_fault_handler(output):
    # Observe the actual guard address, then let Windows resume the access.
    handle = (bytes.fromhex("48 8b 42 28 49 b8") + struct.pack("<Q", output)
              + bytes.fromhex("49 89 00 49 ff 40 08 b8 ff ff ff ff c3"))
    return (bytes.fromhex("48 8b 11 81 3a 01 00 00 80 75") + bytes([len(handle)])
            + handle + bytes.fromhex("31 c0 c3"))


# 生成记录 x86 除零现场并写入除数后重试的处理器指令。
# output 为写入异常地址及 EIP 的 GUEST 地址。
def divide_fault_handler_x86(output):
    # Copy ExceptionRecord->ExceptionAddress and ContextRecord->Eip into output.
    handle = (bytes.fromhex("8b 40 04 8b 51 0c 89 15") + struct.pack("<I", output)
              + bytes.fromhex("8b 90 b8 00 00 00 89 15") + struct.pack("<I", output + 4)
              # Supply the divisor in ContextRecord->Ecx and retry the faulting instruction.
              + bytes.fromhex("c7 80 ac 00 00 00 01 00 00 00 b8 ff ff ff ff c2 04 00"))
    return (bytes.fromhex("8b 44 24 04 8b 08 81 39 94 00 00 c0 75") + bytes([len(handle)])
            + handle + bytes.fromhex("31 c0 c2 04 00"))


# 生成记录访问违例字段并跳过测试访存指令的处理器代码。
# output 为结果缓冲的 GUEST 地址，amd64 选择 AMD64 或 x86 的系统现场格式。
def access_fault_handler(output, amd64):
    if amd64:
        # Save ExceptionAddress, Rip, Rsp and the two AV parameters.
        handle = (bytes.fromhex("48 8b 51 08 49 b8") + struct.pack("<Q", output)
                  + bytes.fromhex("4c 8b 48 10 4d 89 08"
                                  "4c 8b 8a f8 00 00 00 4d 89 48 08"
                                  "4c 8b 8a 98 00 00 00 4d 89 48 10"
                                  "4c 8b 48 20 4d 89 48 18"
                                  "4c 8b 48 28 4d 89 48 20"
                                  # Skip the two-byte access in the original guest code.
                                  "48 83 82 f8 00 00 00 02 b8 ff ff ff ff c3"))
        return (bytes.fromhex("48 8b 01 81 38 05 00 00 c0 75") + bytes([len(handle)])
                + handle + bytes.fromhex("31 c0 c3"))

    # Save the corresponding x86 fields.
    fields = ("8b 51 0c", "8b 90 b8 00 00 00", "8b 90 c4 00 00 00", "8b 51 14", "8b 51 18")
    handle = bytes.fromhex("8b 40 04")
    for index, load in enumerate(fields):
        handle += bytes.fromhex(load + " 89 15") + struct.pack("<I", output + index * 4)
    handle += bytes.fromhex("83 80 b8 00 00 00 02 b8 ff ff ff ff c2 04 00")
    return (bytes.fromhex("8b 44 24 04 8b 08 81 39 05 00 00 c0 75") + bytes([len(handle)])
            + handle + bytes.fromhex("31 c0 c2 04 00"))


# 运行本构建 ABI 的异常投递及处理场景。
# fast_fail 选择快速失败场景，access_fault 选择访问违例，其余路径使用除零。
def exercise_same_abi_handler(fast_fail=False, access_fault=False):
    amd64 = ctypes.sizeof(ctypes.c_void_p) == 8
    kernel32 = ctypes.windll.kernel32
    kernel32.SetErrorMode(0x0002)  # SEM_NOGPFAULTERRORBOX
    kernel32.VirtualAlloc.argtypes = (ctypes.c_void_p, ctypes.c_size_t, ctypes.c_ulong, ctypes.c_ulong)
    kernel32.VirtualAlloc.restype = ctypes.c_void_p
    kernel32.VirtualProtect.argtypes = (ctypes.c_void_p, ctypes.c_size_t, ctypes.c_ulong, ctypes.c_void_p)
    kernel32.FlushInstructionCache.argtypes = (ctypes.c_void_p, ctypes.c_void_p, ctypes.c_size_t)
    kernel32.AddVectoredExceptionHandler.argtypes = (ctypes.c_ulong, ctypes.c_void_p)
    kernel32.AddVectoredExceptionHandler.restype = ctypes.c_void_p
    kernel32.RemoveVectoredExceptionHandler.argtypes = (ctypes.c_void_p,)
    output = (ctypes.c_size_t * (5 if access_fault else 2))()
    if fast_fail:
        # A first-chance callback would tail-call ExitProcess and yield a distinct status.
        exit_process = ctypes.cast(kernel32.ExitProcess, ctypes.c_void_p).value
        if amd64:
            handler = bytes.fromhex("b9 11 00 00 00 48 b8") + struct.pack("<Q", exit_process) + b"\xff\xe0"
        else:
            handler = bytes.fromhex("c7 44 24 04 11 00 00 00 b8") + struct.pack("<I", exit_process) + b"\xff\xe0"
        code = bytes.fromhex("b9 07 00 00 00 cd 29")
    elif access_fault:
        handler = access_fault_handler(ctypes.addressof(output), amd64)
    else:
        make_handler = divide_fault_handler if amd64 else divide_fault_handler_x86
        handler = make_handler(ctypes.addressof(output))
        code = DIVIDE_BY_ZERO if amd64 else DIVIDE_BY_ZERO_X86
    native = kernel32.VirtualAlloc(None, PAGE, 0x3000, 0x04)
    assert native
    ctypes.memmove(native, handler, len(handler))
    old_protection = ctypes.c_ulong()
    assert kernel32.VirtualProtect(native, PAGE, 0x20, ctypes.byref(old_protection))
    assert kernel32.FlushInstructionCache(kernel32.GetCurrentProcess(), native, len(handler))

    with closing(Uc(UC_ARCH_X86, UC_MODE_64 if amd64 else UC_MODE_32)) as uc:
        registration = kernel32.AddVectoredExceptionHandler(0, native)
        assert registration
        try:
            uc.mem_map(BASE, PAGE)
            if access_fault:
                read_only = BASE + PAGE
                uc.mem_map(read_only, PAGE, UC_PROT_READ)
                stack_reg = x86.UC_X86_REG_RBX if amd64 else x86.UC_X86_REG_EBX
                save_stack = bytes.fromhex("48 89 e3" if amd64 else "89 e3")
                for address, write in ((0x50, False), (0x50, True), (read_only, True)):
                    operation = bytes.fromhex("89 01" if write else "8b 01")
                    code = save_stack + b"\xb9" + struct.pack("<I", address) + operation
                    uc.mem_write(BASE, code)
                    uc.emu_start(BASE, BASE + len(code))
                    fault_pc = BASE + len(code) - len(operation)
                    assert tuple(output) == (fault_pc, fault_pc, uc.reg_read(stack_reg), int(write), address)
                return
            uc.mem_write(BASE, code)
            uc.emu_start(BASE, BASE + len(code))
            assert not fast_fail, "fast-fail returned to the caller"
            fault_pc = BASE + len(code) - (3 if amd64 else 2)
            assert tuple(output) == (fault_pc, fault_pc)
            assert uc.reg_read(x86.UC_X86_REG_RAX if amd64 else x86.UC_X86_REG_EAX) == 1
        finally:
            kernel32.RemoveVectoredExceptionHandler(registration)


@unittest.skipUnless(sys.platform == "win32", "requires the Windows backend")
class TestNativeFault(unittest.TestCase):
    # 覆盖同位数访问违例交付原指令和 GUEST 现场。
    def test_same_abi_access_violation_preserves_guest_context(self):
        result = run_probe("probes['exercise_same_abi_handler'](access_fault=True)")
        self.assertEqual(result.returncode, 0, result.stderr.decode(errors="replace"))

    # 覆盖同位数处理器观察故障并修改现场后续行。
    def test_same_abi_handler_observes_fault_and_resumes(self):
        result = run_probe("probes['exercise_same_abi_handler']()")
        self.assertEqual(result.returncode, 0, result.stderr.decode(errors="replace"))

    # 覆盖快速失败跳过首轮处理器的系统分派。
    def test_same_abi_fast_fail_skips_first_chance_handlers(self):
        result = run_probe("probes['exercise_same_abi_handler'](fast_fail=True)")
        self.assertEqual(result.returncode, 0xc0000409, result.stderr.decode(errors="replace"))


@unittest.skipUnless(struct.calcsize("P") == 4, "requires the PE32 WoW64 backend")
class TestWow64NativeFault(unittest.TestCase):
    # 在子进程触发测试事件并断言退出状态。
    # expression 为待执行的探针代码，expected 为预期的 32 位退出状态。
    def assert_probe_status(self, expression, expected):
        result = run_probe(expression)
        self.assertEqual(result.returncode, expected, result.stderr.decode(errors="replace"))

    # 覆盖 AMD64 GUEST 除零故障沿系统分派终止。
    def test_divide_by_zero(self):
        self.assert_probe_status("probes['run_fault'](False)", 0xc0000094)

    # 覆盖 AMD64 GUEST 从不可执行页取指时的系统异常状态。
    def test_non_executable_page(self):
        self.assert_probe_status("probes['run_fault'](True)", 0xc0000005)

    # 覆盖 AMD64 原生处理器读取完整故障现场后 Uc 在原处续行。
    def test_native_handler_observes_full_fault_and_uc_resumes(self):
        self.assert_probe_status("probes['TestWow64NativeFault']().exercise_native_handler()", 0)

    # 覆盖 AMD64 高地址 guard 页读、写和 CAS 保留完整故障地址。
    def test_guarded_amd64_load_store_and_cas_keep_full_addresses(self):
        self.assert_probe_status("probes['TestWow64NativeFault']().exercise_guarded_accesses()", 0)

    # 运行高地址 guard 页测试，观察每次访问的位置及执行结果。
    def exercise_guarded_accesses(self):
        helpers = runpy.run_path(str(Path(__file__).with_name("test_wow64_nt_observation.py")))
        native_ntdll_address = helpers["native_ntdll_address"]

        kernel32 = ctypes.windll.kernel32
        kernel32.SetErrorMode(0x0002)  # SEM_NOGPFAULTERRORBOX
        kernel32.VirtualAlloc.argtypes = (ctypes.c_void_p, ctypes.c_size_t, ctypes.c_ulong, ctypes.c_ulong)
        kernel32.VirtualAlloc.restype = ctypes.c_void_p
        kernel32.VirtualProtect.argtypes = (ctypes.c_void_p, ctypes.c_size_t, ctypes.c_ulong, ctypes.c_void_p)
        kernel32.VirtualFree.argtypes = (ctypes.c_void_p, ctypes.c_size_t, ctypes.c_ulong)
        kernel32.FlushInstructionCache.argtypes = (ctypes.c_void_p, ctypes.c_void_p, ctypes.c_size_t)
        output = (ctypes.c_uint64 * 2)()
        native = kernel32.VirtualAlloc(None, PAGE, 0x3000, 0x04)
        self.assertTrue(native)
        try:
            handler = guard_fault_handler(ctypes.addressof(output))
            ctypes.memmove(native, handler, len(handler))
            old_protection = ctypes.c_ulong()
            self.assertTrue(kernel32.VirtualProtect(native, PAGE, 0x20, ctypes.byref(old_protection)))
            self.assertTrue(kernel32.FlushInstructionCache(ctypes.c_void_p(-1), native, len(handler)))

            with closing(Uc(UC_ARCH_X86, UC_MODE_32)) as uc:
                entry64 = install_sample_entry(uc)
                uc.mem_map(HIGH, 3 * PAGE, UC_PROT_READ | UC_PROT_WRITE)
                old, new = 0x1234567801020304, 0xfedcba9876543210
                uc.mem_write(HIGH, struct.pack("<Q", old))
                uc.mem_write(HIGH + 2 * PAGE, struct.pack("<Q", old))

                # 写入测试指令并运行到序列末尾。
                # code 为指令字节，start 为仿真开始地址。
                def execute(code, start=entry64):
                    uc.mem_write(entry64, code)
                    uc.emu_start(start, entry64 + len(code))
                    return uc.reg_read(x86.UC_X86_REG_RAX)

                # 写入并调用测试所需的 Windows 函数。
                # name 为导出名，arguments 为调用实参，start 为仿真开始地址。
                def call(name, arguments, start=entry64):
                    registers = (b"\x48\xb9", b"\x48\xba", b"\x49\xb8", b"\x49\xb9")
                    code = b"\x48\x83\xec\x30"  # AMD64 shadow space plus a fifth argument.
                    for opcode, value in zip(registers, arguments):
                        code += opcode + struct.pack("<Q", value)
                    if len(arguments) == 5:
                        code += b"\x48\xb8" + struct.pack("<Q", arguments[4])
                        code += b"\x48\x89\x44\x24\x20"
                    code += b"\x48\xb8" + struct.pack("<Q", native_ntdll_address(name))
                    return execute(code + bytes.fromhex("ff d0 48 83 c4 30"), start)

                cookie = call("RtlAddVectoredExceptionHandler", (0, native), BASE)
                self.assertTrue(cookie)
                try:
                    parameters = BASE + 0x200
                    uc.mem_write(parameters, struct.pack("<QQ", HIGH, 3 * PAGE))
                    self.assertEqual(call("NtProtectVirtualMemory",
                                          (0xffffffffffffffff, parameters, parameters + 8, 0x104,
                                           parameters + 16)), 0)
                    stack = uc.reg_read(x86.UC_X86_REG_RSP)
                    operations = (
                        (HIGH, bytes.fromhex("48 8b 02"), old),    # mov rax, [rdx]
                        (HIGH + PAGE, b"\x48\xb8" + struct.pack("<Q", new) + bytes.fromhex("48 89 02"), new),
                        (HIGH + 2 * PAGE, b"\x48\xb8" + struct.pack("<Q", old)
                         + b"\x48\xb9" + struct.pack("<Q", new) + bytes.fromhex("f0 48 0f b1 0a"), old),
                    )
                    for count, (address, operation, expected) in enumerate(operations, 1):
                        self.assertEqual(execute(b"\x48\xba" + struct.pack("<Q", address) + operation), expected)
                        self.assertEqual(tuple(output), (address, count))
                        self.assertEqual(uc.reg_read(x86.UC_X86_REG_RSP), stack)
                    self.assertEqual(uc.mem_read(HIGH + PAGE, 8), struct.pack("<Q", new))
                    self.assertEqual(uc.mem_read(HIGH + 2 * PAGE, 8), struct.pack("<Q", new))
                finally:
                    self.assertEqual(call("RtlRemoveVectoredExceptionHandler", (cookie,)), 1)
        finally:
            kernel32.VirtualFree(native, 0, 0x8000)

    # 运行跨 ABI 的 AMD64 原生异常处理和同一 Uc 续行场景。
    def exercise_native_handler(self):
        helpers = runpy.run_path(str(Path(__file__).with_name("test_wow64_nt_observation.py")))
        native_ntdll_address = helpers["native_ntdll_address"]
        add_handler = native_ntdll_address("RtlAddVectoredExceptionHandler")
        remove_handler = native_ntdll_address("RtlRemoveVectoredExceptionHandler")
        kernel32 = ctypes.windll.kernel32
        kernel32.SetErrorMode(0x0002)  # SEM_NOGPFAULTERRORBOX
        kernel32.VirtualAlloc.restype = ctypes.c_void_p
        kernel32.VirtualProtect.argtypes = (ctypes.c_void_p, ctypes.c_size_t, ctypes.c_ulong, ctypes.c_void_p)
        kernel32.FlushInstructionCache.argtypes = (ctypes.c_void_p, ctypes.c_void_p, ctypes.c_size_t)
        # Keep the handler and its writable output alive until the probe process exits.
        native = kernel32.VirtualAlloc(None, PAGE * 2, 0x3000, 0x04)
        self.assertTrue(native)
        output = native + PAGE
        handler = divide_fault_handler(output)
        ctypes.memmove(native, handler, len(handler))
        old_protection = ctypes.c_ulong()
        self.assertTrue(kernel32.VirtualProtect(native, PAGE, 0x20, ctypes.byref(old_protection)))
        self.assertTrue(kernel32.FlushInstructionCache(ctypes.c_void_p(-1), native, len(handler)))
        with closing(Uc(UC_ARCH_X86, UC_MODE_32)) as uc:
            entry64 = install_sample_entry(uc)
            uc.mem_map(HIGH, PAGE)
            register = (
                bytes.fromhex("48 83 ec 20 31 c9 48 ba") + struct.pack("<Q", native)
                + b"\x48\xb8" + struct.pack("<Q", add_handler) + bytes.fromhex("ff d0 49 89 c4")
                + b"\x49\xb9" + struct.pack("<Q", HIGH) + b"\x41\xff\xe1"
            )
            uc.mem_write(entry64, register)
            unregister = (bytes.fromhex("4c 89 e1 48 b8") + struct.pack("<Q", remove_handler)
                          + bytes.fromhex("ff d0 48 83 c4 20 90"))
            uc.mem_write(HIGH, DIVIDE_BY_ZERO + unregister)
            after_divide = HIGH + len(DIVIDE_BY_ZERO)
            continued = []

            # 记录原故障位置再入仿真时的现场。
            # engine 和 address 为当前实例及指令地址，_size 和 _data 是未使用的指令长度和用户数据。
            def observe_resume(engine, address, _size, _data):
                if address == after_divide:
                    self.assertIs(engine, uc)
                    continued.append(engine.reg_read(x86.UC_X86_REG_RAX))

            uc.hook_add(UC_HOOK_CODE, observe_resume)
            uc.emu_start(BASE, after_divide + len(unregister))
            fault_pc = after_divide - 3  # div rcx
            self.assertEqual(struct.unpack("<QQ", ctypes.string_at(output, 16)), (fault_pc, fault_pc))
            self.assertEqual(continued, [1])
            self.assertEqual(uc.reg_read(x86.UC_X86_REG_RAX), 1)  # VEH removal succeeded.


if __name__ == "__main__":
    unittest.main()
