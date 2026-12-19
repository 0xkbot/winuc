# hardware_query.c：handler 实现

目标实现：`src/backend/runtime/handler/hardware/hardware_query.c`。

## 类型与接口

### 目录与注册表文本共享类型

**类型定义位置：** [src/backend/runtime/runtime_int.h](../../../../../src/backend/runtime/runtime_int.h)（`enum hardware_directory`）。

```c

typedef enum hardware_directory {
    /* 注册表路径分类和固定值枚举使用的目录索引。 */
    HARDWARE_DIRECTORY_CPU, HARDWARE_DIRECTORY_BIOS, HARDWARE_DIRECTORY_GPU_DRIVER,
    HARDWARE_DIRECTORY_GPU_DEVICE, HARDWARE_DIRECTORY_DISK_DEVICE,
} hardware_directory_t;
```

## 固定注册表目录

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

**类型定义位置：** [src/backend/runtime/runtime_int.h](../../../../../src/backend/runtime/runtime_int.h)（`enum hardware_value_kind`、`struct registry_field`、`struct hardware_registry_directory`）。

```c
typedef enum hardware_value_kind {
    /* 描述 source 的编码及身份生成方式；静态目录设置，值生成器消费，无可变状态。 */
    REGISTRY_WIDE, REGISTRY_LITERAL, REGISTRY_ANSI, REGISTRY_NUMBER,
    REGISTRY_CPU_ID, REGISTRY_GPU_ID, REGISTRY_DISK_ID,
} hardware_value_kind_t;
typedef struct registry_field {
    const wchar_t * __ptr64 name; /* 命名查询和枚举共用的UTF-16值名。 */
    DWORD type; /* 输出的注册表类型，由静态字段定义提供。 */
    hardware_value_kind_t kind; /* 值生成器选择字符串、数值或身份生成算法。 */
    const void * __ptr64 source; /* 借用唯一画像字段或静态文本；身份生成项由kind选择算法，不使用source。 */
} registry_field_t;
struct hardware_registry_directory {
    uint64_t first, count; /* 静态字段数组的起点和数量，供命名查询和按 index 枚举。 */
};
```

设备/注册表字段、目录选择与 PCI/磁盘/CPU 固定身份的生成算法同源编译为普通版本及 PE32 承载的 AMD64 版本。公共接口只暴露目录的不透明类型，调用方通过查询函数读取内容；原生接口只消费共享目录和本次调用帧的输出，内部目录使用统一 64 位指针和结构，不再区分 PE32/AMD64 数据版本。身份文本直接使用标准格式化，路径与固定值名按 ASCII 大小写规则比较。拓扑继续使用既有同源算法并按本次 Windows ABI 生成结构。

固定画像的原生 Windows ANSI 代码页（ACP）转换通过 native ntdll 的 RtlMultiByteToUnicodeN / RtlUnicodeToMultiByteN 接受显式源长度和目标容量，包含终止符时显式计入源长度；它不替代普通 A/W API 的通用编码行为。

RTL 使用系统启动时的 ACP，且容量截断不以失败状态表达，见 [MultiByteToUnicodeN](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/ntifs/nf-ntifs-rtlmultibytetounicoden) 和 [UnicodeToMultiByteN](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/ntifs/nf-ntifs-rtlunicodetomultibyten)。

RegGetValue 未指定子键视图时，HKLM + subkey 形式直接定位目录，真实子键和值不存在不影响应答。显式指定视图时，由 [registry](../registry.md#输出与编码) 先按该视图打开子键，使用其实际路径。只接收 HKEY 的接口仍使用调用方已有键；NtQueryKey 仅取得该键的路径，不读取设备分类或画像内容。真实键的打开、关闭和表外查询沿 Windows，不维护键句柄寿命状态。

GUID 直接按系统比较操作处理；名称比较直接使用标准字符串函数，不保留同参包装。

## 本文件私有声明


```c
/* runtime/handler/hardware/hardware_query.c 的文件私有声明。 */
/* 仅本次读取 GUID/终止字符串并比较、选目录或生成 value，无项目锁或系统等待。
 * path_after 返回输入 path 内的后缀借用（不匹配为 NULL）；其余输出属于调用方，不取得输入文本所有权。 */
static void value_string(hardware_value_t * __ptr64 value, DWORD type, const wchar_t * __ptr64 text);
static const wchar_t * __ptr64 path_after(const wchar_t * __ptr64 path, const wchar_t * __ptr64 prefix);
static bool single_component(const wchar_t * __ptr64 path);
static void registry_field_value(const registry_field_t * __ptr64 field, hardware_value_t * __ptr64 value);
```

## 注册表字段数组的目录偏移

```c
/* 各固定目录在hardware_registry_fields中的起始下标。 */
enum {
    CPU_FIRST = 0,
    BIOS_FIRST = 4,
    GPU_DRIVER_FIRST = 6,
    GPU_DEVICE_FIRST = 14,
    DISK_DEVICE_FIRST = 20,
};
```

## 注册表画像生成接口

```c
typedef struct hardware_registry_directory hardware_registry_directory_t;
/* runtime.h：无项目锁、非VEH；path为终止UTF-16路径；返回静态目录借用，表外为 NULL。
 * 以下目录操作无项目锁、无系统等待，调用方不释放目录或枚举名称。 */
const hardware_registry_directory_t * __ptr64 hardware_registry_find(const wchar_t * __ptr64 path) UC_ABI(hardware_registry_find);
uint64_t hardware_registry_count(const hardware_registry_directory_t * __ptr64 directory);
/* 命名项命中才生成 value 并返回 true；false 表示该目录没有此固定值。
 * name 只在调用中借用，value 存储与生成内容归调用方。 */
bool hardware_registry_value(const hardware_registry_directory_t * __ptr64 directory,
    const wchar_t * __ptr64 name, hardware_value_t * __ptr64 value) UC_ABI(hardware_registry_value);
/* index 由枚举调用方按目录 count 提供；写本次 value 与静态名称借用。 */
void hardware_registry_at(const hardware_registry_directory_t * __ptr64 directory, uint64_t index,
    const wchar_t * __ptr64 * __ptr64 name, hardware_value_t * __ptr64 value);
```
