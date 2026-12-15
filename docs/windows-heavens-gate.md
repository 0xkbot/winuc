# Windows 天堂之门与 WoW64 跨模式执行

本文说明 x64 Windows 中同一用户线程执行 x86、转入 x64、再返回 x86 的处理器机制，以及 Windows 系统模块如何使用这一机制。Heaven’s Gate（天堂之门）指其中的跨模式执行能力；WoW64 还负责装载、调用转换、线程现场、异常及系统回调。本文是 Windows 平台机制文档，不定义 WinUc 的支持范围或后端接口。

公开语义引用 Microsoft 文档，指令语义引用 Intel 手册。内部模块关系采用公开系统模块分析中的符号说明：[WoW64 internals](https://wbenny.github.io/2018/11/04/wow64-internals.html) 的观察平台为 Windows 10 build 18247；[Mandiant 的 WoW64 模块分析](https://cloud.google.com/blog/topics/threat-intelligence/wow64-subsystem-internals-and-hooking-techniques/)补充系统服务转换路径。

本文提炼职责和执行关系，不把内部函数名、段选择子数值、TLS 槽位、偏移或服务号定义为跨版本 ABI。异常细节沿用 [Windows 异常处理流程](windows-exceptions/README.md) 中注明版本的真实系统模块观察。

## 阅读导航

| 阅读目标 | 章节 |
|---|---|
| 区分 CPU 模式与 WoW64 系统职责 | [处理器机制](#处理器如何执行两种代码)、[模块分工](#windows-模块分工) |
| 理解线程初态及现场归属 | [初始化](#初始化与第一段-x86-执行)、[线程、栈和现场](#线程栈和现场的归属) |
| 跟随一次系统服务调用 | [完整往返](#一次-x86-系统服务的完整往返)、[参数转换](#参数转换与原生调用)、[返回](#返回-x86-与继续执行) |
| 区分异常、系统回调与自行跨模式执行 | [异常恢复](#异常与非局部恢复)、[APC 与回调](#apc系统回调与嵌套执行)、[运行环境边界](#自行跨模式执行与系统运行环境的边界) |

## 处理器如何执行两种代码

x64 Windows 已建立 IA-32e 模式。WoW64 的 x86 代码在其中的 compatibility mode 执行，x64 代码在 64-bit mode 执行。二者使用同一线程和进程地址空间；转换不创建进程、线程或另一套页表。

| 执行方式 | 当前代码段属性 | 主要寻址与译码行为 |
|---|---|---|
| 普通 x86 compatibility mode | `CS.L=0`、`CS.D=1` | x86 译码，默认 32 位地址和操作数 |
| 64-bit mode | `CS.L=1`、`CS.D=0` | x64 译码，默认 64 位地址、32 位操作数，具体指令可选择其他宽度 |

段选择子通过 GDT/LDT 定位描述符，描述符的属性决定代码执行方式。重新装载 CS 的远控制转移可切换子模式；普通近跳转只改变指令位置。处理器按指令形式处理目标描述符、权限和返回帧，不依据 PE 头或目标地址是否高于 4 GB 选择译码方式。依据见 [Intel 架构手册](https://www.intel.com/content/www/us/en/developer/articles/technical/intel-sdm.html)和 [CALL 指令](https://github.com/intel/SDM/blob/main/data/sdm/CALL.docbook)。

所引 Windows 10 模块中的 x86 / x64 用户代码选择子为 `0x23` / `0x33`，两者 RPL 均为 3。模式转换与用户态进入内核态是两个执行边界。[模块观察](https://wbenny.github.io/2018/11/04/wow64-internals.html#entering-32-bit-mode)。

同一字节序列可有不同含义。例如 `48 89 C8` 在 x86 中可解释为 `dec eax; mov eax, ecx`，在 x64 中为 `mov rax, rcx`。混合代码区按到达该处的实际 CPU 模式解释。

从兼容模式发出的普通直接远调用，其目标偏移只有 16/32 位编码；进入 x64 的第一落点与随后可使用的完整 64 位地址是两个问题。x64 模式下，地址仍须满足实际映射、权限和处理器的规范地址规则。[Intel CALL 指令](https://github.com/intel/SDM/blob/main/data/sdm/CALL.docbook)。

## Windows 模块分工

| 模块或层次 | 位数 | 职责 |
|---|---|---|
| 应用、普通 Win32 DLL | x86 | 执行应用逻辑和自身的用户态实现，按 x86 ABI 调用服务入口 |
| `ntdll.dll` 的 x86 版本 | x86 | x86 NT 服务入口、运行库、装载器及 x86 用户分派入口 |
| `wow64cpu.dll` | x64，包含转换入口所需的混合代码 | CPU 执行环境转换，保存和恢复 x86 现场，提供部分服务的快速转换 |
| `wow64.dll` | x64 | WoW64 初始化、NT 服务转换和跨架构运行基础设施 |
| `wow64win.dll` | x64 | Win32k 服务的参数及相关回调数据转换 |
| `ntdll.dll` 的原生版本 | x64 | 原生装载和运行支持、NT 服务入口、原生异常/APC/系统回调分派 |
| `ntoskrnl.exe` / Win32k | 内核态 x64 | 真实内核服务、线程调度、对象及系统资源管理 |

Microsoft 对三个 WoW64 DLL 的职责定义见 [WoW64 实现细节](https://learn.microsoft.com/en-us/windows/win32/winprog64/wow64-implementation-details)。x64 上普通 x86 指令由处理器直接执行，不需要逐条软件解释；转换成本主要产生在跨架构边界，见 [WoW64 性能与内存](https://learn.microsoft.com/en-us/windows/win32/winprog64/performance-and-memory-consumption)。

不能把上述关系理解为所有 x86 API 都调用一次同名 x64 API。普通用户态函数可在 x86 DLL 内完成；需要系统服务的调用才进入相应转换路径。

## 初始化与第一段 x86 执行

WoW64 进程包含原生 ntdll 和 WoW64 运行环境。系统先建立原生启动条件，再准备 x86 装载器所需现场；应用入口之前仍有 x86 装载初始化。Microsoft 对 x86 ntdll 的装载和初始化职责说明见 [WoW64 实现细节](https://learn.microsoft.com/en-us/windows/win32/winprog64/wow64-implementation-details)。

内部调用关系可表示为：

```text
原生 ntdll 装载初始化
  → wow64!Wow64LdrpInitialize
  → 进程及线程的 WoW64 初始化
  → 准备 x86 初始 PC、SP 和入口参数
  → wow64!RunCpuSimulation
  → wow64cpu!BTCpuSimulate / RunSimulatedCode
  → x86 ntdll 的装载初始化
  → 应用的 x86 执行
```

`wow64.dll` 通过 `BTCpu*` 接口族调用 `wow64cpu.dll`。本文将后者称为 WoW64 的 CPU 层：`BTCpuGetBopCode` 提供转换入口，`BTCpuSimulate` 衔接执行，另有初始化、现场读写和一致状态恢复接口。调用关系见 [Windows 10 build 18247 的 CPU 模块观察](https://wbenny.github.io/2018/11/04/wow64-internals.html#initialization-of-the-wow64-process)。

## 线程、栈和现场的归属

| 对象或状态 | 维护者与用途 | 生命周期或有效边界 |
|---|---|---|
| 真实线程、调度和地址空间 | Windows 内核；承载两种用户执行方式 | 对应线程或进程存活期间 |
| x86 应用栈与额外原生栈 | Windows / WoW64；分别承载对应调用帧及转换工作 | 由系统按线程管理，当前栈随执行路径变化 |
| TEB32 与原生 TEB | Windows；提供对应架构的线程环境视图 | 对应线程存活期间，字段按实际系统行为更新 |
| x86 CPU 保存区 | WoW64 CPU 层；在转换、分派和恢复边界保存 x86 现场 | 内容含义取决于当前转换阶段 |
| 原生 `CONTEXT` | 捕获、异常或现场操作的产生方；表达 x64 架构现场 | 本次操作规定的有效范围 |
| 服务参数及临时转换对象 | 本次服务转换路径；供原生服务消费或回写 | 当前服务及其实际嵌套调用期间 |

WoW64 为线程分配额外的 64 位栈，见 [Microsoft 内存说明](https://learn.microsoft.com/en-us/windows/win32/winprog64/performance-and-memory-consumption)。额外栈是系统运行环境的一部分，不是远跳转指令自动分配的内存。

TEB32 与原生 TEB 是不同架构视图，改写 CS 不会自动复制其字段。Microsoft 对两者历史位置关系明确限定了版本，见 [TEB 调试说明](https://learn.microsoft.com/en-us/windows/win32/debug/thread-environment-block--debugging-notes-)。

`WOW64_CONTEXT` 表达 x86 寄存器，不能完整表达 x64 的 `RIP`、`RSP` 和扩展寄存器。结构定义见 [WOW64_CONTEXT](https://learn.microsoft.com/en-us/windows/win32/api/winnt/ns-winnt-wow64_context)。

运行中的寄存器与边界保存区也不能无条件视为两份同步快照；读取哪份现场，要按相应接口及暂停状态解释。[Wow64GetThreadContext](https://learn.microsoft.com/en-us/windows/win32/api/wow64apiset/nf-wow64apiset-wow64getthreadcontext)。

## 一次 x86 系统服务的完整往返

下图是职责链，普通 C 调用、跳转、现场恢复和系统调用分别保留各自语义：

```mermaid
sequenceDiagram
    participant A as x86 调用方
    participant S as x86 服务入口
    participant C as wow64cpu
    participant W as wow64 / wow64win
    participant N as 原生 ntdll
    participant K as x64 内核
    A->>S: 按 x86 ABI 调用
    S->>C: 服务标识、x86 栈与转换入口
    C->>C: 转入 x64、切换工作栈、保存所需 x86 现场
    alt 通用服务转换
        C->>W: 服务标识与 x86 参数区
        W->>W: 按服务定义转换参数和结构体
        W->>N: 原生 NT 调用
        N->>K: 系统调用
        K-->>N: 原生结果
        N-->>W: 状态和输出
        W-->>C: 转换后的 x86 可见结果
    else TurboThunk
        C->>C: 执行该服务的快速参数转换
        C->>K: 系统调用
        K-->>C: 原生结果
        C->>C: 处理该服务的输出
    end
    C->>C: 恢复本次 x86 续行现场
    C-->>S: 返回 x86 服务入口的续行位置
    S-->>A: 按 x86 ABI 返回
```

Microsoft 定义 WoW64 在用户态完成调用转换，再执行原生系统调用。[WoW64 实现细节](https://learn.microsoft.com/en-us/windows/win32/winprog64/wow64-implementation-details)。

在公开系统模块观察中，`CpupReturnFromSimulatedCode` 是普通系统服务路径转回 x64 后的现场衔接位置。它取得 x86 参数区并保存续行状态；通用路径进入 `Wow64SystemServiceEx`，快速路径在 `wow64cpu` 内完成。`TurboThunkDispatch` 为快速转换分派提供目标，见 [Mandiant 模块分析](https://cloud.google.com/blog/topics/threat-intelligence/wow64-subsystem-internals-and-hooking-techniques/)。

因此，不能用“全部经过 `Wow64SystemServiceEx`”或“全部调用原生 ntdll 同名导出”概括 WoW64。快速路径改变实现经过的模块，不改变系统服务需要满足的参数与结果语义。

## 参数转换与原生调用

`Wow64SystemServiceEx` 按服务标识分派到专用转换例程，常见 `wh*` 符号，输入来自 x86 参数区。[Windows 10 服务表观察](https://wbenny.github.io/2018/11/04/wow64-internals.html#wow64wow64systemserviceex)。这些例程服务于具体接口，不是调用任意 x64 函数的通用桥。

Windows 使用 LLP64：`int`、`long` 和 `DWORD` 在 x64 仍为 32 位，指针和指针精度类型扩大为 64 位。[Microsoft 数据模型](https://learn.microsoft.com/en-us/windows/win32/winprog64/abstract-data-models)。由此可区分：

| 参数内容 | 转换要解决的问题 |
|---|---|
| 普通整数、标志、枚举 | 目标类型的实际位宽及符号属性 |
| 指针、`SIZE_T`、指针精度整数 | 宽度、地址表示和结果是否可由 x86 表达 |
| 包含指针的结构体 | 成员偏移、对齐、嵌套布局和输出回写 |
| 输入/输出长度及结果对象 | 区分 x86 容量与原生布局需要的空间 |
| 句柄及特殊值 | 按接口要求解释扩展方式，保留特殊值含义 |

转换入口后的原生函数调用遵守 Windows x64 ABI：前四个整数/指针参数使用 `RCX`、`RDX`、`R8`、`R9`；浮点参数按位置使用 `XMM0` 至 `XMM3`；调用方提供 32 字节 shadow space，普通调用点在 `call` 前满足 16 字节栈对齐。后续参数置于栈上，普通整数/指针结果通过 `RAX` 返回。[x64 调用约定](https://learn.microsoft.com/en-us/cpp/build/x64-calling-convention)。

这些是函数 ABI。CPU 的远控制转移不自动完成参数编排、非易失寄存器保存或结构体转换。系统调用入口还有独立的处理器和 Windows 约定，不能把普通函数 ABI 与内核入口协议混用。

## 返回 x86 与继续执行

返回时必须同时衔接三件事：服务返回值和输出已经具有 x86 可见含义；恢复正确的 x86 PC/SP 与所需寄存器；服务入口按自身 x86 ABI 返回原调用方。原生函数的一次近返回，只会回到它的原生调用者，不会自动完成后两件事。

所引模块的普通恢复使用远跳转，重置现场时可使用中断返回形式。CPU 层按本次状态恢复，而不是重新初始化线程。[Windows 10 返回路径观察](https://wbenny.github.io/2018/11/04/wow64-internals.html#entering-32-bit-mode)。

远返回的操作数宽度必须由实际指令形式解释。x64 近返回通常为 64 位操作，但远返回默认操作数大小仍为 32 位；不能只看到 `retf` 助记符就推断弹出槽位和帧形状。[Intel RET 指令](https://github.com/intel/SDM/blob/main/data/sdm/RET.docbook)。

## 异常与非局部恢复

硬件故障由原生异常机制承载，再按来源和 WoW64 状态决定是否进入 x86 分派。Microsoft 的公开语义见 [WoW64 异常处理](https://learn.microsoft.com/en-us/windows/win32/winprog64/exception-handling-under-wow64)。

在已有 Windows 11 23H2 系统模块观察中，原生 ntdll 的异常入口经 `Wow64PrepareForException` 调用 CPU 一致状态恢复逻辑；`BTCpuResetToConsistentState` 将 x86 来源的处理器现场整理到 WoW64 保存区。

后续经实际原生异常帧进入 `Wow64PassExceptionToGuest`，建立 x86 异常记录、现场和分派入口，再恢复 x86 执行。完整记录转换、原生展开与 x86 `NtContinue` 往返见 [WoW64 异常完整往返](windows-exceptions/wow64.md#wow64-x86-的完整往返)。

x64 的展开依赖函数表和展开信息，x86 的传统 SEH 使用异常注册链。恢复和展开都必须消费所属架构的现场；不能把 `WOW64_CONTEXT` 当成原生 `CONTEXT`，或把一条正常远返回路径当成异常展开协议。[x64 异常处理](https://learn.microsoft.com/en-us/cpp/build/exception-handling-x64)。

## APC、系统回调与嵌套执行

APC、异常和内核发起的用户回调分别有自己的分派路径，它们不是普通服务返回的别名。原生 ntdll 的相应分派入口与 WoW64 的转换设施共同衔接到 x86 用户执行；需要返回原先执行链时，还要保留该类分派自身的返回关系。

对普通用户 APC，排队和交付受 APC 契约控制；`QueueUserAPC` 文档特别指出跨位数地址问题。不能仅因线程执行过 x64 代码，就把任意架构的函数地址直接当成兼容的 APC 回调。[QueueUserAPC](https://learn.microsoft.com/en-us/windows/win32/api/processthreadsapi/nf-processthreadsapi-queueuserapc)。

GUI 系统回调还涉及 Win32k 与用户态之间的数据转换，属于 `wow64win` 的职责范围。应用回调可以再次调用系统服务，因此实际执行可形成嵌套的 x86 / 原生调用链。普通回调返回、内核回调返回和异常恢复各自沿真实系统帧完成，不存在由改写 CS 自动建立的统一回调返回协议。

系统 callback 的异常边界见 [Windows 系统 callback 边界](windows-exceptions/boundaries.md#系统-callback-边界)；模块职责见 [WoW64 实现细节](https://learn.microsoft.com/en-us/windows/win32/winprog64/wow64-implementation-details)。

## 自行跨模式执行与系统运行环境的边界

自行转入 x64 只改变 CPU 执行方式。它不会自动进入 WoW64 服务分派，也不会自动建立与 `BTCpuSimulate` 相同的栈、保存区或异常帧关系。调用者实际经过哪些系统入口，就只能依赖那些入口已有的契约。

能执行 x64 指令也不等于普通 x86 装载器支持任意 x64 DLL。Microsoft 明确限定普通进程与 DLL 的位数匹配；WoW64 的原生系统组件属于系统运行环境。[进程互操作](https://learn.microsoft.com/en-us/windows/win32/winprog64/process-interoperability)。

同一地址空间允许两种执行方式访问实际存在的映射，但 x86 指针仍受其表示宽度约束。Windows 对 WoW64 的用户地址空间和系统占用有独立管理，转换不意味着为应用开放全部原生用户地址范围。[WoW64 内存说明](https://learn.microsoft.com/en-us/windows/win32/winprog64/performance-and-memory-consumption)。

观察混合执行时，CPU 当前模式、调试器的寄存器视图与调用栈视图也应分别理解。64 位 WinDbg 支持查看 WoW64 两种视图；`!wow64exts.sw` 改变调试器视图，`!wow64exts.k` 显示混合栈，它们不是让目标线程执行跨模式指令的接口。[调试 WoW64](https://learn.microsoft.com/en-us/windows/win32/winprog64/debugging-wow64)。
