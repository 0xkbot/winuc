# WoW64 跨模式执行、系统服务与异常转换

本文说明处理器模式、WoW64 系统模块、启动、服务调用及返回，以及 APC、系统回调和异常的跨架构往返。Heaven’s Gate（天堂之门）指同一用户线程在 x86 与 x64 之间跨模式执行的能力。通用异常搜索见[异常分派与搜索](exception.md)，系统恢复入口见[展开与恢复](unwind.md#恢复执行的实际边界)。

模块标识、平台与版本边界见[Windows 机制总览](../windows.md#平台与版本依据)。本页保留对应系统模块观察和公开接口依据。

本文记录 Windows/Wine 系统机制。WinUc 的混合位数执行范围见 [Python 接口](../python.md#构造)及[异常处理范围](../modules/L2-runtime/exception.md#异常处理范围)。

## 跨模式执行与 WoW64

先区分处理器模式切换与 Windows 的系统职责，再跟随初始化、服务调用及返回过程，明确各层持有的线程现场和调用帧。本页的 WoW64 CPU 层指 Windows 的系统组件；其模式转换和保存区描述系统执行，不代表应用另建了一个仿真 CPU 或另一条真实线程。

### 处理器如何执行两种代码

x64 Windows 已建立 IA-32e 模式。WoW64 的 x86 代码在其中的 compatibility mode 执行，x64 代码在 64-bit mode 执行。二者使用同一线程和进程地址空间；转换不创建进程、线程或另一套页表。

| 执行方式 | 当前代码段属性 | 主要寻址与译码行为 |
|---|---|---|
| 普通 x86 compatibility mode | `CS.L=0`、`CS.D=1` | x86 译码，默认 32 位地址和操作数 |
| 64-bit mode | `CS.L=1`、`CS.D=0` | x64 译码，默认 64 位地址、32 位操作数，具体指令可选择其他宽度 |

段选择子通过 GDT/LDT 定位描述符，描述符的属性决定代码执行方式。重新装载 CS 的远控制转移可切换子模式；普通近跳转只改变指令位置。处理器按指令形式处理目标描述符、权限和返回帧，不依据 PE 头或目标地址是否高于 4 GB 选择译码方式。依据见 [Intel 架构手册](https://www.intel.com/content/www/us/en/developer/articles/technical/intel-sdm.html)和 [CALL 指令](https://github.com/intel/SDM/blob/main/data/sdm/CALL.docbook)。

N23-32 / C23 的 x86 / x64 用户代码选择子为 `0x23` / `0x33`，两者 RPL 均为 3；所引 Windows 10 模块也有相同观察。模式转换与用户态进入内核态是两个执行边界。[Windows 10 模块观察](https://wbenny.github.io/2018/11/04/wow64-internals.html#entering-32-bit-mode)。

同一字节序列可有不同含义。例如 `48 89 C8` 在 x86 中可解释为 `dec eax; mov eax, ecx`，在 x64 中为 `mov rax, rcx`。混合代码区按到达该处的实际 CPU 模式解释。

从兼容模式发出的普通直接远调用，其目标偏移只有 16/32 位编码；进入 x64 的第一落点与随后可使用的完整 64 位地址是两个问题。x64 模式下，地址仍须满足实际映射、权限和处理器的规范地址规则。[Intel CALL 指令](https://github.com/intel/SDM/blob/main/data/sdm/CALL.docbook)。

### 天堂之门的影响与调用责任

天堂之门通过远控制转移装载目标代码段，使同一真实线程从 compatibility mode 进入 64-bit mode，或沿相应返回路径切回。切入 x64 后，处理器按 x64 规则译码，并具备完整高地址寻址能力；模块仍可以是承载这段机器码的 PE32。CPU 不根据函数原型或 PE 头选择执行模式。因此，判断一次高地址访问是否成立，先跟随实际的模式切入和返回路径，再分析地址在寄存器、内存和调用参数中的传递。

| 涉及的状态 | 模式切换的实际影响及后续责任 |
|---|---|
| 译码、寄存器与寻址 | 目标 CS 描述符决定执行子模式；进入 x64 后可使用完整地址和扩展寄存器，具体操作仍按指令语义执行。64 位地址的存储表示与 CPU 当前模式分别处理 |
| PC、SP 与返回关系 | 本次远控制转移按其指令形式消费目标与返回帧；它不分配新栈，也不自动准备某个函数的参数、shadow space 或栈对齐。普通近返回仍按当前模式执行，跨模式返回由实际远转移或系统现场恢复完成；相关栈与返回关系由调用点及返回代码承担 |
| 地址空间与内存 | 仍是同一进程、同一套映射；已有高低地址的内容、权限和资源归属保持原样。切回 x86 后，完整地址可以继续作为数据保存，后续实际高地址访问仍需在 x64 模式执行 |
| TEB、TLS 与错误值 | 同一真实线程的 TEB32、TEB64 及系统模块数据继续存在。改变 CS 不复制栈边界、TLS 数据或错误值；实际代码按其架构的 TEB 访问方式定位字段，系统路径中的更新仍由该路径完成 |
| 函数 ABI 与系统服务 | 原型规定参数、结构布局和返回值的交付方式，不提供 CPU 的高地址寻址能力。进入 x64 后调用函数时，调用点仍需满足该目标的实际 ABI；原 x86 导入不会因执行过 x64 而自动变成同名 x64 入口 |
| 异常与展开 | 故障现场由实际发生时的执行模式产生；系统按真实分派路径及调用帧处理。远转移本身不生成 AMD64 展开信息，也不自动建立 WoW64 服务转换所需的工作帧 |

原 x86 API 和服务仍沿原调用流程正常使用：调用原 x86 入口时，以其对应执行模式和 ABI 进入；WoW64 的系统服务转换再进入原生 64 位代码，处理参数并恢复原 x86 续行。应用自行进入的 x64 片段则沿自己建立的返回关系继续。两种路径都可以属于原来的调用链，不能据此把该调用链的全部执行限定为 x86 模式。系统转换的动作与责任见下文[完整往返](#一次-x86-系统服务的完整往返)，函数 ABI 见[参数转换与原生调用](#参数转换与原生调用)。

### Windows 模块分工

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

### 初始化与第一段 x86 执行

WoW64 进程包含原生 ntdll 和 WoW64 运行环境。普通 x86 线程先建立原生启动条件，再准备 x86 装载器所需现场。x86 应用入口之前，x86 装载器为本线程发布 PE32 模块的静态 TLS。线程后续进入 AMD64 时仍可从原 TEB32 读取该模块的 TLS 块。 [WoW64 实现细节](https://learn.microsoft.com/en-us/windows/win32/winprog64/wow64-implementation-details) · [PE 静态 TLS](https://learn.microsoft.com/en-us/windows/win32/debug/pe-format#the-tls-section)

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

Windows 11 23H2 的 W23 中，`Wow64LdrpInitialize` 在建立普通 x86 线程现场前调用 `Run64IfContextIs64`。该分支根据原生启动现场和原生装载器里的映像判定入口。判定为已有 AMD64 映像的原生入口时，控制流返回原生装载器，跳过普通 x86 启动链及随该链执行的 PE32 静态 TLS 安装。此结论来自 W23 与 N23-32 的静态追踪。已走过 x86 启动、后来改变 CPU 模式的同一真实线程继续使用原来的 PE32 静态 TLS。 [W23 映像](https://msdl.microsoft.com/download/symbols/wow64.dll/FD0387EE57000/wow64.dll) · [W23 符号](https://msdl.microsoft.com/download/symbols/wow64.pdb/E96E776F498056AFAA3F32437D2107EF1/wow64.pdb) · [N23-32 映像](https://msdl.microsoft.com/download/symbols/ntdll.dll/4009274B1b2000/ntdll.dll)

#### 原生工作帧与首次安装现场

C23 的 `BTCpuSimulate` 位于 RVA `0x11c0`，进入 `0x1d70` 的循环并调用 `RunSimulatedCode`（RVA `0x1650`）。后者先在原生工作栈保存调用者的非易失寄存器，再取得线程 CPU 保存区和分派表：

```asm
; C23，RVA 0x1650 起，x64 译码
push r15
push r14
push r13
push r12
push rbx
push rsi
push rdi
push rbp
sub  rsp, 68h
mov  r12, qword ptr gs:[30h]       ; TEB64
lea  r15, [TurboThunkDispatch]     ; 表位于本模块 RVA 0x4770
mov  r13, qword ptr [r12+1488h]    ; 本线程 CPU 保存区
add  r13, 80h
```

上述 `lea` 用符号表示原指令的 RIP 相对目标。后文所有 `r13` 偏移均相对这里调整后的指针，不是 `WOW64_CONTEXT` 结构起点的偏移。此路径以 `[r13+3Ch]` 保存 x86 EIP、`[r13+48h]` 保存 ESP、`[r13+34h]` 保存 EAX、`[r13+44h]` 保存 EFLAGS；reset 标志位于 `[r13-80h]` 的 bit 0。

首次进入时，CPU 保存区交付前面已准备的 x86 初始现场；后续普通服务往返则交付保存的续行及服务结果。两者都进入[返回 x86 与继续执行](#返回-x86-与继续执行)所述的安装路径，依据 reset 标志选择远跳转或 `iretq`，到达所需 x86 入口。

### 线程、栈和现场的归属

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

前述原生工作帧在本次 x86 执行期间保持存活。CPU 层进入 x86 前以 `r14` 持有原生工作栈位置；x86 普通指令无法直接使用 `r14`、`r13`、`r15`，系统转换入口沿这些寄存器重新定位原生栈、CPU 保存区和分派表。普通服务转换回到同一个原生工作帧继续；异常经过真实原生展开时，工作帧和重新进入循环的关系见[硬件异常的原生准备与展开](#硬件异常的原生准备与展开)。这些是系统 WoW64 路径的内部约定，应用自行进入 x64 不会自动取得同样的运行条件。

### 一次 x86 系统服务的完整往返

完整执行从 x64 CPU 层安装 x86 现场开始，随后在同一真实线程上循环。下图是职责链，普通 C 调用、跳转、现场恢复和系统调用分别保留各自语义：

```mermaid
sequenceDiagram
    participant A as x86 调用方
    participant S as x86 服务入口
    participant C as wow64cpu
    participant W as wow64 / wow64win
    participant N as 原生 ntdll
    participant K as x64 内核
    C->>C: 建立原生工作帧、取得 CPU 保存区
    C->>C: 安装 x86 现场，以远跳转 / iretq 进入 CS=0x23
    C->>A: x86 装载初始化后执行应用
    A->>S: 按 x86 ABI 调用
    S->>C: 服务标识、x86 栈与转换入口
    C->>C: 远跳转进入 CS=0x33，此时仍使用 x86 栈
    C->>C: 交换 R14 / RSP，保存所需 x86 现场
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
    C->>C: 恢复本次 x86 续行，以远跳转 / iretq 进入 CS=0x23
    C-->>S: 返回 x86 服务入口的续行位置
    S-->>A: 按 x86 ABI 返回
```

Microsoft 定义 WoW64 在用户态完成调用转换，再执行原生系统调用。[WoW64 实现细节](https://learn.microsoft.com/en-us/windows/win32/winprog64/wow64-implementation-details)。

#### x86 服务入口与远跳转

N23-32 的 `NtMapViewOfSection` 位于 RVA `0x770c0`，服务桩执行：

```asm
mov  eax, 28h                       ; 此版本的服务标识
mov  edx, Wow64SystemServiceCall
call edx
ret  28h
```

这里 `Wow64SystemServiceCall` 表示服务桩实际调用的 RVA `0x9a9e0`，其机器码是经 `Wow64Transition` 槽（RVA `0x132224`）的间接跳转。槽由运行期初始化，磁盘映像中的初值不是可执行目标。服务号 `0x28` 只定位本版本的这个服务，不作为其他版本的编号依据。

C23 的快速转换入口位于 RVA `0x7000`，包含两种模式的连续指令：

```asm
; RVA 0x7000，x86 译码；目标为本模块 RVA 0x7009
jmp 33h:transition64

; RVA 0x7009，x64 译码
transition64:
jmp qword ptr [r15+0F8h]
```

远跳转只将 CS 和指令位置改为 x64 目标，RSP 仍指向 x86 栈。`[r15+0F8h]` 将执行交给 `CpupReturnFromSimulatedCode` 对应的现场衔接路径，C23 中位于 RVA `0x1779`。这次模式变化仍在用户态，尚未进入内核。

C23 还保留 RVA `0x3010` 的位置相对转换入口。它在 x86 栈上临时构造选择子 `0x33` 和本模块 RVA `0x3024` 的远指针，经 `jmp fword ptr [esp]` 进入 x64；落点用 `add rsp, 8` 消费临时操作数，再跳到同一个 `0x1779`。两种入口汇合后使用相同的工作栈交换和续行保存。

#### 工作栈交换与 x86 续行保存

设进入转换入口时 x86 ESP 为 `S`，栈上内容沿真实调用关系排列：

| 地址 | 内容与消费者 |
|---|---|
| `S` | `call edx` 压入的返回地址；CPU 层保存为 x86 EIP，随后返回服务桩的 `ret 28h` |
| `S+4` | 应用调用服务桩时压入的返回地址；由服务桩的 x86 `ret` 消费 |
| `S+8` 起 | 服务实参；由具体服务转换例程按 x86 参数布局读取 |

C23 的 RVA `0x1779` 起执行：

```asm
xchg r14, rsp                     ; RSP 恢复原生工作栈，R14 取得 S
mov  r8d, dword ptr [r14]          ; 服务桩续行
add  r14, 4
mov  dword ptr [r13+3Ch], r8d      ; 保存 x86 EIP = [S]
mov  dword ptr [r13+48h], r14d     ; 保存 x86 ESP = S+4
lea  r11, [r14+4]                 ; 参数区 = S+8
```

之后将 EDI、ESI、EBX、EBP 写入保存区，通过 `pushfq / pop r8` 取得本路径标志并写入 `[r13+44h]`。此处保存的是服务转换边界所需的现场；普通路径并未捕获每个寄存器和全部扩展状态。x86 现场与保存区是否有效、由谁更新，须按当前边界解释。

#### 服务分派与原生结果

CPU 层以 EAX 中编码的高 16 位选择 TurboThunk 项：

```asm
mov ecx, eax
shr ecx, 10h
jmp qword ptr [r15+rcx*8]
```

该索引用于快速转换分派，不能将右移结果直接解释为 NT 服务号。通用路径在 C23 RVA `0x17af` 起执行：

```asm
mov  ecx, eax                     ; 编码的服务标识
mov  rdx, r11                     ; 原 x86 参数区
call qword ptr [Wow64SystemServiceEx]
mov  dword ptr [r13+34h], eax      ; 保存 x86 可见返回值
jmp  restore_x86                  ; 本模块 RVA 0x167f
```

`call` 的内存目标是导入的 `wow64!Wow64SystemServiceEx`。该函数按具体服务转换参数、调用原生服务并处理输出；TurboThunk 则在 `wow64cpu` 内完成对应服务的快速转换和系统调用。真正执行原生系统调用时才跨越用户态 / 内核态边界，内核返回后先继续原生转换代码，再恢复 x86。公开模块分析见 [Mandiant 的 WoW64 分派说明](https://cloud.google.com/blog/topics/threat-intelligence/wow64-subsystem-internals-and-hooking-techniques/)。

因此，不能用“全部经过 `Wow64SystemServiceEx`”或“全部调用原生 ntdll 同名导出”概括 WoW64。快速路径改变实现经过的模块，不改变系统服务需要满足的参数与结果语义。

### 参数转换与原生调用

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

### 返回 x86 与继续执行

返回时必须同时衔接三件事：服务返回值和输出已经具有 x86 可见含义；恢复正确的 x86 PC/SP 与所需寄存器；服务入口按自身 x86 ABI 返回原调用方。原生函数的一次近返回，只会回到它的原生调用者，不会自动完成后两件事。

#### 常规恢复：先安装 x86 栈，再远跳转

C23 的恢复入口位于 RVA `0x167f`，先取出并清除 reset 标志，根据原值选择恢复路径：

```asm
restore_x86:
btr dword ptr [r13-80h], 0
jb  reset_state                   ; 本模块 RVA 0x16be
```

普通路径从保存区恢复 EDI、ESI、EBX、EBP、EAX，然后执行：

```asm
; C23，RVA 0x169b 起，仍按 x64 译码
mov r14, rsp
mov dword ptr [rsp+4], 23h         ; 远指针的 16 位 CS，其上两个字节不消费
mov r8d, 2Bh
mov ss, r8w
mov r9d, dword ptr [r13+3Ch]       ; x86 EIP
mov dword ptr [rsp], r9d
mov esp, dword ptr [r13+48h]       ; 先恢复 x86 栈，RSP 高位随 32 位写入清零
jmp fword ptr [r14]               ; RVA 0x16bb，装入 EIP32 与 CS16
```

远指针保留在原生工作栈，`r14` 指向它。`mov esp` 执行后，栈已是 x86 栈，但 CPU 仍在 x64 模式；最后的远跳转才装入 `CS=0x23`，以 32 位兼容模式执行保存的 EIP。栈恢复由前面的指令承担，远跳转本身不切换 RSP。

对于前述 `NtMapViewOfSection`，保存的 EIP 为 N23-32 RVA `0x770cc`，对应 `ret 28h`；ESP 为 `S+4`，仍指向应用返回地址。服务桩的普通 x86 返回消费该地址并清理参数，应用由此继续原调用链。服务号、参数区和返回地址均沿本次真实调用使用，没有重新构造一条应用调用链。

#### reset 恢复：构造机器帧并执行 iretq

reset 路径从 C23 RVA `0x16be` 开始，恢复段相关状态、XMM0–XMM5、ECX、EDX 及普通路径恢复的通用寄存器，再在原生工作栈构造以下 `iretq` 帧。各槽宽度为 8 字节，CS / SS 消费槽中的选择子值：

| 相对当前 RSP 的偏移 | 内容 |
|---|---|
| `0x00` | 目标 RIP，由保存的 x86 EIP 零扩展取得 |
| `0x08` | CS，值为 `0x23` |
| `0x10` | 目标 RFLAGS，取自保存的 x86 EFLAGS |
| `0x18` | 目标 RSP，由保存的 x86 ESP 零扩展取得 |
| `0x20` | SS，值为 `0x2b` |

本路径也先以 `mov r14, rsp` 保留原生工作栈位置。RVA `0x1777` 的 `iretq`（字节 `48 CF`）消费机器帧，一起安装控制现场并进入 x86；与常规路径不同，目标 RSP 由这条指令从帧中安装。帧中 EFLAGS 使用进入该路径时读取的值，随后代码对保存区副本清除 TF，不能将两者误作同一次字段更新。

异常是一条实际的 reset 来源：C23 `BTCpuResetToConsistentState` 在 RVA `0x1e02` 对 CPU 标志置 bit 0，先从异常交付的现场保存 x86 状态，再衔接原生异常处理。Windows 完成分派准备及实际展开后，CPU 循环读取准备好的 x86 现场并进入这条恢复路径；完整异常时序见[硬件异常的原生准备与展开](#硬件异常的原生准备与展开)。首次执行或其他现场安装也消费当次实际标志和目标现场，不根据“首次进入”另行推断恢复分支。[Windows 10 恢复路径观察](https://wbenny.github.io/2018/11/04/wow64-internals.html#entering-32-bit-mode)也记录了远跳转和 reset 两条路径。

远返回的操作数宽度必须由实际指令形式解释。x64 近返回通常为 64 位操作，但远返回默认操作数大小仍为 32 位；不能只看到 `retf` 助记符就推断弹出槽位和帧形状。[Intel RET 指令](https://github.com/intel/SDM/blob/main/data/sdm/RET.docbook)。

### APC、系统回调与嵌套执行

APC、异常和内核发起的用户回调分别有自己的分派路径，它们不是普通服务返回的别名。原生 ntdll 的相应分派入口与 WoW64 的转换设施共同衔接到 x86 用户执行；需要返回原先执行链时，还要保留该类分派自身的返回关系。

对普通用户 APC，排队和交付受 APC 契约控制；`QueueUserAPC` 文档特别指出跨位数地址问题。不能仅因线程执行过 x64 代码，就把任意架构的函数地址直接当成兼容的 APC 回调。[QueueUserAPC](https://learn.microsoft.com/en-us/windows/win32/api/processthreadsapi/nf-processthreadsapi-queueuserapc)。

WoW64 为每次待返回的 x86 APC 保留原 x86 `CONTEXT` 的地址和对应的原生续行现场。Windows 10 和 Windows 11 23H2 的 `Wow64NtContinue` 先安装传入的 x86 现场，再以该地址查找系统保存的 APC 项。在回调中恢复异常现场时，传入的是该次异常的 `CONTEXT`，未命中时 APC 链保持原状。x86 APC 分派器随后提交原 `CONTEXT`，WoW64 摘除匹配项并按对应的原生现场继续等待路径。经普通 `QueueUserAPC` 交付后，受中断的可警报等待按系统契约报告 `WAIT_IO_COMPLETION`。 [Windows 10 wow64.dll](https://msdl.microsoft.com/download/symbols/wow64.dll/8C1A0C5B59000/wow64.dll) · [Windows 11 23H2 wow64.dll](https://msdl.microsoft.com/download/symbols/wow64.dll/FD0387EE57000/wow64.dll) · [QueueUserAPC](https://learn.microsoft.com/en-us/windows/win32/api/processthreadsapi/nf-processthreadsapi-queueuserapc)

固定 Wine 的 `wow64_NtContinueEx` 同样在找到匹配的 x86 `CONTEXT` 时才更新 APC 链并恢复对应的原生现场。受管 APC 回调中间提交的其它现场按普通 x86 续行处理，保留系统记录，供原 APC 分派帧恢复可警报等待并返回 `WAIT_IO_COMPLETION`。 [Wine 补丁](../../patches/wine/wow64-apc-continue/dlls/wow64/syscall.c.patch) · [APC 回归用例](../../tests/test_wow64_apc.py)

GUI 系统回调还涉及 Win32k 与用户态之间的数据转换，属于 `wow64win` 的职责范围。应用回调可以再次调用系统服务，因此实际执行可形成嵌套的 x86 / 原生调用链。普通回调返回、内核回调返回和异常恢复各自沿真实系统帧完成，不存在由改写 CS 自动建立的统一回调返回协议。

系统 callback 的异常边界见 [Windows 系统 callback 边界](exception.md#系统-callback-边界)；模块职责见 [WoW64 实现细节](https://learn.microsoft.com/en-us/windows/win32/winprog64/wow64-implementation-details)。

### 自行跨模式执行与系统运行环境的边界

自行转入 x64 只改变 CPU 执行方式。它不会自动进入 WoW64 服务分派，也不会自动建立与 `BTCpuSimulate` 相同的栈、保存区或异常帧关系。调用者实际经过哪些系统入口，就只能依赖那些入口已有的契约。

能执行 x64 指令也不等于普通 x86 装载器支持任意 x64 DLL。Microsoft 明确限定普通进程与 DLL 的位数匹配；WoW64 的原生系统组件属于系统运行环境。[进程互操作](https://learn.microsoft.com/en-us/windows/win32/winprog64/process-interoperability)。

同一地址空间允许两种执行方式访问实际存在的映射，但 x86 指针仍受其表示宽度约束。Windows 对 WoW64 的用户地址空间和系统占用有独立管理，转换不意味着为应用开放全部原生用户地址范围。[WoW64 内存说明](https://learn.microsoft.com/en-us/windows/win32/winprog64/performance-and-memory-consumption)。

观察混合执行时，CPU 当前模式、调试器的寄存器视图与调用栈视图也应分别理解。64 位 WinDbg 支持查看 WoW64 两种视图；`!wow64exts.sw` 改变调试器视图，`!wow64exts.k` 显示混合栈，它们不是让目标线程执行跨模式指令的接口。[调试 WoW64](https://learn.microsoft.com/en-us/windows/win32/winprog64/debugging-wow64)。

## WoW64 异常的跨架构往返

WoW64 运行在原生 x64 内核上，使用原生异常承载 x86 异常。Windows 维护 TEB32、x86 CPU 现场和原生转换状态；x86 应用的帧搜索依然由 x86 ntdll 沿 TEB32 注册链执行。[Exception Handling under WOW64](https://learn.microsoft.com/en-us/windows/win32/winprog64/exception-handling-under-wow64)。

正常跨模式返回与异常展开是不同的控制流程。x86 使用异常注册链，x64 使用函数表与展开信息；恢复和展开必须消费所属架构的现场，不能把 WOW64_CONTEXT 当成原生 CONTEXT，也不能把普通远返回当成异常展开协议。

### 分派与返回总览

硬件故障和软件提交使用不同入口，随后衔接到 x86 分派。下图概括各层职责；具体准备过程见后文。

```mermaid
sequenceDiagram
    participant X as x86 应用
    participant K as x64 内核
    participant N as x64 ntdll
    participant W as wow64 / wow64cpu
    participant D as x86 ntdll
    participant H as x86 VEH / 语言处理器 / VCH
    alt 硬件故障
        X->>K: x86 故障
        K->>N: 原生异常入口
        N->>W: Wow64PrepareForException / 调整转换状态
    else 软件提交
        X->>W: NtRaiseException / WoW64 系统调用转换
    end
    W->>W: 原生记录与 x86 现场转换、调试通知
    W->>X: 在 x86 栈构造 record32 / CONTEXT32 / 入口参数
    W->>D: 设置 x86 SP 与 Ntdll32KiUserExceptionDispatcher
    D->>H: RtlDispatchException：x86 向量链与 SEH 链
    alt 继续执行
        H-->>D: 修改 CONTEXT32 / 请求继续
        D->>W: NtContinue(CONTEXT32, FALSE)
        W->>W: 消费 x86 现场并恢复相应 CPU 状态
        W->>X: x86 续行
    else 选中处理目标
        H->>H: x86 RtlUnwind / 局部展开
        H->>W: 安装展开目标现场
        W->>X: x86 处理块
    else 未处理
        D->>W: NtRaiseException(record32, CONTEXT32, FALSE)
        W->>K: 第二次机会和系统错误处理
    end
```

### 硬件异常的原生准备与展开

W23 的硬件异常先经过原生分派与原生展开，再进入 x86 分派；软件 `NtRaiseException` 则可直接从 WoW64 系统调用转换进入 x86 分派。下面只展示硬件异常所经过的原生准备与展开：

```mermaid
sequenceDiagram
    participant N as x64 ntdll
    participant C as wow64cpu
    participant W as wow64
    participant X as x86 分派入口
    N->>W: Wow64PrepareForException
    W->>C: CpuResetToConsistentState / BTCpuResetToConsistentState
    C->>C: 从异常 AMD64 CONTEXT 保存 x86 现场到 CPU area
    C->>C: 原生工作现场改指 CpupReturnFromSimulatedCode 与原生栈
    C-->>N: 返回原生分派
    N->>C: 沿原生函数表搜索到 BTCpuSimulate 的 filter
    C->>W: filter 调用 Wow64PassExceptionToGuest
    W->>W: 转换 record32，建立 x86 用户分派帧
    W-->>C: filter 返回 EXECUTE_HANDLER
    C->>N: __C_specific_handler 发起真实原生展开
    N->>C: 到达 BTCpuSimulate 的处理目标
    C->>C: 回到模拟循环，安装准备好的 x86 PC/SP
    C->>X: KiUserExceptionDispatcher32
```

W23 的 `Wow64PrepareForException` RVA `0x1b0f0` 调用 `CpuResetToConsistentState`。C23 的 `BTCpuResetToConsistentState` RVA `0x1d90` 识别 x86 来源，调用 `RtlpWow64CtxFromAmd64` 保存现场，再把原生 `CONTEXT` 指到原生返回桩。`BTCpuSimulate` 的 scope filter 位于 C23 RVA `0x1d40`，`0x1d55` 调用 `Wow64PassExceptionToGuest`；W23 的该函数 RVA `0x175f0`，`0x1776b` 转换异常记录，`0x17777` 建立 x86 分派。filter 返回 1 后，原生 `__C_specific_handler` 展开到 C23 `0x1d77`，再由 `RunSimulatedCode` 安装 x86 分派现场。

Windows 11 23H2 的原生 APC 从被打断线程的 RSP 建立分派帧。`KiUserApcDispatcher` 进入 `Wow64ApcRoutine` 后，x86 回调沿 x86 ESP 执行，嵌套 WoW64 调用使用当时的原生 APC 栈作为工作栈。若 x86 回调产生硬件异常，原生 `RtlDispatchException` 在调用向量处理器后按 TEB64 范围搜索原生帧。工作栈在该范围之外时，搜索无法到达上图中的 WoW64 filter，也就无法进入 x86 VEH。此顺序来自实际 Windows 模块的静态追踪。 [Windows 11 23H2 ntdll.dll](https://msdl.microsoft.com/download/symbols/ntdll.dll/AC55DAA3218000/ntdll.dll) · [Windows 11 23H2 wow64.dll](https://msdl.microsoft.com/download/symbols/wow64.dll/FD0387EE57000/wow64.dll)

### 软件提交与 x86 分派帧

软件 `NtRaiseException` 经 `whNtRaiseException` 进入 `Wow64NtRaiseException`。后者先处理请求的 x86 现场，再转换记录，进入 `Wow64pDispatchException`。这条调用链不要求先制造一次硬件异常来经过前图中的原生展开。

`Wow64pDispatchException` RVA `0xb7ec` 取得 x86 CPU 现场并通知调试器；未处理则调用 `Wow64pSetupExceptionDispatch`。后者 RVA `0xcf54` 以 x86 ESP 为基础建立扩展现场与记录，`0xd166` 调用 `RtlCopyContext`，`0xd1ec` 设置 x86 SP，`0xd1f6–0xd1fc` 设置 `Ntdll32KiUserExceptionDispatcher`。新分派不是把 64 位 `EXCEPTION_RECORD` 指针直接交给 32 位 handler。

转换保留异常类型和架构含义，而非承诺数值完全不变：W23 对原生传输使用 WoW64 断点/单步状态，再交 x86 可见记录；x86 指针和参数按 32 位形状转换。恢复现场也必须走与提交架构匹配的 CONTEXT 路径，不能把 `WOW64_CONTEXT` 当成原生 x64 `CONTEXT`。

### 恢复现场与 callback 边界

W23 的 `Wow64NtContinue` 位于 RVA `0xcd3c`，先调用 `CpuSetContext` 写入 x86 现场。普通转换返回时，WoW64 的 CPU 模拟循环读取该现场并恢复执行；如果还需要返回原生异常转换调用帧，则先返回相应转换链，再调用原生 `NtContinueEx`。因此，x86 的 `NtContinue` 不会每次都把同一块 `CONTEXT32` 直接交给原生内核安装。

WoW64 未捕获的系统 callback 异常还受该类 callback 边界的策略约束；不能仅凭前面的异常分派流程，就认定异常会越过所有 user32 帧回到应用调用者。具体边界见 [系统 callback 边界](exception.md#系统-callback-边界)。


## 模块定位索引

下列 RVA 相对各自模块映像基址，模块标识与文件版本见[平台与版本依据](../windows.md#平台与版本依据)。地址仅用于定位所述版本。

| 模块 | 函数 / 数据位置 | RVA | 说明 |
|---|---|---|---|
| N23-32 | `NtMapViewOfSection` / 服务桩返回位置 | `0x770c0` / `0x770cc` | 本版本服务标识为 `0x28`，转换后从 `ret 28h` 继续 |
| N23-32 | 服务桩调用的转换 helper / `Wow64Transition` 槽 | `0x9a9e0` / `0x132224` | helper 经运行期初始化的槽跳到 CPU 转换入口 |
| C23 | `BTCpuSimulate` / 原生循环 | `0x11c0` / `0x1d70` | 调用 CPU 执行体，并提供真实原生异常处理帧 |
| C23 | `RunSimulatedCode` / `TurboThunkDispatch` | `0x1650` / `0x4770` | 建立原生工作帧、定位 CPU 保存区和分派表 |
| C23 | x86 恢复入口 / 常规远跳转 | `0x167f` / `0x16bb` | 消费 reset 标志、恢复现场并进入 `CS=0x23` |
| C23 | reset 恢复 / `iretq` | `0x16be` / `0x1777` | 恢复相关状态并以机器帧安装控制现场 |
| C23 | `CpupReturnFromSimulatedCode` 对应落点 / 通用分派 | `0x1779` / `0x17af` | 交换工作栈、保存续行，分派并接收服务结果 |
| C23 | 位置相对 x86 转换入口 / x64 落点 | `0x3010` / `0x3024` | 消费临时远指针后汇合到 `0x1779` |
| C23 | 快速 x86 转换入口 / x64 落点 | `0x7000` / `0x7009` | 远跳转进入 `CS=0x33`，再经分派表汇合 |
| W23 | `Wow64NtRaiseException` | `0xcbb4` | x86 软件提交与记录转换 |
| W23 | `Wow64pDispatchException` / `Wow64pSetupExceptionDispatch` | `0xb7ec` / `0xcf54` | 调试通知与 x86 用户帧建立 |
| W23 | `Wow64PrepareForException` | `0x1b0f0` | 原生异常进入 WoW64 的转换准备 |
