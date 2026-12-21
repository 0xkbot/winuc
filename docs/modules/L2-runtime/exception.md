# exception：仿真故障、系统分派与未处理通知

## 用途

exception.c 定义仿真故障事实、Windows 异常记录（`EXCEPTION_RECORD64`）的转换、仿真故障向 Windows 的投递接线、系统未处理异常通知及平台约束。Unicorn 补丁在真实故障生产处产生故障事实（见[CPU 故障生产处的集成声明](#cpu-故障生产处的集成声明)），runtime 在 HOST 把事实转换为实际 ABI 的系统记录，再经同一环境切换在 GUEST 调用 `NtRaiseException` 投递；实际的分派、处理、恢复和展开由 Windows/Wine 按所属端的原异常环境执行。异常搜索、处理器调用和展开不另设后端协议，跨端交接统一使用 [context_transfer](context.md#转移入口声明)。

GUEST 异常环境及其处理流程由 Windows/Wine 管理；后端不依据异常类型替样本修复内存或执行上下文，不建立额外异常处理环境。样本专用修复策略属于仓库外的高层代码，不属于本模块契约。在下述异常处理范围内，未被原 UC hook 消费的仿真故障自动投递 Windows。系统最终未处理时，后端仅在 `SetUnhandledExceptionFilter` 登记的回调中读取系统异常信息并转换为 UC 通知，处理边界见[未处理异常通知](#未处理异常通知)。

### 异常处理范围

WoW64 后端只处理 x86 异常，仿真故障转换与投递、我方 NX 接管、初始化断点测量及未处理异常通知均使用 x86 现场和 x86 异常分派链。原生 x64 后端处理自己的 AMD64 异常。本文后续的投递、NX 交接和通知流程均在各自范围内成立。

WoW64 不处理跨位数异常：不把 GUEST AMD64 故障转换为 x86 异常，不接管 AMD64 NX，不将 AMD64 故障现场经 x86 未处理回调转换为 UC 通知。真实 AMD64 异常沿 Windows/Wine 原流程处理；后端不为其增加异常链、现场补采、跨位数投递或通知协议。系统内部的 WoW64 转换仍归系统，不构成后端处理跨位数异常的契约。

本页样本异常的归属以发生时推进的 GUEST 逻辑或原生现场为准。HOST 在仿真 x64 样本时发生的后端内部错误，仍属于 HOST 执行；它不会因 Uc 的逻辑 CS 为 x64 就成为样本 x64 异常。GUEST 原生异常则消费系统当场捕获的真实现场，与 HOST 后端寄存器及 WoW64 转换临时寄存器分别处理，见[执行要素及其消费者](../../architecture.md#执行要素及其消费者)。

32 位后端仅执行和处理 x86 样本，64 位后端仅执行和处理 AMD64 样本。两者各自使用本位数系统入口、CONTEXT 和异常链，不保留混合模式执行及跨位数异常转换。

- 样本故障的转换与投递只用于 Unicorn 明确产生、且原用户 hook 未消费的故障；公开实例与内部线程根都投递 Windows，普通 Uc 保留原错误返回。
- 真实 Windows 调用、样本自身异常及 GUEST 原生辅助指令产生的异常由 Windows/Wine 当场捕获并分派，不经过本节转换后重新投递。
- 后端 VEH 只认领满足 [NX 归属条件](context.md#nx-交接)的我方执行异常，不增加指令身份匹配或异常 PC 修补。
- 最终未处理异常的返回、Windows 调用返回及线程资源收尾见 [runtime 的真实调用返回与异常](execute.md#真实调用返回与异常)；现场安装窗口及恢复入口归 [context](context.md#现场安装与续行原语) 与 [转移入口声明](context.md#转移入口声明)。
- 平台选择只读 [common](../L1-common/core.md#平台事实声明)发布的 `g_platform_wine`，不重复识别 Wine、不保存第二份平台状态。

### VCH 适用边界

VCH（Vectored Continue Handler，向量继续处理器）的专项适配暂不纳入当前设计和审计范围，登记、移除及分派沿 Windows 原流程执行。没有实际样本触发并体现行为影响时，不将受管 VCH 入口取指与我方 NX 交接之间的理论交互列为当前设计缺陷或待办，也不为此增加 handler、状态或切换协议。

遇到实际样本后，再依据其系统版本、VCH 登记、真实异常分派调用链和行为结果分析处理需求。[Windows 的 VCH 调用条件](../../windows/exception.md#vch-的实际调用条件)是平台机制观察，不据此推导当前必须增加 VCH 专项适配。

## 类型与接口

### CPU 异常事实与退出接口

```c
typedef enum runtime_exception_cause {
    RUNTIME_EXCEPTION_ARCHITECTURAL, /* 普通架构事件；转换结合 vector 与实际 CPU 解释。 */
    RUNTIME_EXCEPTION_DIVIDE_OVERFLOW, /* 除法 helper 确认的非零商溢出，区别于除零。 */
    RUNTIME_EXCEPTION_PRIVILEGED, /* CPL/IOPL 拒绝处写入，转换为实际特权故障。 */
} runtime_exception_cause_t;
/* CPU 故障生产点填写，runtime_cpu_exception 复制到 Uc，HOST 的 convert 消费。
 * 每次故障完整覆盖，不能沿用上次原因或 SIMD 状态。 */
typedef struct runtime_exception_facts {
    /* 本次 fault 起点或已提交 trap PC，以及软件中断续行；convert 决定系统地址/PC。 */
    uint64_t pc, next_pc;
    int32_t vector;                 /* 原架构异常/中断号；转换选择 Windows 异常及参数。 */
    bool software_interrupt;    /* 指令生产点区分软件中断与硬件故障，决定续行和分派语义。 */
    runtime_exception_cause_t cause; /* 生产点确认的必要原因，convert 区分同一 vector 的结果。 */
    uint32_t simd_cause;         /* 本操作未屏蔽 SIMD 原因位；只供本次转换，不从 sticky 位推测。 */
} runtime_exception_facts_t;
/* 当前 Uc 的执行线程在 VEH 外调用，调用时不持项目锁；函数把本次事实写入 uc->win_exit
 * （RUNTIME_EXIT_CPU_FAULT）并请求退出，复制后由 Uc 持有至 runtime_execute 消费。
 * pc 为故障指令，next_pc 为软件中断续行；TF trap 的 pc 已是提交后的下一指令。
 * facts 仅在调用内借用；不执行样本或等待系统异常处理。x86 INT 2Eh 保留现有平台服务路由。 */
void runtime_cpu_exception(uc_engine * uc,
    const runtime_exception_facts_t * facts);
```

### 异常转换与初始化接口

```c
/* 初始化线程的配对环境与现场恢复入口已建立，样本执行前调用；无项目锁、非 VEH。
 * 本次 HOST 帧按其实际调用 ABI 保留续行；经 context_transfer 进入承载 ABI 的 GUEST 测量帧，在该帧建立 SEH scope，
 * context_trap_raise 以续行标号为 PC、桩入口 SP 投递 STATUS_BREAKPOINT，取得该 ABI 的 PC 调整。
 * 测量续行经同一 context_transfer 恢复 HOST，不建立额外执行帧。
 * 测量返回非零时记录 NtRaiseException 的原状态并终止。
 * 随后登记标准未处理回调；SetUnhandledExceptionFilter 返回 NULL 只表示此前未登记。
 * 不注册临时 VEH，不改变调试器或已有 VEH 先于帧 SEH 的顺序。 */
void runtime_exception_init(void);
/* runtime_exception_init 写入实际测量值，runtime_exception_convert 按投递 ABI 读取。
 * 每个构建只测量本位数的断点调整量，进程期只读。 */
extern int64_t runtime_breakpoint_delta;
/* 本线程在 HOST 的 VEH 外调用，调用时不持项目锁。
 * uc/fault 是只读输入，exception/cpu 是本次投递输出。
 * 只转换本后端异常处理范围内的故障：WoW64 为 x86，原生 x64 为 AMD64，不做跨位数异常转换。
 * 从同一 Uc 取得实际投递所需 CPU 组，准备 Windows 记录及样本 PC/SP，不执行投递。
 * STATUS_BREAKPOINT 的安装 PC 为提交 PC 减去 runtime_breakpoint_delta，
 * 使系统分派帧取得原生提交 PC；ExceptionAddress 和参数保持故障事实。
 * 只补偿后端投递的断点，样本自行调用 RaiseException/NtRaiseException 保持原系统语义。
 * 返回 NtRaiseException 的 FirstChance 实参：普通异常为 true，fast-fail 为 false。 */
bool runtime_exception_convert(uc_engine * uc,
    const runtime_exception_facts_t * fault,
    EXCEPTION_RECORD64 * exception, runtime_cpu_state_t * cpu);
```

初始化测量使用的两个 context 汇编原语（`context_trap_raise`、`context_trap_raise_resume`）的完整声明和约束归 [context 的初始化测量投递原语](context.md#初始化测量投递原语)。

### 初始化 GUEST 测量帧

以下函数只在本次真实 GUEST 调用帧内消费参数，不建立执行对象、附加异常环境或返回协议。初始化测量帧的临时 GUEST 栈由 runtime_exception_init 在取得位置以 RtlCreateUserStack 分配，测量正常交回后以 RtlFreeUserStack 释放；该栈不用于样本故障，也不是备用异常栈。

```c
/* 初始化 GUEST 测量帧，在本帧 SEH scope 捕获本次断点；按同一 context_transfer 交回 HOST。 */
static void exception_measure(void);
```

### CPU 故障生产处的集成声明

以下私有函数在 Unicorn 当前指令的真实故障生产处取得 vector、PC 和浮点原因，随后交给 [CPU 故障事实与记录转换](#cpu-故障事实与记录转换)唯一故障事实转换，不重放样本指令。CPU 状态及结果由原引擎持有，不取得线程期异常存储。声明属 Unicorn 集成补丁（`patches/unicorn-win-integration.patch`），不增加后端导出。

```c
/* 当前执行线程在 HOST 的 Unicorn 故障生产处调用，调用时不持项目锁，也不位于 VEH 中。
 * cpu 仍由引擎拥有。
 * 收集本次 vector/software/pc/next_pc，走原 hook 消费与退出路径；不等待系统分派。 */
static void win_cpu_exception(CPUState * cpu, int vector, bool software,
                              uint64_t pc, uint64_t next_pc);
/* 读取本次 softfloat 状态，返回用于异常转换的原因位。 */
static unsigned win_float_flags(float_status *status);
/* 以下 x87/SSE helper 在本次指令的 HOST 调用帧中借用 CPU；调用时不持项目锁，也不在 VEH 中。
 * 它们不取得独立资源。
 * begin 开始本操作的异常原因采集；exception 消费操作结果，不能取历史 sticky 位代替。
 * x87 返回本次是否形成待交付异常；SSE 返回 allowed 范围内实际未屏蔽原因。 */
static void win_x87_begin(CPUX86State *env);
static bool win_x87_exception(CPUX86State *env);
static void win_sse_begin(CPUX86State *env);
static unsigned win_sse_exception(CPUX86State *env, unsigned allowed);
```

## 函数控制流交接图

图在[异常处理范围](#异常处理范围)内，从实际故障生产处追到 Windows 的处理、续行或最终返回。Unicorn 产生的故障使用样本指令现场转换和投递；GUEST 原生代码产生的异常使用 Windows 当场捕获的真实记录与现场，两条路径不互相替换。GUEST 实际访问 guard 后由系统按原现场继续；access 的实际访问成功后直接交付结果，不额外探测、不重复操作。故障投递的现场交接见 [context](context.md#仿真故障投递)。

```mermaid
flowchart TD
    CPU["HOST：Unicorn CPU 故障<br/>原非法指令 / 中断 hook"] --> CPURESULT{"hook 是否消费？"}
    CPURESULT -->|是| CONTINUE["按原 Unicorn 语义继续"]
    CPURESULT -->|否| FACT["runtime_cpu_exception<br/>本次 CPU 故障事实；退出内层"]
    MEM["Unicorn 判定的仿真访存故障"] --> HOOK["原 invalid memory hook"]
    HOOK -->|处理后重试| CONTINUE
    HOOK -->|未处理| RECORD["runtime_memory_fault<br/>EXCEPTION_RECORD64；退出内层"]
    FACT --> LOOP["完全退出内层 → runtime_execute 内部循环"]
    RECORD --> LOOP
    LOOP --> CONVERT["CPU：runtime_exception_convert<br/>访存：hook 未处理后形成的系统记录<br/>按实际安装消费者取得同一 Uc 的必要 CPU 组"]
    CONVERT --> ENTER["准备原始 fault CONTEXT 与 EXCEPTION_RECORD<br/>context_transfer：进入 GUEST 投递续行"]
    ENTER --> RAISE["GUEST：按实际 ABI 调用 NtRaiseException"]
    RAISE --> DISPATCH["Windows 实际搜索、续行或展开"]
    NATIVE["GUEST：原生 API / 样本原生异常"] --> DISPATCH
    DISPATCH -->|执行受管处理器 / finally| NX["context_veh 保存原必要值和有效组，再改写落点<br/>VEH 外 landing 经 context_transfer 直接恢复 HOST<br/>导入同一 Uc → runtime_execute 内部循环"]
    NX -->|处理器按真实 ABI 返回| DISPATCH
    DISPATCH -->|处理成功| RESUME["Windows 恢复其选定的 GUEST 现场"]
    RESUME -->|恢复到受管代码| NX
    RESUME -->|恢复到普通原生代码| NATIVE_CONTINUE["沿原 GUEST 调用帧继续执行"]
    DISPATCH -->|到达已登记的系统未处理回调| CALLER["runtime_unhandled_exception<br/>借用系统记录与故障 CONTEXT<br/>context_transfer：GUEST → HOST"]
    CALLER --> DONE["HOST：合入故障现场，记录通知<br/>原 UC 错误通道返回 UC_ERR_EXCEPTION<br/>保留 pending，不宣称展开完成"]
    DISPATCH -->|未进入通知回调而实际终止| SYSTEM["沿 Windows 原线程 / 进程终止路径"]
```

样本故障 PC/SP 的投递契约只用于 Unicorn 明确产生并由 hook 未消费的故障。实际 GUEST 辅助指令发生原生异常时，ExceptionAddress、PC、SP 和异常参数来自 Windows 的真实捕获，不承诺把辅助指令位置替换成原仿真指令位置；不通过截获、修改或重新投递来制造这种等价。

后端 VEH 只认领已定义归属的我方 NX；样本原生访问和门指令的异常均交系统，不增加指令身份匹配或异常 PC 修补。Windows 展开期间的受管代码可以被分析停止，再次执行从当前 CPU 继续；样本处理器或系统仍在处理时不提前返回错误。Windows 机制依据见[真实展开与清理](../../windows/unwind.md#真实展开与清理)。

## 仿真指令故障向 Windows 投递

CPU 指令事件先调用原用户 hook。事件得到处理后按原 Unicorn 语义继续；在本后端异常处理范围内，未消费的事件由公开实例与内部线程根投递 Windows。WoW64 的投递仅针对 x86 故障，不以 AMD64 逻辑现场构造 x86 投递。下图表示普通异常的首次机会投递；fast-fail 使用同一交接入口，但以第二次机会输入跳过用户首轮处理。UC 自身产生的访存故障先交给无效内存 hook，未消费时沿同一投递边界处理；真实页保护、guard 与原生 CAS 异常先交 Windows，系统修复后继续，最终未处理时才通知 UC，见[真实地址访存模型](memory/uc_memory.md#真实地址访存模型)。

```mermaid
sequenceDiagram
    participant U as 内层 CPU
    participant E as Windows 后端
    participant W as Windows 异常分派
    U-->>E: hook 未消费，写入实际访存异常或 CPU 原始信息，完全退出
    E->>E: CPU 故障转换为 EXCEPTION_RECORD64；访存沿用 hook 未处理后形成的记录
    E->>E: 保留原始 fault CONTEXT，准备 GUEST 薄投递入口及参数
    E->>E: context_transfer 安装 GUEST 的目标模式、现场及独立环境
    E->>W: GUEST 薄入口调用 NtRaiseException(record, fault_context, first_chance)
    W->>W: 内核读取记录与现场，在样本栈建立分派副本供后续处理
    W->>E: 受管处理器取指命中我方 NX；VEH 先保存必要原值和有效组，再改写恢复落点
    E->>E: VEH 外 landing 经 context_transfer 直接恢复 HOST 原模式、独立栈和环境
    E->>U: HOST 导入已保存的有效组，由同一 Uc 执行样本处理器
    U->>W: 处理器返回时，context_transfer 恢复 GUEST 目标现场和独立环境，继续 Windows 分派
    W->>W: 样本处理器选择继续执行，恢复分派帧中的 guest 现场
    W->>E: 恢复取指命中我方 NX
    E->>U: 保存本次 NX 输入；landing 直接恢复 HOST，由原循环导入有效组并继续
```

内部 `EXCEPTION_RECORD64` 和原始 fault CONTEXT 在系统调用边界转换为实际 ABI 布局。GUEST 薄入口的安装输入与原始 fault CONTEXT 分开，不能回写 Uc；薄入口只使用实际 ABI 所需帧，不建立局部 CONTEXT 或额外异常栈。Windows 交付后，由系统分派帧持有处理器消费的副本，处理器修改由系统恢复。安装窗口见 [context](context.md#现场安装与续行原语)，系统交付见[首次机会](../../windows/exception.md#首次机会如何交付用户态)，Wine 浮点输入见[异常桥](#wine-现场安装与异常桥)。

**投递原语对 `STATUS_BREAKPOINT` 的 PC 调整**：后端初始化时测出当前实际 ABI 的分派 PC 调整量，投递时补偿，使处理器取得故障事实定义的提交 PC；Windows 和 Wine 使用同一测量，不按位数硬编码。测量、存储和补偿分别在 `runtime_exception_init`、`runtime_breakpoint_delta` 和 `runtime_exception_convert` 的声明注释中定义。

| 实际路径 | 顺序、返回与失败 |
|---|---|
| 初始化断点测量 | 不注册临时 VEH、不改宿主处理器顺序；此时尚未运行样本，调试器及已有 VEH 仍先于帧 SEH；不补救抢先消费，依据 [VEH](https://learn.microsoft.com/en-us/windows/win32/debug/vectored-exception-handling) 与 [try-except](https://learn.microsoft.com/en-us/cpp/cpp/try-except-statement) |
| 原生 x64 后端测量桩 | 真实展开信息；提交 PC 与调整后 PC−1 分别在独立 ret 叶落点，用捕获的入口 SP，不套用调用函数的栈分配规则；依据 [x64 异常处理](https://learn.microsoft.com/en-us/cpp/build/exception-handling-x64) |
| WoW64 x86 测量桩 | 使用初始化帧的真实 x86 FS 异常链；不另运行 AMD64 测量桩 |
| 测量 NtRaiseException 返回非零 | `runtime_exception_init` 消费状态，写 `runtime-fault.log`，`operation=NtRaiseException`，随后终止 |
| 正式 NtRaiseException 实际返回 | 无论状态，发现处向同一通道记录原始状态并终止；记录和终止见 [common](../L1-common/trace.md#致命终止) |
| 其它原生异常 | Windows/Wine 分派；不按辅助 PC、指令地址、模块、栈或执行域抢先认领 |
| 样本以 First=1 添加 VEH | 原调用成功后，`RtlAddVectoredExceptionHandler` 的同原型入口重新置我方 NX VEH 为链首，见 [NX](context.md#nx-交接) 与 [内置登记](handler/api_exports.md#内置登记)；其余异常继续系统搜索 |
| 处理器选择继续 | 系统恢复分派帧中的 guest 现场及修改；其它搜索、展开、未处理终止沿系统流程 |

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

```mermaid
flowchart LR
    A["GUEST 实际访问 guard 页"] --> W["Windows/Wine 消费一次性 guard<br/>建立原始异常并分派"]
    W --> H["样本 VEH/SEH 与系统处理"]
    H -->|修复或系统已处理| C["系统恢复其选定现场，继续执行"]
    H -->|系统最终未处理| F["系统未处理入口；有分析调用时转 UC 错误通知"]
```

| 约束 | 契约 |
|---|---|
| 原生 guard 异常 | 保持系统异常码、PC、参数和时序，不由后端抢先消费后重投递 |
| guard 状态 | 后端不为查询、日志或错误补救提前清除，不重复访问已由系统消费的 guard |
| 样本继续执行 | 由 Windows/Wine 恢复现场；不增加后端“已修复”标记或重试状态机 |
| Python 用户 hook | 保留原 Unicorn 事件接口；后端不替脚本添加修复策略 |

### 访问违例

| 故障来源 | 交付系统的现场 |
|---|---|
| Unicorn 产生的仿真读、写、取指故障 | 从本次 UC 故障事实和当前样本 CPU 准备 Windows 记录及 CONTEXT，完全退出内层后投递 |
| GUEST 原生代码、原门指令异常 | Windows/Wine 已有原始记录与现场直接分派；不改 PC、异常码或参数，不再投递一遍 |

仿真 AV 的必要格式转换如下；它不修复访问、不改变内存或控制流。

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

记录直接供本次投递使用，不转为长期 CPU 镜像。系统原生 guard、SO、分页失败等保持系统记录，不套用上述仿真 AV 布局。系统格式依据：[EXCEPTION_RECORD](https://learn.microsoft.com/en-us/windows/win32/api/winnt/ns-winnt-exception_record)。

### 非访存故障

仿真执行产生的非访存故障由 `runtime_exception_convert` 消费本次故障事实，按实际 ABI 及 common 发布的平台事实生成异常码、`ExceptionAddress`、参数与提交 PC，不原生重执行指令。整数溢出、x87/SSE 异常及软件中断沿同一转换入口处理。下列为常见故障映射：

| 故障 | 异常码 | 继续执行且未改 PC 时 |
|---|---|---|
| 整数除零 | `STATUS_INTEGER_DIVIDE_BY_ZERO`（`0xC0000094`） | 重试同一指令 |
| 非法指令 | `STATUS_ILLEGAL_INSTRUCTION`（`0xC000001D`） | 重试同一指令 |
| 特权指令 | `STATUS_PRIVILEGED_INSTRUCTION`（`0xC0000096`） | 重试同一指令 |

用户态特权指令（HLT、CLI、STI、控制寄存器访问）按上表投递特权异常：Unicorn 在 CPL 3 且 IOPL 不足时拒绝这些指令，集成补丁在拒绝处写入 `RUNTIME_EXCEPTION_PRIVILEGED` 并抛出实际特权故障。I/O 权限检查先于 I/O hook 时序，CPL 3、IOPL<3 时按 TSS I/O 位图拒绝；访存选用户页表索引。引擎侧的集成说明归 [Unicorn 集成补丁](execute.md#unicorn-集成补丁)。

### CPU 故障事实与记录转换

本节使用 Unicorn 在真实故障生产处记录的必要原因，不原生重放普通样本指令；系统调用按[实际指令与 ABI](api.md#指令种类与原参数位置)进入共同 call 路径。hook 未消费时，将同一份事实交给 runtime，完全退出内层后转换并投递。事实只在该实例本次异常退出期间有效，由下一次异常覆盖，不建立线程期 CONTEXT 镜像或临时可执行槽。

**类型定义位置：** `src/backend/runtime/runtime.h`（`enum runtime_exception_cause`、`struct runtime_exception_facts`）。

`raise_interrupt2` 的每次出口完整写入原因和 SIMD 信息；普通出口显式写 ARCHITECTURAL / 0，不借用上次异常的状态。除法 helper 的非零商溢出分支写 DIVIDE_OVERFLOW；CPL/IOPL 拒绝点写 PRIVILEGED；对齐与地址故障由实际架构 vector 表达，不另存没有独立消费者的原因分类。

SIMD 的 `simd_cause` 为本次操作未屏蔽的异常原因，不能从含历史 sticky 位的最终 MXCSR 猜测；MXCSR 保留本次计算产生的 sticky 位。x87 延迟异常消费 CPU 已保存的控制字、状态字与错误指令位置。记录转换使用本次异常事实和目标平台的系统语义。

记录转换保留 fault、trap 与软件中断的 PC 区别。x64 与 WoW64 的 flags 及断点投递补偿分别按所属 ABI 处理。断点、断言、整数除零/溢出、特权、段/对齐、x87 与 SIMD 使用本次生产事实；不读 guest 指令重新译码，不重放写入、原子或其它副作用。

记录参数和现场格式见 [EXCEPTION_RECORD](https://learn.microsoft.com/en-us/windows/win32/api/winnt/ns-winnt-exception_record)，底层分派及展开职责见 [Windows 参考资料](../../windows.md)。

两种后端共用 `runtime_exception_convert` 消费各自异常处理范围内的故障事实并填写 `EXCEPTION_RECORD64`；记录不带 UC 错误或自有阶段标记。该内部记录保留64位数值，不扩大异常处理范围；WoW64 只转换 x86 故障并沿 x86 异常入口投递，原生 x64 后端转换 AMD64 故障并沿 AMD64 异常入口投递，系统调用边界按各自格式转换记录和 CONTEXT。返回的 FirstChance 直接用于该次系统调用，不转存到自有结果包。转换不读取指令、不取得可执行槽。fast-fail 使用现有 `NtRaiseException` 的第二次分派输入，不进入用户首轮处理。

初始化在 guest 执行前测量实际使用的断点 PC 调整。测量所需的临时故障 CONTEXT 由 RtlCaptureContext 生成；HOST 的实际 ABI 续行另外捕获到 context 唯一槽，准备完成后再切出；目标测量桩在所属 GUEST 调用环境执行，进入与交回都使用 context_transfer，不另设位数转换。结果直接填写 `runtime_breakpoint_delta`，随后全进程只读，不通过函数桥或专用 getter 取回。`runtime_exception_convert` 在当前 HOST 帧借用 fault、输出记录及 CPU，只准备系统投递输入，不消费或修复样本异常，不执行原生重放。薄投递桩的参数只在真实调用期有效，搜索、展开与续行由 Windows 执行，不持项目锁。`context_trap_raise_resume` 是测量使用的真实返回 PC。

### 断点与单步

断点、软件中断与单步由 [CPU 故障事实与记录转换](#cpu-故障事实与记录转换)转换。fault 与 trap 分别保留故障位置和已提交的续行位置。软件中断保留中断号与续行，区分断言、debug service、fast-fail 及现有平台服务，不统一伪造成可继续的异常。

记录转换保留 CPU 提供的异常种类、软件中断标记和实际 PC。普通 Uc 保留原有指令和 debug 退出语义。

本平台既有系统调用指令（x86 `int 2eh`）按服务号定位监控项，进入[共同调用准备](api.md#调用准备与日志)路径。投递原语对 `STATUS_BREAKPOINT` 的 PC 调整另行测量并在投递时补偿，见[投递原语对 STATUS_BREAKPOINT 的 PC 调整](#仿真指令故障向-windows-投递)。TF 的采集与安装见 [CPU 现场定义](context.md#cpu-现场与平台类型)，虚拟 Dr0–Dr7 的 Get/Set 见[线程入口定义](handler/thread.md#实际同原型-api-入口)。

未被用户 hook 消费的断点与单步异常，先交 Windows 和样本处理；到达系统未处理回调时按[未处理异常通知](#未处理异常通知)交回正常 UC 错误；其余沿 Windows 原流程，见 [runtime 的真实调用返回与异常](execute.md#真实调用返回与异常)。

### 未处理异常通知

用途：在[异常处理范围](#异常处理范围)内，系统分派与样本处理未能恢复执行，进入 Windows/Wine 的未处理异常机制时，在 `SetUnhandledExceptionFilter` 登记的回调中读取系统交付的异常信息，将已经交付的错误转为正常 UC 错误，让 Python 有机会获知、记录或尝试介入。该回调只承担通知转换，不处理 GUEST 异常、不替样本修正现场，也不提供可靠恢复保证。

```c
/* runtime_exception_init 保存 SetUnhandledExceptionFilter 返回的原应用过滤器地址。
 * 内部扩展为 64 位，调用时按真实回调 ABI 解释；仍可能收到回调时后端必须保持加载。 */
static gaddr_t previous_unhandled_filter;
/* 系统未处理异常回调，使用实际回调 ABI；不增加公开 C 导出。
 * WoW64 只消费系统交付的 x86 异常记录与现场，不接收或补造 AMD64 故障现场。
 * info、ExceptionRecord、ContextRecord 均由本次 Windows 调用持有。
 * 本线程 GUEST 执行时，唯一 host_context 保存了仍可恢复的 HOST 续行时，将通知交给同一 Uc；
 * 经 common_thread_tls() 读取同一槽的有效 CPU 组，以 HOST 帧真实 ABI 解释，不增加有效性标记或续行副本。
 * 原过滤器先在实际 Windows 帧中执行；EXCEPTION_CONTINUE_EXECUTION 交系统恢复。
 * 原过滤器返回 EXCEPTION_CONTINUE_SEARCH/EXCEPTION_EXECUTE_HANDLER 时，有分析调用才转 UC 通知；
 * 无消费者时原样交回 Windows，没有原过滤器则返回 EXCEPTION_CONTINUE_SEARCH。
 * 不能仅凭 TLS 中存在 Uc 就使用旧 HOST 帧；故障现场取 info->ContextRecord 的有效组，
 * 不使用回调 helper 的 PC/SP。GUEST 经 common_thread_tls 定位 HOST 后端存储。
 * 将系统记录按值交入现有 win_exit.memory_fault，kind 置 RUNTIME_EXIT_UNHANDLED；
 * CPU 的有效组交既有 context_nx_* 槽，不借用回调 helper 的寄存器。
 * 经 context_transfer 恢复 HOST，execute 公开返回前消费记录与 CPU、打印通知并设置 UC_ERR_EXCEPTION；
 * 不保存系统记录指针，不沿本次回调 C 帧返回，也不代表 Windows 已展开。
 * 保留 GUEST 在途栈和 pending，真实返回或关闭仍按原流程处理；不保证脚本可以恢复执行。
 * 不持项目锁，不主动展开；应用后续替换过滤器或系统实际终止时沿原系统行为，
 * 不抢回登记或增加备用拦截。 */
static LONG WINAPI runtime_unhandled_exception(EXCEPTION_POINTERS *info);
```

```mermaid
flowchart TD
    INIT["runtime_exception_init<br/>SetUnhandledExceptionFilter 登记一次<br/>借用原过滤器返回值"] --> READY["Windows/Wine 标准未处理入口"]
    READY --> OLD["有原应用过滤器时先执行<br/>真实受管回调仍使用同一 Uc"]
    OLD -->|要求继续执行| RESUME["向 Windows 返回继续执行<br/>系统恢复其选定现场"]
    OLD -->|仍未恢复执行| CONSUMER{"本线程 GUEST 的 host_context<br/>是否保存有效 HOST 续行？"}
    CONSUMER -->|无| SEARCH["将原过滤器结果交回 Windows<br/>没有原过滤器则继续搜索"]
    CONSUMER -->|有| INPUT["借用本次 EXCEPTION_RECORD / CONTEXT<br/>复用实际交回现场与 HOST 续行"]
    INPUT --> SWITCH["context_transfer：GUEST → HOST"]
    SWITCH --> HOST["HOST 合入 Uc 故障现场<br/>写现有线程日志，设置原 UC 错误 UC_ERR_EXCEPTION"]
    HOST --> PUBLIC["原 UC 收尾并返回 Python<br/>不丢弃 pending，不表示 GUEST 调用完成"]
```

该回调是必要的系统入口接线，不接管 VEH/SEH 搜索、系统展开或其它终止路径。它不等于在 GUEST 栈底加入一层自有 `__except`。WoW64 的后端回调只消费系统 x86 分派链交付的 x86 异常记录和 CONTEXT；不从 x86 现场补造 AMD64 故障现场，也不因样本能执行 AMD64 指令而另外登记 x64 回调。HOST 续行由仍活跃的调用帧捕获到 context 唯一槽，见 [HOST 现场唯一槽](context.md#host-现场的唯一存储)。

机制依据：[SetUnhandledExceptionFilter](https://learn.microsoft.com/en-us/windows/win32/api/errhandlingapi/nf-errhandlingapi-setunhandledexceptionfilter)（进程范围登记、原地址及故障线程回调）、[Windows 未处理异常与终止](../../windows/termination.md#未处理异常与终止)。

### 未处理异常通知日志

Windows/Wine 与样本处理器未处理、实际进入[系统未处理回调](#未处理异常通知)后，经同一环境切换返回 HOST，再用现有 `trace_log` 向本线程日志同步写一条通知；不写后端致命故障通道，不新增 Python 接口。

通知直接输出系统记录的实际字段：ExceptionCode 用 8 位小写十六进制，ExceptionAddress 和全部有效 ExceptionInformation 用 `0x` 十六进制，NumberParameters 用十进制；沿普通日志的真实 tid/QPC 前缀。示例：

```text
[tid=4812 t=48213383001] 未处理异常：ExceptionCode=0xc0000005，ExceptionAddress=0x401530，NumberParameters=2，ExceptionInformation=[0x0, 0x12340000]
```

系统回调提供的记录只在该回调帧仍有效时借用；HOST 导入故障现场及形成通知文本必须在其借用期内完成，不保存原记录指针或为日志增加长期快照。通知不代表原调用已经完成、系统已展开或 pending 已失效；`UC_ERR_EXCEPTION` 让 Python 获知当前失败，不保证可以可靠继续执行。系统回调、环境切换或崩溃现场未能到达写入点时，不承诺存在该行。日志设施按 [common 日志写入](../L1-common/trace.md#写入接口)的可用契约使用。

## 系统分派与未处理通知

Windows/Wine 的分派、搜索、展开、恢复与终止沿系统原流程执行；后端不接管 VEH/SEH 搜索，不主动调用 `RtlUnwind` / `RtlUnwindEx`，不伪造另一架构的展开链。`RaiseException`、`NtRaiseException`、`NtContinue`、`RtlRestoreContext`、`RtlUnwind`、`RtlUnwindEx` 沿原调用帧进入系统，保留真实 SEH 和展开信息。系统到达已登记的标准未处理回调时，按[未处理异常通知](#未处理异常通知)交回正常 UC 错误；未到通知回调而实际终止时沿系统原行为，不虚构 UC 返回。调用返回、通知及停止的完整边界见 [runtime 的真实调用返回与异常](execute.md#真实调用返回与异常)。

### 异常归属与执行边界

| 边界 | 行为与约束 |
|---|---|
| 真实 Windows / 样本异常 | Windows 和样本处理；不吸收、不改异常码、不归入后端致命路径、不在宿主栈搜索 |
| 仿真指令事件 | 先遵循原 UC hook 消费语义；本后端异常处理范围内未消费的事件由公开实例与内部线程根投递 Windows；普通 Uc 保留原错误返回 |
| 后端 VEH | 只认领满足 [NX 归属条件](context.md#nx-交接)的我方执行异常；不认领样本侧原生异常 |
| 正式投递 | 先切入 GUEST，再调用本端系统入口；NX 在 GUEST 消费实际异常，将已捕获 CPU 交 HOST |
| 切换机制 | 不收异常记录、不判异常类别、不增加异常安装分支；搜索、恢复和展开都在所属端内部完成 |
| UC 错误通知 | 系统到达[未处理异常回调](#未处理异常通知)后，消费其真实记录，经同一切换返回 `UC_ERR_EXCEPTION`；Python 仍沿原绑定呈现，不主动展开，不保证可靠恢复 |
| 系统帧 ABI | WoW64 只处理 x86 异常，不处理跨位数异常；系统内部转换仍交 Windows/Wine。原生 x64 后端处理自己的 AMD64 异常；平台选择只读 `g_platform_wine` |

GUEST 异常在实际 GUEST 栈上由系统搜索与展开；HOST 续行由仍活跃的调用帧捕获，保存在 [HOST 现场唯一槽](context.md#host-现场的唯一存储)。未处理通知不依赖后端另造的库调用底部 SEH，也不因切回 HOST 而完成 GUEST 栈展开。后端实际失败的记录与终止见[失败边界](#失败边界)。

## 平台约束

x64 使用本架构的现场。WoW64 x86 的接管在执行 guest 前启用 DEP、关闭 ATL thunk 仿真。Windows 宿主还需保留 `IMAGE_DISPATCH_ENABLE | EXECUTE_DISPATCH_ENABLE`（`ProcessExecuteFlags` 的 0x30 位），使去 X 页或非映像内存中的 SEH 处理器仍能进入分派。

x86 宿主使用 `/NXCOMPAT:NO`，且不带 DEP creation policy 启动。SafeSEH 与异常链的有效性仍由系统处理；后端不能假定被系统拒绝的处理器还会产生可接管的 NX。系统搜索边界见 [x86 异常注册链](../../windows/exception.md#x86teb32-的异常注册链)。

后端初始化时调用一次 `SetProcessDEPPolicy(PROCESS_DEP_ENABLE | PROCESS_DEP_DISABLE_ATL_THUNK_EMULATION)`，不预查执行标志，也不修改系统分派器。

两种位数都要求承载进程未启用 CET 用户态影子栈。HOOK 由仿真调用进入、由真实 `ret` 返回，没有配对的硬件 call；通过系统 CONTEXT 安装 guest 续行时，也不会建立这类配对。

后端不为此建立初始化预检或主动拒绝路径，也不关闭影子栈或绕过系统判定；该承载前提由运行环境满足，不代表启用影子栈的进程获得接管支持。实际交接若产生原生异常，交 Windows 处理；内部现场安装系统调用若实际返回失败，沿已有安装失败边界处理，不保证返回 Python。系统策略字段见 [PROCESS_MITIGATION_USER_SHADOW_STACK_POLICY](https://learn.microsoft.com/en-us/windows/win32/api/winnt/ns-winnt-process_mitigation_user_shadow_stack_policy)。guest 的 mitigation 请求仍交给 Windows，见[进程](handler/process.md#进程与反调试)。

WoW64 x86 承载宿主不以 NX 兼容方式启动。`scripts/make-x86-host.ps1` 在同一 Python 目录生成清除 `IMAGE_DLLCHARACTERISTICS_NX_COMPAT` 的 `python-host.exe`，其余文件沿用原包。后端不检查宿主 PE 头与执行标志；DEP/NX 及 SEH 分派前提由宿主满足。处理器地址与异常链的合法性由真实 Windows 分派器判断，后端不 hook 或修改系统判定。

项目固定 Wine 以新 WoW64 承载 PE32，Windows 兼容异常分派由 Wine 完成。Windows 的 0x30 执行标志要求不作为 Wine 的数值前提；后端不读取或补造这些标志来拒绝样本，DEP/NX 实际失效按现有内部失败边界处理。

我方去 X 的页须先按原请求的可执行保护建立或更新 CFG，再撤 X，非 X 请求不预先建立有效目标，规则见 [CFG 有效调用目标](handler/memory_hook.md#cfg-有效调用目标)。Unicorn 的 x64 执行循环使用不经 CRT、不执行系统展开的[自有跳转实现](execute.md#x64-跳转缓冲区)。

转移入口在安装 CONTEXT 前，使目标域的实际栈视图覆盖目标 SP；栈增长仍交 Windows。目标现场是否被接受由系统决定，安装调用实际返回时沿 common 的致命边界处理，不为不同系统结果建立额外恢复协议。系统现场恢复边界见 [恢复执行](../../windows/unwind.md#恢复执行的实际边界)。

HOST 捕获范围与 NT 安装窗口见 [context](context.md#现场安装与续行原语)；系统未处理回调和普通 callback 入口保留 Windows 要求的 x86 SEH 链与 x64 unwind 信息。

### Wine 现场安装与异常桥

项目固定 Wine 12.0-rc2 使用修补版 `patches/wine-wow64-context.patch`（部署见 [Wine 构建与运行](../../guide.md#wine-构建与运行)）：补丁使 `NtContinue` 与 `NtRaiseException` 按请求的浮点 / XSTATE 有效组同步并安装实际上下文，保留原 CONTEXT 进入用户分派，并在 WoW64 异常桥中按原始 AMD64 `ContextFlags` 转换有效组；同时请求时 x87 取 FLOAT、SSE 取 EXTENDED，未请求组件保持原值。后端继续使用系统 CONTEXT、`NtContinue` 与 `NtRaiseException`，不增加浮点现场副本或替代分派；Wine 侧系统路径见 [Windows 参考资料](../../windows/wow64.md#wow64-异常的跨架构往返)。

### Wine AMD64 展开失败边界

AMD64 搜索和真实展开沿固定 Wine 的 `RtlVirtualUnwind2` / `RtlUnwindEx` 原流程执行。后端不在 `UWOP_PUSH_NONVOL` 读取前查询栈槽页面，不将预检结果改写为第二次机会，也不修复 guest 栈或展开数据。展开中实际访问产生的异常与终止仍交系统处理，遵守[异常归属与执行边界](#异常归属与执行边界)。

## 内部声明

这些私有函数消费本次故障事实和实际 CPU，填写该次 Windows 异常记录；断点测量仅在初始化执行。输入与输出由调用帧提供，实际投递仍沿 GUEST 薄入口和系统分派边界。

```c
/* runtime/exception.c 的文件私有声明。 */
/* 初始化测量的 SEH 过滤器：只认领 STATUS_BREAKPOINT 且 ExceptionAddress 为
 * context_trap_raise_resume 的本次投递，其余继续搜索。
 * 记录 ContextRecord PC 与续行标号的差值，再恢复 PC 为标号、返回寄存器为 0，
 * 返回 EXCEPTION_CONTINUE_EXECUTION，使测量桩正常返回。 */
static LONG raise_filter(EXCEPTION_POINTERS *info);
/* 返回本次 causes 对应的 Windows 浮点异常码；stack_fault 区分 x87 栈错误。
 * 缺少有效原因属于内部错误，沿既有失败边界处理。 */
static DWORD floating_code(unsigned causes, bool stack_fault);
```

## 失败边界

| 后端实际失败 | 处理边界 |
|---|---|
| 安装 CONTEXT 实际返回 | 发现处恢复来源环境，向后端诊断日志写入后终止 |
| GUEST 正式 `NtRaiseException` 实际返回 | 当前 ABI 的发现处按 common 记录原状态并终止；不按正常 GUEST 返回消费，不增加诊断返回协议 |
| 初始化断点测量 `NtRaiseException` 返回非零 | `runtime_exception_init` 记录原状态并终止，见[投递路径表](#仿真指令故障向-windows-投递) |
| 系统未进入通知回调而实际终止 | 沿 Windows/Wine 原终止路径，不虚构 UC 返回，不保证返回 Python，不写后端日志，不建立备用异常栈或终结协议 |
| 未处理异常通知 | 不保证可靠恢复，不表示 Windows 展开或在途调用已经完成；保留 pending，不主动展开、不抢回过滤器登记 |

记录和终止通道归 [common](../L1-common/trace.md#致命终止)。`EXCEPTION_RECORD64` 的完整系统布局由 SDK 定义，本页只使用其字段，不另设项目异常记录。
