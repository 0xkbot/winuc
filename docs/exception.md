# 异常交接

本文定义仿真故障投递、指令真机重放与平台约束。Unicorn 补丁可见声明归 runtime.h，现场与重放内部声明归 runtime_int.h；投递与原生交接共用 [context_enter_guest_cpu](runtime.md#转移入口)，最终未处理异常的返回与线程终止见 [runtime 事件处理](runtime.md#事件处理)。

真实 Windows 调用中的异常交 Windows 和样本处理：不吸收、不改写异常码、不归入后端致命路径、不在宿主栈上搜索。只有当 Windows 将仍未处理的异常分派到公开实例栈底的[终结帧](runtime.md#终结帧与返回边界)，并完成真实展开、到达异常完成落点后，后端才以 `UC_ERR_EXCEPTION` 将结果带回调用方。WinUc 的仿真指令事件先遵循原 Unicorn hook 消费语义，未消费时同样投递 Windows；公开实例与内部线程根共用此路径。普通 Uc 保持原错误返回。后端仅认领由我方去 X 产生且满足[NX 归属条件](runtime.md#nx-交接)的执行异常，以及精确探测和重放异常。

普通异常搜索、继续、展开和终止由 Windows 完成。原始 VEH/VCH/SEH、过滤器和函数表不替换；guest 处理器取指经我方 NX，再由当前层的 Uc 执行。

GUEST 域内产生异常时，Windows 在实际样本栈上搜索与展开，不搜索 HOST 执行器的栈。当前层的 `host_context` 属于其活跃的 HOST 调用帧，不因 guest 展开而被丢弃。异常到达样本栈底后仍无人处理时，按该栈的来源处理：

| 样本栈 | 栈底 | 结果 |
|---|---|---|
| `uc_win_init` 建立的实例栈，Windows 实际搜索到初始 ABI 的终结帧 | [真实终结帧](runtime.md#终结帧与返回边界) | Windows 分派到终结处理器后执行真实展开，异常完成落点使本层返回 `UC_ERR_EXCEPTION`；展开期间的分析停止保留现场，按 UC 停止语义返回；样本 UEF 不被调用 |
| 调用方把 SP 改到自己映射的内存 | 无终结帧 | Windows 按未处理异常结束进程 |
| Windows 线程栈（独立入口自建内部实例的线程） | Windows 线程启动帧 | 启动帧调用 UEF，未处理时 Windows 结束进程，与原生一致 |

PE32 WoW64 的初始终结帧属于 x86 SEH；guest 切入 AMD64 后，异常按当时真实 AMD64 帧与函数表处理。x86 SEH 不替代 AMD64 展开链，far-return 的地址与 CS 不被后端改写成另一个公开帧。没有对应真实终结帧的未处理 AMD64 异常沿 Windows 终止，不以访存错误或 `UC_ERR_EXCEPTION` 提前返回；guest 的真实 AMD64 VEH/SEH 可以按系统规则处理并继续。

RaiseException、NtRaiseException、NtContinue、RtlRestoreContext、RtlUnwind 和 RtlUnwindEx 沿原调用帧进入 Windows。真实终结帧及 callback 边界保留 x86 SEH 链和 x64 展开信息，让 Windows 执行 finally 并到达实际返回目标；分别见 [runtime 返回边界](runtime.md#终结帧与返回边界)及 [runtime 停止](runtime.md#执行边界)。

## 仿真指令故障向 Windows 投递

CPU 指令事件先调用原用户 hook。事件得到处理后按原 Unicorn 语义继续；未消费时，公开实例与内部线程根均按下图投递 Windows。普通与原子接管访存先交给无效内存 hook，修复后重试；未处理时沿同一投递边界处理，见[真实地址访存模型](runtime.md#真实地址访存模型)。

```mermaid
sequenceDiagram
    participant U as 内层 CPU
    participant E as Windows 后端
    participant W as Windows 异常分派
    U-->>E: hook 未消费，写入实际访存异常或 CPU 原始信息，完全退出
    E->>E: CPU 真机重放取得记录；访存补故障指令地址，组成 EXCEPTION_RECORD
    E->>E: 调用帧 guest_context 保存故障；捕获本层 host_context 并安装 sample
    E->>W: 在来源 SP 上直接调用 NtRaiseException(record, guest_context, TRUE)
    W->>W: 内核读取记录与现场，在样本栈建立分派帧；两者内容失效
    W->>E: 原处理器取指命中我方 NX
    E->>U: landing 恢复 host_env 与 host_context，导入现场并执行样本处理器
    U->>W: 处理器返回时原生交接：context_enter_guest 不带记录，NtContinue 安装后继续 Windows 分派
    W->>W: 样本处理器选择继续执行，恢复分派帧中的 guest 现场
    W->>E: 恢复取指命中我方 NX
    E->>U: landing 经 NtContinue 恢复 HOST，回到同层 C 续行
```

`runtime_execute` 从实例故障描述组成当前HOST帧的完整地址异常事实和固定CPU输入；PC为故障指令，SP为实际样本栈。实际安装入口按CPU的CS选择Windows ABI，在真实调用帧上组成对应EXCEPTION_RECORD与系统CONTEXT。调用方拥有本次存储，安装窗口按[common](common.md#现场安装与续行原语)执行。Windows 11 26300 x64 / WoW64 与 Wine 11 新 WoW64 在目标 guest 栈建立分派副本，后续处理器与续行消费系统副本，原调用帧缓冲可复用。Wine 的浮点现场修复见[下文](#wine-11-新-wow64-现场修复)。

**投递原语对 `STATUS_BREAKPOINT` 的 PC 调整**：Windows 11 26300 x64 的 `NtRaiseException` 对 `STATUS_BREAKPOINT` 将分派 PC 减 1，WoW64 x86 保留输入 PC，`ExceptionAddress` 均不变。后端在初始化时测出当前承载环境的调整量，投递时补偿，使样本处理器取得真机重放给出的原生提交 PC；Wine 使用同一测量，不按位数硬编码：

| 项 | 契约 |
|---|---|
| 测量 | `runtime_exception_init` 在后端初始化时经汇编桩 `context_trap_raise` 以私有入口 `NtRaiseException` 投递一次 `STATUS_BREAKPOINT`：现场 PC 为桩内续行标号、SP 为桩当前 SP；临时 First=1 VEH 只认领 `ExceptionAddress` 等于该标号的这次投递，记 `raise_breakpoint_delta = ContextRecord PC - 标号`，再把 PC 改回标号并返回 `EXCEPTION_CONTINUE_EXECUTION`，桩返回调用方。本机预期 x64 为 -1、WoW64 x86 为 0；Wine 由同一测量取得 |
| 状态 | `raise_breakpoint_delta`：execute.c持有宿主ABI实测值；PE32的native64实测值由context_native_init通过原生测量桩取得并在context_native32.c持有。均为初始化写一次、进程期只读；读者为context_replay_cpu，按实际CS选择getter |
| 补偿 | `context_replay_cpu` 在异常码为 `STATUS_BREAKPOINT` 时把安装现场的 PC 改为 `提交 PC - raise_breakpoint_delta`，使分派帧中的 PC 等于原生提交 PC；记录本身（`ExceptionAddress`、参数）不变 |
| 范围 | 只作用于后端投递（仿真产生的 `CC`、`CD 03` 等）；样本自行调用 RaiseException / NtRaiseException 沿通用原生路径，保持 Windows 原语义，不补偿 |

VEH 不因异常由后端投递就认领它。本次投递按精确记录身份继续 Windows 搜索；VEH 只处理已确认的我方 NX、本线程在途 GUEST 探测访问指令的异常，以及本线程重放槽内的异常。三者之外的异常继续搜索，不得仅凭 PC 所属模块、栈或原生域标记一概吸收。

样本在投递前以 First=1 注册的 VEH 会排在我方 NX VEH 之前。AddVectoredExceptionHandler HOOK 在原调用后把我方 VEH 重新置首（见 [NX 交接](runtime.md#nx-交接)）；否则，样本 VEH 返回后的取指不再经过我方 NX。

处理器选择“继续执行”时，Windows 恢复分派帧中的 guest 现场，包含处理器的修改；其余搜索、展开或未处理终止沿 Windows 原流程执行。

## 栈增长与栈溢出

样本栈是真实线程栈。进入 GUEST 时，后端随样本环境切换 `stack_base` / `stack_limit`，栈增长由 Windows 经 guard 页完成。仿真在 HOST 域运行，此时真实 TEB 保存宿主值，内核不会为样本栈增长（见[环境切换](runtime.md#环境切换)）。因此，仿真访问触及 guard 页时，emu 通过 [GUEST 探测](runtime.md#真实地址访存模型)，在样本 TEB 值下实际访问一次，由 Windows 完成增长。

增长成功属于 Windows 正常行为，后端不将它作为样本 guard 违例处理，也不记录为干预。探测完成边界取得的即时 `sample` 已包含 Windows 更新后的栈界限。

当 guest SP 不在样本栈视图内时，例如指向调用方映射的内存或样本自建的栈，GUEST 期间的栈界限按[栈视图](runtime.md#栈视图)取 SP 所在的同属性区间。该区间下方的 guard 页不构成栈增长，触碰时按[一次性 PAGE_GUARD](#一次性-page_guard)投递，与原生切栈后的行为一致。

栈增长失败时，按**本次 guest 故障指令的现场**构造并投递样本可见的 `STATUS_STACK_OVERFLOW`（`0xC00000FD`），`ExceptionAddress` 为该故障指令，提交的 CONTEXT 保留本次故障 PC 与样本栈现场；不得使用后端访存辅助代码的 PC/SP。投递在样本环境与样本栈上交 Windows 分派，不进入宿主栈搜索，也不被后端当作内部失败。原生路径的同类异常保留 Windows 原记录与现场。

## 一次性 PAGE_GUARD

除 Windows 正常栈增长外，guest 实际取指、读或写触及样本 `PAGE_GUARD` 页时，投递独立的 `STATUS_GUARD_PAGE_VIOLATION`（`0x80000001`），不得称为 AV 或使用 AV 异常码。记录的 `ExceptionAddress` 与提交的 CONTEXT PC 均为本次故障指令；`NumberParameters = 2`，`ExceptionInformation[0]` 为本次访问类型（0 读、1 写、8 取指），`ExceptionInformation[1]` 为实际触发 guard 的访问地址，跨页时为本次触及 guard 页的页边界地址。

GUEST 探测的实际访问先触发 Windows 消费该页的一次性 guard；探测异常由我方 VEH 按精确身份认领，样本处理器看不到它。此时该页的 `PAGE_GUARD` 已清除。后端随后在样本环境中，以本次 guest 指令现场投递上述记录，再由样本处理器处理。后端不在投递后再次清除 guard，也不为查询或日志提前消费它。

样本处理器选择继续执行且未改 PC 时，执行方重试同一指令，按清除 guard 后的实际页保护访问。原生路径保留 Windows 生成的 guard 记录及清除时序。此类异常不经过我方 NX 归属判定，也不进入宿主栈搜索。

## 访问违例

本次实际 guest 读、写或取指发生不可访问故障时，emu 按下表构造样本可见的 AV。是否不可访问，由 [GUEST 探测](runtime.md#真实地址访存模型)的实际访问结果判定。页状态查询失败的页同样经过探测，不另报一次查询故障，也不走后端致命路径。emu 提交本次现场，env 在样本环境中投递。guard 与栈增长分别按前两节处理，不合并为 AV。

| 字段 | 本次故障的取值 |
|---|---|
| `ExceptionCode` | `STATUS_ACCESS_VIOLATION`（`0xC0000005`） |
| `ExceptionAddress` | 取指故障为该指令 PC，读写故障为故障指令 |
| `NumberParameters` | 2 |
| `ExceptionInformation[0]` | 0 读、1 写、8 取指 |
| `ExceptionInformation[1]` | 首个不可访问地址；跨页访问在后续页失败时，为实际跨到的那个页边界地址 |

上述字段由 emu 从实际故障写入 `runtime_instance_t.exception`，`runtime_execute` 故障出口据此组成记录交 `context_enter_guest`。提交的 CONTEXT PC 保留故障指令；跨页访问中已完成片段的效果与故障地址按 Unicorn 实际访问行为，不使用后端读取指令的位置。

表中两项参数只定义 AV。GUEST 探测产生其它异常时，普通与原子路径共用 [runtime 的异常结果](runtime.md#真实地址访存模型)，保留真实异常码、`NumberParameters` 与全部有效参数，不按 AV 改写成两项；`runtime_execute` 只补 guest 故障指令地址。依据为 [EXCEPTION_RECORD](https://learn.microsoft.com/en-us/windows/win32/api/winnt/ns-winnt-exception_record)：参数容量为 15，`EXCEPTION_IN_PAGE_ERROR` 另有第三项底层 NTSTATUS。

## 非访存故障

仿真执行产生的非访存故障按本机同一条指令在相同现场原生执行时 Windows 产生的异常记录投递：异常码、`ExceptionAddress`、参数及提交 PC 以该原生记录为准，后端不另建与原生不同的映射。整数溢出（`into`）、未屏蔽 x87/SSE 浮点异常及[断点与单步](#断点与单步)中其余 `int n` 均按此原则，本文不逐项固定数值。下列为属于故障类的常见项：

| 故障 | 异常码 | 继续执行且未改 PC 时 |
|---|---|---|
| 整数除零 | `STATUS_INTEGER_DIVIDE_BY_ZERO`（`0xC0000094`） | 重试同一指令 |
| 非法指令 | `STATUS_ILLEGAL_INSTRUCTION`（`0xC000001D`） | 重试同一指令 |
| 特权指令 | `STATUS_PRIVILEGED_INSTRUCTION`（`0xC0000096`） | 重试同一指令 |

Windows 用户态的特权指令（如 `HLT`、`CLI`、`STI`、读写控制寄存器）同样按上表投递。原 Unicorn 以 CPL 0 执行，`HLT` 不产生故障，而是结束仿真并返回 `UC_ERR_OK`；Unicorn 2.1.4 的 `target/i386/translate.c` 对 0xF4 仅在 CPL 非 0 时产生 #GP。因此，接管实例按 Windows 用户态以 CPL 3 执行 guest：`uc_win_init` 和实际入口建立内部实例时，在 Unicorn 内部把 CPU 状态 `hflags` 的 CPL 位（`HF_CPL_MASK`）置为 3。

Unicorn 没有设置 CPL 的公开接口。x64 模式下，写 `UC_X86_REG_CS` / `SS` 只改选择子，不重算 CPL（`target/i386/unicorn.c`）；x86 32 位模式下，写 `SS` 会经 `cpu_x86_load_seg` 按描述符 DPL 重算 CPL（`cpu.h` 的 `cpu_x86_load_seg_cache`）。普通Uc保持这些原语义。接管实例的CS/SS写入按真实平台段描述符加载段缓存，整个CPU的CPL仍由Windows用户态接管契约维持为3。

CPL 3 下，翻译器对 `HLT` 及 IOPL 不足的 `CLI` / `STI` 等生成 `EXCP0D_GPF`（`target/i386/translate.c`），按上表以 `STATUS_PRIVILEGED_INSTRUCTION` 投递。访存的 `cpu_mmu_index` 随之取用户索引；Unicorn 未开启分页时，这不改变访存权限判定。

I/O 指令（`in` / `out` / `ins` / `outs`）同理。原 Unicorn 的 `gen_check_io`（`target/i386/translate.c`）直接返回，因此在任何 CPL 下都会执行指令并回调 `UC_HOOK_INSN`；集成补丁只在接管实例上恢复 QEMU 原有检查，原实例不变。CPL 3 且 IOPL 小于 3 时，检查会读取 TSS 的 I/O 位图。由于 Unicorn 的 TR 无效，`helper_check_io` 按 `GETPC` 恢复现场并抛出 `EXCP0D_GPF`，再经[真机重放](#真机重放)由 Windows 给出记录。该检查先于 IN/OUT hook，与真机先判权限、后访问端口的次序一致。

### 真机重放

仿真与真实环境只差执行上下文：同一条指令在同一 guest 现场由真实处理器执行时，Windows（Wine 为其信号处理）产生的异常记录就是样本应看到的记录。后端不按 QEMU 异常号映射异常码、地址或参数，而是在 guest 现场下把该指令（或下表的代理指令）交真实处理器执行一次，取得 Windows 生成的 `EXCEPTION_RECORD` 与 CONTEXT，平移回 guest 地址后投递。访存故障不经重放，仍由 [GUEST 探测](runtime.md#真实地址访存模型)取得 Windows 实际结果。

**入口（`runtime_cpu_exception`，execute.c）**：集成补丁在 `cpu_handle_exception` 中原 Unicorn 停止报错的两处调用该函数，且只对接管实例生效。这两处是 `EXCP06_ILLOP` 的无 hook 分支，以及 `UC_HOOK_INTR` 无人注册的分支。传入参数包括 QEMU 异常号、`exception_is_int`、指令起点和 `CPUX86State.win_insn_info`。

`win_insn_info` 使用 runtime.h 中的 `RUNTIME_INSN_*`。集成补丁将它写入 `insn_start` 的第 2 附加字；需要经 `GETPC` 恢复现场的 helper 异常，由 `restore_state_to_opc` 取回该值。`gen_exception` / `gen_interrupt` 不恢复现场，而是直接写入该值；交给后端后将它清零。

`runtime_cpu_exception` 返回 `void`，只写本实例的原始异常信息 `runtime_instance_t.cpu_fault`，不构造异常记录，并设置 `exit = RUNTIME_EXIT_EXCEPTION`。调用方复位当前 CPU 异常号并设置 `win_exit`，使内层完全退出，不提前设置 `invalid_error`。`runtime_execute` 通过重放取得真实记录并投递 Windows；公开实例与内部线程根没有不同的异常消费策略。最终未处理异常到达公开实例终结帧时，由终结处理器设置 `UC_ERR_EXCEPTION` 并沿真实展开返回；普通 Uc 保持 `#UD` 的 `UC_ERR_INSN_INVALID` 等原错误结果。

x86 `int 2eh` 仍写入 `RUNTIME_EXIT_SYSCALL`（[syscall](syscall.md)）。Windows 用户态不产生的异常号（NMI、`#NM`、`#DF`、`#PF`、`#AC`、`#MC`）沿 [common](common.md#致命终止) 终止，原因为 `cpu_exception_outside_user_mode`。QEMU 的 `check_exception` 用 `old_exception` 判断嵌套；原实现只在 Unicorn 不调用的 `do_interrupt` 中清除它，导致同一实例的第二次 `#DE` / `#GP` 被升级为 `#DF`。补丁在接管实例处理异常时将该值复位为 -1。

```c
/* runtime.h：未消费的 CPU 事件通知；调用方随后完全退出内层，不返回事件处理策略。 */
void runtime_cpu_exception(uc_engine *uc, int index, bool is_int, uint64_t start, uint32_t info);

typedef enum runtime_replay_kind {   /* 重放形式；runtime_cpu_exception 写，context_replay_cpu 逐项处理 */
    RUNTIME_REPLAY_INSN,             /* 原指令字节：含待处理#MF等待指令的故障类，以及软件中断 */
    RUNTIME_REPLAY_STEP,             /* EFlags.TF 单步：Unicorn 已执行完该指令，不可再执行；代理为带 TF 的 1 字节 nop */
    RUNTIME_REPLAY_ILLEGAL,          /* 被集成补丁 VEX 闸门拒绝的指令：画像 CPU 不支持（hardware CPUID 交集），代理为 ud2，原指令不执行 */
} runtime_replay_kind_t;

typedef struct runtime_cpu_fault {   /* runtime_instance_t.cpu_fault；写：runtime_cpu_exception；读：context_replay_cpu；有效期为内层退出至本次重放完成 */
    gaddr_t           start;     /* INSN / ILLEGAL：指令起点；STEP：已执行指令的下一条。集成补丁按 QEMU 恢复的指令现场提供 */
    runtime_replay_kind_t kind;
    uint8_t           disp_offset; /* x64 RIP 相对 disp32 在指令内的偏移，无则 0；集成补丁经 insn_start 附加字提供。只对 INSN 取用：
                                    * #DB 单步由不恢复现场的 helper 抛出，附加字可能为此前非异常恢复留下的值 */
    bool              undefined;   /* QEMU 异常号为 EXCP06_ILLOP（决定“真机完成”时的处理） */
    int               index;       /* QEMU 异常号，只用于致命诊断 */
} runtime_cpu_fault_t;

/* 本线程重放；Unicorn 已停、无项目锁、非 VEH，经 context_enter_guest 交接。成功时 *exception 与 *cpu 为按实际执行 ABI 平移回 guest 地址后的
 * Windows 记录与现场；“真机完成”且非 #UD 时沿致命路径终止，不返回。 */
void context_replay_cpu(runtime_frame_t *layer, const runtime_cpu_fault_t *fault,
    runtime_memory_exception_t *exception, runtime_cpu_state_t *cpu);
```

**重放槽**：每个已登记线程在登记处取得两页，由 `runtime_identity_t.replay_slot` 以完整 `gaddr_t` 持有。默认槽使用宿主可寻址的系统分配；RIP 相对重放的临时槽按完整 guest 地址请求真实 NtAllocateVirtualMemory。第一页使用 `PAGE_EXECUTE_READWRITE`，作为槽页；第二页使用不可执行的 `PAGE_READWRITE`。线程回收时通过完整地址的 NtFreeVirtualMemory 释放这两页（见[线程登记与回收](runtime.md#线程登记与回收)）。槽页按 [CFG 有效调用目标](handlers/memory.md#cfg-有效调用目标)以带 X 的保护建立。

指令副本放在槽页末端，末字节紧邻页边界，越过页边界取指会产生执行 AV。x64 且 `disp_offset` 非 0 时，本次重放改用在 `start` 的 ±2GB 内临时分配的同形两页。副本中的 disp32 改写为 `原 disp + (start - 副本起点)`，使有效地址不变；重放完成后立即释放本次临时两页。

| 形式 | 槽内内容 | 现场 | 平移基准 |
|---|---|---|---|
| `INSN` | guest 指令前 k 字节（k 从 1 起） | guest 现场，PC = 副本起点 | 副本起点 ↔ `start` |
| `STEP` | 页末 1 字节 `90` | guest 现场（已执行后），EFlags.TF 置位，PC = 页边界 - 1 | 页边界 ↔ `start` |
| `ILLEGAL` | 页末 `0F 0B` | guest 现场，PC = 副本起点 | 副本起点 ↔ `start` |

**一次尝试**：`context_replay_cpu` 按CPU实际CS选择安装ABI。宿主同ABI路径把本次两页基址写入 `runtime_thread.replay_active`（尝试结束置0），经 `context_enter_guest_cpu` 进入；PE32的AMD64路径经 `context_native_enter_replay`，本次真实C64帧持有重放槽与输出异常地址，native64 VEH保存完整记录与CPU。处理器在槽内产生的异常由 [NX 交接](runtime.md#nx-交接)的重放认领分支按“先保存、后改写”写入本线程 `nx_input` 并经 landing 返回。每次尝试的结果按下表判定：

| 结果 | 特征 | 动作 |
|---|---|---|
| 取指不完整 | 执行 AV，`ExceptionInformation[1]` = 页边界，`ExceptionAddress` = 副本起点 | k + 1 再试（仅 `INSN`）；指令在取指完成前不执行，无副作用 |
| 真实异常 | 槽内其余任何异常 | 采用该记录与现场 |
| 真机完成 | 执行 AV，`ExceptionAddress` = `ExceptionInformation[1]` = 页边界 | `undefined` 为真：改以 `ILLEGAL` 形式重放；否则 Unicorn 报出了真机不产生的异常，属仿真缺陷，沿 [common](common.md#致命终止) 终止（reason `emulated_fault_completes_natively`，带 PC 与 QEMU 异常号） |

x86 自左向右译码，一条指令的严格前缀不构成完整指令，k 逐字节增长即得到准确长度，最多 15 次（处理器对超过 15 字节的指令产生 #GP，属“真实异常”）。

**x87 待处理状态**：`#MF` 使用 `RUNTIME_REPLAY_INSN`。当前 CPU 的 x87/SSE/XSTATE 经系统 CONTEXT 安装后，槽内直接执行原等待指令，原指令地址为平移基准；Wine 的安装语义由[现场修复](#wine-11-新-wow64-现场修复)提供。

**平移与投递**：若 `ExceptionAddress` 或 CONTEXT 的 PC 落在本次槽的两页内，后端对该字段加上平移量（`start` - 基准）；其余记录参数保持原样，例如 `int 2Dh` 的 EAX、`#GP` 的全 1 参数。

重放输入从固定CPU传输格式按实际ABI构造安装现场，只取该ABI的系统布局寄存器组；宿主ABI使用g_context_flags，native64使用唯一native配置中的context_flags。VEH 现场还带有调试组与 `CONTEXT_EXCEPTION_*` 状态位；若原样用作投递现场，本机 WoW64 的 `NtRaiseException` 会返回 `STATUS_INVALID_PARAMETER`，这是 Windows 11 26300 WoW64 系统原语的行为。

投递使用重放取得的现场，其中已包含内核对PC、EFlags.TF的调整；context_replay_cpu在地址平移后按实际输出CS选择宿主ABI或native64的初始化实测断点delta，补偿本次后端NtRaiseException投递，记录字段不变。重放期间，Windows 在 guest SP 下方建立分派帧，与原生执行该指令相同；Windows x64 没有红区。宿主进程附加调试器时，调试器会收到重放异常的首次机会通知，与 GUEST 探测相同。

**边界**：

| 情形 | 结果 |
|---|---|
| `int 29h`（`__fastfail`） | 真机语义为本进程立即以 `0xC0000409` 终止，重放照此发生 |
| 非 VEX 的 `#UD` 指令在真机完成（画像未报告的特性，如 `movdiri` / `movdir64b`） | 改投 `ILLEGAL`；真机执行已发生的内存写不撤销 |
| x87 待处理异常、SSE 浮点异常与对齐故障 | 接管实例设置 CR0.NE 与 CR4.OSXMMEXCPT，分别产生 `#MF` / `#XM`；有对齐要求的 SSE 内存操作在访存前产生 `#GP`。普通实例保持上游语义 |

**浮点与对齐（已实现）**：接管实例的 SSE 浮点 helper 在每条指令开始时清空 softfloat 的本次异常标志，运算后将它们合入 MXCSR 的粘滞标志，掩码取当前 MXCSR。`float_status.x86_denormal_operand` 只由 managed attach 对本实例的 SSE 状态置位；softfloat 据此报告非 DAZ 输入的非正规数，实例销毁时该状态随 CPU 回收。

未屏蔽异常在目的寄存器提交前抛出 `#XM`。目的 XMM/MMX 与整数结果保持故障前的值，比较指令不提交 EFlags；ROUND 的立即数抑制精度异常。尚未提交的结果只保存在 helper 内的局部临时值中，不新增持久 CPU 快照。已有 MXCSR 标志不会使后续无异常的指令再次抛错。

x87 异常继续采用待处理状态，由等待指令按当前控制字与状态字中的未屏蔽异常触发 `#MF`，包括 FLDCW 后解除已有粘滞异常屏蔽的情况。LDMXCSR 的保留位按指令语义产生 `#GP`。未屏蔽除法不提交目的值，也不弹栈；FIP/FDP 随现场互转，不用零值覆盖。

Windows 的浮点异常与 SEH 依据见 [Microsoft 浮点异常](https://learn.microsoft.com/en-us/windows/win32/debug/floating-point-exceptions)；指令标志、屏蔽及对齐要求见 [Intel SDM](https://cdrdv2-public.intel.com/874240/325462-090-sdm-vol-1-2abcd-3abcd-4.pdf) 的 x87 与 SIMD 异常章节。最终异常记录仍由真机重放取得，不新增手写 Windows 异常映射。

公开实例与内部线程根均通过重放取得真实记录后投递 Windows。普通 guest 异常不归入后端致命路径。guest 的浮点控制状态随 CONTEXT 安装到硬件，原生调用中未屏蔽浮点异常真实抛出。

## 断点与单步

断点、软件中断与单步同属[真机重放](#真机重放)：`CC`、`CD 03`、`int n`（平台系统调用门除外）、`into`、icebp 以原指令重放，TF 单步以带 TF 的 `nop` 代理重放，样本看到的记录与现场即真机结果。

本平台既有系统调用门（x86 `int 2eh`）不重放，走 [syscall](syscall.md#syscall) 门路径。投递原语对 `STATUS_BREAKPOINT` 的 PC 调整另行测量并在投递时补偿，见[投递原语对 STATUS_BREAKPOINT 的 PC 调整](#仿真指令故障向-windows-投递)。故障类异常带 TF 时，处理器看到的 EFlags.TF 由真机决定（本机 x64 保留、WoW64 清除），重放现场原样投递。

**TF**：进入 GUEST 前由承载线程从本次确定的 guest 现场写入 EFlags.TF，随 `NtContinue` 安装。配对关系为 **VEH 清除 / 转移入口安装**：NX VEH 先把完整原始 CONTEXT 保存到后端自有交接记录，再在改写 `ContextRecord` 时清除 EFlags.TF（见 [NX 交接](runtime.md#nx-交接)）；首次 NX 同样执行。样本原值保留在交接记录的固定 CPU 输入中，随 landing 导入，再次进入 GUEST 时按本次实际 NX 输入及已接受的样本现场修改安装。宿主域不使用单步。

**Dr0-Dr7**：样本经 SetThreadContext / NtSetContextThread 写入的调试组存于目标 Uc 的虚拟寄存器，Get 从同一处读回；不另存线程视图。后端安装 guest 现场时不含调试组，不把样本值装入硬件，仿真执行也不按 Dr0-Dr3 触发断点；NX 导入不覆盖这些虚拟调试寄存器。具体操作归[线程 handler](handlers/thread.md#控制流操作时序)。

未被用户 hook 消费的断点与单步异常，先交 Windows 和样本处理；最终未处理时按公开实例终结帧或 Windows 线程启动帧处理，见 [runtime 事件处理](runtime.md#事件处理)。

## 平台约束

x64 使用本架构的现场。WoW64 x86 的接管在执行 guest 前启用 DEP、关闭 ATL thunk 仿真。Windows 宿主还需保留 `IMAGE_DISPATCH_ENABLE | EXECUTE_DISPATCH_ENABLE`（`ProcessExecuteFlags` 的 0x30 位），使去 X 页或非映像内存中的 SEH 处理器仍能进入分派。

依据 Windows 11 26300 SysWOW64 ntdll 的 `RtlIsValidHandler` 实现，无 SafeSEH 表的映像若缺少相应执行标志，处理器会被判为非法，分派不会产生我方可接管的执行 AV；SafeSEH 表内的处理器按系统规则处理。因此，x86 宿主使用 `/NXCOMPAT:NO`，且不带 DEP creation policy 启动。后端初始化时调用一次 `SetProcessDEPPolicy(PROCESS_DEP_ENABLE | PROCESS_DEP_DISABLE_ATL_THUNK_EMULATION)`，不预查执行标志，也不修改系统分派器。

两种位数都要求承载进程未启用 CET 用户态影子栈。HOOK 由仿真调用进入、由真实 `ret` 返回，没有配对的硬件 call；通过系统 CONTEXT 安装 guest 续行时，也不会建立这类配对。

后端初始化通过 `GetProcessMitigationPolicy(ProcessUserShadowStackPolicy)` 读取 [PROCESS_MITIGATION_USER_SHADOW_STACK_POLICY](https://learn.microsoft.com/en-us/windows/win32/api/winnt/ns-winnt-process_mitigation_user_shadow_stack_policy)。若 `EnableUserShadowStack` 为 1，则沿内部致命边界终止。guest 的 mitigation 请求仍交给 Windows，见[进程](handlers/process.md)。

WoW64 x86 承载宿主不以 NX 兼容方式启动。`scripts/make-x86-host.ps1` 在同一 Python 目录生成清除 `IMAGE_DLLCHARACTERISTICS_NX_COMPAT` 的 `python-host.exe`，其余文件沿用原包。后端不检查宿主 PE 头与执行标志；DEP/NX 及 SEH 分派前提由宿主满足。`RtlIsValidHandler` 是 Windows 11 SysWOW64 ntdll 的内部非导出函数，由分派器在原生域调用；后端不 hook 或修改它。

Wine 11 以新 WoW64 承载 PE32，Windows 兼容异常分派由 Wine 完成。Windows 的 0x30 执行标志要求不作为 Wine 的数值前提；后端不读取或补造这些标志来拒绝样本，DEP/NX 实际失效按现有内部失败边界处理。

承载进程启用 CFG 时，Windows 回调进入从未以可执行保护建立的页会 fast-fail，我方去 X 的页须先按带 X 的保护建立再撤 X，规则见 [CFG 有效调用目标](handlers/memory.md#cfg-有效调用目标)。x64 CRT longjmp 在 CFG 进程中拒绝 Frame 为 0 的跳转缓冲区，Unicorn 的执行循环因此改用自有跳转实现，见 [x64 跳转缓冲区](runtime.md#x64-跳转缓冲区)。

Windows 11 26300 x64 / WoW64 的 CONTEXT 安装约束：CFG 进程中的 `NtContinue` 按当前 TEB 的 StackBase / StackLimit 校验 SP，WoW64 使用 TEB32；DeallocationStack 不参与该约束。SP 越过 StackLimit 下方一页时返回 `STATUS_INVALID_PARAMETER`。因此转移入口在安装 CONTEXT 前，使目标域的实际栈视图覆盖目标 SP；栈增长仍交 Windows。

HOST 捕获范围与 NT 安装窗口见 [common](common.md#现场安装与续行原语)；真实终结和 callback 入口保留 Windows 要求的 x86 SEH 链与 x64 unwind 信息。

### Wine 11 新 WoW64 的现场限制

Wine 11.0 原发行版的新 WoW64 现场处理存在两项机制缺口：WoW64 安装路径复制 legacy 浮点数据后未设置对应 XSAVE 有效位；异常桥从当前硬件现场建立分派帧，未从原始 `ctx32_ptr` 复制请求的 legacy 浮点组。前者使 XRSTOR 按初态恢复 x87，后者使异常帧取得分派过程改写的易失 XMM。修复由下节的 Wine 补丁承担。

### Wine 11 新 WoW64 现场修复

修复归 Wine，后端使用相同的系统 CONTEXT、NtContinue 与 NtRaiseException 接口。Wine 固定为 `wine-11.0`；源码与运行目录由 [隔离构建入口](../README.md#wine-隔离构建)管理，补丁为 [wine-wow64-context.patch](../patches/wine-wow64-context.patch)。

| Wine 修改点 | 输入、写入与消费者 |
|---|---|
| `dlls/ntdll/unix/signal_x86_64.c` 的 `set_thread_wow64_context` | EXTENDED_REGISTERS 写入 FXSAVE 后，将 syscall frame 的 `xstate.Mask` 置入 legacy x87/SSE 有效位；FLOATING_POINT 随后只覆盖 x87 数据并置 x87 位。两组同时请求时，x87 取 FLOAT、SSE 取 EXTENDED。有效位随该系统调用帧由 XRSTOR 消费，不增加后端状态；未请求组件保持原值 |
| `dlls/wow64/syscall.c` 的 `call_user_exception_dispatcher` | 有 `ctx32_ptr` 时，分派帧的请求 legacy 浮点组取原始输入；组复制复用 RtlCopyContext，FLOAT/EXTENDED 两种表示保持一致，同时请求时按相同的 FLOAT x87 / EXTENDED SSE 规则合并。扩展 XSTATE 继续沿原系统布局复制；没有 `ctx32_ptr` 的硬件异常继续使用系统取得的现场 |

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

机制依据：Wine 11.0 模块实现中，WoW64 EXTENDED 分支只复制 FXSAVE 数据并设置恢复标志，x64 分支另置 legacy 有效位；异常桥在取得当前线程现场后，只从 `ctx32_ptr` 取得扩展 XSTATE 来源。对应源码见 [Wine 安装实现](https://github.com/wine-mirror/wine/blob/wine-11.0/dlls/ntdll/unix/signal_x86_64.c)与 [WoW64 异常桥](https://github.com/wine-mirror/wine/blob/wine-11.0/dlls/wow64/syscall.c)。原生接口与后端状态所有权不因此改变。

FLOAT/EXTENDED 同时请求时，采用 Windows 11 22631 WoW64 系统原语的合并语义：x87 取 FLOAT，SSE 取 EXTENDED。未请求的易失 XMM 寄存器不构成 API 返回保证。

```c
/* PE32/CODE64；借用当前真实帧、CPU与输出，返回前均有效；无项目锁/非VEH。 */
void context_native_enter_replay(runtime_frame_t *frame, const runtime_cpu_state_t *cpu,
    uint64_t pages, runtime_memory_exception_t *exception);
intptr_t context_native_breakpoint_delta(void);
```
两种ABI的重放算法共用context_replay_cpu；该函数使用完整guest地址读指令、写槽和释放临时页，不把native64槽转换为HOST32指针。
