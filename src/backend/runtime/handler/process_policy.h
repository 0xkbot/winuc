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

#define PROCESS_STATUS_PORT_NOT_SET ((NTSTATUS)0xc0000353u)

#define PROCESS_NT_HANDLERS(X) \
    X(QUERY_INFORMATION_PROCESS, NtQueryInformationProcess, hook_ntdll_nt_query_information_process, \
      (HANDLE process, PROCESSINFOCLASS info_class, PVOID info, ULONG length, PULONG returned), 5, 1)

API_NT_HANDLERS(PROCESS_NT_HANDLERS);
#undef PROCESS_NT_HANDLERS

/* Apply the covered debug output to the current process after the real query. */
static NTSTATUS process_write_debug_information(PROCESSINFOCLASS info_class, PVOID info,
    PULONG returned, NTSTATUS result)
{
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
        result = PROCESS_STATUS_PORT_NOT_SET;
        break;
    default:
        return result;
    }
    process_trace("NtQueryInformationProcess 反调试改写：class=%u", (unsigned)info_class);
    return result;
}

/* Keep system status and output for other process objects and information classes. */
static NTSTATUS NTAPI hook_ntdll_nt_query_information_process(HANDLE process,
    PROCESSINFOCLASS info_class, PVOID info, ULONG length, PULONG returned)
{
    NTSTATUS result = hook_ntdll_nt_query_information_process_original()(process, info_class, info, length, returned);
    if (!NT_SUCCESS(result) && !((ULONG)info_class == PROCESS_INFO_DEBUG_OBJECT_HANDLE && result == PROCESS_STATUS_PORT_NOT_SET))
        return result;

#if defined(WINUC_WOW64_NATIVE)
    __typeof__(&NtCompareObjects) compare = wow64_ntdll_export("NtCompareObjects");
    if (compare(process, WOW64_CURRENT_PROCESS) != 0)
        return result;
#else
    if (NtCompareObjects(process, GetCurrentProcess()) != 0)
        return result;
#endif

    return process_write_debug_information(info_class, info, returned, result);
}

#undef PROCESS_STATUS_PORT_NOT_SET
#undef process_trace
