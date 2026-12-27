#ifndef WINUC_WOW64_THREAD_H
#define WINUC_WOW64_THREAD_H
#include "backend/runtime/context/state.h"

/**
 * @brief 通过 PE32 线程所有者完成已暂停目标的 GUEST 现场安装。
 * @param thread 原系统 Suspend 已成功的目标线程句柄。
 */
void wow64_call_x86_thread_suspend(HANDLE thread);
/**
 * @brief 通过 PE32 线程所有者在系统 Resume 前恢复该目标的 HOST 现场。
 * @param thread 当前已暂停的目标线程句柄。
 */
void wow64_call_x86_thread_resume(HANDLE thread);
/**
 * @brief 通过 PE32 身份链定位目标线程的唯一 Uc。
 * @param thread 目标真实线程句柄。
 * @return 借用的 Uc，目标未关联 Uc 时为空。
 */
void *wow64_call_x86_thread_uc(HANDLE thread);
/**
 * @brief 经 PE32 Uc 导出目标 GUEST CPU 及调试寄存器。
 * @param uc 借用的目标线程 Uc。
 * @param cpu 接收 GUEST CPU 现场。
 * @param debug 可选，依次接收 DR0、DR1、DR2、DR3、DR6、DR7。
 */
void wow64_call_x86_thread_cpu_get(void *uc, runtime_cpu_state_t *cpu, uint64_t *debug);
/**
 * @brief 经 PE32 Uc 提交目标 GUEST CPU 现场及调试寄存器。
 * @param uc 借用的目标线程 Uc。
 * @param cpu 用于更新 GUEST 的 CPU 现场。
 * @param debug 可选，依次提供 DR0、DR1、DR2、DR3、DR6、DR7。
 */
void wow64_call_x86_thread_cpu_set(void *uc, const runtime_cpu_state_t *cpu, const uint64_t *debug);

#endif
