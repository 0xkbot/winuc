#pragma once

#include "system.h"
#include "hardware/hardware.h"
#include <string.h>

#if defined(WINUC_WOW64_NATIVE)
#include "backend/runtime/wow64/native.h"
#include "backend/runtime/wow64/handler/policy.h"
#define system_topology_write wow64_native_topology_write
#define system_relation_known wow64_native_relation_known
#define system_processor_mask wow64_native_processor_mask
#define system_trace wow64_native_trace
#else
#define system_topology_write hardware_topology_write
#define system_relation_known hardware_relation_known
#define system_processor_mask hardware_processor_mask
#define system_trace trace_log
#endif

enum {
    SYSTEM_CLASS_BASIC_INFORMATION = 0x00,
    SYSTEM_CLASS_KERNEL_DEBUGGER_INFORMATION = 0x23,
    SYSTEM_CLASS_LOGICAL_PROCESSOR_INFORMATION = 0x49,
    SYSTEM_CLASS_LOGICAL_PROCESSOR_AND_GROUP_INFORMATION = 0x6b
};

typedef struct system_basic_information {
    ULONG reserved, timer_resolution, page_size, physical_pages, lowest_page, highest_page, allocation_granularity;
    ULONG_PTR minimum_address, maximum_address;
    KAFFINITY active_mask;
    CCHAR processors;
} system_basic_information_t;

typedef struct system_kernel_debugger_information {
    BOOLEAN enabled, not_present;
} system_kernel_debugger_information_t;

static NTSTATUS system_write_information(ULONG info_class, const void *value, ULONG required,
    PVOID info, ULONG length, PULONG returned)
{
    if (returned)
        *returned = required;
    if (length < required)
        return (NTSTATUS)0xc0000004u;
    memcpy(info, value, required);
    system_trace("NtQuerySystemInformation 画像生成：class=%lu，bytes=%lu", info_class, required);
    return 0;
}

static NTSTATUS system_write_basic(ULONG_PTR minimum_address, ULONG_PTR maximum_address,
    PVOID info, ULONG length, PULONG returned)
{
    system_basic_information_t value = {0};
    value.timer_resolution = 156250;
    value.page_size = g_page_size;
    value.physical_pages = (ULONG)(g_hardware_profile.memory_bytes / g_page_size);
    value.highest_page = value.physical_pages - 1;
    value.allocation_granularity = g_allocation_granularity;
    value.minimum_address = minimum_address;
    value.maximum_address = maximum_address;
    value.active_mask = (KAFFINITY)system_processor_mask();
    value.processors = (CCHAR)hardware_logical_processors();
    return system_write_information(SYSTEM_CLASS_BASIC_INFORMATION, &value, sizeof(value),
        info, length, returned);
}

static NTSTATUS system_write_debugger(PVOID info, ULONG length, PULONG returned)
{
    system_kernel_debugger_information_t value = {.not_present = TRUE};
    return system_write_information(SYSTEM_CLASS_KERNEL_DEBUGGER_INFORMATION, &value, sizeof(value),
        info, length, returned);
}

static NTSTATUS system_nt_topology(bool extended, LOGICAL_PROCESSOR_RELATIONSHIP relation,
    PVOID info, ULONG length, PULONG returned)
{
    ULONG required = (ULONG)system_topology_write(extended, relation, NULL);
    if (returned)
        *returned = required;
    if (length < required)
        return (NTSTATUS)0xc0000004u;
    system_topology_write(extended, relation, info);
    system_trace("处理器拓扑画像生成：bytes=%lu", required);
    return 0;
}

static NTSTATUS system_nt_query_information_ex(__typeof__(&NtQuerySystemInformationEx) original,
    SYSTEM_INFORMATION_CLASS info_class, PVOID input, ULONG input_length, PVOID info,
    ULONG length, PULONG returned)
{
    if ((ULONG)info_class == SYSTEM_CLASS_LOGICAL_PROCESSOR_AND_GROUP_INFORMATION) {
        LOGICAL_PROCESSOR_RELATIONSHIP relation = *(const LOGICAL_PROCESSOR_RELATIONSHIP *)input;
        if (system_relation_known(relation))
            return system_nt_topology(true, relation, info, length, returned);
    }
    return original(info_class, input, input_length, info, length, returned);
}

#undef system_topology_write
#undef system_relation_known
#undef system_processor_mask
#undef system_trace
