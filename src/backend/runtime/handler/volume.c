#include "qemu/osdep.h"
#include "uc_priv.h"
#include "backend/runtime/handler/hardware/hardware.h"
#include "sigdb_exports.h"
#include "volume_policy.h"
#include <wchar.h>
#include <limits.h>
#include "backend/common/trace.h"
#include "backend/runtime/api/registration.h"

/**
 * @brief 从磁盘画像填写请求的容量和可用空间字节数。
 * @param available 可选，接收调用者可用字节数。
 * @param total 可选，接收磁盘总字节数。
 * @param free 可选，接收磁盘空闲字节数。
 */
static void disk_ex(PULARGE_INTEGER available, PULARGE_INTEGER total, PULARGE_INTEGER free)
{
    if (available) available->QuadPart = hardware_profile.free_disk_bytes;
    if (total) total->QuadPart = hardware_profile.disk_bytes;
    if (free) free->QuadPart = hardware_profile.free_disk_bytes;
    trace_log("GetDiskFreeSpaceEx 画像生成：total=%llu，free=%llu", hardware_profile.disk_bytes, hardware_profile.free_disk_bytes);
}

/**
 * @brief 从磁盘画像填写扇区几何和 DWORD 范围内的簇数量。
 * @param sectors_per_cluster 可选，接收每簇扇区数。
 * @param bytes_per_sector 可选，接收每扇区字节数。
 * @param free_clusters 可选，接收空闲簇数。
 * @param total_clusters 可选，接收总簇数。
 */
static void disk_clusters(LPDWORD sectors_per_cluster, LPDWORD bytes_per_sector, LPDWORD free_clusters, LPDWORD total_clusters)
{
    uint64_t unit = (uint64_t)hardware_profile.disk_bytes_per_sector * hardware_profile.disk_sectors_per_cluster;
    uint64_t free = hardware_profile.free_disk_bytes / unit, total = hardware_profile.disk_bytes / unit;
    if (sectors_per_cluster) *sectors_per_cluster = hardware_profile.disk_sectors_per_cluster;
    if (bytes_per_sector) *bytes_per_sector = hardware_profile.disk_bytes_per_sector;
    if (free_clusters) *free_clusters = free > MAXDWORD ? MAXDWORD : (DWORD)free;
    if (total_clusters) *total_clusters = total > MAXDWORD ? MAXDWORD : (DWORD)total;
    trace_log("GetDiskFreeSpace 画像生成：total_clusters=%llu，free_clusters=%llu", total, free);
}

/**
 * @brief 为 kernel32 的 UTF-16 查询返回画像容量和可用空间。
 * @param directory 调用者传入的目录路径，固定画像按同一磁盘应答。
 * @param available 可选，接收调用者可用字节数。
 * @param total 可选，接收磁盘总字节数。
 * @param free 可选，接收磁盘空闲字节数。
 * @return 固定应答返回 TRUE。
 */
static BOOL WINAPI hook_kernel32_get_disk_free_space_ex_w(LPCWSTR directory, PULARGE_INTEGER available, PULARGE_INTEGER total, PULARGE_INTEGER free)
{
    disk_ex(available, total, free);
    return TRUE;
}

/**
 * @brief 为 kernel32 的 UTF-16 查询返回画像几何与簇数量。
 * @param root 调用者传入的卷根路径，固定画像按同一磁盘应答。
 * @param sectors_per_cluster 可选，接收每簇扇区数。
 * @param bytes_per_sector 可选，接收每扇区字节数。
 * @param free_clusters 可选，接收空闲簇数。
 * @param total_clusters 可选，接收总簇数。
 * @return 固定应答返回 TRUE。
 */
static BOOL WINAPI hook_kernel32_get_disk_free_space_w(LPCWSTR root, LPDWORD sectors_per_cluster, LPDWORD bytes_per_sector, LPDWORD free_clusters, LPDWORD total_clusters)
{
    disk_clusters(sectors_per_cluster, bytes_per_sector, free_clusters, total_clusters);
    return TRUE;
}

/**
 * @brief 为 kernel32 的 ANSI 查询返回画像容量和可用空间。
 * @param directory 调用者传入的目录路径，固定画像按同一磁盘应答。
 * @param available 可选，接收调用者可用字节数。
 * @param total 可选，接收磁盘总字节数。
 * @param free 可选，接收磁盘空闲字节数。
 * @return 固定应答返回 TRUE。
 */
static BOOL WINAPI hook_kernel32_get_disk_free_space_ex_a(LPCSTR directory, PULARGE_INTEGER available, PULARGE_INTEGER total, PULARGE_INTEGER free)
{
    disk_ex(available, total, free);
    return TRUE;
}

/**
 * @brief 为 kernel32 的 ANSI 查询返回画像几何与簇数量。
 * @param root 调用者传入的卷根路径，固定画像按同一磁盘应答。
 * @param sectors_per_cluster 可选，接收每簇扇区数。
 * @param bytes_per_sector 可选，接收每扇区字节数。
 * @param free_clusters 可选，接收空闲簇数。
 * @param total_clusters 可选，接收总簇数。
 * @return 固定应答返回 TRUE。
 */
static BOOL WINAPI hook_kernel32_get_disk_free_space_a(LPCSTR root, LPDWORD sectors_per_cluster, LPDWORD bytes_per_sector, LPDWORD free_clusters, LPDWORD total_clusters)
{
    disk_clusters(sectors_per_cluster, bytes_per_sector, free_clusters, total_clusters);
    return TRUE;
}

/**
 * @brief 为 kernelbase 的 UTF-16 查询返回画像容量和可用空间。
 * @param directory 调用者传入的目录路径，固定画像按同一磁盘应答。
 * @param available 可选，接收调用者可用字节数。
 * @param total 可选，接收磁盘总字节数。
 * @param free 可选，接收磁盘空闲字节数。
 * @return 固定应答返回 TRUE。
 */
static BOOL WINAPI hook_kernelbase_get_disk_free_space_ex_w(LPCWSTR directory, PULARGE_INTEGER available, PULARGE_INTEGER total, PULARGE_INTEGER free)
{
    disk_ex(available, total, free);
    return TRUE;
}

/**
 * @brief 为 kernelbase 的 UTF-16 查询返回画像几何与簇数量。
 * @param root 调用者传入的卷根路径，固定画像按同一磁盘应答。
 * @param sectors_per_cluster 可选，接收每簇扇区数。
 * @param bytes_per_sector 可选，接收每扇区字节数。
 * @param free_clusters 可选，接收空闲簇数。
 * @param total_clusters 可选，接收总簇数。
 * @return 固定应答返回 TRUE。
 */
static BOOL WINAPI hook_kernelbase_get_disk_free_space_w(LPCWSTR root, LPDWORD sectors_per_cluster, LPDWORD bytes_per_sector, LPDWORD free_clusters, LPDWORD total_clusters)
{
    disk_clusters(sectors_per_cluster, bytes_per_sector, free_clusters, total_clusters);
    return TRUE;
}

/**
 * @brief 为 kernelbase 的 ANSI 查询返回画像容量和可用空间。
 * @param directory 调用者传入的目录路径，固定画像按同一磁盘应答。
 * @param available 可选，接收调用者可用字节数。
 * @param total 可选，接收磁盘总字节数。
 * @param free 可选，接收磁盘空闲字节数。
 * @return 固定应答返回 TRUE。
 */
static BOOL WINAPI hook_kernelbase_get_disk_free_space_ex_a(LPCSTR directory, PULARGE_INTEGER available, PULARGE_INTEGER total, PULARGE_INTEGER free)
{
    disk_ex(available, total, free);
    return TRUE;
}

/**
 * @brief 为 kernelbase 的 ANSI 查询返回画像几何与簇数量。
 * @param root 调用者传入的卷根路径，固定画像按同一磁盘应答。
 * @param sectors_per_cluster 可选，接收每簇扇区数。
 * @param bytes_per_sector 可选，接收每扇区字节数。
 * @param free_clusters 可选，接收空闲簇数。
 * @param total_clusters 可选，接收总簇数。
 * @return 固定应答返回 TRUE。
 */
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
