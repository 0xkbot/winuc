#include "backend/runtime/wow64/native.h"
#include "backend/runtime/api/api.h"
#include "sigdb_exports.h"

#include "backend/runtime/handler/process_policy.h"

enum policy_export {
    POLICY_QUERY_PROCESS,
    POLICY_EXPORT_COUNT,
};
static api_export_define_t policy_ordinary[POLICY_EXPORT_COUNT];

#define POLICY_ORIGINAL(slot, name) ((__typeof__(&name))policy_ordinary[slot].function->target)

static NTSTATUS NTAPI policy_query_process(HANDLE process, PROCESSINFOCLASS info_class,
    PVOID info, ULONG length, PULONG returned)
{
    return process_query_information(POLICY_ORIGINAL(POLICY_QUERY_PROCESS, NtQueryInformationProcess),
        process, info_class, info, length, returned);
}

HANDLER_INSTRUCTION_ENTRY(policy_query_process_instruction, policy_query_process,
    (HANDLE process, PROCESSINFOCLASS info_class, PVOID info, ULONG length, PULONG returned), 5, 1)

static api_export_define_t policy_ordinary[POLICY_EXPORT_COUNT] = {
    [POLICY_QUERY_PROCESS] = API_EXPORT(NtQueryInformationProcess, policy_query_process),
};
API_EXPORT_MODULE(L"ntdll.dll", policy_ordinary);

static api_export_define_t policy_syscalls[] = {
    API_SYSCALL(NtQueryInformationProcess, policy_query_process_instruction),
};
API_SYSCALL_MODULE(L"ntdll.dll", policy_syscalls);
