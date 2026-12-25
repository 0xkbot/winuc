#pragma once

#include <stdint.h>
#include <winternl.h>
#include <evntprov.h>

typedef struct system_application_bounds {
    uintptr_t minimum, maximum;
} system_application_bounds_t;

extern system_application_bounds_t system_application_bounds;

enum { SYSTEM_CLASS_BASIC_INFORMATION = 0x00 };

typedef struct system_basic_information {
    ULONG reserved, timer_resolution, page_size, physical_pages, lowest_page, highest_page, allocation_granularity;
    ULONG_PTR minimum_address, maximum_address;
    KAFFINITY active_mask;
    CCHAR processors;
} system_basic_information_t;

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
