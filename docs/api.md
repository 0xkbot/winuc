# api：基础注册、目标绑定与同原型 HOOK 入口

本文定义导出登记、方法绑定、地址匹配，以及模块装卸时绑定的更新与失效规则。以下结构和函数均为引擎内部接口。

跨模块接口声明在 `api.h` 中；`api_int.h` 只供 `api.c` 定义内置导出索引和导出项布局。导出数组是 `api.c` 的私有静态状态，专项模块只借用本次调用所需、类型准确的原函数指针。WMI / DXGI 各自管理方法数组、方法地址的取得步骤与临时引用。

api 以 `name`、`hook` 和 `target` 表达持久绑定；dispatch 为本次调用选择入口时，直接借用命中的绑定。内置导出 HOOK 使用长期静态绑定；COM 方法以所属静态模板及实际取得的多地址绑定记录表示。没有 HOOK 的普通 API 只在本次同步日志中即时取得签名，不登记长期绑定。dispatch 按原目标选择入口，具体业务由对应的 [handler](README.md#handler-索引) 处理。

## 画像直接应答的绑定

画像业务见 [hardware](handlers/hardware.md#固定画像直接应答)。api 借用专项方法数组；WMI / DXGI 取得方法地址的步骤见[专项方法绑定](handlers/hardware.md#专项方法绑定)。WMI 为本地对象、枚举器和已完成调用结果的 vtable 登记纯日志绑定；表外的原生对象及枚举仍由 Windows 执行。

## 注册与填表

```c
/* 持久绑定：name / hook 静态只读；hook 为零时只记录 SDK 参数，按原 target 执行。 */
typedef struct api_binding {
    const char *name;              // 静态 HOOK/COM 名；创建记录时写入，发布后只读
    uintptr_t hook;                // 后端自有同原型入口；宿主可寻址，零为纯日志绑定
    _Atomic(gaddr_t) target;       // 长期绑定 release 写 / acquire 读；零表示未绑定或已卸载
} api_binding_t;

typedef struct api_export {
    const char *module;            // 静态模块名；初始化与 DLL 装载通知填表都按它定位实际模块
    api_binding_t binding;         // 此模块中该直接导出的长期绑定；同一 HOOK 在不同模块的直接导出各有一项
} api_export_t;
/* 后端登记的全部内置导出 HOOK，静态只读；module / binding.name / binding.hook 由静态初始化写，binding.target 由填表与卸载通知发布。
 * 以 api_export_index_t 为下标初始化；薄包装按自己的下标借用 &api_exports[i].binding。 */
static api_export_t api_exports[API_EXPORT_COUNT] = { /* api.c 私有静态定义 */ };
```

```mermaid
flowchart LR
    registered[api_export：模块名 / binding.name / binding.hook] --> module[Windows 提供实际模块基址]
    module --> resolve[按内置模块 / 名称查询实际 EAT 的直接导出]
    resolve --> fill[release 写 binding.target]
    pc[原目标地址] --> lookup[api_match 直接匹配静态绑定]
    fill --> lookup
```

`api_export_t` 只描述内置导出 HOOK，其中 `module`、`binding.name` 和 `binding.hook` 为静态只读值。静态表列出支持的模块、名称及其对应的 HOOK，不要求每个平台都导出全部名称。

实际登记范围由本次已映射模块的导出目录决定。api 按清单查询实际 EAT，仅在命中有名的直接导出后发布 `target`。缺席名称没有可绑定的实际入口；EAT 转发项则由解析结果所在模块承接。api 通过手写导出解析填写 `target`，不调用 `GetProcAddress` 或其它 loader 入口。解析只读取已映射映像，因此可以在 DLL 装载通知内完成。

初始化时，api 先登记 DLL 通知，再遍历已装载模块填表。此后每个模块装载时，通知回调解析该模块尚未绑定的项。WMI / DXGI 按各自固定步骤填写方法 `target`。dispatch 读取同一份绑定结果，不另行维护模块生命周期。

### 导出解析

```c
/* 按名字解析已装载映像的导出：导出目录 → 名称表 → 序号 → 地址表 → RVA + 模块基址。
 * 只读映像，不调用 loader 入口；RVA 为 0 表示空槽，RVA 落在导出目录范围内表示 forwarder，两者返回 false。 */
bool pe_export_lookup(gaddr_t base, const char *name, gaddr_t *out);
/* 启动期借用指定的精确读取入口；读取实际失败由 read 在当次调用帧处理。 */
typedef void (*pe_export_read_t)(void *destination, gaddr_t source, size_t size);
bool pe_export_lookup_with_reader(gaddr_t base, const char *name, gaddr_t *out, pe_export_read_t read);
```

导出解析按实际 PE32/PE32+ 可选头取得导出目录，完整 guest 基址不转换为宿主指针。本次读取实际失败沿内部失败边界处理。名称表使用二分查找，不跟随转发项。跟随转发项需要按名字定位其它模块的基址，这会要求调用 loader 入口或维护模块副本，两种做法都与既有约束冲突。

样本经 IAT 或动态解析取得的是所在模块的导出地址，dispatch 按该地址匹配，因此登记范围按导出形态区分：

| 导出形态 | 判定 | 登记 |
|---|---|---|
| EAT 空槽 | 函数 RVA 为 0 | 没有可调用入口，不登记 |
| EAT 转发项 | 导出 RVA 落在导出目录范围内，Windows 解析结果在另一模块 | 不单独登记；需要拦截时登记解析结果所在模块的直接导出 |
| 直接导出：跳转桩 | RVA 在导出目录外，入口代码位于本模块、再跳入其它模块 | 按同一 HOOK 登记本模块的 binding |
| 直接导出：独立实现 | RVA 在导出目录外，本模块自有实现 | 按同一 HOOK 登记本模块的 binding |

直接导出中的跳转桩仍属于本模块的独立调用入口，不能只登记最终目标所在模块。Windows 11 26300 与 Wine 11.0 的 kernel32 / kernelbase 导出目录均含直接导出；Wine 11.0 x64 / 新 WoW64 x86 的 `kernel32.dll!VirtualAlloc` 分别位于 RVA `0x10E70` / `0xF618`，是本模块内的跳转桩，kernelbase 另有同名直接实现。同一业务 HOOK 为每个需接管的直接导出分别建立 binding，见[接口](dispatch.md#接口)。直接导出与转发项只按导出 RVA 是否落在导出目录内区分，不按入口指令字节判断。

#### 内置登记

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
| NtQuerySystemInformation（system 反调试与画像，x64 ntdll 的 RtlGetNativeSystemInformation 与它同一导出 RVA） | ntdll | WoW64 x86 ntdll 的 RtlGetNativeSystemInformation（独立导出，见 [hardware 画像入口](handlers/hardware.md#画像入口)） |
| NtQuerySystemInformationEx（system 画像拓扑） | ntdll | — |
| GetSystemInfo、GetNativeSystemInfo、GlobalMemoryStatus / Ex、GetPhysicallyInstalledSystemMemory、GetLogicalProcessorInformation、GetDiskFreeSpaceExW、GetDiskFreeSpaceExA、GetDiskFreeSpaceW、GetDiskFreeSpaceA、IsProcessorFeaturePresent（system / volume 画像） | kernel32、kernelbase | — |
| GetActiveProcessorCount、GetMaximumProcessorCount、GetActiveProcessorGroupCount、GetMaximumProcessorGroupCount、GetSystemCpuSetInformation（system）；GetProcessAffinityMask（process） | kernel32、kernelbase | — |
| GetLogicalProcessorInformationEx（system 画像拓扑） | kernelbase | kernel32 的同名项（转发项 `api-ms-win-core-sysinfo-l1-1-0.GetLogicalProcessorInformationEx`） |
| EnumDisplayDevicesW、EnumDisplayDevicesA（display 画像） | user32 | — |
| CoCreateInstance、CoCreateInstanceEx（com：Locator 创建触发 WMI 绑定，见 [专项方法绑定](handlers/hardware.md#专项方法绑定)） | combase | ole32 的同名项（转发项 `api-ms-win-core-com-l1-1-0.CoCreateInstance` / `CoCreateInstanceEx`） |
| RegQueryValueExA/W、RegGetValueA/W、RegEnumValueA/W（registry） | advapi32、kernelbase | — |
| NtQueryValueKey（registry） | ntdll | — |
| SetupDiGetDeviceRegistryPropertyA/W、SetupDiGetDevicePropertyW、SetupDiGetDeviceInstanceIdA/W（device） | setupapi | — |
| DeviceIoControl（device） | kernel32、kernelbase | — |
| NtDeviceIoControlFile（device）、NtQueryVolumeInformationFile（volume） | ntdll | — |
| CoGetClassObject（通用创建入口，WMI 专项处理原 CLSID） | ole32、combase | 只登记实际直接导出 |
| D3D11CreateDevice、D3D11CreateDeviceAndSwapChain（d3d11） | d3d11 | — |
| CreateDXGIFactory、CreateDXGIFactory1、CreateDXGIFactory2（dxgi：工厂初始化，见 [专项方法绑定](handlers/hardware.md#专项方法绑定)） | dxgi | — |

Zw* 与对应 Nt* 是 ntdll 的同一地址，不另登记。上表直接导出与转发关系的依据为 Windows 11 26300 System32 / SysWOW64 对应模块的导出目录；表内模块未装载时，由 DLL 装载通知填表。

### 实际卸载与登记资源

api 初始化时调用 `LdrRegisterDllNotification` 登记回调；该登记在进程期有效，不撤销（见[后端生命周期](common.md#后端生命周期)）。该调用要求输出 cookie，但后续没有消费者，因此 cookie 只存于 `api_init` 的局部变量，不长期保存。

通知的 LOADED 分支按 `DllBase` 与 `BaseDllName` 定位模块，再按内置清单查询该模块的实际 EAT。对于模块名相同且 `target` 仍为零的项，该分支解析直接导出，并以 release 原子写入发布 `target`；EAT 转发项和零 RVA 空槽不登记。

UNLOADED 分支使用 `DllBase` 与 `SizeOfImage` 确定实际卸载范围，将静态项与追加项中 `target` 落在该范围内的绑定以 release 原子写入清零，并调用 [call_forget](dispatch.md#日志签名缓存) 清除目标落在该范围内的日志签名缓存项。通知只操作本后端已有字段、读取已映射映像，不分配、释放或打印，也不调用 loader 入口；`call_forget` 只清除既有日志缓存。绑定的静态 `name`、`hook` 及方法数组仍保留，模块重新装载时由 LOADED 分支重新定位 `target`。

`target` 的发布和读取分别使用 release / acquire，不新增模块副本、加载世代或保活引用。[Windows 通知契约](https://learn.microsoft.com/en-us/windows/win32/devnotes/ldrdllnotification)提供实际装卸原因和范围；`FreeLibrary` 返回成功本身不作为已卸载的依据。

### 名称与模块查询的实际消费者

| 消费者 | 最小输入来源 |
|---|---|
| HOOK 绑定 | 注册模块基址与 `pe_export_lookup` 实际结果 |
| API 日志中的函数名 | 已命中业务绑定的静态名；无 HOOK 时先查[日志签名缓存](dispatch.md#日志签名缓存)，未命中再用当前目标所属模块的直接导出名查询生成签名并写入缓存 |
| 参数内容中函数指针的名称 | `api_match` 命中绑定的静态名；未命中时用指针所属模块的直接导出名，只活在本次打印 |

普通日志通过 `common_query_guest` 查询完整的 `gaddr_t` 目标地址，从 `MEMORY_BASIC_INFORMATION64` 取得 MEM_IMAGE 的 `AllocationBase` 作为映像基址，不取得 loader lock，也不增加模块引用或保活引用。内部查询与导出观察读取会保留 LastError 和 TEB.LastStatusValue；观察失败仅影响此次打印，不改变原调用。实际调用终点的名称取得过程见[日志、解析与签名](dispatch.md#日志解析与签名)。

## 方法绑定与地址查询

绑定模板数组由所属业务模块拥有：WMI 与 DXGI 各自定义静态 `api_binding_t` 数组，进程期有效。api 借用模板，拥有额外实际地址记录并管理各 target 的装卸失效，不识别 CLSID、IID、Factory、Adapter 或具体方法槽。

```c
/* api.h；guest 执行前单线程登记，借用数组至进程结束，不复制元素。 */
void api_register_methods(api_binding_t *methods, size_t count);
/* 已登记模板的实际方法代码地址；保留仍存活的旧实现，元数据写锁内不调用系统、不访问 guest；非 VEH。 */
void api_bind_method(api_binding_t *method, gaddr_t target);
/* 所有线程可调用；原子读取固定绑定中的 target，按登记顺序直接匹配。 */
const api_binding_t *api_match(gaddr_t target);
```

每条绑定记录的 `target` 是该实际方法地址的唯一状态。专项取得方法后调用 api_bind_method：首个地址使用静态模板槽；其它实现以 name/hook/实际代码地址追加稳定记录，不覆盖旧实现。相同绑定复用已有记录；实际卸载清零后的同名同 hook 存储可以复用。追加链的根以 release/acquire 发布，节点链接及 name/hook 发布后不变；target 原子读写。登记与卸载清项共用仅含原子操作的叶写锁，锁内只操作绑定元数据；实际分配、释放、Windows 调用和日志均在锁外。匹配读者不持锁。记录存储保留进程期，使 dispatch 借用的绑定在真实调用与日志消费期间有效，不持有 COM 对象或模块引用。初始化填表和 DLL 装卸通知仍直接更新各记录的 target；dispatch 遍历静态项与追加项匹配。`name` 与 `hook` 静态只读。DLL 装卸沿用已有的 Windows 通知时序，卸载失效只清除 `target` 落在实际卸载模块范围内的绑定。

```mermaid
sequenceDiagram
    participant R as runtime 初始化
    participant S as WMI / DXGI
    participant A as api
    participant D as dispatch
    R->>S: wbem_register_methods / dxgi_register_methods
    S->>A: api_register_methods（静态数组）
    R->>A: api_init（登记通知，填写已装载导出）
    S->>S: 实际创建或连接成功后取得方法槽
    S->>A: api_bind_method（模板、实际方法地址）
    S->>S: 释放本次自有引用
    D->>A: api_match（实际函数地址）
    A-->>D: 借用匹配的绑定
    Note over A: DLL 卸载通知按实际地址范围清 target
```

专项绑定的触发点、接口引用和方法槽见 [hardware 的专项方法绑定](handlers/hardware.md#专项方法绑定)。CoCreateInstance / Ex 在真实调用成功后，将本次实际交付接口借给 WMI；CoGetClassObject 借用实际工厂，沿其真实 CreateInstance 返回绑定实际对象；DXGI / D3D11 创建入口则将本次成功交付的真实对象借给 DXGI。专项模块不包含 `api_int.h`，也不读取内部导出索引。

WoW64 后端的原生 NT 同原型入口由 memory 与 handlers 各自持有静态绑定数组，初始化时与 WMI / DXGI 一起登记。api 借用这四组数组至进程结束；AMD64 后端只登记 WMI / DXGI 两组。原生绑定的目标来自本进程已装载的 ntdll64，实际原调用仍在所属的 C64 帧中执行。

WriteProcessMemory / NtWriteVirtualMemory 不保留业务 HOOK 或纯日志持久绑定。样本调用通过普通导出名解析与签名表记录请求和真实返回，Windows 消费原完成量指针（包括 NULL）；写入不发布执行归属。NtWriteVirtualMemory 的原生原型在签名输入中补充，普通日志不依赖写入 handler 或跨 ABI 完成量回传。
