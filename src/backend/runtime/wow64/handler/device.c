/**
 * @brief 以 AMD64 原型编译共享 NT 处理体和对应的 syscall 入口。
 * NtDeviceIoControlFile 的指令入口交付设备句柄、可选完成事件与 APC、IOSB、控制码、输入及输出缓冲，其零参数原入口访问器借用实际 AMD64 ntdll 导出。
 */
#include "backend/runtime/handler/device_policy.h"
