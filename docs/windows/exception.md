# Windows 异常投递、分派与搜索

本文沿异常产生、内核交付、用户态分派和帧搜索说明 Windows 如何选择继续执行或处理目标。选定目标后的清理与现场安装见[展开与恢复](unwind.md)，默认过滤、报告和终止见[未处理异常与终止](termination.md)。

模块标识、平台与版本边界见[Windows 机制总览](../windows.md#平台与版本依据)。本页保留对应系统模块观察和公开接口依据。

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

页故障是否能够消解、栈增长及 guard 的处理见[内存访问与异常结果](memory.md#cpu-故障陷阱与内存管理)。除零、非法指令和调试陷阱等由各自内核入口组织异常记录，进入下述异常分派。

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

N23-64 `KiUserExceptionDispatcher` RVA `0xa4e70`：`0xa4e99` 分派，`0xa4ea7` 恢复，`0xa4ebe` 第二次机会投递。N23-32 RVA `0x79470`：对应调用位于 `0x79491`、`0x7949f`、`0x794ac`。x64 入口还先调用已安装的 `Wow64PrepareForException` 指针；该分支见 [WoW64](wow64.md#wow64-异常的跨架构往返)。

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

## 特殊分支与语言边界

### 不可继续异常

不可继续（noncontinuable）标志禁止处理器通过普通继续执行结果恢复本次异常现场，但不禁止系统搜索处理块。N23 的帧分派分支收到语言处理器的 `ExceptionContinueExecution` 后，如果记录带有该标志，就抛出 `STATUS_NONCONTINUABLE_EXCEPTION`。因此，noncontinuable 不等于跳过所有处理器并强制终止。公开语义见 [Exception Handling](https://learn.microsoft.com/en-us/windows/win32/debug/exception-handling)。

绕过普通向量与帧搜索的 fast-fail 路径见[错误报告与终止](termination.md#fast-fail)。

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

下列 RVA 相对各自模块映像基址，模块标识与文件版本见[平台与版本依据](../windows.md#平台与版本依据)。地址仅用于定位所述版本。

| 模块 | 函数 / 数据位置 | RVA | 说明 |
|---|---|---|---|
| K23 | `KiDispatchException` | `0x30cac0` | 内核分派主入口 |
| K23 | 其用户态冷分支 | `0x4b8fae` | 调试通知、用户帧交付、最终终止 |
| K23 | `KiRaiseException` / `KyRaiseException` | `0x5787a0` / `0x578980` | 软件提交记录与现场 |
| N23-64 | `KiUserExceptionDispatcher` | `0xa4e70` | 分派、恢复或二次投递 |
| N23-64 | `RtlDispatchException` | `0x1e640` | VEH、函数表搜索与 VCH 出口 |
| N23-64 | `RtlpCallVectoredHandlers` | `0x78028` | 两条向量链的调用与条目寿命 |
| N23-64 | `__C_specific_handler` | `0x8f7b0` | C scope、filter 与 finally |
| N23-32 | `KiUserExceptionDispatcher` | `0x79470` | x86 分派入口 |
| N23-32 | `RtlDispatchException` | `0x6d290` | TEB32 异常链搜索 |
| N26 | `RtlDispatchException` / VCH 调用 | `0xc6390` / `0xc65a8` | 新版本的普通分派出口 |
