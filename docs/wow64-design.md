# WoW64 跨模式执行：结构、接口与协作草案

本文用于人工审阅本次 WoW64 扩展，尚未成为已实施契约。本次只修改设计文档；通过审阅后，再将具体变更纳入所属模块契约并实施代码。

本方案以三条边界组织：同一 Uc 持有 GUEST 逻辑 CPU；HOST/GUEST 交接保存和恢复各自线程上下文；实际调用双方 ABI 不一致时才适配。对象布局和高地址寻址分别沿实际访问链处理，不能用其中一项代替另外几项。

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
| HOST/GUEST 交接 | 恢复目标自己的现场和续行，不转换两端函数的业务参数 |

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

本方案不定义段值结构、完整 CPU 中间结构、线程环境结构及其配套 get/set、read/write、merge 接口，也不将它们换名放入 TLS。此前的固定 `0x640` 现场、WoW64 GUEST 快照及 WoW64 另设的 HOST 槽均不作为 ABI 层设计；context 既有唯一 HOST 槽继续由原所有者管理。

| 数据 | 所有者及使用方式 |
|---|---|
| GUEST 寄存器、段状态和当前逻辑模式 | 同一 Uc 持有；公开接口、监控及实际现场转换按需读取 |
| HOST/GUEST 线程上下文与系统现场 | 既有 context/exception/thread 消费者管理；ABI 层仅连接实际调用 |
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

以现有 x64 后端的 context、异常、访存和 NT handler 实现为基础，沿原模块修改后独立编译 AMD64 OBJ。原函数继续完成原来的工作，不再增加一组 `context_native_*` 包装函数、入口标号或统一原生调用层。

共用部分只修改实际差异：PE32 承载所需的符号连接、PE32 共享对象的字段宽度和偏移，以及调用双方 ABI 不一致的具体调用点。AMD64 内部调用和系统调用 AMD64 异常处理器时直接使用原 ABI。确有 x86 调用者的操作才增加固定汇编适配，适配不另存线程上下文。

原 x64 实现直接使用 SDK CONTEXT 和异常类型，保留原返回值及实际失败处理边界。PE32 只传递所需对象地址或定位必要代码符号，不声明 AMD64 系统字段镜像；HOST/GUEST 的现场保存、安装和生命周期仍归原模块，不在这里再设计一套接口。

### 4.2 承载、重定位和展开

现有 x64 模块保留原职责及调用关系，按上述实际差异修改后为 WoW64 编译 AMD64 OBJ；原生 x64 仍沿原构建编译。PE32 普通对象及其所有者继续按原构建 ABI 编译。

COFF 承载转换处理实际节、符号、重定位及 `.pdata/.xdata` 引用，仅修改 Machine 字段不能完成连接。函数表 RVA 按实际原生代码基址解释，原生展开信息在代码进入前登记；代码和展开信息的使用期覆盖所有实际消费者。不能把所有原生入口都当作无调用帧的 leaf 函数。

复用代码所需的 NT 函数及系统支持入口，从系统已建立的原生 ntdll 定位，不能调用 PE32 IAT 中同名 x86 地址。不主动加载其他 64 位 DLL，不建立原生 DLL 装卸管理、通用 NT 入口表或可传任意目标的调用器。实际入口定位、服务编号解析及函数表登记失败，沿原初始化边界处理。

### 4.3 Windows 代码可借鉴的边界

依据 Microsoft `wow64cpu.dll 10.0.22621.2506` 的既有观察，平台和版本见 [Windows 机制总览](windows.md#平台与版本依据)。下列 RVA 只定位该版本，不作为可调用公共 ABI：

| 系统代码 | 可借鉴的责任边界 |
|---|---|
| `+0x7000 → +0x7009` | 远转移进入 AMD64，本身不要求应用准备完整 CPU 保存包 |
| `+0x1650` 原生执行帧与 `+0x1779` 服务准备 | 真实调用帧维护服务所需状态；系统私有栈交换不能推导成每次模式转移都要另存线程环境 |
| `+0x1687–+0x16BB`、`+0x16BE–+0x1777` | 普通服务返回和 reset 恢复有不同消费者，不复制其私有快慢恢复器 |
| `BTCpuResetToConsistentState +0x1D90` | 原故障现场与改写后的交接现场分开消费，不能将后者当作原 GUEST |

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

以下拟议 HOST 入口直接读取同一 Uc 的必要寄存器和参数，避免为日志导出整份 CPU：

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

`wow64_call_prepare` 处理 AMD64 NT 函数项，与既有 call 主线共用名称复制、实参保存和格式化算法，不复制状态或业务 handler。既有 `call_return` 在后续契约迁移中改为直接读取 Uc，作为两种模式共同的返回观察入口，不另设 WoW64 转发函数。两种模式、普通调用与 syscall 都使用原 call 栈，其完整布局保留为：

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

实际系统返回后仍属于 GUEST；进入受管代码并满足我方 NX 条件时才由既有 context 交回 HOST。原调用位置在 NX 覆盖中时，如何执行并完成无 handler 的原指令仍是待闭合路径：不能重复命中同一 NX，也不能用签名门槛或历史固定门掩盖。第 11 节列出这一具体缺口，本文不将接口声明当作执行链已成立的证据。

## 7. 高地址访存与公开 UC 内存

### 7.1 固定操作入口

以下是 PE32 调用方使用的具体入口，在 ABI 不一致处连接原生实现；AMD64 调用方直接使用相同 ABI 的实现，不绕回 PE32。地址及长度保留完整数值，输出对象由实际调用帧持有。

```c
/* HOST 页面查询，非 VEH、无项目锁；输出直接使用 SDK 类型。
 * 返回原系统状态，由既有页面或公开接口边界消费。 */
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

| 消费者 | 必须保留的行为 |
|---|---|
| 高地址取指和代码读取 | 查询、复制、PC 和译码地址均不截断 |
| 软件 TLB 与 JIT 寻址 | HOST 指针不能表示的地址进入实际原生路径，不构造截断后的 addend |
| 指令读写及向量访问 | 保留 hook、跨页及部分完成语义；内部片段不重复通知 |
| 原子 RMW | 保持完整 CAS 和实际提交结果，16 字节不拆成低宽度非原子操作 |
| `uc_mem_*` / `uc_vmem_*` | 保留权限、错误结果、已完成前缀及保护恢复语义 |
| 映射、改权、解除映射和关闭 | 在 Windows 实际完成后由原 memory 所有者发布 region 和缓存变化 |
| 日志读取 AMD64 指针目标 | 按目标签名布局及完整地址读取，不先转为 PE32 uintptr_t |
| TEB32/TEB64 仿真访问 | 按实际视图及字段宽度改道，不把同名字段混为同一对象 |

UC 判定的仿真故障先交原 hook；实际 GUEST 访问的 guard、NOACCESS、栈增长及异常继续由 Windows/Wine 处理。公开 UC 内存接口仍在其原结果边界处理，不以 void memcpy 入口吞掉失败；不截获 GUEST 原生异常后改写、重放同一次访问。具体职责见 [memory](modules/L2-runtime/memory/memory.md)。

静态 TLS 样本寻址表保持样本 PE32 的实际索引和 4 字节表项，只供原仿真 TEB 寻址改道。进入 AMD64 不另建样本表、不安装到 TEB64，也不替换系统 TLS 根。

## 8. region 的 AMD64 读侧

AMD64 VEH 借用现有不可变表和同一原子读者计数。PE32 所有者的完整逻辑声明为：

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

这些声明归 PE32 所有者，AMD64 单元连接同名字节标号，使用 PE32 生成的字段偏移和宽度读取根与块，不按自身结构布局解引用。读取先原子登记读者，再加载根和不可变块，最后原子结束借用；原子宽度及顺序与原写者一致。

VEH 不等待写者、不取得叶锁、不分配或复制 region 表。PE32 写者仍在读者归零后回收旧表，不增加第二套计数、快照或 ready 状态。所有者、发布和回收见 [region](modules/L2-runtime/memory/region.md)。

## 9. Unicorn 动态模式及公开接口

Unicorn 改动沿实际消费者展开，不能仅扩大某个传输结构或改写初始 `uc->mode`：

1. 创建同一逻辑 CPU 执行两种用户模式所需的架构初态和可用描述符，初始 CS 保持 x86。
2. 远转移、CS 写入及实际现场导入更新段缓存和执行标志；译码、取指和指令语义使用当前模式。
3. 逐处区分 `uc->mode` 的创建配置用途与当前模式用途，不用全局改写配置代替架构状态。
4. 公开寄存器接口访问完整 GPR、XMM/YMM 高寄存器、x87 及实际段状态，不因 UC_MODE_32 初态裁掉高寄存器。
5. `emu_start` 的 begin/until、退出地址及 PC 读写保持接口所需完整宽度，并按当前执行语义消费。
6. Unicorn 自身 context 保存恢复包含同一 CPU 的完整寄存器、模式相关状态及其拥有的描述符存储，恢复后沿该现场继续；不依赖已失效的临时对象指针。
7. x86 系统输入仅合入其实际有效字段，缺席高位状态保留 Uc 原值，不能从系统转换后的临时硬件寄存器补造。

`run` 参数准备使用实际目标 ABI；装载与执行分开，构造不提前调用映像入口、初始 TLS callback 或 DllMain。Python 始终操作同一 Uc，不增加会话、RPC 或另一套执行控制模型。

## 10. 与异常、线程及 context 的协作

本节只界定新增 AMD64 消费者与原模块的接口责任，不重新声明线程上下文或安装协议。

x86 异常保留原分派和 CONTEXT32 转换路径；AMD64 原生异常由 64 位分派直接调用原生处理代码。原记录有效期间所需输入保存、我方 NX 认领及恢复 HOST 均沿所属 context 契约，随后将实际有效组合入同一 Uc。不能先转为 x86 CONTEXT 再补造 AMD64 高位现场。

未被原 hook 消费的仿真故障，由 exception 按实际 GUEST 模式准备系统投递；原生 callback、异常搜索、处理器调用、恢复和展开交 Windows/Wine。只有实际到达对应系统未处理回调并满足既定消费者条件，才经原交接通知 Python；通知不表示展开或调用完成。AMD64 通知的登记和可达性需要按实际平台落实。

普通 HOST 续行与 Suspend 仍由 context 唯一 HOST 槽持有，保存范围按各自真实消费者确定；Get/Set 的 Uc 任务及 Resume 恢复沿既有原调用边界处理。实际 SDK 格式、存储容量和环境安装在所属模块确定，ABI 层不增加预查、挂起计数、模式快照或新恢复协议。

## 11. 审阅决定与尚未闭合的路径

ABI 仅在不一致边界适配、线程上下文归 context、同一 Uc 与唯一共享状态是本稿采用的前提，不再作为未定选项。现有 x64 实现直接复用，重点审阅其必要差异及第 5、7 节具体接口；AMD64 监控限定为 NT 函数项、NT 签名和同一 call 栈，不增加其他 DLL 的装载管理。

以下是目前影响实际执行或接口使用的具体缺口，不能由声明本身推定已经完成：

| 路径 | 还需交付的内容 |
|---|---|
| NT handler 的实际差异 | 逐个沿已有 x64 NT handler 确定其入口绑定及 PE32 共享数据访问修改，保留原业务主体和资源责任 |
| 无 handler 的 syscall | 原指令处于我方 NX 时，沿真实调用链执行一次并正确继续的完整路径；不得恢复后循环 NX 或恢复历史固定 gate |
| AMD64 异常投递与通知 | 原生分派登记、实际投递失败返回、断点 PC 处理及未处理回调可达性，按 Windows 与固定 Wine 分别落实 |
| context 的 AMD64 消费者 | 真实系统格式、有效组及必要环境字段在所属模块的具体适配；不把既有同位数实现直接当作跨模式链已经成立 |

这些是实现前需明确的协作内容，不转化为运行期预检、额外拒绝或兜底。草案尚未完成的路径保留为明确缺口，不靠新增状态和通用协议补成表面闭环。

## 12. 模块归属与实施顺序

| 内容 | 所属模块及构建责任 |
|---|---|
| ABI 不一致的固定调用入口 | `runtime/wow64/`，只处理具体原型的调用边界 |
| HOST/GUEST 线程现场与环境 | 既有 context/thread/exception；保持原所有者和生命周期 |
| 原生系统操作、异常及访存实现 | 直接采用相应 x64 实现，按 PE32 承载和实际调用点修改后编译 AMD64 OBJ |
| AMD64 NT 地址及服务号索引、签名、call | 复用原 x64 NT 主线，PE32 持有必要元数据和唯一 call 状态；x86 范围不变 |
| AMD64 NT handler | 直接采用现有 x64 NT handler，修改入口绑定及实际共享数据访问 |
| 高地址访问、原子、region 和缓存 | memory 原有完成与回收边界 |
| 动态模式及公开 CPU/context 接口 | Unicorn 集成，不增加逻辑 CPU 副本 |
| COFF 转换、符号及展开登记 | 随上述功能维护构建规则，不建立运行期通用调用框架 |

实施顺序为：

1. 完成本稿具体接口和第 11 节实际调用链的审阅。
2. 更新架构、context、execute、thread、exception、memory、API、handler、Python 及构建契约。
3. 采用现有 x64 实现完成必要适配，接通 OBJ 承载、实际符号、原生 NT 及支持入口和展开登记。
4. 将必要 ABI 边界接入既有 context 流程，完成一次 HOST/GUEST 原生往返。
5. 接通同一 Uc 的动态 CS、完整寄存器、停止继续和公开 context 保存恢复。
6. 接通高地址取指、读写、原子、公开 UC 内存接口及原缓存完成点。
7. 保留完整 x86 监控，接通 AMD64 NT 索引、签名、既有 x64 NT handler 及共用日志，落实实际共享数据访问。
8. 在下节三个环境完成实际功能回归。

初始化先准备实际原生代码及展开登记，再沿原流程建立线程与 Uc，登记对应异常入口及原生 NT 监控项后允许样本执行。原生代码、函数表和 NT 元数据的期限覆盖实际消费者；Uc 与线程资源继续由原所有者回收。每次进入 AMD64 不重复初始化，也不增加“AMD64 已初始化”字段。

## 13. 实际回归范围

分别在原生 Windows WoW64、固定修补 Wine 新 WoW64、原生 x64 后端运行。固定 Wine 以项目补丁和实际构建源码为依据，保留原 x64 后端的独立回归。

| 场景 | 实际观察的结果 |
|---|---|
| 同一 Uc 反复跨模式 | CS、译码及寻址随实际转移改变，寄存器和样本调用关系连续 |
| ABI 一致的调用链 | AMD64 helper、handler 与系统 API 直接调用，不绕回 PE32 适配入口 |
| ABI 不一致的调用边界 | 参数、对齐、返回值和 ABI 规定的寄存器责任正确，无线程上下文快照 |
| 停止继续与 Unicorn context | 两种模式、callback 和展开中停止后恢复同一逻辑 CPU |
| 完整寄存器与 x87 | GPR、XMM/YMM 高寄存器及 x87 在实际原生往返后保留所需值；x86 部分输入不覆盖缺席高位 |
| R12–R15 与后端定位 | 样本可自由使用这些寄存器，原生交回仍由 TLS 定位同一 Uc |
| 高地址访存与原子 | 无地址截断，保留跨页、向量、16 字节 CAS、hook 及实际故障语义 |
| 两种模式调用、callback 和 NX | 原调用帧、参数和返回关系连续，交回同一 Uc |
| 普通 NT 调用和直接 syscall | 按当前 CS 选择对应 NT 索引及 handler，未覆盖或无签名仍沿原执行路径继续 |
| 两种模式的相同 EAX 编号 | 不跨 ABI 串用服务号索引、handler 或签名 |
| 监控范围 | WoW64 的 AMD64 仅初始化已有 ntdll 的 NT 项，不登记其他 64 位 DLL 装卸或通用导出监控 |
| 异常投递及通知 | 分别沿真实分派，不经 CONTEXT32 补造 AMD64 现场；实际失败由原边界处理 |
| Suspend/Get/Set/Resume | 延续原线程控制契约，保留 Uc 修改与实际调试组 |
| 公开 UC 内存接口 | 映射、读写、改权、解除映射及关闭保持原结果和完成点 |
| x86 及原生 x64 后端 | 保留原有完整 API/syscall、反调试、时间、硬件、WMI/DXGI、传感器及日志能力 |
| WoW64 的 AMD64 NT 监控 | 复用已有 x64 NT handler 的干预及签名日志，不扩展到其他 64 位 DLL handler |

本表定义实施后的功能回归，不表示本轮已经实施或运行这些场景。本轮只有设计文档变更。

## 14. 依据和后续归档

- [文档入口](README.md)、[架构](architecture.md)：已有模块、执行要素及状态所有权。
- [context](modules/L2-runtime/context.md)、[thread](modules/L2-runtime/thread.md)、[exception](modules/L2-runtime/exception.md)：HOST/GUEST 交接、现场格式、线程生命周期及异常边界。
- [API](modules/L2-runtime/api.md)、[handler](modules/L2-runtime/handler/handler.md)：登记、目标签名、统一调用与日志、业务处理责任。
- [memory](modules/L2-runtime/memory/memory.md)、[region](modules/L2-runtime/memory/region.md)、[access](modules/L2-runtime/memory/access.md)、[atomic](modules/L2-runtime/memory/atomic.md)：真实访问、公开 UC 接口、原子及发布回收。
- [WoW64 系统参考](windows/wow64.md)、[平台与版本](windows.md#平台与版本依据)：系统转换、实际调用帧及第 4.3 节版本观察的适用范围。
- [Wine 补丁](../patches/wine-wow64-context.patch)、[Wine 构建](../scripts/build-wine.sh)：固定平台的源码与构建入口。
- [Microsoft x64 调用约定](https://learn.microsoft.com/en-us/cpp/build/x64-calling-convention)、[XSTATE 定位](https://learn.microsoft.com/en-us/windows/win32/api/winbase/nf-winbase-locatexstatefeature)、[动态函数表](https://learn.microsoft.com/en-us/windows/win32/api/winnt/nf-winnt-rtladdfunctiontable)：实际 ABI、系统扩展现场及展开接口依据。

通过审阅的完整声明和流程最终纳入各所属模块；本文不长期与模块契约并列维护另一套权威定义。
