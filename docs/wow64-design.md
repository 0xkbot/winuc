# WoW64 跨模式执行：结构、接口与协作草案

本文用于人工审阅本次 WoW64 扩展，尚未成为已实施契约。本次只修改设计文档；通过审阅后，再将具体变更纳入所属模块契约并实施代码。

本方案以三条边界组织：同一 Uc 持有 GUEST 逻辑 CPU；HOST/GUEST 交接按目标位数选择系统调用路径，保存和恢复各自线程上下文；实际调用方与选定入口的 ABI 不一致时才适配函数交接。HOST 续行恢复属于上下文切换，不属于 ABI 转换。对象布局和高地址寻址分别沿实际访问链处理，不能用其中一项代替另外几项。

现有架构和模块文档用于定位已有功能、调用链、资源所有者及失败边界。其中“PE32 只执行 x86”“同一 Uc 模式固定”等范围由本次目标扩展，不能据此拒绝本任务。本文不重复设计 HOST/GUEST 线程上下文，其结构、存储和生命周期仍归 context、thread、exception。

## 1. 目标和执行模型

PE32 Python、Unicorn 和普通后端代码继续以 x86 HOST 执行。同一 Uc 的 GUEST 从 x86 创建，沿当前 CS 描述符及架构状态执行 x86 或 AMD64 指令；停止、继续和公开 context 保存恢复始终消费同一个逻辑 CPU。独立编译的 AMD64 OBJ 承载必要的原生代码，原生 x64 后端继续复用共用实现。

| 要素 | 决定的事情 | 权威来源 |
|---|---|---|
| HOST/GUEST 归属 | 当前推进谁的续行、独立栈和线程环境 | 既有 context 交接流程 |
| 真实 CPU 模式 | 当前机器码的译码、寄存器及实际寻址能力 | 真实 CS 描述符和架构状态 |
| GUEST 逻辑模式 | Unicorn 如何解释样本当前指令 | 同一 Uc 的 CS 描述符和架构状态 |
| 调用 ABI | 实参、返回值、寄存器和调用帧的交付方式 | 实际调用方、目标入口及其原型 |
| 对象布局 | 指针宽度、字段偏移和对齐 | 对象实际承载 ABI |

HOST 仿真 AMD64 指令时，硬件仍执行 x86 Unicorn；GUEST 的逻辑模式不是 HOST 调用方的 ABI。HOST 调用 AMD64 helper 仍属于 HOST，GUEST 自身远转移仍属于 GUEST。两者都不因改变代码模式而产生 HOST/GUEST 交接。

x86 和 AMD64 延续当前端的 CPU 现场。远转移按处理器指令语义改变 CS、PC 等状态，不自动打包寄存器、转换函数参数或保存另一模式的环境。完整 GPR、XMM/YMM 高寄存器及 x87 状态保留在同一 Uc 中，不增加第二套逻辑 CPU。

WoW64 下保留全部 x86 监控；AMD64 只接入现有 NT 函数的 handler、签名和日志，覆盖普通 NT 函数入口及直接 syscall。不将其他 64 位 DLL 的加载、装卸通知或导出监控纳入本方案，也不据此承诺其装载和执行行为。原生 x64 后端继续保留原有完整能力，不受这一 WoW64 范围限制。没有 handler、没有签名或索引未命中均不阻止原调用沿既有执行路径继续，签名只服务观察和格式化。

## 2. 哪些边界需要 ABI 适配

只有实际调用双方 ABI 不一致时才适配；一致时直接调用。判断跟随真实调用点，不能只看函数名称、HOST/GUEST 归属、目标位数、对象所有者或地址是否超过 4 GB。

| 实际场景 | 处理方式 |
|---|---|
| x86 HOST 调用 x86 后端函数或 x86 API | 直接使用原 x86 ABI |
| x86 HOST 调用 AMD64 helper | 在该调用边界适配参数、调用帧及返回值 |
| AMD64 helper 调用 AMD64 系统 API 或其他 AMD64 helper | 直接使用 AMD64 ABI，不绕回 PE32 入口 |
| AMD64 GUEST 调用 NT handler，handler 调用同 ABI 的原 NT 函数 | 保持原生调用链 |
| 系统 AMD64 异常分派调用 AMD64 VEH | 按系统交付的原型直接进入 |
| 原生 syscall 执行 | 消费原系统调用 ABI；只有转入不同 ABI 的 handler 时才适配对应差异 |
| GUEST 自身 x86/AMD64 远转移 | 执行样本原指令及其已有约定，不自动转换参数 |
| HOST/GUEST 交接 | 按目标位数选择 x86/x64 系统调用路径，恢复目标现场和续行，不转换两端函数的业务参数 |

固定汇编入口服务具体原型，只处理这次调用实际不同的参数位置、栈对齐、shadow space、寄存器使用及返回值。普通 ABI 要求的寄存器保留属于真实调用帧，不扩大为线程上下文保存；不增加通用函数调用包、备用栈或自动回切协议。

参数声明区分对象地址和地址数值：PE32 对象指针按真实 32 位地址传入 AMD64；`gaddr_t` 地址值保留完整 64 位。句柄按具体 Windows 接口解释，伪句柄保留其约定值；不能把所有 32 位参数统一按无符号地址扩展。返回值也按真实原型交付，例如 NTSTATUS 保留系统状态，不能通过通用窄化规则处理。

需要判断 GUEST 当前模式时，查询同一 Uc，不保存持久模式副本：

```c
/* HOST 普通帧，只查询同一逻辑 CPU；不运行 Uc 或 hook，
 * 不改变 HOST/GUEST 归属。 */
bool uc_win_x86_is_amd64(uc_engine *uc);
```

ABI 适配本身不导出 Uc、不捕获或安装 CONTEXT。HOST/GUEST 实际交接的位置和完整时序见 [context](modules/L2-runtime/context.md#线程上下文切换)。

## 3. 数据归属、TLS 与共享对象

WoW64 使用自己的线程私有结构，内嵌于 PE32 后端 TLS；不复刻 CPU 寄存器结构或 HOST/GUEST 线程环境，也不共用原生 x64 后端的 TLS 对象。实际 AMD64 异常输入需要在原系统现场失效前保留，这份存储服务 HOST/GUEST 交接，不是每次 ABI 适配的快照。

```c
/* runtime/wow64/wow64.h；PE32 thread.c 的唯一 TLS 内嵌成员。
 * 内容由 AMD64 实现按 SDK CONTEXT 和扩展现场布局读写。
 * 仅供本次 GUEST 安装、NX/未处理异常交回和随后导入同一 Uc。 */
typedef struct DECLSPEC_ALIGN(64) wow64_thread {
    BYTE guest_context[0x640];
} wow64_thread_t;
```

`runtime_host_tls_t` 新增内嵌字段 `wow64_thread_t wow64`，完整 TLS 定义仍归 [thread](modules/L2-runtime/thread.md)。Windows 随 PE32 后端模块 TLS 建立和回收其存储，停止、继续及 Uc 关闭不另行释放该内嵌字段。x64 OBJ 通过 PE32 TLS 定位和实际字段偏移取得同一地址，不再定义一份原生 TLS。

这里的 `0x640` 沿本任务限定的 legacy/AVX 系统表示，容纳 AMD64 CONTEXT、扩展描述、对齐、XSAVE header 和 YMM 上半部；它只因实际现场生产和消费而存在，不是 ABI 转换所需大小，也不承诺其他 XSTATE 组件。原生生产者在使用前填写真实系统描述、有效组及 mask，不将 TLS 初始零字节直接提交 NtContinue。HOST 系统槽继续由 context 独立持有，不放入该 WoW64 结构。

| 数据 | 所有者及使用方式 |
|---|---|
| GUEST 寄存器、段状态和当前逻辑模式 | 同一 Uc 持有；公开接口、监控及实际现场转换按需读取 |
| HOST/GUEST 线程上下文与 HOST 系统槽 | 既有 context/exception/thread 所有者管理，保持独立 HOST 续行 |
| WoW64 AMD64 GUEST 系统现场 | PE32 TLS 内嵌的 `wow64_thread_t`，由实际原生生产者填写，HOST 导入同一 Uc 后结束本次有效期 |
| 后端 TLS、线程记录、唯一 Uc 引用 | PE32 thread 唯一定义；保留原配对和回收责任 |
| x86 模块索引、AMD64 NT 索引及签名 | PE32 HOST 的 API 所有者维护；AMD64 只登记 NT 入口及服务号 |
| call 记录 | 原 HOST call 唯一栈；只保存日志需要的名称、实参值和返回边界 |
| region 表及读者计数 | 原 PE32 region 所有者维护，AMD64 读侧借用同一份 |
| 系统 TEB、TLS/FLS 根、WoW64 CPU area 和转换帧 | Windows/Wine 继续管理 |

x64 OBJ 需要访问 PE32 元数据时，使用对象实际字段宽度及偏移。PE32 TLS 模块索引、外层记录指针和 TLS 表项继续按 PE32 布局读取，不能重编译整份结构后按 x64 指针布局解引用。低地址 PE32 对象在 AMD64 中可被寻址，不意味着其指针字段变成 8 字节。

固定入口优先传入本次具体操作所需的实参；确需取得线程身份时，通过既有 TLS 定位。Uc、线程记录、call、region 和策略状态都不因代码由 AMD64 编译而复制。R12–R15 属于 GUEST 可使用的寄存器，不能作为跨 GUEST 执行后仍成立的后端定位。

TEB32/TEB64 是同一真实线程的系统视图，不分别对应 HOST/GUEST。ABI 适配不复制栈边界、错误值、SEH 链或 TLS/FLS；实际原生续行需要的环境安装归 context 所属主题，不在本方案预设字段或另建环境副本。

## 4. AMD64 OBJ、SDK 接口和构建

### 4.1 直接复用现有 x64 实现

以现有 x64 后端的 context、异常、访存和 NT handler 实现为基础，沿原模块修改后独立编译 AMD64 OBJ。原函数继续完成原来的工作，不再增加一组 `context_native_*` 转发函数或统一原生调用层；实际跨 ABI 的入口和共享数据访问仍须给出明确接口。

共用部分修改 PE32 承载所需的符号连接、共享对象的真实字段访问，以及调用双方 ABI 不一致的具体调用点；接口边界见第 10 节。AMD64 内部调用和系统调用 AMD64 异常处理器时直接使用原 ABI。确有 x86 调用者的操作才增加固定汇编适配，适配不另存线程上下文。

原 x64 实现直接使用 SDK CONTEXT 和异常类型，保留原返回值及实际失败处理边界。PE32 只传递明确的存储地址或定位必要代码符号，不声明 AMD64 系统字段镜像。复用代码不等于可以直接按 x64 布局读取 PE32 TLS、Uc 或线程记录。

### 4.2 承载、重定位和展开

现有 x64 模块保留原职责及调用关系，按上述实际差异修改后为 WoW64 编译 AMD64 OBJ；原生 x64 仍沿原构建编译。PE32 普通对象及其所有者继续按原构建 ABI 编译。

COFF 承载转换处理实际节、符号、重定位及 `.pdata/.xdata` 引用，仅修改 Machine 字段不能完成连接。函数表 RVA 按实际原生代码基址解释，原生展开信息在代码进入前登记；代码和展开信息的使用期覆盖所有实际消费者。不能把所有原生入口都当作无调用帧的 leaf 函数。

NT 函数从系统已有原生 ntdll 定位；AMD64 未处理异常注册等后端支持操作使用原 x64 实现对应的 64 位系统入口，不能调用 PE32 IAT 中同名 x86 地址。必要系统支持接口与样本 DLL 监控分别处理，不建立通用 64 位 DLL 装卸管理、NT 入口表或可传任意目标的调用器。实际入口定位、服务编号解析及函数表登记失败，沿原初始化边界处理。

### 4.3 Windows 代码可借鉴的边界

依据 Microsoft `wow64cpu.dll 10.0.22621.2506` 的既有观察，平台和版本见 [Windows 机制总览](windows.md#平台与版本依据)。下列 RVA 只定位该版本，不作为可调用公共 ABI：

| 系统代码 | 可借鉴的责任边界 |
|---|---|
| `+0x7000 → +0x7009` | 远转移进入 AMD64，本身不要求应用准备完整 CPU 保存包 |
| `+0x1650` 原生执行帧与 `+0x1779` 服务准备 | 真实调用帧维护服务所需状态；系统私有栈交换不能推导成每次模式转移都要另存线程环境 |
| `+0x1687–+0x16BB`、`+0x16BE–+0x1777` | 普通服务返回和 reset 恢复有不同消费者，不复制其私有快慢恢复器 |
| `BTCpuResetToConsistentState +0x1D90` | 原故障现场与改写后的交接现场分开消费，不能将后者当作原 GUEST |

这条 Windows WoW64 异常路径使用自己的线程专有保存区，由系统 TLS 定位。Microsoft 的 [WOW64_CONTEXT 说明](https://learn.microsoft.com/en-us/windows/win32/api/winnt/ns-winnt-wow64_context) 明确记录：Vista 至 Windows 8.1 等所列版本的 TLS 槽 1 持有结构指针，结构内偏移 4 是 WOW64_CONTEXT，并注明后续版本可能变化。它描述系统拥有的 x86 保存区，不是应用可借用的通用原生 CONTEXT 存储。

对本稿核对的 Windows 11 模块，`BTCpuResetToConsistentState` 的实际读写为：

1. 从系统传入的原生 CONTEXT 读取 `SegCs`；该版本只有 `0x23` 来源进入 x86 转换分支，其他来源直接返回。不能把这个版本的选择子值硬编码为项目的模式判据。
2. 经 `gs:[0x30]` 取得原生 TEB，从其 `+0x1488` 读取系统 TLS 槽中的 CPU area 指针，再由 `RtlWow64GetCpuAreaInfo` 取得该保存区的实际字段位置。
3. 调用 `RtlpWow64CtxFromAmd64` 将有效 x86 现场写入保存区，再改写供系统继续分派使用的原生工作现场。后续 filter 和系统展开沿原调用帧进入 x86 分派，完整机制见 [WoW64 异常往返](windows/wow64.md#硬件异常的原生准备与展开)。

这说明可以借鉴“独立线程结构、TLS 定位、来源有效期内保存、由后续实际消费者读取”的做法。Windows 保存区由系统管理；项目的 `wow64_thread_t` 则内嵌在本项目 PE32 TLS 中，两者不共享槽、偏移或对象。Windows 此处分支保存 x86 转换输入，也不能证明项目 AMD64 输入应采用同样布局或固定容量；第 3 节存储服务的是我方真实 AMD64 GUEST 交回。

固定修补 Wine 的对应代码也按来源模式区分：`BTCpuResetToConsistentState` 对原生 AMD64 来源直接返回，对 x86 来源转换并更新 CPU area；`Wow64PrepareForException` 另按其真实原生工作栈流程处理分派数据。这里以项目实际源码及补丁为依据，不将 Wine 的实现细节当作 Windows 私有布局证明。

系统工作栈、CPU area、私有寄存器约定及返回帧属于系统流程。WinUc 保持真实调用、callback、异常搜索与展开，不照搬这些私有状态。固定 Wine 从项目补丁及实际构建入口分析，不以其他版本的上游实现替代依据。

## 5. AMD64 NT handler、签名与统一日志

### 5.1 只登记原生 NT 函数

x86 沿用现有完整模块和 API 登记。AMD64 只从系统已有原生 ntdll 取得现有监控范围内的 NT 函数地址及实际服务号，建立对应地址索引和 syscall 索引。普通 NT 调用与直接 syscall 复用同一 NT handler 主体及对应签名；不遍历其他 64 位 DLL，不登记装卸通知或通用模块表。

PE32 HOST 持有 AMD64 NT 元数据。现有 x64 登记逻辑按这一范围适配，原生地址继续以完整数值保存；普通 C 指针仍为 PE32。仅保留实际 NT 查询和原函数定位需要的字段：

```c
/* PE32 持有的 AMD64 NT 项。
 * 普通项 target 为原生函数地址，syscall 项为完整 uint32_t 服务号；0 号有效。
 * 两类项由登记类别区分，名称及签名借用后端进程期元数据。 */
typedef struct wow64_api_export {
    const char *name;
    gaddr_t target;
    gaddr_t hook;
    const api_signature_t *signature;
} wow64_api_export_t;

/* 普通 NT 定义和 syscall 定义分别登记，指向各自查询项。
 * 原函数地址始终从普通定义的 function->target 取得。 */
typedef struct wow64_api_export_define {
    const char *name;
    gaddr_t hook;
    const api_signature_t *signature;
    wow64_api_export_t *function;
} wow64_api_export_define_t;
```

这些是必要的 PE32 索引对象，不是 AMD64 DLL 管理对象。NT 导出别名和同一 API 的 handler 共用规则沿原 [API](modules/L2-runtime/api.md) 及 [handler](modules/L2-runtime/handler/handler.md#定位) 处理。构建连接的 AMD64 hook 地址写入完整地址字段，不经 PE32 普通函数指针调用。

HOST 初始化及查询接口使用 PE32 ABI：

```c
/* HOST 初始化，非 VEH、无项目锁；仅初始化已有原生 ntdll 的 NT 监控项。
 * 复用现有 x64 NT 登记逻辑，实际入口读取失败沿原初始化边界处理。
 * 索引和定义随后端存活，不登记其他 AMD64 DLL 的装卸。 */
void wow64_api_init(void);

/* HOST、非 VEH；返回上述 NT 元数据的进程期借用。
 * 未命中只表示不在该 NT 监控索引内，不限制原执行。 */
const wow64_api_export_t *wow64_api_match(gaddr_t target);
const wow64_api_export_t *wow64_api_match_syscall(uint32_t number);

/* 初始化帧读取实际 AMD64 NT 服务入口编号，不执行或改写目标。
 * 实际解析失败沿原失败边界，不推测相邻服务或版本。 */
uint32_t wow64_syscall_number(gaddr_t target);
```

删除原草案的通用 AMD64 模块记录、模块注册/注销接口及其通知链要求。这里只需定位系统已有原生 ntdll 并绑定所需 NT 入口，不把未知的其他 64 位 DLL 装载行为扩成项目管理职责。

### 5.2 目标签名和签名图布局

x86 保留现有完整签名范围；WoW64 的 AMD64 部分只复用 NT 函数的 SDK/Clang 目标原型、对象布局及 ABI 位置。两种签名图均作为 PE32 HOST 的只读元数据编译；AMD64 NT 图描述 8 字节目标指针和对应字段偏移，其内部节点链接仍为 PE32 指针。

现有 `api_signature_t` 及签名图类型沿 [API](modules/L2-runtime/api.md) 定义使用，不新增同义结构。不能将 x64 OBJ 内按 8 字节指针编译的图当作 PE32 图读取。原生 x64 后端继续按自身承载 ABI 编译 AMD64 目标签名。

签名只用于读取和格式化实际值，不组织执行参数，不决定能否执行。没有签名时保留既定名称日志，有 handler 时仍执行既定干预；未覆盖 syscall 不新增日志。AMD64 NT handler 沿用现有 x64 版本编译为 AMD64 代码；不将其他 DLL 的 handler 或签名纳入 WoW64 适配。

### 5.3 直接读取同一 Uc，共用 call 栈

当前 [call 接口](modules/L2-runtime/api.md#调用准备与日志)借用 runtime 已有的 CPU 传输值，返回观察不另行采集现场。以下为本方案拟议的 HOST 接口，改为直接读取同一 Uc 的必要寄存器和参数：

```c
/* HOST、非 VEH、无项目锁，输入借用至返回；私有分配和日志可阻塞。
 * function 为 AMD64 NT 查询结果；有 hook 时在同一 Uc 设置实际目标 PC。
 * stack/syscall/return_pc 只供日志取值及返回观察，不构造执行参数。
 * 不运行样本、不安装系统现场，不因签名缺席而取消执行。 */
void wow64_call_prepare(call_state_t *state, uc_engine *uc,
    const wow64_api_export_t *function, gaddr_t stack,
    bool syscall, gaddr_t return_pc);

/* 同样在 HOST 调用；从同一 Uc 读取返回 PC 及签名需要的实际结果。
 * 按保存记录观察两种 ABI 的真实返回，未匹配时保留在途记录。 */
void call_return(call_state_t *state, uc_engine *uc);
```

`wow64_call_prepare` 处理 AMD64 NT 函数项，与既有 call 主线共用名称复制、实参保存和格式化算法，不复制状态或业务 handler。既有 `call_return` 的第二参数仍为 `const runtime_cpu_state_t *`；本方案将其改为 `uc_engine *`，作为两种模式共同的返回观察入口，不另设 WoW64 转发函数。该变更须连同全部调用方及内部取值接口纳入 API 契约，不在当前接口上叠加另一份返回现场。两种模式、普通调用与 syscall 都使用原 call 栈，其完整布局保留为：

```c
typedef struct call_pending {
    char *name;
    const api_signature_t *signature;
    uint8_t *arguments;
    gaddr_t return_pc;
    gaddr_t result_address;
} call_pending_t;

typedef struct call_state {
    call_pending_t *pending;
    uint64_t pending_count;
    uint64_t pending_capacity;
} call_state_t;
```

call 持有名称、原始实参值及指针地址，不在入口解引用指针目标；实际返回时统一格式化参数和结果，void 返回同样记录。签名图借用进程期只读元数据；记录自有存储由 call 在消费或 Uc 关闭时释放。

日志按记录中的目标签名解释返回值，不能仅凭返回点当前模式重解释已有记录。停止、执行返回、callback、展开及未处理异常通知不自动表示调用完成，不清除在途日志。`return_pc` 只服务日志匹配，不控制栈恢复或执行续行。

### 5.4 复用现有 x64 NT handler

直接采用现有 x64 NT handler，修改它实际依赖的入口绑定和 PE32 共享数据访问。普通 NT 函数和 syscall 继续进入同一业务主体，原 NT 函数调用保持原生 ABI；不另写一套业务 handler 或通用参数调用器。

原函数仍从普通定义的函数项取得。AMD64 代码读取 PE32 定义及索引时，按对象实际字段偏移、4 字节指针字段和完整地址字段访问；复用原定位逻辑处理这些差异，不再新增专门读取一个字段的公共函数。

仅梳理这些 NT handler 实际依赖的线程、Uc、region、缓存、日志和策略状态，沿原所有者访问，不复制状态或扩大成全部 x64 handler 的移植工程。WMI、DXGI 及其他 DLL 的 AMD64 handler 不属于 WoW64 本次范围；原 x86 和原生 x64 后端的能力继续保留。

## 6. syscall 的识别、干预与实际执行

syscall 处理读取同一 Uc 当前 CS 的描述符状态，选择 x86 或 AMD64 的服务号索引，再以完整 EAX 查询。服务号数值不编码后端可通用使用的 ABI 标志，同值编号不能跨索引解释。两个索引分别从本进程实际 x86/AMD64 ntdll 的 NT 服务入口解析，不硬编码、不按导出序号、地址排序或相邻入口推算。

普通 x86 NT API 继续沿系统 WoW64 参数转换。样本自行进入 AMD64 后直接 syscall，系统按原生 ABI 解释其服务号、寄存器、SP 和所指对象；后端不自动把 x86 服务号或对象转成 AMD64 形式，也不为参数增加权限或格式预查。

AMD64 syscall 的首四参数来自 R10、RDX、R8、R9，后续参数从原 RSP+0x28 开始；普通 AMD64 函数入口第一参数来自 RCX。日志按实际入口取值；转入不同 ABI 的 handler 时，只在已有具体入口适配差异，进入同一业务主体。签名不参与构造执行参数。

有 handler 时执行原有模拟、重定向或结果改写；无 handler 时保留原服务号和参数交系统。无签名、索引未命中均不能拒绝、跳过或默认成无参调用。普通函数与 syscall 共用 call 记录和实际 GUEST 调用链，不增加固定 gate、专用执行返回队列或按 SP 选择续行的协议。

无 handler 的 syscall 就是正常执行，与 x86 或 AMD64 位数无关，复用现有实际执行路径；位数差异只在实际 ABI 不一致的函数交接处适配，不增加无 handler 专用执行协议。系统实际返回后仍属于 GUEST；到达既有交回边界时，由 context 恢复原 HOST 续行。该恢复属于 HOST/GUEST 上下文切换，与函数 ABI 转换无关。

## 7. 高地址访存与公开 UC 内存

### 7.1 固定操作入口

以下是 PE32 调用方使用的具体入口，在 ABI 不一致处连接原生实现；AMD64 调用方直接使用相同 ABI 的实现，不绕回 PE32。地址及长度保留完整数值，输出对象由实际调用帧持有。

```c
/* HOST 系统区间查询，非 VEH、无项目锁；输出直接使用 SDK 类型。
 * 返回连续同属性系统区间的原查询结果和状态，由既有内存接口边界消费。 */
NTSTATUS wow64_query_memory(gaddr_t address,
    MEMORY_BASIC_INFORMATION64 *information);

/* HOST 已按既有访问语义确定的普通可访问内容，执行实际 memcpy。
 * bytes 为 PE32 调用帧可访问的缓冲；内部取址错误不返回默认内容。
 * 不能以此替代 GUEST 的 guard/NOACCESS 访问或公开 UC 的错误处理。 */
void wow64_memory_read(gaddr_t address, void *bytes, uint64_t size);
void wow64_memory_write(gaddr_t address, const void *bytes, uint64_t size);

/* HOST Windows VM 操作，非 VEH、无项目锁。
 * base/size 是本次系统调用的完整输入输出，不是 PE32 指针槽镜像。
 * 返回原状态；实际完成后的 region、归属与缓存发布由 memory 处理。 */
NTSTATUS wow64_allocate_memory(gaddr_t *base, uint64_t *size,
    DWORD allocation_type, DWORD protection);
NTSTATUS wow64_protect_memory(gaddr_t *base, uint64_t *size,
    DWORD protection, DWORD *old_protection);
NTSTATUS wow64_free_memory(gaddr_t *base, uint64_t *size, DWORD free_type);
NTSTATUS wow64_flush_instruction_cache(gaddr_t base, uint64_t size);

/* memory 既有值类型，compare/value 为输入，observed 为实际旧值。
 * 16 字节消费 lo/hi，小宽度消费相应低位，不持有目标地址。 */
typedef struct runtime_atomic_value {
    uint64_t lo;
    uint64_t hi;
} runtime_atomic_value_t;

/* HOST 普通直接 CAS 的实际 ABI 入口，非 VEH、无项目锁。
 * size 为 1/2/4/8/16，页面访问条件沿既有 TLB 语义，不另作预查。
 * compare/value/observed 仅本次借用；处理器决定提交及 observed。
 * 本入口不运行 Uc、不切换 HOST/GUEST。 */
void wow64_atomic_cmpxchg(gaddr_t address, unsigned size,
    const runtime_atomic_value_t *compare, const runtime_atomic_value_t *value,
    runtime_atomic_value_t *observed);
```

普通 HOST 高地址读取只需要实际寻址能力及必要 ABI 适配。GUEST 实际访问需要哪个环境及何时交接，由既有 [access](modules/L2-runtime/memory/access.md) 和 [atomic](modules/L2-runtime/memory/atomic.md) 契约决定；沿原 runtime 入口实施，不增加一套 WoW64 的 GUEST 访问转发接口。进入 AMD64 GUEST 后，实际访存和 CAS 直接调用同 ABI 的原生实现，不绕回上述 PE32 入口。

### 7.2 调用链的完成与错误边界

高地址查询接入 [uc_memory 的区间访问视图](modules/L2-runtime/memory/uc_memory.md#区间访问视图)：`runtime_memory_query` 取得连续同属性系统区间，与 `region_access_segment` 的 managed/current_x 范围及 TEB/KUSER 改道边界取交集，按值交付 `runtime_memory_view_t`。高地址入口提供实际系统查询结果，组合与分类仍由原 memory 所有者完成，不另建 WoW64 区间缓存。TLB 按页安装，`CPUIOTLBEntry.win_size/win_fetch` 只交付本次填充结果；地址和连续长度均保留完整数值。

| 消费者 | 必须保留的行为 |
|---|---|
| 高地址取指和代码读取 | 查询、复制、PC 和译码地址均不截断 |
| 软件 TLB 与 JIT 寻址 | 按连续区间消费、按页安装；HOST 指针不能表示的地址进入实际原生路径，不构造截断后的 addend |
| 指令读写及向量访问 | 同语义跨页保留原地址和宽度，遇不同语义才分段；保留原 hook 范围及部分完成语义，内部片段不重复通知 |
| 原子 RMW | 保持完整 CAS 和实际提交结果，16 字节不拆成低宽度非原子操作 |
| `uc_mem_*` / `uc_vmem_*` | 保留权限、错误结果、已完成前缀及保护恢复语义 |
| 映射、改权、解除映射和关闭 | 在 Windows 实际完成后由原 memory 所有者发布 region 和缓存变化 |
| 日志读取 AMD64 指针目标 | 按目标签名布局及完整地址读取，不先转为 PE32 uintptr_t |
| TEB32/TEB64 仿真访问 | 按实际视图及字段宽度改道，不把同名字段混为同一对象 |

UC 判定的仿真故障先交原 hook；实际 GUEST 访问的 guard、NOACCESS、栈增长及异常继续由 Windows/Wine 处理。公开 UC 内存接口仍在其原结果边界处理，不以 void memcpy 入口吞掉失败；不截获 GUEST 原生异常后改写、重放同一次访问。具体职责见 [memory](modules/L2-runtime/memory/memory.md)。

同一次访问只合并 rw、fetch、redirect 相同的连续区间，具体消费见 [access 的同属性跨页访问](modules/L2-runtime/memory/access.md#同属性跨页访问)。hook 或 GUEST 往返后结束旧视图有效期；实际访问正常完成直接交付结果，后续访问或 hook 重试重新取得当前区间。代码页成员、SMC 与 watchpoint 保持页级消费，停止后不触碰下一指令；内存变更仍由实际完成点发布失效并在所属 HOST 同步，见 [cache 的页面与执行边界](modules/L2-runtime/memory/cache.md#页面与执行边界)。

静态 TLS 样本寻址表保持样本 PE32 的实际索引和 4 字节表项，只供原仿真 TEB 寻址改道。进入 AMD64 不另建样本表、不安装到 TEB64，也不替换系统 TLS 根。

## 8. region 的 AMD64 读侧

当前 [region 契约](modules/L2-runtime/memory/region.md#受管范围类型)将表类型、根、读者计数、回收链及叶锁留在 region.c 文件私有范围，其他模块通过协作入口按值查询。本方案为 AMD64 VEH 增加同一不可变表的原生读者，只放开读取根及登记读者所需的定位符号；叶锁与回收链继续私有，所有者仍为 PE32 region.c。以下为拟议的 PE32 布局及共享声明，须同步纳入 region 与 [runtime 源码声明归属](modules/L2-runtime/runtime.md#源码声明归属)，不表示当前已存在这些外部符号：

```c
typedef struct region_info {
    gaddr_t base;
    uint64_t size;
    bool current_x;
    bool allocation_x;
    bool host_x;
} region_info_t;

typedef struct region_table {
    uint64_t count;
    struct region_table *retired_next;
    region_info_t blocks[];
} region_table_t;

/* 唯一对象由 PE32 region.c 定义；仅放开实际原生读者需要的定位符号。 */
extern _Atomic(region_table_t *) region_current_table;
extern _Atomic(uint64_t) region_readers;
```

这些声明归 PE32 所有者，AMD64 单元连接同名字节标号，使用 PE32 生成的字段偏移和宽度读取根与块，不按自身结构布局解引用。读取以顺序一致的原子操作先登记读者，再加载根和不可变块，按值复制查询结果后结束借用；原子宽度及顺序与原写者一致，表借用不跨 UC 执行、guest 回调或 HOST/GUEST 切换。

VEH 不等待写者、不取得叶锁、不分配或复制 region 表。PE32 写者仍在读者归零后回收旧表，不增加第二套计数、快照或 ready 状态。所有者、发布和回收见 [region](modules/L2-runtime/memory/region.md)。

## 9. Unicorn 动态模式及公开接口

现有 [context CPU 传输类型](modules/L2-runtime/context.md#cpu-现场与平台类型)已容纳完整16项整数/向量寄存器；[有效组合并规则](modules/L2-runtime/context.md#现场导出导入与-host-续行捕获)保留 x86 系统输入未表示的高位状态。本方案复用这些类型及规则，动态模式、公开寄存器访问与原生续行仍需分别接通，不能由传输容量推定执行链已成立。

Unicorn 改动沿实际消费者展开，不能仅扩大某个传输结构或改写初始 `uc->mode`：

1. 创建同一逻辑 CPU 执行两种用户模式所需的架构初态和可用描述符，初始 CS 保持 x86。
2. 远转移、CS 写入及实际现场导入更新段缓存和执行标志；译码、取指和指令语义使用当前模式。
3. 逐处区分 `uc->mode` 的创建配置用途与当前模式用途，不用全局改写配置代替架构状态。
4. 公开寄存器接口访问完整 GPR、XMM/YMM 高寄存器、x87 及实际段状态，不因 UC_MODE_32 初态裁掉高寄存器。
5. `emu_start` 的 begin/until、退出地址及 PC 读写保持接口所需完整宽度，并按当前执行语义消费。
6. Unicorn 自身 context 保存恢复包含同一 CPU 的完整寄存器、模式相关状态及其拥有的描述符存储，恢复后沿该现场继续；不依赖已失效的临时对象指针。
7. x86 系统输入仅合入其实际有效字段，缺席高位状态保留 Uc 原值，不能从系统转换后的临时硬件寄存器补造。

`run` 参数准备使用实际目标 ABI；装载与执行分开，构造不提前调用映像入口、初始 TLS callback 或 DllMain。Python 始终操作同一 Uc，不增加会话、RPC 或另一套执行控制模型。

## 10. 现有 x64 异常实现的完整调用边界

### 10.1 范围与复用点

WoW64 的 AMD64 API 监控只覆盖 NT 函数；AMD64 异常仍需复用现有 x64 实现，包括 NX 交回、仿真故障投递、断点 PC 语义和实际系统未处理回调的通知。两项范围分别确定，不能由“不管理其他 64 位 DLL”推导出不处理 AMD64 异常。

以现有 `context_veh.c`、`context_x64.asm`、`exception.c` 和 `execute.c` 为基础修改实际差异。已有异常代码的责任保留：

| 原实现 | WoW64 下的实际连接 |
|---|---|
| `context_veh` / `context_veh_register` | 在原生异常链登记 AMD64 回调；读取原始 SDK 现场，保存至本线程 WoW64 TLS，并改至实际 landing |
| `context_landing` | VEH 外进入既有 context 交接，读取 PE32 指针字段，恢复 x86 HOST；不是普通 ABI 返回入口 |
| `context_first_landing` | 首次受管线程沿原线程接入流程建立 x86 HOST 和同一 Uc，导入 TLS 中的 AMD64 有效现场；Uc 创建仍为 x86 |
| `runtime_exception_convert` | HOST 从同一 Uc 的实际模式及故障事实形成记录，保留高地址，不依赖已删除的 CPU 中间结构 |
| `context_exception_call` / `runtime_exception_raise` | 在实际 AMD64 GUEST 环境构造原异常调用帧，调用原生 NtRaiseException，实际失败沿原诊断边界终止 |
| `exception_measure` / `context_trap_raise` | 复用原断点偏移测量；x86 与 AMD64 使用各自真实生产路径所得结果 |
| `runtime_unhandled_exception` | 由原生 64 位未处理异常函数注册，系统按 AMD64 ABI 调用；沿原消费者条件保存真实故障记录和现场后交回 HOST |

这些原函数继续完成原来的动作；构建只区分 PE32 与 AMD64 符号的连接，不为每个函数再加转发壳。原文件私有函数仍由原文件持有，其地址由同 ABI 的初始化代码登记。

### 10.2 PE32 调用方需要的具体接口

以下均为 PE32 ABI。它们分别连接实际 AMD64 SDK 操作或转换实现，不接受通用操作号、任意函数地址或完整 CPU 包；AMD64 调用者直接调用对应原生实现。

```c
/* HOST 初始化、非 VEH、无项目锁；准备已有原生 ntdll 的必要入口、
 * legacy/AVX 系统布局及 AMD64 NX 登记，不重复建立线程或 Uc。
 * 实际初始化失败由原所属模块记录并终止。 */
void wow64_init(void);

/* context 提供对齐且容量满足本稿系统表示的目标存储。
 * 填写实际 SDK 描述、有效组及 mask，不分配、不访问 Uc。
 * 返回原生布局初始化的实际 NTSTATUS，调用者沿既有失败边界处理。 */
NTSTATUS wow64_context_prepare(void *target, DWORD flags, uint64_t xstate);

/* HOST 普通帧、无项目锁；uc 是该线程唯一 Uc，target 已准备 AMD64 SDK 布局。
 * 直接从同一 Uc 的实际字段写所需组，不生成完整 CPU 中间结构。
 * 普通交接不导出虚拟调试寄存器。 */
void wow64_guest_export(uc_engine *uc, void *target);

/* HOST 已恢复后调用；source 是本次仍有效、PE32 可寻址的系统存储，
 * NX 来源即 TLS.wow64.guest_context，不借用已失效的原异常栈指针。
 * 原生实现按 SDK 描述读取实际有效组，只合入来源提供的字段，保留缺席高位。
 * 普通 NX 导入不覆盖 Uc 的虚拟调试寄存器。 */
void wow64_guest_import(uc_engine *uc, const void *source);

/* 仅目标为 AMD64 时，由 context 完成目标环境安装后调用。
 * 使用原生 64 位 NtContinue，成功到目标续行、不返回。
 * 实际失败原样返回 NTSTATUS，由 context 恢复来源环境并处理。
 * target 为实际有效的 AMD64 系统表示；x86 目标走已有 x86 入口。 */
NTSTATUS wow64_continue(const void *target);

/* AMD64 系统格式的真实采集与安装，调用者保持目标暂停及生命周期。
 * 存储由 context 提供并准备；返回原 NTSTATUS，不预查句柄权限。
 * 安装到 x86 目标时改用已有 x86 系统入口及其所需现场格式。 */
NTSTATUS wow64_get_thread_context(HANDLE thread, void *target);
NTSTATUS wow64_set_thread_context(HANDLE thread, const void *source);

/* 仅线程 Get/Set/Suspend 的调试组任务消费，顺序为 DR0–DR3、DR6、DR7。
 * 数组与系统存储借用至返回，不执行 Uc，不切换 HOST/GUEST。 */
void wow64_debug_read(uint64_t debug[6], const void *source);
void wow64_debug_write(void *target, const uint64_t debug[6]);

/* 原 runtime_exception_init 的 AMD64 部分：真实断点测量，
 * 通过原生 64 位 SetUnhandledExceptionFilter 注册 AMD64 回调并保存原过滤器。
 * HOST 初始化帧、非 VEH、无项目锁；仅实际跨 ABI 调用处适配。 */
void wow64_exception_init(void);
```

`wow64_continue` 是 context 为 AMD64 目标选定的 64 位系统安装入口，保持原 NtContinue 调用的 `alert=FALSE`。x86 目标使用已有 x86 系统安装入口。仅当前调用方与选定入口 ABI 不一致时进行函数适配；HOST 续行的捕获和恢复继续使用 context 原有职责与接口，不增加 WoW64 的 HOST 捕获入口。

上述不透明指针指向已由实际所有者取得的低地址存储，不截断原系统高地址指针。SDK 布局初始化和组复制复用原生 ntdll 的实际 Rtl 入口；不能把 PE32 的 `void **`、对象字段或 Windows 错误值位置直接当作 AMD64 输出参数使用。适配在真实参数读写处完成，不定义系统字段镜像。

`wow64_guest_export/import` 的原生部分必须访问实际 PE32 Uc 及 CPU 字段：复用现有转换算法，按 Unicorn 集成提供的实际偏移和字段宽度读写，不按 AMD64 编译出的 `uc_engine` / CPU 结构强转。这里直接转换同一 Uc 与 SDK CONTEXT，不建立第二份 CPU 状态或通用寄存器读取服务。

### 10.3 系统实际调用的原生入口

以下是从现有 x64 代码复用的真实原型，只在 AMD64 单元声明；PE32 不以这些函数原型直接调用它们。它们不是新增的 `context_native_*` 包装层。

```c
/* context_veh.c 私有；原始 info 仅本次借用，VEH 内不分配、不运行 Uc。 */
static LONG CALLBACK context_veh(EXCEPTION_POINTERS *info);
bool context_veh_register(void);

/* context_x64.asm / context.c；VEH 外落点，按实际 PE32 元数据定位。
 * HOST/GUEST 环境及 HOST 槽继续由 context 唯一管理。 */
void context_landing(void);
__declspec(noreturn) void context_first_landing(void);

/* execute.c；实际 GUEST 帧，直接调用同 ABI 的原生 NtRaiseException。
 * 系统接受后沿原异常流程继续；实际返回在此处按原失败边界记录并终止。 */
__declspec(noreturn) void runtime_exception_raise(
    EXCEPTION_RECORD *record, CONTEXT *fault, BOOLEAN first);

/* 原异常调用点及测量入口，保留原实际 ABI 和返回语义。 */
__declspec(noreturn) void __fastcall context_exception_call(
    const uintptr_t *arguments, uintptr_t origin_pc);
NTSTATUS context_trap_raise(gaddr_t raise,
    EXCEPTION_RECORD *record, CONTEXT *context);
extern const uint8_t context_trap_raise_resume[];

/* AMD64 SDK 注册原型；连接原生 64 位入口，不连接 PE32 IAT。
 * filter 和返回的原过滤器均为完整 AMD64 函数指针。 */
LPTOP_LEVEL_EXCEPTION_FILTER WINAPI SetUnhandledExceptionFilter(
    LPTOP_LEVEL_EXCEPTION_FILTER filter);

/* exception.c 原有进程状态，由 AMD64 注册结果填写，原回调调用时消费。
 * 保存完整原生地址，不和 x86 过滤器状态混用。 */
static gaddr_t previous_unhandled_filter;

/* exception.c 私有；系统经上述原生注册入口交付 AMD64 SDK 记录和现场。 */
static LONG WINAPI runtime_unhandled_exception(EXCEPTION_POINTERS *info);
```

HOST 的故障转换沿原函数调整接口，直接更新同一 Uc，不再交付整份 CPU 中间结构：

```c
/* runtime_exception_facts_t 沿 runtime 原定义，只在本次调用借用。
 * HOST、非 VEH、无项目锁；读取实际模式和必要寄存器，填写 SDK 记录，
 * 将转换接受的 PC 调整直接写入同一 Uc。返回值表示是否首次机会，非成功标志。 */
bool runtime_exception_convert(uc_engine *uc,
    const runtime_exception_facts_t *fault, EXCEPTION_RECORD64 *exception);
```

`context_exception_call` 的参数是原异常调用帧已持有的三个实参，使用该 AMD64 入口实际消费的 8 字节字段，不指向 PE32 本机字数组，也不形成通用调用包。`runtime_exception_raise` 原本就承担系统实际返回后的致命边界，无需再套一层返回状态函数。断点转换读取对应原生测量路径的进程期结果，不把 x86 结果套到 AMD64，也不每线程复制测量状态。

### 10.4 输入保存、交回和结果消费

原生 NX 的原始 SDK 现场只在分派借用期内有效。AMD64 处理器先在同线程 `TLS.wow64.guest_context` 建立目标系统描述，再按来源真实描述复制有效组及 XSTATE，最后改写系统恢复落点；不能原样保留指向异常栈的扩展区定位，也不在 VEH 中调用 Uc。首次线程也使用已由 Windows 建立的同一静态 TLS 存储，不在 VEH 分配对象。

landing 进入实际 HOST/GUEST 交接，恢复原 HOST；需要首次接入时先沿原线程机制建立 HOST。HOST 随后调用 `wow64_guest_import` 将保存的有效组合入同一 Uc，结束这次输入有效期。开始下一次原生 GUEST 续行时，同一 TLS 存储可由 `wow64_guest_export` 填写本次安装现场，不持续镜像 Uc。

AMD64 未处理通知由 `wow64_exception_init` 复用原 x64 注册流程，通过 64 位 `SetUnhandledExceptionFilter` 登记 64 位 `runtime_unhandled_exception`，保存返回的原生过滤器地址；返回空指针表示此前没有过滤器。系统在该原生注册链上以 AMD64 ABI 交付 SDK `EXCEPTION_POINTERS`。回调按原 x64 逻辑先调用原生旧过滤器并尊重其恢复结果，再按既有消费者条件处理通知，不能改为调用 x86 注册入口或混用 x86 旧过滤器。

未处理通知的记录使用既有 Uc 退出输入的 SDK `EXCEPTION_RECORD64` 槽，实际原生回调按 PE32 布局写入该原有对象；CPU 输入使用同一 WoW64 TLS 系统存储。HOST 恢复后按原执行边界导入及通知 Python，不增加通知队列、执行阶段或日志完成协议。

x86 保留原分派和 CONTEXT32 转换；AMD64 原场不先转为 x86 CONTEXT 再补造高位。来源格式由生产接口确定，目标模式由 CS 决定。实际 GUEST callback、异常搜索、恢复及展开继续交系统；通知不表示已经展开或完成在途调用。

普通 HOST 和 Suspend 共用原 context HOST 槽，调试组由线程任务单独消费；不把整个 HOST/GUEST 环境复制进 WoW64 TLS。HOST 续行恢复沿既有上下文切换完成，与 ABI 转换无关。x86 和 AMD64 各走对应位数的未处理异常注册及系统回调，仍保留实际分派和原消费者条件，不把注册本身视为展开或调用完成。

### 10.5 按目标位数选择系统调用路径

context 在本次安装目标已经确定后，按目标实际执行位数选择 x86 或 x64 系统入口，再准备该入口需要的系统现场格式。先选目标系统调用路径，再判断调用方与该入口是否需要 ABI 适配；不能以当前调用方位数替代目标位数，也不能把所有目标统一提交给 x64 系统调用。

| 本次目标 | 当前线程恢复 | 已暂停线程安装 |
|---|---|---|
| x86 | 既有 x86 NtContinue 路径，消费对应 x86 系统现场 | 既有 x86 线程现场安装路径 |
| AMD64 | 原生 64 位 NtContinue 路径，消费有效 AMD64 SDK 现场 | 原生 64 位线程现场安装路径 |

普通进入 GUEST 时，目标位数来自同一 Uc 当前 CS 描述符和架构状态；恢复 HOST 时，来自已保存的真实 HOST 续行。普通 x86 HOST 续行恢复走 x86 路径，不能因为交回方正在 AMD64 landing 中就选择 x64 目标路径。Suspend/Resume 同样按本次实际安装的目标现场分派，不按 HOST/GUEST 名称推断位数。

输入现场仍按其生产接口解释，不能因为目标变为 x86 就把 AMD64 SDK 存储强转为 CONTEXT32；必要格式转换在实际安装边界完成。同一 Uc 缺席的高位状态继续保留，实际安装失败沿原 context 边界处理。

以下按本稿接入后的函数调用关系绘制，箭头表示调用，边注说明目标位数和调用方 ABI。

```mermaid
flowchart TD
    EXEC["runtime_execute(uc)"] -->|进入 GUEST| TRANSFER
    LAND["context_landing()"] -->|恢复 HOST| TRANSFER
    SUSPEND["context_thread_suspend(record)"] -->|安装 GUEST| TRANSFER
    RESUME["context_thread_resume(record)"] -->|恢复 HOST| TRANSFER

    TRANSFER["context_transfer(thread, to_guest, next)"] --> SAVE["environment_save(...)"]
    TRANSFER --> ENV["environment_install(...)"]

    TRANSFER -->|当前线程，目标 x86；跨 ABI 时适配| CONT32["x86 ntdll!NtContinue(...)"]
    TRANSFER -->|当前线程，目标 AMD64；调用方 x86| WCONT["wow64_continue(target)<br/>PE32 ABI"]
    WCONT -->|固定 ABI 适配| CONT64["AMD64 ntdll!NtContinue(...)"]
    TRANSFER -->|当前线程，目标 AMD64；调用方 AMD64| CONT64

    TRANSFER -->|已暂停线程，目标 x86；跨 ABI 时适配| SET32["SetThreadContext(...)<br/>x86 系统路径"]
    TRANSFER -->|已暂停线程，目标 AMD64；调用方 x86| WSET["wow64_set_thread_context(thread, source)<br/>PE32 ABI"]
    WSET -->|固定 ABI 适配| SET64["AMD64 ntdll!NtSetContextThread(...)"]
    TRANSFER -->|已暂停线程，目标 AMD64；调用方 AMD64| SET64

    TRANSFER -->|实际安装失败| FATAL["common_failure_fatal(...)"]
```

`environment_save/install` 是原 context 文件内的环境函数；图中没有新增分派函数或通用调用器。AMD64 调用方直接进入同 ABI 的原生系统函数，不绕回 PE32 的 `wow64_continue` 或 `wow64_set_thread_context`。当前线程安装失败时，`context_transfer` 按原边界先恢复来源环境，再进入致命诊断。

## 11. 已确定的行为与实施适配点

本稿采用以下已确定行为：上下文切换按目标位数选择 x86/x64 系统调用路径；ABI 一致直接调用，只有实际不同 ABI 的函数交接才适配；HOST 续行恢复归既有 HOST/GUEST 上下文切换；无 handler 的 syscall 正常执行，与位数无关；AMD64 未处理通知走 64 位系统注册和 64 位回调。这些不再作为待定行为或新增流程设计。

现有 x64 实现直接复用，重点审阅第 3、5、7、10 节类型和接口的必要差异。WoW64 的 AMD64 监控限定为 NT 函数项、NT 签名和同一 call 栈；异常初始化所需的 64 位系统注册是后端支持操作，不扩张样本 DLL 的监控范围。

| 实施位置 | 适配内容 |
|---|---|
| NT handler | 保留原 x64 业务主体和资源责任，修改实际 NT 入口绑定和共享数据访问 |
| PE32 共享对象 | x64 代码按实际字段宽度和偏移访问同一 TLS、Uc、线程记录和 region，不按 x64 重编译布局解引用 |
| 系统现场转换 | 在实际生产、安装和导入处使用对应 SDK 格式及有效组；WoW64 TLS 保存本次有效 GUEST 输入 |
| 上下文系统调用分派 | 按实际安装目标位数选择 x86/x64 路径；目标格式准备与函数 ABI 适配分别处理 |
| 实际跨 ABI 函数调用 | 固定入口只处理本次原型所需的参数、调用帧及返回值差异；同 ABI 调用直接连接 |

以上是实施时对既有代码的适配责任，不增加无 handler 执行服务、HOST 恢复协议、运行期预检或额外状态。

## 12. 模块归属与实施顺序

| 内容 | 所属模块及构建责任 |
|---|---|
| ABI 不一致的固定调用入口 | `runtime/wow64/`，只处理具体原型的调用边界 |
| HOST/GUEST 线程现场与环境 | context/thread/exception 保持原所有者；WoW64 的 AMD64 GUEST 系统输入由独立结构内嵌 PE32 TLS |
| 原生系统操作、异常及访存实现 | 直接采用相应 x64 实现，按 PE32 承载和实际调用点修改后编译 AMD64 OBJ |
| AMD64 NT 地址及服务号索引、签名、call | 复用原 x64 NT 主线，PE32 持有必要元数据和唯一 call 状态；x86 范围不变 |
| AMD64 NT handler | 直接采用现有 x64 NT handler，修改入口绑定及实际共享数据访问 |
| 高地址访问、原子、region 和缓存 | memory 原有完成与回收边界 |
| 动态模式及公开 CPU/context 接口 | Unicorn 集成，不增加逻辑 CPU 副本 |
| COFF 转换、符号及展开登记 | 随上述功能维护构建规则，不建立运行期通用调用框架 |

实施顺序为：

1. 完成本稿类型、具体接口及第 11 节实施适配责任的审阅。
2. 更新架构、context、execute、thread、exception、memory（含 uc_memory、access、atomic、region、cache）、API、handler、Python 及构建契约。
3. 采用现有 x64 实现完成必要适配，接通 OBJ 承载、实际符号、原生 NT 及支持入口和展开登记。
4. 将必要 ABI 边界接入既有 context 流程，完成一次 HOST/GUEST 原生往返。
5. 接通同一 Uc 的动态 CS、完整寄存器、停止继续和公开 context 保存恢复。
6. 接通高地址取指、读写、原子、公开 UC 内存接口及原缓存完成点。
7. 保留完整 x86 监控，接通 AMD64 NT 索引、签名、既有 x64 NT handler 及共用日志，落实实际共享数据访问。
8. 在下节三个环境完成实际功能回归。

初始化先准备实际原生代码及展开登记，通过 `wow64_init` 建立原生系统操作及 NX 入口，再沿原流程建立线程与 Uc、调用 `wow64_exception_init` 完成原 AMD64 异常初始化，建立原生 NT 监控项后允许样本执行。原生代码、函数表和 NT 元数据的期限覆盖实际消费者；Uc 与线程资源继续由原所有者回收。每次进入 AMD64 不重复初始化，也不增加“AMD64 已初始化”字段。

## 13. 实际回归范围

分别在原生 Windows WoW64、固定修补 Wine 新 WoW64、原生 x64 后端运行。固定 Wine 以项目补丁和实际构建源码为依据，保留原 x64 后端的独立回归。

| 场景 | 实际观察的结果 |
|---|---|
| 同一 Uc 反复跨模式 | CS、译码及寻址随实际转移改变，寄存器和样本调用关系连续 |
| ABI 一致的调用链 | AMD64 helper、handler 与系统 API 直接调用，不绕回 PE32 适配入口 |
| ABI 不一致的调用边界 | 参数、对齐、返回值和 ABI 规定的寄存器责任正确，无线程上下文快照 |
| 上下文安装的目标位数 | x86 和 AMD64 目标分别走对应系统调用；AMD64 交回 x86 HOST 时恢复 x86 路径，不按交回方位数选择 |
| 停止继续与 Unicorn context | 两种模式、callback 和展开中停止后恢复同一逻辑 CPU |
| 完整寄存器与 x87 | GPR、XMM/YMM 高寄存器及 x87 在实际原生往返后保留所需值；x86 部分输入不覆盖缺席高位 |
| R12–R15 与后端定位 | 样本可自由使用这些寄存器，原生交回仍由 TLS 定位同一 Uc |
| 高地址访存与原子 | 无地址截断，保留跨页、向量、16 字节 CAS、hook 及实际故障语义 |
| 连续区间与视图有效期 | 同语义跨页保留原宽度及 hook 范围；语义变化才分段，hook 重试与原生往返后的后续访问使用当前区间 |
| 两种模式调用、callback 和 NX | 原调用帧、参数和返回关系连续，交回同一 Uc |
| 普通 NT 调用和直接 syscall | 按当前 CS 选择对应 NT 索引及 handler；无 handler、未覆盖或无签名均沿原路径正常执行，x86/AMD64 行为一致 |
| 两种模式的相同 EAX 编号 | 不跨 ABI 串用服务号索引、handler 或签名 |
| 监控范围 | WoW64 的 AMD64 仅初始化已有 ntdll 的 NT 项，不登记其他 64 位 DLL 装卸或通用导出监控 |
| 异常投递及通知 | 复用现有 x64 投递及 64 位未处理函数注册；系统以 AMD64 ABI 交付原生记录和现场，保留旧过滤器语义及原消费者条件 |
| WoW64 TLS 现场 | 首次 NX 和反复原生往返均在同一线程独立结构中保存有效系统输入；不在 ABI 调用中捕获，不覆盖独立 HOST 槽 |
| Suspend/Get/Set/Resume | 延续原线程控制契约，保留 Uc 修改与实际调试组 |
| 公开 UC 内存接口 | 映射、读写、改权、解除映射及关闭保持原结果和完成点 |
| x86 及原生 x64 后端 | 保留原有完整 API/syscall、反调试、时间、硬件、WMI/DXGI、传感器及日志能力 |
| WoW64 的 AMD64 NT 监控 | 复用已有 x64 NT handler 的干预及签名日志，不扩展到其他 64 位 DLL handler |

本表定义实施后的功能回归，不表示本轮已经实施或运行这些场景。本轮只有设计文档变更。

## 14. 依据和后续归档

- [文档入口](README.md)、[架构](architecture.md)：已有模块、执行要素及状态所有权。
- [context](modules/L2-runtime/context.md)、[execute](modules/L2-runtime/execute.md)、[thread](modules/L2-runtime/thread.md)、[exception](modules/L2-runtime/exception.md)：HOST/GUEST 交接、已有 CPU 传输与有效组合并、公开执行、线程生命周期及异常边界。
- [API](modules/L2-runtime/api.md)、[handler](modules/L2-runtime/handler/handler.md)：登记、目标签名、统一调用与日志、业务处理责任。
- [memory](modules/L2-runtime/memory/memory.md)、[region](modules/L2-runtime/memory/region.md)：真实分配、权限完成、执行归属及发布回收。
- [uc_memory](modules/L2-runtime/memory/uc_memory.md)、[access](modules/L2-runtime/memory/access.md)、[atomic](modules/L2-runtime/memory/atomic.md)、[cache](modules/L2-runtime/memory/cache.md)：连续区间查询、TLB 交付、实际访问、公开 UC 内存、原子及代码变更同步。
- [Python 接口](python.md)、[构建与运行](guide.md)：当前脚本使用方式、固定位数范围及实际构建入口；动态模式与 AMD64 OBJ 承载按本文迁移。
- [WoW64 系统参考](windows/wow64.md)、[平台与版本](windows.md#平台与版本依据)：系统转换、实际调用帧及第 4.3 节版本观察的适用范围。
- [Wine 补丁](../patches/wine-wow64-context.patch)、[Wine 构建](../scripts/build-wine.sh)：固定平台的源码与构建入口。
- [Microsoft x64 调用约定](https://learn.microsoft.com/en-us/cpp/build/x64-calling-convention)、[XSTATE 定位](https://learn.microsoft.com/en-us/windows/win32/api/winbase/nf-winbase-locatexstatefeature)、[动态函数表](https://learn.microsoft.com/en-us/windows/win32/api/winnt/nf-winnt-rtladdfunctiontable)：实际 ABI、系统扩展现场及展开接口依据。

通过审阅的完整声明和流程最终纳入各所属模块；本文不长期与模块契约并列维护另一套权威定义。
