# 显示设备枚举

> 所属：[handler 共同边界](handler.md)。

## 1 用途

本模块提供显示设备枚举入口，只接管顶层显示适配器枚举：顶层枚举只返回一项[固定画像](hardware/hardware.md#固定画像直接应答)，后续索引均报告枚举结束；device 非 NULL 的监视器查询调用原 API。共享实现在 `src/backend/runtime/handler/display.c`，声明位于 `src/backend/runtime/runtime.h`，由本文件实际同原型 handler 直接处理，原目标取自所属静态 handler 定义项的 function->target。

handler 在 GUEST 真实调用帧中按实际绑定 ABI 执行，无项目锁、非 VEH；正常返回、异常和真实对象生命周期交 Windows，不建立通用 callback leave/post/abandon 协议。线程、栈、错误值与日志边界见 [dispatch](../api/call.md#同原型-hook-完成一次调用)。

## 2 类型与接口

完整实际原型见[同原型 API 入口与登记](#同原型-api-入口与登记)，各入口直接完成下述输出及原调用流程。

### 同原型 API 入口与登记

```c
/* display.c：真实同原型 handler，在 GUEST 中调用，无项目锁、非 VEH。
 * 原函数取自所属静态 handler 定义项 function 指向的导出函数项 target；定义项的 function 由 api 在模块装载匹配时回填、卸载时清除。
 * 同址导出及转发别名共用同一导出函数项的目标、handler 和签名；不同地址不因同名合并。
 * Windows 负责等待、异常和真实对象生命周期；syscall 入口仅解码门参数后调用同一 handler。 */
/* device为NULL时只返回index=0的固定适配器，按output->cb输出；子设备查询调用原API。 */
static BOOL WINAPI hook_user32_enum_display_devices_w(LPCWSTR device, DWORD index, PDISPLAY_DEVICEW output, DWORD flags);
static BOOL WINAPI hook_user32_enum_display_devices_a(LPCSTR device, DWORD index, PDISPLAY_DEVICEA output, DWORD flags);
```

本页各同原型入口由 `display.c` 以 [API_EXPORT 与 API_EXPORT_MODULE](../api/api.md#函数项与静态登记接口) 宏直接静态登记：`API_EXPORT_MODULE` 把 DLL 名、项数及本文件由 `API_EXPORT` 生成的 `api_export_define_t` 项放入当前 ABI 注册节；`name` 为导出函数名、`hook` 为对应 handler，生成器按当前 ABI 生成签名对象并在 `API_EXPORT` 中静态引用。装载时 api 按 DLL 名和导出函数名匹配并回填定义项的 `function` 指针，实际卸载时清除；不设运行期导出登记数组或项数。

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
