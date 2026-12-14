/* 线程创建与 Get/Set 同原型 HOOK。契约见 docs/handlers/thread.md。
 * 调用方为 api.c：本承载线程、样本环境与栈、Unicorn 已停、无项目锁、非 VEH。
 * 直接读写目标实际绑定 Uc 的虚拟 CPU；调用顺序、暂停及生命周期由样本负责。
 * CONTEXT 转换只在本次调用栈有效；无目标绑定时调用原 Windows 入口。
 * 实际 guest 访存失败沿 NT/Win32 接口返回，不建立挂起校验或待应用状态。 */
#ifndef UC_WIN_THREAD_H
#define UC_WIN_THREAD_H

#include "backend/dispatch/api.h"

struct _PS_ATTRIBUTE_LIST;
typedef NTSTATUS (NTAPI *thread_start_t)(PVOID parameter);

HANDLE thread_create(const api_binding_t *b, LPSECURITY_ATTRIBUTES security, SIZE_T stack_size,
    LPTHREAD_START_ROUTINE start, LPVOID parameter, DWORD flags, LPDWORD id);
HANDLE thread_create_remote(const api_binding_t *b, HANDLE process, LPSECURITY_ATTRIBUTES security,
    SIZE_T stack_size, LPTHREAD_START_ROUTINE start, LPVOID parameter, DWORD flags, LPDWORD id);
HANDLE thread_create_remote_ex(const api_binding_t *b, HANDLE process, LPSECURITY_ATTRIBUTES security,
    SIZE_T stack_size, LPTHREAD_START_ROUTINE start, LPVOID parameter, DWORD flags,
    LPPROC_THREAD_ATTRIBUTE_LIST attributes, LPDWORD id);
NTSTATUS thread_nt_create_ex(const api_binding_t *b, PHANDLE handle, ACCESS_MASK access,
    POBJECT_ATTRIBUTES object_attributes, HANDLE process, thread_start_t start, PVOID parameter,
    ULONG flags, SIZE_T zero_bits, SIZE_T commit, SIZE_T reserve, struct _PS_ATTRIBUTE_LIST *attributes);
uintptr_t thread_begin_ex(const api_binding_t *b, void *security, unsigned stack_size,
    unsigned (__stdcall *start)(void *), void *parameter, unsigned flags, unsigned *id);

BOOL thread_get_thread_context(const api_binding_t *b, HANDLE thread, CONTEXT *context);
BOOL thread_set_thread_context(const api_binding_t *b, HANDLE thread, const CONTEXT *context);
NTSTATUS thread_nt_get_context_thread(const api_binding_t *b, HANDLE thread, CONTEXT *context);
NTSTATUS thread_nt_set_context_thread(const api_binding_t *b, HANDLE thread, CONTEXT *context);

/* Native AMD64 frames call these through context_native_call32; borrowed internal
 * packet addresses last only until the synchronous call returns. No project locks/VEH. */
/* GPR/segments/FX layout is runtime_cpu_state_t, followed by six virtual debug registers. */
void thread_native_cpu_read(uint64_t handle, uint64_t packet);
void thread_native_cpu_write(uint64_t handle, uint64_t packet, uint32_t flags);

#endif
