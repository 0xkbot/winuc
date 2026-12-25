#include "qemu/osdep.h"
#include "uc_priv.h"
#include "../runtime.h"
#include "thread_api.h"
#if defined(_WIN64)
#include "thread_context_amd64.h"
#endif
#include "sigdb_exports.h"

NTSYSAPI NTSTATUS NTAPI RtlCopyContext(PCONTEXT destination, ULONG flags, PCONTEXT source);
typedef NTSTATUS (NTAPI *nt_context_t)(HANDLE, CONTEXT *);
static api_export_define_t kernel32_exports[4], kernelbase_exports[4], ntdll_exports[5];
enum { THREAD_INDEX_SUSPEND, THREAD_INDEX_RESUME, THREAD_INDEX_GET, THREAD_INDEX_SET };
enum { THREAD_NT_SUSPEND, THREAD_NT_RESUME, THREAD_NT_GET, THREAD_NT_SET, THREAD_ADD_VEH };

#if !defined(_WIN64)
static NTSTATUS guest_context_flags(const CONTEXT *context, DWORD *flags)
{
    __try { *flags = *(const volatile DWORD *)&context->ContextFlags; }
    __except (GetExceptionCode() == (DWORD)0xc0000005 || GetExceptionCode() == (DWORD)0xc0000006
        ? EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH) { return (NTSTATUS)0xc0000005; }
    return 0;
}
static NTSTATUS guest_context_copy(CONTEXT *guest, CONTEXT *local, DWORD flags, bool output)
{
    __try { return output ? RtlCopyContext(guest, flags, local) : RtlCopyContext(local, flags, guest); }
    __except (GetExceptionCode() == (DWORD)0xc0000005 || GetExceptionCode() == (DWORD)0xc0000006
        ? EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH) { return (NTSTATUS)0xc0000005; }
}
#endif
/* Only the caller-owned CONTEXT copy is inside the access-fault boundary. */
static NTSTATUS thread_context(uc_engine *uc, CONTEXT *guest, bool output)
{
    DWORD flags = 0;
#if defined(_WIN64)
    NTSTATUS status = thread_context_flags_amd64(guest, &flags);
#else
    NTSTATUS status = guest_context_flags(guest, &flags);
#endif
    if (status < 0) return status;
    DWORD length = (DWORD)g_context_size;
    BYTE *storage = __builtin_alloca(length);
    CONTEXT *local = NULL;
    DWORD local_flags = g_context_flags | CONTEXT_FLOATING_POINT | CONTEXT_DEBUG_REGISTERS;
    DWORD64 local_xstate = g_context_xstate;
#if defined(_WIN64)
    if (output) {
        local_flags &= ~(CONTEXT_XSTATE & ~CONTEXT_AMD64);
        local_xstate = 0;
    }
#endif
    if (!InitializeContext2(storage, local_flags, &local, &length, local_xstate))
        common_failure_fatal("runtime_failure operation=InitializeContext2(thread context) error=%u", (unsigned)GetLastError());
    runtime_cpu_state_t cpu = {0};
    uc_win_cpu_state_get(uc, &cpu);
    context_cpu_write(&cpu, local);
    const int ids[] = { UC_X86_REG_DR0, UC_X86_REG_DR1, UC_X86_REG_DR2,
        UC_X86_REG_DR3, UC_X86_REG_DR6, UC_X86_REG_DR7 };
    uint64_t debug[6] = {0};
    for (unsigned i = 0; i < 6; ++i) {
        uc_err error = uc_reg_read(uc, ids[i], &debug[i]);
        if (error != UC_ERR_OK) common_failure_fatal("runtime_failure operation=uc_reg_read(debug) error=%u", (unsigned)error);
    }
    if (local_xstate && !SetXStateFeaturesMask(local, local_xstate))
        common_failure_fatal("runtime_failure operation=SetXStateFeaturesMask error=%u", (unsigned)GetLastError());
#if defined(_WIN64)
    bool include_debug = (flags & CONTEXT_DEBUG_REGISTERS) == CONTEXT_DEBUG_REGISTERS;
    status = output ? thread_context_copy_amd64(RtlCopyContext, guest, local, flags,
                         include_debug ? debug : NULL, &cpu)
                    : thread_context_copy_amd64(RtlCopyContext, local, guest, flags, NULL, NULL);
#else
    local->Dr0 = (uintptr_t)debug[0]; local->Dr1 = (uintptr_t)debug[1];
    local->Dr2 = (uintptr_t)debug[2]; local->Dr3 = (uintptr_t)debug[3];
    local->Dr6 = (uintptr_t)debug[4]; local->Dr7 = (uintptr_t)debug[5];
    status = guest_context_copy(guest, local, flags, output);
#endif
    if (status < 0 || output) return status;
    DWORD64 mask = 0;
    if ((flags & CONTEXT_XSTATE) == CONTEXT_XSTATE && !GetXStateFeaturesMask(local, &mask))
        common_failure_fatal("runtime_failure operation=GetXStateFeaturesMask error=%u", (unsigned)GetLastError());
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
    if ((flags & CONTEXT_DEBUG_REGISTERS) == CONTEXT_DEBUG_REGISTERS) {
        debug[0] = local->Dr0; debug[1] = local->Dr1; debug[2] = local->Dr2;
        debug[3] = local->Dr3; debug[4] = local->Dr6; debug[5] = local->Dr7;
        for (unsigned i = 0; i < 6; ++i) {
            uc_err error = uc_reg_write(uc, ids[i], &debug[i]);
            if (error != UC_ERR_OK) common_failure_fatal("runtime_failure operation=uc_reg_write(debug) error=%u", (unsigned)error);
        }
    }
    return status;
}
static void thread_suspend_guest(HANDLE thread)
{
    runtime_thread_record_t *record = runtime_thread_find(thread);
    if (record && record->runtime_thread_uc) {
        runtime_cpu_state_t cpu = {0};
        uc_win_cpu_state_get(record->runtime_thread_uc, &cpu);
        context_switch(record, &cpu);
    }
}
static DWORD WINAPI hook_kernel32_suspend_thread(HANDLE thread)
{
    DWORD result = ((DWORD (WINAPI *)(HANDLE))kernel32_exports[THREAD_INDEX_SUSPEND].function->target)(thread);
    if (result != (DWORD)-1) thread_suspend_guest(thread);
    return result;
}
static DWORD WINAPI hook_kernel32_resume_thread(HANDLE thread)
{
    runtime_thread_record_t *record = runtime_thread_find(thread);
    if (record && record->runtime_thread_uc) context_switch(record, NULL);
    DWORD result = ((DWORD (WINAPI *)(HANDLE))kernel32_exports[THREAD_INDEX_RESUME].function->target)(thread);
    return result;
}
static BOOL WINAPI hook_kernel32_get_thread_context(HANDLE thread, CONTEXT *context)
{
    BOOL result = ((BOOL (WINAPI *)(HANDLE, CONTEXT *))kernel32_exports[THREAD_INDEX_GET].function->target)(thread, context);
    if (!result) return result;
    runtime_thread_record_t *record = runtime_thread_find(thread);
    if (!record || !record->runtime_thread_uc) return result;
    NTSTATUS status = thread_context(record->runtime_thread_uc, (CONTEXT *)context, true);
    if (status < 0) { SetLastError(RtlNtStatusToDosError(status)); return FALSE; }
    return result;
}
static BOOL WINAPI hook_kernel32_set_thread_context(HANDLE thread, const CONTEXT *context)
{
    BOOL result = ((BOOL (WINAPI *)(HANDLE, const CONTEXT *))kernel32_exports[THREAD_INDEX_SET].function->target)(thread, context);
    if (!result) return result;
    runtime_thread_record_t *record = runtime_thread_find(thread);
    if (!record || !record->runtime_thread_uc) return result;
    NTSTATUS status = thread_context(record->runtime_thread_uc, (CONTEXT *)context, false);
    if (status < 0) { SetLastError(RtlNtStatusToDosError(status)); return FALSE; }
    return result;
}
static DWORD WINAPI hook_kernelbase_suspend_thread(HANDLE thread)
{
    DWORD result = ((DWORD (WINAPI *)(HANDLE))kernelbase_exports[THREAD_INDEX_SUSPEND].function->target)(thread);
    if (result != (DWORD)-1) thread_suspend_guest(thread);
    return result;
}
static DWORD WINAPI hook_kernelbase_resume_thread(HANDLE thread)
{
    runtime_thread_record_t *record = runtime_thread_find(thread);
    if (record && record->runtime_thread_uc) context_switch(record, NULL);
    DWORD result = ((DWORD (WINAPI *)(HANDLE))kernelbase_exports[THREAD_INDEX_RESUME].function->target)(thread);
    return result;
}
static BOOL WINAPI hook_kernelbase_get_thread_context(HANDLE thread, CONTEXT *context)
{
    BOOL result = ((BOOL (WINAPI *)(HANDLE, CONTEXT *))kernelbase_exports[THREAD_INDEX_GET].function->target)(thread, context);
    if (!result) return result;
    runtime_thread_record_t *record = runtime_thread_find(thread);
    if (!record || !record->runtime_thread_uc) return result;
    NTSTATUS status = thread_context(record->runtime_thread_uc, (CONTEXT *)context, true);
    if (status < 0) { SetLastError(RtlNtStatusToDosError(status)); return FALSE; }
    return result;
}
static BOOL WINAPI hook_kernelbase_set_thread_context(HANDLE thread, const CONTEXT *context)
{
    BOOL result = ((BOOL (WINAPI *)(HANDLE, const CONTEXT *))kernelbase_exports[THREAD_INDEX_SET].function->target)(thread, context);
    if (!result) return result;
    runtime_thread_record_t *record = runtime_thread_find(thread);
    if (!record || !record->runtime_thread_uc) return result;
    NTSTATUS status = thread_context(record->runtime_thread_uc, (CONTEXT *)context, false);
    if (status < 0) { SetLastError(RtlNtStatusToDosError(status)); return FALSE; }
    return result;
}
static NTSTATUS NTAPI hook_ntdll_nt_suspend_thread(HANDLE thread, PULONG previous_count)
{
    NTSTATUS result = ((NTSTATUS (NTAPI *)(HANDLE, PULONG))ntdll_exports[THREAD_NT_SUSPEND].function->target)(thread, previous_count);
    if (result >= 0) thread_suspend_guest(thread);
    return result;
}
static NTSTATUS NTAPI hook_ntdll_nt_resume_thread(HANDLE thread, PULONG previous_count)
{
    runtime_thread_record_t *record = runtime_thread_find(thread);
    if (record && record->runtime_thread_uc) context_switch(record, NULL);
    NTSTATUS result = ((NTSTATUS (NTAPI *)(HANDLE, PULONG))ntdll_exports[THREAD_NT_RESUME].function->target)(thread, previous_count);
    return result;
}
static NTSTATUS NTAPI hook_ntdll_nt_get_context_thread(HANDLE thread, PCONTEXT context)
{
    NTSTATUS result = ((nt_context_t)ntdll_exports[THREAD_NT_GET].function->target)(thread, context);
    if (result < 0) return result;
    runtime_thread_record_t *record = runtime_thread_find(thread);
    if (!record || !record->runtime_thread_uc) return result;
    NTSTATUS status = thread_context(record->runtime_thread_uc, context, true);
    return status < 0 ? status : result;
}
static NTSTATUS NTAPI hook_ntdll_nt_set_context_thread(HANDLE thread, PCONTEXT context)
{
    NTSTATUS result = ((nt_context_t)ntdll_exports[THREAD_NT_SET].function->target)(thread, context);
    if (result < 0) return result;
    runtime_thread_record_t *record = runtime_thread_find(thread);
    if (!record || !record->runtime_thread_uc) return result;
    NTSTATUS status = thread_context(record->runtime_thread_uc, context, false);
    return status < 0 ? status : result;
}
static PVOID NTAPI hook_ntdll_rtl_add_veh(ULONG first, PVECTORED_EXCEPTION_HANDLER handler)
{
    PVOID result = ((PVOID (NTAPI *)(ULONG, PVECTORED_EXCEPTION_HANDLER))ntdll_exports[THREAD_ADD_VEH].function->target)(first, handler);
    if (result && first) runtime_veh_rehead();
    return result;
}
static api_export_define_t kernel32_exports[] = {
    API_EXPORT(SuspendThread, hook_kernel32_suspend_thread),
    API_EXPORT(ResumeThread, hook_kernel32_resume_thread),
    API_EXPORT(GetThreadContext, hook_kernel32_get_thread_context),
    API_EXPORT(SetThreadContext, hook_kernel32_set_thread_context),
};
API_EXPORT_MODULE(L"kernel32.dll", kernel32_exports);
static api_export_define_t kernelbase_exports[] = {
    API_EXPORT(SuspendThread, hook_kernelbase_suspend_thread),
    API_EXPORT(ResumeThread, hook_kernelbase_resume_thread),
    API_EXPORT(GetThreadContext, hook_kernelbase_get_thread_context),
    API_EXPORT(SetThreadContext, hook_kernelbase_set_thread_context),
};
API_EXPORT_MODULE(L"kernelbase.dll", kernelbase_exports);
static api_export_define_t ntdll_exports[] = {
    API_EXPORT(NtSuspendThread, hook_ntdll_nt_suspend_thread),
    API_EXPORT(NtResumeThread, hook_ntdll_nt_resume_thread),
    API_EXPORT(NtGetContextThread, hook_ntdll_nt_get_context_thread),
    API_EXPORT(NtSetContextThread, hook_ntdll_nt_set_context_thread),
    API_EXPORT(RtlAddVectoredExceptionHandler, hook_ntdll_rtl_add_veh),
};
API_EXPORT_MODULE(L"ntdll.dll", ntdll_exports);
HANDLER_INSTRUCTION_ENTRY(thread_nt_suspend_thread_instruction,
    hook_ntdll_nt_suspend_thread, (HANDLE thread, PULONG previous_count), 2, 0)
HANDLER_INSTRUCTION_ENTRY(thread_nt_resume_thread_instruction,
    hook_ntdll_nt_resume_thread, (HANDLE thread, PULONG previous_count), 2, 0)
HANDLER_INSTRUCTION_ENTRY(thread_nt_get_context_thread_instruction,
    hook_ntdll_nt_get_context_thread, (HANDLE thread, PCONTEXT context), 2, 0)
HANDLER_INSTRUCTION_ENTRY(thread_nt_set_context_thread_instruction,
    hook_ntdll_nt_set_context_thread, (HANDLE thread, PCONTEXT context), 2, 0)

static api_export_define_t ntdll_syscalls[] = {
    API_SYSCALL(NtSuspendThread, thread_nt_suspend_thread_instruction),
    API_SYSCALL(NtResumeThread, thread_nt_resume_thread_instruction),
    API_SYSCALL(NtGetContextThread, thread_nt_get_context_thread_instruction),
    API_SYSCALL(NtSetContextThread, thread_nt_set_context_thread_instruction),
};
API_SYSCALL_MODULE(L"ntdll.dll", ntdll_syscalls);

#if !defined(_WIN64)
void wow64_thread_suspend(HANDLE thread);
void wow64_thread_resume(HANDLE thread);
void *wow64_thread_uc(HANDLE thread);
void wow64_thread_cpu_get(void *uc, runtime_cpu_state_t *cpu, uint64_t *debug);
void wow64_thread_cpu_set(void *uc, const runtime_cpu_state_t *cpu, const uint64_t *debug);

void wow64_thread_suspend(HANDLE thread)
{
    thread_suspend_guest(thread);
}

void wow64_thread_resume(HANDLE thread)
{
    runtime_thread_record_t *record = runtime_thread_find(thread);
    if (record && record->runtime_thread_uc) context_switch(record, NULL);
}

void *wow64_thread_uc(HANDLE thread)
{
    runtime_thread_record_t *record = runtime_thread_find(thread);
    return record ? record->runtime_thread_uc : NULL;
}

void wow64_thread_cpu_get(void *uc, runtime_cpu_state_t *cpu, uint64_t *debug)
{
    uc_win_cpu_state_get(uc, cpu);
    if (debug) context_wow64_debug_read(uc, debug);
}

void wow64_thread_cpu_set(void *uc, const runtime_cpu_state_t *cpu, const uint64_t *debug)
{
    uc_win_cpu_state_set(uc, cpu);
    if (debug) context_wow64_debug_write(uc, debug);
}
#endif
