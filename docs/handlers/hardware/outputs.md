# 硬件画像的 API 输出

[模块入口](README.md)

## 接口

接口声明归 hardware.h；调用线程、栈及锁约束见[模块约定](README.md#接口)。

```c
void hardware_gpu_id(wchar_t id[128]);
void hardware_disk_instance_id(wchar_t id[128]);
char *hardware_utf8(const wchar_t *text); /* 返回私有堆字符串，由调用方 common_free；保留错误值 */
typedef struct hardware_registry_directory hardware_registry_directory_t;
const hardware_registry_directory_t *hardware_registry_find(const wchar_t *path);
size_t hardware_registry_count(const hardware_registry_directory_t *directory);
bool hardware_registry_value(const hardware_registry_directory_t *directory,
    const wchar_t *name, hardware_value_t *value);
void hardware_registry_at(const hardware_registry_directory_t *directory, size_t index,
    const wchar_t **name, hardware_value_t *value);
bool hardware_device_value(const GUID *class_id, DWORD property, hardware_value_t *value);
bool hardware_device_instance(const GUID *class_id, hardware_value_t *value);
```

设备 IO 生成接口另见[设备 IO 单次分派](#设备-io-单次分派)。画像注册表目录在进程期内只读借用；生成的值写入本次调用帧拥有的 hardware_value_t。命名查询与枚举共用同一目录。输出、编码和原调用归 [registry](../registry.md)，SetupAPI 格式转换归 [device](../device.md)。

## 画像入口

本节列出直接应答范围。上节定义硬件生成器接口；各 Windows API 的同原型 handler 由[模块入口](README.md#接口)列出的所属模块声明，字段和值见[必需硬件画像](profile.md#必需硬件画像)。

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

设备/注册表字段、目录选择与 PCI/磁盘/CPU 固定身份的生成算法同源编译为普通版本及 PE32 承载的 AMD64 版本。公共接口只暴露目录的不透明类型，调用方通过查询函数读取内容；原生接口只消费共享目录和本次调用帧的输出，不以 AMD64 指针结构解释 PE32 数据。身份的固定文本、十进制和定宽十六进制拼接不依赖通用 CRT 格式化；路径与固定值名采用 ASCII 大小写规则。拓扑继续使用既有同源算法并按本次 Windows ABI 生成结构。

固定画像的原生 Windows ANSI 代码页（ACP）转换通过 native ntdll 的 RtlMultiByteToUnicodeN / RtlUnicodeToMultiByteN 接受显式源长度和目标容量，包含终止符时显式计入源长度；它不替代普通 A/W API 的通用编码行为。

RTL 使用系统启动时的 ACP，且容量截断不以失败状态表达，见 [MultiByteToUnicodeN](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/ntifs/nf-ntifs-rtlmultibytetounicoden) 和 [UnicodeToMultiByteN](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/ntifs/nf-ntifs-rtlunicodetomultibyten)。

RegGetValue 未指定子键视图时，HKLM + subkey 形式直接定位目录，真实子键和值不存在不影响应答。显式指定视图时，由 [registry](../registry.md#输出与编码) 先按该视图打开子键，使用其实际路径。只接收 HKEY 的接口仍使用调用方已有键；NtQueryKey 仅取得该键的路径，不读取设备分类或画像内容。真实键的打开、关闭和表外查询沿 Windows，不维护键句柄寿命状态。

## 设备 IO 单次分派

一次 `hardware_device_output` 同时完成范围选择与固定输出生成；受控范围为[画像入口](#画像入口)列出的控制码、PropertyStandardQuery 与四项存储属性。

```c
/* hardware_io.c；两个设备 IO handler 在原线程、样本环境下调用，无项目锁、非 VEH。
 * true：本次已生成最终 NTSTATUS 与实际交付 bytes，包括缓冲不足或部分输出；
 * false：表外请求，未写 guest 输出，调用方以原形参直接调用原 API，忽略 status / bytes。
 * input 先消费至本次局部结果，允许 input / output 共用缓冲；返回后不保留任何借用。 */
bool hardware_device_output(ULONG control, const void *input, void *output,
    ULONG capacity, NTSTATUS *status, ULONG_PTR *bytes);
```

`device_io_control` 与共源编译的 `device_nt_io_control_file` 调用同一 `hardware_device_output` 生成器；生成器声明按本次编译 ABI 绑定内部链接符号。Win32 入口使用 status / bytes 填写 returned、OVERLAPPED 与 BOOL；失败时将 BUFFER_OVERFLOW 映射为 ERROR_MORE_DATA，其余缓冲不足结果映射为 ERROR_INSUFFICIENT_BUFFER，成功时不改 LastError。

承载 ABI 与 WoW64 原生 AMD64 的 NT 入口分别填写其 ABI 的 IO_STATUS_BLOCK（IOSB），并直接返回生成器给出的同一 NTSTATUS。生成器内部操作按所属架构保留当前错误值；Win32 的实际错误输出由入口写入。长度协议见[画像入口](#画像入口)，卷信息入口独立按信息类生成。

## DXGI 描述

以下同原型方法声明在 dxgi.h。它们直接填写完整描述并返回 S_OK，不调用原 GetDesc 方法：

```c
HRESULT STDMETHODCALLTYPE dxgi_hook_get_desc(IDXGIAdapter *self, DXGI_ADAPTER_DESC *output);
HRESULT STDMETHODCALLTYPE dxgi_hook_get_desc1(IDXGIAdapter1 *self, DXGI_ADAPTER_DESC1 *output);
HRESULT STDMETHODCALLTYPE dxgi_hook_get_desc2(IDXGIAdapter2 *self, DXGI_ADAPTER_DESC2 *output);
HRESULT STDMETHODCALLTYPE dxgi_hook_get_desc3(IDXGIAdapter4 *self, DXGI_ADAPTER_DESC3 *output);
```

DXGI 的专用显存、专用系统内存和共享系统内存分别为 gpu_memory_bytes、0 和 memory_bytes÷2；x86 的 SIZE_T 字段超过可表示范围时饱和为 SIZE_MAX。Flags 为 0，图形与计算抢占粒度为 DMA buffer boundary。字段类型依据 [DXGI_ADAPTER_DESC2](https://learn.microsoft.com/en-us/windows/win32/api/dxgi1_2/ns-dxgi1_2-dxgi_adapter_desc2)，固定 LUID 见[数据来源](README.md#应答入口与数据来源)。

## 共享输出类型与 ABI

共享画像输出类型及转换接口声明在 hardware.h：

```c
typedef struct hardware_value { DWORD type, length; BYTE bytes[1024]; } hardware_value_t;
void hardware_value_ansi(hardware_value_t *value);
```

`type` 为注册表值类型，`length` 为 `bytes` 中结果的字节数。`hardware_value_ansi` 仅就地转换字符串类型，保留 LastError 与 TEB.LastStatusValue；registry 和 device 各自处理 API 输出协议。

硬件目录定位、命名值生成、身份生成和设备 IO 生成由承载位数与 native AMD64 共源编译。SetupAPI 属性生成、注册表目录条数与按序号取值、ANSI 值转换只由 HOST handler 消费，仅编译承载位数版本；native 注册表目录定位仍使用同源设备实例身份生成。
