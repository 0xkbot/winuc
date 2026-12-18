# core.c：实现与状态

对应源文件：`src/backend/common/core.c`。公共声明归 `common.h`，文件私有声明在本页维护；本页集中定义本文件负责的完整类型、接口、状态与执行流程。

common 提供后端共用的系统入口、私有资源、平台事实、真实时钟、PE 导出读取和完整日志功能。目标源码位于 `src/backend/common/`，模块外只通过 common.h 使用这些能力，文件私有声明保留在对应实现文件。进程期初始化编排归 [loader 初始化](../L3-loader/init.md#后端生命周期)。普通内部访问按统一指针直接执行，实际 Windows 调用使用所属 ABI 的真实原型。

## 类型与接口

### 系统补充声明

这些是当前支持平台实际使用的系统 ABI 补充声明。用户态 Windows SDK 未提供完整声明的入口和类型由 common.h 补齐；SDK 已提供的类型直接复用，不把必要系统布局另建为后端状态协议。INITIAL_TEB 由系统创建栈时填写；取得方保存分配基址并配对释放，具体调用关系见 [core 系统声明](#本项目补充的系统声明)。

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

上述补充声明按实际外部 ABI 编译，不声称用户态 SDK 已自带这些完整类型，也不为它们引入 WDK 依赖。OldInitialTeb 是系统布局的旧栈槽，不是后端另一份执行栈。StackBase、StackLimit 和 StackAllocationBase 来自真实系统结果；前两项供所属环境安装初始边界，最后一项由取得方保留用于 RtlFreeUserStack。后续即时边界和增长归 Windows，释放责任不因字段借用而转移。

### 系统入口与粒度声明

common_init 唯一初始化以下系统入口和粒度状态，随后进程期只读。两种 ABI 共用 common_nt_t 的完整 64 位布局，每个函数地址槽均为 8 字节；实际调用点按所调用 Windows 入口的真实 ABI 使用原型。私有存根随进程存活，消费者只借用入口。完整建立过程和字段消费者见 [初始化与状态](#初始化与状态)。

```c
typedef uint64_t gaddr_t;
/* common_init 从 GetSystemInfo 取得；memory、栈和范围算法分别按页面与 reservation 粒度处理。 */
extern DWORD g_page_size;
extern DWORD g_allocation_granularity;
/* common_init 按对应 ntdll 填写入口。消费者只借用存根，不接手映像或存根资源；
 * Windows 参数、输出和实际系统状态均由真实调用帧按外部 ABI 消费。
 * SDK PIO_APC_ROUTINE 保持 NtWriteFile 原型；同步日志写入传 NULL。 */
typedef struct common_nt {
    /* 页面/NX、脚本内存与栈范围查询；输出只借用至本次系统结果消费。 */
    NTSTATUS (NTAPI * __ptr64 query_virtual_memory)(HANDLE process, PVOID address,
        MEMORY_INFORMATION_CLASS info_class, PVOID info, SIZE_T length, PSIZE_T returned);
    /* 安装准备好的系统现场；实际返回按现场安装的致命边界处理，不另建返回状态。 */
    NTSTATUS (NTAPI * __ptr64 continue_context)(PCONTEXT context, BOOLEAN test_alert);
    /* 投递仿真故障，记录与现场由本次真实调用帧提供；实际返回由 exception 消费。 */
    NTSTATUS (NTAPI * __ptr64 raise_exception)(PEXCEPTION_RECORD record, PCONTEXT context,
        BOOLEAN first_chance);
    /* trace 同步输出，借用句柄和字节；日志设施按可用契约使用。 */
    NTSTATUS (NTAPI * __ptr64 write_file)(HANDLE file, HANDLE event, PIO_APC_ROUTINE apc,
        PVOID context, PIO_STATUS_BLOCK status, PVOID bytes, ULONG size,
        PLARGE_INTEGER offset, PULONG key);
    /* 不可继续的后端实际失败使用；不把普通复制异常变成致命终止。 */
    NTSTATUS (NTAPI * __ptr64 terminate_process)(HANDLE process, NTSTATUS status);
    /* 取得或提交脚本 reservation；成功资源归所属 Uc，Windows 实际失败由取得方返回。 */
    NTSTATUS (NTAPI * __ptr64 allocate_virtual_memory)(HANDLE process, PVOID *address,
        ULONG_PTR zero_bits, PSIZE_T size, ULONG type, ULONG protection);
    /* 归还取得方负责的 reservation；实际释放结果由 memory 消费。 */
    NTSTATUS (NTAPI * __ptr64 free_virtual_memory)(HANDLE process, PVOID *address,
        PSIZE_T size, ULONG type);
    /* 我方 NX 和脚本临时权限；不恢复 guest 自行修改的系统模块。 */
    NTSTATUS (NTAPI * __ptr64 protect_virtual_memory)(HANDLE process, PVOID *address,
        PSIZE_T size, ULONG protection, PULONG previous);
    /* 同步已完成代码写入的真实指令缓存；不代替 Unicorn TB 失效。 */
    NTSTATUS (NTAPI * __ptr64 flush_instruction_cache)(HANDLE process, PVOID address, SIZE_T size);
    /* 按真实 HANDLE 比较对象身份，不复制句柄或建立对象关系表。 */
    NTSTATUS (NTAPI * __ptr64 compare_objects)(HANDLE first, HANDLE second);
    /* registry 取得真实 key 路径；句柄只借用，结果供本次画像策略使用。 */
    NTSTATUS (NTAPI * __ptr64 query_key)(HANDLE key, ULONG info_class, PVOID output,
        ULONG length, PULONG returned);
} common_nt_t;
/* core.c 的承载版本唯一持有，初始化后进程期只读；AMD64 入口。 */
extern common_nt_t g_nt64;
#if !defined(_WIN64) || defined(UC_WIN_NATIVE64)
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
 * size 和返回指针为统一内部 64 位表示，仅在 HeapAlloc 边界处理外部 ABI。
 * 不因私有堆归属切 ABI 或上下文；返回零初始化私有存储，所有权交调用方。
 * 实际分配失败沿 common 的既有致命边界处理，不返回默认指针。 */
void * __ptr64 common_alloc(uint64_t size);
/* 调用方不持项目锁，也不位于 VEH 中；p 为取得或已接手的私有堆存储。
 * 在当前环境同步 HeapFree，返回后所有权结束，不建立新的借用或失败状态。 */
void common_free(void * __ptr64 p);
```

HeapAlloc 实际失败以 operation=HeapAlloc、STATUS_NO_MEMORY 记录并终止；普通错误值不逐函数保存恢复，HOST/GUEST 错误值只随环境交接。完整资源及错误值边界见 [core](#资源与错误值)。

### TLS 定位声明

```c
/* 两端后端模块 TLS 块各有一个定位槽，均保存 HOST 块地址。
 * HOST 槽指向自身，GUEST 槽只借用；不是第二份业务状态或资源所有者。
 * 只有配对环境建立与回收代码按实际 TLS 布局写入/清除，其余消费者只读。
 * 不增加 DLL 公开 C 导出或单独的槽设置接口。 */
extern __declspec(thread) uint64_t runtime_host_tls;
/* 本真实线程 HOST/GUEST 均可调用，入口按实际 ABI 编译。
 * 不取锁、不分配、不阻塞、不切换上下文，返回 HOST 后端模块 TLS 块借用地址。
 * 两端块建立后可用，借用至配对环境回收，不转移所有权。 */
void * __ptr64 runtime_thread_tls(void) UC_ABI(runtime_thread_tls);
```

只提供定位地址，各消费者读取自身字段；它不解释 Uc、CPU 或执行阶段。两端系统 TLS/FLS 独立，不因借用 HOST 元数据而共享。建立及回收时序由 runtime 线程环境定义。

### 系统模块基址接口

```c
/* code64 选择本次外部 ABI 的 x86/AMD64 ntdll；common_init 后只读借用。
 * 原生 x64 消费 AMD64，WoW64 两种 ABI 消费各自已装载的系统映像。
 * 返回实际完整基址，不取得系统映像释放责任，无未装载架构的兜底结果。 */
gaddr_t common_ntdll(bool code64);
```

## 后端 TLS 的基础定位

以下定位能力只返回当前真实线程 HOST 后端模块 TLS 块的地址，不解释 Uc、执行阶段或业务字段，因此归 common。两端系统 TLS/FLS 仍分别属于 HOST 和 GUEST；common 不共享或复制这些系统状态。配对环境的建立、回收及时序由 [runtime 线程环境](../L2-runtime/thread.md#后端-tls-定位)定义，各模块直接读取自身字段。

## 函数控制流交接图

```mermaid
flowchart TD
    INIT["loader 初始化"] --> COMMON["common_init：系统入口、私有堆及系统粒度"]
    COMMON --> RETURN["沿初始化调用帧返回"]
    PLATFORM["common_platform_init"] --> FACT["写入唯一平台事实；执行既定 DEP 策略"]
    ALLOC["普通调用：common_alloc / common_free"] --> HEAP["当前 ABI 的 HeapAlloc / HeapFree"]
    HEAP -->|实际完成| DONE["取得或归还调用方的资源"]
    HEAP -->|不可继续的实际资源失败| DIAG["common 诊断：后端诊断文本与终止"]
    COPY["完整 64 位指针与 memcpy"] -->|实际异常| SYSTEM["Windows 原异常分派"]
```

## 模块初始化

common_init 先取得私有系统入口，再用 HeapCreate 取得后端私有堆并保存唯一句柄。诊断日志尚未建立时，实际初始化失败不尝试写日志：私有终止入口已取得则直接调用该 ABI 的 NtTerminateProcess，以 STATUS_UNSUCCESSFUL 终止；尚未取得时直接 fast-fail（[系统终止机制](../../windows.md#noncontinuable-与-fast-fail)）。本模块不编排 context、loader、执行循环或 handler 的初始化。

## 初始化与状态

下列状态由 common_init 建立，之后进程期有效。日志目录和诊断日志由 trace 统一持有。

**类型定义位置：** [src/backend/common/common.h](../../../src/backend/common/common.h)（`struct common_nt`）。

系统入口只使用 common_nt_t 一种 64 位结构，字段不随构建位数增减。core.c 的承载版本唯一持有 g_nt64；WoW64 还持有同类型的 g_nt32。common_init 从对应 ntdll 填写实际入口，内嵌 AMD64 代码借用同一实体，不保存另一份入口或结构。原生 x64 后端只持有 g_nt64，不建立不存在消费者的 x86 表。

表的选择由本次实际外部调用 ABI 决定，与 HOST/GUEST 归属无关。x86 调用使用 g_nt32，AMD64 调用使用 g_nt64；每次均使用相同字段名。需要改变调用 ABI 时，先在所属端内完成切换，再按该 ABI 普通调用。表中地址使用统一 64 位表示，Windows 参数、CONTEXT 及输出槽仍按实际外部原型处理，不能重解释为另一 ABI 的布局。私有入口只隔离后端自身调用与 guest hook，不替代 Windows 的模式转换、异常或系统保存状态流程。

这些字段只由 common 初始化线程填写，初始化完成后各消费者只读，存根存储随后端映像的进程期资源存活；不另建入口副本、重试、备用表或统一调用调度。完整原型见[系统入口与粒度声明](#系统入口与粒度声明)，每个调用点只按当前外部 ABI 消费所需参数与输出。

CONTEXT 布局状态、初始化与存储接口由 context 唯一持有，common 不保存副本或转发入口；大小、组与有效 mask 的规则统一见[系统布局与复制](../L2-runtime/context/context.md#系统布局与复制)。

trace 统一持有[日志目录与诊断文件](trace.md#通道与目录接口)和[线程日志句柄](trace.md#职责与输出)，不另外保存目录或句柄副本。

### 本项目补充的系统声明

下列布局和入口是 Windows 系统调用的真实 ABI，见上方[系统补充声明](#系统补充声明)，不是自有对象协议。MemoryBasicInformation 仅用于真实页面查询；INITIAL_TEB 由系统栈分配写入，取得方保存分配基址并配对释放。CONTEXT 布局与栈资源的使用约束分别见 [context](../L2-runtime/context/context.md#系统布局与复制) 和 [执行栈](../L2-runtime/thread.md#后端执行栈)，不扩展系统保证。

**声明使用位置：** `common.h` 引用 SDK 的 MEMORY_INFORMATION_CLASS / INITIAL_TEB；实际系统调用由 runtime 的栈与内存资源取得帧发起。

## Windows/Wine 平台事实

core.c 唯一持有 bool g_platform_wine。loader 的唯一 InitOnce 回调在 common_platform_init 中，以当前 ntdll 是否导出 wine_get_version 取得平台事实。此后直到进程退出只读，exception、syscall 和 thread 消费它选择既定平台路径，crypto 消费它选择原 033 或真实 032；各消费者不保存副本，不重复探测，不增加初始化步骤。common.h 公开只读借用约束，Windows 在进程结束时回收全局存储。

## 资源与错误值

后端私有堆由 common_init 唯一取得，进程结束时由 Windows 回收；g_private_heap 持有唯一句柄。后端私有堆不与第三方分配器混用。`common_alloc` 从私有堆取得零初始化存储，返回内存由调用方拥有并以 `common_free` 释放；跨接口转移所有权在声明处说明。HOST 执行帧与 GUEST handler 均在当前执行环境中使用同一内部接口与唯一私有堆；实际 HeapAlloc/HeapFree 调用才处理外部 ABI，不因堆的取得方切换位数或执行域。`HeapAlloc` 实际失败以 `operation=HeapAlloc`、`STATUS_NO_MEMORY` 沿[致命终止](trace.md#致命终止)处理。

取得资源的一方负责释放。线程资源与公开实例的寿命归 [runtime](../L2-runtime/thread.md#线程登记与回收)，当前 Uc 的公开执行与停止归 [runtime](../L2-runtime/execute.md#执行边界)。

线程后端元数据的定位及字段归 [runtime 线程文档](../L2-runtime/thread.md#后端-tls-定位)，脚本 reservation 的取得与释放归 [memory](../L2-runtime/memory/memory.md#脚本分配归属)。标准未处理回调的登记、原样本处理及 UC_ERR_EXCEPTION 通知归 [异常交接](../L2-runtime/execute.md#真实调用返回与异常)，common 不增加第二套现场或收尾协议。

LastError 与 TEB.LastStatusValue 归所属 HOST/GUEST 环境持有，只在[环境切换](../L2-runtime/context/context.md#环境切换)时采集切出端的即时值并安装切入端的值。WoW64 交接分别处理实际 TEB32/TEB64 字段，不建立逐函数错误快照接口。

handler 内的查询、转换、日志和资源收尾属于对应 API 的处理，沿当前真实调用帧执行，不额外保存恢复错误值，也不为保护错误值切换执行域。API 契约要求设置错误值时直接写当前环境；实际失败的状态在发现处取得后交原有返回或诊断边界。


### 初始化与实际访存的内部声明

这些私有函数用于系统入口初始化；参数只在本次调用内借用，实际资源及系统调用失败沿前文处理。PEB64、原生 ntdll 及存根字节均通过完整 64 位指针和 memcpy 读取，与环境初始化进度无关。

```c
/* common/core.c 的文件私有声明；仅初始化线程，无项目锁，不执行 guest。
 * Windows 资源操作可同步阻塞；不另建异步完成或等待协议。 */
/* page 为本次取得的可写存根页；index 指定槽，ntdll/name 仅借用。
 * 返回 page 内入口，不转移页所有权；实际失败沿common_init 边界处理。 */
static void * __ptr64 nt_stub(BYTE * __ptr64 page, unsigned index,
    gaddr_t ntdll, const char * __ptr64 name);
/* code64 选择实际 ntdll、存根指令和 g_nt32 / g_nt64；内部地址和表布局相同。
 * common_init 在初始化线程调用；只取得所选 ABI 的私有入口资源，不调用这些入口，
 * 不切换 ABI 或 HOST/GUEST。资源随后端进程期持有，实际取得失败沿 common_init 边界。 */
static void nt_init(bool code64);
/* common_init 取得实际模块基址；common_ntdll 为系统入口和符号解析交付该地址，不增加模块引用。 */
static gaddr_t ntdll32_base, ntdll64_base;
#if !defined(_WIN64)
/* 以完整 64 位指针读取真实 PEB64 模块链，返回原生 ntdll 的借用基址；
 * 不取得模块引用或读取句柄，不改变 ABI 或 HOST/GUEST。 */
static gaddr_t native_ntdll_base(void);
/* common 初始化从真实线程初态取得 AMD64 代码选择子，供本端 ABI 汇编入口使用。 */
extern uint16_t common_native_code_selector;
#endif
```

### 局部常量的匿名枚举

```c
enum { NT_STUB_BYTES = 64 }; /* nt_stub 的每个系统入口存根槽占用字节数。 */
```

## 系统入口与对象身份

平台初始化仅取得实际需要的系统入口。内部终止、页查询、改权、故障文件写入和对象比较不经过 guest 安装的 API hook；guest 请求仍使用当前 Windows 入口及其真实行为。为内部必需动作保留的私有 NT 桩只含自身门及必要引用，不复制普通函数或整个模块。


页查询与内部撤 X 直接使用当前进程伪句柄 `(HANDLE)-1`，不复制并保存自进程句柄。查询指定当前进程的依据见 [ZwQueryVirtualMemory](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/ntifs/nf-ntifs-zwqueryvirtualmemory)。

对象身份在实际调用帧按系统 HANDLE 原型直接调用本 ABI 的私有 NtCompareObjects，状态为零表示同一对象；需要另一位数时先在本端完成切换，不经完整句柄参数包或内部函数桥。它仅消费 Windows 的对象身份结果，不推导权限、不复制句柄、不建立对象关系表，也不改变后续原 API 的结果。

普通内存读取统一使用完整 64 位指针和 memcpy，不按当前 ABI 选择另一套读取函数，不建立复制完成或异常转换协议。脚本访问与线程 CONTEXT 的真实参数访问按所属契约处理；内部取址错误不转换为观察失败；编译选项范围见 [编译模式与关键选项](../../guide.md#编译模式与关键选项)。

## 真实计数器读取

日志前缀、执行超时和时间视图需要真实计数时，直接在当前 ABI 调用 QueryPerformanceCounter，使用本次 LARGE_INTEGER 输出中的完整计数值。时间视图初始化同样直接调用 QueryPerformanceFrequency 取得频率；普通日志只显示真实计数，不换算为样本时间。

系统计数不属于某个 handler，没有自有计数器对象、provider、读取封装或失败结果。调用方按当前 ABI 普通调用，不因为读取计数或使用共享时间数据而切换 ABI 或 HOST/GUEST。计数的单位与频率见 [QueryPerformanceCounter](https://learn.microsoft.com/en-us/windows/win32/api/profileapi/nf-profileapi-queryperformancecounter) 及 [QueryPerformanceFrequency](https://learn.microsoft.com/en-us/windows/win32/api/profileapi/nf-profileapi-queryperformancefrequency)。

## 文件私有状态

```c
/* common_init 用 HeapCreate 取得唯一私有堆，common_alloc/free 使用该句柄；
 * 分配结果由调用方归还，堆本身由 Windows 在进程结束时回收。 */
static uint64_t g_private_heap;
```

## 访存与参数

### 完整 guest 地址与原生 NT 辅助调用

HOST/GUEST 共用同一进程地址空间。内部结构统一采用 64 位版本，内部指针及地址槽保持 64 位；32 位地址进入内部时直接扩展，不建立两份结构或按位数选择读取接口。普通内存读取使用 memcpy，源和目标均为完整 64 位指针；外部函数才按真实 ABI 传参。

初始化和运行期采用同一读取方式。common_init 读取 PEB64、原生 ntdll 及其存根，context 初始化解析原生导出，都直接使用完整 64 位指针和 memcpy；读取不依赖原生入口、展开表或 SEH 是否已接通，不取得自进程读取句柄，也没有读取后的关闭流程。实际内存异常沿原 Windows 调用帧处理，内部错误不得转换成读取失败结果、默认值或致命复制协议。

原生 ntdll 基址来自 Windows 进程环境，common 只保存该系统映像的借用基址，不登记另一套模块生命周期。外部系统函数的参数和结构仍在实际调用边界按真实 ABI 处理；内部内存读取不因此改变位数或线程上下文。

| 执行场景 | 位数切换完成 | 随后执行及边界 |
|---|---|---|
| 本端需要另一 ABI 的外部系统或 CRT 入口 | 先在同一 HOST 或 GUEST 内到达目标位数续行 | 按真实原型普通调用；函数返回后继续当前位数，不自动回切 |
| 本端需要继续原位数代码 | 当前流程独立完成回切，到达原位数续行 | 后续代码按本 ABI 正常执行，不消费通用函数桥结果 |
| GUEST 的普通数据处理 | 当前执行环境保持不变，使用统一内部接口与 64 位指针 | 直接更新唯一元数据、读取既有 CPU；外部 IO 按真实原型处理，不切 HOST，不建立参数包与 owner 入口 |
| WoW64 x86 HOST 配对的 x64 GUEST 实际交回 | 保留实际生产者给出的样本现场，在 GUEST 内完成 x64 → x86，再切换到 HOST32 | 不通过临时 HOST64 续行及函数返回桥间接恢复 HOST32；详见[切换边界](../L2-runtime/context/context.md#位数切换与线程上下文切换) |
| AMD64 系统调用 | 所需位数切换已完成，当前流程处于 AMD64 | 按真实原型调用唯一私有 NT 入口，不经通用函数地址、参数数组与结果槽封装 |

| 共同边界 | 约束 |
|---|---|
| 位数、调用与环境 | 位数切换只在本端完成，随后正常调用；跨 HOST/GUEST 独立完成且保持执行位数不变，不用函数桥包裹任一切换 |
| 现场范围 | CPU 采集、ABI 参数整理和切换各自由实际消费者决定。本端 ABI 转移使用 [context 的汇编入口](../L2-runtime/context/context_x86.md#本端-abi-的汇编转移入口)，不另建业务函数桥、机器帧复制或 return32/return64 往返协议 |
| 调用与错误值 | 查询、分配、释放、改权、复制均不取项目锁、不执行 guest 指令；错误值只随环境切换交接，不另设逐调用保护 |
| 代码承载 | WoW64 两种 ABI 各用实际系统原型。AMD64 代码位于后端既有的 [PE32 原生代码承载节](../L2-runtime/context/context_carrier.md#pe32-内的原生代码承载)，不另载 64 位 DLL，也不建立 RPC、会话或替代调度 |
| 普通参数与探测 | 原 API 参数、guest 指令访存沿所属路径；内部数据直接访问，不建立失败观察或代读协议 |

## 地址访问的职责与失败边界

HOST/GUEST 使用同一进程地址空间，guest 地址不是另一类需要复制协议的对象。调用方沿地址的真实来源、有效期和实际访问宽度执行，内部读取不因地址或资源归属切位数、切 HOST/GUEST，或请求另一端代读。外部系统入口需要另一执行环境时，在所属上下文内先完成独立位数切换，再按真实原型调用。

| 实际消费者 | 数据来源与动作 | 边界 |
|---|---|---|
| 后端元数据、续行、TEB 字段及系统回写数据 | 由所属模块或本次系统调用交付地址和期限；统一使用 64 位指针和 memcpy 读取 | 错误位数、错误上下文、截断地址及失效借用导致的非法读是后端 bug，沿产生地址的调用链修复 |
| API 参数和日志格式化 | dispatch 根据本次真实 ABI、签名及已有 CPU/栈取值；按类型需要读取实际内容 | 不预查页面可读性，不探测 guard，不用 false、零值或不可读文本隐藏内部取址错误；格式、字符串和递归关系仍由 trace/dispatch 定义 |
| 策略所需输入 | handler 按真实原型在本次 GUEST 帧直接消费 | 不以预检和失败观察结果绕过干预；原 Windows API 的错误及实际异常仍沿所属契约处理 |
| 段描述符读取 | Unicorn 寄存器路径按实际 GDTR/LDT 和段索引读取 | 取值按 CPU 架构语义消费，不借用日志失败协议分类后端错误 |
| 脚本内存接口 | 以完整 64 位指针和 memcpy 复制，处理其既定页面权限和资源 | 保留原 UC 错误及实际完成行为，不将后端 bug 包装成样本不可访问 |
| guest 指令访存 | 原 UC 访存语义及 GUEST 实际访问 | 实际页面权限、guard、CPU 故障与 Windows 分派归[访存契约](../L2-runtime/memory/uc_memory.md#真实地址访存模型)，不作为后端辅助读取的预检机制 |

不提供公共的 guest 观察读取、通用复制故障对象或 required-copy 致命包装，不按页面状态先证明后端读取能够成功。后端内部错误不能转换为观察失败、默认值、静默跳过、原 API 调用或成功结果；实际资源、IO 和系统调用失败继续由原接口在发现处处理。异常分派沿真实 Windows 帧执行，不增加用于吞掉内部非法读的过滤器、重投递或补救流程。

### 统一内存读取

普通内存读取直接使用 memcpy，不再提供按环境、位数或初始化阶段区分的读取和复制封装。源地址由 gaddr_t 转为完整 64 位指针，目标指针同样保持 64 位；转换过程不经过 uintptr_t 或外部 32 位指针类型。调用方保留原有长度、对象有效期和结果用途，读取不取得句柄，不切换 ABI 或 HOST/GUEST，也不增加错误返回协议。

