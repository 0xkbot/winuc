"""Exercise x86 and AMD64 memory handlers through a PE32 guest."""

import ctypes
import struct
import sys
import unittest
from contextlib import closing

from unicorn import Uc, UC_ARCH_X86, UC_MODE_32, UC_PROT_ALL, UC_PROT_EXEC, UC_PROT_READ, UC_PROT_WRITE
from unicorn import UC_ERR_OK, UC_ERR_READ_PROT
from unicorn import x86_const as x86

from test_wow64_nt_observation import native_ntdll_address


@unittest.skipUnless(struct.calcsize("P") == 4, "requires Windows PE32 on AMD64")
class TestWow64NTMemory(unittest.TestCase):
    # 覆盖 x86 GUEST 的查询与改权跨越现有受管 region 边界。
    def test_x86_protect_and_query_walk_region_boundaries(self):
        kernel32 = ctypes.windll.kernel32
        kernel32.VirtualAlloc.argtypes = (ctypes.c_void_p, ctypes.c_size_t, ctypes.c_uint32, ctypes.c_uint32)
        kernel32.VirtualAlloc.restype = ctypes.c_void_p
        kernel32.VirtualFree.argtypes = (ctypes.c_void_p, ctypes.c_size_t, ctypes.c_uint32)
        kernel32.VirtualQuery.argtypes = (ctypes.c_void_p, ctypes.c_void_p, ctypes.c_size_t)
        kernel32.VirtualQuery.restype = ctypes.c_size_t
        query_address = ctypes.cast(kernel32.VirtualQuery, ctypes.c_void_p).value
        protect_address = ctypes.cast(kernel32.VirtualProtect, ctypes.c_void_p).value
        page, code, data = 0x1000, 0x30000000, 0x30000800
        read_write, execute_read_write = 0x04, 0x40
        layout = struct.Struct("<7I")

        with closing(Uc(UC_ARCH_X86, UC_MODE_32)) as uc:
            uc.mem_map(code, page)
            # This raw guest enters native x86 calls without a normal Windows entry frame.
            uc.mem_write(code, b"\xdb\xe3\x90")  # FNINIT
            uc.emu_start(code, code + 3)

            # 构造 x86 调用、运行并读取 EAX。
            # address 为函数真实地址，arguments 为按调用顺序提供的整数或指针值。
            def call(address, *arguments):
                frame = b"".join(b"\x68" + struct.pack("<I", arg) for arg in reversed(arguments))
                frame += b"\xb8" + struct.pack("<I", address) + b"\xff\xd0\x90"
                uc.mem_write(code, frame)
                uc.emu_start(code, code + len(frame))
                return uc.reg_read(x86.UC_X86_REG_EAX)

            # 经 x86 GUEST 查询范围长度、当前权限和初始权限。
            # address 为查询起点。
            def guest_query(address):
                self.assertEqual(call(query_address, address, data, layout.size), layout.size)
                _, _, initial, size, _, protect, _ = layout.unpack(uc.mem_read(data, layout.size))
                return size, protect, initial

            # 经 x86 GUEST 更新页权限并返回旧权限。
            # address 和 size 给出范围，protect 为新 Windows 页保护值。
            def guest_protect(address, size, protect):
                self.assertEqual(call(protect_address, address, size, protect, data), 1)
                return struct.unpack("<I", uc.mem_read(data, 4))[0]

            # 从 HOST 查询 Windows 返回的长度和权限字段。
            # address 为查询起点。
            def host_query(address):
                info = ctypes.create_string_buffer(layout.size)
                self.assertEqual(kernel32.VirtualQuery(address, info, layout.size), layout.size)
                _, _, initial, size, _, protect, _ = layout.unpack(info.raw)
                return size, protect, initial

            size = 0x10000
            base = kernel32.VirtualAlloc(None, size, 0x3000, read_write)
            if not base:
                raise ctypes.WinError()
            try:
                tail = base + size - page
                uc.mem_protect(tail, page, UC_PROT_ALL)
                self.assertEqual(host_query(base), (size, read_write, read_write))
                self.assertEqual(guest_query(base), (size - page, read_write, read_write))
                self.assertEqual(guest_query(tail), (page, execute_read_write, execute_read_write))

                self.assertEqual(guest_protect(base, size, execute_read_write), read_write)
                self.assertEqual(host_query(base), (size, read_write, read_write))
                self.assertEqual(guest_query(base), (size, execute_read_write, execute_read_write))
                self.assertEqual(guest_protect(base, size, read_write), execute_read_write)
                self.assertEqual(guest_query(base), (size, read_write, execute_read_write))
                # Release through the guest so the completed release removes its region.
                release = ctypes.cast(kernel32.VirtualFree, ctypes.c_void_p).value
                self.assertEqual(call(release, base, 0, 0x8000), 1)
                base = None
            finally:
                if base:
                    kernel32.VirtualFree(base, 0, 0x8000)

            base = 0x32000000
            uc.mem_map(base, page, UC_PROT_READ | UC_PROT_WRITE)
            uc.mem_map(base + page, page, UC_PROT_ALL)
            self.assertEqual(guest_protect(base, 2 * page, execute_read_write), read_write)
            self.assertEqual(host_query(base), (2 * page, read_write, 0x01))
            self.assertEqual(guest_query(base), (page, execute_read_write, 0x01))
            self.assertEqual(guest_query(base + page), (page, execute_read_write, 0x10))

    # 覆盖 AMD64 原生分配更新低地址 region 并保留实际 NX。
    def test_native_allocation_updates_x86_region_and_preserves_native_nx(self):
        self.exercise_allocation(0x33000000, direct=False)

    # 覆盖 AMD64 直接分配服务登记高地址 region。
    def test_native_syscall_registers_high_allocation(self):
        self.exercise_allocation(0x243000000, direct=True)

    # 覆盖请求仅执行保护的分配仍可由 GUEST 执行。
    def test_execute_only_allocation_remains_executable(self):
        self.exercise_allocation(0x34000000, direct=False, protection=0x10)
        self.exercise_allocation(0x244000000, direct=True, protection=0x10)

    # 覆盖 AMD64 普通调用和直接系统调用跨 region 查询与改权。
    def test_amd64_protect_and_query_walk_region_boundaries(self):
        for direct in (False, True):
            with self.subTest(direct=direct):
                self.exercise_protect_and_query(direct)

    # 覆盖 AMD64 改权后原生映像页保留 HOST 执行权限。
    def test_amd64_protect_retains_host_execute_on_image_page(self):
        import msvcrt

        kernel32 = ctypes.windll.kernel32
        kernel32.CreateFileMappingW.argtypes = (ctypes.c_void_p, ctypes.c_void_p, ctypes.c_uint32,
                                                 ctypes.c_uint32, ctypes.c_uint32, ctypes.c_wchar_p)
        kernel32.CreateFileMappingW.restype = ctypes.c_void_p
        kernel32.MapViewOfFile.argtypes = (ctypes.c_void_p, ctypes.c_uint32, ctypes.c_uint32,
                                           ctypes.c_uint32, ctypes.c_size_t)
        kernel32.MapViewOfFile.restype = ctypes.c_void_p
        kernel32.CloseHandle.argtypes = (ctypes.c_void_p,)
        kernel32.UnmapViewOfFile.argtypes = (ctypes.c_void_p,)
        kernel32.VirtualQuery.argtypes = (ctypes.c_void_p, ctypes.c_void_p, ctypes.c_size_t)
        kernel32.VirtualQuery.restype = ctypes.c_size_t

        with open(sys.executable, "rb") as image:
            mapping = kernel32.CreateFileMappingW(msvcrt.get_osfhandle(image.fileno()), None,
                                                   0x01000002, 0, 0, None)  # SEC_IMAGE | PAGE_READONLY
            if not mapping:
                raise ctypes.WinError()
            try:
                base = kernel32.MapViewOfFile(mapping, 4, 0, 0, 0)  # FILE_MAP_READ
                if not base:
                    raise ctypes.WinError()
            finally:
                kernel32.CloseHandle(mapping)

        try:
            info = (ctypes.c_uint32 * 7)()
            address = base
            while True:
                self.assertEqual(kernel32.VirtualQuery(address, info, ctypes.sizeof(info)), ctypes.sizeof(info))
                self.assertEqual(info[1], base)
                self.assertEqual(info[6], 0x1000000)  # MEM_IMAGE
                protection = info[5]
                if protection & 0xf0:
                    break
                address = info[0] + info[3]

            with closing(Uc(UC_ARCH_X86, UC_MODE_32)) as uc:
                call = self.native_caller(uc, direct=False)
                data, page, current = 0x30000800, 0x1000, 0xffffffffffffffff
                uc.mem_write(data, struct.pack("<QQ", address, page))
                protect = native_ntdll_address("NtProtectVirtualMemory")
                call(protect, (current, data, data + 8, protection, data + 16))
                self.assertEqual(struct.unpack("<QQI", uc.mem_read(data, 20)),
                                 (address, page, protection))
                self.assertEqual(kernel32.VirtualQuery(address, info, ctypes.sizeof(info)), ctypes.sizeof(info))
                self.assertEqual(info[5], protection)
                self.assertTrue(any(start <= address <= end and perms & UC_PROT_EXEC
                                    for start, end, perms in uc.mem_regions()))
                unmap = native_ntdll_address("NtUnmapViewOfSection")
                call(unmap, (current, base))
                base = None
        finally:
            if base:
                kernel32.UnmapViewOfFile(base)

    # 准备跨入 AMD64 的 GUEST 调用器并返回调用闭包。
    # uc 为受管实例，direct 决定执行直接系统调用还是普通函数调用。
    def native_caller(self, uc, direct):
        code, entry = 0x30000000, 0x30000020
        uc.mem_map(code, 0x1000)
        uc.mem_write(code, b"\xea" + struct.pack("<IH", entry, 0x33))
        start = code

        # 按选定 AMD64 ABI 安排调用并断言操作成功。
        # target 为原生函数地址，args 按声明顺序提供实参。
        def call(target, args):
            nonlocal start
            # Six AMD64 arguments fit in the register positions and two stack slots.
            frame = b"\x48\x83\xec\x40"
            registers = [b"\x49\xba" if direct else b"\x48\xb9", b"\x48\xba",
                         b"\x49\xb8", b"\x49\xb9"]
            for opcode, arg in zip(registers, args):
                frame += opcode + struct.pack("<Q", arg)
            for index, arg in enumerate(args[4:]):
                displacement = (0x28 if direct else 0x20) + index * 8
                frame += b"\x48\xb8" + struct.pack("<Q", arg)
                frame += b"\x48\x89\x44\x24" + bytes([displacement])
            if direct:
                stub = uc.mem_read(target, 8)
                self.assertEqual(stub[:4], bytes.fromhex("4c 8b d1 b8"))
                frame += stub[3:] + b"\x0f\x05"
            else:
                frame += b"\x48\xb8" + struct.pack("<Q", target) + b"\xff\xd0"
            frame += b"\x48\x83\xc4\x40\x90"
            uc.mem_write(entry, frame)
            uc.emu_start(start, entry + len(frame))
            start = entry
            self.assertEqual(uc.reg_read(x86.UC_X86_REG_EAX), 0)

        return call

    # 运行 AMD64 region 查询和改权的共同测试。
    # direct 选择直接系统调用或普通函数调用。
    def exercise_protect_and_query(self, direct):
        kernel32 = ctypes.windll.kernel32
        kernel32.VirtualAlloc.argtypes = (ctypes.c_void_p, ctypes.c_size_t, ctypes.c_uint32, ctypes.c_uint32)
        kernel32.VirtualAlloc.restype = ctypes.c_void_p
        kernel32.VirtualFree.argtypes = (ctypes.c_void_p, ctypes.c_size_t, ctypes.c_uint32)
        kernel32.VirtualQuery.argtypes = (ctypes.c_void_p, ctypes.c_void_p, ctypes.c_size_t)
        kernel32.VirtualQuery.restype = ctypes.c_size_t
        query = native_ntdll_address("NtQueryVirtualMemory")
        protect = native_ntdll_address("NtProtectVirtualMemory")
        release = native_ntdll_address("NtFreeVirtualMemory")
        page, data = 0x1000, 0x30000800
        current = 0xffffffffffffffff
        read_write, execute_read_write = 0x04, 0x40
        layout = struct.Struct("<QQI4xQIII4x")

        with closing(Uc(UC_ARCH_X86, UC_MODE_32)) as uc:
            call = self.native_caller(uc, direct)

            # 经 AMD64 GUEST 查询范围长度、当前权限和初始权限。
            # address 为查询起点。
            def guest_query(address):
                call(query, (current, address, 0, data, layout.size, 0))
                _, _, initial, size, _, protection, _ = layout.unpack(uc.mem_read(data, layout.size))
                return size, protection, initial

            # 经 AMD64 GUEST 更新权限，断言范围并返回旧权限。
            # address 和 size 给出范围，protection 为新 Windows 页保护值。
            def guest_protect(address, size, protection):
                uc.mem_write(data, struct.pack("<QQ", address, size))
                call(protect, (current, data, data + 8, protection, data + 16))
                base, span, previous = struct.unpack("<QQI", uc.mem_read(data, 20))
                self.assertEqual((base, span), (address, size))
                return previous

            # 从 x86 HOST 查询 Windows 返回的长度和权限字段。
            # address 为查询起点。
            def host_query(address):
                info = (ctypes.c_uint32 * 7)()
                self.assertEqual(kernel32.VirtualQuery(address, info, ctypes.sizeof(info)), ctypes.sizeof(info))
                return info[3], info[5], info[2]

            size = 0x10000
            base = kernel32.VirtualAlloc(None, size, 0x3000, read_write)
            if not base:
                raise ctypes.WinError()
            try:
                tail = base + size - page
                uc.mem_protect(tail, page, UC_PROT_ALL)
                self.assertEqual(host_query(base), (size, read_write, read_write))
                self.assertEqual(guest_query(base), (size - page, read_write, read_write))
                self.assertEqual(guest_query(tail), (page, execute_read_write, execute_read_write))

                self.assertEqual(guest_protect(base, size, execute_read_write), read_write)
                self.assertEqual(host_query(base), (size, read_write, read_write))
                self.assertEqual(guest_query(base), (size, execute_read_write, execute_read_write))
                self.assertEqual(guest_protect(base, size, read_write), execute_read_write)
                self.assertEqual(guest_query(base), (size, read_write, execute_read_write))
                uc.mem_write(data, struct.pack("<QQ", base, 0))
                call(release, (current, data, data + 8, 0x8000))
                base = None
            finally:
                if base:
                    kernel32.VirtualFree(base, 0, 0x8000)

            for base in (0x32000000, 0x243000000):
                uc.mem_map(base, page, UC_PROT_READ | UC_PROT_WRITE)
                uc.mem_map(base + page, page, UC_PROT_ALL)
                self.assertEqual(guest_protect(base, 2 * page, execute_read_write), read_write)
                self.assertEqual(guest_query(base), (page, execute_read_write, 0x01))
                self.assertEqual(guest_query(base + page), (page, execute_read_write, 0x10))
                self.assertEqual(guest_protect(base, 2 * page, read_write), execute_read_write)
                self.assertEqual(guest_query(base + page), (page, read_write, 0x10))

    # 覆盖不同地址和权限下的 AMD64 分配、查询及释放。
    # requested 为期望基址，direct 选择调用 ABI，protection 为 Windows 页保护值。
    def exercise_allocation(self, requested, direct, protection=0x40):
        data = 0x30000800
        address, size, information = data, data + 8, data + 0x10
        allocate = native_ntdll_address("NtAllocateVirtualMemory")
        query = native_ntdll_address("NtQueryVirtualMemory")
        release = native_ntdll_address("NtFreeVirtualMemory")

        with closing(Uc(UC_ARCH_X86, UC_MODE_32)) as uc:
            call = self.native_caller(uc, direct)
            uc.mem_write(data, struct.pack("<QQ", requested, 0x1000))

            current = 0xffffffffffffffff
            call(allocate, (current, address, 0, size, 0x3000, protection))
            actual, span = struct.unpack("<QQ", uc.mem_read(data, 16))
            self.assertEqual((actual, span), (requested, 0x1000))
            try:
                permissions = UC_PROT_EXEC if protection == 0x10 else UC_PROT_ALL
                registered = (actual, actual + span - 1, permissions)
                self.assertIn(registered, list(uc.mem_regions()))
                uc.reg_write(x86.UC_X86_REG_CS, 0x23)
                visible_in_x86 = registered in list(uc.mem_regions())
                uc.reg_write(x86.UC_X86_REG_CS, 0x33)
                self.assertEqual(visible_in_x86, actual < 0x100000000)
                # Original system metadata fetched from GUEST exposes the requested X view.
                call(query, (current, actual, 0, information, 48, 0))
                _, alloc, initial_protect, length, state, protect, _ = struct.unpack(
                    "<QQI4xQIII4x", uc.mem_read(information, 48))
                self.assertEqual((alloc, initial_protect, length, state, protect),
                                 (actual, protection, span, 0x1000, protection))
                if actual < 0x100000000:
                    native_info = (ctypes.c_uint32 * 7)()
                    native_query = ctypes.windll.kernel32.VirtualQuery
                    native_query.argtypes = (ctypes.c_void_p, ctypes.c_void_p, ctypes.c_size_t)
                    native_query.restype = ctypes.c_size_t
                    queried = native_query(actual, native_info, ctypes.sizeof(native_info))
                    self.assertEqual(queried, ctypes.sizeof(native_info))
                    self.assertEqual(native_info[5], 0x02 if protection == 0x10 else 0x04)
                if protection == 0x10:
                    from unicorn.unicorn_py3.unicorn import uclib

                    read = uclib.uc_vmem_read
                    read.argtypes = (ctypes.c_void_p, ctypes.c_uint64, ctypes.c_int, ctypes.c_void_p, ctypes.c_size_t)
                    read.restype = ctypes.c_int
                    code = b"\xb8\x2a\x00\x00\x00\x90"  # MOV EAX, 42; NOP
                    uc.mem_write(actual, code)
                    output = ctypes.create_string_buffer(len(code))
                    self.assertEqual(read(uc._uch, actual, UC_PROT_READ, output, len(code)), UC_ERR_READ_PROT)
                    self.assertEqual(read(uc._uch, actual, UC_PROT_EXEC, output, len(code)), UC_ERR_OK)
                    self.assertEqual(output.raw, code)
                    uc.emu_start(actual, actual + len(code))
                    self.assertEqual(uc.reg_read(x86.UC_X86_REG_EAX), 42)

                    replace = native_ntdll_address("NtProtectVirtualMemory")
                    call(replace, (current, address, size, 0x04, information))
                    self.assertEqual(struct.unpack("<I", uc.mem_read(information, 4))[0], protection)
            finally:
                uc.mem_write(size, struct.pack("<Q", 0))
                call(release, (current, address, size, 0x8000))
            self.assertFalse(any(start <= actual <= end for start, end, _ in uc.mem_regions()))


if __name__ == "__main__":
    unittest.main()
