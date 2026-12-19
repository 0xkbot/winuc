# SetupAPI 与设备 IO

> 所属：[handler 共同边界](../runtime.md)。

## 同原型 API 入口与登记

```c
/* device.c：真实同原型 handler，在 GUEST 中调用，无项目锁、非 VEH。
 * 原函数取自 device_exports[对应项].binding->target；binding 是 api 填写/卸载清除的指针。
 * 同址导出及转发别名使用同一绑定、handler 和签名；不同地址不因同名合并。
 * Windows 负责等待、异常和真实对象生命周期；syscall 入口仅解码门参数后调用同一 handler。 */
static BOOL WINAPI hook_setupapi_setup_di_get_device_registry_property_w(HDEVINFO devices,
    PSP_DEVINFO_DATA device, DWORD property, PDWORD type, PBYTE output, DWORD length, PDWORD returned);
static BOOL WINAPI hook_setupapi_setup_di_get_device_registry_property_a(HDEVINFO devices,
    PSP_DEVINFO_DATA device, DWORD property, PDWORD type, PBYTE output, DWORD length, PDWORD returned);
static BOOL WINAPI hook_setupapi_setup_di_get_device_property_w(HDEVINFO devices,
    PSP_DEVINFO_DATA device, const DEVPROPKEY *property, DEVPROPTYPE *type, PBYTE output, DWORD length,
    PDWORD returned, DWORD flags);
static BOOL WINAPI hook_setupapi_setup_di_get_device_instance_id_w(HDEVINFO devices,
    PSP_DEVINFO_DATA device, PWSTR output, DWORD length, PDWORD returned);
static BOOL WINAPI hook_setupapi_setup_di_get_device_instance_id_a(HDEVINFO devices,
    PSP_DEVINFO_DATA device, PSTR output, DWORD length, PDWORD returned);
static BOOL WINAPI hook_kernel32_device_io_control(HANDLE file, DWORD control, PVOID input,
    DWORD input_length, PVOID output, DWORD output_length, LPDWORD returned, LPOVERLAPPED overlapped);
static BOOL WINAPI hook_kernelbase_device_io_control(HANDLE file, DWORD control, PVOID input,
    DWORD input_length, PVOID output, DWORD output_length, LPDWORD returned, LPOVERLAPPED overlapped);
/* 画像控制码同步填写输出及真实ABI的IOSB，不实现事件/APC/完成端口通知；表外请求交原API。 */
static NTSTATUS NTAPI hook_ntdll_nt_device_io_control_file(HANDLE file, HANDLE event,
    PIO_APC_ROUTINE apc, PVOID context, PIO_STATUS_BLOCK status, ULONG control, PVOID input,
    ULONG input_length, PVOID output, ULONG output_length);
/* runtime_int.h；构建期静态服务槽位直接引用以下参数入口。
 * 当前 GUEST 真实门帧、无项目锁、非 VEH；只解码本次参数并调用同一同原型 handler。
 * 按 UC_ABI 关联实际 ABI 的链接版本，不增加导出地址发布或注册函数。 */
NTSTATUS NTAPI device_syscall_nt_device_io_control_file(SYSCALL_PARAMETERS) UC_ABI(device_syscall_nt_device_io_control_file);
```

```c
/* device.c 定义，api_exports_init 直接交 api_register_handlers。
 * module/name/hook 是登记说明；api 回填 binding，别名项可引用同一绑定。
 * 项数用该定义的 sizeof 推导。 */
extern api_export_t device_exports[];
extern const uint64_t device_export_count;
```

## 设备函数控制流交接图

SetupAPI 入口按设备类生成画像属性；设备 IO 按 control 生成固定结构，在本次 handler 中写入结果并同步返回。画像 IO 当前不考虑事件、APC 或完成端口通知，范围见[画像的直接完成与输出](hardware/hardware.md#直接完成与输出)。

```mermaid
flowchart TD
    SETUP["GUEST：hook_setupapi_setup_di_get_device_registry_property_w / a<br/>hook_setupapi_setup_di_get_device_property_w<br/>hook_setupapi_setup_di_get_device_instance_id_w / a"] --> VALUE["hardware_device_value / hardware_device_instance<br/>按实际 class / property 选择画像"]
    VALUE --> MATCH{"画像覆盖？"}
    MATCH -->|否| ORIGINAL["原 SetupAPI 调用 → 真实结果"]
    MATCH -->|是| OUTPUT["setup_output / 对应属性布局<br/>A 入口转换字符串；写类型、长度与输出"]
    IO["hook_kernel32_device_io_control<br/>hook_ntdll_nt_device_io_control_file"] --> DISPATCH["hardware_device_output<br/>按 control、input、capacity 生成输出"]
    DISPATCH --> HANDLED{"是否处理该 IO？"}
    HANDLED -->|否| NATIVE["原 DeviceIoControl / NtDeviceIoControlFile<br/>原参数及原系统完成流程"]
    HANDLED -->|是| RESULT["当前 handler 写 returned / OVERLAPPED 字段<br/>或 IO_STATUS_BLOCK<br/>按本接口转换 BOOL / NTSTATUS 与 LastError"]
    OUTPUT --> RETURN["call_log_result → 原真实调用方"]
    RESULT --> RETURN
    ORIGINAL --> RETURN
    NATIVE --> RETURN
```

PE32 原生入口只将本次参数转入同一个 NT API handler，不创建另一套 IO 状态。

## 设备职责

本模块提供 SetupAPI 与设备 IO 的通用入口。handler 按请求类、属性或控制码调用[硬件数据生成器](hardware/hardware.md#画像入口)；表外请求按真实原型调用原 API。命中画像的 IO 使用统一固定数据，按本次生成结果填写输出结构、字节数和状态，然后同步返回；不建立异步请求或通知流程。

共享实现在 `device.c`，声明位于 `runtime.h`，由本文件实际同原型 handler 直接处理，原目标取自其静态登记项的 binding。线程、栈、错误值与日志边界见 [dispatch](../api.md#同原型-hook-完成一次调用)。

## 设备接口

完整实际原型见[同原型 API 入口与登记](#同原型-api-入口与登记)，各入口直接完成下述输出及原调用流程。

## 设备的 WoW64 原生入口

WoW64 native64 NtDeviceIoControlFile 在原 AMD64 帧直接调用同源编译的硬件生成器，写实际输出和原生 IO_STATUS_BLOCK，并在同一帧完成干预日志。表外请求按准确原型和原参数调用 Windows，不借用 C32 生成包或执行辅助跨位调用。

硬件生成器的原型、输入输出借用期和部分交付规则统一见[设备 IO 单次分派](hardware/hardware_io.md#设备-io-单次分派)。

该入口保留生成器的输入先消费和同址输入输出语义。原生路径的编码只消费固定画像，使用系统 RTL 的显式长度 ACP 转换，普通 A/W 接口继续使用所属 Win32 转换，不把原生画像转换作为一般编码接口。

## 设备原生入口的 ABI

这些入口在真实 GUEST 帧借用所属 ABI 的 IO 参数和 IOSB，直接完成同一个设备 API 的处理；syscall 版本只适配门参数，所属ABI代码地址直接记入登记数组，不另设发布地址的函数声明。画像命中时填写固定结构与 IOSB 并同步返回，表外请求保留原 API 行为；调用时不持有项目锁，也不在 VEH 中执行；不取得 guest 事件、文件或缓冲的所有权。

## 设备查询的内部声明

这些私有函数借用本次设备请求，调用画像输出算法并按实际 API 结果写出；句柄、IO 完成及缓冲归属沿本节真实系统接口。

```c
/* runtime/handler/device.c 的文件私有声明。 */
/* 同步消费本帧 value，写调用方 type/returned 和容量允许的数据；返回 SetupAPI BOOL
 * 并按失败协议设置 LastError。无项目锁、非 VEH，不持有设备集合或输出。 */
static BOOL setup_output(hardware_value_t *value, PDWORD type, PBYTE output, DWORD length,
                         PDWORD returned);
```
