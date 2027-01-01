# 系统信息与处理器查询

> 所属：[handler 共同边界](handler.md)。

## 1 用途

本模块提供系统信息、内存容量、处理器数量、拓扑、特性及 CPU 集合的通用入口。固定画像范围的结果由[唯一硬件画像](hardware/hardware.md#固定画像直接应答)直接应答，表外查询交 Windows。承载 ABI 的 Win32 入口和普通 NTDLL 入口由 `system.c` 登记并从所属 DLL 的具名普通项取得原目标。承载 ABI 和 PE32 内的 AMD64 实现从 `system_policy.h` 取得同一份 NT 入口和登记声明。

`system_init` 在 guest 执行前的 HOST 调用中取得地址空间事实；系统查询 handler 在 GUEST 读取它与固定画像，按本次 ABI 直接生成输出。

普通 API 与直接系统调用进入同一个系统查询 handler，所属 ABI 代码地址由所属静态 handler 定义项给出。

`ntdll!PfxInitialize` 由承载 ABI 的普通地址登记交付。在 Windows 上，handler 将原参数交给系统导出。在固定 Wine 上，handler 按与目标相同的 `void NTAPI` 原型写入调用方提供的 ANSI 前缀表，并沿原调用帧返回。Windows x86 和 x64 `ntdll.dll`（`10.0.22621.6060`、`10.0.26100.9974`）将 `NodeTypeCode` 设为 `0x0200`、`NameLength` 设为零、`NextPrefixTree` 指回表头，结构对齐填充保留原字节。参数日志沿普通调用的实际返回边界输出。[Windows NT Prefix Table Specification](https://computernewb.com/~lily/files/Documents/NTDesignWorkbook/prefix.pdf#page=4)

## 2 类型与接口

完整实际原型见[同原型 API 入口与登记](#同原型-api-入口与登记)，各入口直接完成下述输出及原调用流程。

### 同原型 API 入口与登记

```c
/* system.c 文件私有入口。 */
/* 两个 DLL 的固定 SYSTEM_INFO 输出分别登记这两个入口。 */
static VOID WINAPI system_get_info(LPSYSTEM_INFO info);
static VOID WINAPI system_get_native_info(LPSYSTEM_INFO info);
static BOOL WINAPI hook_kernel32_global_memory_status_ex(LPMEMORYSTATUSEX status);
static BOOL WINAPI hook_kernel32_get_physically_installed_system_memory(PULONGLONG kilobytes);
static BOOL WINAPI hook_kernel32_get_logical_processor_information(PSYSTEM_LOGICAL_PROCESSOR_INFORMATION buffer, PDWORD length);
static BOOL WINAPI hook_kernel32_is_processor_feature_present(DWORD feature);
static BOOL WINAPI hook_kernelbase_global_memory_status_ex(LPMEMORYSTATUSEX status);
static BOOL WINAPI hook_kernelbase_get_physically_installed_system_memory(PULONGLONG kilobytes);
static BOOL WINAPI hook_kernelbase_get_logical_processor_information(PSYSTEM_LOGICAL_PROCESSOR_INFORMATION buffer, PDWORD length);
static BOOL WINAPI hook_kernelbase_get_logical_processor_information_ex(LOGICAL_PROCESSOR_RELATIONSHIP relation, PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX buffer, PDWORD length);
static BOOL WINAPI hook_kernelbase_is_processor_feature_present(DWORD feature);
/* 表内基本信息、调试信息和拓扑由画像生成，按length协商输出；表外信息类调用原目标。 */
static NTSTATUS NTAPI hook_ntdll_nt_query_system_information(SYSTEM_INFORMATION_CLASS info_class, PVOID info, ULONG length, PULONG returned);
static NTSTATUS NTAPI hook_ntdll_nt_query_system_information_ex(SYSTEM_INFORMATION_CLASS info_class, PVOID input, ULONG input_length, PVOID info, ULONG length, PULONG returned);
static inline __typeof__(&NtQuerySystemInformation) hook_ntdll_nt_query_system_information_original(void);
static inline __typeof__(&NtQuerySystemInformationEx) hook_ntdll_nt_query_system_information_ex_original(void);
static DWORD WINAPI hook_kernel32_get_active_processor_count(WORD group);
static DWORD WINAPI hook_kernelbase_get_active_processor_count(WORD group);
static DWORD WINAPI hook_kernel32_get_maximum_processor_count(WORD group);
static DWORD WINAPI hook_kernelbase_get_maximum_processor_count(WORD group);
static WORD WINAPI hook_kernel32_get_active_processor_group_count(void);
static WORD WINAPI hook_kernelbase_get_active_processor_group_count(void);
static WORD WINAPI hook_kernel32_get_maximum_processor_group_count(void);
static WORD WINAPI hook_kernelbase_get_maximum_processor_group_count(void);
static BOOL WINAPI system_cpu_set_information(SYSTEM_CPU_SET_INFORMATION *information,
    ULONG length, PULONG returned, HANDLE process, ULONG flags);
static VOID WINAPI hook_kernel32_global_memory_status(LPMEMORYSTATUS status);
static VOID WINAPI hook_kernelbase_global_memory_status(LPMEMORYSTATUS status);
```

### ntdll 前缀表

承载 ABI 的 handler 使用下列 SDK 补充声明，将 Windows 维护的表头交给原函数初始化。

```c
typedef struct prefix_table {
    SHORT node_type_code;
    SHORT name_length;
    struct prefix_table_entry *next_prefix_tree;
} prefix_table_t;

NTSYSAPI VOID NTAPI PfxInitialize(prefix_table_t *table);
```

### ETW 注册和注销

`ntdll!EtwEventRegister` 与 `ntdll!EtwEventUnregister` 由承载 ABI 的普通地址登记交付。固定 Wine 中 `advapi32` 和 `kernelbase` 的 `EventRegister`、`EventUnregister` 转发至这两个地址。参数、结果和日志复用 SDK 的 `EventRegister`、`EventUnregister` 原型和签名。原生 Windows 路径以原参数调用实际 ntdll 导出。

固定 Wine 的注册和注销 handler 维护同一进程的 ETW 注册名额。每次成功注册占用一个名额并向调用方写入独立、非零的 `REGHANDLE`，相同 GUID 的重复注册分别占用名额。注册满 1,024 项时向有效输出槽写零，设置 GUEST 的 LastError 并返回 `ERROR_OUTOFMEMORY`。注销活跃句柄释放其名额并返回 `ERROR_SUCCESS`。注销零值或未知句柄时设置 GUEST 的 LastError 并返回 `ERROR_INVALID_HANDLE`。覆盖范围为注册容量、句柄身份与注销，事件会话、启用回调和事件投递沿系统现有路径。 [EventRegister](https://learn.microsoft.com/en-us/windows/win32/api/evntprov/nf-evntprov-eventregister) · [EventUnregister](https://learn.microsoft.com/en-us/windows/win32/api/evntprov/nf-evntprov-eventunregister)

注册以有效的 GUID 指针和调用方可写的输出槽为参数契约。无回调但提供回调上下文时返回 `ERROR_INVALID_PARAMETER`。GUID 指针或输出槽为空时返回 `ERROR_INVALID_PARAMETER` 并设置 GUEST 的 LastError。参数拒绝均发生于名额取得前。

```c
static ULONG NTAPI hook_ntdll_etw_event_register(LPCGUID provider, PENABLECALLBACK callback,
    PVOID context, PREGHANDLE handle);
static ULONG NTAPI hook_ntdll_etw_event_unregister(REGHANDLE handle);
```

### 普通 DLL 登记的具名索引

同一 DLL 的表项通过对应的枚举指定。保留原调用的入口从该 DLL 的具名表项取得实际地址。

```c
enum {
    KERNEL32_SYSTEM_INFO,
    KERNEL32_NATIVE_SYSTEM_INFO,
    KERNEL32_GLOBAL_MEMORY_STATUS_EX,
    KERNEL32_GLOBAL_MEMORY_STATUS,
    KERNEL32_PHYSICALLY_INSTALLED_SYSTEM_MEMORY,
    KERNEL32_LOGICAL_PROCESSOR_INFORMATION,
    KERNEL32_PROCESSOR_FEATURE_PRESENT,
    KERNEL32_ACTIVE_PROCESSOR_COUNT,
    KERNEL32_ACTIVE_PROCESSOR_GROUP_COUNT,
    KERNEL32_MAXIMUM_PROCESSOR_COUNT,
    KERNEL32_MAXIMUM_PROCESSOR_GROUP_COUNT,
    KERNEL32_SYSTEM_CPU_SET_INFORMATION,
    KERNEL32_SYSTEM_EXPORT_COUNT,
};

enum {
    KERNELBASE_SYSTEM_INFO,
    KERNELBASE_NATIVE_SYSTEM_INFO,
    KERNELBASE_GLOBAL_MEMORY_STATUS_EX,
    KERNELBASE_GLOBAL_MEMORY_STATUS,
    KERNELBASE_PHYSICALLY_INSTALLED_SYSTEM_MEMORY,
    KERNELBASE_LOGICAL_PROCESSOR_INFORMATION,
    KERNELBASE_LOGICAL_PROCESSOR_INFORMATION_EX,
    KERNELBASE_PROCESSOR_FEATURE_PRESENT,
    KERNELBASE_ACTIVE_PROCESSOR_COUNT,
    KERNELBASE_ACTIVE_PROCESSOR_GROUP_COUNT,
    KERNELBASE_MAXIMUM_PROCESSOR_COUNT,
    KERNELBASE_MAXIMUM_PROCESSOR_GROUP_COUNT,
    KERNELBASE_SYSTEM_CPU_SET_INFORMATION,
    KERNELBASE_SYSTEM_EXPORT_COUNT,
};

enum {
    SYSTEM_PFX_INITIALIZE,
    SYSTEM_ETW_EVENT_REGISTER,
    SYSTEM_ETW_EVENT_UNREGISTER,
    SYSTEM_NTDLL_EXPORT_COUNT,
};
```

### 系统调用的本地 ABI 入口

下列入口由[编译期入口模板](api_exports.md#handler-指令-abi-入口模板)展开，只由本次原指令的 GUEST 现场进入，不供普通 C 调用；形参类型与其实际调用的同原型主体一致。原参数从实际指令 ABI 读取，登记引用该入口，业务仍由上列唯一 handler 完成。共同帧与展开契约见[handler 自身的指令 ABI 帧](handler.md#handler-自身的指令-abi-帧)。

```c
static __attribute__((used, naked)) NTSTATUS NTAPI hook_ntdll_nt_query_system_information_instruction(
    SYSTEM_INFORMATION_CLASS info_class, PVOID info, ULONG length, PULONG returned);
static __attribute__((used, naked)) NTSTATUS NTAPI hook_ntdll_nt_query_system_information_ex_instruction(
    SYSTEM_INFORMATION_CLASS info_class, PVOID input, ULONG input_length, PVOID info, ULONG length,
    PULONG returned);
```

两个实现单元包含 `system_policy.h` 并展开下列登记。两行分别给出当前服务的 x86 机器字数和 AMD64 栈参数槽数。

```c
#define SYSTEM_NT_HANDLERS(X) \
    X(QUERY_SYSTEM_INFORMATION, NtQuerySystemInformation, hook_ntdll_nt_query_system_information, \
        (SYSTEM_INFORMATION_CLASS info_class, PVOID info, ULONG length, PULONG returned), 4, 0) \
    X(QUERY_SYSTEM_INFORMATION_EX, NtQuerySystemInformationEx, hook_ntdll_nt_query_system_information_ex, \
        (SYSTEM_INFORMATION_CLASS info_class, PVOID input, ULONG input_length, PVOID info, \
         ULONG length, PULONG returned), 6, 2)
API_NT_HANDLERS(SYSTEM_NT_HANDLERS);
```

登记同时生成普通入口的原目标访问函数。共同规则见[静态登记宏](api_exports.md#静态登记宏)及[handler 调用链](handler.md#功能链路图)。

### 系统初始化接口

```c
/* guest 前由初始化线程在 HOST 调用一次，无项目锁、非 VEH。
 * 读取真实地址空间边界和架构事实，随后进程期只读。
 * 仅保存查询实际消费的元数据，实际系统查询失败沿 common。 */
void system_init(void);
```

### 系统地址空间元数据

承载 ABI 的应用地址边界由 `system_init` 从 `GetSystemInfo` 取得，原生数值宽度随本构建。系统画像和 API 日志共用这组边界。架构字段仍由 `system.c` 私有持有。

```c
/* system.h；上下界均包含在应用地址范围内。 */
typedef struct system_application_bounds {
    uintptr_t minimum, maximum;
} system_application_bounds_t;
extern system_application_bounds_t system_application_bounds;

/* system.c */
typedef struct system_platform {
    WORD architecture, native_architecture; /* 分别来自GetSystemInfo、GetNativeSystemInfo。 */
} system_platform_t;
static system_platform_t system_platform;
```

### 本 ABI 输出布局

以下是项目为目标 Windows/Wine Native 查询补充的外部 ABI 声明，供 SystemBasicInformation（0）和 SystemKernelDebuggerInformation（0x23）输出使用。公开 SDK 的 SYSTEM_BASIC_INFORMATION 只暴露保留字段和处理器数量，不能据此读取或写入这里需要的地址边界、页数及粒度；本项目没有引入 WDK 依赖。信息类入口依据 [NtQuerySystemInformation](https://learn.microsoft.com/en-us/windows/win32/api/winternl/nf-winternl-ntquerysysteminformation)，适用平台限于[项目平台范围](../../../architecture.md#平台范围)，不声明为跨版本稳定的公开 SDK 类型。

基本信息布局由 `system.h` 定义，调试信息布局归 `system_policy.h`。使用实际 NT 调用 ABI 的 `ULONG_PTR`、`KAFFINITY` 与对齐。PE32 的 AMD64 `SystemBasicInformation` handler 每次调用本进程的 x64 ntdll，用本帧的 AMD64 临时输出取得地址边界。该调用失败时返回原状态，成功后以这两个边界进入与承载 ABI 同源的输出实现。AMD64 日志在自己的 [HOST 初始化](../api.md#返回时统一打印)中也按同一布局取得地址边界。

```c
/* Windows Native外部ABI；信息类0。不是内部元数据。 */
typedef struct system_basic_information {
    ULONG reserved;
    ULONG timer_resolution; /* 画像156250，单位100ns。 */
    ULONG page_size; /* common的系统页大小。 */
    ULONG physical_pages; /* 画像物理容量÷page_size。 */
    ULONG lowest_page, highest_page; /* 0及物理页范围的最高页号。 */
    ULONG allocation_granularity; /* common的系统分配粒度。 */
    ULONG_PTR minimum_address, maximum_address; /* 本次真实外部ABI地址字段。 */
    KAFFINITY active_mask; /* 输出按固定画像生成的逻辑处理器掩码。 */
    CCHAR processors; /* 固定画像处理器数量。 */
} system_basic_information_t;
typedef struct system_kernel_debugger_information {
    BOOLEAN enabled, not_present; /* 既定反调试策略的两个外部BOOLEAN字段。 */
} system_kernel_debugger_information_t;
```

### 系统输出的内部声明

```c
/* runtime/handler/system.c 的文件私有声明。 */
/* topo_win32 更新调用方的 in/out length。
 * memory_load 根据 total/available 计算百分比，不读取宿主内存状态。 */
static BOOL topo_win32(bool ex, LOGICAL_PROCESSOR_RELATIONSHIP relation, void *buffer,
                       PDWORD length);
static DWORD memory_load(uint64_t total, uint64_t available);
/* 原查询成功后写画像输出；同原型入口共用。 */
static void system_memory_status_ex(LPMEMORYSTATUSEX status);
static void system_memory_status(LPMEMORYSTATUS status);
/* 按组取得画像的处理器数，组号表外时调用入口实际绑定的原函数。 */
static DWORD system_processor_count(__typeof__(&GetActiveProcessorCount) original, WORD group);
/* system_policy.h：NT 拓扑填写 returned，随后按当前 ABI 输出。 */
static NTSTATUS system_nt_topology(bool extended, LOGICAL_PROCESSOR_RELATIONSHIP relation,
    PVOID info, ULONG length, PULONG returned);
```

### 局部常量的匿名枚举

```c
enum {
    SYSTEM_CLASS_BASIC_INFORMATION = 0x00,
    SYSTEM_CLASS_KERNEL_DEBUGGER_INFORMATION = 0x23,
    SYSTEM_CLASS_LOGICAL_PROCESSOR_INFORMATION = 0x49,
    SYSTEM_CLASS_LOGICAL_PROCESSOR_AND_GROUP_INFORMATION = 0x6B,
};
```

## 3 执行流程

### 系统函数控制流交接图

```mermaid
flowchart TD
    INIT["HOST：system_init<br/>GetSystemInfo / GetNativeSystemInfo"] -.-> PLATFORM["只读 system_platform"]
    INIT -.-> BOUNDS["只读 system_application_bounds"]
    BOUNDS -.-> LOG["承载 ABI 的 HOST API 返回日志"]
    NT["GUEST：hook_ntdll_nt_query_system_information<br/>hook_ntdll_nt_query_system_information_ex"] --> CLASS{"本模块覆盖的信息类？"}
    CLASS -->|否| ORIGINAL["原 Windows 查询 → 返回真实结果"]
    CLASS -->|基本信息 / 调试信息| LOCAL["读取 platform 与 hardware_profile<br/>构造本 ABI 局部输出"]
    CLASS -->|处理器拓扑| TOPO["system_nt_topology / topo_win32 → hardware_topology_write"]
    WIN32["system_get_info / hook_kernel32_global_memory_status_ex<br/>hook_kernelbase_get_logical_processor_information_ex<br/>及同族入口"] --> LOCAL
    WIN32 --> TOPO
    PLATFORM -.-> LOCAL
    BOUNDS -.-> LOCAL
    LOCAL --> OUTPUT["按本接口缓冲、长度与错误约定输出<br/>返回原调用方"]
    TOPO --> OUTPUT
    FEATURE["hook_kernel32_is_processor_feature_present"] --> CPUID["hardware_processor_feature<br/>所需 CPUID 在本次 GUEST 帧普通查询"]
    CPUID --> OUTPUT
```

初始化地址空间状态不保存宿主硬件画像副本。原生 NT 入口直接执行同一 API handler；syscall 在实际 ABI 调用点作必要参数适配后进入该 handler，返回格式由本次 ABI 决定。

### 查询架构范围

系统查询在实际调用 ABI 中生成画像输出。PE32 的 AMD64 NT 入口和独立 PE32+ 后端使用 AMD64 SDK 拓扑布局，PE32 的 x86 入口使用 x86 布局。两者消费同一进程期只读画像和拓扑算法。PE32 构建将 `hardware_topology.c` 同时按 x86 和 AMD64 ABI 编译，每份生成器只写自己的 SDK 输出。

一次拓扑查询只生成一份局部记录。生成器先发布所需字节数，容量足够时再按实际 ABI 编码到调用方缓冲。Win32 和 NT 入口各自按本次返回的所需字节数交付状态和日志。 [拓扑输出契约](hardware/hardware_topology.md#处理器接口)

`system.h` 由实际入口与签名生成共同使用，提供补充的系统原型。`system_policy.h` 维护两个 ABI 的基本信息、内核调试信息、NT 拓扑输出及状态。各 ABI 的实际入口取得各自的地址边界与原目标。CPU Set 使用硬件拓扑同一套核心和逻辑处理器编号，由 SDK 的 `SYSTEM_CPU_SET_INFORMATION` 交付，每个 DLL 入口共用该输出。

```c
/* 两个 system.c 各自实现，使用本次 ABI 的地址空间边界。 */
static NTSTATUS system_query_basic_information(PVOID info, ULONG length, PULONG returned);

/* wow64/handler/policy.h，原生 AMD64 拓扑输出。 */
ULONG wow64_amd64_hardware_topology_write(bool ex, LOGICAL_PROCESSOR_RELATIONSHIP relation,
    BYTE *out, ULONG capacity, PULONG returned);
bool wow64_amd64_hardware_relation_known(LOGICAL_PROCESSOR_RELATIONSHIP relation);
uint64_t wow64_amd64_hardware_processor_mask(void);
```

页面大小与分配粒度借用 common 的 common_page_size 和 common_allocation_granularity，不在本模块复制。

## 4 状态、所有权与期限

`system_init` 在 guest 执行前取得承载 ABI 的地址边界和系统架构，之后进程期只读。硬件字段来自唯一画像。外部输出的 ULONG_PTR / KAFFINITY 与对齐按当前 ABI，调试器固定事实归[进程反调试策略](process.md#反调试)。

```mermaid
flowchart LR
    REGISTER["注册 handler"] -->|占用空槽并分配句柄| TABLE["system 进程期活跃句柄表"]
    TABLE -->|交付句柄| OUTPUT["调用方输出槽"]
    OUTPUT -->|调用方传回句柄| UNREGISTER["注销 handler"]
    UNREGISTER -->|匹配并释放槽位| TABLE
    TABLE -->|模块存储随进程结束| END["进程退出"]
```

静态句柄表的非零项表示仍在使用的注册。注册和注销线程在同一个叶锁下读写该表及分配序列，调用方输出在锁外读写。释放槽位后再次使用时分配新句柄，Uc 关闭及线程退出均不回收进程内的活跃注册。

## 5 失败边界

表外信息类与表外查询按原参数调用 Windows 原目标，返回真实结果。PE32 AMD64 的地址边界查询失败时返回 x64 ntdll 状态。容量不足、返回长度和实际输出异常沿本模块输出契约处理，真实长度、状态和固定覆盖范围由本次生成结果决定。调试器固定事实的外部输出布局与 NT 返回码由本模块处理。
