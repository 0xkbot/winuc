#include "qemu/osdep.h"
#include "uc_priv.h"
#include "thread_api.h"
#include "backend/common/trace.h"
#include "backend/runtime/api/registration.h"
#include "backend/runtime/context/context.h"
#include "backend/runtime/context/state.h"
#include "backend/runtime/thread.h"
#if defined(_WIN64)
#include "thread_context_amd64.h"
#endif
#include "sigdb_exports.h"

NTSYSAPI NTSTATUS NTAPI RtlCopyContext(PCONTEXT destination, ULONG flags, PCONTEXT source);
enum { THREAD_INDEX_SUSPEND, THREAD_INDEX_RESUME, THREAD_INDEX_GET, THREAD_INDEX_SET, THREAD_INDEX_COUNT };
enum { THREAD_ADD_VEH, THREAD_NTDLL_ORDINARY_COUNT };
static api_export_define_t kernel32_exports[THREAD_INDEX_COUNT], kernelbase_exports[THREAD_INDEX_COUNT];
static api_export_define_t ntdll_exports[THREAD_NTDLL_ORDINARY_COUNT];

API_NT_HANDLERS(THREAD_NT_HANDLERS);

#if !defined(_WIN64)
/**
 * @brief 在调用方缓冲区的异常边界内读取 x86 CONTEXT 的现场组标记。
 * @param context 调用方传入的 x86 现场。
 * @param[out] flags 可读时接收 ContextFlags。
 * @return 成功时为 0，访问故障返回 STATUS_ACCESS_VIOLATION。
 */
static NTSTATUS guest_context_flags(const CONTEXT *context, DWORD *flags)
{
    __try { *flags = *(const volatile DWORD *)&context->ContextFlags; }
    __except (GetExceptionCode() == (DWORD)0xc0000005 || GetExceptionCode() == (DWORD)0xc0000006
        ? EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH) { return (NTSTATUS)0xc0000005; }
    return 0;
}
/**
 * @brief 在调用方缓冲区的异常边界内复制请求的 x86 现场组。
 * @param[in,out] guest 调用方拥有的现场缓冲区。
 * @param[in,out] local handler 初始化的本地现场。
 * @param flags Windows CONTEXT 组掩码。
 * @param output 为真时由 local 写到 guest，否则反向复制。
 * @return 系统复制状态，调用方缓冲区访问故障转换为 STATUS_ACCESS_VIOLATION。
 */
static NTSTATUS guest_context_copy(CONTEXT *guest, CONTEXT *local, DWORD flags, bool output)
{
    __try { return output ? RtlCopyContext(guest, flags, local) : RtlCopyContext(local, flags, guest); }
    __except (GetExceptionCode() == (DWORD)0xc0000005 || GetExceptionCode() == (DWORD)0xc0000006
        ? EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH) { return (NTSTATUS)0xc0000005; }
}
#endif
/**
 * @brief 在 Uc 逻辑 CPU 与调用方 CONTEXT 之间转换请求组，应用输入时保留目标线程的 TEB 基址。
 * @details 访问异常边界覆盖调用方拥有的 CONTEXT 缓冲区。
 * @param uc 目标线程持有的 Uc。
 * @param[in,out] guest 调用方拥有的 CONTEXT。
 * @param output 为真时将 Uc 现场写入调用方缓冲区，否则由缓冲区更新 Uc。
 * @return 读取标记或复制请求组得到的 NTSTATUS。
 */
static NTSTATUS thread_context(uc_engine *uc, CONTEXT *guest, bool output)
{
    DWORD flags = 0;
#if defined(_WIN64)
    NTSTATUS status = thread_context_flags_amd64(guest, &flags);
#else
    NTSTATUS status = guest_context_flags(guest, &flags);
#endif
    if (status < 0) return status;
    DWORD length = (DWORD)context_size;
    BYTE *storage = __builtin_alloca(length);
    CONTEXT *local = NULL;
    DWORD local_flags = context_flags | CONTEXT_FLOATING_POINT | CONTEXT_DEBUG_REGISTERS;
    DWORD64 local_xstate = context_xstate;
#if defined(_WIN64)
    if (output) {
        local_flags &= ~(CONTEXT_XSTATE & ~CONTEXT_AMD64);
        local_xstate = 0;
    }
#endif
    if (!InitializeContext2(storage, local_flags, &local, &length, local_xstate))
        trace_failure_fatal("runtime_failure operation=InitializeContext2(thread context) error=%u", (unsigned)GetLastError());
    runtime_cpu_state_t cpu = {0};
    uc_win_cpu_state_get(uc, &cpu);
    context_cpu_write(&cpu, local);
    const bool include_debug = (flags & CONTEXT_DEBUG_REGISTERS) == CONTEXT_DEBUG_REGISTERS;
    const bool amd64 = sizeof(void *) == 8;
    uint64_t debug[6] = {0};
    if (output && include_debug) uc_win_debug_read(uc, amd64, debug);
    if (local_xstate && !SetXStateFeaturesMask(local, local_xstate))
        trace_failure_fatal("runtime_failure operation=SetXStateFeaturesMask error=%u", (unsigned)GetLastError());
#if defined(_WIN64)
    status = output ? thread_context_copy_amd64(RtlCopyContext, guest, local, flags,
                         include_debug ? debug : NULL, &cpu)
                    : thread_context_copy_amd64(RtlCopyContext, local, guest, flags, NULL, NULL);
#else
    if (output && include_debug) {
        local->Dr0 = (uintptr_t)debug[0]; local->Dr1 = (uintptr_t)debug[1];
        local->Dr2 = (uintptr_t)debug[2]; local->Dr3 = (uintptr_t)debug[3];
        local->Dr6 = (uintptr_t)debug[4]; local->Dr7 = (uintptr_t)debug[5];
    }
    status = guest_context_copy(guest, local, flags, output);
#endif
    if (status < 0 || output) return status;
    DWORD64 mask = 0;
    if ((flags & CONTEXT_XSTATE) == CONTEXT_XSTATE && !GetXStateFeaturesMask(local, &mask))
        trace_failure_fatal("runtime_failure operation=GetXStateFeaturesMask error=%u", (unsigned)GetLastError());
    /* The target Uc owns its TEB base; CONTEXT carries selectors, not this address.
     * Reading the caller's system selectors must not move another thread's TEB. */
#if defined(_WIN64)
    gaddr_t fs_base = cpu.segment[4].base;
    gaddr_t gs_base = cpu.segment[5].base;
#else
    gaddr_t thread_teb = cpu.segment[4].base;
#endif
    context_cpu_read(&cpu, local, flags, mask);
#if defined(_WIN64)
    cpu.segment[4].base = fs_base;
    cpu.segment[5].base = gs_base;
#else
    cpu.segment[4].base = thread_teb;
#endif
    uc_win_cpu_state_set(uc, &cpu);
    if (include_debug) {
        debug[0] = local->Dr0; debug[1] = local->Dr1; debug[2] = local->Dr2;
        debug[3] = local->Dr3; debug[4] = local->Dr6; debug[5] = local->Dr7;
        uc_win_debug_write(uc, amd64, debug);
    }
    return status;
}

/**
 * @brief 在原系统挂起成功后，将已配对目标线程的 GUEST 逻辑现场安装为实际线程现场。
 * @param thread 目标 Windows 线程句柄。
 */
static void thread_suspend_guest(HANDLE thread)
{
    runtime_thread_record_t *record = runtime_thread_find(thread);
    if (record && record->uc) {
        runtime_cpu_state_t cpu = {0};
        uc_win_cpu_state_get(record->uc, &cpu);
        context_switch(record, &cpu);
    }
}

/**
 * @brief 在实际恢复调用前安装已配对目标线程的 HOST 续行现场。
 * @param thread 目标 Windows 线程句柄。
 */
static void thread_resume_host(HANDLE thread)
{
    runtime_thread_record_t *record = runtime_thread_find(thread);
    if (record && record->uc) context_switch(record, NULL);
}

/**
 * @brief 按线程身份定位 Uc，对已配对且存在 Uc 的线程读写请求组。
 * @param thread 目标 Windows 线程句柄。
 * @param[in,out] context 调用方的 CONTEXT。
 * @param output 为真时将 Uc 现场写入调用方缓冲区，否则由缓冲区更新 Uc。
 * @return 转换状态，目标无 Uc 时返回 0。
 */
static NTSTATUS thread_managed_context(HANDLE thread, CONTEXT *context, bool output)
{
    runtime_thread_record_t *record = runtime_thread_find(thread);
    if (!record || !record->uc) return 0;
    return thread_context(record->uc, context, output);
}

/**
 * @brief 原 Win32 调用成功后处理目标 Uc，转换调用方现场缓冲区的访问错误。
 * @param result 原 Win32 调用的 BOOL 结果。
 * @param thread 目标 Windows 线程句柄。
 * @param[in,out] context 调用方的 CONTEXT。
 * @param output 为真时将 Uc 现场写入调用方缓冲区，否则由缓冲区更新 Uc。
 * @return 原 BOOL 结果，后续复制失败时为 FALSE 并设置线程错误值。
 */
static BOOL thread_win32_context_result(BOOL result, HANDLE thread, CONTEXT *context, bool output)
{
    if (!result) return result;
    NTSTATUS status = thread_managed_context(thread, context, output);
    if (status < 0) {
        SetLastError(RtlNtStatusToDosError(status));
        return FALSE;
    }
    return result;
}

/**
 * @brief kernel32 入口，在 Windows 成功挂起后为受管线程安装 GUEST 现场。
 * @param thread 目标 Windows 线程句柄。
 * @return 原 API 返回的先前挂起计数或失败值。
 */
static DWORD WINAPI hook_kernel32_suspend_thread(HANDLE thread)
{
    DWORD result = ((DWORD (WINAPI *)(HANDLE))kernel32_exports[THREAD_INDEX_SUSPEND].function->target)(thread);
    if (result != (DWORD)-1) thread_suspend_guest(thread);
    return result;
}

/**
 * @brief kernel32 入口，在原 ResumeThread 调度目标之前为受管线程恢复 HOST 现场。
 * @param thread 目标 Windows 线程句柄。
 * @return 原 API 返回的先前挂起计数或失败值。
 */
static DWORD WINAPI hook_kernel32_resume_thread(HANDLE thread)
{
    thread_resume_host(thread);
    DWORD result = ((DWORD (WINAPI *)(HANDLE))kernel32_exports[THREAD_INDEX_RESUME].function->target)(thread);
    return result;
}

/**
 * @brief kernel32 入口，原 GetThreadContext 成功后按请求组填入目标 Uc 现场。
 * @param thread 目标 Windows 线程句柄。
 * @param[in,out] context 调用方的 CONTEXT，标记指明请求组，对应字段接收现场。
 * @return Win32 查询或后续复制结果。
 */
static BOOL WINAPI hook_kernel32_get_thread_context(HANDLE thread, CONTEXT *context)
{
    BOOL result = ((BOOL (WINAPI *)(HANDLE, CONTEXT *))kernel32_exports[THREAD_INDEX_GET].function->target)(thread, context);
    return thread_win32_context_result(result, thread, context, true);
}

/**
 * @brief kernel32 入口，原 SetThreadContext 成功后将请求组写入目标 Uc。
 * @param thread 目标 Windows 线程句柄。
 * @param context 调用方的 CONTEXT，标记和内容指定要安装的现场组。
 * @return Win32 设置或后续复制结果。
 */
static BOOL WINAPI hook_kernel32_set_thread_context(HANDLE thread, const CONTEXT *context)
{
    BOOL result = ((BOOL (WINAPI *)(HANDLE, const CONTEXT *))kernel32_exports[THREAD_INDEX_SET].function->target)(thread, context);
    return thread_win32_context_result(result, thread, (CONTEXT *)context, false);
}

/**
 * @brief kernelbase 入口，在 Windows 成功挂起后为受管线程安装 GUEST 现场。
 * @param thread 目标 Windows 线程句柄。
 * @return 原 API 返回的先前挂起计数或失败值。
 */
static DWORD WINAPI hook_kernelbase_suspend_thread(HANDLE thread)
{
    DWORD result = ((DWORD (WINAPI *)(HANDLE))kernelbase_exports[THREAD_INDEX_SUSPEND].function->target)(thread);
    if (result != (DWORD)-1) thread_suspend_guest(thread);
    return result;
}

/**
 * @brief kernelbase 入口，在原 ResumeThread 调度目标之前为受管线程恢复 HOST 现场。
 * @param thread 目标 Windows 线程句柄。
 * @return 原 API 返回的先前挂起计数或失败值。
 */
static DWORD WINAPI hook_kernelbase_resume_thread(HANDLE thread)
{
    thread_resume_host(thread);
    DWORD result = ((DWORD (WINAPI *)(HANDLE))kernelbase_exports[THREAD_INDEX_RESUME].function->target)(thread);
    return result;
}

/**
 * @brief kernelbase 入口，原 GetThreadContext 成功后按请求组填入目标 Uc 现场。
 * @param thread 目标 Windows 线程句柄。
 * @param[in,out] context 调用方的 CONTEXT，标记指明请求组，对应字段接收现场。
 * @return Win32 查询或后续复制结果。
 */
static BOOL WINAPI hook_kernelbase_get_thread_context(HANDLE thread, CONTEXT *context)
{
    BOOL result = ((BOOL (WINAPI *)(HANDLE, CONTEXT *))kernelbase_exports[THREAD_INDEX_GET].function->target)(thread, context);
    return thread_win32_context_result(result, thread, context, true);
}

/**
 * @brief kernelbase 入口，原 SetThreadContext 成功后将请求组写入目标 Uc。
 * @param thread 目标 Windows 线程句柄。
 * @param context 调用方的 CONTEXT，标记和内容指定要安装的现场组。
 * @return Win32 设置或后续复制结果。
 */
static BOOL WINAPI hook_kernelbase_set_thread_context(HANDLE thread, const CONTEXT *context)
{
    BOOL result = ((BOOL (WINAPI *)(HANDLE, const CONTEXT *))kernelbase_exports[THREAD_INDEX_SET].function->target)(thread, context);
    return thread_win32_context_result(result, thread, (CONTEXT *)context, false);
}

/**
 * @brief 原 NtSuspendThread 成功后为受管线程安装 GUEST 现场。
 * @details `hook_ntdll_nt_suspend_thread_instruction` 是直接系统调用入口，
 * 按实际指令 ABI 将下列实参交给本处理体，并把其返回状态交给系统调用续行。
 * `hook_ntdll_nt_suspend_thread_original` 为零参数取址函数，
 * 返回本次调用借用的普通 NtSuspendThread 入口。
 * @param thread 目标 Windows 线程句柄。
 * @param[out] previous_count 可选，接收 Windows 记录的先前挂起计数。
 * @return 原生调用状态。
 */
static NTSTATUS NTAPI hook_ntdll_nt_suspend_thread(HANDLE thread, PULONG previous_count)
{
    NTSTATUS result = hook_ntdll_nt_suspend_thread_original()(thread, previous_count);
    if (result >= 0) thread_suspend_guest(thread);
    return result;
}

/**
 * @brief 在原 NtResumeThread 调度目标之前为受管线程恢复 HOST 现场。
 * @details `hook_ntdll_nt_resume_thread_instruction` 是直接系统调用入口，
 * 按实际指令 ABI 将下列实参交给本处理体，并把其返回状态交给系统调用续行。
 * `hook_ntdll_nt_resume_thread_original` 为零参数取址函数，
 * 返回本次调用借用的普通 NtResumeThread 入口。
 * @param thread 目标 Windows 线程句柄。
 * @param[out] previous_count 可选，接收 Windows 记录的先前挂起计数。
 * @return 原生调用状态。
 */
static NTSTATUS NTAPI hook_ntdll_nt_resume_thread(HANDLE thread, PULONG previous_count)
{
    thread_resume_host(thread);
    NTSTATUS result = hook_ntdll_nt_resume_thread_original()(thread, previous_count);
    return result;
}

/**
 * @brief 原 NtGetContextThread 成功后按请求组覆盖目标 Uc 现场。
 * @details `hook_ntdll_nt_get_context_thread_instruction` 是直接系统调用入口，
 * 按实际指令 ABI 将下列实参交给本处理体，并把其返回状态交给系统调用续行。
 * `hook_ntdll_nt_get_context_thread_original` 为零参数取址函数，
 * 返回本次调用借用的普通 NtGetContextThread 入口。
 * @param thread 目标 Windows 线程句柄。
 * @param[in,out] context 调用方的 CONTEXT，标记指明请求组，对应字段接收现场。
 * @return 原生调用状态或后续复制失败状态。
 */
static NTSTATUS NTAPI hook_ntdll_nt_get_context_thread(HANDLE thread, PCONTEXT context)
{
    NTSTATUS result = hook_ntdll_nt_get_context_thread_original()(thread, context);
    if (result < 0) return result;
    NTSTATUS status = thread_managed_context(thread, context, true);
    return status < 0 ? status : result;
}

/**
 * @brief 原 NtSetContextThread 成功后将请求组写入目标 Uc。
 * @details `hook_ntdll_nt_set_context_thread_instruction` 是直接系统调用入口，
 * 按实际指令 ABI 将下列实参交给本处理体，并把其返回状态交给系统调用续行。
 * `hook_ntdll_nt_set_context_thread_original` 为零参数取址函数，
 * 返回本次调用借用的普通 NtSetContextThread 入口。
 * @param thread 目标 Windows 线程句柄。
 * @param context 调用方的 CONTEXT，标记和内容指定要安装的现场组。
 * @return 原生调用状态或后续复制失败状态。
 */
static NTSTATUS NTAPI hook_ntdll_nt_set_context_thread(HANDLE thread, PCONTEXT context)
{
    NTSTATUS result = hook_ntdll_nt_set_context_thread_original()(thread, context);
    if (result < 0) return result;
    NTSTATUS status = thread_managed_context(thread, context, false);
    return status < 0 ? status : result;
}

/**
 * @brief Windows 接受链首处理器后重新把后端 VEH 放回首位。
 * @param first 非零请求插入链首。
 * @param handler Windows 要登记的异常处理回调。
 * @return 原系统登记句柄，失败时为 NULL。
 */
static PVOID NTAPI hook_ntdll_rtl_add_veh(ULONG first, PVECTORED_EXCEPTION_HANDLER handler)
{
    PVOID result = ((__typeof__(&RtlAddVectoredExceptionHandler))ntdll_exports[THREAD_ADD_VEH].function->target)(first, handler);
    if (result && first) context_veh_rehead();
    return result;
}
static api_export_define_t kernel32_exports[THREAD_INDEX_COUNT] = {
    [THREAD_INDEX_SUSPEND] = API_EXPORT(SuspendThread, hook_kernel32_suspend_thread),
    [THREAD_INDEX_RESUME] = API_EXPORT(ResumeThread, hook_kernel32_resume_thread),
    [THREAD_INDEX_GET] = API_EXPORT(GetThreadContext, hook_kernel32_get_thread_context),
    [THREAD_INDEX_SET] = API_EXPORT(SetThreadContext, hook_kernel32_set_thread_context),
};
API_EXPORT_MODULE(L"kernel32.dll", kernel32_exports);
static api_export_define_t kernelbase_exports[THREAD_INDEX_COUNT] = {
    [THREAD_INDEX_SUSPEND] = API_EXPORT(SuspendThread, hook_kernelbase_suspend_thread),
    [THREAD_INDEX_RESUME] = API_EXPORT(ResumeThread, hook_kernelbase_resume_thread),
    [THREAD_INDEX_GET] = API_EXPORT(GetThreadContext, hook_kernelbase_get_thread_context),
    [THREAD_INDEX_SET] = API_EXPORT(SetThreadContext, hook_kernelbase_set_thread_context),
};
API_EXPORT_MODULE(L"kernelbase.dll", kernelbase_exports);
static api_export_define_t ntdll_exports[THREAD_NTDLL_ORDINARY_COUNT] = {
    [THREAD_ADD_VEH] = API_EXPORT(RtlAddVectoredExceptionHandler, hook_ntdll_rtl_add_veh),
};
API_EXPORT_MODULE(L"ntdll.dll", ntdll_exports);

#if !defined(_WIN64)
void wow64_x86_thread_suspend(HANDLE thread);
void wow64_x86_thread_resume(HANDLE thread);
void *wow64_x86_thread_uc(HANDLE thread);
void wow64_x86_thread_cpu_get(void *uc, runtime_cpu_state_t *cpu, uint64_t *debug);
void wow64_x86_thread_cpu_set(void *uc, const runtime_cpu_state_t *cpu, const uint64_t *debug);

/**
 * @brief 供 WoW64 调用链在实际挂起后从 x86 侧安装目标 GUEST 现场。
 * @param thread 目标 Windows 线程句柄。
 */
void wow64_x86_thread_suspend(HANDLE thread)
{
    thread_suspend_guest(thread);
}

/**
 * @brief 供 WoW64 调用链在实际恢复前从 x86 侧安装目标 HOST 现场。
 * @param thread 目标 Windows 线程句柄。
 */
void wow64_x86_thread_resume(HANDLE thread)
{
    thread_resume_host(thread);
}

/**
 * @brief 从 x86 侧定位与系统线程配对的 Uc。
 * @param thread 目标 Windows 线程句柄。
 * @return 借用的目标 Uc，调用方须维持其使用期。未找到或目标无存活 Uc 时为 NULL。
 */
void *wow64_x86_thread_uc(HANDLE thread)
{
    runtime_thread_record_t *record = runtime_thread_find(thread);
    return record ? record->uc : NULL;
}

/**
 * @brief 从 x86 侧读取 Uc 的 GUEST 逻辑 CPU 数值和可选调试寄存器。
 * @param uc 借用的目标 Uc。
 * @param[out] cpu 接收逻辑 CPU 现场。
 * @param[out] debug 可选六元素数组，依次接收 DR0、DR1、DR2、DR3、DR6、DR7。
 */
void wow64_x86_thread_cpu_get(void *uc, runtime_cpu_state_t *cpu, uint64_t *debug)
{
    uc_win_cpu_state_get(uc, cpu);
    if (debug) uc_win_debug_read(uc, true, debug);
}

/**
 * @brief 从 x86 侧写入 Uc 的 GUEST 逻辑 CPU 数值和可选调试寄存器。
 * @param uc 借用的目标 Uc。
 * @param cpu 要写入的逻辑 CPU 现场。
 * @param debug 可选六元素数组，依次提供 DR0、DR1、DR2、DR3、DR6、DR7。
 */
void wow64_x86_thread_cpu_set(void *uc, const runtime_cpu_state_t *cpu, const uint64_t *debug)
{
    uc_win_cpu_state_set(uc, cpu);
    if (debug) uc_win_debug_write(uc, true, debug);
}
#endif
