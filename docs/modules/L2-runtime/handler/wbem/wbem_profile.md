# WMI 固定类、属性与实例画像

本页对应 `src/backend/runtime/handler/wbem/wbem_profile.c`，集中固定 schema、实例路径、属性生成与值日志；服务入口归 [wbem](wbem.md)，筛选和投影归 [wbem_query](wbem_query.md)。声明由 `wbem_int.h` 在 WMI 模块内共享，单文件辅助类型及算法留在实现文件。画像仍读取唯一 g_hardware_profile，输出类型、固定实例、调用时序和引用期限保持既有契约。

## WMI 属性

所有表内类共用一份类型和取值定义。uint32 / uint16 / sint32 使用 VT_I4，uint64 使用十进制 VT_BSTR，字符串使用 VT_BSTR，布尔使用 VT_BOOL；类型依据 [CIMTYPE_ENUMERATION](https://learn.microsoft.com/en-us/windows/win32/api/wbemcli/ne-wbemcli-tag_cimtype_enumeration)。

**类型定义位置：** `src/backend/runtime/handler/wbem/wbem_int.h`（`enum wbem_profile_kind`、`struct wbem_property`、`struct wbem_class`）。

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
    WBEM_TEXT, WBEM_TRUE, WBEM_INSTANCE_KEY,
    WBEM_MEMORY_CAPACITY, WBEM_MEMORY_SPEED, WBEM_MEMORY_MANUFACTURER, WBEM_MEMORY_PART,
    WBEM_MEMORY_SERIAL, WBEM_MEMORY_LOCATOR, WBEM_MEMORY_BANK,
    WBEM_MEMORY_FORM_FACTOR, WBEM_MEMORY_WIDTH, WBEM_MEMORY_TYPE, WBEM_MEMORY_SMBIOS_TYPE,
    WBEM_MEMORY_TYPE_DETAIL, WBEM_MEMORY_VOLTAGE, WBEM_MEMORY_RANK,
} wbem_profile_kind_t;

typedef struct wbem_property {
    const wchar_t * name; /* 属性匹配忽略大小写。 */
    wbem_profile_kind_t kind;     /* 固定值或同一 profile 字段的单位转换 */
    CIMTYPE type;                /* 同时决定 VARIANT 与 API 类型输出 */
    const wchar_t * text;         /* 仅 WBEM_TEXT 使用的静态文本 */
} wbem_property_t;
typedef struct wbem_class {
    const wchar_t * name; /* 类名匹配与 __CLASS 输出。 */
    const wchar_t * name_space;   /* 固定实例的 __NAMESPACE */
    const wchar_t * key_name;     /* 实例键；单例为空。 */
    const wchar_t * key_value;    /* 固定键值；内存条按实例序号生成。 */
    const wbem_property_t * properties;
    uint64_t property_count; /* 属性查找与未投影的 __PROPERTY_COUNT。 */
} wbem_class_t;

```

### `Win32_Processor`

| 属性 | 画像值 |
|---|---|
| `Name` | `cpu_brand` |
| `Manufacturer` | `cpu_vendor` |
| `NumberOfCores`、`NumberOfEnabledCore` | `performance_cores + efficiency_cores` |
| `NumberOfLogicalProcessors`、`ThreadCount` | 逻辑处理器总数 |
| `L2CacheSize`、`L3CacheSize`（KB） | 对应层级全部缓存实例容量之和 / 1024：每项 `caches` 的实例数为所属核心组核心数 / `sharing_cores`（封装项为 1），画像为 L2 14336、L3 30720 |
| `ProcessorId` | 本线程唯一 Uc 的画像 CPUID 叶 1 EDX、EAX 按 `%08X%08X`；GUEST 的 WMI 计划构造在本帧普通调用 `hardware_query_cpuid`，直接读取唯一 Uc 的型号数据并应用 `hardware_cpuid`；与仿真指令路径共用合成逻辑，不执行 guest 或用户 CPUID hook |
| `Caption`、`Description` | 从 cpu_signature 生成 `Intel64 Family 6 Model 151 Stepping 2` |
| `CurrentClockSpeed`、`MaxClockSpeed`、`ExtClock` | cpu_mhz、cpu_max_mhz、cpu_bus_mhz |
| `Level`、`Revision` | 与 GetSystemInfo 的 level/revision 同源 |

### `Win32_ComputerSystem`

| 属性 | 画像值 |
|---|---|
| `TotalPhysicalMemory` | `memory_bytes` |
| `NumberOfLogicalProcessors` | 逻辑处理器总数 |
| `NumberOfProcessors` | 1（单封装） |
| `Manufacturer`、`Model` | system_manufacturer、system_model |

### `Win32_OperatingSystem`

| 属性 | 画像值 |
|---|---|
| `TotalVisibleMemorySize`（KB） | `memory_bytes / 1024` |
| `FreePhysicalMemory`（KB） | `available_memory_bytes / 1024` |

### `Win32_VideoController`

| 属性 | 画像值 |
|---|---|
| `Name`、`Caption`、`Description`、`VideoProcessor` | `gpu` |
| `AdapterRAM`（uint32） | min(`gpu_memory_bytes`, `0xFFFFFFFF`) |
| `PNPDeviceID` | `hardware_gpu_id` 生成的完整标识加 `\0000`，ROOT 和 PCI 来源均直接生成 |
| `AdapterCompatibility`、`DriverVersion` | gpu_manufacturer、gpu_driver_version |

### `Win32_DiskDrive`

| 属性 | 画像值 |
|---|---|
| `Size` | `disk_bytes` |
| `Model`、`Caption` | disk_model |
| `SerialNumber`、`FirmwareRevision` | disk_serial、disk_firmware |
| `BytesPerSector`、`TotalSectors` | disk_bytes_per_sector（VT_I4）、disk_bytes / disk_bytes_per_sector（VT_BSTR） |
| `Manufacturer`、`PNPDeviceID` | disk_manufacturer；hardware_disk_instance_id 生成 `SCSI\Disk<disk_model>\<disk_serial>`，与 SetupAPI 实例 ID 共用 |
| `TotalCylinders`、`TracksPerCylinder`、`SectorsPerTrack`、`TotalHeads`、`TotalTracks` | 柱面数 `disk_bytes / (disk_bytes_per_sector * disk_tracks_per_cylinder * disk_sectors_per_track)` 向下取整；每柱面磁道数/磁头数 disk_tracks_per_cylinder，每磁道扇区 disk_sectors_per_track；总磁道为柱面数 × 每柱面磁道，与 IOCTL 几何同源 |

### `Win32_LogicalDisk`

| 属性 | 画像值 |
|---|---|
| `Size` | `disk_bytes` |
| `FreeSpace` | `free_disk_bytes` |

### `MSAcpi_ThermalZoneTemperature`

| 属性 | 画像值 |
|---|---|
| `CurrentTemperature`（读数，VT_I4） | `temperature_tenths + 2732`（0.1 K，画像 3182） |

### `Win32_TemperatureProbe`

| 属性 | 画像值 |
|---|---|
| `CurrentReading`（读数，VT_I4） | `temperature_tenths`（0.1 °C，画像 450） |

### `Win32_Fan`

| 属性 | 画像值 |
|---|---|
| `DesiredSpeed`（读数，VT_BSTR） | `fan_rpm`（画像 `"1200"`） |

### `Win32_PhysicalMemory`

当前画像固定两条 16GiB 实例，容量总和为 `memory_bytes`；其它表内类各一条。下表中的序号 i 从 0 开始：

| 属性 | 画像值 |
|---|---|
| `Capacity`（uint64） | `memory_bytes / memory_modules` |
| Speed / ConfiguredClockSpeed | memory_speed_mhz |
| Manufacturer / PartNumber | memory_manufacturer / memory_part_number |
| SerialNumber / DeviceLocator / BankLabel / Tag | UC000001 起按 i+1 编号；DIMM<i> / BANK<i> / PhysicalMemory<i> |
| FormFactor / DataWidth / TotalWidth | 8 / 64 / 64 |
| MemoryType / SMBIOSMemoryType / TypeDetail | 0 / 34 / 128 |
| ConfiguredVoltage / MinVoltage / MaxVoltage / Attributes | 1100 / 1100 / 1100 / 1 |

类与属性共用一套只读定义，固定 schema 和实例值不来自 provider。

## 传感器

传感器与设备信息画像一样返回固定值：无论宿主是否存在该类实例，样本都看到下表的画像实例与读数。单位由本地属性定义及取值换算共同确定。

| namespace | 类 | 固定实例与属性 |
|---|---|---|
| `ROOT\WMI` | `MSAcpi_ThermalZoneTemperature` | `InstanceName` = `ACPI\ThermalZone\TZ00_0`；`CurrentTemperature`（uint32，限定符 “tenths of degrees Kelvin”）= 3182（45.0°C）；`Active` = TRUE |
| `ROOT\CIMV2` | `Win32_TemperatureProbe` | `DeviceID` = `TemperatureProbe0`；`Name` = `Numeric Sensor`；`CurrentReading`（sint32，Units “tenths of degrees centigrade”）= 450；`Status` = `OK` |
| `ROOT\CIMV2` | `Win32_Fan` | `DeviceID` = `Fan0`；`Name` = `Cooling Device`；`DesiredSpeed`（uint64，Units “revolutions per minute”）= 1200；`ActiveCooling` = TRUE；`VariableSpeed` = TRUE；`Status` = `OK` |

## 画像查询与取值接口

```c
/* wbem_int.h；当前 GUEST 普通调用，无项目锁、非 VEH。
 * name/length 是原 BSTR 的完整类名；不命中返回 NULL，由服务入口继续原方法。
 * 只返回 schema 借用，不能释放或改写。 */
const wbem_class_t * wbem_class_find(LPCWSTR name, uint64_t length);
/* 按本地 schema 查属性；缺席返回 NULL，不向 provider 补字段。 */
const wbem_property_t * wbem_property_find(const wbem_class_t * klass, LPCWSTR name);
/* 由固定画像给出候选数；条件筛选由 query 执行。 */
ULONG wbem_profile_instances(const wbem_class_t * klass);
/* 成功交付 value，调用方 VariantClear；type 来自同一 schema。
 * 生成 BSTR 的实际资源失败在发现处记录并终止；无 provider 等待或样本执行。 */
bool wbem_profile_value(const wbem_class_t * klass, ULONG instance_index,
    LPCWSTR name, VARIANT * value, CIMTYPE * type);
/* 只格式化本次值。名称使用 trace 的 UTF-16 输出，BSTR 使用 call 的计数文本格式化。 */
void wbem_profile_log(const char * entry, LPCWSTR klass, LPCWSTR name, const VARIANT * value);
```

## 文件私有声明

系统属性的闭集 ID、名称和 CIMTYPE 在 wbem_profile.c 一处定义，由查询筛选和对象视图共用。筛选以实例和完整字段数取值，视图交付时使用实际对象种类和投影字段数。下列辅助函数读取固定 schema 和硬件画像，无项目锁。

以下声明在 wbem_int.h 内共享。find 命中后返回系统属性 ID，表外返回 -1。value 只在需要值时写入实际 VARIANT，类型可独立取得。

```c
typedef enum wbem_system_property {
    WBEM_SYSTEM_CLASS, WBEM_SYSTEM_GENUS, WBEM_SYSTEM_NAMESPACE,
    WBEM_SYSTEM_RELPATH, WBEM_SYSTEM_PROPERTY_COUNT_FIELD,
} wbem_system_property_t;
enum { WBEM_SYSTEM_PROPERTY_COUNT = WBEM_SYSTEM_PROPERTY_COUNT_FIELD + 1 };
typedef struct wbem_system_field {
    const wchar_t *name;
    CIMTYPE type;
} wbem_system_field_t;
extern const wbem_system_field_t wbem_system_fields[WBEM_SYSTEM_PROPERTY_COUNT];
int wbem_system_property_find(LPCWSTR name);
void wbem_system_property_value(const wbem_class_t *klass, ULONG index, wbem_object_kind_t kind,
    ULONG count, wbem_system_property_t field, VARIANT *value, CIMTYPE *type);
```

```c
static uint64_t cache_kb(unsigned level);
static const wchar_t * instance_key_value(const wbem_class_t * klass, ULONG index, wchar_t buffer[32]);
static void profile_variant(const wbem_class_t * klass, const wbem_property_t * p, ULONG instance_index, VARIANT * out);
```

## 实例路径交付

服务入口匹配 GetObject 路径和系统属性 __RELPATH 使用同一生成结果。公开的固定键属性使用同一键值，格式化为路径时转义反斜线和双引号。内存条 Tag 随实例索引生成一次规则。

```c
/* wbem_int.h；当前普通调用帧，无项目锁、非 VEH。
 * klass 只读借用；返回新 BSTR，调用方以 SysFreeString 释放。
 * 分配失败沿 common 致命边界，不调用 provider 或执行样本。 */
BSTR wbem_profile_relpath(const wbem_class_t * klass, ULONG instance_index);
```
