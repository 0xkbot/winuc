# core：系统入口、私有资源与基础定位

实现：`src/backend/common/core.c`；公共声明：`src/backend/common/common.h`。

## 用途

core 是 L1 common 的系统底座，向 loader 与 runtime 提供 Windows 系统入口（`common_nt_t`）、后端私有堆（`common_alloc` / `common_free`）、页面与分配粒度、平台事实（`g_platform_wine`）、HOST 后端模块 TLS 的基础定位，以及用户态 Windows SDK 未完整提供的系统补充声明。

进程期初始化由 [loader 唯一 InitOnce](../L3-loader/init.md#后端生命周期) 编排：先调用 `common_init` 建立系统入口与私有堆，再由 `trace_init` 建立日志目录与诊断文件，最后 `common_platform_init` 发布平台事实；此后才能装载映像和执行 guest。`common_init` 返回原生 ntdll 的借用基址，loader 以局部值交给 `context_init`、`system_init` 与 `api_init`。真实计数由需要它的调用点直接调用 QueryPerformanceCounter，不在 core 建立读取接口；PE 导出读取归 [pe](pe.md#导出解析)，日志、诊断与终止归 [trace](trace.md#职责与输出)。

初始化线程处于 HOST、不持项目锁；`common_alloc` / `common_free` 与系统入口在 `common_init` 完成后使用，且只能在当前 HOST 或 GUEST 的普通调用帧中使用，不在 VEH 中调用；`g_platform_wine` 在 `common_platform_init` 之后只读有效。诊断文件尚未建立时的初始化失败沿[失败边界与错误值](#失败边界与错误值)的初始终止边界处理。

## 类型与接口

### 系统补充声明

这些是当前支持平台实际使用的系统 ABI 补充声明。用户态 Windows SDK 未提供完整声明的入口和类型由 `common.h` 补齐；SDK 已提供的类型直接复用，不把必要系统布局另建为后端状态协议。`MemoryBasicInformation` 只用于真实页面查询，经 `common_nt_t.query_virtual_memory` 及 runtime memory 的 Nt 页查询路径使用；`INITIAL_TEB` 与 `RtlCreateUserStack` / `RtlFreeUserStack` 由 runtime 的栈取得与释放帧使用，CONTEXT 布局与栈资源的使用约束分别见 [context](../L2-runtime/context/context.md#系统布局与复制) 和 [执行栈](../L2-runtime/thread.md#线程自有-host-栈)。补充声明按实际外部 ABI 编译，不引入 WDK 依赖。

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

### 系统入口与粒度声明

common_init 唯一初始化以下系统入口和粒度状态。common_nt_t 的入口指针使用承载 ABI 宽度：PE32 每槽4字节，原生 x64 每槽8字节。WoW64 的 g_nt32 与 g_nt64 均指向本后端在 x86 可寻址范围内取得的私有存根页；代码执行 ABI 由各自入口决定，字段存储宽度由 PE32 对象决定。原生 ntdll 的高地址基址和解析源地址仍使用 gaddr_t，不装入32位指针字段。AMD64 执行代码通过 UC_HOST_PTR 按 PE32 槽读取存根指针，再按真实 AMD64 原型调用；不建立通用 ABI 调用包。入口与存根进程期只读，资源边界见[初始化与状态](#初始化与状态)。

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
/* common_init 按对应 ntdll 填写入口。消费者只借用存根，不接手映像或存根资源；
 * Windows 参数、输出和实际系统状态均由真实调用帧按外部 ABI 消费。
 * SDK PIO_APC_ROUTINE 保持 NtWriteFile 原型；同步日志写入传 NULL。 */
typedef struct common_nt {
    /* 实际 NT 调用边界的页面/NX、内存与栈查询；HOST 普通基本查询直接 VirtualQuery。
     * 输出只借用至本次系统结果消费，地址槽本身不驱动 ABI 转换。 */
    NTSTATUS (NTAPI * UC_HOST_PTR query_virtual_memory)(HANDLE process, PVOID address,
        MEMORY_INFORMATION_CLASS info_class, PVOID info, SIZE_T length, PSIZE_T returned);
    /* 安装准备好的系统现场；实际返回按现场安装的致命边界处理，不另建返回状态。 */
    NTSTATUS (NTAPI * UC_HOST_PTR continue_context)(PCONTEXT context, BOOLEAN test_alert);
    /* 投递仿真故障，记录与现场由本次真实调用帧提供；实际返回由 exception 消费。 */
    NTSTATUS (NTAPI * UC_HOST_PTR raise_exception)(PEXCEPTION_RECORD record, PCONTEXT context,
        BOOLEAN first_chance);
    /* GUEST 原生帧的 trace 同步输出；HOST 直接 WriteFile。
     * 借用句柄和字节；日志设施按可用契约使用。 */
    NTSTATUS (NTAPI * UC_HOST_PTR write_file)(HANDLE file, HANDLE event, PIO_APC_ROUTINE apc,
        PVOID context, PIO_STATUS_BLOCK status, PVOID bytes, ULONG size,
        PLARGE_INTEGER offset, PULONG key);
    /* GUEST 原生帧不可继续的后端实际失败使用；HOST 直接 TerminateProcess。
     * 不把普通复制异常变成致命终止。 */
    NTSTATUS (NTAPI * UC_HOST_PTR terminate_process)(HANDLE process, NTSTATUS status);
    /* 取得或提交脚本 reservation；成功资源归所属 Uc，Windows 实际失败由取得方返回。 */
    NTSTATUS (NTAPI * UC_HOST_PTR allocate_virtual_memory)(HANDLE process, PVOID *address,
        ULONG_PTR zero_bits, PSIZE_T size, ULONG type, ULONG protection);
    /* 归还取得方负责的 reservation；实际释放结果由 memory 消费。 */
    NTSTATUS (NTAPI * UC_HOST_PTR free_virtual_memory)(HANDLE process, PVOID *address,
        PSIZE_T size, ULONG type);
    /* 我方 NX 和脚本临时权限；不恢复 guest 自行修改的系统模块。 */
    NTSTATUS (NTAPI * UC_HOST_PTR protect_virtual_memory)(HANDLE process, PVOID *address,
        PSIZE_T size, ULONG protection, PULONG previous);
    /* 同步已完成代码写入的真实指令缓存；不代替 Unicorn TB 失效。 */
    NTSTATUS (NTAPI * UC_HOST_PTR flush_instruction_cache)(HANDLE process, PVOID address, SIZE_T size);
    /* 按真实 HANDLE 比较对象身份，不复制句柄或建立对象关系表。 */
    NTSTATUS (NTAPI * UC_HOST_PTR compare_objects)(HANDLE first, HANDLE second);
    /* registry 取得真实 key 路径；句柄只借用，结果供本次画像策略使用。 */
    NTSTATUS (NTAPI * UC_HOST_PTR query_key)(HANDLE key, ULONG info_class, PVOID output,
        ULONG length, PULONG returned);
} common_nt_t;
/* core.c 的承载版本唯一持有，初始化后进程期只读；AMD64 入口。 */
extern common_nt_t g_nt64;
#if UC_WIN_PE32_HOST
/* WoW64 额外持有实际 x86 入口，使用同一类型、布局和字段名。
 * 内嵌 AMD64 编译版本只借用这两个实体，不另定义表副本。 */
extern common_nt_t g_nt32;
#endif
```

### 初始化接口

```c
/* loader 的唯一 InitOnce 回调先调用 common_init，再调用 trace_init 和 common_platform_init。
 * 初始化线程在 HOST 中调用，不持项目锁；系统入口和私有堆取得可同步进入 Windows。
 * 只建立本模块资源，不执行样本，不编排执行核心或 handler。
 * 返回实际原生 ntdll 的完整借用基址；不增加模块引用，loader 以局部值交给实际初始化消费者。
 * 不在 common 保存供运行期选择的模块基址副本。
 * 资源由 common 持有；诊断文件尚未建立时的实际初始化失败直接按原终止边界处理。 */
gaddr_t common_init(void);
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

下列状态由 `common_init` 建立，之后进程期有效。日志目录和诊断日志由 trace 统一持有。

系统入口由 common_nt_t 定义，普通指针字段按承载 ABI 排列。承载版本唯一持有 g_nt64，WoW64 另持有 g_nt32；内嵌 AMD64 只按 PE32 字段视图借用同一实体。各私有存根页由承载版本取得，WoW64 的存根入口保持32位可表达的地址；原生 x64 后端使用其原生64位指针，不建立 x86 表。

表中入口按真实执行 ABI 消费：x86 存根属于 g_nt32，AMD64 存根属于 g_nt64。PE32 中两表的指针槽都是4字节，表示本后端自有低地址存根，不代表目标代码按 x86 执行。WoW64 HOST 普通系统功能继续使用原 x86 Win32 调用链；必要 AMD64 调用点将读出的存根地址扩展为本处原生函数指针，参数和系统输出按该实际 ABI 处理。模式、所有权和存储布局分别判断，见[线程上下文基础](../../architecture.md#线程上下文基础)。

HOST 可由承载 ABI 表达的同步文件输出、基本页查询、改权、分配释放、指令缓存刷新、对象比较和进程终止分别直接使用 WriteFile、VirtualQuery、VirtualProtect、VirtualAlloc / VirtualFree、FlushInstructionCache、CompareObjectHandles 和 TerminateProcess，不经过原生函数地址与参数数组包装。CPU 的高地址寻址能力来自实际进入的 x64 模式。SDK 原型的指针和长度宽度用于分析参数能否无损交付及输出布局，两者分别沿执行路径与调用边界判断；原生地址范围的系统操作仍由实际调用点按完整参数处理。现场安装、故障投递及键路径定位也不能仅凭存在 Win32 同类名称而改变语义。对应系统能力见 [WriteFile](https://learn.microsoft.com/en-us/windows/win32/api/fileapi/nf-fileapi-writefile)、[VirtualQuery](https://learn.microsoft.com/en-us/windows/win32/api/memoryapi/nf-memoryapi-virtualquery)、[VirtualProtect](https://learn.microsoft.com/en-us/windows/win32/api/memoryapi/nf-memoryapi-virtualprotect)、[内存分配](https://learn.microsoft.com/en-us/windows/win32/memory/reserving-and-committing-memory)、[FlushInstructionCache](https://learn.microsoft.com/en-us/windows/win32/api/processthreadsapi/nf-processthreadsapi-flushinstructioncache)、[CompareObjectHandles](https://learn.microsoft.com/en-us/windows/win32/api/handleapi/nf-handleapi-compareobjecthandles) 和 [TerminateProcess](https://learn.microsoft.com/en-us/windows/win32/api/processthreadsapi/nf-processthreadsapi-terminateprocess)。

这些字段只由 common 初始化线程填写，初始化完成后各消费者只读，存根存储随后端映像的进程期资源存活；不另建入口副本、重试、备用表或统一调用调度。完整原型见[系统入口与粒度声明](#系统入口与粒度声明)，每个调用点只按当前外部 ABI 消费所需参数与输出。

CONTEXT 布局状态、初始化与存储接口由 context 唯一持有，common 不保存副本或转发入口；大小、组与有效 mask 的规则统一见[系统布局与复制](../L2-runtime/context/context.md#系统布局与复制)。

trace 统一持有日志目录、诊断文件与线程日志句柄（[职责与输出](trace.md#职责与输出)），不另外保存目录或句柄副本。

### 初始化过程

common_init 在当前初始化帧定位实际系统模块，按显式基址取得私有系统入口，再用 HeapCreate 取得后端私有堆并保存唯一句柄。完成后返回原生 ntdll 的借用基址，由 loader 初始化局部值直接交给 context_init；该消费者不保存用于运行期选择位数的基址副本。本模块不编排 context、loader、执行循环或 handler 的初始化；诊断日志尚未建立时的实际初始化失败见[失败边界与错误值](#失败边界与错误值)。

### Windows/Wine 平台事实

core.c 唯一持有 bool g_platform_wine。loader 的唯一 InitOnce 回调在 common_platform_init 中，以当前 ntdll 是否导出 wine_get_version 取得平台事实。此后直到进程退出只读，exception、syscall 和 thread 消费它选择既定平台路径，crypto 消费它选择原 033 或真实 032；各消费者不保存副本，不重复探测，不增加初始化步骤。common.h 公开只读借用约束，Windows 在进程结束时回收全局存储。

common 的系统调用属于实际调用方：HOST 的原系统调用关系与 GUEST 原调用关系分别保留；g_nt32/g_nt64 的目标代码 ABI 不由字段宽度或对象所有者代替。普通接口使用当前调用 ABI，PE32 共享对象字段使用其4字节指针槽；Windows 参数和输出使用实际外部原型。

### 系统入口与对象身份

平台初始化仅取得实际需要的系统入口。内部终止、页查询、改权、故障文件写入和对象比较不经过 guest 安装的 API hook；guest 请求仍使用当前 Windows 入口及其真实行为。为内部必需动作保留的私有 NT 桩只含自身门及必要引用，不复制普通函数或整个模块。

HOST 的 VirtualQuery / VirtualProtect 直接作用于本进程，不取得自进程句柄。实际 NT 页查询与内部撤 X 使用当前进程伪句柄 `(HANDLE)-1`，不复制并保存句柄。查询指定当前进程的依据见 [ZwQueryVirtualMemory](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/ntifs/nf-ntifs-zwqueryvirtualmemory)。

HOST 对象身份在实际调用帧直接使用 CompareObjectHandles；GUEST 原生调用按本次实际入口 ABI 消费系统对象身份结果，不为两个句柄建立另一位数调用包。比较不推导权限、不复制句柄、不建立对象关系表，也不改变后续原 API 的结果。

## 文件私有状态与内部声明

```c
/* common_init 用 HeapCreate 取得唯一私有堆，common_alloc/free 使用该句柄；
 * 分配结果由调用方归还，堆本身由 Windows 在进程结束时回收。 */
static uint64_t g_private_heap;
```

下列私有函数用于系统入口初始化；参数只在本次调用内借用，实际资源及系统调用失败沿前文处理。PEB64、原生 ntdll 及存根字节通过本处原生指针和 memcpy 读取，与环境初始化进度无关，读取规则见[访存与参数](#访存与参数)。

```c
/* common/core.c 的文件私有声明；仅初始化线程，无项目锁，不执行 guest。
 * Windows 资源操作可同步阻塞；不另建异步完成或等待协议。 */
/* page 为本次取得的可写存根页；index 指定槽，ntdll/name 仅借用。
 * 返回 page 内入口，不转移页所有权；实际失败沿common_init 边界处理。 */
static void * nt_stub(BYTE * page, unsigned index,
    gaddr_t ntdll, const char * name);
/* ntdll 是 common_init 本帧已取得的实际系统映像；code64 选择对应存根指令和 g_nt32 / g_nt64。
 * common_init 在初始化线程调用；只取得所选 ABI 的私有入口资源，不调用这些入口，
 * 高地址读取在本端已进入的 x64 模式中进行，保持原调用归属。
 * 资源随后端进程期持有，实际取得失败沿 common_init 边界。 */
static void nt_init(bool code64, gaddr_t ntdll);
#if !defined(_WIN64)
/* 以本处原生指针读取真实 PEB64 模块链，返回原生 ntdll 的借用基址；
 * 高地址读取在天堂之门已切入的 x64 模式中进行，原 HOST 调用帧保留续行。
 * 不取得模块引用或读取句柄。 */
static gaddr_t native_ntdll_base(void);
#endif
```

### 局部常量的匿名枚举

```c
enum { NT_STUB_BYTES = 64 }; /* nt_stub 的每个系统入口存根槽占用字节数。 */
```

## 函数控制流交接图

```mermaid
flowchart TD
    INIT["loader 唯一 InitOnce 初始化线程（HOST，无项目锁）"] --> COMMON["common_init：定位系统模块，取得系统入口、私有堆与系统粒度"]
    COMMON -->|"返回原生 ntdll 借用基址（loader 局部值）"| CONSUMERS["context_init"]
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

common_init 对 PEB64、原生 ntdll 和存根解析源保留完整 gaddr_t 地址；高地址读取在本端已有的 AMD64 执行代码中使用原生64位指针，写入承载版本取得的低地址存根页。普通 x86 对象及输出指针保持32位，不为这些读取扩大全部业务结构，也不建立系统代读或异常兜底。原生映像和 Windows 外部结构按实际格式解释。

原生 ntdll 基址来自 Windows 进程环境，仅作为初始化值直接交付实际消费者，不保存运行期模块选择器，也不登记另一套模块生命周期。

| 执行场景 | 所在调用环境 | 随后执行及边界 |
|---|---|---|
| WoW64 HOST 普通系统调用 | 保留原 x86 调用帧 | 原 API 和服务沿 WoW64 系统转换及返回流程使用；HOST 本端的天堂之门执行保持调用归属 |
| 原生 x64 后端的 handler | 实际目标属于承载 AMD64 ABI | 按真实原型执行 handler；WoW64 的 AMD64 目标直接执行原函数，不关联 handler 或签名 |
| GUEST 的普通数据处理 | 当前执行环境保持不变，使用承载对象的字段布局及普通接口 | 直接更新唯一元数据、读取既有 CPU；外部 IO 按真实原型处理，不切 HOST，不建立参数包与 owner 入口 |
| WoW64 x64 GUEST 交回 x86 HOST | 保存实际来源所需的样本值 | context_transfer 直接恢复 HOST 原 x86 续行、独立栈和环境，不先进入 GUEST32；见[切换边界](../L2-runtime/context/context.md#线程上下文切换) |
| GUEST AMD64 系统调用 | 当前真实调用帧已处于 AMD64 | 按真实系统原型使用所属入口，不经通用函数地址、参数数组与结果槽封装 |

| 共同边界 | 约束 |
|---|---|
| 调用与环境 | 后端仅经一次线程上下文切换恢复目标模式与环境；函数调用按实际绑定 ABI 执行，不建立独立位数转换 |
| 现场范围 | 函数级 HOST 交回按真实续行 ABI 保存，NX 输入按系统实际有效组消费；Suspend 将被中断 HOST 的实际 CONTEXT（含硬件调试组）保存到线程身份记录，Resume 从记录恢复；非 CPU 环境复用既有 context 字段，见[context](../L2-runtime/context/context.md#现场范围)与[线程职责](../L2-runtime/handler/thread.md#线程职责) |
| 调用与错误值 | 查询、分配、释放、改权、复制均不取项目锁、不执行 guest 指令；错误值只随环境切换交接，不另设逐调用保护 |
| 代码承载 | WoW64 两种 ABI 各用实际系统原型。AMD64 代码位于后端既有的 [PE32 原生代码承载节](../L2-runtime/context/context_carrier.md#pe32-内的原生代码承载)，不另载 64 位 DLL，也不建立 RPC、会话或替代调度 |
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

诊断日志尚未建立时，common 系统入口或私有资源的实际初始化失败不尝试写日志：私有终止入口已取得则直接调用该 ABI 的 NtTerminateProcess，以 STATUS_UNSUCCESSFUL 终止；尚未取得时直接 fast-fail（[系统终止机制](../../windows/termination.md#fast-fail)）。此时不增加备用目的地或日志建立协议。样本显式调用系统接口的错误和普通读取异常沿 Windows 原流程，内部 bug 不包装成样本错误或成功。
