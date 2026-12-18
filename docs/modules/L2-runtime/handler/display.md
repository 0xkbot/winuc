# 显示设备枚举

> 所属：[handler 共同边界](../runtime.md)。

## 同原型 API 入口与登记

```c
/* display.c：真实同原型 handler，在 GUEST 中调用，无项目锁、非 VEH。
 * 原函数取自 display_exports[对应项].binding->target；binding 是 api 填写/卸载清除的指针。
 * 同址导出及转发别名使用同一绑定、handler 和签名；不同地址不因同名合并。
 * Windows 负责等待、异常和真实对象生命周期；syscall 入口仅解码门参数后调用同一 handler。 */
/* device为NULL时只返回index=0的固定适配器，按output->cb输出；子设备查询调用原API。 */
static BOOL WINAPI hook_user32_enum_display_devices_w(LPCWSTR device, DWORD index, PDISPLAY_DEVICEW output, DWORD flags);
static BOOL WINAPI hook_user32_enum_display_devices_a(LPCSTR device, DWORD index, PDISPLAY_DEVICEA output, DWORD flags);
```

```c
/* display.c 定义，api_exports_init 直接交 api_register_handlers。
 * module/name/hook/syscall_hook 是登记说明；api 回填 binding，别名项可引用同一绑定。
 * 项数用该定义的 sizeof 推导。 */
extern api_export_t display_exports[];
extern const uint64_t display_export_count;
```

## 显示函数控制流交接图

本模块只接管顶层显示适配器枚举，在原调用帧中输出固定 GPU 信息。

```mermaid
flowchart TD
    ENTRY["GUEST：hook_user32_enum_display_devices_w / a"] --> DEVICE{"device 是否非 NULL？"}
    DEVICE -->|是| ORIGINAL["原 EnumDisplayDevicesW / A<br/>返回真实子设备枚举结果"]
    DEVICE -->|否| INDEX{"index 是否为 0？"}
    INDEX -->|否| END["FALSE：固定顶层枚举结束"]
    INDEX -->|是| BUILD["本次 DISPLAY_DEVICE 局部输出<br/>g_hardware_profile.gpu；hardware_gpu_id<br/>A 入口按 ACP 转换"]
    BUILD --> OUTPUT["按调用方 cb 复制输出<br/>call_log_result → TRUE"]
```

没有跨调用显示枚举游标；后续调用的 index 仍由调用方提供，系统窗口与显示对象不由本模块接管。

## 显示职责

本模块提供显示设备枚举入口。顶层枚举只返回一项[固定画像](hardware/hardware.md#画像入口)，后续索引均报告枚举结束；device 非 NULL 的监视器查询调用原 API。

共享实现在 `display.c`，声明位于 `runtime.h`，由本文件实际同原型 handler 直接处理，原目标取自其静态登记项的 binding。线程、栈、错误值与日志边界见 [dispatch](../api/call.md#同原型-hook-完成一次调用)。

## 显示接口

完整实际原型见[同原型 API 入口与登记](#同原型-api-入口与登记)，各入口直接完成下述输出及原调用流程。

