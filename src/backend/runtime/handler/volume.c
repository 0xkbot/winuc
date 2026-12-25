#include "qemu/osdep.h"
#include "uc_priv.h"
#include "../runtime.h"
#include "backend/runtime/handler/hardware/hardware.h"
#include "sigdb_exports.h"
#include "volume_policy.h"
#include <wchar.h>
#include <limits.h>

/* Fill the requested byte counts from the disk profile. */
static void disk_ex(PULARGE_INTEGER available, PULARGE_INTEGER total, PULARGE_INTEGER free)
{
    if (available) available->QuadPart = g_hardware_profile.free_disk_bytes;
    if (total) total->QuadPart = g_hardware_profile.disk_bytes;
    if (free) free->QuadPart = g_hardware_profile.free_disk_bytes;
    trace_log("GetDiskFreeSpaceEx 画像生成：total=%llu，free=%llu", g_hardware_profile.disk_bytes, g_hardware_profile.free_disk_bytes);
}

/* Fill the requested cluster counts and geometry in Win32 widths. */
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

/* kernel32: Return profile capacity and free space in bytes for the UTF-16 query. */
static BOOL WINAPI hook_kernel32_get_disk_free_space_ex_w(LPCWSTR directory, PULARGE_INTEGER available, PULARGE_INTEGER total, PULARGE_INTEGER free)
{
    disk_ex(available, total, free);
    return TRUE;
}

/* kernel32: Return profile geometry and free clusters for the UTF-16 query. */
static BOOL WINAPI hook_kernel32_get_disk_free_space_w(LPCWSTR root, LPDWORD sectors_per_cluster, LPDWORD bytes_per_sector, LPDWORD free_clusters, LPDWORD total_clusters)
{
    disk_clusters(sectors_per_cluster, bytes_per_sector, free_clusters, total_clusters);
    return TRUE;
}

/* kernel32: Return profile capacity and free space in bytes for the ANSI query. */
static BOOL WINAPI hook_kernel32_get_disk_free_space_ex_a(LPCSTR directory, PULARGE_INTEGER available, PULARGE_INTEGER total, PULARGE_INTEGER free)
{
    disk_ex(available, total, free);
    return TRUE;
}

/* kernel32: Return profile geometry and free clusters for the ANSI query. */
static BOOL WINAPI hook_kernel32_get_disk_free_space_a(LPCSTR root, LPDWORD sectors_per_cluster, LPDWORD bytes_per_sector, LPDWORD free_clusters, LPDWORD total_clusters)
{
    disk_clusters(sectors_per_cluster, bytes_per_sector, free_clusters, total_clusters);
    return TRUE;
}

/* kernelbase: Return profile capacity and free space in bytes for the UTF-16 query. */
static BOOL WINAPI hook_kernelbase_get_disk_free_space_ex_w(LPCWSTR directory, PULARGE_INTEGER available, PULARGE_INTEGER total, PULARGE_INTEGER free)
{
    disk_ex(available, total, free);
    return TRUE;
}

/* kernelbase: Return profile geometry and free clusters for the UTF-16 query. */
static BOOL WINAPI hook_kernelbase_get_disk_free_space_w(LPCWSTR root, LPDWORD sectors_per_cluster, LPDWORD bytes_per_sector, LPDWORD free_clusters, LPDWORD total_clusters)
{
    disk_clusters(sectors_per_cluster, bytes_per_sector, free_clusters, total_clusters);
    return TRUE;
}

/* kernelbase: Return profile capacity and free space in bytes for the ANSI query. */
static BOOL WINAPI hook_kernelbase_get_disk_free_space_ex_a(LPCSTR directory, PULARGE_INTEGER available, PULARGE_INTEGER total, PULARGE_INTEGER free)
{
    disk_ex(available, total, free);
    return TRUE;
}

/* kernelbase: Return profile geometry and free clusters for the ANSI query. */
static BOOL WINAPI hook_kernelbase_get_disk_free_space_a(LPCSTR root, LPDWORD sectors_per_cluster, LPDWORD bytes_per_sector, LPDWORD free_clusters, LPDWORD total_clusters)
{
    disk_clusters(sectors_per_cluster, bytes_per_sector, free_clusters, total_clusters);
    return TRUE;
}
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
