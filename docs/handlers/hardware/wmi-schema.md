# WMI 属性与固定实例

[模块入口](README.md)

## WMI 属性

所有表内类共用一份类型和取值定义。uint32 / uint16 / sint32 使用 VT_I4，uint64 使用十进制 VT_BSTR，字符串使用 VT_BSTR，布尔使用 VT_BOOL；类型依据 [CIMTYPE_ENUMERATION](https://learn.microsoft.com/en-us/windows/win32/api/wbemcli/ne-wbemcli-tag_cimtype_enumeration)。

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
    const wchar_t *relpath;      /* 固定实例的 __RELPATH；内存条由实例序号生成 */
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

Win32_PhysicalMemory 的 Capacity 为 `memory_bytes / memory_modules`，类型为 uint64。当前画像固定两条 16GiB 实例，容量总和为 memory_bytes；其它表内类各一条。每条内存实例的剩余字段如下，序号 i 从 0 开始：

| 属性 | 固定值 |
|---|---|
| Speed / ConfiguredClockSpeed | memory_speed_mhz |
| Manufacturer / PartNumber | memory_manufacturer / memory_part_number |
| SerialNumber / DeviceLocator / BankLabel / Tag | UC000001 起按 i+1 编号；DIMM<i> / BANK<i> / PhysicalMemory<i> |
| FormFactor / DataWidth / TotalWidth | 8 / 64 / 64 |
| MemoryType / SMBIOSMemoryType / TypeDetail | 0 / 34 / 128 |
| ConfiguredVoltage / MinVoltage / MaxVoltage / Attributes | 1100 / 1100 / 1100 / 1 |

类与属性共用一套只读定义，固定 schema 和实例值不来自 provider。

## 传感器

传感器与设备信息画像一样返回固定值：无论宿主是否存在该类实例，样本都看到下表的画像实例与读数。单位取自本机类定义的限定符（Win11 26300）。

| namespace | 类 | 固定实例与属性 |
|---|---|---|
| `ROOT\WMI` | `MSAcpi_ThermalZoneTemperature` | `InstanceName` = `ACPI\ThermalZone\TZ00_0`；`CurrentTemperature`（uint32，限定符 “tenths of degrees Kelvin”）= 3182（45.0°C）；`Active` = TRUE |
| `ROOT\CIMV2` | `Win32_TemperatureProbe` | `DeviceID` = `TemperatureProbe0`；`Name` = `Numeric Sensor`；`CurrentReading`（sint32，Units “tenths of degrees centigrade”）= 450；`Status` = `OK` |
| `ROOT\CIMV2` | `Win32_Fan` | `DeviceID` = `Fan0`；`Name` = `Cooling Device`；`DesiredSpeed`（uint64，Units “revolutions per minute”）= 1200；`ActiveCooling` = TRUE；`VariableSpeed` = TRUE；`Status` = `OK` |
