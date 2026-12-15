/* wbem：固定 WMI 类、实例、查询与直接交付（docs/handlers/hardware/README.md）。 */
#include "wbem.h"
#include "wbem_query.h"
#include "wbem_view.h"
#include "wbem_enum.h"
#include "hardware.h"
#include "backend/trace/trace.h"
#include "backend/dispatch/call.h"
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunused-function"
#include "backend/runtime/runtime.h"
#pragma clang diagnostic pop

/* ---------------------------------------------------------------- 文本小工具（ASCII 名称，不经 CRT 区域设置） */

/* 将 ASCII 类名字符转为小写，供静态画像表匹配使用。 */
static wchar_t lower(wchar_t c) { return c >= L'A' && c <= L'Z' ? (wchar_t)(c - L'A' + L'a') : c; }

/* 不区分大小写匹配给定长度的类名或属性名，不分配字符串。 */
static bool name_equal(const wchar_t *a, const wchar_t *b)
{
    while (*a != 0 && lower(*a) == lower(*b))
        a++, b++;
    return lower(*a) == lower(*b);
}

/* 十进制文本（WMI 64 位整数的 BSTR 表示）。 */
/* 把画像无符号整数格式化为十进制宽字符串；out 至少 21 个字符。 */
static void decimal_format(uint64_t value, wchar_t *out)
{
    wchar_t digits[21];
    int n = 0;
    do {
        digits[n++] = (wchar_t)(L'0' + value % 10);
        value /= 10;
    } while (value != 0);
    for (int i = 0; i < n; i++)
        out[i] = digits[n - 1 - i];
    out[n] = 0;
}

/* 干预行中的 VARIANT 文本：BSTR 为 L"…"，VT_I4 为十进制，VT_BOOL 为 0 / 1，其余为 null。私有堆，调用方释放。 */
static char *variant_text(const VARIANT *v)
{
    wchar_t number[24];
    switch (V_VT(v)) {
    case VT_BSTR:
        return call_format_wide(V_BSTR(v), SysStringLen(V_BSTR(v)));
    case VT_I4:
        if (V_I4(v) < 0) {
            number[0] = L'-';
            decimal_format((uint64_t)-(int64_t)V_I4(v), number + 1);
        } else {
            decimal_format((uint64_t)V_I4(v), number);
        }
        return hardware_utf8(number);
    case VT_BOOL:
        return hardware_utf8(V_BOOL(v) ? L"1" : L"0");
    default:
        return hardware_utf8(L"null");
    }
}

/* ----------------------------------------------------------------
 * 画像属性表（docs/handlers/hardware/wmi-schema.md#wmi-属性） */

static const wbem_property_t processor_properties[] = {
    {L"Name", WBEM_CPU_BRAND, CIM_STRING, NULL},
    {L"Manufacturer", WBEM_CPU_VENDOR, CIM_STRING, NULL},
    {L"NumberOfCores", WBEM_CPU_CORES, CIM_UINT32, NULL},
    {L"NumberOfEnabledCore", WBEM_CPU_CORES, CIM_UINT32, NULL},
    {L"NumberOfLogicalProcessors", WBEM_LOGICAL_PROCESSORS, CIM_UINT32, NULL},
    {L"ThreadCount", WBEM_LOGICAL_PROCESSORS, CIM_UINT32, NULL},
    {L"L2CacheSize", WBEM_L2_KB, CIM_UINT32, NULL},
    {L"L3CacheSize", WBEM_L3_KB, CIM_UINT32, NULL},
    {L"ProcessorId", WBEM_PROCESSOR_ID, CIM_STRING, NULL},
    {L"Caption", WBEM_CPU_CAPTION, CIM_STRING, NULL},
    {L"Description", WBEM_CPU_CAPTION, CIM_STRING, NULL},
    {L"CurrentClockSpeed", WBEM_CPU_MHZ, CIM_UINT32, NULL},
    {L"MaxClockSpeed", WBEM_CPU_MAX_MHZ, CIM_UINT32, NULL},
    {L"ExtClock", WBEM_CPU_BUS_MHZ, CIM_UINT32, NULL},
    {L"Level", WBEM_CPU_LEVEL, CIM_UINT16, NULL},
    {L"Revision", WBEM_CPU_REVISION, CIM_UINT16, NULL},
};

static const wbem_property_t system_properties[] = {
    {L"TotalPhysicalMemory", WBEM_MEMORY_BYTES, CIM_UINT64, NULL},
    {L"NumberOfLogicalProcessors", WBEM_LOGICAL_PROCESSORS, CIM_UINT32, NULL},
    {L"NumberOfProcessors", WBEM_PACKAGES, CIM_UINT32, NULL},
    {L"Manufacturer", WBEM_SYSTEM_MANUFACTURER, CIM_STRING, NULL},
    {L"Model", WBEM_SYSTEM_MODEL, CIM_STRING, NULL},
};

static const wbem_property_t os_properties[] = {
    {L"TotalVisibleMemorySize", WBEM_MEMORY_KB, CIM_UINT64, NULL},
    {L"FreePhysicalMemory", WBEM_FREE_MEMORY_KB, CIM_UINT64, NULL},
};

static const wbem_property_t video_properties[] = {
    {L"Name", WBEM_GPU_NAME, CIM_STRING, NULL},
    {L"Caption", WBEM_GPU_NAME, CIM_STRING, NULL},
    {L"Description", WBEM_GPU_NAME, CIM_STRING, NULL},
    {L"VideoProcessor", WBEM_GPU_NAME, CIM_STRING, NULL},
    {L"AdapterRAM", WBEM_GPU_RAM, CIM_UINT32, NULL},
    {L"PNPDeviceID", WBEM_GPU_PNP_ID, CIM_STRING, NULL},
    {L"AdapterCompatibility", WBEM_GPU_MANUFACTURER, CIM_STRING, NULL},
    {L"DriverVersion", WBEM_GPU_DRIVER_VERSION, CIM_STRING, NULL},
};

static const wbem_property_t disk_properties[] = {
    {L"Size", WBEM_DISK_BYTES, CIM_UINT64, NULL},
    {L"Model", WBEM_DISK_MODEL, CIM_STRING, NULL},
    {L"Caption", WBEM_DISK_MODEL, CIM_STRING, NULL},
    {L"SerialNumber", WBEM_DISK_SERIAL, CIM_STRING, NULL},
    {L"FirmwareRevision", WBEM_DISK_FIRMWARE, CIM_STRING, NULL},
    {L"BytesPerSector", WBEM_DISK_SECTOR_BYTES, CIM_UINT32, NULL},
    {L"TotalSectors", WBEM_DISK_SECTORS, CIM_UINT64, NULL},
    {L"Manufacturer", WBEM_DISK_MANUFACTURER, CIM_STRING, NULL},
    {L"TotalCylinders", WBEM_DISK_CYLINDERS, CIM_UINT64, NULL},
    {L"TracksPerCylinder", WBEM_DISK_TRACKS_PER_CYLINDER, CIM_UINT32, NULL},
    {L"TotalHeads", WBEM_DISK_TRACKS_PER_CYLINDER, CIM_UINT32, NULL},
    {L"SectorsPerTrack", WBEM_DISK_SECTORS_PER_TRACK, CIM_UINT32, NULL},
    {L"TotalTracks", WBEM_DISK_TRACKS, CIM_UINT64, NULL},
    {L"PNPDeviceID", WBEM_DISK_PNP_ID, CIM_STRING, NULL},
};

static const wbem_property_t logical_disk_properties[] = {
    {L"Size", WBEM_DISK_BYTES, CIM_UINT64, NULL},
    {L"FreeSpace", WBEM_FREE_DISK_BYTES, CIM_UINT64, NULL},
};

static const wbem_property_t thermal_properties[] = {
    {L"InstanceName", WBEM_TEXT, CIM_STRING, L"ACPI\\ThermalZone\\TZ00_0"},
    {L"CurrentTemperature", WBEM_TEMPERATURE_KELVIN, CIM_UINT32, NULL},
    {L"Active", WBEM_TRUE, CIM_BOOLEAN, NULL},
};

static const wbem_property_t probe_properties[] = {
    {L"DeviceID", WBEM_TEXT, CIM_STRING, L"TemperatureProbe0"},
    {L"Name", WBEM_TEXT, CIM_STRING, L"Numeric Sensor"},
    {L"CurrentReading", WBEM_TEMPERATURE_CELSIUS, CIM_SINT32, NULL},
    {L"Status", WBEM_TEXT, CIM_STRING, L"OK"},
};

static const wbem_property_t fan_properties[] = {
    {L"DeviceID", WBEM_TEXT, CIM_STRING, L"Fan0"},     {L"Name", WBEM_TEXT, CIM_STRING, L"Cooling Device"},
    {L"DesiredSpeed", WBEM_FAN_RPM, CIM_UINT64, NULL}, {L"ActiveCooling", WBEM_TRUE, CIM_BOOLEAN, NULL},
    {L"VariableSpeed", WBEM_TRUE, CIM_BOOLEAN, NULL},  {L"Status", WBEM_TEXT, CIM_STRING, L"OK"},
};

static const wbem_property_t memory_properties[] = {
    {L"Capacity", WBEM_MEMORY_CAPACITY, CIM_UINT64, NULL},
    {L"Speed", WBEM_MEMORY_SPEED, CIM_UINT32, NULL},
    {L"ConfiguredClockSpeed", WBEM_MEMORY_SPEED, CIM_UINT32, NULL},
    {L"Manufacturer", WBEM_MEMORY_MANUFACTURER, CIM_STRING, NULL},
    {L"PartNumber", WBEM_MEMORY_PART, CIM_STRING, NULL},
    {L"SerialNumber", WBEM_MEMORY_SERIAL, CIM_STRING, NULL},
    {L"DeviceLocator", WBEM_MEMORY_LOCATOR, CIM_STRING, NULL},
    {L"BankLabel", WBEM_MEMORY_BANK, CIM_STRING, NULL},
    {L"Tag", WBEM_MEMORY_TAG, CIM_STRING, NULL},
    {L"FormFactor", WBEM_MEMORY_FORM_FACTOR, CIM_UINT16, NULL},
    {L"DataWidth", WBEM_MEMORY_WIDTH, CIM_UINT16, NULL},
    {L"TotalWidth", WBEM_MEMORY_WIDTH, CIM_UINT16, NULL},
    {L"MemoryType", WBEM_MEMORY_TYPE, CIM_UINT16, NULL},
    {L"SMBIOSMemoryType", WBEM_MEMORY_SMBIOS_TYPE, CIM_UINT32, NULL},
    {L"TypeDetail", WBEM_MEMORY_TYPE_DETAIL, CIM_UINT16, NULL},
    {L"ConfiguredVoltage", WBEM_MEMORY_VOLTAGE, CIM_UINT32, NULL},
    {L"MinVoltage", WBEM_MEMORY_VOLTAGE, CIM_UINT32, NULL},
    {L"MaxVoltage", WBEM_MEMORY_VOLTAGE, CIM_UINT32, NULL},
    {L"Attributes", WBEM_MEMORY_RANK, CIM_UINT32, NULL},
};

static const wbem_class_t wbem_classes[] = {
    {L"Win32_Processor", L"ROOT\\CIMV2", L"Win32_Processor.DeviceID=\"CPU0\"", processor_properties,
     sizeof(processor_properties) / sizeof(processor_properties[0])},
    {L"Win32_ComputerSystem", L"ROOT\\CIMV2", L"Win32_ComputerSystem.Name=\"PROFILE\"", system_properties,
     sizeof(system_properties) / sizeof(system_properties[0])},
    {L"Win32_OperatingSystem", L"ROOT\\CIMV2", L"Win32_OperatingSystem=@", os_properties,
     sizeof(os_properties) / sizeof(os_properties[0])},
    {L"Win32_VideoController", L"ROOT\\CIMV2", L"Win32_VideoController.DeviceID=\"VideoController0\"", video_properties,
     sizeof(video_properties) / sizeof(video_properties[0])},
    {L"Win32_DiskDrive", L"ROOT\\CIMV2", L"Win32_DiskDrive.DeviceID=\"\\\\.\\PHYSICALDRIVE0\"", disk_properties,
     sizeof(disk_properties) / sizeof(disk_properties[0])},
    {L"Win32_LogicalDisk", L"ROOT\\CIMV2", L"Win32_LogicalDisk.DeviceID=\"C:\"", logical_disk_properties,
     sizeof(logical_disk_properties) / sizeof(logical_disk_properties[0])},
    {L"MSAcpi_ThermalZoneTemperature", L"ROOT\\WMI",
     L"MSAcpi_ThermalZoneTemperature.InstanceName=\"ACPI\\\\ThermalZone\\\\TZ00_0\"", thermal_properties,
     sizeof(thermal_properties) / sizeof(thermal_properties[0])},
    {L"Win32_TemperatureProbe", L"ROOT\\CIMV2", L"Win32_TemperatureProbe.DeviceID=\"TemperatureProbe0\"",
     probe_properties, sizeof(probe_properties) / sizeof(probe_properties[0])},
    {L"Win32_Fan", L"ROOT\\CIMV2", L"Win32_Fan.DeviceID=\"Fan0\"", fan_properties,
     sizeof(fan_properties) / sizeof(fan_properties[0])},
    {L"Win32_PhysicalMemory", L"ROOT\\CIMV2", NULL, memory_properties,
     sizeof(memory_properties) / sizeof(memory_properties[0])},
};

/* 从静态画像表查找完整类名；返回借用定义，表外返回 NULL。 */
const wbem_class_t *wbem_class_find(LPCWSTR name, size_t length)
{
    for (size_t i = 0; i < sizeof(wbem_classes) / sizeof(wbem_classes[0]); i++) {
        const wchar_t *k = wbem_classes[i].name;
        size_t j = 0;
        while (j < length && k[j] != 0 && lower(k[j]) == lower(name[j]))
            j++;
        if (j == length && k[j] == 0)
            return &wbem_classes[i];
    }
    return NULL;
}

/* 从指定类的静态属性表查找名称；返回借用定义，表外返回 NULL。 */
const wbem_property_t *wbem_property_find(const wbem_class_t *klass, LPCWSTR name)
{
    for (size_t i = 0; i < klass->property_count; i++)
        if (name_equal(klass->properties[i].name, name))
            return &klass->properties[i];
    return NULL;
}

/* 返回固定实例数量；内存条取画像模块数，其它固定类为一个。 */
ULONG wbem_profile_instances(const wbem_class_t *klass)
{
    return name_equal(klass->name, L"Win32_PhysicalMemory") ? g_hardware_profile.memory_modules : 1;
}

/* 对应层级全部缓存实例容量之和（KB）：实例数为所属核心组核心数 / sharing_cores，封装项为 1。 */
static uint64_t cache_kb(unsigned level)
{
    uint64_t bytes = 0;
    for (size_t i = 0; i < sizeof(g_hardware_profile.caches) / sizeof(g_hardware_profile.caches[0]); i++) {
        const hardware_cache_profile_t *c = &g_hardware_profile.caches[i];
        if (c->level != level)
            continue;
        unsigned instances = 1;
        switch (c->scope) {
        case HW_CACHE_PERFORMANCE:
            instances = g_hardware_profile.performance_cores / c->sharing_cores;
            break;
        case HW_CACHE_EFFICIENCY:
            instances = g_hardware_profile.efficiency_cores / c->sharing_cores;
            break;
        case HW_CACHE_PACKAGE:
            break;
        }
        bytes += (uint64_t)c->bytes * instances;
    }
    return bytes / 1024;
}

/* 为画像字符串分配 BSTR；结果转交 VARIANT 或调用方释放，分配失败致命。 */
static BSTR bstr_of(const wchar_t *text)
{
    BSTR out = SysAllocString(text);
    if (out == NULL)
        common_failure_fatal(&(common_failure_t){.operation = "SysAllocString", .status = (uint32_t)E_OUTOFMEMORY});
    return out;
}

/* 按属性种类及原始实例序号生成画像 VARIANT；所有类共用这一取值入口。 */
static void profile_variant(const wbem_property_t *p, ULONG instance_index, VARIANT *out)
{
    VARTYPE vt = p->type == CIM_STRING || p->type == CIM_UINT64 ? VT_BSTR : VT_I4;
    wchar_t buffer[128] = {0};
    const wchar_t *text = NULL;
    uint64_t number = 0;
    switch (p->kind) {
    case WBEM_CPU_BRAND:
        for (int i = 0; i < 49; i++)
            buffer[i] = (wchar_t)(unsigned char)g_hardware_profile.cpu_brand[i];
        text = buffer;
        break;
    case WBEM_CPU_VENDOR:
        for (int i = 0; i < 13; i++)
            buffer[i] = (wchar_t)(unsigned char)g_hardware_profile.cpu_vendor[i];
        text = buffer;
        break;
    case WBEM_CPU_CAPTION: {
        unsigned signature = g_hardware_profile.cpu_signature;
        unsigned model = ((signature >> 4) & 0xF) | ((signature >> 12) & 0xF0);
        swprintf(buffer, 128, L"Intel64 Family %u Model %u Stepping %u", (signature >> 8) & 0xF, model,
                 signature & 0xF);
        text = buffer;
        break;
    }
    case WBEM_CPU_MHZ:
        number = g_hardware_profile.cpu_mhz;
        break;
    case WBEM_CPU_MAX_MHZ:
        number = g_hardware_profile.cpu_max_mhz;
        break;
    case WBEM_CPU_BUS_MHZ:
        number = g_hardware_profile.cpu_bus_mhz;
        break;
    case WBEM_DISK_SECTOR_BYTES:
        number = g_hardware_profile.disk_bytes_per_sector;
        break;
    case WBEM_CPU_LEVEL:
        number = (g_hardware_profile.cpu_signature >> 8) & 0xF;
        break;
    case WBEM_CPU_REVISION:
        number = ((g_hardware_profile.cpu_signature >> 4) & 0xF) << 8 |
                 ((g_hardware_profile.cpu_signature >> 12) & 0xF0) << 8 | (g_hardware_profile.cpu_signature & 0xF);
        break;
    case WBEM_DISK_SECTORS:
        number = g_hardware_profile.disk_bytes / g_hardware_profile.disk_bytes_per_sector;
        break;
    case WBEM_DISK_MANUFACTURER:
        text = g_hardware_profile.disk_manufacturer;
        break;
    case WBEM_DISK_CYLINDERS:
        number = g_hardware_profile.disk_bytes / g_hardware_profile.disk_bytes_per_sector /
                 g_hardware_profile.disk_tracks_per_cylinder / g_hardware_profile.disk_sectors_per_track;
        break;
    case WBEM_DISK_TRACKS_PER_CYLINDER:
        number = g_hardware_profile.disk_tracks_per_cylinder;
        break;
    case WBEM_DISK_SECTORS_PER_TRACK:
        number = g_hardware_profile.disk_sectors_per_track;
        break;
    case WBEM_DISK_TRACKS:
        number = g_hardware_profile.disk_bytes / g_hardware_profile.disk_bytes_per_sector /
                 g_hardware_profile.disk_tracks_per_cylinder / g_hardware_profile.disk_sectors_per_track *
                 g_hardware_profile.disk_tracks_per_cylinder;
        break;
    case WBEM_DISK_PNP_ID:
        hardware_disk_instance_id(buffer);
        text = buffer;
        break;
    case WBEM_SYSTEM_MANUFACTURER:
        text = g_hardware_profile.system_manufacturer;
        break;
    case WBEM_SYSTEM_MODEL:
        text = g_hardware_profile.system_model;
        break;
    case WBEM_DISK_MODEL:
        text = g_hardware_profile.disk_model;
        break;
    case WBEM_DISK_SERIAL:
        text = g_hardware_profile.disk_serial;
        break;
    case WBEM_DISK_FIRMWARE:
        text = g_hardware_profile.disk_firmware;
        break;
    case WBEM_GPU_MANUFACTURER:
        text = g_hardware_profile.gpu_manufacturer;
        break;
    case WBEM_GPU_DRIVER_VERSION:
        text = g_hardware_profile.gpu_driver_version;
        break;
    case WBEM_CPU_CORES:
        number = g_hardware_profile.performance_cores + g_hardware_profile.efficiency_cores;
        break;
    case WBEM_LOGICAL_PROCESSORS:
        number = hardware_logical_processors();
        break;
    case WBEM_L2_KB:
        number = cache_kb(2);
        break;
    case WBEM_L3_KB:
        number = cache_kb(3);
        break;
    case WBEM_PROCESSOR_ID: {
        unsigned regs[4] = {0};
        runtime_current_cpuid(1, 0, regs);
        static const wchar_t hex[] = L"0123456789ABCDEF";
        for (int i = 0; i < 8; i++) {
            buffer[i] = hex[(regs[3] >> (28 - 4 * i)) & 0xF];
            buffer[8 + i] = hex[(regs[0] >> (28 - 4 * i)) & 0xF];
        }
        buffer[16] = 0;
        text = buffer;
        break;
    }
    case WBEM_MEMORY_BYTES:
        number = g_hardware_profile.memory_bytes;
        break;
    case WBEM_PACKAGES:
        number = 1;
        break;
    case WBEM_MEMORY_KB:
        number = g_hardware_profile.memory_bytes / 1024;
        break;
    case WBEM_FREE_MEMORY_KB:
        number = g_hardware_profile.available_memory_bytes / 1024;
        break;
    case WBEM_GPU_NAME:
        text = g_hardware_profile.gpu;
        break;
    case WBEM_GPU_RAM:
        number =
            g_hardware_profile.gpu_memory_bytes < 0xFFFFFFFFull ? g_hardware_profile.gpu_memory_bytes : 0xFFFFFFFFull;
        break;
    case WBEM_GPU_PNP_ID: {
        wchar_t id[128] = {0};
        hardware_gpu_id(id);
        swprintf(buffer, 128, L"%ls\\0000", id);
        text = buffer;
        break;
    }
    case WBEM_DISK_BYTES:
        number = g_hardware_profile.disk_bytes;
        break;
    case WBEM_FREE_DISK_BYTES:
        number = g_hardware_profile.free_disk_bytes;
        break;
    case WBEM_TEMPERATURE_KELVIN:
        number = g_hardware_profile.temperature_tenths + 2732u;
        break;
    case WBEM_TEMPERATURE_CELSIUS:
        number = g_hardware_profile.temperature_tenths;
        break;
    case WBEM_FAN_RPM:
        number = g_hardware_profile.fan_rpm;
        break;
    case WBEM_TEXT:
        text = p->text;
        break;
    case WBEM_TRUE:
        number = 1;
        break;
    case WBEM_MEMORY_CAPACITY:
        number = g_hardware_profile.memory_bytes / g_hardware_profile.memory_modules;
        break;
    case WBEM_MEMORY_SPEED:
        number = g_hardware_profile.memory_speed_mhz;
        break;
    case WBEM_MEMORY_MANUFACTURER:
        text = g_hardware_profile.memory_manufacturer;
        break;
    case WBEM_MEMORY_PART:
        text = g_hardware_profile.memory_part_number;
        break;
    case WBEM_MEMORY_SERIAL:
        swprintf(buffer, 128, L"UC%06lu", instance_index + 1);
        text = buffer;
        break;
    case WBEM_MEMORY_LOCATOR:
        swprintf(buffer, 128, L"DIMM%lu", instance_index);
        text = buffer;
        break;
    case WBEM_MEMORY_BANK:
        swprintf(buffer, 128, L"BANK%lu", instance_index);
        text = buffer;
        break;
    case WBEM_MEMORY_TAG:
        swprintf(buffer, 128, L"PhysicalMemory%lu", instance_index);
        text = buffer;
        break;
    case WBEM_MEMORY_FORM_FACTOR:
        number = 8;
        break;
    case WBEM_MEMORY_WIDTH:
        number = 64;
        break;
    case WBEM_MEMORY_TYPE:
        number = 0;
        break;
    case WBEM_MEMORY_SMBIOS_TYPE:
        number = 34;
        break;
    case WBEM_MEMORY_TYPE_DETAIL:
        number = 128;
        break;
    case WBEM_MEMORY_VOLTAGE:
        number = 1100;
        break;
    case WBEM_MEMORY_RANK:
        number = 1;
        break;
    }
    if (text == NULL && vt == VT_BSTR) {
        decimal_format(number, buffer);
        text = buffer;
    }
    if (text != NULL) {
        V_VT(out) = VT_BSTR;
        V_BSTR(out) = SysAllocString(text);
    } else if (p->type == CIM_BOOLEAN) {
        V_VT(out) = VT_BOOL;
        V_BOOL(out) = number ? VARIANT_TRUE : VARIANT_FALSE;
    } else {
        V_VT(out) = VT_I4;
        V_I4(out) = (LONG)(ULONG)number;
    }
    if (V_VT(out) == VT_BSTR && V_BSTR(out) == NULL)
        common_failure_fatal(&(common_failure_t){.operation = "SysAllocString", .status = (uint32_t)E_OUTOFMEMORY});
}

/* 记录本次生成的固定属性。 */
void wbem_profile_log(const char *entry, LPCWSTR klass, LPCWSTR name, const VARIANT *value)
{
    common_errors_t saved = common_errors_save();
    char *c = hardware_utf8(klass), *n = hardware_utf8(name), *v = variant_text(value);
    call_log_result("%s 画像生成：%s.%s=%s，返回=0x00000000", entry, c, n, v);
    common_free(c);
    common_free(n);
    common_free(v);
    common_errors_restore(saved);
}

const wchar_t *const wbem_system_names[WBEM_SYSTEM_PROPERTY_COUNT] = {L"__CLASS", L"__GENUS", L"__NAMESPACE",
                                                                      L"__RELPATH", L"__PROPERTY_COUNT"};

/* 固定实例路径的唯一生成器，属性读取及 GetObject 匹配共用；返回 BSTR 归 caller。 */
static BSTR profile_relpath(const wbem_class_t *klass, ULONG instance_index)
{
    if (name_equal(klass->name, L"Win32_PhysicalMemory")) {
        wchar_t path[96] = {0};
        swprintf(path, 96, L"Win32_PhysicalMemory.Tag=\"PhysicalMemory%lu\"", instance_index);
        return bstr_of(path);
    }
    return bstr_of(klass->relpath);
}

/* 按类、实例序号和属性名生成画像值及 CIMTYPE；命中时 VARIANT 由调用方清理。 */
bool wbem_profile_value(const wbem_class_t *klass, ULONG instance_index, LPCWSTR name, VARIANT *value, CIMTYPE *type)
{
    common_errors_t saved = common_errors_save();
    const wbem_property_t *property = wbem_property_find(klass, name);
    if (property != NULL) {
        VariantInit(value);
        profile_variant(property, instance_index, value);
        *type = property->type;
        common_errors_restore(saved);
        return true;
    }
    /* 固定实例的系统字段也供筛选直接读取，不创建临时COM对象。 */
    static const CIMTYPE types[] = {CIM_STRING, CIM_SINT32, CIM_STRING, CIM_STRING, CIM_SINT32};
    for (size_t i = 0; i < WBEM_SYSTEM_PROPERTY_COUNT; i++) {
        if (!name_equal(wbem_system_names[i], name))
            continue;
        VariantInit(value);
        *type = types[i];
        if (i == 1 || i == 4) {
            V_VT(value) = VT_I4;
            V_I4(value) = i == 1 ? 2 : (LONG)klass->property_count;
        } else {
            const wchar_t *text = klass->name;
            if (i == 2)
                text = klass->name_space;
            V_VT(value) = VT_BSTR;
            V_BSTR(value) = i == 3 ? profile_relpath(klass, instance_index) : bstr_of(text);
        }
        common_errors_restore(saved);
        return true;
    }
    common_errors_restore(saved);
    return false;
}

/* 对象路径只解析请求文本，不访问原生对象、属性或路径解析器。 */
static bool path_space(wchar_t c) { return c == L' ' || c == L'\t' || c == L'\r' || c == L'\n'; }
static bool path_name(wchar_t c)
{
    return (lower(c) >= L'a' && lower(c) <= L'z') || (c >= L'0' && c <= L'9') || c == L'_';
}
static const wchar_t *path_skip_space(const wchar_t *p, const wchar_t *end)
{
    while (p != end && path_space(*p))
        p++;
    return p;
}

/* 单键实例规范为小写 key=value，单例规范为 @；字符串只在引号内消费转义。 */
static HRESULT path_identity(const wchar_t *p, const wchar_t *end, wchar_t *identity)
{
    wchar_t *out = identity;
    p = path_skip_space(p, end);
    if (p != end && *p == L'=') {
        p = path_skip_space(p + 1, end);
        if (p == end || *p++ != L'@' || path_skip_space(p, end) != end)
            return WBEM_E_INVALID_OBJECT_PATH;
        *out++ = L'@';
    } else {
        if (p == end || *p++ != L'.')
            return WBEM_E_INVALID_OBJECT_PATH;
        p = path_skip_space(p, end);
        if (p == end || (!(lower(*p) >= L'a' && lower(*p) <= L'z') && *p != L'_'))
            return WBEM_E_INVALID_OBJECT_PATH;
        while (p != end && path_name(*p))
            *out++ = lower(*p++);
        p = path_skip_space(p, end);
        if (p == end || *p++ != L'=')
            return WBEM_E_INVALID_OBJECT_PATH;
        *out++ = L'=';
        p = path_skip_space(p, end);
        if (p == end || (*p != L'\'' && *p != L'"'))
            return WBEM_E_INVALID_OBJECT_PATH;
        wchar_t quote = *p++;
        while (p != end && *p != quote) {
            if (*p == L'\\')
                p++;
            if (p == end || *p == 0)
                return WBEM_E_INVALID_OBJECT_PATH;
            *out++ = lower(*p++);
        }
        if (p == end || path_skip_space(p + 1, end) != end)
            return WBEM_E_INVALID_OBJECT_PATH;
    }
    *out = 0;
    return WBEM_S_NO_ERROR;
}

/* 返回 true 表示已识别表内类，结果（含失败）只由固定定义决定。
 * 成功 object 是创建引用；调用方接管或 Release；表外不改输出。 */
static bool image_object(BSTR path, IWbemClassObject **object, HRESULT *result)
{
    const wchar_t *end = path + SysStringLen(path);
    const wchar_t *p = path_skip_space(path, end), *name_space = NULL;
    size_t namespace_length = 0;
    const wchar_t *prefix = p;
    while (prefix != end && (path_name(*prefix) || *prefix == L'\\' || path_space(*prefix)))
        prefix++;
    if (prefix != end && *prefix == L':') {
        name_space = p;
        const wchar_t *namespace_end = prefix;
        while (namespace_end != name_space && path_space(namespace_end[-1]))
            namespace_end--;
        namespace_length = (size_t)(namespace_end - name_space);
        p = path_skip_space(prefix + 1, end);
    }
    const wchar_t *name = p;
    while (p != end && path_name(*p))
        p++;
    const wbem_class_t *klass = wbem_class_find(name, (size_t)(p - name));
    if (klass == NULL)
        return false;
    *object = NULL;
    *result = WBEM_E_NOT_FOUND;
    if (name_space != NULL &&
        (namespace_length != wcslen(klass->name_space) || _wcsnicmp(name_space, klass->name_space, namespace_length)))
        return true;
    p = path_skip_space(p, end);
    wbem_object_kind_t kind = p == end ? WBEM_OBJECT_CLASS : WBEM_OBJECT_INSTANCE;
    ULONG index = 0;
    if (kind == WBEM_OBJECT_INSTANCE) {
        wchar_t *identity = common_alloc(((size_t)(end - p) + 1) * sizeof(*identity));
        *result = path_identity(p, end, identity);
        if (SUCCEEDED(*result)) {
            *result = WBEM_E_NOT_FOUND;
            for (; index < wbem_profile_instances(klass); index++) {
                BSTR fixed = profile_relpath(klass, index);
                wchar_t *expected = common_alloc((SysStringLen(fixed) + 1) * sizeof(*expected));
                path_identity(fixed + wcslen(klass->name), fixed + SysStringLen(fixed), expected);
                bool equal = !wcscmp(identity, expected);
                common_free(expected);
                SysFreeString(fixed);
                if (equal) {
                    *result = WBEM_S_NO_ERROR;
                    break;
                }
            }
        }
        common_free(identity);
        if (FAILED(*result))
            return true;
    }
    wbem_query_t *query = wbem_query_create_class(klass);
    *object = wbem_view_create(query, index, kind);
    wbem_query_release(query);
    *result = WBEM_S_NO_ERROR;
    return true;
}

HRESULT STDMETHODCALLTYPE wbem_hook_get_object(IWbemServices *self, const BSTR path, long flags,
                                               IWbemContext *context, IWbemClassObject **object,
                                               IWbemCallResult **call_result)
{
    if (path == NULL || SysStringLen(path) == 0)
        return self->lpVtbl->GetObject(self, path, flags, context, object, call_result);
    common_errors_t saved = common_errors_save();
    IWbemClassObject *generated = NULL;
    HRESULT result = WBEM_S_NO_ERROR;
    bool handled = image_object(path, &generated, &result);
    common_errors_restore(saved);
    if (!handled)
        return self->lpVtbl->GetObject(self, path, flags, context, object, call_result);
    if (object != NULL)
        *object = NULL;
    if (call_result != NULL)
        *call_result = NULL;
    if (flags & WBEM_FLAG_RETURN_IMMEDIATELY) {
        *call_result = wbem_call_result_create(generated, result);
        if (generated != NULL)
            generated->lpVtbl->Release(generated);
        return WBEM_S_NO_ERROR;
    }
    if (object != NULL)
        *object = generated;
    else if (generated != NULL)
        generated->lpVtbl->Release(generated);
    return result;
}

HRESULT STDMETHODCALLTYPE wbem_hook_get_object_async(IWbemServices *self, const BSTR path, long flags,
                                                     IWbemContext *context, IWbemObjectSink *sink)
{
    if (path == NULL || SysStringLen(path) == 0)
        return self->lpVtbl->GetObjectAsync(self, path, flags, context, sink);
    common_errors_t saved = common_errors_save();
    IWbemClassObject *object = NULL;
    HRESULT terminal = WBEM_S_NO_ERROR;
    bool handled = image_object(path, &object, &terminal);
    common_errors_restore(saved);
    if (!handled)
        return self->lpVtbl->GetObjectAsync(self, path, flags, context, sink);
    bool sink_owned = false;
    HRESULT result = WBEM_S_NO_ERROR;
    __try {
        saved = common_errors_save();
        sink->lpVtbl->AddRef(sink);
        sink_owned = true;
        common_errors_restore(saved);
        if (object != NULL) {
            __try {
                terminal = sink->lpVtbl->Indicate(sink, 1, &object);
            } __finally {
                saved = common_errors_save();
                IWbemClassObject *released = object;
                object = NULL;
                released->lpVtbl->Release(released);
                common_errors_restore(saved);
            }
        }
        result = sink->lpVtbl->SetStatus(sink, WBEM_STATUS_COMPLETE, terminal, NULL, NULL);
    } __finally {
        saved = common_errors_save();
        if (object != NULL)
            object->lpVtbl->Release(object);
        __try {
            if (sink_owned)
                sink->lpVtbl->Release(sink);
        } __finally {
            common_errors_restore(saved);
        }
    }
    return FAILED(result) ? result : WBEM_S_NO_ERROR;
}

static bool wql_language(BSTR language)
{
    common_errors_t saved = common_errors_save();
    bool result = CompareStringOrdinal(language, (int)SysStringLen(language), L"WQL", 3, TRUE) == CSTR_EQUAL;
    common_errors_restore(saved);
    return result;
}

HRESULT STDMETHODCALLTYPE wbem_hook_exec_query(IWbemServices *self, const BSTR language, const BSTR query, long flags,
                                               IWbemContext *context, IEnumWbemClassObject **result)
{
    if (!wql_language(language))
        return self->lpVtbl->ExecQuery(self, language, query, flags, context, result);
    wbem_query_t *plan = wbem_query_create_wql(query);
    if (!plan)
        return self->lpVtbl->ExecQuery(self, language, query, flags, context, result);
    *result = wbem_enum_create(plan);
    wbem_query_release(plan);
    return WBEM_S_NO_ERROR;
}

HRESULT STDMETHODCALLTYPE wbem_hook_create_instance_enum(IWbemServices *self, const BSTR filter, long flags,
                                                         IWbemContext *context, IEnumWbemClassObject **result)
{
    const wbem_class_t *klass = wbem_class_find(filter, SysStringLen(filter));
    if (!klass)
        return self->lpVtbl->CreateInstanceEnum(self, filter, flags, context, result);
    wbem_query_t *plan = wbem_query_create_class(klass);
    *result = wbem_enum_create(plan);
    wbem_query_release(plan);
    return WBEM_S_NO_ERROR;
}

/* 叶锁只领取索引，筛选和对象创建均在锁外完成。 */


/* 回调与对象释放之间保留回调的错误值；没有跨返回任务或 provider 引用。 */


HRESULT STDMETHODCALLTYPE wbem_hook_exec_query_async(IWbemServices *self, const BSTR language, const BSTR query,
                                                     long flags, IWbemContext *context, IWbemObjectSink *sink)
{
    if (!wql_language(language))
        return self->lpVtbl->ExecQueryAsync(self, language, query, flags, context, sink);
    wbem_query_t *plan = wbem_query_create_wql(query);
    if (!plan)
        return self->lpVtbl->ExecQueryAsync(self, language, query, flags, context, sink);
    HRESULT result = WBEM_S_NO_ERROR;
    __try {
        result = wbem_enum_deliver(plan, sink);
    } __finally {
        common_errors_t saved = common_errors_save();
        wbem_query_release(plan);
        common_errors_restore(saved);
    }
    return result;
}

HRESULT STDMETHODCALLTYPE wbem_hook_create_instance_enum_async(IWbemServices *self, const BSTR filter, long flags,
                                                               IWbemContext *context, IWbemObjectSink *sink)
{
    const wbem_class_t *klass = wbem_class_find(filter, SysStringLen(filter));
    if (!klass)
        return self->lpVtbl->CreateInstanceEnumAsync(self, filter, flags, context, sink);
    wbem_query_t *plan = wbem_query_create_class(klass);
    HRESULT result = WBEM_S_NO_ERROR;
    __try {
        result = wbem_enum_deliver(plan, sink);
    } __finally {
        common_errors_t saved = common_errors_save();
        wbem_query_release(plan);
        common_errors_restore(saved);
    }
    return result;
}

