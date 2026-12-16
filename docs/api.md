# api：模块符号索引与同原型 HOOK 绑定

本文定义模块登记、导出解析、方法绑定和地址查询。跨模块接口位于 `api.h`；内置导出清单位于 `api_int.h` / `api.c`。api 统一拥有模块范围及模块内符号索引，dispatch 只消费登记结果，不实时解析导出或查询签名。

下文的 binding 是一条 `api_binding_t` 记录，将原目标地址、名称、日志签名和可选 HOOK 联系起来。“模板”指由所属模块静态定义的绑定记录；api 在初始化及模块装卸时填写其实际目标地址。

阅读顺序：[实际消费者](#职责与消费者) → [绑定数据与登记](#注册与填表) → [卸载和资源](#实际卸载与登记资源) → [地址查询](#方法绑定与地址查询)。具体导出列表见[内置登记](#内置登记)。

## 职责与消费者

| 消费者 | 输入来源 |
|---|---|
| handler 原函数调用 | 具体静态 binding.target |
| API 参数与返回日志 | api_match 返回的 binding.signature |
| 无签名 API 调用名称 | 同一次 api_match 返回的 binding.name |
| 参数中函数指针名称 | 同一次 api_match 返回的 binding.name；无签名仍可显示名称 |
| 模块卸载 | DllBase 定位模块及其全部符号，不扫描其它模块 |

### 画像直接应答的绑定

画像业务见 [hardware](handlers/hardware/README.md#固定画像直接应答)。WMI / DXGI 取得真实 vtable 方法地址的步骤见[专项方法绑定](handlers/hardware/README.md#专项方法绑定)。方法与普通导出共用地址索引；画像处理仍由具体 handler 完成。

## 注册与填表

```c
typedef struct api_binding {
    const char * __ptr64 name;                    // 静态模板名或 api 持有的导出名；发布后只读
    const api_signature_t * __ptr64 signature;    // 登记时关联所属 ABI 的生成签名，NULL 表示无签名；发布后只读
    uint64_t hook;                      // 固定同原型入口；0 表示执行原目标；发布后只读
    _Atomic(gaddr_t) target;             // 唯一实际入口，release 写 / acquire 读；0 为未绑定或已卸载
    uint64_t syscall_hook;              // 固定自定义 syscall 封装；0 表示按真实 NT 入口转交；发布后只读
} api_binding_t;
typedef struct api_export {
    const char *module;                  // 静态小写模块名
    api_binding_t binding;               // handler 薄包装直接借用此记录取得原函数
} api_export_t;

/* 以下仅 api.c 私有。 */
typedef struct api_owned_binding api_owned_binding_t;
typedef struct api_module {
    gaddr_t base;
    size_t size;
    api_binding_t **symbols;             // 按 target 升序，同址按内置导出、方法登记顺序、普通导出排列
    size_t count;
    api_owned_binding_t *owned;          // 本模块取得的普通导出记录；卸载后回到空记录池
} api_module_t;
static api_module_t **api_modules;       // 按 base 升序
static size_t api_module_count, api_module_capacity;

typedef struct api_method_location {
    UNICODE_STRING module;              // 初始化取得的代码模块名，api 复制并持有
    DWORD rva;                          // 方法代码相对所属模块基址的固定偏移
} api_method_location_t;
static struct {
    api_binding_t *methods;             // 所属专项持有的静态数组
    api_method_location_t *locations;   // api 一次分配 count 项，进程期持有
    size_t count;
    bool code64;                       // 此集合所属 ABI，不在每条签名中重复存储
} api_method_sets[11]; // WMI、DXGI、memory、context 及七个原生策略模块
static size_t api_method_set_count;
```

模块内符号数组在模块登记时一次构造，count 表示有效项数；只有动态装卸的模块表保留 capacity 管理扩容。索引只保存 binding 指针，不复制实际地址、名称、handler 或签名。模块范围来自 Windows 的装载信息，仅用于本后端符号索引，不建立模块引用或替代 Windows 模块生命周期。

api_binding_t 的名称与签名指针各使用明确的 64 位存储槽，hook、syscall_hook 和 target 同样为 64 位，两种执行 ABI 直接借用同一记录，不建立 target_address / binding_address 引用表。x86 名称和签名取回通过本 ABI 的访问器完成约定的无损往返，不增加来源判断或窄化校验；可变参数日志必须传访问器返回的本 ABI 指针值。

### 初始化与模块登记

后端启动时先由 WMI / DXGI 主动创建真实对象、取得固定方法地址并关联模板签名；再通过 LdrLockLoaderLock 进入 Windows loader 的串行时序，在同一次持有期间登记 DLL 通知并遍历当前 PEB.Ldr.InMemoryOrderModuleList，最后通过 LdrUnlockLoaderLock 退出。初始化与后续 LOADED 通知共用 module_load，每个实际加载模块只登记一次，不使用 Toolhelp 快照、重复登记判断或模块发布重试。WoW64 同时登记已有原生 AMD64 ntdll，保留 x64 签名及原生 NT 绑定。

Windows loader 的进程级串行化见 [DllMain 的 loader lock 说明](https://learn.microsoft.com/en-us/windows/win32/dlls/dllmain#remarks)，模块链及公开字段见 [PEB_LDR_DATA / LDR_DATA_TABLE_ENTRY](https://learn.microsoft.com/en-us/windows/win32/api/winternl/ns-winternl-peb_ldr_data)。LdrLockLoaderLock / LdrUnlockLoaderLock 的 flags=0 获取与释放语义依据 Wine 11.0 `dlls/ntdll/loader.c` 的实际实现；这里只复用系统 loader 锁，不增加后端装卸锁、世代或加载状态。

`module_load` 一次遍历有名直接导出，按模块名及符号名选择既定 handler，按 PE 可选头确定 ABI 并关联 SDK 签名。普通导出没有 handler 时 hook 为 0；无 SDK 签名的导出仍保存名称，供调用名称日志和函数指针格式化。静态 handler 槽沿既有契约只绑定一个实际入口，已有其它目标的槽不被同名模块覆盖。模块内符号排序后发布，普通 API 调用不再补充符号或缓存空查询结果。

## 实际卸载与登记资源

`api_init` 通过 `LdrRegisterDllNotification` 登记进程期回调。返回的 cookie 没有后续使用者，只保存在初始化局部变量中。收到 LOADED 通知时，api 将 `DllBase`、`SizeOfImage` 和 `BaseDllName` 交给 `module_load`；收到 UNLOADED 通知时，api 按 `DllBase` 精确定位模块，将其所有导出与方法的 `target` 清零，再从模块表移除该模块。通知原因、基址与大小见 [Windows 通知契约](https://learn.microsoft.com/en-us/windows/win32/devnotes/ldrdllnotification)。`FreeLibrary` 成功不代表模块已实际卸载。

模块节点、模块内索引数组由 api 取得，卸载移除后在锁外释放。模块表容器进程期保留。binding 及 api 复制的名称存储保持进程期稳定，使同步查询返回的只读借用不会指向被释放的索引容器；卸载将自有记录放入空记录池，后续模块加载仅复用 name / signature 完全相同的普通导出记录，不改写已经发布的只读字段。静态导出及方法数组仍由定义模块持有，api 借用至进程结束。

模块加载、卸载及初始化登记依赖 Windows loader 串行化，模块表只有这一条写入时序，扩容直接分配后发布，不重试、不重复查重；卸载按已登记基址直接移除。一把 SRW 叶锁保护查询读者和普通导出空记录池。查询持共享锁，发布、模块移除持独占锁；target 使用 release / acquire。导出读取、签名查询、分配、释放和系统调用均在锁外，不嵌套其它后端锁。同步只保护后端索引，样本对 Windows 模块和对象的生命周期前提仍由样本承担。

初始化的 LdrLockLoaderLock、LdrRegisterDllNotification、LdrUnlockLoaderLock 实际失败在发现处经 common 固定通道记录后终止；终止由 Windows 回收进程资源，不返回部分初始化结果。锁 cookie 及通知 cookie 均为本次初始化局部值，前者交还 Windows，后者无后续消费者。装卸通知不打印 API 参数日志；索引不参与普通 Windows 参数和装载合法性判断。

## 方法绑定与地址查询

```c
/* 后端初始化，guest 执行前单线程；实际方法地址已由所属模块取得，
 * 关联指定 ABI 签名，借用静态模板至进程结束。 */
void api_register_methods(api_binding_t *methods, size_t count, bool code64);
/* 任意线程，内部共享锁；返回稳定只读借用，未登记返回 NULL。 */
const api_binding_t *api_match(gaddr_t target);
void api_init(void);
/* HOST32 初始化期解析同进程 AMD64 ntdll 的既定名称并登记同一绑定数组。 */
void api_register_native(api_binding_t *bindings, size_t count);
```

`api_match` 先二分定位 base 不大于目标地址的最后一个模块，以 `target - base < size` 判断归属，再二分匹配模块内的精确 target。无模块或无符号返回 NULL，不执行内存归属查询、导出读取或 `sigdb_find`。

同址直接导出按原名称表顺序归并：存在内置 handler 时保留原内置清单优先级及其名称、签名；否则名称取首个直接导出，签名取首个有 SDK 签名的同址名称。初始化取得的方法优先于普通导出；同址查询采用固定模板登记顺序。API 日志使用 signature.name，函数指针显示使用 binding.name。

方法的名称、签名、handler 以及所属代码位置在初始化时确定。对象实例的创建、销毁不修改登记，api 不持有 COM 对象。

临时真实接口释放前，api 登记非导出方法的模块名与 RVA 为只读位置；WoW64 原生 NT 模板沿首次模块登记取得完整地址归属。模块名及 RVA 只用于模块重载时恢复实际 target，target 仍是执行入口的唯一权威值。位置数组由 `api_register_methods` 按模板数量一次取得，进程期持有；模块名首次归属时复制并持有。

HOST 方法登记通过 [GetModuleHandleExW](https://learn.microsoft.com/en-us/windows/win32/api/libloaderapi/nf-libloaderapi-getmodulehandleexw) 的 FROM_ADDRESS | UNCHANGED_REFCOUNT 与 [K32GetModuleBaseNameW](https://learn.microsoft.com/en-us/windows/win32/api/psapi/nf-psapi-getmodulebasenamew) 取得代码模块名，不增加模块引用；这两项实际失败同样经 common 固定通道终止。

方法集合保留所属 ABI，以区分 WoW64 的同名 x86/x64 模块。后续模块加载按模块名、ABI 和固定 RVA 恢复 target，卸载清零 target；普通导出仍按新映像导出表解析。

运行时不再提供 api_bind_method，不再追加方法地址、扩容模块内符号数组或为方法登记保留重试、查重、别名链及空记录。静态方法数组和只读位置共同提供初始化与重载所需信息，不保存对象身份或 vtable 实例副本。WoW64 原生 NT 模板以 code64=true 登记，其余模板按宿主 ABI 登记。

系统调用服务号表在上述索引完成后建立，只借用稳定 binding；syscall_hook 的调用规范、参数视图及封装归 [syscall](syscall.md#自定义入口与参数宏)，普通 hook 原型保持不变。

## 导出解析

```c
/* 启动期其它模块所需的按名解析仍保留；零 RVA 与 forwarder 返回 false。 */
bool pe_export_lookup(gaddr_t base, const char *name, gaddr_t *out);
typedef void (*pe_export_read_t)(void *destination, gaddr_t source, size_t size);
bool pe_export_lookup_with_reader(gaddr_t base, const char *name,
                                  gaddr_t *out, pe_export_read_t read);
/* api.c 私有；初始化遍历和 LOADED 通知共用。 */
static void module_load(gaddr_t base, size_t size,
                        const UNICODE_STRING *base_name);
static void module_unload(gaddr_t base);
/* 调用方持索引锁。 */
static api_module_t *module_find(gaddr_t address);
```

导出解析只读取已映射映像，以完整 gaddr_t 访问 PE32 / PE32+ 的导出名称、序号和地址表，不调用 GetProcAddress 或其它 loader 入口。零 RVA 没有入口，RVA 落在导出目录中的项是 forwarder，不登记；Windows 最终解析到的直接入口由所属模块登记。依据见 [PE 导出地址表](https://learn.microsoft.com/en-us/windows/win32/debug/pe-format#export-address-table)。本模块内再跳向其它模块的直接跳转桩仍独立登记，不按指令字节合并。

导出读取实际失败在 export_read 记录一次 common 固定故障行后终止；失败发生时 trace 最小通道已经建立。模块及名称分配失败沿 common 私有堆失败边界处理，不发布部分模块，不改变 guest API 参数行为。

## 内置登记

每个登记的直接导出各有一个 `api_export` 项和同原型入口；当前实现及模块职责见对应 handler 文档。下文的系统导出依据均注明对应 Windows / Wine 版本范围。

| HOOK | 登记的直接导出 | 不登记 |
|---|---|---|
| VirtualAlloc、VirtualAllocEx、VirtualAllocExNuma（memory 分配） | kernel32、kernelbase | — |
| VirtualAlloc2、VirtualAllocFromApp、VirtualAlloc2FromApp（memory 分配） | kernelbase | kernel32 无此导出 |
| NtAllocateVirtualMemory、NtAllocateVirtualMemoryEx（memory 分配） | ntdll | — |
| VirtualProtect、VirtualProtectEx（memory 改权） | kernel32、kernelbase | — |
| VirtualProtectFromApp（memory 改权） | kernelbase | kernel32 无此导出 |
| NtProtectVirtualMemory（memory 改权） | ntdll | — |
| VirtualFree、VirtualFreeEx（memory 释放） | kernel32、kernelbase | — |
| NtFreeVirtualMemory（memory 释放） | ntdll | — |
| VirtualQuery、VirtualQueryEx（memory 基本查询） | kernel32、kernelbase | — |
| WriteProcessMemory（memory 跨进程写入归档） | kernel32、kernelbase | — |
| NtWriteVirtualMemory（memory 跨进程写入归档） | ntdll | — |
| NtQueryVirtualMemory（memory 基本查询） | ntdll | — |
| MapViewOfFile、MapViewOfFileEx、MapViewOfFileExNuma（memory 映射） | kernel32、kernelbase | — |
| MapViewOfFile3、MapViewOfFile3FromApp、MapViewOfFileNuma2（memory 映射） | kernelbase | kernel32 无此导出 |
| MapViewOfFileFromApp（memory 映射） | kernelbase | kernel32 的同名项（转发项 `api-ms-win-core-memory-l1-1-1.MapViewOfFileFromApp`） |
| NtMapViewOfSection、NtMapViewOfSectionEx（memory 映射） | ntdll | — |
| UnmapViewOfFile（memory 解除映射） | kernel32、kernelbase | — |
| UnmapViewOfFile2（memory 解除映射） | kernelbase | kernel32 无此导出 |
| UnmapViewOfFileEx（memory 解除映射） | kernelbase | kernel32 的同名项（转发项 `api-ms-win-core-memory-l1-1-1.UnmapViewOfFileEx`） |
| NtUnmapViewOfSection、NtUnmapViewOfSectionEx（memory 解除映射） | ntdll | — |
| RtlAddVectoredExceptionHandler（env：原调用后 VEH 链首维护） | ntdll | kernel32、kernelbase 的 AddVectoredExceptionHandler（转发项） |
| CreateThread、CreateRemoteThread、CreateRemoteThreadEx、SuspendThread、ResumeThread、GetThreadContext、SetThreadContext（thread 控制，见 [thread 接口](handlers/thread.md#接口)） | kernel32、kernelbase | kernel32 / kernelbase 的 Wow64SuspendThread、Wow64GetThreadContext、Wow64SetThreadContext（不在 thread 契约内） |
| _beginthreadex（创建成功登记） | ucrtbase、msvcrt | _beginthread 的自动关闭句柄不按返回值登记 |
| NtCreateThreadEx、NtSuspendThread、NtResumeThread、NtGetContextThread、NtSetContextThread（thread 控制） | ntdll | — |
| GetModuleFileNameA、GetModuleFileNameW（process 主模块身份，见 [process 初始化样本的主模块身份](handlers/process.md#初始化样本的主模块身份)） | kernel32、kernelbase | — |
| K32GetModuleFileNameExA、K32GetModuleFileNameExW（process 主模块身份） | kernel32、kernelbase | kernelbase 的 `GetModuleFileNameExA/W`（与 `K32` 同名项同一导出 RVA）；kernel32 无 `GetModuleFileNameExA/W` |
| GetModuleFileNameExA、GetModuleFileNameExW（process 主模块身份） | psapi | — |
| Sleep、SleepEx、GetTickCount、GetTickCount64、GetSystemTimeAsFileTime、GetSystemTimePreciseAsFileTime、GetSystemTime、GetLocalTime（time） | kernel32、kernelbase | — |
| QueryPerformanceCounter（time） | kernel32 | kernelbase 的同名项（转发项 `NTDLL.RtlQueryPerformanceCounter`）；QueryPerformanceFrequency 全部不登记（见 [time 接口](handlers/time.md#接口)） |
| RtlQueryPerformanceCounter（time，承接 kernelbase 转发项） | ntdll | — |
| timeGetTime（time） | winmm、kernel32 | — |
| NtDelayExecution、NtQuerySystemTime、NtQueryPerformanceCounter（time） | ntdll | — |
| _time32、_time64、clock（time） | ucrtbase、msvcrt | ucrtbase 的 `time`（无导出） |
| time（time） | msvcrt、kernelbase | — |
| _time64（time） | kernelbase | kernelbase 无 `_time32`、`clock` 导出 |
| IsDebuggerPresent、CheckRemoteDebuggerPresent（process 反调试） | kernel32、kernelbase | — |
| NtQueryInformationProcess（process 反调试） | ntdll | — |
| NtQuerySystemInformation（system 反调试与画像，x64 ntdll 的 RtlGetNativeSystemInformation 与它同一导出 RVA） | ntdll | WoW64 x86 ntdll 的 RtlGetNativeSystemInformation（独立导出，见 [hardware 画像入口](handlers/hardware/outputs.md#画像入口)） |
| NtQuerySystemInformationEx（system 画像拓扑） | ntdll | — |
| GetSystemInfo、GetNativeSystemInfo、GlobalMemoryStatus / Ex、GetPhysicallyInstalledSystemMemory、GetLogicalProcessorInformation、GetDiskFreeSpaceExW、GetDiskFreeSpaceExA、GetDiskFreeSpaceW、GetDiskFreeSpaceA、IsProcessorFeaturePresent（system / volume 画像） | kernel32、kernelbase | — |
| GetActiveProcessorCount、GetMaximumProcessorCount、GetActiveProcessorGroupCount、GetMaximumProcessorGroupCount、GetSystemCpuSetInformation（system）；GetProcessAffinityMask（process） | kernel32、kernelbase | — |
| GetLogicalProcessorInformationEx（system 画像拓扑） | kernelbase | kernel32 的同名项（转发项 `api-ms-win-core-sysinfo-l1-1-0.GetLogicalProcessorInformationEx`） |
| EnumDisplayDevicesW、EnumDisplayDevicesA（display 画像） | user32 | — |
| MessageBoxA/W、MessageBoxExA/W、MessageBoxIndirectA/W、MessageBoxTimeoutA/W、DialogBoxParamA/W、DialogBoxIndirectParamA/W（[ui](handlers/ui.md)） | user32 的实际直接导出 | 按实际导出解析 |
| SystemFunction033（[crypto](handlers/crypto.md)） | advapi32、cryptsp 的实际直接导出 | 按实际转发/同址别名处理 |
| TaskDialog、TaskDialogIndirect（[ui](handlers/ui.md)） | comctl32 的实际直接导出 | 按实际导出解析 |
| RegQueryValueExA/W、RegGetValueA/W、RegEnumValueA/W（registry） | advapi32、kernelbase | — |
| NtQueryValueKey（registry） | ntdll | — |
| SetupDiGetDeviceRegistryPropertyA/W、SetupDiGetDevicePropertyW、SetupDiGetDeviceInstanceIdA/W（device） | setupapi | — |
| DeviceIoControl（device） | kernel32、kernelbase | — |
| NtDeviceIoControlFile（device）、NtQueryVolumeInformationFile（volume） | ntdll | — |

UI 与 crypto 行按实际装载模块导出登记；Timeout 原型的平台观察依据与行为边界见 [UI](handlers/ui.md)。其余行中，Zw* 与对应 Nt* 是 ntdll 的同一地址，不另登记。其直接导出与转发关系的依据为 Windows 11 26300 System32 / SysWOW64 对应模块的导出目录；表内模块未装载时，由 DLL 装载通知填表。
