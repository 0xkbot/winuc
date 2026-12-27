#ifndef WINUC_LOADER_H
#define WINUC_LOADER_H
#include <stdbool.h>
#include <unicorn/unicorn.h>

/**
 * @brief 构造 Windows 接管实例，按需装载样本供后续执行。
 * @details 在 uc_open 后、首次 CPU 操作前由当前线程 HOST 调用，无项目锁、非 VEH。
 * 失败后由原 uc_close 回收已取得的实例资源。
 * @param uc 要接入后端的 Unicorn 实例。
 * @param path 样本路径，NULL 时仅建立实例。
 * @param base 首选装载 VA，零沿默认分配。
 * @param[out] info 成功时接收装载信息。
 * @param modules 借用的待监控 DLL 名或绝对路径数组，在装载目标前复制。
 * @param module_count modules 中的模块名个数。
 * @return UC_ERR_OK 或初始化、装载返回的 uc_err。
 */
uc_err loader_init(uc_engine * uc, const wchar_t * path, uint64_t base, uc_win_info * info,
    const wchar_t *const *modules, size_t module_count);
/**
 * @brief 从 HOST 启动同一 GUEST 帧中的映像初始化和目标调用，正常完成后等待受管线程。
 * @details 停止时保留现场和栈，供后续 emu_start 继续。
 * @param uc 持有映像和 GUEST 逻辑 CPU 的实例。
 * @param entry 相对实际映像基址的入口 RVA，零选择默认入口，DLL 在 init 为 true 时仅初始化。
 * @param arguments 本次入场借用的 64 位实参槽，NULL 选择默认实参。
 * @param count 实参槽个数，非 NULL 数组配合零表示显式无参。
 * @param init 是否先执行初始 TLS 通知和 DLL 初始化。
 * @param until 请求目标的停止 VA，零不限地址。
 * @param timeout 目标与正常完成后等待所共用的微秒预算，零不限时。
 * @param[out] completed 目标或初始化以及线程等待均完成时置为 1。
 * @return 本次 RUN 的 uc_err，停止及等待状态见 completed 和原 UC 状态。
 */
uc_err loader_run(uc_engine * uc, uint64_t entry, const uint64_t * arguments,
    size_t count, bool init, uint64_t until, uint64_t timeout, int * completed);
/**
 * @brief 恢复主模块身份并释放实例自有资源。
 * @details HOST 调用，无项目锁、非 VEH。调用方维持在途 Windows 调用及其它线程的资源使用期限。
 * @param uc 正在关闭的实例。
 */
void loader_close(uc_engine * uc);

#endif
