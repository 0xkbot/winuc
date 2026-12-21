#include "hardware.h"
#include <string.h>
#include <wchar.h>
#include <setupapi.h>

/* Hardware directory definitions are immutable; returned directories are borrowed. */
typedef enum hardware_directory {
    HARDWARE_DIRECTORY_CPU, HARDWARE_DIRECTORY_BIOS, HARDWARE_DIRECTORY_GPU_DRIVER,
    HARDWARE_DIRECTORY_GPU_DEVICE, HARDWARE_DIRECTORY_DISK_DEVICE,
} hardware_directory_t;
typedef enum hardware_value_kind {
    REGISTRY_WIDE, REGISTRY_LITERAL, REGISTRY_ANSI, REGISTRY_NUMBER,
    REGISTRY_CPU_ID, REGISTRY_GPU_ID, REGISTRY_DISK_ID,
} hardware_value_kind_t;
typedef struct registry_field {
    const wchar_t *name;
    DWORD type;
    hardware_value_kind_t kind;
    const void *source;
} registry_field_t;
struct hardware_registry_directory {
    uint64_t first, count;
};

NTSYSAPI NTSTATUS NTAPI RtlMultiByteToUnicodeN(PWCH output, ULONG capacity,
    PULONG written, PCCH input, ULONG input_bytes);

static const GUID display_class = {0x4d36e968, 0xe325, 0x11ce, {0xbf,0xc1,0x08,0x00,0x2b,0xe1,0x03,0x18}};
static const GUID disk_class = {0x4d36e967, 0xe325, 0x11ce, {0xbf,0xc1,0x08,0x00,0x2b,0xe1,0x03,0x18}};
static const wchar_t display_class_text[] = L"{4d36e968-e325-11ce-bfc1-08002be10318}";
static const wchar_t disk_class_text[] = L"{4d36e967-e325-11ce-bfc1-08002be10318}";
enum { CPU_FIRST = 0, BIOS_FIRST = 4, GPU_DRIVER_FIRST = 6, GPU_DEVICE_FIRST = 14, DISK_DEVICE_FIRST = 20 };
static const registry_field_t hardware_registry_fields[] = {
    {L"ProcessorNameString", REG_SZ, REGISTRY_ANSI, g_hardware_profile.cpu_brand},
    {L"VendorIdentifier", REG_SZ, REGISTRY_ANSI, g_hardware_profile.cpu_vendor},
    {L"~MHz", REG_DWORD, REGISTRY_NUMBER, &g_hardware_profile.cpu_mhz},
    {L"Identifier", REG_SZ, REGISTRY_CPU_ID, NULL},
    {L"SystemManufacturer", REG_SZ, REGISTRY_WIDE, g_hardware_profile.system_manufacturer},
    {L"SystemProductName", REG_SZ, REGISTRY_WIDE, g_hardware_profile.system_model},
    {L"DriverDesc", REG_SZ, REGISTRY_WIDE, g_hardware_profile.gpu},
    {L"HardwareInformation.AdapterString", REG_BINARY, REGISTRY_WIDE, g_hardware_profile.gpu},
    {L"HardwareInformation.ChipType", REG_BINARY, REGISTRY_WIDE, g_hardware_profile.gpu},
    {L"ProviderName", REG_SZ, REGISTRY_WIDE, g_hardware_profile.gpu_manufacturer},
    {L"DriverVersion", REG_SZ, REGISTRY_WIDE, g_hardware_profile.gpu_driver_version},
    {L"MatchingDeviceId", REG_SZ, REGISTRY_GPU_ID, NULL},
    {L"HardwareInformation.qwMemorySize", REG_QWORD, REGISTRY_NUMBER, &g_hardware_profile.gpu_memory_bytes},
    {L"HardwareInformation.MemorySize", REG_DWORD, REGISTRY_NUMBER, &g_hardware_profile.gpu_memory_bytes},
    {L"DeviceDesc", REG_SZ, REGISTRY_WIDE, g_hardware_profile.gpu},
    {L"FriendlyName", REG_SZ, REGISTRY_WIDE, g_hardware_profile.gpu},
    {L"Mfg", REG_SZ, REGISTRY_WIDE, g_hardware_profile.gpu_manufacturer},
    {L"HardwareID", REG_MULTI_SZ, REGISTRY_GPU_ID, NULL},
    {L"CompatibleIDs", REG_MULTI_SZ, REGISTRY_GPU_ID, NULL},
    {L"ClassGUID", REG_SZ, REGISTRY_LITERAL, display_class_text},
    {L"DeviceDesc", REG_SZ, REGISTRY_WIDE, g_hardware_profile.disk_model},
    {L"FriendlyName", REG_SZ, REGISTRY_WIDE, g_hardware_profile.disk_model},
    {L"Mfg", REG_SZ, REGISTRY_WIDE, g_hardware_profile.disk_manufacturer},
    {L"HardwareID", REG_MULTI_SZ, REGISTRY_DISK_ID, NULL},
    {L"CompatibleIDs", REG_MULTI_SZ, REGISTRY_DISK_ID, NULL},
    {L"ClassGUID", REG_SZ, REGISTRY_LITERAL, disk_class_text},
};
static const hardware_registry_directory_t hardware_directories[] = {
    {CPU_FIRST, 4}, {BIOS_FIRST, 2}, {GPU_DRIVER_FIRST, 8}, {GPU_DEVICE_FIRST, 6}, {DISK_DEVICE_FIRST, 6},
};
static void value_string(hardware_value_t *value, DWORD type, const wchar_t *text)
{
    value->type = type; value->length = (DWORD)((wcslen(text) + 1) * sizeof(wchar_t));
    memcpy(value->bytes, text, value->length);
    if (type == REG_MULTI_SZ) { memset(value->bytes + value->length, 0, sizeof(wchar_t)); value->length += sizeof(wchar_t); }
}
static const wchar_t *path_after(const wchar_t *path, const wchar_t *prefix)
{
    size_t n = wcslen(prefix); return _wcsnicmp(path, prefix, n) == 0 ? path + n : NULL;
}
static bool single_component(const wchar_t *path) { return *path && !wcschr(path, L'\\'); }
static void registry_field_value(const registry_field_t *field, hardware_value_t *value)
{
    wchar_t text[256] = {0};
    switch (field->kind) {
    case REGISTRY_WIDE: case REGISTRY_LITERAL: value_string(value, field->type, field->source); break;
    case REGISTRY_ANSI: {
        ULONG count = 0;
        NTSTATUS status = RtlMultiByteToUnicodeN(text, sizeof(text), &count, field->source,
            (ULONG)(strlen(field->source) + 1));
        if (status < 0) common_failure_fatal("RtlMultiByteToUnicodeN profile status=0x%08lx", (ULONG)status);
        value_string(value, field->type, text); break;
    }
    case REGISTRY_NUMBER: {
        uint64_t number = 0;
        if (field->source == &g_hardware_profile.gpu_memory_bytes) number = g_hardware_profile.gpu_memory_bytes;
        else { DWORD low = 0; memcpy(&low, field->source, sizeof(low)); number = low; }
        value->type = field->type; value->length = field->type == REG_QWORD ? 8 : 4;
        if (field->type == REG_DWORD && number > MAXDWORD) number = MAXDWORD;
        memcpy(value->bytes, &number, value->length); break;
    }
    case REGISTRY_CPU_ID: hardware_cpu_id(text); value_string(value, field->type, text); break;
    case REGISTRY_GPU_ID: hardware_gpu_id(text); value_string(value, field->type, text); break;
    case REGISTRY_DISK_ID: hardware_disk_id(text); value_string(value, field->type, text); break;
    }
}
const hardware_registry_directory_t *hardware_registry_find(const wchar_t *path)
{
    const wchar_t *machine = path_after(path, L"\\REGISTRY\\MACHINE\\");
    if (machine) path = machine;
    const wchar_t *suffix = path_after(path, L"HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\");
    if (suffix && single_component(suffix)) return &hardware_directories[HARDWARE_DIRECTORY_CPU];
    if (!_wcsicmp(path, L"HARDWARE\\DESCRIPTION\\System\\BIOS")) return &hardware_directories[HARDWARE_DIRECTORY_BIOS];
    suffix = path_after(path, L"SYSTEM\\");
    if (!suffix) return NULL;
    const wchar_t *control = path_after(suffix, L"CurrentControlSet\\");
    if (!control && !_wcsnicmp(suffix, L"ControlSet", 10) && wcslen(suffix) >= 14
        && suffix[10] >= L'0' && suffix[10] <= L'9' && suffix[11] >= L'0' && suffix[11] <= L'9'
        && suffix[12] >= L'0' && suffix[12] <= L'9' && suffix[13] == L'\\') control = suffix + 14;
    if (!control) return NULL;
    suffix = path_after(control, L"Control\\Class\\{4d36e968-e325-11ce-bfc1-08002be10318}\\");
    if (suffix && single_component(suffix)) return &hardware_directories[HARDWARE_DIRECTORY_GPU_DRIVER];
    suffix = path_after(control, L"Enum\\");
    if (suffix) {
        wchar_t identity[128] = {0}; hardware_gpu_id(identity); wcscat(identity, L"\\0000");
        if (!_wcsicmp(identity, suffix)) return &hardware_directories[HARDWARE_DIRECTORY_GPU_DEVICE];
        hardware_disk_instance_id(identity);
        if (!_wcsicmp(identity, suffix)) return &hardware_directories[HARDWARE_DIRECTORY_DISK_DEVICE];
    }
    return NULL;
}
uint64_t hardware_registry_count(const hardware_registry_directory_t *directory) { return directory->count; }
bool hardware_registry_value(const hardware_registry_directory_t *directory, const wchar_t *name, hardware_value_t *value)
{
    for (uint64_t i = 0; i < directory->count; ++i) {
        const registry_field_t *field = &hardware_registry_fields[directory->first + i];
        if (!_wcsicmp(name, field->name)) { registry_field_value(field, value); return true; }
    }
    return false;
}
void hardware_registry_at(const hardware_registry_directory_t *directory, uint64_t index,
    const wchar_t **name, hardware_value_t *value)
{
    const registry_field_t *field = &hardware_registry_fields[directory->first + index];
    *name = field->name; registry_field_value(field, value);
}
bool hardware_device_value(const GUID *class_id, DWORD property, hardware_value_t *value)
{
    bool gpu = IsEqualGUID(class_id, &display_class), disk = IsEqualGUID(class_id, &disk_class);
    if (!gpu && !disk) return false;
    uint64_t first = gpu ? GPU_DEVICE_FIRST : DISK_DEVICE_FIRST;
    if (property == SPDRP_DEVICEDESC) registry_field_value(&hardware_registry_fields[first], value);
    else if (property == SPDRP_FRIENDLYNAME) registry_field_value(&hardware_registry_fields[first + 1], value);
    else if (property == SPDRP_MFG) registry_field_value(&hardware_registry_fields[first + 2], value);
    else if (property == SPDRP_HARDWAREID) registry_field_value(&hardware_registry_fields[first + 3], value);
    else if (property == SPDRP_COMPATIBLEIDS) registry_field_value(&hardware_registry_fields[first + 4], value);
    else if (property == SPDRP_CLASSGUID) registry_field_value(&hardware_registry_fields[first + 5], value);
    else return false;
    return true;
}
bool hardware_device_instance(const GUID *class_id, hardware_value_t *value)
{
    wchar_t identity[128] = {0};
    if (IsEqualGUID(class_id, &display_class)) { hardware_gpu_id(identity); wcscat(identity, L"\\0000"); }
    else if (IsEqualGUID(class_id, &disk_class)) hardware_disk_instance_id(identity);
    else return false;
    value_string(value, REG_SZ, identity); return true;
}
