/* Windows owns objects; both code ABIs generate from one fixed catalogue. */
#include "hardware.h"
#include "hardware_identity_int.h"
#include "hardware_data_int.h"
#include "hardware_text_int.h"
#include <setupapi.h>

static const GUID display_class = {0x4d36e968, 0xe325, 0x11ce, {0xbf, 0xc1, 0x08, 0x00, 0x2b, 0xe1, 0x03, 0x18}};
static const GUID disk_class = {0x4d36e967, 0xe325, 0x11ce, {0xbf, 0xc1, 0x08, 0x00, 0x2b, 0xe1, 0x03, 0x18}};

#if !defined(UC_WIN_NATIVE64)
const hardware_registry_text_t hardware_registry_text = {
#define HARDWARE_TEXT_VALUE(name, text) .name = text,
    HARDWARE_REGISTRY_TEXT(HARDWARE_TEXT_VALUE)
#undef HARDWARE_TEXT_VALUE
};

#define PROFILE_FIELD(name, type, kind, source) \
    {offsetof(hardware_registry_text_t, name), type, kind, offsetof(hardware_profile_t, source)}
#define GENERATED_FIELD(name, type, kind) \
    {offsetof(hardware_registry_text_t, name), type, kind, 0}
#define LITERAL_FIELD(name, source) \
    {offsetof(hardware_registry_text_t, name), REG_SZ, REGISTRY_LITERAL, offsetof(hardware_registry_text_t, source)}
#define CPU_FIELDS \
    PROFILE_FIELD(processor_name, REG_SZ, REGISTRY_ANSI, cpu_brand), \
    PROFILE_FIELD(vendor, REG_SZ, REGISTRY_ANSI, cpu_vendor), \
    PROFILE_FIELD(mhz, REG_DWORD, REGISTRY_NUMBER, cpu_mhz), \
    GENERATED_FIELD(identifier, REG_SZ, REGISTRY_CPU_ID),
#define BIOS_FIELDS \
    PROFILE_FIELD(manufacturer, REG_SZ, REGISTRY_WIDE, system_manufacturer), \
    PROFILE_FIELD(product, REG_SZ, REGISTRY_WIDE, system_model),
#define GPU_DRIVER_FIELDS \
    PROFILE_FIELD(driver_description, REG_SZ, REGISTRY_WIDE, gpu), \
    PROFILE_FIELD(adapter_string, REG_BINARY, REGISTRY_WIDE, gpu), \
    PROFILE_FIELD(chip_type, REG_BINARY, REGISTRY_WIDE, gpu), \
    PROFILE_FIELD(provider, REG_SZ, REGISTRY_WIDE, gpu_manufacturer), \
    PROFILE_FIELD(driver_version, REG_SZ, REGISTRY_WIDE, gpu_driver_version), \
    GENERATED_FIELD(matching_id, REG_SZ, REGISTRY_GPU_ID), \
    PROFILE_FIELD(memory_qword, REG_QWORD, REGISTRY_NUMBER, gpu_memory_bytes), \
    PROFILE_FIELD(memory_dword, REG_DWORD, REGISTRY_NUMBER, gpu_memory_bytes),
#define GPU_DEVICE_FIELDS \
    PROFILE_FIELD(device_description, REG_SZ, REGISTRY_WIDE, gpu), \
    PROFILE_FIELD(friendly_name, REG_SZ, REGISTRY_WIDE, gpu), \
    PROFILE_FIELD(mfg, REG_SZ, REGISTRY_WIDE, gpu_manufacturer), \
    GENERATED_FIELD(hardware_id, REG_MULTI_SZ, REGISTRY_GPU_ID), \
    GENERATED_FIELD(compatible_ids, REG_MULTI_SZ, REGISTRY_GPU_ID), \
    LITERAL_FIELD(class_guid, display_guid),
#define DISK_DEVICE_FIELDS \
    PROFILE_FIELD(device_description, REG_SZ, REGISTRY_WIDE, disk_model), \
    PROFILE_FIELD(friendly_name, REG_SZ, REGISTRY_WIDE, disk_model), \
    PROFILE_FIELD(mfg, REG_SZ, REGISTRY_WIDE, disk_manufacturer), \
    GENERATED_FIELD(hardware_id, REG_MULTI_SZ, REGISTRY_DISK_ID), \
    GENERATED_FIELD(compatible_ids, REG_MULTI_SZ, REGISTRY_DISK_ID), \
    LITERAL_FIELD(class_guid, disk_guid),
#define FIELD_COUNT(fields) (sizeof((const registry_field_t[]){fields}) / sizeof(registry_field_t))
enum {
    CPU_FIRST = 0,
    BIOS_FIRST = CPU_FIRST + FIELD_COUNT(CPU_FIELDS),
    GPU_DRIVER_FIRST = BIOS_FIRST + FIELD_COUNT(BIOS_FIELDS),
    GPU_DEVICE_FIRST = GPU_DRIVER_FIRST + FIELD_COUNT(GPU_DRIVER_FIELDS),
    DISK_DEVICE_FIRST = GPU_DEVICE_FIRST + FIELD_COUNT(GPU_DEVICE_FIELDS),
};
const registry_field_t hardware_registry_fields[] = {
    CPU_FIELDS
    BIOS_FIELDS
    GPU_DRIVER_FIELDS
    GPU_DEVICE_FIELDS
    DISK_DEVICE_FIELDS
};
const hardware_registry_directory_t hardware_registry_directories[] = {
    [HARDWARE_DIRECTORY_CPU] = {CPU_FIRST, FIELD_COUNT(CPU_FIELDS)},
    [HARDWARE_DIRECTORY_BIOS] = {BIOS_FIRST, FIELD_COUNT(BIOS_FIELDS)},
    [HARDWARE_DIRECTORY_GPU_DRIVER] = {GPU_DRIVER_FIRST, FIELD_COUNT(GPU_DRIVER_FIELDS)},
    [HARDWARE_DIRECTORY_GPU_DEVICE] = {GPU_DEVICE_FIRST, FIELD_COUNT(GPU_DEVICE_FIELDS)},
    [HARDWARE_DIRECTORY_DISK_DEVICE] = {DISK_DEVICE_FIRST, FIELD_COUNT(DISK_DEVICE_FIELDS)},
};
#undef FIELD_COUNT
#undef CPU_FIELDS
#undef BIOS_FIELDS
#undef GPU_DRIVER_FIELDS
#undef GPU_DEVICE_FIELDS
#undef DISK_DEVICE_FIELDS
#undef PROFILE_FIELD
#undef GENERATED_FIELD
#undef LITERAL_FIELD
#endif

static bool same_guid(const GUID *left, const GUID *right)
{
    if (left->Data1 != right->Data1 || left->Data2 != right->Data2 || left->Data3 != right->Data3)
        return false;
    for (unsigned i = 0; i < sizeof(left->Data4); i++)
        if (left->Data4[i] != right->Data4[i]) return false;
    return true;
}

static void value_string(hardware_value_t *value, DWORD type, const wchar_t *text)
{
    size_t length = hardware_wide_length(text) + 1;
    value->type = type;
    value->length = (DWORD)((length + (type == REG_MULTI_SZ)) * sizeof(wchar_t));
    hardware_bytes_copy(value->bytes, text, length * sizeof(wchar_t));
    if (type == REG_MULTI_SZ) {
        value->bytes[length * sizeof(wchar_t)] = 0;
        value->bytes[length * sizeof(wchar_t) + 1] = 0;
    }
}

#if !defined(UC_WIN_NATIVE64)
bool hardware_device_value(const GUID *class_id, DWORD property, hardware_value_t *value)
{
    bool gpu = same_guid(class_id, &display_class);
    bool disk = same_guid(class_id, &disk_class);
    if (!gpu && !disk)
        return false;
    switch (property) {
    case SPDRP_DEVICEDESC:
    case SPDRP_FRIENDLYNAME:
        value_string(value, REG_SZ, gpu ? g_hardware_profile.gpu : g_hardware_profile.disk_model);
        return true;
    case SPDRP_MFG:
        value_string(value, REG_SZ, gpu ? g_hardware_profile.gpu_manufacturer : g_hardware_profile.disk_manufacturer);
        return true;
    case SPDRP_HARDWAREID:
    case SPDRP_COMPATIBLEIDS: {
        wchar_t identity[128];
        if (gpu)
            hardware_gpu_id(identity);
        else
            hardware_disk_id(identity);
        value_string(value, REG_MULTI_SZ, identity);
        return true;
    }
    }
    return false;
}
#endif

bool hardware_device_instance(const GUID *class_id, hardware_value_t *value)
{
    wchar_t identity[256];
    if (same_guid(class_id, &display_class)) {
        hardware_gpu_id(identity);
        hardware_wide_append(identity + hardware_wide_length(identity), L"\\0000");
    } else if (same_guid(class_id, &disk_class)) {
        hardware_disk_instance_id(identity);
    } else {
        return false;
    }
    value_string(value, REG_SZ, identity);
    return true;
}

static wchar_t ascii_lower(wchar_t value)
{
    return value >= L'A' && value <= L'Z' ? (wchar_t)(value + L'a' - L'A') : value;
}

/* Only ASCII case folds are part of the fixed registry namespace contract. */
static bool equal_name(const wchar_t *left, const wchar_t *right)
{
    while (ascii_lower(*left) == ascii_lower(*right)) {
        if (*left == 0) return true;
        left++;
        right++;
    }
    return false;
}

static const wchar_t *path_after(const wchar_t *path, const wchar_t *prefix)
{
    while (*prefix) {
        if (ascii_lower(*path++) != ascii_lower(*prefix++)) return NULL;
    }
    return path;
}

static bool single_component(const wchar_t *path)
{
    if (*path == 0) return false;
    for (; *path; path++)
        if (*path == L'\\') return false;
    return true;
}

const hardware_registry_directory_t *hardware_registry_find(const wchar_t *path)
{
    const wchar_t *relative = path_after(path, L"\\REGISTRY\\MACHINE\\");
    if (!relative)
        return NULL;
    const wchar_t *leaf = path_after(relative, L"HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\");
    if (leaf && single_component(leaf))
        return &hardware_registry_directories[HARDWARE_DIRECTORY_CPU];
    if (equal_name(relative, L"HARDWARE\\DESCRIPTION\\System\\BIOS"))
        return &hardware_registry_directories[HARDWARE_DIRECTORY_BIOS];
    relative = path_after(relative, L"SYSTEM\\");
    if (!relative)
        return NULL;
    leaf = path_after(relative, L"CurrentControlSet\\");
    if (!leaf) {
        leaf = path_after(relative, L"ControlSet");
        if (!leaf || leaf[0] < L'0' || leaf[0] > L'9' || leaf[1] < L'0' || leaf[1] > L'9' ||
            leaf[2] < L'0' || leaf[2] > L'9' || leaf[3] != L'\\')
            return NULL;
        leaf += 4;
    }
    relative = path_after(leaf, L"Control\\Class\\{4d36e968-e325-11ce-bfc1-08002be10318}\\");
    if (relative && single_component(relative))
        return &hardware_registry_directories[HARDWARE_DIRECTORY_GPU_DRIVER];
    relative = path_after(leaf, L"Enum\\");
    if (!relative)
        return NULL;
    hardware_value_t identity;
    hardware_bytes_zero(&identity, sizeof(identity));
    hardware_device_instance(&display_class, &identity);
    if (equal_name(relative, (const wchar_t *)identity.bytes))
        return &hardware_registry_directories[HARDWARE_DIRECTORY_GPU_DEVICE];
    hardware_device_instance(&disk_class, &identity);
    return equal_name(relative, (const wchar_t *)identity.bytes)
        ? &hardware_registry_directories[HARDWARE_DIRECTORY_DISK_DEVICE] : NULL;
}

static const wchar_t *catalogue_text(uint32_t offset)
{
    return (const wchar_t *)((const BYTE *)&hardware_registry_text + offset);
}

static void registry_field_value(const registry_field_t *field, hardware_value_t *value)
{
    const BYTE *profile = (const BYTE *)&g_hardware_profile;
    wchar_t text[256];
    switch (field->kind) {
    case REGISTRY_WIDE:
        value_string(value, field->type, (const wchar_t *)(profile + field->source_offset));
        break;
    case REGISTRY_LITERAL:
        value_string(value, field->type, catalogue_text(field->source_offset));
        break;
    case REGISTRY_ANSI:
        hardware_bytes_zero(text, sizeof(text));
        hardware_profile_wide(text, sizeof(text) / sizeof(text[0]), (const char *)(profile + field->source_offset));
        value_string(value, field->type, text);
        break;
    case REGISTRY_NUMBER:
        value->type = field->type;
        value->length = field->type == REG_QWORD ? sizeof(uint64_t) : sizeof(DWORD);
        hardware_bytes_copy(value->bytes, profile + field->source_offset, value->length);
        break;
    case REGISTRY_CPU_ID:
        hardware_cpu_id(text);
        value_string(value, field->type, text);
        break;
    case REGISTRY_GPU_ID:
        hardware_gpu_id(text);
        value_string(value, field->type, text);
        break;
    case REGISTRY_DISK_ID:
        hardware_disk_id(text);
        value_string(value, field->type, text);
        break;
    }
}

bool hardware_registry_value(const hardware_registry_directory_t *directory, const wchar_t *name, hardware_value_t *value)
{
    for (uint32_t i = 0; i < directory->count; i++) {
        const registry_field_t *field = &hardware_registry_fields[directory->first + i];
        if (equal_name(name ? name : L"", catalogue_text(field->name_offset))) {
            registry_field_value(field, value);
            return true;
        }
    }
    return false;
}

#if !defined(UC_WIN_NATIVE64)
size_t hardware_registry_count(const hardware_registry_directory_t *directory)
{
    return directory->count;
}

void hardware_registry_at(const hardware_registry_directory_t *directory, size_t index,
                          const wchar_t **name, hardware_value_t *value)
{
    const registry_field_t *field = &hardware_registry_fields[directory->first + index];
    *name = catalogue_text(field->name_offset);
    registry_field_value(field, value);
}

void hardware_value_ansi(hardware_value_t *value)
{
    if (value->type != REG_SZ && value->type != REG_MULTI_SZ && value->type != REG_EXPAND_SZ)
        return;
    common_errors_t saved = common_errors_save();
    wchar_t wide[512] = {0};
    memcpy(wide, value->bytes, value->length);
    value->length = (DWORD)WideCharToMultiByte(CP_ACP, 0, wide, (int)(value->length / sizeof(wchar_t)),
                                               (char *)value->bytes, sizeof(value->bytes), NULL, NULL);
    common_errors_restore(saved);
}
#endif
