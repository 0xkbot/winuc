/* Windows 拥有设备/注册表对象；本模块命中固定画像后直接生成查询结果。 */
#include "hardware.h"
#include <setupapi.h>
#include "backend/trace/trace.h"
#include <wchar.h>
#include <stdio.h>

static const GUID display_class = {0x4d36e968, 0xe325, 0x11ce, {0xbf, 0xc1, 0x08, 0x00, 0x2b, 0xe1, 0x03, 0x18}};
static const GUID disk_class = {0x4d36e967, 0xe325, 0x11ce, {0xbf, 0xc1, 0x08, 0x00, 0x2b, 0xe1, 0x03, 0x18}};

/* 将画像字符串连同注册表类型和字节长度写入临时查询值。 */
static void value_string(hardware_value_t *value, DWORD type, const wchar_t *text)
{
    value->type = type;
    value->length = (DWORD)((wcslen(text) + 1 + (type == REG_MULTI_SZ)) * sizeof(wchar_t));
    memcpy(value->bytes, text, (wcslen(text) + 1) * sizeof(wchar_t));
}

/* 按调用方设备类 GUID 与属性编号选择画像设备字段；表外属性交原函数。 */
bool hardware_device_value(const GUID *class_id, DWORD property, hardware_value_t *value)
{
    bool gpu = !memcmp(class_id, &display_class, sizeof(GUID));
    bool disk = !memcmp(class_id, &disk_class, sizeof(GUID));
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
        wchar_t identity[128] = {0};
        if (gpu)
            hardware_gpu_id(identity);
        else
            swprintf(identity, 128, L"SCSI\\Disk%ls", g_hardware_profile.disk_model);
        value_string(value, REG_MULTI_SZ, identity);
        return true;
    }
    }
    return false;
}

/* 按调用方设备类选择显卡或磁盘的固定画像实例标识。 */
bool hardware_device_instance(const GUID *class_id, hardware_value_t *value)
{
    wchar_t identity[256] = {0};
    if (!memcmp(class_id, &display_class, sizeof(GUID))) {
        wchar_t gpu[128] = {0};
        hardware_gpu_id(gpu);
        swprintf(identity, 256, L"%ls\\0000", gpu);
    } else if (!memcmp(class_id, &disk_class, sizeof(GUID))) {
        hardware_disk_instance_id(identity);
    } else {
        return false;
    }
    value_string(value, REG_SZ, identity);
    return true;
}

/* 同一只读目录决定命名查询和枚举；数值/字符串直接借用唯一画像。 */
typedef enum registry_value_kind {
    REGISTRY_WIDE, REGISTRY_ANSI, REGISTRY_NUMBER,
    REGISTRY_CPU_ID, REGISTRY_GPU_ID, REGISTRY_DISK_ID,
} registry_value_kind_t;
typedef struct registry_field {
    const wchar_t *name;
    DWORD type;
    registry_value_kind_t kind;
    const void *source;
} registry_field_t;
typedef struct hardware_registry_directory {
    const registry_field_t *fields;
    size_t count;
} hardware_registry_directory_t;

static const registry_field_t cpu_fields[] = {
    {L"ProcessorNameString", REG_SZ, REGISTRY_ANSI, g_hardware_profile.cpu_brand},
    {L"VendorIdentifier", REG_SZ, REGISTRY_ANSI, g_hardware_profile.cpu_vendor},
    {L"~MHz", REG_DWORD, REGISTRY_NUMBER, &g_hardware_profile.cpu_mhz},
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
    {L"HardwareInformation.qwMemorySize", REG_QWORD, REGISTRY_NUMBER, &g_hardware_profile.gpu_memory_bytes},
    {L"HardwareInformation.MemorySize", REG_DWORD, REGISTRY_NUMBER, &g_hardware_profile.gpu_memory_bytes},
};
static const registry_field_t gpu_device_fields[] = {
    {L"DeviceDesc", REG_SZ, REGISTRY_WIDE, g_hardware_profile.gpu},
    {L"FriendlyName", REG_SZ, REGISTRY_WIDE, g_hardware_profile.gpu},
    {L"Mfg", REG_SZ, REGISTRY_WIDE, g_hardware_profile.gpu_manufacturer},
    {L"HardwareID", REG_MULTI_SZ, REGISTRY_GPU_ID, NULL},
    {L"CompatibleIDs", REG_MULTI_SZ, REGISTRY_GPU_ID, NULL},
    {L"ClassGUID", REG_SZ, REGISTRY_WIDE, L"{4d36e968-e325-11ce-bfc1-08002be10318}"},
};
static const registry_field_t disk_device_fields[] = {
    {L"DeviceDesc", REG_SZ, REGISTRY_WIDE, g_hardware_profile.disk_model},
    {L"FriendlyName", REG_SZ, REGISTRY_WIDE, g_hardware_profile.disk_model},
    {L"Mfg", REG_SZ, REGISTRY_WIDE, g_hardware_profile.disk_manufacturer},
    {L"HardwareID", REG_MULTI_SZ, REGISTRY_DISK_ID, NULL},
    {L"CompatibleIDs", REG_MULTI_SZ, REGISTRY_DISK_ID, NULL},
    {L"ClassGUID", REG_SZ, REGISTRY_WIDE, L"{4d36e967-e325-11ce-bfc1-08002be10318}"},
};
#define REGISTRY_DIRECTORY(fields) {fields, sizeof(fields) / sizeof(fields[0])}
static const hardware_registry_directory_t cpu_directory = REGISTRY_DIRECTORY(cpu_fields);
static const hardware_registry_directory_t bios_directory = REGISTRY_DIRECTORY(bios_fields);
static const hardware_registry_directory_t gpu_driver_directory = REGISTRY_DIRECTORY(gpu_driver_fields);
static const hardware_registry_directory_t gpu_device_directory = REGISTRY_DIRECTORY(gpu_device_fields);
static const hardware_registry_directory_t disk_device_directory = REGISTRY_DIRECTORY(disk_device_fields);
#undef REGISTRY_DIRECTORY

/* 返回已匹配前缀之后的请求路径。 */
static const wchar_t *path_after(const wchar_t *path, const wchar_t *prefix)
{
    size_t length = wcslen(prefix);
    return _wcsnicmp(path, prefix, length) ? NULL : path + length;
}

/* 匹配固定目录，不查询设备分类、当前控制集或真实值集合。 */
const hardware_registry_directory_t *hardware_registry_find(const wchar_t *path)
{
    const wchar_t *relative = path_after(path, L"\\REGISTRY\\MACHINE\\");
    if (!relative)
        return NULL;
    const wchar_t *leaf = path_after(relative, L"HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\");
    if (leaf && *leaf && !wcschr(leaf, L'\\'))
        return &cpu_directory;
    if (!_wcsicmp(relative, L"HARDWARE\\DESCRIPTION\\System\\BIOS"))
        return &bios_directory;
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
    if (relative && *relative && !wcschr(relative, L'\\'))
        return &gpu_driver_directory;
    relative = path_after(leaf, L"Enum\\");
    if (!relative)
        return NULL;
    hardware_value_t identity = {0};
    hardware_device_instance(&display_class, &identity);
    if (!_wcsicmp(relative, (const wchar_t *)identity.bytes))
        return &gpu_device_directory;
    hardware_device_instance(&disk_class, &identity);
    return !_wcsicmp(relative, (const wchar_t *)identity.bytes) ? &disk_device_directory : NULL;
}

/* 本次目录项直接生成数据；与 SetupAPI 共用设备 ID 生成及唯一画像。 */
static void registry_field_value(const registry_field_t *field, hardware_value_t *value)
{
    wchar_t text[256] = {0};
    switch (field->kind) {
    case REGISTRY_WIDE:
        value_string(value, field->type, field->source);
        break;
    case REGISTRY_ANSI:
        MultiByteToWideChar(CP_ACP, 0, field->source, -1, text, 256);
        value_string(value, field->type, text);
        break;
    case REGISTRY_NUMBER:
        value->type = field->type;
        value->length = field->type == REG_QWORD ? sizeof(uint64_t) : sizeof(DWORD);
        memcpy(value->bytes, field->source, value->length);
        break;
    case REGISTRY_CPU_ID: {
        unsigned signature = g_hardware_profile.cpu_signature;
        unsigned family = (signature >> 8) & 15;
        unsigned model = ((signature >> 4) & 15) | ((signature >> 12) & 240);
        swprintf(text, 256, L"Intel64 Family %u Model %u Stepping %u", family, model, signature & 15);
        value_string(value, field->type, text);
        break;
    }
    case REGISTRY_GPU_ID:
        hardware_gpu_id(text);
        value_string(value, field->type, text);
        break;
    case REGISTRY_DISK_ID:
        swprintf(text, 256, L"SCSI\\Disk%ls", g_hardware_profile.disk_model);
        value_string(value, field->type, text);
        break;
    }
}

/* 同目录同时服务命名查找与 index 枚举；缺席项不读取宿主字段。 */
bool hardware_registry_value(const hardware_registry_directory_t *directory, const wchar_t *name, hardware_value_t *value)
{
    common_errors_t saved = common_errors_save();
    for (size_t i = 0; i < directory->count; ++i) {
        if (!_wcsicmp(name ? name : L"", directory->fields[i].name)) {
            registry_field_value(&directory->fields[i], value);
            common_errors_restore(saved);
            return true;
        }
    }
    common_errors_restore(saved);
    return false;
}

size_t hardware_registry_count(const hardware_registry_directory_t *directory)
{
    return directory->count;
}

void hardware_registry_at(const hardware_registry_directory_t *directory, size_t index,
                          const wchar_t **name, hardware_value_t *value)
{
    common_errors_t saved = common_errors_save();
    *name = directory->fields[index].name;
    registry_field_value(&directory->fields[index], value);
    common_errors_restore(saved);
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
