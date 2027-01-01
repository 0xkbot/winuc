#include "backend/runtime/context/context_amd64.h"
#include "backend/runtime/handler/thread_api.h"
#include "backend/runtime/handler/thread_context_amd64.h"
#include "sigdb_exports.h"
#include "backend/runtime/api/registration.h"
#include "backend/runtime/context/state.h"
#include "backend/runtime/wow64/context/native.h"
#include "backend/runtime/wow64/handler/thread.h"

API_NT_HANDLERS(THREAD_NT_HANDLERS);

/**
 * @brief 在 PE32 Uc 和 AMD64 调用者的 CONTEXT 之间交付实际请求的寄存器组。
 * @param uc 目标线程唯一 Uc。
 * @param guest 调用者用于获取或设置的 AMD64 CONTEXT。
 * @param output 为真时输出到调用者现场，否则将已请求的组提交给 Uc。
 * @return 现场转换或复制的 NTSTATUS。
 */
static NTSTATUS thread_context(void *uc, CONTEXT *guest, bool output)
{
    DWORD flags = 0;
    NTSTATUS status = thread_context_flags_amd64(guest, &flags);
    if (status < 0) return status;

    runtime_cpu_state_t cpu = {0};
    uint64_t debug[6] = {0};
    bool include_debug = (flags & CONTEXT_DEBUG_REGISTERS) == CONTEXT_DEBUG_REGISTERS;
    wow64_call_x86_thread_cpu_get(uc, &cpu, output && include_debug ? debug : NULL);

    DWORD local_flags = 0;
    ULONG storage_length = wow64_amd64_context_layout(&local_flags);
    void *storage = __builtin_alloca(storage_length);
    local_flags |= CONTEXT_DEBUG_REGISTERS;
    if (output) local_flags &= ~(CONTEXT_XSTATE & ~CONTEXT_AMD64);
    CONTEXT *local = wow64_amd64_context_initialize_storage(storage, local_flags);
    if (output) {
        context_amd64_write(&cpu, local);
        return thread_context_copy_amd64(wow64_amd64_rtl_copy_context, guest, local, flags,
            include_debug ? debug : NULL, &cpu);
    }

    status = thread_context_copy_amd64(wow64_amd64_rtl_copy_context, local, guest, flags, NULL, NULL);
    if (status < 0) return status;
    local->ContextFlags &= flags;
    gaddr_t fs_base = cpu.segment[4].base;
    gaddr_t gs_base = cpu.segment[5].base;
    wow64_amd64_context_cpu_read(&cpu, local);
    /* CONTEXT carries selectors. The Uc keeps the target thread's TEB bases. */
    cpu.segment[4].base = fs_base;
    cpu.segment[5].base = gs_base;
    if (include_debug) {
        debug[0] = local->Dr0;
        debug[1] = local->Dr1;
        debug[2] = local->Dr2;
        debug[3] = local->Dr3;
        debug[4] = local->Dr6;
        debug[5] = local->Dr7;
    }
    wow64_call_x86_thread_cpu_set(uc, &cpu, include_debug ? debug : NULL);
    return status;
}

/**
 * @brief 原 AMD64 Suspend 成功后，为已配对目标安装 GUEST 现场。
 * @details `hook_ntdll_nt_suspend_thread_instruction` 将 AMD64 syscall 实参转入本处理体，
 * 并将其状态交给系统调用续行。`hook_ntdll_nt_suspend_thread_original` 为零参数取址函数，
 * 返回本次调用借用的普通 NtSuspendThread 入口。
 * @param thread 要暂停的目标线程句柄。
 * @param previous_count 传给系统的可选原挂起计数输出。
 * @return 原 NtSuspendThread 状态。
 */
static NTSTATUS NTAPI hook_ntdll_nt_suspend_thread(HANDLE thread, PULONG previous_count)
{
    NTSTATUS result = hook_ntdll_nt_suspend_thread_original()(thread, previous_count);
    if (result >= 0) wow64_call_x86_thread_suspend(thread);
    return result;
}

/**
 * @brief 先恢复已配对目标的 HOST 现场，再调用原 AMD64 Resume。
 * @details `hook_ntdll_nt_resume_thread_instruction` 将 AMD64 syscall 实参转入本处理体，
 * 并将其状态交给系统调用续行。`hook_ntdll_nt_resume_thread_original` 为零参数取址函数，
 * 返回本次调用借用的普通 NtResumeThread 入口。
 * @param thread 要恢复的目标线程句柄。
 * @param previous_count 传给系统的可选原挂起计数输出。
 * @return 原 NtResumeThread 状态。
 */
static NTSTATUS NTAPI hook_ntdll_nt_resume_thread(HANDLE thread, PULONG previous_count)
{
    wow64_call_x86_thread_resume(thread);
    return hook_ntdll_nt_resume_thread_original()(thread, previous_count);
}

/**
 * @brief 原 AMD64 GetContext 成功后，以目标 Uc 更新请求的现场组。
 * @details `hook_ntdll_nt_get_context_thread_instruction` 将 AMD64 syscall 实参转入本处理体，
 * 并将其状态交给系统调用续行。`hook_ntdll_nt_get_context_thread_original` 为零参数取址函数，
 * 返回本次调用借用的普通 NtGetContextThread 入口。
 * @param thread 供系统实际查询并定位目标 Uc 的线程句柄。
 * @param context 指定请求标志并接收结果的 AMD64 CONTEXT。
 * @return 原系统状态或 Uc 结果复制失败状态。
 */
static NTSTATUS NTAPI hook_ntdll_nt_get_context_thread(HANDLE thread, PCONTEXT context)
{
    NTSTATUS result = hook_ntdll_nt_get_context_thread_original()(thread, context);
    if (result < 0) return result;
    void *uc = wow64_call_x86_thread_uc(thread);
    if (!uc) return result;
    NTSTATUS status = thread_context(uc, context, true);
    return status < 0 ? status : result;
}

/**
 * @brief 原 AMD64 SetContext 成功后，将指定组提交给对应 Uc。
 * @details `hook_ntdll_nt_set_context_thread_instruction` 将 AMD64 syscall 实参转入本处理体，
 * 并将其状态交给系统调用续行。`hook_ntdll_nt_set_context_thread_original` 为零参数取址函数，
 * 返回本次调用借用的普通 NtSetContextThread 入口。
 * @param thread 供系统实际操作并定位目标 Uc 的线程句柄。
 * @param context 包含请求标志及新寄存器值的 AMD64 CONTEXT。
 * @return 原系统状态或 Uc 现场转换失败状态。
 */
static NTSTATUS NTAPI hook_ntdll_nt_set_context_thread(HANDLE thread, PCONTEXT context)
{
    NTSTATUS result = hook_ntdll_nt_set_context_thread_original()(thread, context);
    if (result < 0) return result;
    void *uc = wow64_call_x86_thread_uc(thread);
    if (!uc) return result;
    NTSTATUS status = thread_context(uc, context, false);
    return status < 0 ? status : result;
}
