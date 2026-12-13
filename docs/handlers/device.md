# device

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
