/* Get/Set 同原型 HOOK。契约见 docs/handlers/thread/thread.md#线程控制。
 * 调用方为 api.c：本承载线程、样本环境与栈、Unicorn 已停、无项目锁、非 VEH。
 * 直接读写目标实际绑定 Uc 的虚拟 CPU；调用顺序、暂停及生命周期由样本负责。
 * CONTEXT 转换只在本次调用栈有效；无目标绑定时调用原 Windows 入口。
 * 实际 guest 访存失败沿 NT/Win32 接口返回，不建立挂起校验或待应用状态。 */
#ifndef UC_WIN_THREAD_H
#define UC_WIN_THREAD_H

#include "backend/dispatch/api.h"

BOOL thread_get_thread_context(const api_binding_t *b, HANDLE thread, CONTEXT *context);
BOOL thread_set_thread_context(const api_binding_t *b, HANDLE thread, const CONTEXT *context);
NTSTATUS thread_nt_get_context_thread(const api_binding_t *b, HANDLE thread, CONTEXT *context) UC_ABI(thread_nt_get_context_thread);
NTSTATUS thread_nt_set_context_thread(const api_binding_t *b, HANDLE thread, CONTEXT *context) UC_ABI(thread_nt_set_context_thread);

#if !defined(_WIN64)
void thread_register_native(void);
#endif

#endif
