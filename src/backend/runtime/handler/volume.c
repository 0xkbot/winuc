#include "qemu/osdep.h"
#include "uc_priv.h"
#include "../runtime.h"
#include "backend/runtime/handler/hardware/hardware.h"
#include "sigdb_exports.h"
#include <wchar.h>
#include <limits.h>

typedef struct volume_size { LARGE_INTEGER total, available; ULONG sectors, bytes; } volume_size_t;
typedef struct volume_full_size { LARGE_INTEGER total, caller_available, available; ULONG sectors, bytes; } volume_full_size_t;
#if !defined(WINUC_WOW64_NATIVE)
static void disk_ex(PULARGE_INTEGER available, PULARGE_INTEGER total, PULARGE_INTEGER free)
{
    if (available) available->QuadPart = g_hardware_profile.free_disk_bytes;
    if (total) total->QuadPart = g_hardware_profile.disk_bytes;
    if (free) free->QuadPart = g_hardware_profile.free_disk_bytes;
    trace_log("GetDiskFreeSpaceEx 画像生成：total=%llu，free=%llu", g_hardware_profile.disk_bytes, g_hardware_profile.free_disk_bytes);
}

static void disk_clusters(LPDWORD sectors_per_cluster, LPDWORD bytes_per_sector, LPDWORD free_clusters, LPDWORD total_clusters)
{
    uint64_t unit = (uint64_t)g_hardware_profile.disk_bytes_per_sector * g_hardware_profile.disk_sectors_per_cluster;
    uint64_t free = g_hardware_profile.free_disk_bytes / unit, total = g_hardware_profile.disk_bytes / unit;
    if (sectors_per_cluster) *sectors_per_cluster = g_hardware_profile.disk_sectors_per_cluster;
    if (bytes_per_sector) *bytes_per_sector = g_hardware_profile.disk_bytes_per_sector;
    if (free_clusters) *free_clusters = free > MAXDWORD ? MAXDWORD : (DWORD)free;
    if (total_clusters) *total_clusters = total > MAXDWORD ? MAXDWORD : (DWORD)total;
    trace_log("GetDiskFreeSpace 画像生成：total_clusters=%llu，free_clusters=%llu", total, free);
}

static api_export_define_t kernel32_exports[4];

static api_export_define_t kernelbase_exports[4];

static api_export_define_t ntdll_exports[1];

static BOOL WINAPI hook_kernel32_get_disk_free_space_ex_w(LPCWSTR directory, PULARGE_INTEGER available, PULARGE_INTEGER total, PULARGE_INTEGER free)
{
    disk_ex(available, total, free);
    return TRUE;
}

static BOOL WINAPI hook_kernel32_get_disk_free_space_w(LPCWSTR root, LPDWORD sectors_per_cluster, LPDWORD bytes_per_sector, LPDWORD free_clusters, LPDWORD total_clusters)
{
    disk_clusters(sectors_per_cluster, bytes_per_sector, free_clusters, total_clusters);
    return TRUE;
}

static BOOL WINAPI hook_kernel32_get_disk_free_space_ex_a(LPCSTR directory, PULARGE_INTEGER available, PULARGE_INTEGER total, PULARGE_INTEGER free)
{
    disk_ex(available, total, free);
    return TRUE;
}

static BOOL WINAPI hook_kernel32_get_disk_free_space_a(LPCSTR root, LPDWORD sectors_per_cluster, LPDWORD bytes_per_sector, LPDWORD free_clusters, LPDWORD total_clusters)
{
    disk_clusters(sectors_per_cluster, bytes_per_sector, free_clusters, total_clusters);
    return TRUE;
}

static BOOL WINAPI hook_kernelbase_get_disk_free_space_ex_w(LPCWSTR directory, PULARGE_INTEGER available, PULARGE_INTEGER total, PULARGE_INTEGER free)
{
    disk_ex(available, total, free);
    return TRUE;
}

static BOOL WINAPI hook_kernelbase_get_disk_free_space_w(LPCWSTR root, LPDWORD sectors_per_cluster, LPDWORD bytes_per_sector, LPDWORD free_clusters, LPDWORD total_clusters)
{
    disk_clusters(sectors_per_cluster, bytes_per_sector, free_clusters, total_clusters);
    return TRUE;
}

static BOOL WINAPI hook_kernelbase_get_disk_free_space_ex_a(LPCSTR directory, PULARGE_INTEGER available, PULARGE_INTEGER total, PULARGE_INTEGER free)
{
    disk_ex(available, total, free);
    return TRUE;
}

static BOOL WINAPI hook_kernelbase_get_disk_free_space_a(LPCSTR root, LPDWORD sectors_per_cluster, LPDWORD bytes_per_sector, LPDWORD free_clusters, LPDWORD total_clusters)
{
    disk_clusters(sectors_per_cluster, bytes_per_sector, free_clusters, total_clusters);
    return TRUE;
}
#endif
HANDLER_LOCAL NTSTATUS WINAPI hook_ntdll_nt_query_volume_information_file(HANDLE file, PIO_STATUS_BLOCK status, PVOID output, ULONG length, FS_INFORMATION_CLASS info_class)
{
    union { volume_size_t size; volume_full_size_t full; ULONG sector[7]; } local = {0};
    ULONG required = 0;
    uint64_t unit = (uint64_t)g_hardware_profile.disk_bytes_per_sector * g_hardware_profile.disk_sectors_per_cluster;
    if (info_class == 3) {
        local.size.total.QuadPart = g_hardware_profile.disk_bytes / unit;
        local.size.available.QuadPart = g_hardware_profile.free_disk_bytes / unit;
        local.size.sectors = g_hardware_profile.disk_sectors_per_cluster;
        local.size.bytes = g_hardware_profile.disk_bytes_per_sector;
        required = sizeof(local.size);
    } else if (info_class == 7) {
        local.full.total.QuadPart = g_hardware_profile.disk_bytes / unit;
        local.full.available.QuadPart = local.full.caller_available.QuadPart = g_hardware_profile.free_disk_bytes / unit;
        local.full.sectors = g_hardware_profile.disk_sectors_per_cluster;
        local.full.bytes = g_hardware_profile.disk_bytes_per_sector;
        required = sizeof(local.full);
    } else if (info_class == 11) {
        local.sector[0] = g_hardware_profile.disk_bytes_per_sector;
        local.sector[1] = local.sector[2] = local.sector[3] = g_hardware_profile.disk_bytes_per_sector;
        local.sector[4] = 3;
        required = sizeof(local.sector);
    } else return ((__typeof__(&NtQueryVolumeInformationFile))(uintptr_t)HANDLER_ORIGINAL(NtQueryVolumeInformationFile, ntdll_exports[0]))(file, status, output, length, info_class);
    NTSTATUS result = length < required ? (NTSTATUS)0xc0000023 : 0;
    status->Status = result;
    status->Information = result ? 0 : required;
    if (!result) memcpy(output, &local, required);
    trace_log("NtQueryVolumeInformationFile 画像生成：class=%lu，bytes=%llu", info_class, (uint64_t)status->Information);
    return result;
}

HANDLER_INSTRUCTION_ENTRY(volume_nt_query_volume_information_file_instruction,
    hook_ntdll_nt_query_volume_information_file, (HANDLE file, PIO_STATUS_BLOCK status, PVOID output, ULONG length, FS_INFORMATION_CLASS info_class), 5, 1)

#if !defined(WINUC_WOW64_NATIVE)
static api_export_define_t ntdll_syscalls[] = { API_SYSCALL(NtQueryVolumeInformationFile, volume_nt_query_volume_information_file_instruction) };

API_SYSCALL_MODULE(L"ntdll.dll", ntdll_syscalls);

static api_export_define_t kernel32_exports[4] = {
    API_EXPORT(GetDiskFreeSpaceExW, hook_kernel32_get_disk_free_space_ex_w),
    API_EXPORT(GetDiskFreeSpaceW, hook_kernel32_get_disk_free_space_w),
    API_EXPORT(GetDiskFreeSpaceExA, hook_kernel32_get_disk_free_space_ex_a),
    API_EXPORT(GetDiskFreeSpaceA, hook_kernel32_get_disk_free_space_a),
};

API_EXPORT_MODULE(L"kernel32.dll", kernel32_exports);

static api_export_define_t kernelbase_exports[4] = {
    API_EXPORT(GetDiskFreeSpaceExW, hook_kernelbase_get_disk_free_space_ex_w),
    API_EXPORT(GetDiskFreeSpaceW, hook_kernelbase_get_disk_free_space_w),
    API_EXPORT(GetDiskFreeSpaceExA, hook_kernelbase_get_disk_free_space_ex_a),
    API_EXPORT(GetDiskFreeSpaceA, hook_kernelbase_get_disk_free_space_a),
};

API_EXPORT_MODULE(L"kernelbase.dll", kernelbase_exports);

static api_export_define_t ntdll_exports[1] = {
    API_EXPORT(NtQueryVolumeInformationFile, hook_ntdll_nt_query_volume_information_file),
};

API_EXPORT_MODULE(L"ntdll.dll", ntdll_exports);
#endif
