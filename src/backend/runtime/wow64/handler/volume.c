#include "backend/runtime/wow64/native.h"
#include "backend/runtime/api/api.h"
#include "backend/runtime/handler/hardware/hardware.h"
#include "backend/runtime/handler/volume.h"
#include "sigdb_exports.h"
#include <string.h>

enum policy_export {
    POLICY_QUERY_VOLUME,
    POLICY_EXPORT_COUNT,
};
static api_export_define_t policy_ordinary[POLICY_EXPORT_COUNT];

#define POLICY_ORIGINAL(slot, name) ((__typeof__(&name))policy_ordinary[slot].function->target)

typedef struct volume_size {
    LARGE_INTEGER total, available;
    ULONG sectors, bytes;
} volume_size_t;

typedef struct volume_full_size {
    LARGE_INTEGER total, caller_available, available;
    ULONG sectors, bytes;
} volume_full_size_t;

static NTSTATUS NTAPI policy_query_volume(HANDLE file, PIO_STATUS_BLOCK status, PVOID output,
    ULONG length, FS_INFORMATION_CLASS info_class)
{
    union {
        volume_size_t size;
        volume_full_size_t full;
        ULONG sector[7];
    } value = {0};
    ULONG required = 0;
    ULONG bytes = g_hardware_profile.disk_bytes_per_sector;
    ULONG sectors = g_hardware_profile.disk_sectors_per_cluster;
    uint64_t unit = (uint64_t)bytes * sectors;
    switch ((ULONG)info_class) {
    case 3:
        value.size.total.QuadPart = g_hardware_profile.disk_bytes / unit;
        value.size.available.QuadPart = g_hardware_profile.free_disk_bytes / unit;
        value.size.sectors = sectors;
        value.size.bytes = bytes;
        required = sizeof(value.size);
        break;
    case 7:
        value.full.total.QuadPart = g_hardware_profile.disk_bytes / unit;
        value.full.available.QuadPart = value.full.caller_available.QuadPart = g_hardware_profile.free_disk_bytes / unit;
        value.full.sectors = sectors;
        value.full.bytes = bytes;
        required = sizeof(value.full);
        break;
    case 11:
        value.sector[0] = value.sector[1] = value.sector[2] = value.sector[3] = bytes;
        value.sector[4] = 3;
        required = sizeof(value.sector);
        break;
    default:
        return POLICY_ORIGINAL(POLICY_QUERY_VOLUME, NtQueryVolumeInformationFile)(
            file, status, output, length, info_class);
    }
    NTSTATUS result = length < required ? (NTSTATUS)0xc0000023u : 0;
    status->Status = result;
    status->Information = result ? 0 : required;
    if (!result) memcpy(output, &value, required);
    wow64_native_trace("NtQueryVolumeInformationFile 画像生成：class=%lu，bytes=%llu",
        (ULONG)info_class, (unsigned long long)status->Information);
    return result;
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
