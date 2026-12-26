#include "backend/runtime/api/api.h"
#include "sigdb_exports.h"

/**
 * @brief 以 AMD64 原型编译共享 NT 处理体和对应的 syscall 入口。
 * NtQueryVolumeInformationFile 的指令入口交付卷文件句柄、IOSB、输出缓冲及卷信息类，其零参数原入口访问器借用实际 AMD64 ntdll 导出。
 */
#include "backend/runtime/handler/volume_policy.h"
