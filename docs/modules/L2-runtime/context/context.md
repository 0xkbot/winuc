# 线程上下文与现场交接

context 统一定义 HOST/GUEST 的唯一线程上下文切换、必要 CPU/系统现场转换、NX 交接及真实辅助访问。WoW64 HOST 保留原 x86 调用链，本端可经天堂之门进入 x64 模式；跨端直接安装目标模式、独立栈和环境，不增加独立 ABI 转换层。本页维护 `context.c`、`context_state.c`、`context_veh.c` 和 `context_probe.c` 的完整契约；`context_carrier.c` 的内容在 [context_carrier](context_carrier.md) 中维护。

## 用途

| 目标实现 | 本模块内的职责 |
|---|---|
| context/context_state.c | Uc CPU、系统现场格式及平台初态 |
| context/context.c | 配对非 TLS 环境、HOST 续行与唯一 context_transfer |
| context/context_veh.c | 保存 NX 必要输入，VEH 外恢复 HOST |
| context/context_probe.c | GUEST 实际辅助访问及原生结果 |
| context/context_carrier.c | PE32 内 AMD64 代码与真实展开信息的承载 |

context 承接当前真实线程的现场与线程环境：正在执行的 HOST/GUEST 续行通过 `context_transfer` 交接，CPU 现场、系统布局、必要 TEB 保存值、HOST 续行、NX 输入与辅助访存指令都在本篇定义。当前真实线程已建立配对的 HOST/GUEST 后端环境（尚无配对时由[首次线程接入](../thread.md#首次线程接入与资源回收)在 VEH 外建立），系统布局与入口在 guest 执行前由 `context_init` 准备完成。

本页与 [execute](../execute.md#唯一环境切换契约) 的边界：execute 定义公开执行入口、宿主续行由哪个真实调用帧持有、停止继续与实例资源期限；context 定义切换顺序、现场存储与安装、完成边界及线程环境字段。上下文基础见[线程上下文基础](../../../architecture.md#线程上下文基础)；后端 TLS 定位见 [thread](../thread.md#后端-tls-定位)。

导航：[配对环境](#配对环境建立与回收) · [线程上下文切换](#线程上下文切换) · [CPU 与平台声明](#cpu-与平台声明) · [NX 交接](#nx-交接) · [GUEST 辅助访问](#guest-辅助访问) · [WoW64 原生 AMD64 适配契约](context_carrier.md#wow64-原生-amd64-适配契约) · [状态、所有权与期限](#状态所有权与期限) · [失败边界](#失败边界)

### 子文档索引

| 子文档 | 源文件 | 内容 |
|---|---|---|
| 本页 | `context.c`、`context_state.c`、`context_veh.c`、`context_probe.c` | 转移入口声明、线程环境保存值、线程上下文切换、CPU 与系统现场、NX 交接、GUEST 辅助访问、状态与失败边界 |
| [context_carrier](context_carrier.md) | `context_carrier.c` | WoW64 原生 AMD64 适配、共源编译与 PE32 内代码承载 |

## 类型与接口

### 转移入口声明

```c
/* 当前真实线程；无项目锁，非 VEH。to_guest=true 进入 GUEST，false 进入 HOST。
 * HOST 续行来自实际 HOST 帧，只恢复其 ABI 非易失寄存器、PC/SP 和浮点控制；
 * WoW64 本次 HOST 续行的消费者是原 x86 帧；域内 x64 片段及系统转换沿其真实帧继续，
 * 此处按目标 x86 ABI 保存续行所需状态，不采集另一份完整 x64 HOST 状态。
 * GUEST 安装现场从唯一 Uc 导出，包含实际需要的整数、段、x87/SSE/AVX 组；
 * NX 原输入在临时落点改写前保存，TF 随 GUEST 恢复；本入口的普通 GUEST 安装不含调试组。
 * Suspend 对已暂停目标另按系统线程现场接口保存、安装及恢复调试组，见线程 handler。
 * 两端栈、LastError/LastStatusValue 与实际 x86 SEH 链分别保存安装；系统 TLS 根保持原样。
 * 不保存 PEB、激活上下文或 CRT errno 镜像，Windows 转换工作栈沿本端真实帧。
 * API pending 只关联日志，不参与切换；DLL 启动 CONTEXT 由本次 GUEST 启动帧持有。
 * next 使用目标 CPU 架构的 Windows CONTEXT 布局，调用方持有，借用至安装消费完成；函数 ABI 由目标续行后的调用点处理。
 * 来源现场由其实际生产者保存，本函数只采集来源 TEB 字段、安装目标 TEB 字段及 next。
 * next 按目标 CPU 架构的真实系统布局消费，不按调用者当前编译目标重解释。
 * 同一次安装恢复目标执行模式、独立栈和环境，不要求来源与目标 ABI 相同。
 * 不持后端数据叶锁进入；采集来源、安装目标的非 TLS 字段后直接安装 CPU，
 * 不取得系统 TLS 锁，不在切换中维护系统表或样本寻址表。
 * 不分配资源、不补齐模块、不访问 Uc，不解释业务参数，不调用业务函数。
 * 安装成功不沿本次 C 调用返回；安装实际返回时恢复来源环境，按 common 致命边界终止。 */
__declspec(noreturn) void context_transfer(bool to_guest, const struct _CONTEXT * next);
```

### 配对环境建立与回收

context 配对 HOST/GUEST 的栈、错误值、x86 SEH 链和续行。Windows 维护本真实线程的系统 TLS 原表及所有模块数据块；样本、Python 和后端模块按各自系统索引访问不同数据块，其他 DLL 继续使用共享系统环境。配对不构造另一套系统 TLS，不更换真实 TEB 的静态 TLS 根，不绑定系统 TLS 锁、分配器或私有更新入口。

主 EXE 的槽 0 寻址由 thread 的[固定样本寻址表](../thread.md#静态-tls-寻址视图)承担，仅仿真 TEB 读取返回该表。真实 Windows 装载、扩容、模块通知和最终回收沿系统流程；系统机制依据见 [Windows TLS](../../../windows/thread.md#静态-tls-表与所有权)。后端自有状态不使用 FLS，其存储、API 和回调生命周期沿系统原流程。

`origin` 只说明建立配对时实际栈、错误值和异常环境属于哪端，供另一端取得必要初值；不保留为长期状态，也不改变系统 TLS 归属。“是否已配对”仍只看 `common_host_tls_slot` 是否为 0（[common TLS 定位声明](../../L1-common/core.md#tls-定位声明)）。

```c
/* context_env_open 的本次输入，不在配对状态中保存。 */
typedef enum context_env_origin {
    CONTEXT_ENV_ORIGIN_HOST,   /* 初始化线程与公开构造线程，当前实际环境属 HOST。 */
    CONTEXT_ENV_ORIGIN_GUEST,  /* 首个受管 NX，当前实际环境属 GUEST。 */
} context_env_origin_t;

/* context.c；当前真实线程、VEH 外、无项目锁；仅在 common_host_tls_slot 为 0 时调用。
 * 保存来源端非 TLS 环境，建立另一端实际需要的栈边界、错误值和异常环境初值。
 * 在 Windows 已创建的唯一后端模块块中取得 runtime_host_tls_block，
 * 将其完整地址写入本线程唯一 common_host_tls_slot，建立并发布线程身份记录。
 * 首次 NX 输入仍位于同一模块块，不搬移、不复制整个 TLS 块，不取得另一份 Uc。
 * 记录及身份句柄实际取得失败沿 common 致命边界，不交付不完整配对。 */
void context_env_open(context_env_origin_t origin);
/* context.c；runtime_thread_detach 在自有资源消费者结束后调用，VEH 外、无项目锁。
 * 身份叶锁内摘除线程记录；锁外释放记录拥有的暂停 HOST 现场存储、关闭自有身份句柄
 * 并释放记录，最后清除 common 定位槽。
 * 不释放系统 TLS 表、模块数据块或 guest 自有指针，不恢复 origin。
 * Windows 继续原通知和系统 TLS 最终回收；实际自有资源失败沿 common 致命边界。 */
void context_env_close(void);
```

| 触发 | 调用方 | origin |
|---|---|---|
| 后端初始化线程 | InitOnce 中 runtime 基础初始化（早于 `runtime_exception_init`） | `CONTEXT_ENV_ORIGIN_HOST` |
| 其它线程公开构造 | `runtime_init`（`common_host_tls_slot` 为 0 时） | `CONTEXT_ENV_ORIGIN_HOST` |
| 首次受管 NX | `context_first_landing` → `runtime_thread_open` | `CONTEXT_ENV_ORIGIN_GUEST` |
| 线程退出 | 后端镜像 DllMain 的 `DLL_THREAD_DETACH` → `runtime_thread_detach` 末尾 | 结束配对 |

```mermaid
flowchart TD
    OPEN["context_env_open(origin)"] --> ENV["保存来源非 TLS 环境<br/>建立目标端必要初值"]
    ENV --> PUBLISH["写本线程唯一 common 定位槽<br/>发布身份记录，不改真实 TLS 根"]
    CLOSE["DLL_THREAD_DETACH<br/>样本通知及自有资源消费者结束"] --> UNPAIR["身份叶锁内摘除记录"]
    UNPAIR --> RELEASE["锁外关闭身份句柄、释放记录<br/>清 common 定位槽"]
    RELEASE --> SYSTEM["Windows 继续原通知及系统 TLS 回收"]
```

### 线程环境保存值声明

#### 非 TLS 线程环境的直接保存值

以下是[线程环境字段](#线程环境字段)中有实际交接消费者的直接存储，归 `runtime_host_tls_t.context` 字段（定义见下）。下标 0 和 1 分别表示本端的 TEB32、TEB64 系统视图；原生 x64 仅消费下标 1，不形成两套内部结构。来源端切出时通过本处原生指针读取相应系统字段并保存，切入时按目标真实系统字段宽度安装。配对建立取得初值，状态跨公开停止保留，随线程环境结束；地址字段只借用系统对象，不转移资源所有权。

```c
/* context.c 中 runtime_host_tls_t.context 字段的类型（runtime_int.h 引用，runtime_host_tls_t 定义见 [thread 的后端线程 TLS 统一布局](../thread.md#后端线程-tls-统一布局)）；HOST 承载版本随唯一块定义。
 * 配对环境建立时取得各端初值；来源端切出时采集即时值，目标端切入时读取并安装。
 * context_transfer 消费；Suspend/Resume handler 借用同一目标模块块处理已暂停线程的环境。
 * 数据跨公开停止及 Uc 关闭保留，随本线程环境回收。
 * 不保存系统静态 TLS 根；系统表及模块块沿 Windows 原流程，样本表归 thread。
 * 栈地址仅借用；采集与安装不持项目叶锁、不分配，不增加空值兜底或可读性预检。 */
typedef struct context_thread_env {
    /* StackBase/Limit 为系统当前边界，DeallocationStack 仅用于该端环境安装，
     * 自有 reservation 的释放地址仍由实际取得方唯一持有。 */
    gaddr_t host_stack_base[2], guest_stack_base[2];
    gaddr_t host_stack_limit[2], guest_stack_limit[2];
    gaddr_t host_deallocation_stack[2], guest_deallocation_stack[2];
    /* 实际系统字段是 ULONG；固定宽度保存其数值，不解释为地址。 */
    uint32_t host_guaranteed_stack[2], guest_guaranteed_stack[2];
    uint32_t host_last_error[2], guest_last_error[2];
    uint32_t host_last_status[2], guest_last_status[2];
    /* 仅真实 x86 SEH 链；不保存或改道 x64 ExceptionList。 */
    gaddr_t host_exception_list, guest_exception_list;
    /* HOST 续行地址槽；本次实际 HOST 帧完成续行捕获后写入，NX landing、实际交回及
     * 标准未处理回调读取；NULL 表示没有可恢复的 HOST 调用帧，只借用不取得所有权。 */
    const void * UC_HOST_PTR context_host_continuation;
    /* 单次 NX 输入槽；VEH 按来源有效组填值，HOST 导入同一 Uc 时消费，导入后结束。 */
    runtime_cpu_state_t context_nx_cpu;
    DWORD context_nx_flags;
    uint64_t context_nx_xstate;
} context_thread_env_t;
```

context_transfer 在来源端环境仍安装时采集实际需要的非 TLS 字段，再安装目标端对应值与 CPU 现场。系统静态 TLS 根始终由 Windows 维护，不保存根快照，也不在切换时更换。仿真 TEB 的样本寻址和显式根写入归 [thread](../thread.md#静态-tls-寻址视图)。业务函数不逐次保存恢复 LastError 或 LastStatusValue；字段访问不分配、不运行样本，内部取址错误不包装为环境读取失败。

上述当前线程续行切换与对另一线程的上下文安装须区分执行对象：Suspend handler 先调用原 Windows 入口，成功后采集已暂停目标的真实 HOST CONTEXT，保存到[线程身份记录](../thread.md#线程资源与身份公共声明)，再安装 Uc 表示的 GUEST 现场及环境；Resume handler 从同一记录恢复 HOST CONTEXT，再调用原入口。暂停前即时非 CPU 环境保存在目标既有 context 字段中，不另复制。暂停现场覆盖恢复被中断指令所需的寄存器组（包括硬件调试组），不能用普通调用帧的 `context_host_continuation` 替代。handler 对目标使用实际系统线程现场接口，复用本模块的格式转换及环境字段；不在调用线程上运行目标的 context_transfer 或 Uc，完整时序见[线程职责](../handler/thread.md#线程职责)。

#### 系统 TLS 的寻址边界

HOST、GUEST 原生 API、loader 和异常分派使用真实系统 TLS 表；样本与宿主模块的数据块由系统模块索引区分。仿真主 EXE 通过固定样本表访问同一个系统样本块，别名表不安装到真实 TEB。系统后续更换原表时，样本表所借用的样本块保持其原模块及线程生命周期；context 不介入更新、锁、分配或回收。

首次 NX 的输入在改写恢复现场前保存到当前已加载后端模块的唯一 TLS 块；VEH 外建立配对后继续消费同一存储。`common_host_tls_slot` 只提供该后端元数据地址，不表示另一套系统 TLS，也不要求移动 NX 输入。来源端其他 TEB 初值须在安装 HOST 前取得，不能把 HOST 安装后的值反当作 GUEST 初值。

## 线程上下文切换

按[线程上下文基础](../../../architecture.md#线程上下文基础)，CPU 现场、异常环境及栈按实际 HOST/GUEST 续行保存，系统 TLS 使用共享原表和独立模块数据块。HOST 与 GUEST 是同一真实线程上两套独立线程上下文。正在执行的本线程通过 context_transfer 完成环境切换：保存来源端实际需要的现场及线程环境，安装目标端的独立栈、寄存器、线程环境和执行模式。目标现场决定恢复后在哪里、按什么处理器模式继续；安装现场使用该目标架构的系统格式，之后的函数调用采用实际目标 ABI。两端可以具有不同执行模式，不能混用两端栈与环境。

WoW64 HOST 保留原 x86 后端、Unicorn 和 Python 调用链，本端可经天堂之门进入 x64 模式，原 x86 API 和服务继续沿 WoW64 原流程使用。该模式变化保持 HOST 归属；GUEST 的 x86/x64 模式变化同样保持 GUEST 归属。WoW64 下的 GUEST 交回时直接恢复原 x86 HOST 续行，不先切到 GUEST x86，不建立临时 HOST64 帧。样本自身的天堂之门指令由 Unicorn 按 CPU 语义执行，不成为后端独立的转换接口。

天堂之门只改变同一真实线程的执行子模式，当前端的栈、线程环境和调用关系不会由这一指令自动复制。域内片段使用哪些寄存器、怎样安排栈以及如何返回，由实际代码和本端调用帧承担；原 x86 系统服务的转换工作帧由 WoW64 维护。context_transfer 的职责则是保存来源端环境，并安装另一端已经准备好的现场、独立栈与环境。这两类动作的状态消费者不同，机制依据见[天堂之门的影响与调用责任](../../../windows/wow64.md#天堂之门的影响与调用责任)。

### 统一内部接口与外部调用边界

普通内部结构和对象指针使用承载 ABI 布局，GUEST 地址与 CPU 寄存器按真实数值宽度保存。必要 AMD64 执行片段借用 PE32 TLS、HOST 续行和门返回队列时，按 UC_HOST_PTR 标明的4字节指针字段读取；系统 CONTEXT 和外部参数另按实际调用 ABI 解释。高地址解引用在实际 AMD64 代码中使用其原生指针，普通对象读取不增加 ABI 转换或 HOST/GUEST 服务。

| 边界 | 处理内容 |
|---|---|
| HOST 内部与系统调用 | 保留原承载 ABI 的调用关系，WoW64 原 x86 API 和服务照常使用；本端经天堂之门进入 x64 模式时仍属 HOST |
| GUEST API / handler | 按实际目标地址关联同 ABI handler 和签名，直接使用该版本的真实原型 |
| Windows、CRT、COM 参数 | 按真实外部布局转换字段；原 x86 导入地址不能作为 x64 入口执行 |
| HOST/GUEST 交接 | 在 context_transfer 内保存来源并恢复目标的实际模式、独立栈与环境 |
| 系统 CONTEXT / TEB | 按所属端实际布局处理必要字段，不把两种系统布局扩散为两套内部对象或独立 ABI 转换协议 |

普通内部指针与 SDK 原型按各自实际 ABI 声明。GUEST 地址数值不先转为承载指针再扩展；只有实际消费地址的代码才构造所需原生指针，不增加来源标记、窄化预检或指针副本。

### 切换完成边界

```mermaid
flowchart LR
    H["HOST：原 x86 调用续行与独立环境<br/>本端可进入 x64 模式"] <-->|"context_transfer：一次保存来源并恢复目标"| G["GUEST：实际 x86/x64 现场与独立环境"]
    G --> CALL["按实际地址绑定执行目标或 handler"]
    CALL --> RET["真实调用帧正常返回或 Windows 异常流程"]
```

目标现场及线程环境安装完成、到达目标续行即完成切换。系统恢复所需的模式处理属于此次现场安装，不另暴露 to32/to64 跳转入口、远指针操作数包、业务目标、参数数组、返回槽或完成状态。函数调用帧、参数、对齐、shadow space 和返回值由恢复后的普通调用点处理，函数返回不自动切回另一端。

仿真中取指离开受管范围时，经 `context_transfer(true, …)` 恢复 GUEST 的实际模式、现场、独立栈和线程环境，继续真实原生目标或原 Windows 调用帧。样本 callback 的原生调用及返回同属 GUEST，沿相同交接路径执行。

WoW64 下这里捕获的 HOST 续行来自原 x86 调用帧，恢复后由该帧按 x86 ABI 消费；其保存范围因此是该续行所需的非易失状态、PC/SP 和浮点控制。HOST 本端曾进入 x64 模式不改变这个交回目标，域内片段的实际返回关系及 Windows 已保存的转换状态继续由各自真实帧消费。GUEST 的逻辑 CPU 唯一归 Uc，原 Windows 现场则只提供实际有效组。不同系统 CONTEXT 能表达的字段不同，恢复入口使用真实布局；该格式差异本身没有增加全量 CPU、TEB 或系统转换状态副本的消费者。

### 现场存储

| 调用状态 | HOST 续行 | GUEST 栈与 Uc |
|---|---|---|
| 本次调用在途 | 实际 HOST 帧持有续行 CONTEXT，TLS 只借用其地址；切回时恢复同一份现场 | GUEST 的在途调用留在其独立栈上，仿真仍使用同一 Uc CPU |
| 公开停止并返回 | 局部 HOST 现场失效，结束借用 | 保留实际在途帧与 CPU，不取消 callback 或发起展开 |
| 再次 emu_start | 捕获新的 HOST 续行，不引用已返回帧 | 从当前 PC、寄存器与栈继续，不恢复旧快照 |

#### 现场范围

现场保存与恢复范围由实际消费者和 ABI 要求决定，不因选用了某种数据结构或交接协议而扩大。普通函数调用的 HOST 续行按非易失寄存器、PC/SP 和浮点控制保存；基础捕获接口写入更多字段不扩大保存义务，不为普通 ABI 续行取得全量 AVX 镜像。Suspend 保存的 HOST CONTEXT 则用于恢复被暂停的实际指令，包含易失寄存器、控制与段状态、实际需要的浮点/XSTATE 和硬件调试寄存器；保存到身份记录，Resume 安装消费，不能套用函数调用 ABI 的缩减范围。其格式由实际目标及系统恢复消费者决定，不因调用方为 AMD64 或系统缓冲区容量较大就另存无人消费的完整 x64 HOST 镜像。

GUEST 安装和异常现场只选择各自实际需要的支持组；普通 context_transfer 的 GUEST 安装不含调试组，Suspend 对已暂停线程的 GUEST 安装包含调试组。NX 输入按原 Windows CONTEXT 的有效组、ContextFlags 与 XSTATE mask 采集，恢复 HOST 后才合入 Uc，不覆盖 Uc 的虚拟调试寄存器。未处理异常通知只消费系统交付的有效组，不为通知补采无人使用的全量快照。系统 CONTEXT 能表达的字段差异留在实际安装边界，不等同于第二套转换逻辑。原系统异常指针只在本次调用借用期内使用，不在交接后保留；身份记录拥有的暂停现场是另一份具有明确 Resume 消费者的存储。ABI 依据：[x64 调用约定](https://learn.microsoft.com/en-us/cpp/build/x64-calling-convention)、[x86 参数传递约定](https://learn.microsoft.com/en-us/cpp/cpp/argument-passing-and-naming-conventions)。

### HOST 续行定位

本次实际 HOST 调用帧拥有续行 CONTEXT 的存储；context 模块只在 `runtime_host_tls_t.context` 保存其借用地址。该字段定义在 runtime_int.h 的 `context_thread_env_t`；GUEST 经 `common_thread_tls()` 与 `offsetof` 借用同一字段，不建立另一份现场或执行对象。

```c
/* runtime_host_tls_t.context.context_host_continuation，context.c 随唯一块取得，地址槽使用承载 ABI 的原生指针宽度。
 * 本次实际 HOST 帧完成续行捕获后写入，NX landing、实际交回及标准未处理回调读取。
 * NULL 表示没有可恢复的 HOST 调用帧；不取得 CONTEXT 或栈所有权。
 * 本槽只供普通调用帧续行，不能保存或替代身份记录拥有的暂停 HOST CONTEXT。
 * CONTEXT 按该 HOST 帧的真实 ABI 解释，不能按读取者当前 ABI 重解释。
 * HOST 捕获后在进入 GUEST 前写入，NX landing/实际交回/未处理回调读取；
 * 真实 callback 复用仍存活的续行，不形成续行链。
 * 公开执行返回前置 NULL，结束对该 HOST 局部帧的借用，保留 Uc、GUEST 在途帧和 pending。
 * 再次公开执行捕获新帧并写新地址；首次尚无 HOST 帧时为 NULL。
 * 当前真实线程，无项目锁；只读写借用地址。HOST 直接访问字段，GUEST/AMD64 经 offsetof 访问。 */
```

该槽只定位真实帧，不增加 active、valid、completed 或执行期 Uc 绑定。两端环境数据仍按所属字段和线程期限保存，不因续行结束而释放；context_transfer 的参数和实际安装失败边界继续由[转移入口声明](#转移入口声明)完整定义。

### 转移入口

切换接口选择目标端，保存来源端的即时环境，并安装目标端环境和调用方已准备的系统现场。来源端就是本真实线程上的另一端；两端环境存储由 TLS 直接定位，不再传递一层来源/目标环境包。系统 CONTEXT 中的 SP 用于恢复目标端独立栈，不表示业务函数的参数栈；函数参数、对齐和返回帧由恢复后的普通调用点处理。

初次进入、NX、实际返回、辅助访存及系统未处理通知共用 context_transfer。系统格式与恢复入口的差异留在实际安装边界；目标可以与来源执行模式不同，恢复目标模式和现场的过程见[线程上下文切换](#线程上下文切换)。

普通数据处理不建立 GUEST→HOST 同步服务帧。资源所有者与代码 ABI 只决定数据期限和实际布局；当前 handler 直接完成所需工作，见[数据访问与执行上下文](../../../architecture.md#数据访问与执行上下文)。

### 现场安装与续行原语

切换只接收目标端和调用方已准备的系统 CONTEXT，其中 PC 指定续行，SP 属于目标端自己的独立栈。两端环境值由 TLS 直接持有，GUEST 按[后端 TLS 定位](../thread.md#后端-tls-定位)借用同一份 HOST 后端元数据。来源现场由实际生产者提供；恢复后需要调用函数时，参数和函数调用帧由该处普通调用点准备，不由环境切换入口编排。接口及完整失败边界见 [转移入口声明](#转移入口声明)。

HOST 切出前在实际调用帧捕获续行；恢复时安装同一份现场，随后直接沿原函数流程继续。NX 使用 Windows 已捕获的现场，实际交接处在普通 C helper 覆盖寄存器前取得所需结果；不重复采集 landing，不再发布一层执行对象、端点对象或桥对象。

HOST 续行与 GUEST 现场的保存范围及 ABI 依据见[现场范围](#现场范围)。

系统 CONTEXT 按目标 CPU 架构的真实格式消费，实际恢复入口在同一次 context_transfer 内安装目标模式及 PC/SP，不以调用者当前 ABI 重解释目标记录，也不先运行独立 ABI 转换。Windows 的 WoW64 服务工作栈及返回根仍沿原系统流程，不伪造 TEB 或物理寄存器根，见[WoW64 系统边界](../../../windows/wow64.md#跨模式执行与-wow64)。恢复接口与系统布局约束依据见[实际恢复边界](../../../windows/unwind.md#恢复执行的实际边界)。

### CONTEXT 访问

WoW64 的初始 CPU 环境由当前真实线程提供：TEB32、TEB64、用户段选择子、段限长与访问属性进入一次性的 `runtime_x86_platform_t`，由 Unicorn 的首次 CPU 初始化消费。平台值不构成第二份执行现场。x86 承载程序中的原生身份采集入口只读取当前原生 TEB 与选择子，返回原调用帧；不调用样本，不改变系统模块。

Uc 是 GUEST 唯一的逻辑 CPU 存储：HOST 仿真样本时由 Unicorn 更新它，GUEST 原生执行时由真实 CPU 推进现场，交回后才按有效组合回同一 Uc。它不是 HOST 硬件寄存器的镜像，也不要求原生执行期间保留另一份逐指令同步的 GUEST CPU。公开寄存器、hook 修改和线程 Get/Set 的自定义 CPU 任务使用该逻辑状态。Windows CONTEXT 用于实际安装、普通 HOST 调用帧续行、身份记录拥有的暂停 HOST 现场，以及线程 Get/Set handler 的临时转换。NX 在原系统记录借用期内，将 HOST 实际需要的有效组读入[单次输入槽](#nx-输入的保存与消费)；HOST 恢复后按原有效组事实合入 Uc，导入结束即结束该次输入的有效期，不保存另一份长期 CPU 或原异常记录指针。线程 Set 保留原调用，成功后才在本次 handler 内将请求组写入目标 Uc，失败时不提交，不保留已发布副本或待应用状态；完整时序见[线程控制](../handler/thread.md#控制流操作时序)。

外部线程句柄定位的是真实 Windows 线程，后者执行 HOST 仿真器时，其真实寄存器不等于 Uc 中的样本寄存器。Suspend 原调用成功后，先将真实 HOST CONTEXT 保存到身份记录，再安装 GUEST 上下文，线程仍保持挂起；Get/Set handler 的逻辑 CPU 消费对象仍是 Uc。Resume 从记录恢复 HOST CONTEXT（包括硬件调试组）及既有 HOST 环境，再调用原 Windows 入口，实际恢复后继续仿真；不将 GUEST 安装值反向导入 Uc，因此保留 Set 已提交的样本 PC 或寄存器。具体系统现场格式在实际边界解释；样本负责调用时机、同步及上下文使用，不要求对在途 Windows 调用另建同步协议。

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

来源现场由实际生产者提供：NX 保存有效组的完整槽声明、首次消费及有效期归 [NX 输入的保存与消费](#nx-输入的保存与消费)；其它实际交接位置在本次真实调用帧取得必要结果。不新增返回包装、隐藏组参数包或长期 CPU 镜像。

完整 CPU 定义的注释区分 Windows CONTEXT 提供的值与此前实际交接位置已取得的逻辑 guest 值。WoW64 转换过程临时使用的物理寄存器不是逻辑 guest 寄存器来源，不能用来填补 CONTEXT32 未表示的组。`runtime_cpu_state_t` 能表达完整受支持状态，不表示每个生产位置都应采集全部字段；本节不增加额外采集、参数包或来源状态。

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

TEB32/TEB64 是本端的系统视图；按实际字段宽度访问，不扩展为两套环境。样本与宿主模块使用各自系统数据块，其他 DLL 共用系统环境；切换不复制数据块或改写系统 TLS 根。不建立激活上下文、系统 CPU area 或整个 TEB 镜像。平台字段偏移、guard 及系统恢复约束见 [memory 真实地址访存模型](../memory/uc_memory.md#真实地址访存模型)与 [exception 平台约束](../exception.md#平台约束)。

GUEST 仿真访问所用的状态、别名表准备及回收集中在[线程 TLS 寻址](../thread.md#静态-tls-寻址视图)，同属 runtime；该机制使用上层直接交付的主 EXE 索引地址。系统环境切换不保存或安装 TLS 根，不调用 loader，也不将仿真样本表当作系统原表。

#### 栈视图

| 来源 / 动作 | 栈视图要求 |
|---|---|
| 自有栈初始边界 | 来自实际分配结果；分配归取得方 |
| 栈增长 | Windows 处理；切出采集即时 StackLimit，切入安装，不用初始快照覆盖 |
| 脚本明确修改 guest 栈 | 按实际使用的栈更新对应端视图；不改写其它 ABI 的转换工作栈 |
| 现场安装 | SP 与目标端栈视图对应；保存边界不转移 reservation 所有权 |
| 禁止补救 | 不追加保证空间、不预探测、不跨端补栈；guard/SO 见 [exception](../exception.md#栈增长与栈溢出) |

### 执行帧与交接状态

普通 HOST 续行和 GUEST 安装现场的保存范围在 context_transfer 声明旁定义；已暂停目标的 HOST 现场及调试组范围见[现场范围](#现场范围)；实际CPU及系统记录仍由各自生产者提供。API与系统调用的待返回记录仅关联日志，不参与环境切换；DLL启动记录归实际GUEST调用帧。

### 函数级现场交接图

```mermaid
sequenceDiagram
    participant H as HOST 真实调用帧
    participant T as 本线程配对环境
    participant S as context_transfer
    participant G as GUEST 真实调用帧
    H->>H: 捕获本次 HOST CONTEXT；从 Uc 准备 GUEST 输入
    H->>S: 目标 GUEST，目标 CONTEXT
    S->>T: 保存 HOST 即时 TEB 字段，安装 GUEST 字段
    S->>G: 系统安装目标 CPU / SP / PC
    G->>G: 普通 Windows / handler / ABI 调用
    G->>G: Windows NX 或实际交接处取得来源现场
    G->>S: 目标 HOST，此前捕获的 HOST CONTEXT
    S->>T: 保存 GUEST 即时 TEB 字段，安装 HOST 字段
    S->>H: 系统恢复此前 HOST 续行
    H->>H: 捕获点之后直接继续，消费实际 CPU / 函数结果
```

图中每次切换均安装目标端自己的 SP、寄存器、执行模式和环境。恢复后的实参、对齐、shadow space 与返回帧由普通调用点处理，不属于 context_transfer 参数。HOST 恢复真实帧已捕获的原续行；切换不读取业务函数包、不持有通用函数结果，也不因异常、访存或日志建立专用路线。

### 辅助访存与故障投递

| 动作 | 所在环境、输入与完成边界 |
|---|---|
| 辅助访存 | GUEST 执行所需整数指令；参数为实际地址、操作数、SP、flags、ABI；正常结果由原调用消费，原生异常交系统 |
| 辅助现场 | 不安装/导入 guest FP/XSTATE，不把辅助 PC 当作样本 PC，不新增线程上下文；完整边界见 [memory](../memory/uc_memory.md#真实地址访存模型) |
| 故障记录转换 | HOST 准备实际 NtRaiseException 的 fault CONTEXT 和 EXCEPTION_RECORD，由真实调用持有 |
| Windows 投递与分派 | 经同一环境切换进入 GUEST 后，由真实调用帧向系统投递。参数布局归 [exception](../exception.md#仿真指令故障向-windows-投递)；context 不另存异常存储包，也不定义专用完成协议 |

### 共源状态与 Windows 布局访问

| 内容 | ABI 与归属规则 |
|---|---|
| CONTEXT、TEB、系统参数、返回值 | 按实际 ABI 访问；共源代码只保留必要布局差异 |
| 目标恢复后的普通调用 | 按实际绑定及目标 ABI 传参、调用和返回，不经过独立位数转换接口，不借用已结束的帧 |
| 跨 HOST/GUEST | 唯一切换恢复目标模式、独立栈和线程环境，见[切换边界](#线程上下文切换) |

## CPU 与系统现场

本节的 `context_state.c` 定义 CPU 现场与平台类型、系统 CONTEXT 布局与复制、x87 系统格式转换，以及 `context_init` 与 `runtime_x86_platform` 接口。Uc 是 GUEST 逻辑 CPU 的权威存储；CPU 传输值和平台值按本次调用帧或环境模块单次输入槽的期限消费，暂停 HOST 系统现场另由线程身份记录拥有。系统布局差异只在实际外部调用边界解释。文中 C32/C64 指所属端内部使用 x86 C ABI / Windows AMD64 ABI 的代码（见[架构术语](../../../architecture.md#术语)）。

### 现场布局声明

```c
/* context_init 唯一写入以下外部布局事实；common 不保存副本。
 * size 由 InitializeContext2 计算，调用方据此取得系统对齐布局，不推算 CONTEXT_EX 偏移。
 * flags 选 CONTROL/INTEGER/SEGMENTS/XSTATE；AMD64 加 FLOATING_POINT，
 * x86 加 EXTENDED_REGISTERS。Get/Set 与暂停 HOST 存储初始化还需可容纳 FLOATING_POINT/DEBUG_REGISTERS，
 * 最终安装只保留实际消费者请求的组，不扩大现场保存范围。
 * xstate = GetEnabledXStateFeatures() & (XSTATE_MASK_LEGACY | XSTATE_MASK_AVX)。 */
/* HOST 承载版本唯一定义；下标 0=x86、1=AMD64，内嵌代码只借用。
 * 外部布局事实按实际调用 ABI 消费，原生 x64 仅使用下标 1。 */
extern uint64_t g_context_size[2];
extern DWORD g_context_flags[2];
extern uint64_t g_context_xstate;
/* runtime_int.h；loader 的进程期初始化在 guest 执行前调用。
 * 初始化线程 HOST、无项目锁、非 VEH；先建立本 ABI 布局，
 * WoW64 保留逻辑 CPU 交接所需的系统格式转换，异常接入使用 x86 分派链；
 * 不接收 common 的模块基址；WoW64 不解析高地址 ntdll，不登记 AMD64 异常链。
 * 建立初始化线程的非 TLS 配对环境及身份记录；不绑定 TLS 私有入口、锁或分配器。
 * 可同步进入系统布局和入口准备流程，不交付业务对象；状态由 context 唯一持有。
 * trace 已建立，实际失败在发现处经后端诊断日志记录并终止。 */
void context_init(void);
```

### CPU 与平台声明

#### CPU 现场与平台类型

```c
/* runtime.h；段顺序为 ES、CS、SS、DS、FS、GS。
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
 * CONTEXT32 来源只提供其整数/FP有效组与 YMM0–7；R12–R15 保留 Uc 输入。
 * R8–R11、XMM8–15、YMM8–15 只有此前真实 AMD64 生产位置已保存且消费者确需时才合入；
 * C64 输入消费其实际有效组与 YMM0–15，并保持真实 CS。
 * 未处理异常通知使用系统给出的故障 CONTEXT，不采落点现场，不宣称已展开或已完成调用。
 * CPU导出写本次安装CONTEXT，XSTATE由系统定位；线程Set按请求组保留其余现有值。
 * Windows CopyContext/RtlCopyContext负责系统组复制；CPU的x87 tag及FNSAVE/FXSAVE由下方语义算法转换。
 * x86仅Set浮点组保留SSE/AVX；x64 FLOATING_POINT包含MXCSR，不扩展为全量保存义务。
 * 存储由实际调用帧或环境模块的 context_nx_cpu 单次输入槽持有，
 * 不取得 CPU 或系统栈所有权；NX 槽还必须按原 flags/XSTATE 有效组消费。 */
typedef struct runtime_cpu_state {
    uint64_t gpr[16];                 /* 本次逻辑整数寄存器；C32 缺席组按 context 的有效组规则合并。 */
    uint64_t pc;                      /* 实际续行或故障 PC，不截断高位。 */
    uint32_t eflags;                  /* 保留样本原 TF；NX 先采集此值，再清改写安装记录的 TF。
                                      * 回 GUEST 时合入已接受的现场修改并经 NtContinue 安装；HOST 不使用单步。 */
    uint8_t fx[512];                  /* 本次 x87/SSE 的 FXSAVE 表示。 */
    uint8_t ymmh[256];                /* 受支持 YMM 上半部，有效性沿实际生产者。 */
    runtime_cpu_segment_t segment[6]; /* ES/CS/SS/DS/FS/GS 的本次描述符缓存。 */
} runtime_cpu_state_t;

```

```c
/* 实际Windows线程初态，用于CPU attach；不作为长期执行现场。 */
typedef struct runtime_x86_platform {
    uint64_t teb32, teb64;            /* 当前实际线程TEB地址，CPU初态与线程环境安装消费。 */
    runtime_cpu_segment_t segment[6]; /* 本次读取的实际段初态，CPU attach 消费。 */
    runtime_cpu_segment_t code64;     /* 实际 AMD64 代码段，目标系统现场与 CPU 初态消费。 */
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

声明归 `runtime.h`，实现归 `src/backend/runtime/context/context_state.c`。

### 系统布局与复制

CONTEXT 布局由 context 模块唯一持有。context_init 直接使用 GetEnabledXStateFeatures 和 InitializeContext2 取得系统容量、安装组和启用的 XSTATE；WoW64 分别取得实际 x86 与 AMD64 外部布局。内部容量槽为固定 64 位，实际 InitializeContext2 调用使用其 DWORD 长度槽并将结果扩展后保存。这些值由 HOST 承载版本的 context_init 唯一写入；内嵌 AMD64 不再定义另一份同名状态。首次现场分配和 guest 执行均在初始化完成之后；common 不保存布局副本。

两种位数使用同一系统布局流程；后端支持 legacy x87/SSE 与 AVX，AVX-512、AMX 不进入分配和交接范围。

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

调用方在需要实际 Windows CONTEXT 的位置直接读取 `g_context_size[code64]`，取得本次真实调用帧的存储并调用 InitializeContext2；暂停 HOST 现场使用线程身份记录拥有的堆存储，按实际目标系统格式初始化；SetXStateFeaturesMask 只选择本次消费者需要的组。容量查询时的 ERROR_INSUFFICIENT_BUFFER 是系统给出大小的正常结果，其余实际系统失败在发现处记录并按原失败边界终止。不存在另一个容量 getter、存储初始化包装或跨 ABI 存储服务；系统 CONTEXT 的大小和字段在这个外部边界解释，内部对象按承载布局，CPU 与地址数值保留真实宽度。当前线程现场安装经 `NtContinue` 由系统恢复，见 [NtContinue 与系统返回](../../../windows/unwind.md#ntcontinue-与系统返回)；已暂停目标的采集和安装按[线程 handler](../handler/thread.md#线程职责)使用实际目标的原系统线程现场入口。

### 现场导出、导入与 HOST 续行捕获

```c
/* context_state.c；当前 HOST 调用帧，按承载 ABI，无项目锁、非 VEH。
 * 捕获本次 HOST 续行写入调用方持有的系统 CONTEXT，不取得 CONTEXT 或栈所有权。 */
void context_host_capture(CONTEXT * out);
/* context_state.c；当前调用帧 HOST/GUEST，无项目锁、非 VEH。
 * 从唯一 Uc 导出目标 ABI（code64）的安装 CONTEXT，按实际需要的有效组填写。
 * Suspend handler 跨线程导出时，目标已由 Windows 暂停；只读取逻辑 CPU，不运行目标。
 * 本接口映射普通安装组；暂停目标安装另从同一 Uc 读取虚拟调试寄存器并填入调试组。 */
void context_guest_export(uc_engine * uc, bool code64, CONTEXT * out);
/* context_state.c；当前真实线程 HOST，无项目锁、非 VEH。
 * 按来源有效组（flags/xstate 为来源事实：NX 保存值或未处理回调的系统交付）合入同一 Uc；
 * 只替换来源提供的组，其余保留，导入后本次输入结束。 */
void context_guest_import(uc_engine * uc, bool code64, const CONTEXT * source,
    DWORD flags, uint64_t xstate);
```

消费者：`runtime_execute` 准备普通目标与门现场用 `context_guest_export`；NX landing 与系统未处理回调用 `context_guest_import`；进入 GUEST 前的 HOST 调用点用 `context_host_capture`。三者是 Uc CPU 与系统 CONTEXT 之间唯一的转换入口，thread Get/Set 的临时 CONTEXT 转换共用同一实现。

### x87 系统格式转换接口

以下声明归 `runtime.h`，算法唯一实现在 `src/backend/runtime/context/context_state.c`。context 的现场导入导出及 thread handler 的实际 Get/Set 共用同一算法，不能按调用方复制实现。FXSAVE 的压缩 tag、逻辑 ST 寄存器与系统 FNSAVE 表示不同；这是 Uc CPU 与外部系统格式之间的实际语义转换，不能以普通字节复制或 Windows CopyContext 替代。系统布局见 [FLOATING_SAVE_AREA](https://learn.microsoft.com/en-us/windows/win32/api/winnt/ns-winnt-floating_save_area)。

```c
/* 当前实际调用帧，HOST/GUEST 均可；无项目锁、无分配、无阻塞，非 VEH。
 * 输入为调用方已有 FXSAVE 的 512 字节；输出使用真实 x86 FLOATING_SAVE_AREA 布局。
 * 完整转换 x87 tag、80 位寄存器、控制/状态和 FIP/FDP；不运行 Uc 或样本。
 * 输入输出仅借用至返回，不切 ABI 或 HOST/GUEST，不产生额外失败结果。 */
void context_fx_to_fnsave(const uint8_t * fx,
    FLOATING_SAVE_AREA * floating);
/* 相同线程、锁和借用约束；把 x86 浮点请求合入调用方已有 FXSAVE。
 * 只更新 x87 对应字段，保留未请求的 SSE/AVX；输出仍由本次调用帧持有。 */
void context_fnsave_to_fx(uint8_t * fx,
    const FLOATING_SAVE_AREA * floating);
```

### 初始化测量投递原语

初始化断点测量使用的两个汇编原语归 context；`runtime_exception_init` 的调用流程见 [exception](../exception.md#仿真指令故障向-windows-投递)。

```c
/* 归 context；初始化测量使用的本 ABI 真实汇编调用帧；raise 是匹配原型的 NtRaiseException 地址。
 * record/context 均借用至实际调用完成，系统可能分派处理器、续行或展开；不得持项目锁。
 * 实际返回值为原 NTSTATUS，由初始化调用方消费；不建立公共异常返回协议。 */
NTSTATUS context_trap_raise(gaddr_t raise, EXCEPTION_RECORD *record, CONTEXT *context);
/* 测量过滤器用此真实代码标号匹配 ExceptionAddress，并恢复测量续行。 */
extern const uint8_t context_trap_raise_resume[];
```

## NX 交接

NX 由 Windows 在真实执行访问违例时进入后端 VEH；VEH 只认领满足归属条件的我方 NX，保存实际输入并改写恢复落点，VEH 外的 landing 经同一 context_transfer 恢复 HOST（[去 X](../../../architecture.md#术语)与[我方 NX](../../../architecture.md#术语)的定义见架构术语）。实现归 `src/backend/runtime/context/context_veh.c`。

WoW64 后端经系统的 x86 异常分派链进入该回调，原生 x64 后端经自己的 AMD64 分派链进入。Uc 中的 GUEST 逻辑模式与系统交付的异常回调 ABI 分别处理；GUEST 逻辑 CS 为 AMD64 不增加一条后端 AMD64 异常链，也不触发高地址 ntdll 解析。

Windows 调用样本 callback 时，其调用帧、栈、TLS、错误值及异常现场均属于 GUEST。受管入口触发我方 NX 后，保存该 GUEST 现场，经 landing 恢复 HOST，由同一 Uc 仿真 callback；callback 需要原生续行或返回 Windows 时恢复 GUEST，沿原调用帧继续。HOST 执行仿真器不改变 callback 的环境归属。

VCH 与 NX 交接的专项适配及审计范围见 [exception 的 VCH 适用边界](../exception.md#vch-适用边界)，遇到实际样本后再分析，不作为当前设计缺陷。

```c
/* context_veh.c 文件私有；Windows 的实际 VEH 回调，本线程、实际系统 ABI。
 * info 及其记录为本次系统回调借用，不接手系统存储所有权。
 * 仅消费下图的我方 NX：保存实际输入并改写到 VEH 外落点，
 * 不分配、不持项目锁、不运行 Uc，不认领其它辅助访问异常。
 * 登记路径与此回调分开：后端按承载 ABI 持有 Windows 登记，叶锁只保护登记元数据；
 * Add/Remove实际失败须先释放叶锁，再记录后端错误并终止。
 * 非我方 NX 返回 EXCEPTION_CONTINUE_SEARCH；已完成输入保存及落点改写时
 * 返回 EXCEPTION_CONTINUE_EXECUTION，由 Windows 安装改写后的实际现场。 */
static LONG CALLBACK context_veh(EXCEPTION_POINTERS *info);
```

### NX 输入的保存与消费

VEH 在改写系统安装记录的 PC、SP 或标志前，按原 Windows CONTEXT 的有效组取得 HOST 随后实际导入所需的值。输入存储复用 `runtime_cpu_state_t`，只在这次交回中有效，不是第二份逻辑 CPU；完整 CPU 权威仍是 Uc。原 `ContextFlags` 与 XSTATE 有效 mask 是原输入的组选择事实，不表示执行阶段或完成状态。

```c
/* runtime_host_tls_t.context 的 context_nx_cpu / context_nx_flags / context_nx_xstate，列于 context_thread_env_t。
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
    AV["原生执行访问违例"] --> OWN{"我方撤 X；实际为执行访问<br/>故障地址对应实际 PC<br/>属于受管可执行范围<br/>真实页已提交、无 guard、无实际 X？"}
    OWN -->|否| WINDOWS["继续 Windows 搜索<br/>不恢复 guest 修改的字节或权限"]
    OWN -->|是| SAVE["VEH：保存原有效 CPU 组、flags、XSTATE mask<br/>改写到 VEH 外 landing"]
    SAVE --> HOST{"已有 HOST 续行？"}
    HOST -->|是| TRANSFER["context_transfer：直接恢复 HOST<br/>安装原 HOST 执行模式、独立环境和续行"]
    HOST -->|否| FRAME["建立本次真实 HOST 调用帧<br/>已有 Uc 时复用线程资源和唯一 Uc<br/>尚无 Uc 才按首次接入取得资源"]
    FRAME --> FIRST["恢复首次 HOST 现场并进入入口<br/>原地消费同一后端模块块中的必要输入"]
    TRANSFER --> IMPORT["HOST：实际现场导入同一 Uc<br/>继续仿真 callback / 样本代码"]
    FIRST --> IMPORT
```

| 位置 | 允许动作 / 边界 |
|---|---|
| VEH | 只保存本次现场并改写恢复落点；不分配、不持项目锁、不运行 Uc、不分派业务；始终写入本线程后端模块 TLS 的 `context_nx_*` 槽 |
| landing | 消费已保存的 GUEST 输入；已有 HOST 续行时由 context_transfer 直接安装其现场及独立环境，不先改变 GUEST ABI。无 HOST 帧时建立本次真实帧；唯一 Uc 槽为空才按[首次线程接入图](../thread.md#首次线程接入与资源回收)取得资源，已有 Uc 则复用；不重新捕获 landing 自身现场 |
| guest 自改系统模块 / 权限 | Windows 与 guest 处理；后端不恢复字节或保护 |

### NX 落点

VEH 将系统安装记录的 PC 改写为 VEH 外的落点入口 `context_landing`；落点在 VEH 外运行，只消费已保存的 `context_nx_*` 输入。已有 HOST 续行时经 `context_transfer` 直接恢复 HOST 现场和独立环境；无 HOST 续行时进入 `context_first_landing` 建立本次真实 HOST 调用帧。

```c
/* runtime_int.h；VEH 将系统安装记录的 PC 改写为本落点入口，SP 保持本次 GUEST 栈。
 * 在 VEH 外运行，只消费 context_nx_* 已保存输入，不借用原 EXCEPTION_POINTERS。
 * 已有 HOST 续行时调用 context_transfer(false, 该续行)，恢复 HOST 环境及现场；
 * 无 HOST 续行时进入 context_first_landing，建立本次真实 HOST 调用帧。 */
void context_landing(void);
/* runtime_int.h；由 context_landing 在没有 HOST 续行时进入，
 * 当前为 GUEST 栈、VEH 外、无项目锁。
 * 唯一 Uc 槽为空时调用 runtime_thread_open 取得 HOST 栈、配对环境（origin 为 GUEST）和定位槽，
 * 已有 Uc 时复用既有线程资源。直接消费 context_nx_*，准备首次 HOST 现场后调用
 * context_transfer(false, …) 进入 HOST 入口。永不返回；资源取得失败沿 common 致命边界。 */
__declspec(noreturn) void context_first_landing(void);
```

### VEH 链维护

每个后端只持有承载 ABI 的 Windows VEH 链句柄和叶锁：WoW64 为 x86，原生 x64 后端为 AMD64。链首维护只由同 ABI 的受监控 RtlAddVectoredExceptionHandler 触发。注册、链首维护和普通异常分派在当前所属端执行；实际 Add/Remove 失败释放叶锁后经后端诊断日志记录并终止。登记与回调的锁边界在上方完整回调声明中区分；真实登记失败的记录与终止见 [common](../../L1-common/trace.md#致命终止)。

```c
/* runtime_int.h；实现归 context_veh.c，每个后端仅登记承载 ABI 的链句柄。
 * 初始化线程 HOST、非 VEH，在 region_init 之后、guest 执行前由 context_init 调用一次。
 * WoW64 仅登记 x86 链。返回实际 Add 结果；失败由调用方记录并终止。 */
bool context_veh_register(void);
/* runtime.h；实现归 context_veh.c；仅承载 ABI 的 handler 调用，使用所属链句柄和叶锁。
 * 当前所属端、实际系统 ABI；非 VEH，不分配、不运行 Uc。
 * 由本 ABI 的真实调用帧在 RtlAddVectoredExceptionHandler 真实登记成功且 First 非零后
 * 直接调用，将所属 Windows 链上的后端 VEH 重新置首；登记失败或 First 为零时调用方不调用。
 * 实际 Add/Remove 失败按 VEH 登记失败边界处理：先释放叶锁，再记录并终止。 */
void runtime_veh_rehead(void);
```

[handler/thread 的 VEH 链首维护](../handler/thread.md#veh-链首维护)中，RtlAddVectoredExceptionHandler 真实登记成功且 First 非零后调用 `runtime_veh_rehead`，First 非零的系统语义见 [AddVectoredExceptionHandler](https://learn.microsoft.com/en-us/windows/win32/api/errhandlingapi/nf-errhandlingapi-addvectoredexceptionhandler)。初始化线程在 `region_init` 之后、guest 执行前经 `context_init` 调用 `context_veh_register` 登记本 ABI 的链句柄，见[初始化顺序](../../L3-loader/init.md#初始化顺序)。

## GUEST 辅助访问

实现归 `src/backend/runtime/context/context_probe.c`。本文件选择实际整数访问指令，正常结果交原调用方；异常交 Windows，不建立辅助故障协议。本节只承载 guest 指令所需真实访存，不提供通用读取服务。16 字节 CAS 的处理器语义见 [Intel 64 and IA-32 Architectures Software Developer's Manual](https://www.intel.com/content/www/us/en/developer/articles/technical/intel-sdm.html)（Volume 2A：CMPXCHG8B/CMPXCHG16B）。

### 辅助访问类型与接口

#### 辅助访问输入与入口声明

```c
/* 仿真指令慢访问；HOST 发起，在 GUEST 完成；无项目锁、非 VEH。
 * 正常返回才有输出，异常交系统。
 * 不导入辅助 CPU，不截获异常，不使用异常结果包。 */
/* SP/flags/执行模式来自同一Uc，所选ABI由guest当前模式决定，不由地址宽度决定。
 * 只安装实际整数、控制和段状态，不安装辅助FP/XSTATE或覆盖Uc样本CPU；线性地址不再应用guest数据段。
 * size为当前指令的1/2/4/8字节，value正常返回才消费；真实异常由Windows保留现场/参数并分派。
 * CAS宽度1/2/4/8/16见原子接口，16字节执行一次cmpxchg16b，不拆分提交。
 * 权限触发只服务guest指令语义，不供普通内部读取预检；不缓存辅助异常或指令身份。 */
void runtime_memory_read(uint64_t address, unsigned size, uint64_t * value);
/* value 按本次 size 写入完整地址；不额外等待样本同步，不捕获并改写原生异常。 */
void runtime_memory_write(uint64_t address, unsigned size, uint64_t value);
/* write 选择单字节读或写权限实际访问；无返回数据，不改保护，真实异常交 Windows，可进入样本处理流程。 */
void runtime_probe(gaddr_t address, bool write);
```

#### 辅助访问指令表

```c
extern const uint8_t context_atomic_cas_1[];
extern const uint8_t context_atomic_cas_2[];
extern const uint8_t context_atomic_cas_4[];
extern const uint8_t context_atomic_cas_8[];
#if defined(_WIN64)
extern const uint8_t context_atomic_cas_16[];
#else
extern const uint8_t context_native_probe_touch_read[], context_native_probe_touch_write[];
extern const uint8_t context_native_probe_read_1[], context_native_probe_write_1[];
extern const uint8_t context_native_probe_read_2[], context_native_probe_write_2[];
/* PE32内嵌AMD64的实际指令标号；按本次ABI进入，不复制或重放指令。 */
extern const uint8_t context_native_probe_read_4[], context_native_probe_write_4[];
extern const uint8_t context_native_probe_read_8[], context_native_probe_write_8[];
extern const uint8_t context_native_probe_cas_1[];
extern const uint8_t context_native_probe_cas_2[];
extern const uint8_t context_native_probe_cas_4[];
extern const uint8_t context_native_probe_cas_8[];
extern const uint8_t context_native_probe_cas_16[];
#endif
```

### 辅助指令输入与接口

普通值的直接访存统一使用完整 64 位地址，不因 PE32 或地址高位强制走 GUEST 慢路径。GUEST 慢访问只为 guard、不可访问页、TEB 环境视图及当前指令所需真实处理器行为服务；PageDesc/SMC 沿原 UC 地址与流程，不建立另一份内存映像。后端元数据、导出解析及日志读取使用本处原生指针和 memcpy，不调用本节接口。

#### 辅助访问的上下文交接

HOST 准备本次辅助访问的操作数和安装现场，GUEST 在自己的线程环境中执行精确访问指令。整数操作数和正常结果由本次真实访存调用持有；正常返回使用同一 `context_transfer` 恢复本次 HOST 续行，真实异常则沿 Windows 原分派处理。

| 阶段 | 所属上下文与交接 |
|---|---|
| 进入辅助访问 | context_transfer 安装本次辅助指令所需 GUEST 执行模式、独立栈及环境 |
| 执行本次指令 | 按已恢复的实际模式执行；普通调用的参数和调用帧由实际调用点准备，不先经过独立 ABI 转换 |
| 正常交回 | 同一 context_transfer 直接恢复原 HOST 模式、独立栈和续行，由原调用方消费结果 |

这些阶段不增加 enter_probe、prepare_probe 或 probe_complete 接口，也不建立按位数区分的权限、原子、读写交接服务。所选 ABI 的实际指令直接消费本次输入，不另建线程环境对象或用 GUEST 栈继续 HOST 调用。

#### 文件私有声明

```c
/* 按实际ABI选择指令，输入输出仅本次借用，不转换原生异常。 */
static const uint8_t * native_value_instruction(unsigned size, bool write);
static void native_value_access(uint64_t address, unsigned size, bool write, uint64_t * value);
```

#### 实际访问指令入口

这些地址只供按本次 ABI、宽度选择实际整数指令，不用于 VEH 认领异常。参数与结果沿实际 ABI 和调用帧交付，正常返回后使用同一环境切换恢复 HOST。

辅助访问只取得当前指令所需的 SP、flags 和实际执行模式，分别写入该真实调用帧的标量输出；完整采集接口见[辅助输入的CPU读取](#辅助输入的cpu读取)。不建立专用 CPU 参数对象，不扩大到完整 CPU 快照。

#### 辅助输入的CPU读取

本入口仅为[本次辅助访问](#辅助指令输入与接口)提供同一 Uc 已有的 SP、flags 和实际 ABI；各输出由实际调用帧持有，不组成另一份 CPU 或线程状态。

```c
/* 本承载线程 HOST，无项目锁、非 VEH。
 * 只读取当前 SP/flags/ABI，不补采全量 CPU 或 Windows CONTEXT。 */
void uc_win_x86_probe_cpu(uc_engine * uc, gaddr_t * sp,
    uint32_t * eflags, bool * code64);
```

## 状态、所有权与期限

| 状态 / 对象 | 权威存储与写者 | 消费者与期限 |
|---|---|---|
| `g_context_size` / `g_context_flags` / `g_context_xstate` | HOST 承载版本的 `context_init` 唯一写入；common 不保存副本 | 现场分配与安装按实际调用 ABI 读取；进程期有效 |
| 线程环境保存值（栈边界、LastError/LastStatusValue、x86 SEH 链） | `runtime_host_tls_t.context`；切出采集真实 TEB、切入安装 | 跨公开停止及 Uc 关闭保留，栈地址只借用；不拥有系统 TLS |
| `context_host_continuation` | `runtime_host_tls_t.context.context_host_continuation` 字段；本次 HOST 调用帧捕获后写入，公开执行返回前置 NULL | NX landing、实际交回与未处理回调读取；只借用，不取得 CONTEXT 或栈所有权 |
| 暂停 HOST CONTEXT | [线程身份记录](../thread.md#线程资源与身份公共声明)拥有存储，Suspend 在目标暂停后采集；非 CPU 环境仍使用本模块既有字段 | Resume 按实际目标系统格式恢复，包括硬件调试组；内容从捕获到安装消费有效，存储解除配对释放，不使用 `context_host_continuation` |
| `context_nx_cpu` / `context_nx_flags` / `context_nx_xstate` | `runtime_host_tls_t.context`（`context_thread_env_t`）字段；首次 NX 即写本线程唯一后端模块块，VEH 外配对后原地消费 | HOST 导入同一 Uc 时按来源有效组消费；单次交接有效，导入后结束 |
| VEH 链句柄与叶锁 | 各实际 ABI 分别持有（`context_veh.c` 共用算法） | 登记、链首维护与分派；随所属 ABI 在后端映像期有效 |
| `runtime_cpu_state_t`、`runtime_x86_platform_t`、本次交接的临时系统 CONTEXT | 实际调用帧、环境模块单次输入槽或调用方持有 | 借用至本次交接完成；不成为长期 CPU 镜像或第二份执行现场 |
| 辅助访问指令表（`context_atomic_cas_*`、`context_native_probe_*`） | 后端映像只读数据 | 按本次 ABI 与宽度选择指令；期限随后端映像 |

context 状态均按所属字段和线程期限保存；`context_transfer` 不持有资源所有权、不分配，失败边界见[失败边界](#失败边界)。

## 失败边界

| 条件 | 处理与边界 |
|---|---|
| `context_init` 布局或入口准备失败 | 在发现处经后端诊断日志记录并终止（见 [common 致命终止](../../L1-common/trace.md#致命终止)） |
| `context_env_open` 配对记录或身份句柄取得失败 | 释放本次已取得资源，在发现处经后端诊断日志记录并终止，不交付不完整配对 |
| `InitializeContext2` 容量查询 | `ERROR_INSUFFICIENT_BUFFER` 是系统给出大小的正常结果；其余实际系统失败在发现处记录并按原失败边界终止 |
| `context_transfer` 安装后返回 | 安装实际返回时恢复来源环境，在发现处写后端诊断日志并终止 |
| VEH 遇到非我方 NX | 返回 `EXCEPTION_CONTINUE_SEARCH`，交 Windows 搜索；不恢复 guest 修改的字节或权限 |
| VEH 登记或摘除（Add/Remove）失败 | 先释放叶锁，再经后端诊断日志记录并终止，不发布部分登记 |
| 辅助访问原生异常 | 由 Windows 保留现场与参数并分派，可进入样本处理流程；不捕获、不缓存辅助异常或指令身份 |
| 辅助访问 CPU 输入读取 | 只读当前 SP/flags/ABI；不补采全量 CPU 或 Windows CONTEXT，不产生额外失败结果 |
| 构建转换遇到当前承载格式不能表达的重定位 | 构建按未实现的重定位类型失败，不生成可被误用的对象 |
| 系统未处理异常通知 | 经同一环境切换返回原 UC 错误通道；不表示展开或调用已完成，保留 pending，见 [真实调用返回与异常](../execute.md#真实调用返回与异常) |
