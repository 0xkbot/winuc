#include "backend/runtime/api/api.h"
#include "sigdb_exports.h"

/**
 * @brief 以 AMD64 原型编译共享 NT 处理体和对应的 syscall 入口。
 * NtDelayExecution 的指令入口交付是否允许可警告等待及延时间隔，其零参数原入口访问器借用实际 AMD64 ntdll 导出。
 * NtQuerySystemTime 的指令入口交付系统墙钟输出指针，其零参数原入口访问器借用实际 AMD64 ntdll 导出。
 * NtQueryPerformanceCounter 的指令入口交付计数器及可选频率输出指针，其零参数原入口访问器借用实际 AMD64 ntdll 导出。
 */
#include "backend/runtime/handler/time_policy.h"
