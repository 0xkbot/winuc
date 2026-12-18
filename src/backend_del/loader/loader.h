/* 初始化装载与真实 Windows TLS 通知。 */
#ifndef UC_WIN_LOADER_H
#define UC_WIN_LOADER_H
#include "backend/common/common.h"
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunused-function"
#include <unicorn/unicorn.h>
#pragma clang diagnostic pop
struct runtime_instance;
/* 初始化调用方、无锁/非 VEH；Windows 解析后的完整路径用于打开、装载与 PE 路径保存。
 * MZ 交原 PE 流程，其余文件写入 owner 的可执行 guest 分配。
 * 成功写 info 与 pe；raw 分配只归 memory owner，PE 映像引用保留进程期。
 * 文件句柄由本调用关闭；实际 IO/装载/分配失败返回 UC_ERR_MAP，不执行入口和初始通知。 */
uc_err loader_image_init(struct runtime_instance *owner, const wchar_t *path, uint64_t base,
                         uc_win_info *info, bool *pe);
/* 初始化实例关闭时恢复借用的主模块身份；映像引用保留至进程结束。 */
void loader_image_detach(void);
/* Main EXE registration fact, borrowed through image lifetime; zero for DLL/raw/no TLS.
 * Current HOST, no lock/API/allocation; Windows writes the index at this address. */
gaddr_t loader_tls_index_address(void);
HMODULE loader_module(void);
/* 借用原样本文件的完整 Win32 路径，存活期随 PE 映像；不返回指定基址副本路径。 */
const wchar_t *loader_path(void);
#endif
