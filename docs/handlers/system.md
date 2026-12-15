# system：系统信息与处理器查询

## 职责

本模块提供系统信息、内存容量、处理器数量、拓扑、特性及 CPU 集合的通用入口。初始化时保存真实地址空间元数据，查询中的硬件字段使用[唯一画像](hardware/README.md#应答入口与数据来源)生成；表外查询交 Windows。

共享实现在 `system.c`，声明位于 `system.h`，由 api.c 的同原型入口调用。线程、栈、错误值与日志边界见 [dispatch](../dispatch.md#同原型-hook-完成一次调用)。

## 接口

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

## 状态与所有权

地址空间元数据只由 system_init 写入一次，之后所有 system 查询只读使用，数据在进程期内有效。分配粒度直接读取 common 的 g_allocation_granularity，不另存副本。本模块不保存宿主硬件画像，也不需要运行期同步。

```c
typedef struct system_platform {
    gaddr_t minimum_address[2], maximum_address[2]; /* 承载视图与原生 AMD64 视图 */
    WORD architecture, native_architecture;   /* GetSystemInfo / GetNativeSystemInfo */
} system_platform_t;
```

SystemKernelDebuggerInformation 的固定事实见 [process 反调试](process.md#反调试)，输出布局与 NT 返回码由本模块处理。

## WoW64 原生入口

```c
/* HOST32 初始化阶段登记本模块的原生 NT 入口；模板和 target 存储由本模块唯一持有。 */
void system_register_native(void);
```

两种 ABI 的共源编译、状态归属和同原型入口约束见[设计入口](../README.md#两种执行-abi-的实现归属)。本模块的实际 ABI 差异如下。

WoW64 native64 查询沿相同画像生成算法，Windows 输出结构按 AMD64 ABI 编译；拓扑算法由两种位数共用的私有实现定义。system_init 同时读取真实 native64 基本系统信息中的地址空间边界，保存在本模块进程期只读元数据；native64 handler 不使用 32 位承载进程的地址上限。

`system_platform` 由承载模块唯一定义。数组下标 0 保存 GetSystemInfo 返回的承载视图边界；PE32 初始化时，下标 1 保存真实 AMD64 NtQuerySystemInformation 返回的边界。原生 AMD64 handler 只读借用下标 1，普通入口使用下标 0。architecture 和 native_architecture 分别来自 GetSystemInfo 与 GetNativeSystemInfo。

页面大小与分配粒度借用 common 的 g_page_size 和 g_allocation_granularity，不在本模块复制。
