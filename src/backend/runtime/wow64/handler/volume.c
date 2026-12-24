#include "backend/runtime/wow64/native.h"
#include "backend/runtime/api/api.h"
#include "backend/runtime/handler/volume_policy.h"
#include "sigdb_exports.h"
#include <string.h>

enum policy_export {
    POLICY_QUERY_VOLUME,
    POLICY_EXPORT_COUNT,
};
static api_export_define_t policy_ordinary[POLICY_EXPORT_COUNT];

#define POLICY_ORIGINAL(slot, name) ((__typeof__(&name))policy_ordinary[slot].function->target)

static NTSTATUS NTAPI policy_query_volume(HANDLE file, PIO_STATUS_BLOCK status, PVOID output,
    ULONG length, FS_INFORMATION_CLASS info_class)
{
    return volume_query(POLICY_ORIGINAL(POLICY_QUERY_VOLUME, NtQueryVolumeInformationFile),
        file, status, output, length, info_class);
}

HANDLER_INSTRUCTION_ENTRY(policy_query_volume_instruction, policy_query_volume,
    (HANDLE file, PIO_STATUS_BLOCK status, PVOID output, ULONG length, FS_INFORMATION_CLASS info_class), 5, 1)

static api_export_define_t policy_ordinary[POLICY_EXPORT_COUNT] = {
    [POLICY_QUERY_VOLUME] = API_EXPORT(NtQueryVolumeInformationFile, policy_query_volume),
};
API_EXPORT_MODULE(L"ntdll.dll", policy_ordinary);

static api_export_define_t policy_syscalls[] = {
    API_SYSCALL(NtQueryVolumeInformationFile, policy_query_volume_instruction),
};
API_SYSCALL_MODULE(L"ntdll.dll", policy_syscalls);
