/* 固定磁盘画像：命中查询在当前调用内生成并完成，不提交真实 I/O。 */
#include "hardware.h"
#include "backend/trace/trace.h"
#include <winioctl.h>

#define HW_BUFFER_TOO_SMALL ((NTSTATUS)0xC0000023L)
#define HW_BUFFER_OVERFLOW ((NTSTATUS)0x80000005L)

static void geometry(DISK_GEOMETRY *output)
{
    const hardware_profile_t *p = &g_hardware_profile;
    *output = (DISK_GEOMETRY){.MediaType = FixedMedia,
                              .TracksPerCylinder = p->disk_tracks_per_cylinder,
                              .SectorsPerTrack = p->disk_sectors_per_track,
                              .BytesPerSector = p->disk_bytes_per_sector};
    output->Cylinders.QuadPart =
        p->disk_bytes / ((uint64_t)p->disk_bytes_per_sector * p->disk_tracks_per_cylinder * p->disk_sectors_per_track);
}

/* 字符串来自固定画像，追加到本次局部描述符。 */
static ULONG descriptor_string(BYTE *bytes, ULONG offset, const wchar_t *text)
{
    common_errors_t saved = common_errors_save();
    int length = WideCharToMultiByte(CP_ACP, 0, text, -1, (char *)bytes + offset, 512 - offset, NULL, NULL);
    if (!length)
        common_failure_fatal(&(common_failure_t){.operation = "WideCharToMultiByte", .status = GetLastError()});
    common_errors_restore(saved);
    return offset + (ULONG)length;
}

/* true 表示已生成最终 status / bytes；false 为表外，不写 guest 输出，由 caller 原样调用。
 * 输入先消费至局部结果，允许 input/output 共用缓冲；bytes 是实际交付字节数。 */
bool hardware_device_output(ULONG control, const void *input, void *output, ULONG capacity,
                          NTSTATUS *status, ULONG_PTR *bytes)
{
    union {
        BYTE bytes[512];
        DISK_GEOMETRY_EX geometry;
        STORAGE_READ_CAPACITY capacity;
    } local = {0};
    const hardware_profile_t *p = &g_hardware_profile;
    ULONG length = 0;
    bool descriptor_query = false;
    switch (control) {
    case IOCTL_DISK_GET_DRIVE_GEOMETRY:
        geometry((DISK_GEOMETRY *)local.bytes);
        length = sizeof(DISK_GEOMETRY);
        break;
    case IOCTL_DISK_GET_DRIVE_GEOMETRY_EX:
        geometry(&local.geometry.Geometry);
        local.geometry.DiskSize.QuadPart = p->disk_bytes;
        length = offsetof(DISK_GEOMETRY_EX, Data);
        break;
    case IOCTL_DISK_GET_LENGTH_INFO:
        ((GET_LENGTH_INFORMATION *)local.bytes)->Length.QuadPart = p->disk_bytes;
        length = sizeof(GET_LENGTH_INFORMATION);
        break;
    case IOCTL_STORAGE_READ_CAPACITY:
        local.capacity.Version = sizeof(local.capacity);
        local.capacity.Size = sizeof(local.capacity);
        local.capacity.BlockLength = p->disk_bytes_per_sector;
        local.capacity.NumberOfBlocks.QuadPart = p->disk_bytes / p->disk_bytes_per_sector;
        local.capacity.DiskLength.QuadPart = p->disk_bytes;
        length = sizeof(local.capacity);
        break;
    case IOCTL_STORAGE_QUERY_PROPERTY: {
        const STORAGE_PROPERTY_QUERY *query = input;
        if (query->QueryType != PropertyStandardQuery)
            return false;
        STORAGE_PROPERTY_ID property = query->PropertyId;
        if (property == StorageDeviceProperty) {
            STORAGE_DEVICE_DESCRIPTOR *d = (STORAGE_DEVICE_DESCRIPTOR *)local.bytes;
            d->Version = sizeof(*d);
            d->CommandQueueing = TRUE;
            d->BusType = BusTypeNvme;
            ULONG cursor = sizeof(*d);
            d->VendorIdOffset = cursor;
            cursor = descriptor_string(local.bytes, cursor, p->disk_manufacturer);
            d->ProductIdOffset = cursor;
            cursor = descriptor_string(local.bytes, cursor, p->disk_model);
            d->ProductRevisionOffset = cursor;
            cursor = descriptor_string(local.bytes, cursor, p->disk_firmware);
            d->SerialNumberOffset = cursor;
            cursor = descriptor_string(local.bytes, cursor, p->disk_serial);
            d->Size = cursor;
            length = cursor;
            descriptor_query = true;
        } else if (property == StorageAccessAlignmentProperty) {
            STORAGE_ACCESS_ALIGNMENT_DESCRIPTOR *d = (STORAGE_ACCESS_ALIGNMENT_DESCRIPTOR *)local.bytes;
            d->Version = sizeof(*d);
            d->Size = sizeof(*d);
            d->BytesPerLogicalSector = p->disk_bytes_per_sector;
            d->BytesPerPhysicalSector = p->disk_bytes_per_sector;
            length = sizeof(*d);
        } else if (property == StorageAdapterProperty) {
            STORAGE_ADAPTER_DESCRIPTOR *d = (STORAGE_ADAPTER_DESCRIPTOR *)local.bytes;
            d->Version = sizeof(*d);
            d->Size = sizeof(*d);
            d->BusType = BusTypeNvme;
            d->CommandQueueing = TRUE;
            length = sizeof(*d);
        } else if (property == StorageDeviceSeekPenaltyProperty) {
            DEVICE_SEEK_PENALTY_DESCRIPTOR *d = (DEVICE_SEEK_PENALTY_DESCRIPTOR *)local.bytes;
            d->Version = sizeof(*d);
            d->Size = sizeof(*d);
            d->IncursSeekPenalty = FALSE;
            length = sizeof(*d);
        } else {
            return false;
        }
        break;
    }
    default:
        return false;
    }
    *bytes = 0;
    if (descriptor_query) {
        ULONG copied = capacity < length ? capacity : length;
        memcpy(output, local.bytes, copied);
        *bytes = copied;
        *status = capacity == sizeof(STORAGE_DESCRIPTOR_HEADER) || capacity >= length ? 0 : HW_BUFFER_OVERFLOW;
        return true;
    }
    if (capacity < length) {
        *status = HW_BUFFER_TOO_SMALL;
        return true;
    }
    memcpy(output, local.bytes, length);
    *bytes = length;
    *status = 0;
    return true;
}
