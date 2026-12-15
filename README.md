# WinUc

**WinUc 是一个供 Python 脚本使用的 Windows 程序仿真库，主要用于分析 EXE、DLL 中的算法和数据处理逻辑。** 你可以在脚本中给目标函数传入数据，观察指令和内存访问，暂停执行、修改状态，再继续运行并读取结果。

例如，你想单独运行某个 DLL 中的解密函数。这个函数除了计算，还会申请内存、查询系统信息或调用其它 Windows API。使用普通 [Unicorn Engine](https://github.com/unicorn-engine/unicorn) 时，这些系统调用需要由使用者补充处理。WinUc 将 Unicorn 与真实 Windows/Wine 环境连接起来：**样本指令由 Unicorn 仿真，普通 Windows API 由真实系统执行，返回样本代码后继续仿真。** 系统调用过程中回调样本函数时，也会交回 Unicorn 执行。

你始终通过同一个 `Uc` 对象控制执行、读写寄存器和内存，并添加钩子（hooks）来观察执行过程。使用过 Unicorn 的读者可以继续使用熟悉的方法名，WinUc 会完成与 Windows 环境之间的适配。Windows/Wine 的 Windows Python 自动接入 Windows 后端；非 Windows 原生 Python 使用原始 UC，path/base 不触发装载。下文将被分析的程序或机器码称为“样本”。

[快速开始](#快速开始) · [使用边界](#使用边界) · [构建与文档](#构建与文档)

## 可以用它做什么

- **执行目标算法**：装载 EXE/DLL，从已知的函数地址开始执行，分析解密、解码和数据变换逻辑。
- **准备输入、提取结果**：通过 Python 设置函数参数、寄存器和内存内容，运行后读取返回值及输出缓冲区。
- **观察执行过程**：通过指令和内存访问的 hooks 观察样本，再结合 Windows API 的参数和返回值日志了解目标行为。
- **暂停后修改和继续**：在关注的位置停止，读取或修改当前状态，再从当前指令地址（PC）继续同一次调用。
- **执行原始机器码**：由脚本直接写入代码和数据，无需提供 EXE/DLL 文件。脚本可以让代码按函数方式返回，也可以指定停止地址或通过 hook 停止。

[跨进程写入归档](docs/handlers/memory/write-archive.md#跨进程写入归档)由内置 handler 按已确认策略处理；其余脱壳策略、OEP 识别、导入恢复、内存 dump 与产物处理由仓库外的 Python 分析代码承担；WinUc 为这些流程提供底层执行能力。

```mermaid
flowchart LR
    P[Python 准备参数和数据] --> U[Unicorn 仿真目标函数]
    U -->|调用系统 API| W[真实 Windows / Wine]
    W -->|返回样本代码或回调样本函数| U
    U -->|停止或函数返回| R[Python 读取和修改状态]
    R -->|继续执行| U
```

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

## 快速开始

### 运行环境与安装

WinUc 的后端是 Windows DLL，运行时使用与目标同位数的 **Windows Python**。在 Linux 上，通过 Wine 启动 Windows Python。支持的平台如下：

| 平台 | Python 与目标 | WinUc 模式 |
|---|---|---|
| Windows 10+ x64 / Wine x64 | x64 Windows Python + x64 样本 | `UC_MODE_64` |
| Windows WoW64 / Wine 11 新 WoW64 | x86 Windows `python-host.exe` + x86 样本 | `UC_MODE_32` |

x86 样本需要在 WoW64 环境中运行，并使用仓库脚本生成的 `python-host.exe`，操作见 [x86 Python 宿主](docs/guide/windows.md#x86-python-宿主)。在 Wine 上运行时，使用本项目构建的修补版 Wine 11.0；其中包含新 WoW64 所需的 CPU 状态恢复修复，准备方式见 [Wine 部署](docs/guide/wine.md)。

取得本项目构建的 x64 wheel 后，用 x64 Windows Python 安装。以下 PowerShell 示例约定 Python 在 `C:\Python-x64`，当前目录中已有对应 wheel：

```powershell
& 'C:\Python-x64\python.exe' -m pip install .\unicorn-2.1.4+winuc.2-py3-none-win_amd64.whl
```

安装包名和 Python 导入名均为 `unicorn`，安装后使用 `from unicorn import Uc, UC_ARCH_X86`。wheel 中已经包含 Python 接口和对应位数的 DLL，无需另外配置它们的路径。从源码构建安装包的方法见[构建与文档](#构建与文档)。

Linux/macOS 原生 Python 可使用同一套源码绑定和该平台的原始 UC 库，自动沿原始 UC 路径执行；path/base 不装载 PE。具体配置见 [非 Windows 原生 Python](docs/guide/python.md#非-windows-原生-python)。

### 初始化信息 win_info

在 Windows/Wine 接管实例上，构造成功后可用 `info = uc.win_info` 取得初始化信息。Python 层提供以下字段：

| 字段 | 类型 | 含义与用法 |
|---|---|---|
| `image_base` | `int` | 样本映像的实际装载基址。目标函数的实际地址可用 `info.image_base + rva` 计算 |
| `entry` | `int` | EXE/DLL 的 PE 入口实际地址。使用 CRT 的 DLL 通常在此完成 CRT 初始化，它不一定是源代码中 DllMain 函数的地址；没有入口时为 `0` |
| `tls_callbacks` | `tuple[int, ...]` | 构造时读取的初始 TLS 回调函数实际地址，按 PE 数组顺序排列；没有回调时为 `()`。`run()` 默认执行初始 TLS，手动调用时须按回调原型准备参数 |
| `sp` | `int` | 后端为新的独立函数调用准备的初始栈指针。脚本准备新调用时，可将它写入 `RSP` / `ESP` |
| `return_address` | `int` | 后端准备的返回边界地址。脚本将它放入函数调用帧，并作为 `emu_start` 的 `until`，即可在函数返回到此地址时停止 |

未传入 `path` 时，`image_base`、`entry` 为 `0`，`tls_callbacks` 为 `()`，但 `sp` 和 `return_address` 仍可用于执行脚本写入的机器码。所有字段都是构造时的初始化结果，不会随样本执行刷新。停止后继续同一次调用时，应保留当前寄存器和栈，通过 `reg_read` 取得当前指令地址，不要把栈重置为 `info.sp`。

### 运行第一个函数

下面不依赖外部 DLL，用一段 x64 机器码演示“准备输入 → 执行 → 读取结果”。保存为 `basic.py`。示例约定 `0x30000000` 是当前进程可分配的地址。

```python
from unicorn import Uc, UC_ARCH_X86, UC_MODE_64, UC_PROT_READ, UC_PROT_WRITE, UC_PROT_EXEC
from unicorn.x86_const import (
    UC_X86_REG_RAX, UC_X86_REG_RCX, UC_X86_REG_RDX, UC_X86_REG_RSP,
)

uc = Uc(UC_ARCH_X86, UC_MODE_64)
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

预期输出为 `18`。这个例子只演示函数调用。

### 装载和运行 EXE / DLL

```python
import struct
from unicorn import Uc, UC_ARCH_X86, UC_MODE_32, UC_MODE_64

mode = UC_MODE_64 if struct.calcsize("P") == 8 else UC_MODE_32
uc = Uc(UC_ARCH_X86, mode, path="sample.exe")
uc.run()                         # 默认：全部初始 TLS 回调，然后 PE 入口，运行至结束
# uc.run(tls=False)              # 跳过 TLS
# uc.run(entry=address)          # 指定实际入口 VA，仍默认执行 TLS
```

同样的调用支持 DLL。构造只装载映像并准备环境；`run()` 自动完成初始 TLS、PE 入口和 DLL 启动 CONTEXT 续行。正常结束返回 `True`，通过 `emu_stop` 主动取消时返回 `False`。执行错误会抛出 `UcError`，Python hook 中的异常也会重新抛回脚本。EXE 调用 ExitProcess 会直接结束承载 Python 进程。

任意目标函数由脚本按调用约定准备参数，以 `uc.win_info.image_base + rva` 定位后使用 `emu_start` 执行。初始化、取消后继续、DLL 入口失败及启动参数的说明见 [Python 使用指南](docs/guide/python.md#示例tls-与-dll-初始化)；完整契约见 [runtime](docs/runtime/interfaces.md#定制接口)。

## 运行日志

首次初始化时，后端在进程工作目录下建立 `trace`，每线程写入 `<pid>-<tid>.log`，后端自身失败写入 `runtime-fault.log`。默认记录 API 参数、结果和干预行为；启动 Python 前设置 `UNICORN_WIN_LOG_CALLS=0` 可关闭参数与结果日志。

日志格式、保存方式和跨进程写入归档见 [阅读日志](docs/guide/logs.md)。

## 使用边界

- **初始化与执行分开**：创建 `Uc` 对象时可以装载 EXE/DLL，但不会执行样本入口、初始 TLS 回调或 DllMain。脚本可调用 `run()` 执行默认启动流程，也可用 `emu_start` 自行安排调用。
- **地址属于真实进程**：样本中的指针就是真实进程指针，已有数据缓冲区无需再次映射。调用 `mem_map` 时，应使用本进程可以分配的地址。当前不支持 `mem_map_ptr` 和内存映射 I/O（MMIO）。
- **停止后继续当前调用**：继续同一次函数调用时，保留停止时的寄存器和栈，并将当前指令地址作为下一次执行的起点。`win_info` 保存的是创建对象时的初始化结果，不会随执行过程更新。
- **hooks 和指令计数的范围**：CODE/MEM hooks 观察 Unicorn 仿真执行的指令和内存访问，`count` 也只统计仿真指令。`timeout` 以微秒为单位；如果 Windows API 正在阻塞，后端会在该调用交回控制权后处理停止请求。
- **CPU context 的恢复范围**：`context_restore` 只恢复 CPU 状态，不会恢复真实内存、Windows 对象或正在进行的 Windows 调用。`mem_unmap` 撤销页面提交，但地址空间仍保留到实例释放；`mem_regions` 只列出后端登记管理的样本内存范围。
- **实例和资源的释放**：停止执行会保留 `Uc` 实例。使用 `uc.close()` 显式释放实例。若仍有未返回的原生调用且承载线程仍在运行，须在原线程关闭成功后再丢弃最后一个引用。关闭失败时 Python 抛出 `UcError`，实例仍保留。详见[实例关闭](docs/runtime/execution.md#实例关闭)。
- **运行环境**：项目部署在隔离的 Wine 环境中，每个独立样本任务使用独立 Python 进程。结束任务或重新运行样本时，关闭该隔离环境中的全部 Wine 进程，命令见 [Wine 部署](docs/guide/wine.md#启动-windows-python)。

仿真异常和 Windows 进程终止的返回边界见 [Python 使用指南](docs/guide/python.md#真实地址内存枚举与异常边界)。

## 构建与文档

Unicorn 固定为 **2.1.4**，本项目分发版本为 **2.1.4+winuc.2**。源码构建需要 MSVC、Windows SDK、CMake、Ninja 和同一套 LLVM 的 clang-cl/libclang。

| 文档 | 内容 |
|---|---|
| [使用指南](docs/guide/README.md) | 构建打包、Windows/Wine 安装、Docker 部署、Python 示例和日志 |
| [架构与模块设计](docs/README.md) | 项目定位、执行主线、状态所有者和模块导航 |
| [公开接口](docs/runtime/interfaces.md#定制接口) | Uc 构造、完整运行、停止与继续执行 |
| [handler 索引](docs/README.md#handler-索引) | 内存、线程、反调试、时间及一致硬件画像 |
| [协作规范](AGENTS.md) | 开发与文档维护要求 |
