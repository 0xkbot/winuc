#pragma once

#include "volume.h"
#include "hardware/hardware.h"
#include <string.h>
#include "backend/common/trace.h"
#include "backend/runtime/api/registration.h"
#include "backend/runtime/wow64/common.h"

#if !defined(_WIN64)
#include "backend/runtime/thread.h"
#endif

#if defined(WINUC_WOW64_NATIVE)
#define VOLUME_TRACE wow64_amd64_trace
#else
#define VOLUME_TRACE trace_log
#endif

typedef struct volume_size {
    LARGE_INTEGER total, available;
    ULONG sectors, bytes;
} volume_size_t;

typedef struct volume_full_size {
    LARGE_INTEGER total, caller_available, available;
    ULONG sectors, bytes;
} volume_full_size_t;

/**
 * @brief 提供 NtQueryVolumeInformationFile 的普通登记及指令入口形参。
 * @param X 对该 NT 入口的导出、原型或指令 ABI 展开操作。
 * @details 生成的 hook_ntdll_nt_query_volume_information_file_original 无参，
 * 返回实际 ABI 的普通导出入口。相应的 _instruction 入口从系统调用
 * 现场取出下方原型中的五项参数，再进入同一个卷查询 handler。
 */
#define VOLUME_NT_HANDLERS(X) \
    X(QUERY_VOLUME_INFORMATION_FILE, NtQueryVolumeInformationFile, hook_ntdll_nt_query_volume_information_file, \
      (HANDLE file, PIO_STATUS_BLOCK status, PVOID output, ULONG length, FS_INFORMATION_CLASS info_class), 5, 1)

API_NT_HANDLERS(VOLUME_NT_HANDLERS);
#undef VOLUME_NT_HANDLERS

/**
 * @brief 按 NT 卷查询约定交付固定内容并填写调用者的 IOSB。
 * @param status 接收完成状态与实际写入字节数。
 * @param output 卷信息缓冲区。
 * @param length 缓冲区容量，单位为字节。
 * @param info_class 用于日志的卷信息类别。
 * @param value 待复制的卷信息结构。
 * @param required 完整结构所占字节数。
 * @return 写入成功返回 STATUS_SUCCESS，容量不足返回 STATUS_BUFFER_TOO_SMALL。
 */
static NTSTATUS volume_write_information(PIO_STATUS_BLOCK status, PVOID output, ULONG length,
    FS_INFORMATION_CLASS info_class, const void *value, ULONG required)
{
    NTSTATUS result = length < required ? (NTSTATUS)0xc0000023u : 0;
    status->Status = result;
    status->Information = result ? 0 : required;
    if (!result)
        memcpy(output, value, required);
    VOLUME_TRACE("NtQueryVolumeInformationFile 画像生成：class=%lu，bytes=%llu",
        (ULONG)info_class, (unsigned long long)status->Information);
    return result;
}

/* Geometry is shared by the Win32 and NT result layouts. */
static void volume_cluster_counts(uint64_t *total, uint64_t *available)
{
    uint64_t unit = (uint64_t)hardware_profile.disk_bytes_per_sector * hardware_profile.disk_sectors_per_cluster;
    *total = hardware_profile.disk_bytes / unit;
    *available = hardware_profile.free_disk_bytes / unit;
}

/**
 * @brief 交付固定的卷容量、完整容量或扇区信息，其余类别交给 Windows。
 * @param file 待查询卷的文件句柄。
 * @param status 接收完成状态和实际交付字节数。
 * @param output 卷信息缓冲区。
 * @param length 缓冲区容量，单位为字节。
 * @param info_class 卷信息类别，决定输出布局。
 * @return 画像查询的完成状态或真实调用返回的 NTSTATUS。
 */
static NTSTATUS NTAPI hook_ntdll_nt_query_volume_information_file(HANDLE file,
    PIO_STATUS_BLOCK status, PVOID output, ULONG length, FS_INFORMATION_CLASS info_class)
{
    ULONG bytes = hardware_profile.disk_bytes_per_sector;
    ULONG sectors = hardware_profile.disk_sectors_per_cluster;

    switch ((ULONG)info_class) {
    case 3: {
        volume_size_t value = {0};
        uint64_t total = 0, available = 0;
        volume_cluster_counts(&total, &available);
        value.total.QuadPart = total;
        value.available.QuadPart = available;
        value.sectors = sectors;
        value.bytes = bytes;
        return volume_write_information(status, output, length, info_class, &value, sizeof(value));
    }
    case 7: {
        volume_full_size_t value = {0};
        uint64_t total = 0, available = 0;
        volume_cluster_counts(&total, &available);
        value.total.QuadPart = total;
        value.available.QuadPart = value.caller_available.QuadPart = available;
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

#undef VOLUME_TRACE
