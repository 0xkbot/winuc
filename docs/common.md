# 公共类型与 Windows 平台能力

本文定义后端基础初始化、CONTEXT/XSTATE 布局、私有资源、错误值保护与致命路径。内部声明归 common.h；执行现场的所有者与交接时序见 [runtime](runtime.md)。

## 后端生命周期

后端的生命周期与进程相同。进程内首次调用[定制接口](runtime.md#定制接口) `UC_CTL_WIN_INIT` 时，后端通过 `InitOnceExecuteOnce` 调用 runtime 的唯一初始化回调，完成一次初始化。此后，只有 `UC_CTL_WIN_INIT` 接管的实例与后端自建的内部实例使用 Windows 后端。`uc_open` 打开的实例保持原 Unicorn 行为，不接入后端，也不触发初始化。

后端不显式释放：样本运行后，PEB、已装载模块和真实线程均已改变进程状态，因此一个进程只服务一个样本。后端自有资源与 Windows 对象在进程结束时由 Windows 回收。接管实例仍由调用方以 `uc_close` 释放，释放实例不结束后端的生命周期。

```mermaid
flowchart LR
    open[首次 UC_CTL_WIN_INIT] --> once[InitOnceExecuteOnce → runtime_backend_init]
    once --> s1[1 common] --> s2[2 trace_init] --> s3[3 平台策略] --> s4[4 region_init]
    s4 --> s5[5 env：TLS 索引、注册 VEH] --> s6[6 time_init] --> s7[7 system / process / hardware 初始化] --> s8[8 WMI / DXGI / native64 登记 → api_init]
    s8 --> s9[9 syscall 服务号表] --> ready[允许 guest 执行]
```

| 步骤 | 动作 | 顺序依据 |
|---|---|---|
| 1 common | `g_page_size`、CONTEXT 布局三项、`g_private_heap`、`g_nt` 私有 NT 入口 | 后续各步的分配、查询与致命路径依赖 |
| 2 [trace_init](trace.md#写入接口) | 建立 `<cwd>\trace`、预开最小故障通道，读取 `g_log_calls` | 此后的致命失败才有记录目的地 |
| 3 平台策略 | x86 调用 `SetProcessDEPPolicy` 启用 DEP 并关闭 ATL thunk 仿真，不判定结果；两种位数检查 CET 用户态影子栈（[平台约束](exception.md#平台约束)） | 不满足即无法建立 NX 接管，先于任何状态建立 |
| 4 region | `region_init` 建立模块私有当前表 | region 读取前完成 |
| 5 env | `TlsAlloc` 取得 `runtime_thread_tls`；建立[终结与返回边界](runtime.md#终结帧与返回边界)，测量[断点 PC 调整](exception.md#仿真指令故障向-windows-投递)；以 First=1 注册我方 VEH，句柄由所属 ABI 的 context_veh.c 持有 | 先于 guest 执行与首次 NX |
| 6 [time_init](handlers/time.md#接口) | 取宿主时间基准 | 时间视图先于 guest |
| 7 system / process / hardware | system_init 保存地址空间元数据，process_init 清零 PEB.BeingDebugged / NtGlobalFlag，hardware_init 写画像 NumberOfProcessors | 先于 guest |
| 8 dispatch / api | WMI / DXGI 主动创建真实对象取得固定方法地址、释放临时接口并登记所属 ABI 签名；WoW64 同时登记 memory_register_native / 各 handler 的 register_native 的原生 NT 绑定，再由 [api_init](api.md#注册与填表)登记通知、建立已加载模块的两级符号索引 | 模板先于模块登记建立，装卸通知和实际调用共用 api 所有的索引 |
| 9 syscall | `syscall_init` 建立[两种ABI服务号表](syscall.md#服务号表)，一次关联已完成的API绑定 | API索引先于服务号表，guest执行前完成 |

```c
/* runtime 的唯一 InitOnce 回调依次调用 common_init、trace_init、common_platform_init，再建立各模块。
 * common_init 只建立第 1 步基础资源；通道建立前的实际失败直接终止。 */
void common_init(void);
void common_platform_init(void);
```

后端初始化的任一步实际失败时，均沿[致命终止](#致命终止)路径结束，不经 `UC_CTL_WIN_INIT` 返回；第 2 步之前没有记录目的地。后端自有资源与线程记录不在进程结束前统一释放；已终止线程的记录只在下次线程登记时回收（见 [runtime](runtime.md#线程登记与回收)）。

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
/* 日志模块初始化后只读；只控制 API 参数打印。 */
extern bool g_log_calls;

/* 后端自身内部调用的私有 NT 入口：第 1 步从当前 ntdll 取得各函数的系统调用门，
 * 建立只含自身门及必要引用的私有桩，进程期只读；不经 guest 安装的 API hook。
 * 读者：common_query_memory / common_same_object、
 * 现场安装（continue_context / raise_exception）及内部致命路径；memory 撤 X 使用下表 g_native_nt.protect。 */
typedef VOID (NTAPI *common_io_apc_t)(PVOID context, PIO_STATUS_BLOCK status, ULONG reserved);
typedef struct common_nt {
    NTSTATUS (NTAPI *query_virtual_memory)(HANDLE process, PVOID address, MEMORY_INFORMATION_CLASS info_class,
                                           PVOID info, SIZE_T length, PSIZE_T returned);
    NTSTATUS (NTAPI *continue_context)(PCONTEXT context, BOOLEAN test_alert);       /* NtContinue */
    NTSTATUS (NTAPI *raise_exception)(PEXCEPTION_RECORD record, PCONTEXT context,
                                      BOOLEAN first_chance);                         /* NtRaiseException */
    NTSTATUS (NTAPI *write_file)(HANDLE file, HANDLE event, common_io_apc_t apc, PVOID apc_context,
        PIO_STATUS_BLOCK iosb, PVOID bytes, ULONG size, PLARGE_INTEGER offset, PULONG key); /* 最小故障通道 */
    NTSTATUS (NTAPI *compare_objects)(HANDLE first, HANDLE second);
    NTSTATUS (NTAPI *terminate_process)(HANDLE process, NTSTATUS status);           /* 内部致命路径 */
} common_nt_t;
extern common_nt_t g_nt;

/* common 初始化写入的唯一 AMD64 私有 NT 入口表；随后进程期只读。
 * PE32 辅助调用与内嵌 AMD64 实现借用同一字段，不复制入口地址或存根。 */
typedef struct common_native_nt {
    gaddr_t query, allocate, release, protect, flush;
    gaddr_t compare_objects, write_file, terminate_process, query_key;
} common_native_nt_t;
extern common_native_nt_t g_native_nt;
```

CONTEXT 大小、组与有效 mask 的规则统一见[系统布局与复制](#系统布局与复制)。

日志开关、目录与句柄归 [trace](trace.md#职责与输出)，common 不另存路径或产物目录。

## 资源与错误值

```mermaid
flowchart LR
    init[后端内部初始化] --> heap[HeapCreate 私有堆]
    heap --> record[登记线程记录和身份句柄]
    record --> log[本线程接入时取得线程日志]
    stack[首次建立线程根时取得 HOST 栈] --> root[创建内部 Uc 并将线程根登记到同一记录]
    root --> ended[后续登记发现线程句柄已 signaled]
    log --> ended
    record --> ended
    ended --> remove[从线程索引摘除记录并释放线程表锁]
    remove --> owned{已建立线程根？}
    owned -->|是| release[关闭内部 Uc 并释放 HOST 栈]
    release --> free[关闭已打开的日志和身份句柄，释放线程记录]
    owned -->|否| free
```

后端私有堆不与第三方分配器混用，取得资源的一方释放，跨接口转移所有权在声明处说明。线程资源与公开实例的寿命归 [runtime](runtime.md#线程登记与回收)，公开执行与分析暂停归 [runtime](runtime.md#执行边界)。

内部 Win32/NT 辅助操作在自身边界保存并恢复可能改变的 LastError 与 TEB.LastStatusValue，包括分配、内部权限操作、对象查询、时间读取、日志 IO 和 NX VEH 链首维护。[环境切换](runtime.md#环境切换) 按切出时的最新值成组保存、安装这两个值。具体 HOOK 直接承接原 API 返回后更新的值，不用保存的旧错误值覆盖真实结果。

WoW64 内嵌 AMD64 辅助实现直接在当前真实调用帧中保护两种 TEB 的四个错误字段，不切换环境，不回写栈字段，也不访问 Uc。四字段存储只借用本次调用；数据来源与当前原生 VEH 所用的真实 TEB32/TEB64 字段一致，平台布局范围见 [WoW64 原生适配](#wow64-原生-amd64-适配契约)。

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

## CONTEXT 访问

WoW64 的初始 CPU 环境由当前真实线程提供：TEB32、TEB64、用户段选择子、段限长与访问属性进入一次性的 `runtime_x86_platform_t`，由 Unicorn 的首次 CPU 初始化消费。平台值不构成第二份执行现场。x86 承载程序中的原生身份采集入口只读取当前原生 TEB 与选择子，返回原调用帧；不调用样本，不改变系统模块。

Uc CPU 是公开寄存器、hook 修改、线程 Get/Set 及实际执行的唯一权威来源。Windows CONTEXT 只用于交接格式、每层 HOST 续行，以及线程 handler 调用栈上的临时转换。NX 输入由 Windows 本次真实现场转换为固定 CPU 传输格式，存于后端自有静态线程记录。线程 Set 在本次 handler 内将请求组写入目标虚拟 CPU，不保留已发布副本或待应用状态；具体时序见[线程控制](handlers/thread.md#控制流操作时序)。

```mermaid
flowchart LR
    cpu[当前 Uc CPU / 公开寄存器 / hook] --> export[导出到本次调用帧 guest_context]
    nx[Windows 本次 NX 原始 CONTEXT] --> replace[完整替换支持组，清除缺席旧状态]
    replace --> cpu
    cpu --> local[Get/Set 调用栈临时 CONTEXT]
    set[线程 Set 的所选组] --> local
    local --> cpu
    export --> native[NtContinue / NtRaiseException 安装]
    capture[本层 HOST 调用帧 host_context] --> restore[NX landing 恢复 host_env 后 NtContinue]
    restore --> continuation[恢复本次 context_enter_guest 的 C 续行]
```

### 系统布局与复制

两种位数使用同一套系统布局流程，均令 `g_context_xstate = GetEnabledXStateFeatures() & (XSTATE_MASK_LEGACY | XSTATE_MASK_AVX)`。`g_context_flags` 选择 CONTROL、INTEGER、SEGMENTS、XSTATE；x64 还包含 FLOATING_POINT，WoW64 x86 则包含 EXTENDED_REGISTERS、不包含 FLOATING_POINT，避免同时安装未同步的 FNSAVE 初值与实际 FXSAVE。两种位数都不安装调试组。后端只承担 legacy x87/SSE 与 AVX；AVX-512、AMX 不进入分配或交接范围。

初始化所用的最大组为 `g_context_flags | CONTEXT_FLOATING_POINT | CONTEXT_DEBUG_REGISTERS`，`g_context_size` 按同一全集及所选 XSTATE 计算，使临时 Get/Set 缓冲能够复制调试组。后端先调用 `InitializeContext2` 取得所需大小，再在各所有者提供的存储中调用它，取得实际 CONTEXT 指针及对齐布局。最终安装 guest 现场前，后端将请求组收窄为实际 `ContextFlags`，保留初始化所得的布局容量，不自行推算 CONTEXT_EX 偏移或压缩 XSTATE 大小。

[InitializeContext2](https://learn.microsoft.com/en-us/windows/win32/api/winbase/nf-winbase-initializecontext2) 建立系统布局与 flags，基本 CONTEXT 的其余内容未定义。`LocateXStateFeature` 定位各组件，`GetXStateFeaturesMask` 读取有效组，`SetXStateFeaturesMask` 选择请求或安装组。硬件 XSAVE 缓冲与 Windows CONTEXT 的连续布局不同，不能把前者直接覆盖到后者。依据为 [LocateXStateFeature](https://learn.microsoft.com/en-us/windows/win32/api/winbase/nf-winbase-locatexstatefeature)：组件须由该接口定位，不保证相邻组件的间距。[GetXStateFeaturesMask](https://learn.microsoft.com/en-us/windows/win32/api/winbase/nf-winbase-getxstatefeaturesmask) 则明确，缺席位表示处理器初态，相应组件字节未定义。

`common_context_init` 只建立安装及 Get/Set 所需的系统布局，不设置寄存器值。NX 捕获把 Windows 有效组转换为 `runtime_cpu_state_t`，可见缺席组取处理器初态，AVX 缺席时可见上半部取零。WoW64 x86 的 CONTEXT 不表示 R8–R15、XMM8–15 与 YMM8–15，这些槽沿本次切入前的 Uc 输入保留，不因 32 位格式缺席而清零；不为保存 NX 输入建立扩展 CONTEXT 副本。转换结果只服务本次交接，不取代 Uc CPU。

```c
/* 调用方提供 common_context_storage_size() 字节；返回本次 ABI 的系统 CONTEXT 指针，存储寿命归调用方。 */
size_t common_context_storage_size(void) UC_ABI(common_context_storage_size);
CONTEXT *common_context_init(void *storage) UC_ABI(common_context_init);
```

CPU 导出将完整受支持状态写入本次安装 CONTEXT；线程 Set 的部分复制仍由实际 handler 使用系统 CopyContext，保留未请求组。XSTATE 组件继续经系统接口定位，不能自行推算偏移。

AMD64 的 CPU 与基础 CONTEXT 字段映射由 runtime 的同一份内部实现提供，分别编译进 x64 后端和 PE32 内嵌的 AMD64 代码。映射只承担 UC 寄存器表示与 Windows 字段之间的转换；NX 捕获仍按实际有效组初始化缺席状态，GUEST 安装使用安装组，线程 Get/Set 使用本次请求组。Windows CONTEXT 之间的组复制交系统 CopyContext / RtlCopyContext；后端不重复实现基础组选择规则。[CopyContext](https://learn.microsoft.com/en-us/windows/win32/api/winbase/nf-winbase-copycontext) 定义了按请求组和源有效组复制、保留未请求目标内容的语义。

FXSAVE 与 FNSAVE 的表示转换继续由后端完成：x87 完整 tag 与压缩 tag、80 位寄存器、控制/状态及 FIP/FDP 的形状不同，系统布局复制不能替代这些 CPU 语义转换。x86 同时出现 FLOATING_POINT 与 EXTENDED_REGISTERS 时，真实 x87/SSE 状态以 FXSAVE 表示为权威；单独 Set 浮点组时，后端按[线程控制](handlers/thread.md#控制流操作时序)转换，保留未请求的 SSE/AVX 状态。两种位数的 XSTATE 交接均不改变 Unicorn 的指令支持范围。

x64 顶层 `CONTEXT.MxCsr` 同样属于 FLOATING_POINT 组的实际内容，不能只复制 `FltSave.MxCsr`。在现场转换和线程 Get/Set 的 guest 实际访存边界，若系统 `CopyContext` 成功，且请求和源均包含该组，后端还须从同一权威源复制顶层 `MxCsr`。未选择浮点组时保留目标值，不增加状态或平台分支。

本机 Wine 11 `/opt/wine-stable/lib/wine/x86_64-windows/kernelbase.dll!CopyContext`（RVA `0x12db0`，转 `ntdll.dll!RtlCopyContext` RVA `0x1cfc0`）的行为如下：源中的两个字段均为 `0x1d84`，复制 FLOATING_POINT 或完整安装组后，调用返回成功，但只有目标 `FltSave.MxCsr` 改为 `0x1d84`，顶层字段仍为旧值 `0x1f80`。不经复制而直接调用 `NtRaiseException` 时，实际 VEH 取得的两个字段均为输入值 `0x1d84`。这一观察说明，系统布局复制之外仍须复制该公开结构字段，不能把复制时丢失字段误判为投递原语的限制。

### 现场安装与续行原语

`NtContinue(context, FALSE)` 在本线程安装指定现场；`NtRaiseException(record, context, TRUE)` 以指定现场进行首次机会分派。真实 API、callback 和正式异常投递的 GUEST 输入使用实际 HOST 调用帧上的系统扩展布局，HOST 续行使用基础 CONTEXT。现场所有权与接口见 [runtime](runtime.md#现场存储)，异常记录有效期见[异常投递](exception.md#仿真指令故障向-windows-投递)。

权限触碰、整数值访问及 CAS 辅助指令只借用本次 Uc 的 SP、EFLAGS 和实际执行 ABI，以基础 CONTEXT 安装 CONTROL、INTEGER、SEGMENTS 所需字段及本次操作数，不建立扩展布局或导出、安装 guest FP/XSTATE。辅助异常只返回真实异常事实与整数结果，完成边界采集即时 TEB 后恢复 HOST；不把辅助 CPU 导回 Uc。未被用户 hook 消费的故障，由正式投递路径重新读取完整 guest CPU。辅助安装、真实 guest 安装和 HOST ABI 续行的范围各由其实际消费者决定；探测的 TF、线性地址和系统段要求归 [runtime 的真实地址访存模型](runtime.md#真实地址访存模型)。

HOST 续行使用本层调用帧中的基础 `CONTEXT`，只保存 C ABI 要求的寄存器、栈和浮点环境，不建立扩展布局，也不采集 AVX。系统 `RtlCaptureContext` 保存基础现场，薄入口修正 PC/SP、x86 BP 及恢复时的返回值。x86 只补充系统 Capture 未保存的 x87 控制字与 MXCSR，将它们写入基础 CONTEXT 的 ExtendedRegisters。其余易失浮点组使用该调用帧经清零构造的空 x87 / 易失寄存器表示，不再采集整份硬件 FXSAVE。

x64 的易失组、YMM 上半部及 MXCSR 状态位不属于 HOST 跨调用保存义务，依据为 [x64 调用约定](https://learn.microsoft.com/en-us/cpp/build/x64-calling-convention#callercallee-saved-registers)；x86 非易失通用寄存器的要求见[参数传递约定](https://learn.microsoft.com/en-us/cpp/cpp/argument-passing-and-naming-conventions)。guest CPU 的完整 FP/XSTATE 安装与导入保持原契约，不能将 HOST 保存范围的收窄应用于 guest。

Wine 11.0 PE32 `ntdll.dll!RtlCaptureContext` 的模块实现按 EBP 帧取得 PC/SP，不保存 FP；同版本 x64 实现执行 FXSAVE。因此 x86 薄 ABI 入口补充 x87 控制字与 MXCSR，HOST 不使用完整 XSTATE。公开原生返回的完整现场采集归 [runtime](runtime.md#终结帧与返回边界)。

安装前，后端先写入目标 TEB 字段，随后立即在来源 SP 上调用安装现场的 NT stub，直接使用本次目标 CONTEXT。这构成一段明确的“目标 TEB / 来源 SP”短窗口：窗口内只执行完成该 NT 调用所需的 ABI 指令及系统 stub，不运行 Unicorn、guest 或其它辅助 API。安装 GUEST 现场和 NX 恢复 HOST 时均遵守此限制；NT 调用若实际返回，则沿现有最小致命路径处理。窗口之外，真实 TEB 与活动栈对应。样本栈的覆盖规则和 CFG 前提见 [runtime 栈视图](runtime.md#栈视图)及[平台约束](exception.md#平台约束)。Wine 的 FP 现场处理见 [Wine 11 新 WoW64 现场修复](exception.md#wine-11-新-wow64-现场修复)。

原生 NX landing 恢复 HOST 和首次原生 landing 安装新 HOST 栈时，来源 TEB32/TEB64 字段由本次真实 C64 帧的局部存储持有。切换目标字段前先读取当前来源视图；NtContinue 若实际返回，先以直接字段写回恢复两种来源视图，再运行原生故障行构造与终止。来源副本仅用于该次失败返回，不发布、不修改目标续行字段；正常安装仍由 Windows 直接恢复目标现场。

### 后端执行栈

后端新建的执行栈使用当前系统模块导出的 `RtlCreateUserStack` / `RtlFreeUserStack` 配对分配和释放。这两个调用直接放在取得与释放资源的位置，不增加资源转发层；所有者与真实入口的生命周期见 [runtime](runtime.md#现场存储)。初始化取系统返回的 `INITIAL_TEB.StackBase`、`StackLimit`、`StackAllocationBase`，其中最后一项安装到 TEB.DeallocationStack。

Windows 维护实际栈增长与 StackLimit。runtime 切出时保存其即时值，切入时恢复，不用创建时的快照覆盖已增长的现场。普通代码页及 guest 自行请求的 VirtualAlloc 不属于此替换范围。

本机实际模块的导出观察如下。Windows 模块版本为 `10.0.22621.6060`，Wine 模块版本为 `11.0`；RVA 均相对各自的映像基址：

| 模块 | RtlCreateUserStack | RtlFreeUserStack |
|---|---|---|
| Windows `SysWOW64/ntdll.dll` | `0x76570` | `0xb55b0` |
| Windows `System32/ntdll.dll` | `0x827c0` | `0x87b40` |
| Wine `/opt/wine-stable/lib/wine/i386-windows/ntdll.dll` | `0x1deb0` | `0x24860` |
| Wine `/opt/wine-stable/lib/wine/x86_64-windows/ntdll.dll` | `0x200a0` | `0x26620` |

本项依据仅涉及实际导出及栈建立、释放的职责，不据此宣称 Wine 11 会减少提交量或自动按需增长。执行期间的样本 guard、栈增长及 TEB 交接仍按[异常交接](exception.md#栈增长与栈溢出)执行。

后端不采用 Fiber：[Microsoft Fibers](https://learn.microsoft.com/en-us/windows/win32/procthread/fibers) 定义 FLS 随 Fiber 切换；本机 Wine 11 PE32 `kernelbase.dll!SwitchToFiber`（`/opt/wine-stable/lib/wine/i386-windows/kernelbase.dll`，RVA `0x636c0`）还会切换 `ActivationContextStackPointer`。这种切换不能替代本项目共用 TLS/FLS 与激活上下文的边界。

## 访存与参数

### 完整 guest 地址与原生 NT 辅助调用

guest 地址使用固定 64 位表示，宿主指针继续使用宿主类型。公共观察、必要拷贝、页面查询和脚本内存接口不通过 PE32 指针截断地址。WoW64 初始化第 1 步由 common 取得自进程读句柄，调用系统 `NtWow64ReadVirtualMemory64` 读取 PEB64、原生 ntdll 及其存根。第 5 步的原生导出解析继续借用此入口，原生展开表登记且 `__C_specific_handler` 接通后由 common 关闭句柄。第 1 步读取失败时直接终止，第 5 步通过已开启的故障通道记录失败并终止。原生 ntdll 基址来自 Windows 进程环境，common 只保存该系统映像的实际基址，不登记另一套模块生命周期。

```c
/* common 初始化后只读借用；code64选择真实的本进程系统映像，未装载的架构返回0。 */
gaddr_t common_ntdll(bool code64);
/* 本承载线程，无项目锁；仅供后端自身整数/指针参数的原生NT辅助调用，不用于guest API分派。
 * arguments有17个64位槽；原生返回值保持64位。调用帧归当前调用方，WoW64扩展寄存器跨调用保留。 */
uint64_t common_native_call64(gaddr_t target, const uint64_t arguments[17]);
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
bool common_observe_read_guest(void *destination, gaddr_t source, size_t size);
void common_copy_from_guest_required(void *destination, gaddr_t source, size_t size);
/* 同样直接写入；失败在本次HOST调用方经memory_copy记录实际异常与故障地址并终止。 */
void common_copy_to_guest_required(gaddr_t destination, const void *source, size_t size);
```

这些接口均保护当前错误值，不取得项目锁，不消费 guest 指令。普通参数访问与 guest 指令探测仍由所属路径处理；观察读取未取得完整内容时不消费输出，必要拷贝实际失败进入既有 `memory_copy` 致命边界。WoW64 的 x86 辅助调用与原生 AMD64 调用使用各自系统 ABI，64位适配代码属于后端自身 `.text`，不装载额外64位DLL，也不建立RPC、会话或替代调度。

读写直接复制本进程内存。原生x64及PE32可直接表达的范围使用本ABI的独立实际字节拷贝帧；PE32高地址由既有`common_native_call64`进入自有AMD64函数，以完整指针复制。AMD64复制函数在自己的真实调用帧中用Windows SEH处理AV、分页读失败及guard异常，将实际异常码与故障地址写入调用方本次栈上的`fault`后正常返回；其余异常交Windows继续处理。PE32普通路径保护TEB32错误值，高地址辅助函数同时保护两种TEB的四个错误字段。接口没有活动Uc或GUEST执行帧依赖。

复制接口按目标地址和长度访问，权限转换由相应调用方负责。脚本内存接口按[接管内存接口](region.md#接管内存接口)在复制外围取得和归还本次权限；门帧、线程及内存handler的必要输出直接写入，实际保护阻止写入时进入既有`memory_copy`致命边界。PE32 高地址的运行期复制使用第 5 步已登记的原生展开表。Windows SEH及展开表依据[try-except](https://learn.microsoft.com/en-us/cpp/cpp/try-except-statement)和[RtlAddFunctionTable](https://learn.microsoft.com/en-us/windows/win32/api/winnt/nf-winnt-rtladdfunctiontable)。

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
/* 无项目锁，不改保护或消费 guard；保护两个当前错误值。
 * true 时 destination 恰好是请求长度 size 的完整内容。
 * false 只表达本次实际观察读未完整完成；destination 不作为可用结果，
 * 调用方不得读取其任何字节，只能按本次观察未取得处理，走 omit 分支。 */
bool common_observe_read(void *destination, const void *source, size_t size);
/* 不需要活动执行帧；source 是完整 guest 地址。
 * 与 common_observe_read 相同，实际读取未完整完成时返回 false，不消费输出、不改 guest 行为。 */
bool common_observe_read_guest(void *destination, uint64_t source, size_t size);
/* 本进程内的必要拷贝：仅用于现场交接、门帧及既定干预收束。
 * 不用于日志观察、原 API 的普通参数或 uc_mem_read / uc_mem_write。
 * 无分配/项目锁，非 VEH；直接 memcpy，不查询页面、不改权。
 * 实际 AV、分页读失败或 guard 异常在局部 Windows SEH 过滤器中记录并终止。
 * source / destination 仅本次借用；不建立进程句柄、在途状态或完成量协议。 */
void common_copy_required(void *destination, const void *source, size_t size);
```

观察读取用于 [格式化参数日志](trace.md)，包括指针指向的字符串和复杂结构体，以及 MEM HOOK 的本次必要输入观察；失败仅影响本次打印或本次观察，原调用继续，不改原 API 行为。

`common_observe_read` 先按 [common_query_memory](#系统入口与对象身份) 取得实际页状态，逐页判定；页状态查询本身按既有规则保护两个当前错误值，不改变它们的 guest 可见值。观察读取采用全有或全无的方式，在复制任何字节之前完成整段页状态判定；遇到 `PAGE_GUARD`、`PAGE_NOACCESS`、未提交或不可读的页，即不读取该段，整次不复制、不改写 `destination`，返回 false。页状态允许后，按调用方给出的地址和长度直接复制；实际访存失败在该次拷贝的局部 SEH 边界返回 false，调用方不消费输出。观察读取不调用任何改权操作，也不为读取临时改变页保护。

不得以实际访问代替 guard 页状态判定：guard 是一次性状态，试访问已经将其消费，样本随后看不到本应属于自己的 guard 违例；这是改变样本行为，不是读取失败。

必要拷贝的宿主指针路径由`common_copy_required`直接复制；完整地址读取与写回均使用 `common_copy_guest`，失败记录实际访存异常及故障地址。其失败边界只服务后端已确定的现场交接、门帧构造及已承担干预的收束，不作为原 API 参数或输出的预检。原函数对普通参数、返回槽和输出指针的实际访问由真实 ABI 和 Windows 执行，其返回失败或原生异常不进入该致命分支。仿真指令的实际读、写和取指故障，由 emu 作为同一次访问故障上报。emu 通过 [GUEST 探测](runtime.md#真实地址访存模型)取得 Windows 实际访问的结果；页状态查询失败的页也按此处理。env 按[异常交接的异常类别与字段](exception.md#仿真指令故障向-windows-投递)在样本环境中向 Windows 投递；guard 与栈增长失败分别投递各自异常，不混为 AV，也不另报查询故障。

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

页查询与内部撤 X 直接使用当前进程伪句柄 `(HANDLE)-1`，不复制并保存自进程句柄。查询指定当前进程的依据见 [ZwQueryVirtualMemory](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/ntifs/nf-ntifs-zwqueryvirtualmemory)。必要拷贝的实际异常由 Windows [SEH](https://learn.microsoft.com/en-us/cpp/cpp/try-except-statement) 提供记录；只处理本次 memcpy 的访存异常，不安装额外 VEH，也不包围原 Windows 调用。

拷贝与代码页比较保留标准 memcpy / memcmp 的实际 C 调用，使实际访存异常沿被调函数的 Windows 调用帧进入所属局部 SEH；不另建处理器或转移协议。各文件所需的编译选项及其 CMake 作用域见 [编译模式与关键选项](../ops.md#编译模式与关键选项)。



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

后端自身的实际失败只有一条诊断路径。无论失败发生在普通路径、VEH、汇编交接、必要访存、线程登记前后，还是 `trace_log` 自身写入时，都在发现处由 common 生成下文定义的固定单行，并交给预开的最小通道 `runtime-fault.log`。记录后，致命失败终止进程；可经接口返回的失败，例如 [UC_CTL_WIN_INIT](loader.md#接口) 装载失败，由调用方返回 `uc_err`。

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

两个编译版本共用 common_fault.c 的同一固定故障行构造、写入和终止算法。common_failure_fatal 在本次 ABI 内调用 trace_runtime_fault，同步写唯一故障文件，再使用该 ABI 的私有 NtTerminateProcess 以 STATUS_UNSUCCESSFUL 终止；不依赖 guest 可修改的 NT 导出，不另建文件、缓冲队列或故障通道。该路径无 CRT、堆或项目锁，记录借用至终止；原生 landing 的 NtContinue 实际返回、线程 Get/Set 系统布局建立失败和首次原生栈建立失败均在发现处调用同一基本接口，不转交 C32。

无法继续执行、完成现场交接或维持我方 NX 时终止，不包装为 guest 参数错误或成功。Unicorn 公开接口可返回的结果继续使用既有 `uc_err` 契约；不以致命路径替代原有可返回结果。诊断只在发现处记录一次，上层不重复。

最小记录为纯文本单行：`runtime_failure operation=<静态名> status=0x<16 位小写十六进制>`，可选字段按 ` reason=<静态文本> pc=0x.. sp=0x.. address=0x.. size=0x.. transferred=0x..` 的顺序追加，以 `\n` 结束，写入后端初始化时预开的最小通道 `<cwd>\trace\runtime-fault.log`（见 [trace 写入接口](trace.md#写入接口)）。下列仅为格式示例，不是运行证据：

```text
runtime_failure operation=NtRaiseException status=0x00000000c000000d
runtime_failure operation=memory_copy status=0x00000000c0000005 address=0x0000000140001000 size=0x0000000000000010
```

| 实际失败边界 | 固定字段及来源 |
|---|---|
| 后端为自身故障投递或其它交接动作发起的 NT 调用返回失败，含后端安装现场的 `NtContinue` 返回 | `operation` 为发现处的静态调用名，如 `NtRaiseException`、`NtContinue`；`status` 为本次实际状态 |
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

## 共源编译与共享对象

common、日志、时间、内存及各 handler 的业务实现按所属模块共用源码，分别编译所需 ABI；仅保留系统原型、布局访问及实际域切换差异。跨 ABI 的自有共享对象使用同一明确布局，地址字段固定为 64 位，计数与同步字段由实际消费者需要确定固定宽度，只有所属模块定义权威存储。x86 地址扩展后取回依赖无损往返契约，不增加来源判断、窄化校验、重复状态或备用实现。

纯格式化和政策算法就地使用本次 ABI 的真实调用帧与系统入口；同一算法不因 native64 文件或入口名重复维护。C32 Unicorn 状态及 C32 自有资源仍由取得它们的实现访问；必要桥接仅用于这些实际消费者。CONTEXT、TEB 字段、NT 参数结构和 ABI 寄存器由实际执行架构的适配处理，不共享不兼容的原始 Windows 布局。

错误保护、实际拷贝、观察读取及对象身份比较由 common_access.c 共源生成两种 ABI。common_errors_t 固定保存当前 TEB 的 LastError / LastStatusValue，并在 PE32 内 AMD64 路径保存对应 TEB32 的两项错误；四字段均为 32 位，记录只在本次调用帧使用。声明的 UC_ABI(name) 只在共源 AMD64 编译时选择内部链接符号 name_abi64，调用处和模块接口使用同一基本名称；不在每个函数中查询 CS。common_failure_t 的文本地址固定为 64 位指针槽，定位标量仍使用同一固定布局，格式化与写入终止由 common_fault.c 共源实现。

common_alloc / common_free 仍由取得私有堆的 HOST 实现调用；共源编译不把 PE32 HeapAlloc / CRT 导入入口当作 AMD64 函数执行。原生编译需要的局部字节拷贝、置零和比较由 common_abi_int.h 提供本地机器码，不改变普通 guest 参数异常边界。g_page_size / g_allocation_granularity 的唯一存储使用 SYSTEM_INFO 对应的 DWORD，以供两个编译版本直接读取。

## WoW64 原生 AMD64 适配契约

本节定义接入目标。原生 AMD64 代码由后端自身的 PE32 映像承载，其非叶函数的展开表交原生 `RtlAddFunctionTable` 登记；不另装载样本或后端 PE64 DLL。函数表描述真实调用帧，Windows 执行搜索、展开和现场恢复。[RtlAddFunctionTable](https://learn.microsoft.com/en-us/windows/win32/api/winnt/nf-winnt-rtladdfunctiontable)。

每次原生交接仍由当前真实 C 执行帧持有续行。AMD64 薄入口先捕获本帧 HOST AMD64 现场，再安装 GUEST。原生 NX VEH 认领后，把实际 CPU 和 TEB32/TEB64 字段写入本次输入，只重定向至原生 landing，保持 SP 并清 TF。Windows 恢复至 landing 后，由 VEH 外的 landing 安装 HOST 环境并立即调用原生 NtContinue 恢复本次 HOST AMD64 现场，薄入口再沿原调用帧返回 PE32。恢复范围包括 WoW64 转换所需的原生寄存器，不只改变 CS。

```c
typedef struct native_probe {
    runtime_memory_exception_t exception;
    uint64_t result[2];
    uint64_t instruction;
    runtime_probe_cpu_t cpu; /* 本次 Uc 的 SP、EFLAGS、实际 ABI；不含完整 CPU。 */
    uint64_t entry, address, r8, r9, r10, r11; /* helper 入口、线性地址和本次整数操作数。 */
} native_probe_t;
typedef struct native_fields64 {
    uint64_t stack_base, stack_limit, deallocation;
    uint32_t guaranteed_stack_bytes, last_error;
    int32_t last_status;
} native_fields64_t;
typedef struct native_fields32 {
    uint64_t exception_list, stack_base, stack_limit, deallocation;
    uint32_t guaranteed_stack_bytes, last_error;
    int32_t last_status;
} native_fields32_t;
typedef struct native_first_input {
    uint32_t input, old_stack_base, old_stack_limit, stack_base, stack_limit, allocation;
    uint64_t host_native_allocation;
    native_fields64_t host64;
} native_first_input_t;
typedef struct runtime_native_frame {
    uint64_t host_context; /* AMD64 CONTEXT; its RSP is the call32 HOST stack. */
    uint64_t host_wow64[4]; /* R12..R15 at native entry, before the C prolog. */
    uint64_t guest_storage;
    uint64_t exception;    /* runtime_memory_exception_t input, or zero. */
    uint64_t probe;        /* native_probe_t during one private actual access. */
    uint64_t cpu_output;   /* runtime_cpu_state_t, written by native NX. */
    uint64_t host_env32, sample_env32, sample_env64;
    native_fields64_t host_env64;
    uint32_t install_status;
    uint64_t call_scope, log_file; /* 本次真实 HOST 帧/线程借出的日志范围与句柄。 */
    uint32_t log_tid;
} runtime_native_frame_t;
typedef struct runtime_native_config {
    uint64_t tls_index_address; /* Windows-owned PE32 module static TLS index. */
    uint32_t frame_pointer_offset; /* uint64_t frame address within the TLS block. */
    uint32_t compatibility_cs;
    uint64_t capture_context, continue_context, raise_exception, query_memory;
    uint64_t locate_xstate, get_xstate_mask;
    uint64_t initialize_context, locate_legacy, set_xstate_mask, xstate_mask;
    uint32_t context_flags;
    uint64_t add_veh, remove_veh, acquire_srw, release_srw;
    uint64_t chkstk;
    uint64_t c_specific_handler;
    uint32_t input_offset, cpu_offset, sample32_offset, sample64_offset, first_offset;
    uint32_t sample64_target_offset; /* TLS内uint64_t字段：借用当前实例sample64地址。 */
    uint32_t compatibility_ss, compatibility_fs;
    uint64_t create_user_stack, set_wow64_context, get_dll_handle, get_procedure;
    uint64_t first_entry32, fault_file;
    uint64_t copy_context; /* 原生 RtlCopyContext，NTSTATUS 返回值由实际调用方消费。 */
    uint32_t context_size; /* 最大安装/Get/Set组的系统布局容量；本次调用方提供存储。 */
    uint64_t unicode_to_multibyte, multibyte_to_unicode; /* 固定画像 ACP 转换的原生 Rtl 入口。 */
    uint64_t query_performance_counter; /* 原生 RtlQueryPerformanceCounter，时间视图的真实读数来源。 */
    uint64_t lookup_function, virtual_unwind, unwind_ex; /* 真实RtlLookupFunctionEntry/RtlVirtualUnwind/RtlUnwindEx。 */
} runtime_native_config_t;
```

关闭入口的跨位数入场结构及生命周期见 [runtime 实例关闭](runtime.md#实例关闭)。

地址字段均为本次借用指针：host_context 由真实C64帧持有，普通交接的 guest_storage 为系统所需大小的原始存储，exception 为零或本次 `runtime_memory_exception_t` 事实，cpu_output 指向 `runtime_cpu_state_t`，三项环境地址分别指本帧 HOST32 与所属实例的 sample/sample64。probe 非零时，只借用本次 `native_probe_t`，在真实 C64 帧内建立基础 CONTEXT，不取得 guest_storage、cpu_output 或日志范围；helper 入口与精确异常指令身份分开持有，CAS 的寄存器准备不改变故障归属。帧由真实交接调用持有，Windows 返回该 HOST 续行后失效。sample_env32/64 直接读写实例保存区，不经 TLS 搬运；TLS sample32_offset/sample64_offset 仅服务尚无实例的首次 NX。sample64_target_offset 定位当前 resume 实例保存区的借用地址，兼容模式 NX 的原生 VEH 用它采集实际 TEB64；嵌套只恢复外层地址，不复制字段。install_status 仅消费安装系统调用的实际返回。

`call_scope`、`log_file` 和 `log_tid` 由 PE32 交接调用从本次真实 HOST 帧及其所属线程记录写入，原生干预日志只借用至该帧结束，不取得句柄所有权或另建日志记录。`call_scope` 指向同一 dispatch 范围；报告时读取该范围当前 pending 根，不能跨回调缓存其中字段地址。转换及性能计数器入口由原生初始化定位一次写入配置，之后只读；时间与画像消费者不另存第二份地址。

```c
/* Win64 ABI；初始化写入进程期配置，之后只读；无guest执行。 */
uint32_t context_native_configure(const runtime_native_config_t *config);
/* Win64 ABI；实际承载线程、无锁/分配；只定位本模块静态TLS中的本次帧。 */
runtime_native_frame_t *context_native_current_frame(void);
/* Win64 ABI；借用唯一初始化配置，只读，生命周期与后端模块相同。 */
const runtime_native_config_t *context_native_configuration(void);
/* Win64 ABI；调用方提供配置中context_size字节；成功定义context，失败返回原NTSTATUS。
 * 返回现场包含安装/Get/Set所需组；实际安装前由安装方收窄ContextFlags。 */
uint32_t context_native_context_init(void *storage, struct _CONTEXT **context);
/* Win64 ABI；仅转换调用方借用的CPU/系统布局，不访问Uc、不安装硬件调试寄存器。
 * export填写受支持组；import按源有效组合入，未包含的组保留调用方原值。 */
void context_state_export(const runtime_cpu_state_t *cpu, struct _CONTEXT *context) UC_ABI(context_state_export);
void context_state_import(runtime_cpu_state_t *cpu, const struct _CONTEXT *context) UC_ABI(context_state_import);
/* Win64 ABI；在真实原生handler帧中同步调用C32，使用本次HOST栈和环境，
 * 完成后返回原生调用方；参数按cdecl32排列，不保存跨调用记录。 */
uint64_t context_native_call32(uint32_t function, const void *arguments, uint32_t stack_bytes);
/* Win64 ABI；true表示Windows已恢复本HOST帧，false表示安装调用实际返回，
 * 由PE32调用方消费install_status并沿既有致命边界处理。 */
bool context_native_execute(runtime_native_frame_t *frame);
/* Win64 ABI，原线程 GUEST 栈。只在实际关闭时借用实例的入场数据，
 * 在局部基础 CONTEXT 中求取目标并发起 RtlUnwindEx，不请求扩展/浮点布局。
 * 返回槽读取及虚拟展开的实际异常交 GUEST 系统分派；continuation 为同位数完成落点。 */
__declspec(noreturn) void context_native_close_unwind(const runtime_native_entry_t *entry, void *continuation);
/* Win64 ABI；Windows 完成展开后向 HOST 交付完成 PC，沿现有 native landing 恢复 HOST。
 * 不回到guest代码，不建立回调取消或待清理请求。 */
__declspec(noreturn) void context_native_close_complete(void);
```

TLS定位使用 Windows loader 为 PE32 模块持有的静态索引与模块内字段偏移；runtime 只在本次交接期间写入该TLS字段中的帧地址，结束后恢复外层实际帧。原生 VEH 通过 region 拥有的 `region_lookup` 按值取得归属，读者登记、唯一发布根及表布局只由 region 实现；runtime 不持有根地址或读者计数地址。VEH 中无分配、无项目锁；只消费实际 NX 归属及页面状态。

原生现场容量按安装组与FLOATING_POINT/DEBUG_REGISTERS的并集通过系统扩展布局接口取得，初始化者在进程初始化写入配置，原生线程Get/Set与安装调用只读。临时CONTEXT归本次真实调用帧；RtlCopyContext只处理系统现场之间的请求组复制，Uc CPU与CONTEXT的转换仍由上述映射承担。Get保留调用方的XSTATE布局和请求范围，并补充复制顶层MxCsr；Set先由唯一Uc CPU建立临时现场，再合入请求组，同步写回Uc。用于线程调试组的容量不扩大实际GUEST安装组。

平台依据：Windows 11 23H2 的 `wow64cpu.dll` 文件版本 `10.0.22621.2506` 与 Wine 11.0 原生异常准备均根据来源 CS 区分 x86 与 AMD64。原生代码以 TEB64 的有符号 `WowTebOffset`（`0x180c`）取得对应 TEB32；Windows 11 23H2 与 Wine 11.0 的主线程、新线程均实测为 `TEB64 + 8192`。Wine 11.0 新线程的 TEB64 首字段为零，不能以它定位 TEB32。布局使用范围限定于已观察平台，不据旧版调试文档推导未来系统。WoW64 的异常传输职责见 [Microsoft 文档](https://learn.microsoft.com/en-us/windows/win32/winprog64/exception-handling-under-wow64)。

### PE32 内的原生代码承载

PE32 构建将自有原生 C 与汇编单独编译为 AMD64 COFF，再交给原 PE32 链接目标。构建转换只改变 COFF 容器的机器标记、外部 C 符号装饰、节名与对应重定位类型；机器指令和真实展开数据保持 AMD64 语义。原生代码通过 RIP 相对引用访问自身数据与入口，64 位系统入口地址由初始化交付，不在源文件中建立需要绝对 64 位重定位的静态指针。

`REL32` 与其带尾部字节数的变体映射为 I386 的 PC 相对重定位，尾部字节数合入原有加数；`ADDR32NB` 保持相对当前映像的 RVA，`ADDR32` 保持本 PE32 映像内的完整地址。构建转换不将 `ADDR64` 截断为 32 位。实际编译产物出现当前承载格式不能表达的重定位时，构建操作按未实现的重定位类型失败，不生成可被误用的对象。

AMD64 `.text` / `.xdata` / `.pdata` 分别并入 `.hgtext` / `.hgxda$M` / `.hgpda$M`。PE32 runtime 以 `.hgpda$A` 与 `.hgpda$Z` 的 DWORD 标记取得中间真实函数表，在执行任何原生入口前将其交给原生 `RtlAddFunctionTable`；基址为承载 PE32 模块的实际基址。函数表与代码均随同一后端映像存活，不能只嵌入代码而丢掉展开数据。[Windows 函数表职责](https://learn.microsoft.com/en-us/windows/win32/api/winnt/nf-winnt-rtladdfunctiontable)。

原生 C 编译显式启用完整展开表，并关闭函数分节；每个对象中的代码与函数表保持编译器的地址顺序。MASM 的 `.text$mn` 同样归入 `.hgtext`，与按同一对象顺序连接的 `.hgpda$M` 对应。

`context_native_call32` 在当前真实原生 handler 帧内同步调用后端 C32 策略。参数由调用方按 cdecl32 排列；桥从当前 `runtime_native_frame_t.host_context` 取得实际 HOST32 栈顶、BP 与返回 CS，从该帧真实 ABI 入口保存的 `host_wow64` 取得 Windows 转换所需的原生非易失寄存器。在 HOST32 栈顶下方放置本次控制槽与参数，使用 HOST32/64 TEB 环境调用 C32，随后回到原64位帧。目标和参数只借用本次调用，返回值为 EDX:EAX 合成的64位整数。桥保留 Win64 ABI 所要求的非易失寄存器，取得 HOST 环境的实际栈变化后恢复原 GUEST 环境，不保存跨调用记录。

两种真实 ABI 的 VEH 登记与链首维护由 context_veh.c 共用算法，各自持有对应 Windows 链的句柄和叶锁。guest 调用 RtlAddVectoredExceptionHandler 成功且 First 非零时，在本次 ABI 内调用 void runtime_veh_rehead(void)，以真实 Add / Remove 更新所属系统链，不建立 guest 链。该调用在当前帧、非 VEH、无项目锁的调用点进入，内部只取得对应叶锁；实际 Add / Remove 失败先释放叶锁，再经 common_failure_fatal 记录一次并终止，不读取接口未定义的 LastError。原 guest 注册失败或 First 为零时直接返回原结果。顺序与失败判据依据 [AddVectoredExceptionHandler](https://learn.microsoft.com/en-us/windows/win32/api/errhandlingapi/nf-errhandlingapi-addvectoredexceptionhandler) 和 [RemoveVectoredExceptionHandler](https://learn.microsoft.com/en-us/windows/win32/api/errhandlingapi/nf-errhandlingapi-removevectoredexceptionhandler)。

完整句柄身份由 common 的唯一原生私有 `NtCompareObjects` 存根判定，不先截为承载进程的 HANDLE。HOST 的 `bool common_same_object64(uint64_t first, uint64_t second)` 保留原 HOST 内调用及叶锁使用契约；AMD64 handler 使用同一个 `common_same_object64` 基本接口的本 ABI 编译版本，在原帧访问 `g_native_nt.compare_objects`，不经过 C32 或另存入口。其它尚需 C32 策略的固定布局临时数据仍只借用实际调用帧；`common_copy_to_guest_required(gaddr_t, const void *, size_t)` 写回必要临时输出，实际失败经 memory_copy 终止，不用于替代普通 API 参数访问。

`native_probe_t`属于单次真实GUEST访问调用栈；exception由Windows实际异常写入，result由精确访问完成点写入，instruction是VEH认领身份。CPU故障记录由生产处事实转换，不借用可执行槽。host_wow64保存C序言前Windows转换所需R12–R15供同步call32使用；实际HOST续行仍由host_context持有。

首次AMD64 NX把CPU、两个真实TEB视图和native_first_input_t写入同一模块静态TLS。在VEH外分别取得HOST32与HOST64栈，通过真实RtlWow64SetThreadContext及BTCpuSimulate建立HOST32根；异常scope调用系统Wow64PassExceptionToGuest并由Windows展开。C32线程根接手两份栈资源，真实线程终止后释放。首次原生资源失败借用trace唯一预开故障句柄写一次诊断后系统终止，不创建第二通道。

PE32的common_native_call64是HOST内部真实调用：薄入口在任何目标AMD64 C序言之前，用当前TEB32的StackBase/StackLimit/DeallocationStack/GuaranteedStackBytes覆盖TEB64对应字段，使本次低址HOST栈是Windows真实64位搜索与探栈视图。目标返回后将该视图的实际更新写回TEB32，再恢复原TEB64四字段。原TEB64值仅在本次汇编调用帧借用存活；错误字段、guest环境及R12-R15不在此建立第二份状态。GUEST64安装仍由runtime的实际原生帧独立完成。

PE32 公开返回边界直接进入自有模块，不经过 NX。其可见现场仍由既有 `CONTEXT32` 和 FPU 捕获持有；隐藏组由本次 `context_native_hidden` 原生叶入口读取真实 R8–R15、XMM8–15，以及启用 AVX 时的 YMM8–15 上半部，直接写入唯一 CPU 输入，再合并可见现场。入口不调用系统函数、不改变 TEB 或原生扩展寄存器。以下包只在该次 C32 调用栈借用目标缓冲：

```c
typedef struct native_hidden_output {
    uint32_t gpr, xmm, ymmh; /* HOST32 输出指针：8个uint64、8个16字节、8个16字节。 */
    uint32_t avx;           /* 系统启用的 XSTATE mask，消费 AVX 位。 */
    uint16_t cs64, cs32;    /* 真实用户代码 selector。 */
} native_hidden_output_t;
void context_native_hidden(const native_hidden_output_t *output); /* cdecl32 */
```
