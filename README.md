<div align="center">

<h1><img src="assets/readme/banner.jpg" alt="WinUc" width="100%"></h1>

<p><strong>面向逆向分析的 Windows x86/x64 程序仿真库</strong></p>
<p>Unicorn 指令仿真 · Windows/Wine 原生 API · Python 执行控制</p>

[项目介绍](#项目介绍) · [功能特性](#功能特性) · [快速开始](#快速开始) · [执行原理](#执行原理) · [运行日志](#运行日志) · [构建与文档](#构建与文档)

</div>

## 项目介绍

WinUc 在同一进程和线程上衔接 Unicorn 仿真与 Windows/Wine 原生执行。分析 PE 中的解码函数时，你可以用 Python 准备输入、从函数入口开始执行，在指定指令暂停并修改数据，再从当前指令继续。在此过程中，普通 Windows API 由系统执行。系统返回到受管样本代码或调用受管回调时，WinUc 将现场交回同一个 `Uc`。

[运行第一个函数 →](#运行第一个函数) · [阅读 Python 接口](docs/python.md)

## 功能特性

| 能力 | 你可以做什么 |
| --- | --- |
| 装载 EXE、DLL 或原始机器码 | 按 PE 入口或函数 RVA 执行，也可由脚本写入指令后直接运行。通过 `win_info` 取得实际基址、入口和初始 TLS 回调地址。 |
| 控制和观察执行 | 用 Unicorn 的 CODE/MEM hooks 观察指令和访存。暂停后读取或修改寄存器、内存，再继续当前调用。 |
| 在实际 Windows 环境中执行 | 让 Windows/Wine 执行原生 API 和系统调用，管理真实调用帧、线程及异常。在 WoW64 的 PE32 路径中，同一个 `Uc` 可按样本的执行模式仿真 x86 与 AMD64 指令。 |
| 监控附加 DLL | 用 [`monitor_modules_add()`](docs/python.md#监控加载的-dll) 选择驻留 DLL 或将来装载的依赖，在受管执行中用 hook 观察指令。 |
| 观察 Windows API 行为 | 按线程查看受监控 API 的名称、参数、返回值和干预记录。内置策略涵盖反调试、时间调整和一致的硬件画像。 |
| 接入 Python 分析流程 | 沿用 `unicorn` 的对象和方法。调用者可以准备函数参数、读取输出缓冲区，并在自己的脚本中实现样本分析策略。 |

## 快速开始

### 运行环境与安装

| 执行环境 | 配套运行环境 |
| --- | --- |
| Windows 10/11 x64 或项目固定的 Wine x64 | x64 Windows Python、x64 WinUc wheel、x64 目标 |
| Windows WoW64 或项目固定的 Wine 新 WoW64 | x86 Windows Python、x86 WinUc wheel、x86 目标 |

本仓库包含 WinUc 源码和文档。运行示例需要 WinUc wheel 和同位数的 `python-host.exe`。包名和导入名均为 `unicorn`，wheel 内含对应位数的后端 DLL。构建、安装和宿主准备步骤见 [构建 DLL 与 Python wheel](docs/guide.md#构建-dll-与-python-wheel) · [Windows 安装](docs/guide.md#windows-安装) · [Wine 构建与运行](docs/guide.md#wine-构建与运行)。

### 运行第一个函数

下面的 x64 示例在内存中运行一个加法函数，读取 Windows x64 ABI 的整数返回寄存器。示例地址 `0x30000000` 须可由当前进程分配。将代码保存为 `basic.py`。

```python
from unicorn import Uc, UC_ARCH_X86, UC_MODE_64, UC_PROT_EXEC, UC_PROT_READ, UC_PROT_WRITE
from unicorn.x86_const import UC_X86_REG_RAX

uc = Uc(UC_ARCH_X86, UC_MODE_64)
code = 0x30000000

# mov rax, rcx
# add rax, rdx
# ret
uc.mem_map(code, 0x1000, UC_PROT_READ | UC_PROT_WRITE)
uc.mem_write(code, bytes.fromhex("48 89 c8 48 01 d0 c3"))
uc.mem_protect(code, 0x1000, UC_PROT_READ | UC_PROT_EXEC)

uc.run(entry=code, args=(7, 11), init=False)
print(uc.reg_read(UC_X86_REG_RAX))
uc.close()
```

在 PowerShell 中安装 wheel 并运行脚本。以下命令假设 `python-host.exe` 位于 `C:\Python-x64`，wheel 和 `basic.py` 位于当前目录。

```powershell
& 'C:\Python-x64\python.exe' -m pip install .\unicorn-2.1.4+winuc.2-py3-none-win_amd64.whl
& 'C:\Python-x64\python-host.exe' .\basic.py
```

预期输出为 `18`。

## Python 接口

带 `path` 的 `Uc` 构造负责装载映像。调用 `uc.run()` 默认先运行初始 TLS 回调和 DLL 初始化，再执行目标。省略 `entry` 时，EXE 执行 PE 入口，DLL 完成初始化，原始二进制从装载基址执行。

调用已知 PE 函数时，用 `uc.run(entry=target_rva, args=(...))` 传入函数 RVA 和实际参数。目标函数的返回值从寄存器或输出缓冲区读取。要继续已暂停的调用，可用当前 PC 作为 `emu_start` 的起点。`emu_start` 的地址和 `until` 均使用 VA。完整参数和示例见 [构造](docs/python.md#构造) · [run](docs/python.md#run) · [停止、修改与继续](docs/python.md#示例停止修改与继续)。

## 执行原理

HOST 运行 Python、后端和 Unicorn。样本需要原生执行时，WinUc 在当前真实线程上安装 GUEST 的寄存器、独立栈及线程环境。样本与 Windows API 访问同一份进程内存。系统回到受管代码时，执行页触发 NX 异常，后端恢复 HOST 并让同一个 `Uc` 继续仿真。

```mermaid
sequenceDiagram
    participant P as Python 脚本
    participant U as 同一 Uc / Unicorn
    participant W as Windows / Wine
    P->>U: 准备输入并开始执行
    U->>U: 仿真样本指令，触发 hooks
    U->>W: 安装 GUEST 现场，执行原生调用
    opt Windows 调用受管样本回调
        W->>U: 进入回调，交回仿真
        U->>W: 回调返回，继续原调用
    end
    W->>U: 返回受管样本代码，继续仿真
    U-->>P: 执行完成或暂停，读取状态
```

完整交接时序见 [架构与执行主线](docs/architecture.md#执行主线)。

## 运行日志

WinUc 在进程工作目录下创建 `trace/`。每个进入后端的线程写入 `<pid>-<tid>.log`，后端自身故障写入 `runtime-fault.log`。带签名的受监控 API 在实际返回后统一记录名称、参数与结果。下列两行展示日志格式。

```text
[tid=4812 t=48213377190] LoadLibraryW(L"KERNEL32.DLL") 返回=0x7ffb5a2a0000
[tid=4812 t=48213380475] NtClose(0x9c) 返回=0xc0000008
```

查看 [日志字段、干预事件与跨进程写入归档](docs/guide.md#日志与跨进程写入归档)。

## 使用边界

- 每个真实线程持有一个存活的 `Uc`，由所属线程构造、执行、继续和关闭。已暂停的调用保留原寄存器与栈，继续前应等待 hook 和本次执行调用返回。
- 指令和内存 hooks 及指令计数覆盖 Unicorn 仿真的部分。阻塞的原生调用交还控制权后，后端才能处理停止请求。
- 样本和 Python 共享真实进程。请按部署指南在隔离环境中为每个独立样本任务启动单独的 Python 进程。样本专用的脱壳、OEP 识别、导入恢复和 dump 策略由外部脚本负责。

更多限制和平台边界见 [Python 接口](docs/python.md) · [运行环境](docs/guide.md#运行环境) · [已知问题](docs/known-issues.md)。

## 构建与文档

| 入口 | 内容 |
| --- | --- |
| [文档索引](docs/README.md) | 使用指南、内部设计和 Windows 机制参考 |
| [构建 DLL 与 Python wheel](docs/guide.md#构建-dll-与-python-wheel) | 工具链要求、Windows 构建及打包方式 |
| [安装与运行](docs/guide.md#运行环境) | Windows、Wine 与 Docker 部署 |
| [Python 接口与示例](docs/python.md) | 装载、函数调用、hooks、暂停与继续 |
| [架构设计](docs/architecture.md) | HOST/GUEST 交接、平台范围与模块职责 |

WinUc 基于 [Unicorn Engine 2.1.4](https://github.com/unicorn-engine/unicorn/tree/2.1.4)。
