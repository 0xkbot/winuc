"""RUN returns the actual target state for emulated and native calls."""

import ctypes
import struct
import threading
import time
import unittest
from contextlib import closing, contextmanager
from ctypes import wintypes
from pathlib import Path

from unicorn import UC_ARCH_X86, UC_HOOK_CODE, UC_MODE_32, UC_MODE_64, UC_QUERY_TIMEOUT, Uc
from unicorn import x86_const as x86


MODE = UC_MODE_64 if struct.calcsize("P") == 8 else UC_MODE_32
PC = x86.UC_X86_REG_RIP if MODE == UC_MODE_64 else x86.UC_X86_REG_EIP
CODE = 0x25000000
INITIAL = 0x11223344
WORKER = CODE + 0x100
WAIT_TIMEOUT = 0x102


# 生成按测试进程 ABI 调用 Windows 函数的指令序列。
# function 为 ctypes 函数对象，args 为按调用顺序提供的整数或指针值。
def call_windows(function, *args):
    address = ctypes.cast(function, ctypes.c_void_p).value
    if MODE == UC_MODE_64:
        registers = (b"\x48\xb9", b"\x48\xba", b"\x49\xb8", b"\x49\xb9")
        parameters = b"".join(register + struct.pack("<Q", argument)
                              for register, argument in zip(registers, args))
        return parameters + b"\x48\xb8" + struct.pack("<Q", address) + b"\xff\xd0"
    parameters = b"".join(b"\x68" + struct.pack("<I", argument) for argument in reversed(args))
    return parameters + b"\xb8" + struct.pack("<I", address) + b"\xff\xd0"


class TestRunReturn(unittest.TestCase):
    # 启动受管工作线程并等待它就绪，离开作用域时唤醒和清理。
    # uc 用于映射工作入口；交付 kernel32、线程句柄和唤醒事件。
    @contextmanager
    def managed_worker(self, uc):
        kernel32 = ctypes.WinDLL("kernel32", use_last_error=True)
        kernel32.CreateEventW.argtypes = (ctypes.c_void_p, wintypes.BOOL, wintypes.BOOL, wintypes.LPCWSTR)
        kernel32.CreateEventW.restype = wintypes.HANDLE
        kernel32.CreateThread.argtypes = (ctypes.c_void_p, ctypes.c_size_t, ctypes.c_void_p,
                                         ctypes.c_void_p, wintypes.DWORD, ctypes.c_void_p)
        kernel32.CreateThread.restype = wintypes.HANDLE
        kernel32.SetEvent.argtypes = kernel32.CloseHandle.argtypes = (wintypes.HANDLE,)
        kernel32.WaitForSingleObject.argtypes = (wintypes.HANDLE, wintypes.DWORD)
        ready = kernel32.CreateEventW(None, True, False, None)
        release = kernel32.CreateEventW(None, True, False, None)
        thread = None
        try:
            if not ready or not release:
                raise ctypes.WinError(ctypes.get_last_error())
            calls = call_windows(kernel32.SetEvent, ready)
            calls += call_windows(kernel32.WaitForSingleObject, release, 5000)
            if MODE == UC_MODE_64:
                code = b"\x48\x83\xec\x28" + calls + b"\x31\xc0\x48\x83\xc4\x28\xc3"
            else:
                code = calls + b"\x31\xc0\xc2\x04\x00"
            uc.mem_map(CODE, 0x1000)
            uc.mem_write(WORKER, code)
            thread = kernel32.CreateThread(None, 0, WORKER, None, 0, None)
            if not thread:
                raise ctypes.WinError(ctypes.get_last_error())
            self.assertEqual(kernel32.WaitForSingleObject(ready, 5000), 0)
            yield kernel32, thread, release
        finally:
            if thread:
                kernel32.SetEvent(release)
                kernel32.WaitForSingleObject(thread, 5000)
                kernel32.CloseHandle(thread)
            if release:
                kernel32.CloseHandle(release)
            if ready:
                kernel32.CloseHandle(ready)

    # 覆盖没有目标入口时 run 等待存活的受管工作线程。
    def test_run_without_target_waits_for_managed_worker(self):
        with closing(Uc(UC_ARCH_X86, MODE)) as uc, self.managed_worker(uc) as (kernel32, thread, release):
            wake = threading.Timer(0.2, kernel32.SetEvent, (release,))
            wake.start()
            try:
                self.assertTrue(uc.run(init=False))
                self.assertEqual(kernel32.WaitForSingleObject(thread, 0), 0)
            finally:
                wake.cancel()
                wake.join()

    # 覆盖目标执行和工作线程等待共用同一超时预算。
    def test_worker_wait_uses_remaining_target_timeout(self):
        # 通过指令钩子消耗目标执行的时间预算。
        # uc、address、size 和 data 是钩子传入的实例、指令地址、字节数和用户数据，本例均不读取。
        def spend_target_time(uc, address, size, data):
            time.sleep(0.8)

        with closing(Uc(UC_ARCH_X86, MODE)) as uc, self.managed_worker(uc) as (kernel32, thread, release):
            uc.mem_write(CODE, b"\xb8" + struct.pack("<I", INITIAL) + b"\xc3")
            uc.hook_add(UC_HOOK_CODE, spend_target_time, begin=CODE, end=CODE)
            wake = threading.Timer(1.65, kernel32.SetEvent, (release,))
            wake.start()
            try:
                self.assertFalse(uc.run(entry=CODE, init=False, timeout=1_200_000))
                self.assertTrue(uc.query(UC_QUERY_TIMEOUT))
                self.assertEqual(uc.reg_read(x86.UC_X86_REG_EAX), INITIAL)
                self.assertEqual(kernel32.WaitForSingleObject(thread, 0), WAIT_TIMEOUT)
            finally:
                wake.cancel()
                wake.join()

    # 覆盖目标主动停止后 run 返回，工作线程仍在等待。
    def test_run_stop_returns_with_managed_worker_active(self):
        # 在命中指令前结束本次目标执行。
        # uc 为当前 Uc；address、size 和 data 是未使用的指令地址、字节数和用户数据。
        def stop(uc, address, size, data):
            uc.emu_stop()

        with closing(Uc(UC_ARCH_X86, MODE)) as uc, self.managed_worker(uc) as (kernel32, thread, _):
            uc.mem_write(CODE, b"\xc3")
            uc.hook_add(UC_HOOK_CODE, stop)
            self.assertFalse(uc.run(entry=CODE, init=False))
            self.assertFalse(uc.query(UC_QUERY_TIMEOUT))
            self.assertEqual(uc.reg_read(PC), CODE)
            self.assertEqual(kernel32.WaitForSingleObject(thread, 0), WAIT_TIMEOUT)

    # 覆盖仿真目标正常返回时的寄存器及标志。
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

    # 覆盖原生目标正常返回到 loader 的续行。
    def test_native_target_returns_to_loader(self):
        get_pid = ctypes.windll.kernel32.GetCurrentProcessId
        target = ctypes.cast(get_pid, ctypes.c_void_p).value
        with closing(Uc(UC_ARCH_X86, MODE)) as uc:
            uc.reg_write(x86.UC_X86_REG_EAX, INITIAL)
            self.assertTrue(uc.run(entry=target, init=False))
            self.assertEqual(uc.reg_read(x86.UC_X86_REG_EAX), get_pid())

    # 覆盖原生目标期间耗尽超时后仍沿真实调用返回。
    def test_timeout_during_native_target_preserves_its_actual_return(self):
        kernel32 = ctypes.WinDLL("kernel32", use_last_error=True)
        kernel32.CreateEventW.argtypes = (ctypes.c_void_p, wintypes.BOOL, wintypes.BOOL, wintypes.LPCWSTR)
        kernel32.CreateEventW.restype = wintypes.HANDLE
        kernel32.CloseHandle.argtypes = (wintypes.HANDLE,)
        target = ctypes.cast(kernel32.WaitForSingleObject, ctypes.c_void_p).value
        event = kernel32.CreateEventW(None, True, False, None)
        self.assertTrue(event)
        try:
            with closing(Uc(UC_ARCH_X86, MODE)) as uc:
                self.assertFalse(uc.run(entry=target, args=(event, 200), init=False, timeout=20_000))
                self.assertTrue(uc.query(UC_QUERY_TIMEOUT))
                self.assertEqual(uc.reg_read(x86.UC_X86_REG_EAX), WAIT_TIMEOUT)
        finally:
            kernel32.CloseHandle(event)

    # 覆盖从 GUEST 栈上的实际偏移读取 VirtualAlloc 调用参数并输出日志。
    @unittest.skipUnless(MODE == UC_MODE_64, "AMD64 native stack alignment")
    def test_virtual_alloc_logs_with_guest_stack_offset(self):
        kernel32 = ctypes.windll.kernel32
        # MEM_COMMIT with PAGE_EXECUTE_READWRITE exercises the handler's NX log.
        call = call_windows(kernel32.VirtualAlloc, 0, 0xF478, 0x1000, 0x40)
        log_path = Path("trace") / f"{kernel32.GetCurrentProcessId()}-{kernel32.GetCurrentThreadId()}.log"
        with closing(Uc(UC_ARCH_X86, MODE)) as uc:
            uc.mem_map(CODE, 0x1000)
            for frame_size in (0x28, 0x20):
                with self.subTest(frame_size=frame_size):
                    # RUN enters with RSP = 8 mod 16. A 0x20-byte frame retains
                    # that offset at CALL while still providing the shadow space.
                    code = b"\x48\x83\xec" + bytes((frame_size,)) + call
                    code += b"\x48\x83\xc4" + bytes((frame_size,)) + b"\xc3"
                    uc.mem_write(CODE, code)
                    with log_path.open(encoding="utf-8") as log:
                        log.seek(0, 2)
                        self.assertTrue(uc.run(entry=CODE, init=False))
                        result = uc.reg_read(x86.UC_X86_REG_RAX)
                        self.assertNotEqual(result, 0)
                        self.assertEqual(uc.mem_read(result, 16), bytes(16))
                        lines = log.read()
                    self.assertIn("VirtualAlloc 保护改写：请求=0x40，实际=0x4", lines)
                    self.assertIn(f"VirtualAlloc(NULL, 0xf478, 0x1000, 0x40) 返回={result:#x}", lines)
                    uc.mem_unmap(result, 0x10000)

    # 覆盖尾跳到原生目标后沿原返回地址回到 loader。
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

    # 覆盖 run 停止后手动继续并交付原目标的返回现场。
    def test_stopped_run_can_deliver_its_return_when_resumed(self):
        # 暂停当前目标以便测试手动继续。
        # uc 为当前 Uc；address、size 和 data 是未使用的指令地址、字节数和用户数据。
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
