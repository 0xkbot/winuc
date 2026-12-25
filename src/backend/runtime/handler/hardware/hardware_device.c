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
/* Generate the fixed storage property payload. A zero size leaves the request to Windows. */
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
        offset = descriptor_string(output, offset, g_hardware_profile.disk_manufacturer);
        descriptor->ProductIdOffset = offset;
        offset = descriptor_string(output, offset, g_hardware_profile.disk_model);
        descriptor->ProductRevisionOffset = offset;
        offset = descriptor_string(output, offset, g_hardware_profile.disk_firmware);
        descriptor->SerialNumberOffset = offset;
        offset = descriptor_string(output, offset, g_hardware_profile.disk_serial);
        descriptor->Size = offset;
        return offset;
    }
    case StorageAccessAlignmentProperty: {
        STORAGE_ACCESS_ALIGNMENT_DESCRIPTOR *descriptor = (STORAGE_ACCESS_ALIGNMENT_DESCRIPTOR *)output;
        descriptor->Version = sizeof(*descriptor);
        descriptor->Size = sizeof(*descriptor);
        descriptor->BytesPerLogicalSector = g_hardware_profile.disk_bytes_per_sector;
        descriptor->BytesPerPhysicalSector = g_hardware_profile.disk_bytes_per_sector;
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

/* Select the fixed IO reply and apply its output capacity and partial-copy rules. */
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
