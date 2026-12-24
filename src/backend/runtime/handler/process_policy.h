#pragma once

#include "backend/common/common.h"

#if defined(WINUC_WOW64_NATIVE)
#include "backend/runtime/wow64/native.h"
#define process_trace wow64_native_trace
#else
#define process_trace trace_log
#endif

NTSYSAPI NTSTATUS NTAPI NtCompareObjects(HANDLE first, HANDLE second);

enum {
    PROCESS_INFO_DEBUG_PORT = 7,
    PROCESS_INFO_DEBUG_OBJECT_HANDLE = 0x1e,
    PROCESS_INFO_DEBUG_FLAGS = 0x1f
};

static NTSTATUS process_query_information(__typeof__(&NtQueryInformationProcess) original,
    HANDLE process, PROCESSINFOCLASS info_class, PVOID info, ULONG length, PULONG returned)
{
    NTSTATUS result = original(process, info_class, info, length, returned);
    const NTSTATUS port_not_set = (NTSTATUS)0xc0000353u;
    if (!NT_SUCCESS(result) && !((ULONG)info_class == PROCESS_INFO_DEBUG_OBJECT_HANDLE && result == port_not_set))
        return result;

#if defined(WINUC_WOW64_NATIVE)
    __typeof__(&NtCompareObjects) compare = wow64_ntdll_export("NtCompareObjects");
    if (compare(process, WOW64_CURRENT_PROCESS) != 0)
        return result;
#else
    if (NtCompareObjects(process, GetCurrentProcess()) != 0)
        return result;
#endif

    switch ((ULONG)info_class) {
    case PROCESS_INFO_DEBUG_PORT:
        *(ULONG_PTR *)info = 0;
        break;
    case PROCESS_INFO_DEBUG_FLAGS:
        *(ULONG *)info = 1;
        break;
    case PROCESS_INFO_DEBUG_OBJECT_HANDLE:
        *(HANDLE *)info = NULL;
        if (returned)
            *returned = sizeof(HANDLE);
        result = port_not_set;
        break;
    default:
        return result;
    }
    process_trace("NtQueryInformationProcess 反调试改写：class=%u", (unsigned)info_class);
    return result;
}

#undef process_trace
