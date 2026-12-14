/* 初始化装载与真实 Windows TLS 通知。 */
#ifndef UC_WIN_LOADER_H
#define UC_WIN_LOADER_H
#include "backend/common.h"
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunused-function"
#include <unicorn/unicorn.h>
#pragma clang diagnostic pop
/* 初始化调用方；base 为首选请求，实际失败后交原文件让 Windows 选址。
 * info 返回实际地址；装载、导入、TLS 数据登记，不执行入口和初始通知。 */
uc_err loader_image_init(const wchar_t *path, uint64_t base, uc_win_info *info);
/* 初始化实例关闭时恢复借用的主模块身份；映像引用保留至进程结束。 */
void loader_image_detach(void);
HMODULE loader_module(void);
const wchar_t *loader_path(void);
#endif
