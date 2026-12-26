# WinUc

**WinUc 是一个供 Python 脚本使用的 Windows 程序仿真库，主要用于分析 EXE、DLL 中的算法和数据处理逻辑。** 你可以在脚本中给目标函数传入数据，观察指令和内存访问，暂停执行、修改状态，再继续运行并读取结果。

例如，你想单独运行某个 DLL 中的解密函数。这个函数除了计算，还会申请内存、查询系统信息或调用其它 Windows API。使用普通 [Unicorn Engine](https://github.com/unicorn-engine/unicorn) 时，这些系统调用需要由使用者补充处理。WinUc 将 Unicorn 与真实 Windows/Wine 环境连接起来：**样本指令由 Unicorn 仿真，普通 Windows API 由真实系统执行，返回样本代码后继续仿真。** 系统调用过程中回调样本函数时，也会交回 Unicorn 执行。

你始终通过同一个 `Uc` 对象控制执行、读写寄存器和内存，并添加钩子（hooks）来观察执行过程。使用过 Unicorn 的读者可以继续使用熟悉的方法名，WinUc 会完成与 Windows 环境之间的适配。Windows/Wine 的 Windows Python 创建 x86/x64 实例时自动接入 Windows 后端；非 Windows 原生 Python 使用原始 UC，path/base 不触发装载。下文将被分析的程序或机器码称为“样本”。

[执行原理](#执行原理) · [快速开始](#快速开始) · [Python 接口](#python-接口) · [运行日志](#运行日志) · [使用边界](#使用边界) · [构建与文档](#构建与文档)

## 可以用它做什么

- **执行目标算法**：装载 EXE/DLL，从已知的函数地址开始执行，分析解密、解码和数据变换逻辑。
- **准备输入、提取结果**：通过 Python 设置函数参数、寄存器和内存内容，运行后读取返回值及输出缓冲区。
- **观察执行过程**：通过指令和内存访问的 hooks 观察样本，再结合 Windows API 的参数和返回值日志了解目标行为。
- **暂停后修改和继续**：在关注的位置停止，读取或修改当前状态，再从当前指令地址（PC）继续同一次调用。
- **执行原始机器码**：由脚本直接写入代码和数据，无需提供 EXE/DLL 文件。脚本可以让代码按函数方式返回，也可以指定停止地址或通过 hook 停止。

[跨进程写入归档](docs/modules/L2-runtime/handler/memory_hook.md#跨进程写入归档)由内置 handler 按已确认策略处理；其余脱壳策略、OEP 识别、导入恢复、内存 dump 与产物处理由仓库外的 Python 分析代码承担；WinUc 为这些流程提供底层执行能力。

## 主要功能

| 功能 | 提供的能力 |
|---|---|
| EXE/DLL 装载 | 装载映像，处理重定位、导入和静态 TLS，并向脚本提供实际基址、PE 入口和初始 TLS 回调地址 |
| Windows API 与回调 | 在同一真实线程上切换样本仿真和系统 API 执行，由 Windows 管理普通 API 调用、资源、线程局部存储和调度 |
| 执行控制 | 通过 `emu_start` 和 `emu_stop` 控制执行，也可以在指定地址、超时或达到指令数后停止，再修改状态并继续 |
| 寄存器与 CPU context | 读写寄存器、保存和恢复 CPU 状态，并控制同一实例的指令翻译缓存 |
| 真实内存访问 | 分配和读写内存、修改访问权限、列出样本内存范围；样本代码与 Windows API 使用同一份数据 |
| 用户 hooks | 沿用 Unicorn 的 hook 接口，通过 CODE/MEM hooks 观察仿真执行的指令和内存访问 |
| 异常处理 | 仿真故障按 GUEST 的实际模式交 Windows 处理。PE32 已配对线程可在 AMD64 原生异常处理后经受管 NX 交回同一 Uc |
| 内置分析策略 | 适配内存和线程控制 API，提供反调试、时间调整策略，并通过 WMI、DXGI 和传感器等接口返回相互一致的硬件信息 |
| 运行日志 | 为每个线程记录 API 参数、返回值、样本装载，以及库对参数或行为的改写；后端自身失败时另写诊断文件 |

## 执行原理

WinUc 在承载 Python 的同一进程内装载样本。样本指针就是真实进程地址，Unicorn 与 Windows API 访问同一份内存；后端根据已登记的样本范围及其执行权限，决定当前位置由 Unicorn 仿真，还是进入原生执行。

**样本调用 Windows API 时**，后端从同一 Unicorn CPU 取得必要现场，经唯一线程上下文切换安装 GUEST 的实际执行模式、独立栈和线程环境，由当前真实线程按实际绑定调用系统函数。普通模块装载、对象操作、同步、调度和异常分派由 Windows/Wine 完成。内置 handler 在真实调用帧中处理反调试、时间、硬件画像等既定策略，并记录 API 参数及干预行为。

**Windows 返回或回调样本时**，需要接管的样本页已被后端撤去真实执行权限，执行尝试产生 NX 异常。后端按[既定归属条件](docs/modules/L2-runtime/context.md#nx-交接)接管，将实际 CPU 现场交回同一个 Unicorn 实例。回调完成后继续原 Windows 调用帧，API 返回后继续样本指令。PE32 已配对线程的普通原生调用只捕获一个 HOST 续行，x86 和 AMD64 VEH 各自按故障来源采集现场并恢复该续行。完整边界见[异常处理范围](docs/modules/L2-runtime/exception.md#异常处理范围)。

```mermaid
sequenceDiagram
    participant P as Python 脚本
    participant U as 同一 Uc / Unicorn
    participant W as 真实 Windows / Wine
    P->>U: 准备数据和参数，run / emu_start
    U->>U: 仿真样本指令，触发用户 hooks
    U->>W: 恢复 GUEST 目标现场及独立环境，执行 API 或 handler
    opt 系统 API 回调样本
        W->>U: 样本页 NX，转入回调仿真
        U->>W: 回调返回，继续原系统调用
    end
    W->>U: 返回样本，导入实际现场并继续仿真
    U-->>P: 函数返回或满足停止条件
    P->>U: 读取、修改状态，从当前 PC 继续
```

分析停止时，当前 CPU、样本内存和仍在途的 Windows 调用帧会保留。脚本可读取和修改同一个 `Uc` 的状态，再以当前 PC 调用 `emu_start` 继续。CODE/MEM hooks 与指令计数只覆盖该实例仿真执行的部分；原生 API 中的指令和内存访问不触发这些 hooks。原生 API 阻塞时，停止请求要等控制权交回后端后才处理。

完整交接时序见[架构与执行主线](docs/architecture.md#执行主线)。

## 快速开始

### 运行环境与安装

WinUc 的后端是 Windows DLL，运行时使用与目标同位数的 **Windows Python**。在 Linux 上，通过 Wine 启动 Windows Python。支持的平台如下：

| 平台 | Python 与目标 | WinUc 模式 |
|---|---|---|
| Windows 10、Windows 11 x64 / 固定 Wine x64 | x64 Windows `python-host.exe` + x64 样本 | `UC_MODE_64` |
| Windows WoW64 / Wine 新 WoW64 | x86 Windows `python-host.exe` + x86 样本 | `UC_MODE_32` |

x64 和 x86 任务均使用对应位数的 [WinUc Python 宿主](docs/guide.md#winuc-python-宿主)，由系统在进程启动时处理管理员权限。x86 样本在 WoW64 中运行。Wine 使用项目固定提交构建的修补版 12.0-rc2，具体提交、补丁和部署命令见 [Wine 部署](docs/guide.md#wine-构建与运行)。

取得本项目构建的 x64 wheel 后，用 x64 Windows Python 安装。以下 PowerShell 示例约定 Python 在 `C:\Python-x64`，当前目录中已有对应 wheel：

```powershell
& 'C:\Python-x64\python.exe' -m pip install .\unicorn-2.1.4+winuc.2-py3-none-win_amd64.whl
```

安装包名和 Python 导入名均为 `unicorn`，安装后使用 `from unicorn import Uc, UC_ARCH_X86`。wheel 中已经包含 Python 接口和对应位数的 DLL，无需另外配置它们的路径。从源码构建安装包的方法见[构建与文档](#构建与文档)。

Linux/macOS 原生 Python 可使用同一套源码绑定和该平台的原始 UC 库，自动沿原始 UC 路径执行；path/base 不装载 PE。具体配置见 [非 Windows 原生 Python](docs/python.md#非-windows-原生-python)。

### 初始化信息 win_info

在 Windows/Wine 接管实例上，构造成功后可用 `info = uc.win_info` 取得初始化信息。Python 层提供以下字段：

| 字段 | 类型 | 含义与用法 |
|---|---|---|
| `image_base` | `int` | 样本映像的实际装载基址。目标函数的实际地址可用 `info.image_base + rva` 计算 |
| `entry` | `int` | PE 入口的实际 VA，或原始二进制的实际基址。使用 CRT 的 DLL 通常在 PE 入口完成 CRT 初始化，它不一定是源代码中 DllMain 的地址；PE 没有入口时为 `0` |
| `tls_callbacks` | `tuple[int, ...]` | 构造时读取的初始 TLS 回调函数实际地址，按 PE 数组顺序排列；没有回调时为 `()`。`run(init=True)` 执行初始 TLS，手动调用时须按回调原型准备参数 |

未传入 `path` 时，`image_base`、`entry` 为 `0`，`tls_callbacks` 为 `()`。这些字段只描述构造时的装载结果，不随执行刷新。函数调用由 `run` 自动准备；暂停后通过当前 PC、寄存器和栈继续执行。

### 运行第一个函数

下面不依赖外部 DLL，用一段 x64 机器码演示“准备输入 → 执行 → 读取结果”。保存为 `basic.py`。示例约定 `0x30000000` 是当前进程可分配的地址。

```python
from unicorn import Uc, UC_ARCH_X86, UC_MODE_64, UC_PROT_READ, UC_PROT_WRITE, UC_PROT_EXEC
from unicorn.x86_const import UC_X86_REG_RAX

uc = Uc(UC_ARCH_X86, UC_MODE_64)
code_address = 0x30000000

# mov rax, rcx; add rax, rdx; ret
uc.mem_map(code_address, 0x1000, UC_PROT_READ | UC_PROT_WRITE)
uc.mem_write(code_address, bytes.fromhex("48 89 c8 48 01 d0 c3"))
uc.mem_protect(code_address, 0x1000, UC_PROT_READ | UC_PROT_EXEC)

# 未装载文件时 image_base=0，entry 使用代码实际地址；run 自动准备调用。
uc.run(entry=code_address, args=(7, 11), init=False)
print(uc.reg_read(UC_X86_REG_RAX))
uc.close()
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
uc.run()                         # 默认：先执行初始 TLS 和 DLL 初始化，再执行目标
# uc.run(init=False)             # 跳过前置初始化，只调用 PE 入口
# uc.run(entry=target_rva, init=False)  # 已初始化后，直接调用 image_base + target_rva
```

同样的调用支持 DLL。构造只装载映像并准备环境；`run()` 默认执行初始 TLS 和 DLL 初始化，默认 DLL 入口不重复调用。`run()` 自动提供 DLL 启动 CONTEXT，并在入口成功返回后处理启动入口改写。目标或初始化正常完成后，`run()` 等待已接入仿真的工作线程，目标执行与等待共用 `timeout`。等待完成返回 `True`，达到停止地址、超时或通过 `emu_stop` 停止时返回 `False`。执行错误会抛出 `UcError`，Python hook 中的异常也会重新抛回脚本。EXE 调用 ExitProcess 会直接结束承载 Python 进程。

任意目标函数可用 `run(entry=rva, args=...)` 调用；需要特殊调用约定时，由脚本准备寄存器和栈，以 `uc.win_info.image_base + rva` 定位后使用 `emu_start` 执行。初始化、DLL 启动参数、暂停继续及错误行为完整定义在 [run 接口](docs/python.md#run)。

## Python 接口

所有方法都作用于同一个 `Uc`。以下片段演示调用已知 DLL 函数：分析脚本需先取得 `target_rva`，并按函数原型分配 `buffer_address` 指向的缓冲区、确定 `length`。构造只装载样本，执行后可通过寄存器和内存读取结果：

```python
from unicorn import Uc, UC_ARCH_X86, UC_MODE_64

uc = Uc(UC_ARCH_X86, UC_MODE_64, path="sample.dll")
completed = uc.run(entry=target_rva, args=(buffer_address, length),
                   init=True, timeout=5_000_000)
```

`run` 的完整签名为 `run(entry=None, args=None, *, init=True, until=None, timeout=None)`。默认先执行初始 TLS 和 DLL 初始化，再调用目标。省略 entry 时，EXE 从入口执行，原始二进制从实际基址执行，DLL 则只完成初始化；显式传入 init=False 可以跳过这些前置动作。

非零 entry 是相对实际 image_base 的偏移（RVA），until 则是当前进程中的实际虚拟地址（VA）。args 提供整数或指针参数，timeout 的单位为微秒。目标正常完成时返回 True；达到指定地址、超时或主动停止时返回 False。目标函数自己的返回值仍需从寄存器或内存读取。

| 接口 | 用途 |
|---|---|
| `Uc(arch, mode, cpu=None, *, path=None, base=0)` | 创建实例，可装载 EXE/DLL 或 raw；构造不调用目标入口或初始 TLS |
| `win_info` | 取得实际装载基址、入口和初始 TLS 地址 |
| `run(...)` | 自动准备整数/指针参数与函数调用帧，按需完成前置初始化 |
| `emu_start(begin, until, timeout=0, count=0)` / `emu_stop()` | 手动执行和停止；begin/until 为 VA，count 只统计仿真指令 |
| `mem_map` / `mem_read` / `mem_write` / `mem_protect` / `mem_unmap` / `mem_regions` | 分配、读写、改权、撤销提交及枚举受管内存 |
| `reg_read` / `reg_write` 及 batch 版本 | 读取或修改当前 CPU 寄存器 |
| `context_save` / `context_update` / `context_restore` | 保存、更新和恢复 CPU 状态 |
| `hook_add` / `hook_del` | 观察仿真指令和内存访问，在 hook 内读写状态或停止 |
| `ctl_remove_cache` / `ctl_flush_tb` | 清除指令翻译缓存 |
| `close()` | 显式关闭实例，成功后释放实例资源 |

每次 run 都准备新的调用帧。对于已暂停的实例，继续同一次调用时保留当前栈与寄存器，以当前 PC 使用 emu_start；`until_va` 是脚本选择的停止 VA：

```python
from unicorn.x86_const import UC_X86_REG_RIP  # x86 使用 UC_X86_REG_EIP

uc.emu_start(uc.reg_read(UC_X86_REG_RIP), until_va)
```

完整参数、默认行为、错误与生命周期，以及 hooks 和暂停修改示例，集中在 [Python 接口与示例](docs/python.md)。

## 运行日志

首次初始化时，后端在进程工作目录下建立 `trace`，每线程写入 `<pid>-<tid>.log`，后端自身失败追加到 `runtime-fault.log`。承载 ABI 的 API 调用名称、参数、结果和干预行为日志始终开启。PE32 在同一 Uc 中[仿真 x86 和 AMD64 指令](docs/modules/L2-runtime/execute.md#同一-uc-的逻辑执行模式)，可沿 AMD64 原生路径往返并监控本进程 x64 ntdll 的受监控 NT 调用。

日志格式、保存方式和跨进程写入归档见 [阅读日志](docs/guide.md#日志与跨进程写入归档)。

## 使用边界

Windows 接管下，每个真实线程只有一个存活的 Uc，在所属线程构造、执行、继续和关闭；Windows callback 复用该 Uc。停止和执行返回保留线程与 Uc 的对应关系。

Windows 接管实例不支持在 Unicorn hook 内再次调用 `emu_start` 或 `run`。需要启动下一轮执行时，先请求停止，等 hook 和本次执行调用返回；完整约束见 [用户 hooks](docs/python.md#用户-hooks)。

- **初始化与执行分开**：创建 `Uc` 对象时可以装载 EXE/DLL，但不会调用目标映像的入口、初始 TLS 回调或 DllMain；普通依赖 DLL 的装载初始化由 Windows 处理。脚本可调用 `run()` 执行默认启动流程，也可用 `emu_start` 自行安排调用。
- **地址属于真实进程**：样本中的指针就是真实进程指针，已有数据缓冲区无需再次映射。调用 `mem_map` 时，应使用本进程可以分配的地址。内存接口的适配遵循 [UC 能力边界](docs/architecture.md#项目定位)。
- **停止后继续当前调用**：继续同一次函数调用时，保留停止时的寄存器和栈，并将当前指令地址作为下一次执行的起点。`win_info` 保存的是创建对象时的初始化结果，不会随执行过程更新。
- **线程调度**：`emu_stop`、执行限制和公开调用返回只影响当前 `Uc`；其它真实线程继续由 Windows 调度。线程同步和 Get/SetContext 的调用时机及使用由样本和脚本安排。显式 SuspendThread/ResumeThread 的挂起计数、调度和结果由 Windows 决定；后端在暂停后保存 HOST 现场并安装 GUEST，恢复前还原 HOST，包含硬件调试寄存器，见[线程控制](docs/modules/L2-runtime/handler/thread.md#线程职责)。
- **hooks 和指令计数的范围**：CODE/MEM hooks 观察 Unicorn 仿真执行的指令和内存访问，`count` 也只统计仿真指令。`timeout` 以微秒为单位；如果 Windows API 正在阻塞，后端会在该调用交回控制权后处理停止请求。
- **CPU context 的恢复范围**：`context_restore` 只恢复 CPU 状态，不会恢复真实内存、Windows 对象或正在进行的 Windows 调用。`mem_unmap` 撤销页面提交，但地址空间仍保留到实例释放；`mem_regions` 只列出后端登记管理的样本内存范围。
- **实例和资源的释放**：停止执行会保留 `Uc` 实例。使用 `uc.close()` 显式释放实例。脚本负责在资源不再被真实 Windows 调用、callback 或其它线程引用后释放实例；关闭不取消或展开 Windows 调用。实际关闭失败时 Python 抛出 `UcError`。详见[实例关闭](docs/modules/L2-runtime/execute.md#实例关闭)。
- **运行环境**：项目部署在隔离的 Wine 环境中，每个独立样本任务使用独立 Python 进程。结束任务或重新运行样本时，关闭该隔离环境中的全部 Wine 进程，命令见 [Wine 部署](docs/guide.md#启动-windows-python)。

仿真异常和 Windows 进程终止的返回边界见 [Python 使用指南](docs/python.md#错误与实例关闭)。

## 构建与文档

Unicorn 固定为 **2.1.4**，本项目分发版本为 **2.1.4+winuc.2**。源码构建需要 MSVC、Windows SDK、CMake、Ninja 和同一套 LLVM 的 clang-cl/libclang。

| 文档 | 内容 |
|---|---|
| [文档入口](docs/README.md) | 使用、接口、内部设计与 Windows 参考资料的统一目录 |
| [Python 接口与示例](docs/python.md) | 完整调用契约、状态操作、hooks、停止继续和关闭 |
| [构建 DLL 与 wheel](docs/guide.md#构建-dll-与-python-wheel) | 从源码编译和打包 |
| [安装与运行](docs/guide.md#运行环境) | Windows/Wine 环境与启动命令 |
| [架构与执行主线](docs/architecture.md) | 工作原理、职责边界和状态所有者 |
| [协作规范](AGENTS.md) | 开发与文档维护要求 |
