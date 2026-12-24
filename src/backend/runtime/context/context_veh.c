#include "../runtime.h"
#if !defined(_WIN64)
#include "backend/runtime/wow64/runtime.h"
#endif

static PVOID veh_handle = NULL;
static SRWLOCK veh_lock = SRWLOCK_INIT;

static LONG CALLBACK context_veh(EXCEPTION_POINTERS * info)
{
    const EXCEPTION_RECORD * exception = info->ExceptionRecord;
    CONTEXT * source = info->ContextRecord;
    if (exception->ExceptionCode != EXCEPTION_ACCESS_VIOLATION
        || exception->NumberParameters < 2 || exception->ExceptionInformation[0] != 8)
        return EXCEPTION_CONTINUE_SEARCH;
#if defined(_WIN64)
    gaddr_t pc = source->Rip;
#else
    gaddr_t pc = source->Eip;
#endif
    if (exception->ExceptionInformation[1] != pc) return EXCEPTION_CONTINUE_SEARCH;
    region_info_t region = {0};
    if (!region_lookup(pc, &region) || !region.current_x || region.host_x)
        return EXCEPTION_CONTINUE_SEARCH;
    MEMORY_BASIC_INFORMATION memory = {0};
    if (!VirtualQuery((const void *)(uintptr_t)pc, &memory, sizeof(memory)))
        common_failure_fatal("runtime_failure operation=VirtualQuery(NX) error=%u", (unsigned)GetLastError());
    if (memory.State != MEM_COMMIT || (memory.Protect & PAGE_GUARD)
        || (memory.Protect & (PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY)))
        return EXCEPTION_CONTINUE_SEARCH;
    runtime_host_tls_t * tls = common_host_tls_slot ? common_thread_tls() : &runtime_host_tls_block;
    context_thread_env_t * env = &tls->context;
    DWORD64 xstate = 0;
    if ((source->ContextFlags & CONTEXT_XSTATE) == CONTEXT_XSTATE
        && !GetXStateFeaturesMask(source, &xstate))
        common_failure_fatal("runtime_failure operation=GetXStateFeaturesMask(NX) error=%u", (unsigned)GetLastError());
#if !defined(_WIN64)
    runtime_cpu_state_t * cpu = context_wow64_cpu(env);
    if (cpu) {
        context_read_wow64_x86(cpu, source, source->ContextFlags, xstate);
        source->Eip = (DWORD)(uintptr_t)context_landing;
        source->EFlags &= ~(0x100u | 0x400u);
        return EXCEPTION_CONTINUE_EXECUTION;
    }
#endif
    env->context_nx_flags = context_cpu_read(&env->context_nx_cpu, source, source->ContextFlags, xstate);
#if defined(_WIN64)
    source->Rip = (uintptr_t)context_landing;
#else
    source->Eip = (DWORD)(uintptr_t)context_landing;
#endif
    source->EFlags &= ~(0x100u | 0x400u);
    return EXCEPTION_CONTINUE_EXECUTION;
}

bool context_veh_register(void)
{
    PVOID handle = AddVectoredExceptionHandler(1, context_veh);
    if (!handle) return false;
    veh_handle = handle;
    return true;
}

void runtime_veh_rehead(void)
{
    /* Add/Remove operate only on the backend callback, which never calls guest. */
    AcquireSRWLockExclusive(&veh_lock);
    ULONG removed = RemoveVectoredExceptionHandler(veh_handle);
    DWORD error = GetLastError();
    if (!removed) {
        ReleaseSRWLockExclusive(&veh_lock);
        common_failure_fatal("runtime_failure operation=RemoveVectoredExceptionHandler error=%u", (unsigned)error);
    }
    PVOID handle = AddVectoredExceptionHandler(1, context_veh);
    error = GetLastError();
    if (!handle) {
        ReleaseSRWLockExclusive(&veh_lock);
        common_failure_fatal("runtime_failure operation=AddVectoredExceptionHandler error=%u", (unsigned)error);
    }
    veh_handle = handle;
    ReleaseSRWLockExclusive(&veh_lock);
}
