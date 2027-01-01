#include "hardware.h"
#include <string.h>
#include <wchar.h>
#include <setupapi.h>
#include "backend/common/trace.h"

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

/**
 * @brief 按当前系统代码页将多字节画像字段转为 UTF-16。
 * @param output UTF-16 输出缓冲区。
 * @param capacity 输出容量，单位为字节。
 * @param written 接收实际写入字节数。
 * @param input 源多字节数据。
 * @param input_bytes 输入数据字节数。
 * @return Windows 编码操作的 NTSTATUS。
 */
NTSYSAPI NTSTATUS NTAPI RtlMultiByteToUnicodeN(PWCH output, ULONG capacity,
    PULONG written, PCCH input, ULONG input_bytes);

static const GUID display_class = {0x4d36e968, 0xe325, 0x11ce, {0xbf,0xc1,0x08,0x00,0x2b,0xe1,0x03,0x18}};
static const GUID disk_class = {0x4d36e967, 0xe325, 0x11ce, {0xbf,0xc1,0x08,0x00,0x2b,0xe1,0x03,0x18}};
static const wchar_t display_class_text[] = L"{4d36e968-e325-11ce-bfc1-08002be10318}";
static const wchar_t disk_class_text[] = L"{4d36e967-e325-11ce-bfc1-08002be10318}";
static const registry_field_t cpu_fields[] = {
    {L"ProcessorNameString", REG_SZ, REGISTRY_ANSI, hardware_profile.cpu_brand},
    {L"VendorIdentifier", REG_SZ, REGISTRY_ANSI, hardware_profile.cpu_vendor},
    {L"~MHz", REG_DWORD, REGISTRY_NUMBER32, &hardware_profile.cpu_mhz},
    {L"Identifier", REG_SZ, REGISTRY_CPU_ID, NULL},
};
static const registry_field_t bios_fields[] = {
    {L"SystemManufacturer", REG_SZ, REGISTRY_WIDE, hardware_profile.system_manufacturer},
    {L"SystemProductName", REG_SZ, REGISTRY_WIDE, hardware_profile.system_model},
};
static const registry_field_t gpu_driver_fields[] = {
    {L"DriverDesc", REG_SZ, REGISTRY_WIDE, hardware_profile.gpu},
    {L"HardwareInformation.AdapterString", REG_BINARY, REGISTRY_WIDE, hardware_profile.gpu},
    {L"HardwareInformation.ChipType", REG_BINARY, REGISTRY_WIDE, hardware_profile.gpu},
    {L"ProviderName", REG_SZ, REGISTRY_WIDE, hardware_profile.gpu_manufacturer},
    {L"DriverVersion", REG_SZ, REGISTRY_WIDE, hardware_profile.gpu_driver_version},
    {L"MatchingDeviceId", REG_SZ, REGISTRY_GPU_ID, NULL},
    {L"HardwareInformation.qwMemorySize", REG_QWORD, REGISTRY_NUMBER64, &hardware_profile.gpu_memory_bytes},
    {L"HardwareInformation.MemorySize", REG_DWORD, REGISTRY_NUMBER64, &hardware_profile.gpu_memory_bytes},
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
    [DEVICE_DESCRIPTION] = {L"DeviceDesc", REG_SZ, REGISTRY_WIDE, hardware_profile.gpu},
    [DEVICE_FRIENDLY_NAME] = {L"FriendlyName", REG_SZ, REGISTRY_WIDE, hardware_profile.gpu},
    [DEVICE_MANUFACTURER] = {L"Mfg", REG_SZ, REGISTRY_WIDE, hardware_profile.gpu_manufacturer},
    [DEVICE_HARDWARE_ID] = {L"HardwareID", REG_MULTI_SZ, REGISTRY_GPU_ID, NULL},
    [DEVICE_COMPATIBLE_IDS] = {L"CompatibleIDs", REG_MULTI_SZ, REGISTRY_GPU_ID, NULL},
    [DEVICE_CLASS_GUID] = {L"ClassGUID", REG_SZ, REGISTRY_WIDE, display_class_text},
};
static const registry_field_t disk_device_fields[] = {
    [DEVICE_DESCRIPTION] = {L"DeviceDesc", REG_SZ, REGISTRY_WIDE, hardware_profile.disk_model},
    [DEVICE_FRIENDLY_NAME] = {L"FriendlyName", REG_SZ, REGISTRY_WIDE, hardware_profile.disk_model},
    [DEVICE_MANUFACTURER] = {L"Mfg", REG_SZ, REGISTRY_WIDE, hardware_profile.disk_manufacturer},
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
/**
 * @brief 将 UTF-16 文本按注册表字符串类型编码，按需加入多字符串的额外终止符。
 * @param value 接收注册表类型、长度和编码结果。
 * @param type 目标注册表类型。
 * @param text 待编码的零结尾文本。
 */
static void value_string(hardware_value_t *value, DWORD type, const wchar_t *text)
{
    value->type = type; value->length = (DWORD)((wcslen(text) + 1) * sizeof(wchar_t));
    memcpy(value->bytes, text, value->length);
    if (type == REG_MULTI_SZ) { memset(value->bytes + value->length, 0, sizeof(wchar_t)); value->length += sizeof(wchar_t); }
}
/**
 * @brief 按大小写不敏感的规则查找并跳过注册表路径前缀。
 * @param path 待匹配路径。
 * @param prefix 待跳过的前缀。
 * @return 命中时返回借用的路径后缀，未命中返回 NULL。
 */
static const wchar_t *path_after(const wchar_t *path, const wchar_t *prefix)
{
    size_t n = wcslen(prefix); return _wcsnicmp(path, prefix, n) == 0 ? path + n : NULL;
}
/**
 * @brief 判断注册表路径是否恰好包含一个非空分量。
 * @param path 以空字符结束的路径。
 * @return 非空且无反斜杠时返回 true。
 */
static bool single_component(const wchar_t *path) { return *path && !wcschr(path, L'\\'); }
/**
 * @brief 由显卡硬件 ID 和固定实例尾部生成 GPU 实例路径。
 * @param id 接收以空字符结束的实例 ID，容量为 128 个宽字符。
 */
static void gpu_instance_id(wchar_t id[128])
{
    hardware_gpu_id(id);
    wcscat(id, L"\\0000");
}

/**
 * @brief 按画像磁盘型号格式化 SCSI 硬件 ID。
 * @param id 接收零结尾 ID 的 128 宽字符缓冲区。
 */
static void hardware_disk_id(wchar_t id[128]) { swprintf(id, 128, L"SCSI\\Disk%ls", hardware_profile.disk_model); }

/**
 * @brief 将 CPUID 签名中的系列、型号和步进格式化为注册表处理器标识。
 * @param id 接收零结尾标识的 256 宽字符缓冲区。
 */
static void hardware_cpu_id(wchar_t id[256])
{
    swprintf(id, 256, L"Intel64 Family %u Model %u Stepping %u", hardware_signature_family(), hardware_signature_model(),
        hardware_profile.cpu_signature & 15);
}

/**
 * @brief 由共享字段描述编码注册表或 SetupAPI 消费的属性。
 * @param field 注册表类型、取值来源和编码方式。
 * @param value 接收编码结果。
 */
static void registry_field_value(const registry_field_t *field, hardware_value_t *value)
{
    wchar_t text[256] = {0};
    switch (field->kind) {
    case REGISTRY_WIDE: value_string(value, field->type, field->source); break;
    case REGISTRY_ANSI: {
        ULONG count = 0;
        NTSTATUS status = RtlMultiByteToUnicodeN(text, sizeof(text), &count, field->source,
            (ULONG)(strlen(field->source) + 1));
        if (status < 0) trace_failure_fatal("RtlMultiByteToUnicodeN profile status=0x%08lx", (ULONG)status);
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

/**
 * @brief 在活动或编号控制集中定位画像匹配的显示驱动或设备目录。
 * @param suffix SYSTEM 分支以下的路径。
 * @return 命中时借用进程期目录，未命中返回 NULL。
 */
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

/**
 * @brief 匹配机器注册表中的 CPU、BIOS、显示驱动或设备画像键。
 * @param path 待匹配的键路径，可带机器注册表前缀。
 * @return 对应静态目录的借用指针，未命中返回 NULL。
 */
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
/**
 * @brief 在画像目录中按名称查找字段并生成注册表编码。
 * @param directory 供本次查找的画像目录。
 * @param name 待查找的零结尾名称，匹配忽略大小写。
 * @param value 接收命中字段的类型、长度和内容。
 * @return 命中字段时返回 true。
 */
bool hardware_registry_value(const hardware_registry_directory_t *directory, const wchar_t *name, hardware_value_t *value)
{
    for (uint64_t i = 0; i < directory->count; ++i) {
        const registry_field_t *field = &directory->fields[i];
        if (!_wcsicmp(name, field->name)) { registry_field_value(field, value); return true; }
    }
    return false;
}

/**
 * @brief 按枚举顺序交付指定目录条目的名称和已编码内容。
 * @param directory 供本次枚举的画像目录。
 * @param index 从零开始的条目索引。
 * @param name 接收静态名称地址。
 * @param value 命中后接收字段的类型、长度和内容。
 * @return 命中时为 true，枚举结束时为 false。
 */
bool hardware_registry_at(const hardware_registry_directory_t *directory, uint64_t index,
    const wchar_t **name, hardware_value_t *value)
{
    if (index >= directory->count) return false;
    const registry_field_t *field = &directory->fields[index];
    *name = field->name;
    registry_field_value(field, value);
    return true;
}

/**
 * @brief 在显示或磁盘画像的共享字段表中查找设备安装属性。
 * @param class_id 设备安装类 GUID。
 * @param property 待查询的 SPDRP 属性编号。
 * @param value 接收命中属性的类型、长度和内容。
 * @return 类与属性都在覆盖范围内时返回 true。
 */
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
/**
 * @brief 从硬件 ID 及相应标识生成显示或磁盘设备实例属性。
 * @param class_id 用来选择显示或磁盘画像的设备类 GUID。
 * @param value 接收 UTF-16 的 REG_SZ 实例 ID。
 * @return 设备类在覆盖范围内时返回 true。
 */
bool hardware_device_instance(const GUID *class_id, hardware_value_t *value)
{
    wchar_t identity[128] = {0};
    if (IsEqualGUID(class_id, &display_class)) gpu_instance_id(identity);
    else if (IsEqualGUID(class_id, &disk_class)) hardware_disk_instance_id(identity);
    else return false;
    value_string(value, REG_SZ, identity); return true;
}
