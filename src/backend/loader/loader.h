#ifndef WINUC_LOADER_H
#define WINUC_LOADER_H
#include <stdbool.h>
#include <windows.h>
#include <unicorn/unicorn.h>
/* 当前线程 HOST、无项目锁、非 VEH；成功才交付 info，目标入口由后续执行调用。
 * 资源取得/装载失败由原 uc_close 回收已取得实例。 */
uc_err loader_init(uc_engine * uc, const wchar_t * path, uint64_t base, uc_win_info * info,
    const wchar_t *const *modules, size_t module_count);
/* 同线程 HOST；初始化及目标沿同一 GUEST 帧，停止保留现场及栈。
 * arguments 只借用本次入场；timeout 为目标与正常完成后等待共用的微秒预算，零不限时。
 * completed 表示目标或初始化及线程等待均已完成。 */
uc_err loader_run(uc_engine * uc, uint64_t entry, const uint64_t * arguments,
    size_t count, bool init, uint64_t until, uint64_t timeout, int * completed);
/* HOST、无项目锁、非 VEH；恢复本 Uc 的主模块身份后释放实例自有资源。
 * 调用方维持 Windows 在途调用及其它线程的资源使用期限。 */
void loader_close(uc_engine * uc);
/* HOST 装载帧，可以等待文件 IO 和依赖初始化；成功才填写 info。
 * raw 分配归 owner；成功 PE 引用保留进程期，失败返回 UC_ERR_MAP。 */
uc_err loader_image_init(uc_engine * owner, const wchar_t * path,
    uint64_t base, uc_win_info * info, bool monitor_imports);
/* HOST、无项目锁、非 VEH；仅消费 owner 的 PEB 身份恢复责任，不等待线程。 */
void loader_image_detach(uc_engine * owner);
/* 当前 GUEST 帧，按本构建 ABI 遍历映像当前的 TLS callback 数组。 */
void loader_image_tls_notify(uintptr_t base, DWORD reason, PVOID reserved);

/* 构造的当前 HOST 调用；以实际 ABI 运行绑定或返还依赖引用的 GUEST 调用帧。
 * arguments 借用至实际返回，成功时交付整数返回值，不等待工作线程。 */
uc_err loader_call_guest(uc_engine *uc, uintptr_t target, const uint64_t *arguments,
    size_t count, uintptr_t *result);

/* GUEST 普通 ABI 调用；参数借用到真实返回，Windows 管理 callback 与展开。
 * capture 为清零的本 ABI CONTEXT；floating 为清零、64 字节对齐的 832 字节缓冲。
 * avx 只含启用的 XSTATE_MASK_AVX 位；正常返回后交付实际返回现场。
 * capture 为 NULL 时只交付整数结果。 */
uintptr_t loader_invoke(uintptr_t target, const uintptr_t *arguments, size_t count,
    CONTEXT *capture, void *floating, uint32_t avx);
#endif
