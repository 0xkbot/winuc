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
bool runtime_exception_convert(uc_engine * uc,
    const runtime_exception_facts_t * fault,
    runtime_cpu_state_t * cpu, EXCEPTION_RECORD64 * exception);
/* HOST 在 VEH 外借用本次仿真故障及其 CPU 现场，无项目锁。 */
void runtime_exception_deliver(runtime_cpu_state_t *cpu, const EXCEPTION_RECORD64 *fault, bool first);
/* wow64/exception.h，AMD64 进程初始化，绑定原生投递和状态入口。 */
void wow64_amd64_exception_init(void);
/* HOST 已导入交回现场，借用系统未处理记录，同步输出本线程通知日志。 */
void runtime_exception_log_unhandled(const EXCEPTION_RECORD64 * record);
```

### CPU 故障生产处的集成声明

Unicorn 补丁在当前指令的真实故障生产处取得 vector、PC 和浮点原因，随后交给 [CPU 故障事实与记录转换](#cpu-故障事实与记录转换)。故障事实由 Uc 持有至 HOST 循环消费。 [执行核心补丁](../../../patches/unicorn/win-integration/qemu/accel/tcg/cpu-exec.c.patch) · [浮点 helper 补丁](../../../patches/unicorn/win-integration/qemu/target/i386/fpu_helper.c.patch)

```c
/* 当前执行线程在 HOST 的 Unicorn 故障生产处调用，调用时不持项目锁，也不位于 VEH 中。
 * 原 hook 未消费后填写 uc->win_exit.cpu_fault，设置 RUNTIME_EXIT_CPU_FAULT 并请求退出。
 * pc 是故障指令或 TF trap 提交后的下一指令，next_pc 是软件中断的续行。 */
static void win_cpu_exception(CPUState * cpu, int vector, bool software,
                              uint64_t pc, uint64_t next_pc);
/* 读取本次 softfloat 状态，返回用于异常转换的原因位。 */
static unsigned win_float_flags(float_status *status);
/* 以下 x87/SSE helper 在本次指令的 HOST 调用帧中借用 CPU；调用时不持项目锁，也不在 VEH 中。
 * begin 开始本操作的异常原因采集；exception 消费操作结果，不能取历史 sticky 位代替。
 * x87 合并状态字并返回本次实际未屏蔽原因；SSE 返回 allowed 范围内实际未屏蔽原因。 */
static void win_x87_begin(CPUX86State *env);
static unsigned win_x87_exception(CPUX86State *env);
static void win_sse_begin(CPUX86State *env);
static unsigned win_sse_exception(CPUX86State *env, unsigned allowed);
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
    LOOP -->|本轮继续，CPU 故障| CONVERT["runtime_exception_convert<br/>生成记录并提交故障 PC"]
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

用户态特权指令（HLT、CLI、STI、控制寄存器访问）按上表投递特权异常：Unicorn 在 CPL 3 且 IOPL 不足时拒绝这些指令，集成补丁在拒绝处写入 `RUNTIME_EXCEPTION_PRIVILEGED` 并抛出实际特权故障。I/O 权限检查先于 I/O hook 时序，CPL 3、IOPL<3 时按 TSS I/O 位图拒绝；访存选用户页表索引。引擎侧的集成说明归 [Unicorn 集成补丁](execute.md#unicorn-集成补丁)。

### CPU 故障事实与记录转换

`raise_interrupt2` 的每次出口都写入本次原因与 SIMD 信息。普通出口填 ARCHITECTURAL / 0，非零商溢出填 DIVIDE_OVERFLOW，CPL/IOPL 拒绝填 PRIVILEGED，对齐和地址错误使用架构 vector。`simd_cause` 记录本次操作未屏蔽的原因，MXCSR 保存运算所得的 sticky 位。x87 延迟异常读取 FPCW、FPSW 与 FIP。

x87 结果提交依据本次异常类别和目的形式。未屏蔽 invalid、denormal 和 zero-divide 保留目的及相应栈状态；单独未屏蔽 precision 提交舍入结果并保留待处理异常。overflow、underflow 分别按寄存器或内存目的语义处理。带 pop 指令在自身 helper 中以本次原因决定结果、TOP 和 tag 的提交，不用历史 SE 统一禁止结果或弹栈；等待指令继续交付延迟异常。COMISS、UCOMISS、COMISD 和 UCOMISD 只允许 invalid、denormal 两类 SIMD 原因，未屏蔽异常先于比较标志提交。依据见 [Intel SDM §8.5](https://www.intel.com.mx/content/dam/www/public/us/en/documents/manuals/64-ia-32-architectures-software-developer-vol-1-manual.pdf#page=217) 与 [比较指令说明](https://www.felixcloutier.com/x86/comiss)。

SoftFloat 的 x87 舍入生产处没有 CPU 指针，由现有 `fp_status` 交付所需控制和本次计算事实：`floatx80_unmasked` 随 `update_fp_status` 从权威 FPCW 解码，只供扩展精度舍入在未屏蔽 overflow/underflow 时调整指数；普通 Uc 为零。`floatx80_round_up` 是本次舍入的方向，`win_x87_begin` 清零，舍入处写入，`win_x87_exception` 消费为 FSW.C1；它不表示指令是否完成。两者归同一 CPU 的已有 SoftFloat 环境，不另设异常或弹栈阶段。

```mermaid
flowchart LR
    CW["FPCW → update_fp_status"] --> CONTROL["fp_status.floatx80_unmasked"]
    BEGIN["win_x87_begin：清本次原因与舍入方向"] --> ROUND["SoftFloat 计算与舍入"]
    CONTROL --> ROUND
    ROUND --> CAUSE["win_x87_exception：合并 FSW，交付本次原因与 C1"]
    CAUSE --> COMMIT["指令 helper：目的结果、TOP、tag"]
    CAUSE --> WAIT["后续等待指令交付延迟异常"]
```

`runtime_exception_convert` 借用本次 CPU 故障事实及已导出的交接现场，按需读取 ECX、本位数累加器及 x87 状态。转换后填充完整地址和参数宽度的 `EXCEPTION_RECORD64`，将提交 PC 写入本次交接现场及同一 Uc。fault、已提交的 trap 和软件中断各用实际生产的 PC。断点、断言、整数除零/溢出、特权、段与对齐、x87 和 SIMD 均直接使用故障数据，不重译或重放原指令。 [CPU 数据接口](execute.md#unicorn-cpu-数据接口) · [异常事实类型](#cpu-异常事实与退出接口)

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

显式请求可执行保护时，先按原请求建立或更新 CFG，再撤 X。x64 Unicorn 跳转沿本线程存活帧继续，系统异常回调保留 x86 SEH 链及 x64 unwind 信息。context 在安装 CONTEXT 前使目标实际栈视图覆盖目标 SP，由系统处理增长并决定能否恢复。 [CFG 有效调用目标](handler/memory_hook.md#cfg-有效调用目标) · [x64 跳转缓冲区](execute.md#x64-跳转缓冲区) · [现场安装与续行](context.md#现场安装与续行原语) · [Windows 恢复执行](../../windows/unwind.md#恢复执行的实际边界)

### Wine AMD64 软件异常分派

[固定 Wine 12.0-rc2](../../guide.md#wine-构建与运行) 的 AMD64 `NtRaiseException` 将首次机会异常交给用户态分派时，`call_user_exception_dispatcher` 先把故障现场保存到异常栈，再准备进入 `KiUserExceptionDispatcher` 的执行现场。[分派标志补丁](../../../patches/wine/amd64-exception-flags/dlls/ntdll/unix/signal_x86_64.c.patch) 只清除后者的单步标志 TF、方向标志 DF 和对齐检查标志 AC，与硬件异常路径 `setup_raise_exception` 的入口行为一致。异常处理器收到的 `CONTEXT.EFlags` 保留原值。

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
| GUEST 正式 `NtRaiseException` 实际返回 | 承载 ABI 的调用沿 common 原状态诊断与终止边界。PE32 的 AMD64 调用由原生 `RtlRaiseStatus` 提交原状态 |
| 系统未进入通知回调而实际终止 | 沿 Windows/Wine 原终止路径，不虚构 UC 返回，不保证返回 Python，不写后端日志，不建立备用异常栈或终结协议 |

记录和终止通道归 [common](../L1-common/trace.md#致命终止)。`EXCEPTION_RECORD64` 的完整系统布局由 SDK 定义，本页只使用其字段，不另设项目异常记录。
