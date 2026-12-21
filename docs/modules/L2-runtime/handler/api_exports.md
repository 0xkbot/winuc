# 内置导出登记

> 所属：[handler 共同边界](handler.md)。

## 用途与登记接口

本页集中列出普通函数的内置导出登记候选及实际同原型入口的归属，并定义各实现文件通过宏在编译期静态登记 handler 与签名的方式。导出函数项、模块索引和期限由 [api](../api/api.md) 管理，具体策略由所属 handler 执行（见[实现索引](handler.md#实现索引)）。

普通函数的 handler 与签名由各实现文件按 DLL 模块以 `API_EXPORT_MODULE` / `API_EXPORT` 宏静态登记；直接系统调用以 `API_SYSCALL_MODULE` / `API_SYSCALL` 放入另一类注册节，复用同一结构布局及同 ABI 的生成签名。WMI / DXGI 的 COM 方法仍在 `api_init` 中主动取得。实际 ntdll 登记时，api 复用导出枚举按函数名匹配 syscall 定义，从真实入口解析编号并建立服务号索引，见[系统调用索引与登记](../api/api.md#系统调用索引与登记)。

两类静态表的 name/hook/signature 及顺序在构建期固定，DLL 登记和移除只回填或清除本模式的 `function` 引用。普通项的 `target` 为真实地址，syscall 项的 `target` 为服务号；两类项的 `hook` 分别是同原型入口和已有门参数入口，二者进入同一 handler 主体。原函数调用继续从普通静态定义的 `function->target` 取得真实地址。执行时普通调用按地址匹配，直接门指令按实际 ABI 和完整服务号查询。

## 内置登记

下表是编译期静态登记的清单：每个登记候选在各 DLL 的静态 handler 表中各有一项普通定义，同址导出别名登记相同真实 handler，不为每个名称生成不同入口。装载时只为当前映像实际存在的直接导出填写 hook 与签名，零 RVA、forwarder 及同址别名按[导出解析](../../L1-common/pe.md#导出解析)和[地址查询](../api/api.md#方法绑定与地址查询)处理；表内模块未装载时由 DLL 装载通知填表，不存在的直接导出保留函数项但不建立 hook。Zw* 不另列静态登记项，与 Nt* 同址时经实际地址命中同一导出函数项。

普通入口用 `API_EXPORT` 引用本原型生成签名。旧 msvcrt 的字面 `time` 别名直接填写同一 `api_export_define_t` 布局，名称仍为 `time`，入口及签名复用本构建真实的 `_time32` / `_time64` 项；完整声明和宽度依据见 [CRT 时间入口](time.md#接口与调用约束)。

线程创建 API 和 CRT 创建入口不建立仅为预登记服务的 HOOK。它们的实际调用、句柄、调度和生命周期交 Windows/CRT；名称、参数和返回值仍沿普通导出识别及通用日志路径处理。线程只有实际接入执行或首次 NX 时才取得后端资源。

GetModuleHandle 系列和资源查询沿 Windows 原流程消费主模块身份，不登记替代处理。模块路径查询只在请求指向样本模块时返回装载时保存的原文件完整路径，其余请求交原函数；对象范围、参数与输出规则见 [process 的主模块身份与原路径契约](process.md#初始化样本的主模块身份)。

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
| SuspendThread、ResumeThread、GetThreadContext、SetThreadContext（thread 控制，见 [thread 接口](thread.md#线程接口)） | kernel32、kernelbase | CreateThread、CreateRemoteThread、CreateRemoteThreadEx 直接交 Windows；Wow64SuspendThread、Wow64GetThreadContext、Wow64SetThreadContext 不在 thread 契约内 |
| NtSuspendThread、NtResumeThread、NtGetContextThread、NtSetContextThread（thread 控制） | ntdll | NtCreateThreadEx 直接交 Windows |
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

UI 与 crypto 行按实际装载模块导出登记；Timeout 原型与行为边界见 [UI](ui.md#ui-自动确认)。表内模块未装载时，由 DLL 装载通知按导出函数名匹配静态 handler 表；不存在的直接导出不建立 hook。

## 静态登记宏

实际同原型入口、syscall 参数入口及静态定义归各 API 的实现文件，完整声明分别见 [memory](memory_hook.md#实际同原型-api-入口)、[thread](thread.md#实际同原型-api-入口)、[process](process.md#实际同原型-api-入口)、[crypto](crypto.md#实际同原型-api-入口)、[ui](ui.md#实际同原型-api-入口)及各画像/时间实现文档。普通模式用 `API_EXPORT_MODULE` / `API_EXPORT`，syscall 模式用 `API_SYSCALL_MODULE` / `API_SYSCALL`；均按导出标识符形成名称并引用同 ABI 的具名签名，不设集中装配入口或全局 API 索引枚举。完整结构与宏声明见 [api](../api/api.md#函数项与静态登记接口)。

```c
static api_export_define_t kernel32_exports[] = {
    API_EXPORT(VirtualAlloc, hook_kernel32_virtual_alloc),
};
API_EXPORT_MODULE(L"kernel32.dll", kernel32_exports);

static api_export_define_t ntdll_exports[] = {
    API_EXPORT(NtSuspendThread, hook_ntdll_nt_suspend_thread),
};
API_EXPORT_MODULE(L"ntdll.dll", ntdll_exports);

static api_export_define_t ntdll_syscalls[] = {
    API_SYSCALL(NtSuspendThread,
        thread_syscall_nt_suspend_thread),
    API_SYSCALL(NtReadFile, 0),
};
API_SYSCALL_MODULE(L"ntdll.dll", ntdll_syscalls);
```

`NtSuspendThread` 的两个入口分别消费普通函数 ABI 和门参数约定，再进入同一个线程 handler。`NtReadFile` 示例只登记签名，直接执行原生门并记录日志。系统调用覆盖以本模式定义的 hook 或 signature 是否非空表达；普通导出的自动签名关联不扩大 syscall 覆盖，冷门未登记服务保留原服务号执行且不打印 syscall 日志。

每个构建只生成承载 ABI 的普通及 syscall 业务登记：PE32 为 x86，原生 x64 为 AMD64。每种构建只执行自己的位数，完整现场交接归 context。一个受监控 API 的全部干预仍由其唯一 handler 完成。

PE32 业务静态登记按承载 ABI 使用本映像的原生指针和地址槽，名称、handler、签名及表指针均为32位，沿 PE32 链接与装载重定位保存。具体布局见[函数项与静态登记接口](../api/api.md#函数项与静态登记接口)。

## 失败边界

本页的静态登记只描述候选，不产生单独的错误结果：表内模块未装载或直接导出实际不存在时不建立 hook，由 DLL 装载通知在模块实际装载时匹配填表；零 RVA、forwarder 及同址别名按[导出解析](../../L1-common/pe.md#导出解析)和[地址查询](../api/api.md#方法绑定与地址查询)处理。线程创建 API、CRT 创建入口、GetModuleHandle 系列与资源查询、本进程退出与子进程入口不登记 HOOK，其请求的结果与错误值沿 Windows/CRT 原调用返回。

静态登记宏的签名缺失或 ABI 不符为编译期错误，不产生运行期登记失败；模块登记及初始化的实际失败边界归 [api](../api/api.md#注册与填表)。
