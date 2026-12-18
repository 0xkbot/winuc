# 硬件画像与处理器

目标实现：`src/backend/runtime/handler/hardware/hardware.c`。


> 所属：[handler 共同边界](../../runtime.md)。

## 类型与接口

### 画像类型与处理器接口声明

```c
typedef enum hardware_cache_scope {
    HW_CACHE_PERFORMANCE, /* P 核各自或共享的缓存 */
    HW_CACHE_EFFICIENCY,  /* E 核各自或按簇共享的缓存 */
    HW_CACHE_PACKAGE,     /* 整个封装共享 */
} hardware_cache_scope_t;
typedef struct hardware_cache_profile {
    hardware_cache_scope_t scope;      // 缓存归属核心组或封装
    PROCESSOR_CACHE_TYPE type;         // 固定规格的指令/数据/统一缓存类别，供 CPUID 与拓扑共同读取
    unsigned level, bytes, ways, sharing_cores; // 层级、容量、路数、共享核心数
} hardware_cache_profile_t;
typedef struct hardware_profile {
    uint64_t memory_bytes, available_memory_bytes, disk_bytes, free_disk_bytes; // 固定容量与可用量，字节
    unsigned memory_modules, memory_speed_mhz; // 固定 DIMM 数与频率，容量按总量等分
    wchar_t memory_manufacturer[64], memory_part_number[32]; // DIMM 厂商与料号，WMI 内存属性消费
    unsigned disk_bytes_per_sector, disk_sectors_per_cluster; // API / WMI 共用几何
    unsigned disk_tracks_per_cylinder, disk_sectors_per_track; // 磁盘 IO 几何换算
    wchar_t disk_manufacturer[64]; // 磁盘属性与 WMI 厂商
    wchar_t system_manufacturer[64], system_model[64]; // BIOS 注册表及 WMI 系统身份
    wchar_t disk_model[64], disk_serial[32], disk_firmware[16]; // IO 描述符、WMI 及设备身份共用
    unsigned performance_cores, efficiency_cores; // P/E 物理核心数，拓扑和处理器总量的来源
    unsigned performance_threads, efficiency_threads; // 各类每核线程数；逻辑处理器总数由此计算
    char cpu_vendor[13];               // CPUID leaf 0 厂商串
    char cpu_brand[49];                 // CPUID 品牌叶及画像处理器名称，含终止 NUL
    unsigned cpu_signature;            // CPUID leaf 1 EAX 与系统/API 处理器签名
    unsigned cpu_mhz, cpu_max_mhz, cpu_bus_mhz; // 当前/TSC、最大与外部时钟
    unsigned cpuid_max_basic, cpuid_max_extended; // 画像叶范围
    wchar_t gpu[128];                  // 显示适配器名称
    unsigned gpu_vendor_id, gpu_device_id, gpu_subsystem_id, gpu_revision; // 完整 PCI 四元组
    wchar_t gpu_manufacturer[64], gpu_driver_version[32]; // 注册表、SetupAPI 和 WMI 的 GPU 身份
    uint64_t gpu_memory_bytes;         // 专用显存，字节：24GiB
    unsigned temperature_tenths;       // 0.1°C；WMI 传感器固定读数，宿主有无该类实例都返回
    uint64_t fan_rpm;                  // RPM；同上
    unsigned cache_line_bytes;         // 拓扑缓存记录及 CPUID 缓存行大小
    hardware_cache_profile_t caches[7]; // 各归属 L1D/L1I/L2 与封装 L3，拓扑和 CPUID 借用
} hardware_profile_t;
/* hardware.c 定义：API、WMI、DXGI、CPUID 和共享页共用这一份画像。
 * SYSTEM_INFO 的页大小/粒度取 common，地址上下限取 system_platform。
 * SystemBasicInformation 的 lowest_page=0、timer_resolution=156250，物理页数和最高页号由容量换算。
 * MEMORYSTATUS/EX 的动态字段保留真实查询结果，Ex 成功后才覆盖物理画像。
 * DXGI 的 AdapterLuid={LowPart=1, HighPart=0}，仅作画像标识，不用于选择真实资源。
 * GetProcessAffinityMask 的 process mask 保留真实结果，system mask 使用画像掩码，不以原查询成功为前提。 */
const hardware_profile_t g_hardware_profile = {
    .memory_bytes = 32ULL * 1024 * 1024 * 1024,
    .available_memory_bytes = 24ULL * 1024 * 1024 * 1024,
    .disk_bytes = 2000000000000ULL, .free_disk_bytes = 1000000000000ULL,
    .memory_modules = 2, .memory_speed_mhz = 4800,
    .memory_manufacturer = L"Kingston", .memory_part_number = L"KF548C38BB-16",
    .disk_bytes_per_sector = 512, .disk_sectors_per_cluster = 8,
    .disk_tracks_per_cylinder = 255, .disk_sectors_per_track = 63,
    .disk_manufacturer = L"Samsung",
    .system_manufacturer = L"ASUSTeK COMPUTER INC.", .system_model = L"System Product Name",
    .disk_model = L"Samsung SSD 990 PRO 2TB", .disk_serial = L"S7DNNX0W000001", .disk_firmware = L"4B2QJXD7",
    .performance_cores = 8, .efficiency_cores = 8,
    .performance_threads = 2, .efficiency_threads = 1, /* 共24逻辑处理器。 */
    .cpu_vendor = "GenuineIntel", .cpu_brand = "12th Gen Intel(R) Core(TM) i9-12900K",
    .cpu_signature = 0x00090672, /* family6、model0x97、stepping2。 */
    .cpu_mhz = 3000, .cpu_max_mhz = 5200, .cpu_bus_mhz = 100,
    .cpuid_max_basic = 0x1F, .cpuid_max_extended = 0x80000008,
    .gpu = L"NVIDIA GeForce RTX 4090", .gpu_vendor_id = 0x10DE, .gpu_device_id = 0x2684,
    .gpu_subsystem_id = 0x16E110DE, .gpu_revision = 0xA1,
    .gpu_manufacturer = L"NVIDIA", .gpu_driver_version = L"32.0.15.6094",
    .gpu_memory_bytes = 24ULL * 1024 * 1024 * 1024,
    .temperature_tenths = 450, .fan_rpm = 1200, .cache_line_bytes = 64,
    /* scope、type、level、bytes、ways、sharing_cores。 */
    .caches = {
        { HW_CACHE_PERFORMANCE, CacheData,        1, 48 * 1024,        12, 1 },
        { HW_CACHE_PERFORMANCE, CacheInstruction, 1, 32 * 1024,         8, 1 },
        { HW_CACHE_PERFORMANCE, CacheUnified,     2, 1280 * 1024,      10, 1 },
        { HW_CACHE_EFFICIENCY,  CacheData,        1, 32 * 1024,         8, 1 },
        { HW_CACHE_EFFICIENCY,  CacheInstruction, 1, 64 * 1024,         8, 1 },
        { HW_CACHE_EFFICIENCY,  CacheUnified,     2, 2 * 1024 * 1024,  16, 4 },
        { HW_CACHE_PACKAGE,     CacheUnified,     3, 30 * 1024 * 1024, 12, 16 }
    }
};
/* 各类核心数 × 每核线程数之和，画像共 24 个逻辑处理器。 */
static inline unsigned hardware_logical_processors(void);

```

```c
/* 当前HOST/GUEST直接调用，无项目锁、非VEH，不执行Uc/guest/用户hook。
 * regs是当前Uc型号的四个CPUID输出槽，原地应用一次画像；不切ABI或上下文。 */
void hardware_cpuid(unsigned leaf, unsigned sub, unsigned * __ptr64 regs);
/* 先uc_win_x86_cpuid读取当前Uc的原始型号，再hardware_cpuid应用一次画像；不执行用户hook。 */
void hardware_query_cpuid(unsigned leaf, unsigned sub, unsigned * __ptr64 regs);
/* feature 为 Windows PF 编号；读取同一 CPUID 数据及 Windows 可用性，返回 BOOL。
 * 共享页的ProcessorFeatures[0..63]与IsProcessorFeaturePresent消费同一查询结果。 */
BOOL hardware_processor_feature(DWORD feature);
/* 返回画像中该 scope 对应的 L2 规格。 */
const hardware_cache_profile_t * __ptr64 hardware_scope_l2(hardware_cache_scope_t scope) UC_ABI(hardware_scope_l2);

```

## 硬件函数控制流交接图

查询入口按各自 ABI 读取同一画像与当前线程唯一 Uc 的型号数据；读取不执行 Uc 或用户 hook，不切 HOST/GUEST。

```mermaid
flowchart TD
    INIT["HOST：hardware_init"] -.-> PROFILE["唯一 g_hardware_profile<br/>及初始化后的处理器配置"]
    EMU["HOST：仿真 CPUID → hardware_query_cpuid"] --> CPUID["uc_win_x86_cpuid：型号原始数据<br/>→ hardware_cpuid：应用一次画像"]
    GUEST["GUEST：API / WMI → hardware_query_cpuid<br/>当前上下文普通查询已有型号数据"] --> CPUID
    PROFILE -.-> CPUID
    TOPO["system 处理器查询"] --> BUILD["hardware_topology_write → topo_build<br/>relation_selects → ex_record / legacy_record<br/>按查询 ABI 输出"]
    PROFILE -.-> BUILD
    REG["registry / SetupAPI 查询"] --> VALUE["hardware_registry_find / hardware_registry_value<br/>hardware_device_value / hardware_gpu_id / hardware_disk_id"]
    PROFILE -.-> VALUE
    IO["设备 IO / 卷查询 / WMI 属性 / DXGI 描述"] --> OUTPUT["hardware_device_output / 画像读取函数<br/>按实际 API / COM 布局输出"]
    PROFILE -.-> OUTPUT
    CPUID --> RETURN["原 helper 或 handler 消费输出并返回"]
    BUILD --> RETURN
    VALUE --> RETURN
    OUTPUT --> RETURN
```

## 固定画像直接应答

对应的通用 handler 使用唯一画像直接生成固定硬件查询结果；反调试事实归 [process](../process.md#反调试)。对于完全由画像生成的查询，handler 不调用原查询；同时包含动态字段的混合输出按下表保留必要的原调用。固定结果不依赖宿主是否存在对应设备、实例或属性，也不依赖其类型、数量或宿主查询是否成功。普通对象创建、打开、关闭、真实资源操作及表外查询继续交 Windows。

### 应答入口与数据来源

`g_hardware_profile` 是固定硬件数值和设备身份的唯一来源。handler 内的硬件目录、WMI 类和属性定义补充类型、单位、输出布局及固定实例路径。各入口读取这些定义生成最终结果，不复制宿主画像，也不增加第二份硬件状态或 provider。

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


进程提交上限及其余动态字段见 [MEMORYSTATUSEX](https://learn.microsoft.com/en-us/windows/win32/api/sysinfoapi/ns-sysinfoapi-memorystatusex)，平台元数据入口见 [GetSystemInfo](https://learn.microsoft.com/en-us/windows/win32/api/sysinfoapi/nf-sysinfoapi-getsysteminfo)。

真实地址空间元数据由 [system 的 `system_platform_t`](../system.md#系统信息与处理器查询) 持有，`system_init` 写入后只读；hardware 只提供固定画像及专项生成。

请求身份只来自原参数及已有对象入口。SetupAPI 读取调用方的 SP_DEVINFO_DATA.ClassGuid；注册表通过 NtQueryKey 将已有 HKEY 定位到请求路径；未指定子键视图的 HKLM + subkey 形式直接拼接路径，显式视图按 [registry](../registry.md#输出与编码) 取得实际键路径；WMI 按查询类名或 GetObject 路径选择固定定义。不得另查真实 ClassGUID、__CLASS、属性集合、值名或实例来决定画像输出。普通设备集合、键、COM 工厂及接口取得仍使用实际对象，不新增虚拟句柄、句柄分类缓存或注册表副本。

CPU 可执行特性遵守 [CPUID](#cpuid) 与 emu 的实际指令能力契约；时间视图归 [time](../time.md#时间视图与纯延时)。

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
- 受控硬件 IO 只在本次 handler 中生成固定结构、填写实际字节数及状态并同步返回。当前范围不考虑事件、APC 或完成端口通知，不为这些场景增加通知状态、参数预检、拒绝或分流；表外请求继续交原 Windows API。
- 格式化 API 参数日志保留。画像干预行只报告本次生成值、实际长度与结果；不读取宿主值来制作“原值改为新值”的日志，也不为判断是否打印而比对宿主值。
- handler 内部必要分配、字符串或 VARIANT 操作的实际失败继续归 common；不把内部 bug 转成样本错误或成功。

干预日志格式示例（不是运行证据）：

```text
DeviceIoControl 画像IO：control=0x2d1400，bytes=8，返回=1
IWbemClassObject::Get 画像生成：Win32_Processor.NumberOfCores=16，返回=0x00000000
IDXGIAdapter::GetDesc 显卡画像：Description=L"NVIDIA GeForce RTX 4090"，VendorId=0x10de，DeviceId=0x2684，SubSysId=0x16e110de，Revision=0xa1，DedicatedVideoMemory=25769803776，DedicatedSystemMemory=0，SharedSystemMemory=17179869184，返回=0x00000000
```

## 画像接口

runtime.h 声明唯一画像、处理器能力、Windows/COM 输出入口与专项数据生成接口。`hardware_cpuid` 负责画像合成，完整公共声明归 runtime.h，具体契约见[处理器接口](hardware_topology.md#处理器接口)。通用 Windows API 的同原型 handler 按 registry、device、volume、system、process 和 display 文件分工，这些入口在 handler 整体内负责原调用、输出布局及日志。这些 handler 均在原线程、样本环境和样本栈中运行，不持项目锁，也不在 VEH 中执行。

```c
/* 此函数由初始化线程在 guest 执行前的 HOST 上下文中调用。
 * 调用时不持有项目锁；函数不等待系统对象，也不分配内存。
 * 只将画像逻辑处理器数写入承载 PEB.NumberOfProcessors，无资源交付。 */
/* guest前将承载PEB.NumberOfProcessors设为24；WoW64同时处理真实PEB64字段。
 * 字段位置：PEB32+0x64、PEB64+0xB8。 */
void hardware_init(void);

```

## 必需硬件画像

固定字段、缓存规格、CPU 与处理器特性均归 handler 内的 hardware.c，完整类型与公共原型集中在 [本页的画像类型与处理器接口](#画像类型与处理器接口声明)，规格和值见下文[固定硬件画像](#固定硬件画像)。API、COM、指令与共享页的硬件输出必须消费同一画像，不另存第二份硬件状态。

## 直接读取的字段


## CPUID

画像合成与处理器特性查询属于本文件，完整叶号、hook 覆盖与私有算法契约见下文[处理器能力与 CPUID](#处理器能力与-cpuid)，原型归 [本页的画像类型与处理器接口](#画像类型与处理器接口声明)。API/WMI 与指令的画像值保持一致，不能为目录归属删减 CPUID 输出。

## 输出接口

```c
/* runtime.h：无项目锁、非VEH；返回私有堆UTF-8字符串，由调用方common_free。
 * 分配与UTF-8转换实际失败沿common边界处理。 */
char * __ptr64 hardware_utf8(const wchar_t * __ptr64 text);

```

设备 IO 生成接口另见[设备 IO 单次分派](hardware_io.md#设备-io-单次分派)。命名查询与枚举共用同一目录。输出、编码和原调用归 [registry](../registry.md#注册表路径与画像输出)，SetupAPI 格式转换归 [device](../device.md#setupapi-与设备-io)。

## 画像入口

本节列出直接应答范围。上节定义硬件生成器接口；各 Windows API 的同原型 handler 由[模块入口](#画像接口)列出的所属模块声明，字段和值见[必需硬件画像](#必需硬件画像)。

| 类别 | 入口与选择条件 |
|---|---|
| 系统信息 | GetSystemInfo / GetNativeSystemInfo；NtQuerySystemInformation 的 0x00 / 0x23 / 0x49；NtQuerySystemInformationEx 的 0x6B |
| 处理器 | GetActive/MaximumProcessorCount、GetActive/MaximumProcessorGroupCount、GetLogicalProcessorInformation / Ex、GetSystemCpuSetInformation；指令特性按 CPUID / emu 能力 |
| 内存与容量 | GlobalMemoryStatus / Ex、GetPhysicallyInstalledSystemMemory、GetDiskFreeSpaceW/A、GetDiskFreeSpaceExW/A |
| 设备 IO | IOCTL_DISK_GET_DRIVE_GEOMETRY / EX、IOCTL_DISK_GET_LENGTH_INFO、IOCTL_STORAGE_READ_CAPACITY；IOCTL_STORAGE_QUERY_PROPERTY 的 PropertyStandardQuery 与 Device / AccessAlignment / Adapter / DeviceSeekPenalty 属性 |
| 卷信息 | NtQueryVolumeInformationFile 的 FileFsSizeInformation（3）、FileFsFullSizeInformation（7）、FileFsSectorSizeInformation（11） |
| 显示 | EnumDisplayDevicesW/A 的顶层适配器：固定一项，后续 index 为枚举结束；device 非 NULL 的监视器枚举交原方法；DXGI GetDesc / 1 / 2 / 3 直接生成 |
| SetupAPI | 显示/磁盘 ClassGuid 的描述、友好名、厂商、硬件/兼容 ID、实例 ID，以及同源 DEVPROPKEY |
| 硬件注册表 | [固定注册表目录](hardware_query.md#固定注册表目录)中的 CPU、BIOS、显示驱动类和固定设备路径；Win32 查询、固定值枚举及 NT 值信息类 1 / 2 / 3 / 4 |

对于未知的拓扑关系、表外的 IOCTL、存储属性和卷信息类，以及非画像命名空间，handler 只执行原调用。可选输出遵守原签名；A/W 转换只改变编码，不改变事实。

存储设备描述支持 8 字节 STORAGE_DESCRIPTOR_HEADER 查询，此时只返回 Version/Size 并报告成功。其它缓冲不足的描述符查询交付缓冲能容纳的前缀，并返回 STATUS_BUFFER_OVERFLOW / ERROR_MORE_DATA。其余受控设备或卷查询使用固定结构；缓冲不足时不写输出，返回 STATUS_BUFFER_TOO_SMALL / ERROR_INSUFFICIENT_BUFFER，成功时返回实际结构字节数。文件对象及输出内存归调用方；hardware 生成器交付数据、状态和长度，device handler 写入本次结果并同步返回，范围见[直接完成与输出](#直接完成与输出)。

## 共享输出类型与 ABI

共享画像输出类型及转换接口声明在 runtime.h：

**类型定义位置：** [src/backend/runtime/runtime.h](../../../../../src/backend/runtime/runtime.h)（`struct hardware_value`）。

```c
/* 画像生成器写入，registry/device 据此填写 API 输出。 */
typedef struct hardware_value {
    DWORD type, length; /* 注册表数据类型与 bytes 内有效字节数，生成器/编码转换写入。 */
    BYTE bytes[1024];   /* 生成的输出字节。 */
} hardware_value_t;
/* 就地将字符串类型转为 ACP，并改写 length；非字符串保持原值。
 * 本 ABI、无项目锁、非 VEH；编码结果供本次 A 入口消费。 */
void hardware_value_ansi(hardware_value_t * __ptr64 value);
```

`type` 为注册表值类型，`length` 为 `bytes` 中结果的字节数。`hardware_value_ansi` 仅就地转换字符串类型；registry 和 device 各自处理 API 输出协议。

硬件目录定位、命名值生成、身份生成和设备 IO 生成由承载 ABI 与原生 AMD64 版本共源编译。SetupAPI 属性生成、注册表目录计数与按序号取值、ANSI 值转换只由承载 ABI 的 handler 消费，因此只编译承载 ABI 版本；这些 handler 仍在 GUEST 调用帧中执行。原生 AMD64 的注册表目录定位继续复用同源的设备实例身份生成算法。

## 画像内部读取与字节接口

画像内容通过统一 64 位指针读取，字节复制直接使用 memcpy，清零、长度和字符串拼接直接使用 memset、wcslen 与 wcscat，不为 ABI 再包一层同参函数。输出缓冲归本次调用方，字符串固定内容及容量由本章画像定义决定；实际异常沿 Windows 原调用帧处理。

固定画像的 ACP 转换在 registry、device 等实际输出点直接调用相应 Windows 转换函数，传入明确的源长度和目标容量。转换属于外部原型边界，字段长度分别以字节或 wchar_t 数表达；不创建另一套画像编码接口，也不改变普通 A/W API 的契约。

## 画像范围之外

普通 Windows 对象、资源、调度和非画像查询仍归 Windows。只接管已登记入口，不增加 RPC、会话、虚拟设备或脱壳策略。Wine 的非画像属性和 wine_get_version 等入口继续使用原结果；固定画像不扩展为完整系统仿真。

## 固定硬件画像

固定值见上文 g_hardware_profile 的完整定义。画像不承诺真实资源分配；真实 API 的对象取得、输出和调用结果仍按所属 handler 契约处理。



## 处理器能力与 CPUID

原始型号接口的实现边界见 [CPU](../../execute.md#型号原始数据)。


CPUID 先归一化叶号。高于画像最大基本叶（cpuid_max_basic）且低于 0x80000000 的叶（含 0x40000000–0x4FFFFFFF）按最高基本叶处理，子叶保持不变；超出最大扩展叶的叶号也按最高基本叶处理。归一化后，按下表生成结果。未列出的叶返回零，不透传宿主设备标识、缓存、频率或性能监控参数：

| 叶 | 返回 |
|---|---|
| 0x0 | EAX 为 cpuid_max_basic；EBX/EDX/ECX 为 `cpu_vendor`（`GenuineIntel`） |
| 0x1 | EAX = `cpu_signature`；EBX[31:24]（初始 APIC ID）= 0，EBX[23:16] = 画像逻辑处理器数（24），EBX[15:8] = cache_line_bytes / 8，EBX[7:0] = 0；ECX[31]（hypervisor present）清零；EDX[28]（HTT，EBX[23:16] 有效）置 1；其余特性位为宿主值与当前 Uc CPU 型号可解码特性的交集 |
| 0x2 | EAX = 0x00FEFF01，EBX = 0xF0，ECX = EDX = 0：描述符 0xFF（缓存参数见叶 4）、0xFE（TLB 参数见叶 0x18）、0xF0（64 字节预取），见 Intel SDM Vol. 2A 表 3-12 |
| 0x4 | 当前逻辑处理器（下述）所在 P 核的确定性缓存参数，子叶 0–3 依次为 L1D、L1I、L2、L3，取自 `caches`；子叶 ≥ 4 全 0（类型 0 表示无更多缓存）。字段布局见[确定性缓存参数](#确定性缓存参数) |
| 0xB、0x1F | 子叶 0（SMT 层）：EAX = 1，EBX = 2，ECX = 0x100；子叶 1（Core 层）：EAX = 5，EBX = 24，ECX = 0x201；子叶 ≥ 2：EAX = EBX = 0，ECX = 子叶号；EDX 均为当前 x2APIC ID 0。两叶相同（画像不报告 Module / Die 层） |
| 0x80000002–0x80000004 | `cpu_brand` 的 48 字节（不足补 0）依次填入 EAX、EBX、ECX、EDX |
| 0x80000006 | ECX = L2 容量 KB << 16 \| 0x7 << 12 \| 行大小（0x05007040；相联度编码 7 表示见叶 4 子叶 2，Intel SDM Vol. 2A CPUID 80000006H）；EAX = EBX = EDX = 0 |
| 0x7、0x80000001 等执行特性叶 | 宿主值与当前 Uc CPU 型号可解码特性的交集（型号见 [CPU 与 context 接口](../../../../python.md#内存寄存器与-cpu-context)）；Unicorn 2.1.4 不能解码 AVX / AVX2 / FMA / F16C 等 VEX 指令，交集中这些位为 0，见 [emu](../../execute.md#执行入口与宿主续行) |
| 0x15、0x16 | 0x15：分母 1、分子 cpu_mhz、晶振 1MHz；0x16：cpu_mhz、cpu_max_mhz、cpu_bus_mhz |
| 0x1A | P 核类型 0x40；当前逻辑处理器为 P 核 0 |
| 0xD | XSAVE 布局取当前 Uc 型号；特性位再与宿主求交 |
| 0x80000000、0x80000007、0x80000008 | 最大扩展叶；固定 TSC 位；当前 Uc 型号的地址宽度与受宿主限制的特性 |
| 其它叶 | 全零 |

### 确定性缓存参数

叶 4 的寄存器字段如下：

- `EAX`：[4:0] 类型（1 数据、2 指令、3 统一），[7:5] 层级，[8] 自初始化 1，[25:14] 共享该缓存的最大可寻址逻辑处理器 ID 数 − 1（L1 / L2 为 1，L3 为 31），[31:26] 封装内最大可寻址核心 ID 数 − 1（15）。
- `EBX`：[11:0] 行大小 − 1，[21:12] 分区数 − 1（0），[31:22] 路数 − 1。
- `ECX`：组数 − 1（容量 /（路数 × 行大小）− 1）。
- `EDX`：L3 为 0x4（复杂索引），其余 0。

### 当前处理器与用户 hook

CPUID 在仿真中执行，后端不追踪宿主线程实际所在的处理器，而是统一报告当前逻辑处理器为 0（P 核 0 的第一个线程，x2APIC ID 0）。画像 x2APIC 编号与[本模块拓扑记录](hardware_topology.md#拓扑记录)的逻辑处理器编号对应：P 核 i 的两个线程为 2i、2i+1，E 核 j 为 2(8+j)（SMT 位宽 1，核心位宽 4，Core 层位移 5）。这是画像自定的一致编号，不表示 i9-12900K 实物的 APIC 编号。叶 4 的 L1 / L2 共享数与 0xB 的 SMT 位宽一致，L3 共享数与 Core 层位移一致。

GUEST API、WMI 与 HOST 的共享页格式化都直接调用 `hardware_query_cpuid`：先借用本线程唯一 Uc，由 `uc_win_x86_cpuid` 取得型号原始结果，再由 `hardware_cpuid` 在同一输出中应用一次画像。原始查询接口不重复合成画像；输出槽仅本次借用，内部非法取址沿产生链修复，不转换为查询失败结果。没有 leaf/sub 中转结构、HOST 查询服务或输出复制往返，不为读取型号数据切位数或线程上下文。`hardware_processor_feature` 直接调用同一数据查询，不保存环境选择回调。

实例上注册的 CPUID `UC_HOOK_INSN` 返回 1 时以 hook 写入的寄存器为准，不经本表（见 [事件处理](../../execute.md#事件处理)）。

归一依据：[Intel SDM](https://www.intel.com/content/www/us/en/developer/articles/technical/intel-sdms.html) Vol. 2A CPUID 指令说明将 0x40000000–0x4FFFFFFF 列为 “Invalid. No existing or future CPU will return processor identification or feature information if the initial EAX value is in the range 40000000H to 4FFFFFFFH”，

同一说明还规定 “If a value entered for CPUID.EAX is higher than the maximum input value for basic or extended function for that processor then the data for the highest basic information leaf is returned”。

物理 Intel 处理器（画像 i9-12900K）因此对这些叶返回最高基本叶的数据，归一后该数据同样经画像合成。

画像不透传宿主的 hypervisor 叶或身份，0x40000000 起的范围同样按上述叶号归一规则处理。


### 处理器计算的私有声明

以下定义归 runtime/handler/hardware/hardware.c。id_bits、smt_bits、core_bits 从固定画像计算编号位宽；cpuid_cache、cpuid_topology 按 sub 填写调用方本次四个输出槽。hardware_scope_l2 按 scope 返回同一 caches 数组的规格，CPUID 与 本模块拓扑共同读取，不复制缓存目录。

```c
static unsigned id_bits(unsigned count);
static unsigned smt_bits(void);
static unsigned core_bits(void);
static void cpuid_cache(unsigned sub, unsigned out[4]);
static void cpuid_topology(unsigned sub, unsigned out[4]);
/* Windows PF编号→CPUID位的映射。 */
static const struct {
    DWORD feature;
    unsigned leaf, reg, bit;
} instructions[];
```

这些私有计算不分配、加锁或等待；输入与输出仅本次借用。处理器原始能力与 Windows 可用性按既有来源求交，不由宿主设备身份或另一个查询服务替代。PEB.NumberOfProcessors 的实际写入仍由 [hardware_init](#画像接口) 在 guest 执行前完成；共享页字段由 [time_shared_read](../../time.md#共享页与-tsc) 输出。

## 硬件功能的实现分工

| 实现 | 同一画像的消费方式 |
|---|---|
| [hardware](hardware.md) | 进程期唯一画像、处理器能力及CPUID合成 |
| [hardware_topology](hardware_topology.md) | 固定核心、缓存及处理器组拓扑编码 |
| [hardware_identity](hardware_identity.md) | CPU/GPU/磁盘的固定身份生成 |
| [hardware_query](hardware_query.md) | 固定注册表目录、名称匹配和字段生成 |
| [hardware_io](hardware_io.md) | 设备IO所需固定结构和同步输出 |

这些文件共享同一只读画像，API、WMI和DXGI在所属完整handler中消费结果，不按输出渠道复制硬件状态。
