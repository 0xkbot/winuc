"""Resume a real x86 alertable wait after emulating its APC callback."""

import ctypes
import struct
import sys
import unittest
from contextlib import closing

from unicorn import Uc, UC_ARCH_X86, UC_HOOK_CODE, UC_MODE_32
from unicorn.x86_const import UC_X86_REG_EAX, UC_X86_REG_ESP


@unittest.skipUnless(sys.platform == "win32" and struct.calcsize("P") == 4,
                     "requires Windows PE32 on AMD64")
class TestWow64Apc(unittest.TestCase):
    def test_managed_callback_resumes_alertable_wait(self):
        kernel32 = ctypes.WinDLL("kernel32")
        queue = ctypes.cast(kernel32.QueueUserAPC, ctypes.c_void_p).value
        sleep = ctypes.cast(kernel32.SleepEx, ctypes.c_void_p).value
        entry = 0x30000000
        callback = entry + 0x100
        calls = ctypes.c_uint32()

        queue_call = (bytes.fromhex("6a 00 6a fe 68") + struct.pack("<I", callback)
                      + b"\xb8" + struct.pack("<I", queue) + b"\xff\xd0")
        sleep_call = (bytes.fromhex("6a 01 68") + struct.pack("<I", 1000)
                      + b"\xb8" + struct.pack("<I", sleep) + b"\xff\xd0")
        resume = entry + len(queue_call) + len(sleep_call)
        reached = []

        def record_pc(uc, pc, size, data):
            if pc in (callback, resume):
                reached.append(pc)

        with closing(Uc(UC_ARCH_X86, UC_MODE_32)) as uc:
            uc.mem_map(entry, 0x1000)
            # QueueUserAPC(callback, GetCurrentThread(), 0), then SleepEx(1000, TRUE).
            uc.mem_write(entry, queue_call + sleep_call + b"\x90")
            # A stdcall PAPCFUNC increments the counter and returns to the OS dispatcher.
            uc.mem_write(callback, b"\xff\x05" + struct.pack("<I", ctypes.addressof(calls))
                         + b"\xc2\x04\x00")
            uc.hook_add(UC_HOOK_CODE, record_pc)
            initial_sp = uc.reg_read(UC_X86_REG_ESP)
            uc.emu_start(entry, resume + 1)

            self.assertEqual(reached, [callback, resume])
            self.assertEqual(calls.value, 1)
            # The fixed Wine's x86 NtContinue drops the saved APC return when
            # handed the NX exception context. Windows preserves that return.
            wine = hasattr(ctypes.windll.ntdll, "wine_get_version")
            self.assertEqual(uc.reg_read(UC_X86_REG_EAX), 0 if wine else 0xc0)
            self.assertEqual(uc.reg_read(UC_X86_REG_ESP), initial_sp)


if __name__ == "__main__":
    unittest.main()
