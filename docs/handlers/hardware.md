# hardware：固定硬件画像与 WMI / DXGI

本文定义唯一硬件画像、专项数据生成、CPUID 及 WMI / DXGI 的内部契约。

## 固定画像直接应答

对应的通用 handler 使用唯一画像直接生成固定硬件查询结果；反调试事实归 [process](process.md#反调试)。请求命中画像时，handler 不调用原查询。固定结果不依赖宿主是否存在对应设备、实例或属性，也不依赖其类型、数量或宿主查询是否成功。普通对象创建、打开、关闭、真实资源操作及表外查询继续交 Windows。

### 应答入口与数据来源

`g_hardware_profile` 是固定硬件值的唯一来源。hardware 及 wbem 使用同一份只读定义描述属性类型、单位、结构布局和固定实例身份。各入口读取这些定义生成最终结果，不复制宿主画像，也不增加第二份硬件状态或 provider。

| 入口或事实 | 动作 |
|---|---|
| 系统处理器信息、组与数量、拓扑、CPU Set | 从画像直接生成数量、掩码、签名和完整拓扑记录，直接报告画像所需长度；不让宿主支持情况决定画像入口是否成功 |
| GlobalMemoryStatus / Ex、GetPhysicallyInstalledSystemMemory、系统基本信息中的物理内存 | 直接生成物理总量、可用量、负载及相关换算 |
| GetDiskFreeSpace / Ex、受控磁盘 IOCTL 与卷容量类 | 直接生成容量、几何、NVMe 描述符、扇区对齐及无寻道惩罚属性；不查询真实磁盘或文件系统是否支持这些结果 |
| EnumDisplayDevices 的适配器画像、DXGI GetDesc / 1 / 2 / 3 | 直接生成显卡名称、PCI 四元组、显存和画像标志；GetDesc 系列不调用原方法取得描述 |
| SetupAPI 的表内设备属性和实例标识 | 从本次设备类与属性编号选择固定值，直接生成类型、长度及数据；不先读取同一宿主属性 |
| 硬件注册表的 Win32 / NT 表内值及值枚举 | 按请求路径选择固定目录；命名查询与按 index 枚举共用该目录的值名、类型、内容及顺序，不查询真实 ClassGUID、真实值名或真实值内容 |
| WMI 表内类的查询、枚举、属性与文本 | 使用本地枚举器及画像对象，固定条数、类型和值；不向真实 provider 提交画像查询，不以真实属性集合决定画像属性是否可见 |
| PEB、KUSER_SHARED_DATA、CPUID 中的固定身份和数量 | 继续由既有初始化、共享页读取及 CPUID 合成入口生成；各入口同源 |

混合结构的字段按来源直接填写：

| 结构 | 固定字段 | 非画像字段来源 |
|---|---|---|
| SYSTEM_INFO | 处理器数量、掩码、类型、级别和签名 | 页大小用 common 的 g_page_size；分配粒度用 common 的 g_allocation_granularity；地址上下限、当前与 native 架构由 system_init 读取后只读保存 |
| SystemBasicInformation | 画像物理页数、最高页号、处理器数量及掩码；最低页号 0，timer_resolution 156250 | 页大小、分配粒度与地址范围同 SYSTEM_INFO |
| MEMORYSTATUS / EX | 物理总量、可用量与负载 | GetPerformanceInfo 的真实 CommitLimit / CommitTotal / PageSize 生成提交额度；VirtualQuery 遍历本进程地址范围生成可用虚拟地址空间；真实调用失败经 common |
| GetProcessAffinityMask | 当前进程 system mask 为画像掩码 | process mask 及调用结果来自真实调度查询；system mask 的生成不以原查询成功为前提 |
| DXGI GetDesc 系列 | 描述、PCI 四元组、全部显存、Flags 和抢占粒度；AdapterLuid 固定为 {LowPart=1, HighPart=0} | 实际 Adapter 对象仍归 Windows；描述中的固定 LUID 不作为真实资源选择凭据 |

提交页数与页大小的含义见 [PERFORMANCE_INFORMATION](https://learn.microsoft.com/en-us/windows/win32/api/psapi/ns-psapi-performance_information)，本进程连续页范围及状态见 [VirtualQuery](https://learn.microsoft.com/en-us/windows/win32/api/memoryapi/nf-memoryapi-virtualquery)，平台元数据入口见 [GetSystemInfo](https://learn.microsoft.com/en-us/windows/win32/api/sysinfoapi/nf-sysinfoapi-getsysteminfo)。

真实地址空间元数据由 [system 的 `system_platform_t`](system.md) 持有，`system_init` 写入后只读；hardware 只提供固定画像及专项生成。

请求身份只来自原参数及已有对象入口。SetupAPI 读取调用方的 SP_DEVINFO_DATA.ClassGuid；注册表仅使用 NtQueryKey 将已有 HKEY 定位到请求路径，HKLM + subkey 形式则直接拼接路径；WMI 按查询类名或 GetObject 路径选择固定定义。不得另查真实 ClassGUID、__CLASS、属性集合、值名或实例来决定画像输出。普通设备集合、键、COM 工厂及接口取得仍使用实际对象，不新增虚拟句柄、句柄分类缓存或注册表副本。

CPU 可执行特性遵守 [CPUID](#cpuid) 与 emu 的实际指令能力契约；时间视图归 [time](time.md)。

### 直接完成与输出

所有受控查询在本次 handler 内生成最终输出并返回。普通调用只保留调用帧上的临时结果，不创建请求表、后台任务或跨返回缓冲引用。

```mermaid
sequenceDiagram
    participant S as 样本
    participant D as dispatch / 同原型入口
    participant H as 画像 handler
    participant P as 只读画像与属性定义
    participant W as Windows
    S->>D: 原 API / COM 方法调用
    D->>H: 原形参与原调用帧
    alt 命中画像
        H->>P: 读取固定事实、类型与单位
        P-->>H: 本次输出所需数据
        H->>H: 生成结构、所需长度、状态和格式化日志
        H-->>S: 本次调用直接返回
    else 表外查询或普通资源操作
        H->>W: 按原原型调用
        W-->>S: 原结果
    end
```

- C/Python 公开接口与各 API / SDK 的原型不变。命中画像的成功、缓冲不足和枚举结束由生成结果决定；不转发宿主错误来决定是否生成固定值。
- 长度协商是输出协议：由实际生成内容计算所需长度并按该 API 的输出形式交付，不增加参数、指针、句柄、对象或状态预检。可选输出按原接口的可选语义填写。
- 受控硬件 IO 直接写输出、返回字节数和 IOSB；有 OVERLAPPED 时同时写其完成状态和字节数。该类请求不返回 PENDING，不设置事件，不排队 APC，不产生 IOCP 包。取消与完成消费没有对应的后端在途请求。
- 格式化 API 参数日志保留。画像干预行只报告本次生成值、实际长度与结果；不读取宿主值来制作“原值改为新值”的日志，也不为判断是否打印而比对宿主值。
- handler 内部必要分配、字符串或 VARIANT 操作的实际失败继续归 common；不把内部 bug 转成样本错误或成功。

干预日志格式示例（不是运行证据）：

```text
DeviceIoControl 画像IO：control=0x2d1400，bytes=8，返回=1
IWbemClassObject::Get 画像生成：Win32_Processor.NumberOfCores=16，返回=0x00000000
IDXGIAdapter::GetDesc 显卡画像：Description=L"NVIDIA GeForce RTX 4090"，VendorId=0x10de，DeviceId=0x2684，SubSysId=0x16e110de，Revision=0xa1，DedicatedVideoMemory=25769803776，DedicatedSystemMemory=0，SharedSystemMemory=17179869184，返回=0x00000000
```

### WMI 的固定序列与回调

WMI 表内十类统一使用固定序列。其中，Win32_PhysicalMemory 的条数为 `memory_modules`，其余九类各一条。过滤后的条数由画像条件求值决定，不通过枚举或丢弃宿主实例获得。各类固定属性和值继续使用同一份定义，SELECT 条件与投影也复用同一解析器及取值函数。

| 请求 | 时序 |
|---|---|
| GetObject | 按请求中的类名或固定实例路径直接生成本地对象；半同步形式交付已完成的本地 IWbemCallResult，无后台请求 |
| GetObjectAsync | 当前调用内向原 sink 交付本地对象并报告终态；表内不存在的实例直接报告 WBEM_E_NOT_FOUND，不查询 provider |
| ExecQuery / CreateInstanceEnum（含半同步标志） | 本次解析画像请求、建立 query 与枚举对象，直接交付本地枚举器 |
| Next / Skip | 在枚举对象的固定索引上筛选并推进；Next 只为实际交付项创建本地结果对象，Skip 不创建对象 |
| Reset / Clone | 直接复位游标，或复制当前游标到独立枚举对象；不先调用 provider 方法 |
| ExecQueryAsync / CreateInstanceEnumAsync | 在当前调用中完成筛选，直接调用原 sink 的 Indicate 交付画像，再调用 SetStatus 报告终态，随后返回；不提交真实异步查询 |
| NextAsync | 在当前调用中消费同一枚举对象，交付至本次数量或序列结束，回调完成后返回 |
| CancelAsyncCall | 画像请求在发起调用返回前已经完成，不保存取消记录；没有画像在途操作的取消按原服务接口执行 |
| Get / GetNames / 属性 Next / GetObjectText | 从本地属性定义、已交付对象值与同一投影生成，不先取得 provider 属性或 MOF 再覆盖 |

回调在同一真实线程、样本环境和样本栈中按原型执行。回调引发的 guest 重入沿 env 既有路径处理，不创建线程或 apartment。

Indicate 实际失败时，handler 停止本次后续交付，并以该结果报告终态；SetStatus 实际失败时，发起方法返回该失败结果。成功时，发起方法返回成功；NextAsync 的序列不足通过终态报告。

请求期间，handler 暂持 sink 和枚举对象的引用，并在返回前释放这些临时引用。回调期间不持项目锁；sink 只有自行 AddRef，才能在回调后保留已交付对象。

query 在发布前完成类、条件和投影的构造，并捕获 ProcessorId；发布后只读。GetObject 的路径选择和对象种类归[固定对象路径](#固定对象路径)，不经原生对象属性识别。表外类及未知查询语言直接交原服务；本地画像类中未定义的属性按本地 schema 缺席处理，不为补字段向 provider 查询。固定结果的系统属性、实例键及文本共用各类定义，不另建手写文本来源。

本地对象的接口范围与 Clone 行为见[枚举所有权](#枚举所有权)及[画像实例对象](#画像实例对象)。

### 状态与接口

| 状态 | 所有者、同步与寿命 |
|---|---|
| 固定硬件值及类 / 属性定义 | 现有 hardware / wbem 静态只读定义，进程期有效 |
| WMI query | 发起调用创建；枚举对象与结果对象各持实际引用；发布后只读，最后 Release 清理 |
| WMI 枚举对象 | 本地 COM 枚举器自身持有；叶锁只保护 cursor 的领取、复位和复制，锁外筛选、创建对象及回调；最后 Release 归还 query |
| WMI 结果对象 | 持 query、类/实例种类与已交付本地值；叶锁仅保护 Put / Clone 值及属性枚举位置，最后 Release 释放 |
| WMI 已完成调用结果 | 发起 GetObject 创建，仅持最终 HRESULT 与结果对象的一份引用；发布后只读，无锁、游标或在途状态，最后 Release 归还对象 |
| 画像 API 本次输出 | 调用帧临时值，调用方接收输出；handler 返回即结束借用 |

内部枚举和对象接口如下；SDK HOOK 原型见 [COM 接口 handler](#com-接口-handler)。枚举器和结果对象构造分别持有 query 引用；已完成调用结果另持结果对象引用。

```c
/* wbem_enum.h：另持 query 引用；Next 输出引用交 caller Release。
 * 仅游标在叶锁内更新，筛选、对象创建和回调在锁外。 */
IEnumWbemClassObject *wbem_enum_create(wbem_query_t *query);
/* 异步服务在当前调用内用临时枚举对象完成全部交付并释放；终态保留服务查询语义。 */
HRESULT wbem_enum_deliver(wbem_query_t *query, IWbemObjectSink *sink);
/* wbem_view.h：另持 query 引用，最后 Release 归还；kind 由创建入口写入，供系统属性、文本及 Clone 使用。
 * 本地值分配实际失败经 common 终止；构造时无项目锁、非 VEH。 */
typedef enum wbem_object_kind { WBEM_OBJECT_CLASS, WBEM_OBJECT_INSTANCE } wbem_object_kind_t;
IWbemClassObject *wbem_view_create(wbem_query_t *query, ULONG instance_index, wbem_object_kind_t kind);
/* 另持 object 的一份引用；object 在失败终态为 NULL，返回引用交 caller Release。 */
IWbemCallResult *wbem_call_result_create(IWbemClassObject *object, HRESULT status);
```

hardware_io 只负责生成设备 IO 画像，通用入口归 device 与 volume。普通创建、关闭、等待和端口操作调用原目标，并保留参数日志；后端不为画像登记句柄、请求或完成状态。访存、原子操作和原生交接均不消费画像请求。

### 设备 IO 单次分派

一次 `hardware_device_output` 同时完成范围选择与固定输出生成；受控范围为[画像入口](#画像入口)列出的控制码、PropertyStandardQuery 与四项存储属性。

```c
/* hardware_io.c；两个设备 IO handler 在原线程、样本环境下调用，无项目锁、非 VEH。
 * true：本次已生成最终 NTSTATUS 与实际交付 bytes，包括缓冲不足或部分输出；
 * false：表外请求，未写 guest 输出，调用方以原形参直接调用原 API，忽略 status / bytes。
 * input 先消费至本次局部结果，允许 input / output 共用缓冲；返回后不保留任何借用。 */
bool hardware_device_output(ULONG control, const void *input, void *output,
    ULONG capacity, NTSTATUS *status, ULONG_PTR *bytes);
```

`device_io_control` 与 `device_nt_io_control_file` 调用该生成器；原生 AMD64 的 `native_policy_device_io64` 调用同源的 `hardware_device_output64`。Win32 入口使用 status / bytes 填写 returned、OVERLAPPED 与 BOOL；失败时将 BUFFER_OVERFLOW 映射为 ERROR_MORE_DATA，其余缓冲不足结果映射为 ERROR_INSUFFICIENT_BUFFER，成功时不改 LastError。两个 NT 入口填写各自 ABI 的 IOSB，并直接返回生成器给出的同一 NTSTATUS。生成器内部操作按所属架构保留当前错误值；Win32 的实际错误输出由入口写入。长度协议见[画像入口](#画像入口)，卷信息入口独立按信息类生成。

## 接口

hardware.h 只暴露唯一画像、CPUID/处理器特性、硬件身份生成及专项数据生成接口。通用 Windows API 的同原型 handler 分属 registry、device、volume、system、process 和 display，各模块负责原调用、输出布局及日志。这些 handler 均在原线程、样本环境和样本栈中运行，不持项目锁，也不在 VEH 中执行。

```c
void hardware_init(void); /* 只初始化硬件事实：PEB.NumberOfProcessors */
BOOL hardware_processor_feature(DWORD feature);
void hardware_gpu_id(wchar_t id[128]);
void hardware_disk_instance_id(wchar_t id[128]);
char *hardware_utf8(const wchar_t *text); /* 私有堆，caller 释放 */
typedef struct hardware_registry_directory hardware_registry_directory_t;
const hardware_registry_directory_t *hardware_registry_find(const wchar_t *path);
size_t hardware_registry_count(const hardware_registry_directory_t *directory);
bool hardware_registry_value(const hardware_registry_directory_t *directory,
    const wchar_t *name, hardware_value_t *value);
void hardware_registry_at(const hardware_registry_directory_t *directory, size_t index,
    const wchar_t **name, hardware_value_t *value);
bool hardware_device_value(const GUID *class_id, DWORD property, hardware_value_t *value);
bool hardware_device_instance(const GUID *class_id, hardware_value_t *value);
size_t hardware_topology_write(bool ex, LOGICAL_PROCESSOR_RELATIONSHIP relation, BYTE *out);
bool hardware_relation_known(LOGICAL_PROCESSOR_RELATIONSHIP relation);
unsigned hardware_signature_family(void);
unsigned hardware_signature_model(void);
KAFFINITY hardware_processor_mask(void);
```

设备 IO 生成接口见[设备 IO 单次分派](#设备-io-单次分派)。画像注册表目录在进程期内只读借用；生成的值写入本次调用帧拥有的 hardware_value_t。命名查询与枚举共用同一目录。输出、编码和原调用归 [registry](registry.md)，SetupAPI 格式转换归 [device](device.md)。

## 必需硬件画像

画像结构和接口归 hardware.h，常量由后端画像模块唯一定义。API/WMI/DXGI/传感器/CPUID 按各自单位读取。

画像字段由固定定义直接生成。查询结果不承诺实际资源分配；真实进程资源字段按[直接应答](#应答入口与数据来源)的数据来源填写。

```c
typedef enum hardware_cache_scope {
    HW_CACHE_PERFORMANCE, HW_CACHE_EFFICIENCY, HW_CACHE_PACKAGE
} hardware_cache_scope_t;
typedef struct hardware_cache_profile {
    hardware_cache_scope_t scope;      // 缓存归属核心组或封装
    PROCESSOR_CACHE_TYPE type;
    unsigned level, bytes, ways, sharing_cores; // 层级、容量、路数、共享核心数
} hardware_cache_profile_t;
typedef struct hardware_profile {
    uint64_t memory_bytes, available_memory_bytes, disk_bytes, free_disk_bytes; // 固定容量与可用量，字节
    unsigned memory_modules, memory_speed_mhz; // 固定 DIMM 数与频率，容量按总量等分
    wchar_t memory_manufacturer[64], memory_part_number[32];
    unsigned disk_bytes_per_sector, disk_sectors_per_cluster; // API / WMI 共用几何
    unsigned disk_tracks_per_cylinder, disk_sectors_per_track;
    wchar_t disk_manufacturer[64];
    wchar_t system_manufacturer[64], system_model[64];
    wchar_t disk_model[64], disk_serial[32], disk_firmware[16];
    unsigned performance_cores, efficiency_cores;
    unsigned performance_threads, efficiency_threads; // 各类每核线程数；逻辑处理器总数由此计算
    char cpu_vendor[13];               // CPUID leaf 0 厂商串
    char cpu_brand[49];
    unsigned cpu_signature;            // CPUID leaf 1 EAX 与系统/API 处理器签名
    unsigned cpu_mhz, cpu_max_mhz, cpu_bus_mhz; // 当前/TSC、最大与外部时钟
    unsigned cpuid_max_basic, cpuid_max_extended; // 画像叶范围
    wchar_t gpu[128];                  // 显示适配器名称
    unsigned gpu_vendor_id, gpu_device_id, gpu_subsystem_id, gpu_revision; // 完整 PCI 四元组
    wchar_t gpu_manufacturer[64], gpu_driver_version[32];
    uint64_t gpu_memory_bytes;         // 专用显存，字节：24GiB
    unsigned temperature_tenths;       // 0.1°C；WMI 传感器固定读数，宿主有无该类实例都返回
    uint64_t fan_rpm;                  // RPM；同上
    unsigned cache_line_bytes;
    hardware_cache_profile_t caches[7];
} hardware_profile_t;
extern const hardware_profile_t g_hardware_profile; // 进程期只读，共同消费者借用
static inline unsigned hardware_logical_processors(void); // 各类核心数 × 每核线程数之和（画像为 24）
```

```mermaid
flowchart LR
    profile[g_hardware_profile：进程唯一只读画像] --> api[系统信息 / 内存 / 磁盘 / 显示 API]
    profile --> com[WMI / DXGI / 传感器结果]
    profile --> cpuid[CPUID 合成叶]
    profile --> direct[PEB.NumberOfProcessors / KUSER_SHARED_DATA 数量与处理器特性]
    host[宿主 CPU] --> features[CPUID 执行特性位]
```

画像型号不表示实际硬件。拓扑统一为单组、单封装、单 NUMA 节点；Core/Package/NUMA/Cache/Group、RelationAll、系统数量和活动掩码共用同一套记录。profile 的初始化定义给出下表中的缓存规格（画像设定值，取 Intel 公开的 Alder Lake P 核 / E 核缓存规格，不是本机观察）：

| `g_hardware_profile` 字段 | 值 |
|---|---|
| `memory_bytes` / `available_memory_bytes` | 32GiB / 24GiB |
| `memory_modules` / `memory_speed_mhz` | 2 / 4800 |
| `memory_manufacturer` / `memory_part_number` | `Kingston` / `KF548C38BB-16` |
| `disk_bytes` / `free_disk_bytes` / 几何 | 2,000,000,000,000 / 1,000,000,000,000；512 × 8 字节/簇 |
| `system_manufacturer` / `system_model` | `ASUSTeK COMPUTER INC.` / `System Product Name`（画像设定） |
| `disk_model` / `disk_serial` / `disk_firmware` | `Samsung SSD 990 PRO 2TB` / `S7DNNX0W000001` / `4B2QJXD7`（画像设定） |
| CPU 频率与叶范围 | 当前与 TSC 3000MHz，最大 5200MHz，外部 100MHz；最大基本叶 0x1F、扩展叶 0x80000008 |
| GPU 附加标识 | subsystem 0x16E110DE，revision 0xA1；厂商 `NVIDIA`，驱动 `32.0.15.6094`（画像设定） |
| `performance_cores` × `performance_threads`，`efficiency_cores` × `efficiency_threads` | 8 × 2，8 × 1（逻辑处理器总数 24） |
| `cpu_vendor` / `cpu_brand` / `cpu_signature` | `GenuineIntel` / `12th Gen Intel(R) Core(TM) i9-12900K` / `0x00090672`（family 6，model 0x97，stepping 2） |
| `gpu` / `gpu_vendor_id` / `gpu_device_id` / `gpu_memory_bytes` | `NVIDIA GeForce RTX 4090` / `0x10DE` / `0x2684` / 24GiB |
| `temperature_tenths` / `fan_rpm` | 450 / 1200 |
| `cache_line_bytes` | 64 |
| `caches`（归属、类型、层级、容量、路数、共享核心数） | P 核 L1D 48KiB 12 路 1 核；P 核 L1I 32KiB 8 路 1 核；P 核 L2 1.25MiB 10 路 1 核；E 核 L1D 32KiB 8 路 1 核；E 核 L1I 64KiB 8 路 1 核；E 核 L2 2MiB 16 路 4 核；封装 L3 30MiB 12 路 16 核 |

### 画像入口

本节列出直接应答范围；各 SDK 原型见[接口](#接口)，字段和值见[必需硬件画像](#必需硬件画像)。

| 类别 | 入口与选择条件 |
|---|---|
| 系统信息 | GetSystemInfo / GetNativeSystemInfo；NtQuerySystemInformation 的 0x00 / 0x23 / 0x49；NtQuerySystemInformationEx 的 0x6B |
| 处理器 | GetActive/MaximumProcessorCount、GetActive/MaximumProcessorGroupCount、GetLogicalProcessorInformation / Ex、GetSystemCpuSetInformation；指令特性按 CPUID / emu 能力 |
| 内存与容量 | GlobalMemoryStatus / Ex、GetPhysicallyInstalledSystemMemory、GetDiskFreeSpaceW/A、GetDiskFreeSpaceExW/A |
| 设备 IO | IOCTL_DISK_GET_DRIVE_GEOMETRY / EX、IOCTL_DISK_GET_LENGTH_INFO、IOCTL_STORAGE_READ_CAPACITY；IOCTL_STORAGE_QUERY_PROPERTY 的 PropertyStandardQuery 与 Device / AccessAlignment / Adapter / DeviceSeekPenalty 属性 |
| 卷信息 | NtQueryVolumeInformationFile 的 FileFsSizeInformation（3）、FileFsFullSizeInformation（7）、FileFsSectorSizeInformation（11） |
| 显示 | EnumDisplayDevicesW/A 的顶层适配器：固定一项，后续 index 为枚举结束；device 非 NULL 的监视器枚举交原方法；DXGI GetDesc / 1 / 2 / 3 直接生成 |
| SetupAPI | 显示/磁盘 ClassGuid 的描述、友好名、厂商、硬件/兼容 ID、实例 ID，以及同源 DEVPROPKEY |
| 硬件注册表 | [固定注册表目录](#固定注册表目录)中的 CPU、BIOS、显示驱动类和固定设备路径；Win32 查询、固定值枚举及 NT 值信息类 1 / 2 / 3 / 4 |

对于未知的拓扑关系、表外的 IOCTL、存储属性和卷信息类，以及非画像命名空间，handler 只执行原调用。可选输出遵守原签名；A/W 转换只改变编码，不改变事实。

存储设备描述支持 8 字节 STORAGE_DESCRIPTOR_HEADER 查询，此时只返回 Version/Size 并报告成功。其它缓冲不足的描述符查询交付缓冲能容纳的前缀，并返回 STATUS_BUFFER_OVERFLOW / ERROR_MORE_DATA。其余受控设备或卷查询使用固定结构；缓冲不足时不写输出，返回 STATUS_BUFFER_TOO_SMALL / ERROR_INSUFFICIENT_BUFFER，成功时返回实际结构字节数。文件对象及输出内存归调用方，不建立异步通知。

### 固定注册表目录

hardware_query 的私有静态只读目录同时用于路径分类、命名查询和按 index 枚举；目录不复制宿主键或值。路径按 ASCII 不区分大小写匹配；SYSTEM 下的 CurrentControlSet 与 ControlSet 加三位十进制数字使用相同目录，不查询当前控制集。

| HKLM 下请求路径 | 按 index 从 0 开始的固定值名顺序 |
|---|---|
| `HARDWARE\DESCRIPTION\System\CentralProcessor\<处理器子键>` | ProcessorNameString、VendorIdentifier、~MHz、Identifier |
| `HARDWARE\DESCRIPTION\System\BIOS` | SystemManufacturer、SystemProductName |
| `SYSTEM\<控制集>\Control\Class\{4d36e968-e325-11ce-bfc1-08002be10318}\<适配器子键>` | DriverDesc、HardwareInformation.AdapterString、HardwareInformation.ChipType、ProviderName、DriverVersion、MatchingDeviceId、HardwareInformation.qwMemorySize、HardwareInformation.MemorySize |
| `SYSTEM\<控制集>\Enum\<固定显卡实例 ID>` | DeviceDesc、FriendlyName、Mfg、HardwareID、CompatibleIDs、ClassGUID |
| `SYSTEM\<控制集>\Enum\<固定磁盘实例 ID>` | DeviceDesc、FriendlyName、Mfg、HardwareID、CompatibleIDs、ClassGUID |

固定显卡实例 ID 由 hardware_gpu_id 生成的 PCI 标识追加 `\0000` 得到；固定磁盘实例 ID 直接使用 hardware_disk_instance_id 的结果，与 SetupAPI 画像共用来源。设备路径只匹配这两个固定身份，不把任意 PCI 或 SCSI 设备归入画像类别。处理器子键、适配器子键各匹配一个非空路径分量，不接管其更深后缀。其它路径交原函数。

各项内容与既有 profile 及 SetupAPI 字段生成共用来源。ClassGUID 分别固定为显示/磁盘类 GUID 字符串，类型为 REG_SZ；HardwareID / CompatibleIDs 为 REG_MULTI_SZ；HardwareInformation.AdapterString / ChipType 为含终止 NUL 的 UTF-16 REG_BINARY；~MHz / HardwareInformation.MemorySize 为 REG_DWORD，HardwareInformation.qwMemorySize 为 REG_QWORD，其余项为 REG_SZ。

目录内未定义的命名值返回 ERROR_FILE_NOT_FOUND / STATUS_OBJECT_NAME_NOT_FOUND，不从真实键补充字段；index 到达目录条数时返回 ERROR_NO_MORE_ITEMS。值名、类型、长度和内容全部由本项固定定义生成，A/W 编码及 NT 信息类 1/2/3/4 仍按对应输出协议交付。

私有目录及其名称/固定文本区只有一份只读定义，由承载模块持有，两种机器码借用同一地址，进程期有效，无写者、锁或回收动作。目录和字段记录不包含宿主指针；name_offset 相对共享 UTF-16 文本区，source_offset 按 kind 相对唯一 profile 或同一文本区。CPU/GPU/磁盘身份按画像即时生成，不保存结果副本。

```c
typedef enum hardware_value_kind {
    REGISTRY_WIDE, REGISTRY_LITERAL, REGISTRY_ANSI, REGISTRY_NUMBER,
    REGISTRY_CPU_ID, REGISTRY_GPU_ID, REGISTRY_DISK_ID,
} hardware_value_kind_t;
typedef struct registry_field {
    uint32_t name_offset;
    DWORD type;
    hardware_value_kind_t kind;
    uint32_t source_offset; /* WIDE / ANSI / NUMBER 相对 profile；LITERAL 相对文本区。 */
} registry_field_t;
typedef struct hardware_registry_directory {
    uint32_t first, count; /* 命名查找与按 index 枚举共用的字段范围。 */
} hardware_registry_directory_t;
```

设备/注册表字段、目录选择与 PCI/磁盘/CPU 固定身份的生成算法同源编译为普通版本及 PE32 承载的 AMD64 版本。公共 opaque 目录接口保持不变；原生接口只消费共享目录和本帧输出，不以 AMD64 指针结构解释 PE32 数据。身份的固定文本、十进制和定宽十六进制拼接不依赖通用 CRT 格式化；路径与固定值名采用 ASCII 大小写规则。拓扑继续使用既有同源算法并按本次 Windows ABI 生成结构。

固定画像的原生 ACP 转换通过 native ntdll 的 RtlMultiByteToUnicodeN / RtlUnicodeToMultiByteN 接受显式源长度和目标容量，包含终止符时显式计入源长度；它不替代普通 A/W API 的通用编码行为。RTL 使用系统启动时的 ACP，且容量截断不以失败状态表达，见 [MultiByteToUnicodeN](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/ntifs/nf-ntifs-rtlmultibytetounicoden) 和 [UnicodeToMultiByteN](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/ntifs/nf-ntifs-rtlunicodetomultibyten)。

RegGetValue 的 HKLM + subkey 形式直接定位目录，真实子键和值不存在不影响应答。只接收 HKEY 的接口仍使用调用方已有键；NtQueryKey 仅取得该键的路径，不读取设备分类或画像内容。真实键的打开、关闭和表外查询沿 Windows，不维护键句柄寿命状态。

### 拓扑记录

拓扑入口共用一套由画像生成的记录。逻辑处理器按以下规则编号：P 核 i（0–7）的两个线程为 2i、2i+1，E 核 j（0–7）为 16+j。所有逻辑处理器均位于处理器组 0，活动掩码为 0xFFFFFF。共享关系由 `caches` 的归属与 `sharing_cores` 决定：P 核缓存各核独占，E 核 L2 每 4 个 E 核共享一份，L3 由全部 16 核共享。模块（`RelationProcessorModule`）按共享 L2 的核心划分：每个 P 核一个模块，每 4 个 E 核一个模块。

下表列出两种记录序列。遍历顺序为核心 0–15，P 核在前；共享记录只在其覆盖的第一个核心处输出，表中称为“首次覆盖”：

| 入口 | 记录顺序 |
|---|---|
| Ex（GetLogicalProcessorInformationEx、NtQuerySystemInformationEx 0x6B），`RelationAll` | Package；每个核心依次 Core、该核心首次覆盖的 Module、L1D、L1I、该核心首次覆盖的 L2、该核心首次覆盖的 L3；最后 NumaNode、Group |
| Ex，单一 Relationship | 上一行序列中该类记录；`RelationProcessorDie` 输出一条覆盖全部处理器的 Die 记录（宿主 RelationAll 不含 Die，同样不列入）；`RelationNumaNodeEx` 输出与 NumaNode 相同的记录（Relationship 字段为 `RelationNumaNode`，与宿主一致） |
| 非 Ex（GetLogicalProcessorInformation、NtQuerySystemInformation 0x49） | 每个核心依次 Core、L1D、L1I、首次覆盖的 L2、首次覆盖的 L3；最后 Package、NumaNode |

记录内容（结构定义见 winnt.h；本机 x64 与 WoW64 x86 实测的宿主记录形态相同）：

| 记录 | 字段 |
|---|---|
| Core | 非 Ex `ProcessorCore.Flags` 与 Ex `Flags`：P 核 `LTP_PC_SMT`（1），E 核 0；Ex `EfficiencyClass`：P 核 1，E 核 0（[PROCESSOR_RELATIONSHIP](https://learn.microsoft.com/en-us/windows/win32/api/winnt/ns-winnt-processor_relationship)：效率类只在异构核心系统非零，值越大性能越高） |
| Module、Package、Die | `Flags`、`EfficiencyClass` 为 0 |
| Cache | `Level`、`Associativity`（路数）、`LineSize`（`cache_line_bytes`）、`Size`、`Type` 取自 `caches`；掩码为共享该缓存的线程 |
| NumaNode | `NodeNumber` 0，掩码 0xFFFFFF |
| Group | `MaximumGroupCount` = `ActiveGroupCount` = 1；`GroupInfo[0]`：`MaximumProcessorCount` = `ActiveProcessorCount` = 24，`ActiveProcessorMask` = 0xFFFFFF |

Ex 记录的 `GroupCount` 均为 1（Core / Module / Package / Die / Cache / NumaNode），`GroupMask` 的 `Group` 为 0；保留字节写 0。记录大小（字节）：

| 记录 | x64 | x86 |
|---|---|---|
| 非 Ex 每项 | 32 | 24 |
| Ex Core / Module / Package / Die / NumaNode | 48 | 44 |
| Ex Cache | 56 | 52 |
| Ex Group | 80 | 76 |

Win32 入口在长度不足时写出所需长度，返回 FALSE 与 ERROR_INSUFFICIENT_BUFFER，不写输出缓冲；长度足够时写入完整记录并返回 TRUE。NT 入口写出可选的 ReturnLength；长度不足时返回 STATUS_INFO_LENGTH_MISMATCH，足够时写入完整记录并返回成功。这些入口不先调用真实拓扑查询，两种位数都直接生成结果。

### WMI 与 DXGI 属性

所有表内类共用一份类型和取值定义。uint32 / uint16 / sint32 使用 VT_I4，uint64 使用十进制 VT_BSTR，字符串使用 VT_BSTR；类型依据 [CIMTYPE_ENUMERATION](https://learn.microsoft.com/en-us/windows/win32/api/wbemcli/ne-wbemcli-tag_cimtype_enumeration)。

```c
typedef enum wbem_profile_kind {
    WBEM_CPU_BRAND, WBEM_CPU_VENDOR, WBEM_CPU_CAPTION,
    WBEM_CPU_MHZ, WBEM_CPU_MAX_MHZ, WBEM_CPU_BUS_MHZ, WBEM_CPU_LEVEL, WBEM_CPU_REVISION,
    WBEM_SYSTEM_MANUFACTURER, WBEM_SYSTEM_MODEL,
    WBEM_DISK_MODEL, WBEM_DISK_SERIAL, WBEM_DISK_FIRMWARE, WBEM_DISK_SECTOR_BYTES, WBEM_DISK_SECTORS,
    WBEM_DISK_MANUFACTURER, WBEM_DISK_CYLINDERS, WBEM_DISK_TRACKS_PER_CYLINDER,
    WBEM_DISK_SECTORS_PER_TRACK, WBEM_DISK_TRACKS, WBEM_DISK_PNP_ID,
    WBEM_GPU_MANUFACTURER, WBEM_GPU_DRIVER_VERSION,
    WBEM_CPU_CORES, WBEM_LOGICAL_PROCESSORS, WBEM_L2_KB, WBEM_L3_KB, WBEM_PROCESSOR_ID,
    WBEM_MEMORY_BYTES, WBEM_PACKAGES, WBEM_MEMORY_KB, WBEM_FREE_MEMORY_KB,
    WBEM_GPU_NAME, WBEM_GPU_RAM, WBEM_GPU_PNP_ID, WBEM_DISK_BYTES, WBEM_FREE_DISK_BYTES,
    WBEM_TEMPERATURE_KELVIN, WBEM_TEMPERATURE_CELSIUS, WBEM_FAN_RPM,
    WBEM_TEXT, WBEM_TRUE,
    WBEM_MEMORY_CAPACITY, WBEM_MEMORY_SPEED, WBEM_MEMORY_MANUFACTURER, WBEM_MEMORY_PART,
    WBEM_MEMORY_SERIAL, WBEM_MEMORY_LOCATOR, WBEM_MEMORY_BANK, WBEM_MEMORY_TAG,
    WBEM_MEMORY_FORM_FACTOR, WBEM_MEMORY_WIDTH, WBEM_MEMORY_TYPE, WBEM_MEMORY_SMBIOS_TYPE,
    WBEM_MEMORY_TYPE_DETAIL, WBEM_MEMORY_VOLTAGE, WBEM_MEMORY_RANK,
} wbem_profile_kind_t;

typedef struct wbem_property {
    const wchar_t *name;          /* 静态属性名，不区分大小写匹配 */
    wbem_profile_kind_t kind;     /* 固定值或同一 profile 字段的单位转换 */
    CIMTYPE type;                /* 同时决定 VARIANT 与 API 类型输出 */
    const wchar_t *text;         /* 仅 WBEM_TEXT 使用的静态文本 */
} wbem_property_t;
typedef struct wbem_class {
    const wchar_t *name;         /* 静态类名；query 只借用本定义 */
    const wchar_t *name_space;   /* 固定实例的 __NAMESPACE */
    const wchar_t *relpath;      /* 固定传感器的 __RELPATH；内存条由实例序号生成 */
    const wbem_property_t *properties;
    size_t property_count;      /* 本类只读属性数，所有消费者共用 */
} wbem_class_t;

```

| 类 | 属性 | 画像值 |
|---|---|---|
| `Win32_Processor` | `Name` | `cpu_brand` |
| | `Manufacturer` | `cpu_vendor` |
| | `NumberOfCores`、`NumberOfEnabledCore` | `performance_cores + efficiency_cores` |
| | `NumberOfLogicalProcessors`、`ThreadCount` | 逻辑处理器总数 |
| | `L2CacheSize`、`L3CacheSize`（KB） | 对应层级全部缓存实例容量之和 / 1024：每项 `caches` 的实例数为所属核心组核心数 / `sharing_cores`（封装项为 1），画像为 L2 14336、L3 30720 |
| | `ProcessorId` | 本承载线程当前层实例的画像 CPUID 叶 1 EDX、EAX 按 `%08X%08X`；runtime_current_cpuid 先查询该实例模型，再调用 hardware_cpuid，与仿真指令路径共用合成逻辑；不执行 guest 或用户 CPUID hook |
| | `Caption`、`Description` | 从 cpu_signature 生成 `Intel64 Family 6 Model 151 Stepping 2` |
| | `CurrentClockSpeed`、`MaxClockSpeed`、`ExtClock` | cpu_mhz、cpu_max_mhz、cpu_bus_mhz |
| | `Level`、`Revision` | 与 GetSystemInfo 的 level/revision 同源 |
| `Win32_ComputerSystem` | `TotalPhysicalMemory` | `memory_bytes` |
| | `NumberOfLogicalProcessors` | 逻辑处理器总数 |
| | `NumberOfProcessors` | 1（单封装） |
| | `Manufacturer`、`Model` | system_manufacturer、system_model |
| `Win32_OperatingSystem` | `TotalVisibleMemorySize`（KB） | `memory_bytes / 1024` |
| | `FreePhysicalMemory`（KB） | `available_memory_bytes / 1024` |
| `Win32_VideoController` | `Name`、`Caption`、`Description`、`VideoProcessor` | `gpu` |
| | `AdapterRAM`（uint32） | min(`gpu_memory_bytes`, `0xFFFFFFFF`) |
| | `PNPDeviceID` | `hardware_gpu_id` 生成的完整标识加 `\0000`，ROOT 和 PCI 来源均直接生成 |
| | `AdapterCompatibility`、`DriverVersion` | gpu_manufacturer、gpu_driver_version |
| `Win32_DiskDrive` | `Size` | `disk_bytes` |
| | `Model`、`Caption` | disk_model |
| | `SerialNumber`、`FirmwareRevision` | disk_serial、disk_firmware |
| | `BytesPerSector`、`TotalSectors` | disk_bytes_per_sector（VT_I4）、disk_bytes / disk_bytes_per_sector（VT_BSTR） |
| | `Manufacturer`、`PNPDeviceID` | disk_manufacturer；hardware_disk_instance_id 生成 `SCSI\Disk<disk_model>\<disk_serial>`，与 SetupAPI 实例 ID 共用 |
| | `TotalCylinders`、`TracksPerCylinder`、`SectorsPerTrack`、`TotalHeads`、`TotalTracks` | 柱面数 `disk_bytes / (disk_bytes_per_sector * disk_tracks_per_cylinder * disk_sectors_per_track)` 向下取整；每柱面磁道数/磁头数 disk_tracks_per_cylinder，每磁道扇区 disk_sectors_per_track；总磁道为柱面数 × 每柱面磁道，与 IOCTL 几何同源 |
| `Win32_LogicalDisk` | `Size` | `disk_bytes` |
| | `FreeSpace` | `free_disk_bytes` |
| `MSAcpi_ThermalZoneTemperature` | `CurrentTemperature`（读数，VT_I4） | `temperature_tenths + 2732`（0.1 K，画像 3182） |
| `Win32_TemperatureProbe` | `CurrentReading`（读数，VT_I4） | `temperature_tenths`（0.1°C，画像 450） |
| `Win32_Fan` | `DesiredSpeed`（读数，VT_BSTR） | `fan_rpm`（画像 `"1200"`） |

Win32_PhysicalMemory 固定两条 16GiB 实例，容量总和为 memory_bytes；其它表内类各一条。每条内存实例的剩余字段如下，序号 i 从 0 开始：

| 属性 | 固定值 |
|---|---|
| Speed / ConfiguredClockSpeed | memory_speed_mhz |
| Manufacturer / PartNumber | memory_manufacturer / memory_part_number |
| SerialNumber / DeviceLocator / BankLabel / Tag | UC000001 起按 i+1 编号；DIMM<i> / BANK<i> / PhysicalMemory<i> |
| FormFactor / DataWidth / TotalWidth | 8 / 64 / 64 |
| MemoryType / SMBIOSMemoryType / TypeDetail | 0 / 34 / 128 |
| ConfiguredVoltage / MinVoltage / MaxVoltage / Attributes | 1100 / 1100 / 1100 / 1 |

类与属性共用一套只读定义，固定 schema 和实例值不来自 provider。

DXGI 的专用显存、专用系统内存和共享系统内存分别为 gpu_memory_bytes、0 和 memory_bytes÷2；x86 的 SIZE_T 字段超过可表示范围时饱和为 SIZE_MAX。Flags 为 0，图形与计算抢占粒度为 DMA buffer boundary。字段类型依据 [DXGI_ADAPTER_DESC2](https://learn.microsoft.com/en-us/windows/win32/api/dxgi1_2/ns-dxgi1_2-dxgi_adapter_desc2)，固定 LUID 见[数据来源](#应答入口与数据来源)。

### 直接读取的字段

| 字段 | 负责方 |
|---|---|
| PEB.NumberOfProcessors（x64 PEB+0xB8，WoW64 x86 PEB32+0x64） | hardware 在 guest 执行前的后端初始化第 7 步（`hardware_init`）中写为 24；本机核查该偏移的原值等于 `GetNativeSystemInfo` 的 `dwNumberOfProcessors`（x64 与 WoW64 x86） |
| KUSER_SHARED_DATA 的 ActiveProcessorCount、NumberOfPhysicalPages、ProcessorFeatures 的 64 项 | 共享页只读，guest 读取由 [time_shared_read](time.md#时间与共享页) 一个入口按画像返回；ProcessorFeatures[0..63] 全部调用 hardware_processor_feature，与 IsProcessorFeaturePresent 共用当前层实例的指令能力及 Windows 可用性来源 |

### CPUID

CPUID 先归一化叶号。高于画像最大基本叶（cpuid_max_basic）且低于 0x80000000 的叶（含 0x40000000–0x4FFFFFFF）按最高基本叶处理，子叶保持不变；超出最大扩展叶的叶号也按最高基本叶处理。归一化后，按下表生成结果。未列出的叶返回零，不透传宿主设备标识、缓存、频率或性能监控参数：

| 叶 | 返回 |
|---|---|
| 0x0 | EAX 为 cpuid_max_basic；EBX/EDX/ECX 为 `cpu_vendor`（`GenuineIntel`） |
| 0x1 | EAX = `cpu_signature`；EBX[31:24]（初始 APIC ID）= 0，EBX[23:16] = 画像逻辑处理器数（24），EBX[15:8] = cache_line_bytes / 8，EBX[7:0] = 0；ECX[31]（hypervisor present）清零；EDX[28]（HTT，EBX[23:16] 有效）置 1；其余特性位为宿主值与当前 Uc CPU 型号可解码特性的交集 |
| 0x2 | EAX = 0x00FEFF01，EBX = 0xF0，ECX = EDX = 0：描述符 0xFF（缓存参数见叶 4）、0xFE（TLB 参数见叶 0x18）、0xF0（64 字节预取），见 Intel SDM Vol. 2A 表 3-12 |
| 0x4 | 当前逻辑处理器（下述）所在 P 核的确定性缓存参数，子叶 0–3 依次为 L1D、L1I、L2、L3，取自 `caches`；子叶 ≥ 4 全 0（类型 0 表示无更多缓存）。EAX：[4:0] 类型（1 数据、2 指令、3 统一），[7:5] 层级，[8] 自初始化 1，[25:14] 共享该缓存的最大可寻址逻辑处理器 ID 数 − 1（L1 / L2 为 1，L3 为 31），[31:26] 封装内最大可寻址核心 ID 数 − 1（15）；EBX：[11:0] 行大小 − 1，[21:12] 分区数 − 1（0），[31:22] 路数 − 1；ECX：组数 − 1（容量 /（路数 × 行大小）− 1）；EDX：L3 为 0x4（复杂索引），其余 0 |
| 0xB、0x1F | 子叶 0（SMT 层）：EAX = 1，EBX = 2，ECX = 0x100；子叶 1（Core 层）：EAX = 5，EBX = 24，ECX = 0x201；子叶 ≥ 2：EAX = EBX = 0，ECX = 子叶号；EDX 均为当前 x2APIC ID 0。两叶相同（画像不报告 Module / Die 层） |
| 0x80000002–0x80000004 | `cpu_brand` 的 48 字节（不足补 0）依次填入 EAX、EBX、ECX、EDX |
| 0x80000006 | ECX = L2 容量 KB << 16 \| 0x7 << 12 \| 行大小（0x05007040；相联度编码 7 表示见叶 4 子叶 2，Intel SDM Vol. 2A CPUID 80000006H）；EAX = EBX = EDX = 0 |
| 0x7、0x80000001 等执行特性叶 | 宿主值与当前 Uc CPU 型号可解码特性的交集（型号见 [runtime 接管实例上的接口](../runtime.md#接管实例上的接口)）；Unicorn 2.1.4 不能解码 AVX / AVX2 / FMA / F16C 等 VEX 指令，交集中这些位为 0，见 [emu](../runtime.md#emu) |
| 0x15、0x16 | 0x15：分母 1、分子 cpu_mhz、晶振 1MHz；0x16：cpu_mhz、cpu_max_mhz、cpu_bus_mhz |
| 0x1A | P 核类型 0x40；当前逻辑处理器为 P 核 0 |
| 0xD | XSAVE 布局取当前 Uc 型号；特性位再与宿主求交 |
| 0x80000000、0x80000007、0x80000008 | 最大扩展叶；固定 TSC 位；当前 Uc 型号的地址宽度与受宿主限制的特性 |
| 其它叶 | 全零 |

CPUID 在仿真中执行，后端不追踪宿主线程实际所在的处理器，而是统一报告当前逻辑处理器为 0（P 核 0 的第一个线程，x2APIC ID 0）。画像 x2APIC 编号与[拓扑记录](#拓扑记录)的逻辑处理器编号对应：P 核 i 的两个线程为 2i、2i+1，E 核 j 为 2(8+j)（SMT 位宽 1，核心位宽 4，Core 层位移 5）。这是画像自定的一致编号，不表示 i9-12900K 实物的 APIC 编号。叶 4 的 L1 / L2 共享数与 0xB 的 SMT 位宽一致，L3 共享数与 Core 层位移一致。

实例上注册的 CPUID `UC_HOOK_INSN` 返回 1 时以 hook 写入的寄存器为准，不经本表（见 [事件处理](../runtime.md#事件处理)）。

归一依据：[Intel SDM](https://www.intel.com/content/www/us/en/developer/articles/technical/intel-sdms.html) Vol. 2A CPUID 指令说明将 0x40000000–0x4FFFFFFF 列为 “Invalid. No existing or future CPU will return processor identification or feature information if the initial EAX value is in the range 40000000H to 4FFFFFFFH”，并规定 “If a value entered for CPUID.EAX is higher than the maximum input value for basic or extended function for that processor then the data for the highest basic information leaf is returned”；物理 Intel 处理器（画像 i9-12900K）因此对这些叶返回最高基本叶的数据，归一后该数据同样经画像合成。hypervisor 在 0x40000000 起的范围报告自身（本机核查：leaf 1 ECX[31] 为 1，0x40000000 返回 `Microsoft Hv`），故不透传宿主值。

## 传感器

传感器与设备信息画像一样返回固定值：无论宿主是否存在该类实例，样本都看到下表的画像实例与读数。单位取自本机类定义的限定符（Win11 26300）。

| namespace | 类 | 固定实例与属性 |
|---|---|---|
| `ROOT\WMI` | `MSAcpi_ThermalZoneTemperature` | `InstanceName` = `ACPI\ThermalZone\TZ00_0`；`CurrentTemperature`（uint32，限定符 “tenths of degrees Kelvin”）= 3182（45.0°C）；`Active` = TRUE |
| `ROOT\CIMV2` | `Win32_TemperatureProbe` | `DeviceID` = `TemperatureProbe0`；`Name` = `Numeric Sensor`；`CurrentReading`（sint32，Units “tenths of degrees centigrade”）= 450；`Status` = `OK` |
| `ROOT\CIMV2` | `Win32_Fan` | `DeviceID` = `Fan0`；`Name` = `Cooling Device`；`DesiredSpeed`（uint64，Units “revolutions per minute”）= 1200；`ActiveCooling` = TRUE；`VariableSpeed` = TRUE；`Status` = `OK` |

### 固定对象路径

IWbemServices 的 GetObject / GetObjectAsync 在请求入口按静态类表识别请求；表外类以及 NULL 或空路径交原方法。

裸类名返回本地类对象，其 __GENUS=1，__RELPATH 为类名；固定实例路径返回本地实例，其 __GENUS=2。实例路径与 __RELPATH 共用同一个生成器：普通类使用 wbem_class_t.relpath，PhysicalMemory 按固定 index 生成。实例的五项既有系统属性（__CLASS、__GENUS、__NAMESPACE、__RELPATH、__PROPERTY_COUNT）及画像属性均由同一定义生成。

类对象使用同一属性 schema 与画像值，实例专属索引取 0。GetObjectText 为类对象生成含 CIMTYPE 类型声明的 class 定义（例如 `uint32 NumberOfCores = 16;`），为实例生成 instance of 赋值。创建入口写入对象种类，Get、文本生成和 Clone 读取该种类；引用终止时，这一状态随对象释放。

路径支持裸类、现有固定 __RELPATH 及 namespace:relpath 形式。匹配类名、键名与固定字符串值时忽略大小写，并接受单引号、双引号及分隔符周围的空白。namespace 分隔符只在引号外识别，LogicalDisk 的 `C:` 属于键值。显式 namespace 必须为该固定类定义的 namespace，不能选择任意宿主 namespace。表内未知实例或不匹配的显式 namespace 返回 WBEM_E_NOT_FOUND，不交真实 provider；不支持的表内路径语法按本地结果 WBEM_E_INVALID_OBJECT_PATH 返回，不以真实路径解析器兜底。

GetObject 的同步形式返回最终 HRESULT。object 输出参数非 NULL 时，成功则交付一份对象引用，失败则将输出置 NULL；call_result 输出参数非 NULL 时，将输出置 NULL。带 WBEM_FLAG_RETURN_IMMEDIATELY 时，非 NULL 的 object 输出参数置 NULL，call_result 则交付已完成的 IWbemCallResult，发起方法返回 WBEM_S_NO_ERROR。

GetCallStatus 自身返回 WBEM_S_NO_ERROR，并将最终 HRESULT 写到状态输出。GetResultObject 成功时 AddRef 并交付同一对象，失败时置空输出并返回最终 HRESULT。该接口只保存最终 HRESULT 和对象引用，不保存请求、等待、通知、取消或重试状态。GetResultServices / GetResultString 不用于本地 GetObject 结果；这两个方法置空输出并返回 WBEM_E_INVALID_OPERATION。本地调用结果仅支持 IUnknown / IWbemCallResult，最后一次 Release 归还其持有的对象。

API 的输出接口依据 [GetObject](https://learn.microsoft.com/en-us/windows/win32/api/wbemcli/nf-wbemcli-iwbemservices-getobject) 与 [IWbemCallResult](https://learn.microsoft.com/en-us/windows/win32/api/wbemcli/nn-wbemcli-iwbemcallresult)；本地结果始终完成是本项目的固定画像契约。

GetObjectAsync 直接回调 sink。成功时先调用一次 Indicate，再调用 SetStatus；表内实例缺失或路径非法时，不调用 Indicate，而是直接以 NOT_FOUND 或 INVALID_OBJECT_PATH 报告终态。SetStatus 成功时发起方法返回 WBEM_S_NO_ERROR；回调自身失败沿既有直接回调规则处理，返回前释放本次引用。接口形状见 [GetObjectAsync](https://learn.microsoft.com/en-us/windows/win32/api/wbemcli/nf-wbemcli-iwbemservices-getobjectasync)，具体当前调用内完成的时序归本模块。

### 画像 SELECT 计划

发起线程在一次调用内构造完整的查询计划。`wbem_query_create_wql` 根据 SysStringLen 为完整 BSTR 建立本次调用内的副本。原文、长度及类头后的解析位置均为构建期局部状态，原文副本在返回前释放。

parse_head 负责识别类头：它先使用同一 lexer 找到 FROM 类名，表外类立即返回 NULL，由服务入口使用原语言、原 BSTR 及其它原形参执行原调用；只有画像类才继续完整解析投影及条件。未知语言由服务入口直接交原方法，不进入构造函数。画像类的表达式语义无法执行时，经 common 终止，不转为表外请求继续转发。

`wbem_query_create_class` 直接消费静态类定义，建立无条件、全属性可见的计划。CreateInstanceEnum / CreateInstanceEnumAsync 先以 `wbem_class_find(filter, SysStringLen(filter))` 识别完整原类参数；只有完整匹配的表内类进入构造，尾随文本、内嵌 NUL 或其它表外名称仍按原 BSTR 交原方法，不改为 WQL 解析。GetObject / GetObjectAsync 在既有固定路径识别取得 klass、对象种类及实例 index 后，直接用该 klass 构造；既有路径结果、对象交付及已完成 CallResult 时序不变。

两个构造函数均在原调用线程捕获 CPU 计划的 ProcessorId。构造完成后，将新建 query 的初始引用交给发起调用；枚举对象与已交付对象分别持有自己的 query 引用。最后一次 Release 释放条件树及其自有字符串、投影和 ProcessorId；静态类定义只借用，不释放。

```mermaid
flowchart TD
    request[服务请求入口] --> route{请求种类}
    route -->|ExecQuery / Async| language{语言为 WQL}
    language -->|否| original[原接口与原形参调用]
    language -->|是| head[create_wql：沿既有 parse_head 规则识别类]
    head --> known{命中固定类}
    known -->|否：返回 NULL| original
    known -->|是| parse[构建期完整解析投影与条件]
    route -->|CreateInstanceEnum / Async| full[按原 BSTR 全长匹配固定类]
    full --> class_known{完整匹配}
    class_known -->|否| original
    class_known -->|是| direct[create_class：直接使用 klass]
    route -->|GetObject / Async 已选固定对象| direct
    parse --> capture[原调用线程捕获 ProcessorId]
    direct --> capture
    capture --> publish[将查询计划的初始引用交给发起调用]
    publish --> consumers[枚举对象 / view 各持 query 引用；发起调用释放初始引用]
```

SELECT 范围保持单类 FROM、* / 属性投影、括号、AND / OR / NOT、关系比较、LIKE（% / _ / 字符集合与范围）、IS [NOT] NULL、布尔/字符串/整数/浮点常量和属性比较。字符串比较不区分大小写；NULL 使用三值逻辑；未定义属性按 NULL 求值。解析器消费完整 BSTR；无法执行画像表达式语义时经 common 终止，不把查询发送给宿主并等待其接受。

条件求值直接读取完整固定实例，投影只决定已交付对象的可见字段。因此，__PROPERTY_COUNT 在筛选时表示完整属性数，交付后表示投影属性数。Skip 不创建对象。ProcessorId 只从原调用方的当前 Uc 捕获一次，其后跨线程使用时只复制该值；其 CIMTYPE 始终读取静态属性定义，不随查询计划另存。

属性求值只消费固定画像生成的三种 VARIANT 表示：字符串和 uint64 使用 VT_BSTR，布尔使用 VT_BOOL，其余画像整数使用 VT_I4；uint64 的数值解码及 VT_I4 的有无符号解释由同一属性定义的 CIMTYPE 决定。数字常量直接形成内部数值，NULL 常量及未定义属性直接形成内部 NULL，不经属性 VARIANT 解码。

```c
typedef struct wbem_class wbem_class_t;
typedef struct wbem_query wbem_query_t;
/* wbem_query.c 内部设计摘录：构造者写入后只读，只有 refs 可变。
 * query_node_t 仍拥有各节点字符串，不借用构建期 BSTR。 */
struct wbem_query {
    volatile LONG refs;
    const wbem_class_t *klass; /* 静态定义；构造完成的查询计划始终命中固定类。 */
    query_node_t *condition, *allocated; /* 条件入口及最终释放的节点链；无条件时为空。 */
    VARIANT processor_id; /* CPU 计划由原调用线程捕获；其它类为空。 */
    wchar_t **projection; /* 构造者拥有各字段名；全属性计划为空。 */
    size_t projection_count;
};

/* wbem_query.h：原承载线程、样本环境、无项目锁、非 VEH。
 * 返回构造完成的查询计划，初始引用计数为 1；私有操作保留两个当前错误值，不持 COM 引用。
 * WQL 表外返回 NULL；画像表达式不支持或内部操作失败经 common 终止。 */
wbem_query_t *wbem_query_create_wql(BSTR text);
/* caller 已取得静态固定类；直接构造全属性、无条件的查询计划。 */
wbem_query_t *wbem_query_create_class(const wbem_class_t *klass);
void wbem_query_add_ref(wbem_query_t *query);
void wbem_query_release(wbem_query_t *query);
/* 借用已构造查询计划的静态类定义；不触发解析。 */
const wbem_class_t *wbem_query_class(wbem_query_t *query);
/* 成功输出的 VARIANT 归 caller VariantClear；发布后的读取不依赖 env 当前层。 */
bool wbem_query_value(wbem_query_t *query, ULONG instance_index, LPCWSTR property, VARIANT *value, CIMTYPE *type);
bool wbem_query_matches(wbem_query_t *query, ULONG instance_index);
/* 只读投影选择，允许对象叶锁内读取。 */
bool wbem_query_selected(wbem_query_t *query, LPCWSTR property);
```

### 枚举所有权

```c
/* wbem_enum.c 私有布局；query、cursor 和 COM 身份共用一次分配。 */
typedef struct wbem_enum {
    IEnumWbemClassObject iface;
    volatile LONG refs;
    wbem_query_t *query;
    SRWLOCK lock; /* 叶锁，只保护 cursor */
    ULONG cursor;
} wbem_enum_t;
```

枚举器直接持有 query 与 cursor，不持有 provider source。Next 取得请求数量的对象时返回 WBEM_S_NO_ERROR；序列耗尽且数量不足时返回 WBEM_S_FALSE。timeout 不引入等待。Reset 复位 cursor；Clone 在叶锁内复制位置，随后在锁外建立独立枚举对象。QI 仅支持 IUnknown / IEnumWbemClassObject，最后一次 Release 归还 query；枚举器不提供代理安全转发。

Clone 只共享 query，每个独立枚举对象持有自己的一份 query 引用。

### 画像实例对象

```c
typedef struct wbem_view {
    IWbemClassObject iface;
    volatile LONG refs;
    wbem_query_t *query;
    ULONG instance_index;
    wbem_object_kind_t kind; /* 创建入口写，系统属性、文本与 Clone 读；对象存活期有效。 */
    VARIANT *values; /* 已交付对象的局部 Put 值，按统一属性定义排列。 */
    SRWLOCK lock; /* 叶锁：保护本地值与属性游标，锁外交付输出。 */
    LONG enum_pos, enum_flags;
} wbem_view_t;

/* wbem_view.c：发起 GetObject 创建，发布后仅引用计数可变。
 * 最后 Release 归还 object 并释放记录；无后台执行或项目锁。 */
typedef struct wbem_call_result {
    IWbemCallResult iface;
    volatile LONG refs;
    IWbemClassObject *object; /* 成功时持一份引用，失败终态为 NULL。 */
    HRESULT status;          /* 发起调用生成的最终结果，方法直接读取。 */
} wbem_call_result_t;
```

对象拥有 query 引用和已交付实例的本地 VARIANT 值，不持有 source。Get / GetNames / 属性 Next / GetObjectText 共用类定义及投影，未定义或未选择的字段返回 WBEM_E_NOT_FOUND。

Put 将非系统字段复制到本对象，系统属性保持只读。Clone 复制当前本地值并共享只读 query，同时把新对象的属性枚举置于尚未开始的状态。Begin/EndEnumeration 与 Next 只使用本对象的游标。

QI 仅支持 IUnknown / IWbemClassObject，InheritsFrom 返回 WBEM_S_FALSE。对于限定符、来源、方法、Spawn、CompareTo 和 Delete，本地对象均保留 WBEM_E_NOT_SUPPORTED 行为，不向 provider 转发。最后一次 Release 清理本地值和 query。对象叶锁只保护本地值及属性游标，输出交付与回调均在锁外完成。

GetObjectText 根据本次选中的本地值和对象种类，生成 class <类名> 或 instance of <类名> MOF。文本生成与属性读取共用一份值，不扫描宿主原文。uint64 使用加引号的十进制表示，字符串转义由序列化函数处理。

```c
typedef struct wbem_text_property {
    LPCWSTR name;
    VARIANT value;
    CIMTYPE type;
} wbem_text_property_t;

/* 原线程、无项目锁、非 VEH；输入只借用至返回；返回 BSTR 归 caller SysFreeString。
 * 选中属性由同一对象定义和值取得，不读取原 MOF；实际分配失败经 common。 */
BSTR wbem_text_create(LPCWSTR klass, wbem_object_kind_t kind,
    const wbem_text_property_t *properties, size_t count);

```

## COM 接口 handler

以下 SDK 同原型方法归 wbem.h；调用约束见[直接完成与输出](#直接完成与输出)。

```c
/* 服务请求入口直接交付本地对象；不经原生属性覆盖。 */
HRESULT STDMETHODCALLTYPE wbem_hook_get_object(IWbemServices *self, const BSTR path, long flags,
    IWbemContext *context, IWbemClassObject **object, IWbemCallResult **call_result);
HRESULT STDMETHODCALLTYPE wbem_hook_get_object_async(IWbemServices *self, const BSTR path, long flags,
    IWbemContext *context, IWbemObjectSink *sink);
HRESULT STDMETHODCALLTYPE wbem_hook_exec_query(IWbemServices *self, const BSTR language, const BSTR query, long flags,
                                               IWbemContext *context, IEnumWbemClassObject **result);
HRESULT STDMETHODCALLTYPE wbem_hook_create_instance_enum(IWbemServices *self, const BSTR filter, long flags,
                                                         IWbemContext *context, IEnumWbemClassObject **result);
HRESULT STDMETHODCALLTYPE wbem_hook_exec_query_async(IWbemServices *self, const BSTR language, const BSTR query,
                                                     long flags, IWbemContext *context, IWbemObjectSink *sink);
HRESULT STDMETHODCALLTYPE wbem_hook_create_instance_enum_async(IWbemServices *self, const BSTR filter, long flags,
                                                               IWbemContext *context, IWbemObjectSink *sink);

```


WMI / DXGI 各自持有方法数组并负责专项定位，api 只提供通用登记、匹配及装卸失效机制。Locator / Services、DXGI Factory / Adapter 仍从真实 COM / 图形 API 取得。绑定过程只读取 SDK 槽位并发布方法地址，不读取将被画像替代的属性。统一结果和枚举 vtable 的槽继续登记纯日志绑定，保留 SDK 参数格式化。

服务方法的取得与发布见[专项方法绑定](#专项方法绑定)；表内对象的属性方法只使用本地 schema。CancelAsyncCall 按真实服务方法执行，画像回调在发起调用内完成。

## 范围之外

普通 Windows 对象、资源、调度和非画像查询仍归 Windows。只接管已登记入口，不增加 RPC、会话、虚拟设备或脱壳策略。Wine 的非画像属性和 wine_get_version 等入口继续使用原结果；固定画像不扩展为完整系统仿真。

## 专项方法绑定

WMI 绑定实现在 wbem_binding.c，DXGI 绑定实现在 dxgi_binding.c。各自的业务实现持有数组和闭集方法索引，并负责读取槽位；通用 COM 机制不承担这些职责。

```c
/* guest 执行前单线程登记静态数组；借用给 api 至进程结束。 */
void wbem_register_methods(void);
void dxgi_register_methods(void);
/* 成功返回的实际对象/工厂只在本帧借用，临时 QI 引用由本帧释放；无锁、非 VEH。 */
void wbem_bind_created(REFIID iid, IUnknown *object);
void wbem_bind_factory(REFIID iid, IUnknown *factory);
typedef HRESULT (WINAPI *dxgi_create_factory_t)(REFIID, void **);
typedef HRESULT (WINAPI *dxgi_create_factory2_t)(UINT, REFIID, void **);
/* 借用本次真实成功结果；临时 QI / GetAdapter 引用在返回前释放。 */
void dxgi_bind_adapter(IDXGIAdapter *adapter);
void dxgi_bind_factory(IUnknown *factory);
void dxgi_bind_device(IUnknown *device);
```

WMI 绑定只观察真实成功输出。CoCreateInstance(Ex) 对实际交付的接口调用 wbem_bind_created；批量创建按各 MULTI_QI 的结果处理。CoGetClassObject 将实际工厂交 wbem_bind_factory，其真实 CreateInstance 成功返回后再观察实际对象；不额外创建 Locator。所需接口从本次对象的真实 QueryInterface 取得，E_NOINTERFACE 表示该对象不交付专项接口，其余绑定系统失败归 common。临时 QI 引用由取得帧的 finally 释放，保留原调用的错误值；原输出及原引用所有权保持 Windows COM 契约。ConnectServer 成功后借用其实际 IWbemServices 输出读取 SDK 槽，不增加引用，也不查询硬件实例。本地结果、枚举器与已完成调用结果的纯日志方法在初始化时根据只读 vtable 登记。

Factory 创建成功后，DXGI 借用本次 Factory 并枚举 Adapter；D3D11 优先借用原 Adapter，或从本次 Device / Context / SwapChain 取得 Device，再经 IDXGIDevice::GetAdapter 取得 Adapter。从同一 Adapter 的实际 QI 取得 GetDesc / 1 / 2 / 3 方法，返回前释放临时引用。没有 Adapter 输入及资源输出时，本次没有交付待绑定对象；EnumAdapters 返回 DXGI_ERROR_NOT_FOUND 时按实际枚举结束处理。只观察方法地址，不读取描述字段，也不另建工厂。

绑定所需的实际系统调用失败时，在发现处沿现有 common 致命路径处理。样本自己的 Factory、Device、Adapter 和 SwapChain 保持原输出与引用所有权。

各专项将实际方法代码地址交 api_bind_method，以静态 name/hook 模板登记。新对象交付不同实现时保留旧地址的匹配，不覆盖仍存活旧对象的方法；相同地址复用记录，不建立逐对象协议。模块卸载时，api 通知按实际范围清除静态与追加记录的地址；下一次实际创建或连接时重新取得。额外取得接口的操作保留两个当前 Windows 错误值，通用创建入口不对整层调用保存和恢复错误值。

```mermaid
sequenceDiagram
    participant H as 同原型创建入口
    participant W as Windows
    participant S as WMI / DXGI 专项绑定
    H->>W: 原请求、真实原型
    W-->>H: 原结果及输出
    H->>S: 成功时借用实际返回对象/工厂
    S->>S: 定位所需方法，原子写所属 target
    S->>S: 释放本次自有接口，保留样本错误值
    S-->>H: 正常返回
    H-->>W: 按原 ABI 返回样本
```

DXGI 同原型创建共享入口（成功后借用实际输出）：

```c
HRESULT dxgi_create_factory(const api_binding_t *b, REFIID iid, void **factory);
HRESULT dxgi_create_factory2(const api_binding_t *b, UINT flags, REFIID iid, void **factory);
```

D3D11 创建入口归 [d3d11](d3d11.md)。

专项定位所用系统接口契约：[CoCreateInstance](https://learn.microsoft.com/en-us/windows/win32/api/combaseapi/nf-combaseapi-cocreateinstance)、[ConnectServer](https://learn.microsoft.com/en-us/windows/win32/api/wbemcli/nf-wbemcli-iwbemlocator-connectserver)、[CreateDXGIFactory](https://learn.microsoft.com/en-us/windows/win32/api/dxgi/nf-dxgi-createdxgifactory)、[D3D11CreateDevice](https://learn.microsoft.com/en-us/windows/win32/api/d3d11/nf-d3d11-d3d11createdevice) 与 [IDXGIDevice::GetAdapter](https://learn.microsoft.com/en-us/windows/win32/api/dxgi/nf-dxgi-idxgidevice-getadapter)。

共享画像输出类型归 hardware.h：`typedef struct hardware_value { DWORD type, length; BYTE bytes[1024]; } hardware_value_t;`。hardware_value_ansi 仅转换字符串类型，保留两个错误值；registry / device 各自处理 API 输出协议。

硬件目录定位、命名值生成、身份生成和设备 IO 生成由承载位数与 native AMD64 共源编译。SetupAPI 属性生成、注册表目录条数与按序号取值、ANSI 值转换只由 HOST handler 消费，仅编译承载位数版本；native 注册表目录定位仍使用同源设备实例身份生成。

拓扑生成算法的私有定义由 PE32 与 native AMD64 共同编译，读取同一固定宽度只读画像；Windows 结构体和亲和掩码按实际输出架构的 ABI 定义，不在两种位数间直接拷贝拓扑字节。

WMI 画像的同步回调沿真实调用帧执行。临时 self、sink、object、enumerator 与 query 引用由取得它的帧在 finally 中释放，覆盖正常返回及 Windows 异常展开；释放保留回调错误值，不捕获或替换样本异常，不建立通用 callback leave/post/abandon 协议。
