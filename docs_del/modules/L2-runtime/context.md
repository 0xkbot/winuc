# 线程上下文与现场交接

context 统一定义 HOST/GUEST 的唯一线程上下文切换、必要 CPU/系统现场转换、NX 交接及真实辅助访问。WoW64 HOST 保持 x86；跨端直接安装目标模式、独立栈和环境，不增加独立 ABI 转换层。完整声明集中在本篇，源码内部的文件划分不形成独立文档或额外接口层。

| 目标实现 | 本模块内的职责 |
|---|---|
| context/context.c | 配对环境字段、HOST 续行与唯一 context_transfer |
| context/context_state.c | Uc CPU、系统现场格式及平台初态 |
| context/context_veh.c | 保存 NX 必要输入，VEH 外恢复 HOST |
| context/context_probe.c | GUEST 实际辅助访问及原生结果 |
| context/context_carrier.c | PE32 内 AMD64 代码与真实展开信息的承载 |

系统门返回桩按实际门帧恢复续行，完整声明归 [API 的系统门返回入口](api.md#系统门返回入口)。

[环境切换](#线程上下文切换) · [CPU 现场](#cpu-现场与平台初态) · [NX 交接](#nx-交接) · [辅助访问](#guest-辅助访问) · [代码承载](#pe32-内的原生代码承载)

## 类型与接口

### 现场布局与环境转移声明

```c
/* context_init 唯一写入以下外部布局事实；common 不保存副本。
 * size 由 InitializeContext2 计算，调用方据此取得系统对齐布局，不推算 CONTEXT_EX 偏移。
 * flags 选 CONTROL/INTEGER/SEGMENTS/XSTATE；AMD64 加 FLOATING_POINT，
 * x86 加 EXTENDED_REGISTERS。Get/Set 存储初始化还需可容纳 FLOATING_POINT/DEBUG_REGISTERS，
 * 最终安装只保留实际消费者请求的组，不扩大现场保存范围。
 * xstate = GetEnabledXStateFeatures() & (XSTATE_MASK_LEGACY | XSTATE_MASK_AVX)。 */
/* HOST 承载版本唯一定义；下标 0=x86、1=AMD64，内嵌代码只借用。
 * 外部布局事实按实际调用 ABI 消费，原生 x64 仅使用下标 1。 */
extern uint64_t g_context_size[2];
extern DWORD g_context_flags[2];
extern uint64_t g_context_xstate;
/* runtime_int.h；loader 的进程期初始化在 guest 执行前调用。
 * 初始化线程 HOST、无项目锁、非 VEH；先建立本 ABI 布局，
 * WoW64 再准备所需 AMD64 布局及既有环境入口，之后才可分配现场和执行 guest。
 * native_ntdll 是 common_init 交付的系统映像借用，仅本次入口解析消费，不复制模块基址状态。
 * 可同步进入系统布局和入口准备流程，不交付业务对象；状态由 context 唯一持有。
 * trace 已建立，实际失败在发现处经后端诊断日志记录并终止。 */
void context_init(gaddr_t native_ntdll);
```


<a id="现场范围"></a>

```c
/* 当前真实线程；无项目锁，非 VEH。to_guest=true 进入 GUEST，false 进入 HOST。
 * HOST 续行来自实际 HOST 帧，只恢复其 ABI 非易失寄存器、PC/SP 和浮点控制；
 * WoW64 HOST 只需要 x86 续行，不采集或保存完整 x64 HOST 状态。
 * GUEST 安装现场从唯一 Uc 导出，包含实际需要的整数、段、x87/SSE/AVX 组；
 * NX 原输入在临时落点改写前保存，TF 随 GUEST 恢复，Dr0–Dr7 只留虚拟 CPU。
 * 两端栈、TLS/FLS、LastError/LastStatusValue 与实际 x86 SEH 链分别保存安装；
 * 不保存 PEB、激活上下文或 CRT errno 镜像，Windows 转换工作栈沿本端真实帧。
 * API pending 只关联日志，不参与切换；DLL 启动 CONTEXT 由本次 GUEST 启动帧持有。
 * next 是目标实际 ABI 的系统 CONTEXT，调用方持有，借用至安装消费完成。
 * 来源现场由其实际生产者保存，本函数只采集来源 TEB 字段、安装目标 TEB 字段及 next。
 * next 按目标线程上下文的真实系统布局消费，不按调用者当前 ABI 重解释。
 * 同一次安装恢复目标执行模式、独立栈和环境，不要求来源与目标 ABI 相同。
 * 不分配资源，不访问 Uc，不解释业务参数，不调用业务函数。
 * 安装成功不沿本次 C 调用返回；安装实际返回时恢复来源环境，按 common 致命边界终止。 */
__declspec(noreturn) void context_transfer(bool to_guest, const struct _CONTEXT * __ptr64 next);
```

## 线程上下文切换

HOST 与 GUEST 是同一真实线程上两套独立线程上下文。后端只提供 context_transfer 这一套环境切换：保存来源端实际需要的现场及线程环境，安装目标端的独立栈、寄存器、线程环境和执行模式。两端不需要先处于相同 ABI；目标现场决定恢复后在哪里、按什么执行模式继续。

WoW64 HOST 始终执行 x86 后端、Unicorn 和 Python。GUEST 可以处于 x86 或 x64；交回 HOST 时直接恢复原 x86 HOST 续行，不先切到 GUEST x86，不建立临时 HOST64 帧。样本自身的天堂之门指令由 Unicorn 按 CPU 语义执行，不成为后端独立的转换接口。

### 统一内部接口与外部调用边界

内部自有结构、地址与指针采用统一 64 位表示，32 位外部地址进入内部时直接扩展。普通读取直接使用完整指针和 memcpy，不为读取或资源归属转换位数、切换 HOST/GUEST。

| 边界 | 处理内容 |
|---|---|
| HOST 内部与系统调用 | 使用原承载 ABI 和当前代码版本；WoW64 为 x86 |
| GUEST API / handler | 按实际目标地址关联同 ABI handler 和签名，直接使用该版本的真实原型 |
| Windows、CRT、COM 参数 | 按真实外部布局转换字段；原 x86 导入地址不能作为 x64 入口执行 |
| HOST/GUEST 交接 | 在 context_transfer 内保存来源并恢复目标的实际模式、独立栈与环境 |
| 系统 CONTEXT / TEB | 按所属端实际布局处理必要字段，不把两种系统布局扩散为两套内部对象或独立 ABI 转换协议 |

统一内部指针不改变外部 SDK 原型的参数宽度。内部指针不经 uintptr_t 或外部 32 位指针截断；实际外部参数的扩展与传回只发生在该边界，不增加来源标记、窄化预检或指针副本。

### 切换完成边界

```mermaid
flowchart LR
    H["HOST x86：原调用续行与独立环境"] <-->|"context_transfer：一次保存来源并恢复目标"| G["GUEST：实际 x86/x64 现场与独立环境"]
    G --> CALL["按实际地址绑定执行目标或 handler"]
    CALL --> RET["真实调用帧正常返回或 Windows 异常流程"]
```

目标现场及线程环境安装完成、到达目标续行即完成切换。系统恢复所需的模式处理属于此次现场安装，不另暴露 to32/to64 跳转入口、远指针操作数包、业务目标、参数数组、返回槽或完成状态。函数调用帧、参数、对齐、shadow space 和返回值由恢复后的普通调用点处理，函数返回不自动切回另一端。

WoW64 HOST 只保存 x86 续行所需状态。GUEST 的逻辑 CPU 唯一归 Uc；原 Windows 现场只提供实际有效组，交接不另存完整 x64 CPU 镜像。不同系统 CONTEXT 能表达的字段不同，恢复入口必须使用真实布局；这一格式边界不扩大现场范围，也不构成第二套转换逻辑。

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

调用方在需要实际 Windows CONTEXT 的位置直接读取 `g_context_size[code64]`，取得本次真实调用帧的存储并调用 InitializeContext2；SetXStateFeaturesMask 只选择本次消费者需要的组。容量查询时的 ERROR_INSUFFICIENT_BUFFER 是系统给出大小的正常结果，其余实际系统失败在发现处记录并按原失败边界终止。不存在另一个容量 getter、存储初始化包装或跨 ABI 存储服务；系统 CONTEXT 的大小和字段在这个外部边界解释，内部仍使用统一 64 位数据。

### 现场安装与续行原语

切换只接收目标端和调用方已准备的系统 CONTEXT，其中 PC 指定续行，SP 属于目标端自己的独立栈。两端环境值由 TLS 直接持有，GUEST 按[后端 TLS 定位](thread.md#后端-tls-定位)借用同一份 HOST 后端元数据。来源现场由实际生产者提供；恢复后需要调用函数时，参数和函数调用帧由该处普通调用点准备，不由环境切换入口编排。接口及完整失败边界见 [runtime 转移入口](#转移入口)。

HOST 切出前在实际调用帧捕获续行；恢复时安装同一份现场，随后直接沿原函数流程继续。NX 使用 Windows 已捕获的现场，实际交接处在普通 C helper 覆盖寄存器前取得所需结果；不重复采集 landing，不再发布一层执行对象、端点对象或桥对象。

HOST ABI 续行按非易失寄存器、PC/SP 和浮点控制保存。基础捕获接口写入更多字段不扩大保存义务，不为普通 ABI 续行取得全量 AVX 镜像。GUEST 安装和异常现场只选择各自实际需要的支持组，不要求额外保存完整 x64 镜像。依据：[x64 调用约定](https://learn.microsoft.com/en-us/cpp/build/x64-calling-convention)、[x86 参数传递约定](https://learn.microsoft.com/en-us/cpp/cpp/argument-passing-and-naming-conventions)。

系统 CONTEXT 按目标端的真实格式消费，实际恢复入口在同一次 context_transfer 内安装目标模式及 PC/SP，不以调用者当前 ABI 重解释目标记录，也不先运行独立 ABI 转换。Windows 的 WoW64 服务工作栈及返回根仍沿原系统流程，不伪造 TEB 或物理寄存器根，见[WoW64 系统边界](../../windows.md#跨模式执行与-wow64)。恢复接口与系统布局约束依据见[实际恢复边界](../../windows.md#恢复执行的实际边界)。

### 线程环境字段

CPU 寄存器现场直接使用系统 CONTEXT；TEB 描述线程状态，两者不是同一对象。字段分别见 Microsoft [CONTEXT](https://learn.microsoft.com/en-us/windows/win32/api/winnt/ns-winnt-context) 与 [TEB](https://learn.microsoft.com/en-us/windows/win32/api/winternl/ns-winternl-teb)。不建立包裹 CONTEXT 的自有执行结构。系统 CONTEXT 没有提供的、且两端实际不同的 TEB 值，由本线程 TLS 的 HOST/GUEST 两端直接保存。


TEB32/TEB64 是本端的系统视图；按实际字段宽度访问，不扩展为两套环境。HOST/GUEST 的系统 TLS 数据块、动态 TLS/FLS 已隔离；切换使用所属端状态，不把数据块作为 CPU 现场再复制。不建立激活上下文、系统 CPU area 或整个 TEB 镜像。平台字段偏移、guard 及系统恢复约束见 [memory 真实地址访存模型](memory.md#真实地址访存模型)与 [exception 平台约束](exception.md#平台约束)。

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
| 辅助现场 | 不安装/导入 guest FP/XSTATE，不把辅助 PC 当作样本 PC，不新增线程上下文；完整边界见 [memory](memory.md#真实地址访存模型) |
| 故障记录转换 | HOST 准备实际 NtRaiseException 的 fault CONTEXT 和 EXCEPTION_RECORD，由真实调用持有 |
| Windows 投递与分派 | 经同一环境切换进入 GUEST 后，由真实调用帧向系统投递。参数布局归 [exception](exception.md#仿真指令故障向-windows-投递)；context 不另存异常存储包，也不定义专用完成协议 |

## 共源编译与共享对象

common、日志、时间、内存及各 handler 的业务实现按所属模块共用源码，分别编译所需 ABI；仅保留系统原型、布局访问及实际域切换差异。跨 ABI 的自有共享对象使用同一明确布局，地址字段固定为 64 位，计数与同步字段由实际消费者需要确定固定宽度，只有所属模块定义权威存储。x86 地址扩展后取回依赖无损往返契约，不增加来源判断、窄化校验、重复状态或备用实现。

纯格式化和策略算法使用当前执行环境中的普通调用，同一算法不因 native64 文件或入口名重复维护。Uc、私有资源和模块数据使用统一内部指针与布局，不因某份数据在 WoW64 下建立，就要求调用方为访问该对象切换位数。CONTEXT、TEB 和外部 NT 参数结构的布局差异在系统边界处理，不共享不兼容的原始 Windows 布局。

普通内部内存读取使用统一的 64 位指针和 memcpy，不经 C32 指针中转完整地址，不为一次读取选择另一套内部接口。外部对象身份比较和系统访问才按外部真实原型处理，不建立通用复制故障协议。错误值只在 HOST/GUEST 环境交接时保存和安装，不建立逐函数保护。

声明的 UC_ABI(name) 只在共源 AMD64 编译时选择内部链接符号 name_abi64，调用处和模块接口使用同一基本名称；不在每个函数中查询 CS。后端诊断直接传入静态格式串和已有标量，格式化与写入复用 trace 的共源实现，不建立错误对象或专用故障行。

common_alloc / common_free 在当前执行环境中普通调用，使用唯一私有堆，不因资源归属切换位数或 HOST/GUEST；实际调用 HeapAlloc/HeapFree 时才处理该外部入口的 ABI。共源编译不把 PE32 HeapAlloc / CRT 导入入口当作 AMD64 函数执行。内部内存读取统一使用完整 64 位指针和 memcpy，不增加按 ABI 区分的字节复制封装，不改变普通 guest 参数的异常边界。g_page_size / g_allocation_granularity 的唯一存储使用 SYSTEM_INFO 对应的 DWORD，以供两个编译版本直接读取。

## WoW64 原生 AMD64 适配契约

PE32 与其所需 AMD64 代码共同服务本线程唯一的 HOST/GUEST 配对。C32/C64 是所属环境内的函数 ABI；Windows 转换栈、CPU area 和恢复所需寄存器由该端真实系统调用根及帧持有，不再建立跨 ABI 桥状态、任务描述或目标32地址副本。

HOST 使用承载 ABI 的正常内部调用。GUEST 的 x64 handler 及其实际需要的支持代码按所属模块共源编译，绑定直接记录真实 x64 地址；内部接口不增加按位数发布地址的包装。外部原型与系统结构差异由实际调用点处理，不能把 PE32 导入地址当作 x64 入口；也不能为了复用一个 HOST 函数建立 GUEST→HOST 业务服务。跨端交接顺序见[线程上下文切换](#线程上下文切换)。现场存储和参数只借用至真实调用结束，完整 guest 地址保持 64 位；统一内部指针不能代替外部 ABI 所要求的参数表示。

首次线程接入在 VEH 外取得真正需要的 HOST 栈；切入首次 HOST 入口后取得本线程唯一 Uc 并写入 TLS，已有 Uc 的 callback 直接复用。自有资源直接由取得方接手。GUEST 原 Windows 栈仍归系统；公开停止不会释放它或迁移 Windows 在途调用。首次实际取得失败按 common 唯一诊断边界处理，不创建额外启动对象或诊断通道。

GUEST 交回所需的寄存器转换统一见 [GUEST 交回现场](#guest-交回现场)；Windows 模式转换保留其本端物理状态，不充当 Uc 逻辑寄存器副本。

进程期系统入口、CONTEXT 布局和只读平台事实由各所属模块初始化并直接借用。context 不聚合时间、字符转换、日志、业务方法和展开入口；地址共享不转移这些职责或资源所有权。

## 环境切换

按[线程上下文基础](../../architecture.md#线程上下文基础)，ABI、异常环境、栈及 TLS/FLS 属于各自 HOST/GUEST 上下文。唯一切换保存来源并恢复目标，两端可以具有不同执行模式；不能混用两端栈与环境。交接顺序和完成边界见[线程上下文切换](#线程上下文切换)。


```mermaid
flowchart LR
    H["HOST 环境"] --> HT["HOST 系统 TLS 数据块"]
    H --> HD["HOST 动态 TLS 槽"]
    H --> HF["HOST FLS"]
    G["GUEST 环境"] --> GT["GUEST 系统 TLS 数据块"]
    G --> GD["GUEST 动态 TLS 槽"]
    G --> GF["GUEST FLS"]
    H <-->|context_transfer：安装目标端环境| G
```

### 执行帧与交接状态

HOST续行和GUEST安装现场的保存范围在context_transfer声明旁定义；实际CPU及系统记录仍由各自生产者提供。API待返回记录仅关联日志，不参与环境切换；DLL启动记录归实际GUEST调用帧。


### 现场存储

| 调用状态 | HOST 续行 | GUEST 栈与 Uc |
|---|---|---|
| 本次调用在途 | 实际 HOST 帧持有续行 CONTEXT，TLS 只借用其地址；切回时恢复同一份现场 | GUEST 的在途调用留在其独立栈上，仿真仍使用同一 Uc CPU |
| 公开停止并返回 | 局部 HOST 现场失效，结束借用 | 保留实际在途帧与 CPU，不取消 callback 或发起展开 |
| 再次 emu_start | 捕获新的 HOST 续行，不引用已返回帧 | 从当前 PC、寄存器与栈继续，不恢复旧快照 |

### HOST 续行定位

本次实际 HOST 调用帧拥有续行 CONTEXT 的存储；context 模块只在 HOST 后端 TLS 保存其借用地址。该槽为 context.c 文件私有，权威实体由 HOST 编译版本唯一定义；GUEST 按[后端 TLS 定位](thread.md#后端-tls-定位)及 context 所属字段布局借用同一槽，不建立另一份现场或执行对象。

```c
/* context.c 文件私有；HOST 后端 TLS 唯一实体，地址槽固定 64 位。
 * 本次实际 HOST 帧完成续行捕获后写入，NX landing、实际交回及标准未处理回调读取。
 * NULL 表示没有可恢复的 HOST 调用帧；不取得 CONTEXT 或栈所有权。
 * CONTEXT 按该 HOST 帧的真实 ABI 解释，不能按读取者当前 ABI 重解释。
 * HOST 捕获后在进入 GUEST 前写入，NX landing/实际交回/未处理回调读取；
 * 真实 callback 复用仍存活的续行，不形成续行链。
 * 公开执行返回前置 NULL，结束对该 HOST 局部帧的借用，保留 Uc、GUEST 在途帧和 pending。
 * 再次公开执行捕获新帧并写新地址；首次尚无 HOST 帧时为 NULL。
 * 当前真实线程，无项目锁；只读写借用地址。 */
static __declspec(thread) const void * __ptr64 context_host_continuation;
```


该槽只定位真实帧，不增加 active、valid、completed 或执行期 Uc 绑定。两端环境数据仍按所属字段和线程期限保存，不因续行结束而释放；context_transfer 的参数和实际安装失败边界继续由[转移入口](#转移入口)完整定义。

### 转移入口

切换接口选择目标端，保存来源端的即时环境，并安装目标端环境和调用方已准备的系统现场。来源端就是本真实线程上的另一端；两端环境存储由 TLS 直接定位，不再传递一层来源/目标环境包。系统 CONTEXT 中的 SP 用于恢复目标端独立栈，不表示业务函数的参数栈；函数参数、对齐和返回帧由恢复后的普通调用点处理。

初次进入、NX、实际返回、辅助访存及系统未处理通知共用 context_transfer。系统格式与恢复入口的差异留在实际安装边界；目标可以与来源执行模式不同，不增加中间 GUEST32 续行、HOST64 临时帧或 ABI 返回桥。

普通数据处理不建立 GUEST→HOST 同步服务帧。资源所有者与代码 ABI 只决定数据期限和实际布局；当前 handler 直接完成所需工作，见[数据访问与执行上下文](../../architecture.md#数据访问与执行上下文)。

### 共源状态与 Windows 布局访问

| 内容 | ABI 与归属规则 |
|---|---|
| CONTEXT、TEB、系统参数、返回值 | 按实际 ABI 访问；共源代码只保留必要布局差异 |
| 目标恢复后的普通调用 | 按实际绑定及目标 ABI 传参、调用和返回，不经过独立位数转换接口，不借用已结束的帧 |
| 跨 HOST/GUEST | 唯一切换恢复目标模式、独立栈和线程环境，见[切换边界](#线程上下文切换) |


### 非 TLS 线程环境的直接保存值

以下是[线程环境字段](#线程环境字段)中有实际交接消费者的直接存储，归 context.c 的 HOST 后端 TLS。下标 0 和 1 分别表示本端的 TEB32、TEB64 系统视图；原生 x64 仅消费下标 1，不形成两套内部结构。来源端切出时通过完整 64 位指针读取相应系统字段并保存，切入时按目标真实系统字段宽度安装。配对建立取得初值，状态跨公开停止保留，随线程环境结束；地址字段只借用系统对象，不转移资源所有权。

```c
/* StackBase/Limit 为系统当前边界，DeallocationStack 仅用于该端环境安装，
 * 自有 reservation 的释放地址仍由实际取得方唯一持有。 */
static __declspec(thread) gaddr_t context_host_stack_base[2], context_guest_stack_base[2];
static __declspec(thread) gaddr_t context_host_stack_limit[2], context_guest_stack_limit[2];
static __declspec(thread) gaddr_t context_host_deallocation_stack[2], context_guest_deallocation_stack[2];
/* 实际系统字段是 ULONG；固定宽度保存其数值，不解释为地址。 */
static __declspec(thread) uint32_t context_host_guaranteed_stack[2], context_guest_guaranteed_stack[2];
static __declspec(thread) uint32_t context_host_last_error[2], context_guest_last_error[2];
static __declspec(thread) uint32_t context_host_last_status[2], context_guest_last_status[2];
/* 仅真实 x86 SEH 链；不保存或改道 x64 ExceptionList。 */
static __declspec(thread) gaddr_t context_host_exception_list, context_guest_exception_list;
/* 原系统 FLS 定位：切出保存、切入安装，不复制槽值/对象或索引分配状态。
 * FlsAlloc/GetValue/SetValue/Free 和删除 fiber、线程退出的 callback 继续由系统执行；
 * 不创建替代 fiber、不提前调用析构，不接手槽中指针所指内存。
 * 原 FLS API 错误沿原调用返回；环境资源或安装失败仍沿所属 context_transfer 边界。 */
static __declspec(thread) gaddr_t context_host_fls[2], context_guest_fls[2];
```

context_transfer 在来源端环境仍安装时写入来源端保存值，再读取目标端保存值进行安装。仿真 TEB 字段改道使用同一 GUEST 保存值，不另建字段镜像；业务函数不逐次保存恢复 LastError 或 LastStatusValue。字段访问不分配、不加锁、不运行样本，内部错误不包装为环境读取失败。

### 系统 TLS 的保存与安装

HOST/GUEST 轮流在实际 TEB 字段中安装各自的环境。静态 TLS vector、动态 TLS 内联槽及扩展槽定位分别保存，不能以一个根地址替代。Microsoft 的 [TEB 声明](https://learn.microsoft.com/en-us/windows/win32/api/winternl/ns-winternl-teb)明确列出 `PVOID TlsSlots[64]` 与独立的 `TlsExpansionSlots`；[TlsSetValue](https://learn.microsoft.com/en-us/windows/win32/api/processthreadsapi/nf-processthreadsapi-tlssetvalue)写当前线程槽值，[TlsGetValue](https://learn.microsoft.com/en-us/windows/win32/api/processthreadsapi/nf-processthreadsapi-tlsgetvalue)读取同一槽。因此轮换同一 TEB 内联字段时，两端各自的 64 个实际值都是必要环境数据，不是代码核对镜像，也不复制这些值指向的对象。

下面直接字段由 context.c 的 HOST 编译版本在本线程 HOST 后端 TLS 唯一定义；GUEST 经[后端 TLS 定位](thread.md#后端-tls-定位)和 context 字段布局借用。`teb32` / `teb64` 表示所属端真实存在的两种系统视图，不产生额外上下文；PE64 只使用 TEB64，WoW64 分别保存 TEB32 与 TEB64。内部地址和值槽固定 64 位，写入系统字段时使用该视图真实宽度，不将完整 TEB 定义用作后端保存布局。

```c
/* context.c 文件私有，以下均为 HOST 后端 TLS 权威实体。
 * 配对环境建立时取得各端初值；来源端切出时采集即时值，目标端切入时读取并安装。
 * context_transfer 与本线程 GUEST TEB 改道消费；数据跨公开停止及 Uc 关闭保留，
 * 随本线程环境回收。地址仅借用系统存储，不转移 vector、扩展表或槽内对象的所有权。
 * 字段采集/安装无项目锁、分配或独立失败结果，不增加空值兜底或可读性预检。 */
/* 切出取得本端当前系统 vector，切入恢复原表；loader 可更新表，不能保存初始化快照。
 * 仿真主 EXE 别名只借用 GUEST 数据，不把别名表安装为任一端系统原表。 */
static __declspec(thread) gaddr_t context_host_teb64_static_tls_vector;
static __declspec(thread) gaddr_t context_guest_teb64_static_tls_vector;
/* 来源端切出逐槽采集实际值，目标端切入写回，不复制值所指对象或动态索引分配状态。 */
static __declspec(thread) uint64_t context_host_teb64_tls_slots[64];
static __declspec(thread) uint64_t context_guest_teb64_tls_slots[64];
/* 切出采集本端当前扩展表定位，切入恢复；不复制、枚举或自行释放系统扩展表。 */
static __declspec(thread) gaddr_t context_host_teb64_tls_expansion_slots;
static __declspec(thread) gaddr_t context_guest_teb64_tls_expansion_slots;

#if !defined(_WIN64)
/* 仅 WoW64 承载的 TEB32 视图；不是内嵌 AMD64 编译版本的另一份权威实体。 */
static __declspec(thread) gaddr_t context_host_teb32_static_tls_vector;
static __declspec(thread) gaddr_t context_guest_teb32_static_tls_vector;
static __declspec(thread) uint64_t context_host_teb32_tls_slots[64];
static __declspec(thread) uint64_t context_guest_teb32_tls_slots[64];
static __declspec(thread) gaddr_t context_host_teb32_tls_expansion_slots;
static __declspec(thread) gaddr_t context_guest_teb32_tls_expansion_slots;
#endif
```


保存和安装沿同一次上下文交接执行：来源端环境仍安装时，采集其即时字段并写入该端唯一保存位置；随后恢复目标端对应字段，最后以目标系统 CONTEXT 安装目标端 SP/PC。从开始安装目标端 TEB 字段，到完成目标 CPU 现场安装之间，只执行[现场恢复所需指令和系统入口](thread.md#后端执行栈)，不运行普通业务函数。两端使用各自独立栈和 TLS/FLS；模式差异不改变资源归属，也不另建保存层。系统 TEB 的字段定位和宽度按[Windows 布局依据](../../windows.md#静态-tls-表与所有权)及[线程环境字段](#线程环境字段)处理；官方 TEB 页面不承诺结构跨版本稳定，不能由其声明推导所有平台的硬编码偏移。

首次 NX 的输入来自当时实际安装的 GUEST 环境。在安装 HOST 前保留 GUEST 所需当前值，VEH 外建立配对环境后由最终 HOST 权威字段接手；不把 HOST 已安装后的字段反当作 GUEST 初值。两端后端模块 TLS 的定位槽仍按 thread 契约指向同一 HOST 块，只提供后端元数据地址，不替代上述系统 TLS 保存值，也不将 HOST 系统 vector 安装到 GUEST。已有现场采集、首次接入及切换失败边界不因此新增协议。

### FLS 定位与系统生命周期

FLS 属于所属 HOST/GUEST 的线程环境，保持两端既定隔离。环境交接负责保存来源端当前必要定位并安装目标端定位；值的存取、索引及回调生命周期沿系统原流程，不复制 FLS 槽指向对象、不建立 FLS 对象表或析构列表，也不通过创建 Fiber 替代上下文切换。

Microsoft 的 [FlsAlloc](https://learn.microsoft.com/en-us/windows/win32/api/fibersapi/nf-fibersapi-flsalloc)、[FlsSetValue](https://learn.microsoft.com/en-us/windows/win32/api/fibersapi/nf-fibersapi-flssetvalue)和 [FlsGetValue](https://learn.microsoft.com/en-us/windows/win32/api/fibersapi/nf-fibersapi-flsgetvalue)定义系统索引与当前 fiber 槽值；无 fiber 切换时，FLS 服务于当前线程，见 [Fibers](https://learn.microsoft.com/en-us/windows/win32/procthread/fibers)。这些 API 的公开原型不定义可直接安装的 TEB FLS 根字段或内部表布局，不能用它们推导一个固定 `FlsData` 偏移或自有 FLS 数组。


FLS callback 与索引释放规则见 [FLS callback](https://learn.microsoft.com/en-us/windows/win32/api/winnt/nc-winnt-pfls_callback_function) 和 [FlsFree](https://learn.microsoft.com/en-us/windows/win32/api/fibersapi/nf-fibersapi-flsfree)。

GUEST 仿真访问所用的状态、别名表准备及回收集中在[线程 TLS 寻址](thread.md#静态-tls-寻址状态)，同属 runtime；该机制使用上层直接交付的主 EXE 索引地址。系统环境切换只保存和安装两端自己的系统 TLS 字段，不调用 loader，也不将仿真别名表当作系统原表。

### 栈视图

| 来源 / 动作 | 栈视图要求 |
|---|---|
| 自有栈初始边界 | 来自实际分配结果；分配归取得方 |
| 栈增长 | Windows 处理；切出采集即时 StackLimit，切入安装，不用初始快照覆盖 |
| 脚本明确修改 guest 栈 | 按实际使用的栈更新对应端视图；不改写其它 ABI 的转换工作栈 |
| 现场安装 | SP 与目标端栈视图对应；保存边界不转移 reservation 所有权 |
| 禁止补救 | 不追加保证空间、不预探测、不跨端补栈；guard/SO 见 [exception](exception.md#栈增长与栈溢出) |

## CPU 现场与平台初态

对应目标源码：`src/backend/runtime/context/context_state.c`。公共声明归 runtime.h，runtime 内部共享声明归 runtime_int.h；完整类型与接口在本节随职责定义，文件私有声明随实际执行流程说明。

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
void runtime_x86_platform(runtime_x86_platform_t * __ptr64 out);
```

### 平台初态采集

runtime_x86_platform_t 的完整定义见[本页的 CPU 现场与平台类型](#cpu-现场与平台类型)。本入口属于 runtime 的现场机制：读取当前线程实际 Windows 平台初态，填写调用方对象后返回；与 Windows CONTEXT 字段转换由同一 context_state.c 实现，不单设仅转发该入口的源文件。

**目标声明与实现：** `src/backend/runtime/runtime.h`、`src/backend/runtime/context/context_state.c`。

### CONTEXT 访问

WoW64 的初始 CPU 环境由当前真实线程提供：TEB32、TEB64、用户段选择子、段限长与访问属性进入一次性的 `runtime_x86_platform_t`，由 Unicorn 的首次 CPU 初始化消费。平台值不构成第二份执行现场。x86 承载程序中的原生身份采集入口只读取当前原生 TEB 与选择子，返回原调用帧；不调用样本，不改变系统模块。

Uc CPU 是公开寄存器、hook 修改、线程 Get/Set 及实际执行的唯一权威来源。Windows CONTEXT 用于实际安装、HOST 续行和线程 handler 的临时转换。NX 在原系统记录借用期内，将 HOST 实际需要的有效组读入[单次输入槽](#nx-输入的保存与移交)；HOST 恢复后按原有效组事实合入 Uc，导入结束即结束该次输入的有效期，不保存另一份长期 CPU 或原异常记录指针。线程 Set 在本次 handler 内将请求组写入目标 Uc，不保留已发布副本或待应用状态；完整时序见[线程控制](handler/thread.md#控制流操作时序)。

```mermaid
flowchart LR
    cpu[当前 Uc CPU / 公开寄存器 / hook] --> export[导出到本次调用帧 guest_context]
    nx[Windows 本次 NX 原始 CONTEXT] --> replace[在借用期内按有效组取得输入，再依本章规则合并]
    replace --> cpu
    cpu --> local[Get/Set 调用栈临时 CONTEXT]
    set[线程 Set 的所选组] --> local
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

来源现场由实际生产者提供。NX 在原 Windows CONTEXT 借用期内按有效组写入已有 `runtime_cpu_state_t` 输入槽及来源组事实，恢复 HOST 后才合入 Uc；其它实际交接位置仍在本次真实调用帧取得必要结果。完整槽声明、首次移交及有效期归 [NX 输入的保存与移交](#nx-输入的保存与移交)，不新增返回包装、隐藏组参数包或长期 CPU 镜像。

完整 CPU 定义的注释区分 Windows CONTEXT 提供的值与此前实际交接位置已取得的逻辑 guest 值。WoW64 转换过程临时使用的物理寄存器不是逻辑 guest 寄存器来源，不能用来填补 CONTEXT32 未表示的组。`runtime_cpu_state_t` 能表达完整受支持状态，不表示每个生产位置都应采集全部字段；本节不增加额外采集、参数包或来源状态。

```mermaid
flowchart LR
    N["Windows NX 已捕获 CONTEXT"] --> SAVE["原记录借用期内保存实际有效 CPU 组<br/>context_nx_cpu / flags / XSTATE mask"]
    SAVE --> SWITCH["context_transfer：GUEST → HOST<br/>恢复原 HOST 续行"]
    R["GUEST 实际交接位置<br/>取得必要寄存器与 FP/XSTATE"] --> SWITCH
    SWITCH --> CONVERT["HOST：按原有效组消费本次输入<br/>与同一 Uc 的已有 CPU 合并"]
    CONVERT --> U["HOST：合入本线程唯一 Uc<br/>沿真实调用分支继续"]
```


### 转换与复制

CPU 与系统格式的转换规则在完整 CPU 类型的注释中定义。系统组复制使用 [CopyContext](https://learn.microsoft.com/en-us/windows/win32/api/winbase/nf-winbase-copycontext)，不改变 Unicorn 的原有指令能力。


### x87 系统格式转换接口

以下声明归 runtime.h，算法唯一实现在 context_state.c。context 的现场导入导出及 thread handler 的实际 Get/Set 共用同一算法，不能按调用方复制实现。FXSAVE 的压缩 tag、逻辑 ST 寄存器与系统 FNSAVE 表示不同；这是 Uc CPU 与外部系统格式之间的实际语义转换，不能以普通字节复制或 Windows CopyContext 替代。

```c
/* 当前实际调用帧，HOST/GUEST 均可；无项目锁、无分配、无阻塞，非 VEH。
 * 输入为调用方已有 FXSAVE 的 512 字节；输出使用真实 x86 FLOATING_SAVE_AREA 布局。
 * 完整转换 x87 tag、80 位寄存器、控制/状态和 FIP/FDP；不运行 Uc 或样本。
 * 输入输出仅借用至返回，不切 ABI 或 HOST/GUEST，不产生额外失败结果。 */
void context_fx_to_fnsave(const uint8_t * __ptr64 fx,
    FLOATING_SAVE_AREA * __ptr64 floating);
/* 相同线程、锁和借用约束；把 x86 浮点请求合入调用方已有 FXSAVE。
 * 只更新 x87 对应字段，保留未请求的 SSE/AVX；输出仍由本次调用帧持有。 */
void context_fnsave_to_fx(uint8_t * __ptr64 fx,
    const FLOATING_SAVE_AREA * __ptr64 floating);
```

## NX 交接

对应目标源码：`src/backend/runtime/context/context_veh.c`。公共声明归 runtime.h，runtime 内部共享声明归 runtime_int.h；完整类型与接口在本节随职责定义，文件私有声明随实际执行流程说明。


```c
/* context_veh.c 文件私有；Windows 的实际 VEH 回调，本线程、实际系统 ABI。
 * info 及其记录为本次系统回调借用，不接手系统存储所有权。
 * 仅消费下图的我方 NX：保存实际输入并改写到 VEH 外落点，
 * 不分配、不持项目锁、不运行 Uc，不认领其它辅助访问异常。
 * 登记路径与此回调分开：各实际ABI持有本ABI的Windows登记，叶锁只保护登记元数据；
 * Add/Remove实际失败须先释放叶锁，再记录后端错误并终止。
 * 非我方 NX 返回 EXCEPTION_CONTINUE_SEARCH；已完成输入保存及落点改写时
 * 返回 EXCEPTION_CONTINUE_EXECUTION，由 Windows 安装改写后的实际现场。 */
static LONG CALLBACK context_veh(EXCEPTION_POINTERS *info);
```

### NX 输入的保存与移交

VEH 在改写系统安装记录的 PC、SP 或标志前，按原 Windows CONTEXT 的有效组取得 HOST 随后实际导入所需的值。输入存储复用 `runtime_cpu_state_t`，只在这次交回中有效，不是第二份逻辑 CPU；完整 CPU 权威仍是 Uc。原 `ContextFlags` 与 XSTATE 有效 mask 是原输入的组选择事实，不表示执行阶段或完成状态。

```c
/* context_veh.c 的模块 TLS 布局，承载版本唯一定义。
 * 配对环境建立后，这三个槽由 HOST 后端模块 TLS 权威持有；
 * GUEST 经 runtime_thread_tls() 和相同字段布局直接写入，不运行 Uc。
 * 首次 NX 尚未建立配对定位时，临时使用当前已加载后端模块 TLS 的同布局槽，
 * VEH外仍在GUEST建立首次资源，再把必要输入移交HOST槽；原系统TLS块不转移。
 * VEH按来源有效组填值，原CS/段已在CPU表示中，不另存ABI状态。
 * 已配对的GUEST直接写HOST权威槽，不能在VEH调用非VEH的uc_win_x86_state_get/set。
 * 首次NX直接用Windows已建立的当前模块TLS，不调用尚未建立的runtime_thread_tls。
 * VEH返回后不再借用原EXCEPTION_POINTERS/CONTEXT；landing只消费已保存值。
 * HOST合入同一Uc时仅替换来源有效组：首次未表示组沿CPU初态，已有Uc则保留已有组。
 * 导入后本次输入结束，不留系统记录指针或另设active/completed标志。 */
static __declspec(thread) runtime_cpu_state_t context_nx_cpu;
/* VEH 读取原系统 ContextFlags，HOST 导入仅消费确实由来源提供的组。 */
static __declspec(thread) DWORD context_nx_flags;
/* VEH 从原系统现场取得受支持 XSTATE 的实际有效 mask；HOST 合并 fx/ymmh 时消费。 */
static __declspec(thread) uint64_t context_nx_xstate;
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
    FRAME --> FIRST["恢复首次 HOST 现场并进入入口<br/>必要输入移交 HOST 权威槽"]
    TRANSFER --> IMPORT["HOST：实际现场导入同一 Uc<br/>继续仿真 callback / 样本代码"]
    FIRST --> IMPORT
```

| 位置 | 允许动作 / 边界 |
|---|---|
| VEH | 只保存本次现场并改写恢复落点；不分配、不持项目锁、不运行 Uc、不分派业务 |
| landing | 消费已保存来源输入；已有 HOST 续行时由 context_transfer 直接安装其现场及独立环境，不先改变 GUEST ABI。无 HOST 帧时建立本次真实帧；唯一 Uc 槽为空才按[首次线程接入图](thread.md#首次线程接入与资源回收)取得资源，已有 Uc 则复用；不重新捕获 landing 自身现场 |
| guest 自改系统模块 / 权限 | Windows 与 guest 处理；后端不恢复字节或保护 |

### VEH 链维护

登记与回调的锁边界在上方完整回调声明中区分；真实登记失败的记录与终止见 [common](../L1-common/trace.md#致命终止)。

## GUEST 辅助访问

对应目标实现：[src/backend/runtime/context/context_probe.c](../../../src/backend/runtime/context/context_probe.c)。本文件选择实际整数访问指令，正常结果交原调用方；异常交 Windows，不建立辅助故障协议。本页只承载 guest 指令所需真实访存，不提供通用读取服务。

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
void runtime_memory_read(uint64_t address, unsigned size, uint64_t * __ptr64 value);
/* value 按本次 size 写入完整地址；不额外等待样本同步，不捕获并改写原生异常。 */
void runtime_memory_write(uint64_t address, unsigned size, uint64_t value);
/* write 选择单字节读或写权限实际访问；无返回数据，不改保护，真实异常交 Windows，可进入样本处理流程。 */
void runtime_probe(gaddr_t address, bool write);
```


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

### 辅助访问职责与消费者

公共声明归 runtime.h，内部协作归 runtime_int.h；文件私有声明留在本实现文件。公共与层内共享类型、接口的完整定义及使用约束均在本页维护，私有定义随实际流程说明。

### 辅助指令输入与接口


普通值的直接访存统一使用完整 64 位地址，不因 PE32 或地址高位强制走 GUEST 慢路径。GUEST 慢访问只为 guard、不可访问页、TEB 环境视图及当前指令所需真实处理器行为服务；PageDesc/SMC 沿原 UC 地址与流程，不建立另一份内存映像。后端元数据、导出解析及日志读取使用直接 64 位指针和 memcpy，不调用本页接口。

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
static const uint8_t * __ptr64 native_value_instruction(unsigned size, bool write);
static void native_value_access(uint64_t address, unsigned size, bool write, uint64_t * __ptr64 value);
```
#### 实际访问指令入口

这些地址只供按本次 ABI、宽度选择实际整数指令，不用于 VEH 认领异常。参数与结果沿实际 ABI 和调用帧交付，正常返回后使用同一环境切换恢复 HOST。


辅助访问只取得当前指令所需的 SP、flags 和实际执行模式，分别写入该真实调用帧的标量输出；完整采集接口见[执行集成的辅助输入](execute.md#辅助访问的cpu输入读取)。不建立专用 CPU 参数对象，不扩大到完整 CPU 快照。

## PE32 内的原生代码承载

对应目标源码：`src/backend/runtime/context/context_carrier.c`。公共声明归 runtime.h，runtime 内部共享声明归 runtime_int.h；完整类型与接口在本节随职责定义，文件私有声明随实际执行流程说明。


PE32 构建将自有原生 C 与汇编单独编译为 AMD64 COFF，再交给原 PE32 链接目标。构建转换只改变 COFF 容器的机器标记、外部 C 符号装饰、节名与对应重定位类型；机器指令和真实展开数据保持 AMD64 语义。原生代码通过 RIP 相对引用访问自身数据与入口，所需系统入口由 context_init 以 loader 交付的原生 ntdll 基址解析，不在源文件中建立需要绝对 64 位重定位的静态指针。

承载范围是实际 x64 handler、GUEST 现场交接及它们需要的支持代码，不把 HOST 后端整体转换为 x64。x64 handler 的真实代码地址直接进入所属静态登记数组，按实际 x64 目标建立绑定；既有 x86 数组及目标地址保持原状，见 [登记装配](handler/api_exports.md#既有登记数组装配)。PE32 内包含 AMD64 代码只解决代码和展开信息的存放，不构成通用跨位数函数调用接口，不保存 HOST64 返回帧、目标32地址、参数数组或返回槽。

`REL32` 与其带尾部字节数的变体映射为 I386 的 PC 相对重定位，尾部字节数合入原有加数；`ADDR32NB` 保持相对当前映像的 RVA，`ADDR32` 保持本 PE32 映像内的完整地址。构建转换不将 `ADDR64` 截断为 32 位。实际编译产物出现当前承载格式不能表达的重定位时，构建操作按未实现的重定位类型失败，不生成可被误用的对象。

AMD64 `.text` / `.xdata` / `.pdata` 分别并入 `.hgtext` / `.hgxda$M` / `.hgpda$M`。PE32 runtime 以 `.hgpda$A` 与 `.hgpda$Z` 的 DWORD 标记取得中间真实函数表，在执行任何原生入口前将其交给原生 `RtlAddFunctionTable`；基址为承载 PE32 模块的实际基址。

函数表与代码均随同一后端映像存活，不能只嵌入代码而丢掉展开数据。[Windows 函数表职责](https://learn.microsoft.com/en-us/windows/win32/api/winnt/nf-winnt-rtladdfunctiontable)。

原生 C 编译显式启用完整展开表，并关闭函数分节；每个对象中的代码与函数表保持编译器的地址顺序。MASM 的 `.text$mn` 同样归入 `.hgtext`，与按同一对象顺序连接的 `.hgpda$M` 对应。

两种真实 ABI 的 VEH 登记与链首维护共用算法，各自持有 Windows 链句柄和叶锁。注册、链首维护和普通异常分派在当前所属端执行；实际 Add/Remove 失败释放叶锁后经后端诊断日志记录并终止。归属和同步规则见 [NX 交接](#nx-交接)。

实际调用返回及系统未处理异常通知只使用同一环境切换，见 [runtime](execute.md#真实调用返回与异常)。
