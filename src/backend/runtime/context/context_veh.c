#include "../runtime.h"

#if defined(WINUC_WOW64_NATIVE)
NTSYSAPI NTSTATUS NTAPI NtQueryVirtualMemory(HANDLE, PVOID, MEMORY_INFORMATION_CLASS,
    PVOID, SIZE_T, SIZE_T *);
NTSYSAPI PVOID NTAPI RtlAddVectoredExceptionHandler(ULONG, PVECTORED_EXCEPTION_HANDLER);
NTSYSAPI ULONG NTAPI RtlRemoveVectoredExceptionHandler(PVOID);
static DWORD context_last_error(void)
{
    DWORD error = 0;
    memcpy(&error, (const BYTE *)NtCurrentTeb() + 0x68, sizeof(error));
    return error;
}
#define GetLastError() context_last_error()
#endif

static PVOID veh_handle = NULL;
static common_leaf_lock_t veh_lock = COMMON_LEAF_LOCK_INIT;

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
#if defined(WINUC_WOW64_NATIVE)
    /* Compatibility faults continue to their original x86 dispatch chain.
     * A native WoW64 working context is not a GUEST AMD64 register source. */
    unsigned attributes = 0;
    __asm__ volatile("lar %1, %0" : "=r"(attributes) : "r"((unsigned)source->SegCs) : "cc");
    if (!(attributes & (1u << 21))) return EXCEPTION_CONTINUE_SEARCH;
#endif
    if (exception->ExceptionInformation[1] != pc) return EXCEPTION_CONTINUE_SEARCH;
    region_info_t region = {0};
    if (!region_lookup(pc, &region) || !region.current_x || region.host_x)
        return EXCEPTION_CONTINUE_SEARCH;
#if defined(WINUC_WOW64_NATIVE)
    MEMORY_BASIC_INFORMATION memory = {0};
    NTSTATUS status = NtQueryVirtualMemory((HANDLE)(intptr_t)-1, (void *)(uintptr_t)pc,
        MemoryBasicInformation, &memory, sizeof(memory), NULL);
    if (status < 0) common_failure_fatal("runtime_failure operation=NtQueryVirtualMemory(NX) status=0x%08x", (unsigned)status);
    if (memory.State != MEM_COMMIT || (memory.Protect & PAGE_GUARD)
        || (memory.Protect & (PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY)))
        return EXCEPTION_CONTINUE_SEARCH;
#else
    MEMORY_BASIC_INFORMATION memory = {0};
    if (!VirtualQuery((const void *)(uintptr_t)pc, &memory, sizeof(memory)))
        common_failure_fatal("runtime_failure operation=VirtualQuery(NX) error=%u", (unsigned)GetLastError());
    if (memory.State != MEM_COMMIT || (memory.Protect & PAGE_GUARD)
        || (memory.Protect & (PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY)))
        return EXCEPTION_CONTINUE_SEARCH;
#endif
    DWORD64 xstate = 0;
#if defined(WINUC_WOW64_NATIVE)
    __declspec(dllimport) uint64_t NTAPI RtlGetExtendedFeaturesMask(void *);
    if ((source->ContextFlags & CONTEXT_XSTATE) == CONTEXT_XSTATE)
        xstate = RtlGetExtendedFeaturesMask(source + 1);
#else
    if ((source->ContextFlags & CONTEXT_XSTATE) == CONTEXT_XSTATE
        && !GetXStateFeaturesMask(source, &xstate))
        common_failure_fatal("runtime_failure operation=GetXStateFeaturesMask(NX) error=%u", (unsigned)GetLastError());
#endif
    /* Prepare on the first owned NX while its SDK source remains borrowed.
     * Pairing and Uc creation stay in the original landing outside VEH. */
    context_env_prepare();
    context_guest_save(source, source->ContextFlags, xstate);
#if defined(_WIN64)
    source->Rip = (uintptr_t)context_landing;
#else
    source->Eip = (DWORD)(uintptr_t)context_landing;
#endif
    source->EFlags &= ~0x100u;
    return EXCEPTION_CONTINUE_EXECUTION;
}

bool context_veh_register(void)
{
#if defined(WINUC_WOW64_NATIVE)
    PVOID handle = RtlAddVectoredExceptionHandler(1, context_veh);
#else
    PVOID handle = AddVectoredExceptionHandler(1, context_veh);
#endif
    if (!handle) return false;
    veh_handle = handle;
    return true;
}

void runtime_veh_rehead(void)
{
    /* Add/Remove operate only on the backend callback, which never calls guest. */
    common_leaf_acquire(&veh_lock);
#if defined(WINUC_WOW64_NATIVE)
    ULONG removed = RtlRemoveVectoredExceptionHandler(veh_handle);
#else
    ULONG removed = RemoveVectoredExceptionHandler(veh_handle);
#endif
    DWORD error = GetLastError();
    if (!removed) {
        common_leaf_release(&veh_lock);
        common_failure_fatal("runtime_failure operation=RemoveVectoredExceptionHandler error=%u", (unsigned)error);
    }
#if defined(WINUC_WOW64_NATIVE)
    PVOID handle = RtlAddVectoredExceptionHandler(1, context_veh);
#else
    PVOID handle = AddVectoredExceptionHandler(1, context_veh);
#endif
    error = GetLastError();
    if (!handle) {
        common_leaf_release(&veh_lock);
        common_failure_fatal("runtime_failure operation=AddVectoredExceptionHandler error=%u", (unsigned)error);
    }
    veh_handle = handle;
    common_leaf_release(&veh_lock);
}
