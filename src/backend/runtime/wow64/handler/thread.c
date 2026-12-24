#include "backend/runtime/wow64/native.h"
#include "backend/runtime/api/api.h"
#include "sigdb_exports.h"

NTSYSAPI NTSTATUS NTAPI NtSuspendThread(HANDLE thread, PULONG previous_count);
NTSYSAPI NTSTATUS NTAPI NtResumeThread(HANDLE thread, PULONG previous_count);
NTSYSAPI NTSTATUS NTAPI NtGetContextThread(HANDLE thread, PCONTEXT context);
NTSYSAPI NTSTATUS NTAPI NtSetContextThread(HANDLE thread, PCONTEXT context);

typedef NTSTATUS (NTAPI *nt_suspend_resume_t)(HANDLE, PULONG);
typedef NTSTATUS (NTAPI *nt_context_t)(HANDLE, PCONTEXT);

enum { THREAD_NT_SUSPEND, THREAD_NT_RESUME, THREAD_NT_GET, THREAD_NT_SET };
static api_export_define_t ntdll_exports[4];

static NTSTATUS guest_context_flags(const CONTEXT *guest, DWORD *flags)
{
    __try {
        *flags = *(const volatile DWORD *)&guest->ContextFlags;
    } __except (GetExceptionCode() == (DWORD)0xc0000005u
        || GetExceptionCode() == (DWORD)0xc0000006u
        ? EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH) {
        return (NTSTATUS)0xc0000005u;
    }
    return 0;
}

static NTSTATUS guest_context_copy(CONTEXT *destination, CONTEXT *source, DWORD flags,
    const uint64_t *debug)
{
    __try {
        if (debug) flags &= ~(CONTEXT_DEBUG_REGISTERS & ~CONTEXT_AMD64);
        NTSTATUS status = wow64_rtl_copy_context(destination, flags, source);
        if (status >= 0 && debug) {
            /* Preserve the branch trace fields returned by the original NT call. */
            destination->Dr0 = debug[0];
            destination->Dr1 = debug[1];
            destination->Dr2 = debug[2];
            destination->Dr3 = debug[3];
            destination->Dr6 = debug[4];
            destination->Dr7 = debug[5];
        }
        return status;
    } __except (GetExceptionCode() == (DWORD)0xc0000005u
        || GetExceptionCode() == (DWORD)0xc0000006u
        ? EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH) {
        return (NTSTATUS)0xc0000005u;
    }
}

static NTSTATUS thread_context(void *uc, CONTEXT *guest, bool output)
{
    DWORD flags = 0;
    NTSTATUS status = guest_context_flags(guest, &flags);
    if (status < 0) return status;

    runtime_cpu_state_t cpu = {0};
    uint64_t debug[6] = {0};
    bool include_debug = (flags & CONTEXT_DEBUG_REGISTERS) == CONTEXT_DEBUG_REGISTERS;
    wow64_x86_thread_cpu_get(uc, &cpu, output && include_debug ? debug : NULL);

    void *storage = __builtin_alloca(wow64_context_length());
    CONTEXT *local = wow64_context_initialize_storage(storage,
        wow64_context_flags() | CONTEXT_DEBUG_REGISTERS);
    if (output) {
        wow64_context_guest_export(&cpu, local);
        return guest_context_copy(guest, local, flags, include_debug ? debug : NULL);
    }

    status = guest_context_copy(local, guest, flags, NULL);
    if (status < 0) return status;
    local->ContextFlags &= flags;
    gaddr_t fs_base = cpu.segment[4].base;
    gaddr_t gs_base = cpu.segment[5].base;
    wow64_context_cpu_read(&cpu, local);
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
    wow64_x86_thread_cpu_set(uc, &cpu, include_debug ? debug : NULL);
    return status;
}

static NTSTATUS NTAPI hook_ntdll_nt_suspend_thread(HANDLE thread, PULONG previous_count)
{
    nt_suspend_resume_t original = (nt_suspend_resume_t)ntdll_exports[THREAD_NT_SUSPEND].function->target;
    NTSTATUS result = original(thread, previous_count);
    if (result >= 0) wow64_x86_thread_suspend(thread);
    return result;
}

static NTSTATUS NTAPI hook_ntdll_nt_resume_thread(HANDLE thread, PULONG previous_count)
{
    wow64_x86_thread_resume(thread);
    nt_suspend_resume_t original = (nt_suspend_resume_t)ntdll_exports[THREAD_NT_RESUME].function->target;
    return original(thread, previous_count);
}

static NTSTATUS NTAPI hook_ntdll_nt_get_context_thread(HANDLE thread, PCONTEXT context)
{
    nt_context_t original = (nt_context_t)ntdll_exports[THREAD_NT_GET].function->target;
    NTSTATUS result = original(thread, context);
    if (result < 0) return result;
    void *uc = wow64_x86_thread_uc(thread);
    if (!uc) return result;
    NTSTATUS status = thread_context(uc, context, true);
    return status < 0 ? status : result;
}

static NTSTATUS NTAPI hook_ntdll_nt_set_context_thread(HANDLE thread, PCONTEXT context)
{
    nt_context_t original = (nt_context_t)ntdll_exports[THREAD_NT_SET].function->target;
    NTSTATUS result = original(thread, context);
    if (result < 0) return result;
    void *uc = wow64_x86_thread_uc(thread);
    if (!uc) return result;
    NTSTATUS status = thread_context(uc, context, false);
    return status < 0 ? status : result;
}

static api_export_define_t ntdll_exports[] = {
    API_EXPORT(NtSuspendThread, hook_ntdll_nt_suspend_thread),
    API_EXPORT(NtResumeThread, hook_ntdll_nt_resume_thread),
    API_EXPORT(NtGetContextThread, hook_ntdll_nt_get_context_thread),
    API_EXPORT(NtSetContextThread, hook_ntdll_nt_set_context_thread),
};
API_EXPORT_MODULE(L"ntdll.dll", ntdll_exports);

HANDLER_INSTRUCTION_ENTRY(wow64_nt_suspend_thread_instruction,
    hook_ntdll_nt_suspend_thread, (HANDLE thread, PULONG previous_count), 2, 0)
HANDLER_INSTRUCTION_ENTRY(wow64_nt_resume_thread_instruction,
    hook_ntdll_nt_resume_thread, (HANDLE thread, PULONG previous_count), 2, 0)
HANDLER_INSTRUCTION_ENTRY(wow64_nt_get_context_thread_instruction,
    hook_ntdll_nt_get_context_thread, (HANDLE thread, PCONTEXT context), 2, 0)
HANDLER_INSTRUCTION_ENTRY(wow64_nt_set_context_thread_instruction,
    hook_ntdll_nt_set_context_thread, (HANDLE thread, PCONTEXT context), 2, 0)

static api_export_define_t ntdll_syscalls[] = {
    API_SYSCALL(NtSuspendThread, wow64_nt_suspend_thread_instruction),
    API_SYSCALL(NtResumeThread, wow64_nt_resume_thread_instruction),
    API_SYSCALL(NtGetContextThread, wow64_nt_get_context_thread_instruction),
    API_SYSCALL(NtSetContextThread, wow64_nt_set_context_thread_instruction),
};
API_SYSCALL_MODULE(L"ntdll.dll", ntdll_syscalls);
