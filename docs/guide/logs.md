# 阅读日志与跨进程写入归档

[使用指南](README.md) · [项目设计](../README.md)

第一次初始化 WinUc 时，后端在**进程当前工作目录**下建立 `trace`，后续样本改变工作目录不会改变日志位置。日志为 UTF-8 文本，可在运行中只读查看：

```text
当前工作目录/
└── trace/
    ├── <pid>-<tid>.log     每个进入后端的真实线程各一份
    └── runtime-fault.log   后端自身失败的诊断记录
```

## API 调用与返回值

WinUc 根据内置的 API 函数声明解析参数和返回值，并默认记录这些内容。日志会直接显示字符串内容和结构体成员；句柄及无法展开内容的指针则显示为数值。下面展示日志格式，这些行不是实际运行记录，[快速开始](../../README.md#运行第一个函数)中的加法示例也不会产生这些 API 调用：

```text
[tid=4812 t=48213377190] LoadLibraryW(L"KERNEL32.DLL")
[tid=4812 t=48213377412] GetProcAddress(0x7ffb5a2a0000, "VirtualProtect")
[tid=4812 t=48213378001] VirtualAlloc(NULL, 0x1000, 0x3000, 0x40)
[tid=4812 t=48213378122] VirtualAlloc 返回=0x1f0000
[tid=4812 t=48213380410] NtClose(0x9c)
[tid=4812 t=48213380475] NtClose 返回=0xc0000008
```

`tid` 是真实线程 ID。`t` 是系统真实高精度性能计数器（QPC）的计数值，可用于对齐同一进程中各线程的日志；它不是毫秒，也不受样本时间改写影响。不同线程的时间戳若相差不超过一个计数刻度，不能据此确定先后，见 [Microsoft 的 QPC 时间戳说明](https://learn.microsoft.com/en-us/windows/win32/sysinfo/acquiring-high-resolution-time-stamps#guidance-for-acquiring-time-stamps)。

WinUc 在 API 调用前写入参数行，在 API 返回样本代码后写入结果行。结果行只显示返回值，不显示输出参数；没有返回值的 void 函数不输出结果行。如果已经识别某个 API 的名称，但日志签名表中没有收录其函数声明，调用前只打印函数名，不带括号，也不打印参数和普通返回值。完整格式见 [API 日志](../trace/format.md#调用时记录)。

## 装载与干预行为

同一份线程日志还会记录样本装载和 TLS 回调。当 WinUc 修改内存保护、缩短延时、改写反调试查询结果或生成硬件信息时，也会写入相应记录。以下是这些记录的格式示例：

```text
[tid=4812 t=48213376000] 样本装载：基址=0x180000000，入口=0x180001000，首选基址请求=否，重定位=否
[tid=4812 t=48213382002] VirtualProtect 保护改写：请求=0x40，实际=0x4，可见旧保护=0x20，返回=1
[tid=4812 t=48213382404] Sleep 延时改写：1000ms 改为 50ms
[tid=4812 t=48213382505] IsDebuggerPresent 模拟返回：0
```

运行时，WinUc 在完成相应动作后写入这些记录。如果某条干预记录已经包含该调用的返回值，就不会再为它重复输出普通结果行。详细定义见[干预行为记录](../trace/format.md#干预行为记录)。

## 后端故障

`runtime-fault.log` 用于定位后端自身的实际失败，记录失败的操作、状态码和该处需要的地址或长度。例如：

```text
runtime_failure operation=NtRaiseException status=0x00000000c000000d
runtime_failure operation=memory_copy status=0x00000000c0000005 address=0x0000000140001000 size=0x0000000000000010
```

上述故障行同样只是格式示例。后端自身失败按所属接口返回错误或终止进程。故障通道已建立时，后端在发现处写入诊断；通道建立前的初始化失败，以及故障通道自身的写入失败，直接按对应边界终止，不再向该通道写入。具体规则见[后端故障处理](../common/failure.md#致命终止)。

样本调用普通 Windows API 时产生的失败，仍由 API 返回值或 Windows 异常表示。样本运行中的异常也由 Windows 分派给相应处理器，不作为上述后端故障记录。

## 日志开关与保存

在启动 Python 前设置环境变量 `UNICORN_WIN_LOG_CALLS=0`，即可关闭 API 调用名称、参数和结果日志。WinUc 仍会记录样本装载、干预行为和后端自身失败。这个变量只在后端初始化时读取一次，运行中修改不会改变当前设置。

以下命令沿用 [Windows 安装](windows.md#部署文件与-windows-启动)或 [Wine 启动](wine.md#启动-windows-python)中的目录与变量，工作目录仍为各自部署目录。

```powershell
$env:UNICORN_WIN_LOG_CALLS = '0'
& "$runtimeRoot\python-x64\python.exe" app/basic.py
```

Wine 启动时同样在启动前设置：

```sh
UNICORN_WIN_LOG_CALLS=0 "$wine_root/bin/wine" "$runtime_root/python-x64/python.exe" app/basic.py
```

未设置该变量或值不为 `0` 时，API 参数和结果日志开启。

每个线程第一次进入 WinUc 后端时，后端会创建该线程的日志文件，并清空同名旧文件。一次 `emu_start` 返回后，日志文件仍保持打开；再次执行时会继续向其中写入。`runtime-fault.log` 则保留原有内容，并在文件末尾追加新记录。

运行不同样本时，可以分别选择工作目录，让各次运行的日志分开保存。Python 的 `print` 输出和 Wine 自身的终端输出不写入这些文件，需要由启动脚本另行保存。

## 跨进程写入归档

样本调用 `WriteProcessMemory` / `NtWriteVirtualMemory` 时，如果请求大小大于 `0x100` 且目标不是本进程，后端会在原调用返回后，将完整的请求源数据保存到该次 API 调用开始时工作目录的 `dumps` 子目录。原调用成功或失败都执行归档。文件名为 `进程名_0x地址_0x请求大小_True或False.bin`；如果已有同名文件，本次归档会覆盖它。完整范围与失败行为见 [memory](../handlers/memory/write-archive.md#跨进程写入归档)。
