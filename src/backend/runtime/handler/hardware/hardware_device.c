#include "hardware.h"
#include <string.h>
#include <winioctl.h>
#include "backend/common/trace.h"
#include "backend/runtime/wow64/common.h"
#include "backend/runtime/wow64/ntdll.h"

/**
 * @brief 按当前系统代码页编码 UTF-16 数据。
 * @param output 存储描述符中的多字节输出位置。
 * @param capacity 该位置起可写字节数。
 * @param written 接收实际写入字节数。
 * @param input 源 UTF-16 数据。
 * @param input_bytes 输入数据字节数。
 * @return 实际 ABI 的 ntdll 编码操作状态。
 */
NTSYSAPI NTSTATUS NTAPI RtlUnicodeToMultiByteN(PCHAR output, ULONG capacity,
    PULONG written, PCWCH input, ULONG input_bytes);

#if defined(WINUC_WOW64_NATIVE)
#include "backend/runtime/wow64/handler/policy.h"
#define HARDWARE_DEVICE_OUTPUT wow64_amd64_hardware_device_output
#else
#define HARDWARE_DEVICE_OUTPUT hardware_device_output
#endif

/**
 * @brief 由磁盘画像容量和扇区几何填写固定介质几何。
 * @param output 接收 DISK_GEOMETRY。
 */
static void geometry(DISK_GEOMETRY *output)
{
    output->Cylinders.QuadPart = (LONGLONG)(hardware_profile.disk_bytes / (hardware_profile.disk_bytes_per_sector
        * hardware_profile.disk_tracks_per_cylinder * hardware_profile.disk_sectors_per_track));
    output->MediaType = FixedMedia; output->TracksPerCylinder = hardware_profile.disk_tracks_per_cylinder;
    output->SectorsPerTrack = hardware_profile.disk_sectors_per_track; output->BytesPerSector = hardware_profile.disk_bytes_per_sector;
}
/**
 * @brief 将画像字段转为系统 ANSI 字符串并追加到存储设备描述符。
 * @param bytes 512 字节的描述符工作区。
 * @param offset 字符串的起始字节偏移。
 * @param text 待追加的 UTF-16 字段，包含字符串终止符。
 * @return 追加该字段后的字节偏移。
 */
static ULONG descriptor_string(BYTE *bytes, ULONG offset, const wchar_t *text)
{
    ULONG count = 0;
    const wchar_t *end = text;
    while (*end) ++end;
    ULONG text_bytes = (ULONG)((end - text + 1) * sizeof(*text));
#if defined(WINUC_WOW64_NATIVE)
    __typeof__(&RtlUnicodeToMultiByteN) convert = wow64_amd64_ntdll_export("RtlUnicodeToMultiByteN");
    NTSTATUS status = convert((char *)bytes + offset, 512 - offset, &count, text, text_bytes);
    if (!NT_SUCCESS(status))
        wow64_amd64_failure("RtlUnicodeToMultiByteN storage status=0x%08lx", (ULONG)status);
#else
    NTSTATUS status = RtlUnicodeToMultiByteN((char *)bytes + offset, 512 - offset, &count, text, text_bytes);
    if (!NT_SUCCESS(status)) trace_failure_fatal("RtlUnicodeToMultiByteN storage status=0x%08lx", (ULONG)status);
#endif
    return offset + count;
}
/**
 * @brief 生成固定存储属性描述符。
 * @param property STORAGE_PROPERTY_QUERY 所请求的属性 ID。
 * @param output 调用者预先清零的描述符工作区。
 * @return 描述符字节数，未覆盖属性返回零。
 */
static ULONG storage_property(ULONG property, BYTE *output)
{
    switch (property) {
    case StorageDeviceProperty: {
        STORAGE_DEVICE_DESCRIPTOR *descriptor = (STORAGE_DEVICE_DESCRIPTOR *)output;
        descriptor->Version = sizeof(*descriptor);
        descriptor->DeviceType = 0;
        descriptor->CommandQueueing = TRUE;
        descriptor->BusType = BusTypeNvme;
        ULONG offset = sizeof(*descriptor);
        descriptor->VendorIdOffset = offset;
        offset = descriptor_string(output, offset, hardware_profile.disk_manufacturer);
        descriptor->ProductIdOffset = offset;
        offset = descriptor_string(output, offset, hardware_profile.disk_model);
        descriptor->ProductRevisionOffset = offset;
        offset = descriptor_string(output, offset, hardware_profile.disk_firmware);
        descriptor->SerialNumberOffset = offset;
        offset = descriptor_string(output, offset, hardware_profile.disk_serial);
        descriptor->Size = offset;
        return offset;
    }
    case StorageAccessAlignmentProperty: {
        STORAGE_ACCESS_ALIGNMENT_DESCRIPTOR *descriptor = (STORAGE_ACCESS_ALIGNMENT_DESCRIPTOR *)output;
        descriptor->Version = sizeof(*descriptor);
        descriptor->Size = sizeof(*descriptor);
        descriptor->BytesPerLogicalSector = hardware_profile.disk_bytes_per_sector;
        descriptor->BytesPerPhysicalSector = hardware_profile.disk_bytes_per_sector;
        return sizeof(*descriptor);
    }
    case StorageAdapterProperty: {
        STORAGE_ADAPTER_DESCRIPTOR *descriptor = (STORAGE_ADAPTER_DESCRIPTOR *)output;
        descriptor->Version = sizeof(*descriptor);
        descriptor->Size = sizeof(*descriptor);
        descriptor->MaximumTransferLength = 1024 * 1024;
        descriptor->MaximumPhysicalPages = 256;
        descriptor->AlignmentMask = 0;
        descriptor->CommandQueueing = TRUE;
        descriptor->BusType = BusTypeNvme;
        descriptor->BusMajorVersion = 1;
        descriptor->BusMinorVersion = 4;
        return sizeof(*descriptor);
    }
    case StorageDeviceSeekPenaltyProperty: {
        DEVICE_SEEK_PENALTY_DESCRIPTOR *descriptor = (DEVICE_SEEK_PENALTY_DESCRIPTOR *)output;
        descriptor->Version = sizeof(*descriptor);
        descriptor->Size = sizeof(*descriptor);
        descriptor->IncursSeekPenalty = FALSE;
        return sizeof(*descriptor);
    }
    default:
        return 0;
    }
}

/**
 * @brief 生成磁盘几何、容量或存储属性应答，并按各布局的容量规则交付结果。
 * @param control 决定应答格式和输入用途的设备 IO 控制码。
 * @param input 供存储属性请求读取的查询数据。
 * @param input_length 输入数据的字节数。
 * @param output 设备应答缓冲区。
 * @param capacity 输出缓冲区容量，单位为字节。
 * @param status 受支持请求的 NT 完成状态输出。
 * @param bytes 受支持请求实际写入的字节数。
 * @return 请求由画像应答时返回 true，其他请求返回 false 交给原 API。
 */
bool HARDWARE_DEVICE_OUTPUT(ULONG control, const void *input, ULONG input_length, void *output, ULONG capacity,
    NTSTATUS *status, uint64_t *bytes)
{
    union { BYTE bytes[512]; DISK_GEOMETRY_EX geometry; STORAGE_READ_CAPACITY capacity; } local = {0};
    ULONG size = 0; bool descriptor = false;
    if (control == IOCTL_DISK_GET_DRIVE_GEOMETRY) { geometry(&local.geometry.Geometry); size = sizeof(DISK_GEOMETRY); }
    else if (control == IOCTL_DISK_GET_DRIVE_GEOMETRY_EX) {
        geometry(&local.geometry.Geometry); local.geometry.DiskSize.QuadPart = (LONGLONG)hardware_profile.disk_bytes;
        size = offsetof(DISK_GEOMETRY_EX, Data);
    } else if (control == IOCTL_DISK_GET_LENGTH_INFO) {
        ((GET_LENGTH_INFORMATION *)local.bytes)->Length.QuadPart = (LONGLONG)hardware_profile.disk_bytes;
        size = sizeof(GET_LENGTH_INFORMATION);
    } else if (control == IOCTL_STORAGE_READ_CAPACITY) {
        local.capacity.Version = sizeof(STORAGE_READ_CAPACITY); local.capacity.Size = sizeof(STORAGE_READ_CAPACITY);
        local.capacity.BlockLength = hardware_profile.disk_bytes_per_sector;
        local.capacity.NumberOfBlocks.QuadPart = (LONGLONG)(hardware_profile.disk_bytes / hardware_profile.disk_bytes_per_sector);
        local.capacity.DiskLength.QuadPart = (LONGLONG)hardware_profile.disk_bytes; size = sizeof(STORAGE_READ_CAPACITY);
    } else if (control == IOCTL_STORAGE_QUERY_PROPERTY) {
        STORAGE_PROPERTY_QUERY query = {0};
        if (input_length < sizeof(query)) return false;
        memcpy(&query, input, offsetof(STORAGE_PROPERTY_QUERY, AdditionalParameters));
        if (query.QueryType != PropertyStandardQuery) return false;
        size = storage_property(query.PropertyId, local.bytes);
        if (!size) return false;
        descriptor = query.PropertyId == StorageDeviceProperty;
    } else return false;
    *bytes = 0;
    if (descriptor && capacity == sizeof(STORAGE_DESCRIPTOR_HEADER)) {
        memcpy(output, local.bytes, capacity); *bytes = capacity; *status = 0;
    } else if (descriptor && capacity < size) {
        memcpy(output, local.bytes, capacity); *bytes = capacity; *status = (NTSTATUS)0x80000005;
    } else if (capacity < size) *status = (NTSTATUS)0xc0000023;
    else { memcpy(output, local.bytes, size); *bytes = size; *status = 0; }
    return true;
}
