# peb-affinity：PEB 处理器数与亲和性

本主题属 [Wine 补丁](wine.md)。WinUc 在样本执行前由 `hardware_init` 将画像逻辑处理器数写入承载 PEB 的 `NumberOfProcessors`，PE32 的 WoW64 路径也写入实际 PEB64。补丁使固定 Wine 的进程和线程查询及设置入口读取当前 PEB 的处理器数。系统基本信息继续以 Wine 的 `cpu_count` 交付系统处理器数和掩码。 [画像初始化](../../L2-runtime/handler/hardware/hardware.md#初始化接口) · [进程亲和性约定](../../L2-runtime/handler/process.md#wine-亲和性兼容)

## 类型与接口

```c
/* dlls/ntdll/unix/unix_private.h。num_cpus 由当前调用点选择。 */
static inline ULONG_PTR get_system_affinity_mask( ULONG num_cpus );

/* dlls/ntdll/unix/process.c。handle 指向被查询或设置的目标对象。 */
NTSTATUS WINAPI NtQueryInformationProcess( HANDLE handle, PROCESSINFOCLASS class, void *info,
                                           ULONG size, ULONG *ret_len );
NTSTATUS WINAPI NtWow64QueryInformationProcess64( HANDLE handle, PROCESSINFOCLASS class, void *info,
                                                  ULONG size, ULONG *ret_len );
NTSTATUS WINAPI NtSetInformationProcess( HANDLE handle, PROCESSINFOCLASS class, void *info,
                                         ULONG size );

/* dlls/ntdll/unix/thread.c。线程请求使用原信息类和布局。 */
NTSTATUS WINAPI NtQueryInformationThread( HANDLE handle, THREADINFOCLASS class,
                                          void *data, ULONG length, ULONG *ret_len );
NTSTATUS WINAPI NtSetInformationThread( HANDLE handle, THREADINFOCLASS class,
                                        const void *data, ULONG length );

/* dlls/ntdll/unix/virtual.c。wow64 影响用户地址上限。 */
void virtual_get_system_info( SYSTEM_BASIC_INFORMATION *info, BOOL wow64 );
```

`get_system_affinity_mask` 返回 `ULONG_PTR` 低 `num_cpus` 位置位后的掩码。处理器数达到承载类型位宽时返回全 1，数量为零时返回 0。以画像的 24 个处理器为例，有效位域为 `0x00FFFFFF`。查询交付的是实际亲和掩码与该位域的交集。 [掩码实现](../../../../patches/wine/peb-affinity/dlls/ntdll/unix/unix_private.h.patch)

## 状态与所有权

```mermaid
flowchart LR
    PROFILE["hardware_init 写入当前进程 PEB.NumberOfProcessors"] --> QUERY["进程、线程查询"]
    PROFILE --> SET["进程、线程设置"]
    HOSTCPU["Wine 持有 cpu_count"] --> SYS["virtual_get_system_info"]
    SERVER["wineserver 持有目标进程、线程亲和状态"] -->|交付实际掩码| QUERY
    SET -->|原始掩码和相应请求字段| SERVER
    QUERY -->|按 PEB 位域合成查询输出| CALLER["实际调用方"]
    SYS -->|交付系统数目与系统位域| CALLER
```

进程、线程入口取的是执行该请求的 Wine 进程的 `peb->NumberOfProcessors`。目标对象仍由 `handle` 定位，实际掩码由 wineserver 读取和维护。`virtual_get_system_info` 将 `cpu_count` 同时用于 `NumberOfProcessors` 与 `ActiveProcessorsAffinityMask` 的计算。 [系统基本信息](../../../../patches/wine/peb-affinity/dlls/ntdll/unix/virtual.c.patch)

## 调用流程与结果边界

| 入口及信息类 | Wine 消费当前 PEB 位域的方式 |
|---|---|
| `NtQueryInformationProcess` 的 `ProcessBasicInformation`、`ProcessAffinityMask` | 从 `get_process_info` 取得目标进程掩码并取交集，分别写入 `AffinityMask` 和独立输出槽 |
| `NtWow64QueryInformationProcess64` 的 `ProcessBasicInformation` | 将同样的进程查询结果写入 `PROCESS_BASIC_INFORMATION64.AffinityMask`，结构布局沿该入口定义 |
| `NtSetInformationProcess` 的 `ProcessAffinityMask` | 原进程设置入口用该位域判断请求的越界位。请求非零且在位域内时，将原掩码交给 `set_process_info` |
| `NtQueryInformationThread` 的 `ThreadBasicInformation`、`ThreadAffinityMask`、`ThreadGroupInformation` | 从 `get_thread_info` 取得目标线程掩码并取交集，分别写入基本信息、独立掩码或 `GROUP_AFFINITY.Mask` |
| `NtSetInformationThread` 的 `ThreadAffinityMask`、`ThreadGroupInformation` | 把原请求掩码作为 `affinity`，把 PEB 位域作为 `system_affinity` 交给 `set_thread_info`。wineserver 按各自的请求种类处理有效位域、进程约束、对象状态及实际设置 |

进程设置中的零掩码、越界位和尺寸错误由原入口返回 `STATUS_INVALID_PARAMETER`。线程设置由 wineserver 的 `set_thread_info` 按请求类型处理。普通亲和设置先取请求掩码与 `system_affinity` 的交集，再要求结果非零且落在目标进程的亲和范围内。组亲和设置以原请求为准，零值取目标进程亲和掩码与 `system_affinity` 的交集，超出 `system_affinity` 时返回 `STATUS_INVALID_PARAMETER`。保留字段和组号的原有约束在构造组亲和请求之前处理。查询与设置沿实际 Wine 调用的状态返回。 [进程入口补丁](../../../../patches/wine/peb-affinity/dlls/ntdll/unix/process.c.patch) · [线程入口补丁](../../../../patches/wine/peb-affinity/dlls/ntdll/unix/thread.c.patch)
