#pragma once

#include "volume.h"
#include "hardware/hardware.h"
#include <string.h>

#if defined(WINUC_WOW64_NATIVE)
#include "backend/runtime/wow64/native.h"
#define volume_trace wow64_native_trace
#else
#define volume_trace trace_log
#endif

typedef struct volume_size {
    LARGE_INTEGER total, available;
    ULONG sectors, bytes;
} volume_size_t;

typedef struct volume_full_size {
    LARGE_INTEGER total, caller_available, available;
    ULONG sectors, bytes;
} volume_full_size_t;

#define VOLUME_NT_HANDLERS(X) \
    X(QUERY_VOLUME_INFORMATION_FILE, NtQueryVolumeInformationFile, hook_ntdll_nt_query_volume_information_file, \
      (HANDLE file, PIO_STATUS_BLOCK status, PVOID output, ULONG length, FS_INFORMATION_CLASS info_class), 5, 1)

API_NT_HANDLERS(VOLUME_NT_HANDLERS);
#undef VOLUME_NT_HANDLERS

/* Finish a fixed volume query and report the bytes actually delivered in the caller's IOSB. */
static NTSTATUS volume_write_information(PIO_STATUS_BLOCK status, PVOID output, ULONG length,
    FS_INFORMATION_CLASS info_class, const void *value, ULONG required)
{
    NTSTATUS result = length < required ? (NTSTATUS)0xc0000023u : 0;
    status->Status = result;
    status->Information = result ? 0 : required;
    if (!result)
        memcpy(output, value, required);
    volume_trace("NtQueryVolumeInformationFile 画像生成：class=%lu，bytes=%llu",
        (ULONG)info_class, (unsigned long long)status->Information);
    return result;
}

/* Choose the fixed size, full-size or sector output. Windows handles other information classes. */
static NTSTATUS NTAPI hook_ntdll_nt_query_volume_information_file(HANDLE file,
    PIO_STATUS_BLOCK status, PVOID output, ULONG length, FS_INFORMATION_CLASS info_class)
{
    ULONG bytes = g_hardware_profile.disk_bytes_per_sector;
    ULONG sectors = g_hardware_profile.disk_sectors_per_cluster;
    uint64_t unit = (uint64_t)bytes * sectors;

    switch ((ULONG)info_class) {
    case 3: {
        volume_size_t value = {0};
        value.total.QuadPart = g_hardware_profile.disk_bytes / unit;
        value.available.QuadPart = g_hardware_profile.free_disk_bytes / unit;
        value.sectors = sectors;
        value.bytes = bytes;
        return volume_write_information(status, output, length, info_class, &value, sizeof(value));
    }
    case 7: {
        volume_full_size_t value = {0};
        value.total.QuadPart = g_hardware_profile.disk_bytes / unit;
        value.available.QuadPart = value.caller_available.QuadPart = g_hardware_profile.free_disk_bytes / unit;
        value.sectors = sectors;
        value.bytes = bytes;
        return volume_write_information(status, output, length, info_class, &value, sizeof(value));
    }
    case 11: {
        const ULONG value[7] = {bytes, bytes, bytes, bytes, 3, 0, 0};
        return volume_write_information(status, output, length, info_class, value, sizeof(value));
    }
    default:
        return hook_ntdll_nt_query_volume_information_file_original()(file, status, output, length, info_class);
    }
}

#undef volume_trace
