# Windows 未处理异常、错误报告与终止

本文说明线程启动帧过滤、应用顶层过滤器、第二次机会的最终处理、WER 通信与报告进程，以及 fast-fail 和终止结果。首次机会与普通帧搜索见[异常分派与搜索](exception.md)，真实清理与现场恢复见[展开与恢复](unwind.md)。

模块标识、平台与版本边界见[Windows 机制总览](../windows.md#平台与版本依据)。本页保留对应系统模块观察和公开接口依据。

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

## fast-fail

`__fastfail` 和 `RaiseFailFastException` 明确绕过普通向量与帧搜索：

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


## 模块定位索引

下列 RVA 相对各自模块映像基址，模块标识与文件版本见[平台与版本依据](../windows.md#平台与版本依据)。地址仅用于定位所述版本。

| 模块 | 函数 / 数据位置 | RVA | 说明 |
|---|---|---|---|
| K23 | `DbgkForwardException` | `0x939554` | 调试对象及系统异常端口 |
| K23 | `DbgkpSendErrorMessage` | `0x93a26c` | 系统错误处理通信与回复 |
| K23 | `KiFastFailDispatch` | `0x434640` | fast-fail 的第二次机会入口 |
| N23-64 | `RtlUserThreadStart` / filter funclet | `0x5af50` / `0xaa491` | 线程根过滤与终止 |
| N23-32 | `RtlInitializeExceptionChain` | `0x6c340` | 线程根异常链 |
| B26 | `UnhandledExceptionFilter` | `0x10f8b0` | 应用 filter 与默认错误处理 |
| B26 | `SetUnhandledExceptionFilter` | `0xe9fe0` | 应用顶层 filter 的进程状态 |
| B26 | `RaiseFailFastException` | `0x10a480` | WER 与第二次机会投递 |
| K3226 | `BasepReportFault` / `WerpReportFaultInternal` | `0x624e0` / `0x50e94` | WER 报告帧、请求与收尾 |
| K3226 | `StartCrashVertical` | `0x787c8` | 本地报告进程启动分支 |
| N26 | `RtlWerpReportException` / `SendMessageToWERService` | `0x13a9a0` / `0xcc5e4` | WER 服务请求与 ALPC 通信 |
