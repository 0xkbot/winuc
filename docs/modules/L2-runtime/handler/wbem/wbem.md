# WMI 查询与对象

本页定义 `src/backend/runtime/handler/wbem/` 内的 WMI 服务、查询计划、枚举、结果对象与 MOF 文本；它们属于 runtime 内同一个 handler 模块，按完整主题集中维护，不另拆 API handler。公共声明归 `runtime.h`，内部共享声明归 `runtime_int.h`，文件私有声明归各自 `.c`。

> 所属：[handler 共同边界](../handler.md)。

## 用途

wbem 在 handler 中承担 [固定画像直接应答](../hardware/hardware.md#固定画像直接应答)中 WMI 表内类的查询、枚举、属性、文本与传感器输出：表内十类由本地画像对象应答，不向真实 provider 提交画像查询，不以真实属性集合决定画像属性是否可见。

- 真实服务和本地 vtable 方法地址在 guest 执行前、无项目锁且非 VEH 的 HOST 真实调用帧中取得并登记；运行期查询在 GUEST 的 COM 调用帧按实际 STDMETHODCALLTYPE ABI 执行，不持项目锁，也不在 VEH 中运行。
- 表外类、未知查询语言、WBEM_FLAG_PROTOTYPE 请求与普通资源操作继续交原 IWbemServices 方法。
- WMI 自有 schema、查询计划、游标和结果元数据采用统一 64 位结构；外部 COM 接口头、方法原型及 VARIANT/BSTR 在交付边界保持本次调用的真实 ABI，见[数据访问与执行上下文](../../../../architecture.md#数据访问与执行上下文)。

本节使用 query 表示解析完成的查询计划，sink 表示调用方传入的 IWbemObjectSink 回调接收对象，provider 表示 Windows 的真实 WMI 数据提供方。MOF 是 GetObjectText 返回的类或实例文本。

| 实现文件 | 职责 |
|---|---|
| `wbem.c` | 服务入口、固定类与属性、画像取值及真实COM方法登记 |
| `wbem_query.c` | WQL解析、条件求值、投影及计划引用 |
| `wbem_enum.c` | 固定候选游标、Next/Skip/Reset/Clone和同步交付 |
| `wbem_view.c` | 已交付对象、本地Put值、已完成CallResult及MOF文本 |

查询计划、枚举对象和结果对象按实际引用存活，交付及回调在真实调用帧中完成，不建立后台请求或第二套完成协议。

## 类型与接口

### WMI 属性

所有表内类共用一份类型和取值定义。uint32 / uint16 / sint32 使用 VT_I4，uint64 使用十进制 VT_BSTR，字符串使用 VT_BSTR，布尔使用 VT_BOOL；类型依据 [CIMTYPE_ENUMERATION](https://learn.microsoft.com/en-us/windows/win32/api/wbemcli/ne-wbemcli-tag_cimtype_enumeration)。

**类型定义位置：** `src/backend/runtime/runtime_int.h`（`enum wbem_profile_kind`、`struct wbem_property`、`struct wbem_class`）。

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
    const wchar_t * __ptr64 name; /* 属性匹配忽略大小写。 */
    wbem_profile_kind_t kind;     /* 固定值或同一 profile 字段的单位转换 */
    CIMTYPE type;                /* 同时决定 VARIANT 与 API 类型输出 */
    const wchar_t * __ptr64 text;         /* 仅 WBEM_TEXT 使用的静态文本 */
} wbem_property_t;
typedef struct wbem_class {
    const wchar_t * __ptr64 name; /* 类名匹配与 __CLASS 输出。 */
    const wchar_t * __ptr64 name_space;   /* 固定实例的 __NAMESPACE */
    const wchar_t * __ptr64 relpath;      /* 固定实例的 __RELPATH；内存条由实例序号生成 */
    const wbem_property_t * __ptr64 properties;
    uint64_t property_count; /* 属性查找与未投影的 __PROPERTY_COUNT。 */
} wbem_class_t;

```

#### `Win32_Processor`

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

#### `Win32_ComputerSystem`

| 属性 | 画像值 |
|---|---|
| `TotalPhysicalMemory` | `memory_bytes` |
| `NumberOfLogicalProcessors` | 逻辑处理器总数 |
| `NumberOfProcessors` | 1（单封装） |
| `Manufacturer`、`Model` | system_manufacturer、system_model |

#### `Win32_OperatingSystem`

| 属性 | 画像值 |
|---|---|
| `TotalVisibleMemorySize`（KB） | `memory_bytes / 1024` |
| `FreePhysicalMemory`（KB） | `available_memory_bytes / 1024` |

#### `Win32_VideoController`

| 属性 | 画像值 |
|---|---|
| `Name`、`Caption`、`Description`、`VideoProcessor` | `gpu` |
| `AdapterRAM`（uint32） | min(`gpu_memory_bytes`, `0xFFFFFFFF`) |
| `PNPDeviceID` | `hardware_gpu_id` 生成的完整标识加 `\0000`，ROOT 和 PCI 来源均直接生成 |
| `AdapterCompatibility`、`DriverVersion` | gpu_manufacturer、gpu_driver_version |

#### `Win32_DiskDrive`

| 属性 | 画像值 |
|---|---|
| `Size` | `disk_bytes` |
| `Model`、`Caption` | disk_model |
| `SerialNumber`、`FirmwareRevision` | disk_serial、disk_firmware |
| `BytesPerSector`、`TotalSectors` | disk_bytes_per_sector（VT_I4）、disk_bytes / disk_bytes_per_sector（VT_BSTR） |
| `Manufacturer`、`PNPDeviceID` | disk_manufacturer；hardware_disk_instance_id 生成 `SCSI\Disk<disk_model>\<disk_serial>`，与 SetupAPI 实例 ID 共用 |
| `TotalCylinders`、`TracksPerCylinder`、`SectorsPerTrack`、`TotalHeads`、`TotalTracks` | 柱面数 `disk_bytes / (disk_bytes_per_sector * disk_tracks_per_cylinder * disk_sectors_per_track)` 向下取整；每柱面磁道数/磁头数 disk_tracks_per_cylinder，每磁道扇区 disk_sectors_per_track；总磁道为柱面数 × 每柱面磁道，与 IOCTL 几何同源 |

#### `Win32_LogicalDisk`

| 属性 | 画像值 |
|---|---|
| `Size` | `disk_bytes` |
| `FreeSpace` | `free_disk_bytes` |

#### `MSAcpi_ThermalZoneTemperature`

| 属性 | 画像值 |
|---|---|
| `CurrentTemperature`（读数，VT_I4） | `temperature_tenths + 2732`（0.1 K，画像 3182） |

#### `Win32_TemperatureProbe`

| 属性 | 画像值 |
|---|---|
| `CurrentReading`（读数，VT_I4） | `temperature_tenths`（0.1 °C，画像 450） |

#### `Win32_Fan`

| 属性 | 画像值 |
|---|---|
| `DesiredSpeed`（读数，VT_BSTR） | `fan_rpm`（画像 `"1200"`） |

#### `Win32_PhysicalMemory`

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

### 传感器

传感器与设备信息画像一样返回固定值：无论宿主是否存在该类实例，样本都看到下表的画像实例与读数。单位由本地属性定义及取值换算共同确定。

| namespace | 类 | 固定实例与属性 |
|---|---|---|
| `ROOT\WMI` | `MSAcpi_ThermalZoneTemperature` | `InstanceName` = `ACPI\ThermalZone\TZ00_0`；`CurrentTemperature`（uint32，限定符 “tenths of degrees Kelvin”）= 3182（45.0°C）；`Active` = TRUE |
| `ROOT\CIMV2` | `Win32_TemperatureProbe` | `DeviceID` = `TemperatureProbe0`；`Name` = `Numeric Sensor`；`CurrentReading`（sint32，Units “tenths of degrees centigrade”）= 450；`Status` = `OK` |
| `ROOT\CIMV2` | `Win32_Fan` | `DeviceID` = `Fan0`；`Name` = `Cooling Device`；`DesiredSpeed`（uint64，Units “revolutions per minute”）= 1200；`ActiveCooling` = TRUE；`VariableSpeed` = TRUE；`Status` = `OK` |

### 画像查询与取值接口

```c
/* runtime_int.h；当前 GUEST 普通调用，无项目锁、非 VEH。
 * name/length 是原 BSTR 的完整类名；不命中返回 NULL，由服务入口继续原方法。
 * 只返回 schema 借用，不能释放或改写。 */
const wbem_class_t * __ptr64 wbem_class_find(LPCWSTR name, uint64_t length);
/* 按本地 schema 查属性；缺席返回 NULL，不向 provider 补字段。 */
const wbem_property_t * __ptr64 wbem_property_find(const wbem_class_t * __ptr64 klass, LPCWSTR name);
/* 由固定画像给出候选数；条件筛选由 query 执行。 */
ULONG wbem_profile_instances(const wbem_class_t * __ptr64 klass);
/* 成功交付 value，调用方 VariantClear；type 来自同一 schema。
 * 生成 BSTR 的实际资源失败在发现处记录并终止；无 provider 等待或样本执行。 */
bool wbem_profile_value(const wbem_class_t * __ptr64 klass, ULONG instance_index,
    LPCWSTR name, VARIANT * __ptr64 value, CIMTYPE * __ptr64 type);
/* 只格式化本次已生成值，不复制状态或执行原查询；日志按可用契约使用。 */
void wbem_profile_log(const char * __ptr64 entry, LPCWSTR klass, LPCWSTR name, const VARIANT * __ptr64 value);
```

#### wbem.c 私有声明

服务入口负责识别画像请求及原方法转交，属性生成器读取同一静态 schema 和硬件画像。下面的辅助函数分别处理实际路径语法、画像字段组合与日志值转换；这些行为不增加对象状态或新的 API handler。

```c
/* runtime/handler/wbem/wbem.c 的文件私有声明。 */
/* 路径解析按 WMI 对象路径语法定位本次输入片段，不分配、不取锁、不调用 COM。
 * variant_text 将本次画像 VARIANT 转成日志文本，返回私有堆所有权，由调用方 common_free。 */
static char * __ptr64 variant_text(const VARIANT * __ptr64 v);
static uint64_t cache_kb(unsigned level);
/* 画像生成写 caller VARIANT 或返回新 BSTR；caller 分别 VariantClear/SysFreeString。
 * 静态 property/class 只借用；实际分配失败沿本节 common 边界。 */
static void profile_variant(const wbem_property_t * __ptr64 p, ULONG instance_index, VARIANT * __ptr64 out);
static BSTR profile_relpath(const wbem_class_t * __ptr64 klass, ULONG instance_index);
static bool path_space(wchar_t c);
static bool path_name(wchar_t c);
static const wchar_t * __ptr64 path_skip_space(const wchar_t * __ptr64 p, const wchar_t * __ptr64 end);
static HRESULT path_identity(const wchar_t * __ptr64 p, const wchar_t * __ptr64 end, wchar_t * __ptr64 identity);
/* false 表示表外路径交原服务；true 时 result 是本地处理结果，成功 object 交 caller Release。
 * 本次 path 只借用，不持项目锁、不调用 provider；固定实例缺席保留 NOT_FOUND 结果。 */
static bool image_object(BSTR path, IWbemClassObject * __ptr64 * __ptr64 object, HRESULT * __ptr64 result);
static bool wql_language(BSTR language);
```

### WMI 方法索引与绑定

以下枚举索引绑定槽和真实 vtable 成员；target 的发布与清除由 api 管理。三个本地 COM 接口的枚举顺序与服务方法相同，均按 SDK vtable 成员顺序排列。

```c
enum {
    WBEM_OBJECT_QUERY_INTERFACE,
    WBEM_OBJECT_ADD_REF,
    WBEM_OBJECT_RELEASE,
    WBEM_OBJECT_GET_QUALIFIER_SET,
    WBEM_OBJECT_GET,
    WBEM_OBJECT_PUT,
    WBEM_OBJECT_DELETE,
    WBEM_OBJECT_GET_NAMES,
    WBEM_OBJECT_BEGIN_ENUMERATION,
    WBEM_OBJECT_NEXT,
    WBEM_OBJECT_END_ENUMERATION,
    WBEM_OBJECT_GET_PROPERTY_QUALIFIER_SET,
    WBEM_OBJECT_CLONE,
    WBEM_OBJECT_GET_OBJECT_TEXT,
    WBEM_OBJECT_SPAWN_DERIVED_CLASS,
    WBEM_OBJECT_SPAWN_INSTANCE,
    WBEM_OBJECT_COMPARE_TO,
    WBEM_OBJECT_GET_PROPERTY_ORIGIN,
    WBEM_OBJECT_INHERITS_FROM,
    WBEM_OBJECT_GET_METHOD,
    WBEM_OBJECT_PUT_METHOD,
    WBEM_OBJECT_DELETE_METHOD,
    WBEM_OBJECT_BEGIN_METHOD_ENUMERATION,
    WBEM_OBJECT_NEXT_METHOD,
    WBEM_OBJECT_END_METHOD_ENUMERATION,
    WBEM_OBJECT_GET_METHOD_QUALIFIER_SET,
    WBEM_OBJECT_GET_METHOD_ORIGIN,
    WBEM_OBJECT_METHOD_COUNT,
};
enum {
    WBEM_ENUM_METHOD_QUERY_INTERFACE,
    WBEM_ENUM_METHOD_ADD_REF,
    WBEM_ENUM_METHOD_RELEASE,
    WBEM_ENUM_METHOD_RESET,
    WBEM_ENUM_METHOD_NEXT,
    WBEM_ENUM_METHOD_NEXT_ASYNC,
    WBEM_ENUM_METHOD_CLONE,
    WBEM_ENUM_METHOD_SKIP,
    WBEM_ENUM_METHOD_COUNT,
};
enum {
    WBEM_CALL_RESULT_METHOD_QUERY_INTERFACE,
    WBEM_CALL_RESULT_METHOD_ADD_REF,
    WBEM_CALL_RESULT_METHOD_RELEASE,
    WBEM_CALL_RESULT_METHOD_GET_RESULT_OBJECT,
    WBEM_CALL_RESULT_METHOD_GET_RESULT_STRING,
    WBEM_CALL_RESULT_METHOD_GET_RESULT_SERVICES,
    WBEM_CALL_RESULT_METHOD_GET_CALL_STATUS,
    WBEM_CALL_RESULT_METHOD_COUNT,
};
enum {
    WBEM_GET_OBJECT,
    WBEM_GET_OBJECT_ASYNC,
    WBEM_EXEC_QUERY,
    WBEM_CREATE_INSTANCE_ENUM,
    WBEM_EXEC_QUERY_ASYNC,
    WBEM_CREATE_INSTANCE_ENUM_ASYNC,
    WBEM_CANCEL_ASYNC_CALL,
    WBEM_NATIVE_METHOD_COUNT,
    WBEM_ENUM_METHOD_FIRST = WBEM_NATIVE_METHOD_COUNT + WBEM_OBJECT_METHOD_COUNT,
    WBEM_CALL_RESULT_METHOD_FIRST = WBEM_ENUM_METHOD_FIRST + WBEM_ENUM_METHOD_COUNT,
    WBEM_METHOD_COUNT = WBEM_CALL_RESULT_METHOD_FIRST + WBEM_CALL_RESULT_METHOD_COUNT,
};
/* wbem.c 的静态方法函数项模板：真实服务方法与三个本地 COM 接口 vtable 成员共用同一数组。
 * 下标依次为 WBEM_GET_OBJECT 起的服务方法、WBEM_NATIVE_METHOD_COUNT 起的
 * WBEM_OBJECT_* 成员、WBEM_ENUM_METHOD_FIRST 起的枚举成员和
 * WBEM_CALL_RESULT_METHOD_FIRST 起的结果成员，共 WBEM_METHOD_COUNT 项。
 * 每项给出方法名、handler 与生成签名；api_init 调用 wbem_init 主动获取真实服务方法后填入 target，
 * 并记录方法所属模块名与 RVA，方法位置记录的 function 指向本项。
 * api 随所属代码模块装卸恢复或清零 target，不持有 COM 对象或 vtable 实例。 */
static api_export_t wbem_methods[WBEM_METHOD_COUNT];
```

WMI / DXGI 在 `api_init` 中主动创建真实对象并读取所需 vtable 槽。方法代码地址及静态 handler、签名属于代码模块，不跟随对象实例的创建和销毁；不读取将被画像替代的属性。本地结果、枚举器与已完成调用结果的只读 vtable 在同一初始化阶段取得纯日志方法。

### COM 接口 handler

以下 SDK 同原型方法归 runtime_int.h；调用约束见[直接完成与输出](../hardware/hardware.md#直接完成与输出)。

```c
/* 服务请求入口直接交付本地对象，不先读取真实 provider 属性再覆盖。
 * 方法在原线程的 GUEST 上下文及样本栈中，按实际 STDMETHODCALLTYPE ABI 执行。
 * 调用时不持项目锁，也不在 VEH 中运行。
 * self/context 与 BSTR 输入仅借用；同步成功的 object/call_result/result 各交 caller 一份
 * 引用，由 caller Release。Async 在当前帧调用原 sink，可阻塞/回调，返回实际交付 HRESULT；
 * Indicate 失败时停止后续交付，以该 HRESULT 调用 SetStatus；SetStatus 失败作为发起方法结果，
 * SetStatus 成功时发起方法成功返回。sink 要在回调后保留对象，须自行 AddRef。
 * 本次本地画像引用在真实 finally 归还，无返回后后台请求；明确 PROTOTYPE 请求在构造前
 * 交对应原服务方法，保留全部原参数、输出与系统时序。表外请求同样交原方法，保留系统阻塞和异常；
 * 本地资源失败与已选固定类的解析失败沿本节 common 边界，不伪造 HRESULT 成功。 */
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

服务方法的取得与发布见[真实方法初始化与登记](#真实方法初始化与登记)；表内对象的属性方法只使用本地 schema。CancelAsyncCall 按真实服务方法执行，画像回调在发起调用内完成。

### 初始化接口

```c
/* api_init 调用：初始化取得的真实接口仅在本帧借用；全部临时引用在本帧释放。 */
void wbem_init(void);
```

## 执行流程

### 真实方法初始化与登记

初始化在 guest 执行前、无项目锁且非 VEH 的真实调用帧中由 `api_init` 调用执行，主动创建真实 COM 对象取得接口和方法地址，释放临时接口前由 `api_init` 记录方法的模块名与 RVA，把实际地址写入方法函数项 target 并填入方法位置记录；不建立独立绑定单元或新的注册框架。CoCreateInstance、ConnectServer 等实际初始化失败在发现处直接以 common_failure_fatal 的格式串记录原 HRESULT 并终止，方法位置的模块期限由 runtime 的 api 索引管理。

wbem_init 调用 CoInitializeEx 建立本次 COM 使用，已有不同 apartment 模式时沿当前已初始化 COM 执行；只有本次成功的初始化计数才以 CoUninitialize 配对。通过 CoCreateInstance 创建 IWbemLocator，再以 ROOT\CIMV2 调用 ConnectServer 取得 IWbemServices，读取既定服务方法槽；不执行硬件查询、不调用 CoInitializeSecurity 或改写样本 COM 安全设置。

名称和静态属性名直接使用 _wcsicmp 比较，固定十进制输出直接使用本调用 ABI 的标准格式化函数，BSTR 由实际输出点调用 SysAllocString/Len 取得。普通读取按[数据访问与执行上下文](../../../../architecture.md#数据访问与执行上下文)使用 64 位指针与 memcpy，不增加字符比较、数字格式化或 BSTR 分配的转发接口。Services、Locator 和 BSTR 由本帧取得并在正常返回或实际异常展开的 finally 中释放。依据见 [CoInitializeEx](https://learn.microsoft.com/en-us/windows/win32/api/combaseapi/nf-combaseapi-coinitializeex)及 [WMI 命名空间连接](https://learn.microsoft.com/en-us/windows/wmisdk/creating-a-connection-to-a-wmi-namespace)。

### WMI 函数控制流交接图

初始化取得真实服务方法地址并填入方法函数项与位置记录；实际查询在 GUEST 的 COM 调用帧生成固定类的本地对象。同步、半同步和异步交付分别有自己的结果消费者。PROTOTYPE 分支与查询计划构造共用同一入口判断，见下图。

```mermaid
flowchart TD
    INIT["HOST：api_init → wbem_init<br/>CoInitializeEx → CoCreateInstance(IWbemLocator)<br/>ConnectServer；读取真实服务方法与本地 vtable 成员"] --> BIND["api_init 记录方法模块名与 RVA、填写方法函数项 target<br/>释放临时 services / locator / BSTR<br/>本次取得 COM 初始化时 CoUninitialize"]
    CALL["GUEST：wbem_hook_exec_query / wbem_hook_create_instance_enum<br/>及对应 async 入口 / wbem_hook_get_object"] --> PROTOTYPE{"原 flags 含 WBEM_FLAG_PROTOTYPE？"}
    PROTOTYPE -->|是：系统原型请求| ORIGINAL["原 IWbemServices 方法<br/>原 flags、参数、输出及系统时序"]
    PROTOTYPE -->|否：普通实例请求| ROUTE{"请求种类"}
    ROUTE -->|ExecQuery / Async| LANG{"语言为 WQL"}
    LANG -->|否| ORIGINAL
    LANG -->|是| HEAD["wbem_query_create_wql：parse_head 识别类"]
    HEAD --> KNOWN{"命中固定类"}
    KNOWN -->|否：返回 NULL| ORIGINAL
    KNOWN -->|是| PARSE["构建期完整解析投影与条件"]
    ROUTE -->|CreateInstanceEnum / Async| FULL["按原 BSTR 全长匹配固定类"]
    FULL --> CLASS_KNOWN{"完整匹配"}
    CLASS_KNOWN -->|否| ORIGINAL
    CLASS_KNOWN -->|是| DIRECTCLASS["wbem_query_create_class：直接使用 klass"]
    ROUTE -->|GetObject / Async| IMAGE["image_object：按路径选固定类、对象种类及实例 index"]
    IMAGE --> DIRECTCLASS
    PARSE -->|已选定固定类但 WQL 无法按契约生成| UNSUPPORTED["common_failure_fatal<br/>不回退到真实 provider"]
    PARSE --> CAPTURE["原调用线程捕获 ProcessorId"]
    DIRECTCLASS --> CAPTURE
    CAPTURE --> PUBLISH["查询计划发布：初始引用交给发起调用<br/>发布后只读；枚举对象 / view 各持 query 引用"]
    PUBLISH -->|同步 ExecQuery / CreateInstanceEnum| ENUM["wbem_enum_create(query, flags)：取得 query 引用<br/>调用方持有 IEnumWbemClassObject"]
    ENUM --> NEXT["enum_next → next_index<br/>锁内领取 cursor；锁外 wbem_query_matches"]
    NEXT --> OBJECT["wbem_view_create<br/>view_get / view_next → wbem_query_value<br/>→ wbem_profile_value"]
    ENUM -->|NextAsync| ASYNC["enum_next_async → enum_emit"]
    ASYNC --> SINK
    PUBLISH -->|ExecQueryAsync / CreateInstanceEnumAsync| EMIT["wbem_enum_deliver：本次调用帧遍历<br/>wbem_query_matches → wbem_view_create"]
    EMIT --> SINK["真实 sink.Indicate<br/>每对象 finally Release<br/>随后 sink.SetStatus；finally Release sink"]
    PUBLISH -->|GetObject / GetObjectAsync| MODE{"交付方式"}
    MODE -->|同步| VIEW["wbem_view_create：本地对象交调用方"]
    MODE -->|RETURN_IMMEDIATELY| RESULT["wbem_call_result_create<br/>result_get_object / result_get_status<br/>已完成结果交调用方"]
    MODE -->|GetObjectAsync| SINK
    VIEW --> OUTPUT["VARIANT / BSTR / 输出对象交调用方<br/>HRESULT 沿原 ABI 返回"]
    RESULT --> OUTPUT
    OBJECT --> OUTPUT
    SINK -->|sink 在受管代码| NX["NX → runtime 当前 Uc<br/>实际 callback 返回后继续原 COM 调用帧"]
    NX --> SINK
    SINK --> OUTPUT
```

### WMI 的固定序列与回调

查询与实例枚举服务入口先消费原 flags 中的 WBEM_FLAG_PROTOTYPE。该标志表示系统原型请求，要求不执行实例查询；因此四个查询/枚举 handler 在创建本地 query、捕获 ProcessorId 或筛选候选之前，直接调用对应原 IWbemServices 方法，原 flags、语言、BSTR、context、sink 及输出参数全部保持原样，原对象引用、HRESULT 和系统回调时序交给原调用处理。WinUc 不生成本地原型对象，也不把某个固定实例当作原型。依据见 [ExecQuery 的 WBEM_FLAG_PROTOTYPE](https://learn.microsoft.com/en-us/windows/win32/api/wbemcli/nf-wbemcli-iwbemservices-execquery)。

只有请求明确携带该标志才进入上述系统原型分支；它不用于处理画像实例查询的解析失败、空结果或缺失字段。没有该标志的普通表内实例与属性查询继续完整走本地画像，FORWARD_ONLY 的枚举限制保持不变。原方法是否访问 provider、接受哪些标志组合及如何完成请求，均由实际 Windows/Wine 服务决定。

普通实例查询中，WMI 表内十类统一使用固定序列。其中，Win32_PhysicalMemory 的条数为 `memory_modules`，其余九类各一条。过滤后的条数由画像条件求值决定，不通过枚举或丢弃宿主实例获得。原服务方法的 flags 直接交给对应结果构造或实际调用分支。枚举器只持有 Reset/Clone 跨调用所需的 forward_only 事实，其完整定义见 [枚举所有权](wbem_enum.md#枚举所有权)。查询标志保留 [ExecQuery](https://learn.microsoft.com/en-us/windows/win32/api/wbemcli/nf-wbemcli-iwbemservices-execquery) 的语义：`WBEM_FLAG_FORWARD_ONLY` 不提供 Clone / Reset。各类固定属性和值继续使用同一份定义，SELECT 条件与投影也复用同一解析器及取值函数。

| 请求 | 时序 |
|---|---|
| GetObject | 按请求中的类名或固定实例路径直接生成本地对象；半同步形式交付已完成的本地 IWbemCallResult，无后台请求 |
| GetObjectAsync | 当前调用内向原 sink 交付本地对象并报告终态；表内不存在的实例直接报告 WBEM_E_NOT_FOUND，不查询 provider |
| 查询/枚举方法的 WBEM_FLAG_PROTOTYPE 请求 | 原 flags 和全部参数交对应原服务方法，原样交付其对象与结果 |
| 普通 ExecQuery / CreateInstanceEnum（含半同步标志） | 本次解析画像请求、建立 query 与枚举对象，直接交付本地枚举器 |
| Next / Skip | 在枚举对象的固定索引上筛选并推进；Next 只为实际交付项创建本地结果对象，Skip 不创建对象 |
| Reset / Clone | 双向枚举器复位游标，或复制当前游标到独立枚举对象；forward-only 枚举器遵循原接口限制 |
| 普通 ExecQueryAsync / CreateInstanceEnumAsync | 在当前调用中完成筛选，直接调用原 sink 的 Indicate 交付画像，再调用 SetStatus 报告终态，随后返回；不提交真实异步查询 |
| NextAsync | 在当前调用中消费同一枚举对象，交付至本次数量或序列结束，回调完成后返回 |
| CancelAsyncCall | 画像请求在发起调用返回前已经完成，不保存取消记录；没有画像在途操作的取消按原服务接口执行 |
| Get / GetNames / 属性 Next / GetObjectText | 从本地属性定义、已交付对象值与同一投影生成，不先取得 provider 属性或 MOF 再覆盖 |

回调在同一真实线程、样本环境和样本栈中按原型执行。回调进入受管 guest 代码时，使用统一环境切换和同一执行循环，不再次调用公开 emu_start，不创建线程或 apartment。

进入本地画像分支的 Async 入口也在发起调用返回前交付固定结果，不留下后台任务。callback 的普通返回和异常展开沿真实 COM/Windows 调用帧完成。handler 为本次交付取得的 sink、对象和 query 临时引用，在相应 finally 中释放；调用 sink 时不持项目锁。对象属性枚举、Clone、Put 及 MOF 输出消费同一 query 与本地值，准确行为见[画像实例对象](wbem_view.md#画像实例对象)。传感器类也经过这条固定属性路径，不读取真实传感器 provider。

本地对象的接口范围与 Clone 行为见[枚举所有权](wbem_enum.md#枚举所有权)及[画像实例对象](wbem_view.md#画像实例对象)。

query 在发布前完成类、条件和投影的构造；处理器类的计划还在此时捕获 ProcessorId；发布后只读。GetObject 的路径选择和对象种类归[固定对象路径](#固定对象路径)，不经原生对象属性识别。表外类及未知查询语言直接交原服务；本地画像类中未定义的属性按本地 schema 缺席处理，不为补字段向 provider 查询。固定结果的系统属性、实例键及文本共用各类定义，不另建手写文本来源。

### 固定对象路径

IWbemServices 的 GetObject / GetObjectAsync 在请求入口按静态类表识别请求；表外类以及 NULL 或空路径交原方法。

裸类名返回本地类对象，其 __GENUS=1，__RELPATH 为类名；固定实例路径返回本地实例，其 __GENUS=2。实例路径与 __RELPATH 共用同一个生成器：普通类使用 wbem_class_t.relpath，PhysicalMemory 按固定 index 生成。实例的五项系统属性（__CLASS、__GENUS、__NAMESPACE、__RELPATH、__PROPERTY_COUNT）及画像属性均由同一定义生成。

类对象使用同一属性 schema 与画像值，实例专属索引取 0。GetObjectText 为类对象生成含 CIMTYPE 类型声明的 class 定义（例如 `uint32 NumberOfCores = 16;`），为实例生成 instance of 赋值。创建入口写入对象种类，Get、文本生成和 Clone 读取该种类；引用终止时，这一状态随对象释放。

路径支持裸类、现有固定 __RELPATH 及 namespace:relpath 形式。匹配类名、键名与固定字符串值时忽略大小写，并接受单引号、双引号及分隔符周围的空白。namespace 分隔符只在引号外识别，LogicalDisk 的 `C:` 属于键值。显式 namespace 必须为该固定类定义的 namespace，不能选择任意宿主 namespace。表内未知实例或不匹配的显式 namespace 返回 WBEM_E_NOT_FOUND，不交真实 provider；不支持的表内路径语法按本地结果 WBEM_E_INVALID_OBJECT_PATH 返回，不以真实路径解析器兜底。

GetObject 的同步形式返回最终 HRESULT。object 输出参数非 NULL 时，成功则交付一份对象引用，失败则将输出置 NULL；call_result 输出参数非 NULL 时，将输出置 NULL。带 WBEM_FLAG_RETURN_IMMEDIATELY 时，非 NULL 的 object 输出参数置 NULL，call_result 则交付已完成的 IWbemCallResult，发起方法返回 WBEM_S_NO_ERROR。

GetCallStatus 自身返回 WBEM_S_NO_ERROR，并将最终 HRESULT 写到状态输出。GetResultObject 成功时 AddRef 并交付同一对象，失败时置空输出并返回最终 HRESULT。该接口只保存最终 HRESULT 和对象引用，不保存请求、等待、通知、取消或重试状态。GetResultServices / GetResultString 不用于本地 GetObject 结果；这两个方法置空输出并返回 WBEM_E_INVALID_OPERATION。本地调用结果仅支持 IUnknown / IWbemCallResult，最后一次 Release 归还其持有的对象。

API 的输出接口依据 [GetObject](https://learn.microsoft.com/en-us/windows/win32/api/wbemcli/nf-wbemcli-iwbemservices-getobject) 与 [IWbemCallResult](https://learn.microsoft.com/en-us/windows/win32/api/wbemcli/nn-wbemcli-iwbemcallresult)；本地结果始终完成是本项目的固定画像契约。

GetObjectAsync 直接回调 sink。成功时先调用一次 Indicate，再调用 SetStatus；表内实例缺失或路径非法时，不调用 Indicate，而是直接以 NOT_FOUND 或 INVALID_OBJECT_PATH 报告终态。SetStatus 成功时发起方法返回 WBEM_S_NO_ERROR；回调自身失败沿既有直接回调规则处理，返回前释放本次引用。接口定义见 [GetObjectAsync](https://learn.microsoft.com/en-us/windows/win32/api/wbemcli/nf-wbemcli-iwbemservices-getobjectasync)，具体当前调用内完成的时序归本模块。

## 状态、所有权与期限

### WMI 对象的状态与所有权

查询计划、枚举对象、结果对象与已完成调用结果各由唯一 COM 身份或引用计数持有；最后 Release 沿下列链路归还引用和局部资源。

```mermaid
flowchart TD
    QUERY["query_create：本次查询引用"] --> ENUM["wbem_enum_create / enum_clone<br/>持有 query 引用及独立 cursor"]
    QUERY --> VIEW["wbem_view_create / view_clone<br/>持有 query 引用及本地属性值"]
    VIEW --> RESULT["wbem_call_result_create<br/>持有返回对象引用"]
    ENUM -->|最后 Release| EFREE["enum_release → wbem_query_release<br/>释放枚举对象"]
    VIEW -->|最后 Release| VFREE["view_release → VariantClear 本地值<br/>wbem_query_release；释放对象"]
    RESULT -->|最后 Release| RFREE["result_release → 对象 Release<br/>释放已完成结果对象"]
    EFREE --> QFREE["最后 wbem_query_release<br/>释放查询计划及其局部资源"]
    VFREE --> QFREE
```

| 状态 | 权威所有者与期限 |
|---|---|
| 查询计划 | 构造帧取得初始引用，发布后只读；枚举对象与本地对象各持一份引用，最后 `wbem_query_release` 清理条件树、投影、VARIANT 及记录 |
| WMI 枚举器 | 自有 IEnumWbemClassObject 身份，`wbem_enum.c` 的 `wbem_enum_t`；最后 Release 归还 query 并释放枚举器 |
| WMI 结果对象 | 自有 IWbemClassObject 身份，`wbem_view.c` 的 `wbem_view_t`；最后 Release 清理本地值、query 引用与对象本体 |
| WMI 已完成调用结果 | 自有 IWbemCallResult 身份，`wbem_call_result_t`；只保存最终 HRESULT 和对象引用，最后 Release 归还其持有的对象 |
| 初始化临时接口 | Services、Locator 与 BSTR 只在 `wbem_init` 调用帧借用，正常返回或异常展开的 finally 中释放；方法位置归 runtime 的 api 索引按所属代码模块持有 |

handler 为本次交付取得的 sink、对象和 query 临时引用在相应 finally 中释放，覆盖正常返回和 Windows 异常展开；sink 要在回调后保留对象须自行 AddRef。Async 入口在发起调用返回前完成全部交付，不留下后台请求、取消记录或第二套完成协议。`ProcessorId` 由发起线程的当前 Uc 捕获一次，跨线程求值只复制该值。对象种类随本地对象引用终止而释放。

## 失败边界

- 表外类、未知查询语言、WBEM_FLAG_PROTOTYPE 请求与普通资源操作交原 IWbemServices 方法，保留原 flags、参数、输出与系统时序；本地画像类中未定义属性按 schema 缺席处理，不向 provider 查询，`Get` 对未定义或未投影字段返回 WBEM_E_NOT_FOUND。
- 已选定固定类但 WQL 无法按契约生成，或画像表达式语义无法执行时，经 `common_failure_fatal` 终止，不回退到真实 provider。表内资源分配失败沿 common 边界，不伪造 HRESULT 成功。
- 表内未知实例或不匹配的显式 namespace 返回 WBEM_E_NOT_FOUND；不支持的表内路径语法返回 WBEM_E_INVALID_OBJECT_PATH。GetObjectAsync 在这些情况下不调用 Indicate，直接以对应终态报告。
- 本地调用结果的 GetResultServices / GetResultString 置空输出并返回 WBEM_E_INVALID_OPERATION；未支持的限定符、方法、派生等操作返回 WBEM_E_NOT_SUPPORTED；`InheritsFrom` 返回 WBEM_S_FALSE；`CompareTo` 等不向 provider 转发。
- QI 仅支持 IUnknown 与所属 COM 接口，失败返回 E_NOINTERFACE；forward-only 枚举器对 Reset/Clone 返回 WBEM_E_INVALID_OPERATION，不改游标或创建对象。
- Next 取得 count 项返回 WBEM_S_NO_ERROR，序列耗尽且数量不足返回 WBEM_S_FALSE；Next/Skip 不等待 timeout。Async 交付中 Indicate 失败即停止后续交付，并以该 HRESULT 调用 SetStatus；SetStatus 失败作为发起方法结果。回调自身失败沿既有直接回调规则处理。
- 初始化时 CoCreateInstance、ConnectServer 等实际失败在发现处经 `common_failure_fatal` 记录原 HRESULT 并终止；CoUninitialize 只与本次成功的 CoInitializeEx 配对。回调的普通返回和异常按真实 COM/Windows 调用帧处理，异常展开覆盖 finally 中的临时引用归还。
