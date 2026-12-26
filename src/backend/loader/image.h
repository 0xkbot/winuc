#ifndef WINUC_LOADER_IMAGE_H
#define WINUC_LOADER_IMAGE_H
#include "backend/common/common.h"
#include <unicorn/unicorn.h>

/**
 * @brief 在 HOST 装载帧中装载 PE 映像或原始二进制。
 * @details 文件 IO 和依赖初始化可阻塞，原始二进制的分配归 owner，PE 引用保留进程期。
 * @param owner 接受装载结果、持有实例资源的 Unicorn 实例。
 * @param path 样本文件路径。
 * @param base 首选装载 VA，零沿默认分配。
 * @param[out] info 成功时接收实际基址、入口和 TLS callback 信息。
 * @param monitor_imports 是否经 GUEST 调用帧监控导入依赖的取得和返还。
 * @return UC_ERR_OK 或装载返回的 uc_err，文件 IO 和映像装载失败返回 UC_ERR_MAP。
 */
uc_err loader_image_init(uc_engine * owner, const wchar_t * path,
    uint64_t base, uc_win_info * info, bool monitor_imports);
/**
 * @brief 在 HOST 归还实例取得的 PEB 主模块身份恢复责任。
 * @details 无项目锁、非 VEH，此接口不等待线程。
 * @param owner 持有原 PEB 主模块地址及其槽位的实例。
 */
void loader_image_detach(uc_engine * owner);
/**
 * @brief 在当前 GUEST 帧按本构建 ABI 调用映像现有的 TLS callback。
 * @param base 样本实际基址，也是回调接收的模块地址。
 * @param reason DLL_PROCESS_ATTACH 等 Windows 通知原因。
 * @param reserved 随该通知原样交付给回调的保留参数。
 */
void loader_image_tls_notify(uintptr_t base, DWORD reason, PVOID reserved);

/**
 * @brief 从构造的 HOST 帧进入 GUEST，按实际 ABI 调用依赖绑定或引用归还入口。
 * @details 该次调用不等待工作线程。
 * @param uc 执行本次 GUEST 调用的实例。
 * @param target 依赖操作的实际入口 VA。
 * @param arguments 借用至实际返回的 64 位实参槽。
 * @param count arguments 中的实参槽个数。
 * @param[out] result 成功时接收实际 ABI 的整数返回槽。
 * @return 执行或读取返回槽的 uc_err。
 */
uc_err loader_call_guest(uc_engine *uc, uintptr_t target, const uint64_t *arguments,
    size_t count, uintptr_t *result);

#endif
