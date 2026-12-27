#pragma once

#include <winternl.h>

#if !defined(_INC__MINGW_H)
/* The Windows user-mode SDK omits these volume query declarations. */
typedef enum _FSINFOCLASS {
    FileFsVolumeInformation = 1,
    FileFsLabelInformation,
    FileFsSizeInformation,
    FileFsDeviceInformation,
    FileFsAttributeInformation,
    FileFsControlInformation,
    FileFsFullSizeInformation,
    FileFsObjectIdInformation,
    FileFsDriverPathInformation,
    FileFsVolumeFlagsInformation,
    FileFsSectorSizeInformation,
    FileFsDataCopyInformation,
    FileFsMetadataSizeInformation,
    FileFsFullSizeInformationEx,
    FileFsGuidInformation,
    FileFsMaximumInformation
} FS_INFORMATION_CLASS;

/**
 * @brief 按信息类别调用 ntdll 卷查询。
 * @param file 待查询卷的文件句柄。
 * @param status 接收完成状态和实际交付字节数。
 * @param output 卷信息缓冲区。
 * @param length 缓冲区容量，单位为字节。
 * @param info_class 选择查询类别及输出布局。
 * @return 真实 NT 查询状态。
 */
NTSYSAPI NTSTATUS NTAPI NtQueryVolumeInformationFile(HANDLE file,
    PIO_STATUS_BLOCK status, PVOID output, ULONG length, FS_INFORMATION_CLASS info_class);
#endif
