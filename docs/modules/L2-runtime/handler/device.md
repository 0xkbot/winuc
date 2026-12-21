# SetupAPI 与设备 IO

> 所属：[handler 共同边界](handler.md)。

## 1 用途

本模块提供 SetupAPI 与设备 IO 的通用入口；handler 按请求类、属性或控制码调用硬件数据生成器，固定画像范围内的应答见[固定画像直接应答](hardware/hardware.md#固定画像直接应答)，表外请求按真实原型调用原 API。共享实现在 `src/backend/runtime/handler/device.c`，同原型入口和私有类型由本文件持有，登记宏与函数项使用 `api/api.h`，硬件数据接口使用 `hardware/hardware.h`，由本文件实际同原型 handler 直接处理，原目标取自所属普通调用静态定义项的 function->target。

handler 在 GUEST 真实调用帧中按实际绑定 ABI 执行，无项目锁、非 VEH；正常返回、异常和真实对象生命周期交 Windows，不建立通用 callback leave/post/abandon 协议。线程、栈、错误值与日志边界见 [API 调用](../api.md#同原型-hook-完成一次调用)。

命中画像的 IO 使用统一固定数据，按本次生成结果填写输出结构、字节数和状态，然后同步返回；不建立异步请求或通知流程。

## 2 类型与接口

完整实际原型见[同原型 API 入口与登记](#同原型-api-入口与登记)，各入口直接完成下述输出及原调用流程。

### 同原型 API 入口与登记

```c
/* device.c：真实同原型 handler，在 GUEST 中调用，无项目锁、非 VEH。
 * 原函数取自所属普通调用静态定义项 function 指向的导出函数项 target；定义项的 function 由 api 在模块装载匹配时回填、卸载时清除。
 * Windows 负责等待、异常和真实对象生命周期。 */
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
```

### 系统调用的本地 ABI 入口

下列入口由[编译期入口模板](api_exports.md#handler-指令-abi-入口模板)展开，只由本次原指令的 GUEST 现场进入，不供普通 C 调用；形参类型与其实际调用的同原型主体一致。原参数从实际指令 ABI 读取，登记引用该入口，业务仍由上列唯一 handler 完成。共同帧与展开契约见[handler 自身的指令 ABI 帧](handler.md#handler-自身的指令-abi-帧)。

```c
static __attribute__((used, naked)) NTSTATUS NTAPI device_nt_device_io_control_file_instruction(HANDLE file, HANDLE event, PIO_APC_ROUTINE apc, PVOID context, PIO_STATUS_BLOCK status, ULONG control, PVOID input, ULONG input_length, PVOID output, ULONG output_length);
```

本文件的实际模板登记明确给出主体、形参及两个 ABI 的固定机器槽布局：

```c
HANDLER_INSTRUCTION_ENTRY(device_nt_device_io_control_file_instruction,
    hook_ntdll_nt_device_io_control_file, (HANDLE file, HANDLE event, PIO_APC_ROUTINE apc, PVOID context, PIO_STATUS_BLOCK status, ULONG control, PVOID input, ULONG input_length, PVOID output, ULONG output_length), 10, 6)
```

上述普通入口与同名 NT 服务监控由 `device.c` 登记；共同规则见[静态登记宏](api_exports.md#静态登记宏)及[handler 调用链](handler.md#功能链路图)。

### 设备查询的内部声明

这些私有函数借用本次设备请求，调用画像输出算法并按实际 API 结果写出；句柄、IO 完成及缓冲归属沿本模块的真实系统接口契约。

```c
/* runtime/handler/device.c 的文件私有声明。 */
/* 同步消费本帧 value，写调用方 type/returned 和容量允许的数据；返回 SetupAPI BOOL
 * 并按失败协议设置 LastError。无项目锁、非 VEH，不持有设备集合或输出。 */
static BOOL setup_output(hardware_value_t *value, PDWORD type, PBYTE output, DWORD length,
                         PDWORD returned);
```

## 3 执行流程

SetupAPI 入口按设备类生成画像属性；设备 IO 按 control 生成固定结构，在本次 handler 中写入结果并同步返回。画像 IO 不考虑事件、APC 或完成端口通知，范围见[画像的直接完成与输出](hardware/hardware.md#直接完成与输出)。

### 设备函数控制流交接图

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
    OUTPUT --> RETURN["返回原真实调用方"]
    RESULT --> RETURN
    ORIGINAL --> RETURN
    NATIVE --> RETURN
```

PE32 原生入口只将本次参数转入同一个 NT API handler，不创建另一套 IO 状态。

### 设备的原生 x64 后端入口

原生 x64 后端的 NtDeviceIoControlFile 在原 AMD64 帧直接调用同源编译的硬件生成器，写实际输出和原生 IO_STATUS_BLOCK，并在同一帧完成干预日志。表外请求按准确原型和原参数调用 Windows，不借用 C32 生成包或执行辅助跨位调用。

硬件生成器的原型、输入输出借用期和部分交付规则统一见[设备 IO 单次分派](hardware/hardware.md#设备-io-单次分派)。

该入口保留生成器的输入先消费和同址输入输出语义。原生路径的编码只消费固定画像，使用系统 RTL 的显式长度 ACP 转换，普通 A/W 接口继续使用所属 Win32 转换，不把原生画像转换作为一般编码接口。

这些入口在真实 GUEST 帧借用所属 ABI 的 IO 参数和 IOSB，直接完成同一个设备 API 的处理；syscall 的必要参数适配在实际 ABI 调用点完成，所属 ABI 代码地址由所属静态 handler 定义项给出，不另设发布地址的函数声明。画像命中时填写固定结构与 IOSB 并同步返回，表外请求保留原 API 行为。

## 4 状态、所有权与期限

设备 handler 不保存跨调用状态：句柄、事件、文件与缓冲归 guest，本次只借用所属 ABI 的 IO 参数和 IOSB，不取得这些资源的所有权；输出写入本次调用帧，返回后不保留。命中画像的 IO 同步完成，不建立异步请求、事件、APC 或完成端口通知状态。

硬件生成器的输入与同址输入输出只在本次调用内消费，借用期见[设备 IO 单次分派](hardware/hardware.md#设备-io-单次分派)；原生路径的 ACP 转换只消费固定画像，转换结果由本次输出消费。

## 5 失败边界

表外请求按真实原型和原参数调用原 API：SetupAPI 交原 SetupAPI，设备 IO 交原 DeviceIoControl / NtDeviceIoControlFile 及其原系统完成流程。命中画像的 SetupAPI 入口以 BOOL 返回并按失败协议设置 LastError；命中画像的 IO 在当前 handler 写入 returned / OVERLAPPED 字段或 IO_STATUS_BLOCK，并按本接口转换 BOOL / NTSTATUS 与 LastError。调用时不持有项目锁，也不在 VEH 中执行。
