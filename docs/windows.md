# Windows 执行与异常机制

本文独立说明 x64 Windows 中的 CPU 执行模式、WoW64 系统服务转换，静态 TLS 表的结构与所有权，动态代码的指令缓存责任，以及异常的投递、分派、搜索、展开、恢复与终止。Heaven’s Gate（天堂之门）指同一用户线程在 x86 与 x64 之间跨模式执行的能力；WoW64 还承担装载、参数转换、线程现场、异常、APC 和系统回调。

本参考资料保留指定平台与版本的系统模块观察，不定义 WinUc 的支持范围或后端接口。文中的 x86/x64 系统视图、WoW64 工作栈和系统现场转换均属于 Windows 本身，不能据此另建 WinUc 的线程上下文、内部结构版本或函数桥。WinUc 的执行交接与异常契约分别见[执行设计](modules/L2-runtime/execute.md)和[异常设计](modules/L2-runtime/exception.md)。

[平台依据](#平台与版本依据) · [静态 TLS](#静态-tls-表与所有权) · [跨模式执行](#跨模式执行与-wow64) · [异常主线](#异常处理主线) · [异常记录](#异常记录与现场) · [分派](#异常投递与分派) · [搜索](#异常帧搜索) · [展开与恢复](#展开与恢复) · [未处理异常](#未处理异常与终止) · [WoW64 异常往返](#wow64-异常的跨架构往返) · [特殊边界](#特殊分支与语言边界) · [模块位置](#模块定位索引)

下文的“调用帧”（frame）指一次函数调用在栈上保留的返回关系和局部存储；scope 指函数内部受异常处理保护的代码作用域。语言处理器根据编译器元数据解释这些作用域。UEF 是顶层异常过滤逻辑（Unhandled Exception Filter）；PC 和 SP 分别指当前架构的指令指针与栈指针。

## 平台与版本依据

Microsoft 文档定义公开语义；内部调用关系、栈布局和分支由下列真实 Microsoft 系统模块的机器代码与匹配的公开 PDB 符号说明。内部函数名和 RVA 用于定位对应版本，不是跨版本接口。

| 标识 | 平台与模块 | 文件版本 |
|---|---|---|
| K23 | Windows 11 23H2，x64 `ntoskrnl.exe` | `10.0.22621.6199` |
| N23-64 / N23-32 | Windows 11 23H2，System32 / SysWOW64 `ntdll.dll` | `10.0.22621.6060` |
| B23-64 / B23-32 | Windows 11 23H2，System32 / SysWOW64 `KernelBase.dll` | 分别为 `10.0.22621.6060` / `10.0.22621.6133` |
| W23 / C23 | Windows 11 23H2，x64 `wow64.dll` / `wow64cpu.dll` | `10.0.22621.2506` |
| N26 / B26 / K3226 | Windows 11 build 26300.9974，x64 `ntdll.dll` / `KernelBase.dll` / `kernel32.dll` | 三者均为 `10.0.26100.9974` |

OS build 与单个 DLL 的文件版本分别记录，不能互相替代。异常处理各节使用上表的模块标识，其结论只覆盖注明的架构与版本；Wine、ARM64 和历史 Windows 的内部实现不由这些观察推导。

跨模式执行与系统服务转换还参考 [WoW64 internals](https://wbenny.github.io/2018/11/04/wow64-internals.html) 的 Windows 10 build 18247 模块观察，以及 [Mandiant 的 WoW64 模块分析](https://cloud.google.com/blog/topics/threat-intelligence/wow64-subsystem-internals-and-hooking-techniques/)。公开语义引用 Microsoft 文档，指令语义引用 Intel 手册。内部函数名、段选择子数值、TLS 槽位、偏移和服务号均不作为跨版本 ABI。

## 静态 TLS 表与所有权

PE 静态 TLS 通过模块的 `AddressOfIndex` 位置取得 loader 分配的索引，再以该索引访问本线程的指针表，得到模块数据块。模板、索引地址和 callback 数组的 PE 字段语义见 [Microsoft PE TLS 规范](https://learn.microsoft.com/en-us/windows/win32/debug/pe-format#the-tls-directory)。这套表与 `TlsAlloc` 使用的动态 TLS 槽不同；Microsoft 公开的 [TEB 定义](https://learn.microsoft.com/en-us/windows/win32/api/winternl/ns-winternl-teb)分别列出动态槽及扩展槽，并注明内部布局可能变化。

N26 的 `LdrpAllocateTls` RVA `0x1ab50` 为各模块分配对齐数据块并复制模板，将表指针写入 TEB `+0x58`。`LdrpGetNewTlsVector` RVA `0x62d6c` 取得 `count * 8 + 0x10` 字节，在分配起点写入 32 位表项数，返回分配起点 `+0x10` 作为指针表。因而本版本原表的表项数位于 `root-0x10`。`LdrpFreeTls` RVA `0xca390` 从该位置取数量；每个非空表项的 `block-8` 保存实际分配地址，释放完数据块后再释放 `root-0x10`。这说明裸数组和别名表不能直接视为 Windows loader 拥有的 TLS vector，也不能通过重复表项把同一块转交 loader 多次释放。以上是该文件版本的布局观察，不定义其他架构和 Windows 版本的公开 ABI。

N23-64 的线程退出路径调用 RVA `0x7088c` 的 TLS 释放例程，`0x708dd` 取得 `root-0x10`，`0x708e6` 从中读取 32 位表项数。N23-32 对应例程 RVA `0x6ad7e` 从 TEB `+0x2c` 取得原表，`0x6adba` 取得 `root-8`，`0x6adbf` 从中读取 32 位表项数。另查看文件版本 `10.0.26100.9974` 的 x86 ntdll：`LdrShutdownThread` RVA `0x37c6c` 调用 RVA `0x6aafe` 的释放例程，`0x6ab3a` / `0x6ab3f` 同样取得 `root-8` 并读取数量。x86 的表项宽度为 4 字节，不能沿用 x64 的表前偏移和宽度。

Wine 12.0-rc2 固定提交 `ebef8a7e271b403529f7f757c1e3e9e699165ff9` 的 [ntdll loader.c](https://github.com/wine-mirror/wine/blob/ebef8a7e271b403529f7f757c1e3e9e699165ff9/dlls/ntdll/loader.c)以进程堆分配 `tls_module_count * sizeof(void *)` 的表，模块数增加时沿其装载流程扩展表；没有上述 N26 表前布局。该分配的实际字节数由 [HeapSize](https://learn.microsoft.com/en-us/windows/win32/api/heapapi/nf-heapapi-heapsize)按同一堆和原分配地址取得。该接口失败返回 `(SIZE_T)-1`，不提供 LastError。Wine 的分配方式不能用来推导 Windows 的内部布局。

### 静态 TLS 更新与回收边界

本节 Windows 观察的平台为 Windows 11 23H2 OS build `22631.6199`，模块为上表 N23-64 / N23-32。`LdrpHandleTlsData` 分别位于 RVA `0x4528` / `0x41940`，在真实模块 TLS 分配及索引复用时更新已存在的线程。它们取得独立的 `LdrpTlsLock`：分别位于 RVA `0x187ff8` / `0x12f490`，不是 PEB 的普通 loader lock。该平台存在 loader 工作线程，普通装载锁不构成全部 TLS 更新的同步边界。

| 系统动作 | N23 机器代码及匹配符号依据 |
|---|---|
| 分配堆 | `LdrpTlsHeap` 全局分别位于 RVA `0x187288` / `0x12ea04`；模块块按实际对齐保存原分配地址，不能交普通私有堆分配后让 loader 释放 |
| 更新线程 | `LdrpHandleTlsData` 在 RVA `0x487a` / `0x41bcc` 调用 `NtSetInformationProcess(ProcessTlsInformation)`，信息类为 `0x23`；输入、输出承载各条线程的实际替换结果 |
| 返回旧存储 | 未扩容时返回被替换模块块，扩容时返回旧向量；原调用方继续按其分支释放块或延迟回收向量，不由更新接线统一释放 |
| 线程最终回收 | `LdrpFreeTls` 分别位于 RVA `0x7088c` / `0x6ad7e`；从当前 TEB 取根，清除真实根，维护物理线程计数，释放当前块与向量并消费系统延迟存储 |

`ProcessTlsInformation` 是版本相关的私有更新边界，不是 Microsoft 承诺的公开缓冲 ABI。必须按实际模块区分替换模块块和替换向量的结果，不能把某个输出辅助字段统一解释为线程 ID，也不能用总体 NTSTATUS 代替逐条已经发生的更新。当前 TEB 才是系统更新的对象，另存的非当前根不会自动得到相同更新；仅收到 DLL 通知不能使两根原子同步。后端目标接线见 [context](modules/L2-runtime/context/context.md#系统-tls-更新接线)，本节不声明跨版本补丁入口。

上述固定 Wine 的 [`alloc_tls_slot`](https://github.com/wine-mirror/wine/blob/ebef8a7e271b403529f7f757c1e3e9e699165ff9/dlls/ntdll/loader.c#L1323)在已持 `loader_section` 时枚举真实线程，扩展其当前向量并用新模板块替换对应槽，随后释放该槽旧块；中途失败可以发生在此前线程已经更新之后。旧向量留有延迟释放的 FIXME，不能据此声称 Wine 已完整释放所有旧向量。[`free_tls_slot`](https://github.com/wine-mirror/wine/blob/ebef8a7e271b403529f7f757c1e3e9e699165ff9/dlls/ntdll/loader.c#L1416)只清空模块登记，不立即逐线程清除旧槽；下一次复用该 index 才替换旧块。[`LdrShutdownThread`](https://github.com/wine-mirror/wine/blob/ebef8a7e271b403529f7f757c1e3e9e699165ff9/dlls/ntdll/loader.c#L3950)沿真实通知帧继续，最后释放当前 TEB 的 TLS。Windows 与 Wine 的回收方式分别使用，不能因配对额外调用一次系统线程 TLS 终结例程。

## 动态 TLS、FLS 与线程对象身份

### 动态 TLS 与 FLS 的系统存储

Microsoft 的 [TEB 声明](https://learn.microsoft.com/en-us/windows/win32/api/winternl/ns-winternl-teb)将 `TlsSlots[64]` 定义为内联值数组，将 `TlsExpansionSlots` 定义为另外的定位字段。[TlsSetValue](https://learn.microsoft.com/en-us/windows/win32/api/processthreadsapi/nf-processthreadsapi-tlssetvalue)和 [TlsGetValue](https://learn.microsoft.com/en-us/windows/win32/api/processthreadsapi/nf-processthreadsapi-tlsgetvalue)操作当前线程的对应槽；静态模块 TLS vector 与这两类动态槽分别处理。官方同时注明 TEB 结构可能随版本变化，并要求应用使用访问 API，因此不能仅由公开结构推导当前各平台的硬编码偏移。

[TlsAlloc](https://learn.microsoft.com/en-us/windows/win32/api/processthreadsapi/nf-processthreadsapi-tlsalloc)承诺新分配索引在各线程中的槽值为零；[TlsFree](https://learn.microsoft.com/en-us/windows/win32/api/processthreadsapi/nf-processthreadsapi-tlsfree)释放索引，不释放槽值指向的应用数据。B23-64 的 `TlsFree` RVA `0x77ac0` 在 PEB 锁保护下调用 `NtSetInformationThread` 的 `ThreadZeroTlsCell`（类 `0x0a`），再完成位图更新。固定 Wine 的 [`TlsFree`](https://github.com/wine-mirror/wine/blob/ebef8a7e271b403529f7f757c1e3e9e699165ff9/dlls/kernelbase/thread.c#L735)也持 PEB 锁执行清槽，但位图更新和系统调用的先后次序不同。两者都不能清除仅保存在后端隐藏环境字段中的旧内联值；后端须在真实清槽点同步保存值，而不是复制系统索引位图或释放业务对象。

FLS 的 [分配](https://learn.microsoft.com/en-us/windows/win32/api/fibersapi/nf-fibersapi-flsalloc)、[写入](https://learn.microsoft.com/en-us/windows/win32/api/fibersapi/nf-fibersapi-flssetvalue)和 [读取](https://learn.microsoft.com/en-us/windows/win32/api/fibersapi/nf-fibersapi-flsgetvalue)针对系统索引及当前 fiber 的槽值；没有 fiber 切换时使用当前线程的状态，见 [Fibers](https://learn.microsoft.com/en-us/windows/win32/procthread/fibers)。[FLS callback](https://learn.microsoft.com/en-us/windows/win32/api/winnt/nc-winnt-pfls_callback_function)的触发包括 fiber 删除、线程退出和索引释放；[FlsFree](https://learn.microsoft.com/en-us/windows/win32/api/fibersapi/nf-fibersapi-flsfree)释放索引并按系统条件调用 callback，不替用户释放槽中地址所指的数据。这些公开接口不提供直接安装内部 FLS 根的接口或完整内部表布局。

### 线程句柄与对象身份

| 接口 | 官方访问权及用途 |
|---|---|
| [GetThreadContext](https://learn.microsoft.com/en-us/windows/win32/api/processthreadsapi/nf-processthreadsapi-getthreadcontext) | 线程句柄需 THREAD_GET_CONTEXT |
| [SetThreadContext](https://learn.microsoft.com/en-us/windows/win32/api/processthreadsapi/nf-processthreadsapi-setthreadcontext) | 线程句柄需 THREAD_SET_CONTEXT |
| [GetThreadId](https://learn.microsoft.com/en-us/windows/win32/api/processthreadsapi/nf-processthreadsapi-getthreadid) | 需 THREAD_QUERY_INFORMATION 或 THREAD_QUERY_LIMITED_INFORMATION，不能由 Get/Set 权限推导具备 |
| [CompareObjectHandles](https://learn.microsoft.com/en-us/windows/win32/api/handleapi/nf-handleapi-compareobjecthandles) | 判断两个句柄是否指向同一内核对象，不要求特定对象访问权；这个公开 BOOL 接口的说明不定义私有 NT 接口的 NTSTATUS 分类 |
| [DuplicateHandle](https://learn.microsoft.com/en-us/windows/win32/api/handleapi/nf-handleapi-duplicatehandle) | 可将 GetCurrentThread 伪句柄转为真实线程句柄，副本指向同一对象；取得的真实句柄由使用者结束后关闭 |

## 动态代码与指令缓存

生成或修改内存中的代码后，调用方应调用 [FlushInstructionCache](https://learn.microsoft.com/en-us/windows/win32/api/processthreadsapi/nf-processthreadsapi-flushinstructioncache) 同步指定进程的指令缓存。该接口接受范围；`lpBaseAddress == NULL` 时不限定局部范围。成功返回非零，失败返回零并通过 `GetLastError` 提供错误。它不负责第三方仿真器的翻译缓存。

[VirtualProtect](https://learn.microsoft.com/en-us/windows/win32/api/memoryapi/nf-memoryapi-virtualprotect) 明确要求程序在代码就位后适当刷新指令缓存；不能把改成可执行保护本身当作 Windows 已承诺完成的指令缓存刷新。未履行这项缓存一致性责任时，系统文档不保证代码执行结果。

[PAGE_GUARD](https://learn.microsoft.com/en-us/windows/win32/memory/creating-guard-pages) 是一次性访问通知：首次访问产生 `STATUS_GUARD_PAGE_VIOLATION` 的同时，系统清除该标志。系统服务中的访问也可能消费它；读取代码不是无副作用的权限查询，不能先在宿主读取后假设 guest 仍能收到原 guard。

Wine 12.0-rc2 固定源码观察：[`kernelbase!FlushInstructionCache`](https://github.com/wine-mirror/wine/blob/ebef8a7e271b403529f7f757c1e3e9e699165ff9/dlls/kernelbase/memory.c#L123) 调用 `NtFlushInstructionCache`；该版本的 [x86/x64 NT 实现](https://github.com/wine-mirror/wine/blob/ebef8a7e271b403529f7f757c1e3e9e699165ff9/dlls/ntdll/unix/virtual.c#L6393) 不另行执行硬件缓存清除并返回成功。这个实现事实不表示其它翻译引擎的缓存也已经同步。

## 跨模式执行与 WoW64

先区分处理器模式切换与 Windows 的系统职责，再跟随初始化、服务调用及返回过程，明确各层持有的线程现场和调用帧。

### 处理器如何执行两种代码

x64 Windows 已建立 IA-32e 模式。WoW64 的 x86 代码在其中的 compatibility mode 执行，x64 代码在 64-bit mode 执行。二者使用同一线程和进程地址空间；转换不创建进程、线程或另一套页表。

| 执行方式 | 当前代码段属性 | 主要寻址与译码行为 |
|---|---|---|
| 普通 x86 compatibility mode | `CS.L=0`、`CS.D=1` | x86 译码，默认 32 位地址和操作数 |
| 64-bit mode | `CS.L=1`、`CS.D=0` | x64 译码，默认 64 位地址、32 位操作数，具体指令可选择其他宽度 |

段选择子通过 GDT/LDT 定位描述符，描述符的属性决定代码执行方式。重新装载 CS 的远控制转移可切换子模式；普通近跳转只改变指令位置。处理器按指令形式处理目标描述符、权限和返回帧，不依据 PE 头或目标地址是否高于 4 GB 选择译码方式。依据见 [Intel 架构手册](https://www.intel.com/content/www/us/en/developer/articles/technical/intel-sdm.html)和 [CALL 指令](https://github.com/intel/SDM/blob/main/data/sdm/CALL.docbook)。

所引 Windows 10 模块中的 x86 / x64 用户代码选择子为 `0x23` / `0x33`，两者 RPL 均为 3。模式转换与用户态进入内核态是两个执行边界。[模块观察](https://wbenny.github.io/2018/11/04/wow64-internals.html#entering-32-bit-mode)。

同一字节序列可有不同含义。例如 `48 89 C8` 在 x86 中可解释为 `dec eax; mov eax, ecx`，在 x64 中为 `mov rax, rcx`。混合代码区按到达该处的实际 CPU 模式解释。

从兼容模式发出的普通直接远调用，其目标偏移只有 16/32 位编码；进入 x64 的第一落点与随后可使用的完整 64 位地址是两个问题。x64 模式下，地址仍须满足实际映射、权限和处理器的规范地址规则。[Intel CALL 指令](https://github.com/intel/SDM/blob/main/data/sdm/CALL.docbook)。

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

### 一次 x86 系统服务的完整往返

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

所引模块的普通恢复使用远跳转，重置现场时可使用中断返回形式。CPU 层按本次状态恢复，而不是重新初始化线程。[Windows 10 返回路径观察](https://wbenny.github.io/2018/11/04/wow64-internals.html#entering-32-bit-mode)。

远返回的操作数宽度必须由实际指令形式解释。x64 近返回通常为 64 位操作，但远返回默认操作数大小仍为 32 位；不能只看到 `retf` 助记符就推断弹出槽位和帧形状。[Intel RET 指令](https://github.com/intel/SDM/blob/main/data/sdm/RET.docbook)。

### APC、系统回调与嵌套执行

APC、异常和内核发起的用户回调分别有自己的分派路径，它们不是普通服务返回的别名。原生 ntdll 的相应分派入口与 WoW64 的转换设施共同衔接到 x86 用户执行；需要返回原先执行链时，还要保留该类分派自身的返回关系。

对普通用户 APC，排队和交付受 APC 契约控制；`QueueUserAPC` 文档特别指出跨位数地址问题。不能仅因线程执行过 x64 代码，就把任意架构的函数地址直接当成兼容的 APC 回调。[QueueUserAPC](https://learn.microsoft.com/en-us/windows/win32/api/processthreadsapi/nf-processthreadsapi-queueuserapc)。

GUI 系统回调还涉及 Win32k 与用户态之间的数据转换，属于 `wow64win` 的职责范围。应用回调可以再次调用系统服务，因此实际执行可形成嵌套的 x86 / 原生调用链。普通回调返回、内核回调返回和异常恢复各自沿真实系统帧完成，不存在由改写 CS 自动建立的统一回调返回协议。

系统 callback 的异常边界见 [Windows 系统 callback 边界](#系统-callback-边界)；模块职责见 [WoW64 实现细节](https://learn.microsoft.com/en-us/windows/win32/winprog64/wow64-implementation-details)。

### 自行跨模式执行与系统运行环境的边界

自行转入 x64 只改变 CPU 执行方式。它不会自动进入 WoW64 服务分派，也不会自动建立与 `BTCpuSimulate` 相同的栈、保存区或异常帧关系。调用者实际经过哪些系统入口，就只能依赖那些入口已有的契约。

能执行 x64 指令也不等于普通 x86 装载器支持任意 x64 DLL。Microsoft 明确限定普通进程与 DLL 的位数匹配；WoW64 的原生系统组件属于系统运行环境。[进程互操作](https://learn.microsoft.com/en-us/windows/win32/winprog64/process-interoperability)。

同一地址空间允许两种执行方式访问实际存在的映射，但 x86 指针仍受其表示宽度约束。Windows 对 WoW64 的用户地址空间和系统占用有独立管理，转换不意味着为应用开放全部原生用户地址范围。[WoW64 内存说明](https://learn.microsoft.com/en-us/windows/win32/winprog64/performance-and-memory-consumption)。

观察混合执行时，CPU 当前模式、调试器的寄存器视图与调用栈视图也应分别理解。64 位 WinDbg 支持查看 WoW64 两种视图；`!wow64exts.sw` 改变调试器视图，`!wow64exts.k` 显示混合栈，它们不是让目标线程执行跨模式指令的接口。[调试 WoW64](https://learn.microsoft.com/en-us/windows/win32/winprog64/debugging-wow64)。

## 异常处理主线

Windows 的异常处理包含两个不同的选择：恢复异常现场继续执行；或者选定外层处理位置，展开后转移。搜索不到处理位置则进入未处理异常流程。搜索调用栈时的虚拟展开，不等于已经执行了清理或退出原函数。

```mermaid
flowchart TD
    H[CPU 陷阱或故障] --> M{内核机制能否消解}
    M -->|缺页调入或栈增长成功| R[恢复原执行]
    M -->|需要异常分派| K[KiDispatchException 首次机会]
    S[RaiseException / RtlRaiseException] --> Q{具体软件抛出路径}
    Q -->|直接用户态分派| D[RtlDispatchException]
    Q -->|NtRaiseException TRUE| K
    K --> G{调试器处理}
    G -->|是| R
    G -->|否| U[用户栈分派帧 / KiUserExceptionDispatcher]
    U --> D
    D --> V{VEH 结果}
    V -->|继续执行| C[VCH / 分派器返回 TRUE]
    V -->|继续搜索| F{逐帧语言处理器}
    F -->|恢复异常现场| C
    F -->|选定处理目标| W[真实展开 / finally 或语言清理]
    W --> T[恢复目标帧 / 进入 except 或 catch]
    F -->|搜索到线程启动帧| E[启动帧过滤逻辑 / UEF]
    E -->|继续执行| C
    E -->|选定启动帧处理块| W
    E -->|继续搜索| X
    F -->|搜索耗尽或栈无效| X[VCH / 分派器返回 FALSE]
    C --> I[系统现场恢复]
    I --> R
    X --> N[NtRaiseException FALSE]
    N --> J{第二次机会 / 调试或系统错误处理}
    J -->|接受并续行| R
    J -->|未处理| P[终止进程]
    E -->|直接终止| P
    E -->|默认错误处理| B[WER / 错误模式 / 即时调试]
    B -->|返回过滤结果| E
    B -->|终止| P
```

图中的 VCH 位置依据 N23 与 N26 的 `RtlDispatchException`。VCH 调用并不是所有控制转移的共同出口：语言处理器直接发起的真实展开、调试器直接恢复，以及应用直接调用的 `NtContinue`，不必经过它。UEF 在搜索到某个实际启动帧时作为过滤逻辑执行，并不是搜索结束后由内核保证追加的独立处理器。公开语义见[调试器异常处理](https://learn.microsoft.com/en-us/windows/win32/debug/debugger-exception-handling)和[顶层过滤器](https://learn.microsoft.com/en-us/windows/win32/api/errhandlingapi/nf-errhandlingapi-setunhandledexceptionfilter)。

## 异常记录与现场

### 异常记录和恢复记录

```c
typedef struct _EXCEPTION_RECORD {
    DWORD ExceptionCode;             /* 硬件/系统或抛出方给出的本次异常码，处理器据此识别异常。 */
    DWORD ExceptionFlags;            /* 分派或展开阶段的标志，由实际异常/展开流程维护。 */
    struct _EXCEPTION_RECORD *ExceptionRecord; /* 关联的异常记录链；借用，不转移记录存储所有权。 */
    PVOID ExceptionAddress;          /* 本次异常发生位置；不等同于恢复 CONTEXT 中的 PC。 */
    DWORD NumberParameters;         /* 本次有效参数个数，由异常生产者填写。 */
    ULONG_PTR ExceptionInformation[EXCEPTION_MAXIMUM_PARAMETERS]; /* 15 项容量，仅前 NumberParameters 项有效，含义由异常码决定。 */
} EXCEPTION_RECORD;

typedef struct _EXCEPTION_POINTERS {
    PEXCEPTION_RECORD ExceptionRecord; /* 借用本次异常事实，过滤器/处理器不因收到指针而取得存储。 */
    PCONTEXT ContextRecord;            /* 借用本次架构现场；允许的现场修改由后续系统继续流程消费。 */
} EXCEPTION_POINTERS;
```

`EXCEPTION_RECORD` 描述本次异常事实，`CONTEXT` 描述供继续执行使用的架构现场。`ExceptionAddress` 标识异常发生位置，现场中的 PC 决定从哪里恢复执行，访存异常参数中的地址则标识访问目标。这三项数据的含义不同，不能相互替代；软件抛出、断点及单步的具体 PC 语义由对应入口决定。

`GetExceptionInformation` 只能在 `__except` 的过滤表达式中取得本次信息。处理块开始时原搜索和展开已发生，不能把过滤器借到的栈上指针当成独立拥有、可永久保存的记录。[try-except](https://learn.microsoft.com/en-us/cpp/cpp/try-except-statement)。

| 数据 | 产生与读取 | 有效期及动作 |
|---|---|---|
| 内核 trap / exception frame | 陷阱和系统调用入口建立，内核分派及返回代码读取 | 支持本次内核执行与返回用户态 |
| 异常 `CONTEXT` | 内核由帧转换，或软件抛出方捕获；过滤器及处理器可按语义修改 | 被恢复例程消费，决定续行 PC/SP 与请求的寄存器组 |
| 搜索用 `CONTEXT` 副本 | x64 `RtlDispatchException` 建立，虚拟展开逐帧修改 | 只服务搜索；不把搜索得到的外层现场自动安装到 CPU |
| `DISPATCHER_CONTEXT` | 分派器为当前候选帧建立 | 语言处理器读取函数、scope、展开目标等信息；嵌套和碰撞展开也使用它 |
| `EXCEPTION_POINTERS` | 调用向量处理器、过滤器时建立 | 只借用其指向的异常记录和现场，不转移存储所有权 |

AV 的 `ExceptionInformation[0]` 为 0 读、1 写、8 执行，`[1]` 为访问地址；`EXCEPTION_IN_PAGE_ERROR` 另有 `[2]`，表示底层 NTSTATUS。其它异常的参数必须按其自身定义解释。[EXCEPTION_RECORD](https://learn.microsoft.com/en-us/windows/win32/api/winnt/ns-winnt-exception_record)。

### 标志与返回值的不同层次

Windows SDK 中的下列标志同时服务搜索与展开；它们不是重新抛出的异常码。

| `ExceptionFlags` 位 | 值 | 用途 |
|---|---|---|
| `EXCEPTION_NONCONTINUABLE` | `0x01` | 不能按普通继续执行语义恢复本次异常 |
| `EXCEPTION_UNWINDING` | `0x02` | 本次调用处于展开阶段 |
| `EXCEPTION_EXIT_UNWIND` | `0x04` | 没有指定目标帧的退出展开 |
| `EXCEPTION_STACK_INVALID` | `0x08` | 搜索遇到无效栈或注册帧 |
| `EXCEPTION_NESTED_CALL` | `0x10` | 搜索处于嵌套异常区间 |
| `EXCEPTION_TARGET_UNWIND` | `0x20` | 展开已到达目标帧 |
| `EXCEPTION_COLLIDED_UNWIND` | `0x40` | 从发生碰撞的展开位置接续 |

语言过滤表达式与底层语言处理器使用不同的返回体系：

| 调用边界 | 返回值 | 分派方采取的动作 |
|---|---|---|
| VEH / VCH | `EXCEPTION_CONTINUE_SEARCH = 0` | 继续遍历相应向量链 |
| VEH / VCH | `EXCEPTION_CONTINUE_EXECUTION = -1` | 停止相应向量链；最终是否恢复由调用它的分派分支决定 |
| `__except` 过滤器 | `-1 / 0 / 1` | 分别选择恢复现场、继续搜索、进入处理块 |
| 底层语言处理器 | `ExceptionContinueExecution = 0` | 请求恢复异常现场 |
| 底层语言处理器 | `ExceptionContinueSearch = 1` | 搜索下一帧，或继续展开 |
| 底层语言处理器 | `ExceptionNestedException = 2` | 向外层分派器报告嵌套区间 |
| 底层语言处理器 | `ExceptionCollidedUnwind = 3` | 从 `DISPATCHER_CONTEXT` 接续已发生的展开 |

`EXCEPTION_EXECUTE_HANDLER` 不是 VEH 的有效处理结果，也不是底层处理器的 `EXCEPTION_DISPOSITION` 枚举项。编译器的语言处理器负责把过滤表达式的结果转成分派或展开动作。[try-except](https://learn.microsoft.com/en-us/cpp/cpp/try-except-statement)、[向量回调原型](https://learn.microsoft.com/en-us/windows/win32/api/winnt/nc-winnt-pvectored_exception_handler)。

## 异常投递与分派

### 异常从哪里进入

#### CPU 故障、陷阱与内存管理

CPU 先按异常向量进入内核入口。K23 的 `KiPageFault` 读取 CR2 与故障访问类型，调用 `MmAccessFault`。页调入、提交和正常栈增长成功后直接返回故障位置，不向应用投递一次 AV。只有无法由该路径消解的结果才组织异常码、故障 PC、访问类型及地址，进入 `KiExceptionDispatch`。

```mermaid
flowchart TD
    A[页故障 / KiPageFault] --> B[MmAccessFault]
    B -->|成功| C[内核返回 / 重试故障指令]
    B -->|AV| D[访问类型与访问地址]
    B -->|普通 PAGE_GUARD| E[guard 违例记录]
    B -->|栈增长失败| F[栈溢出记录]
    B -->|调页 IO 失败| G[IN_PAGE_ERROR / 第三项状态]
    D --> H[KiExceptionDispatch]
    E --> H
    F --> H
    G --> H
    H --> I[EXCEPTION_RECORD / 内核帧 / KiDispatchException]
```

普通 `PAGE_GUARD` 是一次性机制，系统在触发时撤掉该页的 guard 标志；它与 Windows 正常处理的线程栈增长有不同结果。`SetThreadStackGuarantee` 保留栈溢出处理所需空间；恢复栈溢出之后，MSVC 的 `_resetstkoflw` 负责重建 guard，不能把“异常已捕获”当成栈已恢复。[guard 页](https://learn.microsoft.com/en-us/windows/win32/memory/creating-guard-pages)、[栈保证](https://learn.microsoft.com/en-us/windows/win32/api/processthreadsapi/nf-processthreadsapi-setthreadstackguarantee)、[_resetstkoflw](https://learn.microsoft.com/en-us/cpp/c-runtime-library/reference/resetstkoflw)。

K23 定位：`KiPageFault` RVA `0x42f100`，`0x42f479` 调用 `MmAccessFault`，`0x42f513–0x42f55e` 组织异常结果；`KiExceptionDispatch` RVA `0x434140`，`0x434277` 调用 `KiDispatchException`。除零、非法指令、调试陷阱等从各自入口组织记录，不通过 `MmAccessFault`。

#### 软件抛出有两条入口

```c
/* 当前线程的软件抛出入口；arguments 借用 count 个参数，本次抛出复制为异常记录参数。
 * 不交付资源所有权；异常搜索、处理器调用、继续或终止由实际系统流程完成。 */
VOID WINAPI RaiseException(DWORD code, DWORD flags,
                          DWORD count, const ULONG_PTR *arguments);
/* record 由调用方提供，实际入口取得本次现场并发起分派；不是错误值转换接口。 */
VOID NTAPI RtlRaiseException(PEXCEPTION_RECORD record);
/* record/context 借用至本次系统投递或控制转移；first_chance 选择投递机会。
 * 成功的控制转移未必回到调用点，实际返回的 NTSTATUS 由原调用方消费。 */
NTSTATUS NTAPI NtRaiseException(PEXCEPTION_RECORD record,
                               PCONTEXT context, BOOLEAN first_chance);
```

`RaiseException` 组装异常记录，交 `RtlRaiseException` 捕获软件调用现场。B26 的 `RaiseException` 在 RVA `0x0c5693` 调用导入的 `RtlRaiseException`。

N23-64 的 `RtlRaiseException` 捕获并虚拟展开自身帧，形成软件异常的调用者现场。未处于它检测到的调试状态时，先直接调用 `RtlDispatchException`；若用户态分派成功，直接恢复；若搜索失败，调用 `NtRaiseException(..., FALSE)`。调试分支调用 `NtRaiseException(..., TRUE)`，先把首次机会交给系统。N26 保留这两条分支。

N23-32 的 `RtlRaiseException` 则捕获 x86 现场后直接调用 `NtRaiseException(..., TRUE)`。因此不能把“软件抛出一定先陷入内核”和“软件抛出一定先调用用户态分派器”中的任意一条写成统一流程。

`NtRaiseException` 的调用方直接提供异常记录和 `CONTEXT`。K23 的 `KiRaiseException` 读取用户记录，`KyRaiseException` 读取并处理请求现场，将其安装到本次内核帧，再按调用方的 `first_chance` 进入 `KiDispatchException`。实际读取或现场安装失败时，该接口可以返回 NTSTATUS；成功恢复时，线程从提交现场指定的位置继续，不按普通 C 返回方式回到原调用点。

模块位置：N23-64 `RtlRaiseException` RVA `0x54800`，`0x54990` 直接分派；N23-32 RVA `0x9abf0`，`0x9ac1a–0x9ac20` 传入 TRUE；K23 `NtRaiseException` RVA `0x41edf0`，`KiRaiseException` RVA `0x5787a0`，`KyRaiseException` RVA `0x578980`。公开的软件异常契约见 [RaiseException](https://learn.microsoft.com/en-us/windows/win32/api/errhandlingapi/nf-errhandlingapi-raiseexception)。

### 内核分派与调试机会

#### 首次机会如何交付用户态

`KiDispatchException` 的输入包含异常记录、内核 exception frame、trap frame、来源模式和首次机会标记。来源模式决定搜索哪一个执行环境；用户态异常不会通过搜索内核 C 调用栈来寻找应用的 `__except`。

```mermaid
sequenceDiagram
    participant T as 陷阱或 NtRaiseException
    participant K as KiDispatchException
    participant D as 调试通道
    participant S as 用户栈
    participant U as KiUserExceptionDispatcher
    T->>K: record / 内核帧 / 来源模式 / FirstChance
    K->>K: KeContextFromKframes，取得异常 CONTEXT
    K->>K: 异常预处理与架构调整
    K->>D: 首次机会；KD 与进程调试路径按内核策略分流
    alt 调试器接受
        D-->>K: 已处理
        K-->>T: 沿当前内核帧恢复执行
    else 未处理，进入用户态分派
        K->>S: 以异常现场 SP 建立 record、CONTEXT 及扩展现场副本
        K->>K: trap frame 的 SP 指向新帧，PC 指向用户分派入口
        K-->>U: 内核返回用户态
    end
```

K23 的用户态分支位于 `KiDispatchException` 冷代码 `0x4b8fae–0x4b93fb`。`0x4b9115` 调用 `DbgkForwardException` 进行首次调试通知；`0x4b9218` 对实际用户分派帧执行系统写访问探测，随后复制异常记录与扩展现场；`0x4b92a7` 设置目标 SP，`0x4b92c0` 设置用户分派入口 PC。内核在交付帧时自身发生异常，会进入该函数的异常处理分支；栈溢出结果重新组织为栈溢出投递，无法完成交付的其余结果转入最终未处理流程，不保证还能进入应用 VEH。

N23-64 的用户入口按以下布局读取该帧；偏移不是公开 ABI：

| 用户分派 SP 的相对位置 | 内容 |
|---|---|
| `+0x000` | x64 legacy `CONTEXT` |
| `+0x4d0` | 扩展现场描述 |
| `+0x4f0` | `EXCEPTION_RECORD` |

XSTATE 的空间与对齐由系统现场布局决定，不能只按 `sizeof(CONTEXT)` 推导完整分派帧容量。

#### 调试器怎样回复

调试器通过 `WaitForDebugEvent` 收到 `EXCEPTION_DEBUG_EVENT`，其中 `EXCEPTION_DEBUG_INFO.dwFirstChance` 标识通知阶段。它可以修改目标线程现场，再调用 `ContinueDebugEvent`。

| 回复 | 首次机会 | 第二次机会 |
|---|---|---|
| `DBG_CONTINUE` | 标记已处理并恢复线程，不进入应用搜索 | 标记已处理并恢复线程 |
| `DBG_EXCEPTION_NOT_HANDLED` | 继续应用的向量与帧搜索 | 继续最终错误处理和终止 |

首次机会与第二次机会不是“调用两遍同一套 VEH/SEH”。第二次机会不会自动重新搜索应用帧。调试器的直接恢复也不经过用户态 `RtlDispatchException` 的 VCH 出口。[Debugger Exception Handling](https://learn.microsoft.com/en-us/windows/win32/debug/debugger-exception-handling)、[ContinueDebugEvent](https://learn.microsoft.com/en-us/windows/win32/api/debugapi/nf-debugapi-continuedebugevent)。

### 用户态分派入口

```c
/* 内部入口；不是供应用按普通 C ABI 调用的分派函数。 */
/* KiUserExceptionDispatcher：由内核或 WoW64 准备架构对应的输入帧。 */

/* 在本线程用户态分派链中借用记录与工作现场，搜索会调用应用处理器。
 * 返回 TRUE 请求继续、FALSE 表示未处理；处理器发起真实展开时可不经此处返回。 */
BOOLEAN NTAPI RtlDispatchException(PEXCEPTION_RECORD record, PCONTEXT context);
/* 当前线程安装调用方提供的实际架构现场；test_alert 为系统 alert 参数。
 * 不取得现场存储所有权；实际恢复转移控制，实际返回失败由调用方消费。 */
NTSTATUS NTAPI NtContinue(PCONTEXT context, BOOLEAN test_alert);
```

`KiUserExceptionDispatcher` 调用 `RtlDispatchException`。后者返回 TRUE，表示请求按异常现场继续执行；返回 FALSE，表示此次用户态搜索没有处理异常。如果语言处理器已经选定处理块，并通过真实展开成功转移到该处理块，控制流就不会再沿这次 `RtlDispatchException` 调用返回。

| 分派结果 | N23-64 | N23-32 |
|---|---|---|
| TRUE | 调用 `RtlGuardRestoreContext`，随后进入实际恢复例程 | 调用 `NtContinue(context, FALSE)` |
| FALSE | 调用 `NtRaiseException(record, context, FALSE)` | 同左 |
| 恢复或再次投递实际返回错误 | 将 NTSTATUS 交 `RtlRaiseStatus` | 组装关联记录再抛出 |

N23-64 `KiUserExceptionDispatcher` RVA `0xa4e70`：`0xa4e99` 分派，`0xa4ea7` 恢复，`0xa4ebe` 第二次机会投递。N23-32 RVA `0x79470`：对应调用位于 `0x79491`、`0x7949f`、`0x794ac`。x64 入口还先调用已安装的 `Wow64PrepareForException` 指针；该分支见 [WoW64](#wow64-异常的跨架构往返)。

### VEH 与 VCH

#### 进程级向量链

```c
/* 由本线程的异常/继续分派链同步调用，information 仅借用本次记录和现场。
 * 返回值由所属向量链消费；回调登记不取得 EXCEPTION_POINTERS 存储所有权。 */
LONG CALLBACK vectored_handler(PEXCEPTION_POINTERS information);
/* 登记进程级回调，first 决定插入位置；返回系统登记句柄，失败为 NULL。
 * 句柄与应用处理器代码的有效期由登记方维护，系统调用回调时沿实际线程执行。 */
PVOID WINAPI AddVectoredExceptionHandler(ULONG first,
                                        PVECTORED_EXCEPTION_HANDLER handler);
/* 同上登记资源约束，作用于继续处理链；不是所有控制转移的共同完成回调。 */
PVOID WINAPI AddVectoredContinueHandler(ULONG first,
                                       PVECTORED_EXCEPTION_HANDLER handler);
```

VEH 和 VCH 是两条独立的进程级链，不依附某个函数帧。`first != 0` 插到相应链首，后续另一次链首插入会改变顺序。调用发生在正在分派异常的真实线程；收到的 `CONTEXT` 描述异常现场，并不意味着回调当前 CPU 已被恢复到该现场。

N23 的 `RtlpCallVectoredHandlers` 在锁内取得条目引用，释放链锁后调用真实回调，再回到锁内维护遍历与条目寿命。Windows 不跨回调持有这把向量链锁。删除注册与 DLL 卸载是不同动作，DLL 卸载不会自动撤销该注册。

公开语义见 [Vectored Exception Handling](https://learn.microsoft.com/en-us/windows/win32/debug/vectored-exception-handling)、[AddVectoredExceptionHandler](https://learn.microsoft.com/en-us/windows/win32/api/errhandlingapi/nf-errhandlingapi-addvectoredexceptionhandler)、[AddVectoredContinueHandler](https://learn.microsoft.com/en-us/windows/win32/api/errhandlingapi/nf-errhandlingapi-addvectoredcontinuehandler)。

#### VCH 的实际调用条件

在 N23-64 `RtlDispatchException` 中，先以第三个参数 0 调用 `RtlpCallVectoredHandlers`，选择 VEH；普通返回出口以参数 1 调用，选择 VCH。N23-32 和 N26 使用同一职责划分。

| 到达路径 | VCH 与后续动作 |
|---|---|
| VEH 返回继续执行 | 调用 VCH，再向调用方返回 TRUE |
| 帧处理器返回 `ExceptionContinueExecution` | 通过分派器的继续条件后，调用 VCH，再返回 TRUE |
| 用户态搜索耗尽或返回栈无效 | 调用 VCH，但分派器仍返回 FALSE |
| 语言处理器发起 `RtlUnwindEx` 并成功转移 | 不返回上述出口，不能据此要求调用 VCH |
| 直接调用 `NtContinue` 或调试器恢复 | 不由这段 `RtlDispatchException` 调用 VCH |

在搜索失败路径中，VCH 的返回值只影响 VCH 链自身的遍历。`RtlDispatchException` 保留原先的 FALSE，不会因为某个 VCH 返回 `EXCEPTION_CONTINUE_EXECUTION`，就把失败搜索改成成功。

N23-64 的关键指令为：

```asm
; RtlDispatchException，成功分支先设置 bl = 1。
0001e9b5  mov  r8d, 1
0001e9c1  call RtlpCallVectoredHandlers
0001e9c6  mov  al, bl                 ; 不采用向量调用返回的 AL
; 搜索失败保留 bl = 0，再进入同一 VCH 调用。
0001e9f2  mov  [rsi+4], edi
0001e9f5  jmp  0001e9b5
```

N23-32 的共同 VCH 调用为 RVA `0x6d3fe`，随后同样以保存的 `bl` 返回；N26 的共同 VCH 调用为 RVA `0xc65a8`。因此“VEH 已处理”也不表示马上执行修改后的 PC：Windows 还会执行这段 VCH 调用。VCH 自身再发生异常时，新的异常从自己的实际故障现场开始分派。

上述模块不以“正在调用 VCH”为由跳过新异常的 VCH。VCH 入口取指失败时，其函数体尚未开始；若新异常的 VEH 请求继续，仍会再次进入 VCH 调用阶段，而不是先完成这次现场恢复。

## 异常帧搜索

### x86：TEB32 的异常注册链

```c
typedef struct _EXCEPTION_REGISTRATION_RECORD {
    struct _EXCEPTION_REGISTRATION_RECORD *Next; /* 真实 x86 栈帧建立的前一注册节点，系统搜索时沿链借用。 */
    PEXCEPTION_ROUTINE Handler;                 /* 本帧语言处理器入口；代码与节点由真实帧及其模块维持有效。 */
} EXCEPTION_REGISTRATION_RECORD;

/* 系统在搜索/展开当前帧时同步调用；参数均借用本次分派现场。
 * establisher_frame 标识该候选帧，dispatcher_context 按实际架构解释；
 * 返回 EXCEPTION_DISPOSITION 交系统消费，真实展开可直接转移控制。 */
EXCEPTION_DISPOSITION NTAPI language_handler(
    PEXCEPTION_RECORD record, PVOID establisher_frame,
    PCONTEXT context, PVOID dispatcher_context);
```

N23-32 从 `FS:[0]`，即 TEB32 的 `NT_TIB.ExceptionList`，取得当前注册链首。每个注册记录的 `Next` 指向外层，链尾为 `-1`。编译器的 SEH 序言把本帧记录接入链中，正常离开时撤下；`__except_handler3`、`__except_handler4` 等语言处理器再解释本帧的 scope 和 try level。

```mermaid
flowchart TD
    A[TEB32.ExceptionList] --> B{当前注册记录}
    B -->|链尾| F[搜索未处理出口]
    B --> C[系统处理栈范围、链结构与 handler 有效性]
    C -->|不满足系统规则| F
    C --> D[调用本记录的语言处理器]
    D -->|ContinueSearch| E[Next]
    E --> B
    D -->|ContinueExecution| G[分派继续条件 / VCH / 返回 TRUE]
    D -->|选择处理块| H[全局展开 / 帧内局部展开 / 转移处理块]
    D -->|嵌套或碰撞| I[按 dispatcher 信息调整搜索]
    I --> B
```

这里的注册链不是 EBP 回溯链，也不是从当前 PC 逐个识别 `__try`。一帧内多个作用域由语言处理器维护。SafeSEH 表限制哪些地址是该映像的有效异常处理器；SEHOP 处理链的完整形状。系统决定某个记录不能调用时，不能假定必然先发生一次 handler 的 NX 异常。

模块依据：N23-32 `RtlDispatchException` RVA `0x6d290`，`0x6d30c` 读 `FS:[0]`，`0x6d347` 调用 `RtlpIsValidExceptionChain`，`0x6d397` 调用 `RtlIsValidHandler`，`0x6d3c1` 调用执行包装。SafeSEH 的公开定义见 [/SAFESEH](https://learn.microsoft.com/en-us/cpp/build/reference/safeseh-image-has-safe-exception-handlers)。这些系统规则不等同于应用自行增加的参数预检。

### x64：函数表、展开元数据与语言处理器

```c
/* x64 PE 函数表条目；三个地址均为相对映像基址的 RVA。 */
typedef struct _RUNTIME_FUNCTION {
    DWORD BeginAddress; /* 编译/登记方给出的代码范围起点 RVA，系统查找函数时读取。 */
    DWORD EndAddress;   /* 代码范围的排他末尾 RVA，与 BeginAddress 一同限定所属函数。 */
    DWORD UnwindData;   /* 系统据此定位展开元数据；随所属映像或动态函数表保持有效。 */
} RUNTIME_FUNCTION;

/* x64 Windows SDK 的分派数据；分派器写，当前语言处理器读取和更新。 */
typedef struct _DISPATCHER_CONTEXT {
    DWORD64 ControlPc;                /* 本次正在搜索/展开的位置，语言处理器据此选择作用域。 */
    DWORD64 ImageBase;                /* 当前函数所属映像基址，用于解释函数表与 handler 数据中的 RVA。 */
    PRUNTIME_FUNCTION FunctionEntry;  /* 借用当前函数表条目，不转移函数表资源。 */
    DWORD64 EstablisherFrame;         /* 当前候选函数帧的固定栈区域基址，供语言处理器定位帧数据。 */
    DWORD64 TargetIp;                 /* 本次展开的目标位置，按分派/展开阶段的实际用途消费。 */
    PCONTEXT ContextRecord;           /* 当前搜索或展开使用的工作现场 */
    PEXCEPTION_ROUTINE LanguageHandler; /* 本次由展开信息取得的语言处理器，系统同步调用。 */
    PVOID HandlerData;                /* 借用语言处理器的私有元数据，具体布局由该处理器解释。 */
    PUNWIND_HISTORY_TABLE HistoryTable; /* 借用本次查找/展开使用的历史表，不构成新的模块索引所有者。 */
    DWORD ScopeIndex;                 /* 本次作用域搜索/展开位置，由对应系统与语言处理器流程维护。 */
    DWORD Fill0;                      /* 系统布局中的填充字段，无独立业务状态。 */
} DISPATCHER_CONTEXT;
```

x64 不使用 `FS:[0]` 注册链。`RtlLookupFunctionEntry` 根据当前搜索位置 `ControlPc` 查找函数的 `RUNTIME_FUNCTION` 条目；静态映像通过异常目录提供函数表，动态生成代码可通过 `RtlAddFunctionTable`、`RtlInstallFunctionTableCallback` 等提供函数范围及展开信息。`UNWIND_INFO` 描述栈分配、非易失寄存器保存、帧寄存器、链式元数据，以及语言处理器和私有数据。`EstablisherFrame` 标识当前候选函数帧的固定栈区域基址，供语言处理器定位本帧数据。

| `UNWIND_INFO` 标志 | 消费者与作用 |
|---|---|
| `UNW_FLAG_EHANDLER` | 搜索异常处理目标时取得语言处理器 |
| `UNW_FLAG_UHANDLER` | 真实展开时取得清理处理器 |
| `UNW_FLAG_CHAININFO` | 接到主展开条目，继续解释其展开信息 |

```mermaid
flowchart TD
    A[异常 CONTEXT] --> B[建立搜索工作副本]
    B --> C[以当前 ControlPc 查函数表]
    C -->|无条目，按 leaf 语义| D[从工作 RSP 读取返回 PC / RSP 加 8]
    D --> C
    C -->|有条目| E[解释 prolog / epilog / UNWIND_INFO]
    E --> F[得到调用者工作现场与 EstablisherFrame]
    F --> G{当前范围有可用 EH 处理器}
    G -->|否| C
    G -->|是| H[构造 DISPATCHER_CONTEXT / 调用语言处理器]
    H -->|继续搜索| C
    H -->|继续执行| I[保留异常 CONTEXT / VCH / 返回 TRUE]
    H -->|选定处理目标| J[RtlUnwindEx]
    H -->|嵌套或碰撞| K[调整工作现场和分派数据]
    K --> C
```

序言和尾声只完成了部分入栈或退栈动作，系统按实际 ControlPc 解释已发生的效果；不能在这些位置无条件调用函数体的语言处理器。没有函数表的代码按 leaf 规则处理，不代表任意汇编帧都能省略展开信息。[x64 异常机制](https://learn.microsoft.com/en-us/cpp/build/exception-handling-x64)、[RtlLookupFunctionEntry](https://learn.microsoft.com/en-us/windows/win32/api/winnt/nf-winnt-rtllookupfunctionentry)、[RtlVirtualUnwind](https://learn.microsoft.com/en-us/windows/win32/api/winnt/nf-winnt-rtlvirtualunwind)。

语言处理器收到的第三个参数是异常 `CONTEXT`；`DISPATCHER_CONTEXT.ContextRecord` 是工作现场。二者职责不同：修改前者可改变恢复点，后者支持逐帧搜索与展开。N23-64 `0x1e8b7–0x1e8c1` 同时传入这两份数据。

### 从 C 过滤器到真正的处理块

MSVC x64 的 `__C_specific_handler` 解释 scope 表：

```c
/* SCOPE_TABLE_AMD64 的记录形状；ScopeRecord 的项数由 Count 指定。 */
typedef struct _SCOPE_TABLE_AMD64 {
    DWORD Count;                      /* 编译器给出的有效 ScopeRecord 项数，语言处理器读取。 */
    struct {
        DWORD BeginAddress;           /* 本作用域起点 RVA，用于匹配当前 ControlPc。 */
        DWORD EndAddress;             /* 本作用域排他末尾 RVA。 */
        DWORD HandlerAddress;         /* filter/finally 的地址编码；1 为正文所述直接选择处理块的特殊值。 */
        DWORD JumpTarget;             /* 处理块目标 RVA；0 表示终结处理项，展开时执行相应 finally。 */
    } ScopeRecord[1];
} SCOPE_TABLE_AMD64;
```

搜索阶段，`__C_specific_handler` 根据 `ControlPc` 找到覆盖当前位置的 scope 记录，并执行该记录的 filter（过滤函数）。filter 返回负数时，语言处理器请求继续执行；返回零时继续搜索；返回正数时，语言处理器选定该记录的 `JumpTarget`，调用 `RtlUnwindEx` 展开。`HandlerAddress == 1` 表示直接选中处理块，不调用过滤函数。`JumpTarget == 0` 的记录则描述终结处理，在展开阶段执行对应的 finally。

过滤器是在异常分派调用链中执行，原故障帧还未被真实展开，所以仍可读取原帧局部数据。`__except` 块则在展开完成后进入；不能把“filter 被调用”当成“处理块已经执行”。N23-64 的 `__C_specific_handler` RVA `0x8f7b0`，`0x8f845` 调用 filter，`0x8f889` 调用 `RtlUnwindEx`，展开分支在 `0x8f8a1` 之后。[过滤器和处理块语义](https://learn.microsoft.com/en-us/cpp/cpp/try-except-statement)。

## 展开与恢复

### 真实展开与清理

```c
/* 在当前线程发起真实展开；target_frame/target_ip 指定目标帧与续行，
 * record 为关联异常，return_value 交目标返回值现场消费；不接手记录存储。
 * 展开会调用语言处理器和终结处理，成功控制转移不按普通函数返回理解。 */
VOID NTAPI RtlUnwind(PVOID target_frame, PVOID target_ip,
                    PEXCEPTION_RECORD record, PVOID return_value);
/* 同上展开用途，context/history 为本次系统展开借用的工作存储，
 * 不代表调用方另行拥有 Windows 在途帧或可以跳过系统清理。 */
VOID NTAPI RtlUnwindEx(PVOID target_frame, PVOID target_ip,
                      PEXCEPTION_RECORD record, PVOID return_value,
                      PCONTEXT context, PUNWIND_HISTORY_TABLE history);
```

真实展开的目标由语言处理器或显式调用方决定。Windows 沿实际调用帧向目标前进，并调用需要参与展开的语言处理器；语言处理器再解释本语言的元数据，执行 finally 或对象清理。Windows 不会仅因栈中保存了句柄，就自动调用 `CloseHandle`。

```mermaid
sequenceDiagram
    participant L as 选中目标的语言处理器
    participant U as RtlUnwind / RtlUnwindEx
    participant F as 被经过帧的语言处理器
    participant R as 现场恢复
    participant T as 目标处理块
    L->>U: TargetFrame / TargetIp / record / ReturnValue
    U->>U: 建立展开工作现场，设置 UNWINDING
    loop 沿实际帧向目标展开
        U->>F: 当前帧 / 展开标志 / dispatcher 信息
        F->>F: 执行该帧需要退出的 finally 或语言清理
        F-->>U: ContinueSearch 或 CollidedUnwind
        U->>U: 前进到下一帧或接续碰撞位置
    end
    U->>U: 目标帧处理 TARGET_UNWIND / 设置目标状态
    U->>R: 安装目标帧现场与续行地址
    R->>T: 开始执行 except / catch 等目标代码
```

`RtlVirtualUnwind` 只改工作现场并返回处理器信息，不执行上述清理；`RtlUnwindEx` 才调用展开处理器。x64 的函数表使它能够还原被经过帧需要的非易失状态，不提供每个历史帧全部易失寄存器的快照。

x86 的 `RtlUnwind` 沿异常注册链调用展开处理器并推进 `FS:[0]`；编译器处理器还负责目标函数内部的局部展开。N23-32 的实现捕获调用 `RtlUnwind` 的续行，在目标记录处通过 `NtContinue` 返回该续行；本版本不读取 `TargetIp` 参数，后续进入 `__except` 的跳转由语言运行时完成。不能用 x64 的目标安装细节解释这个 x86 分支。

`TargetFrame == NULL` 表示未指定目标帧的退出展开（exit unwind），系统据此设置 `EXCEPTION_EXIT_UNWIND`。这里的“退出”描述展开形式，并不表示自动调用 `ExitProcess`。后续结果仍取决于实际展开与终止路径，不能仅凭该参数认定清理已完成或进程将退出。接口语义见 [RtlUnwind](https://learn.microsoft.com/en-us/windows/win32/api/winnt/nf-winnt-rtlunwind)和 [RtlUnwindEx](https://learn.microsoft.com/en-us/windows/win32/api/winnt/nf-winnt-rtlunwindex)。

展开无法完成时不会假装到达处理块。N23-64 的 `RtlUnwindEx` 在系统展开操作失败时以该状态调用 `RtlRaiseStatus`；栈或帧条件不成立时抛出 `STATUS_BAD_STACK`，处理器 disposition 不成立时抛出 `STATUS_INVALID_DISPOSITION`。遍历未到达目标而结束时，不能前进的函数表分支抛出 `STATUS_BAD_FUNCTION_TABLE`；其余终结分支以当前记录和工作现场调用 `NtRaiseException(..., FALSE)`，进入第二次机会。对应冷代码为 RVA `0xac7b9–0xac82a`，其中 `0xac7ee` 为第二次机会调用。N23-32 对不成立的目标帧抛出 `STATUS_INVALID_UNWIND_TARGET`，注册链耗尽后也有第二次机会终结分支。因此 exit unwind 不能当成保证返回原调用方的普通清理函数。

`__finally` 也会在正常离开其作用域时执行；搜索过程中尚未决定离开作用域时，不因已经调用了外层 filter 就执行它。进程被强制终止不触发普遍的 finally 展开。[try-finally](https://learn.microsoft.com/en-us/cpp/cpp/try-finally-statement)。

### 嵌套异常与碰撞展开

#### 搜索中的处理器再次异常

语言处理器、filter、VEH、VCH 都是执行中的代码；它们发生的新异常拥有自己的异常记录与现场。`EXCEPTION_RECORD.ExceptionRecord` 可关联记录，但该链不是 x86 的注册链，也不是展开目标表。

`RtlpExecuteHandlerForException` 为调用底层语言处理器建立系统包装帧。N23-64 的包装帧带 `RtlpExceptionHandler` 元数据。新的搜索经过该包装时，它将原分派的 `EstablisherFrame` 交给新分派器，并返回 `ExceptionNestedException`。新分派器标记嵌套区间，搜索越过该范围时清除标志。若内层处理恢复新异常，原处理器继续；若选定外层目标，则按新目标真实展开。

该包装服务帧式语言处理器；不能推导 VEH/VCH 也自动具有一套相同的嵌套包装协议。向量回调自己的异常仍走实际分派链。

#### 展开中的处理器改变展开位置

N23-64 `RtlpExecuteHandlerForUnwind` 的包装处理器是 `RtlpUnwindHandler`。展开中的 finally 或清理代码产生新的展开，后续经过这个包装帧时，系统复制正在展开的 `DISPATCHER_CONTEXT`，返回 `ExceptionCollidedUnwind`。外层展开器据此取得新的工作现场、函数条目、ScopeIndex 和目标，设置碰撞标志后接续，而不是重新从旧起点执行全部清理。

```mermaid
flowchart TD
    A[调用语言处理器] --> B{处理器正常返回}
    B -->|是| C[消费 disposition]
    B -->|否，发生新异常或展开| D[新一轮异常流程]
    D --> E{经过哪个系统包装帧}
    E -->|搜索包装| F[NestedException / 标出嵌套区间]
    E -->|展开包装| G[CollidedUnwind / 复制展开位置]
    F --> H[按新异常继续搜索]
    G --> I[按已更新位置接续展开]
```

模块依据：N23-64 `RtlpExecuteHandlerForException` RVA `0xa5e90`，其 `UNWIND_INFO` 指向 `RtlpExceptionHandler` RVA `0xa5e60`；`RtlpExecuteHandlerForUnwind` RVA `0xa5f10`，其处理器为 `RtlpUnwindHandler` RVA `0xa5eb0`。后者在 `0xa5efa` 返回 3；`RtlUnwindEx` 的 `0x20312–0x203e5` 消费该分支。分派器收到不属于其协议的 disposition 时，会抛出 `STATUS_INVALID_DISPOSITION`；不能把任意返回值当成继续搜索。

### 恢复执行的实际边界

#### NtContinue 与系统返回

`NtContinue` 消费调用方给定的 `CONTEXT`，安装当前线程请求的现场，不搜索处理器，也不补跑 finally。它不负责恢复 TEB 中任意由应用改动的元数据，更不是线程调度或跨线程状态发布接口。

K23 中 `NtContinue` RVA `0x41e960` 转入 `NtContinueEx`。用户请求由 `KiContinuePreviousModeUser` 读取：取得请求的现场组及扩展布局，处理系统允许的用户态现场，再由 `KeContextToKframes` 写入当前内核返回帧。系统返回恢复目标 PC/SP。实际现场处理失败返回状态；恢复成功后从目标继续执行。`test_alert` 参与系统的 alert/APC 处理，不能解释成“是否做异常搜索”。

#### RtlRestoreContext 与保护策略

x64 的 `RtlRestoreContext` 包含不同的现场恢复路径。N23-64 在基础组满足相应条件时可以直接执行 `XRSTOR` / `FXRSTOR` 及寄存器恢复；其它分支调用 `NtContinue`。`KiUserExceptionDispatcher` 使用的 `RtlGuardRestoreContext` 还会按进程的控制流保护策略处理恢复目标与 SP。N23-32 的 `RtlRestoreContext` 则直接调用 `NtContinue`。

系统提供恢复入口，不意味着它会接受任意 PC、SP、标志和 CET 状态。K23 的 `KiContinuePreviousModeUser` 调用 `KeVerifyContextXStateCetU` 和 `KeVerifyContextRecord`；N23-64 的 `RtlGuardRestoreContext` 存在控制流与栈约束分支。应用改 PC/SP 后的行为仍受这些系统规则约束。

`RtlRestoreContext` 还为 `STATUS_LONGJUMP` 与 `STATUS_UNWIND_CONSOLIDATE` 提供特殊语义：前者从跳转缓冲补非易失现场；后者在折叠帧视图下调用 consolidation callback，由 callback 返回目标 PC。这些语义不等价于重新搜索 VEH 或按一般异常重新展开。[RtlRestoreContext](https://learn.microsoft.com/en-us/windows/win32/api/winnt/nf-winnt-rtlrestorecontext)。

| 请求 | 是否自动搜索 | 是否自动执行帧清理 | 最终消费的数据 |
|---|---|---|---|
| 处理器返回继续执行 | 已经过本次搜索的一部分 | 不为恢复而展开原帧 | 异常 `CONTEXT`，含处理器的修改 |
| `NtContinue` | 否 | 否 | 调用方提交的系统 `CONTEXT` |
| `RtlRestoreContext` | 否 | 不进行一般逐帧清理 | 系统 `CONTEXT` 及可选特殊记录 |
| `RtlUnwindEx` | 不重新进行选择目标的搜索 | 沿到目标的真实路径调用清理处理器 | 展开得到的目标现场 |

继续执行并不保证跨过故障：AV、除零和非法指令在 PC 与致错条件都未改变时会再次故障。断点、单步和软件抛出的续行 PC 则必须按具体入口解释，不能统一加一或统一重试。[异常记录定义](https://learn.microsoft.com/en-us/windows/win32/api/winnt/ns-winnt-exception_record)。

## 未处理异常与终止

### 启动帧在普通搜索中参与

Windows 建立的线程启动调用链包含真实异常处理帧。N23-64 的 `RtlUserThreadStart` 带有 `__C_specific_handler` 元数据和一个受保护作用域。该作用域的 filter 是编译器拆出的过滤函数片段（funclet），位于 RVA `0xaa491`；对应处理块位于 RVA `0x5af8d`。filter 读取 ntdll 保存的系统顶层过滤入口：存在时调用该入口，否则调用 `RtlUnhandledExceptionFilter2`。系统选中启动处理块后，该块在 `0x5af93` 调用 `NtTerminateProcess`。

N23-32 的 `RtlInitializeExceptionChain` 建立线程根注册链，`___RtlUserThreadStart` 带实际 SEH 帧。其 filter 在 `0x6c3c0–0x6c452` 调用已安装的顶层入口或 `RtlUnhandledExceptionFilter2`，处理块在 `0x6c453–0x6c45b` 调用 `NtTerminateProcess`。

因此，UEF 可以在 `RtlDispatchException` 的首次帧搜索尚未返回时运行。若此前某帧已决定处理，或实际执行栈根本不包含该启动帧，不能假定 UEF 会被额外调用。

### 应用顶层过滤器与系统默认处理

```c
/* 设置进程顶层过滤器并返回此前入口；不提供可靠的全局异常收尾或展开完成通知。 */
LPTOP_LEVEL_EXCEPTION_FILTER WINAPI SetUnhandledExceptionFilter(
    LPTOP_LEVEL_EXCEPTION_FILTER filter);
/* 借用当前分派调用提供的异常事实与现场，返回本次过滤结果供调用方消费。
 * 可触发系统默认处理；到达时机及调试器分支按正文的平台依据解释。 */
LONG WINAPI UnhandledExceptionFilter(PEXCEPTION_POINTERS information);
```

`SetUnhandledExceptionFilter` 设置进程范围的应用 filter，替换此前值并返回原指针，不自动建立应用自定义的调用链。系统默认 `UnhandledExceptionFilter` 在满足未调试等调用条件时调用该 filter。

```mermaid
flowchart TD
    A[启动帧 filter 或显式调用方] --> B[UnhandledExceptionFilter]
    B --> C{系统调试状态与当前异常分支}
    C -->|交调试器继续| D[返回 CONTINUE_SEARCH]
    C -->|允许应用 filter| E{已登记的应用 filter}
    E -->|返回 -1| F[向帧分派器请求恢复]
    E -->|返回 1| G[向帧分派器请求进入处理块]
    E -->|返回 0 或无 filter| H[默认错误处理]
    H --> I[WER / 错误模式与 Job 策略 / 即时调试]
    I -->|继续交调试器| D
    I -->|选定处理块| G
    I -->|直接终止| J[NtTerminateProcess]
    G --> K[由实际帧执行展开和处理块]
    K --> J
```

B26 `UnhandledExceptionFilter` RVA `0x10f8b0` 的真实分支包括：`BasepIsDebugPortPresent`、系统已知异常过滤、应用 filter、错误模式和 Job 策略、`BasepReportFault`、即时调试，以及直接 `NtTerminateProcess`。`0x10fa9e` 调用解码后的应用 filter，`0x10fbf5` 调用 `BasepReportFault`，`0x10fe28` 直接终止。因而默认处理不能固定写成“显示消息框后调用 ExitProcess”。

应用 filter 返回 0 的含义是继续默认 UEF 处理，不等于系统 `UnhandledExceptionFilter` 必须立即返回 0。应用 filter 返回 1 也不是普通函数意义上的“忽略异常”，而是让实际外层处理帧执行自己的处理块。[SetUnhandledExceptionFilter](https://learn.microsoft.com/en-us/windows/win32/api/errhandlingapi/nf-errhandlingapi-setunhandledexceptionfilter)、[UnhandledExceptionFilter](https://learn.microsoft.com/en-us/windows/win32/api/errhandlingapi/nf-errhandlingapi-unhandledexceptionfilter)。

### 第二次机会与系统错误处理通道

当用户态分派返回 FALSE，`KiUserExceptionDispatcher` 以 FALSE 调用 `NtRaiseException`。K23 `KiDispatchException` 的 `0x4b937f–0x4b93b8` 依次执行第二次机会调试转发与系统异常通道转发；均未处理时以本次异常状态调用 `ZwTerminateProcess`。

`DbgkForwardException` 的第二个参数在 K23 中选择调试端口或系统异常端口，第三个参数标识第二次机会。它向调试对象发送事件，或取得系统异常端口并通过 LPC 路径处理；若系统端口仍未处理，可进入 `DbgkpSendErrorMessage`。后者启动系统错误处理、通过 ALPC 发送记录，消费错误处理回复，并释放端口引用和配对的进程冻结；回复要求调试时再走调试转发。

这条内核错误通道与 `UnhandledExceptionFilter` 内部请求 WER 是两个入口，不能把它们串成“第二次机会后内核必定调用应用 UEF”。WER 负责崩溃报告、转储与恢复/重启等错误处理能力；它不替应用重新选择普通 SEH 处理目标。报告与界面受系统配置和错误模式决定，并不是每次异常必经的步骤。[Windows Error Reporting](https://learn.microsoft.com/en-us/windows/win32/wer/windows-error-reporting)。

K23 定位：`DbgkForwardException` RVA `0x939554`；`0x93961c` 取得系统异常端口，`0x93966d` 调用 `DbgkpSendApiMessageLpc`，`0x939697` 调用调试对象路径，`0x9396bd` 调用 `DbgkpSendErrorMessage`。后者 RVA `0x93a26c`，在 `0x93a358` 启动系统错误处理，在 `0x93a62e`、`0x93a689` 进行 ALPC 交互，在 `0x93a68e` 读取回复。`DbgkpStartSystemErrorHandler` RVA `0x93a74c` 通过 WNF 和系统事件通知错误处理服务。

### 从 UEF 请求 WER 到报告进程

B26 通过延迟导入调用 `kernel32.dll` 提供的 `BasepReportFault`。下图继续跟随 K3226 的实际调用链，说明报告服务请求、必要时的报告进程创建，以及结果和资源由谁处理：

```mermaid
sequenceDiagram
    participant U as KernelBase UEF
    participant K as kernel32 报告调用帧
    participant N as ntdll WER 通信
    participant S as WerSvc
    participant P as WerFault 报告进程
    U->>K: BasepReportFault / WerpReportFault
    K->>K: 创建事件、共享 section、映射与传递用句柄
    K->>N: RtlWerpReportException
    N->>N: ReportExceptionInternal / SendMessageToWERService
    N->>S: 启动通知与等待 / 连接 ALPC 端口 / 发送报告请求
    S-->>N: 服务回复与报告控制结果
    N-->>K: 状态与输出
    alt 服务请求实际失败且进入本地启动分支
        K->>K: GetCrashVerticalPaths / StartCrashVertical
        K->>P: CreateProcessW，WerFault 或 WerFaultSecure
    end
    K->>K: 按已取得的报告控制结果等待事件、进程或恢复动作
    K->>K: 关闭本帧句柄，解除 section 映射
    K-->>U: 报告处理结果
    U->>U: 继续默认过滤、即时调试、处理块或终止分支
```

N26 的服务端口字符串为 `\WindowsErrorReportingServicePort`。`SendMessageToWERService` 先发起服务启动并等待，再调用 `NtAlpcConnectPort` 和 `NtAlpcSendWaitReceivePort`；它读取回复后关闭本次连接。K3226 的 `WerpReportFaultInternal` 消费返回状态及报告控制输出，成功受理不等于已经恢复故障线程，也不等于已经执行应用的异常展开。

服务请求失败时，K3226 对 `STATUS_STACK_OVERFLOW` 分支返回不能本地启动的结果；其余到达 `StartCrashVertical` 的分支构造与进程架构和保护类型对应的报告程序路径，调用真实 `CreateProcessW`。路径选择包括 `WerFault.exe` 与 `WerFaultSecure.exe`，不是统一固定某一目录或某一位数。报告调用帧持有的事件、映射与复制句柄，在其结果和失败收尾中释放；它不替应用关闭任意业务句柄。

模块位置：K3226 `BasepReportFault` RVA `0x624e0`，`WerpReportFaultInternal` RVA `0x50e94`，`0x512f4` 请求 ntdll，`0x513bd` 进入本地启动，`0x514b9` 等待，`0x515d8–0x5167a` 收尾。`StartCrashVertical` RVA `0x787c8`，`0x78a33` 调用 `CreateProcessW`。N26 `RtlWerpReportException` RVA `0x13a9a0` 跳入 `ReportExceptionInternal` RVA `0xcb91c`；后者在 `0xcb9da` 调用 `SendMessageToWERService` RVA `0xcc5e4`，`0xcc7b0` 连接端口，`0xcc7f2` 发送请求。此处定义报告入口与其结果的消费者，不把 WerFault 的报告采集处理误称为另一轮 SEH 搜索。

### 终止不等于异常展开

| 到达方式 | 帧与资源的结果 |
|---|---|
| 捕获并展开到选定 `__except` / `catch` | 经过的帧按语言展开元数据运行清理 |
| 线程入口正常返回 | 沿 Windows 线程退出流程执行，不等于未处理异常终止 |
| 启动帧处理块或系统默认路径调用 `NtTerminateProcess` | 终止整个进程，不只结束故障线程 |
| `TerminateProcess` | 停止进程所有线程，取消待处理 IO，不发送 DLL 进程分离通知 |
| `ExitProcess` | 按自身定义执行 DLL_PROCESS_DETACH 等退出动作，不能代替前一行解释异常终止 |

普通 C 帧被退栈不等于其显式资源已释放。反过来，进程终止时系统释放进程资源，也不等于执行了每个 C++ 析构、finally 或 DLL detach。[TerminateProcess](https://learn.microsoft.com/en-us/windows/win32/api/processthreadsapi/nf-processthreadsapi-terminateprocess)、[ExitProcess](https://learn.microsoft.com/en-us/windows/win32/api/processthreadsapi/nf-processthreadsapi-exitprocess)。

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

### 软件提交与 x86 分派帧

软件 `NtRaiseException` 经 `whNtRaiseException` 进入 `Wow64NtRaiseException`。后者先处理请求的 x86 现场，再转换记录，进入 `Wow64pDispatchException`。这条调用链不要求先制造一次硬件异常来经过前图中的原生展开。

`Wow64pDispatchException` RVA `0xb7ec` 取得 x86 CPU 现场并通知调试器；未处理则调用 `Wow64pSetupExceptionDispatch`。后者 RVA `0xcf54` 以 x86 ESP 为基础建立扩展现场与记录，`0xd166` 调用 `RtlCopyContext`，`0xd1ec` 设置 x86 SP，`0xd1f6–0xd1fc` 设置 `Ntdll32KiUserExceptionDispatcher`。新分派不是把 64 位 `EXCEPTION_RECORD` 指针直接交给 32 位 handler。

转换保留异常类型和架构含义，而非承诺数值完全不变：W23 对原生传输使用 WoW64 断点/单步状态，再交 x86 可见记录；x86 指针和参数按 32 位形状转换。恢复现场也必须走与提交架构匹配的 CONTEXT 路径，不能把 `WOW64_CONTEXT` 当成原生 x64 `CONTEXT`。

### 恢复现场与 callback 边界

W23 的 `Wow64NtContinue` 位于 RVA `0xcd3c`，先调用 `CpuSetContext` 写入 x86 现场。普通转换返回时，WoW64 的 CPU 模拟循环读取该现场并恢复执行；如果还需要返回原生异常转换调用帧，则先返回相应转换链，再调用原生 `NtContinueEx`。因此，x86 的 `NtContinue` 不会每次都把同一块 `CONTEXT32` 直接交给原生内核安装。

WoW64 未捕获的系统 callback 异常还受该类 callback 边界的策略约束；不能仅凭前面的异常分派流程，就认定异常会越过所有 user32 帧回到应用调用者。具体边界见 [系统 callback 边界](#系统-callback-边界)。

## 特殊分支与语言边界

### noncontinuable 与 fast-fail

不可继续（noncontinuable）标志禁止处理器通过普通继续执行结果恢复本次异常现场，但不禁止系统搜索处理块。N23 的帧分派分支收到语言处理器的 `ExceptionContinueExecution` 后，如果记录带有该标志，就抛出 `STATUS_NONCONTINUABLE_EXCEPTION`。因此，noncontinuable 不等于跳过所有处理器并强制终止。公开语义见 [Exception Handling](https://learn.microsoft.com/en-us/windows/win32/debug/exception-handling)。

`__fastfail` 和 `RaiseFailFastException` 则明确绕过普通向量与帧搜索：

```mermaid
flowchart TD
    A[__fastfail / int 29h] --> B[KiRaiseSecurityCheckFailure]
    B --> C{来源模式}
    C -->|用户态| D[KiFastFailDispatch / FirstChance FALSE]
    D --> E[第二次机会 / 系统错误处理 / 进程终止]
    C -->|内核态| F[BugCheck 0x139]
    G[RaiseFailFastException] --> H[准备异常与现场 / WER 服务路径]
    H --> I[NtRaiseException FALSE 或专用非继续恢复入口]
    I --> E
```

`__fastfail` 的用户态异常码为 `0xc0000409`，首参数为 fast-fail 原因；`RaiseFailFastException` 未提供记录时使用 `STATUS_FAIL_FAST_EXCEPTION`，不是同一个默认异常码。

K23 `KiRaiseSecurityCheckFailure` RVA `0x432080`，`0x4323c5` 设置 `0xc0000409`；`KiFastFailDispatch` 在 `0x4346f2` 将 FirstChance 置 FALSE 后进入 `KiDispatchException`，内核态则到 bugcheck。

B26 `RaiseFailFastException` RVA `0x10a480`，请求 WER 服务后走第二次机会投递分支。

公开语义见 [__fastfail](https://learn.microsoft.com/en-us/cpp/intrinsics/fastfail)、[RaiseFailFastException](https://learn.microsoft.com/en-us/windows/win32/api/errhandlingapi/nf-errhandlingapi-raisefailfastexception)。

### C++ 语言运行时

Windows 提供记录传输、帧枚举、展开与现场安装；C++ 的类型匹配、catch 选择、异常对象与析构由编译器生成数据和语言运行时处理。它们作为语言处理器参与同一套 Windows 帧机制，不是 Windows 分派器内建的一套 C++ 类型系统。

MSVC `/EHsc` 的 `catch (...)` 不捕获 AV 等异步结构化异常，也不保证为这种异常生成全部自动对象的清理；`/EHa` 的覆盖不同。因此“Windows 能展开此函数”与“本函数必定为任意异常执行所有 C++ 析构”是两个命题。[编译器异常模型](https://learn.microsoft.com/en-us/cpp/build/reference/eh-exception-handling-model)。

### 系统 callback 边界

普通同步回调是实际函数调用，异常先沿实际帧寻找处理器。但 Windows 的某些 callback 分派帧自己具有处理策略，尤其不能把窗口过程未捕获异常的传播写成任意版本通用的规则。

Microsoft 的 `WNDPROC` 文档按系统版本和 WoW64 / 原生位数列出抑制、过滤后抑制和终止等行为；该表不是所有 callback 类型的统一协议。确定某一 callback 异常结果，需要把该类系统分派帧算进实际调用链。`KiUserCallbackDispatcher` / `NtCallbackReturn` 的内核回调返回，也不是 `KiUserExceptionDispatcher` / `NtContinue` 的别名。[WNDPROC](https://learn.microsoft.com/en-us/windows/win32/api/winuser/nc-winuser-wndproc)。

### 内核态异常

K23 `KiDispatchException` 的内核态分支从内核帧取得 `CONTEXT`，首次 KD 机会未处理后，调用内核版本的 `RtlDispatchException` 搜索内核调用帧；仍未处理，再交 KD，最后进入 bugcheck。它不遍历应用的 VEH/UEF，也不把用户态处理器作为驱动异常的补救路径。

本版本普通未处理内核异常分支在 `0x4b8f67–0x4b8fa8`，最终 `KeBugCheckEx(0x1e, ...)`；fast-fail 的内核态路径使用 `0x139`。实际异常发生的 IRQL 和故障种类还决定陷阱入口是否直接 bugcheck，不能承诺所有内核故障都先经过可恢复 SEH。官方内核异常使用范围见 [Handling Exceptions](https://learn.microsoft.com/en-us/windows-hardware/drivers/kernel/handling-exceptions)。

## 模块定位索引

下表记录本文涉及的机制在指定模块中的位置，不把地址定义成应用接口。RVA 均相对各自模块映像基址。

| 模块 | 函数 / 数据位置 | RVA | 说明 |
|---|---|---|---|
| K23 | `KiDispatchException` | `0x30cac0` | 内核分派主入口 |
| K23 | 其用户态冷分支 | `0x4b8fae` | 调试通知、用户帧交付、最终终止 |
| K23 | `KiRaiseException` / `KyRaiseException` | `0x5787a0` / `0x578980` | 软件提交记录与现场 |
| K23 | `KiContinuePreviousModeUser` | `0x30d004` | 用户现场读取与安装 |
| K23 | `DbgkForwardException` | `0x939554` | 调试对象及系统异常端口 |
| K23 | `DbgkpSendErrorMessage` | `0x93a26c` | 系统错误处理通信与回复 |
| K23 | `KiFastFailDispatch` | `0x434640` | fast-fail 的第二次机会入口 |
| N23-64 | `KiUserExceptionDispatcher` | `0xa4e70` | 分派、恢复或二次投递 |
| N23-64 | `RtlDispatchException` | `0x1e640` | VEH、函数表搜索与 VCH 出口 |
| N23-64 | `RtlpCallVectoredHandlers` | `0x78028` | 两条向量链的调用与条目寿命 |
| N23-64 | `__C_specific_handler` | `0x8f7b0` | C scope、filter 与 finally |
| N23-64 | `RtlUnwindEx` | `0x1ff40` | 真实展开 |
| N23-64 | `RtlGuardRestoreContext` / `RtlRestoreContext` | `0x6da10` / `0xa5360` | 保护策略入口与实际恢复 |
| N23-64 | `RtlUserThreadStart` / filter funclet | `0x5af50` / `0xaa491` | 线程根过滤与终止 |
| N23-32 | `KiUserExceptionDispatcher` | `0x79470` | x86 分派入口 |
| N23-32 | `RtlDispatchException` | `0x6d290` | TEB32 异常链搜索 |
| N23-32 | `RtlUnwind` | `0x6d130` | 注册链真实展开 |
| N23-32 | `RtlInitializeExceptionChain` | `0x6c340` | 线程根异常链 |
| W23 | `Wow64NtRaiseException` | `0xcbb4` | x86 软件提交与记录转换 |
| W23 | `Wow64pDispatchException` / `Wow64pSetupExceptionDispatch` | `0xb7ec` / `0xcf54` | 调试通知与 x86 用户帧建立 |
| W23 | `Wow64PrepareForException` | `0x1b0f0` | 原生异常进入 WoW64 的转换准备 |
| N26 | `RtlDispatchException` / VCH 调用 | `0xc6390` / `0xc65a8` | 新版本的普通分派出口 |
| B26 | `UnhandledExceptionFilter` | `0x10f8b0` | 应用 filter 与默认错误处理 |
| B26 | `SetUnhandledExceptionFilter` | `0xe9fe0` | 应用顶层 filter 的进程状态 |
| B26 | `RaiseFailFastException` | `0x10a480` | WER 与第二次机会投递 |
| K3226 | `BasepReportFault` / `WerpReportFaultInternal` | `0x624e0` / `0x50e94` | WER 报告帧、请求与收尾 |
| K3226 | `StartCrashVertical` | `0x787c8` | 本地报告进程启动分支 |
| N26 | `RtlWerpReportException` / `SendMessageToWERService` | `0x13a9a0` / `0xcc5e4` | WER 服务请求与 ALPC 通信 |
