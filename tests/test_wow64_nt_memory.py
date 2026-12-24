"""Exercise x86 and AMD64 memory handlers through a PE32 guest."""

import ctypes
import struct
import unittest
from contextlib import closing

from unicorn import Uc, UC_ARCH_X86, UC_MODE_32, UC_PROT_ALL, UC_PROT_READ, UC_PROT_WRITE
from unicorn import x86_const as x86

from test_wow64_nt_observation import native_ntdll_address


@unittest.skipUnless(struct.calcsize("P") == 4, "requires Windows PE32 on AMD64")
class TestWow64NTMemory(unittest.TestCase):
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

            def call(address, *arguments):
                frame = b"".join(b"\x68" + struct.pack("<I", arg) for arg in reversed(arguments))
                frame += b"\xb8" + struct.pack("<I", address) + b"\xff\xd0\x90"
                uc.mem_write(code, frame)
                uc.emu_start(code, code + len(frame))
                return uc.reg_read(x86.UC_X86_REG_EAX)

            def guest_query(address):
                self.assertEqual(call(query_address, address, data, layout.size), layout.size)
                _, _, initial, size, _, protect, _ = layout.unpack(uc.mem_read(data, layout.size))
                return size, protect, initial

            def guest_protect(address, size, protect):
                self.assertEqual(call(protect_address, address, size, protect, data), 1)
                return struct.unpack("<I", uc.mem_read(data, 4))[0]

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

    def test_native_allocation_updates_x86_region_and_preserves_native_nx(self):
        self.exercise_allocation(0x33000000, direct=False)

    def test_native_syscall_registers_high_allocation(self):
        self.exercise_allocation(0x243000000, direct=True)

    def exercise_allocation(self, requested, direct):
        code, data = 0x30000000, 0x30000800
        entry = code + 0x20
        address, size, information = data, data + 8, data + 0x10
        allocate = native_ntdll_address("NtAllocateVirtualMemory")
        query = native_ntdll_address("NtQueryVirtualMemory")
        release = native_ntdll_address("NtFreeVirtualMemory")

        with closing(Uc(UC_ARCH_X86, UC_MODE_32)) as uc:
            uc.mem_map(code, 0x1000)
            uc.mem_write(code, b"\xea" + struct.pack("<IH", entry, 0x33))
            uc.mem_write(data, struct.pack("<QQ", requested, 0x1000))

            def call(target, args, first=False):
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
                uc.emu_start(code if first else entry, entry + len(frame))
                self.assertEqual(uc.reg_read(x86.UC_X86_REG_EAX), 0)

            # MEM_RESERVE | MEM_COMMIT with PAGE_EXECUTE_READWRITE.
            current = 0xffffffffffffffff
            call(allocate, (current, address, 0, size, 0x3000, 0x40), first=True)
            actual, span = struct.unpack("<QQ", uc.mem_read(data, 16))
            self.assertEqual((actual, span), (requested, 0x1000))
            try:
                registered = (actual, actual + span - 1, UC_PROT_ALL)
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
                                 (actual, 0x40, span, 0x1000, 0x40))
                if actual < 0x100000000:
                    native_info = (ctypes.c_uint32 * 7)()
                    native_query = ctypes.windll.kernel32.VirtualQuery
                    native_query.argtypes = (ctypes.c_void_p, ctypes.c_void_p, ctypes.c_size_t)
                    native_query.restype = ctypes.c_size_t
                    queried = native_query(actual, native_info, ctypes.sizeof(native_info))
                    self.assertEqual(queried, ctypes.sizeof(native_info))
                    self.assertEqual(native_info[5], 0x04)  # Actual PAGE_READWRITE.
            finally:
                uc.mem_write(size, struct.pack("<Q", 0))
                call(release, (current, address, size, 0x8000))
            self.assertFalse(any(start <= actual <= end for start, end, _ in uc.mem_regions()))


if __name__ == "__main__":
    unittest.main()
