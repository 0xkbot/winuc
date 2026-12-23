# core：系统资源、私有堆与基础定位

实现：`src/backend/common/core.c`；公共声明：`src/backend/common/common.h`。

## 用途

core 是 L1 common 的系统底座，向 loader 与 runtime 提供后端私有堆（`common_alloc` / `common_free`）、页面与分配粒度、平台事实（`g_platform_wine`）、HOST 后端模块 TLS 的基础定位，以及用户态 Windows SDK 未完整提供的系统补充声明。HOST/GUEST 的普通系统操作均直接调用实际 ABI 的 Windows API，core 不建立私有 NT 入口表或系统调用存根。

进程期初始化由 [loader 唯一 InitOnce](../L3-loader/init.md#后端生命周期) 编排，顺序见[函数控制流图](#函数控制流交接图)。真实计数由调用点使用 QueryPerformanceCounter；PE 导出读取归 [pe](pe.md#导出解析)，日志与后端诊断归 [trace](trace.md#职责与输出)。

## 类型与接口

### 系统补充声明

这些是当前支持平台实际使用的系统 ABI 补充声明。用户态 Windows SDK 未提供完整声明的入口和类型由 `common.h` 补齐；SDK 已提供的类型直接复用，不把必要系统布局另建为后端状态协议。`MemoryBasicInformation` 是样本 Nt 页查询的实际信息类，普通后端页查询直接使用 VirtualQuery；`INITIAL_TEB` 与 `RtlCreateUserStack` / `RtlFreeUserStack` 由 runtime 的栈取得与释放帧使用，CONTEXT 布局与栈资源的使用约束分别见 [context](../L2-runtime/context.md#系统布局与复制) 和 [执行栈](../L2-runtime/thread.md#线程自有-host-栈)。补充声明按实际外部 ABI 编译，不引入 WDK 依赖。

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

### 地址、布局与粒度声明

`gaddr_t` 保留样本地址的数值宽度；普通对象和函数指针使用对象承载 ABI 的原生宽度。WoW64 的 AMD64 共源代码通过 PE32 编译单元交付的实际字段定位访问共享对象，不把 PE32 对象重解释为 AMD64 布局。`common_init` 唯一初始化页面与分配粒度。

```c
typedef uint64_t gaddr_t; /* GUEST 地址数值，不是后端对象指针。 */
/* common_init 从 GetSystemInfo 取得；memory、栈和范围算法分别按页面与 reservation 粒度处理。 */
extern DWORD g_page_size;
extern DWORD g_allocation_granularity;
```

### 初始化接口

```c
/* 初始化线程 HOST、无项目锁；私有堆取得可同步阻塞。
 * 诊断通道建立前的失败见初始化失败。 */
void common_init(void);
/* 同一初始化线程在 trace_init 后调用；不持项目锁、不执行 guest。
 * 发布平台事实并执行 DEP 策略。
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
 * 返回零初始化私有存储，实际分配失败沿 common 致命边界处理。 */
void * common_alloc(uint64_t size);
/* 调用方不持项目锁，也不位于 VEH 中；p 为取得或已接手的私有堆存储。
 * 在当前环境同步 HeapFree。 */
void common_free(void * p);
```

common 私有堆只承担后端自有存储，包括 thread 的固定样本寻址数组。Windows 自行分配和释放系统 TLS 表及模块块，后端不取得系统 TLS 分配器或回收责任，见 [固定样本表](../L2-runtime/thread.md#静态-tls-寻址视图)。

WoW64 AMD64 的 `common_alloc/free` 只服务 registry 路径、归档缓冲及硬件格式化的本帧局部对象，使用本 ABI 的 `NtAllocateVirtualMemoryEx`（无地址要求参数）和 `NtFreeVirtualMemory`。这些对象不写入 PE32 指针字段，不跨 ABI 取得归还，可以位于高地址；PE32 原私有堆保持原取得归还链，不把该堆交给原生堆实现。这里不创建第二个堆，也不保存分配来源。归档 `finally` 会归还尚未取得的 chunk/path（NULL），`common_free(NULL)` 保留原私有堆路径的无资源语义，直接返回，不让清理改变原展开；非空对象的实际释放失败沿原生致命边界。跨 ABI 对象使用下述共享接口，两类对象不混用。

### 跨 ABI 取得归还的共享存储

PE32 初始化线程在 `common_init` 从本进程 `GetSystemInfo` 的 `lpMaximumApplicationAddress` 取得唯一 `common_shared_address_limit`。它是共享分配的最高结束地址，初始化后由两种 ABI 只读借用，不限制 GUEST 地址。

`common_shared_alloc(uint64_t size)` 在本 ABI 用 `NtAllocateVirtualMemoryEx`、`MEM_ADDRESS_REQUIREMENTS` 和 `MEM_EXTENDED_PARAMETER` 请求 `MEM_RESERVE | MEM_COMMIT` 的零初始化存储。`common_shared_free(void *allocation)` 将原基址、零大小和 `MEM_RELEASE` 交给本 ABI 的 `NtFreeVirtualMemory`。实际系统失败在该取得或释放点记录一次并进入 common 致命边界。调用发生在当前 HOST/GUEST 帧，无项目锁，系统分配可以阻塞；对象容量按对象实际承载布局计算。共享分配不调用 Unicorn 或项目 hook，不执行 HOST/GUEST 交接。

未接入的真实线程在首次我方 NX 时尚无环境存储。确认我方 NX 归属后，context 在系统 SDK 来源仍处于借用期内调用原 `context_env_prepare`，仅以本接口取得唯一环境对象和 HOST/GUEST 两个 SDK 槽，再直接保存来源；不在此建立线程身份记录或 Uc。共享资源接口因此允许这一实际 VEH 分配消费者，不将 region 表构造、写者或其他元数据分配迁入 VEH。线程环境仍由 context 在原消费者结束后的回收点以 `common_shared_free` 归还。

这条首次 NX 路径开始前，PE32 `trace_init` 已预开原 `runtime-fault.log`，原生 common/trace 入口也在 `context_init` 登记 NX 处理器前绑定。原生 VM 分配实际失败在取得处调用已有 `common_failure_fatal`，由本 ABI 的栈内格式化及 `NtWriteFile` 输出原故障文件，再以 `NtTerminateProcess` 终止；该诊断不依赖尚未建立的线程日志句柄、身份记录或 Uc。分配及失败诊断均不持项目锁，不增加可用状态、备用输出或额外初始化路径。

`region_snapshot` 在空表时交付 count=0，仍取得可正常归还的零容量对象；共享分配保留原私有堆的这一实际语义，size=0 时系统请求长度为1，由系统页粒度提供真实分配，调用方容量仍为0，不增加默认指针或分配来源。

region 表、快照、cache 事件、脚本 reservation 和映像 mapping 的整类取得归还使用此接口，保持原所有者及原回收点。两种 ABI 消费同一 VM 分配，不混用私有堆、不记录分配来源。只有 PE32 消费的对象继续 `common_alloc/free`；AMD64 定义的线程环境及系统槽也用共享分配保持 PE32 可传递引用，其内部系统布局归 context。

```mermaid
flowchart LR
    OWNER[原模块取得方] -->|common_shared_alloc| VM[系统按实际PE32地址上限分配]
    NX[首次我方NX：SDK来源借用期内的原prepare] -->|仅环境及两SDK槽，无项目锁| VM
    VM -->|原契约移交或借用| CONSUMER[原模块消费者]
    CONSUMER -->|消费者结束后的原回收点| FREE[common_shared_free / NtFreeVirtualMemory]
```

### TLS 定位声明

```c
/* common 的 TLS 定位槽（common 自有变量）：保存本线程 HOST 后端块地址。
 * 0 表示本线程尚未建立配对，是"是否已配对"的唯一依据。
 * context_env_open 把 &runtime_host_tls_block 的完整地址写入唯一真实模块槽；
 * 全部自有消费者结束后 context_env_close 清除，其余消费者只读。
 * common 不依赖 L2 对象布局；不增加另一端槽、公开 C 导出或单独的设置接口。 */
extern __declspec(thread) void *common_host_tls_slot;
/* 本真实线程 HOST/GUEST 均可调用，入口按实际 ABI 编译。
 * 按后端承载 PE 对应的系统 TLS 布局，从真实 TEB 当前原表定位本模块的同一槽，
 * 返回槽内 HOST 后端元数据地址，不读取仿真样本表。
 * 块首为 uint64_t thread_log_file，trace 按该类型读取；完整组合布局归 runtime.h。
 * 无锁、非阻塞；借用至配对环境回收，保持当前上下文。 */
void * common_thread_tls(void);
```

以下定位能力只返回当前真实线程 HOST 后端模块 TLS 块的地址，不解释 Uc、执行阶段或业务字段，因此归 common；各消费者读取自身字段。系统原表共用，样本与宿主模块的数据块由 Windows 模块索引区分；common 不复制系统表或数据块。配对环境的建立、回收及时序由 [runtime 线程环境](../L2-runtime/thread.md#后端-tls-定位)定义，各模块直接读取自身字段。

## 初始化与状态

私有堆、页面与分配粒度由 `common_init` 建立，之后进程期有效。日志目录和诊断日志由 trace 统一持有。

HOST/GUEST 的同步文件输出、基本页查询、改权、分配释放、指令缓存刷新、对象比较和进程终止分别直接使用 WriteFile、VirtualQuery、VirtualProtect、VirtualAlloc / VirtualFree、FlushInstructionCache、CompareObjectHandles 和 TerminateProcess。每个调用点按实际 ABI 交付参数和消费输出；HOST/GUEST 归属不选择另一套系统入口。WoW64 的普通调用使用原 x86 API，由 Windows/Wine 维护服务转换和返回；原生 x64 后端使用自己的 AMD64 API。

高地址寻址由64位后端承担，SDK 原型则决定参数和输出的布局。二者分别沿实际访问链与调用边界判断，不为普通系统操作建立私有 NT 表、存根页、函数地址与参数数组包装。现场安装、仿真故障投递及具体 handler 所需系统接口仍归所属 runtime 模块，不能据此恢复 L1 的通用 NT 调度。对应系统能力见 [WriteFile](https://learn.microsoft.com/en-us/windows/win32/api/fileapi/nf-fileapi-writefile)、[VirtualQuery](https://learn.microsoft.com/en-us/windows/win32/api/memoryapi/nf-memoryapi-virtualquery)、[VirtualProtect](https://learn.microsoft.com/en-us/windows/win32/api/memoryapi/nf-memoryapi-virtualprotect)、[内存分配](https://learn.microsoft.com/en-us/windows/win32/memory/reserving-and-committing-memory)、[FlushInstructionCache](https://learn.microsoft.com/en-us/windows/win32/api/processthreadsapi/nf-processthreadsapi-flushinstructioncache)、[CompareObjectHandles](https://learn.microsoft.com/en-us/windows/win32/api/handleapi/nf-handleapi-compareobjecthandles) 和 [TerminateProcess](https://learn.microsoft.com/en-us/windows/win32/api/processthreadsapi/nf-processthreadsapi-terminateprocess)。

CONTEXT 布局状态、初始化与存储接口由 context 唯一持有，common 不保存副本或转发入口；大小、组与有效 mask 的规则统一见[系统布局与复制](../L2-runtime/context.md#系统布局与复制)。

日志资源归 [trace](trace.md#状态所有权与期限)。

<a id="初始化过程"></a>

### Windows/Wine 平台事实

core.c 唯一持有 bool g_platform_wine。loader 的唯一 InitOnce 回调在 common_platform_init 中，以承载 ABI 的 ntdll 是否导出 wine_get_version 取得平台事实；WoW64 只使用 x86 ntdll。此后直到进程退出只读，exception、syscall 和 thread 消费它选择既定平台路径，crypto 消费它选择原 033 或真实 032；各消费者不保存副本，不重复探测，不增加初始化步骤。common.h 公开只读借用约束，Windows 在进程结束时回收全局存储。

普通接口、对象指针和 Windows 参数均使用本构建 ABI，32 位与64位后端分别访问自身进程的对象。

### 系统入口与对象身份

内部终止、页查询、改权、故障文件写入和对象比较均沿普通 Windows API 调用。后端不为这些动作复制系统代码、保留私有 NT 桩或绕过样本已修改的系统模块；样本修改及其后果继续交 Windows 和样本处理。

HOST/GUEST 的 VirtualQuery / VirtualProtect 直接作用于本进程，不取得自进程句柄。需要进程句柄的普通接口按其实际契约使用当前进程伪句柄，不复制并保存句柄。

对象身份在实际调用帧直接使用 CompareObjectHandles，不为两个句柄建立另一位数调用包。比较不推导权限、不复制句柄、不建立对象关系表，也不改变后续原 API 的结果。

## 实现状态

```c
/* core.c 私有堆句柄；调用外部 API 时按 HANDLE 原型解释。 */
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
    ENV["配对环境建立 / 回收（runtime 线程环境）"] --> TLS["common_host_tls_slot / common_thread_tls 定位槽"]
    TLS -->|借用 HOST 后端模块 TLS 块地址| READER["各消费者读取自身字段"]
    COPY["本处原生指针与 memcpy 读取"] -->|实际访存异常| SYSTEM["Windows 原异常分派"]
```

### 真实计数器读取

日志前缀、执行超时和时间视图需要真实计数时，直接在当前 ABI 调用 QueryPerformanceCounter，使用本次 LARGE_INTEGER 输出中的完整计数值。时间视图初始化同样直接调用 QueryPerformanceFrequency 取得频率；普通日志只显示真实计数，不换算为样本时间。

计数读取在调用方当前 ABI 和 HOST/GUEST 环境中完成。计数的单位与频率见 [QueryPerformanceCounter](https://learn.microsoft.com/en-us/windows/win32/api/profileapi/nf-profileapi-queryperformancecounter) 及 [QueryPerformanceFrequency](https://learn.microsoft.com/en-us/windows/win32/api/profileapi/nf-profileapi-queryperformancefrequency)。

## 访存与参数

后端普通对象、指针和 SDK 借用类型使用本构建 ABI 的原生布局，32 位指针定位32位进程对象，64 位指针定位64位进程对象。gaddr_t、CPU 寄存器等数值按实际需要保留宽度，不能据此在32位后端解引用64位地址。对象读取直接使用本处实际 C 指针和 memcpy，长度、有效期和异常边界沿原调用链。

HOST/GUEST 是两套独立线程上下文，访问唯一后端元数据时保持当前环境；只有两端交接才调用 context_transfer。同端 x86↔AMD64 按固定原型交付实际 ABI，不保存线程上下文。普通 x86 Windows API 沿系统 WoW64，AMD64 内存、日志与共享资源沿所属模块绑定的原生 ntdll；高地址内容由 AMD64 实际寻址，不建立通用调用包或系统代读。

| 共同边界 | 约束 |
|---|---|
| 现场范围 | HOST 普通续行按本 ABI 保存，NX 按系统有效组消费；暂停 HOST CONTEXT 含硬件调试组，与普通续行共用目标 context 的唯一 HOST 槽 |
| 独立环境 | 切换保存来源并安装目标的栈边界、错误值及 x86 SEH；不复制系统 TLS 根 |
| 数据访问 | 直接按本构建原生指针和对象布局访问，不因 HOST/GUEST 归属另建服务 |
| 错误值 | 只随环境切换保存和安装，不逐函数保护 |
| 系统调用 | 准确原型、真实调用帧与原系统结果，不维护私有 NT 表或存根 |

| 实际消费者 | 数据来源与动作 | 边界 |
|---|---|---|
| 后端元数据、续行、TEB 字段及系统回写数据 | 由所属模块或本次系统调用交付地址和期限；按对象实际布局使用本处原生指针和 memcpy 读取 | 错误位数、错误上下文、截断地址及失效借用导致的非法读是后端 bug，沿产生地址的调用链修复 |
| API 参数和日志格式化 | dispatch 根据本次真实 ABI、签名及已有 CPU/栈取值；按类型需要读取实际内容 | 不预查页面可读性，不探测 guard，不用 false、零值或不可读文本隐藏内部取址错误；格式、字符串和递归关系仍由 trace/dispatch 定义 |
| 策略所需输入 | handler 按真实原型在本次 GUEST 帧直接消费 | 不以预检和失败观察结果绕过干预；原 Windows API 的错误及实际异常仍沿所属契约处理 |
| 段描述符读取 | Unicorn 寄存器路径按实际 GDTR/LDT 和段索引读取 | 取值按 CPU 架构语义消费，不借用日志失败协议分类后端错误 |
| 脚本内存接口 | 保留完整地址数值，在实际访存代码中使用相应原生指针和 memcpy 复制，处理其既定页面权限和资源 | 保留原 UC 错误及实际完成行为，不将后端 bug 包装成样本不可访问 |
| guest 指令访存 | 原 UC 访存语义及 GUEST 实际访问 | 实际页面权限、guard、CPU 故障与 Windows 分派归[访存契约](../L2-runtime/memory/uc_memory.md#真实地址访存模型)，不作为后端辅助读取的预检机制 |

普通 HOST 高地址内容使用固定 ABI 的实际 memcpy，公开 UC 内存保留所属局部异常边界；不提供通用复制故障对象或 required-copy 致命包装，不按页面状态先证明后端读取能够成功。后端内部错误不能转换为观察失败、默认值、静默跳过、原 API 调用或成功结果；实际资源、IO 和系统调用失败继续由原接口在发现处处理。异常分派沿真实 Windows 帧执行，不增加用于吞掉内部非法读的过滤器、重投递或补救流程。脚本访问与线程 CONTEXT 的真实参数访问按所属契约处理；编译选项范围见 [编译模式与关键选项](../../guide.md#编译模式与关键选项)。

## 失败边界与错误值

后端实际失败的记录与终止由 [trace 致命终止](trace.md#致命终止)定义；本模块只决定哪些失败值进入该边界、哪些沿原接口返回。

### 资源与错误值

```mermaid
flowchart TD
    INIT[common_init：HeapCreate] --> HEAP[g_private_heap：唯一后端私有堆]
    HEAP -->|common_alloc：HeapAlloc 零初始化| OWN[取得方持有存储]
    OWN -->|跨接口明确转移| NEXT[接手方持有存储]
    OWN --> FREE[common_free：HeapFree]
    NEXT --> FREE
    HEAP -->|进程结束| END[Windows 回收堆]
    HEAP -->|HeapAlloc 实际失败| FAIL[记录 operation=HeapAlloc、STATUS_NO_MEMORY<br/>按 common 致命边界终止]
```

后端私有堆不与第三方分配器混用；HOST/GUEST 均在当前环境使用同一堆。

线程后端元数据的定位及字段归 [runtime 线程文档](../L2-runtime/thread.md#后端-tls-定位)，脚本 reservation 的取得与释放归 [memory](../L2-runtime/memory/memory.md#脚本分配归属)。标准未处理回调的登记、原样本处理及 UC_ERR_EXCEPTION 通知归 [异常交接](../L2-runtime/execute.md#真实调用返回与异常)，common 不增加第二套现场或收尾协议。

LastError 与 TEB.LastStatusValue 归所属 HOST/GUEST 环境持有，只在[线程上下文切换](../L2-runtime/context.md#线程上下文切换)时采集切出端的即时值并安装切入端的值。32位交接处理 TEB32 字段，64位交接处理 TEB64 字段，不建立逐函数错误快照接口。

handler 内的查询、转换、日志和资源收尾属于对应 API 的处理，沿当前真实调用帧执行，不额外保存恢复错误值，也不为保护错误值切换执行域。API 契约要求设置错误值时直接写当前环境；实际失败的状态在发现处取得后交原有返回或诊断边界。

### 初始化失败

诊断通道建立前，common 私有资源实际初始化失败直接以 STATUS_UNSUCCESSFUL（0xC0000001）终止；通道可用时的分流见 [trace 致命终止](trace.md#致命终止)。样本系统调用错误和普通读取异常沿 Windows 原流程。

## 跨 ABI 的元数据叶锁

实际由 PE32 与 AMD64 共同修改的 region 发布、cache 事件、reservation 链及线程身份元数据使用同一个 `common_leaf_lock_t`。其唯一字段是固定 32 位原子字，0 表示未持有，1 表示已取得；两种 ABI 对同一地址执行 32 位 CAS acquire，归还以 release 存 0。循环仅等待实际持有者，不建立等待队列、额外锁或状态。它替换原 SRWLOCK 的 ABI 依赖，保持原所有者、叶锁保护范围及样本对象同步边界。持锁不分配、不读取 guest、不运行 Unicorn、不切换上下文，不调用可回调 guest 的系统接口。
