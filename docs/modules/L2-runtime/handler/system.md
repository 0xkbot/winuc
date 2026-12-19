# 系统信息与处理器查询

> 所属：[handler 共同边界](handler.md)。

## 1 用途

本模块提供系统信息、内存容量、处理器数量、拓扑、特性及 CPU 集合的通用入口；固定画像范围的结果由[唯一硬件画像](hardware/hardware.md#固定画像直接应答)直接应答，表外查询交 Windows。共享实现在 `src/backend/runtime/handler/system.c`，公共声明位于 `src/backend/runtime/runtime.h`，由本文件实际同原型 handler 直接处理，原目标取自所属静态 handler 定义项的 function->target。

handler 在 GUEST 真实调用帧中按实际绑定 ABI 执行，无项目锁、非 VEH；正常返回、异常和真实对象生命周期交 Windows，不建立通用 callback leave/post/abandon 协议。线程、栈、错误值与日志边界见 [dispatch](../api/call.md#同原型-hook-完成一次调用)。`system_init` 在 guest 执行前的 HOST 调用中取得地址空间事实；系统查询 handler 在 GUEST 读取它与固定画像，按本次 ABI 直接生成输出。

所属 ABI 的真实 API 和门参数分别进入同一个系统查询 handler，所属 ABI 代码地址由所属静态 handler 定义项给出，不另设发布地址的函数声明。

## 2 类型与接口

完整实际原型见[同原型 API 入口与登记](#同原型-api-入口与登记)，各入口直接完成下述输出及原调用流程。

### 同原型 API 入口与登记

```c
/* system.c：真实同原型 handler，在 GUEST 中调用，无项目锁、非 VEH。
 * 原函数取自所属静态 handler 定义项 function 指向的导出函数项 target；定义项的 function 由 api 在模块装载匹配时回填、卸载时清除。
 * 同址导出及转发别名共用同一导出函数项的目标、handler 和签名；不同地址不因同名合并。
 * Windows 负责等待、异常和真实对象生命周期；syscall 入口仅解码门参数后调用同一 handler。 */
static VOID WINAPI hook_kernel32_get_system_info(LPSYSTEM_INFO info);
static VOID WINAPI hook_kernel32_get_native_system_info(LPSYSTEM_INFO info);
static BOOL WINAPI hook_kernel32_global_memory_status_ex(LPMEMORYSTATUSEX status);
static BOOL WINAPI hook_kernel32_get_physically_installed_system_memory(PULONGLONG kilobytes);
static BOOL WINAPI hook_kernel32_get_logical_processor_information(PSYSTEM_LOGICAL_PROCESSOR_INFORMATION buffer, PDWORD length);
static BOOL WINAPI hook_kernel32_is_processor_feature_present(DWORD feature);
static VOID WINAPI hook_kernelbase_get_system_info(LPSYSTEM_INFO info);
static VOID WINAPI hook_kernelbase_get_native_system_info(LPSYSTEM_INFO info);
static BOOL WINAPI hook_kernelbase_global_memory_status_ex(LPMEMORYSTATUSEX status);
static BOOL WINAPI hook_kernelbase_get_physically_installed_system_memory(PULONGLONG kilobytes);
static BOOL WINAPI hook_kernelbase_get_logical_processor_information(PSYSTEM_LOGICAL_PROCESSOR_INFORMATION buffer, PDWORD length);
static BOOL WINAPI hook_kernelbase_get_logical_processor_information_ex(LOGICAL_PROCESSOR_RELATIONSHIP relation, PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX buffer, PDWORD length);
static BOOL WINAPI hook_kernelbase_is_processor_feature_present(DWORD feature);
/* 表内基本信息、调试信息和拓扑由画像生成，按length协商输出；表外信息类调用原目标。 */
static NTSTATUS NTAPI hook_ntdll_nt_query_system_information(SYSTEM_INFORMATION_CLASS info_class, PVOID info, ULONG length, PULONG returned);
static NTSTATUS NTAPI hook_ntdll_nt_query_system_information_ex(SYSTEM_INFORMATION_CLASS info_class, PVOID input, ULONG input_length, PVOID info, ULONG length, PULONG returned);
static DWORD WINAPI hook_kernel32_get_active_processor_count(WORD group);
static DWORD WINAPI hook_kernelbase_get_active_processor_count(WORD group);
static DWORD WINAPI hook_kernel32_get_maximum_processor_count(WORD group);
static DWORD WINAPI hook_kernelbase_get_maximum_processor_count(WORD group);
static WORD WINAPI hook_kernel32_get_active_processor_group_count(void);
static WORD WINAPI hook_kernelbase_get_active_processor_group_count(void);
static WORD WINAPI hook_kernel32_get_maximum_processor_group_count(void);
static WORD WINAPI hook_kernelbase_get_maximum_processor_group_count(void);
static BOOL WINAPI hook_kernel32_get_system_cpu_set_information(PSYSTEM_CPU_SET_INFORMATION information,
                                            ULONG length, PULONG returned, HANDLE process, ULONG flags);
static BOOL WINAPI hook_kernelbase_get_system_cpu_set_information(PSYSTEM_CPU_SET_INFORMATION information,
                                            ULONG length, PULONG returned, HANDLE process, ULONG flags);
static VOID WINAPI hook_kernel32_global_memory_status(LPMEMORYSTATUS status);
static VOID WINAPI hook_kernelbase_global_memory_status(LPMEMORYSTATUS status);
/* runtime_int.h；构建期静态服务槽位直接引用以下 syscall handler 入口。
 * 按系统调用入口惯例进入（GUEST、无项目锁、非 VEH）；以 SYSCALL_ARG 读取本次参数并调用同一同原型 handler，完成后回到返回地址。
 * 按 UC_ABI 关联实际 ABI 的链接版本，不增加导出地址发布或注册函数。 */
NTSTATUS SYSCALL_HANDLER(system_syscall_nt_query_system_information) UC_ABI(system_syscall_nt_query_system_information);
NTSTATUS SYSCALL_HANDLER(system_syscall_nt_query_system_information_ex) UC_ABI(system_syscall_nt_query_system_information_ex);
```

本页各同原型入口由 `system.c` 以 [API_EXPORT 与 API_EXPORT_MODULE](../api/api.md#函数项与静态登记接口) 宏直接静态登记：`API_EXPORT_MODULE` 把 DLL 名、项数及本文件由 `API_EXPORT` 生成的 `api_export_define_t` 项放入当前 ABI 注册节；`name` 为导出函数名、`hook` 为对应 handler，生成器按当前 ABI 生成签名对象并在 `API_EXPORT` 中静态引用。装载时 api 按 DLL 名和导出函数名匹配并回填定义项的 `function` 指针，实际卸载时清除；不设运行期导出登记数组或项数。

### 系统初始化接口

```c
/* guest 前由初始化线程在 HOST 调用一次，无项目锁、非 VEH。
 * native_ntdll 借用 loader 初始化局部值，只用于解析本次实际查询入口，不保存模块基址副本。
 * 读取真实地址空间边界和架构事实，唯一写 system_platform，之后进程期只读。
 * 仅保存查询实际消费的元数据，不取得模块或地址空间所有权；实际系统查询失败沿 common。 */
void system_init(gaddr_t native_ntdll);
```

### 系统地址空间元数据

类型定义位置：`src/backend/runtime/handler/system.c`（`struct system_platform`）。

```c
typedef struct system_platform {
    /* system_init写入；查询按实际外部ABI选槽。
     * [0]来自GetSystemInfo的承载视图；WoW64的[1]来自AMD64 Native基本信息查询。 */
    gaddr_t minimum_address[2], maximum_address[2];
    WORD architecture, native_architecture; /* 分别来自GetSystemInfo、GetNativeSystemInfo。 */
} system_platform_t;
/* system_init初始化，普通/AMD64查询共用。 */
static system_platform_t system_platform;
```

### 本 ABI 输出布局

以下是项目为目标 Windows/Wine Native 查询补充的外部 ABI 声明，供 SystemBasicInformation（0）和 SystemKernelDebuggerInformation（0x23）输出使用。公开 SDK 的 SYSTEM_BASIC_INFORMATION 只暴露保留字段和处理器数量，不能据此读取或写入这里需要的地址边界、页数及粒度；本项目没有引入 WDK 依赖。信息类入口依据 [NtQuerySystemInformation](https://learn.microsoft.com/en-us/windows/win32/api/winternl/nf-winternl-ntquerysysteminformation)，适用平台限于[项目平台范围](../../../architecture.md#平台范围)，不声明为跨版本稳定的公开 SDK 类型。

这些记录只表达真实系统输出，按本次外部 ABI 使用 ULONG_PTR / KAFFINITY 及系统对齐，不作为另一套内部状态。system_init 的 AMD64 查询使用对应的完整记录，只把实际 minimum_address / maximum_address 扩展后存入唯一 system_platform，不另建按字段猜测的匿名布局。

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
/* 按信息类写对应的外部输出布局。 */
union {
    system_basic_information_t basic;
    system_kernel_debugger_information_t debugger;
} local;
```

### 系统输出的内部声明

这些私有函数借用当前导出函数项、画像和输出参数，生成或补全本次系统结果；输出缓冲由原调用方持有，真实长度、状态和固定覆盖范围沿本模块输出契约。

```c
/* runtime/handler/system.c 的文件私有声明。 */
/* topo_win32 更新调用方的 in/out length，topo_nt 填写 NT returned。
 * 两者均按实际容量交付本章定义的状态，只借用本次缓冲，不持有项目锁，也不等待系统对象。
 * memory_load 根据 total/available 计算百分比，不读取宿主内存状态。 */
static BOOL topo_win32(bool ex, LOGICAL_PROCESSOR_RELATIONSHIP relation, void *buffer,
                       PDWORD length);
static NTSTATUS topo_nt(bool ex, LOGICAL_PROCESSOR_RELATIONSHIP relation, PVOID info,
                        ULONG length, PULONG returned);
static DWORD memory_load(uint64_t total, uint64_t available);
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
    INIT["HOST：system_init<br/>GetSystemInfo / GetNativeSystemInfo<br/>PE32 另取原生地址空间信息"] -.-> PLATFORM["只读 system_platform"]
    NT["GUEST：hook_ntdll_nt_query_system_information<br/>hook_ntdll_nt_query_system_information_ex"] --> CLASS{"本模块覆盖的信息类？"}
    CLASS -->|否| ORIGINAL["原 Windows 查询 → 返回真实结果"]
    CLASS -->|基本信息 / 调试信息| LOCAL["读取 platform 与 g_hardware_profile<br/>构造本 ABI 局部输出"]
    CLASS -->|处理器拓扑| TOPO["topo_nt / topo_win32 → hardware_topology_write"]
    WIN32["hook_kernel32_get_system_info / hook_kernel32_global_memory_status_ex<br/>hook_kernelbase_get_logical_processor_information_ex<br/>及同族入口"] --> LOCAL
    WIN32 --> TOPO
    PLATFORM -.-> LOCAL
    LOCAL --> OUTPUT["按本接口缓冲、长度与错误约定输出<br/>返回原调用方"]
    TOPO --> OUTPUT
    FEATURE["hook_kernel32_is_processor_feature_present"] --> CPUID["hardware_processor_feature<br/>所需 CPUID 在本次 GUEST 帧普通查询"]
    CPUID --> OUTPUT
```

初始化地址空间状态不保存宿主硬件画像副本。原生 NT 入口直接执行同一 API handler；syscall 门参数解码后普通调用该 handler，返回格式由本次 ABI 决定。

### 系统的 WoW64 原生入口

WoW64 native64 查询沿相同画像生成算法，Windows 输出结构按 AMD64 ABI 编译；拓扑算法由两种位数共用的私有实现定义。system_init 同时读取真实 native64 基本系统信息中的地址空间边界，保存在本模块进程期只读元数据；native64 handler 不使用 32 位承载进程的地址上限。

页面大小与分配粒度借用 common 的 g_page_size 和 g_allocation_granularity，不在本模块复制。

## 4 状态、所有权与期限

`system_platform_t` 由 `system_init` 唯一写入，之后进程期只读，普通查询与 AMD64 查询共用；它只保存查询实际消费的元数据，不取得模块或地址空间所有权。

本 ABI 输出布局的全部记录只表达真实系统输出，按本次外部 ABI 使用 ULONG_PTR / KAFFINITY 及系统对齐，不作为另一套内部状态；局部 `local` 联合体只属于本次 handler 帧，不保留到后续调用。输入输出缓冲由原调用方持有，本次只借用。基础信息的硬件字段由唯一画像生成，地址边界来自初始化时的真实系统结果。调试器固定事实归[进程反调试策略](process.md#反调试)。

所属 ABI 的真实 API 和门参数只借用本次输入输出，状态、长度及画像覆盖范围沿本模块输出契约；调用时不持有项目锁，也不在 VEH 中执行，不取得额外系统状态。

## 5 失败边界

表外信息类与表外查询按原参数调用 Windows 原目标，返回真实结果；实际系统查询失败沿 common。容量不足、返回长度和实际输出异常沿本模块输出契约处理，不增加内部快照或对象；输出缓冲归原调用方，真实长度、状态和固定覆盖范围由本次生成结果决定。调试器固定事实的外部输出布局与 NT 返回码由本模块处理。
