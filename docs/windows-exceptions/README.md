# Windows 异常处理流程

本文独立说明 Windows 的异常产生、分派、搜索、展开、恢复与终止。范围为 Windows x64，以及运行在 x64 Windows 上的 WoW64 x86；内核态异常另列分支。WinUc 的异常交接契约见 [exception](../exception.md)，本文不定义后端替代实现。

下文的“调用帧”（frame）指一次函数调用在栈上保留的返回关系和局部存储；scope 指函数内部受异常处理保护的代码作用域。语言处理器根据编译器的元数据解释这些作用域。UEF 是顶层异常过滤逻辑（Unhandled Exception Filter）；PC 和 SP 分别指当前架构的指令指针与栈指针。

## 平台与版本依据

Microsoft 文档定义公开语义；内部调用关系、栈布局和分支由下列真实 Microsoft 系统模块的机器代码与匹配的公开 PDB 符号说明。内部函数名和 RVA 用于定位对应版本，不是跨版本接口。

| 标识 | 平台与模块 | 文件版本 |
|---|---|---|
| K23 | Windows 11 23H2，x64 `ntoskrnl.exe` | `10.0.22621.6199` |
| N23-64 / N23-32 | Windows 11 23H2，System32 / SysWOW64 `ntdll.dll` | `10.0.22621.6060` |
| W23 / C23 | Windows 11 23H2，x64 `wow64.dll` / `wow64cpu.dll` | `10.0.22621.2506` |
| N26 / B26 / K3226 | Windows 11 build 26300.9974，x64 `ntdll.dll` / `KernelBase.dll` / `kernel32.dll` | 三者均为 `10.0.26100.9974` |

OS build 与单个 DLL 的文件版本分别记录，不能互相替代。本文引用的模块结论只覆盖表内架构与版本；Wine、ARM64 和历史 Windows 的内部实现不由这些观察推导。

## 阅读导航

先读[完整主线](#参与者与完整主线)，再按异常所在阶段查阅。下列各篇只说明 Windows 的机制；WinUc 的交接职责由 [exception](../exception.md) 定义。

| 文档 | 内容 |
|---|---|
| [数据与现场](records.md) | 异常记录、现场、标志及各层返回值 |
| [异常投递与分派](dispatch.md) | 硬件与软件入口、内核交付、调试机会、用户分派、VEH/VCH |
| [帧搜索](search.md) | x86 注册链、x64 函数表、语言过滤器与处理块 |
| [展开与恢复](unwind.md) | 真实清理、嵌套异常、碰撞展开及系统现场恢复 |
| [未处理异常与终止](termination.md) | 启动帧、UEF、第二次机会、WER 与进程终止 |
| [WoW64 完整往返](wow64.md) | 原生异常与 x86 分派、展开、恢复的衔接 |
| [特殊分支与边界](boundaries.md) | noncontinuable、fast-fail、C++、系统 callback 与内核异常 |

## 参与者与完整主线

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

## 模块定位索引

下表记录本组文档涉及的机制在指定模块中的位置，不把地址定义成应用接口。RVA 均相对各自模块映像基址。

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
