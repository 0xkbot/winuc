# 后端初始化、资源与失败处理

本文定义进程期初始化顺序、内部资源与错误值保护、完整地址访问及失败诊断。实现集中在 `src/backend/common/`，模块接口归 `common.h`，共享内部声明与 ABI 局部辅助归该目录的内部头文件。CPU 与系统现场布局见 [CPU 现场](context.md)，实际执行与线程资源见[执行与线程](runtime.md)。

## 后端生命周期

后端的生命周期与进程相同。进程内首次调用[定制接口](runtime.md#c-控制接口) `UC_CTL_WIN_INIT` 时，后端通过 `InitOnceExecuteOnce` 调用 runtime 的唯一初始化回调，完成一次初始化。此后，只有 `UC_CTL_WIN_INIT` 接管的实例与后端自建的内部实例使用 Windows 后端。`uc_open` 打开的实例保持原 Unicorn 行为，不接入后端，也不触发初始化。

后端不提供进程期的整体销毁入口。样本运行后，PEB、已装载模块和真实线程均已改变进程状态，因此一个进程只服务一个样本。进程期后端资源由 Windows 在进程结束时回收；实例资源仍由调用方通过 `uc_close` 释放，已结束线程的资源按 runtime 契约回收。释放实例不结束后端的生命周期。

```mermaid
flowchart LR
    open[首次 UC_CTL_WIN_INIT] --> once[InitOnceExecuteOnce → runtime_backend_init]
    once --> s1[1 common] --> s2[2 trace_init] --> s3[3 平台策略] --> s4[4 region_init]
    s4 --> s5[5 env：静态 TLS 定位、注册 VEH] --> s6[6 time_init] --> s7[7 system / process / hardware 初始化] --> s8[8 WMI / DXGI / native64 登记 → api_init]
    s8 --> s9[9 syscall 服务号表] --> ready[允许 guest 执行]
```

| 步骤 | 动作 | 顺序依据 |
|---|---|---|
| 1 common | `g_page_size`、CONTEXT 布局三项、`g_private_heap`、`g_nt` 私有 NT 入口 | 后续各步的分配、查询与致命路径依赖 |
| 2 [trace_init](trace.md#写入接口) | 建立 `<cwd>\trace`、预开最小故障通道，读取 `g_log_calls` | 此后的致命失败才有记录目的地 |
| 3 平台策略 | 探测一次 ntdll 的 wine_get_version 导出并写入唯一 g_platform_wine，随后 x86 调用 `SetProcessDEPPolicy` 启用 DEP 并关闭 ATL thunk 仿真，不判定结果；两种位数检查 CET 用户态影子栈（[平台约束](exception.md#平台约束)） | CET 前提不满足时在此终止；此步骤先于 region、线程交接及画像状态建立 |
| 4 region | `region_init` 建立模块私有当前表 | region 读取前完成 |
| 5 env | 静态 TLS 定位当前线程记录与 NX 输入；建立[终结与返回边界](runtime.md#终结帧与返回边界)，测量[断点 PC 调整](exception.md#仿真指令故障向-windows-投递)；以 First=1 注册我方 VEH，句柄由所属 ABI 的 context_veh.c 持有 | 先于 guest 执行与首次 NX |
| 6 [time_init](../handlers.md#时间接口) | 取宿主时间基准 | 时间视图先于 guest |
| 7 system / process / hardware | system_init 保存地址空间元数据，process_init 清零 PEB.BeingDebugged / NtGlobalFlag，hardware_init 写画像 NumberOfProcessors | 先于 guest |
| 8 dispatch / api | WMI / DXGI 主动创建真实对象取得固定方法地址、释放临时接口并登记所属 ABI 签名；WoW64 同时登记 memory_register_native / 各 handler 的 register_native 的原生 NT 绑定，再由 [api_init](api.md#注册与填表)登记通知、建立已加载模块的两级符号索引 | 模板先于模块登记建立，装卸通知和实际调用共用 api 所有的索引 |
| 9 syscall | `syscall_init` 建立[各实际 ABI 的服务号表](syscall.md#服务号表)，一次关联已完成的 API 绑定 | API 索引先于服务号表，guest 执行前完成 |

```c
/* runtime 的唯一 InitOnce 回调依次调用 common_init、trace_init、common_platform_init，再建立各模块。
 * common_init 只建立第 1 步基础资源；通道建立前的实际失败直接终止。 */
void common_init(void);
void common_platform_init(void);
```

后端初始化中的资源取得、IO 及已由调用方消费的系统调用结果失败时，沿[致命终止](#致命终止)路径结束，不经 `UC_CTL_WIN_INIT` 返回。第 3 步的 `SetProcessDEPPolicy` 按现有契约直接调用、不判定返回值。第 2 步建立故障通道之前没有记录目的地。后端自有资源与线程记录不在进程结束前统一释放；已终止线程的记录只在下次线程登记时回收（见 [runtime](runtime.md#线程登记与回收)）。

## 初始化与状态

下列状态在后端初始化第 1 步建立，之后进程期有效；`g_log_calls` 由第 2 步 trace 初始化。

```c
typedef uint64_t gaddr_t;        /* 完整 guest 地址；宿主指针仍使用 uintptr_t。 */
extern DWORD g_page_size;      /* 平台初始化从 GetSystemInfo 写入一次。 */
extern DWORD g_allocation_granularity; /* 同次初始化取得；脚本 reservation 的保留边界。 */
/* common 初始化时按目标位数及支持的系统布局写入，进程期只读；分配处与现场转换、安装处读取。 */
extern DWORD g_context_size;                /* 系统布局分配大小，含系统对齐所需余量及适用的 CONTEXT_EX / XSTATE。 */
extern DWORD g_context_flags;               /* 原生安装组：x86 只以 EXTENDED_REGISTERS安装浮点；布局容量另含 FLOATING_POINT和调试组。 */
extern DWORD64 g_context_xstate;             /* 后端支持范围与系统启用范围的交集；用于布局初始化及交接。 */
extern HANDLE g_private_heap;  /* 后端创建并拥有的私有堆。 */
/* 日志模块初始化后只读；只控制 API 调用名称、参数行和结果行。 */
extern bool g_log_calls;

/* 后端自身内部调用的私有 NT 入口：第 1 步从当前 ntdll 取得各函数的系统调用门，
 * 建立只含自身门及必要引用的私有桩，进程期只读；不经 guest 安装的 API hook。
 * 读者：common_query_memory、
 * 现场安装（continue_context / raise_exception）及内部致命路径；memory 撤 X 使用下表 g_native_nt.protect。 */
typedef VOID (NTAPI *common_io_apc_t)(PVOID context, PIO_STATUS_BLOCK status, ULONG reserved);
typedef struct common_nt {
    NTSTATUS (NTAPI *query_virtual_memory)(HANDLE process, PVOID address, MEMORY_INFORMATION_CLASS info_class,
                                           PVOID info, SIZE_T length, PSIZE_T returned);
#if defined(_WIN64)
    NTSTATUS (NTAPI *continue_context)(PCONTEXT context, BOOLEAN test_alert);       /* x64 NtContinue */
#endif
    NTSTATUS (NTAPI *raise_exception)(PEXCEPTION_RECORD record, PCONTEXT context,
                                      BOOLEAN first_chance);                         /* NtRaiseException */
    NTSTATUS (NTAPI *write_file)(HANDLE file, HANDLE event, common_io_apc_t apc, PVOID apc_context,
        PIO_STATUS_BLOCK iosb, PVOID bytes, ULONG size, PLARGE_INTEGER offset, PULONG key); /* 最小故障通道 */
    NTSTATUS (NTAPI *terminate_process)(HANDLE process, NTSTATUS status);           /* 内部致命路径 */
} common_nt_t;
extern common_nt_t g_nt;

/* common 初始化写入的唯一 AMD64 私有 NT 入口表；随后进程期只读。
 * PE32 辅助调用与内嵌 AMD64 实现借用同一字段，不复制入口地址或存根。 */
typedef struct common_native_nt {
    gaddr_t query, allocate, release, protect, flush;
    gaddr_t compare_objects, write_file, terminate_process, query_key;
    gaddr_t continue_context, raise_exception; /* PE32承载的原生AMD64现场安装；x64直接使用g_nt。 */
} common_native_nt_t;
extern common_native_nt_t g_native_nt;
```

CONTEXT 大小、组与有效 mask 的规则统一见[系统布局与复制](context.md#系统布局与复制)。

日志开关、目录与句柄归 [trace](trace.md#职责与输出)，common 不另存路径或产物目录。

## Windows/Wine 平台事实

common.c 唯一持有 bool g_platform_wine。runtime 的唯一 InitOnce 回调在第 3 步 common_platform_init 中，以当前 ntdll 是否导出 wine_get_version 取得平台事实，探测辅助操作保存/恢复 LastError 与 TEB.LastStatusValue。此后直到进程退出只读，runtime/exception.c 消费它选择已有平台异常语义，crypto.c 消费它选择原 033 或真实 032；各消费者不保存副本，不重复探测，不增加初始化步骤。common.h 公开只读借用约束，Windows 在进程结束时回收全局存储。

```c
/* common_platform_init 第3步唯一写入；guest执行前发布，进程期只读。
 * exception/crypto借用平台事实，不另行探测或复制。 */
extern bool g_platform_wine;
```

## 资源与错误值

后端私有堆不与第三方分配器混用。`common_alloc` 从私有堆取得零初始化存储，返回内存由调用方拥有并以 `common_free` 释放；跨接口转移所有权在声明处说明。两者由私有堆所属的承载 ABI 实现提供，HOST 执行帧与 GUEST handler 均可在自身真实调用帧中使用；它们不切换执行域，内部保护当前错误值。`HeapAlloc` 实际失败以 `operation=HeapAlloc`、`STATUS_NO_MEMORY` 沿[致命终止](#致命终止)处理。

```c
/* 承载 ABI、非 VEH；保留当前执行域和错误值，返回私有堆所有权，失败不返回。 */
void *common_alloc(size_t size);
/* 释放本方取得或明确接手的私有堆存储。 */
void common_free(void *p);
```

取得资源的一方负责释放。线程资源与公开实例的寿命归 [runtime](runtime.md#线程登记与回收)，公开执行与分析暂停归 [runtime](runtime.md#执行边界)。

内部 Win32/NT 辅助操作在自身边界保存并恢复可能改变的 LastError 与 TEB.LastStatusValue，包括分配、内部权限操作、对象查询、时间读取、日志 IO 和 NX VEH 链首维护。[环境切换](runtime.md#环境切换) 按切出时的最新值成组保存、安装这两个值。具体 HOOK 直接承接原 API 返回后更新的值，不用保存的旧错误值覆盖真实结果。

WoW64 内嵌 AMD64 辅助实现直接在当前真实调用帧中保护两种 TEB 的四个错误字段，不切换环境，不回写栈字段，也不访问 Uc。四字段存储只借用本次调用；数据来源与当前原生 VEH 所用的真实 TEB32/TEB64 字段一致，平台布局范围见 [WoW64 原生适配](context.md#wow64-原生-amd64-适配契约)。

```c
typedef struct common_errors {
    DWORD last_error;
    NTSTATUS last_status;
    DWORD peer_last_error;
    NTSTATUS peer_last_status;
} common_errors_t;
/* 本次真实调用帧、无锁/分配；native编译同时保护对应TEB32的错误值。 */
common_errors_t common_errors_save(void) UC_ABI(common_errors_save);
void common_errors_restore(common_errors_t saved) UC_ABI(common_errors_restore);
/* 完整句柄原样交私有 NtCompareObjects，仅实际 NTSTATUS 为零时返回 true。 */
bool common_same_object64(uint64_t first, uint64_t second) UC_ABI(common_same_object64);
```

线程登记使用入口保存的错误值，见 [runtime](runtime.md#线程登记与回收)：[CreateFileW](https://learn.microsoft.com/en-us/windows/win32/api/fileapi/nf-fileapi-createfilew) 的 CREATE_ALWAYS 在成功时也设置 LastError，不能采纳内部资源调用留下的值。

## 访存与参数

### 完整 guest 地址与原生 NT 辅助调用

guest 地址使用固定 64 位表示，宿主指针继续使用宿主类型。公共观察、必要拷贝、页面查询和脚本内存接口不通过 PE32 指针截断地址。WoW64 初始化第 1 步由 common 取得自进程读句柄，调用系统 `NtWow64ReadVirtualMemory64` 读取 PEB64、原生 ntdll 及其存根。

第 5 步的原生导出解析继续借用此入口，原生展开表登记且 `__C_specific_handler` 接通后由 common 关闭句柄。第 1 步读取失败时直接终止，第 5 步通过已开启的故障通道记录失败并终止。原生 ntdll 基址来自 Windows 进程环境，common 只保存该系统映像的实际基址，不登记另一套模块生命周期。

```c
/* common 初始化后只读借用；code64选择真实的本进程系统映像，未装载的架构返回0。 */
gaddr_t common_ntdll(bool code64);
/* 本承载线程；仅供后端自身整数/指针参数的原生NT辅助调用，不用于guest API分派。
 * 不进入 GUEST 或回调 guest；对象身份比较可在既定元数据叶锁内调用，页面与拷贝操作遵守各自锁约束。
 * 仅HOST32跨ABI使用；arguments借用count个实际64位参数，原生返回值保持64位。调用帧归当前调用方，WoW64扩展寄存器跨调用保留。 */
typedef struct common_native_stack {
    uint64_t stack_base, stack_limit, deallocation;
    uint32_t guaranteed_stack_bytes;
} common_native_stack_t;
typedef struct common_native_call_frame {
    common_native_stack_t native_stack;
} common_native_call_frame_t;
uint64_t common_native_call64(gaddr_t target, const uint64_t *arguments, size_t count,
    common_native_call_frame_t *frame);
/* 返回 Windows 实际 NT 状态；查询输出采用 64 位系统布局。 */
NTSTATUS common_query_guest(gaddr_t address, MEMORY_BASIC_INFORMATION64 *info);
NTSTATUS common_allocate_guest(gaddr_t *address, uint64_t *size, ULONG type, ULONG protection);
NTSTATUS common_free_guest(gaddr_t *address, uint64_t *size, ULONG type);
NTSTATUS common_protect_guest(gaddr_t *address, uint64_t *size, ULONG protection, ULONG *previous);
typedef struct common_copy_fault {
    NTSTATUS status; /* 本次实际访存异常码。 */
    gaddr_t address; /* Windows异常记录中的实际故障地址。 */
} common_copy_fault_t;
/* 当前 HOST 调用帧、非 VEH、无项目锁；PE32 高地址由初始化第 5 步接通后使用。
 * 直接按给定地址和范围复制；true 表示完整复制，false 定义实际异常 fault。
 * 失败后不消费读取输出，实际写入保留。保护当前错误值。 */
bool common_copy_guest(gaddr_t destination, gaddr_t source, size_t size, common_copy_fault_t *fault);
#if !defined(_WIN64)
/* 第 5 步借用第 1 步系统读取入口解析导出，失败记录后终止。 */
void common_bootstrap_read(void *destination, gaddr_t source, size_t size);
/* 展开表及原生 SEH 接通后，由 common 关闭启动读取句柄。 */
void common_bootstrap_read_close(void);
#endif
void common_copy_from_guest_required(void *destination, gaddr_t source, size_t size);
/* 同样直接写入；失败在本次HOST调用方经memory_copy记录实际异常与故障地址并终止。 */
void common_copy_to_guest_required(gaddr_t destination, const void *source, size_t size);
```

`frame` 由本次调用方的真实 HOST 栈持有，借用至 common 调用返回。`native_stack` 是 8 字节对齐的唯一四字段保存区：三个 64 位字段位于偏移 0、8、16，32 位 GuaranteedStackBytes 位于偏移 24，整体 32 字节。common 汇编入口写入真实 HOST64 栈视图后，临时以当前 HOST32 栈字段安装 TEB64；runtime 只借用同一个 frame 地址。同步 call32 在切到 HOST32 前使用该 HOST64 视图，返回时将 Windows 的即时四字段写回同一保存区。common 最终从此处读取最新值恢复 TEB64，不另留私有旧副本，不根据字段是否变化回滚。临时低地址栈的即时更新仍写回 TEB32。嵌套调用各自持有真实帧；这些帧不取得 Windows 栈的所有权，不分配长期状态，不增加锁。

AMD64 编译版本的内部 NT 辅助操作按真实函数原型直接调用私有入口；PE32 内原生 context 的现场安装、异常投递和 NX 页面查询直接读取同一表中的 `continue_context`、`raise_exception` 和 `query`，不通过 context 配置保存系统 NT 导出。PE32 的 x86 目标、辅助操作和 HOST 续行同样使用原生安装，不调用 WoW64 的 x86 `NtContinue` 改变真实 APC 返回关系。x64 承载的现场安装使用 `g_nt`，不另外生成这两个原生安装存根。只有 HOST32 跨 ABI 调用按实际参数数量使用桥，不在同 ABI 中构造通用参数帧。

查询、分配、释放、改权和复制接口在各自内部保护当前错误值，不取得项目锁，也不执行 guest 指令。`common_native_call64` 只完成本次 HOST 内部调用，错误值由使用它的具体辅助操作保护。普通参数访问与 guest 指令探测仍由所属路径处理；观察读取未取得完整内容时不消费输出，必要拷贝实际失败进入既有 `memory_copy` 致命边界。WoW64 的 x86 辅助调用与原生 AMD64 调用使用各自系统 ABI，64 位适配代码位于后端自身的 `.text`，不装载额外的 64 位 DLL，也不建立 RPC、会话或替代调度。

这些读写接口直接复制本进程内存。原生 x64 及 PE32 能直接表达的地址范围使用本 ABI 的独立字节复制帧；PE32 高地址范围通过 `common_native_call64` 进入自有 AMD64 函数，以完整指针复制。

复制路径在自己的真实调用帧中通过 Windows SEH 处理 AV、分页读失败及 guard 异常，将实际异常码与故障地址写入调用方本次栈上的 `fault` 后返回 false；其余异常交给 Windows 继续处理。PE32 普通路径保护 TEB32 的错误值，高地址辅助函数同时保护 TEB32/TEB64 的四个错误字段。这些接口不依赖活动 Uc 或 GUEST 执行帧。

复制接口按目标地址和长度访问，权限转换由相应调用方负责。脚本内存接口按[接管内存接口](memory.md#接管内存接口)在复制外围取得和归还本次权限；门帧、线程及内存 handler 的必要输出直接写入；实际保护阻止写入时，进入既有 `memory_copy` 致命边界。PE32 高地址的运行期复制使用第 5 步已登记的原生展开表。

Windows SEH 及展开表的依据见 [try-except](https://learn.microsoft.com/en-us/cpp/cpp/try-except-statement)和 [RtlAddFunctionTable](https://learn.microsoft.com/en-us/windows/win32/api/winnt/nf-winnt-rtladdfunctiontable)。

```mermaid
flowchart LR
    consumer{本次实际消费} -->|我方现场交接 / 门帧构造 / 已承担干预的收束| required[本进程必要内存拷贝]
    required -->|实际完成| action[交接或本次结果提交]
    required -->|实际失败或部分完成| fatal[内部最小致命路径]
    consumer -->|API 参数或名称日志| observe[观察读取]
    observe -->|完整读取| log[格式化已取得的值]
    observe -->|实际未取得| omit[不消费此次观察，原调用继续]
    consumer -->|原 API 普通参数 / 返回槽 / 输出访问| native[原 Windows 函数按 ABI 消费，保留返回或原生异常]
    consumer -->|仿真指令实际访存| emu[由 emu 执行；实际故障交 env 投递 Windows]
```

```c
/* 当前进程完整地址的唯一观察读取；普通指针按 (gaddr_t)(uintptr_t) 转入。
 * 不需要活动执行帧，非 VEH、无项目锁；不改保护或消费 guard，保护当前错误值。
 * true 时 destination 恰好是请求长度 size 的完整内容。
 * false 只表达本次实际观察读未完整完成；destination 不作为可用结果，
 * 调用方不得读取其任何字节，只能按本次观察未取得处理，走 omit 分支。 */
bool common_observe_read_guest(void *destination, gaddr_t source, size_t size) UC_ABI(common_observe_read_guest);
/* 本进程内的必要拷贝：仅用于现场交接、门帧及既定干预收束。
 * 不用于日志观察、原 API 的普通参数或 uc_mem_read / uc_mem_write。
 * 无分配/项目锁，非 VEH；通过独立字节复制帧直接复制，不查询页面、不改权。
 * 实际 AV、分页读失败或 guard 异常在局部 Windows SEH 过滤器中记录并终止。
 * source / destination 仅本次借用；不建立进程句柄、在途状态或完成量协议。 */
void common_copy_required(void *destination, const void *source, size_t size);
```

观察读取用于 [格式化参数日志](trace.md)，包括指针指向的字符串和复杂结构体，以及 MEM HOOK 的本次必要输入观察；失败仅影响本次打印或本次观察，原调用继续，不改原 API 行为。

`common_observe_read_guest` 通过 `common_query_guest` 查询当前进程中覆盖请求范围的实际内存区间，保护当前错误值。在复制任何字节之前完成整段页状态判定；查询失败或遇到 `PAGE_GUARD`、`PAGE_NOACCESS`、未提交的区间时，整次不复制、不改写 `destination`，返回 false。

其余范围交 `common_copy_guest` 按完整地址实际复制，实际访存异常返回 false，调用方不消费输出。PE32 无法直接表达的范围由既有 AMD64 复制路径处理；宿主指针与 guest 地址不建立两套观察算法。观察读取不调用任何改权操作，也不为读取临时改变页保护。

不得以实际访问代替 guard 页状态判定：guard 是一次性状态，试访问已经将其消费，样本随后看不到本应属于自己的 guard 违例；这是改变样本行为，不是读取失败。

必要拷贝的宿主指针路径由 `common_copy_required` 直接复制；完整地址读取与写回均使用 `common_copy_guest`，失败记录实际访存异常及故障地址。其失败边界只服务后端已确定的现场交接、门帧构造及已承担干预的收束，不作为原 API 参数或输出的预检。原函数对普通参数、返回槽和输出指针的实际访问由真实 ABI 和 Windows 执行，其返回失败或原生异常不进入该致命分支。

仿真指令的实际读、写和取指故障，由 emu 作为同一次访问故障上报。emu 通过 [GUEST 探测](memory.md#真实地址访存模型)取得 Windows 实际访问的结果；页状态查询失败的页也按此处理。env 按[异常交接的异常类别与字段](exception.md#仿真指令故障向-windows-投递)在样本环境中向 Windows 投递；guard 与栈增长失败分别投递各自异常，不混为 AV，也不另报查询故障。

## 系统入口与对象身份

平台初始化仅取得实际需要的系统入口。内部终止、页查询、改权、故障文件写入和对象比较不经过 guest 安装的 API hook；guest 请求仍使用当前 Windows 入口及其真实行为。为内部必需动作保留的私有 NT 桩只含自身门及必要引用，不复制普通函数或整个模块。

```c
/* 初始化后、含 VEH；无分配/项目锁，返回实际系统调用状态。 */
NTSTATUS common_query_memory(const void *address,
                             MEMORY_BASIC_INFORMATION *info);
/* 通过 NtCompareObjects 判断实际对象；不额外要求 guest 的 QUERY 权限。
 * 比较不改变普通 API 后续系统操作及其结果。 */
bool common_same_object(HANDLE first, HANDLE second);
```

页查询与内部撤 X 直接使用当前进程伪句柄 `(HANDLE)-1`，不复制并保存自进程句柄。查询指定当前进程的依据见 [ZwQueryVirtualMemory](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/ntifs/nf-ntifs-zwqueryvirtualmemory)。

必要拷贝的实际异常由 Windows [SEH](https://learn.microsoft.com/en-us/cpp/cpp/try-except-statement) 提供记录；只处理本次复制的实际访存异常，不安装额外 VEH，也不包围原 Windows 调用。

必要拷贝和完整地址复制使用不内联的 `copy_bytes` 字节复制帧，代码页比较保留实际 `memcmp` 调用。实际访存异常沿这些真实调用帧进入所属局部 SEH，不另建处理器或转移协议。各文件所需的编译选项及其 CMake 作用域见 [编译模式与关键选项](../guide.md#编译模式与关键选项)。

## 致命终止

```mermaid
flowchart LR
    failed[运行时实际内部失败] --> fixed[发现处 common 生成固定单行写 runtime-fault.log，无堆 / CRT / 通用格式化]
    fixed --> boundary{可经接口返回？}
    boundary -->|是：如 UC_CTL_WIN_INIT 的实际失败| returned[common_failure_record 返回后，调用方按接口返回 uc_err]
    boundary -->|否| terminate[common_failure_fatal 沿内部原生终止路径结束]
    guest[guest 指令故障：栈溢出 / guard / 除零等样本侧异常] --> windows[恢复 guest 环境后交 Windows 异常分派，不进入后端致命路径]
    api[普通 API 的实际失败] --> result[保留原返回值或 Windows 异常]
```

故障通道建立后，后端自身的实际失败使用同一条诊断路径。无论失败发生在普通路径、VEH、汇编交接、必要访存、线程登记前后，还是 `trace_log` 自身写入时，都在发现处由 common 生成下文定义的固定单行，并交给预开的最小通道 `runtime-fault.log`。记录后，致命失败终止进程；可经接口返回的失败，例如 [UC_CTL_WIN_INIT](loader.md#接口) 装载失败，由调用方返回 `uc_err`。

`trace_log` 只写行为日志，不承担诊断，因此不存在诊断递归。故障通道成功打开前没有记录目的地：私有终止入口尚未建立时直接 fast-fail，建立后直接调用该入口终止；不调用记录函数。trace_init 在本次调用栈构造路径并打开通道，此后才通过私有堆保存长期目录。

```c
/* 一次后端自身实际失败的定位字段；调用点栈上局部，只借用至函数返回。 */
typedef struct common_failure {
    const char * __ptr64 operation;   /* 发现处实际失败的调用名，静态 ASCII */
    uint64_t    status;      /* NTSTATUS 低 32 位，或系统定义的实际失败码 / 返回值 */
    const char * __ptr64 reason;      /* 静态原因文本；NULL 不输出 */
    uint32_t    present;     /* COMMON_FAILURE_PC / _SP / _ADDRESS / _SIZE / _TRANSFERRED 位：选择输出的可选标量 */
    gaddr_t     pc, sp, address;
    uint64_t    size, transferred;
} common_failure_t;

/* 任意线程与执行边界（含 VEH 与汇编交接），不取得项目锁；不用堆、CRT 或通用格式化，保留 LastError 与 TEB.LastStatusValue。
 * 生成一行并交 trace_runtime_fault 同步写入后返回；最小通道 IO 失败直接终止。 */
void common_failure_record(const common_failure_t *failure);
/* 同上写入后以 STATUS_UNSUCCESSFUL（0xC0000001）终止本进程，不返回；诊断 status 不充当退出状态。 */
__declspec(noreturn) void common_failure_fatal(const common_failure_t *failure);
```

两个编译版本共用 common_fault.c 的同一固定故障行构造、写入和终止算法。common_failure_fatal 在本次 ABI 内调用 trace_runtime_fault，同步写唯一故障文件，再使用该 ABI 的私有 NtTerminateProcess 以 STATUS_UNSUCCESSFUL 终止；不依赖 guest 可修改的 NT 导出，不另建文件、缓冲队列或故障通道。

该路径无 CRT、堆或项目锁，记录借用至终止；原生 landing 的 NtContinue 实际返回、线程 Get/Set 系统布局建立失败和首次原生栈建立失败均在发现处调用同一基本接口，不转交 C32。

无法继续执行、完成现场交接或维持我方 NX 时终止，不包装为 guest 参数错误或成功。Unicorn 公开接口可返回的结果继续使用既有 `uc_err` 契约；不以致命路径替代原有可返回结果。诊断只在发现处记录一次，上层不重复。

最小记录为纯文本单行：`runtime_failure operation=<静态名> status=0x<16 位小写十六进制>`，可选字段按 ` reason=<静态文本> pc=0x.. sp=0x.. address=0x.. size=0x.. transferred=0x..` 的顺序追加，以 `\n` 结束，写入后端初始化时预开的最小通道 `<cwd>\trace\runtime-fault.log`（见 [trace 写入接口](trace.md#写入接口)）。下列仅为格式示例，不是运行证据：

```text
runtime_failure operation=NtRaiseException status=0x00000000c000000d
runtime_failure operation=memory_copy status=0x00000000c0000005 address=0x0000000140001000 size=0x0000000000000010
```

| 实际失败边界 | 固定字段及来源 |
|---|---|
| 后端为自身故障投递或其它交接动作发起的安装 NT 调用实际返回，含 `NtContinue` / `NtRaiseException` | `operation=context_install` 表示普通现场安装或投递返回；断点投递测量使用 `operation=NtRaiseException`。`status` 均取本次实际返回状态 |
| 无法完成已确认的我方 NX 交接 | `operation` 为发现处实际失败的调用名，`status` 为其实际状态；`reason` 为发现处静态原因；`pc`、`sp` 取本次 CPU 输入或交接 `CONTEXT` |
| 本进程必要拷贝发生实际访存异常 | `operation=memory_copy`；`status` 与 `address` 取 Windows 异常记录，`size` 为本次拷贝长度；失败即终止，不报告无法确定的完成量 |
| `UC_CTL_WIN_INIT` 创建 guest 栈失败 | `operation=RtlCreateUserStack`，`status` 取原始 NTSTATUS。先写入 `runtime-fault.log`，再释放本次实例资源并返回 `UC_ERR_NOMEM` |
| 其余后端自身调用的实际失败（初始化第 3 步起、线程登记、普通路径、可返回接口的失败） | `operation` 为发现处实际失败的调用名，`status` 为其实际状态；需要定位对象时加 `reason` 或 `address` / `size` |
| `trace_log` 自身写线程日志失败 | `operation=NtWriteFile`，`status` 为原 NTSTATUS，`size`、`transferred` 为本段请求与 IOSB 的实际完成字节数 |

这些字段只用于定位本次实际内部失败，不增加失败种类或异常归属判断。样本显式请求的 NtContinue、NtRaiseException 等沿原 Windows 路径执行；它们返回失败或产生原生异常时，不因函数与内部交接入口同名就归入后端交接失败。

`operation`、`reason` 只使用调用点已知的静态 ASCII 字面量，不读取 guest 字符串。地址与 PC/SP 来自 `gaddr_t`，长度与完成量来自 `SIZE_T`；这些值按无符号值零扩展后，输出为 `0x` 加 16 位小写十六进制。NT 调用的 `status` 取 `NTSTATUS` 低 32 位，Win32 调用定义扩展错误时，`status` 取 `GetLastError`；Add/Remove VEH 只定义失败返回值时，记录该实际返回值。上述状态值均按同一格式输出。每行以一个 `\n` 结束，不附普通线程日志的 tid/t 前缀。

初始化时，若 trace 目录或最小通道本身无法建立，则没有记录目的地，后端直接沿内部原生终止路径结束。

common 在调用点的固定局部缓冲中写入静态文本和标量，将完整字节及长度交 [trace_runtime_fault](trace.md#写入接口) 同步写入；缓冲只活到该调用返回。最小通道 IO 失败直接终止，不递归记录自身失败。

最小故障通道通过私有 NtWriteFile 使用同步文件句柄及本次 IOSB；实际失败或完成量不足直接终止，不递归记录。同步写入与完成量依据 [NtWriteFile](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/ntifs/nf-ntifs-ntwritefile)。
