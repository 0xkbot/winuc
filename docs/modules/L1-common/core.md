# core：系统资源、私有堆与基础定位

实现：`src/backend/common/core.c`；公共声明：`src/backend/common/common.h`。

## 用途

core 是 L1 common 的系统底座，向 loader 与 runtime 提供后端私有堆（`common_alloc` / `common_free`）、页面与分配粒度、平台事实（`g_platform_wine`）、HOST 后端模块 TLS 的基础定位，以及用户态 Windows SDK 未完整提供的系统补充声明。HOST/GUEST 的普通系统操作均直接调用实际 ABI 的 Windows API，core 不建立私有 NT 入口表或系统调用存根。

进程期初始化由 [loader 唯一 InitOnce](../L3-loader/init.md#后端生命周期) 编排：先调用 `common_init` 建立私有堆并取得系统粒度，再由 `trace_init` 建立日志目录与诊断文件，最后 `common_platform_init` 发布平台事实；此后才能装载映像和执行 guest。`common_init` 不返回模块基址；WoW64 不遍历原生 AMD64 模块链，不解析高地址 ntdll。真实计数由需要它的调用点直接调用 QueryPerformanceCounter，不在 core 建立读取接口；PE 导出读取归 [pe](pe.md#导出解析)，日志、诊断与终止归 [trace](trace.md#职责与输出)。

初始化线程处于 HOST、不持项目锁；`common_alloc` / `common_free` 在 `common_init` 完成后使用，且只能在当前 HOST 或 GUEST 的普通调用帧中使用，不在 VEH 中调用；`g_platform_wine` 在 `common_platform_init` 之后只读有效。诊断文件尚未建立时的初始化失败沿[失败边界与错误值](#失败边界与错误值)的初始终止边界处理。

## 类型与接口

### 系统补充声明

这些是当前支持平台实际使用的系统 ABI 补充声明。用户态 Windows SDK 未提供完整声明的入口和类型由 `common.h` 补齐；SDK 已提供的类型直接复用，不把必要系统布局另建为后端状态协议。`MemoryBasicInformation` 是样本 Nt 页查询的实际信息类，普通后端页查询直接使用 VirtualQuery；`INITIAL_TEB` 与 `RtlCreateUserStack` / `RtlFreeUserStack` 由 runtime 的栈取得与释放帧使用，CONTEXT 布局与栈资源的使用约束分别见 [context](../L2-runtime/context/context.md#系统布局与复制) 和 [执行栈](../L2-runtime/thread.md#线程自有-host-栈)。补充声明按实际外部 ABI 编译，不引入 WDK 依赖。

```c
typedef enum _MEMORY_INFORMATION_CLASS {
    MemoryBasicInformation = 0,
} MEMORY_INFORMATION_CLASS;
typedef struct _INITIAL_TEB {
    struct {
        PVOID OldStackBase;
        PVOID OldStackLimit;
    } OldInitialTeb; /* Windows 布局的旧栈槽，不是后端另一份执行栈。 */
    PVOID StackBase; /* RtlCreateUserStack 填写；安装所属环境的初始栈上界。 */
    PVOID StackLimit; /* 系统填写的初始下界；后续即时边界和增长归 Windows。 */
    PVOID StackAllocationBase; /* 取得方保留实际分配基址，配对 RtlFreeUserStack 释放。 */
} INITIAL_TEB, *PINITIAL_TEB;
NTSYSAPI NTSTATUS NTAPI RtlCreateUserStack(SIZE_T commit, SIZE_T reserve,
    ULONG zero_bits, SIZE_T commit_alignment, SIZE_T reserve_alignment, PINITIAL_TEB stack);
NTSYSAPI VOID NTAPI RtlFreeUserStack(PVOID allocation_base);
```

OldInitialTeb 是系统布局的旧栈槽，不是后端另一份执行栈。StackBase、StackLimit 和 StackAllocationBase 来自真实系统结果；前两项供所属环境安装初始边界，最后一项由取得方保留用于 RtlFreeUserStack。后续即时边界和增长归 Windows，释放责任不因字段借用而转移。

### 地址、布局与粒度声明

`gaddr_t` 保留样本地址的数值宽度；普通对象和函数指针使用承载 ABI 的原生宽度。必要 AMD64 代码读取 PE32 对象时，`UC_HOST_PTR` 只表达该对象原有的4字节指针字段。`common_init` 唯一初始化页面与分配粒度，不为两种执行模式各建一套系统入口。

```c
typedef uint64_t gaddr_t; /* GUEST 地址数值，不是后端对象指针。 */
/* 仅用于 HOST 对象中会被保留的 AMD64 执行代码读取的指针字段及根。
 * 承载编译时为空，使用普通 C 指针；PE32 内嵌 AMD64 读取者使用4字节指针槽，
 * 读出后零扩展为当前代码的原生指针。普通接口参数不使用此宏。 */
#if defined(UC_WIN_EMBED_X64)
#define UC_HOST_PTR __ptr32 __uptr
#else
#define UC_HOST_PTR
#endif
/* common_init 从 GetSystemInfo 取得；memory、栈和范围算法分别按页面与 reservation 粒度处理。 */
extern DWORD g_page_size;
extern DWORD g_allocation_granularity;
```

### 初始化接口

```c
/* loader 的唯一 InitOnce 回调先调用 common_init，再调用 trace_init 和 common_platform_init。
 * 初始化线程在 HOST 中调用，不持项目锁；私有堆取得可同步进入 Windows。
 * 只建立本模块资源，不执行样本，不编排执行核心或 handler。
 * 取得系统页面与分配粒度，不返回或保存模块基址，不解析高地址 ntdll。
 * 资源由 common 持有；诊断文件尚未建立时的实际初始化失败直接按原终止边界处理。 */
void common_init(void);
/* 同一初始化线程在 trace_init 后调用；不持项目锁、不执行 guest。
 * 唯一写平台事实并执行 DEP 策略，不切换 HOST/GUEST，不增加等待状态。
 * SetProcessDEPPolicy 的返回值按既定策略不作判定。 */
void common_platform_init(void);
```

### 平台事实声明

```c
/* common_platform_init 唯一写入；guest 执行前发布，进程期只读。
 * exception/syscall/thread/crypto 借用，不重复探测或保存第二份平台状态。 */
extern bool g_platform_wine;
```

### 私有资源接口

```c
/* 在当前 HOST 或 GUEST 的普通调用帧使用，不能在 VEH 中调用。
 * size 保留所需计数宽度，返回值为承载 ABI 的普通对象指针。
 * 不因私有堆归属切 ABI 或上下文；返回零初始化私有存储，所有权交调用方。
 * 实际分配失败沿 common 的既有致命边界处理，不返回默认指针。 */
void * common_alloc(uint64_t size);
/* 调用方不持项目锁，也不位于 VEH 中；p 为取得或已接手的私有堆存储。
 * 在当前环境同步 HeapFree，返回后所有权结束，不建立新的借用或失败状态。 */
void common_free(void * p);
```

HeapAlloc 实际失败以 operation=HeapAlloc、STATUS_NO_MEMORY 记录并终止；普通错误值不逐函数保存恢复，HOST/GUEST 错误值只随环境交接。完整资源及错误值边界见 [资源与错误值](#资源与错误值)。

common 私有堆只承担后端自有存储，包括 thread 的固定样本寻址数组。Windows 自行分配和释放系统 TLS 表及模块块，后端不取得系统 TLS 分配器或回收责任，见 [固定样本表](../L2-runtime/thread.md#静态-tls-寻址视图)。

### TLS 定位声明

```c
/* HOST 后端模块 TLS 块的前导子结构；runtime_int.h 的 runtime_host_tls_t 以它为首字段。
 * 仅 thread_log_file 为 common 字段，其余字段属于 runtime 各模块。块由 runtime 持有；
 * 布局由承载 ABI 定义（PE32 指针字段为4字节），GUEST / AMD64 经 common_thread_tls()
 * 与 offsetof 访问同一块。 */
typedef struct common_host_tls {
    uint64_t thread_log_file;
} common_host_tls_t;
/* common 的 TLS 定位槽（common 自有变量）：保存本线程 HOST 后端块地址。
 * 0 表示本线程尚未建立配对，是"是否已配对"的唯一依据。
 * context_env_open 把 &runtime_host_tls_block 的完整地址写入唯一真实模块槽；
 * 全部自有消费者结束后 context_env_close 清除，其余消费者只读。
 * common 不依赖 L2 对象布局；不增加另一端槽、公开 C 导出或单独的设置接口。 */
extern __declspec(thread) void *common_host_tls_slot;
/* 本真实线程 HOST/GUEST 均可调用，入口按实际 ABI 编译。
 * 按后端承载 PE 对应的系统 TLS 布局，从真实 TEB 当前原表定位本模块的同一槽，
 * WoW64 从 PE32 模块块读取4字节定位槽并零扩展；内嵌版本不经 AMD64 TLS 变量声明访问该槽。
 * 返回槽内 HOST 后端元数据地址，不读取仿真样本表。
 * 不取锁、不分配、不阻塞、不切换上下文，借用至配对环境回收，不转移所有权。 */
void * common_thread_tls(void) UC_ABI(common_thread_tls);
```

以下定位能力只返回当前真实线程 HOST 后端模块 TLS 块的地址，不解释 Uc、执行阶段或业务字段，因此归 common；各消费者读取自身字段。系统原表共用，样本与宿主模块的数据块由 Windows 模块索引区分；common 不复制系统表或数据块。配对环境的建立、回收及时序由 [runtime 线程环境](../L2-runtime/thread.md#后端-tls-定位)定义，各模块直接读取自身字段。

## 初始化与状态

私有堆、页面与分配粒度由 `common_init` 建立，之后进程期有效。日志目录和诊断日志由 trace 统一持有。

HOST/GUEST 的同步文件输出、基本页查询、改权、分配释放、指令缓存刷新、对象比较和进程终止分别直接使用 WriteFile、VirtualQuery、VirtualProtect、VirtualAlloc / VirtualFree、FlushInstructionCache、CompareObjectHandles 和 TerminateProcess。每个调用点按实际 ABI 交付参数和消费输出；HOST/GUEST 归属不选择另一套系统入口。WoW64 的普通调用使用原 x86 API，由 Windows/Wine 维护服务转换和返回；原生 x64 后端使用自己的 AMD64 API。

CPU 的高地址寻址能力来自实际进入的 x64 模式，SDK 原型则决定参数和输出的布局。二者分别沿实际访问链与调用边界判断，不为普通系统操作建立私有 NT 表、存根页、函数地址与参数数组包装。现场安装、仿真故障投递及具体 handler 所需系统接口仍归所属 runtime 模块，不能据此恢复 L1 的通用 NT 调度。对应系统能力见 [WriteFile](https://learn.microsoft.com/en-us/windows/win32/api/fileapi/nf-fileapi-writefile)、[VirtualQuery](https://learn.microsoft.com/en-us/windows/win32/api/memoryapi/nf-memoryapi-virtualquery)、[VirtualProtect](https://learn.microsoft.com/en-us/windows/win32/api/memoryapi/nf-memoryapi-virtualprotect)、[内存分配](https://learn.microsoft.com/en-us/windows/win32/memory/reserving-and-committing-memory)、[FlushInstructionCache](https://learn.microsoft.com/en-us/windows/win32/api/processthreadsapi/nf-processthreadsapi-flushinstructioncache)、[CompareObjectHandles](https://learn.microsoft.com/en-us/windows/win32/api/handleapi/nf-handleapi-compareobjecthandles) 和 [TerminateProcess](https://learn.microsoft.com/en-us/windows/win32/api/processthreadsapi/nf-processthreadsapi-terminateprocess)。

CONTEXT 布局状态、初始化与存储接口由 context 唯一持有，common 不保存副本或转发入口；大小、组与有效 mask 的规则统一见[系统布局与复制](../L2-runtime/context/context.md#系统布局与复制)。

trace 统一持有日志目录、诊断文件与线程日志句柄（[职责与输出](trace.md#职责与输出)），不另外保存目录或句柄副本。

### 初始化过程

common_init 在当前初始化帧用 GetSystemInfo 取得页面与分配粒度，用 HeapCreate 取得后端私有堆并保存唯一句柄，完成后直接返回。本模块不查找原生 ntdll、不生成系统调用存根，也不编排 context、loader、执行循环或 handler 的初始化；诊断日志尚未建立时的实际初始化失败见[失败边界与错误值](#失败边界与错误值)。

### Windows/Wine 平台事实

core.c 唯一持有 bool g_platform_wine。loader 的唯一 InitOnce 回调在 common_platform_init 中，以承载 ABI 的 ntdll 是否导出 wine_get_version 取得平台事实；WoW64 只使用 x86 ntdll。此后直到进程退出只读，exception、syscall 和 thread 消费它选择既定平台路径，crypto 消费它选择原 033 或真实 032；各消费者不保存副本，不重复探测，不增加初始化步骤。common.h 公开只读借用约束，Windows 在进程结束时回收全局存储。

普通接口使用当前调用 ABI，PE32 共享对象字段使用其4字节指针槽；Windows 参数和输出使用实际外部原型。WoW64 不因样本的逻辑 CPU 进入 AMD64 就解析另一份 ntdll 或建立 x64 调用监控。

### 系统入口与对象身份

内部终止、页查询、改权、故障文件写入和对象比较均沿普通 Windows API 调用。后端不为这些动作复制系统代码、保留私有 NT 桩或绕过样本已修改的系统模块；样本修改及其后果继续交 Windows 和样本处理。

HOST/GUEST 的 VirtualQuery / VirtualProtect 直接作用于本进程，不取得自进程句柄。需要进程句柄的普通接口按其实际契约使用当前进程伪句柄，不复制并保存句柄。

对象身份在实际调用帧直接使用 CompareObjectHandles，不为两个句柄建立另一位数调用包。比较不推导权限、不复制句柄、不建立对象关系表，也不改变后续原 API 的结果。

## 文件私有状态

```c
/* common_init 用 HeapCreate 取得唯一私有堆，common_alloc/free 使用该句柄；
 * 分配结果由调用方归还，堆本身由 Windows 在进程结束时回收。 */
static uint64_t g_private_heap;
```

## 函数控制流交接图

```mermaid
flowchart TD
    INIT["loader 唯一 InitOnce 初始化线程（HOST，无项目锁）"] --> COMMON["common_init：取得私有堆与系统粒度"]
    COMMON --> TRACEINIT["trace_init：建立目录并预开 runtime-fault.log"]
    TRACEINIT --> PLATFORM["common_platform_init：写入唯一平台事实，执行既定 DEP 策略"]
    ALLOC["普通调用帧：common_alloc / common_free"] --> HEAP["当前 ABI 的 HeapAlloc / HeapFree"]
    HEAP -->|实际完成| DONE["取得或归还调用方的私有堆存储"]
    HEAP -->|"HeapAlloc 实际失败（operation=HeapAlloc、STATUS_NO_MEMORY）"| DIAG["trace 致命终止：记录后端诊断并终止"]
    ENV["配对环境建立 / 回收（runtime 线程环境）"] --> TLS["common_host_tls_slot / common_thread_tls 定位槽"]
    TLS -->|借用 HOST 后端模块 TLS 块地址| READER["各消费者读取自身字段"]
    COPY["本处原生指针与 memcpy 读取"] -->|实际访存异常| SYSTEM["Windows 原异常分派"]
```

### 真实计数器读取

日志前缀、执行超时和时间视图需要真实计数时，直接在当前 ABI 调用 QueryPerformanceCounter，使用本次 LARGE_INTEGER 输出中的完整计数值。时间视图初始化同样直接调用 QueryPerformanceFrequency 取得频率；普通日志只显示真实计数，不换算为样本时间。

系统计数不属于某个 handler，没有自有计数器对象、provider、读取封装或失败结果。调用方按当前 ABI 普通调用，不因为读取计数或使用共享时间数据而切换 ABI 或 HOST/GUEST。计数的单位与频率见 [QueryPerformanceCounter](https://learn.microsoft.com/en-us/windows/win32/api/profileapi/nf-profileapi-queryperformancecounter) 及 [QueryPerformanceFrequency](https://learn.microsoft.com/en-us/windows/win32/api/profileapi/nf-profileapi-queryperformancefrequency)。

## 访存与参数

后端普通对象、指针和 SDK 借用类型使用承载 ABI 的原生布局，PE32 为32位指针；gaddr_t、CPU 寄存器等数值按实际表示需要保留64位。对象读取直接使用 memcpy，不因 HOST/GUEST 归属另建复制协议。必要 AMD64 代码借用 PE32 对象时，按显式 PE32 字段布局读取；外部系统输出按真实 ABI 解释。

普通内存读取直接使用本处原生指针和 memcpy，不增加按环境、位数或初始化阶段划分的复制服务。32位对象指针只定位其可表达的后端对象；需要保留高地址的来源先作为 gaddr_t 数值传递，实际高地址解引用发生在已经进入 x64 模式且按 AMD64 编译的代码中。不能将该数值先转成 x86 指针再扩展。长度、对象期限和异常边界沿原调用链。

WoW64 的 core 初始化与平台识别均沿 x86 调用链完成，不为读取 PEB64 或原生 ntdll 增加 AMD64 初始化入口。样本高地址和完整 CPU 数值仍按实际宽度表示；必要的真实高地址访存归 runtime 的实际 AMD64 指令路径，不由 common 提供读取服务或系统代读。

| 执行场景 | 所在调用环境 | 随后执行及边界 |
|---|---|---|
| WoW64 HOST 普通系统调用 | 保留原 x86 调用帧 | 原 API 和服务沿 WoW64 系统转换及返回流程使用；HOST 本端的天堂之门执行保持调用归属 |
| 原生 x64 后端的 handler | 实际目标属于承载 AMD64 ABI | 按真实原型执行 handler；WoW64 的 AMD64 目标直接执行原函数，不关联 handler 或签名 |
| GUEST 的普通数据处理 | 当前执行环境保持不变，使用承载对象的字段布局及普通接口 | 直接更新唯一元数据、读取既有 CPU；外部 IO 按真实原型处理，不切 HOST，不建立参数包与 owner 入口 |
| WoW64 x64 GUEST 交回 x86 HOST | 保存实际来源所需的样本值 | context_transfer 直接恢复 HOST 原 x86 续行、独立栈和环境，不先进入 GUEST32；见[切换边界](../L2-runtime/context/context.md#线程上下文切换) |
| WoW64 样本的 AMD64 调用与系统门 | 当前真实调用帧已处于 AMD64 | 保留样本原目标、服务号与参数直接执行，不解析高地址 ntdll，不关联 handler、签名或调用日志 |

| 共同边界 | 约束 |
|---|---|
| 调用与环境 | 后端仅经一次线程上下文切换恢复目标模式与环境；函数调用按实际绑定 ABI 执行，不建立独立位数转换 |
| 现场范围 | 函数级 HOST 交回按真实续行 ABI 保存，NX 输入按系统实际有效组消费；Suspend 将被中断 HOST 的实际 CONTEXT（含硬件调试组）保存到线程身份记录，Resume 从记录恢复；非 CPU 环境复用既有 context 字段，见[context](../L2-runtime/context/context.md#现场范围)与[线程职责](../L2-runtime/handler/thread.md#线程职责) |
| 调用与错误值 | 查询、分配、释放、改权、复制均不取项目锁、不执行 guest 指令；错误值只随环境切换交接，不另设逐调用保护 |
| 代码承载 | WoW64 必要 AMD64 现场交接、访存和原生门代码位于后端既有的 [PE32 原生代码承载节](../L2-runtime/context/context_carrier.md#pe32-内的原生代码承载)；异常接入沿 x86 系统链，不另载 64 位 DLL，也不建立 RPC、会话或替代调度 |
| 普通参数与探测 | 原 API 参数、guest 指令访存沿所属路径；内部数据直接访问，不建立失败观察或代读协议 |

调用方先沿天堂之门的切入和返回位置确认实际访问模式，再追踪完整地址的传递、来源与有效期。本端高地址读取在 x64 模式中直接消费同一进程映射，保留所属 HOST/GUEST 的调用关系；其机制见[天堂之门的影响与调用责任](../../windows/wow64.md#天堂之门的影响与调用责任)。外部系统调用使用实际入口的真实原型和参数宽度，不将访问内部对象包装成另一 ABI 的函数调用。

| 实际消费者 | 数据来源与动作 | 边界 |
|---|---|---|
| 后端元数据、续行、TEB 字段及系统回写数据 | 由所属模块或本次系统调用交付地址和期限；按对象实际布局使用本处原生指针和 memcpy 读取 | 错误位数、错误上下文、截断地址及失效借用导致的非法读是后端 bug，沿产生地址的调用链修复 |
| API 参数和日志格式化 | dispatch 根据本次真实 ABI、签名及已有 CPU/栈取值；按类型需要读取实际内容 | 不预查页面可读性，不探测 guard，不用 false、零值或不可读文本隐藏内部取址错误；格式、字符串和递归关系仍由 trace/dispatch 定义 |
| 策略所需输入 | handler 按真实原型在本次 GUEST 帧直接消费 | 不以预检和失败观察结果绕过干预；原 Windows API 的错误及实际异常仍沿所属契约处理 |
| 段描述符读取 | Unicorn 寄存器路径按实际 GDTR/LDT 和段索引读取 | 取值按 CPU 架构语义消费，不借用日志失败协议分类后端错误 |
| 脚本内存接口 | 保留完整地址数值，在实际访存代码中使用相应原生指针和 memcpy 复制，处理其既定页面权限和资源 | 保留原 UC 错误及实际完成行为，不将后端 bug 包装成样本不可访问 |
| guest 指令访存 | 原 UC 访存语义及 GUEST 实际访问 | 实际页面权限、guard、CPU 故障与 Windows 分派归[访存契约](../L2-runtime/memory/uc_memory.md#真实地址访存模型)，不作为后端辅助读取的预检机制 |

不提供公共的 guest 观察读取、通用复制故障对象或 required-copy 致命包装，不按页面状态先证明后端读取能够成功。后端内部错误不能转换为观察失败、默认值、静默跳过、原 API 调用或成功结果；实际资源、IO 和系统调用失败继续由原接口在发现处处理。异常分派沿真实 Windows 帧执行，不增加用于吞掉内部非法读的过滤器、重投递或补救流程。脚本访问与线程 CONTEXT 的真实参数访问按所属契约处理；编译选项范围见 [编译模式与关键选项](../../guide.md#编译模式与关键选项)。

## 失败边界与错误值

后端实际失败的记录与终止由 [trace 致命终止](trace.md#致命终止)定义；本模块只决定哪些失败值进入该边界、哪些沿原接口返回。

### 资源与错误值

后端私有堆由 common_init 唯一取得，进程结束时由 Windows 回收；g_private_heap 持有唯一句柄。后端私有堆不与第三方分配器混用。`common_alloc` 从私有堆取得零初始化存储，返回内存由调用方拥有并以 `common_free` 释放；跨接口转移所有权在声明处说明。HOST 执行帧与 GUEST handler 均在当前执行环境中使用同一内部接口与唯一私有堆；实际 HeapAlloc/HeapFree 调用才处理外部 ABI，不因堆的取得方切换位数或执行域。`HeapAlloc` 实际失败以 `operation=HeapAlloc`、`STATUS_NO_MEMORY` 沿[致命终止](trace.md#致命终止)处理，不返回默认指针。

取得资源的一方负责释放。线程资源与公开实例的寿命归 [runtime](../L2-runtime/thread.md#线程登记与回收)，当前 Uc 的公开执行与停止归 [runtime](../L2-runtime/execute.md#执行边界)。

线程后端元数据的定位及字段归 [runtime 线程文档](../L2-runtime/thread.md#后端-tls-定位)，脚本 reservation 的取得与释放归 [memory](../L2-runtime/memory/memory.md#脚本分配归属)。标准未处理回调的登记、原样本处理及 UC_ERR_EXCEPTION 通知归 [异常交接](../L2-runtime/execute.md#真实调用返回与异常)，common 不增加第二套现场或收尾协议。

LastError 与 TEB.LastStatusValue 归所属 HOST/GUEST 环境持有，只在[线程上下文切换](../L2-runtime/context/context.md#线程上下文切换)时采集切出端的即时值并安装切入端的值。WoW64 交接分别处理实际 TEB32/TEB64 字段，不建立逐函数错误快照接口。

handler 内的查询、转换、日志和资源收尾属于对应 API 的处理，沿当前真实调用帧执行，不额外保存恢复错误值，也不为保护错误值切换执行域。API 契约要求设置错误值时直接写当前环境；实际失败的状态在发现处取得后交原有返回或诊断边界。

### 初始化失败

诊断日志尚未建立时，common 私有资源的实际初始化失败不尝试写日志，直接调用 TerminateProcess，以 STATUS_UNSUCCESSFUL（0xC0000001）终止。终止不依赖私有 NT 入口的初始化阶段，不增加备用目的地或日志建立协议。样本显式调用系统接口的错误和普通读取异常沿 Windows 原流程，内部 bug 不包装成样本错误或成功。
