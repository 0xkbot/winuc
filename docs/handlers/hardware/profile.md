# 唯一硬件画像

[模块入口](README.md)

## 必需硬件画像

画像结构和接口归 hardware.h，常量由后端画像模块唯一定义。API、WMI、DXGI、传感器与 CPUID 共用这些字段，并按各自输出协议换算单位。

画像字段由固定定义直接生成。查询结果不承诺实际资源分配；真实进程资源字段按[直接应答](README.md#应答入口与数据来源)的数据来源填写。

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
| `disk_bytes` / `free_disk_bytes` / 几何 | 2,000,000,000,000 / 1,000,000,000,000；每扇区 512 字节、每簇 8 扇区，即每簇 4096 字节；每柱面 255 磁道、每磁道 63 扇区 |
| `system_manufacturer` / `system_model` | `ASUSTeK COMPUTER INC.` / `System Product Name`（画像设定） |
| `disk_manufacturer` | `Samsung` |
| `disk_model` / `disk_serial` / `disk_firmware` | `Samsung SSD 990 PRO 2TB` / `S7DNNX0W000001` / `4B2QJXD7`（画像设定） |
| CPU 频率与叶范围 | 当前与 TSC 3000MHz，最大 5200MHz，外部 100MHz；最大基本叶 0x1F、扩展叶 0x80000008 |
| GPU 附加标识 | subsystem 0x16E110DE，revision 0xA1；厂商 `NVIDIA`，驱动 `32.0.15.6094`（画像设定） |
| `performance_cores` × `performance_threads`，`efficiency_cores` × `efficiency_threads` | 8 × 2，8 × 1（逻辑处理器总数 24） |
| `cpu_vendor` / `cpu_brand` / `cpu_signature` | `GenuineIntel` / `12th Gen Intel(R) Core(TM) i9-12900K` / `0x00090672`（family 6，model 0x97，stepping 2） |
| `gpu` / `gpu_vendor_id` / `gpu_device_id` / `gpu_memory_bytes` | `NVIDIA GeForce RTX 4090` / `0x10DE` / `0x2684` / 24GiB |
| `temperature_tenths` / `fan_rpm` | 450 / 1200 |
| `cache_line_bytes` | 64 |
| `caches`（归属、类型、层级、容量、路数、共享核心数） | P 核 L1D 48KiB 12 路 1 核；P 核 L1I 32KiB 8 路 1 核；P 核 L2 1.25MiB 10 路 1 核；E 核 L1D 32KiB 8 路 1 核；E 核 L1I 64KiB 8 路 1 核；E 核 L2 2MiB 16 路 4 核；封装 L3 30MiB 12 路 16 核 |

## 直接读取的字段

| 字段 | 负责方 |
|---|---|
| PEB.NumberOfProcessors（x64 PEB+0xB8，WoW64 x86 PEB32+0x64） | 承载 PEB 的字段由 `hardware_init` 在初始化第 7 步写为 24；WoW64 的真实 PEB64 字段由 `process_register_native` 调用原生 `process_init` 写入，同样在 guest 执行前完成。本机核查该偏移的原值等于 `GetNativeSystemInfo` 的 `dwNumberOfProcessors`（x64 与 WoW64 x86） |
| KUSER_SHARED_DATA 的 ActiveProcessorCount、NumberOfPhysicalPages、ProcessorFeatures 的 64 项 | 共享页只读，guest 读取由 [time_shared_read](../time.md#时间与共享页) 一个入口按画像返回；ProcessorFeatures[0..63] 全部调用 hardware_processor_feature，与 IsProcessorFeaturePresent 共用当前层实例的指令能力及 Windows 可用性来源 |
