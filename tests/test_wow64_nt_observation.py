"""Observe real read-only NT calls made by a PE32 Unicorn guest."""

import ctypes
import struct
import unittest
from contextlib import closing
from pathlib import Path

from unicorn import Uc, UC_ARCH_X86, UC_HOOK_CODE, UC_MODE_32, UC_PROT_READ, UC_PROT_WRITE
from unicorn import x86_const as x86


def native_ntdll_address(name):
    ntdll = ctypes.windll.ntdll
    current_process = ctypes.c_void_p(-1)
    query = ntdll.NtWow64QueryInformationProcess64
    query.argtypes = (ctypes.c_void_p, ctypes.c_ulong, ctypes.c_void_p, ctypes.c_ulong, ctypes.c_void_p)
    read = ntdll.NtWow64ReadVirtualMemory64
    read.argtypes = (ctypes.c_void_p, ctypes.c_uint64, ctypes.c_void_p, ctypes.c_uint64, ctypes.c_void_p)

    def read_native(address, size):
        data = ctypes.create_string_buffer(size)
        status = read(current_process, address, data, size, None)
        if status != 0:
            raise OSError(f"NtWow64ReadVirtualMemory64 returned {status & 0xffffffff:#x}")
        return data.raw

    def integer(address, size):
        return int.from_bytes(read_native(address, size), "little")

    basic_info = ctypes.create_string_buffer(48)
    status = query(current_process, 0, basic_info, len(basic_info), None)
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
    def test_x86_nt_call_returns_to_caller_with_original_stack(self):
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

            def observe_return(engine, address, _size, _data):
                if address == return_pc:
                    returned.append(engine.reg_read_batch((x86.UC_X86_REG_EAX, x86.UC_X86_REG_ESP)))

            uc.hook_add(UC_HOOK_CODE, observe_return)
            uc.emu_start(base, return_pc + 1)
            self.assertEqual(returned, [(0, initial_sp)])
            self.assertEqual(int.from_bytes(uc.mem_read(information + 16, 4), "little"),
                             ctypes.windll.kernel32.GetCurrentProcessId())
            self.assertEqual(int.from_bytes(uc.mem_read(returned_size, 4), "little"), 24)

    def test_actual_nt_return_with_high_address_arguments(self):
        target = native_ntdll_address("NtQueryInformationProcess")
        low, high = 0x30000000, 0x241000000
        entry64, finished, gdt = low + 0x20, low + 0x100, low + 0x200
        compat, amd64 = 0x23, 0x33

        def immediate(opcode, address):
            return bytes.fromhex(opcode) + struct.pack("<Q", address)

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

            call = (
                bytes.fromhex("48 83 ec 30")                       # Shadow space plus two stack slots.
                + bytes.fromhex("48 83 c9 ff 31 d2")               # Current process, ProcessBasicInformation.
                + immediate("49 b8", high)                         # R8 = 48-byte process information.
                + bytes.fromhex("41 b9 30 00 00 00")                # R9 = output capacity.
                + immediate("48 b8", high + 48)
                + bytes.fromhex("48 89 44 24 20")                   # Fifth argument = return length.
                + immediate("48 b8", target) + bytes.fromhex("ff d0")
            )
            return_pc = entry64 + len(call)
            uc.mem_write(entry64, call + bytes.fromhex("48 83 c4 30 48 ff 2d 00 00 00 00")
                         + struct.pack("<QH", finished, compat))
            uc.mem_write(finished, b"\x90\x90")
            returned = []

            def observe_return(engine, address, _size, _data):
                if address == return_pc:
                    returned.append(engine.reg_read(x86.UC_X86_REG_RAX))

            uc.hook_add(UC_HOOK_CODE, observe_return)
            uc.emu_start(low, finished + 1)
            self.assertEqual(returned, [0])
            kernel32 = ctypes.windll.kernel32
            process_id = kernel32.GetCurrentProcessId()
            self.assertEqual(struct.unpack("<Q", uc.mem_read(high + 32, 8))[0], process_id)
            self.assertEqual(struct.unpack("<I", uc.mem_read(high + 48, 4))[0], 48)
            filename = f"{process_id}-{kernel32.GetCurrentThreadId()}.log"
            lines = (Path("trace") / filename).read_text(encoding="utf-8").splitlines()
            matching = [line for line in lines if "NtQueryInformationProcess(" in line]
            self.assertEqual(len(matching), 1, lines)
            self.assertIn(f"0x{high:x}", matching[0])
            self.assertTrue(matching[0].endswith(", 0x30) 返回=0x00000000"), matching[0])


if __name__ == "__main__":
    unittest.main()
