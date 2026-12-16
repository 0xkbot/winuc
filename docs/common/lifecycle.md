# 后端生命周期、初始化与状态

[common 目录](README.md) · [设计入口](../README.md)

## 后端生命周期

后端的生命周期与进程相同。进程内首次调用[定制接口](../runtime/interfaces.md#定制接口) `UC_CTL_WIN_INIT` 时，后端通过 `InitOnceExecuteOnce` 调用 runtime 的唯一初始化回调，完成一次初始化。此后，只有 `UC_CTL_WIN_INIT` 接管的实例与后端自建的内部实例使用 Windows 后端。`uc_open` 打开的实例保持原 Unicorn 行为，不接入后端，也不触发初始化。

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
| 2 [trace_init](../trace/README.md#写入接口) | 建立 `<cwd>\trace`、预开最小故障通道，读取 `g_log_calls` | 此后的致命失败才有记录目的地 |
| 3 平台策略 | 探测一次 ntdll 的 wine_get_version 导出并写入唯一 g_platform_wine，随后 x86 调用 `SetProcessDEPPolicy` 启用 DEP 并关闭 ATL thunk 仿真，不判定结果；两种位数检查 CET 用户态影子栈（[平台约束](../exception.md#平台约束)） | CET 前提不满足时在此终止；此步骤先于 region、线程交接及画像状态建立 |
| 4 region | `region_init` 建立模块私有当前表 | region 读取前完成 |
| 5 env | 静态 TLS 定位当前线程记录与 NX 输入；建立[终结与返回边界](../runtime/execution.md#终结帧与返回边界)，测量[断点 PC 调整](../exception.md#仿真指令故障向-windows-投递)；以 First=1 注册我方 VEH，句柄由所属 ABI 的 context_veh.c 持有 | 先于 guest 执行与首次 NX |
| 6 [time_init](../handlers/time.md#接口) | 取宿主时间基准 | 时间视图先于 guest |
| 7 system / process / hardware | system_init 保存地址空间元数据，process_init 清零 PEB.BeingDebugged / NtGlobalFlag，hardware_init 写画像 NumberOfProcessors | 先于 guest |
| 8 dispatch / api | WMI / DXGI 主动创建真实对象取得固定方法地址、释放临时接口并登记所属 ABI 签名；WoW64 同时登记 memory_register_native / 各 handler 的 register_native 的原生 NT 绑定，再由 [api_init](../api.md#注册与填表)登记通知、建立已加载模块的两级符号索引 | 模板先于模块登记建立，装卸通知和实际调用共用 api 所有的索引 |
| 9 syscall | `syscall_init` 建立[各实际 ABI 的服务号表](../syscall.md#服务号表)，一次关联已完成的 API 绑定 | API 索引先于服务号表，guest 执行前完成 |

```c
/* runtime 的唯一 InitOnce 回调依次调用 common_init、trace_init、common_platform_init，再建立各模块。
 * common_init 只建立第 1 步基础资源；通道建立前的实际失败直接终止。 */
void common_init(void);
void common_platform_init(void);
```

后端初始化中的资源取得、IO 及已由调用方消费的系统调用结果失败时，沿[致命终止](failure.md#致命终止)路径结束，不经 `UC_CTL_WIN_INIT` 返回。第 3 步的 `SetProcessDEPPolicy` 按现有契约直接调用、不判定返回值。第 2 步建立故障通道之前没有记录目的地。后端自有资源与线程记录不在进程结束前统一释放；已终止线程的记录只在下次线程登记时回收（见 [runtime](../runtime/threads.md#线程登记与回收)）。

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

CONTEXT 大小、组与有效 mask 的规则统一见[系统布局与复制](context.md#系统布局与复制)。

日志开关、目录与句柄归 [trace](../trace/README.md#职责与输出)，common 不另存路径或产物目录。

## Windows/Wine 平台事实

common.c 唯一持有 bool g_platform_wine。runtime 的唯一 InitOnce 回调在第 3 步 common_platform_init 中，以当前 ntdll 是否导出 wine_get_version 取得平台事实，探测辅助操作保存/恢复 LastError 与 TEB.LastStatusValue。此后直到进程退出只读，runtime/exception.c 消费它选择已有平台异常语义，crypto.c 消费它选择原 033 或真实 032；各消费者不保存副本，不重复探测，不增加初始化步骤。common.h 公开只读借用约束，Windows 在进程结束时回收全局存储。

```c
/* common_platform_init 第3步唯一写入；guest执行前发布，进程期只读。
 * exception/crypto借用平台事实，不另行探测或复制。 */
extern bool g_platform_wine;
```
