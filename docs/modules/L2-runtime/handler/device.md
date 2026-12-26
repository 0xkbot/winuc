# SetupAPI 与设备 IO

> 所属：[handler 共同边界](handler.md)。

## 1 用途

本模块提供 SetupAPI 与设备 IO 的通用入口。handler 按请求类、属性或控制码调用硬件数据生成器，固定画像范围内的应答见[固定画像直接应答](hardware/hardware.md#固定画像直接应答)，表外请求按真实原型调用原 API。Win32 入口由 `device.c` 登记并从所属 DLL 的具名普通项取得原目标。承载 ABI 和 PE32 内的 AMD64 实现从 `device_policy.h` 取得同一份 NT 入口和登记声明，各自生成本 ABI 的普通入口与指令入口。

命中画像的 IO 使用统一固定数据，按本次生成结果填写输出结构、字节数和状态，然后同步返回；不建立异步请求或通知流程。

## 2 类型与接口

完整实际原型见[同原型 API 入口与登记](#同原型-api-入口与登记)，各入口直接完成下述输出及原调用流程。

### 同原型 API 入口与登记

```c
/* device.c 文件私有入口。 */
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
static inline __typeof__(&NtDeviceIoControlFile) hook_ntdll_nt_device_io_control_file_original(void);
```

### 普通 DLL 登记的具名索引

同一 DLL 的表项通过对应的枚举指定。保留原调用的入口从该 DLL 的具名表项取得实际地址。

```c
enum {
    SETUP_DEVICE_REGISTRY_PROPERTY_W,
    SETUP_DEVICE_INSTANCE_ID_W,
    SETUP_DEVICE_REGISTRY_PROPERTY_A,
    SETUP_DEVICE_INSTANCE_ID_A,
    SETUP_DEVICE_PROPERTY_W,
    SETUP_DEVICE_EXPORT_COUNT,
};

enum {
    DEVICE_IO_CONTROL,
    DEVICE_EXPORT_COUNT,
};
```

### 系统调用的本地 ABI 入口

下列入口由[编译期入口模板](api_exports.md#handler-指令-abi-入口模板)展开，只由本次原指令的 GUEST 现场进入，不供普通 C 调用；形参类型与其实际调用的同原型主体一致。原参数从实际指令 ABI 读取，登记引用该入口，业务仍由上列唯一 handler 完成。共同帧与展开契约见[handler 自身的指令 ABI 帧](handler.md#handler-自身的指令-abi-帧)。

```c
static __attribute__((used, naked)) NTSTATUS NTAPI hook_ntdll_nt_device_io_control_file_instruction(
    HANDLE file, HANDLE event, PIO_APC_ROUTINE apc, PVOID context, PIO_STATUS_BLOCK status,
    ULONG control, PVOID input, ULONG input_length, PVOID output, ULONG output_length);
```

两个实现单元包含 `device_policy.h` 并展开下列登记。x86 使用 10 个机器字，AMD64 使用 6 个栈参数槽。

```c
#define DEVICE_NT_HANDLERS(X) \
    X(DEVICE_IO_CONTROL_FILE, NtDeviceIoControlFile, hook_ntdll_nt_device_io_control_file, \
        (HANDLE file, HANDLE event, PIO_APC_ROUTINE apc, PVOID context, \
         PIO_STATUS_BLOCK status, ULONG control, PVOID input, ULONG input_length, \
         PVOID output, ULONG output_length), 10, 6)
API_NT_HANDLERS(DEVICE_NT_HANDLERS);
```

登记同时生成普通入口的原目标访问函数。共同规则见[静态登记宏](api_exports.md#静态登记宏)及[handler 调用链](handler.md#功能链路图)。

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
    IO["hook_kernel32_device_io_control<br/>hook_ntdll_nt_device_io_control_file"] --> DISPATCH["hardware_device_output<br/>按 control、input、input_length、capacity 生成输出"]
    DISPATCH --> HANDLED{"是否处理该 IO？"}
    HANDLED -->|否| NATIVE["原 DeviceIoControl / NtDeviceIoControlFile<br/>原参数及原系统完成流程"]
    HANDLED -->|是| RESULT["当前 handler 写 returned / OVERLAPPED 字段<br/>或 IO_STATUS_BLOCK<br/>按本接口转换 BOOL / NTSTATUS 与 LastError"]
    OUTPUT --> RETURN["返回原真实调用方"]
    RESULT --> RETURN
    ORIGINAL --> RETURN
    NATIVE --> RETURN
```

每个实际 ABI 的普通入口与指令入口共用同一个 NT API handler 和同一套 IO 干预策略。

### 设备的原生 x64 后端入口

PE32 的 AMD64 NT 入口和独立 PE32+ 后端均在原 AMD64 帧执行 `NtDeviceIoControlFile` 干预，消费硬件生成器的结果，按原生 ABI 写实际输出和 `IO_STATUS_BLOCK`，并在同一帧完成干预日志。表外请求以准确原型和原参数调用实际 x64 ntdll 入口。

承载入口和 PE32 AMD64 入口由 `device_policy.h` 共用 NT 的生成、原调用和 IOSB 交付实现。Win32 两个 DLL 的入口保留实际原目标，共用句柄参数转交、`OVERLAPPED` 与 `LastError` 输出处理。

硬件生成器的原型、输入输出借用期和部分交付规则统一见[设备 IO 单次分派](hardware/hardware.md#设备-io-单次分派)。

生成器在 `hardware_device.c` 中按实际 ABI 编译，读取同一进程期只读画像。该入口保留生成器的输入先消费和同址输入输出语义。原生路径的编码只消费固定画像，使用系统 RTL 的显式长度 ACP 转换，普通 A/W 接口继续使用所属 Win32 转换，不把原生画像转换作为一般编码接口。

NT 主体在真实 GUEST 帧借用所属 ABI 的 IO 参数和 IOSB。画像命中时填写固定结构与 IOSB 并同步返回，表外请求经具名普通项取得原入口。

## 5 失败边界

表外请求按真实原型和原参数调用原 API：SetupAPI 交原 SetupAPI，设备 IO 交原 DeviceIoControl / NtDeviceIoControlFile 及其原系统完成流程。命中画像的 SetupAPI 入口以 BOOL 返回并按失败协议设置 LastError；命中画像的 IO 在当前 handler 写入 returned / OVERLAPPED 字段或 IO_STATUS_BLOCK，并按本接口转换 BOOL / NTSTATUS 与 LastError。
