# 异常交接

本文定义仿真故障事实、Windows 记录转换与平台约束。Unicorn 补丁可见事实及接口归 runtime.h，现场安装内部声明归 runtime_int.h；投递与原生交接共用 [context_enter_guest_cpu](runtime/execution.md#转移入口)，最终未处理异常的返回与线程终止见 [runtime 事件处理](runtime/execution.md#事件处理)。

真实 Windows 调用中的异常交 Windows 和样本处理：不吸收、不改写异常码、不归入后端致命路径、不在宿主栈上搜索。只有当 Windows 将仍未处理的异常分派到公开实例栈底的[终结帧](runtime/execution.md#终结帧与返回边界)，并完成真实展开、到达异常完成落点后，后端才以 `UC_ERR_EXCEPTION` 将结果带回调用方。

WinUc 的仿真指令事件先遵循原 Unicorn hook 消费语义，未消费时同样投递 Windows；公开实例与内部线程根共用此路径。普通 Uc 保持原错误返回。后端仅认领由我方去 X 产生且满足[NX 归属条件](runtime/execution.md#nx-交接)的执行异常，以及精确探测异常。

普通异常搜索、继续、展开和终止由 Windows 完成。原始 VEH/VCH/SEH、过滤器和函数表不替换；guest 处理器取指经我方 NX，再由当前层的 Uc 执行。

GUEST 域内产生异常时，Windows 在实际样本栈上搜索与展开，不搜索 HOST 执行器的栈。当前层的 `host_context` 属于其活跃的 HOST 调用帧，不因 guest 展开而被丢弃。异常到达样本栈底后仍无人处理时，按该栈的来源处理：

| 样本栈 | 栈底 | 结果 |
|---|---|---|
| `UC_CTL_WIN_INIT` 建立的实例栈，Windows 实际搜索到初始 ABI 的终结帧 | [真实终结帧](runtime/execution.md#终结帧与返回边界) | Windows 分派到终结处理器后执行真实展开，异常完成落点使本层返回 `UC_ERR_EXCEPTION`；展开期间的分析停止保留现场，按 UC 停止语义返回；样本 UEF 不被调用 |
| 调用方把 SP 改到自己映射的内存 | 无终结帧 | Windows 按未处理异常结束进程 |
| Windows 线程栈（独立入口自建内部实例的线程） | Windows 线程启动帧 | 启动帧调用 UEF，未处理时 Windows 结束进程，与原生一致 |

PE32 WoW64 的初始终结帧属于 x86 SEH；guest 切入 AMD64 后，异常按当时真实 AMD64 帧与函数表处理。x86 SEH 不替代 AMD64 展开链，far-return 的地址与 CS 不被后端改写成另一个公开帧。没有对应真实终结帧的未处理 AMD64 异常沿 Windows 终止，不以访存错误或 `UC_ERR_EXCEPTION` 提前返回；guest 的真实 AMD64 VEH/SEH 可以按系统规则处理并继续。

RaiseException、NtRaiseException、NtContinue、RtlRestoreContext、RtlUnwind 和 RtlUnwindEx 沿原调用帧进入 Windows。真实终结帧及 callback 边界保留 x86 SEH 链和 x64 展开信息，让 Windows 执行 finally 并到达实际返回目标；分别见 [runtime 返回边界](runtime/execution.md#终结帧与返回边界)及 [runtime 停止](runtime/threads.md#执行边界)。

[实例关闭](runtime/execution.md#实例关闭)的 AMD64 返回槽访问和虚拟展开发生在原线程的 GUEST 关闭入口。原生交接和异常投递只记录关闭所需的原始入场数据，不预先执行该步骤。关闭入口直接进行系统展开所需的访问，不把这类 guest 数据访问失败转换为 HOST 必需拷贝的后端致命错误。guest 破坏的现场、栈和展开数据不由后端修复。关闭中实际发生的异常也沿上述 GUEST 分派流程处理。

异常平台分支统一只读 [common 第 3 步](common/lifecycle.md#windowswine-平台事实) 发布的 g_platform_wine；runtime_exception_init 仅承担既有异常测量，不重复识别 Wine。

## 阅读导航

| 主题 | 章节 |
|---|---|
| 异常归属、公开返回及线程终止 | [本文开头的执行边界](#异常交接) |
| 仿真故障退出、记录与系统分派 | [向 Windows 投递](#仿真指令故障向-windows-投递) |
| 真实访存结果 | [栈增长](#栈增长与栈溢出)、[PAGE_GUARD](#一次性-page_guard)、[访问违例](#访问违例) |
| 指令故障事实与 PC | [非访存故障](#非访存故障)、[断点与单步](#断点与单步) |
| 宿主要求及 Wine 适配 | [平台约束](#平台约束) |

## 仿真指令故障向 Windows 投递

CPU 指令事件先调用原用户 hook。事件得到处理后按原 Unicorn 语义继续；未消费时，公开实例与内部线程根均投递 Windows。下图表示普通异常的首次机会投递；fast-fail 使用同一交接入口，但以第二次机会输入跳过用户首轮处理。普通与原子接管访存先交给无效内存 hook，修复后重试；未处理时沿同一投递边界处理，见[真实地址访存模型](runtime/memory.md#真实地址访存模型)。

```mermaid
sequenceDiagram
    participant U as 内层 CPU
    participant E as Windows 后端
    participant W as Windows 异常分派
    U-->>E: hook 未消费，写入实际访存异常或 CPU 原始信息，完全退出
    E->>E: CPU 故障事实转换记录；访存补故障指令地址，组成 EXCEPTION_RECORD
    E->>E: 在交接帧建立故障 CONTEXT，捕获本层 HOST 续行并安装样本 TEB 字段
    E->>W: 在来源 SP 上直接调用 NtRaiseException(record, guest_context, TRUE)
    W->>W: 内核读取记录与现场，在样本栈建立分派副本供后续处理
    W->>E: 原处理器取指命中我方 NX
    E->>U: landing 恢复 host_env 与 host_context，导入现场并执行样本处理器
    U->>W: 处理器返回时原生交接：context_enter_guest 不带记录，NtContinue 安装后继续 Windows 分派
    W->>W: 样本处理器选择继续执行，恢复分派帧中的 guest 现场
    W->>E: 恢复取指命中我方 NX
    E->>U: landing 经 NtContinue 恢复 HOST，回到同层 C 续行
```

`runtime_execute` 在当前 HOST 调用帧上读取实例保存的故障事实，并取得同一 Uc 的完整 CPU 输入。普通访存故障的 PC 为故障指令，SP 为实际样本栈。`context_enter_guest_cpu` 按 CPU 的实际 CS 选择 Windows ABI，在本次真实交接帧上组成对应的 EXCEPTION_RECORD 和系统 CONTEXT。调用方拥有本次存储，安装窗口按 [common](common/context.md#现场安装与续行原语)执行。

Windows 11 26300 x64 / WoW64 与 Wine 11 新 WoW64 在目标 guest 栈建立分派副本，后续处理器与续行消费系统副本，原调用帧缓冲可复用。Wine 的浮点现场修复见[下文](#wine-11-新-wow64-现场修复)。

**投递原语对 `STATUS_BREAKPOINT` 的 PC 调整**：Windows 11 26300 x64 的 `NtRaiseException` 对 `STATUS_BREAKPOINT` 将分派 PC 减 1，WoW64 x86 保留输入 PC，`ExceptionAddress` 均不变。后端在初始化时测出当前承载环境的调整量，投递时补偿，使样本处理器取得故障事实定义的原生提交 PC；Wine 使用同一测量，不按位数硬编码：

| 项 | 契约 |
|---|---|
| 测量 | `runtime_exception_init` 在后端初始化的实际 HOST 调用帧上建立 SEH scope，经汇编桩 `context_trap_raise` 以私有入口 `NtRaiseException` 投递一次 `STATUS_BREAKPOINT`：现场 PC 为续行标号、SP 为桩入口 SP；帧过滤器只认领异常码为断点且 `ExceptionAddress` 等于该标号的这次投递，记 `raise_breakpoint_delta = ContextRecord PC - 标号`，再把 PC 改回标号、返回寄存器置 0，返回 `EXCEPTION_CONTINUE_EXECUTION`，桩正常返回调用方。本机预期 x64 为 -1、WoW64 x86 为 0；Wine 由同一测量取得 |
| 状态 | `raise_breakpoint_delta`：exception.c 持有宿主 ABI 实测值；PE32 中 AMD64 的实测值由 context_native_init 通过原生测量桩取得，并由 context_carrier.c 持有。两者均为初始化写一次、进程期只读；runtime_exception_convert 按实际 CS 选择对应的读取接口 |
| 补偿 | `runtime_exception_convert` 在异常码为 `STATUS_BREAKPOINT` 时把安装现场的 PC 改为 `提交 PC - raise_breakpoint_delta`，使分派帧中的 PC 等于原生提交 PC；记录本身（`ExceptionAddress`、参数）不变 |
| 范围 | 只作用于后端投递（仿真产生的 `CC`、`CD 03` 等）；样本自行调用 RaiseException / NtRaiseException 沿通用原生路径，保持 Windows 原语义，不补偿 |

测量不注册临时 VEH，也不改变已有宿主处理器顺序。初始化此时尚未运行样本；调试器和已有进程 VEH 仍先于帧 SEH 执行，后端不建立优先级维护或抢先消费后的补救协议。顺序依据 [Vectored Exception Handling](https://learn.microsoft.com/en-us/windows/win32/debug/vectored-exception-handling)，帧过滤与继续执行依据 [try-except](https://learn.microsoft.com/en-us/cpp/cpp/try-except-statement)。

x64 测量调用函数保留真实展开信息，提交 PC 与系统调整后的 PC−1 分别位于两个独立的 `ret` 叶落点，均使用捕获的入口 SP；不把调用函数的栈分配展开规则应用到叶落点。x86 使用初始化 HOST 帧的真实 FS 异常链。叶函数按栈顶返回地址继续搜索的依据见 [x64 异常处理](https://learn.microsoft.com/en-us/cpp/build/exception-handling-x64)。

正式交接中的 `NtRaiseException` 一旦实际返回，后端以 `operation=context_install` 在已建立的 `runtime-fault.log` 记录一次原始状态后终止。初始化断点测量的返回状态则由 `runtime_exception_init` 消费，非零时以 `operation=NtRaiseException` 记录并终止；最小通道失败沿 [common](common/failure.md#致命终止) 直接终止。

VEH 不因异常由后端投递就认领它。本次投递继续沿 Windows 搜索。VEH 只处理已确认的我方 NX，以及 `ExceptionAddress` 与本线程在途 GUEST 探测访问指令完全相同的异常。这两类之外的异常继续搜索，不得仅凭 PC 所属模块、栈或原生域标记一概吸收。

样本在投递前以 First=1 注册的 VEH 会排在我方 NX VEH 之前。AddVectoredExceptionHandler HOOK 在原调用成功且 First 非零时，把我方 VEH 重新置首（见 [NX 交接](runtime/execution.md#nx-交接)），使后续我方 NX 和精确探测先由后端处理；其余异常继续交给 Windows 搜索。

处理器选择“继续执行”时，Windows 恢复分派帧中的 guest 现场，包含处理器的修改；其余搜索、展开或未处理终止沿 Windows 原流程执行。

## 栈增长与栈溢出

默认样本栈由 `RtlCreateUserStack` 建立，内部线程根则使用其原有 Windows 线程栈。进入 GUEST 时，后端随样本环境切换 `stack_base` / `stack_limit`，栈增长由 Windows 经 guard 页完成。仿真在 HOST 域运行，此时真实 TEB 保存宿主值，内核不会为样本栈增长（见[环境切换](runtime/execution.md#环境切换)）。因此，仿真访问触及 guard 页时，emu 通过 [GUEST 探测](runtime/memory.md#真实地址访存模型)，在样本 TEB 值下实际访问一次，由 Windows 完成增长。

增长成功属于 Windows 正常行为，后端不将它作为样本 guard 违例处理，也不记录为干预。探测完成边界取得的即时 `sample` 已包含 Windows 更新后的栈界限。

当 guest SP 不在样本栈视图内时，例如指向调用方映射的内存或样本自建的栈，GUEST 期间的栈界限按[栈视图](runtime/execution.md#栈视图)取 SP 所在的同属性区间。该区间下方的 guard 页不构成栈增长，触碰时按[一次性 PAGE_GUARD](#一次性-page_guard)投递，与原生切栈后的行为一致。

栈增长失败时，按**本次 guest 故障指令的现场**构造并投递样本可见的 `STATUS_STACK_OVERFLOW`（`0xC00000FD`），`ExceptionAddress` 为该故障指令，提交的 CONTEXT 保留本次故障 PC 与样本栈现场；不得使用后端访存辅助代码的 PC/SP。投递在样本环境与样本栈上交 Windows 分派，不进入宿主栈搜索，也不被后端当作内部失败。原生路径的同类异常保留 Windows 原记录与现场。

`STATUS_STACK_OVERFLOW` 不借用 AV 的参数布局。无效内存 hook 的访问分类使用本次实际请求地址，记录仍保留 Windows 提供的参数数与内容；不从不存在的第二项读取地址，也不补造 AV 参数。

Wine 11.0 的 `RtlCreateUserStack` 在分配基址上方一页设置 guard，并提交其上整个栈区；不能据此承诺 Windows 式的逐步提交增长。`SetThreadStackGuarantee` 更新 `GuaranteedStackBytes`，但不移动该 guard。

机制依据见 [Wine 栈建立](https://github.com/wine-mirror/wine/blob/wine-11.0/dlls/ntdll/thread.c#L310)及 [Wine 栈保证](https://github.com/wine-mirror/wine/blob/wine-11.0/dlls/kernelbase/thread.c#L585)。

Wine 11.0 x64 在溢出后的真实展开中调用受管处理器时，NX 交接仍需要系统建立异常帧；剩余栈不足时，Wine 的 `virtual_setup_exception` 输出其栈溢出错误并直接 `abort_thread(1)`，后端无法保证返回 `UC_ERR_EXCEPTION` 或写入自身致命日志。

后端不移动系统 guard、不另分配异常栈，也不替代系统展开。此失败边界依据 [Wine 异常帧建立](https://github.com/wine-mirror/wine/blob/wine-11.0/dlls/ntdll/unix/virtual.c#L4251)。

## 一次性 PAGE_GUARD

除 Windows 正常栈增长外，guest 实际取指、读或写触及样本 `PAGE_GUARD` 页时，投递独立的 `STATUS_GUARD_PAGE_VIOLATION`（`0x80000001`），不得称为 AV 或使用 AV 异常码。记录的 `ExceptionAddress` 与提交的 CONTEXT PC 均为本次故障指令；`NumberParameters = 2`，`ExceptionInformation[0]` 为本次访问类型（0 读、1 写、8 取指），`ExceptionInformation[1]` 为实际触发 guard 的访问地址，跨页时为本次触及 guard 页的页边界地址。

GUEST 探测的实际访问先触发 Windows 消费该页的一次性 guard；探测异常由我方 VEH 按精确身份认领，样本处理器看不到它。此时该页的 `PAGE_GUARD` 已清除。后端随后在样本环境中，以本次 guest 指令现场投递上述记录，再由样本处理器处理。后端不在投递后再次清除 guard，也不为查询或日志提前消费它。

样本处理器选择继续执行且未改 PC 时，执行方重试同一指令，按清除 guard 后的实际页保护访问。原生路径保留 Windows 生成的 guard 记录及清除时序。此类异常不经过我方 NX 归属判定，也不进入宿主栈搜索。

## 访问违例

本次实际 guest 读、写或取指发生不可访问故障时，emu 按下表构造样本可见的 AV。是否不可访问，由 [GUEST 探测](runtime/memory.md#真实地址访存模型)的实际访问结果判定。页状态查询失败的页同样经过探测，不另报一次查询故障，也不走后端致命路径。emu 提交本次现场，env 在样本环境中投递。guard 与栈增长分别按前两节处理，不合并为 AV。

| 字段 | 本次故障的取值 |
|---|---|
| `ExceptionCode` | `STATUS_ACCESS_VIOLATION`（`0xC0000005`） |
| `ExceptionAddress` | 取指故障为该指令 PC，读写故障为故障指令 |
| `NumberParameters` | 2 |
| `ExceptionInformation[0]` | 0 读、1 写、8 取指 |
| `ExceptionInformation[1]` | 首个不可访问地址；跨页访问在后续页失败时，为实际跨到的那个页边界地址 |

上述字段由 emu 从实际故障写入 `runtime_instance_t.exception`。`runtime_execute` 的故障出口取得本次 CPU，并将故障事实交给 `context_enter_guest_cpu`，再按实际 ABI 组成系统记录和 CONTEXT。提交的 CONTEXT PC 保留故障指令；跨页访问中已完成片段的效果与故障地址按 Unicorn 实际访问行为，不使用后端读取指令的位置。

表中两项参数只定义 AV。GUEST 探测产生其它异常时，普通与原子路径共用 [runtime 的异常结果](runtime/memory.md#真实地址访存模型)，保留真实异常码、`NumberParameters` 与全部有效参数，不按 AV 改写成两项；`runtime_execute` 只补 guest 故障指令地址。

依据为 [EXCEPTION_RECORD](https://learn.microsoft.com/en-us/windows/win32/api/winnt/ns-winnt-exception_record)：参数容量为 15，`EXCEPTION_IN_PAGE_ERROR` 另有第三项底层 NTSTATUS。

## 非访存故障

仿真执行产生的非访存故障按本机同一条指令在相同现场原生执行时 Windows 产生的异常记录投递：异常码、`ExceptionAddress`、参数及提交 PC 以该原生记录为准，后端不另建与原生不同的映射。整数溢出（`into`）、未屏蔽 x87/SSE 浮点异常及[断点与单步](#断点与单步)中其余 `int n` 均按此原则，本文不逐项固定数值。下列为属于故障类的常见项：

| 故障 | 异常码 | 继续执行且未改 PC 时 |
|---|---|---|
| 整数除零 | `STATUS_INTEGER_DIVIDE_BY_ZERO`（`0xC0000094`） | 重试同一指令 |
| 非法指令 | `STATUS_ILLEGAL_INSTRUCTION`（`0xC000001D`） | 重试同一指令 |
| 特权指令 | `STATUS_PRIVILEGED_INSTRUCTION`（`0xC0000096`） | 重试同一指令 |

Windows 用户态的特权指令（如 `HLT`、`CLI`、`STI`、读写控制寄存器）同样按上表投递。原 Unicorn 以 CPL 0 执行，`HLT` 不产生故障，而是结束仿真并返回 `UC_ERR_OK`；Unicorn 2.1.4 的 `target/i386/translate.c` 对 0xF4 仅在 CPL 非 0 时产生 #GP。

因此，接管实例按 Windows 用户态以 CPL 3 执行 guest：`UC_CTL_WIN_INIT` 和实际入口建立内部实例时，在 Unicorn 内部把 CPU 状态 `hflags` 的 CPL 位（`HF_CPL_MASK`）置为 3。

Unicorn 没有设置 CPL 的公开接口。x64 模式下，写 `UC_X86_REG_CS` / `SS` 只改选择子，不重算 CPL（`target/i386/unicorn.c`）；x86 32 位模式下，写 `SS` 会经 `cpu_x86_load_seg` 按描述符 DPL 重算 CPL（`cpu.h` 的 `cpu_x86_load_seg_cache`）。普通 Uc 保持这些原语义。接管实例写入 CS/SS 时按真实平台段描述符加载段缓存，CPU 的 CPL 仍按 Windows 用户态接管契约维持为 3。

CPL 3 下，翻译器对 `HLT` 及 IOPL 不足的 `CLI` / `STI` 等生成 `EXCP0D_GPF`（`target/i386/translate.c`），按上表以 `STATUS_PRIVILEGED_INSTRUCTION` 投递。访存的 `cpu_mmu_index` 随之取用户索引；Unicorn 未开启分页时，这不改变访存权限判定。

I/O 指令（`in` / `out` / `ins` / `outs`）同理。原 Unicorn 的 `gen_check_io`（`target/i386/translate.c`）直接返回，因此在任何 CPL 下都会执行指令并回调 `UC_HOOK_INSN`；集成补丁只在接管实例上恢复 QEMU 原有检查，原实例不变。

CPL 3 且 IOPL 小于 3 时，检查会读取 TSS 的 I/O 位图。由于 Unicorn 的 TR 无效，`helper_check_io` 按 `GETPC` 恢复现场并抛出 `EXCP0D_GPF`，故障事实注明特权原因，再经[记录转换](#cpu-故障事实与记录转换)投递 Windows。该检查先于 IN/OUT hook，与真机先判权限、后访问端口的次序一致。

### CPU 故障事实与记录转换

后端不复制或原生重执行 guest 指令。Unicorn 在真实故障生产处记录必要原因；hook 未消费时，将同一份事实交给 runtime，完全退出内层后转换并投递。事实只在该实例本次异常退出期间有效，由下一次异常覆盖，不建立线程期 CONTEXT 镜像或临时可执行槽。

```c
typedef enum runtime_exception_cause {
    RUNTIME_EXCEPTION_ARCHITECTURAL,
    RUNTIME_EXCEPTION_DIVIDE_OVERFLOW,
    RUNTIME_EXCEPTION_PRIVILEGED,
    RUNTIME_EXCEPTION_MEMORY,
} runtime_exception_cause_t;
typedef struct runtime_exception_facts {
    uint64_t pc, next_pc;
    int vector, error_code;
    bool software_interrupt;
    runtime_exception_cause_t cause;
    uint32_t simd_cause;
} runtime_exception_facts_t;
/* 当前活动 Uc、无项目锁、非 VEH；复制本次事实并请求退出。
 * pc 为故障指令，next_pc 为软件中断续行；TF trap 的 pc 已是提交后的下一指令。
 * x86 INT 2Eh 保留现有平台服务路由。 */
void runtime_cpu_exception(uc_engine *uc, const runtime_exception_facts_t *facts);
```

`raise_interrupt2` 的每次出口完整写入原因和 SIMD 信息；普通出口显式写 ARCHITECTURAL / 0，不借用上次异常的状态。除法 helper 的非零商溢出分支写 DIVIDE_OVERFLOW；CPL/IOPL 拒绝点写 PRIVILEGED；对齐与地址故障写 MEMORY。

SIMD 的 `simd_cause` 为本次操作未屏蔽的异常原因，不能从含历史 sticky 位的最终 MXCSR 猜测；MXCSR 同时保留本次计算产生的 sticky 位，不因溢出或下溢未屏蔽而删除 precision 位。依据为 Windows 11 22631 与 Wine 11.0 两 ABI 的实际 SSE 溢出观察。x87 延迟异常消费 CPU 已保存的控制字、状态字与错误指令位置。

记录转换保留 fault、trap 与软件中断的 PC 区别。普通故障设置 Windows 用户现场所需 RF；TF trap 清 TF。x64 与 WoW64 的 flags 及断点投递补偿分别按所属 ABI 处理。断点、断言、整数除零/溢出、特权、段/对齐、x87 与 SIMD 使用本次生产事实；不读 guest 指令重新译码，不重放写入、原子或其它副作用。

Windows 记录形式的依据为 Windows 11 22631 原生 x64 / WoW64 的实际异常分派观察，以及 Wine 11.0 的 `dlls/ntdll/unix/signal_x86_64.c`、`signal_i386.c` 对异常向量的转换。记录参数和现场格式见 [EXCEPTION_RECORD](https://learn.microsoft.com/en-us/windows/win32/api/winnt/ns-winnt-exception_record)。

```c
/* PE32/CODE64；借用当前真实帧、CPU与输出，返回前均有效；无项目锁/非VEH。 */
intptr_t context_native_breakpoint_delta(void);
```

两种 ABI 共用 runtime_exception_convert 消费同一故障事实；安装记录仍由各自真实 Windows ABI 完成。转换不读取指令、不取得可执行槽。fast-fail 使用现有 NtRaiseException 的第二次分派输入，不进入用户首轮处理。

Wine 11.0 的实际分派差异由 exception 模块在初始化时识别提供者后处理：非零整数商溢出沿 Wine 的除零码；x87 记录不带额外参数；INT 2C / INT 2D 保存 RF；x86 INTO 的记录地址取下一 PC。数据依据 Windows 11 22631 与 Wine 11.0 两种 ABI 的实际系统模块观察，不用最终 sticky 位或宿主指令重执行推断。

## 断点与单步

断点、软件中断与单步由[CPU 故障事实](#cpu-故障事实与记录转换)转换。`CC` / `CD 03` 的提交 PC 取下一 PC 减一；TF trap 消费已提交的下一 PC。软件中断保留中断号与续行，区分断言、debug service、fast-fail 及现有平台服务，不统一伪造成可继续的异常。

接管实例的 `F1`（ICEBP）独立产生非软件 `#DB`，提交 PC 为下一字节；`CD 01` 保留软件中断事实，按保护故障生成 AV。依据为 Windows 11 22631 原生 x64 与 WoW64 的实际观察：前者为零参数 `STATUS_SINGLE_STEP`，后者为读 AV、地址参数全一，PC 停在 `CD`。普通 Uc 保留原 `WANT_ICEBP` 与内部 debug 退出语义。

本平台既有系统调用门（x86 `int 2eh`），走 [syscall](syscall.md#syscall) 门路径。投递原语对 `STATUS_BREAKPOINT` 的 PC 调整另行测量并在投递时补偿，见[投递原语对 STATUS_BREAKPOINT 的 PC 调整](#仿真指令故障向-windows-投递)。故障类异常带 TF 时，处理器看到的 EFlags.TF 由真机决定（本机 x64 保留、WoW64 清除），转换后的现场按所属 ABI 投递。

**TF**：进入 GUEST 前由承载线程从本次确定的 guest 现场写入 EFlags.TF，随 `NtContinue` 安装。配对关系为 **VEH 清除 / 转移入口安装**：NX VEH 先把原始 CONTEXT 中受支持的现场转换到后端交接记录 `runtime_nx_input_t.cpu`，再在改写 `ContextRecord` 时清除 EFlags.TF（见 [NX 交接](runtime/execution.md#nx-交接)）；首次 NX 同样执行。

样本原值保留在交接记录的固定 CPU 输入中，随 landing 导入，再次进入 GUEST 时按本次实际 NX 输入及已接受的样本现场修改安装。宿主域不使用单步。

**Dr0-Dr7**：样本经 SetThreadContext / NtSetContextThread 写入的调试组存于目标 Uc 的虚拟寄存器，Get 从同一处读回；不另存线程视图。后端安装 guest 现场时不含调试组，不把样本值装入硬件，仿真执行也不按 Dr0-Dr3 触发断点；NX 导入不覆盖这些虚拟调试寄存器。具体操作归[线程 handler](handlers/thread.md#控制流操作时序)。

未被用户 hook 消费的断点与单步异常，先交 Windows 和样本处理；最终未处理时按公开实例终结帧或 Windows 线程启动帧处理，见 [runtime 事件处理](runtime/execution.md#事件处理)。

## 平台约束

x64 使用本架构的现场。WoW64 x86 的接管在执行 guest 前启用 DEP、关闭 ATL thunk 仿真。Windows 宿主还需保留 `IMAGE_DISPATCH_ENABLE | EXECUTE_DISPATCH_ENABLE`（`ProcessExecuteFlags` 的 0x30 位），使去 X 页或非映像内存中的 SEH 处理器仍能进入分派。

依据 Windows 11 26300 SysWOW64 ntdll 的 `RtlIsValidHandler` 实现，无 SafeSEH 表的映像若缺少相应执行标志，处理器会被判为非法，分派不会产生我方可接管的执行 AV；SafeSEH 表内的处理器按系统规则处理。因此，x86 宿主使用 `/NXCOMPAT:NO`，且不带 DEP creation policy 启动。

后端初始化时调用一次 `SetProcessDEPPolicy(PROCESS_DEP_ENABLE | PROCESS_DEP_DISABLE_ATL_THUNK_EMULATION)`，不预查执行标志，也不修改系统分派器。

两种位数都要求承载进程未启用 CET 用户态影子栈。HOOK 由仿真调用进入、由真实 `ret` 返回，没有配对的硬件 call；通过系统 CONTEXT 安装 guest 续行时，也不会建立这类配对。

后端初始化通过 `GetProcessMitigationPolicy(ProcessUserShadowStackPolicy)` 读取 [PROCESS_MITIGATION_USER_SHADOW_STACK_POLICY](https://learn.microsoft.com/en-us/windows/win32/api/winnt/ns-winnt-process_mitigation_user_shadow_stack_policy)。

若 `EnableUserShadowStack` 为 1，则沿内部致命边界终止。guest 的 mitigation 请求仍交给 Windows，见[进程](handlers/process.md)。

WoW64 x86 承载宿主不以 NX 兼容方式启动。`scripts/make-x86-host.ps1` 在同一 Python 目录生成清除 `IMAGE_DLLCHARACTERISTICS_NX_COMPAT` 的 `python-host.exe`，其余文件沿用原包。后端不检查宿主 PE 头与执行标志；DEP/NX 及 SEH 分派前提由宿主满足。`RtlIsValidHandler` 是 Windows 11 SysWOW64 ntdll 的内部非导出函数，由分派器在原生域调用；后端不 hook 或修改它。

Wine 11 以新 WoW64 承载 PE32，Windows 兼容异常分派由 Wine 完成。Windows 的 0x30 执行标志要求不作为 Wine 的数值前提；后端不读取或补造这些标志来拒绝样本，DEP/NX 实际失效按现有内部失败边界处理。

承载进程启用 CFG 时，Windows 回调进入从未以可执行保护建立的页会 fast-fail，我方去 X 的页须先按带 X 的保护建立再撤 X，规则见 [CFG 有效调用目标](handlers/memory/protection-query.md#cfg-有效调用目标)。x64 CRT longjmp 在 CFG 进程中拒绝 Frame 为 0 的跳转缓冲区，Unicorn 的执行循环因此改用自有跳转实现，见 [x64 跳转缓冲区](runtime/translation.md#x64-跳转缓冲区)。

Windows 11 26300 x64 / WoW64 的 CONTEXT 安装约束：CFG 进程中的 `NtContinue` 按当前 TEB 的 StackBase / StackLimit 校验 SP，WoW64 使用 TEB32；DeallocationStack 不参与该约束。SP 越过 StackLimit 下方一页时返回 `STATUS_INVALID_PARAMETER`。因此转移入口在安装 CONTEXT 前，使目标域的实际栈视图覆盖目标 SP；栈增长仍交 Windows。

HOST 捕获范围与 NT 安装窗口见 [common](common/context.md#现场安装与续行原语)；真实终结和 callback 入口保留 Windows 要求的 x86 SEH 链与 x64 unwind 信息。

### Wine 11 新 WoW64 的现场限制

Wine 11.0 原发行版的新 WoW64 现场处理存在两项机制缺口：WoW64 安装路径复制 legacy 浮点数据后未设置对应 XSAVE 有效位；异常桥从当前硬件现场建立分派帧，未从原始 `ctx32_ptr` 复制请求的 legacy 浮点组。前者使 XRSTOR 按初态恢复 x87，后者使异常帧取得分派过程改写的易失 XMM。修复由下节的 Wine 补丁承担。

### Wine 11 新 WoW64 现场修复

修复归 Wine，后端使用相同的系统 CONTEXT、NtContinue 与 NtRaiseException 接口。缺陷最初观察于 `wine-11.0`，当前源码固定版本见 Wine 指南；源码与运行目录由 [Wine 构建与部署](guide/wine.md#构建隔离-wine)管理，补丁为 [wine-wow64-context.patch](../patches/wine-wow64-context.patch)。

| Wine 修改点 | 输入、写入与消费者 |
|---|---|
| `dlls/ntdll/unix/signal_x86_64.c` 的 `call_user_exception_dispatcher` | 给用户处理器的异常栈保留原 CONTEXT（含 TF）；重定向至 KiUserExceptionDispatcher 后，仅清实际分派执行现场的 TF、DF、AC，与同文件硬件异常运输路径一致，避免调试 ntdll 自身的分派指令 |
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

### Wine 11 AMD64 展开栈槽读取

Wine 11.0 的 AMD64 `RtlVirtualUnwind2` 在 `UWOP_PUSH_NONVOL` 恢复寄存器前，用 `NtQueryVirtualMemory(MemoryBasicInformation)` 判定该栈槽的 8 字节是否处于已提交、可读且无 guard 的内存。

可读时沿原实现读取并推进工作 RSP。查询失败或地址不可读时返回 `STATUS_ACCESS_VIOLATION`，本次搜索不消费该帧的展开输出。AMD64 搜索入口将这个 PE 虚拟展开结果作为 `STATUS_UNHANDLED_EXCEPTION` 返回，`dispatch_exception` 用原异常记录和分派现场调用 `NtRaiseException(..., FALSE)`。同一读取发生在真实展开时，错误沿 `RtlUnwindEx` 原有失败路径交付。

故障依据为 Wine 11.0 AMD64 `ntdll.dll` 的 RVA `0x38ae4`，对应 `UWOP_PUSH_NONVOL` 从工作 RSP 取值时反复触发的读访问违例。补丁见 [wine-amd64-unwind.patch](../patches/wine-amd64-unwind.patch)。
