# 线程上下文与现场交接

context 在同一真实线程上交接 HOST/GUEST 的 CPU 现场、独立栈及线程环境。`state.h`、`environment.h` 和 `context.h` 分别交付现场格式、配对环境和切换接口。

## 用途

| 目标实现 | 本模块内的职责 |
|---|---|
| context/context_state.c | Uc CPU、系统现场格式及平台初态 |
| context/context.c | 配对非 TLS 环境、HOST 续行与唯一 context_switch |
| context/context_veh.c | x86 或 PE32+ 的 AMD64 NX 输入及系统恢复目标 |
| wow64/context/context.c | PE32 的 AMD64 SDK 现场、TEB64 环境、AMD64 NX 保存和首次接入 |
| wow64/context/context_veh.c | PE32 的 AMD64 VEH 登记、系统异常输入与受管 NX 认领 |

调用方在 `context_init` 完成后，以当前线程或已暂停目标的配对记录交付现场。公开执行和同一 Uc 的逻辑模式归 [execute](execute.md)，VEH 外的首次线程接入及后端 TLS 定位归 [thread](thread.md)。

## 类型与接口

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

`guest_cpu` 提供同一 Uc 的数值现场，实际 ABI 单元在本次调用帧准备目标 `CONTEXT`。切回 HOST 时消费已保存或首次建立的续行。当前线程执行见[现场交接图](#函数级现场交接图)，目标线程已由 Windows 暂停时见[暂停目标的现场交接接口](#暂停目标的现场交接接口)。

### 配对环境建立与回收

`origin` 标明实际栈、错误值和异常环境所属端，供另一端建立初值。[common 定位槽](../L1-common/core.md#tls-定位声明) `common_host_tls_slot` 非空表示本线程已配对。记录中的 Uc 槽初始为空，由 [thread 登记和注销 Uc](thread.md#线程登记与回收)。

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
    ENV --> ACQUIRE["锁外取得 host_allocation 并初始化 host_context<br/>ContextFlags 清零，再取得身份句柄"]
    ACQUIRE --> LOCAL["common_host_tls_slot 指向本线程后端静态 TLS 对象"]
    LOCAL --> PUBLISH["thread 接手身份句柄，写入记录及借用的 TEB 地址<br/>在身份叶锁内插入线程链表"]
    PUBLISH --> HOLD["配对持有至解除配对<br/>Uc 关闭保留存储及两端环境"]
    HOLD --> CLOSE["DLL_THREAD_DETACH：自有资源消费者结束<br/>runtime_thread_detach → context_env_close"]
    CLOSE --> UNPAIR["thread 在身份叶锁内摘除记录<br/>释放锁后关闭身份句柄"]
    UNPAIR --> RELEASE["context 回收 HOST 现场存储和 PE32 已取得的 AMD64 环境"]
    RELEASE --> CLEAR["清空 common_host_tls_slot"]
    CLEAR --> SYSTEM["Windows 继续原通知并回收静态 TLS 及其内嵌记录"]
```

跨线程查找仅借用已登记的记录，目标线程的寿命和使用同步由样本负责。两项资源取得失败均发生在发布之前，具体处理见[失败边界](#失败边界)。

### 线程环境保存值声明

#### 非 TLS 线程环境的直接保存值

`runtime_host_tls_t.context` 持有两端环境及单次交接数据。栈地址借用原分配，字段宽度由实际 TEB 决定。`guest_tls` 持有样本仿真寻址视图，数组由 [thread](thread.md#静态-tls-寻址视图) 建立和回收。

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

PE32 的 `context.wow64` 指向 AMD64 单元持有的配对环境。两端的 TEB32 和 TEB64 值共用 `views`。本机现场及本次暂停的栈字段范围归 AMD64 环境，解除配对时释放。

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

两端原生执行都使用 Windows 维护的真实 TLS 表，各自按模块索引访问数据块，其他 DLL 共用系统环境。动态 TLS 和 FLS 也沿系统流程。仿真主 EXE 经[固定样本表](thread.md#静态-tls-寻址视图)访问同一系统样本块，真实 TEB 始终使用系统原表。 [Windows TLS](../../windows/thread.md#静态-tls-表与所有权)

首次 NX 在改写恢复现场前把输入写入已加载后端的模块 TLS。VEH 外从当前 GUEST 采集 TEB 初值，建立配对和定位槽后，HOST 在同一块存储消费输入。

### 环境安装的实现声明

`context_teb_transfer` 借用配对的 `views` 和已定位的真实 TEB。`kind` 选择布局，保存和安装分别选择[实际范围](#线程环境字段)。当前线程的 `NtContinue`、已暂停目标的 `SetThreadContext` 及 Wine 直接恢复 HOST 的续行共用此字段操作。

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

`runtime_thread_find` 通过 `context_teb_save_errors` 和 `context_teb_install_errors` 保留比较句柄前的错误值，保存值归本次查找帧。仿真 TEB 读写用 `context_teb_guest_byte` 消费交接的同一字段定义，原 TEB 页及 TLS 根的访问归 [memory](memory/uc_memory.md#真实地址访存模型)。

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

### 切换完成边界

目标现场和线程环境安装完成、到达目标续行时，当前线程的上下文切换完成。每次交接在来源与目标相同的实际 CPU 模式内进行。参数、对齐、shadow space 和返回值由目标端的实际调用点处理。原生 API、直接 syscall 与受管 callback 都使用这条交接路径，Windows 沿 GUEST 的真实调用帧继续调用、返回和展开。 [调用与返回](api.md#调用与返回控制流)

### 函数级现场交接图

```mermaid
sequenceDiagram
    participant H as HOST 真实调用帧
    participant C as context
    participant W as Windows
    participant G as GUEST 真实调用帧
    H->>C: context_switch 借用配对记录和 Uc 数值现场
    C->>C: 依据目标 CS 准备安装现场，在同位数 HOST 点捕获续行
    C->>C: 保存来源 TEB 字段，安装目标 TEB 字段
    C->>W: NtContinue 安装目标 CPU、PC 与 SP
    W->>G: 到达 GUEST 续行
    Note over G,W: 按真实调用链执行、返回、分派与展开
    G->>W: 受管入口触发执行访问违例
    W->>C: 交付来源模式的 VEH 输入
    C->>W: 保存有效组，交付落点或原 HOST 恢复现场
    alt 系统恢复到 GUEST 落点
        W->>C: 进入同位数 landing
        C->>C: 准备原或等效 HOST 现场，保存来源并安装目标环境
        C->>W: 本位数 NtContinue
        W->>H: 到达 HOST 续行，沿原调用链导入有效组
    else 固定 Wine PE32+ 直接恢复已有 HOST 续行
        W->>H: 恢复 HOST CPU 和栈
        H->>H: 先交接 TEB 字段，再导入有效组
    end
```

图中的 NX 分支以已有 HOST 续行为例。首次接入、各消费者所需的现场及安装失败见 [NX 交接](#nx-交接)、[现场范围](#现场范围)与[失败边界](#失败边界)。暂停目标走 `SetThreadContext`，安装返回后仍保持挂起。 [系统恢复](../../windows/unwind.md#恢复执行的实际边界) · [暂停目标](#暂停目标的现场交接接口)

### 已配对线程的 AMD64 原生往返

PE32 向 x86 目标切出时，在原 x86 HOST 帧中捕获续行，并经 x86 `NtContinue` 安装目标。向 AMD64 目标切出时，先经固定原型进入原 HOST 栈的 AMD64 交接点，在那里捕获续行并调用 x64 `NtContinue`。普通执行和仿真故障各自准备现场，共用目标模式的安装入口。

| 切出 HOST 模式 | NX 来源模式 | 安装的 HOST 现场 |
|---|---|---|
| x86 | x86 | 原捕获的 x86 续行 |
| AMD64 | AMD64 | 原捕获的 AMD64 续行 |
| x86 | AMD64 | 从原 x86 快照和仍存活的原生 WoW64 工作帧构造临时现场，交回后沿原 x86 帧继续 |
| AMD64 | x86 | 从实际 AMD64 续行和固定入站 ABI 帧的 x86 保存值计算的临时现场，经原 x86 ABI 返回 |

原续行为 x86 且 NX 来源为 AMD64 时，等效现场需要原生 WoW64 工作帧。Windows 路径从本进程的 `BTCpuSimulate` 定位执行体及其原生栈分配。执行体由 CPU 模块循环内部调用时使用该调用的返回地址。CPU 入口尾跳时，使用 `wow64.dll` 循环中实际绑定该入口的间接调用返回地址。从 CPU 保存区向栈区域起点查找时，最靠近栈顶的对应返回地址属于外层普通执行，APC 和系统回调可进入更深的帧。固定 Wine 路径从 TEB64 的 CPU 保存区和固定构建的栈布局定位工作栈。 [原生工作帧](../../windows/wow64.md#一次-x86-系统服务的完整往返)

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

### 现场范围

| 消费者 | 现场与有效期 |
|---|---|
| 普通 HOST 续行 | 按实际 ABI 保存非易失状态、PC/SP 和浮点控制，供仍存活的原调用帧恢复 |
| 暂停后的 HOST 恢复 | 保存被中断指令所需的易失及非易失寄存器、控制与段状态、实际浮点/XSTATE 和硬件调试寄存器，由 Resume 消费同一个槽 |
| GUEST 现场安装 | 普通交接安装所需支持组。已暂停目标另从 Uc 读取并安装调试组 |
| NX 与未处理通知 | 按系统本次实际交付的 `ContextFlags` 和 XSTATE mask 保存，原系统指针只在回调期借用。交回后只合入有效组，保留 Uc 的虚拟调试寄存器 |

系统缓冲容量由布局接口提供，保存范围由上述实际消费者确定。 [x64 调用约定](https://learn.microsoft.com/en-us/cpp/build/x64-calling-convention) · [x86 参数传递约定](https://learn.microsoft.com/en-us/cpp/cpp/argument-passing-and-naming-conventions)

### HOST 现场的唯一存储

PE32 的 x86 续行使用 `runtime_host_tls_t.context.host_context`，AMD64 续行使用 `context.wow64` 所持本机槽。PE32+ 的 `host_context` 使用 AMD64 格式。同一次交接只保存一条原 HOST 续行，跨位数交回的等效现场由本次交接帧临时持有。暂停目标使用[实际安装格式对应的同一槽](#暂停目标的现场交接接口)。

```mermaid
flowchart TD
    PAIR["配对取得 SDK 存储<br/>ContextFlags 为 0"] --> EMPTY["线程期存储，无活跃现场"]
    EMPTY --> CALL["按 ABI 捕获本次真实 HOST 调用帧"]
    EMPTY --> SUSPEND["原 Suspend 成功后采集被中断的 HOST 现场"]
    CALL --> RETURN["NX、真实交回或未处理通知恢复原 HOST 续行"]
    SUSPEND --> RESUME["Resume 先安装 HOST 现场，再调用原入口"]
    RETURN --> USED["消费后清 ContextFlags"]
    RESUME --> USED
    USED --> EMPTY
    EMPTY --> CLOSE["解除配对时释放 SDK 存储"]
```

普通现场有效至原 HOST 帧恢复，暂停现场有效至 Resume 安装。配对存储跨 Uc 关闭保留，取得与回收见[配对环境建立与回收](#配对环境建立与回收)。

### 现场安装与续行原语

`CONTEXT` 的 PC 和 SP 选择目标端的续行和独立栈。原 HOST 帧在切出前捕获续行，恢复后沿原流程继续。落点在普通 helper 覆盖寄存器前消费实际交接结果。访存、CAS 和 loader 使用各自真实调用帧上的结果。 [转移入口](#转移入口声明) · [WoW64 系统边界](../../windows/wow64.md#跨模式执行与-wow64)

### CONTEXT 访问

Uc 持有完整 GUEST 逻辑 CPU。仿真时由 Unicorn 更新，原生执行时由真实 CPU 推进，交回后按来源实际有效组合入同一 Uc。Windows `CONTEXT` 服务现场安装、HOST 续行和线程 Get/Set 的本帧转换。转换接口见[现场导出与导入](#现场导出导入与-host-续行捕获)，系统组复制使用 [CopyContext](https://learn.microsoft.com/en-us/windows/win32/api/winbase/nf-winbase-copycontext)。 [Windows CONTEXT](https://learn.microsoft.com/en-us/windows/win32/api/winnt/ns-winnt-context)

### 线程环境字段

`context_teb_values_t` 保存 CPU 现场之外的栈边界、`LastErrorValue` 和 `LastStatusValue`，TEB32 另保存 x86 SEH 链首。来源切出时采集即时值，目标恢复后供本端直接使用。PE32 的 x86 交接只交换 TEB64 错误值，WoW64 转换工作栈仍归系统。AMD64 交接按实际范围交换两份 TEB 的环境字段。 [环境声明](#非-tls-线程环境的直接保存值) · [TEB](https://learn.microsoft.com/en-us/windows/win32/api/winternl/ns-winternl-teb) · [字段访问](memory/uc_memory.md#真实地址访存模型)

#### 栈视图

| 来源 / 动作 | 栈视图要求 |
|---|---|
| 自有栈初始边界 | 来自实际分配结果；分配归取得方 |
| 栈增长 | Windows 处理；切出采集即时 StackLimit，切入安装，不用初始快照覆盖 |
| 脚本明确修改 guest 栈 | 按实际使用的栈更新对应端视图；不改写其它 ABI 的转换工作栈 |
| 现场安装 | SP 与目标端栈视图对应；保存边界不转移 reservation 所有权 |
| 禁止补救 | 不追加保证空间、不预探测、不跨端补栈；guard/SO 见 [exception](exception.md#栈增长与栈溢出) |

### 仿真故障投递

HOST 从样本故障现场准备 `CONTEXT` 和 `EXCEPTION_RECORD`，经同一上下文切换进入 GUEST 后调用 `NtRaiseException`。已处于 GUEST 的真实执行故障由 Windows 按原现场分派。 [仿真故障投递](exception.md#仿真指令故障向-windows-投递)

## CPU 与系统现场

`context_state.c` 提供 CPU 初始段、系统 `CONTEXT` 布局与复制，以及 x87 系统格式转换。各接口在实际系统调用边界解释 SDK 现场。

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
/* 返回 AMD64 现场缓冲字节容量，并交付基础 CONTEXT 组。
 * 调用帧持有缓冲，并按当前用途选择实际组。 */
ULONG wow64_amd64_context_layout(DWORD *flags);
/* context_teb.h 共源，按 TEB32 的有符号偏移交付同线程 TEB64 的数值地址。 */
static inline gaddr_t wow64_teb64_address(gaddr_t teb32);
/* AMD64 NX 处理器登记失败由登记入口记录并终止。 */
void wow64_amd64_context_veh_register(void);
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

PE32 的 x86 捕获入口直接定义在 `context_x86.asm`。`CONTEXT_CAPTURE_X64` 生成 PE32+ 和 PE32 WoW64 的 AMD64 捕获入口。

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

PE32 的 `CONTEXT_INTEGER` 只提供 EAX、ECX、EDX、EBX、ESI 和 EDI，`CONTEXT_CONTROL` 提供 ESP 和 EBP。合入同一 Uc 时，每项只写对应通用寄存器的低 32 位，高 32 位由该 Uc 保留。单次 NX 输入槽只交付这些低位，不为高位提供数据。EIP 表示完整的 x86 续行地址，零扩展为 PC。公开寄存器写入仍按[寄存器别名规则](../L0-patches/unicorn/x86.md#公开虚拟寄存器与快照)处理。

PE32 的传输结构只读写 8 项整数、XMM 和 AVX 上半部。系统 `ExtendedRegisters` 与 `fx` 之间复制 512 字节，Uc 只从其中读写 x87 和 XMM0–7 等有效字段。AVX 上半部传输 128 字节。R8–15、XMM8–15 和 YMM8–15 上半部留在 Uc 中。PE32+ 读写 16 项。纯仿真模式变化及公开快照不经过本结构。

### x87 系统格式转换接口

以下转换函数私有于 `src/backend/runtime/context/context_state.c`。context 的现场导入导出及 thread handler 的实际 Get/Set 共用同一算法，不能按调用方复制实现。FXSAVE 的压缩 tag、逻辑 ST 寄存器与系统 FNSAVE 表示不同；这是 Uc CPU 与外部系统格式之间的实际语义转换，不能以普通字节复制或 Windows CopyContext 替代。系统布局见 [FLOATING_SAVE_AREA](https://learn.microsoft.com/en-us/windows/win32/api/winnt/ns-winnt-floating_save_area)。

```c
/* 当前实际调用帧，HOST/GUEST 均可；无项目锁、无分配、无阻塞，非 VEH。
 * 输入为调用方已有 FXSAVE 的 512 字节；输出使用真实 x86 FLOATING_SAVE_AREA 布局。
 * 完整转换 x87 tag、80 位寄存器、控制/状态和 FIP/FDP；不运行 Uc 或样本。
 * 输入输出仅借用至返回，不切 ABI 或 HOST/GUEST，不产生额外失败结果。 */
#if !defined(_WIN64)
static void context_fx_to_fnsave(const uint8_t * fx,
    FLOATING_SAVE_AREA * floating);
/* 相同线程、锁和借用约束；把 x86 浮点请求合入调用方已有 FXSAVE。
 * 只更新 x87 对应字段，保留未请求的 SSE/AVX；输出仍由本次调用帧持有。 */
static void context_fnsave_to_fx(uint8_t * fx,
    const FLOATING_SAVE_AREA * floating);
#endif
```

## NX 交接

受管代码在 GUEST 原生环境中触发执行访问违例。VEH 保存现场并交付恢复目标，Windows 在 GUEST 完成分派。PE32 的 AMD64 VEH 借用已发布低表版本或查询 AMD64 高表，只有系统发布该线程的 PE32 后端模块 TLS 后才能认领。PE32 的 x86 与 PE32+ 的 AMD64 使用本构建的分派链。 [异常处理范围](exception.md#异常处理范围) · [VCH 适用边界](exception.md#vch-适用边界)

样本 callback 的 Windows 帧、栈、错误值及异常环境一直属于 GUEST。受管入口经同一 NX 路径回到 HOST 仿真，原生续行或返回时沿原 GUEST 帧继续。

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

```mermaid
flowchart TD
    AV["GUEST：Windows 交付执行访问违例"] --> OWN{"实际故障地址等于 PC<br/>region 为可执行且后端已撤 X<br/>真实页已提交、无 guard、无实际 X<br/>PE32 的 AMD64 路径须已有模块 TLS"}
    OWN -->|否| WINDOWS["EXCEPTION_CONTINUE_SEARCH<br/>Windows 继续搜索"]
    OWN -->|我方 NX| SAVE["VEH 在改写系统记录前保存实际有效 CPU 组"]
    SAVE --> HOST{"已有 HOST 续行？"}
    HOST -->|固定 Wine PE32+| DIRECT["系统直接安装原 HOST CPU 和栈<br/>HOST 续行先交接 TEB 字段"]
    HOST -->|其余已有续行| LAND["系统进入同位数 GUEST landing<br/>安装原或等效 HOST 现场及环境"]
    HOST -->|无| FIRST["VEH 外首次落点取得或复用线程资源<br/>建立并安装同位数 HOST 入口"]
    DIRECT --> IMPORT["HOST 消费有效组，合入同一 Uc"]
    LAND --> IMPORT
    FIRST --> IMPORT
```

guest 自改系统模块的字节或保护由 Windows 和 guest 处理。

### NX 输入的保存与消费

| 来源 | VEH 写入 | HOST 消费 |
|---|---|---|
| PE32 的 x86 NX，有原续行 | 本线程后端 TLS 的 `nx_cpu` 和 `nx_flags` | `context_resume_x86_nx` 合入原帧借用的 `guest_cpu`，清有效组，由调用方导入 |
| PE32 的 AMD64 NX，有原续行 | 直接写入原 HOST 帧借用的 `guest_cpu` | 原调用链将现场导入同一 Uc |
| PE32+ 的 AMD64 NX，或任一模式首次接入 | 本线程后端 TLS 的 `nx_cpu` 和 `nx_flags` | `context_guest_import_nx` 导入同一 Uc 并结束输入期限 |

PE32 初始化交付 `context.wow64`、`context.nx_cpu` 和 `context.nx_flags` 的字节偏移。AMD64 VEH 由 TEB32 的真实 TLS 表和后端索引定位该模块块，以本机 SDK 解释来源。CS 随段现场保存，首次输入中的 YMM 高半部由系统的实际 AVX 有效组决定。VEH 返回即结束对原系统记录的借用，Uc 的读写和合入在 VEH 外完成。 [初始化顺序](../L3-loader/init.md#初始化顺序) · [系统布局与复制](#系统布局与复制) · [VEH 回调](https://learn.microsoft.com/en-us/windows/win32/api/winnt/nc-winnt-pvectored_exception_handler) · [PE TLS 机制](https://learn.microsoft.com/en-us/windows/win32/debug/pe-format#the-tls-section)

```c
/* wow64/context/context.c。AMD64 VEH 借用系统现场，填写首次数值输入并返回有效组。 */
static DWORD save_first_nx(runtime_cpu_state_t *cpu, const CONTEXT *source);
/* 取得 PE32 线程资源。交接汇编借用 work 中本次的 R13、R14、R15 至返回。
 * 返回配对对象所持的 TEB32 环境保存值，供首次原生 HOST 安装。 */
context_teb_views_t *wow64_call_x86_first_thread_open(const uint64_t *work);
context_teb_views_t *context_wow64_first_thread_open(void);
```

### NX 落点

| 路径 | 系统安装目标与输入 |
|---|---|
| 固定 Wine PE32+，当前线程已配对且 `host_context->ContextFlags` 有效 | VEH 将已捕获 HOST 现场的 PC、SP、CS、SS、EFLAGS、ABI 非易失通用寄存器及所需浮点组写入系统恢复记录。有效组、调试字段及扩展 XSTATE 仍归系统。VEH 通过易失的 RAX 向 `context_host_capture` 原返回点交付直接恢复信号，正常 `NtContinue` 使用切出时置零的信号。恢复后 `context_run_guest` 在调用任何函数前保存 GUEST TEB、安装 HOST TEB |
| 其余承载 ABI 的 NX | 系统恢复到 `context_landing`，有原续行时用 `context_switch(thread, NULL)` 安装 HOST，无原续行时进 `context_first_landing` |
| PE32 的 AMD64 NX | VEH 将 RIP 设为 AMD64 C 落点，在原 GUEST 栈上为 RSP 留出返回槽和 32 字节 shadow space，并以 RCX 交付普通往返的配对环境或首次接入的 PE32 模块 TLS 块。Windows 进入相应的 C 入口后，入口将无调用者的返回槽置零 |

首次落点在 VEH 外建立或复用配对和 HOST 栈，由同位数 `NtContinue` 安装 HOST 入口。首次 AMD64 入口通过固定 ABI 到达 PE32 线程入口。取得线程资源和建立首次现场都使用输入中的 R13、R14、R15，供 x86 API 的系统转换沿原 WoW64 工作帧继续。系统整数组缺席时这三个落点工作值为零，Uc 仍按有效组合入。 [线程接入流程](thread.md#首次线程接入与资源回收)

首次 AMD64 落点从线程接入取得的 HOST 栈范围和保证栈大小设置 TEB64 栈字段。已有 AMD64 环境时，恢复原 HOST TEB64 的两个错误值，包括关闭原 Uc 后再次接入。首次在 GUEST 建立 AMD64 环境时，两个 HOST 错误值从零开始。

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
    VEH -->|PE32 的 AMD64 普通交回写入借用的数值现场| TEMP
    IMAGE["后端映像"] -->|映像期持有| CHAIN["VEH 链句柄、叶锁及原子指令入口"]
```

配对资源的取得、锁及回收见[配对环境建立与回收](#配对环境建立与回收)；现场内容范围见[现场范围](#现场范围)。

## 失败边界

| 条件 | 处理与边界 |
|---|---|
| `context_init` 布局或入口准备失败 | 在发现处经后端诊断日志记录并终止（见 [common 致命终止](../L1-common/trace.md#致命终止)） |
| `context_env_open` 中 `InitializeContext2` 初始化 HOST 现场失败 | 在配对发布前记录原系统错误并终止，`host_allocation` 随进程终止回收 |
| `context_env_open` 中 `DuplicateHandle` 失败 | 先保存原系统错误，再释放 `host_allocation`，记录原错误并终止 |
| `InitializeContext2` 容量查询 | `ERROR_INSUFFICIENT_BUFFER` 是系统给出大小的正常结果；其余实际系统失败在发现处记录并按原失败边界终止 |
| `NtContinue` 实际返回到任一方向的安装调用点 | 恢复来源环境，在发现处按当前实际 ABI 记录目标端和原 NTSTATUS，经 [common 致命终止](../L1-common/trace.md#致命终止)结束进程 |
| 已暂停目标的现场采集或安装失败 | 在实际系统入口处记录错误，经后端诊断日志终止进程 |
| VEH 查询候选受管 NX 的页状态失败 | 认领前，承载 ABI 记录 `VirtualQuery` 的 Win32 错误并终止。PE32 的 AMD64 VEH 通过 AMD64 ntdll 初始化绑定的 `RtlRaiseStatus` 提交 `NtQueryVirtualMemory` 的原 NTSTATUS，入口与原生异常投递共用 |
| VEH 遇到非我方 NX | 返回 `EXCEPTION_CONTINUE_SEARCH`，交 Windows 搜索；不恢复 guest 修改的字节或权限 |
| VEH 登记或摘除（Add/Remove）失败 | 先释放叶锁，再经后端诊断日志记录并终止，不发布部分登记 |
| 系统未处理异常通知 | 经同一环境切换返回原 UC 错误通道；不表示展开或调用已完成，保留 pending，见 [真实调用返回与异常](execute.md#真实调用返回与异常) |
