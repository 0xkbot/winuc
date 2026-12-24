#include "backend/runtime/wow64/native.h"
#include "backend/runtime/api/api.h"
#include "backend/runtime/handler/system_policy.h"
#include "sigdb_exports.h"
#include <string.h>

enum policy_export {
    POLICY_QUERY_SYSTEM,
    POLICY_QUERY_SYSTEM_EX,
    POLICY_EXPORT_COUNT,
};
static api_export_define_t policy_ordinary[POLICY_EXPORT_COUNT];

#define POLICY_ORIGINAL(slot, name) ((__typeof__(&name))policy_ordinary[slot].function->target)

static NTSTATUS NTAPI policy_query_system(SYSTEM_INFORMATION_CLASS info_class, PVOID info,
    ULONG length, PULONG returned)
{
    __typeof__(&NtQuerySystemInformation) original = POLICY_ORIGINAL(POLICY_QUERY_SYSTEM, NtQuerySystemInformation);
    switch ((ULONG)info_class) {
    case SYSTEM_CLASS_BASIC_INFORMATION: {
        system_basic_information_t platform = {0};
        NTSTATUS result = original(info_class, &platform, sizeof(platform), NULL);
        if (!NT_SUCCESS(result))
            return result;
        return system_write_basic(platform.minimum_address, platform.maximum_address, info, length, returned);
    }
    case SYSTEM_CLASS_KERNEL_DEBUGGER_INFORMATION:
        return system_write_debugger(info, length, returned);
    case SYSTEM_CLASS_LOGICAL_PROCESSOR_INFORMATION:
        return system_nt_topology(false, RelationAll, info, length, returned);
    default:
        return original(info_class, info, length, returned);
    }
}

static NTSTATUS NTAPI policy_query_system_ex(SYSTEM_INFORMATION_CLASS info_class, PVOID input,
    ULONG input_length, PVOID info, ULONG length, PULONG returned)
{
    return system_nt_query_information_ex(POLICY_ORIGINAL(POLICY_QUERY_SYSTEM_EX, NtQuerySystemInformationEx),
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
