# exception：仿真故障、系统分派与未处理通知

## 用途

exception 将未被原 Unicorn hook 消费的仿真故障转换并投递 Windows，并在已登记的系统未处理回调中把交付的错误转为 UC 通知。样本处理器、搜索、恢复和展开沿 GUEST 的真实 Windows/Wine 流程执行。样本专用修复由仓库外代码负责。

### 异常处理范围

| 路径 | PE32 | PE32+ |
|---|---|---|
| 仿真故障投递 | 按故障时的 GUEST 逻辑模式选择 x86 或 AMD64 | 本构建的 AMD64 入口 |
| 受管 NX | x86 和 AMD64 各消费所属系统现场。AMD64 VEH 从当前线程的 TEB32 定位环境，PE32 模块 TLS 已发布后可交回已有续行或[首次接入](thread.md#首次线程接入与资源回收) | 本构建的 AMD64 路径 |
| 未处理异常通知 | 系统 x86 回调，经实际 x86 落点交回 HOST | 系统 AMD64 回调 |

采用 Windows 接管的公开实例和内部线程 Uc 都适用上述仿真故障投递，普通 Uc 沿原错误返回。原生异常消费系统当场捕获的现场，HOST 内部错误沿后端自己的边界。VEH 按 [NX 归属](context.md#nx-交接)捕获需交接的执行异常，其他异常继续系统分派。跨位数时按原 HOST 帧构造等效现场，系统内部 WoW64 转换继续由 Windows/Wine 处理。 [AMD64 原生往返](context.md#已配对线程的-amd64-原生往返)

PE32 WoW64 的 APC 覆盖 x86 回调。系统的 x86 分派帧调用受管回调，经同模式交接继续仿真，等待结果仍由系统交付。 [APC 分派](../../windows/wow64.md#apc系统回调与嵌套执行)

固定 Wine 的 WoW64 线程先建立 TEB32，原生高地址入口可在 PE32 装载器发布模块 TLS 前启动。该阶段的 AMD64 取指异常继续由系统分派。运行时使用 [common](../L1-common/core.md#平台事实声明)发布的 `common_platform_wine` 选择平台语义。 [固定 Wine 构建与运行](../../guide.md#wine-构建与运行)

### VCH 适用边界

向量继续处理器 VCH 的登记、移除与分派沿 Windows 原流程。专项适配及审计以实际样本的系统版本、登记、分派调用链和行为影响为依据。 [Windows 的 VCH 调用条件](../../windows/exception.md#vch-的实际调用条件)

## 类型与接口

### CPU 异常事实与退出接口

```c
typedef enum runtime_exception_cause {
    RUNTIME_EXCEPTION_ARCHITECTURAL, /* 普通架构事件；转换结合 vector 与实际 CPU 解释。 */
    RUNTIME_EXCEPTION_DIVIDE_OVERFLOW, /* 除法 helper 确认的非零商溢出，区别于除零。 */
    RUNTIME_EXCEPTION_PRIVILEGED, /* CPL/IOPL 拒绝处写入，转换为实际特权故障。 */
} runtime_exception_cause_t;
/* 供 HOST 转换成本次 Windows 异常的 CPU 事件事实。 */
typedef struct runtime_exception_facts {
    uint64_t pc, next_pc; /* 故障指令或已提交 trap 的 PC，以及软件中断的续行 PC。 */
    int32_t vector; /* 原架构异常或中断号。 */
    bool software_interrupt; /* 软件 INT 事件使用对应的续行和分派语义。 */
    runtime_exception_cause_t cause; /* 指令生产点确认的原因，区分同一 vector 的不同异常。 */
    uint32_t simd_cause; /* 本次操作的未屏蔽 SIMD 异常位。 */
} runtime_exception_facts_t;
```

### 异常转换与初始化接口

```c
/* 样本执行前调用；无项目锁、非 VEH。
 * 登记标准未处理回调并保存 SetUnhandledExceptionFilter 返回的原过滤器地址；
 * 该系统入口返回 NULL 只表示此前未登记。
 * 不投递探测异常，不分配临时 GUEST 栈或切换上下文。 */
void runtime_exception_init(void);
/* 本线程在 HOST 的 VEH 外调用，调用时不持项目锁。
 * fault 只读借用，exception 接收本次系统记录，cpu 是本次交接已导出的故障现场。
 * 系统地址与整数参数的有效宽度取 GUEST 当前逻辑模式。
 * 从 cpu 取本次故障所需寄存器，将提交 PC 写入交接现场及其所属 Uc。
 * PC 按 fault、trap 和软件中断的实际生产事实准备，ExceptionAddress 和参数保持故障事实；
 * 不应用初始化探测得到的断点 PC 补偿，后续分派和现场交付沿真实 Windows 路径。
 * 返回 NtRaiseException 的 FirstChance 实参：普通异常为 true，fast-fail 为 false。 */
static bool runtime_exception_convert(uc_engine * uc,
    const runtime_exception_facts_t * fault,
    runtime_cpu_state_t * cpu, EXCEPTION_RECORD64 * exception);
/* HOST 在 VEH 外以 CPU 故障事实完成转换、提交 PC 及投递，无项目锁。 */
void runtime_exception_deliver_cpu(uc_engine *uc, const runtime_exception_facts_t *fault,
    runtime_cpu_state_t *cpu);
/* HOST 在 VEH 外借用本次仿真故障及其 CPU 现场，无项目锁。 */
void runtime_exception_deliver(runtime_cpu_state_t *cpu, const EXCEPTION_RECORD64 *fault, bool first);
/* wow64/exception.h，AMD64 进程初始化，绑定原生 NtRaiseException 投递入口。 */
void wow64_amd64_exception_init(void);
/* HOST 已导入交回现场，借用系统未处理记录，同步输出本线程通知日志。 */
void runtime_exception_log_unhandled(const EXCEPTION_RECORD64 * record);
```

## 函数控制流交接图

```mermaid
flowchart TD
    CPU["HOST：Unicorn CPU 故障"] --> CPUHOOK["原非法指令 / 中断 hook"]
    CPUHOOK -->|消费| CONTINUE["按原 Unicorn 语义继续"]
    CPUHOOK -->|未消费| CPUIN["win_cpu_exception 交付 CPU 故障事实"]
    MEMORY["HOST：Unicorn 判定仿真访存故障"] --> MEMHOOK["原 invalid-memory hook"]
    MEMHOOK -->|处理| RETRY["重新取得实际地址与权限后重试"]
    MEMHOOK -->|未处理| MEMIN["win_memory_failure 交付 EXCEPTION_RECORD64"]
    CPUIN --> LOOP["完全退出内层，runtime_execute 取走输入"]
    MEMIN --> LOOP
    LOOP -->|本轮继续，CPU 故障| CONVERT["runtime_exception_deliver_cpu<br/>调用私有转换，生成记录并提交故障 PC"]
    LOOP -->|本轮继续，访存故障| DELIVER
    LOOP -->|本轮停止或 UC 错误| OUT["原 UC 返回"]
    CONVERT --> DELIVER["runtime_exception_deliver<br/>按实际模式准备原故障 CONTEXT 与 GUEST 投递入口"]
    DELIVER --> RAISE["安装 GUEST 环境 → NtRaiseException"]
    RAISE --> DISPATCH["Windows：按真实栈搜索、处理或展开"]
    NATIVE["GUEST：原生异常<br/>系统当场捕获记录和原现场"] --> DISPATCH
    DISPATCH -->|调用受管处理器或 finally| HANDLER["NX 交回 HOST，导入同一 Uc 并仿真"]
    HANDLER -->|按实际 ABI 返回| DISPATCH
    DISPATCH -->|处理后恢复| RESUME["Windows 安装选定的 GUEST 现场<br/>受管落点经 NX 交回，其余沿原生帧继续"]
    DISPATCH -->|实际进入已登记的标准回调| UNHANDLED["按未处理异常通知的回调分支执行"]
    DISPATCH -->|系统实际终止| TERMINATE["Windows 原线程或进程终止路径"]
```

`UC_HOOK_INSN_INVALID` 返回已处理或原 `UC_HOOK_INTR` 已被调用时，沿原 Unicorn 消费语义。搜索或展开期间，到达的受管代码仍可按[停止与继续](execute.md#停止与继续)停下并从当前 CPU 继续。 [NX 交接](context.md#nx-交接) · [Windows 真实展开](../../windows/unwind.md#真实展开与清理)

## 仿真指令故障向 Windows 投递

`runtime_exception_deliver` 在 HOST 借用本次从 Uc 导出的 CPU 现场、`EXCEPTION_RECORD64` 和 FirstChance。在仍存活的 HOST 帧中准备原故障 `CONTEXT`、本机异常记录和独立的投递入口现场。`context_run_guest` 安装投递入口现场。GUEST 薄入口在实际 ABI 栈帧上安排样本故障 PC 作为返回地址，并把原故障 `CONTEXT` 交给 `NtRaiseException`。首次机会由系统在样本栈建立分派副本，处理器的修改由系统恢复。一般故障从首次机会开始，fast-fail 使用第二次机会。 [现场安装](context.md#现场安装与续行原语) · [Windows 首次机会](../../windows/exception.md#首次机会如何交付用户态)

```c
/* arguments 借用 HOST 帧中的三个机器字，依次为记录、故障 CONTEXT、FirstChance。
 * origin_pc 用作 GUEST 投递帧的异常展开返回地址。 */
__declspec(noreturn) void __fastcall runtime_exception_entry(const uintptr_t *arguments, uintptr_t origin_pc);
/* GUEST 实际 ABI 调用帧。系统投递若返回，记录 NTSTATUS 后终止。 */
__declspec(noreturn) void runtime_exception_raise(EXCEPTION_RECORD *record, CONTEXT *fault, BOOLEAN first);
```

PE32 的 AMD64 固定入口由 `wow64/exception.c` 构造本机 `EXCEPTION_RECORD` 及 AMD64 SDK 现场，沿原生往返共用的安装入口投递。目标 RSP 为故障 PC 留出返回槽，`wow64/context/context_x64.asm` 建立实际调用帧。以下输入由本次 AMD64 HOST 帧持有，GUEST 投递入口借用至系统消费。

```c
typedef struct wow64_exception_call {
    EXCEPTION_RECORD record;
    CONTEXT *fault;
    BOOLEAN first;
} wow64_exception_call_t;

__declspec(noreturn) void wow64_amd64_exception_raise(wow64_exception_call_t *call);
```

原生 `EXCEPTION_POINTERS` 的 `ExceptionRecord` 提供异常事实，`ContextRecord` 提供故障现场。NX 与未处理回调在系统借用期内保存实际输入，辅助指令发生异常时也沿用系统交付的异常地址、PC、SP 和参数。仿真故障的投递现场来自 Unicorn 生产事实。 `NtRaiseException` 实际返回时的边界见[失败边界](#失败边界)。

### 栈增长与栈溢出

| 实际条件 | Windows/Wine 的动作 | WinUc 的边界 |
|---|---|---|
| GUEST 栈触及 guard | 按真实 TEB、SP 和页状态增长栈，或产生实际异常 | 保持 GUEST 原生现场；切出时采集即时 StackLimit |
| 栈增长成功 | 系统自动继续原访问 | 不记为干预、不额外重试或补栈 |
| 真实 STATUS_STACK_OVERFLOW | 系统建立记录、分派并调用实际样本处理器 | 不截获后另建 SO，不改为 AV，不补造不存在的参数 |
| 栈界限或 SP 被样本改变 | 按实际线程环境处理 | 只维护 [栈视图](context.md#栈视图)所需环境转换，不改 Windows 转换工作栈 |
| 系统无法交付异常或实际终止 | 系统原失败路径 | 不承诺返回 Python 或写后端日志，不另建异常栈、增长策略或终止协议 |

默认样本栈与真实 Windows 线程栈仍按各自取得路径管理；系统依据见 [Windows 异常投递](../../windows/exception.md#首次机会如何交付用户态)。

### 一次性 PAGE_GUARD

GUEST 实际访问由 Windows/Wine 消费一次性 guard、捕获现场并分派。记录使用系统提供的异常码、PC、参数及原时序，后端查询和日志不提前清除 guard、不重复访问。样本恢复沿系统选定现场，Python 用户 hook 沿原 Unicorn 事件契约。原生 CAS 的异常同样沿系统现场。 [真实地址访存模型](memory/uc_memory.md#真实地址访存模型)

### 访问违例

仿真读、写和取指故障在内层退出后使用以下记录。GUEST 原生代码、原门指令、系统 guard、栈溢出和分页失败沿原记录处理。

```c
/* 原 invalid-memory hook 未处理后，由故障调用点直接填写；无需另建记录包装。
 * fault_pc 是本次 UC 故障指令位置，也用于投递 CONTEXT 的 PC。 */
EXCEPTION_RECORD64 record = {
    .ExceptionCode = STATUS_ACCESS_VIOLATION,
    .ExceptionAddress = fault_pc,
    .NumberParameters = 2,
    .ExceptionInformation = {
        access_kind,   /* 0 读、1 写、8 取指。 */
        fault_address, /* 实际失败片段地址；跨页时保留失败字节位置。 */
    },
};
```

记录的有效期至本次投递。 [EXCEPTION_RECORD](https://learn.microsoft.com/en-us/windows/win32/api/winnt/ns-winnt-exception_record)

### 非访存故障

常见故障对应的 Windows 异常码如下。

| 故障 | 异常码 | 继续执行且未改 PC 时 |
|---|---|---|
| 整数除零 | `STATUS_INTEGER_DIVIDE_BY_ZERO`（`0xC0000094`） | 重试同一指令 |
| 非法指令 | `STATUS_ILLEGAL_INSTRUCTION`（`0xC000001D`） | 重试同一指令 |
| 特权指令 | `STATUS_PRIVILEGED_INSTRUCTION`（`0xC0000096`） | 重试同一指令 |

runtime 将 `RUNTIME_EXCEPTION_PRIVILEGED` 按上表转换为特权指令异常。HLT、CLI、STI、控制寄存器访问和 I/O 的实际权限判断与故障产生归 [x86 异常事实与系统门](../L0-patches/unicorn/x86.md#异常事实与系统门)。

### CPU 故障事实与记录转换

x86 译码和指令 helper 交付本条指令的向量、原因、PC 与未屏蔽浮点异常位。TCG 先按原 UC 语义分发 hook，再将未消费的 CPU 故障交给 HOST 循环。 [x86 异常事实与系统门](../L0-patches/unicorn/x86.md#异常事实与系统门) · [x87 与 SSE 提交](../L0-patches/unicorn/x86.md#x87-与-sse-提交)

`runtime_exception_convert` 借用本次 CPU 故障事实及已导出的交接现场，按需读取 ECX、本位数累加器及 x87 状态。转换后填充完整地址和参数宽度的 `EXCEPTION_RECORD64`，将提交 PC 写入本次交接现场及同一 Uc。fault、已提交的 trap 和软件中断各用实际生产的 PC。断点、断言、整数除零/溢出、特权、段与对齐、x87 和 SIMD 均直接使用故障数据，不重译或重放原指令。 [CPU 数据接口](../L0-patches/unicorn/x86.md#unicorn-cpu-数据接口) · [异常事实类型](#cpu-异常事实与退出接口)

### 断点与单步

软件中断记录保留中断号与续行，区分断言、debug service、fast-fail 和现用平台服务。直接系统调用门如 x86 `int 2eh` 进入[共同调用准备](api.md#调用准备与日志)。断点和单步由实际故障事实选择 PC 与 flags，按平台与实际 ABI 交付，普通 Uc 沿上游指令和 debug 退出语义。 [TF 现场定义](context.md#cpu-现场与平台类型) · [虚拟 Dr0–Dr7 的 Get/Set](handler/thread.md#实际同原型-api-入口)

### 未处理异常通知

系统实际调用 `SetUnhandledExceptionFilter` 登记的入口、原过滤器未请求继续执行且有通知消费者时，后端以故障记录通知 Python。脚本可获知、记录或尝试介入，通知本身不提供恢复保证。

```c
/* runtime_exception_init 保存 SetUnhandledExceptionFilter 返回的原应用过滤器地址。
 * 内部扩展为 64 位，调用时按真实回调 ABI 解释；仍可能收到回调时后端必须保持加载。 */
static gaddr_t previous_unhandled_filter;
/* 系统未处理回调，实际回调 ABI、本线程 GUEST、无项目锁；不主动展开。
 * WoW64 仅消费系统 x86 输入，原生 x64 消费 AMD64 输入。
 * info 及其记录/CONTEXT 只在本次 Windows 回调帧借用，取故障现场有效组而非 helper PC/SP。
 * 通知消费者须有仍存活的真实 HOST 帧，实际捕获槽的有效 CPU 组表示可恢复续行。
 * 只有 TLS Uc 存在不足以满足条件，流程及原过滤器结果见下图。
 * 后端在仍可能收到回调时保持加载；应用替换过滤器或系统终止沿原行为，不抢回登记。 */
static LONG WINAPI runtime_unhandled_exception(EXCEPTION_POINTERS *info);
```

```mermaid
flowchart TD
    INIT["HOST：runtime_exception_init<br/>SetUnhandledExceptionFilter 登记后端入口<br/>保存原应用过滤器地址"] -.-> READY["故障真实线程 GUEST<br/>Windows/Wine 标准未处理回调"]
    READY --> OLD{"有原应用过滤器？"}
    OLD -->|有| APP["沿真实 Windows 帧调用原过滤器<br/>受管回调使用同一 Uc"]
    APP -->|EXCEPTION_CONTINUE_EXECUTION| RESUME["向 Windows 返回继续执行<br/>系统恢复选定现场"]
    APP -->|CONTINUE_SEARCH / EXECUTE_HANDLER| CONSUMER
    OLD -->|无| CONSUMER{"已定位配对，仍有 Uc、存活 HOST 帧与有效续行？"}
    CONSUMER -->|无| SEARCH["将原过滤器结果交回 Windows<br/>无原过滤器则 CONTINUE_SEARCH"]
    CONSUMER -->|有| INPUT["本次回调帧借用系统记录与故障 CONTEXT<br/>记录按值交 win_exit.memory_fault，kind=UNHANDLED<br/>保存 HOST 恢复后实际消费的有效 CPU 组"]
    INPUT --> SWITCH["经回调实际模式的落点交回 HOST<br/>GUEST 在途帧保留"]
    SWITCH --> HOST["HOST：将故障现场合入同一 Uc<br/>execute 消费记录、同步打印线程通知<br/>设置原 UC 错误 UC_ERR_EXCEPTION"]
    HOST --> PUBLIC["原 UC 收尾并返回 Python<br/>保留 pending 及在途 GUEST 帧"]
```

HOST 续行与期限见 [context](context.md#host-现场的唯一存储)。Python 收到通知时可读取已导入的故障现场，继续执行的结果由故障现场和 Windows 尚在途的调用决定。

[SetUnhandledExceptionFilter 的登记与回调](https://learn.microsoft.com/en-us/windows/win32/api/errhandlingapi/nf-errhandlingapi-setunhandledexceptionfilter) · [Windows 未处理异常与终止](../../windows/termination.md#未处理异常与终止)

### 未处理异常通知日志

`runtime_exception_log_unhandled` 使用现有 `trace_log` 写入本线程日志。事件和 UC 错误由执行循环消费。

通知直接输出系统记录的实际字段：ExceptionCode 用 8 位小写十六进制，ExceptionAddress 和全部有效 ExceptionInformation 用 `0x` 十六进制，NumberParameters 用十进制；沿普通日志的真实 tid/QPC 前缀。示例：

```text
[tid=4812 t=48213383001] 未处理异常：ExceptionCode=0xc0000005，ExceptionAddress=0x401530，NumberParameters=2，ExceptionInformation=[0x0, 0x12340000]
```

系统回调、环境切换或崩溃现场未能到达写入点时，不承诺存在该行。日志设施按 [common 日志写入](../L1-common/trace.md#写入接口)的可用契约使用。

## 系统分派与未处理通知

`RaiseException`、`NtRaiseException`、`NtContinue`、`RtlRestoreContext`、`RtlUnwind` 和 `RtlUnwindEx` 沿实际 GUEST ABI 帧进入系统，使用系统维护的 SEH 链和展开信息。到达已登记回调且有通知消费者时，按[未处理异常通知](#未处理异常通知)转换为 UC 错误。

### 异常归属与执行边界

Windows/Wine 和样本处理真实 Windows 与 GUEST 原生异常，搜索和展开使用实际 GUEST 栈。context 只交接现场和环境，HOST 续行由仍存活的调用帧持有。样本以 First=1 调用 `RtlAddVectoredExceptionHandler` 成功后，由原型一致的 handler 将我方 NX VEH 重新置于链首。认领按 [NX 归属](context.md#nx-交接)执行。 [VEH 登记](handler/api_exports.md#内置登记)

## 平台约束

| 环境 | 系统分派前提 |
|---|---|
| PE32 | 初始化一次调用 `SetProcessDEPPolicy(PROCESS_DEP_ENABLE \| PROCESS_DEP_DISABLE_ATL_THUNK_EMULATION)`。宿主使用 `/NXCOMPAT:NO` |
| Windows WoW64 x86 | 宿主不带 DEP creation policy，保留 `IMAGE_DISPATCH_ENABLE \| EXECUTE_DISPATCH_ENABLE`（`ProcessExecuteFlags` 的 0x30 位）。Windows 据此分派去 X 页或非映像内存中的 SEH 处理器，并按自身规则处理 SafeSEH 与异常链合法性 |
| 固定 Wine 新 WoW64 x86 | Wine 承担 Windows 兼容分派。实际 DEP/NX 失败沿后端内部失败边界，Windows 的 0x30 标志不适用于此路径 |
| x64 | 使用本架构现场及系统 DEP |
| 两种构建 | 承载进程使用未启用 CET 用户态影子栈的环境。仿真进入的 handler 用真实 `ret` 返回，系统 CONTEXT 恢复 GUEST 时也没有对应的硬件 call。交接产生的实际异常由系统处理，内部现场安装失败沿既有失败边界 |

[WinUc Python 宿主](../../guide.md#winuc-python-宿主) · [x86 异常注册链](../../windows/exception.md#x86teb32-的异常注册链) · [系统 CET 策略](https://learn.microsoft.com/en-us/windows/win32/api/winnt/ns-winnt-process_mitigation_user_shadow_stack_policy) · [GUEST mitigation 请求](handler/process.md#进程与反调试)

显式请求可执行保护时，先按原请求建立或更新 CFG，再撤 X。x64 Unicorn 跳转沿本线程存活帧继续，系统异常回调保留 x86 SEH 链及 x64 unwind 信息。context 在安装 CONTEXT 前使目标实际栈视图覆盖目标 SP，由系统处理增长并决定能否恢复。 [CFG 有效调用目标](handler/memory_hook.md#cfg-有效调用目标) · [x64 跳转缓冲区](../L0-patches/unicorn/tcg.md#代码缓冲区与-host-续行) · [现场安装与续行](context.md#现场安装与续行原语) · [Windows 恢复执行](../../windows/unwind.md#恢复执行的实际边界)

### Wine AMD64 软件异常分派

WinUc 经实际 GUEST 调用 `NtRaiseException` 时，固定 Wine 的 AMD64 路径使用故障 `CONTEXT` 交付异常，同时按系统分派入口要求设置分派器的 TF、DF 和 AC。 [AMD64 软件异常分派补丁](../L0-patches/wine/amd64-exception-flags.md)

### Wine AMD64 展开失败边界

AMD64 搜索和真实展开沿固定 Wine 的 `RtlVirtualUnwind2` / `RtlUnwindEx` 原流程执行。后端不在 `UWOP_PUSH_NONVOL` 读取前查询栈槽页面，不将预检结果改写为第二次机会，也不修复 guest 栈或展开数据。展开中实际访问产生的异常与终止仍交系统处理，遵守[异常归属与执行边界](#异常归属与执行边界)。

## 内部声明

这些私有函数消费本次故障事实和实际 CPU，填写该次 Windows 异常记录。输入与输出由调用帧提供，实际投递仍沿 GUEST 薄入口和系统分派边界。

```c
/* runtime/exception.c 的文件私有声明。 */
/* 返回本次 causes 对应的 Windows 浮点异常码；stack_fault 区分 x87 栈错误。
 * 缺少有效原因属于内部错误，沿既有失败边界处理。 */
static DWORD floating_code(unsigned causes, bool stack_fault);
```

## 失败边界

| 后端实际失败 | 处理边界 |
|---|---|
| 安装 CONTEXT 实际返回 | 发现处恢复来源环境，向后端诊断日志写入后终止 |
| GUEST 正式 `NtRaiseException` 实际返回 | 承载 ABI 的调用沿 common 原状态诊断与终止边界。PE32 的 AMD64 调用通过 AMD64 ntdll 初始化绑定的 `RtlRaiseStatus` 提交原状态，入口与 AMD64 VEH 共用 |
| 系统未进入通知回调而实际终止 | 沿 Windows/Wine 原终止路径，不虚构 UC 返回，不保证返回 Python，不写后端日志，不建立备用异常栈或终结协议 |

记录和终止通道归 [common](../L1-common/trace.md#致命终止)。`EXCEPTION_RECORD64` 的完整系统布局由 SDK 定义，本页只使用其字段，不另设项目异常记录。
