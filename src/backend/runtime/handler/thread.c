#include "qemu/osdep.h"
#include "uc_priv.h"
#include "../runtime.h"
#include "sigdb_exports.h"

NTSYSAPI NTSTATUS NTAPI RtlCopyContext(PCONTEXT destination, ULONG flags, PCONTEXT source);
#if defined(WINUC_WOW64_NATIVE)
NTSYSAPI NTSTATUS NTAPI RtlInitializeExtendedContext2(void *, ULONG, void **, uint64_t);
NTSYSAPI CONTEXT *NTAPI RtlLocateLegacyContext(void *, ULONG *);
NTSYSAPI VOID NTAPI RtlSetExtendedFeaturesMask(void *, uint64_t);
NTSYSAPI uint64_t NTAPI RtlGetExtendedFeaturesMask(void *);
#endif
typedef NTSTATUS (NTAPI *nt_context_t)(HANDLE, CONTEXT *);
NTSYSAPI NTSTATUS NTAPI NtSuspendThread(HANDLE thread, PULONG previous_count);
NTSYSAPI NTSTATUS NTAPI NtResumeThread(HANDLE thread, PULONG previous_count);
NTSYSAPI NTSTATUS NTAPI NtGetContextThread(HANDLE thread, PCONTEXT context);
NTSYSAPI NTSTATUS NTAPI NtSetContextThread(HANDLE thread, PCONTEXT context);
NTSYSAPI PVOID NTAPI RtlAddVectoredExceptionHandler(ULONG first, PVECTORED_EXCEPTION_HANDLER handler);
#if !defined(WINUC_WOW64_NATIVE)
static api_export_define_t kernel32_exports[4], kernelbase_exports[4], ntdll_exports[5];
#endif
enum { THREAD_INDEX_SUSPEND, THREAD_INDEX_RESUME, THREAD_INDEX_GET, THREAD_INDEX_SET };
enum { THREAD_NT_SUSPEND, THREAD_NT_RESUME, THREAD_NT_GET, THREAD_NT_SET, THREAD_ADD_VEH };

static uc_engine *handler_thread_uc(runtime_thread_record_t *record)
{
#if defined(WINUC_WOW64_NATIVE)
    extern const uint32_t runtime_record_uc_offset;
    uint32_t pointer = 0;
    memcpy(&pointer, (const BYTE *)record + runtime_record_uc_offset, 4);
    return (uc_engine *)(uintptr_t)pointer;
#else
    return record->runtime_thread_uc;
#endif
}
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
/* Only the caller-owned CONTEXT copy is inside the access-fault boundary. */
static NTSTATUS thread_context(uc_engine *uc, CONTEXT *guest, bool output)
{
    DWORD flags = 0;
    NTSTATUS status = guest_context_flags(guest, &flags);
    if (status < 0) return status;
    DWORD length = (DWORD)g_context_size;
    BYTE *storage = __builtin_alloca(length);
    CONTEXT *local = NULL;
#if defined(WINUC_WOW64_NATIVE)
    void *extended = NULL;
    status = RtlInitializeExtendedContext2(storage, g_context_flags | CONTEXT_FLOATING_POINT | CONTEXT_DEBUG_REGISTERS,
        &extended, g_context_xstate);
    if (status < 0) common_failure_fatal("runtime_failure operation=RtlInitializeExtendedContext2(thread context) status=0x%08x", (unsigned)status);
    local = RtlLocateLegacyContext(extended, &length);
#else
    if (!InitializeContext2(storage, g_context_flags | CONTEXT_FLOATING_POINT | CONTEXT_DEBUG_REGISTERS,
        &local, &length, g_context_xstate))
        common_failure_fatal("runtime_failure operation=InitializeContext2(thread context) error=%u", (unsigned)GetLastError());
#endif
    uc_win_x86_context_get(uc, local);
#if defined(WINUC_WOW64_NATIVE)
    if (g_context_xstate) RtlSetExtendedFeaturesMask(extended, g_context_xstate);
#else
    if (g_context_xstate && !SetXStateFeaturesMask(local, g_context_xstate))
        common_failure_fatal("runtime_failure operation=SetXStateFeaturesMask error=%u", (unsigned)GetLastError());
#endif
    status = guest_context_copy(guest, local, flags, output);
    if (status < 0 || output) return status;
    DWORD64 mask = 0;
#if defined(WINUC_WOW64_NATIVE)
    if ((flags & CONTEXT_XSTATE) == CONTEXT_XSTATE) mask = RtlGetExtendedFeaturesMask(extended);
#else
    if ((flags & CONTEXT_XSTATE) == CONTEXT_XSTATE && !GetXStateFeaturesMask(local, &mask))
        common_failure_fatal("runtime_failure operation=GetXStateFeaturesMask error=%u", (unsigned)GetLastError());
#endif
    uc_win_x86_context_set(uc, local, flags, mask);
    return status;
}
#if !defined(WINUC_WOW64_NATIVE)
static DWORD WINAPI hook_kernel32_suspend_thread(HANDLE thread)
{
    DWORD result = ((DWORD (WINAPI *)(HANDLE))kernel32_exports[THREAD_INDEX_SUSPEND].function->target)(thread);
    if (result != (DWORD)-1) {
        runtime_thread_record_t *record = runtime_thread_find((uintptr_t)thread);
        if (record && handler_thread_uc(record)) context_thread_suspend(record);
    }
    return result;
}

static DWORD WINAPI hook_kernel32_resume_thread(HANDLE thread)
{
    runtime_thread_record_t *record = runtime_thread_find((uintptr_t)thread);
    if (record && handler_thread_uc(record)) context_thread_resume(record);
    DWORD result = ((DWORD (WINAPI *)(HANDLE))kernel32_exports[THREAD_INDEX_RESUME].function->target)(thread);
    return result;
}

static BOOL WINAPI hook_kernel32_get_thread_context(HANDLE thread, CONTEXT *context)
{
    BOOL result = ((BOOL (WINAPI *)(HANDLE, CONTEXT *))kernel32_exports[THREAD_INDEX_GET].function->target)(thread, context);
    if (!result) return result;
    runtime_thread_record_t *record = runtime_thread_find((uintptr_t)thread);
    if (!record || !handler_thread_uc(record)) return result;
    NTSTATUS status = thread_context(handler_thread_uc(record), (CONTEXT *)context, true);
    if (status < 0) { SetLastError(RtlNtStatusToDosError(status)); return FALSE; }
    return result;
}

static BOOL WINAPI hook_kernel32_set_thread_context(HANDLE thread, const CONTEXT *context)
{
    BOOL result = ((BOOL (WINAPI *)(HANDLE, const CONTEXT *))kernel32_exports[THREAD_INDEX_SET].function->target)(thread, context);
    if (!result) return result;
    runtime_thread_record_t *record = runtime_thread_find((uintptr_t)thread);
    if (!record || !handler_thread_uc(record)) return result;
    NTSTATUS status = thread_context(handler_thread_uc(record), (CONTEXT *)context, false);
    if (status < 0) { SetLastError(RtlNtStatusToDosError(status)); return FALSE; }
    return result;
}

static DWORD WINAPI hook_kernelbase_suspend_thread(HANDLE thread)
{
    DWORD result = ((DWORD (WINAPI *)(HANDLE))kernelbase_exports[THREAD_INDEX_SUSPEND].function->target)(thread);
    if (result != (DWORD)-1) {
        runtime_thread_record_t *record = runtime_thread_find((uintptr_t)thread);
        if (record && handler_thread_uc(record)) context_thread_suspend(record);
    }
    return result;
}

static DWORD WINAPI hook_kernelbase_resume_thread(HANDLE thread)
{
    runtime_thread_record_t *record = runtime_thread_find((uintptr_t)thread);
    if (record && handler_thread_uc(record)) context_thread_resume(record);
    DWORD result = ((DWORD (WINAPI *)(HANDLE))kernelbase_exports[THREAD_INDEX_RESUME].function->target)(thread);
    return result;
}

static BOOL WINAPI hook_kernelbase_get_thread_context(HANDLE thread, CONTEXT *context)
{
    BOOL result = ((BOOL (WINAPI *)(HANDLE, CONTEXT *))kernelbase_exports[THREAD_INDEX_GET].function->target)(thread, context);
    if (!result) return result;
    runtime_thread_record_t *record = runtime_thread_find((uintptr_t)thread);
    if (!record || !handler_thread_uc(record)) return result;
    NTSTATUS status = thread_context(handler_thread_uc(record), (CONTEXT *)context, true);
    if (status < 0) { SetLastError(RtlNtStatusToDosError(status)); return FALSE; }
    return result;
}

static BOOL WINAPI hook_kernelbase_set_thread_context(HANDLE thread, const CONTEXT *context)
{
    BOOL result = ((BOOL (WINAPI *)(HANDLE, const CONTEXT *))kernelbase_exports[THREAD_INDEX_SET].function->target)(thread, context);
    if (!result) return result;
    runtime_thread_record_t *record = runtime_thread_find((uintptr_t)thread);
    if (!record || !handler_thread_uc(record)) return result;
    NTSTATUS status = thread_context(handler_thread_uc(record), (CONTEXT *)context, false);
    if (status < 0) { SetLastError(RtlNtStatusToDosError(status)); return FALSE; }
    return result;
}
#endif
HANDLER_LOCAL NTSTATUS NTAPI hook_ntdll_nt_suspend_thread(HANDLE thread, PULONG previous_count)
{
    NTSTATUS result = ((NTSTATUS (NTAPI *)(HANDLE, PULONG))HANDLER_ORIGINAL(NtSuspendThread, ntdll_exports[THREAD_NT_SUSPEND]))(thread, previous_count);
    if (result >= 0) {
        runtime_thread_record_t *record = runtime_thread_find((uintptr_t)thread);
        if (record && handler_thread_uc(record)) context_thread_suspend(record);
    }
    return result;
}
HANDLER_LOCAL NTSTATUS NTAPI hook_ntdll_nt_resume_thread(HANDLE thread, PULONG previous_count)
{
    runtime_thread_record_t *record = runtime_thread_find((uintptr_t)thread);
    if (record && handler_thread_uc(record)) context_thread_resume(record);
    NTSTATUS result = ((NTSTATUS (NTAPI *)(HANDLE, PULONG))HANDLER_ORIGINAL(NtResumeThread, ntdll_exports[THREAD_NT_RESUME]))(thread, previous_count);
    return result;
}
HANDLER_LOCAL NTSTATUS NTAPI hook_ntdll_nt_get_context_thread(HANDLE thread, PCONTEXT context)
{
    NTSTATUS result = ((nt_context_t)HANDLER_ORIGINAL(NtGetContextThread, ntdll_exports[THREAD_NT_GET]))(thread, context);
    if (result < 0) return result;
    runtime_thread_record_t *record = runtime_thread_find((uintptr_t)thread);
    if (!record || !handler_thread_uc(record)) return result;
    return thread_context(handler_thread_uc(record), context, true);
}
HANDLER_LOCAL NTSTATUS NTAPI hook_ntdll_nt_set_context_thread(HANDLE thread, PCONTEXT context)
{
    NTSTATUS result = ((nt_context_t)HANDLER_ORIGINAL(NtSetContextThread, ntdll_exports[THREAD_NT_SET]))(thread, context);
    if (result < 0) return result;
    runtime_thread_record_t *record = runtime_thread_find((uintptr_t)thread);
    if (!record || !handler_thread_uc(record)) return result;
    return thread_context(handler_thread_uc(record), context, false);
}
#if !defined(WINUC_WOW64_NATIVE)
HANDLER_LOCAL PVOID NTAPI hook_ntdll_rtl_add_veh(ULONG first, PVECTORED_EXCEPTION_HANDLER handler)
{
    PVOID result = ((PVOID (NTAPI *)(ULONG, PVECTORED_EXCEPTION_HANDLER))HANDLER_ORIGINAL(RtlAddVectoredExceptionHandler, ntdll_exports[THREAD_ADD_VEH]))(first, handler);
    if (result && first) runtime_veh_rehead();
    return result;
}
#endif
#if !defined(WINUC_WOW64_NATIVE)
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
#endif
HANDLER_INSTRUCTION_ENTRY(thread_nt_suspend_thread_instruction,
    hook_ntdll_nt_suspend_thread, (HANDLE thread, PULONG previous_count), 2, 0)
HANDLER_INSTRUCTION_ENTRY(thread_nt_resume_thread_instruction,
    hook_ntdll_nt_resume_thread, (HANDLE thread, PULONG previous_count), 2, 0)
HANDLER_INSTRUCTION_ENTRY(thread_nt_get_context_thread_instruction,
    hook_ntdll_nt_get_context_thread, (HANDLE thread, PCONTEXT context), 2, 0)
HANDLER_INSTRUCTION_ENTRY(thread_nt_set_context_thread_instruction,
    hook_ntdll_nt_set_context_thread, (HANDLE thread, PCONTEXT context), 2, 0)

#if !defined(WINUC_WOW64_NATIVE)
static api_export_define_t ntdll_syscalls[] = {
    API_SYSCALL(NtSuspendThread, thread_nt_suspend_thread_instruction),
    API_SYSCALL(NtResumeThread, thread_nt_resume_thread_instruction),
    API_SYSCALL(NtGetContextThread, thread_nt_get_context_thread_instruction),
    API_SYSCALL(NtSetContextThread, thread_nt_set_context_thread_instruction),
};

API_SYSCALL_MODULE(L"ntdll.dll", ntdll_syscalls);
#endif
