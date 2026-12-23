#include "hardware.h"
#include "../../runtime.h"
#if !defined(_WIN64)
#include "../../wow64/wow64.h"
#endif
#include <string.h>
#include <wchar.h>
#include <stdio.h>
#include <winioctl.h>

NTSYSAPI NTSTATUS NTAPI RtlUnicodeToMultiByteN(PCHAR output, ULONG capacity,
    PULONG written, PCWCH input, ULONG input_bytes);

#if !defined(WINUC_WOW64_NATIVE)
const hardware_profile_t g_hardware_profile = {
    .memory_bytes = 32ULL * 1024 * 1024 * 1024,
    .available_memory_bytes = 24ULL * 1024 * 1024 * 1024,
    .disk_bytes = 2000000000000ULL, .free_disk_bytes = 1000000000000ULL,
    .memory_modules = 2, .memory_speed_mhz = 4800,
    .memory_manufacturer = L"Kingston", .memory_part_number = L"KF548C38BB-16",
    .disk_bytes_per_sector = 512, .disk_sectors_per_cluster = 8,
    .disk_tracks_per_cylinder = 255, .disk_sectors_per_track = 63,
    .disk_manufacturer = L"Samsung",
    .system_manufacturer = L"ASUSTeK COMPUTER INC.", .system_model = L"System Product Name",
    .disk_model = L"Samsung SSD 990 PRO 2TB", .disk_serial = L"S7DNNX0W000001", .disk_firmware = L"4B2QJXD7",
    .performance_cores = 8, .efficiency_cores = 8,
    .performance_threads = 2, .efficiency_threads = 1, /* 共24逻辑处理器。 */
    .cpu_vendor = "GenuineIntel", .cpu_brand = "12th Gen Intel(R) Core(TM) i9-12900K",
    .cpu_signature = 0x00090672, /* family6、model0x97、stepping2。 */
    .cpu_mhz = 3000, .cpu_max_mhz = 5200, .cpu_bus_mhz = 100,
    .cpuid_max_basic = 0x1F, .cpuid_max_extended = 0x80000008,
    .gpu = L"NVIDIA GeForce RTX 4090", .gpu_vendor_id = 0x10DE, .gpu_device_id = 0x2684,
    .gpu_subsystem_id = 0x16E110DE, .gpu_revision = 0xA1,
    .gpu_manufacturer = L"NVIDIA", .gpu_driver_version = L"32.0.15.6094",
    .gpu_memory_bytes = 24ULL * 1024 * 1024 * 1024,
    .temperature_tenths = 450, .fan_rpm = 1200, .cache_line_bytes = 64,
    /* scope、type、level、bytes、ways、sharing_cores。 */
    .caches = {
        { HW_CACHE_PERFORMANCE, CacheData,        1, 48 * 1024,        12, 1 },
        { HW_CACHE_PERFORMANCE, CacheInstruction, 1, 32 * 1024,         8, 1 },
        { HW_CACHE_PERFORMANCE, CacheUnified,     2, 1280 * 1024,      10, 1 },
        { HW_CACHE_EFFICIENCY,  CacheData,        1, 32 * 1024,         8, 1 },
        { HW_CACHE_EFFICIENCY,  CacheInstruction, 1, 64 * 1024,         8, 1 },
        { HW_CACHE_EFFICIENCY,  CacheUnified,     2, 2 * 1024 * 1024,  16, 4 },
        { HW_CACHE_PACKAGE,     CacheUnified,     3, 30 * 1024 * 1024, 12, 16 }
    }
};

static unsigned id_bits(unsigned count)
{
    unsigned bits = 0;
    while ((1u << bits) < count) ++bits;
    return bits;
}

static unsigned smt_bits(void) { return id_bits(g_hardware_profile.performance_threads); }

static unsigned core_bits(void)
{
    return id_bits(g_hardware_profile.performance_cores + g_hardware_profile.efficiency_cores);
}
#endif
const hardware_cache_profile_t *hardware_scope_l2(hardware_cache_scope_t scope)
{
    for (unsigned i = 0; i < 7; ++i)
        if (g_hardware_profile.caches[i].scope == scope && g_hardware_profile.caches[i].level == 2)
            return &g_hardware_profile.caches[i];
    __builtin_unreachable();
}
#if !defined(WINUC_WOW64_NATIVE)
static void cpuid_cache(unsigned sub, unsigned out[4])
{
    if (sub >= 4) return;
    const hardware_cache_profile_t *c = &g_hardware_profile.caches[sub == 3 ? 6 : sub];
    unsigned type = c->type == CacheData ? 1 : c->type == CacheInstruction ? 2 : 3;
    unsigned sharing = sub == 3 ? (1u << (smt_bits() + core_bits())) : (1u << smt_bits());
    out[0] = type | (c->level << 5) | 0x100 | ((sharing - 1) << 14)
        | ((g_hardware_profile.performance_cores + g_hardware_profile.efficiency_cores - 1) << 26);
    out[1] = (g_hardware_profile.cache_line_bytes - 1) | ((c->ways - 1) << 22);
    out[2] = c->bytes / (c->ways * g_hardware_profile.cache_line_bytes) - 1;
    out[3] = sub == 3 ? 4 : 0;
}

static void cpuid_topology(unsigned sub, unsigned out[4])
{
    out[2] = sub;
    if (sub == 0) {
        out[0] = smt_bits(); out[1] = g_hardware_profile.performance_threads; out[2] |= 0x100;
    } else if (sub == 1) {
        out[0] = smt_bits() + core_bits(); out[1] = hardware_logical_processors(); out[2] |= 0x200;
    }
}

void hardware_cpuid(unsigned leaf, unsigned sub, unsigned *regs)
{
    if ((leaf > g_hardware_profile.cpuid_max_basic && leaf < 0x80000000u)
        || leaf > g_hardware_profile.cpuid_max_extended) {
        leaf = g_hardware_profile.cpuid_max_basic;
        runtime_host_tls_t *tls = common_thread_tls();
        uc_win_x86_cpuid(tls->record->runtime_thread_uc, leaf, sub, regs);
    }
    unsigned model[4] = {regs[0], regs[1], regs[2], regs[3]};
    unsigned host[4] = {0};
    __asm__ volatile("cpuid" : "=a"(host[0]), "=b"(host[1]), "=c"(host[2]), "=d"(host[3]) : "a"(leaf), "c"(sub));
    memset(regs, 0, 4 * sizeof(*regs));
    switch (leaf) {
    case 0:
        regs[0] = g_hardware_profile.cpuid_max_basic;
        memcpy(&regs[1], g_hardware_profile.cpu_vendor, 4);
        memcpy(&regs[3], g_hardware_profile.cpu_vendor + 4, 4);
        memcpy(&regs[2], g_hardware_profile.cpu_vendor + 8, 4);
        break;
    case 1:
        regs[0] = g_hardware_profile.cpu_signature;
        regs[1] = (hardware_logical_processors() << 16) | ((g_hardware_profile.cache_line_bytes / 8) << 8);
        regs[2] = model[2] & host[2] & ~((1u << 31) | (1u << 28) | (1u << 12) | (1u << 29));
        regs[3] = (model[3] & host[3]) | (1u << 28);
        break;
    case 2: regs[0] = 0x00feff01; regs[1] = 0xf0; break;
    case 4: cpuid_cache(sub, regs); break;
    case 7:
        for (unsigned i = 0; i < 4; ++i) regs[i] = model[i] & host[i];
        if (sub == 0) {
            regs[0] = model[0];
            regs[1] &= ~((1u << 5) | (1u << 16) | (1u << 17) | (1u << 21) | (1u << 26)
                | (1u << 27) | (1u << 28) | (1u << 30) | (1u << 31));
            regs[2] &= ~((1u << 1) | (1u << 6) | (1u << 11) | (1u << 12) | (1u << 14));
            regs[3] &= ~((1u << 2) | (1u << 3) | (1u << 8) | (1u << 23));
        } else if (sub == 1) regs[0] &= ~((1u << 4) | (1u << 5));
        break;
    case 0xb: case 0x1f: cpuid_topology(sub, regs); break;
    case 0xd:
        memcpy(regs, model, sizeof(model));
        if (sub == 0) { regs[0] &= host[0]; regs[3] &= host[3]; }
        else if (sub == 1) { regs[0] &= host[0]; regs[2] &= host[2]; regs[3] &= host[3]; }
        break;
    case 0x15: regs[0] = 1; regs[1] = g_hardware_profile.cpu_mhz; regs[2] = 1000000; break;
    case 0x16: regs[0] = g_hardware_profile.cpu_mhz; regs[1] = g_hardware_profile.cpu_max_mhz; regs[2] = g_hardware_profile.cpu_bus_mhz; break;
    case 0x1a: regs[0] = 0x40000000; break;
    case 0x80000000: regs[0] = g_hardware_profile.cpuid_max_extended; break;
    case 0x80000001:
        regs[2] = model[2] & host[2]; regs[3] = model[3] & host[3];
        regs[2] &= ~((1u << 11) | (1u << 16));
        break;
    case 0x80000002: case 0x80000003: case 0x80000004:
        memcpy(regs, g_hardware_profile.cpu_brand + (leaf - 0x80000002) * 16, 16); break;
    case 0x80000006:
        regs[2] = ((hardware_scope_l2(HW_CACHE_PERFORMANCE)->bytes / 1024) << 16) | 0x7000 | g_hardware_profile.cache_line_bytes; break;
    case 0x80000007: regs[3] = 1u << 8; break;
    case 0x80000008:
        regs[0] = model[0]; regs[1] = model[1] & host[1]; regs[3] = model[3] & host[3]; break;
    }
}

void hardware_query_cpuid(unsigned leaf, unsigned sub, unsigned *regs)
{
    runtime_host_tls_t *tls = common_thread_tls();
    uc_win_x86_cpuid(tls->record->runtime_thread_uc, leaf, sub, regs);
    hardware_cpuid(leaf, sub, regs);
}

static const struct { DWORD feature; unsigned leaf, reg, bit; } instructions[] = {
    {PF_COMPARE_EXCHANGE_DOUBLE, 1, 3, 8}, {PF_MMX_INSTRUCTIONS_AVAILABLE, 1, 3, 23},
    {PF_XMMI_INSTRUCTIONS_AVAILABLE, 1, 3, 25}, {PF_XMMI64_INSTRUCTIONS_AVAILABLE, 1, 3, 26},
    {PF_3DNOW_INSTRUCTIONS_AVAILABLE, 0x80000001, 3, 31}, {PF_RDTSC_INSTRUCTION_AVAILABLE, 1, 3, 4},
    {PF_PAE_ENABLED, 1, 3, 6}, {PF_SSE3_INSTRUCTIONS_AVAILABLE, 1, 2, 0},
    {PF_COMPARE_EXCHANGE128, 1, 2, 13}, {PF_COMPARE64_EXCHANGE128, 1, 2, 13},
    {PF_CHANNELS_ENABLED, 1, 2, 3}, {PF_XSAVE_ENABLED, 1, 2, 26},
    {PF_RDWRFSGSBASE_AVAILABLE, 7, 1, 0}, {PF_FASTFAIL_AVAILABLE, 1, 3, 0},
    {PF_NX_ENABLED, 0x80000001, 3, 20}, {PF_RDRAND_INSTRUCTION_AVAILABLE, 1, 2, 30},
    {PF_RDTSCP_INSTRUCTION_AVAILABLE, 0x80000001, 3, 27}, {PF_RDPID_INSTRUCTION_AVAILABLE, 7, 2, 22},
    {PF_SSSE3_INSTRUCTIONS_AVAILABLE, 1, 2, 9}, {PF_SSE4_1_INSTRUCTIONS_AVAILABLE, 1, 2, 19},
    {PF_SSE4_2_INSTRUCTIONS_AVAILABLE, 1, 2, 20}, {PF_AVX_INSTRUCTIONS_AVAILABLE, 1, 2, 28},
    {PF_AVX2_INSTRUCTIONS_AVAILABLE, 7, 1, 5}, {PF_AVX512F_INSTRUCTIONS_AVAILABLE, 7, 1, 16},
};

BOOL hardware_processor_feature(DWORD feature)
{
    if (!IsProcessorFeaturePresent(feature)) return FALSE;
    for (unsigned i = 0; i < sizeof(instructions) / sizeof(instructions[0]); ++i) {
        if (instructions[i].feature == feature) {
            if (feature == PF_FASTFAIL_AVAILABLE) return TRUE;
            unsigned regs[4] = {0}; hardware_query_cpuid(instructions[i].leaf, 0, regs);
            return (regs[instructions[i].reg] & (1u << instructions[i].bit)) != 0;
        }
    }
    return IsProcessorFeaturePresent(feature);
}

void hardware_init(void)
{
    BYTE *teb = (BYTE *)NtCurrentTeb();
#if defined(_WIN64)
    BYTE *peb = NULL; memcpy(&peb, teb + 0x60, sizeof(peb));
    *(ULONG *)(peb + 0xb8) = hardware_logical_processors();
#else
    BYTE *peb = NULL; memcpy(&peb, teb + 0x30, sizeof(peb));
    *(ULONG *)(peb + 0x64) = hardware_logical_processors();
    LONG offset = 0; memcpy(&offset, teb + 0xfdc, sizeof(offset));
    uint64_t native_peb = 0; memcpy(&native_peb, teb + offset + 0x60, sizeof(native_peb));
    ULONG processors = hardware_logical_processors();
    wow64_memory_write(native_peb + 0xb8, &processors, sizeof(processors));
#endif
}
#endif
char *hardware_utf8(const wchar_t *text)
{
    uint64_t count = wcslen(text), at = 0;
    char *out = common_alloc(count * 6 + 1);
    for (uint64_t i = 0; i < count; ++i) {
        unsigned code = (uint16_t)text[i];
        if (code >= 0xd800 && code <= 0xdbff && i + 1 < count
            && (uint16_t)text[i + 1] >= 0xdc00 && (uint16_t)text[i + 1] <= 0xdfff) {
            code = 0x10000 + ((code - 0xd800) << 10) + ((uint16_t)text[++i] - 0xdc00);
        } else if (code >= 0xd800 && code <= 0xdfff) {
            static const char hex[] = "0123456789ABCDEF";
            out[at++] = '\\'; out[at++] = 'u';
            for (int shift = 12; shift >= 0; shift -= 4) out[at++] = hex[(code >> shift) & 15];
            continue;
        }
        if (code < 0x80) out[at++] = (char)code;
        else if (code < 0x800) {
            out[at++] = (char)(0xc0 | (code >> 6)); out[at++] = (char)(0x80 | (code & 63));
        } else if (code < 0x10000) {
            out[at++] = (char)(0xe0 | (code >> 12)); out[at++] = (char)(0x80 | ((code >> 6) & 63));
            out[at++] = (char)(0x80 | (code & 63));
        } else {
            out[at++] = (char)(0xf0 | (code >> 18)); out[at++] = (char)(0x80 | ((code >> 12) & 63));
            out[at++] = (char)(0x80 | ((code >> 6) & 63)); out[at++] = (char)(0x80 | (code & 63));
        }
    }
    out[at] = 0;
    return out;
}
void hardware_value_ansi(hardware_value_t *value)
{
    if (value->type != REG_SZ && value->type != REG_EXPAND_SZ && value->type != REG_MULTI_SZ) return;
    char bytes[1024] = {0};
    ULONG count = 0;
    NTSTATUS status = RtlUnicodeToMultiByteN(bytes, sizeof(bytes), &count,
        (const WCHAR *)value->bytes, value->length);
    if (status < 0) common_failure_fatal("RtlUnicodeToMultiByteN status=0x%08lx", (ULONG)status);
    memcpy(value->bytes, bytes, count); value->length = count;
}
void hardware_gpu_id(wchar_t id[128])
{
    _snwprintf(id, 128, L"PCI\\VEN_%04X&DEV_%04X&SUBSYS_%08X&REV_%02X", g_hardware_profile.gpu_vendor_id,
        g_hardware_profile.gpu_device_id, g_hardware_profile.gpu_subsystem_id, g_hardware_profile.gpu_revision);
}
void hardware_disk_id(wchar_t id[128]) { _snwprintf(id, 128, L"SCSI\\Disk%ls", g_hardware_profile.disk_model); }
void hardware_disk_instance_id(wchar_t id[128])
{
    _snwprintf(id, 128, L"SCSI\\Disk%ls\\%ls", g_hardware_profile.disk_model, g_hardware_profile.disk_serial);
}
void hardware_cpu_id(wchar_t id[256])
{
    _snwprintf(id, 256, L"Intel64 Family %u Model %u Stepping %u", hardware_signature_family(), hardware_signature_model(),
        g_hardware_profile.cpu_signature & 15);
}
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
    NTSTATUS status = RtlUnicodeToMultiByteN((char *)bytes + offset, 512 - offset, &count,
        text, (ULONG)((wcslen(text) + 1) * sizeof(WCHAR)));
    if (status < 0) common_failure_fatal("RtlUnicodeToMultiByteN storage status=0x%08lx", (ULONG)status);
    return offset + count;
}
bool hardware_device_output(ULONG control, const void *input, void *output, ULONG capacity,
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
        STORAGE_PROPERTY_QUERY query = {0}; memcpy(&query, input, offsetof(STORAGE_PROPERTY_QUERY, AdditionalParameters));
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
