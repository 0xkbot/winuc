# 线程上下文与现场交接

context 定义 HOST/GUEST 的唯一线程上下文切换、CPU 与系统现场转换及 NX 交接。PE32 在 x86 和 AMD64 各自的实际模式内交接，并支持系统已发布 PE32 模块 TLS 的线程从两种模式首次接入。PE32+ 使用本机构建的 AMD64 路径。两端分别持有独立栈和环境。[纯仿真中的译码变化](execute.md#同一-uc-的逻辑执行模式)延续同一 GUEST 逻辑 CPU。本页维护 `context.c`、`context_state.c`、`context_veh.c` 和原生汇编入口的契约。

本模块分别通过 `state.h`、`environment.h` 和 `context.h` 交付现场格式、线程环境与切换声明；线程 TLS 实例、线程入口、Uc CPU 数据接口及 region 查询由其所属模块定义。两种位数分别编译本位数 C 与汇编代码。

## 用途

| 目标实现 | 本模块内的职责 |
|---|---|
| context/context_state.c | Uc CPU、系统现场格式及平台初态 |
| context/context.c | 配对非 TLS 环境、HOST 续行与唯一 context_switch |
| context/context_veh.c | x86 或 PE32+ 的 AMD64 NX 输入及系统恢复目标 |
| wow64/context/context.c | PE32 的 AMD64 SDK 现场、TEB64 环境、AMD64 NX 保存和首次接入 |
| wow64/context/context_veh.c | PE32 的 AMD64 VEH 登记、系统异常输入与受管 NX 认领 |

context 承接当前真实线程的现场与线程环境：正在执行的 HOST/GUEST 续行通过 `context_switch` 交接，CPU 现场、系统布局、必要 TEB 保存值、HOST 续行与 NX 输入都在本篇定义。当前真实线程已建立配对的 HOST/GUEST 后端环境（尚无配对时由[首次线程接入](thread.md#首次线程接入与资源回收)在 VEH 外建立），系统布局与入口在 guest 执行前由 `context_init` 准备完成。

本页与 [execute](execute.md#唯一环境切换契约) 的边界：execute 定义公开执行入口、宿主续行由哪个真实调用帧持有、停止继续与实例资源期限；context 定义切换顺序、现场存储与安装、完成边界及线程环境字段。上下文基础见[线程上下文基础](../../architecture.md#线程上下文基础)；后端 TLS 定位见 [thread](thread.md#后端-tls-定位)。

导航：[配对环境](#配对环境建立与回收) · [线程上下文切换](#线程上下文切换) · [CPU 与平台声明](#cpu-与平台声明) · [NX 交接](#nx-交接) · [原子指令入口](#原子指令入口) · [状态、所有权与期限](#状态所有权与期限) · [失败边界](#失败边界)

## 类型与接口

syscall 是实际 ABI 不同的特殊函数调用，与普通 API 共用 call 的调用准备、handler、日志记录和返回观察，也共用这里的线程上下文切换。系统调用在 GUEST 按实际 ABI 执行，系统正常返回后从实际调用点的下一条指令继续；到达受管代码时，既有 NX 路径保存实际现场并恢复 HOST。context 不持有系统调用专用返回出口、按 SP 匹配的续行队列或用于恢复原调用的日志状态，完整执行与返回边界见 [系统调用](api.md#调用与返回控制流)。

### 转移入口声明

```c
typedef struct runtime_thread_record runtime_thread_record_t;
/* guest_cpu 为同一 Uc 的本次寄存器输入，PE32 原生往返也由它交回寄存器。
 * guest_cpu 为 NULL 时安装已保存或首次建立的 HOST 续行。
 * 当前线程经 NtContinue 续行，已暂停目标安装后仍由 Windows 保持挂起。
 * 无项目锁、非 VEH；实际采集和安装失败沿 common。 */
void context_switch(runtime_thread_record_t *thread, runtime_cpu_state_t *guest_cpu);
/* 当前 HOST 进入本 ABI 的 GUEST，安装调用方准备好的系统现场。
 * guest_cpu 在 PE32 的原生往返中承接 NX 交回。target 由本次存活的 HOST 调用帧持有。
 * 固定 Wine 的 PE32+ 普通 NX 可由系统直接恢复到这里保存的 HOST 续行。
 * 该续行在任何函数调用前保存 GUEST TEB 并安装 HOST TEB。 */
void context_run_guest(runtime_cpu_state_t *guest_cpu, CONTEXT *target);
```

方向直接来自 `guest_cpu`。切向 GUEST 时，context 在仍存活的 HOST 调用链保存续行，或从已暂停目标采集被中断现场，再保存来源环境并安装 GUEST 的 CPU、SP 和对应环境。调用方提供同一 Uc 的数值现场，实际 ABI 编译单元从该输入在本次调用帧中构造系统 `CONTEXT`。切向 HOST 时，context 使用已保存或首次建立的 HOST 现场和环境。NX 与异常入口交付系统实际提供的 GUEST 输入，访存、CAS 与 loader 的正常返回交付各自的操作结果。PE32 的普通原生往返将系统交回的有效寄存器合入 `guest_cpu`，PE32+ 沿已有 VEH 输入导入。对已暂停线程安装后，目标仍由 Windows 保持挂起。

PE32 主执行循环沿实际 GUEST 模式选择交接点。两种 SDK 对象各自由本 ABI 的编译单元解释。

| 方向 | 实际入口 | 完成边界 |
|---|---|---|
| HOST → 本 ABI GUEST | 普通执行用 `context_switch` 构造目标，异常模块准备投递目标，两者调用 `context_run_guest` | 保存 HOST 续行和环境，经本 ABI 的 `NtContinue` 到达 GUEST 目标 |
| PE32 HOST → AMD64 GUEST | 普通执行和仿真故障沿各自的固定 ABI 入口准备目标，共用 AMD64 现场安装 | 固定入口在原 x86 HOST 调用链保存兼容模式续行，AMD64 单元经本位数的安装路径调用 AMD64 `NtContinue` |
| 固定 Wine PE32+ 的普通 NX → 已有 HOST 续行 | VEH 保存 GUEST 有效组，将已捕获 HOST 续行写入系统本次恢复记录 | 系统恢复原 HOST CPU 现场与栈，原续行保存 GUEST TEB 并安装 HOST TEB |
| 其余承载 ABI 的 NX → HOST | 系统从 VEH 恢复到 `context_landing`，无可恢复续行时由 `context_first_landing` 建立现场 | 调用 `context_switch(thread, NULL)`，经承载 ABI 的 `NtContinue` 恢复 |
| PE32 的 AMD64 GUEST → HOST | 系统直接恢复到 C 入口 `wow64_amd64_context_landing` 或 `wow64_amd64_context_first_landing` | 在 AMD64 落点准备原或等效 HOST 现场，经本位数的统一安装路径调用 AMD64 `NtContinue` |

### 配对环境建立与回收

context 配对 HOST/GUEST 的栈、错误值、x86 SEH 链和续行。Windows 维护本真实线程的系统 TLS 原表及所有模块数据块；样本、Python 和后端模块按各自系统索引访问不同数据块，其他 DLL 继续使用共享系统环境。配对不构造另一套系统 TLS，不更换真实 TEB 的静态 TLS 根，不绑定系统 TLS 锁、分配器或私有更新入口。

主 EXE 的槽 0 寻址由 thread 的[固定样本寻址表](thread.md#静态-tls-寻址视图)承担，仅仿真 TEB 读取返回该表。真实 Windows 装载、扩容、模块通知和最终回收沿系统流程；系统机制依据见 [Windows TLS](../../windows/thread.md#静态-tls-表与所有权)。后端自有状态不使用 FLS，其存储、API 和回调生命周期沿系统原流程。

`origin` 只说明建立配对时实际栈、错误值和异常环境属于哪端，供另一端取得必要初值；不保留为长期状态，也不改变系统 TLS 归属。[common 定位槽](../L1-common/core.md#tls-定位声明) `common_host_tls_slot` 非空表示本线程已配对。配对建立时记录的 Uc 槽为空，之后由 [thread 登记和注销 Uc](thread.md#线程登记与回收)。同线程关闭再构造 Uc 沿用原配对环境和身份句柄。

```c
/* context_env_open 的本次输入，不在配对状态中保存。 */
typedef enum context_env_origin {
    CONTEXT_ENV_ORIGIN_HOST,   /* 公开构造，当前实际环境属 HOST。 */
    CONTEXT_ENV_ORIGIN_GUEST,  /* 首个受管 NX，当前实际环境属 GUEST。 */
} context_env_origin_t;

/* context.c；当前真实线程、VEH 外、无项目锁；仅在 common_host_tls_slot 为 0 时调用。
 * origin 仅本次借用；取得资源及发布顺序见配对图，实际失败沿 common 致命边界。
 * 首次 NX 输入仍在同一模块块中原地消费。 */
void context_env_open(context_env_origin_t origin);
/* context.c；runtime_thread_detach 在自有消费者结束后调用，VEH 外、无项目锁。
 * 结束后所有后端定位借用失效；只释放自有资源，不恢复 origin 或释放系统 TLS。 */
void context_env_close(void);
```

```mermaid
flowchart TD
    CTOR["HOST：公开构造取得实例 GUEST 栈"] -->|ORIGIN_HOST| OPEN
    NX["GUEST：首次 NX 的 VEH 外 landing"] -->|ORIGIN_GUEST| OPEN
    OPEN["runtime_thread_open"] -->|尚未配对| ENV["context_env_open(origin)<br/>保存来源非 TLS 环境，建立另一端必要初值"]
    ENV --> ACQUIRE["锁外取得身份句柄及 host_allocation<br/>InitializeContext2 定位 host_context，ContextFlags 清零"]
    ACQUIRE --> LOCAL["common_host_tls_slot 指向本线程后端静态 TLS 对象"]
    LOCAL --> PUBLISH["thread 接手身份句柄，写入记录及借用的 TEB 地址<br/>在身份叶锁内插入线程链表"]
    PUBLISH --> HOLD["配对持有至解除配对<br/>Uc 关闭保留存储及两端环境"]
    HOLD --> CLOSE["DLL_THREAD_DETACH：自有资源消费者结束<br/>runtime_thread_detach → context_env_close"]
    CLOSE --> UNPAIR["thread 在身份叶锁内摘除记录<br/>释放锁后关闭身份句柄"]
    UNPAIR --> RELEASE["context 回收 HOST 现场存储并清空现场指针"]
    RELEASE --> CLEAR["清空 common_host_tls_slot"]
    CLEAR --> SYSTEM["Windows 继续原通知并回收静态 TLS 及其内嵌记录"]
```

摘链后，新的身份查询无法再取得该记录。跨线程借用不延长记录寿命，目标线程的使用时机及同步仍归样本。系统 TLS 根与模块块归 Windows，context 仅借用其模块块存储后端环境。

建立配对时，`InitializeContext2` 失败直接经 [common](../L1-common/trace.md#致命终止) 诊断并终止，不单独释放 `host_allocation`。`DuplicateHandle` 失败则先保存系统错误码，释放 `host_allocation`，再用原错误码诊断并终止。两种失败均发生在发布配对记录之前。

### 线程环境保存值声明

#### 非 TLS 线程环境的直接保存值

以下是[线程环境字段](#线程环境字段)中有实际交接消费者的直接存储，归 `runtime_host_tls_t.context` 字段（定义见下）。承载 ABI 的环境保存在 `views`，PE32 的 AMD64 原生往返还由 AMD64 单元维护 TEB64 字段。来源端切出时通过本处原生指针读取相应系统字段并保存，切入时按目标真实系统字段宽度安装。配对建立取得初值，状态跨公开停止保留，随线程环境结束；地址字段只借用系统对象，不转移资源所有权。

```c
/* 单端上下文切换所需的 TEB 保存值。 */
typedef struct context_teb_values {
    gaddr_t stack_base, stack_limit, deallocation_stack; /* 借用的栈上界、栈下界和 TEB 栈分配基址。 */
    uint32_t guaranteed_stack, last_error, last_status; /* TEB 中三个 ULONG 字段的原值。 */
} context_teb_values_t;

typedef struct context_teb_views {
    context_teb_values_t host, guest; /* 承载 ABI 的两端 TEB 保存值。 */
#if !defined(_WIN64) || defined(WINUC_WOW64_NATIVE)
    gaddr_t host_exception_list, guest_exception_list; /* 两端真实 x86 SEH 链首。 */
    context_teb_values_t host_teb64, guest_teb64; /* WoW64 的两端 TEB64 保存值。 */
#endif
} context_teb_views_t;

/* 同一真实线程的 HOST/GUEST 配对环境。 */
typedef struct context_thread_env {
    context_teb_views_t views;
    runtime_tls_view_t guest_tls;
#if !defined(_WIN64)
    gaddr_t wow64; /* WoW64 AMD64 配对环境的地址。 */
#endif
    void * host_allocation; /* HOST 系统现场的分配基址，解除配对时释放。 */
    CONTEXT * host_context; /* 借用上方分配内的唯一 HOST 现场，恢复后清除 ContextFlags。 */
    runtime_cpu_state_t nx_cpu; /* 本次交回 HOST 的 GUEST CPU 数值。 */
    DWORD nx_flags; /* 本次 NX 输入所提供的有效现场组。 */
} context_thread_env_t;
```

context_switch 在来源端环境仍安装时采集实际需要的非 TLS 字段，再安装目标端对应值与 CPU 现场。`guest_tls` 在同一线程的 GUEST 上下文内持有样本静态 TLS 仿真寻址视图，数组的建立和回收由 thread 管理。系统静态 TLS 根及模块块始终由 Windows 维护；切换继续使用真实根。仿真 TEB 的样本寻址和显式根写入见 [thread](thread.md#静态-tls-寻址视图)。业务函数使用本端已安装的 LastError 和 LastStatusValue，字段访问不分配、不运行样本，内部取址错误不包装为环境读取失败。

每真实线程的 HOST 和 GUEST 各有一份权威上下文。HOST 记录把有效的 PC、SP、其他 CPU 组和属于该端的 TEB 环境交给同一次恢复。SDK 现场按实际模式保存，每次只恢复实际捕获的续行。GUEST 的逻辑 CPU 归唯一 Uc，配对内的 GUEST TEB 保存值和 `guest_tls` 与该 CPU 一起服务样本续行。普通交接、Suspend/Resume 执行同一上下文切换的保存与安装职责，实际操作分别面向当前线程和系统已暂停的目标线程。完整原调用时序见[线程职责](handler/thread.md#线程职责)。

`context_thread_env_t` 是每线程交接状态的唯一权威记录。PE32 的 `views` 持有两端的 TEB32 和 TEB64 保存值。`context.wow64` 指向 AMD64 自有环境。该环境持有本机 SDK 现场指针和本次暂停实际使用的 TEB64 栈字段范围，解除配对时释放。GUEST 的系统安装现场由本次实际调用帧持有。

```c
/* wow64/context/context.c，AMD64。分配尾部提供 host_context 的 SDK 空间。 */
typedef struct wow64_thread_context {
    const WOW64_CONTEXT *x86_host; /* x86 切出时借用原 HOST 续行。 */
    const uint64_t *work;          /* 借用固定 ABI 帧中的 WoW64 工作寄存器。 */
    context_teb_views_t *views;    /* 配对期借用唯一的环境记录。 */
    runtime_cpu_state_t *cpu;      /* 普通往返期间借用原 HOST 帧。 */
    CONTEXT *host_context;          /* 借用本对象尾部的 SDK 存储，随本对象回收。 */
    bool guest_teb64_stack_installed; /* 同次 Suspend 实际安装的 TEB64 栈字段范围。 */
} wow64_thread_context_t;
```

#### 系统 TLS 的寻址边界

HOST、GUEST 原生 API、loader 和异常分派使用真实系统 TLS 表；样本与宿主模块的数据块由系统模块索引区分。仿真主 EXE 通过固定样本表访问同一个系统样本块，别名表不安装到真实 TEB。系统后续更换原表时，样本表所借用的样本块保持其原模块及线程生命周期；context 不介入更新、锁、分配或回收。

首次 NX 的输入在改写恢复现场前保存到当前已加载后端模块的唯一 TLS 块；VEH 外建立配对后继续消费同一存储。`common_host_tls_slot` 只提供该后端元数据地址，不表示另一套系统 TLS，也不要求移动 NX 输入。来源端其他 TEB 初值须在安装 HOST 前取得，不能把 HOST 安装后的值反当作 GUEST 初值。


### 环境安装的实现声明

`context_switch` 定位线程配对和真实 TEB。各 ABI 的现场安装调用 `context_teb_transfer`，按同一方向保存来源端并安装目标端的 TEB 字段，再通过 `NtContinue` 或 `SetThreadContext` 安装 CPU 现场。PE32 的 AMD64 单元在原生 ABI 内处理 TEB64 和 AMD64 `CONTEXT`。固定 Wine PE32+ 普通 NX 由系统直接恢复已有 HOST 续行，续行在首次函数调用前内联完成同一 TEB 交接。`NtContinue` 实际返回时先沿原安装路径恢复来源环境，再记录并终止。远程安装实际失败沿同一 common 致命边界处理。

TEB 交接借用 `views` 和已定位的真实 TEB。`kind` 选择本次访问的 TEB 布局和 `views` 中对应的存储。保存和安装各自选择字段范围。全字段包含栈和错误值，TEB32 还包含 SEH 链头。WoW64 的 TEB64 可在任一方向只处理错误值，系统继续维护 x86 转换使用的工作栈。普通交接和暂停路径按各自已有现场确定范围。

```c
typedef enum context_teb_kind {
    CONTEXT_TEB32,
    CONTEXT_TEB64,
    CONTEXT_WOW64_TEB64,
#if defined(_WIN64)
    CONTEXT_NATIVE_TEB = CONTEXT_TEB64,
#else
    CONTEXT_NATIVE_TEB = CONTEXT_TEB32,
#endif
} context_teb_kind_t;

typedef struct context_teb_field {
    unsigned offset[2];
    unsigned width[2];
    unsigned saved;
} context_teb_field_t;

/* context_teb.h。跨文件强制内联，只访问本次借用的 TEB 和 views。
 * kind 选 TEB32、本机构建的 TEB64 或 WoW64 的 TEB64 保存值。
 * stack 为真时处理全字段，为假时处理两个错误值。 */
static inline __attribute__((always_inline)) void context_teb_transfer(
    context_teb_views_t *views, bool to_guest, BYTE *teb, context_teb_kind_t kind,
    bool save_stack, bool install_stack);
/* 首次配对从实际来源端采集。承载路径的 NtContinue 实际失败后装回来源端。 */
static inline __attribute__((always_inline)) void context_teb_capture(
    context_teb_views_t *views, bool guest, const BYTE *teb, context_teb_kind_t kind, bool stack);
static inline __attribute__((always_inline)) void context_teb_restore(
    const context_teb_views_t *views, bool guest, BYTE *teb, context_teb_kind_t kind, bool stack);
/* 仿真改道按相对真实 TEB 的字节偏移借用同一 GUEST 保存值。NULL 表示该接口不承载此字段。 */
static inline BYTE *context_teb_guest_byte(
    context_teb_views_t *views, gaddr_t offset, context_teb_kind_t kind);
/* PE32 的 AMD64 辅助访存或原子操作完成后，在原 GUEST 帧恢复本次 AMD64 HOST 续行。 */
__declspec(noreturn) void wow64_amd64_context_return_host(void);
/* context.c 唯一定义，本位数汇编读取；直接来自同一 C 布局，没有另一份偏移表或布局验证。 */
const uint32_t context_host_offset = offsetof(runtime_host_tls_t, context.host_context);
const uint32_t context_record_offset = offsetof(runtime_host_tls_t, record);
/* 实际系统恢复入口，按本构建 ABI 使用。 */
NTSYSAPI NTSTATUS NTAPI NtContinue(CONTEXT * context, BOOLEAN alert);
```

`runtime_thread_find` 单独用 `context_teb_save_errors` 和 `context_teb_install_errors` 保存并恢复比较句柄前的调用方错误值，保存值归本次查找的调用帧。仿真 TEB 读写通过 `context_teb_guest_byte` 消费两端交接使用的同一字段定义。memory 负责原 TEB 页和仿真 TLS 根的访问，WoW64 AMD64 单元在首次使用保存字段时先建立配对环境。

### 暂停目标的现场交接接口

原 Suspend 成功后及原 Resume 调用前，`context_switch` 在身份锁外根据内嵌记录的成员偏移定位目标 TLS，从同一记录取得目标承载 ABI 的 TEB 地址。PE32 将该地址作为 TEB32 交给 AMD64 路径，由实际消费者取得 TEB64。GUEST 安装现场在本次 AMD64 或承载 ABI 调用帧上构造，HOST 的保存现场和同次切换所涉及的 TEB64 字段归目标线程配对。PE32 安装 AMD64 GUEST 或暂停实际 AMD64 HOST 时，使用 AMD64 SDK 保存和恢复系统现场。若原 HOST 实际为 x86，AMD64 SDK 保存原控制现场中的兼容 CS，以便在 Resume 前撤销实际安装过的 AMD64 GUEST 控制现场。HOST 和待安装 GUEST 均为 x86 时，使用承载 ABI 的 `host_context`。两种恢复均消费保存槽中的有效 CPU 组和调试组，随后清空本次 `ContextFlags`。挂起状态、计数及实际恢复仍由 Windows 持有。

```c
/* wow64/context/context.h，PE32 固定原型。目标已由 Windows 暂停，指针及句柄只在本次借用。 */
bool wow64_call_amd64_context_suspend(HANDLE thread, context_teb_views_t *views,
    gaddr_t *environment, BYTE *teb32, bool amd64_guest,
    const runtime_cpu_state_t *cpu, const uint64_t *debug);
bool wow64_call_amd64_context_resume(HANDLE thread, gaddr_t environment, BYTE *teb);
```

`wow64_call_amd64_context_suspend` 为 AMD64 SDK 路径在同一次调用保存 HOST 并安装 GUEST，返回是否已完成该路径。x86 GUEST 使用兼容 CS 和 x86 宽度的寄存器，AMD64 GUEST 使用完整宽度的虚拟调试组。承载 ABI 路径由同一个 `context_switch` 完成。`wow64_call_amd64_context_resume` 返回是否已通过 AMD64 SDK 安装 HOST。AMD64 环境的 `guest_teb64_stack_installed` 记录 Suspend 实际安装的栈字段范围。Resume 据此保存来源环境与恢复目标现场，并消费该次记录。GUEST CPU 输入随安装调用结束，期间 Get/Set 成功提交的变化仍由 Uc 持有。

## 线程上下文切换

### 已配对线程的 AMD64 原生往返

PE32 的 `runtime_execute` 选择原生 GUEST 目标后，以目标 CS 的实际模式选择 HOST 切出点。x86 目标从原 x86 HOST 帧捕获，使用 x86 ntdll 的 `NtContinue`。AMD64 目标由固定原型进入原 HOST 栈上的 AMD64 交接点，从该处捕获，使用 x64 ntdll 的 `NtContinue`。系统安装目标后，Windows/Wine 使用 GUEST 的实际调用帧、栈及环境继续执行。

系统将受管 NX 交付给实际来源模式的 VEH。VEH 在回调期内保存 CPU 有效组，系统在原 GUEST 栈上恢复到同位数 landing。原 HOST 续行同位数时，landing 直接安装原现场。位数不同时，landing 依本次仍存活的调用帧准备临时等效现场。到达该位数的 HOST 落点时完成交接，之后沿原 HOST 调用链继续，同一 Uc 导入来源实际有效组。

| 切出 HOST 模式 | NX 来源模式 | 安装的 HOST 现场 |
|---|---|---|
| x86 | x86 | 原捕获的 x86 续行 |
| AMD64 | AMD64 | 原捕获的 AMD64 续行 |
| x86 | AMD64 | 从原 x86 快照和仍存活的原生 WoW64 工作帧构造临时现场，交回后沿原 x86 帧继续 |
| AMD64 | x86 | 从实际 AMD64 续行和固定入站 ABI 帧的 x86 保存值计算的临时现场，经原 x86 ABI 返回 |

x86 切出只捕获原 x86 HOST 续行，现有固定 ABI 入口登记该次交接并交换 TEB64 错误值，随后由 x86 `NtContinue` 安装 GUEST。AMD64 NX 交回时，landing 使用原 x86 续行和普通 WoW64 的原生工作栈构造临时 AMD64 SDK 现场。Windows 按本进程加载的 `BTCpuSimulate` 入口定位执行体及其原生栈分配。循环在 CPU 模块内调用执行体时，直接使用该调用的返回地址。CPU 入口尾跳进入执行体时，按 `wow64.dll` 循环中实际绑定到该入口的间接调用识别返回地址。从 CPU 保存区向其所在原生栈区域的起点查找，最靠近栈顶的对应返回地址属于外层普通执行，GUEST 的 APC 和系统回调可在更深处进入同一执行体。固定 Wine 的普通工作栈由 TEB64 的 CPU 保存区及固定构建的栈布局定位。GUEST 的 APC 和回调链仍由系统沿实际调用和返回维护。AMD64 HOST 切出由实际 AMD64 调用点捕获。见 [原生工作帧](../../windows/wow64.md#一次-x86-系统服务的完整往返)。

#### 跨位数 CONTEXT 转换

```c
/* wow64/context/context.c，AMD64。借用本次 x86 续行，写调用方持有的临时安装记录。 */
static void wow64_amd64_context_x86_to_amd64(const WOW64_CONTEXT *source32,
    CONTEXT *target64);
/* wow64/context/context.h，PE32。交回时交换 TEB64 环境保存值，结束本次原生交接的借用。
 * 返回 frame32 或本次填充的 target32，供紧接着的 x86 NtContinue 使用。 */
const CONTEXT *wow64_call_amd64_context_prepare_x86_resume(gaddr_t environment,
    const CONTEXT *frame32, CONTEXT *target32);
/* wow64/context/context.c，AMD64。按 AMD64 SDK 中的 WOW64_CONTEXT 布局消费 x86 帧。 */
const WOW64_CONTEXT *wow64_amd64_context_prepare_x86_resume(gaddr_t environment,
    const WOW64_CONTEXT *frame32, WOW64_CONTEXT *target32);
```

| NX 来源 | 等效 HOST 现场的输入与写入 |
|---|---|
| AMD64，原续行为 x86 | `target64` 使用当前 AMD64 代码段和栈段、原生线程的 WoW64 工作寄存器。`Rip` 取 `wow64_amd64_land_host_x86`，`Rsp` 取原 `Esp`，`Rdx` 取原 `Eip`。`Rax`、`Rbx`、`Rbp`、`Rsi`、`Rdi` 和 `EFlags` 取原 x86 对应值。有效浮点组取原 x86 扩展区的 FXSAVE 内容和 MXCSR。恢复到 AMD64 HOST 落点后沿原 x86 帧继续。 |
| x86，原续行为 AMD64 | `target32` 以仍存活的固定入站帧 `frame32` 为底本，该帧提供原 x86 续行的 `Eip`、`Esp` 和保存值。实际浮点组有效时，保留 x86 MXCSR 的低六位状态，以 AMD64 HOST 现场补入控制位。 |

临时安装记录归本次交回帧。x86 落点经固定 AMD64 调用取得原或等效现场，同次调用保存适用的 GUEST TEB64 字段、恢复 HOST 错误值并结束借用。承载单元在同一个 `context_switch(thread, NULL)` 保存并安装 TEB32 环境，再用 x86 `NtContinue` 安装返回的现场。纯 x86 交回沿系统本次转换工作帧续行。原生执行和故障投递的固定 ABI 返回 `void`。

```mermaid
flowchart LR
    U["同一 Uc 的 GUEST 逻辑 CPU"] --> H["HOST：按目标 CS 选择切出点"]
    H --> N["按目标模式调用实际 NtContinue"]
    N --> G["GUEST：真实调用、返回和系统分派"]
    G --> V["对应 VEH 保存原 GUEST 有效组"]
    V --> L["同位数 GUEST landing 准备原或等效 HOST 现场"]
    L --> R["安装与实际 NX 来源同位数的 HOST 现场"]
    R --> H2["沿原 HOST 调用链继续"]
    H2 --> U
```

#### WoW64 线程环境

x86 目标沿 WoW64 的真实系统工作栈继续。在 x86 交接时，TEB64 保留该系统工作栈的边界，交换已隔离的错误值。在 AMD64 交接时，保存来源 TEB32、TEB64 的实际环境字段并安装目标端保存值。TEB32 的 x86 SEH 链随所属端恢复。原生栈边界随系统实际变化保存。

PE32 仿真访问落在 TEB64 的已隔离字段时，经 AMD64 context 读写同一份 GUEST 环境。首次需要该环境时从实际 TEB64 取得栈字段初值，两端错误值按所属端建立。新建或更换 PE32 GUEST 栈只初始化 TEB32。仿真中修改的已隔离 TEB64 字段在后续 AMD64 切换时直接安装。仿真改道按访问的实际 TEB 和字段宽度选择，见[真实地址访存模型](memory/uc_memory.md#真实地址访存模型)。

```c
/* wow64/context/context.h。PE32 仿真访问 TEB64 已隔离字段。offset 是字段字节偏移，
 * size 是访问字节数，最大为 8。views 和 environment 借用至返回。 */
uint64_t wow64_call_amd64_context_teb_read(context_teb_views_t *views,
    gaddr_t *environment, unsigned offset, unsigned size);
void wow64_call_amd64_context_teb_write(context_teb_views_t *views,
    gaddr_t *environment, unsigned offset, unsigned size, uint64_t value);
/* 解除配对时释放 AMD64 原分配基址。 */
void wow64_call_amd64_context_close(gaddr_t environment);
```

### AMD64 仿真故障的原生投递

PE32 `execute` 从内层退出取得故障记录和同一 Uc 的 AMD64 数值现场，交异常模块的固定 AMD64 入口。该入口在当前 HOST 调用链构造本机现场，并使用普通原生执行的 AMD64 安装入口。样本到达受管页时，经既有 NX 交回同一 Uc。故障记录和投递入口归 [exception](exception.md#仿真指令故障向-windows-投递)。

### 统一内部接口与外部调用边界

普通内部结构、指针、CONTEXT 和外部参数使用编译该调用点的 ABI。GUEST 地址与寄存器保留其数值宽度。PE32 代码通过固定原型交付本次输入，AMD64 单元解释其本机布局的系统对象。

| 边界 | 处理内容 |
|---|---|
| HOST 内部与系统调用 | 同位数函数直接调用，跨位数函数使用[固定的双向 ABI 入口](#双向-abi-交接代码)。WoW64 系统转换由 Windows/Wine 完成 |
| GUEST API / handler | 按实际目标地址关联同 ABI handler 和签名，直接使用该版本的真实原型 |
| Windows、CRT、COM 参数 | 按真实外部布局转换字段；原 x86 导入地址不能作为 x64 入口执行 |
| HOST/GUEST 交接 | 在 context_switch 内保存来源并恢复目标的实际模式、独立栈与环境 |
| 系统 CONTEXT / TEB | 按所属端实际布局处理必要字段，不把两种系统布局扩散为两套内部对象或独立 ABI 转换协议 |

普通内部指针与 SDK 原型按各自实际 ABI 声明。GUEST 地址数值不先转为承载指针再扩展；只有实际消费地址的代码才构造所需原生指针，不增加来源标记、窄化预检或指针副本。

#### 双向 ABI 交接代码

`wow64_call_amd64_*` 由 PE32 调用，进入 `wow64_amd64_landing_*` 后按 AMD64 ABI 调用 `wow64_amd64_*`。`wow64_call_x86_*` 由 AMD64 调用，经 `wow64_x86_landing_*` 进入 PE32 的实际业务函数。返回落点和实现符号用其实际执行 ABI 命名。这些名称描述调用方向与实际 ABI，HOST 与 GUEST 归属沿原调用链确定。

x86 与 AMD64 的普通函数调用在当前 HOST 或 GUEST 内沿同一个真实栈交接。两套汇编宏按目标原型排布实参并返回原调用者。需要另一位数可寻址的对象、系统现场或专属资源时，调用相应固定入口。通过 `gaddr_t` 传递完整地址，指针、句柄和整数结果按照各原型解释。PE32 链接时使用[承载对象与展开表](../../guide.md#amd64-对象承载)。[Microsoft x64 调用约定](https://learn.microsoft.com/en-us/cpp/build/x64-calling-convention) · [Microsoft x86 参数及调用约定](https://learn.microsoft.com/en-us/cpp/cpp/argument-passing-and-naming-conventions)

| 方向 | 实参、调用帧与返回 |
|---|---|
| x86 发起 AMD64 调用 | `X86_TO_AMD64` 用 ECX 交付原 ESP，经远返回进入 `AMD64_LANDING`。该落点用 R10 定位 x86 参数区，按原型从单个 4 字节槽或相邻两个槽取值。前四个 AMD64 参数进入 RCX、RDX、R8、R9。调用前 RSP 按 16 字节对齐并保留 32 字节 shadow space，第五参数位于调用前的 `RSP+0x20`。需要 WoW64 工作值的原生入口先在实际帧中保存 `R13`、`R14`、`R15`。正常返回经 `wow64_x86_return` 或专用落点继续原帧，窄结果交 EAX，64 位整数交 EDX:EAX。 |
| AMD64 发起 x86 调用 | `AMD64_TO_X86` 在原 x86 可寻址的栈上按各形参宽度写入 `__cdecl` 参数。x86 落点用普通 CALL 调用 PE32 目标，再经 `wow64_amd64_return_<name>` 恢复 AMD64 调用帧并清理参数。当 PE32 目标需要实际 WoW64 工作值时，汇编从本次原生往返或首次接入输入中取得 `R13`、`R14`、`R15`。调用帧用 `FXSAVE64` 保存 AMD64 浮点现场，`FNINIT` 建立供 PE32 代码使用的空 x87 栈，正常返回用 `FXRSTOR64` 恢复。实际窄整数或指针结果按入口契约从 EAX 零扩展。 |

高地址查询的参数是完整地址和 PE32 输出指针。反向分配的参数是完整长度，返回 PE32 指针。以下是两种调用在对应汇编文件中的实际宏实例。AMD64 入口用 `PROC FRAME` 描述真实帧和展开动作。[x86 汇编](../../../src/backend/runtime/wow64/context/context_x86.asm) · [AMD64 汇编](../../../src/backend/runtime/wow64/context/context_x64.asm) · [Microsoft PROC FRAME](https://learn.microsoft.com/en-us/cpp/assembler/masm/proc)

```masm
; context_x86.asm
X86_TO_AMD64 memory_query
X86_LANDING alloc, common_alloc

; context_x64.asm
AMD64_LANDING memory_query, 8, 4
AMD64_TO_X86 alloc, 8, , , , 4
```

### 切换完成边界

```mermaid
flowchart LR
    H["HOST：实际调用续行与独立环境"] <-->|"一次保存来源并恢复目标"| G["GUEST：实际 CPU 现场与独立环境"]
    G --> CALL["按实际地址绑定执行目标或 handler"]
    CALL --> RET["真实调用帧正常返回或 Windows 异常流程"]
```

目标现场及线程环境安装完成、到达目标续行即完成切换。系统恢复所需的模式处理属于此次现场安装，不另暴露 to32/to64 跳转入口、远指针操作数包、业务目标、参数数组、返回槽或完成状态。函数调用帧、参数、对齐、shadow space 和返回值由恢复后的普通调用点处理，函数返回不自动切回另一端。

仿真中取指离开受管范围时，经[对应转移入口](#转移入口声明)恢复 GUEST 的实际模式、现场、独立栈和线程环境，继续真实原生目标或原 Windows 调用帧。样本 callback 的原生调用及返回同属 GUEST，沿相同交接路径执行。

HOST 续行恢复本构建的原调用帧，其保存范围为 ABI 非易失状态、PC/SP 和浮点控制。GUEST 的逻辑 CPU 唯一归 Uc，Windows CONTEXT 只提供本次有效组；缺席组保留 Uc 原值，不扩大为额外 CPU 或系统状态镜像。

### 现场存储

HOST 存储及内容的不同期限见[HOST 现场的唯一存储](#host-现场的唯一存储)；GUEST 逻辑 CPU 归唯一 Uc，真实调用帧始终留在 GUEST 栈上。

#### 现场范围

现场保存与恢复范围由实际消费者和 ABI 要求决定，不因选用了某种数据结构或交接协议而扩大。普通函数调用的 HOST 续行按非易失寄存器、PC/SP 和浮点控制保存；基础捕获接口写入更多字段不扩大保存义务，不为普通 ABI 续行取得全量 AVX 镜像。Suspend 保存的 HOST CONTEXT 则用于恢复被暂停的实际指令，包含易失寄存器、控制与段状态、实际需要的浮点/XSTATE 和硬件调试寄存器；保存到 context 唯一 HOST 槽，Resume 安装消费，不能套用函数调用 ABI 的缩减范围。其格式由实际目标及系统恢复消费者决定，不因调用方为 AMD64 或系统缓冲区容量较大就另存无人消费的完整 x64 HOST 镜像。

GUEST 安装和异常现场只选择各自实际需要的支持组；普通 context_switch 的 GUEST 安装不含调试组，Suspend 对已暂停线程的 GUEST 安装包含调试组。NX 输入按原 Windows CONTEXT 的有效组、ContextFlags 与 XSTATE mask 采集，恢复 HOST 后才合入 Uc，不覆盖 Uc 的虚拟调试寄存器。未处理异常通知只消费系统交付的有效组，不为通知补采无人使用的全量快照。系统 CONTEXT 能表达的字段差异留在实际安装边界，不等同于第二套转换逻辑。原系统异常指针只在本次调用借用期内使用，不在交接后保留；暂停现场与普通 HOST 续行共用唯一存储，由 Resume 消费。ABI 依据：[x64 调用约定](https://learn.microsoft.com/en-us/cpp/build/x64-calling-convention)、[x86 参数传递约定](https://learn.microsoft.com/en-us/cpp/cpp/argument-passing-and-naming-conventions)。

### HOST 现场的唯一存储

每次交接只恢复本线程的一条真实 HOST 调用链。PE32 的 x86 捕获使用 `runtime_host_tls_t.context.host_context`，AMD64 捕获使用 `context.wow64` 所拥有的本机槽，TEB64 保存值在同一 `views` 内。需要用 AMD64 SDK 撤销安装现场的暂停也使用该槽，保留被暂停 HOST 的实际 CS。PE32+ 的 `host_context` 使用本机 AMD64 格式。实际采集的槽在本次交接内有效，消费后清除其 ContextFlags。跨位数交回的等效现场是本次交接帧中的临时安装输入。GUEST 逻辑 CPU 归唯一 Uc，续行有效期受实际帧约束。

```mermaid
flowchart TD
    PAIR["配对：取得承载 ABI 现场，PE32 按需准备 AMD64 环境"] --> EMPTY["线程期存储存在，ContextFlags 为 0"]
    EMPTY --> ORDINARY["HOST 真实调用帧：按 ABI 捕获续行"]
    EMPTY --> SUSPEND["已暂停目标：采集被中断指令的完整必要 HOST 现场"]
    ORDINARY --> VALID["实际使用的槽保存有效 CPU 组<br/>真实 HOST 帧仍须存活"]
    SUSPEND --> VALID
    VALID --> NX["NX / 实际交回 / 未处理通知<br/>安装同一 HOST 现场，恢复原调用帧"]
    VALID --> RESUME["Resume：安装同一 HOST 现场<br/>再调用原 Windows Resume"]
    NX --> USED["消费后清 ContextFlags；存储保留"]
    RESUME --> USED
    USED --> PUBLIC["公开执行返回：本次 HOST 帧及续行结束使用<br/>保留 Uc、GUEST 在途帧与 pending"]
    PUBLIC --> NEXT["再次 emu_start：HOST 执行同一 Uc"]
    NEXT --> EXIT["实际准备切出到 GUEST<br/>在本次真实 HOST 调用帧按 ABI 捕获续行"]
    EXIT --> VALID
    USED --> EMPTY
    EMPTY --> UCCLOSE["Uc 关闭：保留配对存储与环境"]
    UCCLOSE --> EMPTY
    EMPTY --> UNPAIR["解除配对：消费者结束后释放 host_allocation"]
```

普通捕获与暂停采集的寄存器范围见[现场范围](#现场范围)，线程解除配对的锁和资源顺序见[配对环境建立与回收](#配对环境建立与回收)。

### 转移入口

切换接口根据有无 GUEST 安装现场选择目标端，保存来源端的即时环境，并安装目标端环境和实际 ABI 的系统现场。来源端就是本真实线程上的另一端；两端环境存储由 TLS 直接定位。系统 CONTEXT 中的 SP 用于恢复目标端独立栈，不表示业务函数的参数栈；函数参数、对齐和返回帧由恢复后的普通调用点处理。

初次进入、NX、实际返回及系统未处理通知共用线程上下文切换。系统格式与恢复入口的差异留在实际安装边界。PE32 的原生切出按 GUEST 目标位数选择交接点，NX 交回按实际来源位数选择同位数 HOST 落点。两种落点各自调用本 ABI 的系统恢复入口。见[线程上下文切换](#线程上下文切换)。

普通数据处理不建立 GUEST→HOST 同步服务帧。资源所有者与代码 ABI 只决定数据期限和实际布局；当前 handler 直接完成所需工作，见[数据访问与执行上下文](../../architecture.md#数据访问与执行上下文)。

### 现场安装与续行原语

切换接收目标线程配对记录及可为空的 GUEST 数值现场。HOST 安装从本线程的 HOST 续行记录取得现场，其中 PC 指定续行，SP 属于该端的独立栈。两端环境值由 TLS 直接持有，GUEST 按[后端 TLS 定位](thread.md#后端-tls-定位)借用同一份 HOST 后端元数据。来源现场由实际生产者提供；恢复后需要调用函数时，参数和函数调用帧由该处普通调用点准备。接口及完整失败边界见 [转移入口声明](#转移入口声明)。

HOST 切出前在实际调用帧捕获续行；恢复时安装同一份现场，随后直接沿原函数流程继续。NX 使用 Windows 已捕获的现场，实际交接处在普通 C helper 覆盖寄存器前取得所需结果。

HOST 续行与 GUEST 现场的保存范围及 ABI 依据见[现场范围](#现场范围)。

系统 CONTEXT 使用目标的真实格式，实际安装入口恢复目标 PC/SP、寄存器和环境。Windows 继续维护 WoW64 服务工作栈及返回关系。见[WoW64 系统边界](../../windows/wow64.md#跨模式执行与-wow64)和[实际恢复边界](../../windows/unwind.md#恢复执行的实际边界)。

### CONTEXT 访问

进程初始化采集承载 ABI 的 ES、CS、SS、DS 描述符作为启动模板。PE32 同时把真实 AMD64 代码段加入模板。每个 Uc 建立 CPU 时按本线程实际选择子取得活动段，并使用本线程 TEB 绑定 FS/GS。模板只用于构造初值，Uc 持有自己的段缓存和默认 GDT。

Uc 是 GUEST 唯一的逻辑 CPU 存储：HOST 仿真样本时由 Unicorn 更新它，GUEST 原生执行时由真实 CPU 推进现场，交回后才按有效组合回同一 Uc。它不是 HOST 硬件寄存器的镜像，也不要求原生执行期间保留另一份逐指令同步的 GUEST CPU。公开寄存器、hook 修改和线程 Get/Set 的自定义 CPU 任务使用该逻辑状态。Windows CONTEXT 用于实际安装、普通 HOST 调用帧续行、context 唯一槽保存的暂停 HOST 现场，以及线程 Get/Set handler 的临时转换。NX 在原系统记录借用期内，将 HOST 实际需要的有效组读入[单次输入槽](#nx-输入的保存与消费)；HOST 恢复后按原有效组事实合入 Uc，导入结束即结束该次输入的有效期，不保存另一份长期 CPU 或原异常记录指针。线程 Set 保留原调用，成功后才在本次 handler 内将请求组写入目标 Uc，失败时不提交，不保留已发布副本或待应用状态；完整时序见[线程控制](handler/thread.md#控制流操作时序)。

外部线程句柄定位的是真实 Windows 线程，后者执行 HOST 仿真器时，其真实寄存器不等于 Uc 中的样本寄存器。Suspend 原调用成功后，先将真实 HOST CONTEXT 保存到目标 context 唯一槽，再安装 GUEST 上下文，线程仍保持挂起；Get/Set handler 的逻辑 CPU 消费对象仍是 Uc。Resume 从同一槽恢复 HOST CONTEXT（包括硬件调试组）及既有 HOST 环境，再调用原 Windows 入口，实际恢复后继续仿真；不将 GUEST 安装值反向导入 Uc，因此保留 Set 已提交的样本 PC 或寄存器。具体系统现场格式在实际边界解释；样本负责调用时机、同步及上下文使用，不要求对在途 Windows 调用另建同步协议。

```mermaid
flowchart LR
    cpu[当前 Uc CPU / 公开寄存器 / hook] --> export[导出到本次调用帧 GUEST CONTEXT]
    nx[Windows 本次 NX 原始 CONTEXT] --> replace[在借用期内按有效组取得输入，再依本章规则合并]
    replace --> cpu
    cpu --> local[Get/Set 调用栈临时 CONTEXT]
    set[原 Set 成功后的自定义所选组] --> local
    local --> cpu
    export --> transfer[纯上下文切换 / 安装目标续行]
    transfer --> native[GUEST 本地 Windows 执行]
    fault[原始 fault CONTEXT 与异常记录参数] --> raise[GUEST 薄投递入口]
    transfer --> raise
    raise --> native
    capture[本次实际 HOST 帧捕获的 CONTEXT] --> restore[系统直接恢复或由同位数 landing 安装]
    restore --> continuation[恢复本次真实 HOST 调用续行]
```

#### GUEST 交回现场

来源现场由实际生产者提供。NX 按系统实际交付的来源位数保存有效组并选择 HOST 落点，已捕获的 HOST 现场及其真实帧决定该落点安装的现场。其它交接在本次真实调用帧取得必要结果。完整输入及有效期见 [NX 输入的保存与消费](#nx-输入的保存与消费)。

CPU 数值类型提供完整的 AMD64 寄存器宽度。实际交接按来源 Windows CONTEXT 的 ContextFlags 与 XSTATE mask 消费，不从系统转换的临时物理寄存器补造缺席组，不新增采集包或长期镜像。

```mermaid
flowchart LR
    N["Windows NX 已捕获 CONTEXT"] --> SAVE["原记录借用期内保存实际有效 CPU 组<br/>nx_cpu / flags / XSTATE mask"]
    SAVE --> NX["NX 交回<br/>直接恢复或由同位数 landing 安装 HOST 现场"]
    R["GUEST 实际交接位置<br/>取得必要寄存器与 FP/XSTATE"] --> SWITCH["context_switch：GUEST → HOST"]
    NX --> CONVERT["HOST：按原有效组消费本次输入<br/>与同一 Uc 的已有 CPU 合并"]
    SWITCH --> CONVERT
    CONVERT --> U["HOST：合入本线程唯一 Uc<br/>沿真实调用分支继续"]
```

#### 转换与复制

CPU 现场与系统格式的转换见[现场导出与导入](#现场导出导入与-host-续行捕获)。系统组复制使用 [CopyContext](https://learn.microsoft.com/en-us/windows/win32/api/winbase/nf-winbase-copycontext)。

### 线程环境字段

CPU 寄存器现场直接使用系统 CONTEXT；TEB 描述线程状态，两者不是同一对象。字段分别见 Microsoft [CONTEXT](https://learn.microsoft.com/en-us/windows/win32/api/winnt/ns-winnt-context) 与 [TEB](https://learn.microsoft.com/en-us/windows/win32/api/winternl/ns-winternl-teb)。不建立包裹 CONTEXT 的自有执行结构。系统 CONTEXT 没有提供的、且两端实际不同的 TEB 值（栈边界、LastError/LastStatusValue、x86 SEH 链），由本线程 TLS 的 HOST/GUEST 两端直接保存，完整声明见[非 TLS 线程环境的直接保存值](#非-tls-线程环境的直接保存值)；系统 TLS 归[寻址边界](#系统-tls-的寻址边界)。

```mermaid
flowchart LR
    H["HOST 环境"] --> ST["Windows 系统 TLS 原表"]
    G["GUEST 原生环境"] --> ST
    ST --> HT["Python、后端及共享 DLL 模块块"]
    ST --> GT["样本模块块"]
    H <-->|context_switch：安装目标端环境| G
```

PE32 由对应本机代码消费 TEB32 和 TEB64 的实际字段宽度，PE32+ 使用本机构建的 TEB64。样本与宿主模块使用各自系统 TLS 数据块，其他 DLL 共用系统环境。切换只搬移本节列出的环境字段。平台字段偏移、guard 及系统恢复约束见 [memory 真实地址访存模型](memory/uc_memory.md#真实地址访存模型)与 [exception 平台约束](exception.md#平台约束)。

GUEST 仿真访问所用的状态、别名表准备及回收集中在[线程 TLS 寻址](thread.md#静态-tls-寻址视图)，同属 runtime；该机制使用上层直接交付的主 EXE 索引地址。系统环境切换不保存或安装 TLS 根，不调用 loader，也不将仿真样本表当作系统原表。

#### 栈视图

| 来源 / 动作 | 栈视图要求 |
|---|---|
| 自有栈初始边界 | 来自实际分配结果；分配归取得方 |
| 栈增长 | Windows 处理；切出采集即时 StackLimit，切入安装，不用初始快照覆盖 |
| 脚本明确修改 guest 栈 | 按实际使用的栈更新对应端视图；不改写其它 ABI 的转换工作栈 |
| 现场安装 | SP 与目标端栈视图对应；保存边界不转移 reservation 所有权 |
| 禁止补救 | 不追加保证空间、不预探测、不跨端补栈；guard/SO 见 [exception](exception.md#栈增长与栈溢出) |

### 执行帧与交接状态

普通交接和暂停目标的寄存器范围见[现场范围](#现场范围)；实际 CPU 及系统记录由各自生产者提供。API 待返回记录仅关联日志，DLL 启动记录归实际 GUEST 调用帧。

### 函数级现场交接图

```mermaid
sequenceDiagram
    participant H as HOST 真实调用帧
    participant T as 本线程 TLS 配对环境
    participant S as context_switch
    participant W as Windows
    participant G as GUEST 真实调用帧
    H->>H: 从 Uc 准备 GUEST CONTEXT，再在目标模式的 HOST 点捕获唯一续行
    H->>S: 借用记录与目标 CONTEXT，目标 GUEST
    S->>T: 保存 HOST 即时 TEB 字段，安装 GUEST 字段
    S->>W: NtContinue 安装目标 CPU/SP/PC
    alt 安装成功
        W->>G: 到达目标续行，切换完成
        G->>G: 按真实 ABI 调用 Windows / handler
        Note over G,W: 正常返回或异常搜索、展开均沿 GUEST 真实调用帧
        G->>G: NX 在临时落点改写前保存有效来源输入
        G->>S: 同位数 GUEST landing 准备 HOST 本次安装现场
        S->>T: 保存 GUEST 即时 TEB 字段，安装 HOST 字段
        S->>W: 使用实际来源位数的 NtContinue 安装 HOST
        W->>H: 到达同位数 HOST 落点，沿原调用帧导入同一 Uc 的有效组
    else 安装实际返回
        W-->>S: 原始失败
        S->>T: 恢复来源环境
        S->>S: 发现处记录后端诊断并终止
    end
    Note over H,G: 两端同位数；参数、对齐、shadow space、返回值归恢复后的普通调用点
```

已暂停目标使用 `SetThreadContext` 安装而非 `NtContinue`：成功返回且保持系统挂起，目标的恢复由 Windows Resume 决定，见[线程 handler](handler/thread.md#线程职责)。切换不分配资源、不访问 Uc，也不改变系统 TLS 根。

### 仿真故障投递

HOST 按样本故障现场准备 `NtRaiseException` 的 CONTEXT 与 EXCEPTION_RECORD，经同一上下文切换进入 GUEST 后由真实调用帧投递，详见 [exception](exception.md#仿真指令故障向-windows-投递)。GUEST 原生执行触发 guard 时已经处于样本线程环境，Windows 处理后按原现场续行；context 不额外执行一条后端读写指令来代替原样本指令，也不为同位数访问建立高地址代读路径。

### 共源状态与 Windows 布局访问

| 内容 | ABI 与归属规则 |
|---|---|
| CONTEXT、TEB、系统参数、返回值 | 按实际 ABI 访问；共源代码只保留必要布局差异 |
| 目标恢复后的普通调用 | 按实际绑定及目标 ABI 传参、调用和返回，不经过独立位数转换接口，不借用已结束的帧 |
| 跨 HOST/GUEST | 唯一切换恢复目标模式、独立栈和线程环境，见[切换边界](#线程上下文切换) |

## CPU 与系统现场

本节的 `context_state.c` 负责 CPU 初始段、系统 CONTEXT 布局与复制，以及 x87 系统格式转换。Uc 是 GUEST 逻辑 CPU 的权威存储；交接值由本次调用帧或环境模块单次输入槽持有，暂停 HOST 系统现场与普通交接共用 context 唯一槽。系统布局差异只在实际外部调用边界解释。文中 C32/C64 指所属端内部使用 x86 C ABI / Windows AMD64 ABI 的代码（见[架构术语](../../architecture.md#术语)）。

### 现场布局声明

```c
/* context_init 唯一写入以下外部布局事实；common 不保存副本。
 * size 由 InitializeContext2 计算，调用方据此取得系统对齐布局，不推算 CONTEXT_EX 偏移。
 * flags 选 CONTROL/INTEGER/SEGMENTS/XSTATE；AMD64 加 FLOATING_POINT，
 * x86 加 EXTENDED_REGISTERS。Get/Set 与暂停 HOST 存储初始化还需可容纳 FLOATING_POINT/DEBUG_REGISTERS，
 * 最终安装只保留实际消费者请求的组，不扩大现场保存范围。
 * xstate = GetEnabledXStateFeatures() & (XSTATE_MASK_LEGACY | XSTATE_MASK_AVX)。 */
/* 每个构建唯一定义本位数系统布局，进程期只读。 */
extern uint64_t context_size;
extern DWORD context_flags;
extern uint64_t context_xstate;
/* state.h；loader 的进程期初始化在 guest 执行前调用。
 * 初始化线程 HOST、无项目锁、非 VEH；建立本 ABI 布局并登记 VEH。
 * PE32 另行初始化 AMD64 SDK 现场格式并登记 AMD64 原生往返的 VEH。
 * 可同步进入系统布局和入口准备流程，不交付业务对象；状态由 context 唯一持有。
 * trace 已建立，实际失败在发现处经后端诊断日志记录并终止。 */
void context_init(void);
```

### CPU 与平台声明

#### CPU 现场与平台类型

```c
/* 供 GUEST CPU 导入和导出的段描述符缓存。 */
typedef struct runtime_cpu_segment {
    uint64_t base; /* 已展开的完整线性基址。 */
    uint32_t limit, flags; /* 实际段界限及描述符高 DWORD 的架构属性位。 */
    uint16_t selector; /* 对应段寄存器的选择子。 */
} runtime_cpu_segment_t;

/* 在 Uc 与 Windows 系统现场之间交接的 GUEST CPU 数值。 */
typedef struct runtime_cpu_state {
    uint64_t gpr[16]; /* 整数寄存器，x86 系统现场提供前八项。 */
    uint64_t pc; /* GUEST 实际续行或故障地址。 */
    uint32_t eflags; /* GUEST 原始标志，含 TF。 */
    uint8_t fx[512]; /* x87/SSE 的 FXSAVE 表示。 */
    uint8_t ymmh[256]; /* 有效 AVX 组的 YMM 高 128 位，按寄存器编号排列。 */
    runtime_cpu_segment_t segment[CONTEXT_ACTIVE_SEGMENT_COUNT]; /* 依次为 ES、CS、SS、DS、FS、GS。 */
} runtime_cpu_state_t;

```

#### GUEST 初始段接口

```c
/* 本线程 HOST，使用配对记录借出的真实 TEB。填写 ES、CS、SS、DS、FS、GS，
 * PE32 末尾另有默认 GDT 使用的 AMD64 代码段。调用方持有段数组至安装完成。 */
void context_guest_initial_segments(const BYTE *teb,
    runtime_cpu_segment_t segments[CONTEXT_INITIAL_SEGMENT_COUNT]);
/* HOST 本位数调用帧，只读取当前实际 CS 描述符，供新的 RUN 启动帧安装。 */
void context_current_code_segment(runtime_cpu_segment_t * out);
```

#### AMD64 SDK 现场入口

PE32 的 AMD64 context、异常投递和线程控制在各自的原生调用帧使用本机 SDK 对象。调用方持有按所需组取得的缓冲，系统布局和 XSTATE 由 AMD64 入口解释。PE32 侧的 CPU 数值和地址按原固定原型交付。当前线程交接使用相应 ntdll 的 `NtContinue(target, FALSE)`，暂停目标继续由相应 ABI 的 Get/Set 操作交付实际状态和调试组。 [现场安装与续行原语](#现场安装与续行原语) · [暂停目标的现场交接接口](#暂停目标的现场交接接口)

```c
/* wow64/context/native.h，AMD64。进程初始化时接收 PE32 模块 TLS 字段偏移和 XSTATE 掩码，
 * amd64_code 仅借用至返回。 */
void wow64_amd64_context_init(uint32_t slot_offset, uint32_t nx_cpu_offset,
    uint32_t nx_flags_offset, uint64_t xstate, runtime_cpu_segment_t *amd64_code);
/* 容量以字节计，覆盖 AMD64 本构建请求的最大现场。storage 由调用方持有。 */
ULONG wow64_amd64_context_length(void);
DWORD wow64_amd64_context_flags(void);
CONTEXT *wow64_amd64_context_initialize_storage(void *storage, DWORD flags);
/* SDK 对象和数值现场均只在当前调用内借用。 */
void wow64_amd64_context_guest_export(const runtime_cpu_state_t *cpu, CONTEXT *target);
void wow64_amd64_context_cpu_read(runtime_cpu_state_t *cpu, const CONTEXT *source);
/* 返回系统已交付的有效 AVX 组件，借用期随本次 AMD64 CONTEXT。无有效组件时返回 NULL。 */
void *wow64_amd64_context_active_avx(CONTEXT *context);
```

#### 初始段模板与线程绑定

`context_init` 取得承载 ABI 的共用用户段，PE32 的 `context_wow64_init` 再填入同一模板的实际 AMD64 代码段。模板在进程 InitOnce 返回后只读。`context_guest_initial_segments` 按本线程活动选择子取描述符，模板中的同一 GDT 描述符直接复用，其他选择子按本线程实际条目解析。分段接入时将实际 TEB 基址写入 FS/GS；PE32 的 FS 描述符也携带本线程 TEB32 基址。接口由 `context/state.h` 声明，`context_state.c` 实现。

### 系统布局与复制

CONTEXT 布局由 context 模块唯一持有。context_init 使用本构建 ABI 的 GetEnabledXStateFeatures 与 InitializeContext2 取得唯一的系统容量、安装组和 XSTATE mask，不查询另一位数布局。实际系统调用使用 DWORD 长度槽，结果扩展保存到 context_size。首次现场分配和 guest 执行均在初始化完成之后；common 不保存副本。

两种独立构建使用相同的本机 SDK 布局流程。PE32 的 AMD64 单元在 AMD64 初始化阶段通过已绑定的 x64 ntdll 取得本机 SDK 容量及实际 XSTATE 布局。后端的 XSTATE 交接范围为 legacy x87/SSE 与 AVX。

```c
/* SDK 补充的真实系统声明；只建立布局与 ContextFlags，其余寄存器内容未定义。
 * 实际调用帧直接调用此 API，并用 SetXStateFeaturesMask 选择所需组；
 * LocateXStateFeature 定位组件，不假设系统 XSTATE 与硬件 XSAVE 布局相同。
 * GetXStateFeaturesMask 取得实际有效组；缺席可见组按处理器初态处理。
 * Windows CONTEXT32 未表示的扩展组不能清零 Uc，也不能从转换物理寄存器补造。 */
WINBASEAPI BOOL WINAPI InitializeContext2(PVOID buffer, DWORD flags, PCONTEXT *context,
    PDWORD length, ULONG64 compaction_mask);
```

系统 API 的公开定义见 [InitializeContext2](https://learn.microsoft.com/en-us/windows/win32/api/winbase/nf-winbase-initializecontext2)、[GetEnabledXStateFeatures](https://learn.microsoft.com/en-us/windows/win32/api/winbase/nf-winbase-getenabledxstatefeatures)、[SetXStateFeaturesMask](https://learn.microsoft.com/en-us/windows/win32/api/winbase/nf-winbase-setxstatefeaturesmask)、[LocateXStateFeature](https://learn.microsoft.com/en-us/windows/win32/api/winbase/nf-winbase-locatexstatefeature) 和 [GetXStateFeaturesMask](https://learn.microsoft.com/en-us/windows/win32/api/winbase/nf-winbase-getxstatefeaturesmask)。

调用方在需要实际 Windows CONTEXT 的位置直接读取 `context_size`，取得本次真实调用帧的存储并调用 InitializeContext2；HOST 唯一现场使用配对环境拥有的堆存储，按实际目标系统格式初始化；SetXStateFeaturesMask 只选择本次消费者需要的组。容量查询时的 ERROR_INSUFFICIENT_BUFFER 是系统给出大小的正常结果，其余实际系统失败在发现处记录并按原失败边界终止。系统 CONTEXT 的大小和字段在这个外部边界解释，内部对象按承载布局，CPU 与地址数值保留真实宽度。当前线程主动安装经 `NtContinue` 由系统恢复，见 [NtContinue 与系统返回](../../windows/unwind.md#ntcontinue-与系统返回)。固定 Wine PE32+ 的普通 NX 可在异常分派末尾直接安装，见 [NX 落点](#nx-落点)。已暂停目标的采集和安装按[线程 handler](handler/thread.md#线程职责)使用实际目标的原系统线程现场入口。

### 现场导出、导入与 HOST 续行捕获

`CONTEXT_CAPTURE_X86` 生成 PE32 的 x86 捕获入口。`CONTEXT_CAPTURE_X64` 生成 PE32+ 和 PE32 WoW64 的 AMD64 捕获入口。

```c
/* 本位数 context 汇编；当前 HOST 调用帧，无项目锁、非 VEH。
 * 保存调用方返回 PC/SP、ABI 非易失现场与浮点控制，供系统从同一捕获点恢复续行。
 * x86 先采集 EFLAGS，再将段选择子零扩展到 32 位字段。AMD64 直接写入 16 位 CS 和 SS 字段。
 * 调用方持有 CONTEXT 和本次真实帧；按 returns_twice 规则保留续行所需局部值。 */
#if defined(_WIN64)
/* 首次返回值不消费。恢复到 context_run_guest 时，RAX 为 1 表示由 NX 直接恢复，
 * 该 HOST 续行负责保存 GUEST TEB 并安装 HOST TEB。 */
uintptr_t context_host_capture(CONTEXT *out) __attribute__((returns_twice));
#else
void context_host_capture(CONTEXT * out) __attribute__((returns_twice));
#endif
/* PE32 的 AMD64 入口，与 PE32+ 从相同汇编模板产生。 */
void wow64_amd64_context_capture(CONTEXT *context) __attribute__((returns_twice));
/* context_state.c；当前调用帧 HOST/GUEST，无项目锁、非 VEH。
 * 从唯一 Uc 导出本构建 ABI 的安装 CONTEXT，按实际需要的有效组填写。
 * Suspend handler 跨线程导出时，目标已由 Windows 暂停；只读取逻辑 CPU，不运行目标。
 * 本接口映射普通安装组；暂停目标安装另从同一 Uc 读取虚拟调试寄存器并填入调试组。 */
void context_guest_export(uc_engine * uc, CONTEXT * out);
/* context_state.c；当前真实线程 HOST，无项目锁、非 VEH。
 * 将本线程有效 NX 输入合入调用帧已取得的 Uc 数值现场，安装到同一 Uc 并结束输入期限。
 * 调用帧保留合入后的值，供实际返回边界匹配和日志读取。 */
void context_guest_import_nx(uc_engine *uc, context_thread_env_t *env,
    runtime_cpu_state_t *cpu);
/* PE32 HOST 回到本次切出的帧时，消费已交付的 x86 NX 有效组并写入该帧的 CPU 值。 */
void context_resume_x86_nx(context_thread_env_t * env, runtime_cpu_state_t * cpu);
```

DLL 启动和暂停目标安装用 `context_guest_export` 导出现场。普通交接在 `runtime_execute` 中用 `context_cpu_write` 写入选好入口的 CPU 现场。VEH 和未处理通知在系统记录借用期内用 `context_cpu_read` 保存本次有效输入。PE32 的 x86 NX 交回后经 `context_resume_x86_nx` 合入本次切出已经取得的 CPU 值，保留未交付的组与寄存器高半部。首次接入与 PE32+ 的续行由 `context_guest_import_nx` 合入同一 Uc。线程 Get/Set 直接在目标 Uc 已导出的现场上调用系统格式转换函数。

```c
/* state.h；context_state.c 实现，VEH 输入保存及普通系统格式转换共用。
 * 不访问 Uc、不分配、不取得项目锁；返回此次读到的组。XSTATE 未交付 AVX 时清除该组。
 * cpu 已有的其它组保持原值。x86 段基址按实际 selector 取得，系统接口实际失败沿 common。 */
DWORD context_cpu_read(runtime_cpu_state_t * cpu, const CONTEXT * source,
    DWORD flags, uint64_t xstate);
/* target 已由实际调用方建立本位数系统布局、ContextFlags 和 XSTATE mask。
 * 只写请求的普通 CPU 组，不写调试组；CPU 和系统对象均只借用到返回。 */
void context_cpu_write(const runtime_cpu_state_t * cpu, CONTEXT * target);
/* context_state.c 私有；取得实际段属性与本位数 TEB 基址，无自有资源。 */
static void segment_read(runtime_cpu_segment_t *segment, WORD selector);
```

硬件保存区的 FXSAVE 位于字节区间 `[0,512)`，XSAVE 头位于 `[512,576)`，AVX 上半部位于 `[576,832)`。接收方按系统启用的 XSTATE 及来源有效组直接合入 `fx` 和 `ymmh`。

两条 AMD64 执行路径共用 SDK 基础组的读写，调用方提供该线程的 FS 和 GS 基址。XSTATE 仍按实际系统入口定位和选择有效组。

```c
/* context_amd64.h，AMD64 原型。只读写控制、整数、段和浮点请求组。 */
static inline void context_amd64_segment_read(runtime_cpu_segment_t *segment, WORD selector,
    gaddr_t base);
static inline void context_amd64_read(runtime_cpu_state_t *cpu, const CONTEXT *source,
    DWORD flags, gaddr_t fs_base, gaddr_t gs_base);
static inline void context_amd64_write(const runtime_cpu_state_t *cpu, CONTEXT *target);
```

PE32 的 `CONTEXT_INTEGER` 只提供 EAX、ECX、EDX、EBX、ESI 和 EDI，`CONTEXT_CONTROL` 提供 ESP 和 EBP。合入同一 Uc 时，每项只写对应通用寄存器的低 32 位，高 32 位由该 Uc 保留。单次 NX 输入槽只交付这些低位，不为高位提供数据。EIP 表示完整的 x86 续行地址，零扩展为 PC。公开寄存器写入仍按[寄存器别名规则](execute.md#公开虚拟寄存器与快照)处理。

PE32 的传输结构只读写 8 项整数、XMM 和 AVX 上半部。系统 `ExtendedRegisters` 与 `fx` 之间复制 512 字节，Uc 只从其中读写 x87 和 XMM0–7 等有效字段。AVX 上半部传输 128 字节。R8–15、XMM8–15 和 YMM8–15 上半部留在 Uc 中。PE32+ 读写 16 项。纯仿真模式变化及公开快照不经过本结构。

### x87 系统格式转换接口

以下声明归 `state.h`，算法唯一实现在 `src/backend/runtime/context/context_state.c`。context 的现场导入导出及 thread handler 的实际 Get/Set 共用同一算法，不能按调用方复制实现。FXSAVE 的压缩 tag、逻辑 ST 寄存器与系统 FNSAVE 表示不同；这是 Uc CPU 与外部系统格式之间的实际语义转换，不能以普通字节复制或 Windows CopyContext 替代。系统布局见 [FLOATING_SAVE_AREA](https://learn.microsoft.com/en-us/windows/win32/api/winnt/ns-winnt-floating_save_area)。

```c
/* 当前实际调用帧，HOST/GUEST 均可；无项目锁、无分配、无阻塞，非 VEH。
 * 输入为调用方已有 FXSAVE 的 512 字节；输出使用真实 x86 FLOATING_SAVE_AREA 布局。
 * 完整转换 x87 tag、80 位寄存器、控制/状态和 FIP/FDP；不运行 Uc 或样本。
 * 输入输出仅借用至返回，不切 ABI 或 HOST/GUEST，不产生额外失败结果。 */
#if !defined(_WIN64)
void context_fx_to_fnsave(const uint8_t * fx,
    FLOATING_SAVE_AREA * floating);
/* 相同线程、锁和借用约束；把 x86 浮点请求合入调用方已有 FXSAVE。
 * 只更新 x87 对应字段，保留未请求的 SSE/AVX；输出仍由本次调用帧持有。 */
void context_fnsave_to_fx(uint8_t * fx,
    const FLOATING_SAVE_AREA * floating);
#endif
```

## NX 交接

NX 由系统在真实执行访问违例时进入后端 VEH。VEH 只认领满足归属条件的我方 NX，保存实际输入并改写系统恢复目标。系统在 GUEST 环境完成分派，再由目标续行完成同位数交接。承载 ABI 的入口归 `context/context_veh.c`，PE32 的 AMD64 入口归 `wow64/context/context_veh.c`。 [执行权限术语](../../architecture.md#术语)

PE32 的原承载链处理 x86 NX，AMD64 VEH 处理 AMD64 NX。两种来源遵循同一归属条件，AMD64 VEH 直接借用低表的已发布版本或查询 AMD64 高表。系统已发布 PE32 模块 TLS 时，两种来源都可沿既有 HOST 续行交回，或从首次受管 NX 接入。PE32+ 使用本机构建的 AMD64 分派链。完整边界见 [异常处理范围](exception.md#异常处理范围)。

Windows 调用样本 callback 时，其调用帧、栈、TLS、错误值及异常现场均属于 GUEST。在上述异常处理范围内，受管入口触发我方 NX 后，保存该 GUEST 现场并恢复 HOST，由同一 Uc 仿真 callback。callback 需要原生续行或返回 Windows 时恢复 GUEST，沿原调用帧继续。HOST 执行仿真器不改变 callback 的环境归属。

VCH 与 NX 交接的专项适配及审计范围见 [exception 的 VCH 适用边界](exception.md#vch-适用边界)，遇到实际样本后再分析，不作为当前设计缺陷。

```c
/* context_veh.c 文件私有；Windows 的实际 VEH 回调，本线程、实际系统 ABI。
 * info 及其记录为本次系统回调借用，不接手系统存储所有权。
 * 仅消费下图的我方 NX；回调按各自实际分派 ABI 编译。
 * 保存实际输入并改写系统恢复目标，
 * 不分配、不持项目锁、不运行 Uc，不认领其它原生异常。
 * 登记路径与此回调分开：后端按承载 ABI 持有 Windows 登记，叶锁只保护登记元数据；
 * Add/Remove实际失败须先释放叶锁，再记录后端错误并终止。
 * 非我方 NX 返回 EXCEPTION_CONTINUE_SEARCH；已完成输入保存及落点改写时
 * 返回 EXCEPTION_CONTINUE_EXECUTION，由 Windows 安装改写后的实际现场。 */
static LONG CALLBACK context_veh(EXCEPTION_POINTERS *info);
```

### NX 输入的保存与消费

VEH 在改写系统安装记录的 PC、SP 或标志前，按原 Windows CONTEXT 的有效组取得 HOST 随后实际导入所需的值。承载 ABI 的 VEH 直接写本线程 `nx_cpu` 和 `nx_flags`。PE32 的 x86 NX 交回后，HOST 在原续行上消费这份输入，将有效组合入这次切出的 `guest_cpu` 并清除输入有效组。本次调用方沿原流程消费该现场。PE32 的 AMD64 普通往返由 AMD64 VEH 写本次借用的 `guest_cpu`。PE32+ 的 HOST 续行与各来源的首次接入使用 TLS 输入合入 Uc。首次 AMD64 NX 由 AMD64 VEH 按本机 SDK 布局读取并填写 PE32 TLS；首次输入只在系统交付有效 AVX 组时包含 YMM 高半部。Uc 始终持有完整 GUEST 逻辑 CPU。

```c
/* runtime_host_tls_t.context 的 nx_cpu / nx_flags，列于 context_thread_env_t。
 * 配对环境建立后两端消费者直接访问同一块；GUEST 经 common_thread_tls() 与 offsetof 访问，不运行 Uc。
 * 承载 ABI 的 VEH 和首次 AMD64 NX 直接写本线程后端模块 TLS 的数值输入。
 * AMD64 VEH 使用 PE32 初始化提供的字段字节偏移。
 * 生产者按来源有效组填值，原CS/段已在CPU表示中，不另存ABI状态。
 * 已配对的 GUEST 直接写 HOST 权威块。uc_win_cpu_state_get 和 uc_win_cpu_state_set 供 VEH 外调用。
 * VEH返回后不再借用原EXCEPTION_POINTERS/CONTEXT；landing只消费已保存值。
 * HOST 仅替换来源有效组：PE32 x86 往返在原调用帧内合入 guest_cpu，
 * 首次接入与 PE32+ 的 HOST 续行合入同一 Uc。缺席组沿原值。
 * 导入后本次输入结束，不留系统记录指针或另设active/completed标志。 */
```

AVX 缺席初态、WoW64 系统格式缺席扩展寄存器等具体合并规则仍归 [系统布局与复制](#系统布局与复制)。保存必要来源值与按有效组合入不增加原有采集范围，不分配、不持锁、不执行样本；内部取址错误不转换成 NX 保存失败结果。

当前模块 TLS 的存在依据 [PE TLS 机制](https://learn.microsoft.com/en-us/windows/win32/debug/pe-format#the-tls-section)。[VEH 回调](https://learn.microsoft.com/en-us/windows/win32/api/winnt/nc-winnt-pvectored_exception_handler)及 [EXCEPTION_POINTERS](https://learn.microsoft.com/en-us/windows/win32/api/winnt/ns-winnt-exception_pointers) 定义本次输入，但未给出资源取得及后续 landing 期间仍可借用原指针的期限保证；本契约在回调借用期内消费来源值，不依赖该额外期限。

```mermaid
flowchart TD
    AV["本后端异常处理范围内的执行访问违例"] --> OWN{"我方撤 X；实际为执行访问<br/>故障地址对应实际 PC<br/>属于受管可执行范围<br/>真实页已提交、无 guard、无实际 X？"}
    OWN -->|否| WINDOWS["继续 Windows 搜索<br/>不恢复 guest 修改的字节或权限"]
    OWN -->|是| SAVE["VEH：按 flags 和 XSTATE mask 保存有效 CPU 组"]
    SAVE --> HOST{"已有 HOST 续行？"}
    HOST -->|是| PLATFORM{"固定 Wine PE32+？"}
    PLATFORM -->|是| DIRECT["系统直接恢复原 HOST CPU 现场和栈<br/>原续行保存 GUEST TEB 并安装 HOST TEB"]
    PLATFORM -->|否| TRANSFER["系统恢复到同位数 landing<br/>landing 安装原或等效 HOST 现场及环境"]
    HOST -->|否| FRAME["系统恢复到首次落点，建立本次 HOST 调用帧<br/>已有 Uc 时复用线程资源和唯一 Uc<br/>尚无 Uc 才按首次接入取得资源"]
    FRAME --> FIRST["恢复首次 HOST 现场并进入入口<br/>消费同一后端模块块中的必要输入"]
    TRANSFER --> IMPORT["HOST：消费本次有效组<br/>PE32 x86 NX 合入原调用帧，再由调用方消费"]
    DIRECT --> IMPORT
    FIRST --> IMPORT
```

| 位置 | 允许动作 / 边界 |
|---|---|
| VEH | 保存本次现场并改写系统恢复目标。PE32 的 AMD64 普通往返写借用的 HOST CPU 值。承载 ABI 的 VEH 和首次 AMD64 接入写本线程后端 TLS 的数值现场及有效组 |
| 固定 Wine PE32+ 的原 HOST 续行 | 系统完成分派并恢复原 HOST 现场和栈后，在调用任何函数前保存 GUEST TEB 并安装 HOST TEB |
| landing | 已有 HOST 续行时安装与 NX 来源同位数的原或等效 HOST 现场及环境。首次接入时按[线程接入流程](thread.md#首次线程接入与资源回收)取得或复用配对资源及 HOST 栈，并建立本次同位数 HOST 入口。PE32 的 AMD64 首次落点使用 TLS 输入中的 WoW64 工作寄存器 |
| guest 自改系统模块 / 权限 | Windows 与 guest 处理；后端不恢复字节或保护 |

```c
/* wow64/context/context.c。AMD64 VEH 借用系统现场，填写首次数值输入并返回有效组。 */
static DWORD save_first_nx(runtime_cpu_state_t *cpu, const CONTEXT *source);
/* 取得 PE32 线程资源。交接汇编借用 work 中本次的 R13、R14、R15 至返回。
 * 返回配对对象所持的 TEB32 环境保存值，供首次原生 HOST 安装。 */
context_teb_views_t *wow64_call_x86_first_thread_open(const uint64_t *work);
context_teb_views_t *context_wow64_first_thread_open(void);
```

初始化由 PE32 交付 `context.wow64`、`context.nx_cpu` 和 `context.nx_flags` 相对系统模块 TLS 块的字段偏移。AMD64 VEH 由实际 TEB32 系统 TLS 原表和后端索引定位该块。系统尚未发布模块 TLS 时，固定 Wine 继续系统分派。见[初始化顺序](../L3-loader/init.md#初始化顺序)。

### NX 落点

固定 Wine 的 PE32+ 承载 VEH 使用 common 发布的 `common_platform_wine`。本线程已配对且 `host_context->ContextFlags` 表示已有 HOST 续行时，VEH 先保存 GUEST 有效组，再将系统交付记录的 PC、SP、CS、SS、EFLAGS、ABI 非易失通用寄存器和原续行所需的浮点现场设置为已捕获的 HOST 值。记录的有效组、调试字段及扩展 XSTATE 原样由系统消费。VEH 通过易失的 `RAX` 向 `context_host_capture` 的原返回点交付 NX 来源信号。HOST 切出时将保存槽中的信号置零，沿 `NtContinue` 的正常恢复使用该值。VEH 返回 `EXCEPTION_CONTINUE_EXECUTION`，系统在 GUEST 环境完成分派，并在分派末尾一次安装续行。随后 `context_run_guest` 在原 HOST 栈上内联保存 GUEST TEB、安装 HOST TEB，再结束该续行并由原流程导入 GUEST 现场。

原生 Windows 的 PE32+、PE32 和固定 Wine PE32+ 的首次接入由 VEH 将系统安装记录的 PC 改写为与来源 ABI 配套的落点。PE32 的 x86 落点以 x86 SDK 现场交回，AMD64 落点以 AMD64 SDK 现场交回。无可恢复 HOST 续行时，分别进入各自的首次落点。首次 AMD64 落点由系统恢复至原 GUEST 栈，在 VEH 外取得线程资源并用同位数 `NtContinue` 安装 AMD64 HOST 入口。进入 HOST 后，沿固定 ABI 到达 PE32 的线程入口并直接导入同一份 TLS 数值输入。

PE32 的 AMD64 VEH 先保存原 GUEST CPU 有效组，再设置恢复记录的 `RIP`、`RSP` 和 `RCX`。`RSP` 在原 GUEST 栈上提供 AMD64 C 入口的返回槽和 32 字节 shadow space。普通交回以 `RCX` 交付配对环境，由 `wow64_amd64_context_landing` 安装原或等效 HOST 现场。首次接入以 `RCX` 交付已定位的 PE32 模块 TLS 块。首次取得线程资源的 x86 调用和进入 x86 HOST 的首次现场均使用该输入中的 `R13`、`R14`、`R15`，使实际 x86 API 的系统转换继续使用原 WoW64 工作帧。系统整数组缺席时，落点所用的这三个值置零，Uc 合入仍遵循有效组。Windows 完成分派后直接进入相应的 C 入口，入口将无调用者的返回槽置零。

首次 AMD64 落点用线程接入取得的 HOST 栈范围及保证栈大小设置 HOST TEB64 的栈字段。已建立 AMD64 环境时，安装此前保存的 HOST TEB64 `LastErrorValue` 和 `LastStatusValue`，包括原 Uc 已关闭后的再次接入。首次在 GUEST 建立 AMD64 环境时，当前 TEB64 属于 GUEST，HOST TEB64 的两个错误值从零开始。

```c
/* context.h；VEH 将系统安装记录的 PC 改写为本落点入口，SP 保持本次 GUEST 栈。
 * 在 VEH 外运行，只消费本次已保存输入。
 * 已有 HOST 续行时调用 context_switch 安装本 ABI 的 HOST 现场及环境；
 * 无 HOST 续行时进入 context_first_landing，建立本次真实 HOST 调用帧。 */
void context_landing(void);
/* context.h；由 context_landing 在没有 HOST 续行时进入，
 * 当前为 GUEST 栈、VEH 外、无项目锁。
 * 复用或取得 HOST 栈、配对环境（新建时 origin 为 GUEST）和定位槽，
 * 准备首次 HOST 现场后调用 context_switch 进入 HOST，由 runtime_thread_entry 导入本次输入。
 * 永不返回；资源取得失败沿 common 致命边界。 */
__declspec(noreturn) void context_first_landing(void);

/* wow64/context/context.c 私有。系统分派完成后在 GUEST 栈直接进入，
 * env 借用至本次 HOST 续行安装。 */
static __declspec(noreturn) void wow64_amd64_context_landing(wow64_thread_context_t *env);
/* 同文件私有。借用本线程的 PE32 模块 TLS 块取得首次 NX 输入及线程资源。 */
static __declspec(noreturn) void wow64_amd64_context_first_landing(const BYTE *block);
```

### VEH 链维护

承载 ABI 的 VEH 句柄和叶锁归原链管理。链首维护由同 ABI 的受监控 RtlAddVectoredExceptionHandler 触发。PE32 的 AMD64 往返 VEH 由 AMD64 context 初始化登记。注册、链首维护和普通异常分派在当前所属端执行；实际 Add/Remove 失败释放叶锁后经后端诊断日志记录并终止。登记与回调的锁边界在上方完整回调声明中区分；真实登记失败的记录与终止见 [common](../L1-common/trace.md#致命终止)。

```c
/* context.h；实现归 context_veh.c，每个后端仅登记承载 ABI 的链句柄。
 * 初始化线程 HOST、非 VEH，在 region_init 之后、guest 执行前由 context_init 调用一次。
 * 此入口登记承载 ABI 的链。返回实际 Add 结果；失败由调用方记录并终止。 */
bool context_veh_register(void);
/* context.h；实现归 context_veh.c；仅承载 ABI 的 handler 调用，使用所属链句柄和叶锁。
 * 当前所属端、实际系统 ABI；非 VEH，不分配、不运行 Uc。
 * 由本 ABI 的真实调用帧在 RtlAddVectoredExceptionHandler 真实登记成功且 First 非零后
 * 直接调用，将所属 Windows 链上的后端 VEH 重新置首；登记失败或 First 为零时调用方不调用。
 * 实际 Add/Remove 失败按 VEH 登记失败边界处理：先释放叶锁，再记录并终止。 */
void context_veh_rehead(void);
```

[handler/thread 的 VEH 链首维护](handler/thread.md#veh-链首维护)中，RtlAddVectoredExceptionHandler 真实登记成功且 First 非零后调用 `context_veh_rehead`，First 非零的系统语义见 [AddVectoredExceptionHandler](https://learn.microsoft.com/en-us/windows/win32/api/errhandlingapi/nf-errhandlingapi-addvectoredexceptionhandler)。初始化线程在 `region_init` 之后、guest 执行前经 `context_init` 调用 `context_veh_register` 登记本 ABI 的链句柄，见[初始化顺序](../L3-loader/init.md#初始化顺序)。

## 原子指令入口

下列本位数汇编入口由 [atomic](memory/atomic.md#原子值与比较交换声明)消费，执行对应宽度的真实 CAS；访问结果及异常语义由 atomic 定义。

```c
/* 普通本位数 C ABI：地址、compare、value、observed 属于实际调用帧。
 * compare/value/observed 使用 runtime_atomic_value_t 的完整布局，归 atomic 文档。
 * 原生异常沿 Windows 处理；不供普通读写预查。 */
extern const uint8_t context_atomic_cas_1[];
extern const uint8_t context_atomic_cas_2[];
extern const uint8_t context_atomic_cas_4[];
extern const uint8_t context_atomic_cas_8[];
#if defined(_WIN64)
extern const uint8_t context_atomic_cas_16[];
#endif
```

## 状态、所有权与期限

```mermaid
flowchart LR
    INIT["context_init"] -->|唯一写入| LAYOUT["进程期系统布局事实<br/>context_size / flags / xstate"]
    LAYOUT -->|只读| INSTALL["实际分配、转换和安装调用点"]
    TLS["本线程 runtime_host_tls_t.context"] -->|持有| ENV["两端非 TLS 环境保存值<br/>栈地址仅借用"]
    TLS -->|持有| HOST["每次唯一活跃 HOST 现场<br/>SDK 存储按实际模式使用"]
    TLS -->|持有| INPUT["同线程 NX 数值现场及有效组"]
    VEH["VEH"] -->|填入来源有效组| INPUT
    INPUT -->|HOST 导入同一 Uc 后结束本次有效期| CPU["Uc 的 GUEST 逻辑 CPU"]
    FRAME["实际交接调用帧"] -->|持有，仅借用至交接完成| TEMP["临时 runtime_cpu_state_t / 系统 CONTEXT"]
    IMAGE["后端映像"] -->|映像期持有| CHAIN["VEH 链句柄、叶锁及原子指令入口"]
```

配对资源的取得、锁及回收见[配对环境建立与回收](#配对环境建立与回收)；现场内容范围见[现场范围](#现场范围)。

## 失败边界

| 条件 | 处理与边界 |
|---|---|
| `context_init` 布局或入口准备失败 | 在发现处经后端诊断日志记录并终止（见 [common 致命终止](../L1-common/trace.md#致命终止)） |
| `context_env_open` 身份句柄取得失败 | 释放 `host_allocation`，在发现处经后端诊断日志记录原系统错误并终止 |
| `InitializeContext2` 容量查询 | `ERROR_INSUFFICIENT_BUFFER` 是系统给出大小的正常结果；其余实际系统失败在发现处记录并按原失败边界终止 |
| `NtContinue` 实际返回到任一方向的安装调用点 | 恢复来源环境，在发现处按当前实际 ABI 记录目标端和原 NTSTATUS，经 [common 致命终止](../L1-common/trace.md#致命终止)结束进程 |
| VEH 查询候选受管 NX 的页状态失败 | 认领前，承载 ABI 记录 `VirtualQuery` 的 Win32 错误并终止。PE32 的 AMD64 VEH 通过 `RtlRaiseStatus` 提交 `NtQueryVirtualMemory` 的原 NTSTATUS |
| VEH 遇到非我方 NX | 返回 `EXCEPTION_CONTINUE_SEARCH`，交 Windows 搜索；不恢复 guest 修改的字节或权限 |
| VEH 登记或摘除（Add/Remove）失败 | 先释放叶锁，再经后端诊断日志记录并终止，不发布部分登记 |
| 系统未处理异常通知 | 经同一环境切换返回原 UC 错误通道；不表示展开或调用已完成，保留 pending，见 [真实调用返回与异常](execute.md#真实调用返回与异常) |
