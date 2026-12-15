# device

device 的 NT 策略由本模块源码分别编译为承载 ABI 与 PE32 内 AMD64 ABI；策略判定、输出生成和日志使用同一函数体。系统参数及 Windows 输出布局由本次编译 ABI 确定，声明用 UC_ABI 标记内部链接名，不在每个函数检查 CS。原生直接入口只将所属静态 api_binding_t 交给同源策略，不保存 target_address 引用表或另设 native_policy 枚举。

```c
/* HOST32 初始化阶段登记本模块的原生 NT 入口；模板和 target 存储由本模块唯一持有。 */
void device_register_native(void);
```

本模块提供 SetupAPI 与设备 IO 的通用入口。handler 按请求类、属性或控制码调用[硬件数据生成器](hardware.md#画像入口)；表外请求按真实原型调用原 API。命中画像的 IO 在本次调用内直接完成，不产生新的 APC、事件或 IOCP 通知状态。

共享实现在 `device.c`，声明位于 `device.h`，由 api.c 的同原型入口调用。线程、栈、错误值与日志边界见 [dispatch](../dispatch.md#同原型-hook-完成一次调用)。

```c
typedef VOID (NTAPI *device_io_apc_t)(PVOID context, PIO_STATUS_BLOCK status, ULONG reserved);
```

```c
BOOL device_setup_di_get_device_registry_property_w(const api_binding_t *b, HDEVINFO devices, PSP_DEVINFO_DATA device,
                                                      DWORD property, PDWORD type, PBYTE output, DWORD length,
                                                      PDWORD returned);
BOOL device_setup_di_get_device_registry_property_a(const api_binding_t *b, HDEVINFO devices, PSP_DEVINFO_DATA device,
                                                      DWORD property, PDWORD type, PBYTE output, DWORD length,
                                                      PDWORD returned);
BOOL device_setup_di_get_device_property_w(const api_binding_t *b, HDEVINFO devices, PSP_DEVINFO_DATA device,
                                             const DEVPROPKEY *property, DEVPROPTYPE *type, PBYTE output, DWORD length,
                                             PDWORD returned, DWORD flags);
BOOL device_setup_di_get_device_instance_id_w(const api_binding_t *b, HDEVINFO devices, PSP_DEVINFO_DATA device,
                                                PWSTR output, DWORD length, PDWORD returned);
BOOL device_setup_di_get_device_instance_id_a(const api_binding_t *b, HDEVINFO devices, PSP_DEVINFO_DATA device,
                                                PSTR output, DWORD length, PDWORD returned);
BOOL device_io_control(const api_binding_t *b, HANDLE file, DWORD control, PVOID input, DWORD input_length,
                                PVOID output, DWORD output_length, LPDWORD returned, LPOVERLAPPED overlapped);
NTSTATUS device_nt_io_control_file(const api_binding_t *b, HANDLE file, HANDLE event, device_io_apc_t apc,
                                            PVOID context, PIO_STATUS_BLOCK status, ULONG control, PVOID input,
                                            ULONG input_length, PVOID output, ULONG output_length);
```

## WoW64 原生入口

WoW64 native64 NtDeviceIoControlFile 在原 AMD64 帧直接调用同源编译的硬件生成器，写实际输出和原生 IO_STATUS_BLOCK，并在同一帧完成干预日志。表外请求按准确原型和原参数调用 Windows，不再借用 C32 生成包或执行辅助跨位调用。

```c
/* AMD64 ABI；与 hardware_device_output 共用生成、长度和部分输出算法。
 * 输出及临时结果归当前实际帧，无项目锁、非 VEH，不保留借用。 */
bool hardware_device_output(ULONG control, const void *input, void *output,
    ULONG capacity, NTSTATUS *status, ULONG_PTR *bytes) UC_ABI(hardware_device_output);
```

该入口保留生成器的输入先消费和同址输入输出语义。原生路径的编码只消费固定画像，使用系统 RTL 的显式长度 ACP 转换，调用前后保护 TEB32/TEB64 的错误值；普通 A/W 接口继续使用所属 Win32 转换，不把原生画像转换作为一般编码接口。
