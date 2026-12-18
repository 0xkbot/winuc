# context/context.c：线程环境与现场机制

对应目标源码：`src/backend/runtime/context/context.c`。公共声明归 runtime.h，runtime 内部共享声明归 runtime_int.h；完整类型与接口在本页随职责定义，文件私有声明随实际执行流程说明。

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
 * 可同步进入系统布局和入口准备流程，不交付业务对象；状态由 context 唯一持有。
 * trace 已建立，实际失败在发现处经后端诊断日志记录并终止。 */
void context_init(void);
```


<a id="现场范围"></a>

```c
/* 当前真实线程；无项目锁，非 VEH。to_guest=true 进入 GUEST，false 进入 HOST。
 * HOST 续行来自实际 HOST 帧，只恢复 ABI 非易失寄存器、PC/SP 和浮点控制。
 * GUEST 安装现场从唯一 Uc 导出，包含实际需要的整数、段、x87/SSE/AVX 组；
 * NX 原输入在临时落点改写前保存，TF 随 GUEST 恢复，Dr0–Dr7 只留虚拟 CPU。
 * 两端栈、TLS/FLS、LastError/LastStatusValue 与实际 x86 SEH 链分别保存安装；
 * 不保存 PEB、激活上下文或 CRT errno 镜像，Windows 转换工作栈沿本端真实帧。
 * API pending 只关联日志，不参与切换；DLL 启动 CONTEXT 由本次 GUEST 启动帧持有。
 * next 是目标实际 ABI 的系统 CONTEXT，调用方持有，借用至安装消费完成。
 * 来源现场由其实际生产者保存，本函数只采集来源 TEB 字段、安装目标 TEB 字段及 next。
 * 调用入口与 next 目标续行位数相同；需要改变位数时在所属线程上下文内单独完成。
 * 不分配资源，不访问 Uc，不解释业务参数，不调用业务函数。
 * 安装成功不沿本次 C 调用返回；安装实际返回时恢复来源环境，按 common 致命边界终止。 */
__declspec(noreturn) void context_transfer(bool to_guest, const struct _CONTEXT * __ptr64 next);
```

## 位数切换与线程上下文切换

本模块遵循[线程上下文基础](../../../architecture.md#线程上下文基础)：HOST 与 GUEST 是同一真实线程上两套独立的真实线程上下文，ABI、异常环境、栈及 TLS/FLS 都属于所属端的线程上下文环境。文中的 x86/AMD64 位数切换就是所属端内部的 ABI 调用惯例切换；HOST/GUEST 切换只能在相同 ABI 状态下进行。C32/C64 表示所属端使用的 x86/Windows AMD64 ABI，不表示额外的线程上下文。

### 统一内部接口与外部调用边界

WoW64 下后端内部所有自有结构统一采用 64 位版本和对齐，内部地址、指针、长度与偏移使用同一 64 位表示；32 位地址进入内部时直接扩展。普通内存读取一律使用完整 64 位指针和 memcpy，不因 ABI 或线程环境选择另一读取路径。WoW64 x86 与 x64 调用惯例的变化由所属端内部的 ABI 切换完成；切换后继续在原 HOST 或 GUEST 中正常执行。同一 ABI 状态下，模块之间的调用、指针及数据访问保持一致，不按每个被调函数重新选择 ABI 或转换内部参数。

| 边界 | 处理内容 |
|---|---|
| 内部模块调用和自有对象访问 | 使用统一 64 位结构和指针，普通内存读取直接 memcpy；初始化和运行期相同，不为 Uc、私有堆或某个模块增加按位数区分的访问接口 |
| WoW64 x86 ↔ x64 ABI | 在同一 HOST 或 GUEST 内改变 ABI 并到达新 ABI 续行，始终使用本端的栈和线程环境；不接收业务函数及其参数包 |
| 调用外部 Windows、CRT 或 COM 函数 | 调用点按外部真实原型转换参数、指针和系统结构，结果进入内部时统一为内部表示；不得调用另一执行环境的导入入口 |
| 系统 CONTEXT 与 TEB | 在系统布局边界取得或安装实际字段，内部使用同一 CPU 表示和同一 HOST/GUEST 交接；系统的两种布局不扩散为两套模块间调用协议 |

内部指针宽度统一由内部声明和布局保证，不能经 `uintptr_t` 或外部 32 位指针类型截断。外部 32 位指针的扩展和按外部原型传回只发生在相应边界；不为此增加来源标记、窄化预检或内部指针副本。

| 动作 | 允许的边界 | 职责 |
|---|---|---|
| ABI 切换（位数切换） | HOST32 ↔ HOST64，或 GUEST32 ↔ GUEST64 | 到达新 ABI 的正常续行，保持所属线程上下文及其栈归属；随后按新 ABI 普通调用 |
| 线程上下文切换 | HOST32 ↔ GUEST32，或 HOST64 ↔ GUEST64 | 相同 ABI 状态下保存来源端环境，恢复目标端现场、独立栈及异常环境；不负责整理函数调用帧 |
| 同时需要切换位数和上下文 | 将两项动作分别在上述边界完成 | 不提供 HOST32 ↔ GUEST64 或 HOST64 ↔ GUEST32 的合并交接 |

以 x86 HOST 与 x64 GUEST 的往返为例：

```mermaid
flowchart LR
    H32["HOST32"] <-->|"只切线程上下文，保持 x86"| G32["GUEST32"]
    G32 <-->|"只切位数，保持 GUEST 上下文"| G64["GUEST64"]
```

x64 GUEST 返回 x86 HOST 时，先在 GUEST 上下文内切回 x86 ABI，仍使用 GUEST 栈和环境，再完成 GUEST32 → HOST32，恢复 HOST 独立栈和环境。HOST 若需要执行 x64 本地操作，在 HOST 上下文内单独完成 ABI 切换。切换前所需的样本现场仍由 Windows 本次现场或实际交接位置生产，先于 ABI 切换及普通 helper 对寄存器的覆盖；返回 HOST 后按[交回现场](context_state.md#guest-交回现场)合入同一 Uc。

位数切换不得包住跨 HOST/GUEST 的往返，不保存用于跨端恢复的 ABI 桥、额外 HOST64 续行或目标32地址副本；环境切换也不负责完成另一种位数的调用与返回。两项动作分别沿所属端的实际调用帧完成，不以合并流程为由增加执行对象、阶段状态或公共返回协议。首次接入、NX、普通返回及同步 HOST 动作均遵守这一边界；样本内的混合模式执行和 Windows 自身的模式转换仍沿其原流程，不因本规则裁剪。

### 位数切换的完成边界

一次 x86 → x64 或 x64 → x86 ABI 切换在到达目标 ABI 的续行时已经完成。随后按当前 ABI 继续正常控制流，所需函数再按其真实原型调用；目标函数返回后仍在当前 ABI 继续。切回原 ABI 是后续独立的本端切换，不由函数返回隐式触发，也不要求与前一次切换组成函数级往返。

```mermaid
flowchart LR
    A["本端 x86 正常控制流"] --> B["切换到 x64"]
    B --> C["本端 x64 续行：切换已完成"]
    C --> D["按 x64 ABI 普通调用目标函数"]
    D --> E["函数返回：继续本端 x64 控制流"]
    E --> F["后续流程需要时独立切换到 x86"]
    F --> G["本端 x86 续行：切换已完成"]
```


两种方向使用相同的完成定义，不划分“调用后回切”和“目标不返回”两套位数切换接口。位数切换不接管目标函数的正常返回、异常、阻塞、callback 或资源期限；这些行为仍沿切换后所在上下文的真实调用帧处理。

ABI 切换不附带目标栈参数、备用栈或 HOST/GUEST 换栈协议。实际转移指令使用的临时栈项按该指令处理；切换完成后的对齐、参数区和返回帧由普通调用点处理。两者都不能改变所属 HOST/GUEST 的栈归属，也不要求 SP 在所有实际指令中逐位不变。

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

切换只接收目标端和调用方已准备的系统 CONTEXT，其中 PC 指定续行，SP 属于目标端自己的独立栈。两端环境值由 TLS 直接持有，GUEST 按[后端 TLS 定位](../thread.md#后端-tls-定位)借用同一份 HOST 后端元数据。来源现场由实际生产者提供；恢复后需要调用函数时，参数和函数调用帧由该处普通调用点准备，不由环境切换入口编排。接口及完整失败边界见 [runtime 转移入口](#转移入口)。

HOST 切出前在实际调用帧捕获续行；恢复时安装同一份现场，随后直接沿原函数流程继续。NX 使用 Windows 已捕获的现场，实际交接处在普通 C helper 覆盖寄存器前取得所需结果；不重复采集 landing，不再发布一层执行对象、端点对象或桥对象。

HOST ABI 续行按非易失寄存器、PC/SP 和浮点控制保存。基础捕获接口写入更多字段不扩大保存义务，不为普通 ABI 续行取得全量 AVX 镜像。GUEST 安装和异常现场仍包含实际功能所需的完整支持组。依据：[x64 调用约定](https://learn.microsoft.com/en-us/cpp/build/x64-calling-convention)、[x86 参数传递约定](https://learn.microsoft.com/en-us/cpp/cpp/argument-passing-and-naming-conventions)。

不同 ABI 使用相应系统 CONTEXT 格式与安装入口；每次 HOST/GUEST 切换保持入口与目标续行的 ABI 状态相同，ABI 变化在所属线程上下文内完成，见[切换边界](#位数切换与线程上下文切换)。实际经过 Windows WoW64 服务转换的返回，沿原系统转换根恢复，不能把该系统现场强制改造成另一 ABI 的现场或伪造 TEB、物理寄存器根。系统服务转换所用工作栈归原 Windows 流程，不作为本端 ABI 切换必须换栈的依据，见[WoW64 系统边界](../../../windows.md#跨模式执行与-wow64)。

### 线程环境字段

CPU 寄存器现场直接使用系统 CONTEXT；TEB 描述线程状态，两者不是同一对象。字段分别见 Microsoft [CONTEXT](https://learn.microsoft.com/en-us/windows/win32/api/winnt/ns-winnt-context) 与 [TEB](https://learn.microsoft.com/en-us/windows/win32/api/winternl/ns-winternl-teb)。不建立包裹 CONTEXT 的自有执行结构。系统 CONTEXT 没有提供的、且两端实际不同的 TEB 值，由本线程 TLS 的 HOST/GUEST 两端直接保存。


TEB32/TEB64 是本端的系统视图；按实际字段宽度访问，不扩展为两套环境。HOST/GUEST 的系统 TLS 数据块、动态 TLS/FLS 已隔离；切换使用所属端状态，不把数据块作为 CPU 现场再复制。不建立激活上下文、系统 CPU area 或整个 TEB 镜像。平台字段偏移、guard 及系统恢复约束见 [memory 真实地址访存模型](../memory/uc_memory.md#真实地址访存模型)与 [exception 平台约束](../exception.md#平台约束)。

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
    G->>G: 需要时在 GUEST 内切换到 HOST 续行的位数
    G->>S: 目标 HOST，此前捕获的 HOST CONTEXT
    S->>T: 保存 GUEST 即时 TEB 字段，安装 HOST 字段
    S->>H: 系统恢复此前 HOST 续行
    H->>H: 捕获点之后直接继续，消费实际 CPU / 函数结果
```

图中的每次环境切换都在相同 ABI 下进行，并安装目标端自己的 SP 和环境。系统 CONTEXT 中的 PC 指定恢复位置；恢复后如需调用函数，实参、对齐、shadow space 及返回帧由该处普通调用点处理。这些函数 ABI 要求不是 context_transfer 的参数或职责。所需 ABI 切换留在所属端内，真实交回时恢复原 HOST 帧已捕获的续行；切换不读取业务函数包，不区分异常、辅助访存或日志业务，也不持有通用函数结果。

### 辅助访存与故障投递

| 动作 | 所在环境、输入与完成边界 |
|---|---|
| 辅助访存 | GUEST 执行所需整数指令；参数为实际地址、操作数、SP、flags、ABI；正常结果由原调用消费，原生异常交系统 |
| 辅助现场 | 不安装/导入 guest FP/XSTATE，不把辅助 PC 当作样本 PC，不新增线程上下文；完整边界见 [memory](../memory/uc_memory.md#真实地址访存模型) |
| 故障记录转换 | HOST 准备实际 NtRaiseException 的 fault CONTEXT 和 EXCEPTION_RECORD，由真实调用持有 |
| Windows 投递与分派 | 经同一环境切换进入 GUEST 后，由真实调用帧向系统投递。参数布局归 [exception](../exception.md#仿真指令故障向-windows-投递)；context 不另存异常存储包，也不定义专用完成协议 |

## 共源编译与共享对象

common、日志、时间、内存及各 handler 的业务实现按所属模块共用源码，分别编译所需 ABI；仅保留系统原型、布局访问及实际域切换差异。跨 ABI 的自有共享对象使用同一明确布局，地址字段固定为 64 位，计数与同步字段由实际消费者需要确定固定宽度，只有所属模块定义权威存储。x86 地址扩展后取回依赖无损往返契约，不增加来源判断、窄化校验、重复状态或备用实现。

纯格式化和策略算法使用当前执行环境中的普通调用，同一算法不因 native64 文件或入口名重复维护。Uc、私有资源和模块数据使用统一内部指针与布局，不因某份数据在 WoW64 下建立，就要求调用方为访问该对象切换位数。CONTEXT、TEB 和外部 NT 参数结构的布局差异在系统边界处理，不共享不兼容的原始 Windows 布局。

普通内部内存读取使用统一的 64 位指针和 memcpy，不经 C32 指针中转完整地址，不为一次读取选择另一套内部接口。外部对象身份比较和系统访问才按外部真实原型处理，不建立通用复制故障协议。错误值只在 HOST/GUEST 环境交接时保存和安装，不建立逐函数保护。

声明的 UC_ABI(name) 只在共源 AMD64 编译时选择内部链接符号 name_abi64，调用处和模块接口使用同一基本名称；不在每个函数中查询 CS。后端诊断直接传入静态格式串和已有标量，格式化与写入复用 trace 的共源实现，不建立错误对象或专用故障行。

common_alloc / common_free 在当前执行环境中普通调用，使用唯一私有堆，不因资源归属切换位数或 HOST/GUEST；实际调用 HeapAlloc/HeapFree 时才处理该外部入口的 ABI。共源编译不把 PE32 HeapAlloc / CRT 导入入口当作 AMD64 函数执行。内部内存读取统一使用完整 64 位指针和 memcpy，不增加按 ABI 区分的字节复制封装，不改变普通 guest 参数的异常边界。g_page_size / g_allocation_granularity 的唯一存储使用 SYSTEM_INFO 对应的 DWORD，以供两个编译版本直接读取。

## WoW64 原生 AMD64 适配契约

PE32 与其所需 AMD64 代码共同服务本线程唯一的 HOST/GUEST 配对。C32/C64 是所属环境内的函数 ABI；Windows 转换栈、CPU area 和恢复所需寄存器由该端真实系统调用根及帧持有，不再建立跨 ABI 桥状态、任务描述或目标32地址副本。

需要执行另一位数的函数时，在同一 HOST 或 GUEST 线程上下文内先完成位数切换，再使用目标 ABI 普通传参、调用与返回；位数切换的完成不依赖函数执行结果，函数返回也不自动回切。需要另一环境时，在相同位数下使用同一环境切换，不以跨端 ABI 桥恢复另一端的续行，完整顺序见[位数切换与线程上下文切换](#位数切换与线程上下文切换)。同步调用的现场存储和参数只活到本次真实调用结束，不借用已返回的调用帧；完整 guest 地址仍按 64 位保存，不能因 C32 指针格式而截断。

首次线程接入在 VEH 外取得真正需要的 HOST 栈；切入首次 HOST 入口后取得本线程唯一 Uc 并写入 TLS，已有 Uc 的 callback 直接复用。自有资源直接由取得方接手。GUEST 原 Windows 栈仍归系统；公开停止不会释放它或迁移 Windows 在途调用。首次实际取得失败按 common 唯一诊断边界处理，不创建额外启动对象或诊断通道。

GUEST 交回所需的寄存器转换统一见 [GUEST 交回现场](context_state.md#guest-交回现场)；Windows 模式转换保留其本端物理状态，不充当 Uc 逻辑寄存器副本。

进程期系统入口、CONTEXT 布局和只读平台事实由各所属模块初始化并直接借用。context 不聚合时间、字符转换、日志、业务方法和展开入口；地址共享不转移这些职责或资源所有权。

## 环境切换

按[线程上下文基础](../../../architecture.md#线程上下文基础)，ABI、异常环境、栈及 TLS/FLS 都属于所属 HOST/GUEST 线程上下文。HOST/GUEST 切换只在相同 ABI 状态下保存来源端、恢复目标端；两端各自的栈与线程环境不能混用。WoW64 x86↔x64 ABI 切换只在所属端内部进行，不承担函数调用帧整理或另一端栈的安装。两项动作的职责、允许边界及 x64 GUEST 返回 x86 HOST 的顺序统一见[ABI 与线程上下文切换](#位数切换与线程上下文切换)。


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

本次实际 HOST 调用帧拥有续行 CONTEXT 的存储；context 模块只在 HOST 后端 TLS 保存其借用地址。该槽为 context.c 文件私有，权威实体由 HOST 编译版本唯一定义；GUEST 按[后端 TLS 定位](../thread.md#后端-tls-定位)及 context 所属字段布局借用同一槽，不建立另一份现场或执行对象。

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

两种 ABI 使用各自系统布局和安装入口；每次仅交接相同位数的两端续行，初次进入、NX、实际返回、辅助访存及业务调用共用该操作。不得先恢复另一端的临时 x64 续行，再通过 ABI 返回完成进入 x86 HOST 的交接。

普通数据处理不建立 GUEST→HOST 同步服务帧。资源所有者与代码 ABI 只决定数据期限和实际布局；当前 handler 直接完成所需工作，见[数据访问与执行上下文](../../../architecture.md#数据访问与执行上下文)。

### 共源状态与 Windows 布局访问

| 内容 | ABI 与归属规则 |
|---|---|
| CONTEXT、TEB、系统参数、返回值 | 按实际 ABI 访问；共源代码只保留必要布局差异 |
| 位数切换后普通调用 | 先在本端到达新位数续行，再按真实 ABI 调用；函数返回仍在当前位数，回切是后续独立动作，不借用已结束帧或转交执行对象 |
| 跨 HOST/GUEST | 相同位数下使用环境切换；位数切换独立留在所属端，见[切换边界](#位数切换与线程上下文切换) |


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

下面直接字段由 context.c 的 HOST 编译版本在本线程 HOST 后端 TLS 唯一定义；GUEST 经[后端 TLS 定位](../thread.md#后端-tls-定位)和 context 字段布局借用。`teb32` / `teb64` 表示所属端真实存在的两种系统视图，不产生额外上下文；PE64 只使用 TEB64，WoW64 分别保存 TEB32 与 TEB64。内部地址和值槽固定 64 位，写入系统字段时使用该视图真实宽度，不将完整 TEB 定义用作后端保存布局。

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


保存和安装沿同一次上下文交接执行：来源端环境仍安装时，采集其即时字段并写入该端唯一保存位置；随后恢复目标端对应字段，最后以目标系统 CONTEXT 安装目标端 SP/PC。从开始安装目标端 TEB 字段，到完成目标 CPU 现场安装之间，只执行[现场恢复所需指令和系统入口](../thread.md#后端执行栈)，不运行普通业务函数。两端使用各自独立栈和 TLS/FLS；同端 ABI 切换不把这些值归入另一端，也不另建保存层。系统 TEB 的字段定位和宽度按[Windows 布局依据](../../../windows.md#静态-tls-表与所有权)及[线程环境字段](#线程环境字段)处理；官方 TEB 页面不承诺结构跨版本稳定，不能由其声明推导所有平台的硬编码偏移。

首次 NX 的输入来自当时实际安装的 GUEST 环境。在安装 HOST 前保留 GUEST 所需当前值，VEH 外建立配对环境后由最终 HOST 权威字段接手；不把 HOST 已安装后的字段反当作 GUEST 初值。两端后端模块 TLS 的定位槽仍按 thread 契约指向同一 HOST 块，只提供后端元数据地址，不替代上述系统 TLS 保存值，也不将 HOST 系统 vector 安装到 GUEST。已有现场采集、首次接入及切换失败边界不因此新增协议。

### FLS 定位与系统生命周期

FLS 属于所属 HOST/GUEST 的线程环境，保持两端既定隔离。环境交接负责保存来源端当前必要定位并安装目标端定位；值的存取、索引及回调生命周期沿系统原流程，不复制 FLS 槽指向对象、不建立 FLS 对象表或析构列表，也不通过创建 Fiber 替代上下文切换。

Microsoft 的 [FlsAlloc](https://learn.microsoft.com/en-us/windows/win32/api/fibersapi/nf-fibersapi-flsalloc)、[FlsSetValue](https://learn.microsoft.com/en-us/windows/win32/api/fibersapi/nf-fibersapi-flssetvalue)和 [FlsGetValue](https://learn.microsoft.com/en-us/windows/win32/api/fibersapi/nf-fibersapi-flsgetvalue)定义系统索引与当前 fiber 槽值；无 fiber 切换时，FLS 服务于当前线程，见 [Fibers](https://learn.microsoft.com/en-us/windows/win32/procthread/fibers)。这些 API 的公开原型不定义可直接安装的 TEB FLS 根字段或内部表布局，不能用它们推导一个固定 `FlsData` 偏移或自有 FLS 数组。


FLS callback 与索引释放规则见 [FLS callback](https://learn.microsoft.com/en-us/windows/win32/api/winnt/nc-winnt-pfls_callback_function) 和 [FlsFree](https://learn.microsoft.com/en-us/windows/win32/api/fibersapi/nf-fibersapi-flsfree)。

GUEST 仿真访问所用的状态、别名表准备及回收集中在[线程 TLS 寻址](../thread.md#静态-tls-寻址状态)，同属 runtime；该机制使用上层直接交付的主 EXE 索引地址。系统环境切换只保存和安装两端自己的系统 TLS 字段，不调用 loader，也不将仿真别名表当作系统原表。

### 栈视图

| 来源 / 动作 | 栈视图要求 |
|---|---|
| 自有栈初始边界 | 来自实际分配结果；分配归取得方 |
| 栈增长 | Windows 处理；切出采集即时 StackLimit，切入安装，不用初始快照覆盖 |
| 脚本明确修改 guest 栈 | 按实际使用的栈更新对应端视图；不改写其它 ABI 的转换工作栈 |
| 现场安装 | SP 与目标端栈视图对应；保存边界不转移 reservation 所有权 |
| 禁止补救 | 不追加保证空间、不预探测、不跨端补栈；guard/SO 见 [exception](../exception.md#栈增长与栈溢出) |

