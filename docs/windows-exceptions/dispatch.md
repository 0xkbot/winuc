# 异常投递与分派

本文是 [Windows 异常处理流程](README.md)的一部分，适用范围与系统模块简称见[平台与版本依据](README.md#平台与版本依据)。内部函数名、偏移和 RVA 只对应其中注明的架构与版本。

## 异常从哪里进入

### CPU 故障、陷阱与内存管理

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

### 软件抛出有两条入口

```c
VOID WINAPI RaiseException(DWORD code, DWORD flags,
                          DWORD count, const ULONG_PTR *arguments);
VOID NTAPI RtlRaiseException(PEXCEPTION_RECORD record);
NTSTATUS NTAPI NtRaiseException(PEXCEPTION_RECORD record,
                               PCONTEXT context, BOOLEAN first_chance);
```

`RaiseException` 组装异常记录，交 `RtlRaiseException` 捕获软件调用现场。B26 的 `RaiseException` 在 RVA `0x0c5693` 调用导入的 `RtlRaiseException`。

N23-64 的 `RtlRaiseException` 捕获并虚拟展开自身帧，形成软件异常的调用者现场。未处于它检测到的调试状态时，先直接调用 `RtlDispatchException`；若用户态分派成功，直接恢复；若搜索失败，调用 `NtRaiseException(..., FALSE)`。调试分支调用 `NtRaiseException(..., TRUE)`，先把首次机会交给系统。N26 保留这两条分支。

N23-32 的 `RtlRaiseException` 则捕获 x86 现场后直接调用 `NtRaiseException(..., TRUE)`。因此不能把“软件抛出一定先陷入内核”和“软件抛出一定先调用用户态分派器”中的任意一条写成统一流程。

`NtRaiseException` 的调用方直接提供异常记录和 `CONTEXT`。K23 的 `KiRaiseException` 读取用户记录，`KyRaiseException` 读取并处理请求现场，将其安装到本次内核帧，再按调用方的 `first_chance` 进入 `KiDispatchException`。实际读取或现场安装失败时，该接口可以返回 NTSTATUS；成功恢复时，线程从提交现场指定的位置继续，不按普通 C 返回方式回到原调用点。

模块位置：N23-64 `RtlRaiseException` RVA `0x54800`，`0x54990` 直接分派；N23-32 RVA `0x9abf0`，`0x9ac1a–0x9ac20` 传入 TRUE；K23 `NtRaiseException` RVA `0x41edf0`，`KiRaiseException` RVA `0x5787a0`，`KyRaiseException` RVA `0x578980`。公开的软件异常契约见 [RaiseException](https://learn.microsoft.com/en-us/windows/win32/api/errhandlingapi/nf-errhandlingapi-raiseexception)。

## 内核分派与调试机会

### 首次机会如何交付用户态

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

### 调试器怎样回复

调试器通过 `WaitForDebugEvent` 收到 `EXCEPTION_DEBUG_EVENT`，其中 `EXCEPTION_DEBUG_INFO.dwFirstChance` 标识通知阶段。它可以修改目标线程现场，再调用 `ContinueDebugEvent`。

| 回复 | 首次机会 | 第二次机会 |
|---|---|---|
| `DBG_CONTINUE` | 标记已处理并恢复线程，不进入应用搜索 | 标记已处理并恢复线程 |
| `DBG_EXCEPTION_NOT_HANDLED` | 继续应用的向量与帧搜索 | 继续最终错误处理和终止 |

首次机会与第二次机会不是“调用两遍同一套 VEH/SEH”。第二次机会不会自动重新搜索应用帧。调试器的直接恢复也不经过用户态 `RtlDispatchException` 的 VCH 出口。[Debugger Exception Handling](https://learn.microsoft.com/en-us/windows/win32/debug/debugger-exception-handling)、[ContinueDebugEvent](https://learn.microsoft.com/en-us/windows/win32/api/debugapi/nf-debugapi-continuedebugevent)。

## 用户态分派入口

```c
/* 内部入口；不是供应用按普通 C ABI 调用的分派函数。 */
/* KiUserExceptionDispatcher：由内核或 WoW64 准备架构对应的输入帧。 */

BOOLEAN NTAPI RtlDispatchException(PEXCEPTION_RECORD record, PCONTEXT context);
NTSTATUS NTAPI NtContinue(PCONTEXT context, BOOLEAN test_alert);
```

`KiUserExceptionDispatcher` 调用 `RtlDispatchException`。后者返回 TRUE，表示请求按异常现场继续执行；返回 FALSE，表示此次用户态搜索没有处理异常。如果语言处理器已经选定处理块，并通过真实展开成功转移到该处理块，控制流就不会再沿这次 `RtlDispatchException` 调用返回。

| 分派结果 | N23-64 | N23-32 |
|---|---|---|
| TRUE | 调用 `RtlGuardRestoreContext`，随后进入实际恢复例程 | 调用 `NtContinue(context, FALSE)` |
| FALSE | 调用 `NtRaiseException(record, context, FALSE)` | 同左 |
| 恢复或再次投递实际返回错误 | 将 NTSTATUS 交 `RtlRaiseStatus` | 组装关联记录再抛出 |

N23-64 `KiUserExceptionDispatcher` RVA `0xa4e70`：`0xa4e99` 分派，`0xa4ea7` 恢复，`0xa4ebe` 第二次机会投递。N23-32 RVA `0x79470`：对应调用位于 `0x79491`、`0x7949f`、`0x794ac`。x64 入口还先调用已安装的 `Wow64PrepareForException` 指针；该分支见 [WoW64](wow64.md#wow64-x86-的完整往返)。

## VEH 与 VCH

### 进程级向量链

```c
LONG CALLBACK vectored_handler(PEXCEPTION_POINTERS information);
PVOID WINAPI AddVectoredExceptionHandler(ULONG first,
                                        PVECTORED_EXCEPTION_HANDLER handler);
PVOID WINAPI AddVectoredContinueHandler(ULONG first,
                                       PVECTORED_EXCEPTION_HANDLER handler);
```

VEH 和 VCH 是两条独立的进程级链，不依附某个函数帧。`first != 0` 插到相应链首，后续另一次链首插入会改变顺序。调用发生在正在分派异常的真实线程；收到的 `CONTEXT` 描述异常现场，并不意味着回调当前 CPU 已被恢复到该现场。

N23 的 `RtlpCallVectoredHandlers` 在锁内取得条目引用，释放链锁后调用真实回调，再回到锁内维护遍历与条目寿命。Windows 不跨回调持有这把向量链锁。删除注册与 DLL 卸载是不同动作，DLL 卸载不会自动撤销该注册。

公开语义见 [Vectored Exception Handling](https://learn.microsoft.com/en-us/windows/win32/debug/vectored-exception-handling)、[AddVectoredExceptionHandler](https://learn.microsoft.com/en-us/windows/win32/api/errhandlingapi/nf-errhandlingapi-addvectoredexceptionhandler)、[AddVectoredContinueHandler](https://learn.microsoft.com/en-us/windows/win32/api/errhandlingapi/nf-errhandlingapi-addvectoredcontinuehandler)。

### VCH 的实际调用条件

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
