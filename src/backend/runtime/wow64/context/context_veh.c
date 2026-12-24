#include "backend/runtime/wow64/native.h"

static LONG CALLBACK context_veh(EXCEPTION_POINTERS *information)
{
    const EXCEPTION_RECORD *record = information->ExceptionRecord;
    CONTEXT *source = information->ContextRecord;
    if (source->SegCs != wow64_native_cs || record->ExceptionCode != EXCEPTION_ACCESS_VIOLATION
        || record->NumberParameters < 2 || record->ExceptionInformation[0] != 8
        || record->ExceptionInformation[1] != source->Rip)
        return EXCEPTION_CONTINUE_SEARCH;
    region_info_t region = {0};
    if (!wow64_native_region_lookup(source->Rip, &region) || !region.current_x || region.host_x)
        return EXCEPTION_CONTINUE_SEARCH;
    const BYTE *block = wow64_native_tls_module();
    if (!block) return EXCEPTION_CONTINUE_SEARCH;
    MEMORY_BASIC_INFORMATION memory = {0};
    NTSTATUS status = wow64_nt_query_vm(WOW64_CURRENT_PROCESS, (void *)source->Rip,
        0, &memory, sizeof(memory), NULL);
    if (status < 0) {
        wow64_rtl_raise_status(status);
        __builtin_unreachable();
    }
    if (memory.State != MEM_COMMIT || (memory.Protect & (PAGE_GUARD | 0xf0)))
        return EXCEPTION_CONTINUE_SEARCH;
    wow64_context_capture_nx(source, block);
    source->EFlags &= ~(0x100u | 0x400u);
    return EXCEPTION_CONTINUE_EXECUTION;
}

bool wow64_context_veh_register(void)
{
    PVOID (NTAPI *add_veh)(ULONG, PVECTORED_EXCEPTION_HANDLER) =
        wow64_ntdll_export("RtlAddVectoredExceptionHandler");
    return add_veh(1, context_veh) != NULL;
}
