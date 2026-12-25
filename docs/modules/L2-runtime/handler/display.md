# 显示设备枚举

> 所属：[handler 共同边界](handler.md)。

## 1 用途

本模块提供显示设备枚举入口，只接管顶层显示适配器枚举：顶层枚举只返回一项[固定画像](hardware/hardware.md#固定画像直接应答)，后续索引均报告枚举结束；device 非 NULL 的监视器查询调用原 API。共享实现在 `src/backend/runtime/handler/display.c`，同原型入口和私有类型由本文件持有，登记宏与函数项使用 `api/api.h`，硬件数据接口使用 `hardware/hardware.h`，由本文件实际同原型 handler 直接处理，原目标取自所属静态 handler 定义项的 function->target。

## 2 类型与接口

完整实际原型见[同原型 API 入口与登记](#同原型-api-入口与登记)，各入口直接完成下述输出及原调用流程。

### 同原型 API 入口与登记

```c
/* display.c 文件私有入口。 */
/* device为NULL时只返回index=0的固定适配器，按output->cb输出；子设备查询调用原API。 */
static BOOL WINAPI hook_user32_enum_display_devices_w(LPCWSTR device, DWORD index, PDISPLAY_DEVICEW output, DWORD flags);
static BOOL WINAPI hook_user32_enum_display_devices_a(LPCSTR device, DWORD index, PDISPLAY_DEVICEA output, DWORD flags);
```

登记和原目标读取使用同一个具名槽。 [静态登记接口](../api.md#函数项与静态登记接口)

```c
enum {
    DISPLAY_ENUM_DEVICES_W,
    DISPLAY_ENUM_DEVICES_A,
    DISPLAY_USER32_EXPORT_COUNT,
};
static api_export_define_t user32_exports[DISPLAY_USER32_EXPORT_COUNT];
```

## 3 执行流程

本模块只接管顶层显示适配器枚举，在原调用帧中输出固定 GPU 信息。

### 显示函数控制流交接图

```mermaid
flowchart TD
    ENTRY["GUEST：hook_user32_enum_display_devices_w / a"] --> DEVICE{"device 是否非 NULL？"}
    DEVICE -->|是| ORIGINAL["原 EnumDisplayDevicesW / A<br/>返回真实子设备枚举结果"]
    DEVICE -->|否| INDEX{"index 是否为 0？"}
    INDEX -->|否| END["FALSE：固定顶层枚举结束"]
    INDEX -->|是| BUILD["本次 DISPLAY_DEVICE 局部输出<br/>g_hardware_profile.gpu；hardware_gpu_id<br/>A 入口按 ACP 转换"]
    BUILD --> OUTPUT["按调用方 cb 复制输出<br/>返回 TRUE"]
```

没有跨调用显示枚举游标；后续调用的 index 仍由调用方提供，系统窗口与显示对象不由本模块接管。

## 4 状态、所有权与期限

显示 handler 不保存跨调用状态：没有跨调用显示枚举游标，后续调用的 index 仍由调用方提供。`DISPLAY_DEVICE` 局部输出与 A 入口的 ACP 转换只属于本次调用，按调用方 cb 复制到调用方缓冲；系统窗口与显示对象不由本模块接管，输出缓冲归调用方，本次只借用。

## 5 失败边界

device 非 NULL 的监视器查询按原参数调用原 EnumDisplayDevicesW / A，返回真实子设备枚举结果；device 为 NULL 且 index 不为 0 时返回 FALSE，表示固定顶层枚举结束。顶层 index 为 0 时按调用方 cb 复制本次局部输出并记录结果。系统窗口与显示对象交 Windows 管理。
