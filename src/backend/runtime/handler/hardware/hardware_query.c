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
    REGISTRY_WIDE, REGISTRY_ANSI, REGISTRY_NUMBER32, REGISTRY_NUMBER64,
    REGISTRY_CPU_ID, REGISTRY_GPU_ID, REGISTRY_DISK_ID,
} hardware_value_kind_t;
typedef struct registry_field {
    const wchar_t *name;
    DWORD type;
    hardware_value_kind_t kind;
    const void *source;
} registry_field_t;
struct hardware_registry_directory {
    const registry_field_t *fields;
    uint64_t count;
};

NTSYSAPI NTSTATUS NTAPI RtlMultiByteToUnicodeN(PWCH output, ULONG capacity,
    PULONG written, PCCH input, ULONG input_bytes);

static const GUID display_class = {0x4d36e968, 0xe325, 0x11ce, {0xbf,0xc1,0x08,0x00,0x2b,0xe1,0x03,0x18}};
static const GUID disk_class = {0x4d36e967, 0xe325, 0x11ce, {0xbf,0xc1,0x08,0x00,0x2b,0xe1,0x03,0x18}};
static const wchar_t display_class_text[] = L"{4d36e968-e325-11ce-bfc1-08002be10318}";
static const wchar_t disk_class_text[] = L"{4d36e967-e325-11ce-bfc1-08002be10318}";
static const registry_field_t cpu_fields[] = {
    {L"ProcessorNameString", REG_SZ, REGISTRY_ANSI, g_hardware_profile.cpu_brand},
    {L"VendorIdentifier", REG_SZ, REGISTRY_ANSI, g_hardware_profile.cpu_vendor},
    {L"~MHz", REG_DWORD, REGISTRY_NUMBER32, &g_hardware_profile.cpu_mhz},
    {L"Identifier", REG_SZ, REGISTRY_CPU_ID, NULL},
};
static const registry_field_t bios_fields[] = {
    {L"SystemManufacturer", REG_SZ, REGISTRY_WIDE, g_hardware_profile.system_manufacturer},
    {L"SystemProductName", REG_SZ, REGISTRY_WIDE, g_hardware_profile.system_model},
};
static const registry_field_t gpu_driver_fields[] = {
    {L"DriverDesc", REG_SZ, REGISTRY_WIDE, g_hardware_profile.gpu},
    {L"HardwareInformation.AdapterString", REG_BINARY, REGISTRY_WIDE, g_hardware_profile.gpu},
    {L"HardwareInformation.ChipType", REG_BINARY, REGISTRY_WIDE, g_hardware_profile.gpu},
    {L"ProviderName", REG_SZ, REGISTRY_WIDE, g_hardware_profile.gpu_manufacturer},
    {L"DriverVersion", REG_SZ, REGISTRY_WIDE, g_hardware_profile.gpu_driver_version},
    {L"MatchingDeviceId", REG_SZ, REGISTRY_GPU_ID, NULL},
    {L"HardwareInformation.qwMemorySize", REG_QWORD, REGISTRY_NUMBER64, &g_hardware_profile.gpu_memory_bytes},
    {L"HardwareInformation.MemorySize", REG_DWORD, REGISTRY_NUMBER64, &g_hardware_profile.gpu_memory_bytes},
};
enum {
    DEVICE_DESCRIPTION,
    DEVICE_FRIENDLY_NAME,
    DEVICE_MANUFACTURER,
    DEVICE_HARDWARE_ID,
    DEVICE_COMPATIBLE_IDS,
    DEVICE_CLASS_GUID,
};
static const registry_field_t gpu_device_fields[] = {
    [DEVICE_DESCRIPTION] = {L"DeviceDesc", REG_SZ, REGISTRY_WIDE, g_hardware_profile.gpu},
    [DEVICE_FRIENDLY_NAME] = {L"FriendlyName", REG_SZ, REGISTRY_WIDE, g_hardware_profile.gpu},
    [DEVICE_MANUFACTURER] = {L"Mfg", REG_SZ, REGISTRY_WIDE, g_hardware_profile.gpu_manufacturer},
    [DEVICE_HARDWARE_ID] = {L"HardwareID", REG_MULTI_SZ, REGISTRY_GPU_ID, NULL},
    [DEVICE_COMPATIBLE_IDS] = {L"CompatibleIDs", REG_MULTI_SZ, REGISTRY_GPU_ID, NULL},
    [DEVICE_CLASS_GUID] = {L"ClassGUID", REG_SZ, REGISTRY_WIDE, display_class_text},
};
static const registry_field_t disk_device_fields[] = {
    [DEVICE_DESCRIPTION] = {L"DeviceDesc", REG_SZ, REGISTRY_WIDE, g_hardware_profile.disk_model},
    [DEVICE_FRIENDLY_NAME] = {L"FriendlyName", REG_SZ, REGISTRY_WIDE, g_hardware_profile.disk_model},
    [DEVICE_MANUFACTURER] = {L"Mfg", REG_SZ, REGISTRY_WIDE, g_hardware_profile.disk_manufacturer},
    [DEVICE_HARDWARE_ID] = {L"HardwareID", REG_MULTI_SZ, REGISTRY_DISK_ID, NULL},
    [DEVICE_COMPATIBLE_IDS] = {L"CompatibleIDs", REG_MULTI_SZ, REGISTRY_DISK_ID, NULL},
    [DEVICE_CLASS_GUID] = {L"ClassGUID", REG_SZ, REGISTRY_WIDE, disk_class_text},
};

static const hardware_registry_directory_t hardware_directories[] = {
    [HARDWARE_DIRECTORY_CPU] = {cpu_fields, ARRAYSIZE(cpu_fields)},
    [HARDWARE_DIRECTORY_BIOS] = {bios_fields, ARRAYSIZE(bios_fields)},
    [HARDWARE_DIRECTORY_GPU_DRIVER] = {gpu_driver_fields, ARRAYSIZE(gpu_driver_fields)},
    [HARDWARE_DIRECTORY_GPU_DEVICE] = {gpu_device_fields, ARRAYSIZE(gpu_device_fields)},
    [HARDWARE_DIRECTORY_DISK_DEVICE] = {disk_device_fields, ARRAYSIZE(disk_device_fields)},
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
static void gpu_instance_id(wchar_t id[128])
{
    hardware_gpu_id(id);
    wcscat(id, L"\\0000");
}

/* Encode a single profile field for both the registry and SetupAPI consumers. */
static void registry_field_value(const registry_field_t *field, hardware_value_t *value)
{
    wchar_t text[256] = {0};
    switch (field->kind) {
    case REGISTRY_WIDE: value_string(value, field->type, field->source); break;
    case REGISTRY_ANSI: {
        ULONG count = 0;
        NTSTATUS status = RtlMultiByteToUnicodeN(text, sizeof(text), &count, field->source,
            (ULONG)(strlen(field->source) + 1));
        if (status < 0) common_failure_fatal("RtlMultiByteToUnicodeN profile status=0x%08lx", (ULONG)status);
        value_string(value, field->type, text); break;
    }
    case REGISTRY_NUMBER32:
    case REGISTRY_NUMBER64: {
        uint64_t number = 0;
        unsigned width = field->kind == REGISTRY_NUMBER64 ? sizeof(number) : sizeof(DWORD);
        memcpy(&number, field->source, width);
        value->type = field->type; value->length = field->type == REG_QWORD ? 8 : 4;
        if (field->type == REG_DWORD && number > MAXDWORD) number = MAXDWORD;
        memcpy(value->bytes, &number, value->length); break;
    }
    case REGISTRY_CPU_ID: hardware_cpu_id(text); value_string(value, field->type, text); break;
    case REGISTRY_GPU_ID: hardware_gpu_id(text); value_string(value, field->type, text); break;
    case REGISTRY_DISK_ID: hardware_disk_id(text); value_string(value, field->type, text); break;
    }
}

/* Match display-driver and device keys in an active or numbered system control set. */
static const hardware_registry_directory_t *hardware_registry_control_set(const wchar_t *suffix)
{
    const wchar_t *control = path_after(suffix, L"CurrentControlSet\\");
    if (!control && !_wcsnicmp(suffix, L"ControlSet", 10) && wcslen(suffix) >= 14
        && suffix[10] >= L'0' && suffix[10] <= L'9' && suffix[11] >= L'0' && suffix[11] <= L'9'
        && suffix[12] >= L'0' && suffix[12] <= L'9' && suffix[13] == L'\\') control = suffix + 14;
    if (!control) return NULL;
    suffix = path_after(control, L"Control\\Class\\{4d36e968-e325-11ce-bfc1-08002be10318}\\");
    if (suffix && single_component(suffix)) return &hardware_directories[HARDWARE_DIRECTORY_GPU_DRIVER];
    suffix = path_after(control, L"Enum\\");
    if (suffix) {
        wchar_t identity[128] = {0}; gpu_instance_id(identity);
        if (!_wcsicmp(identity, suffix)) return &hardware_directories[HARDWARE_DIRECTORY_GPU_DEVICE];
        hardware_disk_instance_id(identity);
        if (!_wcsicmp(identity, suffix)) return &hardware_directories[HARDWARE_DIRECTORY_DISK_DEVICE];
    }
    return NULL;
}

/* Select the fixed directory by actual key path. An unknown path uses the original API. */
const hardware_registry_directory_t *hardware_registry_find(const wchar_t *path)
{
    const wchar_t *machine = path_after(path, L"\\REGISTRY\\MACHINE\\");
    if (machine) path = machine;
    const wchar_t *suffix = path_after(path, L"HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\");
    if (suffix && single_component(suffix)) return &hardware_directories[HARDWARE_DIRECTORY_CPU];
    if (!_wcsicmp(path, L"HARDWARE\\DESCRIPTION\\System\\BIOS")) return &hardware_directories[HARDWARE_DIRECTORY_BIOS];
    suffix = path_after(path, L"SYSTEM\\");
    return suffix ? hardware_registry_control_set(suffix) : NULL;
}
uint64_t hardware_registry_count(const hardware_registry_directory_t *directory) { return directory->count; }

/* Resolve one named registry field and encode it using its declared registry type. */
bool hardware_registry_value(const hardware_registry_directory_t *directory, const wchar_t *name, hardware_value_t *value)
{
    for (uint64_t i = 0; i < directory->count; ++i) {
        const registry_field_t *field = &directory->fields[i];
        if (!_wcsicmp(name, field->name)) { registry_field_value(field, value); return true; }
    }
    return false;
}

/* Supply the indexed field and its name to the registry enumeration branches. */
void hardware_registry_at(const hardware_registry_directory_t *directory, uint64_t index,
    const wchar_t **name, hardware_value_t *value)
{
    const registry_field_t *field = &directory->fields[index];
    *name = field->name; registry_field_value(field, value);
}

/* Resolve a SetupAPI property through the same profile fields as the registry. */
bool hardware_device_value(const GUID *class_id, DWORD property, hardware_value_t *value)
{
    bool gpu = IsEqualGUID(class_id, &display_class), disk = IsEqualGUID(class_id, &disk_class);
    if (!gpu && !disk) return false;
    const registry_field_t *fields = gpu ? gpu_device_fields : disk_device_fields;
    unsigned index = 0;
    switch (property) {
    case SPDRP_DEVICEDESC: index = DEVICE_DESCRIPTION; break;
    case SPDRP_FRIENDLYNAME: index = DEVICE_FRIENDLY_NAME; break;
    case SPDRP_MFG: index = DEVICE_MANUFACTURER; break;
    case SPDRP_HARDWAREID: index = DEVICE_HARDWARE_ID; break;
    case SPDRP_COMPATIBLEIDS: index = DEVICE_COMPATIBLE_IDS; break;
    case SPDRP_CLASSGUID: index = DEVICE_CLASS_GUID; break;
    default: return false;
    }
    registry_field_value(&fields[index], value);
    return true;
}
bool hardware_device_instance(const GUID *class_id, hardware_value_t *value)
{
    wchar_t identity[128] = {0};
    if (IsEqualGUID(class_id, &display_class)) gpu_instance_id(identity);
    else if (IsEqualGUID(class_id, &disk_class)) hardware_disk_instance_id(identity);
    else return false;
    value_string(value, REG_SZ, identity); return true;
}
