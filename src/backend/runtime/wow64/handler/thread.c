#include "backend/runtime/wow64/native.h"
#include "backend/runtime/api/api.h"
#include "backend/runtime/context/context_amd64.h"
#include "backend/runtime/handler/thread_api.h"
#include "backend/runtime/handler/thread_context_amd64.h"
#include "sigdb_exports.h"

API_NT_HANDLERS(THREAD_NT_HANDLERS);

/* Transfer only the requested context groups across the actual ABI buffer boundary. */
static NTSTATUS thread_context(void *uc, CONTEXT *guest, bool output)
{
    DWORD flags = 0;
    NTSTATUS status = thread_context_flags_amd64(guest, &flags);
    if (status < 0) return status;

    runtime_cpu_state_t cpu = {0};
    uint64_t debug[6] = {0};
    bool include_debug = (flags & CONTEXT_DEBUG_REGISTERS) == CONTEXT_DEBUG_REGISTERS;
    wow64_x86_thread_cpu_get(uc, &cpu, output && include_debug ? debug : NULL);

    void *storage = __builtin_alloca(wow64_context_length());
    DWORD local_flags = wow64_context_flags() | CONTEXT_DEBUG_REGISTERS;
    if (output) local_flags &= ~(CONTEXT_XSTATE & ~CONTEXT_AMD64);
    CONTEXT *local = wow64_context_initialize_storage(storage, local_flags);
    if (output) {
        context_amd64_write(&cpu, local);
        return thread_context_copy_amd64(wow64_rtl_copy_context, guest, local, flags,
            include_debug ? debug : NULL, &cpu);
    }

    status = thread_context_copy_amd64(wow64_rtl_copy_context, local, guest, flags, NULL, NULL);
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

/* ntdll: Install the target GUEST state only after the real NT suspension. */
static NTSTATUS NTAPI hook_ntdll_nt_suspend_thread(HANDLE thread, PULONG previous_count)
{
    NTSTATUS result = hook_ntdll_nt_suspend_thread_original()(thread, previous_count);
    if (result >= 0) wow64_x86_thread_suspend(thread);
    return result;
}

/* ntdll: Restore the target HOST state before the real NT resume. */
static NTSTATUS NTAPI hook_ntdll_nt_resume_thread(HANDLE thread, PULONG previous_count)
{
    wow64_x86_thread_resume(thread);
    return hook_ntdll_nt_resume_thread_original()(thread, previous_count);
}

/* ntdll: Complete the real NT query before overlaying the target Uc's requested groups. */
static NTSTATUS NTAPI hook_ntdll_nt_get_context_thread(HANDLE thread, PCONTEXT context)
{
    NTSTATUS result = hook_ntdll_nt_get_context_thread_original()(thread, context);
    if (result < 0) return result;
    void *uc = wow64_x86_thread_uc(thread);
    if (!uc) return result;
    NTSTATUS status = thread_context(uc, context, true);
    return status < 0 ? status : result;
}

/* ntdll: Complete the real NT request before committing requested groups to the target Uc. */
static NTSTATUS NTAPI hook_ntdll_nt_set_context_thread(HANDLE thread, PCONTEXT context)
{
    NTSTATUS result = hook_ntdll_nt_set_context_thread_original()(thread, context);
    if (result < 0) return result;
    void *uc = wow64_x86_thread_uc(thread);
    if (!uc) return result;
    NTSTATUS status = thread_context(uc, context, false);
    return status < 0 ? status : result;
}
