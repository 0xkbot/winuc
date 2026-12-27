# init：接管构造、启动与整体关闭

init 通过 `loader_init` 接管原 Uc，完成一次性后端初始化和实例构造，再由 `loader_run` 准备 GUEST 启动帧，由 `loader_close` 编排关闭。 [映像装载与身份恢复](image.md)

## 用途

构造交付环境和映像。目标自身的入口、初始 TLS callback 与 DllMain 由后续执行调用。普通依赖 DLL 的初始化随 Windows 装载进行。

| 接入条件 | 行为 |
|---|---|
| Windows/Wine Windows Python，`UC_ARCH_X86` | 原 `uc_open` 后经 `UC_CTL_WIN_INIT` 接管同一对象，mode 与解释器位数一致 |
| 其它宿主或架构 | 原 UC 路径。宿主由实际 Python 环境决定 |
| 导出边界 | 使用原 `uc_open`、`uc_ctl`、`uc_close`。 [Python 接口](../../python.md) |

## C 控制接口

```c
/* loader_init 成功才填写；未装载映像时各项均为 0。 */
typedef struct uc_win_info {
    uint64_t image_base;    /* Windows 返回的实际基址，后续 RVA 以此为准。 */
    uint64_t entry;         /* PE 入口或 raw 基址的 VA；PE 无入口为 0。 */
    uint64_t tls_callbacks; /* 映像内初始 TLS callback 数组的 VA，Python 构造时复制为元组；
                            * 不长期借用数组，RUN 和真实通知仍读取样本当前数组。 */
} uc_win_info;
/* uc_open 后、首次 CPU 操作前、本线程、无锁/非 VEH。
 * 参数依次为 const wchar_t *、uint64_t、uc_win_info *。 */
uc_ctl(uc, UC_CTL_READ_WRITE(UC_CTL_WIN_INIT, 3), path, base, &info);
/* 可追加 const wchar_t *const * 和 size_t。
 * 借用 count 条 DLL 名或完整 Win32 路径，装载目标前复制。 */
uc_ctl(uc, UC_CTL_READ_WRITE(UC_CTL_WIN_INIT, 5), path, base, &info, modules, count);
/* 本线程、无锁/非 VEH；参数依次为 uint64_t、const uint64_t *、size_t、int、
 * uint64_t、uint64_t、int *；args 借用 count 个 uint64_t 参数槽。 */
uc_ctl(uc, UC_CTL_READ_WRITE(UC_CTL_WIN_RUN, 7),
       entry, args, count, init, until, timeout, &completed);
/* 接管实例的脚本分配，参数依次为 uint64_t *、uint64_t、uint32_t。
 * base 传入首选 VA，成功时写回实际 VA。该入口由 runtime memory 执行。 */
uc_ctl(uc, UC_CTL_READ_WRITE(UC_CTL_WIN_ALLOC, 3), &base, size, perms);
```

| RUN 实际结果 | C 调用方可消费的结果 |
|---|---|
| 目标或初始化正常完成，且工作线程等待结束 | `completed=1`，从 CPU 或内存读取目标结果 |
| 到达停止地址、目标执行超时或 `emu_stop` | `completed=0`，保留 CPU 与在途帧，可从当前 PC 继续 |
| 工作线程等待超时 | `completed=0`，设置 `UC_QUERY_TIMEOUT` 对应状态，保留目标的实际返回现场 |
| 自动准备参数的 DLL PE 入口返回 FALSE | `UC_ERR_MAP` |
| 系统未处理回调交回有效的 HOST 续行 | `UC_ERR_EXCEPTION`。实际终止沿 Windows 原流程 |
| 控制接口或接口自身失败 | 原 `uc_err` |

样本异常的投递与通知、Python 返回值和 hook 异常沿各自接口。 [异常契约](../L2-runtime/exception.md#未处理异常通知) · [Python RUN](../../python.md#run) · [Python hook](../../python.md#用户-hooks)

## 接管构造

绑定按 Python 构造契约提交 DLL 名单和预设 CPU 型号。静态导入需要 GUEST 调用时，在同一 Uc 上初始化 CPU。 [Python 构造](../../python.md#构造) · [模块通知与名单](../L2-runtime/api.md#系统装载通知)

```mermaid
flowchart TD
    INIT[UC_CTL_WIN_INIT] --> ONCE[InitOnceExecuteOnce：进程期初始化与通知注册]
    ONCE --> RESOURCE["runtime_thread_register：实例与线程资源"]
    RESOURCE --> MONITOR[复制 DLL 监控名单]
    MONITOR --> PATH{path 是否为空}
    PATH -->|是| DONE[只准备实例]
    PATH -->|否| LOAD[loader_image_init]
    LOAD -->|成功| INFO[交付 info，返回同一 Uc]
    RESOURCE -->|失败：UC_ERR_NOMEM| ERROR[构造不交付 Python 对象<br/>已取得实例沿公开关闭路径回收]
    LOAD -->|装载或依赖执行失败| ERROR
```

```c
/* uc_open 后、首次 CPU 操作前，在当前线程 HOST 中调用；不持项目锁，不在 VEH 中。
 * path == NULL 只准备实例，否则按文件内容选择 PE/raw；base 为 0 由 Windows 选址，
 * 非零只请求首选地址，info.image_base 始终给出实际地址。
 * modules 借用 module_count 个 DLL 名或完整路径，装载目标前复制。
 * 目标自身的初始入口由后续执行接口调用。依赖初始化交 Windows，可以等待实际返回。
 * 设置 CPU 型号须在首次 CPU 操作之前。成功才填写 info。
 * 进程期初始化致命失败沿 common 终止，不经 INIT 返回。 */
uc_err loader_init(uc_engine * uc, const wchar_t * path,
    uint64_t base, uc_win_info * info, const wchar_t *const *modules, size_t module_count);
```

## 后端生命周期

一个进程服务一个样本。Windows 在进程退出时回收后端的进程期资源，调用方通过 `uc_close` 释放实例资源，线程资源按 runtime 的线程期限回收。接管实例与后端内部实例进入 Windows 后端。 [线程登记与回收](../L2-runtime/thread.md#线程登记与回收)

### 进程期初始化入口

```c
/* 承载模块唯一的 InitOnce，供 loader_init 在取得实例资源前完成后端初始化。 */
static INIT_ONCE loader_once = INIT_ONCE_STATIC_INIT;
/* Windows InitOnce 回调：初始化线程 HOST、无项目锁、非 VEH。
 * parameter/context 不交付业务数据，调用点均传 NULL。
 * 按本节初始化顺序取得进程期资源，可同步等待实际系统操作。
 * 成功返回 TRUE；实际初始化失败沿 diagnostic 已定义的通道可用边界终止，
 * 不返回 FALSE 建立重试。 */
static BOOL CALLBACK loader_backend_init(PINIT_ONCE once, PVOID parameter, PVOID *context);
```

`loader_init` 在取得实例资源前调用 `InitOnceExecuteOnce(&loader_once, loader_backend_init, NULL, NULL)`。单独执行 `uc_open` 保持原 Unicorn 行为。 [InitOnceExecuteOnce](https://learn.microsoft.com/en-us/windows/win32/api/synchapi/nf-synchapi-initonceexecuteonce) · [INIT_ONCE_FN](https://learn.microsoft.com/en-us/windows/win32/api/synchapi/nc-synchapi-pinit_once_fn)

### 初始化顺序

```mermaid
flowchart TD
    INIT["首次 UC_CTL_WIN_INIT：InitOnceExecuteOnce"] --> BASE["common_init()<br/>trace_init → common_platform_init"]
    BASE --> REGION["region_init()：PE32 低表或 PE32+ 本机表"]
    REGION --> STATE["context_init()：承载 ABI 的系统现场布局和 VEH"]
    STATE --> EXCEPTION["runtime_exception_init()：承载 ABI 的未处理通知"]
    EXCEPTION --> VIEW["system_init → runtime_time_init → hardware_init → process_init"]
    VIEW --> API["api_init()：承载 ABI 的 DLL 通知、模块登记和 WMI / DXGI COM 方法主动获取"]
    API -->|PE32| WOW64["一次固定 ABI 调用：AMD64 进程初始化"]
    WOW64 -->|交付实际 AMD64 CS，返回 x86 HOST| DONE["InitOnce 完成，交回 loader_init"]
    API -->|PE32+| DONE
```

API 的静态 handler 和签名按名称登记，运行期 ntdll 登记建立承载 ABI 的服务号索引。初始化完成后由接管构造继续取得线程资源。 [API 初始化与模块登记](../L2-runtime/api.md#初始化与模块登记) · [线程接入](../L2-runtime/thread.md#guest-实例接入与初始化)

PE32 的 x86 阶段完成后，context 从本线程 TEB32 的系统 TLS 原表取得后端模块块基址，计算 `context.wow64`、`context.nx_cpu` 和 `context.nx_flags` 的模块内字节偏移。x86 HOST 把偏移、XSTATE 掩码和实际 AMD64 代码段描述的输出地址交给固定原型。AMD64 HOST 在一次调用中绑定本进程的 x64 ntdll，登记展开表，建立高地址 region 表，绑定异常投递，初始化 AMD64 SDK 现场并登记 AMD64 VEH，最后取得内存 handler 的原生依赖及普通地址与服务号索引。结果沿原 x86 帧交回 context，供 PE32 的 Uc 构造默认 GDT。 [AMD64 对象承载](../../guide.md#amd64-对象承载) · [NT 索引](../L2-runtime/api.md#pe32-的-amd64-nt-观察)

```c
/* wow64/ntdll.h，PE32 HOST 固定入口。 */
NTSTATUS wow64_call_amd64_init(uint32_t context_offset, uint32_t nx_cpu_offset, uint32_t nx_flags_offset,
    uint64_t xstate, runtime_cpu_segment_t *amd64_code, uint64_t *failed_operation);
/* wow64/ntdll.h，AMD64 HOST。两个输出对象仅借用至返回。 */
NTSTATUS wow64_amd64_init(uint32_t context_offset, uint32_t nx_cpu_offset, uint32_t nx_flags_offset,
    uint64_t xstate, runtime_cpu_segment_t *amd64_code, uint64_t *failed_operation);
```

成功时 `amd64_code` 接收实际 CS 选择子和描述符。AMD64 原生诊断入口建立前，查找 x64 ntdll 或初始诊断入口的实际失败通过 NTSTATUS 和 `failed_operation` 交回，后者是承载映像内静态操作名的地址数值。原 x86 帧记录操作和状态后终止。AMD64 诊断入口可用后，后续失败由原生发现处记录并终止。 [诊断通道](../L1-common/trace.md#致命终止)

进程初始化按既定契约忽略 `SetProcessDEPPolicy` 返回值。 [平台初始化](../L1-common/core.md#平台事实声明)

## RUN 线性启动与 DLL CONTEXT

RUN 使用本构建的代码段和调用 ABI 准备初始 TLS、DLL 入口、自动入口及请求目标。 [脚本入口选择与默认参数](../../python.md#run)

### RUN 内部入口

```c
/* 当前线程 HOST 调用，不持项目锁，不在 VEH 中；可等待 Windows 调用及 callback。
 * entry == 0 使用默认目标，否则是相对实际 image_base 的 RVA。
 * arguments == NULL 使用默认参数；否则传入 count 个 uint64_t 槽，count == 0 明确不传参。
 * init 为 true 时每次均执行初始 TLS 与 DLL 初始化（Python 默认 true）；false 跳过前置初始化。
 * 没有默认入口且 entry == 0 时执行所请求的初始化，再等待工作线程。
 * until 是请求目标的 VA；timeout 是目标与正常完成后等待共用的微秒预算，0 不限对应维度。
 * RUN 期间停用原分析 exits，执行核心返回后恢复；completed 表示目标或初始化及等待均已完成。
 * 停止、异常和 Python hook 异常按 C 控制接口的结果处理。 */
uc_err loader_run(uc_engine * uc, uint64_t entry,
    const uint64_t * arguments, size_t count, bool init,
    uint64_t until, uint64_t timeout, int * completed);
```

有目标或需初始化 PE 时，`loader_run` 调用 `loader_execute` 准备现场。`uc_win_prepare_run` 或执行核心的实际失败沿原 `uc_err` 返回。

### DLL 启动 CONTEXT

| 调用 / 数据 | 参数或处理 |
|---|---|
| 初始 TLS callback | `(image_base, DLL_PROCESS_ATTACH, NULL)` |
| 自动 DLL 入口 | `(image_base, DLL_PROCESS_ATTACH, context)`。`context` 来自同一 Uc 的 GUEST CPU，在本次 GUEST 帧按实际外部 ABI 读取 `context_size` 取得存储，直接调用 `InitializeContext2` / `SetXStateFeaturesMask` 建立系统布局 |
| context 默认启动入口 / 参数 | 本次 GUEST 启动调用的正常续行 / 当前 PEB。x86 写 EAX/EBX，x64 写 RCX/RDX |
| 现场与执行边界 | CONTEXT 用于当前 GUEST 帧中的普通函数调用。该流程不创建线程、不调用 `RtlUserThreadStart`，也不安装整份 HOST CONTEXT |
| 显式 args / 手动 emu_start | 第三参数按脚本实参处理。`init=True` 的前置 DLL 入口仍自动准备 CONTEXT |

### 线性启动控制流交接图

```mermaid
flowchart TD
    RUN["HOST：loader_run"] -->|有目标或需初始化 PE| FRAME["loader_execute → uc_win_prepare_run → loader_guest_start"]
    RUN -->|无启动动作| WAIT["HOST：使用剩余预算等待受管工作线程"]
    FRAME -->|PE 且 init=True| TLS["依次执行初始 TLS callback"]
    FRAME -->|跳过前置初始化| TARGET{"是否有请求目标？"}
    TLS -->|有 DLL 入口| DLL["loader_dll_start：前置 DLL 入口及其改写后的自动入口"]
    TLS -->|无 DLL 入口| TARGET
    DLL -->|DllMain 真实 BOOL 为真| TARGET
    DLL -->|DllMain 返回 FALSE| FAIL["交回 HOST 并返回 UC_ERR_MAP<br/>不补 detach"]
    TARGET -->|有| CALL["安装目标限制，按实际 ABI 调用并采集返回现场"]
    TARGET -->|无| RETURN["完成 GUEST 启动帧，恢复原 HOST 续行"]
    CALL -->|正常完成| RETURN
    CALL -->|自动参数 DLL 目标返回 FALSE| FAIL
    RETURN --> WAIT
```

请求目标若是使用自动参数的 DLL 入口，也通过 `loader_dll_start` 消费 DllMain 的 BOOL。改写后的启动入口按普通调用继续，目标限制在 DllMain 实际返回时结束。图中的正常返回路径以真实帧完成为前提。停止、原生 callback 及异常沿 runtime 对应的执行边界。 [执行交接](../L2-runtime/execute.md#函数控制流交接图) · [停止与继续](../L2-runtime/execute.md#停止与继续)

## DLL 启动入口改写事件

RUN 自动准备的 DLL 入口返回 TRUE 且改写了启动入口时，`trace_log` 在自动续行前同步记录模块基址、字段名和新旧入口。字段是 x86/WoW64 的 EAX 或 x64 的 RCX，地址均为十六进制 VA，沿用线程日志的 tid/t 前缀。

```text
[tid=4812 t=48213383001] 异常事件：DllMain 改写启动入口，模块=0x76320000，字段=EAX，原入口=0x78e1bf28，新入口=0x4e10000
```

事件按实际 DLL 入口调用记录，暂停后继续沿已有帧处理。该行由 loader 直接写入线程日志。 [日志输出契约](../L1-common/trace.md#职责与输出)

## 主 EXE TLS 寻址发布

主 EXE 装载及 TLS 载体登记成功后，`image_pe_init` 发布实际 `AddressOfIndex` VA，供后续真实线程建立固定样本表。 [映像状态](image.md#状态) · [runtime 线程视图](../L2-runtime/thread.md#静态-tls-寻址视图)

## 整体关闭

调用方在 Windows 调用、callback 和其它线程结束对实例资源的使用后关闭 Uc。`loader_close` 先经 `loader_image_detach` 恢复本 Uc 改写的主模块身份，再经 `runtime_close` 释放实例资源，最后由原 `uc_close` 销毁 Uc。 [Python 关闭接口](../../python.md#实例关闭)

```c
/* 本线程在 HOST 中调用，调用时不持项目锁，也不在 VEH 中。
 * 恢复本次 PEB 身份并释放本 Uc 资源，进程期装载资源继续存活。 */
void loader_close(uc_engine * uc);
```

RUN 返回错误后的实例仍由调用方关闭。 [启动帧与实际调用点](#启动帧与实际调用点)

## 装载与启动字段归属

### 启动帧与实际调用点

```mermaid
flowchart TD
    START["GUEST：loader_guest_start"] -->|首次样本调用前复制| ARGS["外层启动帧持有本 ABI 机器字实参"]
    ARGS -->|外层返回或展开| FREE["实参数组期限结束"]
    START -->|自动参数 DLL 入口| INNER["loader_dll_start 持有临时 CONTEXT"]
    INNER -->|真实调用期间| BORROW["DllMain 与入口 hook 借用 CONTEXT"]
    INNER -->|本帧返回或被 Windows 展开| END["CONTEXT 的借用与存储期限结束"]
    START -->|请求目标实际返回| RESULT["loader_call 局部采集现场，合入同一 Uc"]
    START -->|停止或未处理异常通知| STOP["保留同一 CPU、在途帧与 pending"]
    STOP -->|再次 emu_start| CONTINUE["使用当前 PC、栈和该次执行参数继续"]
```

HOST 经 `uc_win_prepare_run` 完成延迟初始化并安装实际 CS、入口 PC、SP 及 AMD64 寄存器参数。段描述按实际 CS 读取，x86 参数由栈槽交付，其余逻辑 CPU 字段沿用当前 Uc。

`loader_invoke` 在 GUEST 栈执行实际调用。x86 按 32 位机器字传参并兼容调用方或被调方收栈。AMD64 使用 RCX/RDX/R8/R9、shadow space 及栈参数，入口 RSP 为 8 mod 16，汇编帧提供 Windows 展开信息。栈增长由 Windows 处理。 [Microsoft x64 栈使用](https://learn.microsoft.com/en-us/cpp/build/stack-usage?view=msvc-170)

普通受管目标、原生目标和尾跳到原生 API 的受管目标沿同一实际调用返回地址返回。`loader_call` 在计时收尾及 DLL BOOL 处理前将实际采集的整数、控制、段和浮点组并入 Uc。PE32 保留 x86 现场无法表达的寄存器和高半部。请求的 DLL 目标改写启动入口时，自动入口的实际返回也交付 Uc。

```c
/* 当前 GUEST 真实调用帧。arguments 借用 count 个本构建机器字至实际返回。
 * capture 为清零的本构建 CONTEXT，floating 为清零、64 字节对齐的 832 字节缓冲。
 * avx 为系统启用的 XSTATE_MASK_AVX 位或零。正常返回后两个缓冲交付实际返回现场。
 * capture 为 NULL 时只按实际 ABI 返回整数结果，floating 和 avx 不消费。
 * 可执行样本及 Windows callback，异常与展开沿 Windows 原调用帧。 */
uintptr_t loader_invoke(uintptr_t target, const uintptr_t *arguments, size_t count,
    CONTEXT *capture, void *floating, uint32_t avx);
/* init.c 私有，持有本次局部现场，合入同一 Uc 后返回本 ABI 的整数返回槽。 */
static uintptr_t loader_call(uc_engine *uc, uintptr_t target,
    const uintptr_t *arguments, size_t count);
/* Unicorn 私有集成接口；在请求目标调用前、实际返回后于 GUEST 普通帧调用。
 * 本次公开控制为 RUN 时，调用前以 until VA / timeout 微秒安装目标限制，
 * 实际返回以 0/0 结束限制，包括唤醒并 join 已启动的计时线程。
 * 新的 emu_start 按其自身参数执行，本接口不以旧 RUN 参数覆盖该次控制。
 * 不执行 Uc、不运行用户 hook；公开停止时仍由原 UC 收尾 join 该次计时线程。 */
void uc_win_run_target(uc_engine * uc, uint64_t until, uint64_t timeout);
/* init.c 文件私有；GUEST 实际启动帧，参数均来自本次栈上的实际 ABI 参数槽。
 * 完成后设置原 UC 的 emulation_done，经当前有效 HOST 续行返回。 */
static void loader_guest_start(uc_engine * uc, uintptr_t target,
    const uint64_t * arguments, size_t count, bool init, uint64_t until, uint64_t timeout);
/* 同一 GUEST 调用帧；自动建立临时 CONTEXT，消费 BOOL 和改写后的启动入口。
 * requested 表示它是本次请求目标，其实际返回后结束 RUN 限制，再消费自动入口。
 * false 仅表示 DLL 实际返回 FALSE；系统异常及展开继续原流程。 */
static bool loader_dll_start(uc_engine * uc, uintptr_t entry, bool requested);
```

在 `loader_call` 的实际调用帧中，浮点输出与本构建的 `CONTEXT capture` 一起使用。汇编把 x87/SSE 交给 `floating.state.LegacyState`，启用 AVX 时从硬件 XSAVE 头的有效位确定是否合入 `ymm_high` 或其初始零值。

```c
struct {
    XSAVE_AREA state;
    BYTE ymm_high[256];
} __attribute__((aligned(64))) floating;
```

`loader_execute` 在进入执行核心前保存 `use_exits`、设置 `win_run`，在 `__finally` 恢复前者并清除后者。`uc_win_run_target` 只在本次 RUN 控制期间更新 `exits`。前置初始化与自动入口在目标限制之外，用户 hook 仍可停止。目标正常返回时以入场的同一单调时钟计算耗时，通知并 join 原计时线程，再由适用的自动入口或启动帧收尾。公开停止和错误退出由原 UC 收尾 join 尚存的计时线程。 [执行计时](../L2-runtime/execute.md#接管实例的执行计时)

启动帧设置 `emulation_done` 后交回 HOST。runtime 在导入 NX 输入前结束执行循环，保留已合入同一 Uc 的目标返回现场。只有实际正常完成才由 `loader_run` 将原微秒预算与目标耗时交给线程等待。仅初始化或无启动动作时目标耗时为零。等待超时设置 `timed_out` 并保留目标现场。 [工作线程等待](../L2-runtime/thread.md#运行结束时等待工作线程)

`runtime_image_module` 与 `runtime_image_path` 是 runtime 与 loader 共享的唯一映像事实：由 loader 在 PE 成功装载后唯一写入，process 策略与 loader 的后续调用直接借用同一存储。

```c
/* loader 在 PE 成功装载后唯一写入；handler 与 loader 直接借用同一份事实，
 * 不复制模块或路径。进程期有效，runtime 实例及线程资源关闭不清除存活映像。 */
extern gaddr_t runtime_image_module;
extern const wchar_t * runtime_image_path;
```

以下字段由 Unicorn 集成补丁直接加入 `uc_struct`，映像判别枚举与该结构一同声明。映像字段由 `loader_init` 在本线程 HOST 写出，`loader_run` 和 `loader_close` 消费。`win_run` 由 `loader_run` 按当前公开 RUN 调用维护。

```c
/* uc_struct 的 Windows 后端直接成员；loader_init 在本线程 HOST 建立，
 * loader_run/close 同步消费，Uc 销毁后失效，不延长进程期映像的所有权。 */
gaddr_t win_image_base; /* INIT 的实际基址；RUN 将显式 entry RVA 换算为 VA。无映像为 0。 */
gaddr_t win_entry; /* INIT 的默认入口 VA；RUN entry=0 时消费。无默认入口为 0。 */
/* 映像判别：loader_init 成功时写，loader_run / loader_close 按它分流；runtime 不读取。 */
typedef enum uc_win_image_kind {
    UC_WIN_IMAGE_NONE,      /* path == NULL，未装载 */
    UC_WIN_IMAGE_PE_EXE,    /* PE 主模块，持有身份恢复责任 */
    UC_WIN_IMAGE_PE_DLL,    /* PE DLL */
    UC_WIN_IMAGE_RAW,       /* 原始二进制 */
} uc_win_image_kind_t;
uc_win_image_kind_t win_image_kind;
/* loader 仅在 EXE 构造实际改写本 ABI 的 PEB 主模块字段时建立以下恢复责任。
 * slot 为实际系统字段地址，original 为改写前值；不保存第二份 owner 或当前 PEB 镜像。
 * loader_image_detach(uc) 按承载 ABI 的系统槽宽度恢复，随后将 slot 置 0 结束责任。
 * DLL、raw 及未改写身份的内部 Uc 的 slot 为 0，无恢复动作。 */
uintptr_t * win_image_identity_slot;
uintptr_t win_image_identity_original;
/* loader_run 写入，uc_win_run_target 同线程读取；
 * 只在本次公开 RUN 调用期间为 true，返回或展开时清除，不随 GUEST 帧跨暂停保留。 */
bool win_run;
/* RUN 私有计时值，单位为纳秒。目标计时开始时存单调时钟起点，
 * 实际返回并 join 后存已用时间；未调用目标时为零。 */
uint64_t win_run_target_ns;
```
