# WoW64 跨模式执行设计

本文定义 PE32 后端的 WoW64 扩展设计。每条真实线程只有 HOST 和 GUEST 两套上下文。HOST 使用同一 Uc 按 GUEST 的 CS 描述符仿真 x86 和 AMD64，遇到原生目标时安装 GUEST 现场，由 Windows/Wine 继续执行。Python、Unicorn 和普通 PE32 后端代码使用 x86 ABI，WoW64 专用代码按各入口的实际 ABI 执行。独立 PE32+ 产品按本机构建。 [同一 Uc 的逻辑执行模式](modules/L2-runtime/execute.md#同一-uc-的逻辑执行模式)

## 实现范围

PE32 在同一 Uc 中支持混合位数仿真和完整地址内存访问。原生切出与受管 NX 交回分别按 GUEST 的实际模式使用同位数落点。PE32 模块 TLS 发布后，首次 AMD64 受管 NX 可进入既有线程接入流程。 [平台范围](architecture.md#平台范围) [一次原生往返](#10-原生现场异常与同一次上下文交接) [首次接入](#104-输入保存交回和结果消费)

普通 AMD64 NT 按实际地址观察和干预。直接系统调用按实际指令 ABI 选择监控，并在原页撤 X 时由调用准备安排原生执行和续行。进程初始化先完成 PE32 阶段，再以一次固定 ABI 调用完成 AMD64 阶段。 [直接系统调用](#6-syscall-的识别干预与实际执行) [进程初始化](#12-初始化与模块协作)

<a id="10-原生现场异常与同一次上下文交接"></a>
<a id="同位数交接"></a>

## 一次原生往返

**同位数交接是本设计的核心约束。当前线程在 HOST/GUEST 之间交接执行时，来源端交接点与目标落点的实际 CPU 模式相同。** 进入原生执行时以 GUEST 目标 CS 选择交接位数。受管 NX 交回时以系统交付的实际 GUEST 来源 CS 选择交接位数，首次接入也沿此规则。同一端内的 x86 ↔ AMD64 随实际调用帧按 ABI 交接。 [线程上下文与 ABI](architecture.md#线程上下文基础)

`execute` 从 Uc 取得原生执行所需的 GUEST 现场。普通调用按真实目标地址查询监控项，系统调用按[指令 ABI](#6-syscall-的识别干预与实际执行)交付，未被 hook 消费的仿真故障按故障模式准备系统异常记录和故障现场。进入 GUEST 后，Windows/Wine 沿真实 GUEST 帧执行调用、回调、返回、异常搜索及展开。 [执行边界](modules/L2-runtime/execute.md#唯一环境切换契约)

```mermaid
sequenceDiagram
    participant U as 同一 Uc
    participant H as HOST 原调用点
    participant E as HOST 切出点
    participant G as GUEST 原生调用链
    participant R as HOST 交回落点
    U->>H: 交付原生事件及 GUEST 现场
    H->>E: 按实际 ABI 到达 GUEST 目标模式
    E->>G: 保存本次完整 HOST 续行与环境，安装同位数 GUEST 现场及环境
    G->>G: 真实调用、回调、返回或异常分派
    opt 进入受管代码触发我方 NX
        G->>G: 对应 VEH 保存有效 CPU 组，系统在原 GUEST 栈上恢复到 GUEST landing
        G->>G: landing 根据已保存的 HOST 续行和原调用帧取得同位数 HOST 现场
        G->>R: 保存 GUEST 环境，安装同位数 HOST 现场及环境
        R->>H: 沿原 HOST 调用链继续
        H->>U: 合入 GUEST 来源有效组
        H->>H: call_return 观察实际返回
        H->>U: 继续仿真
    end
```

受管回调触发 NX 时，同一 Uc 从回调现场继续，样本随后沿原 Windows 调用帧续行。尚未观察到返回的记录仍留在本线程的调用记录栈中。停止和继续使用同一个 Uc。 [API 调用与返回](modules/L2-runtime/api.md#调用与返回控制流)

<a id="32-分模式的-host-槽与实际续行"></a>

### 恢复本次 HOST 续行

HOST 切出点保存的续行与原 HOST 调用帧在这次往返期间有效。对同一次 HOST 续行，x86 和 AMD64 的 `CONTEXT` 是各自 ABI 下的等效恢复现场。两者恢复到原 HOST 调用链的同一逻辑阶段，并完成该阶段尚待执行的工作。待恢复现场与 NX 来源同位数时，直接安装原保存现场。位数不同才计算临时目标现场。没有待恢复续行时，进入[首次接入](#104-输入保存交回和结果消费)。

例如，x86 HOST 经固定原型到 AMD64 切出点后保存 AMD64 续行。GUEST 在 AMD64 触发 NX 时，恢复这个续行，再沿原 ABI 返回 x86 调用者。GUEST 在原生执行期间转入 x86 后触发 NX 时，x86 VEH 保存 GUEST 有效组，由 x86 landing 安装本次等效的 x86 HOST 现场。

#### 跨位数 CONTEXT 转换函数

AMD64 GUEST 落点在 `wow64/context/context.c` 内调用 `wow64_native_context_x86_to_amd64`，从原 x86 现场和 AMD64 SDK 底本构造临时 HOST 现场。`Rip` 取 `landing`，`Rsp` 和 `Rcx` 取源 `Esp`，`Rdx` 取源 `Eip`。调用方负责目标现场的存储、环境交接及安装。

```c
/* wow64/context/context.c，AMD64，借用本次交回所需的 SDK 对象。 */
static void wow64_native_context_x86_to_amd64(const WOW64_CONTEXT *source32,
    const CONTEXT *saved64, gaddr_t landing, CONTEXT *target64);
/* wow64/runtime.h，PE32。返回 frame32 或本次填充的 target32。 */
const CONTEXT *wow64_context_prepare_x86_resume(gaddr_t environment,
    const CONTEXT *frame32, CONTEXT *target32);
```

跨位数 NX 交回时，context 在 VEH 之外借用仍存活的原 HOST 调用帧和同一 HOST 调用链的实际保存现场。当前两种交回的用法如下。

| 方向 | 本次交接的输入 | 临时目标 `CONTEXT` |
|---|---|---|
| x86 HOST → AMD64 HOST | `source32` 提供原 x86 HOST 调用帧的入口 `Esp`。`saved64` 提供本次 HOST 现场中的 AMD64 SDK 底本，包括段值及固定 ABI 交接时保存的 `R13`、`R14`、`R15`。 | `target64` 以 `saved64` 为底本，`Rip` 取本次 HOST 续行的 AMD64 落点。该落点以原 `Esp` 为帧入口时，`Rsp` 和 `Rcx` 取该值，由 AMD64 HOST 落点在原帧上按实际 ABI 返回 x86。 |
| AMD64 HOST → x86 HOST | AMD64 单元经 `environment` 读取本次 HOST 槽。`frame32` 来自仍存活的原 x86 HOST 调用帧，提供恢复所需的 x86 现场和栈位置。 | `target32` 以 `frame32` 为底本，`Eip` 和 `Esp` 取等效续行在原 x86 HOST 调用帧中的位置。实际有效的 AMD64 浮点组提供 ABI 保留的 MXCSR 控制位。 |

目标缓冲区按对应 SDK 所需容量和对齐在本次交接帧中取得。底本提供的有效组随系统布局一起复制，涉及 XSTATE 时沿既有 SDK 现场复制契约处理。GUEST landing 保存来源环境并安装 HOST 环境，再以目标现场恢复到等效续行。该续行完成本次交回，将 GUEST 有效组交给 Uc。 [SDK 现场布局与有效组](modules/L2-runtime/context.md#系统布局与复制) [WoW64 原生工作帧](windows/wow64.md#一次-x86-系统服务的完整往返)

x86 GUEST 落点通过 `wow64_context_prepare_x86_resume` 取得原或等效的 x86 现场，并在同一调用内交换 TEB64 环境和结束本次交接借用。返回的指针指向调用方的现场存储，由 x86 交回直接安装。

<a id="105-按目标-cs-选择-ntcontinue"></a>

### 按目标 CS 选择 NtContinue

x86 交接点通过 `context_switch` 使用 x86 SDK `CONTEXT` 和 x86 ntdll 的 `NtContinue`，其系统转换由 WoW64 维护。AMD64 交接点使用 AMD64 SDK `CONTEXT` 和 x64 ntdll 的 `NtContinue`。在安装另一端的环境之前，交接点已准备好目标现场和恢复调用所需的实参。到达同位数目标落点时完成切换。`NtContinue` 实际返回时，恢复来源环境并沿已有致命边界处理。 [线程上下文切换](modules/L2-runtime/context.md#线程上下文切换) [系统恢复边界](windows/wow64.md#恢复现场与-callback-边界)

#### 两种 SDK 的现场入口

x86 的采集、安装及投递入口使用 x86 SDK 对象，AMD64 的对应入口使用 AMD64 SDK 对象。PE32 将交给 AMD64 入口使用的对象地址保留为完整 `gaddr_t`。两个恢复调用点按各自原生 ABI 调用 `NtContinue(target, FALSE)`。已暂停线程的 Get/Set 入口各调用同位数系统 API，保留实际返回状态和调试组。以下指针只在实际采集、安装或调用期内借用。

跨 ABI 的数值现场由 `context/context.h` 交付。它表示同一 Uc 或本次 HOST 帧交付的 CPU 值，`CONTEXT`、系统指针和保存组标志在对应的现场接口处解释。

```c
typedef struct runtime_cpu_segment {
    uint64_t base;           /* 展开的完整线性基址。 */
    uint32_t limit;          /* 实际段界限。 */
    uint32_t flags;          /* 实际段描述符的架构属性。 */
    uint16_t selector;       /* 安装时消费的段选择子。 */
} runtime_cpu_segment_t;

typedef struct runtime_cpu_state {
    uint64_t gpr[16];        /* 逻辑 CPU 通用寄存器，SP 由 gpr[4] 交付。 */
    uint64_t pc;             /* 完整 PC，供交接和译码。 */
    uint32_t eflags;         /* 本次架构标志，保存原故障现场的 TF。 */
    uint8_t fx[512];         /* 实际有效的 x87 和 SSE 的 FXSAVE 值。 */
    uint8_t ymmh[256];       /* 有效 AVX 特性中的 YMM 高半部。 */
    runtime_cpu_segment_t segment[6]; /* ES、CS、SS、DS、FS、GS 的段缓存。 */
} runtime_cpu_state_t;

/* 同一 Uc 的数值现场读写。state 仅当前调用借用，不运行 Uc 或 hook。 */
void uc_win_cpu_state_get(uc_engine *uc, runtime_cpu_state_t *state);
void uc_win_cpu_state_set(uc_engine *uc, const runtime_cpu_state_t *state);
```

```c
/* context/context.h，PE32。进程期 SDK 容量、CPU 有效组及 XSTATE 掩码。 */
extern uint64_t g_context_size;
extern DWORD g_context_flags;
extern uint64_t g_context_xstate;

/* guest_cpu 为同一 Uc 的数值现场，NULL 从目标配对安装已准备的 HOST。
 * 当前线程经 NtContinue 续行，已暂停目标安装后保持系统挂起。 */
void context_switch(runtime_thread_record_t *thread, runtime_cpu_state_t *guest_cpu);
/* 从同一 Uc 导出目标请求组，或向同一 Uc 合入本次 NX 来源有效组。 */
void context_guest_export(uc_engine *uc, CONTEXT *out);
void context_guest_import_nx(uc_engine *uc, const context_thread_env_t *env);
/* 原生 SDK 组与数值现场互转；read 返回实际保存的有效组。 */
DWORD context_cpu_read(runtime_cpu_state_t *cpu, const CONTEXT *source,
    DWORD flags, uint64_t xstate);
void context_cpu_write(const runtime_cpu_state_t *cpu, CONTEXT *target);
NTSYSAPI NTSTATUS NTAPI NtContinue(CONTEXT *target, BOOLEAN alert);

/* x86 VEH 的进程登记，成功返回 true。两个 landing 由系统恢复到 GUEST 后执行。 */
bool context_veh_register(void);
void context_landing(void);
__declspec(noreturn) void context_first_landing(void);

/* PE32 仿真 TEB64 字段访问。offset 为实际 TEB64 内字节偏移，
 * size 为访问宽度。views/environment 在本次调用内借用。 */
uint64_t wow64_context_teb_read(context_teb_views_t *views,
    gaddr_t *environment, unsigned offset, unsigned size);
void wow64_context_teb_write(context_teb_views_t *views,
    gaddr_t *environment, unsigned offset, unsigned size, uint64_t value);
/* 线程解除配对，使用 AMD64 原分配基址结束环境资源的生命周期。 */
void wow64_context_close(gaddr_t environment);

/* wow64/native.h。AMD64 SDK 布局容量包含最大请求组，storage 归实际调用者。 */
ULONG wow64_context_length(void);
DWORD wow64_context_flags(void);
CONTEXT *wow64_context_initialize_storage(void *storage, DWORD flags);
/* AMD64 HOST 捕获本次实际续行，或从同一 Uc 的数值现场导出 SDK 组。 */
void wow64_context_capture(CONTEXT *out) __attribute__((returns_twice));
void wow64_context_guest_export(const runtime_cpu_state_t *cpu, CONTEXT *out);
/* Windows 分派入口；information 仅在 VEH 内借用。 */
static LONG CALLBACK context_veh(EXCEPTION_POINTERS *information);
/* wow64/context/context.c 私有。系统在 GUEST 栈直接进入，
 * 以 AMD64 C ABI 交付本次借用的配对环境，再安装 HOST 续行。 */
static __declspec(noreturn) void wow64_native_context_landing(wow64_thread_context_t *env);
/* 同文件私有。系统直接进入此入口，用本线程模块 TLS 块处理首次 NX。 */
static __declspec(noreturn) void wow64_native_context_first_landing(const BYTE *block);
```

`context_switch` 根据交付的数值现场选择普通切出和已暂停目标的安装 ABI，异常模块按故障现场的 CS 选择投递 ABI。各入口在实际 ABI 处构造本机 `CONTEXT`。PE32 从系统实际交付的寄存器更新本次 `guest_cpu`，首次接入使用配对内的 NX 输入槽。普通切出和故障投递进入 AMD64 时由同一真实 HOST 调用链交付数值现场，固定入口保存 x86 续行，AMD64 安装入口保存原生续行。安装最终调用已绑定的 x64 `NtContinue` 或 `NtSetContextThread`。

### 仿真故障投递

```c
/* runtime.h。返回值表示是否使用首次机会。 */
bool runtime_exception_convert(uc_engine *uc,
    const runtime_exception_facts_t *fault, EXCEPTION_RECORD64 *record);

/* runtime.h。HOST 帧准备投递入口，按实际 ABI 进入 GUEST。 */
void runtime_exception_deliver(runtime_cpu_state_t *cpu, const EXCEPTION_RECORD64 *fault, bool first);

/* context.h，按各调用点实际 ABI 编译的固定 GUEST 落点。 */
__declspec(noreturn) void __fastcall context_access_call(
    const uintptr_t *arguments, uintptr_t origin_pc);
__declspec(noreturn) void __fastcall context_atomic_call(
    const uintptr_t *arguments, uintptr_t origin_pc);
```

普通故障投递分别准备目标恢复现场和故障源现场。前者进入本次固定 GUEST 投递点，后者保留原故障 PC、SP 和有效组并随原生记录交给 `NtRaiseException`。原访存和原子调用点按各自固定实参形成本机栈帧，参数区只借用至本次实际往返结束。

### Windows 对象同步与回调范围

在本文覆盖的原生执行路径内，支持范围以 Windows 在同一调用链和线程状态下实际提供的能力为准。临界场景也沿系统已有的返回、异常分派或终止路径处理。固定 Wine 以本项目所用版本的实际行为为准。 [Windows 机制复用](../AGENTS.md#windows-机制复用)

Windows 对象的调用顺序、线程间同步、句柄及对象的使用期限由样本负责。后端按样本的实际调用链保存、安装和恢复执行现场，Windows/Wine 负责挂起、等待、唤醒和回调分派，并交付实际结果。后端的元数据锁只保护各模块持有的自有状态。 [Windows 对象同步与 handler 收尾](../AGENTS.md#windows-对象同步与-handler-收尾)

Suspend 成功后，context 从目标 PE32 TLS 取得交接记录。暂停实际 AMD64 HOST 或准备安装 AMD64 GUEST 时，`context.views.host_cpu64` 指向的 AMD64 SDK 槽保存原系统现场及调试组，包括原控制现场的实际 CS。实际 HOST 为 x86 时，保留该兼容 CS 可在 Resume 前撤销原生 AMD64 GUEST 的控制现场。实际 HOST 为 AMD64、GUEST 为 x86 时，由原生 SDK 安装 GUEST 的兼容 CS 和原逻辑 x86 现场。两端都使用 x86 时，现场由 PE32 的 `host_context` 持有。现场和既有线程环境安装后，目标由 Windows 保持挂起。

Resume 使用本次保存槽及原系统格式恢复 HOST 现场和环境，结束保存现场的有效期，再调用原 Resume。Windows 实际恢复后从被暂停的 HOST 指令继续。期间成功提交的 SetContext 修改由目标 Uc 持有，AMD64 请求以完整宽度读写虚拟调试组。 [线程控制](modules/L2-runtime/handler/thread.md#线程职责)

PE32 WoW64 中，x86 APC 沿系统的 x86 APC 分派帧执行，受管回调通过同位数交接继续仿真，原等待结果由系统交付。在 32 位线程上投递并执行 AMD64 APC 回调属于本设计范围之外。 [APC 与系统回调](windows/wow64.md#apc系统回调与嵌套执行)

<a id="104-输入保存交回和结果消费"></a>

## 首次受管 NX 接入

系统已发布本线程的 PE32 模块 TLS 且受管 NX 到达时，若没有可恢复的 HOST 续行，首次接入流程建立本次 HOST 调用帧。AMD64 接入复用 x86 的线程资源和 Uc 流程。两种 VEH 都经本线程 TEB32 的系统 TLS 原表和后端模块索引定位这份静态 TLS。固定 Wine 的原生线程启动早于 PE32 TLS 发布时，异常沿系统分派。 [线程首次接入与资源回收](modules/L2-runtime/thread.md#首次线程接入与资源回收) [后端 TLS 定位](modules/L2-runtime/thread.md#后端-tls-定位) [固定 Wine 的线程启动边界](modules/L2-runtime/exception.md#异常处理范围)

```mermaid
flowchart TD
    N["GUEST：受管 NX，系统交付本机 CONTEXT"] --> S["VEH：将有效 CPU 组及所需 XSTATE 写入 PE32 TLS 的单次输入"]
    S --> L["系统在原 GUEST 栈上恢复到同位数 landing，离开 VEH"]
    L --> P["GUEST landing：解释实际 SDK 输入，取得配对与 HOST 栈并交付数值现场"]
    P --> T["建立并安装与 GUEST 故障来源同位数的 HOST CONTEXT 及环境"]
    T --> H["HOST：取得或创建唯一 Uc，导入本次有效组"]
    H --> U["按原 GUEST PC 开始仿真"]
```

AMD64 路径使用 AMD64 SDK `CONTEXT` 读取故障现场和安装 HOST 入口。系统异常指针借用至 VEH 返回。AMD64 GUEST 落点消费 TLS SDK 输入，经既有 PE32 资源取得调用发布数值现场和有效组。PE32 HOST 沿原线程入口向 Uc 导入该输入，从原 GUEST `RIP` 开始仿真。该线程的 Uc 已关闭时，接入沿原流程复用配对和 HOST 栈。

<a id="31-既有状态与共享元数据"></a>

## 线程状态与所有权

```mermaid
flowchart LR
    TLS["PE32 后端静态 TLS"] --> REC["context 管理的真实线程配对记录"]
    REC --> UC["唯一 Uc：GUEST 逻辑 CPU"]
    TLS --> NX["VEH 写入，HOST 导入的单次输入"]
    TLS --> ENV["context：实际 SDK 现场与两端 TEB 保存值"]
    TLS --> OWN["thread：HOST 栈、日志及样本静态 TLS 寻址表"]
    TLS --> CALL["call：同一待返回记录栈"]
    UC --> CLOSE["Uc 关闭：撤销缓存登记，清空 Uc 槽及回收待返回记录"]
    REC --> EXIT["线程退出：结束消费者并解除配对"]
    ENV --> EXIT
    OWN --> EXIT
```

AMD64 单元通过 PE32 的 `context.wow64` 地址值定位本机 SDK 对象，并负责其分配和释放。AMD64 访问 PE32 对象时按字段的原宽度和偏移解释。关闭 Uc 后配对保留到线程退出。现场存储、HOST 栈和身份句柄由各自的持有者在消费者结束后回收。线程记录随 Windows 的静态 TLS 回收。 [TLS 定位](modules/L2-runtime/thread.md#后端-tls-定位) [配对生命周期](modules/L2-runtime/context.md#配对环境建立与回收)

### PE32 TLS 与 AMD64 现场布局

`runtime_host_tls_t` 仍是 Windows 提供的同一个 PE32 静态 TLS 对象。`context.wow64` 持有 AMD64 原生环境的地址值。新增的 `wow64_nx` 是系统交付 NX 时可直接使用的单次输入存储。PE32 的容量和对齐由 AMD64 编译目标对 `wow64_nx_input_t` 求 `sizeof` 和 `_Alignof`，作为构建输入交给 PE32。PE32 取得字段偏移，AMD64 按本机 SDK 读写该块。

```c
/* wow64/runtime.h，PE32。容量与对齐取自 AMD64 的 wow64_nx_input_t。 */
typedef struct wow64_nx_storage {
    _Alignas(WOW64_NX_INPUT_ALIGN)
    unsigned char storage[WOW64_NX_INPUT_SIZE]; /* 同一 TLS 中的 AMD64 单次输入。 */
} wow64_nx_storage_t;

/* context/context.h。栈地址是系统值，栈分配仍归 thread。 */
typedef struct context_teb_values {
    gaddr_t stack_base;          /* 本端栈上界。 */
    gaddr_t stack_limit;         /* 系统维护的当前栈下界。 */
    gaddr_t deallocation_stack;  /* 环境安装时的栈分配基址。 */
    uint32_t guaranteed_stack;   /* 系统栈保证长度。 */
    uint32_t last_error;         /* 本端 LastErrorValue。 */
    uint32_t last_status;        /* 本端 LastStatusValue。 */
} context_teb_values_t;

typedef struct context_teb_views {
    context_teb_values_t host;   /* HOST 的 TEB32 保存值。 */
    context_teb_values_t guest;  /* GUEST 的 TEB32 保存值。 */
    gaddr_t host_exception_list; /* x86 HOST 的 SEH 链头。 */
    gaddr_t guest_exception_list;/* x86 GUEST 的 SEH 链头。 */
    context_teb_values_t host_teb64, guest_teb64;
    gaddr_t host_cpu64;           /* 完整 AMD64 SDK 缓冲地址，AMD64 按本机布局使用。 */
    bool guest_teb64_stack_installed; /* 同次 Suspend 实际安装的 TEB64 栈字段范围。 */
} context_teb_views_t;

/* context/context.h，PE32。 */
typedef struct context_thread_env {
    context_teb_views_t views;        /* 两端 TEB 保存值和 AMD64 HOST SDK 槽地址。 */
    runtime_tls_view_t guest_tls;     /* thread 管理期限的 GUEST 仿真寻址表。 */
    gaddr_t wow64;                    /* AMD64 环境地址值，仅 AMD64 解释。 */
    void *host_allocation;             /* x86 SDK 现场的分配基址，解除配对时释放。 */
    CONTEXT *host_context;             /* 借用上一字段内的 x86 HOST 现场。 */
    runtime_cpu_state_t context_nx_cpu; /* 供 PE32 HOST 导入的 NX 数值现场。 */
    DWORD context_nx_flags;             /* 本次输入的有效组。 */
} context_thread_env_t;

/* runtime.h，PE32。唯一实例由 thread.c 定义。 */
typedef struct runtime_host_tls {
    uint64_t thread_log_file;                  /* thread 所有，trace 借用。 */
    runtime_thread_record_t record;             /* 静态 TLS 内嵌的线程记录。 */
    gaddr_t runtime_thread_host_stack_allocation;/* thread 所有的 HOST 栈基址。 */
    context_thread_env_t context;               /* context 所有的现场与环境。 */
    call_state_t call;                          /* 本线程 HOST 的唯一调用记录栈。 */
    wow64_nx_storage_t wow64_nx;                   /* AMD64 VEH 写入，首次 AMD64 GUEST 落点消费。 */
} runtime_host_tls_t;

extern __declspec(thread) runtime_host_tls_t runtime_host_tls_block;
```

```c
/* wow64/context/nx.h，AMD64。存储嵌在 PE32 的同一 TLS 模块块。 */
typedef struct wow64_nx_input {
    CONTEXT cpu;          /* Windows 交付的 CPU 组及 ContextFlags。 */
    DWORD64 xstate;       /* 本次实际交付的扩展特性。 */
    M128A ymm_high[16];   /* 有效 AVX 特性对应的 YMM 上半部。 */
} wow64_nx_input_t;

/* wow64/context/context.c，AMD64。分配尾部提供 views->host_cpu64 的 SDK 空间。 */
typedef struct wow64_thread_context {
    const WOW64_CONTEXT *x86_host;      /* x86 切出期间借用的实际 x86 HOST 续行。 */
    const uint64_t *work;               /* 借用固定调用帧的 WoW64 工作寄存器。 */
    context_teb_views_t *views;          /* 配对期借用唯一环境记录。 */
    runtime_cpu_state_t *cpu;           /* 普通往返期间借用的 HOST 数值现场。 */
} wow64_thread_context_t;
```

`context_thread_env_t` 是 PE32 线程交接的权威记录。`views` 在同一记录中持有 TEB32、TEB64 保存值、AMD64 HOST SDK 槽地址和本次实际安装范围。`context.wow64` 保存 AMD64 背衬的原分配基址，解除配对时回收。AMD64 单元借用 `views`，按本机布局消费 SDK 缓冲；GUEST SDK 现场由本次实际调用帧持有。原生切出和交回在同一次原 HOST 帧上恢复，实际 CPU 组由系统现场的 `ContextFlags` 交付。首次 AMD64 NX 由 VEH 写入 `wow64_nx`，系统指针的借用止于 VEH 返回。AMD64 GUEST 落点消费 SDK 记录，PE32 HOST 导入有效数值组，两个消费点各自清除已读输入的有效组。

<a id="33-teb-视图与环境消费"></a>

### TEB 环境与样本静态 TLS

context 在同一次 HOST/GUEST 交接中按实际消费者保存和安装 TEB32、TEB64 的栈边界、错误值及 x86 SEH 等已隔离字段。真实 TEB64 栈字段使用本机宽度，x86 系统工作帧仍用系统维护的实际栈。仿真改道按访问的实际 TEB 地址和字段宽度选择视图。 [线程环境字段](modules/L2-runtime/context.md#线程环境字段)

带静态 TLS 的 PE32 主 EXE 在仿真中经 TEB32 根字段访问样本固定表，表项宽度为 4 字节。AMD64 仿真代码显式访问同一 TEB32 字段时沿用该视图。系统 TLS 原表和各模块块仍由 Windows/Wine 管理，原生代码按实际 ABI 访问系统线程环境。 [样本静态 TLS 寻址](modules/L2-runtime/thread.md#静态-tls-寻址视图)

<a id="22-实际函数调用边界"></a>

## 普通 ABI 调用与共享资源

### 双向 ABI 交接代码

x86 与 AMD64 函数按实际原型交接。x86 发起使用 `wow64/context/context_x86.asm`，AMD64 发起使用 `wow64/context/context_x64.asm`。调用点负责形成本次目标 ABI 的栈参数、对齐及寄存器位置，正常返回后沿原调用帧继续。跨 ABI 交付的 `gaddr_t` 保留完整数值宽度，PE32 对象指针仍使用承载布局。实参是句柄时按原系统接口的语义交付。同位数函数直接调用。Windows/Wine 调用 VEH 时使用真实系统分派帧，handler 在当前 GUEST 原生帧读取实际参数。 [统一内部接口与外部调用边界](modules/L2-runtime/context.md#统一内部接口与外部调用边界)

普通调用优先使用当前真实 CPU 模式下已经可用的等效入口。AMD64 代码使用本位数的已绑定 ntdll 和本位数实现，x86 代码使用本位数入口。实际操作需要完整的高地址寻址、目标 ABI 的系统现场、另一位数的调用帧或其专属资源时，才通过固定原型交接。资源由原所有者持有，按原有生命周期借用。调用位数由实际代码和目标接口决定，Uc 逻辑模式及地址位宽各自在其消费点解释。

| 调用边界 | x86 → AMD64 | AMD64 → x86 |
|---|---|---|
| 固定入口 | `wow64/context/context_x86.asm` 的 `wow64_<name>` 以原 `ESP` 定位实参，按固定原型到达 AMD64 的 `wow64_landing_<name>`，调用 `wow64_native_<name>` | `wow64/context/context_x64.asm` 的 `wow64_x86_<name>` 接收 AMD64 实参，在 x86 可寻址的实际帧中排列目标实参，经配对 x86 落点调用 PE32 符号 |
| 传参和栈 | AMD64 前四个整数或指针实参放入 RCX、RDX、R8、R9。调用前 RSP 按 16 字节对齐并保留 32 字节 shadow space。第 5 个实参位于调用前 `RSP+0x20`，即被调入口的 `RSP+0x28` | x86 普通 C 目标按 `__cdecl` 从右向左传栈参数，由调用方清栈。目标若声明其他调用约定，按该原型处理寄存器参数及清栈。x86 的 64 位整数占两个连续 4 字节槽 |
| 保留值与返回 | 依本次 ABI 保留原 x86 调用者续用的值，沿 `wow64_return_x86` 或专用落点回原 x86 帧。64 位整数从 RAX 拆到 EDX:EAX，窄结果沿 EAX 返回 | 保留 AMD64 调用者所需而 x86 目标可改写的非易失寄存器，经配对的 `wow64_return_<name>` 回 AMD64 原帧。现有固定原型的整数或 PE32 指针结果从 EAX 零扩展 |

下列 MASM 示例描述每个固定原型展开后的交接。调用点给出该原型的栈参数字节数、实参搬运宏和返回宽度。实参搬运宏按真实源布局读值并填写目标 ABI 槽位，使用易失寄存器并保持栈指针。无需搬运实参时省略 `emit_args`。返回宽度按 x86 ABI 填写 `0`、`4` 或 `8`，分别对应 `void`、在 EAX 交付的整数或指针、在 EDX:EAX 交付的 64 位整数。AMD64 源码使用 `PROC FRAME` 生成展开信息。PE32 构建以 `ml.exe` 汇编 x86 单元，以 `ml64.exe` 汇编 AMD64 单元。跨位数符号按 [AMD64 对象承载](#42-承载重定位和展开)交付。 [Microsoft MASM MACRO](https://learn.microsoft.com/en-us/cpp/assembler/masm/macro) [Microsoft PROC FRAME](https://learn.microsoft.com/en-us/cpp/assembler/masm/proc)

#### x86 发起 AMD64 调用

x86 的 `__cdecl` 入口用 ECX 交付原 ESP。AMD64 的 `emit_args` 以 R10 定位原 x86 参数，按实际原型取值。PE32 指针零扩展，64 位数值从两个相邻的 x86 参数槽读取。`stack_arg_bytes` 是 AMD64 目标的栈参数字节数，宏另加 32 字节 shadow space 并按 16 字节对齐。原生往返入口由 `work_arg` 指明工作寄存器引用在原生固定原型中的参数位置，入口在调用 C 前保留 `R13`、`R14`、`R15`。

```masm
; x86
x86_to_amd64_entry MACRO entry_point:REQ, amd64_landing:REQ
    EXTERN amd64_landing:PROC
    PUBLIC entry_point
entry_point:
    mov ecx, esp
    push 33h
    push OFFSET amd64_landing
    retf
ENDM

PUBLIC _wow64_return_x86
_wow64_return_x86:
    ret
```

```masm
; AMD64
EXTERN wow64_return_x86:BYTE

x86_to_amd64_landing MACRO entry_point:REQ, native_target:REQ, stack_arg_bytes:REQ, result_bytes:REQ, work_arg:REQ, emit_args
    EXTERN native_target:PROC
    PUBLIC entry_point
entry_point PROC FRAME
    mov esp, ecx
    mov r10, rsp
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    .endprolog
    and rsp, -16
    IF work_arg
        sub rsp, 50h
        mov [rsp+30h], r13
        mov [rsp+38h], r14
        mov [rsp+40h], r15
    ELSE
        sub rsp, ((20h + stack_arg_bytes + 0Fh) AND -16)
    ENDIF
    IFNB <emit_args>
        emit_args
    ENDIF
    IF work_arg EQ 4
        lea r9, [rsp+30h]
    ELSEIF work_arg EQ 5
        lea rax, [rsp+30h]
        mov [rsp+20h], rax
    ELSEIF work_arg EQ 6
        lea rax, [rsp+30h]
        mov [rsp+28h], rax
    ENDIF
    call native_target
    IF result_bytes EQ 8
        mov rdx, rax
        shr rdx, 32
    ENDIF
    mov rsp, rbp
    pop rbp
    push 23h
    lea r11, [wow64_return_x86]
    push r11
    DB 48h, 0CBh          ; REX.W + RETF，按 64 位栈槽取返回地址和 CS
entry_point ENDP
ENDM
```

#### AMD64 发起 x86 调用

AMD64 调用点只在查询 WoW64 工作值的 C 调用前保存该原型实际使用的参数寄存器，查询返回后复用这些值填写 x86 实参。首次接入入口直接从 R8 取得工作值，RCX 和 RDX 直接交付 x86。实际帧保留 AMD64 调用者的 `R13`、`R14`、`R15`，从当前往返借用实际的 WoW64 工作值供 PE32 调用点使用。PE32 机器码可使用 x87 实现整数原子读，桥以 `FXSAVE64` 保存原浮点现场，以 `FNINIT` 建立调用所需的空 x87 栈，并在返回时以 `FXRSTOR64` 恢复。XMM6/XMM7 的保存位置也交给 AMD64 展开表。`callee_pop_bytes` 是 x86 被调用者返回时移除的参数字节数，`__cdecl` 填 `0`。

```masm
; AMD64
amd64_to_x86_entry MACRO entry_point:REQ, x86_landing:REQ, return_point:REQ, stack_arg_bytes:REQ, arg_count:REQ, result_bytes:REQ, first_work:REQ, emit_args
    LOCAL arg_offset, fx_offset, frame_bytes, ready
    arg_offset = ((stack_arg_bytes + 0Fh) AND -16) + 20h
    fx_offset = arg_offset + 20h
    frame_bytes = fx_offset + 200h
    EXTERN x86_landing:BYTE
    PUBLIC entry_point, return_point

entry_point PROC FRAME
    push rbx
    .pushreg rbx
    push rbp
    .pushreg rbp
    push rsi
    .pushreg rsi
    push rdi
    .pushreg rdi
    push r13
    .pushreg r13
    push r14
    .pushreg r14
    push r15
    .pushreg r15
    sub rsp, frame_bytes
    .allocstack frame_bytes
    fxsave64 [rsp+fx_offset]
    .savexmm128 xmm6, fx_offset+100h
    .savexmm128 xmm7, fx_offset+110h
    .endprolog
    fninit
    IF first_work
        mov rax, r8
    ELSE
        IF arg_count GE 1
            mov [rsp+arg_offset], rcx
        ENDIF
        IF arg_count GE 2
            mov [rsp+arg_offset+08h], rdx
        ENDIF
        IF arg_count GE 3
            mov [rsp+arg_offset+10h], r8
        ENDIF
        IF arg_count GE 4
            mov [rsp+arg_offset+18h], r9
        ENDIF
        call wow64_native_bridge_registers
        test rax, rax
        jz ready
    ENDIF
    mov r13, [rax]
    mov r14, [rax+08h]
    mov r15, [rax+10h]
ready:
    IF first_work EQ 0
        IF arg_count GE 1
            mov rcx, [rsp+arg_offset]
        ENDIF
        IF arg_count GE 2
            mov rdx, [rsp+arg_offset+08h]
        ENDIF
        IF arg_count GE 3
            mov r8, [rsp+arg_offset+10h]
        ENDIF
        IF arg_count GE 4
            mov r9, [rsp+arg_offset+18h]
        ENDIF
    ENDIF
    IFNB <emit_args>
        emit_args %(frame_bytes + 38h)
    ENDIF
    push 23h
    lea r11, [x86_landing]
    push r11
    DB 48h, 0CBh          ; REX.W + RETF

return_point::
    mov esp, esp
    IF result_bytes EQ 4
        mov eax, eax
    ENDIF
    fxrstor64 [rsp+fx_offset]
    add rsp, frame_bytes
    pop r15
    pop r14
    pop r13
    pop rdi
    pop rsi
    pop rbp
    pop rbx
    ret
entry_point ENDP
ENDM
```

```masm
; x86
amd64_to_x86_landing MACRO entry_point:REQ, x86_target:REQ, amd64_return:REQ, callee_pop_bytes:REQ
    EXTERN x86_target:PROC
    EXTERN amd64_return:PROC
    PUBLIC entry_point
entry_point:
    call x86_target
    IF callee_pop_bytes
        sub esp, callee_pop_bytes
    ENDIF
    push 33h
    push OFFSET amd64_return
    retf
ENDM
```

窄整数、指针、句柄和 `void` 均按实际原型处理。伪句柄保持实际系统接口规定的值。可寻址的 x86 调用帧使用本次真实栈，函数交接的寄存器保存随该帧结束。 [Microsoft x64 ABI](https://learn.microsoft.com/en-us/cpp/build/x64-calling-convention) [Microsoft x86 参数及调用约定](https://learn.microsoft.com/en-us/cpp/cpp/argument-passing-and-naming-conventions)

PE32 HOST 的高地址查询、访存和原子操作由固定原型进入 AMD64 HOST，在本端原调用链中完成。显式 UC 地址访问保留完整地址，公开复制的实际故障及临时保护恢复依照原 UC 接口边界处理。对于需要 GUEST 环境的访问和仿真故障，沿前述 HOST/GUEST 交接进入真实 GUEST。 [高地址访问](modules/L2-runtime/memory/uc_memory.md#amd64-host-地址访问) [原子访问](modules/L2-runtime/memory/atomic.md)

#### 高地址内存入口

下列 `wow64/runtime.h` 固定原型供 PE32 HOST 调用。地址、长度和系统实际完成范围都按值保留完整宽度。AMD64 单元负责本位数寻址，系统 VM 输出由 PE32 的调用帧持有，按原操作结果交回 memory。普通读写、公开复制和原子 CAS 各自沿实际消费边界返回。

```c
/* memory.h。公开复制的单段结果，按 UC 访问边界解释。 */
typedef enum memory_copy_result {
    MEMORY_COPY_UNAVAILABLE, /* 此段复制尚未开始。 */
    MEMORY_COPY_COMPLETE,    /* 本段复制已完成。 */
    MEMORY_COPY_FAULT,       /* 本段实际复制异常，由公开路径处理。 */
} memory_copy_result_t;

typedef struct runtime_atomic_value {
    uint64_t lo; /* 低 64 位，小宽度使用相应低位。 */
    uint64_t hi; /* 16 字节 CAS 的高 64 位。 */
} runtime_atomic_value_t;

/* HOST 普通帧，无项目锁、非 VEH。information 只借用至返回。 */
NTSTATUS wow64_query_memory(gaddr_t address, MEMORY_BASIC_INFORMATION64 *information);
/* 普通已确定访问路径。bytes 是本次借用的可寻址 PE32 缓冲区。 */
void wow64_memory_read(gaddr_t address, void *bytes, uint64_t size);
void wow64_memory_write(gaddr_t address, const void *bytes, uint64_t size);
/* 公开 UC 单段复制。temporary 非零时由本帧临时改权并恢复。 */
memory_copy_result_t wow64_memory_copy(gaddr_t address, void *bytes,
    uint64_t size, bool write, DWORD temporary);
/* base、size 和 old 只借用至返回，交付实际系统状态及完成范围。 */
NTSTATUS wow64_allocate_memory(gaddr_t *base, uint64_t *size,
    DWORD allocation_type, DWORD protection);
NTSTATUS wow64_protect_memory(gaddr_t *base, uint64_t *size,
    DWORD protection, DWORD *old);
NTSTATUS wow64_free_memory(gaddr_t *base, uint64_t *size, DWORD free_type);
NTSTATUS wow64_flush_instruction_cache(gaddr_t base, uint64_t size);
/* size 为 1/2/4/8/16 字节。比较值和写入值只在本次借用，
 * observed 在正常返回取得处理器观察到的原值。 */
void wow64_atomic_cmpxchg(gaddr_t address, unsigned size,
    const runtime_atomic_value_t *compare, const runtime_atomic_value_t *value,
    runtime_atomic_value_t *observed);

/* 既有缓存完成点，地址及范围数值保留完整宽度。 */
void runtime_cache_invalidate(uint64_t address, uint64_t size);
void runtime_cache_sync(uc_engine *uc);
/* 同一 Uc 的逻辑模式。未启动的 CPU 按创建模式读取。 */
bool uc_win_guest_is_amd64(uc_engine *uc);
```

<a id="55-共享存储与原生系统资源"></a>

### AMD64 NT handler 的 PE32 资源访问

AMD64 NT handler 调用同 ABI 原函数和系统依赖。它需要修改低地址 region、发布缓存失效、访问线程身份索引或借用既有策略状态时，通过固定原型调用相应的 PE32 所有者。PE32 操作按既有边界取得原叶锁、完成实质读写并释放锁。调用发起、持锁和返回均是本次 GUEST 调用链的一部分。各调用点按真实原型交付完整 GUEST 地址和值，x86 目标消费实际可由 x86 寻址的调用帧及 PE32 对象。 [项目的锁与所有权约定](../AGENTS.md#契约与状态)

共享资源按原取得和归还接口操作。低表版本由 PE32 region 所有者分配、发布和回收。AMD64 普通 NT 日志使用 PE32 分配接口取得名称、实参和格式化行缓冲，由 PE32 消费者释放。AMD64 SDK 对象由使用它的 AMD64 单元持有。handler 在原系统调用成功后的既定完成点实施 region、缓存和结果改写，跨进程写入归档沿原 handler 帧完成。 [调用观察的所有权](modules/L2-runtime/api.md#pe32-的-amd64-nt-观察) [跨进程写入归档](modules/L2-runtime/handler/memory_hook.md#跨进程写入归档)

```c
/* wow64/native.h，AMD64 本位数对象的取得及归还。返回基址由实际所有者持有。
 * 使用 x64 ntdll 的 NtAllocateVirtualMemory / NtFreeVirtualMemory。高表和
 * AMD64 索引使用本机地址宽度。实际失败沿已有诊断边界处理。 */
void *wow64_native_alloc(uint64_t size);
void wow64_native_free(void *allocation);

/* AMD64 调用 PE32 资源所有者的固定 cdecl 调用。返回值为 PE32
 * 堆的可寻址指针，交给 PE32 消费者，或经对应入口归还同一堆。 */
void *wow64_x86_alloc(uint64_t size);
void wow64_x86_free(void *allocation);

/* AMD64 与 PE32 各使用本位数的系统 VM 对象及实际系统参数。 */
extern NTSTATUS (NTAPI *wow64_nt_query_vm)(
    HANDLE, PVOID, ULONG, PVOID, SIZE_T, PSIZE_T);
extern NTSTATUS (NTAPI *wow64_nt_allocate_vm)(
    HANDLE, PVOID *, ULONG_PTR, PSIZE_T, ULONG, ULONG);
extern NTSTATUS (NTAPI *wow64_nt_protect_vm)(
    HANDLE, PVOID *, PSIZE_T, ULONG, PULONG);
extern NTSTATUS (NTAPI *wow64_nt_free_vm)(HANDLE, PVOID *, PSIZE_T, ULONG);
extern NTSTATUS (NTAPI *wow64_nt_flush_icache)(HANDLE, PVOID, SIZE_T);
/* 以下两项只消费按 AMD64 布局持有的本位数锁。 */
extern void (NTAPI *wow64_rtl_acquire_lock)(SRWLOCK *);
extern void (NTAPI *wow64_rtl_release_lock)(SRWLOCK *);
/* 导出查找返回进程期系统入口；目录借用归本进程的 x64 ntdll。 */
void *wow64_ntdll_export(const char *name);
const BYTE *wow64_ntdll_image(void);
/* AMD64 展开转发入口解析的 x64 ntdll __C_specific_handler 地址。 */
extern void *wow64_c_specific_handler;
```

<a id="8-region-分表与回收"></a>

### region 分表与回收

PE32 的低地址表覆盖 4 GiB 以下，由 `memory/region.c` 持有。高地址表覆盖从 4 GiB 起的地址，由 `wow64/memory/region.c` 持有。范围变化按实际生效地址分表，系统操作沿原实际调用完成。经 AMD64 进入 PE32 的低表操作使用原所有者的锁和回收链，高表各自沿本表的发布与回收边界处理。AMD64 VEH 可按低表读者借用契约无锁读取低表并按值交付结果。 [双表元数据接口](modules/L2-runtime/memory/region.md#双表元数据接口)

```c
/* memory.h。两个 ABI 按值交付范围属性。 */
typedef struct region_info {
    gaddr_t base;              /* 起始线性地址。 */
    uint64_t size;             /* 区间长度，单位为字节。 */
    bool current_x;            /* 当前 GUEST 执行权限。 */
    bool allocation_x;         /* 登记时的执行权限。 */
    bool host_x;               /* 原生页保留的 HOST 执行属性。 */
} region_info_t;

/* wow64/memory/region.c 私有，高表版本只由 AMD64 所有者解释。 */
typedef struct high_region_table {
    uint64_t count;                          /* 本版本有效条目数。 */
    struct high_region_table *retired_next; /* 高表待回收链，仅写者维护。 */
    region_info_t blocks[];                 /* 本版本按地址排序的不可变条目。 */
} high_region_table_t;

static _Atomic(high_region_table_t *) region_current_table = NULL; /* 高表当前发布根。 */
static _Atomic(uint64_t) region_readers = 0; /* 高表版本借用计数。 */
static SRWLOCK region_lock = SRWLOCK_INIT;   /* 高表发布与待回收链的叶锁。 */
static high_region_table_t *retired = NULL; /* 高表独有的待回收链。 */

/* AMD64 VEH 借用 PE32 低表，仅按其 32 位根和公开的条目偏移取值。 */
extern _Atomic(uint32_t) region_low_current_table;
extern _Atomic(uint64_t) region_low_readers;
extern const uint32_t region_low_blocks_offset;
bool wow64_native_region_lookup(gaddr_t address, region_info_t *out);

/* wow64/memory/region.h，范围变化由真实系统操作的完成点交付。
 * p/n 为实际生效的地址范围，调用方不跨该操作持项目锁。 */
void wow64_region_add(gaddr_t p, uint64_t n, bool x);
void wow64_region_allocate(gaddr_t p, uint64_t n, DWORD type, bool x);
void wow64_region_protect(gaddr_t p, uint64_t n, bool x);
void wow64_region_track(gaddr_t p, uint64_t n, bool host_x);
void wow64_region_remove(gaddr_t p, uint64_t n);
/* 单地址按值复制。区间长度含缺口，止于本表的范围上界。 */
bool wow64_region_lookup(gaddr_t p, region_info_t *out);
uint64_t wow64_region_access_segment(gaddr_t address, uint64_t size,
    bool *managed, bool *current_x);
/* include_high 决定是否追加高表。返回独立数组，由调用方用 common_free 释放。 */
region_info_t *wow64_region_snapshot(bool include_high, uint64_t *count);
/* 低表所有者一次分配可见块及 tail_count 个后续条目的空间。 */
region_info_t *region_table_snapshot(bool include_high, uint64_t tail_count, uint64_t *count);
/* UC 结果以 UC 的原数组释放接口归还。 */
uc_err runtime_mem_regions(uc_engine *uc, uc_mem_region **regions, uint32_t *count);
```

### 查询与遍历

`uc.mem_regions()` 按调用时的 GUEST 逻辑模式选择可见范围。x86 取低表，AMD64 按地址顺序取两表。双表快照先借用高表版本，再由低表所有者取得快照并预留尾部空间。AMD64 按值把借用高表中的条目复制到返回数组尾部，完成后归还高表借用。显式地址操作按实际传入的完整地址处理。高表布局和借用期限见 [region 模块](modules/L2-runtime/memory/region.md#双表元数据接口)，公开结束地址和权限语义见 [内存枚举](modules/L2-runtime/memory/uc_memory.md#公开内存枚举)。

## AMD64 NT 观察与干预

AMD64 普通调用按 x64 ntdll 实际导出地址查询。HOST 从同一 Uc 的实际 AMD64 帧取得原始实参和返回地址，仅保存观察所需的值。返回交回 HOST 后，`call_return` 通过同一线程的待返回栈，按入口签名解释结果并打印。日志记录的入口 ABI 与返回时的 GUEST 模式分别解释。已知名称缺少签名时沿名称日志契约。 [签名与调用记录](modules/L2-runtime/api.md#pe32-的-amd64-nt-观察)

AMD64 NT handler 只覆盖本进程 x64 ntdll 中既定范围的 NT 函数。普通入口与 syscall 入口各按实际 ABI 取参，共用同一 handler 主体。原函数地址来自普通定义，handler 在本次 GUEST 调用帧中完成干预和自有资源收尾。普通定义按真实地址查找，系统调用监控按完整 EAX 在独立的 AMD64 服务号索引查找。两类调用沿同一个 HOST/GUEST 交接、同一个 Uc 和同一套返回观察。 [登记和返回契约](modules/L2-runtime/api.md#系统调用索引与登记) [handler 边界](modules/L2-runtime/handler/handler.md#定位)

### 索引与调用记录声明

AMD64 NT 登记按其本机 ABI 编译 `api.h` 中的三个类型。普通和 syscall 定义使用相同类型，分别登记在各自的静态区并建立独立索引。AMD64 定义和 SDK 指针只在 AMD64 单元解释，PE32 接收实际 hook 地址及观察的数值输出。

```c
/* api.h，按所属索引的承载 ABI 编译。 */
typedef struct api_export {
    const char *name;                /* 实际导出或静态登记名的借用。 */
    uint32_t ordinal;                /* 普通导出序号。 */
    uint32_t rva;                    /* 普通导出 RVA。 */
    uintptr_t target;                /* 普通真实地址或 syscall 完整服务号。 */
    uintptr_t hook;                  /* 本类实际 ABI 的干预入口。 */
    const api_signature_t *signature; /* 本 ABI 签名图的进程期只读引用。 */
} api_export_t;

typedef struct api_export_define {
    const char *name;                 /* 静态声明的 NT 导出名。 */
    uintptr_t hook;                   /* 对应普通入口或指令 ABI 入口。 */
    const api_signature_t *signature;  /* 本定义的签名，可为空。 */
    api_export_t *function;           /* 初始化填入的本类实际索引项。 */
} api_export_define_t;

typedef struct api_export_module {
    const wchar_t *name;              /* 所属 ntdll 模块名。 */
    api_export_define_t *exports;     /* 所属登记区的静态定义。 */
    uint64_t count;                    /* 定义项数。 */
} api_export_module_t;

/* wow64/api/api.c，AMD64 私有查找。命中返回进程期借用，空表示未覆盖。 */
static const api_export_t *wow64_api_match(gaddr_t target);
static const api_export_t *wow64_api_match_syscall(uint32_t number);
/* api.h，初始化期间从本进程实际 ntdll 的入口读取完整编号。
 * 返回 true 时写入服务号；返回 false 时保留普通地址项。 */
static inline bool syscall_number(gaddr_t target, uint32_t *number);

typedef struct abi_source {
    const runtime_cpu_state_t *cpu;   /* 本次原始 AMD64 寄存器值的借用。 */
    gaddr_t stack;                    /* 原帧中首个 AMD64 栈参数地址。 */
    bool syscall;                     /* 本次入口取 RCX 或 R10 的依据。 */
} abi_source_t;
```

```c
/* wow64/api/api.h，AMD64 HOST 将观察数据按完整数值交还 PE32。
 * name 和 arguments 为 PE32 持有的缓冲地址，signature 只读借用。 */
typedef struct wow64_call_observation {
    gaddr_t name;           /* 实际绑定名称的自有副本。 */
    gaddr_t signature;      /* AMD64 签名地址，0 表示仅记录名称。 */
    gaddr_t arguments;      /* 保存原始实参的缓冲基址。 */
    gaddr_t return_pc;      /* 供日志观察实际返回的地址。 */
    gaddr_t result_address; /* 存储间接返回值的原实参地址。 */
} wow64_call_observation_t;

/* PE32 HOST 固定入口。target 为真实地址或完整服务号。
 * syscall 模式的 return_pc 由指令事件交付，普通模式从真实帧取得。
 * 返回实际 hook 地址，0 由调用准备按实际入口继续。
 * observation 仅存日志数据，由 PE32 调用者持有。 */
gaddr_t wow64_api_capture(const runtime_cpu_state_t *cpu, gaddr_t target,
    bool syscall, gaddr_t return_pc, wow64_call_observation_t *observation);
/* HOST 按原入口签名解释返回值，返回应由 PE32 释放的 UTF-8 行。 */
char *wow64_api_format(const runtime_cpu_state_t *cpu, gaddr_t signature,
    const uint8_t *arguments, gaddr_t result_address);

/* AMD64 HOST 固定调用的目标定义，借用期及所有权与上面相同。 */
gaddr_t wow64_native_api_capture(const runtime_cpu_state_t *cpu, gaddr_t target,
    bool syscall, gaddr_t return_pc, wow64_call_observation_t *observation);
char *wow64_native_api_format(const runtime_cpu_state_t *cpu, gaddr_t signature,
    const uint8_t *arguments, gaddr_t result_address);

/* api.h，PE32 的同一待返回栈。 */
typedef struct call_pending {
    char *name;                       /* 本次入口取得的名称副本。 */
    bool format_via_wow64;            /* 返回时选用 WoW64 的 AMD64 日志路径。 */
    union {
        const api_signature_t *signature; /* x86 图的只读借用。 */
        gaddr_t wow64_signature_address;  /* AMD64 签名的完整地址。 */
    };
    uint8_t *arguments;                /* 原始实参值，由记录释放。 */
    gaddr_t return_pc;                  /* 只供返回日志匹配。 */
    gaddr_t result_address;             /* 间接返回缓冲地址，由样本持有。 */
} call_pending_t;

typedef struct call_state {
    call_pending_t *pending;           /* 本线程 call 持有的记录数组。 */
    uint64_t pending_count;            /* 有效项数。 */
    uint64_t pending_capacity;         /* 已分配的容量。 */
} call_state_t;

/* HOST，本次读取 Uc 与实际参数区，无项目锁、非 VEH。 */
void call_prepare(call_state_t *state, uc_engine *uc, gaddr_t *pc,
    const api_export_t *function, gaddr_t stack, bool syscall, gaddr_t return_pc);
/* AMD64 取值经固定原型交接，返回本次调用的实际 hook 地址。 */
gaddr_t call_prepare_wow64(call_state_t *state, const runtime_cpu_state_t *cpu,
    gaddr_t target, bool syscall, gaddr_t return_pc);
/* HOST、非 VEH。消费本次 Uc 指令退出和导出的 GUEST 现场，设置待安装的 PC。 */
void call_prepare_syscall(call_state_t *state, uc_engine *uc,
    runtime_cpu_state_t *cpu);
/* 实际 PC 匹配时消费并打印。call_close 在 Uc 关闭或线程退出时回收。 */
void call_return(call_state_t *state, uc_engine *uc);
void call_close(call_state_t *state);
```

上面两个 AMD64 观察接口的调用方都在 HOST。格式化结果属于 PE32 缓冲，由 PE32 日志消费者归还。普通与 syscall 索引的命中、缺少签名及返回边界都依照本次真实 ABI 消费，以线程的同一个 `call_state_t` 记录。调用准备使用查询交付的实际 hook 地址选择干预入口，待返回记录的名称、实参和地址仅供日志使用。

<a id="6-syscall-的识别干预与实际执行"></a>

### 直接系统调用

同一 Uc 先处理既有指令 hook。指令未被消费时，Unicorn 保留原指令 PC，将指令种类和 `next_pc` 交给 `execute`。`execute` 导出一次 GUEST 现场，调用 `call_prepare_syscall`，由该函数按 GUEST 实际模式和指令种类完成监控准备并选定原生 PC。随后 `execute` 沿同位数交接安装 GUEST 现场，使用原调用帧、SP 和参数区。 [执行边界](modules/L2-runtime/execute.md#真实调用返回与异常)

调用准备按完整 `EAX` 查询本 ABI 的监控索引，并沿既有记录栈保存观察所需的数据。AMD64 监控只登记能从本进程实际加载的 x64 ntdll 导出入口取得的服务号。无法取得服务号的导出仍使用普通地址项及其 handler 和签名。索引用于选择观察和干预，签名缺失只影响日志格式。无 handler 时继续使用原服务号和原参数。 [系统调用监控覆盖规则](modules/L2-runtime/api.md#运行期编号来源与覆盖范围)

| 指令事件 | 原参数位置 |
|---|---|
| `RUNTIME_GATE_SYSENTER`，x86 `SYSENTER` | 从 `EDX+8` 起 |
| `RUNTIME_GATE_INT2E`，x86 `INT 2E` | 从 `EDX` 起 |
| `RUNTIME_GATE_SYSCALL`，AMD64 `SYSCALL` | `R10`、`RDX`、`R8`、`R9`，栈参数从 `RSP+0x28` 起 |

#### 原生入口与续行

命中 handler 时，调用准备选择该 handler 的指令 ABI 入口。AMD64 调用准备按 `SYSCALL` 的寄存器语义将原 `next_pc` 交到 RCX。x86 入口从本次 Unicorn 退出事件读取续行。入口将续行保存到自己的实际 GUEST 调用帧，按指令 ABI 读取原实参并调用 handler 主体。handler 正常结束后，入口按该帧的原 `next_pc` 续行。 [指令事件与 handler 入口](modules/L2-runtime/api.md#指令种类与原参数位置)

无 handler 且原址可取指时，x86 和 AMD64 都恢复原 PC。原指令页已撤 X 时，原地恢复会在指令执行前触发 NX，VEH 把同一 PC 交回 Uc，Unicorn 再次退出到同一条指令。两种模式都由 `call_prepare_syscall` 准备对应位数的可执行入口，在原 GUEST 现场执行系统调用，正常完成后回到原控制流。样本页维持撤 X。实际返回落点按原指令的系统 ABI 处理。 [region 登记与执行权限](modules/L2-runtime/memory/region.md#归属与登记)

#### x86 原生执行与续行

平台以中断返回现场续行的 `INT 2E` 使用 x86 可执行页，复制的 `INT 2E` 紧跟一条跳回原 `next_pc` 的近跳转。系统仍使用原 `EAX`、`EDX` 和调用帧。正常返回到页内跳转指令后，跳转保留 `EAX`、`ESP` 和系统返回的标志位。 [Intel 中断与返回约定](https://cdrdv2-public.intel.com/874240/325462-090-sdm-vol-1-2abcd-3abcd-4.pdf#page=3348)

`SYSENTER` 使用同样的 x86 可执行入口，原 `EDX` 继续交付调用帧，参数从原 `EDX+8` 起。该指令的回程由系统软件从实际调用帧安排，采用 32 位 `SYSEXIT` 时由 `EDX` 交付返回 `EIP`、`ECX` 交付返回 `ESP`。系统经原用户态返回入口消费原帧时，该返回链直接接回样本原控制流。页内的续行指令只在实际系统回程到达该页时执行。WoW64 普通 x86 NT 调用的转换和续行由系统维护。原生指令的支持范围跟随本平台，例如固定 Wine 的 `INT 2E` 分派在 x86 来源下按非法指令处理。 [Intel 系统调用约定](https://cdrdv2-public.intel.com/874249/253668-090-sdm-vol-3a.pdf#page=187) [WoW64 的 x86 系统服务往返](windows/wow64.md#一次-x86-系统服务的完整往返) [固定 Wine 的 INT 2E 分派](../src/third_party/wine/dlls/ntdll/unix/signal_x86_64.c#L1927)

#### AMD64 原生执行与续行

AMD64 `SYSCALL` 的原生入口设为复制指令的地址，紧跟两条正常续行指令。

```asm
syscall
mov rcx, original_next_pc   ; 写入原 SYSCALL 的 64 位下一条地址
jmp rcx
```

复制的 `SYSCALL` 使用原 `EAX`、`R10`、`RDX`、`R8`、`R9` 和 `RSP`，栈参数仍从原 `RSP+0x28` 起。CPU 保存当时的 `RFLAGS` 到 `R11`，并将页内的下一条指令地址写入 `RCX`。系统正常返回后，`mov` 和 `jmp` 使样本续行的 `RCX` 与 `RIP` 都取原 `next_pc`，调用结果 `RAX`、`R11`、标志位和原调用帧沿用实际返回现场。系统进入时保存的是生成页内的续行地址，样本在原 `next_pc` 恢复执行时取得等效现场。 [Intel 系统调用返回约定](https://cdrdv2-public.intel.com/843856/253668-sdm-vol-3a-dec-24.pdf#page=186)

#### 生成入口的持有和回收

`call_prepare_syscall` 从 [API 的进程入口池](modules/L2-runtime/api.md#撤-x-指令的原生入口) 取得槽位和可执行地址。PE32 的两种模式使用承载 HOST 分配的 x86 可寻址内存。生成 AMD64 入口时，固定 ABI 传递原指令 PC、`next_pc` 和本次可写槽的承载指针，AMD64 HOST 读取原指令并写入槽内代码。承载 HOST 同步指令缓存后交付执行地址。

GUEST 在生成页执行，跳回样本时使用原 region 的权限。原生 syscall 在中途分派受管 callback 时，原槽仍保持占用。AMD64 实际返回进入固定尾段才归还槽位，已发布的页由进程退出统一回收。

```mermaid
flowchart LR
    H["HOST：领取进程池的槽并生成实际 ABI 入口"] --> P["同步本次指令范围，交付执行地址"]
    P --> G["GUEST：按实际指令执行，系统持有续行"]
    G -->|AMD64 正常返回| T["固定尾段归还槽位"]
    T --> S["样本续行：按 region 权限继续取指"]
    P --> E["进程退出：系统回收已发布页"]
```

固定 Wine 在启用 syscall user dispatch 时，由自身的 AMD64 syscall 分派消费复制的 `SYSCALL`，以该指令下一条地址作为正常续行。`NtContinue` 等调用成功后沿系统安装的现场执行。GUEST 从实际续行取指触发我方 NX 时，经既有 landing 交回同一 Uc，日志只消费实际观察到的返回。 [Wine 指令分派](../src/third_party/wine/dlls/ntdll/unix/signal_x86_64.c#L1861) [Wine 续行地址](../src/third_party/wine/dlls/ntdll/unix/signal_x86_64.c#L3047) [调用与返回控制流](modules/L2-runtime/api.md#调用与返回控制流)

<a id="12-初始化与模块协作"></a>

## 进程初始化

进程初始化在线性 HOST 调用链上完成 x86 和 WoW64 AMD64 两段。每段在自己的 ABI 内连续完成所属工作，成功路径只有一次从 x86 发起的 AMD64 调用，完成后沿该调用返回。

1. x86 HOST 完成 common、trace、平台、低地址 region 表、x86 context 和异常入口、系统与策略资源，以及 x86 API 登记。准备本次 AMD64 调用需要的 PE32 TLS 槽偏移、XSTATE 掩码和用于接收 AMD64 代码段描述的数值对象。
2. x86 HOST 通过一个固定原型进入 AMD64 HOST。AMD64 定位已加载的 x64 ntdll 并绑定原生诊断所需入口。此阶段实际失败时，返回原 x86 调用帧，由该帧记录操作名和状态后终止。原生诊断可用后，实际失败在 AMD64 发现处记录并终止。
3. AMD64 HOST 继续在这次调用内登记展开表，初始化高表、AMD64 SDK 现场布局、故障投递及 AMD64 VEH，建立普通 NT 地址索引和服务号索引，并关联各入口的 handler 与签名。成功时交付实际 AMD64 代码段描述并返回原 x86 调用点，loader 随后取得 Uc 实例资源并完成装载。

`context_offset` 和 `nx_offset` 分别从 `context.wow64` 和 `wow64_nx` 的地址减去本后端静态 TLS 模块块基址得到。PE32 HOST 从 TEB32 的系统原表按本模块索引取得该基址。`amd64_code` 借用至返回，接收实际 AMD64 CS 的选择子及描述符数值。`failed_operation` 借用至返回，只在原生诊断入口建立前实际失败时接收承载映像中静态操作名的地址数值。返回值交付成功或该次失败的 NTSTATUS。

```c
/* wow64/runtime.h，PE32 HOST 的固定调用入口。 */
NTSTATUS wow64_init(uint32_t context_offset, uint32_t nx_offset,
    uint64_t xstate, runtime_cpu_segment_t *amd64_code, uint64_t *failed_operation);

/* wow64/native.h，AMD64 HOST 初始化主体及各原生单元的入口。 */
NTSTATUS wow64_native_init(uint32_t context_offset, uint32_t nx_offset,
    uint64_t xstate, runtime_cpu_segment_t *amd64_code, uint64_t *failed_operation);
void wow64_native_context_initialize(uint32_t context_offset, uint32_t nx_offset,
    uint64_t xstate, runtime_cpu_segment_t *amd64_code);
void wow64_exception_init(void);
void wow64_native_region_init(void);
void wow64_native_api_initialize(void);
```

AMD64 普通 NT 索引和高表仅由 AMD64 所有者消费，使用已绑定的 x64 ntdll 分配。高表初始版本与后续版本使用同一 AMD64 分配和释放配对，索引随进程生命周期回收。PE32 继续持有低表，日志缓冲等由 PE32 消费的对象沿实际调用链交付。线程首次接入复用已有进程资源，初始化系统调用实际失败由取得方沿已有诊断边界处理。 [高表资源归属](modules/L2-runtime/memory/region.md#wow64-产品的表归属) [普通 NT 观察](modules/L2-runtime/api.md#pe32-的-amd64-nt-观察) [致命终止](modules/L1-common/trace.md#致命终止)

<a id="42-承载重定位和展开"></a>

### AMD64 对象承载

PE32 构建分别编译 x86 后端和 WoW64 专用 AMD64 对象。跨 ABI 汇编按各自目标位数生成 COFF 对象，x86 单元提供 TLS 的节相对偏移和 AMD64 函数表边界。`wow64_objects` 经 `scripts/pack-wow64-object.py` 连接实际节、符号、COFF 重定位和展开引用。AMD64 代码节 `.text` 和 `ml64.exe` 生成的 `.text$mn` 进入 `.w64text`，`.pdata` 和 `.xdata` 分别进入 `.w64pd` 和 `.w64xd`。`wow64_native_init` 按承载映像基址和 `.w64pd` 边界调用 x64 `RtlAddFunctionTable`。随后启用的原生入口依照该映像中的函数表展开。AMD64 系统入口取自已绑定的 x64 ntdll，编译器所需的本地代码按 AMD64 ABI 连接。 [构建指南](guide.md#windows-构建) [承载脚本](../scripts/pack-wow64-object.py)

## 源码布局

WoW64 专用代码归 `src/backend/runtime/wow64/`。共享对象和策略沿原模块的所有权，声明按调用方实际 ABI 组织。

| 文件 | 编译目标与职责 |
|---|---|
| `wow64/runtime.h` | PE32 固定 ABI 入口、HOST 现场转换的 x86 声明和静态 TLS 内的 AMD64 NX 对齐存储 |
| `wow64/native.h` | AMD64 专用单元之间的原生接口和 x64 ntdll 函数引用 |
| `wow64/ntdll.c` | AMD64 线性初始化、x64 ntdll 绑定和展开表登记 |
| `wow64/context/context.c` | AMD64 SDK 现场、首次 HOST 入口及 TEB64 保存值 |
| `wow64/context/context_veh.c` | 登记 AMD64 VEH，认领原生执行访问违例中的受管 NX |
| `wow64/exception.h`、`wow64/exception.c` | AMD64 故障记录、原生投递调用帧和系统入口 |
| `wow64/api/api.h`、`wow64/api/api.c` | 跨 ABI 的观察交付、AMD64 普通 NT 和服务号索引、签名读取、返回格式化及 AMD64 syscall 原生入口准备 |
| `wow64/handler/memory_hook.c` | AMD64 内存 NT 的普通及 syscall 入口、原生 VM 干预和跨进程写入归档 |
| `wow64/handler/thread.c` | AMD64 线程 NT 的普通及 syscall 入口、真实线程调用及 context、Uc 协作 |
| `wow64/handler/` 下的 `process.c`、`registry.c`、`system.c`、`time.c`、`device.c`、`volume.c` | 对应承载 ABI 的同名 NT handler，按各自实际 ABI 消费系统参数和结果 |
| `wow64/common.c` | AMD64 自有对象分配释放、handler 格式化、原生日志和致命诊断 |
| `wow64/memory/memory.c` | AMD64 地址查询、VM、读写、原子和公开访问的局部异常边界 |
| `wow64/memory/region.h`、`wow64/memory/region.c` | 双表接口、高表所有权及发布回收，低表操作交 PE32 region |
| `wow64/context/context_x86.asm` | x86 发起的固定 ABI 入口、x86 调用及返回落点、x86 上下文交接落点 |
| `wow64/context/context_x64.asm` | AMD64 发起的固定 ABI 入口、AMD64 调用及返回落点、AMD64 交接与故障投递落点 |

`loader/init.c` 组织进程初始化和 Uc 构造。`runtime.h`、`thread.c` 和 `context/` 持有 PE32 静态 TLS、配对及唯一 Uc。`execute.c` 交付普通调用、指令和故障事实。`api/call.c` 提供共用的系统调用准备和同线程待返回记录，`api/syscall_entry.h` 定义各原生模式的撤 X 指令入口及其持有关系。`memory/region.c` 唯一持有低表，两表共用 `memory/region_table.h` 的表内算法。硬件画像的 `hardware_topology.c` 和 `hardware_device.c` 按实际 SDK 布局编译，由两个 ABI 消费同一份画像。`wow64_objects`、`wow64_sigdb` 和 `scripts/pack-wow64-object.py` 分别交付 AMD64 对象、AMD64 签名图及 PE32 承载对象。

## 功能回归

| 场景 | 预期外部结果 |
|---|---|
| x86 HOST 进入 AMD64 GUEST，AMD64 GUEST 触发受管 NX | 往返均经过 AMD64 HOST 落点，最后沿原 HOST 调用帧回到 x86，同一 Uc 从交回的 AMD64 现场继续 |
| GUEST 在原生执行期间由 AMD64 转入 x86，或由 x86 转入 AMD64，再触发受管 NX | 在与 NX 来源同位数的 HOST 落点交回，沿原 HOST 调用链继续，同一 Uc 合入来源有效组 |
| 首次 AMD64 受管 NX | 已有 PE32 模块 TLS 的 WoW64 线程沿 x86 首次接入流程取得线程资源，以 AMD64 `CONTEXT` 进入 HOST，唯一 Uc 从原 RIP 仿真 |
| Suspend/Resume 暂停实际处于 AMD64 HOST 的目标线程 | Suspend 后由系统保持挂起，目标已安装 Uc 的 GUEST 现场。Resume 实际恢复被暂停的 AMD64 HOST 指令和调试组，期间成功提交的 SetContext 修改继续由原 Uc 消费 |
| AMD64 原生故障及系统回调 | 系统沿实际异常与回调链执行，受管入口交回同一 Uc |
| PE32 x86 可警报等待中的 x86 APC | 系统沿原 x86 帧分派受管回调，交回同一 Uc，等待结果由实际平台交付。见 [Windows 与固定 Wine 的 APC 恢复路径](windows/wow64.md#apc系统回调与嵌套执行) |
| x64 ntdll 普通调用及直接 syscall | 各入口按自身 ABI 消费参数。有导出而无监控的有效服务仍正常执行，数值相同的服务号各自按来源 ABI 解释 |
| 原指令页已撤 X、无 handler 的 x86 直接系统调用 | 从 x86 可执行入口执行。平台按实际指令 ABI 消费原参数和调用帧，正常返回后沿原控制流继续。进入受管代码后由同一 Uc 继续仿真 |
| 原指令页已撤 X、无 handler 的 AMD64 `SYSCALL` | Windows 及启用 syscall user dispatch 的固定 Wine 使用原服务号、寄存器和原调用帧。正常返回到原 `next_pc` 时，`RCX` 为同一地址，原栈及返回结果保留。进入受管代码后由同一 Uc 继续仿真 |
| AMD64 NT handler 改写低地址 region | 原系统操作成功后的实际范围经 PE32 原所有者发布，x86 与 AMD64 观察同一低表，调用结果沿原 GUEST 帧返回 |
| 高地址内存、分表和公开枚举 | 按实际地址读写和改权，x86 与 AMD64 枚举范围随同一 Uc 当前逻辑模式变化，返回快照独立于后续更新 |

Windows WoW64 和固定 Wine WoW64 分别按各自的系统行为运行相关场景。平台回归入口见 [运行指南](guide.md#windows-与-wine-功能回归)。
