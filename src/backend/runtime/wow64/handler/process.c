#include "backend/runtime/wow64/native.h"
#include "backend/runtime/api/api.h"
#include "sigdb_exports.h"

NTSYSAPI NTSTATUS NTAPI NtCompareObjects(HANDLE first, HANDLE second);

enum policy_export {
    POLICY_QUERY_PROCESS,
    POLICY_EXPORT_COUNT,
};
static api_export_define_t policy_ordinary[POLICY_EXPORT_COUNT];

#define POLICY_ORIGINAL(slot, name) ((__typeof__(&name))policy_ordinary[slot].function->target)

static NTSTATUS NTAPI policy_query_process(HANDLE process, PROCESSINFOCLASS info_class,
    PVOID info, ULONG length, PULONG returned)
{
    enum { DEBUG_PORT = 7, DEBUG_OBJECT = 0x1e, DEBUG_FLAGS = 0x1f };
    NTSTATUS result = POLICY_ORIGINAL(POLICY_QUERY_PROCESS, NtQueryInformationProcess)(
        process, info_class, info, length, returned);
    if (!NT_SUCCESS(result) && !((ULONG)info_class == DEBUG_OBJECT && (ULONG)result == 0xc0000353u))
        return result;
    __typeof__(&NtCompareObjects) compare = wow64_ntdll_export("NtCompareObjects");
    if (compare(process, WOW64_CURRENT_PROCESS) != 0)
        return result;
    switch ((ULONG)info_class) {
    case DEBUG_PORT:
        *(ULONG_PTR *)info = 0;
        break;
    case DEBUG_FLAGS:
        *(ULONG *)info = 1;
        break;
    case DEBUG_OBJECT:
        *(HANDLE *)info = NULL;
        if (returned) *returned = sizeof(HANDLE);
        result = (NTSTATUS)0xc0000353u;
        break;
    default:
        return result;
    }
    wow64_native_trace("NtQueryInformationProcess 反调试改写：class=%u", (unsigned)info_class);
    return result;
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
