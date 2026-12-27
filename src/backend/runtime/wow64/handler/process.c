#include "backend/runtime/api/api.h"
#include "sigdb_exports.h"

/**
 * @brief 以 AMD64 原型编译共享 NT 处理体和对应的 syscall 入口。
 * NtQueryInformationProcess 的指令入口交付目标进程句柄、进程信息类、输出缓冲及长度，其零参数原入口访问器借用实际 AMD64 ntdll 导出。
 */
#include "backend/runtime/handler/process_policy.h"
