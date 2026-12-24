#include "wbem_int.h"
#include "../hardware/hardware.h"
#include "../../api/api.h"
#include <stdio.h>
#include <wchar.h>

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
    {L"InstanceName", WBEM_INSTANCE_KEY, CIM_STRING, NULL},
    {L"CurrentTemperature", WBEM_TEMPERATURE_KELVIN, CIM_UINT32, NULL},
    {L"Active", WBEM_TRUE, CIM_BOOLEAN, NULL},
};

static const wbem_property_t probe_properties[] = {
    {L"DeviceID", WBEM_INSTANCE_KEY, CIM_STRING, NULL},
    {L"Name", WBEM_TEXT, CIM_STRING, L"Numeric Sensor"},
    {L"CurrentReading", WBEM_TEMPERATURE_CELSIUS, CIM_SINT32, NULL},
    {L"Status", WBEM_TEXT, CIM_STRING, L"OK"},
};

static const wbem_property_t fan_properties[] = {
    {L"DeviceID", WBEM_INSTANCE_KEY, CIM_STRING, NULL},     {L"Name", WBEM_TEXT, CIM_STRING, L"Cooling Device"},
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
    {L"Tag", WBEM_INSTANCE_KEY, CIM_STRING, NULL},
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
    {L"Win32_Processor", L"ROOT\\CIMV2", L"DeviceID", L"CPU0", processor_properties,
     sizeof(processor_properties) / sizeof(processor_properties[0])},
    {L"Win32_ComputerSystem", L"ROOT\\CIMV2", L"Name", L"PROFILE", system_properties,
     sizeof(system_properties) / sizeof(system_properties[0])},
    {L"Win32_OperatingSystem", L"ROOT\\CIMV2", NULL, NULL, os_properties,
     sizeof(os_properties) / sizeof(os_properties[0])},
    {L"Win32_VideoController", L"ROOT\\CIMV2", L"DeviceID", L"VideoController0", video_properties,
     sizeof(video_properties) / sizeof(video_properties[0])},
    {L"Win32_DiskDrive", L"ROOT\\CIMV2", L"DeviceID", L"\\\\.\\PHYSICALDRIVE0", disk_properties,
     sizeof(disk_properties) / sizeof(disk_properties[0])},
    {L"Win32_LogicalDisk", L"ROOT\\CIMV2", L"DeviceID", L"C:", logical_disk_properties,
     sizeof(logical_disk_properties) / sizeof(logical_disk_properties[0])},
    {L"MSAcpi_ThermalZoneTemperature", L"ROOT\\WMI", L"InstanceName", L"ACPI\\ThermalZone\\TZ00_0", thermal_properties,
     sizeof(thermal_properties) / sizeof(thermal_properties[0])},
    {L"Win32_TemperatureProbe", L"ROOT\\CIMV2", L"DeviceID", L"TemperatureProbe0",
     probe_properties, sizeof(probe_properties) / sizeof(probe_properties[0])},
    {L"Win32_Fan", L"ROOT\\CIMV2", L"DeviceID", L"Fan0", fan_properties,
     sizeof(fan_properties) / sizeof(fan_properties[0])},
    {L"Win32_PhysicalMemory", L"ROOT\\CIMV2", L"Tag", NULL, memory_properties,
     sizeof(memory_properties) / sizeof(memory_properties[0])},
};

const wbem_class_t *wbem_class_find(LPCWSTR name, uint64_t length)
{
    for (size_t i = 0; i < sizeof(wbem_classes) / sizeof(wbem_classes[0]); i++)
        if (wcslen(wbem_classes[i].name) == length &&
            CompareStringOrdinal(name, (int)length, wbem_classes[i].name, (int)length, TRUE) == CSTR_EQUAL)
            return &wbem_classes[i];
    return NULL;
}

const wbem_property_t *wbem_property_find(const wbem_class_t *klass, LPCWSTR name)
{
    for (size_t i = 0; i < klass->property_count; i++)
        if ((_wcsicmp(klass->properties[i].name, name) == 0))
            return &klass->properties[i];
    return NULL;
}

ULONG wbem_profile_instances(const wbem_class_t *klass)
{
    return klass->key_name != NULL && klass->key_value == NULL ? g_hardware_profile.memory_modules : 1;
}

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

static const wchar_t *instance_key_value(const wbem_class_t *klass, ULONG index, wchar_t buffer[32])
{
    if (klass->key_value != NULL)
        return klass->key_value;
    swprintf(buffer, 32, L"PhysicalMemory%lu", index);
    return buffer;
}

static void profile_variant(const wbem_class_t *klass, const wbem_property_t *p, ULONG instance_index, VARIANT *out)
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
        hardware_query_cpuid(1, 0, regs);
        swprintf(buffer, 128, L"%08X%08X", regs[3], regs[0]);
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
    case WBEM_INSTANCE_KEY:
        text = instance_key_value(klass, instance_index, buffer);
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
        swprintf(buffer, 128, L"%llu", (unsigned long long)number);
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
        common_failure_fatal("operation=SysAllocString status=0x%08x", (unsigned)E_OUTOFMEMORY);
}

void wbem_profile_log(const char *entry, LPCWSTR klass, LPCWSTR name, const VARIANT *value)
{
    switch (V_VT(value)) {
    case VT_BSTR: {
        char *text = call_format_wide(V_BSTR(value), SysStringLen(V_BSTR(value)));
        trace_log("%s 画像生成：%ls.%ls=%s", entry, klass, name, text);
        common_free(text);
        break;
    }
    case VT_BOOL:
        trace_log("%s 画像生成：%ls.%ls=%d", entry, klass, name, V_BOOL(value) != 0);
        break;
    case VT_I4:
        trace_log("%s 画像生成：%ls.%ls=%ld", entry, klass, name, V_I4(value));
        break;
    case VT_EMPTY:
    case VT_NULL:
        trace_log("%s 画像生成：%ls.%ls=NULL", entry, klass, name);
        break;
    default:
        trace_log("%s 画像生成：%ls.%ls=VARIANT(vt=%u)", entry, klass, name, (unsigned)V_VT(value));
        break;
    }
}

const wbem_system_field_t wbem_system_fields[WBEM_SYSTEM_PROPERTY_COUNT] = {
    [WBEM_SYSTEM_CLASS] = {L"__CLASS", CIM_STRING},
    [WBEM_SYSTEM_GENUS] = {L"__GENUS", CIM_SINT32},
    [WBEM_SYSTEM_NAMESPACE] = {L"__NAMESPACE", CIM_STRING},
    [WBEM_SYSTEM_RELPATH] = {L"__RELPATH", CIM_STRING},
    [WBEM_SYSTEM_PROPERTY_COUNT_FIELD] = {L"__PROPERTY_COUNT", CIM_SINT32},
};

int wbem_system_property_find(LPCWSTR name)
{
    for (int field = 0; field < WBEM_SYSTEM_PROPERTY_COUNT; field++)
        if (CompareStringOrdinal(wbem_system_fields[field].name, -1, name, -1, TRUE) == CSTR_EQUAL)
            return field;
    return -1;
}

BSTR wbem_profile_relpath(const wbem_class_t *klass, ULONG instance_index)
{
    size_t class_length = wcslen(klass->name);
    size_t name_length = 0;
    wchar_t index_buffer[32] = {0};
    const wchar_t *key = NULL;
    size_t length = class_length + 2;
    if (klass->key_name != NULL) {
        name_length = wcslen(klass->key_name);
        key = instance_key_value(klass, instance_index, index_buffer);
        length = class_length + name_length + 4;
        for (const wchar_t *ch = key; *ch != 0; ch++)
            length += *ch == L'\\' || *ch == L'"' ? 2 : 1;
    }

    BSTR result = SysAllocStringLen(NULL, (UINT)length);
    if (result == NULL)
        common_failure_fatal("operation=SysAllocStringLen status=0x%08x", (unsigned)E_OUTOFMEMORY);
    memcpy(result, klass->name, class_length * sizeof(*result));
    wchar_t *out = result + class_length;
    if (key == NULL) {
        *out++ = L'=';
        *out++ = L'@';
    } else {
        *out++ = L'.';
        memcpy(out, klass->key_name, name_length * sizeof(*out));
        out += name_length;
        *out++ = L'=';
        *out++ = L'"';
        for (const wchar_t *ch = key; *ch != 0; ch++) {
            if (*ch == L'\\' || *ch == L'"')
                *out++ = L'\\';
            *out++ = *ch;
        }
        *out++ = L'"';
    }
    *out = 0;
    return result;
}

void wbem_system_property_value(const wbem_class_t *klass, ULONG index, wbem_object_kind_t kind,
    ULONG count, wbem_system_property_t field, VARIANT *value, CIMTYPE *type)
{
    if (type != NULL)
        *type = wbem_system_fields[field].type;
    if (value == NULL)
        return;

    VariantInit(value);
    switch (field) {
    case WBEM_SYSTEM_CLASS:
        V_BSTR(value) = SysAllocString(klass->name);
        break;
    case WBEM_SYSTEM_GENUS:
        V_VT(value) = VT_I4;
        V_I4(value) = kind == WBEM_OBJECT_CLASS ? 1 : 2;
        return;
    case WBEM_SYSTEM_NAMESPACE:
        V_BSTR(value) = SysAllocString(klass->name_space);
        break;
    case WBEM_SYSTEM_RELPATH:
        V_BSTR(value) = kind == WBEM_OBJECT_CLASS ? SysAllocString(klass->name) : wbem_profile_relpath(klass, index);
        break;
    case WBEM_SYSTEM_PROPERTY_COUNT_FIELD:
        V_VT(value) = VT_I4;
        V_I4(value) = (LONG)count;
        return;
    }
    if (V_BSTR(value) == NULL)
        common_failure_fatal("operation=SysAllocString status=0x%08x", (unsigned)E_OUTOFMEMORY);
    V_VT(value) = VT_BSTR;
}

bool wbem_profile_value(const wbem_class_t *klass, ULONG instance_index, LPCWSTR name, VARIANT *value, CIMTYPE *type)
{
    const wbem_property_t *property = wbem_property_find(klass, name);
    if (property != NULL) {
        VariantInit(value);
        profile_variant(klass, property, instance_index, value);
        *type = property->type;
        return true;
    }

    int field = wbem_system_property_find(name);
    if (field < 0)
        return false;
    wbem_system_property_value(klass, instance_index, WBEM_OBJECT_INSTANCE, (ULONG)klass->property_count,
        (wbem_system_property_t)field, value, type);
    return true;
}
