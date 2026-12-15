# display：显示设备枚举

## 职责

本模块提供显示设备枚举入口。顶层枚举只返回一项[固定画像](hardware/outputs.md#画像入口)，后续索引均报告枚举结束；device 非 NULL 的监视器查询调用原 API。

共享实现在 `display.c`，声明位于 `display.h`，由 api.c 的同原型入口调用。线程、栈、错误值与日志边界见 [dispatch](../dispatch.md#同原型-hook-完成一次调用)。

## 接口

```c
BOOL display_enum_display_devices_w(const api_binding_t *b, LPCWSTR device, DWORD index, PDISPLAY_DEVICEW output,
                                     DWORD flags);
BOOL display_enum_display_devices_a(const api_binding_t *b, LPCSTR device, DWORD index, PDISPLAY_DEVICEA output,
                                     DWORD flags);
```
