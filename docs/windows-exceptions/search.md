# 帧搜索：x86 与 x64

本文是 [Windows 异常处理流程](README.md)的一部分，适用范围与系统模块简称见[平台与版本依据](README.md#平台与版本依据)。内部函数名、偏移和 RVA 只对应其中注明的架构与版本。

## x86：TEB32 的异常注册链

```c
typedef struct _EXCEPTION_REGISTRATION_RECORD {
    struct _EXCEPTION_REGISTRATION_RECORD *Next;
    PEXCEPTION_ROUTINE Handler;
} EXCEPTION_REGISTRATION_RECORD;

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

## x64：函数表、展开元数据与语言处理器

```c
/* x64 PE 函数表条目；三个地址均为相对映像基址的 RVA。 */
typedef struct _RUNTIME_FUNCTION {
    DWORD BeginAddress;
    DWORD EndAddress;
    DWORD UnwindData;
} RUNTIME_FUNCTION;

/* x64 Windows SDK 的分派数据；分派器写，当前语言处理器读取和更新。 */
typedef struct _DISPATCHER_CONTEXT {
    DWORD64 ControlPc;
    DWORD64 ImageBase;
    PRUNTIME_FUNCTION FunctionEntry;
    DWORD64 EstablisherFrame;
    DWORD64 TargetIp;
    PCONTEXT ContextRecord;           /* 当前搜索或展开使用的工作现场 */
    PEXCEPTION_ROUTINE LanguageHandler;
    PVOID HandlerData;
    PUNWIND_HISTORY_TABLE HistoryTable;
    DWORD ScopeIndex;
    DWORD Fill0;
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

## 从 C 过滤器到真正的处理块

MSVC x64 的 `__C_specific_handler` 解释 scope 表：

```c
/* SCOPE_TABLE_AMD64 的记录形状；ScopeRecord 的项数由 Count 指定。 */
typedef struct _SCOPE_TABLE_AMD64 {
    DWORD Count;
    struct {
        DWORD BeginAddress;
        DWORD EndAddress;
        DWORD HandlerAddress;
        DWORD JumpTarget;
    } ScopeRecord[1];
} SCOPE_TABLE_AMD64;
```

搜索阶段，`__C_specific_handler` 根据 `ControlPc` 找到覆盖当前位置的 scope 记录，并执行该记录的 filter（过滤函数）。filter 返回负数时，语言处理器请求继续执行；返回零时继续搜索；返回正数时，语言处理器选定该记录的 `JumpTarget`，调用 `RtlUnwindEx` 展开。`HandlerAddress == 1` 表示直接选中处理块，不调用过滤函数。`JumpTarget == 0` 的记录则描述终结处理，在展开阶段执行对应的 finally。

过滤器是在异常分派调用链中执行，原故障帧还未被真实展开，所以仍可读取原帧局部数据。`__except` 块则在展开完成后进入；不能把“filter 被调用”当成“处理块已经执行”。N23-64 的 `__C_specific_handler` RVA `0x8f7b0`，`0x8f845` 调用 filter，`0x8f889` 调用 `RtlUnwindEx`，展开分支在 `0x8f8a1` 之后。[过滤器和处理块语义](https://learn.microsoft.com/en-us/cpp/cpp/try-except-statement)。
