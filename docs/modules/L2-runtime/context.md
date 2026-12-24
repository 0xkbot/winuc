# 线程上下文与现场交接

context 定义 HOST/GUEST 的唯一线程上下文切换、CPU 与系统现场转换及 NX 交接。PE32 已配对线程的普通原生往返支持 x86 和 AMD64，PE32+ 使用本机构建的 AMD64 路径。两端分别持有独立栈和环境。[纯仿真中的译码变化](execute.md#同一-uc-的逻辑执行模式)延续同一 GUEST 逻辑 CPU。本页维护 `context.c`、`context_state.c`、`context_veh.c` 和原生汇编入口的契约。

本模块通过 `context.h` 交付共享声明；线程 TLS 实例、线程入口、Uc CPU 数据接口及 region 查询由其所属模块定义。两种位数分别编译本位数 C 与汇编代码。

## 用途

| 目标实现 | 本模块内的职责 |
|---|---|
| context/context_state.c | Uc CPU、系统现场格式及平台初态 |
| context/context.c | 配对非 TLS 环境、HOST 续行与唯一 context_transfer |
| context/context_veh.c | 保存 NX 必要输入，VEH 外恢复 HOST |

context 承接当前真实线程的现场与线程环境：正在执行的 HOST/GUEST 续行通过 `context_transfer` 交接，CPU 现场、系统布局、必要 TEB 保存值、HOST 续行与 NX 输入都在本篇定义。当前真实线程已建立配对的 HOST/GUEST 后端环境（尚无配对时由[首次线程接入](thread.md#首次线程接入与资源回收)在 VEH 外建立），系统布局与入口在 guest 执行前由 `context_init` 准备完成。

本页与 [execute](execute.md#唯一环境切换契约) 的边界：execute 定义公开执行入口、宿主续行由哪个真实调用帧持有、停止继续与实例资源期限；context 定义切换顺序、现场存储与安装、完成边界及线程环境字段。上下文基础见[线程上下文基础](../../architecture.md#线程上下文基础)；后端 TLS 定位见 [thread](thread.md#后端-tls-定位)。

导航：[配对环境](#配对环境建立与回收) · [线程上下文切换](#线程上下文切换) · [CPU 与平台声明](#cpu-与平台声明) · [NX 交接](#nx-交接) · [原子指令入口](#原子指令入口) · [状态、所有权与期限](#状态所有权与期限) · [失败边界](#失败边界)

## 类型与接口

syscall 是实际 ABI 不同的特殊函数调用，与普通 API 共用 call 的调用准备、handler、日志记录和返回观察，也共用这里的线程上下文切换。系统调用在 GUEST 按实际 ABI 执行，系统正常返回后从实际调用点的下一条指令继续；到达受管代码时，既有 NX 路径保存实际现场并恢复 HOST。context 不持有系统调用专用返回出口、按 SP 匹配的续行队列或用于恢复原调用的日志状态，完整执行与返回边界见 [系统调用](api.md#调用与返回控制流)。

### 转移入口声明

```c
typedef struct runtime_thread_record runtime_thread_record_t;
/* 无项目锁、非 VEH；thread/next 仅本次借用，来源 CPU 已由实际生产者保存。
 * next 使用本构建 CONTEXT 布局，目标线程同步与生命周期归调用方。
 * 当前线程成功安装后不沿本次调用返回；已暂停目标成功返回且保持系统挂起。
 * 普通 GUEST 安装不含调试组，暂停安装包含调试组；GUEST TF 随现场恢复。
 * 两端独立环境及唯一 HOST 槽的保存/安装见下文图，寄存器范围见现场范围。
 * 不分配、不访问 Uc、不解释业务参数、不改系统 TLS 根；实际采集/安装失败沿 common。 */
void context_transfer(runtime_thread_record_t * thread, bool to_guest, const CONTEXT * next);
```

`to_guest` 为 `true` 时安装 GUEST，为 `false` 时安装 HOST。`next` 交付目标的 `CS`、PC、SP 和有效寄存器组；两端的环境值由该线程的配对记录定位。来源 CPU 由切出点或系统异常帧提供。安装当前线程时，成功续行从 `next` 的 PC 开始；安装已暂停目标时，成功只交付已安装的现场，目标仍由 Windows 保持挂起。

PE32 已配对线程的主执行循环使用以下 WoW64 入口完成同一次交接。x86 和 AMD64 系统现场分别由本 ABI 的编译单元解释。

| 方向 | 实际入口 | 完成边界 |
|---|---|---|
| HOST → AMD64 GUEST | `wow64_context_run(cpu, views, environment)` 从 Uc 导出的 CPU 现场准备 AMD64 目标 | 在原 HOST 栈捕获 AMD64 续行，保存 HOST 环境并安装 GUEST 环境，经 AMD64 `NtContinue` 到达目标 PC |
| HOST → x86 GUEST | `wow64_context_run_x86(cpu, views, environment, target)` 另借用已准备的 x86 系统现场 | 捕获同一个 AMD64 HOST 交接点，经 x86 `NtContinue` 到达目标 PC |
| 原生 GUEST → HOST | 对应 VEH 保存实际 GUEST CPU 后，系统续行到 `wow64_context_landing` 或 `wow64_context_landing_x86` | AMD64 落点保存 GUEST 环境并安装 HOST 环境，经 AMD64 `NtContinue` 到达原 HOST 捕获点；原 HOST 调用帧随后消费交回的 CPU 现场 |

### 配对环境建立与回收

context 配对 HOST/GUEST 的栈、错误值、x86 SEH 链和续行。Windows 维护本真实线程的系统 TLS 原表及所有模块数据块；样本、Python 和后端模块按各自系统索引访问不同数据块，其他 DLL 继续使用共享系统环境。配对不构造另一套系统 TLS，不更换真实 TEB 的静态 TLS 根，不绑定系统 TLS 锁、分配器或私有更新入口。

主 EXE 的槽 0 寻址由 thread 的[固定样本寻址表](thread.md#静态-tls-寻址视图)承担，仅仿真 TEB 读取返回该表。真实 Windows 装载、扩容、模块通知和最终回收沿系统流程；系统机制依据见 [Windows TLS](../../windows/thread.md#静态-tls-表与所有权)。后端自有状态不使用 FLS，其存储、API 和回调生命周期沿系统原流程。

`origin` 只说明建立配对时实际栈、错误值和异常环境属于哪端，供另一端取得必要初值；不保留为长期状态，也不改变系统 TLS 归属。[common 定位槽](../L1-common/core.md#tls-定位声明) `common_host_tls_slot` 非空表示本线程已配对。配对建立时记录的 Uc 槽为空，之后由 [thread 登记和注销 Uc](thread.md#线程登记与回收)。同线程关闭再构造 Uc 沿用原配对环境和身份句柄。

```c
/* context_env_open 的本次输入，不在配对状态中保存。 */
typedef enum context_env_origin {
    CONTEXT_ENV_ORIGIN_HOST,   /* 初始化线程与公开构造线程，当前实际环境属 HOST。 */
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
    INIT["HOST：InitOnce 基础初始化<br/>早于 runtime_exception_init"] --> OH["context_env_open(ORIGIN_HOST)"]
    CTOR["HOST：其它线程公开构造<br/>common 定位槽为 0"] --> OH
    NX["GUEST：首次 NX 的 VEH 外 landing<br/>runtime_thread_open，尚未配对"] --> OG["context_env_open(ORIGIN_GUEST)"]
    OH --> ENV["保存来源非 TLS 环境<br/>建立另一端必要初值；origin 仅为本次输入"]
    OG --> ENV
    ENV --> ACQUIRE["锁外取得记录、身份句柄及 host_allocation<br/>InitializeContext2 定位 host_context，ContextFlags 清零"]
    ACQUIRE --> LOCAL["tls->record 借用记录<br/>common_host_tls_slot 指向本线程后端静态 TLS 对象"]
    LOCAL --> PUBLISH["身份叶锁内将记录插入全局线程链表"]
    PUBLISH --> HOLD["配对持有至解除配对<br/>Uc 关闭保留存储及两端环境"]
    HOLD --> CLOSE["DLL_THREAD_DETACH：自有资源消费者结束<br/>runtime_thread_detach → context_env_close"]
    CLOSE --> UNPAIR["身份叶锁内从全局线程链表摘除记录"]
    UNPAIR --> RELEASE["释放锁后回收 host_allocation 并清空现场指针<br/>关闭身份句柄，释放记录"]
    RELEASE --> CLEAR["清空 tls->record<br/>最后清空 common_host_tls_slot"]
    CLEAR --> SYSTEM["Windows 继续原通知及系统 TLS 回收"]
```

摘链后，新的身份查询无法再取得该记录。跨线程借用不延长记录寿命，目标线程的使用时机及同步仍归样本。系统 TLS 根与模块块归 Windows，context 仅借用其模块块存储后端环境。

建立配对时，`InitializeContext2` 失败直接经 [common](../L1-common/trace.md#致命终止) 诊断并终止，不单独释放 `host_allocation`。`DuplicateHandle` 失败则先保存系统错误码，释放线程记录和 `host_allocation`，再用原错误码诊断并终止。两种失败均发生在发布配对记录之前。

### 线程环境保存值声明

#### 非 TLS 线程环境的直接保存值

以下是[线程环境字段](#线程环境字段)中有实际交接消费者的直接存储，归 `runtime_host_tls_t.context` 字段（定义见下）。承载 ABI 的环境保存在 `views`，PE32 的 AMD64 原生往返还由 AMD64 单元维护 TEB64 字段。来源端切出时通过本处原生指针读取相应系统字段并保存，切入时按目标真实系统字段宽度安装。配对建立取得初值，状态跨公开停止保留，随线程环境结束；地址字段只借用系统对象，不转移资源所有权。

```c
/* context.c 中 runtime_host_tls_t.context 字段的类型（runtime.h 引用，runtime_host_tls_t 定义见 [thread 的后端线程 TLS 统一布局](thread.md#后端线程-tls-统一布局)）；HOST 承载版本随唯一块定义。
 * 配对环境建立时取得各端初值；来源端切出时采集即时值，目标端切入时读取并安装。
 * context_transfer 消费；Suspend/Resume handler 借用同一目标模块块处理已暂停线程的环境。
 * 数据跨公开停止及 Uc 关闭保留，随本线程环境回收。
 * 不保存系统静态 TLS 根；系统表及模块块沿 Windows 原流程，样本表归 thread。
 * 栈地址仅借用；采集与安装不持项目叶锁、不分配，不增加空值兜底或可读性预检。 */
typedef struct context_teb_values {
    gaddr_t stack_base, stack_limit, deallocation_stack;
    uint32_t guaranteed_stack, last_error, last_status;
} context_teb_values_t;

typedef struct context_teb_views {
    context_teb_values_t host, guest;
#if !defined(_WIN64) || defined(WINUC_WOW64_NATIVE)
    gaddr_t host_exception_list, guest_exception_list;
#endif
} context_teb_views_t;

typedef struct context_thread_env {
    context_teb_views_t views;
#if !defined(_WIN64)
    gaddr_t wow64; /* AMD64 单元拥有的环境地址，首次需要该原生环境时取得。 */
#endif
    void * host_allocation;
    CONTEXT * host_context;
    runtime_cpu_state_t context_nx_cpu;
    DWORD context_nx_flags;
} context_thread_env_t;
```

context_transfer 在来源端环境仍安装时采集实际需要的非 TLS 字段，再安装目标端对应值与 CPU 现场。系统静态 TLS 根始终由 Windows 维护，不保存根快照，也不在切换时更换。仿真 TEB 的样本寻址和显式根写入归 [thread](thread.md#静态-tls-寻址视图)。业务函数不逐次保存恢复 LastError 或 LastStatusValue；字段访问不分配、不运行样本，内部取址错误不包装为环境读取失败。

每真实线程的 HOST 和 GUEST 各有一份权威上下文。HOST 的 CPU 现场归 `context_thread_env_t.host_context`，GUEST 的逻辑 CPU 归唯一 Uc，非 CPU 环境继续使用两端各自的既有字段。普通交接、Suspend/Resume 都是同一上下文切换：保存来源、安装目标；差别仅在实际操作当前线程还是 Windows 已暂停的目标线程，完整原调用时序见[线程职责](handler/thread.md#线程职责)。Suspend 原调用成功后直接把目标 HOST 现场采集到唯一槽，再安装 GUEST；Resume 从同槽恢复 HOST，再调用原入口。不新增目标已在 GUEST 原生调用中的识别、保留或补救分支；同步和使用时机属于样本。

#### 系统 TLS 的寻址边界

HOST、GUEST 原生 API、loader 和异常分派使用真实系统 TLS 表；样本与宿主模块的数据块由系统模块索引区分。仿真主 EXE 通过固定样本表访问同一个系统样本块，别名表不安装到真实 TEB。系统后续更换原表时，样本表所借用的样本块保持其原模块及线程生命周期；context 不介入更新、锁、分配或回收。

首次 NX 的输入在改写恢复现场前保存到当前已加载后端模块的唯一 TLS 块；VEH 外建立配对后继续消费同一存储。`common_host_tls_slot` 只提供该后端元数据地址，不表示另一套系统 TLS，也不要求移动 NX 输入。来源端其他 TEB 初值须在安装 HOST 前取得，不能把 HOST 安装后的值反当作 GUEST 初值。


### 环境安装的实现声明

这些步骤只保存和安装本篇已经定义的 TEB 字段，不接管系统 TLS。`context_transfer` 在环境保存、安装后，当前线程直接调用 NtContinue；已暂停目标使用 SetThreadContext。当前安装实际返回时先恢复来源环境，再记录并终止；远程安装实际失败沿同一 common 致命边界处理。

```c
/* context.c 私有；强制内联，不分配、不取得锁，不调用其它系统或业务入口。
 * guest 选择本次正在保存/安装的字段组，不作为长期状态保存。 */
static inline __attribute__((always_inline)) void environment_save(context_thread_env_t * env, bool guest, const BYTE * teb);
static inline __attribute__((always_inline)) void environment_install(const context_thread_env_t * env, bool guest, BYTE * teb);
/* context.c 唯一定义，本位数汇编读取；直接来自同一 C 布局，没有另一份偏移表或布局验证。 */
const uint32_t context_host_offset = offsetof(runtime_host_tls_t, context.host_context);
const uint32_t context_record_offset = offsetof(runtime_host_tls_t, record);
/* 实际系统恢复入口，按本构建 ABI 使用。 */
NTSYSAPI NTSTATUS NTAPI NtContinue(CONTEXT * context, BOOLEAN alert);
```

### 暂停目标的现场交接接口

Suspend 原调用成功后和 Resume 原调用前，handler 在索引锁外调用以下适配入口。它们只承担已暂停目标的系统现场采集与准备，并调用同一个 `context_transfer` 保存、安装两端环境及目标 CPU；不拥有单独的 HOST 现场、生命周期或恢复协议。目标 TEB 和后端块按实际系统查询及本模块静态 TLS 索引定位，不复制系统 TLS 表。`host_context->ContextFlags` 表示所保存的有效 CPU 组，恢复消费后清零；它不表示挂起状态或次数。

```c
/* context.h：无项目锁、非 VEH。样本维持目标挂起与寿命。
 * suspend 采集已暂停 HOST 的 CPU/调试组，保存既有环境后安装 GUEST；
 * resume 安装同一 HOST 现场及环境，实际系统失败沿 common 致命边界。
 * 两者不改变系统挂起计数、不恢复执行。 */
void context_thread_suspend(runtime_thread_record_t * record);
void context_thread_resume(runtime_thread_record_t * record);
/* context.c 私有：ThreadBasicInformation 的本构建外部布局。 */
typedef struct context_thread_basic_information {
    NTSTATUS exit_status;
    PVOID teb;
    HANDLE process_id, thread_id;
    KAFFINITY affinity;
    LONG priority, base_priority;
} context_thread_basic_information_t;
/* 返回目标唯一后端块借用，并交付目标 TEB；不取得资源，系统失败沿 common。 */
static runtime_host_tls_t * context_thread_target(runtime_thread_record_t * record, BYTE ** teb);
/* 本构建链接器提供的Windows静态TLS模块索引，读取目标真实系统表，不另存索引。 */
extern unsigned long _tls_index;
```

## 线程上下文切换

### 已配对线程的 AMD64 原生往返

PE32 的已配对线程从 `runtime_execute` 进入原生目标时，沿固定原型在原 HOST 栈上进入同一个 AMD64 交接点。该点按实际 AMD64 ABI 捕获本次唯一的 HOST 续行。x86 GUEST 使用 x86 SDK `CONTEXT` 和 x86 ntdll 的 `NtContinue`，由真实 WoW64 工作帧安装目标。AMD64 GUEST 使用本机 SDK `CONTEXT` 和原生 `NtContinue`。GUEST 继续使用实际调用帧及配对栈。

两种 VEH 各自按系统交付的真实来源宽度保存有效组。有本次 AMD64 HOST 续行时，二者均写入原 HOST 帧持有的同一 `runtime_cpu_state_t`。x86 输入更新其已表示的寄存器低位，AMD64 输入交付有效组的完整宽度。系统离开 AMD64 VEH 后直接续行到 AMD64 落点；x86 落点沿原 GUEST 栈远转移到同一处。落点保存 GUEST 环境、安装 HOST 环境，并调用 AMD64 `NtContinue` 恢复本次保存的 HOST PC、SP 和寄存器，到达捕获点时完成 GUEST → HOST 上下文切换。随后 AMD64 HOST 交接函数按原 ABI 返回 x86 调用帧，同一 Uc 继续执行。

WoW64 扩展在同位数落点交接 HOST 和 GUEST。进入原生 GUEST 时按目标位数选择 HOST 交接点，NX 交回时按实际 GUEST 来源位数安装 HOST 落点。需要另一位数的 HOST 现场时，沿本次实际 HOST 调用帧转换 `CONTEXT`，在同位数落点完成交接后继续原 HOST 调用链。 [同位数 HOST/GUEST 交接](../../wow64-design.md#32-分模式的-host-槽与实际续行) [HOST 跨位数现场转换](../../wow64-design.md#host-跨位数现场转换函数)

PE32 `execute` 交付本次可写的 `runtime_cpu_state_t`、配对的 TEB32 保存值与静态 TLS 的原生环境地址槽。x86 入口另借用已按实际路径形成的 x86 `CONTEXT`。AMD64 侧按实际 TEB32 关系和模块 TLS 布局定位环境。安装 x86 GUEST 时保持 TEB64 系统工作栈的实际边界，交换已隔离的错误值。安装 AMD64 GUEST 时使用对应的完整 TEB64 保存值。恢复 HOST 时还原本次安装的范围。首次 x86 线程接入、局部 x86 同步访存和异步挂起仍按各自实际保存格式消费。

PE32 使用线程的系统 TEB32 关系即时定位 TEB64，供逻辑 CPU 的平台段初态及仿真访存消费。仿真访问落在 TEB64 的已隔离字段时，由 AMD64 context 读写同一份 GUEST 环境。首次需要该环境时以实际 TEB64 的栈字段为初值，错误值各自起始。新建或更换 PE32 GUEST 栈只初始化 TEB32。早于首次切出的 GUEST 字段写入由后续 AMD64 切换直接安装，原生返回时继续保存实值。字段范围和普通真实访存边界见 [真实地址访存模型](memory/uc_memory.md#真实地址访存模型)。

```mermaid
flowchart LR
    CPU[PE32 Unicorn 的同一逻辑 CPU] --> H[原 HOST 栈的 AMD64 交接帧]
    H --> N[按目标 CS 使用实际 NtContinue]
    N --> G[真实函数及其返回帧]
    G --> V[x86 或 AMD64 VEH 保存来源有效组]
    V --> R[恢复捕获的 HOST 续行]
    R --> CPU
```

HOST/GUEST 是同一真实线程上的两套独立线程上下文。切换保存来源端的即时环境，安装目标端的实际系统现场、独立栈和环境，到达目标 PC 时完成。PE32 的 AMD64 目标由 AMD64 SDK 类型及原生恢复入口消费。

HOST 现场由实际调用帧捕获，GUEST 安装输入来自唯一 Uc，NX 输入来自系统已捕获的实际异常现场。Windows/Wine 继续维护普通调用、异常、展开和 WoW64 系统转换。

### AMD64 仿真故障的原生投递

PE32 `execute` 从已有内层退出取得故障记录和同一 Uc 的 AMD64 数值现场。`wow64_context_raise` 在原 HOST 帧内准备 AMD64 故障现场及本次 GUEST 安装现场。故障现场保留样本 PC、SP、寄存器及实际有效组，安装现场把续行定位到固定 GUEST 投递调用点。AMD64 `NtRaiseException` 消费故障记录和故障现场，系统负责后续分派、展开及恢复。样本到达受管页时，经既有 AMD64 NX 交回同一 Uc。

### 统一内部接口与外部调用边界

普通内部结构、指针、CONTEXT 和外部参数使用编译该调用点的 ABI。GUEST 地址与寄存器保留其数值宽度。PE32 代码通过固定原型交付本次输入，AMD64 单元解释其本机布局的系统对象。

| 边界 | 处理内容 |
|---|---|
| HOST 内部与系统调用 | 同位数函数直接调用，跨位数函数使用[固定的双向 ABI 入口](../../wow64-design.md#双向-abi-交接代码)。WoW64 系统转换由 Windows/Wine 完成 |
| GUEST API / handler | 按实际目标地址关联同 ABI handler 和签名，直接使用该版本的真实原型 |
| Windows、CRT、COM 参数 | 按真实外部布局转换字段；原 x86 导入地址不能作为 x64 入口执行 |
| HOST/GUEST 交接 | 在 context_transfer 内保存来源并恢复目标的实际模式、独立栈与环境 |
| 系统 CONTEXT / TEB | 按所属端实际布局处理必要字段，不把两种系统布局扩散为两套内部对象或独立 ABI 转换协议 |

普通内部指针与 SDK 原型按各自实际 ABI 声明。GUEST 地址数值不先转为承载指针再扩展；只有实际消费地址的代码才构造所需原生指针，不增加来源标记、窄化预检或指针副本。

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

GUEST 安装和异常现场只选择各自实际需要的支持组；普通 context_transfer 的 GUEST 安装不含调试组，Suspend 对已暂停线程的 GUEST 安装包含调试组。NX 输入按原 Windows CONTEXT 的有效组、ContextFlags 与 XSTATE mask 采集，恢复 HOST 后才合入 Uc，不覆盖 Uc 的虚拟调试寄存器。未处理异常通知只消费系统交付的有效组，不为通知补采无人使用的全量快照。系统 CONTEXT 能表达的字段差异留在实际安装边界，不等同于第二套转换逻辑。原系统异常指针只在本次调用借用期内使用，不在交接后保留；暂停现场与普通 HOST 续行共用唯一存储，由 Resume 消费。ABI 依据：[x64 调用约定](https://learn.microsoft.com/en-us/cpp/build/x64-calling-convention)、[x86 参数传递约定](https://learn.microsoft.com/en-us/cpp/cpp/argument-passing-and-naming-conventions)。

### HOST 现场的唯一存储

每次交接只恢复本线程的一条真实 HOST 调用链。PE32 主执行循环使用 WoW64 环境的实际 AMD64 捕获，PE32 的 x86 首次入口、局部同步调用及暂停采集使用 `runtime_host_tls_t.context.host_context`。PE32+ 在 `host_context` 使用本机 AMD64 格式。每次只激活实际捕获的现场，消费后清除其 ContextFlags。GUEST 逻辑 CPU 归唯一 Uc，续行有效期受实际帧约束。

```mermaid
flowchart TD
    PAIR["配对：取得承载 ABI 现场，PE32 按需准备 AMD64 环境"] --> EMPTY["线程期存储存在，ContextFlags 为 0"]
    EMPTY --> ORDINARY["HOST 真实调用帧：按 ABI 捕获续行"]
    EMPTY --> SUSPEND["已暂停目标：采集被中断指令的完整必要 HOST 现场"]
    ORDINARY --> VALID["实际使用的槽保存有效 CPU 组<br/>真实 HOST 帧仍须存活"]
    SUSPEND --> VALID
    VALID --> NX["NX landing / 实际交回 / 未处理通知<br/>安装同一 HOST 现场，恢复原调用帧"]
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

切换接口选择目标端，保存来源端的即时环境，并安装目标端环境和调用方已准备的系统现场。来源端就是本真实线程上的另一端；两端环境存储由 TLS 直接定位。系统 CONTEXT 中的 SP 用于恢复目标端独立栈，不表示业务函数的参数栈；函数参数、对齐和返回帧由恢复后的普通调用点处理。

初次进入、NX、实际返回及系统未处理通知共用线程上下文切换。系统格式与恢复入口的差异留在实际安装边界。PE32 普通 HOST 续行在实际 AMD64 交接点恢复，GUEST 由实际目标的位数选择系统入口。见[线程上下文切换](#线程上下文切换)。

普通数据处理不建立 GUEST→HOST 同步服务帧。资源所有者与代码 ABI 只决定数据期限和实际布局；当前 handler 直接完成所需工作，见[数据访问与执行上下文](../../architecture.md#数据访问与执行上下文)。

### 现场安装与续行原语

切换接收目标线程配对记录、目标端和调用方已准备的系统 CONTEXT，其中 PC 指定续行，SP 属于目标端自己的独立栈。两端环境值由 TLS 直接持有，GUEST 按[后端 TLS 定位](thread.md#后端-tls-定位)借用同一份 HOST 后端元数据。来源现场由实际生产者提供；恢复后需要调用函数时，参数和函数调用帧由该处普通调用点准备，不由环境切换入口编排。接口及完整失败边界见 [转移入口声明](#转移入口声明)。

HOST 切出前在实际调用帧捕获续行；恢复时安装同一份现场，随后直接沿原函数流程继续。NX 使用 Windows 已捕获的现场，实际交接处在普通 C helper 覆盖寄存器前取得所需结果。

HOST 续行与 GUEST 现场的保存范围及 ABI 依据见[现场范围](#现场范围)。

系统 CONTEXT 使用目标的真实格式，实际安装入口恢复目标 PC/SP、寄存器和环境。Windows 继续维护 WoW64 服务工作栈及返回关系。见[WoW64 系统边界](../../windows/wow64.md#跨模式执行与-wow64)和[实际恢复边界](../../windows/unwind.md#恢复执行的实际边界)。

### CONTEXT 访问

本次 CPU 初态包含当前线程的 TEB、活动用户段选择子、段界限和访问属性，由 Unicorn CPU 初始化消费。PE32 另交付进程初始化时在真实 AMD64 帧取得的代码段描述符，供本实例建立默认 GDT。活动 CS 仍来自本线程的 x86 初态。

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
    capture[本次实际 HOST 帧捕获的 CONTEXT] --> restore[NX 落点经 context_transfer 恢复原 HOST 续行]
    restore --> continuation[恢复本次真实 HOST 调用续行]
```

#### GUEST 交回现场

来源现场由实际生产者提供。NX 按系统实际交付的来源位数保存有效组，恢复目标按已捕获 HOST 现场的位数选择。其它交接在本次真实调用帧取得必要结果。完整输入及有效期见 [NX 输入的保存与消费](#nx-输入的保存与消费)。

CPU 数值类型提供完整的 AMD64 寄存器宽度。实际交接按来源 Windows CONTEXT 的 ContextFlags 与 XSTATE mask 消费，不从系统转换的临时物理寄存器补造缺席组，不新增采集包或长期镜像。

```mermaid
flowchart LR
    N["Windows NX 已捕获 CONTEXT"] --> SAVE["原记录借用期内保存实际有效 CPU 组<br/>context_nx_cpu / flags / XSTATE mask"]
    SAVE --> SWITCH["context_transfer：GUEST → HOST<br/>恢复原 HOST 续行"]
    R["GUEST 实际交接位置<br/>取得必要寄存器与 FP/XSTATE"] --> SWITCH
    SWITCH --> CONVERT["HOST：按原有效组消费本次输入<br/>与同一 Uc 的已有 CPU 合并"]
    CONVERT --> U["HOST：合入本线程唯一 Uc<br/>沿真实调用分支继续"]
```

#### 转换与复制

CPU 与系统格式的转换规则在完整 CPU 类型的注释中定义。系统组复制使用 [CopyContext](https://learn.microsoft.com/en-us/windows/win32/api/winbase/nf-winbase-copycontext)，不改变 Unicorn 的原有指令能力。

### 线程环境字段

CPU 寄存器现场直接使用系统 CONTEXT；TEB 描述线程状态，两者不是同一对象。字段分别见 Microsoft [CONTEXT](https://learn.microsoft.com/en-us/windows/win32/api/winnt/ns-winnt-context) 与 [TEB](https://learn.microsoft.com/en-us/windows/win32/api/winternl/ns-winternl-teb)。不建立包裹 CONTEXT 的自有执行结构。系统 CONTEXT 没有提供的、且两端实际不同的 TEB 值（栈边界、LastError/LastStatusValue、x86 SEH 链），由本线程 TLS 的 HOST/GUEST 两端直接保存，完整声明见[非 TLS 线程环境的直接保存值](#非-tls-线程环境的直接保存值)；系统 TLS 归[寻址边界](#系统-tls-的寻址边界)。

```mermaid
flowchart LR
    H["HOST 环境"] --> ST["Windows 系统 TLS 原表"]
    G["GUEST 原生环境"] --> ST
    ST --> HT["Python、后端及共享 DLL 模块块"]
    ST --> GT["样本模块块"]
    H <-->|context_transfer：安装目标端环境| G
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
    participant S as context_transfer
    participant W as Windows
    participant G as GUEST 真实调用帧
    H->>H: 将续行捕获到唯一 HOST 槽；从 Uc 准备 GUEST CONTEXT
    H->>S: 借用记录与目标 CONTEXT，目标 GUEST
    S->>T: 保存 HOST 即时 TEB 字段，安装 GUEST 字段
    S->>W: NtContinue 安装目标 CPU/SP/PC
    alt 安装成功
        W->>G: 到达目标续行，切换完成
        G->>G: 按真实 ABI 调用 Windows / handler
        Note over G,W: 正常返回或异常搜索、展开均沿 GUEST 真实调用帧
        G->>G: NX 在临时落点改写前保存有效来源输入
        G->>S: VEH 外交接，目标 HOST
        S->>T: 保存 GUEST 即时 TEB 字段，安装 HOST 字段
        S->>W: 安装此前 HOST 续行
        W->>H: 恢复原调用帧，导入同一 Uc 的有效组并消费实际结果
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

本节的 `context_state.c` 定义 CPU 现场与平台类型、系统 CONTEXT 布局与复制、x87 系统格式转换，以及 `context_init` 与 `runtime_x86_platform` 接口。Uc 是 GUEST 逻辑 CPU 的权威存储；CPU 传输值和平台值按本次调用帧或环境模块单次输入槽的期限消费，暂停 HOST 系统现场与普通交接共用 context 唯一槽。系统布局差异只在实际外部调用边界解释。文中 C32/C64 指所属端内部使用 x86 C ABI / Windows AMD64 ABI 的代码（见[架构术语](../../architecture.md#术语)）。

### 现场布局声明

```c
/* context_init 唯一写入以下外部布局事实；common 不保存副本。
 * size 由 InitializeContext2 计算，调用方据此取得系统对齐布局，不推算 CONTEXT_EX 偏移。
 * flags 选 CONTROL/INTEGER/SEGMENTS/XSTATE；AMD64 加 FLOATING_POINT，
 * x86 加 EXTENDED_REGISTERS。Get/Set 与暂停 HOST 存储初始化还需可容纳 FLOATING_POINT/DEBUG_REGISTERS，
 * 最终安装只保留实际消费者请求的组，不扩大现场保存范围。
 * xstate = GetEnabledXStateFeatures() & (XSTATE_MASK_LEGACY | XSTATE_MASK_AVX)。 */
/* 每个构建唯一定义本位数系统布局，进程期只读。 */
extern uint64_t g_context_size;
extern DWORD g_context_flags;
extern uint64_t g_context_xstate;
/* context.h；loader 的进程期初始化在 guest 执行前调用。
 * 初始化线程 HOST、无项目锁、非 VEH；先建立本 ABI 布局，
 * PE32 另行初始化 AMD64 SDK 现场格式并登记 AMD64 原生往返的 VEH。
 * 建立初始化线程的非 TLS 配对环境及身份记录；不绑定 TLS 私有入口、锁或分配器。
 * 可同步进入系统布局和入口准备流程，不交付业务对象；状态由 context 唯一持有。
 * trace 已建立，实际失败在发现处经后端诊断日志记录并终止。 */
void context_init(void);
```

### CPU 与平台声明

#### CPU 现场与平台类型

```c
/* context.h；段顺序为 ES、CS、SS、DS、FS、GS。
 * flags 使用 x86 描述符高 DWORD 的架构位，base 已展开为完整线性基址。 */
typedef struct runtime_cpu_segment {
    uint64_t base;          /* 平台采集或 CPU 导出填写；导入用于完整线性寻址。 */
    uint32_t limit, flags;  /* 实际段描述符的界限与属性；转换和译码消费。 */
    uint16_t selector;      /* 当前 CPU / CONTEXT 的选择子；安装时消费。 */
} runtime_cpu_segment_t;
/* Uc 导出或 Windows 现场转换填写，接收端导入/安装消费。
 * Windows 输入只读取实际有效组，原系统指针不跨 landing 保存；实际交接结果必须先于 helper 覆盖取得。
 * 原硬件 FP 输入为 FXSAVE[0,512)、XSAVE header[512,576)、AVX 上半部[576,832)；
 * 直接合入 fx/ymmh，不先创建扩展 CONTEXT 副本。AVX 以系统启用及原header的有效mask为准。
 * x86 输入提供本构建的8个整数/向量寄存器，AMD64 提供16个；只合入实际有效组。
 * 未处理异常通知使用系统给出的故障 CONTEXT，不采落点现场，不宣称已展开或已完成调用。
 * CPU导出写本次安装CONTEXT，XSTATE由系统定位；线程Set按请求组保留其余现有值。
 * Windows CopyContext/RtlCopyContext负责系统组复制；CPU的x87 tag及FNSAVE/FXSAVE由下方语义算法转换。
 * x86仅Set浮点组保留SSE/AVX；x64 FLOATING_POINT包含MXCSR，不扩展为全量保存义务。
 * 存储由实际调用帧或环境模块的 context_nx_cpu 单次输入槽持有，
 * 不取得 CPU 或系统栈所有权；NX 槽还必须按原 flags/XSTATE 有效组消费。 */
typedef struct runtime_cpu_state {
    uint64_t gpr[16];
    uint64_t pc;                      /* 实际续行或故障 PC，不截断高位。 */
    uint32_t eflags;                  /* 保留样本原 TF；NX 先采集此值，再清改写安装记录的 TF。
                                      * 回 GUEST 时合入已接受的现场修改并经 NtContinue 安装；HOST 不使用单步。 */
    uint8_t fx[512];                  /* 本次 x87/SSE 的 FXSAVE 表示。 */
    uint8_t ymmh[256];
    runtime_cpu_segment_t segment[6]; /* ES/CS/SS/DS/FS/GS 的本次描述符缓存。 */
} runtime_cpu_state_t;

```

```c
/* 实际Windows线程初态，用于CPU attach；不作为长期执行现场。 */
typedef struct runtime_x86_platform {
    gaddr_t teb;            /* 当前实际线程TEB地址，CPU初态与线程环境安装消费。 */
    runtime_cpu_segment_t segment[6]; /* 本次读取的实际段初态，CPU attach 消费。 */
    runtime_cpu_segment_t amd64_code; /* PE32 默认 GDT 的附加代码段；PE32+ 无附加段。 */
} runtime_x86_platform_t;

```

#### 平台初态接口

```c
/* 完整填写out初态，无分配/项目锁。
 * 不执行 guest、不建立等待协议；普通系统访问异常沿当前 Windows 调用帧处理。 */
void runtime_x86_platform(runtime_x86_platform_t * out);
```

#### 平台初态采集

`runtime_x86_platform_t` 的完整定义见[本页的 CPU 现场与平台类型](#cpu-现场与平台类型)。本入口属于 runtime 的现场机制：读取当前线程实际 Windows 平台初态，填写调用方对象后返回；与 Windows CONTEXT 字段转换由同一 `src/backend/runtime/context/context_state.c` 实现，不单设仅转发该入口的源文件。

声明归 `context.h`，实现归 `src/backend/runtime/context/context_state.c`。

### 系统布局与复制

CONTEXT 布局由 context 模块唯一持有。context_init 使用本构建 ABI 的 GetEnabledXStateFeatures 与 InitializeContext2 取得唯一的系统容量、安装组和 XSTATE mask，不查询另一位数布局。实际系统调用使用 DWORD 长度槽，结果扩展保存到 g_context_size。首次现场分配和 guest 执行均在初始化完成之后；common 不保存副本。

两种独立构建使用相同的系统布局流程；后端支持 legacy x87/SSE 与 AVX，AVX-512、AMX 不进入分配和交接范围。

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

调用方在需要实际 Windows CONTEXT 的位置直接读取 `g_context_size`，取得本次真实调用帧的存储并调用 InitializeContext2；HOST 唯一现场使用配对环境拥有的堆存储，按实际目标系统格式初始化；SetXStateFeaturesMask 只选择本次消费者需要的组。容量查询时的 ERROR_INSUFFICIENT_BUFFER 是系统给出大小的正常结果，其余实际系统失败在发现处记录并按原失败边界终止。系统 CONTEXT 的大小和字段在这个外部边界解释，内部对象按承载布局，CPU 与地址数值保留真实宽度。当前线程现场安装经 `NtContinue` 由系统恢复，见 [NtContinue 与系统返回](../../windows/unwind.md#ntcontinue-与系统返回)；已暂停目标的采集和安装按[线程 handler](handler/thread.md#线程职责)使用实际目标的原系统线程现场入口。

### 现场导出、导入与 HOST 续行捕获

```c
/* 本位数 context 汇编；当前 HOST 调用帧，无项目锁、非 VEH。
 * 保存调用方返回 PC/SP、ABI 非易失现场与浮点控制；NtContinue 恢复后可从同一捕获点再次续行。
 * 调用方持有 CONTEXT 和本次真实帧；按 returns_twice 规则保留续行所需局部值。 */
void context_host_capture(CONTEXT * out) __attribute__((returns_twice));
/* context_state.c；当前调用帧 HOST/GUEST，无项目锁、非 VEH。
 * 从唯一 Uc 导出本构建 ABI 的安装 CONTEXT，按实际需要的有效组填写。
 * Suspend handler 跨线程导出时，目标已由 Windows 暂停；只读取逻辑 CPU，不运行目标。
 * 本接口映射普通安装组；暂停目标安装另从同一 Uc 读取虚拟调试寄存器并填入调试组。 */
void context_guest_export(uc_engine * uc, CONTEXT * out);
/* context_state.c；当前真实线程 HOST，无项目锁、非 VEH。
 * 从本线程环境原地读取本次 NX 或未处理通知的 CPU 输入。
 * 只替换来源实际交付的组，其余保留，导入后本次输入结束。 */
void context_guest_import_nx(uc_engine * uc, const context_thread_env_t * env);
```

DLL 启动和暂停目标安装用 `context_guest_export` 导出现场。普通交接在 `runtime_execute` 中用 `context_cpu_write` 写入选好入口的 CPU 现场。VEH 和未处理通知在系统记录借用期内用 `context_cpu_read` 保存本次有效输入。HOST 恢复或首次建立 Uc 后，`context_guest_import_nx` 从 CPU 输入直接合入同一 Uc，按故障来源保留寄存器宽度。线程 Get/Set 直接在目标 Uc 已导出的现场上调用系统格式转换函数。

```c
/* context.h；context_state.c 实现，VEH 输入保存及普通系统格式转换共用。
 * 不访问 Uc、不分配、不取得项目锁；返回此次读到的组。XSTATE 未交付 AVX 时清除该组。
 * cpu 已有的其它组保持原值。x86 段基址按实际 selector 取得，系统接口实际失败沿 common。 */
DWORD context_cpu_read(runtime_cpu_state_t * cpu, const CONTEXT * source,
    DWORD flags, uint64_t xstate);
/* target 已由实际调用方建立本位数系统布局、ContextFlags 和 XSTATE mask。
 * 只写请求的普通 CPU 组，不写调试组；CPU 和系统对象均只借用到返回。 */
void context_cpu_write(const runtime_cpu_state_t * cpu, CONTEXT * target);
/* context_state.c 私有；取得实际段属性与本位数 TEB 基址，无自有资源。 */
static void segment_read(runtime_cpu_segment_t * segment, WORD selector, unsigned index);
```

PE32 的 `CONTEXT_INTEGER` 只提供 EAX、ECX、EDX、EBX、ESI 和 EDI，`CONTEXT_CONTROL` 提供 ESP 和 EBP。合入同一 Uc 时，每项只写对应通用寄存器的低 32 位，高 32 位由该 Uc 保留。单次 NX 输入槽只交付这些低位，不为高位提供数据。EIP 表示完整的 x86 续行地址，零扩展为 PC。公开寄存器写入仍按[寄存器别名规则](execute.md#公开虚拟寄存器与快照)处理。

PE32 的传输结构只读写 8 项整数、XMM 和 AVX 上半部。系统 `ExtendedRegisters` 与 `fx` 之间复制 512 字节，Uc 只从其中读写 x87 和 XMM0–7 等有效字段。AVX 上半部传输 128 字节。R8–15、XMM8–15 和 YMM8–15 上半部留在 Uc 中。PE32+ 读写 16 项。纯仿真模式变化及公开快照不经过本结构。

### x87 系统格式转换接口

以下声明归 `context.h`，算法唯一实现在 `src/backend/runtime/context/context_state.c`。context 的现场导入导出及 thread handler 的实际 Get/Set 共用同一算法，不能按调用方复制实现。FXSAVE 的压缩 tag、逻辑 ST 寄存器与系统 FNSAVE 表示不同；这是 Uc CPU 与外部系统格式之间的实际语义转换，不能以普通字节复制或 Windows CopyContext 替代。系统布局见 [FLOATING_SAVE_AREA](https://learn.microsoft.com/en-us/windows/win32/api/winnt/ns-winnt-floating_save_area)。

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

NX 由 Windows 在真实执行访问违例时进入后端 VEH；VEH 只认领满足归属条件的我方 NX，保存实际输入并改写恢复落点，VEH 外的 landing 经同一 context_transfer 恢复 HOST（[去 X](../../architecture.md#术语)与[我方 NX](../../architecture.md#术语)的定义见架构术语）。实现归 `src/backend/runtime/context/context_veh.c`。

PE32 的原承载链处理 x86 NX，AMD64 VEH 处理 AMD64 NX。两种来源遵循同一归属条件，AMD64 VEH 直接借用低表的已发布版本或查询 AMD64 高表。存在普通 AMD64 HOST 捕获时，两个落点消费这个真实续行。原生 PE32+ 使用本机构建的 AMD64 分派链。完整边界见 [异常处理范围](exception.md#异常处理范围)。

Windows 调用样本 callback 时，其调用帧、栈、TLS、错误值及异常现场均属于 GUEST。在上述异常处理范围内，受管入口触发我方 NX 后，保存该 GUEST 现场，经 landing 恢复 HOST，由同一 Uc 仿真 callback；callback 需要原生续行或返回 Windows 时恢复 GUEST，沿原调用帧继续。HOST 执行仿真器不改变 callback 的环境归属。

VCH 与 NX 交接的专项适配及审计范围见 [exception 的 VCH 适用边界](exception.md#vch-适用边界)，遇到实际样本后再分析，不作为当前设计缺陷。

```c
/* context_veh.c 文件私有；Windows 的实际 VEH 回调，本线程、实际系统 ABI。
 * info 及其记录为本次系统回调借用，不接手系统存储所有权。
 * 仅消费下图的我方 NX：WoW64 为 x86 异常，原生 x64 后端为 AMD64 异常。
 * 保存实际输入并改写到 VEH 外落点，
 * 不分配、不持项目锁、不运行 Uc，不认领其它原生异常。
 * 登记路径与此回调分开：后端按承载 ABI 持有 Windows 登记，叶锁只保护登记元数据；
 * Add/Remove实际失败须先释放叶锁，再记录后端错误并终止。
 * 非我方 NX 返回 EXCEPTION_CONTINUE_SEARCH；已完成输入保存及落点改写时
 * 返回 EXCEPTION_CONTINUE_EXECUTION，由 Windows 安装改写后的实际现场。 */
static LONG CALLBACK context_veh(EXCEPTION_POINTERS *info);
```

### NX 输入的保存与消费

VEH 在改写系统安装记录的 PC、SP 或标志前，按原 Windows CONTEXT 的有效组取得 HOST 随后实际导入所需的值。输入存储复用 `runtime_cpu_state_t`，只在这次交回中有效，不是第二份逻辑 CPU；完整 CPU 权威仍是 Uc。捕获时用原 `ContextFlags` 与 XSTATE mask 判断此次交付的组，保存实际捕获的组和可直接导入的 CPU 值。

```c
/* runtime_host_tls_t.context 的 context_nx_cpu / context_nx_flags，列于 context_thread_env_t。
 * 配对环境建立后两端消费者直接访问同一块；GUEST 经 common_thread_tls() 与 offsetof 访问，不运行 Uc。
 * 首次 NX 尚未配对时，写当前已加载后端模块的同一块；VEH 外配对后原地消费，不搬移。
 * VEH按来源有效组填值，原CS/段已在CPU表示中，不另存ABI状态。
 * 已配对的GUEST直接写HOST权威块，不能在VEH调用非VEH的uc_win_x86_state_get/set。
 * VEH返回后不再借用原EXCEPTION_POINTERS/CONTEXT；landing只消费已保存值。
 * HOST合入同一Uc时仅替换来源有效组：首次未表示组沿CPU初态，已有Uc则保留已有组。
 * 导入后本次输入结束，不留系统记录指针或另设active/completed标志。 */
```

AVX 缺席初态、WoW64 系统格式缺席扩展寄存器等具体合并规则仍归 [系统布局与复制](#系统布局与复制)。保存必要来源值与按有效组合入不增加原有采集范围，不分配、不持锁、不执行样本；内部取址错误不转换成 NX 保存失败结果。

当前模块 TLS 的存在依据 [PE TLS 机制](https://learn.microsoft.com/en-us/windows/win32/debug/pe-format#the-tls-section)。[VEH 回调](https://learn.microsoft.com/en-us/windows/win32/api/winnt/nc-winnt-pvectored_exception_handler)及 [EXCEPTION_POINTERS](https://learn.microsoft.com/en-us/windows/win32/api/winnt/ns-winnt-exception_pointers) 定义本次输入，但未给出资源取得及后续 landing 期间仍可借用原指针的期限保证；本契约在回调借用期内消费来源值，不依赖该额外期限。

```mermaid
flowchart TD
    AV["本后端异常处理范围内的执行访问违例"] --> OWN{"我方撤 X；实际为执行访问<br/>故障地址对应实际 PC<br/>属于受管可执行范围<br/>真实页已提交、无 guard、无实际 X？"}
    OWN -->|否| WINDOWS["继续 Windows 搜索<br/>不恢复 guest 修改的字节或权限"]
    OWN -->|是| SAVE["VEH：按 flags 和 XSTATE mask 保存有效 CPU 组<br/>改写到 VEH 外 landing"]
    SAVE --> HOST{"已有 HOST 续行？"}
    HOST -->|是| TRANSFER["context_transfer：直接恢复 HOST<br/>安装原 HOST 执行模式、独立环境和续行"]
    HOST -->|否| FRAME["建立本次真实 HOST 调用帧<br/>已有 Uc 时复用线程资源和唯一 Uc<br/>尚无 Uc 才按首次接入取得资源"]
    FRAME --> FIRST["恢复首次 HOST 现场并进入入口<br/>原地消费同一后端模块块中的必要输入"]
    TRANSFER --> IMPORT["HOST：实际现场导入同一 Uc<br/>继续仿真 callback / 样本代码"]
    FIRST --> IMPORT
```

| 位置 | 允许动作 / 边界 |
|---|---|
| VEH | 只保存本次现场并改写恢复落点。普通 PE32 原生往返直接写借用的 HOST 帧，原 x86 首次及其他承载路径使用 `context_nx_*` 槽 |
| landing | 消费已保存的 GUEST 输入；已有 HOST 续行时由 context_transfer 直接安装其现场及独立环境，保持本构建 ABI。无 HOST 帧时建立本次真实帧；唯一 Uc 槽为空才按[首次线程接入图](thread.md#首次线程接入与资源回收)取得资源，已有 Uc 则复用；不重新捕获 landing 自身现场 |
| guest 自改系统模块 / 权限 | Windows 与 guest 处理；后端不恢复字节或保护 |

### NX 落点

VEH 将系统安装记录的 PC 改写为与来源 ABI 配套的落点。普通 PE32 原生往返使用本次 AMD64 HOST 续行，x86 落点在原 GUEST 栈上进入同一个 AMD64 落点。原承载路径使用 `context_landing` 消费已保存的 `context_nx_*` 输入，有续行时恢复该现场，无续行时进入 `context_first_landing`。

```c
/* context.h；VEH 将系统安装记录的 PC 改写为本落点入口，SP 保持本次 GUEST 栈。
 * 在 VEH 外运行，只消费 context_nx_* 已保存输入，不借用原 EXCEPTION_POINTERS。
 * 已有 HOST 续行时调用 context_transfer(record, false, 该续行)，恢复 HOST 环境及现场；
 * 无 HOST 续行时进入 context_first_landing，建立本次真实 HOST 调用帧。 */
void context_landing(void);
/* context.h；由 context_landing 在没有 HOST 续行时进入，
 * 当前为 GUEST 栈、VEH 外、无项目锁。
 * 唯一 Uc 槽为空时调用 runtime_thread_open 取得 HOST 栈、配对环境（origin 为 GUEST）和定位槽，
 * 已有 Uc 时复用既有线程资源。直接消费 context_nx_*，准备首次 HOST 现场后调用
 * context_transfer(record, false, …) 进入 HOST 入口。永不返回；资源取得失败沿 common 致命边界。 */
__declspec(noreturn) void context_first_landing(void);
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
void runtime_veh_rehead(void);
```

[handler/thread 的 VEH 链首维护](handler/thread.md#veh-链首维护)中，RtlAddVectoredExceptionHandler 真实登记成功且 First 非零后调用 `runtime_veh_rehead`，First 非零的系统语义见 [AddVectoredExceptionHandler](https://learn.microsoft.com/en-us/windows/win32/api/errhandlingapi/nf-errhandlingapi-addvectoredexceptionhandler)。初始化线程在 `region_init` 之后、guest 执行前经 `context_init` 调用 `context_veh_register` 登记本 ABI 的链句柄，见[初始化顺序](../L3-loader/init.md#初始化顺序)。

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
    INIT["context_init"] -->|唯一写入| LAYOUT["进程期系统布局事实<br/>g_context_size / flags / xstate"]
    LAYOUT -->|只读| INSTALL["实际分配、转换和安装调用点"]
    TLS["本线程 runtime_host_tls_t.context"] -->|持有| ENV["两端非 TLS 环境保存值<br/>栈地址仅借用"]
    TLS -->|持有| HOST["唯一 HOST 存储<br/>期限见 HOST 现场的唯一存储图"]
    TLS -->|持有| INPUT["单次 NX 输入"]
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
| `context_env_open` 配对记录或身份句柄取得失败 | 释放本次已取得资源，在发现处经后端诊断日志记录并终止，不交付不完整配对 |
| `InitializeContext2` 容量查询 | `ERROR_INSUFFICIENT_BUFFER` 是系统给出大小的正常结果；其余实际系统失败在发现处记录并按原失败边界终止 |
| `context_transfer` 安装后返回 | 安装实际返回时恢复来源环境，在发现处写后端诊断日志并终止 |
| VEH 遇到非我方 NX | 返回 `EXCEPTION_CONTINUE_SEARCH`，交 Windows 搜索；不恢复 guest 修改的字节或权限 |
| VEH 登记或摘除（Add/Remove）失败 | 先释放叶锁，再经后端诊断日志记录并终止，不发布部分登记 |
| 系统未处理异常通知 | 经同一环境切换返回原 UC 错误通道；不表示展开或调用已完成，保留 pending，见 [真实调用返回与异常](execute.md#真实调用返回与异常) |
