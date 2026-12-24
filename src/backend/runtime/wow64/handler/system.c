#include "backend/runtime/wow64/native.h"
#include "backend/runtime/api/api.h"
#include "backend/runtime/wow64/handler/policy.h"
#include "sigdb_exports.h"
#include <string.h>

NTSYSAPI NTSTATUS NTAPI NtQuerySystemInformationEx(SYSTEM_INFORMATION_CLASS, PVOID, ULONG, PVOID, ULONG, PULONG);

enum policy_export {
    POLICY_QUERY_SYSTEM,
    POLICY_QUERY_SYSTEM_EX,
    POLICY_EXPORT_COUNT,
};
static api_export_define_t policy_ordinary[POLICY_EXPORT_COUNT];

#define POLICY_ORIGINAL(slot, name) ((__typeof__(&name))policy_ordinary[slot].function->target)

typedef struct system_basic_information {
    ULONG reserved, timer_resolution, page_size, physical_pages, lowest_page, highest_page, allocation_granularity;
    ULONG_PTR minimum_address, maximum_address;
    KAFFINITY active_mask;
    CCHAR processors;
} system_basic_information_t;

typedef struct system_kernel_debugger_information {
    BOOLEAN enabled, not_present;
} system_kernel_debugger_information_t;

static NTSTATUS policy_topology(bool extended, LOGICAL_PROCESSOR_RELATIONSHIP relation,
    PVOID info, ULONG length, PULONG returned)
{
    ULONG required = (ULONG)wow64_native_topology_write(extended, relation, NULL);
    if (returned) *returned = required;
    if (length < required) return (NTSTATUS)0xc0000004u;
    wow64_native_topology_write(extended, relation, info);
    wow64_native_trace("处理器拓扑画像生成：bytes=%lu", required);
    return 0;
}

static NTSTATUS NTAPI policy_query_system(SYSTEM_INFORMATION_CLASS info_class, PVOID info,
    ULONG length, PULONG returned)
{
    enum { SYSTEM_BASIC = 0, SYSTEM_DEBUGGER = 0x23, SYSTEM_TOPOLOGY = 0x49 };
    if ((ULONG)info_class == SYSTEM_TOPOLOGY)
        return policy_topology(false, RelationAll, info, length, returned);

    union {
        system_basic_information_t basic;
        system_kernel_debugger_information_t debugger;
    } value = {0};
    __typeof__(&NtQuerySystemInformation) original = POLICY_ORIGINAL(POLICY_QUERY_SYSTEM, NtQuerySystemInformation);
    ULONG required = 0;
    switch ((ULONG)info_class) {
    case SYSTEM_BASIC: {
        system_basic_information_t platform = {0};
        NTSTATUS result = original(info_class, &platform, sizeof(platform), NULL);
        if (!NT_SUCCESS(result)) return result;
        value.basic.timer_resolution = 156250;
        value.basic.page_size = g_page_size;
        value.basic.physical_pages = (ULONG)(g_hardware_profile.memory_bytes / g_page_size);
        value.basic.highest_page = value.basic.physical_pages - 1;
        value.basic.allocation_granularity = g_allocation_granularity;
        value.basic.minimum_address = platform.minimum_address;
        value.basic.maximum_address = platform.maximum_address;
        value.basic.active_mask = (KAFFINITY)wow64_native_processor_mask();
        value.basic.processors = (CCHAR)hardware_logical_processors();
        required = sizeof(value.basic);
        break;
    }
    case SYSTEM_DEBUGGER:
        value.debugger.not_present = TRUE;
        required = sizeof(value.debugger);
        break;
    default:
        return original(info_class, info, length, returned);
    }
    if (returned) *returned = required;
    if (length < required) return (NTSTATUS)0xc0000004u;
    memcpy(info, &value, required);
    wow64_native_trace("NtQuerySystemInformation 画像生成：class=%lu，bytes=%lu", (ULONG)info_class, required);
    return 0;
}

static NTSTATUS NTAPI policy_query_system_ex(SYSTEM_INFORMATION_CLASS info_class, PVOID input,
    ULONG input_length, PVOID info, ULONG length, PULONG returned)
{
    enum { SYSTEM_TOPOLOGY_EX = 0x6b };
    if ((ULONG)info_class == SYSTEM_TOPOLOGY_EX) {
        LOGICAL_PROCESSOR_RELATIONSHIP relation = *(const LOGICAL_PROCESSOR_RELATIONSHIP *)input;
        if (wow64_native_relation_known(relation))
            return policy_topology(true, relation, info, length, returned);
    }
    return POLICY_ORIGINAL(POLICY_QUERY_SYSTEM_EX, NtQuerySystemInformationEx)(
        info_class, input, input_length, info, length, returned);
}

HANDLER_INSTRUCTION_ENTRY(policy_query_system_instruction, policy_query_system,
    (SYSTEM_INFORMATION_CLASS info_class, PVOID info, ULONG length, PULONG returned), 4, 0)
HANDLER_INSTRUCTION_ENTRY(policy_query_system_ex_instruction, policy_query_system_ex,
    (SYSTEM_INFORMATION_CLASS info_class, PVOID input, ULONG input_length, PVOID info, ULONG length, PULONG returned), 6, 2)

static api_export_define_t policy_ordinary[POLICY_EXPORT_COUNT] = {
    [POLICY_QUERY_SYSTEM] = API_EXPORT(NtQuerySystemInformation, policy_query_system),
    [POLICY_QUERY_SYSTEM_EX] = API_EXPORT(NtQuerySystemInformationEx, policy_query_system_ex),
};
API_EXPORT_MODULE(L"ntdll.dll", policy_ordinary);

static api_export_define_t policy_syscalls[] = {
    API_SYSCALL(NtQuerySystemInformation, policy_query_system_instruction),
    API_SYSCALL(NtQuerySystemInformationEx, policy_query_system_ex_instruction),
};
API_SYSCALL_MODULE(L"ntdll.dll", policy_syscalls);
