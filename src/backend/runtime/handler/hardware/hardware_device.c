#include "hardware.h"
#include <string.h>
#include <winioctl.h>

NTSYSAPI NTSTATUS NTAPI RtlUnicodeToMultiByteN(PCHAR output, ULONG capacity,
    PULONG written, PCWCH input, ULONG input_bytes);

#if defined(WINUC_WOW64_NATIVE)
#include "backend/runtime/wow64/native.h"
#include "backend/runtime/wow64/handler/policy.h"
#define hardware_device_output wow64_native_hardware_device_output
#endif

static void geometry(DISK_GEOMETRY *output)
{
    output->Cylinders.QuadPart = (LONGLONG)(g_hardware_profile.disk_bytes / (g_hardware_profile.disk_bytes_per_sector
        * g_hardware_profile.disk_tracks_per_cylinder * g_hardware_profile.disk_sectors_per_track));
    output->MediaType = FixedMedia; output->TracksPerCylinder = g_hardware_profile.disk_tracks_per_cylinder;
    output->SectorsPerTrack = g_hardware_profile.disk_sectors_per_track; output->BytesPerSector = g_hardware_profile.disk_bytes_per_sector;
}
static ULONG descriptor_string(BYTE *bytes, ULONG offset, const wchar_t *text)
{
    ULONG count = 0;
    const wchar_t *end = text;
    while (*end) ++end;
    ULONG text_bytes = (ULONG)((end - text + 1) * sizeof(*text));
#if defined(WINUC_WOW64_NATIVE)
    __typeof__(&RtlUnicodeToMultiByteN) convert = wow64_ntdll_export("RtlUnicodeToMultiByteN");
    NTSTATUS status = convert((char *)bytes + offset, 512 - offset, &count, text, text_bytes);
    if (!NT_SUCCESS(status))
        wow64_native_failure("RtlUnicodeToMultiByteN storage status=0x%08lx", (ULONG)status);
#else
    NTSTATUS status = RtlUnicodeToMultiByteN((char *)bytes + offset, 512 - offset, &count, text, text_bytes);
    if (!NT_SUCCESS(status)) common_failure_fatal("RtlUnicodeToMultiByteN storage status=0x%08lx", (ULONG)status);
#endif
    return offset + count;
}
bool hardware_device_output(ULONG control, const void *input, ULONG input_length, void *output, ULONG capacity,
    NTSTATUS *status, uint64_t *bytes)
{
    union { BYTE bytes[512]; DISK_GEOMETRY_EX geometry; STORAGE_READ_CAPACITY capacity; } local = {0};
    ULONG size = 0; bool descriptor = false;
    if (control == IOCTL_DISK_GET_DRIVE_GEOMETRY) { geometry(&local.geometry.Geometry); size = sizeof(DISK_GEOMETRY); }
    else if (control == IOCTL_DISK_GET_DRIVE_GEOMETRY_EX) {
        geometry(&local.geometry.Geometry); local.geometry.DiskSize.QuadPart = (LONGLONG)g_hardware_profile.disk_bytes;
        size = offsetof(DISK_GEOMETRY_EX, Data);
    } else if (control == IOCTL_DISK_GET_LENGTH_INFO) {
        ((GET_LENGTH_INFORMATION *)local.bytes)->Length.QuadPart = (LONGLONG)g_hardware_profile.disk_bytes;
        size = sizeof(GET_LENGTH_INFORMATION);
    } else if (control == IOCTL_STORAGE_READ_CAPACITY) {
        local.capacity.Version = sizeof(STORAGE_READ_CAPACITY); local.capacity.Size = sizeof(STORAGE_READ_CAPACITY);
        local.capacity.BlockLength = g_hardware_profile.disk_bytes_per_sector;
        local.capacity.NumberOfBlocks.QuadPart = (LONGLONG)(g_hardware_profile.disk_bytes / g_hardware_profile.disk_bytes_per_sector);
        local.capacity.DiskLength.QuadPart = (LONGLONG)g_hardware_profile.disk_bytes; size = sizeof(STORAGE_READ_CAPACITY);
    } else if (control == IOCTL_STORAGE_QUERY_PROPERTY) {
        STORAGE_PROPERTY_QUERY query = {0};
        if (input_length < sizeof(query)) return false;
        memcpy(&query, input, offsetof(STORAGE_PROPERTY_QUERY, AdditionalParameters));
        if (query.QueryType != PropertyStandardQuery) return false;
        if (query.PropertyId == StorageDeviceProperty) {
            STORAGE_DEVICE_DESCRIPTOR *d = (STORAGE_DEVICE_DESCRIPTOR *)local.bytes;
            d->Version = sizeof(*d); d->DeviceType = 0; d->CommandQueueing = TRUE; d->BusType = BusTypeNvme;
            ULONG offset = sizeof(*d);
            d->VendorIdOffset = offset; offset = descriptor_string(local.bytes, offset, g_hardware_profile.disk_manufacturer);
            d->ProductIdOffset = offset; offset = descriptor_string(local.bytes, offset, g_hardware_profile.disk_model);
            d->ProductRevisionOffset = offset; offset = descriptor_string(local.bytes, offset, g_hardware_profile.disk_firmware);
            d->SerialNumberOffset = offset; offset = descriptor_string(local.bytes, offset, g_hardware_profile.disk_serial);
            d->Size = offset; size = offset; descriptor = true;
        } else if (query.PropertyId == StorageAccessAlignmentProperty) {
            STORAGE_ACCESS_ALIGNMENT_DESCRIPTOR *d = (STORAGE_ACCESS_ALIGNMENT_DESCRIPTOR *)local.bytes;
            d->Version = sizeof(*d); d->Size = sizeof(*d); d->BytesPerLogicalSector = g_hardware_profile.disk_bytes_per_sector;
            d->BytesPerPhysicalSector = g_hardware_profile.disk_bytes_per_sector; size = sizeof(*d);
        } else if (query.PropertyId == StorageAdapterProperty) {
            STORAGE_ADAPTER_DESCRIPTOR *d = (STORAGE_ADAPTER_DESCRIPTOR *)local.bytes;
            d->Version = sizeof(*d); d->Size = sizeof(*d); d->MaximumTransferLength = 1024 * 1024;
            d->MaximumPhysicalPages = 256; d->AlignmentMask = 0; d->CommandQueueing = TRUE;
            d->BusType = BusTypeNvme; d->BusMajorVersion = 1; d->BusMinorVersion = 4; size = sizeof(*d);
        } else if (query.PropertyId == StorageDeviceSeekPenaltyProperty) {
            DEVICE_SEEK_PENALTY_DESCRIPTOR *d = (DEVICE_SEEK_PENALTY_DESCRIPTOR *)local.bytes;
            d->Version = sizeof(*d); d->Size = sizeof(*d); d->IncursSeekPenalty = FALSE; size = sizeof(*d);
        } else return false;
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
