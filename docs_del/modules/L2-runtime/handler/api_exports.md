# 内置导出登记

> 所属：handler；通过 runtime 的既有登记接口提交策略定义。

本页集中定义普通函数的内置导出登记清单及实际同原型入口的归属；绑定与模块期限由 api 管理，具体策略由所属 handler 执行。

## 内置登记

具体策略的初始化由 loader 组合流程触发。普通函数的静态定义通过 api_register_handlers 提交，WMI / DXGI 方法通过 api_register_methods 提交，随后 api_init 建立实际模块索引。系统调用槽位在构建期独立确定，不执行运行期登记或建表。

普通函数登记发生在模块索引建立前；DLL 装卸只回写或清除这些静态登记的 binding 引用。module/name/hook 只读，api 按实际地址归并并填写 binding；handler 从所属 exports[i].binding 取得准确原 target。系统调用则按 ABI 和服务号直接读取独立槽位的 entry/name/signature，不从普通 binding 取得入口。两种入口调用同一真实原型 handler；handler 对原函数的使用不改变服务号的定位方式。

每个登记候选各有一个api_export项；同址导出别名登记相同真实handler，不为每个名称生成不同薄入口；本文件与各 API 实现文件的职责见对应 handler 文档。下表描述组合点装配的静态登记清单，运行时只为当前映像实际存在的直接导出填表，零 RVA、forwarder 及同址别名按[导出解析](../../L1-common/pe.md#导出解析)和[地址查询](../api.md#方法绑定与地址查询)处理。

线程创建 API 和 CRT 创建入口不建立仅为预登记服务的 HOOK。它们的实际调用、句柄、调度和生命周期交 Windows/CRT；名称、参数和返回值仍沿普通导出识别及通用日志路径处理。线程只有实际接入执行或首次 NX 时才取得后端资源。

GetModuleHandle 系列和资源查询沿 Windows 原流程消费主模块身份，不登记替代处理。GetModuleFileNameA/W、K32/psapi GetModuleFileNameExA/W 则按 [process 的主模块身份与原路径契约](process.md#初始化样本的主模块身份)登记 handler：请求指向样本模块时返回装载时保存的原文件完整路径，其余请求交原函数。路径 handler 与普通导出共用名称识别、参数及返回日志。

| HOOK | 登记候选模块 | 未列入静态登记的入口 |
|---|---|---|
| VirtualAlloc、VirtualAllocEx、VirtualAllocExNuma（memory 分配） | kernel32、kernelbase | — |
| VirtualAlloc2、VirtualAllocFromApp、VirtualAlloc2FromApp（memory 分配） | kernelbase | kernel32 同名入口 |
| NtAllocateVirtualMemory、NtAllocateVirtualMemoryEx（memory 分配） | ntdll | — |
| VirtualProtect、VirtualProtectEx（memory 改权） | kernel32、kernelbase | — |
| VirtualProtectFromApp（memory 改权） | kernelbase | kernel32 同名入口 |
| NtProtectVirtualMemory（memory 改权） | ntdll | — |
| FlushInstructionCache（memory 指令缓存同步） | kernel32、kernelbase | — |
| NtFlushInstructionCache（memory 指令缓存同步，含 syscall） | ntdll | — |
| VirtualFree、VirtualFreeEx（memory 释放） | kernel32、kernelbase | — |
| NtFreeVirtualMemory（memory 释放） | ntdll | — |
| VirtualQuery、VirtualQueryEx（memory 基本查询） | kernel32、kernelbase | — |
| WriteProcessMemory（memory 跨进程写入归档） | kernel32、kernelbase | — |
| NtWriteVirtualMemory（memory 跨进程写入归档） | ntdll | — |
| NtQueryVirtualMemory（memory 基本查询） | ntdll | — |
| MapViewOfFile、MapViewOfFileEx、MapViewOfFileExNuma（memory 映射） | kernel32、kernelbase | — |
| MapViewOfFile3、MapViewOfFile3FromApp、MapViewOfFileNuma2（memory 映射） | kernelbase | kernel32 同名入口 |
| MapViewOfFileFromApp（memory 映射） | kernelbase | kernel32 同名入口 |
| NtMapViewOfSection、NtMapViewOfSectionEx（memory 映射） | ntdll | — |
| UnmapViewOfFile（memory 解除映射） | kernel32、kernelbase | — |
| UnmapViewOfFile2（memory 解除映射） | kernelbase | kernel32 同名入口 |
| UnmapViewOfFileEx（memory 解除映射） | kernelbase | kernel32 同名入口 |
| NtUnmapViewOfSection、NtUnmapViewOfSectionEx（memory 解除映射） | ntdll | — |
| RtlAddVectoredExceptionHandler（runtime：原调用后 VEH 链首维护） | ntdll | kernel32、kernelbase 的 AddVectoredExceptionHandler |
| GetThreadContext、SetThreadContext（thread 控制，见 [thread 接口](thread.md#线程接口)） | kernel32、kernelbase | SuspendThread、ResumeThread、CreateThread、CreateRemoteThread、CreateRemoteThreadEx 直接交 Windows；Wow64SuspendThread、Wow64GetThreadContext、Wow64SetThreadContext 不在 thread 契约内 |
| NtGetContextThread、NtSetContextThread（thread 控制） | ntdll | NtSuspendThread、NtResumeThread、NtCreateThreadEx 直接交 Windows |
| GetModuleFileNameA、GetModuleFileNameW（process 主模块身份，见 [process 初始化样本的主模块身份](process.md#初始化样本的主模块身份)） | kernel32、kernelbase | — |
| K32GetModuleFileNameExA、K32GetModuleFileNameExW（process 主模块身份） | kernel32、kernelbase | kernel32、kernelbase 的 `GetModuleFileNameExA/W`；同址别名按实际地址匹配 |
| GetModuleFileNameExA、GetModuleFileNameExW（process 主模块身份） | psapi | — |
| Sleep、SleepEx、GetTickCount、GetTickCount64、GetSystemTimeAsFileTime、GetSystemTimePreciseAsFileTime、GetSystemTime、GetLocalTime（time） | kernel32、kernelbase | — |
| QueryPerformanceCounter（time） | kernel32 | kernelbase 同名入口；QueryPerformanceFrequency 全部不登记（见 [time 接口](time.md#时间接口)） |
| RtlQueryPerformanceCounter（time） | ntdll | — |
| timeGetTime（time） | winmm、kernel32 | — |
| NtDelayExecution、NtQuerySystemTime、NtQueryPerformanceCounter（time） | ntdll | — |
| _time32、_time64、clock（time） | ucrtbase、msvcrt | ucrtbase 的 `time` |
| time（time） | msvcrt、kernelbase | — |
| _time64（time） | kernelbase | kernelbase 的 `_time32`、`clock` |
| IsDebuggerPresent、CheckRemoteDebuggerPresent（process 反调试） | kernel32、kernelbase | — |
| NtQueryInformationProcess（process 反调试） | ntdll | — |
| NtQuerySystemInformation（system 反调试与画像） | ntdll | RtlGetNativeSystemInformation；同址别名按实际地址匹配，画像范围见 [hardware](hardware/hardware.md#画像入口) |
| NtQuerySystemInformationEx（system 画像拓扑） | ntdll | — |
| GetSystemInfo、GetNativeSystemInfo、GlobalMemoryStatus / Ex、GetPhysicallyInstalledSystemMemory、GetLogicalProcessorInformation、GetDiskFreeSpaceExW、GetDiskFreeSpaceExA、GetDiskFreeSpaceW、GetDiskFreeSpaceA、IsProcessorFeaturePresent（system / volume 画像） | kernel32、kernelbase | — |
| GetActiveProcessorCount、GetMaximumProcessorCount、GetActiveProcessorGroupCount、GetMaximumProcessorGroupCount、GetSystemCpuSetInformation（system）；GetProcessAffinityMask（process） | kernel32、kernelbase | — |
| GetLogicalProcessorInformationEx（system 画像拓扑） | kernelbase | kernel32 同名入口 |
| EnumDisplayDevicesW、EnumDisplayDevicesA（display 画像） | user32 | — |
| MessageBoxA/W、MessageBoxExA/W、MessageBoxIndirectA/W、MessageBoxTimeoutA/W、DialogBoxParamA/W、DialogBoxIndirectParamA/W（[ui](ui.md#ui-自动确认)） | user32 的实际直接导出 | 按实际导出解析 |
| SystemFunction033（[crypto](crypto.md#系统加密)） | advapi32、cryptsp 的实际直接导出 | 按实际转发/同址别名处理 |
| TaskDialog、TaskDialogIndirect（[ui](ui.md#ui-自动确认)） | comctl32 的实际直接导出 | 按实际导出解析 |
| RegQueryValueExA/W、RegGetValueA/W、RegEnumValueA/W（registry） | advapi32、kernelbase | — |
| NtQueryValueKey（registry） | ntdll | — |
| SetupDiGetDeviceRegistryPropertyA/W、SetupDiGetDevicePropertyW、SetupDiGetDeviceInstanceIdA/W（device） | setupapi | — |
| DeviceIoControl（device） | kernel32、kernelbase | — |
| NtDeviceIoControlFile（device）、NtQueryVolumeInformationFile（volume） | ntdll | — |

UI 与 crypto 行按实际装载模块导出登记；Timeout 原型与行为边界见 [UI](ui.md#ui-自动确认)。Zw* 不另列静态登记项，与 Nt* 同址时经实际地址命中同一绑定。表内模块未装载时，由 DLL 装载通知填表；不存在的直接导出不建立绑定。

## 既有登记数组装配

实际同原型入口与静态登记数组归各 API 的实现文件，完整声明分别见 [memory](memory_hook.md#实际同原型-api-入口)、[thread](thread.md#实际同原型-api-入口)、[process](process.md#实际同原型-api-入口)、[crypto](crypto.md#实际同原型-api-入口)、[ui](ui.md#实际同原型-api-入口)及各画像/时间实现文档。api_exports.c 不持有集中薄入口、同名策略转发或全局 API 索引枚举。

```c
/* loader 组合初始化线程，HOST，无项目锁、非VEH。
 * 直接以各实现文件提供的数组与sizeof推导项数调用既有 api_register_handlers；
 * code64 表示本次数组中真实入口的 ABI，不解释系统模块或另建注册状态。
 * 登记数组由各实现文件定义；api回写/清除binding指针，原target由实际地址的唯一binding保存。 */
void api_exports_init(void);
```

api_exports_init 按本页静态候选范围装配 memory、thread、process、time、system、registry、device、volume、display、crypto 和 ui 的已有登记数组。WoW64 所需 x64 数组直接使用各所属文件共源编译的 x64 handler 地址，并以 code64=true 提交既有 api_register_handlers；x86 数组以 code64=false 提交。数组地址和项数由实际定义直接提供，不增加 register_native 转发函数、发布入口地址的函数或运行期转换包装。实际 x64 目标登记为新的地址绑定，原有 x86 绑定保持原状；handler 内部只处理真实外部布局和必要策略差异。一个真实 API 的全部干预仍在其所属的同一个 handler 内完成。
