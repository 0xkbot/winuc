#ifndef WINUC_LOADER_H
#define WINUC_LOADER_H
#include "backend/runtime/runtime.h"
typedef enum uc_win_image_kind {
    UC_WIN_IMAGE_NONE,
    UC_WIN_IMAGE_PE_EXE,
    UC_WIN_IMAGE_PE_DLL,
    UC_WIN_IMAGE_RAW,
} uc_win_image_kind_t;
/* 当前线程 HOST、无项目锁、非 VEH；成功才交付 info，构造不执行样本。
 * 资源取得/装载失败由原 uc_close 回收已取得实例。 */
uc_err loader_init(uc_engine * uc, const wchar_t * path, uint64_t base, uc_win_info * info);
/* 同线程 HOST；初始化及目标沿同一 GUEST 帧，停止保留现场及栈。
 * arguments 只借用本次入场；completed 表示实际完成，非函数返回值。 */
uc_err loader_run(uc_engine * uc, uint64_t entry, const uint64_t * arguments,
    uint64_t count, bool init, uint64_t until, uint64_t timeout, int * completed);
/* HOST、无项目锁、非 VEH；恢复本 Uc 的主模块身份后释放实例自有资源。
 * 调用方维持 Windows 在途调用及其它线程的资源使用期限。 */
uc_err loader_close(uc_engine * uc);
/* HOST 装载帧，可以等待文件 IO 和依赖初始化；成功才填写 info。
 * raw 分配归 owner；成功 PE 引用保留进程期，失败返回 UC_ERR_MAP。 */
uc_err loader_image_init(uc_engine * owner, const wchar_t * path,
    uint64_t base, uc_win_info * info);
/* HOST、无项目锁、非 VEH；仅消费 owner 的 PEB 身份恢复责任，不等待线程。 */
void loader_image_detach(uc_engine * owner);
#endif
