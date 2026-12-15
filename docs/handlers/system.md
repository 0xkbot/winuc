# system

system 的 NT 策略由本模块源码分别编译为承载 ABI 与 PE32 内 AMD64 ABI；策略判定、输出生成和日志使用同一函数体。系统参数及 Windows 输出布局由本次编译 ABI 确定，声明用 UC_ABI 标记内部链接名，不在每个函数检查 CS。原生直接入口只将所属静态 api_binding_t 交给同源策略，不保存 target_address 引用表或另设 native_policy 枚举。

```c
/* HOST32 初始化阶段登记本模块的原生 NT 入口；模板和 target 存储由本模块唯一持有。 */
void system_register_native(void);
```

本模块提供系统信息、内存容量、处理器数量、拓扑、特性及 CPU 集合的通用入口。初始化时保存真实地址空间元数据，查询中的硬件字段使用[唯一画像](hardware.md#应答入口与数据来源)生成；表外查询交 Windows。

共享实现在 `system.c`，声明位于 `system.h`，由 api.c 的同原型入口调用。线程、栈、错误值与日志边界见 [dispatch](../dispatch.md#同原型-hook-完成一次调用)。

```c
void system_init(void); /* 第 7 步，guest 前单线程写地址空间元数据；之后只读 */
NTSTATUS system_nt_query_system_information(const api_binding_t *b, SYSTEM_INFORMATION_CLASS info_class, PVOID info,
                                              ULONG length, PULONG returned);
NTSTATUS system_nt_query_system_information_ex(const api_binding_t *b, SYSTEM_INFORMATION_CLASS info_class,
                                                 PVOID input, ULONG input_length, PVOID info, ULONG length,
                                                 PULONG returned);
VOID system_get_system_info(const api_binding_t *b, LPSYSTEM_INFO info);
DWORD system_get_processor_count(const api_binding_t *b, WORD group);
WORD system_get_processor_group_count(const api_binding_t *b);
BOOL system_get_system_cpu_set_information(const api_binding_t *b, PSYSTEM_CPU_SET_INFORMATION information,
                                             ULONG length, PULONG returned, HANDLE process, ULONG flags);
VOID system_global_memory_status(const api_binding_t *b, LPMEMORYSTATUS status);
BOOL system_global_memory_status_ex(const api_binding_t *b, LPMEMORYSTATUSEX status);
BOOL system_get_physically_installed_system_memory(const api_binding_t *b, PULONGLONG kilobytes);
BOOL system_get_logical_processor_information(const api_binding_t *b, PSYSTEM_LOGICAL_PROCESSOR_INFORMATION buffer,
                                                PDWORD length);
BOOL system_get_logical_processor_information_ex(const api_binding_t *b, LOGICAL_PROCESSOR_RELATIONSHIP relation,
                                                   PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX buffer, PDWORD length);
BOOL system_is_processor_feature_present(const api_binding_t *b, DWORD feature);
```

地址空间元数据只由 system_init 写入一次，之后所有 system 查询只读使用，数据在进程期内有效。分配粒度直接读取 common 的 g_allocation_granularity，不另存副本。本模块不保存宿主硬件画像，也不需要运行期同步。

```c
typedef struct system_platform {
    gaddr_t minimum_address, maximum_address; /* 来自 GetSystemInfo */
    WORD architecture, native_architecture;   /* GetSystemInfo / GetNativeSystemInfo */
} system_platform_t;
```

SystemKernelDebuggerInformation 的固定事实见 [process 反调试](process.md#反调试)，输出布局与 NT 返回码由本模块处理。

## WoW64 原生入口

WoW64 native64 查询沿相同画像生成算法，Windows 输出结构按 AMD64 ABI 编译；拓扑算法由两种位数共用的私有实现定义。system_init 同时读取真实 native64 基本系统信息中的地址空间边界，保存在本模块进程期只读元数据；native64 handler 不使用32位承载进程的地址上限。

```c
typedef struct system_native_metadata {
    uint64_t minimum_address, maximum_address;
    uint32_t page_size, allocation_granularity;
} system_native_metadata_t;
extern system_native_metadata_t system_native_metadata;
```
仅PE32 owner定义，system_init通过真实 native NtQuerySystemInformation 取得地址范围，页大小和分配粒度来自common；C64 handler进程期只读借用。

地址空间元数据由 system_init 保存到本模块唯一固定布局，包含承载接口及原生接口各自的最小/最大地址；两组是 Windows 不同 ABI 的实际返回值，查询按当前 ABI 选取。页面大小和分配粒度仍借用 common 的唯一固定宽度字段，不复制到原生元数据。
