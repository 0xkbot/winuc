# WinUc

**WinUc 是一个供 Python 脚本使用的 Windows 程序仿真库，主要用于分析 EXE、DLL 中的算法和数据处理逻辑。** 你可以在脚本中给目标函数传入数据，观察指令和内存访问，暂停执行、修改状态，再继续运行并读取结果。

例如，你想单独运行某个 DLL 中的解密函数。这个函数除了计算，还会申请内存、查询系统信息或调用其它 Windows API。使用普通 [Unicorn Engine](https://github.com/unicorn-engine/unicorn) 时，这些系统调用需要由使用者补充处理。WinUc 将 Unicorn 与真实 Windows/Wine 环境连接起来：**样本指令由 Unicorn 仿真，普通 Windows API 由真实系统执行，返回样本代码后继续仿真。** 系统调用过程中回调样本函数时，也会交回 Unicorn 执行。

你始终通过同一个 `WinUc` 对象控制执行、读写寄存器和内存，并添加钩子（hooks）来观察执行过程。使用过 Unicorn 的读者可以继续使用熟悉的方法名，WinUc 会完成与 Windows 环境之间的适配。使用普通 `Uc` 创建的实例仍按 Unicorn 原有方式运行。下文将被分析的程序或机器码称为“样本”。

[主要功能](#主要功能) · [快速开始](#快速开始) · [运行日志](#运行日志) · [构建与深入阅读](#构建与深入阅读)

## 可以用它做什么

- **执行目标算法**：装载 EXE/DLL，从已知的函数地址开始执行，分析解密、解码和数据变换逻辑。
- **准备输入、提取结果**：通过 Python 设置函数参数、寄存器和内存内容，运行后读取返回值及输出缓冲区。
- **观察执行过程**：通过指令和内存访问的 hooks 观察样本，再结合 Windows API 的参数和返回值日志了解目标行为。
- **暂停后修改和继续**：在关注的位置停止，读取或修改当前状态，再从当前指令地址（PC）继续同一次调用。
- **执行原始机器码**：由脚本直接写入代码和数据，无需提供 EXE/DLL 文件。脚本可以让代码按函数方式返回，也可以指定停止地址或通过 hook 停止。

脱壳策略、OEP 识别、导入恢复、内存 dump 与产物处理由仓库外的 Python 分析代码承担；WinUc 为这些流程提供底层执行能力。

## 一个完整的使用场景

假设你已经定位到一个 x64 DLL 中的解密函数，知道它相对于模块基址的偏移（RVA），也知道参数和调用约定，希望取得某段数据的解密结果。脚本中的流程是：

1. 用 `WinUc(UC_MODE_64, path="sample.dll")` 装载 DLL，取得模块的实际基址、PE 入口、初始 TLS 回调函数地址和初始栈信息。
2. 运行目标函数依赖的初始化代码，包括需要执行的初始 TLS 回调函数和 DLL 入口。
3. 以 `info.image_base + rva` 计算目标函数的实际地址，准备输入缓冲区，并按目标函数的调用约定设置参数和返回地址。
4. 调用 `emu_start`。函数中的普通 Windows API 交给系统执行；需要观察或修改中间状态时，使用 hook 或 `emu_stop` 停止，再继续执行。
5. 函数返回后，通过 `reg_read` 和 `mem_read` 读取结果，并查看本次 API 调用和干预日志。

```mermaid
flowchart LR
    P[Python 准备参数和数据] --> U[Unicorn 仿真目标函数]
    U -->|调用系统 API| W[真实 Windows / Wine]
    W -->|返回样本代码或回调样本函数| U
    U -->|停止或函数返回| R[Python 读取和修改状态]
    R -->|继续执行| U
```

创建 `WinUc` 对象时，库只装载样本并准备运行环境。脚本负责决定何时执行初始 TLS 回调、DLL 入口和目标函数，并按照每个函数的参数及调用约定准备调用。具体代码见 [TLS 与 DLL 初始化示例](ops.md#示例脚本安排-tls-与-dll-初始化)。

## 主要功能

| 功能 | 提供的能力 |
|---|---|
| EXE/DLL 装载 | 装载映像，处理重定位、导入和静态 TLS，并向脚本提供实际基址、PE 入口和初始 TLS 回调地址 |
| Windows API 与回调 | 在同一真实线程上切换样本仿真和系统 API 执行，由 Windows 管理普通 API 调用、资源、线程局部存储和调度 |
| 执行控制 | 通过 `emu_start` 和 `emu_stop` 控制执行，也可以在指定地址、超时或达到指令数后停止，再修改状态并继续 |
| 寄存器与 CPU context | 读写寄存器、保存和恢复 CPU 状态，并控制同一实例的指令翻译缓存 |
| 真实内存访问 | 分配和读写内存、修改访问权限、列出样本内存范围；样本代码与 Windows API 使用同一份数据 |
| 用户 hooks | 沿用 Unicorn 的 hook 接口，通过 CODE/MEM hooks 观察仿真执行的指令和内存访问 |
| 异常处理 | 将用户 hook 未处理的仿真异常交给 Windows，样本的异常处理器可以处理异常并继续执行 |
| 内置分析策略 | 适配内存和线程控制 API，提供反调试、时间调整策略，并通过 WMI、DXGI 和传感器等接口返回相互一致的硬件信息 |
| 运行日志 | 为每个线程记录 API 参数、返回值、样本装载，以及库对参数或行为的改写；后端自身失败时另写诊断文件 |

各接口的具体用法见 [Python 绑定](docs/runtime.md#python-绑定)。库内针对不同 API 实施的策略见 [handler 索引](docs/README.md#handler-索引)。

## 快速开始

### 运行环境与安装

WinUc 的后端是 Windows DLL，运行时使用与目标同位数的 **Windows Python**。在 Linux 上，通过 Wine 启动 Windows Python。支持的平台如下：

| 平台 | Python 与目标 | WinUc 模式 |
|---|---|---|
| Windows 10+ x64 / Wine x64 | x64 Windows Python + x64 样本 | `UC_MODE_64` |
| Windows WoW64 / Wine 11 新 WoW64 | x86 Windows `python-host.exe` + x86 样本 | `UC_MODE_32` |

x86 样本需要在 WoW64 环境中运行，并使用仓库脚本生成的 `python-host.exe`，操作见 [x86 Python 宿主](ops.md#x86-python-宿主)。在 Wine 上运行时，使用本项目构建的修补版 Wine 11.0；其中包含新 WoW64 所需的 CPU 状态恢复修复，准备方式见 [Wine 部署](ops.md#wine-部署)。

取得本项目构建的 x64 wheel 后，用 x64 Windows Python 安装。以下 PowerShell 示例约定 Python 在 `C:\Python-x64`，当前目录中已有对应 wheel：

```powershell
& 'C:\Python-x64\python.exe' -m pip install .\unicorn-2.1.4+winuc.1-py3-none-win_amd64.whl
```

安装包名和 Python 导入名均为 `unicorn`，安装后使用 `from unicorn import WinUc`。wheel 中已经包含 Python 接口和对应位数的 DLL，无需另外配置它们的路径。从源码构建安装包的方法见[构建与深入阅读](#构建与深入阅读)。

### 运行第一个函数

下面不依赖外部 DLL，用一段 x64 机器码演示“准备输入 → 执行 → 读取结果”。保存为 `basic.py`。示例约定 `0x30000000` 是当前进程可分配的地址。

```python
from unicorn import WinUc, UC_MODE_64, UC_PROT_READ, UC_PROT_WRITE, UC_PROT_EXEC
from unicorn.x86_const import (
    UC_X86_REG_RAX, UC_X86_REG_RCX, UC_X86_REG_RDX, UC_X86_REG_RSP,
)

uc = WinUc(UC_MODE_64)
info = uc.win_info
code_address = 0x30000000

# mov rax, rcx; add rax, rdx; ret
uc.mem_map(code_address, 0x1000, UC_PROT_READ | UC_PROT_WRITE)
uc.mem_write(code_address, bytes.fromhex("48 89 c8 48 01 d0 c3"))
uc.mem_protect(code_address, 0x1000, UC_PROT_READ | UC_PROT_EXEC)

# 准备一次新的函数调用，设置两个整数参数。
uc.reg_write(UC_X86_REG_RSP, info.sp)
uc.mem_write(info.sp, info.return_address.to_bytes(8, "little"))
uc.reg_write(UC_X86_REG_RCX, 7)
uc.reg_write(UC_X86_REG_RDX, 11)

uc.emu_start(code_address, info.return_address)
print(uc.reg_read(UC_X86_REG_RAX))
```

在上述 PowerShell 环境中运行：

```powershell
& 'C:\Python-x64\python.exe' .\basic.py
```

预期输出为 `18`。这个例子只演示函数调用；实际 DLL 分析可从下面的初始化方式开始：

```python
uc = WinUc(UC_MODE_64, path="sample.dll")
info = uc.win_info
```

| 初始化结果 | 用法 |
|---|---|
| `info.image_base` | 模块实际装载的基址。将它与目标函数的 RVA 相加，即可取得函数的实际地址 |
| `info.entry` | EXE/DLL 文件入口的实际地址。DLL 的这个入口包含 C/C++ 运行库（CRT）的初始化过程 |
| `info.tls_callbacks` | 包含初始 TLS 回调函数实际地址的元组。脚本可以遍历它，将各地址传给 `emu_start` 执行 |
| `info.sp` | 创建对象时准备好的初始栈指针，可用于准备一次新的函数调用 |
| `info.return_address` | 初始调用帧中写入的返回地址。将它传给 `emu_start` 的 `until` 参数，可在函数返回到这里时停止 |

创建对象的完整参数为 `WinUc(mode, path=None, base=0, cpu=None)`。`base=0` 表示让 Windows 选择装载地址；传入非零值则表示请求在该地址装载。`cpu` 用于选择 Unicorn 模拟的 CPU 型号。

脚本完成所需初始化后，再为目标函数设置参数和调用帧，然后执行该函数。完整示例见 [TLS 与 DLL 初始化](ops.md#示例脚本安排-tls-与-dll-初始化)和[停止、修改与继续](ops.md#示例停止修改与继续)。

### 运行完整的 EXE 文件

下面的脚本接收 EXE 路径，装载后从文件的 PE 入口开始执行。默认直接运行入口；传入 `--tls` 时，脚本会先依次执行初始 TLS 回调，再运行入口。是否执行这些回调，由分析需求决定。

将代码保存为 `run_exe.py`，使用与 EXE 同位数的 Windows Python 运行。脚本根据 Python 的位数选择 x64 或 x86 模式，不设置超时或指令数限制。

```python
import argparse
import struct

from unicorn import WinUc, UC_MODE_32, UC_MODE_64
from unicorn.x86_const import (
    UC_X86_REG_ESP, UC_X86_REG_RSP,
    UC_X86_REG_RCX, UC_X86_REG_RDX, UC_X86_REG_R8,
)

parser = argparse.ArgumentParser(description="使用 WinUc 从 EXE 入口执行样本")
parser.add_argument("path", help="与当前 Windows Python 同位数的 EXE 路径")
parser.add_argument("--tls", action="store_true", help="在入口前执行初始 TLS 回调")
args = parser.parse_args()

width = struct.calcsize("P")
is64 = width == 8
uc = WinUc(UC_MODE_64 if is64 else UC_MODE_32, path=args.path)
info = uc.win_info
sp_reg = UC_X86_REG_RSP if is64 else UC_X86_REG_ESP

def prepare_stack():
    # 每次准备新的调用时，恢复初始栈位置并写入返回地址。
    uc.reg_write(sp_reg, info.sp)
    uc.mem_write(info.sp, info.return_address.to_bytes(width, "little"))

if args.tls:
    for callback in info.tls_callbacks:
        prepare_stack()
        # TLS 回调参数：(模块基址, DLL_PROCESS_ATTACH, NULL)。
        if is64:
            uc.reg_write(UC_X86_REG_RCX, info.image_base)
            uc.reg_write(UC_X86_REG_RDX, 1)
            uc.reg_write(UC_X86_REG_R8, 0)
        else:
            uc.mem_write(info.sp + width, struct.pack("<III", info.image_base, 1, 0))
        uc.emu_start(callback, info.return_address)

prepare_stack()
uc.emu_start(info.entry, info.return_address)
```

Windows x64 下执行文件：

```powershell
& 'C:\Python-x64\python.exe' .\run_exe.py .\sample.exe

# 需要先执行初始 TLS 回调时，增加 --tls。
& 'C:\Python-x64\python.exe' .\run_exe.py --tls .\sample.exe
```

运行 x86 文件时，改用 x86 的 `python-host.exe`：

```powershell
& 'C:\Python-x86\python-host.exe' .\run_exe.py .\sample-x86.exe
```

Wine 下沿用 [Wine 部署](ops.md#启动-windows-python)中准备的路径和环境，在 `run_exe.py` 所在目录执行：

```sh
"$wine_root/bin/wine" "$runtime_root/python-x64/python.exe" run_exe.py sample.exe
```

这个示例在承载 Python 的进程中执行样本，不会另建样本进程，也不额外配置样本的命令行参数。它直接调用 PE 入口，不向入口传入 DLL 初始化所用的三个参数；自定义入口需要的额外参数由分析脚本设置。

入口返回到 `info.return_address` 时，`emu_start` 返回。如果样本调用 `ExitProcess` 等进程退出接口，Windows 会直接结束承载它的 Python 进程，`emu_start` 不会返回；退出码应由进程外的启动方取得，具体规则见[本进程退出](docs/handlers/process.md#本进程退出)。运行日志写入当前工作目录下的 `trace`，见下一节。

## 运行日志

第一次初始化 WinUc 时，后端在**进程当前工作目录**下建立 `trace`，后续样本改变工作目录不会改变日志位置。日志为 UTF-8 文本，可在运行中只读查看：

```text
当前工作目录/
└── trace/
    ├── <pid>-<tid>.log     每个进入后端的真实线程各一份
    └── runtime-fault.log   后端自身失败的诊断记录
```

### API 调用与返回值

WinUc 根据内置的 API 函数声明解析参数和返回值，并默认记录这些内容。日志会直接显示字符串内容和结构体成员；句柄及无法展开内容的指针则显示为数值。下面展示日志格式，这些行不是实际运行记录，上面的加法示例也不会产生这些 API 调用：

```text
[tid=4812 t=48213377190] LoadLibraryW(L"KERNEL32.DLL")
[tid=4812 t=48213377412] GetProcAddress(0x7ffb5a2a0000, "VirtualProtect")
[tid=4812 t=48213378001] VirtualAlloc(NULL, 0x1000, 0x3000, 0x40)
[tid=4812 t=48213378122] VirtualAlloc 返回=0x1f0000
[tid=4812 t=48213380410] NtClose(0x9c)
[tid=4812 t=48213380475] NtClose 返回=0xc0000008
```

`tid` 是真实线程 ID；`t` 是真实 QueryPerformanceCounter 计数，用于比较同一进程不同线程记录的先后，不是毫秒时间，也不受样本时间改写影响。

WinUc 在 API 调用前写入参数行，在 API 返回样本代码后写入结果行。结果行只显示返回值，不显示输出参数；没有返回值的 void 函数不输出结果行。如果日志签名表中没有收录某个 API 的函数声明，WinUc 会照常执行该调用，但不记录这类参数和结果日志。完整格式见 [API 日志](docs/trace.md#调用时记录)。

### 装载与干预行为

同一份线程日志还会记录样本装载和 TLS 回调。当 WinUc 修改内存保护、缩短延时、改写反调试查询结果或生成硬件信息时，也会写入相应记录。以下是这些记录的格式示例：

```text
[tid=4812 t=48213376000] 样本装载：基址=0x180000000，入口=0x180001000，首选基址请求=否，重定位=否
[tid=4812 t=48213382002] VirtualProtect 保护改写：请求=0x40，实际=0x4，可见旧保护=0x20，返回=1
[tid=4812 t=48213382404] Sleep 延时改写：1000ms 改为 50ms
[tid=4812 t=48213382505] IsDebuggerPresent 模拟返回：0
```

运行时，WinUc 在完成相应动作后写入这些记录。如果某条干预记录已经包含该调用的返回值，就不会再为它重复输出普通结果行。详细定义见[干预行为记录](docs/trace.md#干预行为记录)。

### 后端故障

`runtime-fault.log` 用于定位后端自身的实际失败，记录失败的操作、状态码和该处需要的地址或长度。例如：

```text
runtime_failure operation=NtRaiseException status=0x00000000c000000d
runtime_failure operation=memory_copy status=0x00000000c0000005 address=0x0000000140001000 size=0x0000000000000010
```

上述故障行同样只是格式示例。如果后端已经无法继续运行，WinUc 会在记录失败后终止进程；如果接口允许返回错误，则通过该接口返回。样本调用普通 Windows API 时产生的失败，仍由 API 返回值或 Windows 异常表示；样本运行中的异常由 Windows 分派给相应处理器。具体规则见[后端故障处理](docs/common.md#致命终止)。

### 日志开关与保存

在启动 Python 前设置环境变量 `UNICORN_WIN_LOG_CALLS=0`，即可关闭 API 参数和结果日志。WinUc 仍会记录样本装载、干预行为和后端自身失败。这个变量只在后端初始化时读取一次，运行中修改不会改变当前设置。

```powershell
$env:UNICORN_WIN_LOG_CALLS = '0'
& 'C:\Python-x64\python.exe' .\basic.py
```

Wine 启动时同样在启动前设置：

```sh
UNICORN_WIN_LOG_CALLS=0 "$wine_root/bin/wine" "$runtime_root/python-x64/python.exe" basic.py
```

这里的 Wine 和 Python 路径沿用 [Wine 部署](ops.md#启动-windows-python)中的配置。未设置该变量或值不为 `0` 时，API 参数和结果日志开启。

每个线程第一次进入 WinUc 后端时，后端会创建该线程的日志文件，并清空同名旧文件。一次 `emu_start` 返回后，日志文件仍保持打开；再次执行时会继续向其中写入。`runtime-fault.log` 则保留原有内容，并在文件末尾追加新记录。

运行不同样本时，可以分别选择工作目录，让各次运行的日志分开保存。Python 的 `print` 输出和 Wine 自身的终端输出不写入这些文件，需要由启动脚本另行保存。

## 使用时需要理解的边界

- **初始化与执行分开**：创建 `WinUc` 对象时可以装载 EXE/DLL，但不会执行样本入口、初始 TLS 回调或 DllMain。脚本负责调用执行方法，安排这些函数的执行顺序。
- **地址属于真实进程**：样本中的指针就是真实进程指针，已有数据缓冲区无需再次映射。调用 `mem_map` 时，应使用本进程可以分配的地址。当前不支持 `mem_map_ptr` 和内存映射 I/O（MMIO）。
- **停止后继续当前调用**：继续同一次函数调用时，保留停止时的寄存器和栈，并将当前指令地址作为下一次执行的起点。`win_info` 保存的是创建对象时的初始化结果，不会随执行过程更新。
- **hooks 和指令计数的范围**：CODE/MEM hooks 观察 Unicorn 仿真执行的指令和内存访问，`count` 也只统计仿真指令。`timeout` 以微秒为单位；如果 Windows API 正在阻塞，后端会在该调用交回控制权后处理停止请求。
- **CPU context 的恢复范围**：`context_restore` 只恢复 CPU 状态，不会恢复真实内存、Windows 对象或正在进行的 Windows 调用。`mem_unmap` 撤销页面提交，但地址空间仍保留到实例释放；`mem_regions` 只列出后端登记管理的样本内存范围。
- **实例和资源的释放**：停止执行会保留 `WinUc` 实例。使用 `uc.close()` 显式释放实例。若仍有未返回的原生调用且承载线程仍在运行，须在原线程关闭成功后再丢弃最后一个引用。关闭失败时 Python 抛出 `UcError`，实例仍保留。详见[实例关闭](docs/runtime.md#实例关闭)。
- **运行环境**：项目部署在隔离的 Wine 环境中，每个独立样本任务使用独立 Python 进程。结束任务或重新运行样本时，关闭该隔离环境中的全部 Wine 进程，命令见 [Wine 部署](ops.md#启动-windows-python)。

仿真异常先按 Unicorn 的 hook 规则处理，未被消费的异常交给 Windows。只有 Windows 将未处理异常展开到公开实例的[终结帧](docs/runtime.md#终结帧与返回边界)并到达异常完成落点，当前公开执行调用才返回 `UC_ERR_EXCEPTION`，由 Python 抛出 `UcError`。未到达该边界时，Windows 的未处理异常流程可能直接终止进程。详见[事件处理](docs/runtime.md#事件处理)、[平台约束](docs/exception.md#平台约束)及[平台范围](docs/README.md#平台范围)。

## 构建与深入阅读

仓库包含 Windows 后端源码、设计文档和 [Unicorn 补丁](patches)。Unicorn 固定为 **2.1.4**，本项目分发版本为 **2.1.4+winuc.1**。源码构建需要 MSVC、Windows SDK、CMake、Ninja 和同一套 LLVM 的 clang-cl/libclang，具体配置见 [Windows 构建](ops.md#windows-构建)。

首次取得仓库后，先在仓库根目录运行以下命令，下载 Unicorn 源码并应用补丁。随后根据需要构建 DLL，或直接打包 Python wheel：

```powershell
powershell -File scripts/fetch-unicorn.ps1

# 构建 DLL。
powershell -File scripts/build.ps1 -Arch x64

# 或直接打包 wheel，打包脚本会先完成构建。
powershell -File scripts/package-python.ps1 -Arch x64 -Python python
```

构建 DLL 和打包 wheel 时，都通过 `-Arch` 选择目标位数，参数值为 `x64` 或 `x86`。生成的文件位于：

| 产物 | 位置 |
|---|---|
| Windows DLL | `build/<arch>/src/third_party/unicorn/unicorn.dll` |
| x64 wheel | `dist/unicorn-2.1.4+winuc.1-py3-none-win_amd64.whl` |
| x86 wheel | `dist/unicorn-2.1.4+winuc.1-py3-none-win32.whl` |

构建脚本通过 `-LLVMDir` 指定 LLVM 安装目录，默认使用 `build\llvm`；通过 `-VCVars` 指定 MSVC 环境脚本，默认使用 `C:\BuildTools\VC\Auxiliary\Build\vcvarsall.bat`。这两个参数应按构建机的实际路径设置。如果已经下载过 Unicorn 源码，应自行管理该目录的更新，不再重复运行获取命令。编译选项说明见 [ops](ops.md#编译模式与关键选项)。

PowerShell 脚本保存为带 BOM 的 UTF-8，使 Windows PowerShell 5.1 按 UTF-8 解析其中的中文；无 BOM 时该引擎使用系统 ANSI 代码页，见 [Microsoft 编码说明](https://learn.microsoft.com/en-us/powershell/module/microsoft.powershell.core/about/about_character_encoding#the-byte-order-mark)。

### Wine 隔离构建

在 Linux 下运行以下命令，准备本项目使用的隔离 Wine 环境：

```sh
bash scripts/fetch-wine.sh
bash scripts/build-wine.sh
```

这两个脚本会取得 Wine 11.0 源码、应用本项目的补丁，并构建修改后的组件。构建脚本默认从 `/opt/wine-stable` 取得基础运行文件，将可运行的 Wine 环境放到 `build/wine-context/install/`。x64 和新 WoW64 x86 样本共用这个运行目录。构建期间不要从该输出目录启动 Wine。所需依赖、脚本参数和启动方式见 [Wine 部署](ops.md#wine-部署)。

### 文档导航

| 文档 | 内容 |
|---|---|
| [构建、部署与 Python 使用](ops.md) | 工具准备、wheel 打包、Windows/Wine 启动、Docker 部署及完整使用示例 |
| [架构与模块设计](docs/README.md) | 项目定位、执行主线、状态所有者和模块导航 |
| [初始化与执行接口](docs/runtime.md#定制接口) | 唯一新增公开 C 接口 `uc_win_init`、Python `WinUc` 及执行契约 |
| [样本装载](docs/loader.md) | PE 装载、模块身份、TLS 与入口执行 |
| [日志格式](docs/trace.md) | API 参数与结果、内容展开、干预记录及日志生命周期 |
| [协作规范](AGENTS.md) | 开发与文档维护要求 |

## 给 LLM 的使用提示词

<details>
<summary>展开可复制的简要使用说明</summary>

```text
请使用 WinUc 编写 Python 分析脚本。它用 Unicorn 仿真样本指令，将普通 Windows API 交给真实 Windows/Wine 执行。运行时使用与样本同位数的 Windows Python，x64/x86 分别选择 UC_MODE_64/UC_MODE_32。

from unicorn import WinUc, UC_MODE_64
uc = WinUc(UC_MODE_64, path="sample.dll")
info = uc.win_info

构造只装载样本并准备环境。初始 TLS 回调、DLL 入口和目标函数由脚本安排执行；省略 path 时，由脚本写入机器码和数据。

目标函数地址为 info.image_base + rva。info.entry 是 PE 入口，info.tls_callbacks 包含初始 TLS 回调的实际地址。使用 info.sp 和 info.return_address 准备新的调用帧，按目标调用约定设置参数，然后执行 uc.emu_start(target, info.return_address)。

样本指针就是真实进程指针，已有缓冲区无需重复映射。使用 reg_read 和 mem_read 读取结果，通过 hooks 观察仿真执行。停止后继续同一次调用时，保留当前寄存器和栈，从当前 PC 继续，不重置为 info.sp。
```

</details>
