# exception.c：执行协作

本页按目标源文件 `src/backend/runtime/exception.c` 定义职责、输入输出、完整声明及生命周期。公共声明归 runtime.h，runtime 内部共享声明归 runtime_int.h；完整类型与接口在本页随职责定义，文件私有声明随实际执行流程说明。


> 所属：[runtime 模块](runtime.md)。

本文定义仿真故障事实、系统 EXCEPTION_RECORD64 的转换与平台约束。Unicorn 补丁可见事实及接口归 runtime.h，现场安装内部声明归 runtime_int.h；域间切换统一使用 [context_transfer](context/context.md#转移入口)，异常投递由 GUEST 本地入口执行，最终未处理异常的返回与线程终止见 [runtime 事件处理](execute.md#事件处理)。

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
/* 当前 Uc 的执行线程在 VEH 外调用，调用时不持项目锁；函数复制本次事实并请求退出。
 * pc 为故障指令，next_pc 为软件中断续行；TF trap 的 pc 已是提交后的下一指令。
 * facts 仅在调用内借用，复制后仍由 Uc 持有事实；不执行样本或等待系统异常处理。
 * x86 INT 2Eh 保留现有平台服务路由。 */
void runtime_cpu_exception(uc_engine * __ptr64 uc,
    const runtime_exception_facts_t * __ptr64 facts);
```

### 异常转换与初始化内部声明

```c
/* guest 执行前在 HOST 中初始化，不持项目锁，不在 VEH 中。
 * 在真实 HOST 帧建立 SEH scope，经 context_trap_raise 调用私有 NtRaiseException，
 * 以续行标号为 PC、桩入口 SP 投递 STATUS_BREAKPOINT，测出所需 ABI 的 PC 调整量。
 * 测量返回非零时记录 NtRaiseException 的原状态并终止。
 * 随后登记标准未处理回调；SetUnhandledExceptionFilter 返回 NULL 只表示此前未登记。
 * 不注册临时 VEH，不改变调试器或已有 VEH 先于帧 SEH 的顺序。 */
void runtime_exception_init(void);
/* runtime_exception_init 写入实际测量值，runtime_exception_convert 按投递 ABI 读取。
 * 下标 0 为 x86、1 为 AMD64；HOST 版本唯一持有，WoW64 测量实际使用的两种 ABI。 */
extern int64_t runtime_breakpoint_delta[2];
/* 本线程在 HOST 的 VEH 外调用，调用时不持项目锁。
 * uc/fault 是只读输入，exception/cpu 是本次投递输出。
 * 从同一 Uc 取得实际投递所需 CPU 组，准备 Windows 记录及样本 PC/SP，不执行投递。
 * STATUS_BREAKPOINT 的安装 PC 为提交 PC 减去 runtime_breakpoint_delta[实际 ABI]，
 * 使系统分派帧取得原生提交 PC；ExceptionAddress 和参数保持故障事实。
 * 只补偿后端投递的断点，样本自行调用 RaiseException/NtRaiseException 保持原系统语义。
 * 返回 NtRaiseException 的 FirstChance 实参：普通异常为 true，fast-fail 为 false。 */
bool runtime_exception_convert(uc_engine * __ptr64 uc,
    const runtime_exception_facts_t * __ptr64 fault,
    EXCEPTION_RECORD64 * __ptr64 exception, runtime_cpu_state_t * __ptr64 cpu);
/* 初始化测量使用的本 ABI 真实汇编调用帧；raise 是匹配原型的 NtRaiseException 地址。
 * record/context 均借用至实际调用完成，系统可能分派处理器、续行或展开；不得持项目锁。
 * 实际返回值为原 NTSTATUS，由初始化调用方消费；不建立公共异常返回协议。 */
NTSTATUS context_trap_raise(gaddr_t raise, EXCEPTION_RECORD *record, CONTEXT *context);
/* 测量过滤器用此真实代码标号匹配 ExceptionAddress，并恢复测量续行。 */
extern const uint8_t context_trap_raise_resume[];
```

## 函数控制流交接图

图从实际故障生产处追到 Windows 的处理、续行或最终返回。Unicorn 产生的故障使用样本指令现场转换和投递；GUEST 实际辅助指令产生的原生异常使用 Windows 当场捕获的真实记录与现场，两条路径不互相替换。辅助调用中的临时寄存器不作为另一个长期 Uc CPU；所属 ABI 的安装与返回函数展开见 [context 辅助访存与故障投递](context/context.md#辅助访存与故障投递)。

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
    NATIVE["GUEST：原生 API / 实际辅助访问异常"] --> DISPATCH
    DISPATCH -->|执行受管处理器 / finally| NX["context_veh 先保存原必要值和有效组，再改写落点<br/>VEH 外 landing 同 ABI 切回 HOST<br/>导入同一 Uc → runtime_execute 内部循环"]
    NX -->|处理器按真实 ABI 返回| DISPATCH
    DISPATCH -->|处理成功| RESUME["Windows 恢复其选定的 GUEST 现场"]
    RESUME -->|恢复到受管代码| NX
    RESUME -->|恢复到普通原生代码| NATIVE_CONTINUE["沿原 GUEST 调用帧继续执行"]
    DISPATCH -->|到达已登记的系统未处理回调| CALLER["runtime_unhandled_exception<br/>借用系统记录与故障 CONTEXT<br/>context_transfer：GUEST → HOST"]
    CALLER --> DONE["HOST：合入故障现场，记录通知<br/>原 UC 错误通道返回 UC_ERR_EXCEPTION<br/>保留 pending，不宣称展开完成"]
    DISPATCH -->|未进入通知回调而实际终止| SYSTEM["沿 Windows 原线程 / 进程终止路径"]
```

样本故障 PC/SP 的投递契约只用于 Unicorn 明确产生并由 hook 未消费的故障。实际 GUEST 辅助指令发生原生异常时，ExceptionAddress、PC、SP 和异常参数来自 Windows 的真实捕获，不承诺把辅助指令位置替换成原仿真指令位置；不通过截获、修改或重新投递来制造这种等价。

后端 VEH 只认领已定义归属的我方 NX；辅助访问和门指令的原生异常均交系统，不增加指令身份匹配或异常 PC 修补。Windows 展开期间的受管代码可以被分析停止，再次执行从当前 CPU 继续；样本处理器或系统仍在处理时不提前返回错误。Windows 机制依据见[真实展开与清理](../../windows.md#真实展开与清理)。

## 异常归属与执行边界

| 边界 | 行为与约束 |
|---|---|
| 真实 Windows / 样本异常 | Windows 和样本处理；不吸收、不改异常码、不归入后端致命路径、不在宿主栈搜索 |
| 仿真指令事件 | 先遵循原 UC hook 消费语义；未消费时，公开实例与内部线程根都投递 Windows；普通 Uc 保留原错误返回 |
| 后端 VEH | 只认领满足[NX 归属条件](context/context_veh.md#nx-交接)的我方执行异常；不认领样本侧或辅助访问原生异常 |
| 搜索、继续、展开、终止 | Windows 完成；不替换 VEH/VCH/SEH、语言处理器或函数表；顶层通知只按下节标准登记，受管处理器经 NX 由同一 Uc 执行 |
| 正式投递 | 先切入 GUEST，再调用本端系统入口；NX 在 GUEST 消费实际异常，将已捕获 CPU 交 HOST |
| 切换机制 | 不收异常记录、不判异常类别、不增加异常安装分支；搜索、恢复和展开都在所属端内部完成 |
| UC 错误通知 | 系统到达[未处理异常回调](#未处理异常通知)后，消费其真实记录，经同一切换返回 UC_ERR_EXCEPTION；Python 仍沿原绑定呈现，不主动展开，不保证可靠恢复 |

| 后端实际失败 | 处理边界 |
|---|---|
| 安装 CONTEXT 实际返回 | 发现处恢复来源环境，向后端诊断日志写入后终止 |
| GUEST 正式 `NtRaiseException` 实际返回 | 当前 ABI 的发现处按 common 记录原状态并终止；不按正常 GUEST 返回消费，不增加诊断返回协议 |

GUEST 异常在实际 GUEST 栈上由系统搜索与展开；HOST 续行由本次仍活跃的调用帧持有，通过[HOST 续行定位槽](context/context.md#host-续行定位)借用地址。未处理通知不依赖后端另造的库调用底部 SEH，也不因切回 HOST 而完成 GUEST 栈展开。

| ABI / 入口 | 系统帧与处理规则 |
|---|---|
| x86 异常 | 真实 x86 SEH 链；Windows 选择并调用处理器 |
| AMD64 异常 | 当时真实 AMD64 帧与函数表；不把 x86 链或 far-return 地址与 CS 伪造成 AMD64 展开链 |
| 已到系统未处理回调 | 按实际回调 ABI 消费系统 CONTEXT；有本线程 HOST 分析续行时才交回 UC 错误 |
| 系统未到通知回调而实际终止 | 沿系统原行为，不虚构 UC 返回，也不增加备用异常栈或终结协议 |
| RaiseException / NtRaiseException / NtContinue / RtlRestoreContext / RtlUnwind / RtlUnwindEx | 沿原调用帧进入系统，保留真实 SEH 和展开信息 |
| WinUc 返回与停止 | 不主动调用 RtlUnwind/RtlUnwindEx；见 [runtime 返回](execute.md#真实调用返回与异常)和[停止](execute.md#执行边界) |
| 平台选择 | 只读 [common](../L1-common/core.md#平台事实声明)发布的 g_platform_wine，不重复识别 Wine |

## 未处理异常通知

用途：系统分派与样本处理未能恢复执行，进入 Windows/Wine 的未处理异常机制时，将已经交付的错误转为正常 UC 错误，让 Python 有机会获知、记录或尝试介入；不提供可靠恢复保证。

```c
/* runtime_exception_init 保存 SetUnhandledExceptionFilter 返回的原应用过滤器地址。
 * 内部扩展为 64 位，调用时按真实回调 ABI 解释；仍可能收到回调时后端必须保持加载。 */
static gaddr_t previous_unhandled_filter;
/* 系统未处理异常回调，使用实际回调 ABI；不增加公开 C 导出。
 * info、ExceptionRecord、ContextRecord 均由本次 Windows 调用持有。
 * 本线程 GUEST 执行的 context_host_continuation 指向仍存活的 HOST 帧时，将通知交给同一 Uc；
 * 经 HOST 后端 TLS 借用该地址，以 HOST 帧真实 ABI 解释，不增加有效性标记或续行副本。
 * 原过滤器先在实际 Windows 帧中执行；EXCEPTION_CONTINUE_EXECUTION 交系统恢复。
 * 原过滤器返回 EXCEPTION_CONTINUE_SEARCH/EXCEPTION_EXECUTE_HANDLER 时，有分析调用才转 UC 通知；
 * 无消费者时原样交回 Windows，没有原过滤器则返回 EXCEPTION_CONTINUE_SEARCH。
 * 不能仅凭 TLS 中存在 Uc 就使用旧 HOST 帧；故障现场取 info->ContextRecord 的有效组，
 * 不使用回调 helper 的 PC/SP。GUEST 经 runtime_thread_tls 定位 HOST 后端存储。
 * 经 context_transfer 恢复 HOST，公开返回前合入 Uc、记录系统异常并设置 UC_ERR_EXCEPTION；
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
    OLD -->|仍未恢复执行| CONSUMER{"本线程 GUEST 的 context_host_continuation<br/>是否指向仍存活 HOST 帧？"}
    CONSUMER -->|无| SEARCH["将原过滤器结果交回 Windows<br/>没有原过滤器则继续搜索"]
    CONSUMER -->|有| INPUT["借用本次 EXCEPTION_RECORD / CONTEXT<br/>复用实际交回现场与 HOST 续行"]
    INPUT --> SWITCH["context_transfer：GUEST → HOST"]
    SWITCH --> HOST["HOST 合入 Uc 故障现场<br/>写现有线程日志，设置原 UC 错误 UC_ERR_EXCEPTION"]
    HOST --> PUBLIC["原 UC 收尾并返回 Python<br/>不丢弃 pending，不表示 GUEST 调用完成"]
```

该回调是必要的系统入口接线，不接管 VEH/SEH 搜索、系统展开或其它终止路径。它不等于在 GUEST 栈底加入一层自有 __except。WoW64 按系统实际交付的回调 ABI 和 CONTEXT 处理，不把 C32 注册写成自动覆盖 C64 故障的保证。

机制依据：[SetUnhandledExceptionFilter](https://learn.microsoft.com/en-us/windows/win32/api/errhandlingapi/nf-errhandlingapi-setunhandledexceptionfilter)（进程范围登记、原地址及故障线程回调）、[Windows 未处理异常与终止](../../windows.md#未处理异常与终止)。

## 未处理异常通知日志

Windows/Wine 与样本处理器未处理、实际进入[系统未处理回调](#未处理异常通知)后，经同一环境切换返回 HOST，再用现有 `trace_log` 向本线程日志同步写一条通知；不写后端致命故障通道，不新增 Python 接口。

通知直接输出系统记录的实际字段：ExceptionCode 用 8 位小写十六进制，ExceptionAddress 和全部有效 ExceptionInformation 用 `0x` 十六进制，NumberParameters 用十进制；沿普通日志的真实 tid/QPC 前缀。示例：

```text
[tid=4812 t=48213383001] 未处理异常：ExceptionCode=0xc0000005，ExceptionAddress=0x401530，NumberParameters=2，ExceptionInformation=[0x0, 0x12340000]
```

系统回调提供的记录只在该回调帧仍有效时借用；HOST 导入故障现场及形成通知文本必须在其借用期内完成，不保存原记录指针或为日志增加长期快照。通知不代表原调用已经完成、系统已展开或 pending 已失效；`UC_ERR_EXCEPTION` 让 Python 获知当前失败，不保证可以可靠继续执行。系统回调、环境切换或崩溃现场未能到达写入点时，不承诺存在该行。日志设施按 [common 日志写入](../L1-common/trace.md#写入接口)的可用契约使用。


## 仿真指令故障向 Windows 投递

CPU 指令事件先调用原用户 hook。事件得到处理后按原 Unicorn 语义继续；未消费时，公开实例与内部线程根均投递 Windows。下图表示普通异常的首次机会投递；fast-fail 使用同一交接入口，但以第二次机会输入跳过用户首轮处理。普通与原子接管访存先交给无效内存 hook，修复后重试；未处理时沿同一投递边界处理，见[真实地址访存模型](memory/uc_memory.md#真实地址访存模型)。

```mermaid
sequenceDiagram
    participant U as 内层 CPU
    participant E as Windows 后端
    participant W as Windows 异常分派
    U-->>E: hook 未消费，写入实际访存异常或 CPU 原始信息，完全退出
    E->>E: CPU 故障转换为 EXCEPTION_RECORD64；访存沿用 hook 未处理后形成的记录
    E->>E: 保留原始 fault CONTEXT，准备 GUEST 薄投递入口及参数
    E->>E: 需要时先在 HOST 内切换 ABI，再以相同 ABI 的 context_transfer 进入 GUEST
    E->>W: GUEST 薄入口调用 NtRaiseException(record, fault_context, first_chance)
    W->>W: 内核读取记录与现场，在样本栈建立分派副本供后续处理
    W->>E: 受管处理器取指命中我方 NX；VEH 先保存必要原值和有效组，再改写恢复落点
    E->>E: VEH 外 landing 在 GUEST 内完成所需 ABI 切换，再同 ABI 恢复 HOST 独立栈和环境
    E->>U: HOST 导入已保存的有效组，由同一 Uc 执行样本处理器
    U->>W: 处理器返回时，同 ABI 的 context_transfer 安装 GUEST 现场和独立环境，继续 Windows 分派
    W->>W: 样本处理器选择继续执行，恢复分派帧中的 guest 现场
    W->>E: 恢复取指命中我方 NX
    E->>U: 先保存本次 NX 输入；landing 同 ABI 恢复 HOST，由原循环导入有效组并继续
```

内部 EXCEPTION_RECORD64 和原始 fault CONTEXT 在系统调用边界转换为实际 ABI 布局。GUEST 薄入口的安装输入与原始 fault CONTEXT 分开，不能回写 Uc；薄入口只使用实际 ABI 所需帧，不建立局部 CONTEXT 或额外异常栈。Windows 交付后，由系统分派帧持有处理器消费的副本，处理器修改由系统恢复。安装窗口见 [context](context/context.md#现场安装与续行原语)，系统交付见[首次机会](../../windows.md#首次机会如何交付用户态)，Wine 浮点输入见[异常桥](#wine-现场安装与异常桥)。

**投递原语对 `STATUS_BREAKPOINT` 的 PC 调整**：后端初始化时测出当前实际 ABI 的分派 PC 调整量，投递时补偿，使处理器取得故障事实定义的提交 PC；Windows 和 Wine 使用同一测量，不按位数硬编码：

测量、存储和补偿分别在 runtime_exception_init、runtime_breakpoint_delta 和 runtime_exception_convert 的声明注释中定义。

| 实际路径 | 顺序、返回与失败 |
|---|---|
| 初始化断点测量 | 不注册临时 VEH、不改宿主处理器顺序；此时尚未运行样本，调试器及已有 VEH 仍先于帧 SEH；不补救抢先消费，依据 [VEH](https://learn.microsoft.com/en-us/windows/win32/debug/vectored-exception-handling) 与 [try-except](https://learn.microsoft.com/en-us/cpp/cpp/try-except-statement) |
| x64 测量桩 | 真实展开信息；提交 PC 与调整后 PC−1 分别在独立 ret 叶落点，用捕获的入口 SP，不套用调用函数的栈分配规则；依据 [x64 异常处理](https://learn.microsoft.com/en-us/cpp/build/exception-handling-x64) |
| x86 测量桩 | 使用初始化 HOST 帧的真实 FS 异常链 |
| 测量 NtRaiseException 返回非零 | runtime_exception_init 消费状态，写 `runtime-fault.log`，`operation=NtRaiseException`，随后终止 |
| 正式 NtRaiseException 实际返回 | 无论状态，发现处向同一通道记录原始状态并终止；记录和终止见 [common](../L1-common/trace.md#致命终止) |
| 其它原生异常 | Windows/Wine 分派；不按辅助 PC、指令地址、模块、栈或执行域抢先认领 |
| 样本以 First=1 添加 VEH | 原调用成功后，AddVectoredExceptionHandler HOOK 重新置我方 NX VEH 为链首，见 [NX](context/context_veh.md#nx-交接)；其余异常继续系统搜索 |
| 处理器选择继续 | 系统恢复分派帧中的 guest 现场及修改；其它搜索、展开、未处理终止沿系统流程 |

## 栈增长与栈溢出

| 实际条件 | Windows/Wine 的动作 | WinUc 的边界 |
|---|---|---|
| GUEST 栈触及 guard | 按真实 TEB、SP 和页状态增长栈，或产生实际异常 | 在正确 GUEST 环境执行实际访问；正常交回时采集即时 StackLimit |
| 栈增长成功 | 系统自动继续原访问 | 不记为干预、不额外重试或补栈 |
| 真实 STATUS_STACK_OVERFLOW | 系统建立记录、分派并调用实际样本处理器 | 不截获后另建 SO，不改为 AV，不补造不存在的参数 |
| 栈界限或 SP 被样本改变 | 按实际线程环境处理 | 只维护 [栈视图](context/context.md#栈视图)所需环境转换，不改 Windows 转换工作栈 |
| 系统无法交付异常或实际终止 | 系统原失败路径 | 不承诺返回 Python或写后端日志，不另建异常栈、增长策略或终止协议 |

默认样本栈与真实 Windows 线程栈仍按各自取得路径管理；系统依据见 [Windows 异常投递](../../windows.md#首次机会如何交付用户态)。

## 一次性 PAGE_GUARD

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

## 访问违例

| 故障来源 | 交付系统的现场 |
|---|---|
| Unicorn 产生的仿真读、写、取指故障 | 从本次 UC 故障事实和当前样本 CPU 准备 Windows 记录及 CONTEXT，完全退出内层后投递 |
| GUEST 原生代码、实际辅助访问、原门指令异常 | Windows/Wine 已有原始记录与现场直接分派；不改 PC、异常码或参数，不再投递一遍 |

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

## 非访存故障

仿真执行产生的非访存故障由 `runtime_exception_convert` 消费本次故障事实，按实际 ABI 及 common 发布的平台事实生成异常码、`ExceptionAddress`、参数与提交 PC，不原生重执行指令。整数溢出、x87/SSE 异常及软件中断沿同一转换入口处理。下列为常见故障映射：

| 故障 | 异常码 | 继续执行且未改 PC 时 |
|---|---|---|
| 整数除零 | `STATUS_INTEGER_DIVIDE_BY_ZERO`（`0xC0000094`） | 重试同一指令 |
| 非法指令 | `STATUS_ILLEGAL_INSTRUCTION`（`0xC000001D`） | 重试同一指令 |
| 特权指令 | `STATUS_PRIVILEGED_INSTRUCTION`（`0xC0000096`） | 重试同一指令 |

| 指令 / CPU 状态 | 原 Unicorn 与接管行为 |
|---|---|
| Windows 用户态 HLT、CLI、STI、控制寄存器访问 | 按上表投递特权异常 |
| 原 Unicorn HLT | 默认 CPL 0，HLT 结束仿真并返回 UC_ERR_OK；2.1.4 `target/i386/translate.c` 对 0xF4 只在 CPL 非零时生成 #GP |
| 接管初态 | 实际 NX 接入创建本线程实例时，把 `hflags & HF_CPL_MASK` 对应 CPL 置 3；无公开 CPL 设置接口 |
| CS/SS 写入 | 原 x64 只改选择子不重算 CPL；原 x86 SS 经 `cpu_x86_load_seg` 按 DPL 重算。接管按实际描述符加载缓存，并维持 CPL 3；普通 Uc 不变 |
| CPL 3 的 HLT / IOPL 不足的 CLI、STI | 翻译器生成 EXCP0D_GPF，再转换 STATUS_PRIVILEGED_INSTRUCTION |
| 访存 MMU 索引 | CPL 3 选用户索引；Unicorn 未启用分页时不改变权限判断 |
| 原 IN/OUT/INS/OUTS | `gen_check_io` 直接返回，任何 CPL 都执行并调用 UC_HOOK_INSN |
| 接管 I/O 检查 | 集成补丁恢复 QEMU 检查；CPL 3、IOPL<3 时读取 TSS I/O 位图，Unicorn TR 无效则 helper 按 GETPC 恢复现场并抛 EXCP0D_GPF，事实注明特权原因 |
| I/O hook 时序 | 权限检查先于 IN/OUT hook，与先判权限、后访问端口一致 |

上述引擎位置分别为 `target/i386/translate.c`、`target/i386/unicorn.c`、`cpu.h` 的 `cpu_x86_load_seg_cache`。故障记录转换见[下节](#cpu-故障事实与记录转换)。

### CPU 故障事实与记录转换

本节的 CPU 故障转换使用 Unicorn 在真实故障生产处记录的必要原因，不原生重放普通样本指令；真实系统门的指令交接单独遵守 [系统调用门](api/syscall.md#门种类)。hook 未消费时，将同一份事实交给 runtime，完全退出内层后转换并投递。事实只在该实例本次异常退出期间有效，由下一次异常覆盖，不建立线程期 CONTEXT 镜像或临时可执行槽。

**类型定义位置：** [src/backend/runtime/runtime.h](../../../src/backend/runtime/runtime.h)（`enum runtime_exception_cause`、`struct runtime_exception_facts`）。

`raise_interrupt2` 的每次出口完整写入原因和 SIMD 信息；普通出口显式写 ARCHITECTURAL / 0，不借用上次异常的状态。除法 helper 的非零商溢出分支写 DIVIDE_OVERFLOW；CPL/IOPL 拒绝点写 PRIVILEGED；对齐与地址故障由实际架构 vector 表达，不另存没有独立消费者的原因分类。

SIMD 的 `simd_cause` 为本次操作未屏蔽的异常原因，不能从含历史 sticky 位的最终 MXCSR 猜测；MXCSR 保留本次计算产生的 sticky 位。x87 延迟异常消费 CPU 已保存的控制字、状态字与错误指令位置。记录转换使用本次异常事实和目标平台的系统语义。

记录转换保留 fault、trap 与软件中断的 PC 区别。x64 与 WoW64 的 flags 及断点投递补偿分别按所属 ABI 处理。断点、断言、整数除零/溢出、特权、段/对齐、x87 与 SIMD 使用本次生产事实；不读 guest 指令重新译码，不重放写入、原子或其它副作用。

记录参数和现场格式见 [EXCEPTION_RECORD](https://learn.microsoft.com/en-us/windows/win32/api/winnt/ns-winnt-exception_record)，底层分派及展开职责见[Windows 参考资料](../../windows.md)。

两种 ABI 共用 runtime_exception_convert 消费同一故障事实并填写 EXCEPTION_RECORD64；记录不带 UC 错误或自有阶段标记。实际 NtRaiseException 调用边界按真实 Windows ABI 转换记录和 CONTEXT。返回的 FirstChance 直接用于该次系统调用，不转存到自有结果包。转换不读取指令、不取得可执行槽。fast-fail 使用现有 NtRaiseException 的第二次分派输入，不进入用户首轮处理。

平台选择只读取 common 初始化写入的 `g_platform_wine`，exception 不重复识别、不保存第二份平台状态。系统机制的依据保留在[Windows 参考资料](../../windows.md)。

### 异常转换与实际投递入口

初始化在 guest 执行前、HOST 上下文内测量实际所需 ABI 的断点 PC 调整：需改变 ABI 时先完成本端切换，再按该 ABI 普通调用系统测量桩；结果直接填写 runtime_breakpoint_delta。测量结束后全进程只读，不通过函数桥或专用 getter 取回。`runtime_exception_convert` 在当前 HOST 帧借用 fault、输出记录及 CPU，只准备系统投递输入，不消费或修复样本异常，不执行原生重放。薄投递桩由实际汇编调用帧进入，参数只在该调用期有效，搜索、展开与续行仍由 Windows 执行；不允许持项目锁。`context_trap_raise_resume` 是初始化测量使用的真实返回 PC。

### 异常记录转换的内部声明

这些私有函数消费本次故障事实和实际 CPU，填写该次 Windows 异常记录；断点测量仅在初始化执行。输入与输出由调用帧提供，实际投递仍沿本章 GUEST 薄入口和系统分派边界。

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

CPU 故障生产处的集成声明归 [Unicorn 集成补丁](execute.md#cpu-故障生产处的集成声明)。


## 断点与单步

断点、软件中断与单步由[CPU 故障事实](#cpu-故障事实与记录转换)转换。fault 与 trap 分别保留故障位置和已提交的续行位置。软件中断保留中断号与续行，区分断言、debug service、fast-fail 及现有平台服务，不统一伪造成可继续的异常。

记录转换保留 CPU 提供的异常种类、软件中断标记和实际 PC。普通 Uc 保留原有指令和 debug 退出语义。

本平台既有系统调用门（x86 `int 2eh`），走 [syscall](api/syscall.md#门帧与适配) 门路径。投递原语对 `STATUS_BREAKPOINT` 的 PC 调整另行测量并在投递时补偿，见[投递原语对 STATUS_BREAKPOINT 的 PC 调整](#仿真指令故障向-windows-投递)。TF 的采集与安装见 [CPU 现场定义](context/context_state.md#cpu-现场与平台类型)，虚拟 Dr0–Dr7 的 Get/Set 见[线程入口定义](handler/thread.md#实际同原型-api-入口)。


未被用户 hook 消费的断点与单步异常，先交 Windows 和样本处理；到达系统未处理回调时按[未处理异常通知](#未处理异常通知)交回正常 UC 错误；其余沿 Windows 原流程，见 [runtime 事件处理](execute.md#事件处理)。

## 平台约束

x64 使用本架构的现场。WoW64 x86 的接管在执行 guest 前启用 DEP、关闭 ATL thunk 仿真。Windows 宿主还需保留 `IMAGE_DISPATCH_ENABLE | EXECUTE_DISPATCH_ENABLE`（`ProcessExecuteFlags` 的 0x30 位），使去 X 页或非映像内存中的 SEH 处理器仍能进入分派。

x86 宿主使用 `/NXCOMPAT:NO`，且不带 DEP creation policy 启动。SafeSEH 与异常链的有效性仍由系统处理；后端不能假定被系统拒绝的处理器还会产生可接管的 NX。系统搜索边界见 [x86 异常注册链](../../windows.md#x86teb32-的异常注册链)。

后端初始化时调用一次 `SetProcessDEPPolicy(PROCESS_DEP_ENABLE | PROCESS_DEP_DISABLE_ATL_THUNK_EMULATION)`，不预查执行标志，也不修改系统分派器。

两种位数都要求承载进程未启用 CET 用户态影子栈。HOOK 由仿真调用进入、由真实 `ret` 返回，没有配对的硬件 call；通过系统 CONTEXT 安装 guest 续行时，也不会建立这类配对。

后端不为此建立初始化预检或主动拒绝路径，也不关闭影子栈或绕过系统判定；该承载前提由运行环境满足，不代表启用影子栈的进程获得接管支持。实际交接若产生原生异常，交 Windows 处理；内部现场安装系统调用若实际返回失败，沿已有安装失败边界处理，不保证返回 Python。系统策略字段见 [PROCESS_MITIGATION_USER_SHADOW_STACK_POLICY](https://learn.microsoft.com/en-us/windows/win32/api/winnt/ns-winnt-process_mitigation_user_shadow_stack_policy)。guest 的 mitigation 请求仍交给 Windows，见[进程](handler/process.md#进程与反调试)。

WoW64 x86 承载宿主不以 NX 兼容方式启动。`scripts/make-x86-host.ps1` 在同一 Python 目录生成清除 `IMAGE_DLLCHARACTERISTICS_NX_COMPAT` 的 `python-host.exe`，其余文件沿用原包。后端不检查宿主 PE 头与执行标志；DEP/NX 及 SEH 分派前提由宿主满足。处理器地址与异常链的合法性由真实 Windows 分派器判断，后端不 hook 或修改系统判定。

项目固定 Wine 以新 WoW64 承载 PE32，Windows 兼容异常分派由 Wine 完成。Windows 的 0x30 执行标志要求不作为 Wine 的数值前提；后端不读取或补造这些标志来拒绝样本，DEP/NX 实际失效按现有内部失败边界处理。

我方去 X 的页须先按原请求的可执行保护建立或更新 CFG，再撤 X，非 X 请求不预先建立有效目标，规则见 [CFG 有效调用目标](handler/memory_hook.md#cfg-有效调用目标)。Unicorn 的 x64 执行循环使用不经 CRT、不执行系统展开的[自有跳转实现](execute.md#x64-跳转缓冲区)。

转移入口在安装 CONTEXT 前，使目标域的实际栈视图覆盖目标 SP；栈增长仍交 Windows。目标现场是否被接受由系统决定，安装调用实际返回时沿 common 的致命边界处理，不为不同系统结果建立额外恢复协议。系统现场恢复边界见 [恢复执行](../../windows.md#恢复执行的实际边界)。

HOST 捕获范围与 NT 安装窗口见 [context](context/context.md#现场安装与续行原语)；系统未处理回调和普通 callback 入口保留 Windows 要求的 x86 SEH 链与 x64 unwind 信息。

### Wine 现场安装与异常桥

项目固定提交及修补版运行目录由 [Wine 构建与部署](../../guide.md#构建隔离-wine)管理。[wine-wow64-context.patch](../../../patches/wine-wow64-context.patch)在当前 Wine 源码内完成下列动作；后端继续使用系统 CONTEXT、NtContinue 与 NtRaiseException，不增加浮点现场副本或替代分派。

| Wine 修改点 | 输入、写入与消费者 |
|---|---|
| `dlls/ntdll/unix/signal_x86_64.c` 的 `call_user_exception_dispatcher` | 给用户处理器的异常栈保留原 CONTEXT（含 TF）；重定向至 KiUserExceptionDispatcher 后，仅清实际分派执行现场的 TF、DF、AC，与同文件硬件异常运输路径一致，避免调试 ntdll 自身的分派指令 |
| `dlls/ntdll/unix/signal_x86_64.c` 的 `set_thread_wow64_context` | EXTENDED_REGISTERS 写入 FXSAVE 后，将 syscall frame 的 `xstate.Mask` 置入 legacy x87/SSE 有效位；FLOATING_POINT 随后只覆盖 x87 数据并置 x87 位。两组同时请求时，x87 取 FLOAT、SSE 取 EXTENDED。有效位随该系统调用帧由 XRSTOR 消费，不增加后端状态；未请求组件保持原值 |
| `dlls/wow64/syscall.c` 的 `call_user_exception_dispatcher` | 有 `ctx32_ptr` 时，分派帧的请求 legacy 浮点组取原始输入；组复制复用 RtlCopyContext，FLOAT/EXTENDED 两种表示保持一致，同时请求时按相同的 FLOAT x87 / EXTENDED SSE 规则合并。扩展 XSTATE 继续沿原系统布局复制；没有 `ctx32_ptr` 的硬件异常继续使用系统取得的现场 |
| `dlls/wow64cpu/cpu.c` 的 `BTCpuResetToConsistentState` | 在本次 AMD64→x86 转换调用处按原始 AMD64 `ContextFlags` 选择 CONTROL、INTEGER、SEGMENTS、DEBUG_REGISTERS、FLOATING_POINT 有效组；浮点组同时产生 x86 FLOATING_POINT 与 EXTENDED_REGISTERS。未有效的 DEBUG 不进入 `BTCpuSetContext`，不把未定义字节作为调试寄存器请求。栈上基础 `I386_CONTEXT` 不携带 XSTATE 标志；扩展状态继续由原系统异常布局传递 |

```mermaid
sequenceDiagram
    participant B as 后端 / 原生调用方
    participant W as Wine CONTEXT 安装
    participant D as Wine WoW64 异常桥
    participant G as 样本处理器 / 续行
    B->>W: NtContinue 或 NtRaiseException，原始 CONTEXT
    W->>W: 复制请求浮点组并同步对应 XSAVE 有效位
    alt NtContinue
        W->>G: XRSTOR 按请求值安装并续行
    else NtRaiseException
        W->>D: 系统分派，保留原始 ctx32 输入
        D->>D: 从 ctx32 复制请求 legacy 组到实际异常帧
        D->>G: KiUserExceptionDispatcher，沿 Windows 原始异常流程执行
    end
```

FLOAT/EXTENDED 同时请求时，补丁按 x87 取 FLOAT、SSE 取 EXTENDED 合并两种表示；未请求的组件保持原值，不据此增加易失 XMM 的 API 返回保证。原生接口与后端状态所有权不改变。

### Wine AMD64 展开失败边界

AMD64 搜索和真实展开沿固定 Wine 的 RtlVirtualUnwind2 / RtlUnwindEx 原流程执行。后端不在 UWOP_PUSH_NONVOL 读取前查询栈槽页面，不将预检结果改写为第二次机会，也不修复 guest 栈或展开数据。展开中实际访问产生的异常与终止仍交系统处理，遵守[异常归属](#异常归属与执行边界)。
