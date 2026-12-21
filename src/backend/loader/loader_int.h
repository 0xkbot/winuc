#ifndef WINUC_LOADER_INT_H
#define WINUC_LOADER_INT_H
#include "loader.h"
/* GUEST 普通 ABI 调用；参数借用到真实返回，Windows 管理 callback 与展开。 */
uintptr_t loader_invoke(uintptr_t target, const uintptr_t * arguments, size_t count);
/* 当前公开控制为 RUN 时，目标调用前安装限制，实际返回以 0/0 结束限制及原计时线程。
 * 后续 emu_start 使用其自身控制参数；原 UC 收尾处理公开停止时的计时线程。 */
void uc_win_run_target(uc_engine * uc, uint64_t until, uint64_t timeout);
#endif
