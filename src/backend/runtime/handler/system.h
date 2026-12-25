#pragma once

#include <winternl.h>
#include <evntprov.h>

typedef struct prefix_table {
    SHORT node_type_code;
    SHORT name_length;
    struct prefix_table_entry *next_prefix_tree;
} prefix_table_t;

#if defined(_INC__MINGW_H)
WINBASEAPI BOOL WINAPI GetSystemCpuSetInformation(PSYSTEM_CPU_SET_INFORMATION, ULONG, PULONG, HANDLE, ULONG);
#endif
NTSYSAPI NTSTATUS NTAPI NtQuerySystemInformationEx(SYSTEM_INFORMATION_CLASS, PVOID, ULONG, PVOID, ULONG, PULONG);
NTSYSAPI VOID NTAPI PfxInitialize(prefix_table_t *table);
NTSYSAPI ULONG NTAPI EtwEventRegister(LPCGUID provider, PENABLECALLBACK callback,
    PVOID context, PREGHANDLE handle);
NTSYSAPI ULONG NTAPI EtwEventUnregister(REGHANDLE handle);
