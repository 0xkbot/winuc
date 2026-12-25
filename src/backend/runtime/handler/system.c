#include "qemu/osdep.h"
#include "uc_priv.h"
#include "../runtime.h"
#include "system_policy.h"
#include <wchar.h>
#include <limits.h>
typedef struct system_platform { WORD architecture, native_architecture; } system_platform_t;
static system_platform_t system_platform;
system_application_bounds_t system_application_bounds;

void system_init(void)
{
    SYSTEM_INFO info = {0}, native = {0};
    GetSystemInfo(&info); GetNativeSystemInfo(&native);
    system_application_bounds.minimum = (uintptr_t)info.lpMinimumApplicationAddress;
    system_application_bounds.maximum = (uintptr_t)info.lpMaximumApplicationAddress;
    system_platform.architecture = info.wProcessorArchitecture;
    system_platform.native_architecture = native.wProcessorArchitecture;
}
static DWORD memory_load(uint64_t total, uint64_t available) { return (DWORD)((total - available) * 100 / total); }

/* Write the fixed topology or return its required Win32 byte count. */
static BOOL topo_win32(bool ex, LOGICAL_PROCESSOR_RELATIONSHIP relation, void *buffer, PDWORD length)
{
    DWORD required = (DWORD)hardware_topology_write(ex, relation, NULL), capacity = *length;
    *length = required;
    if (capacity < required) { SetLastError(ERROR_INSUFFICIENT_BUFFER); return FALSE; }
    hardware_topology_write(ex, relation, buffer);
    trace_log("处理器拓扑画像生成：bytes=%lu", required);
    return TRUE;
}

enum {
    KERNEL32_SYSTEM_INFO,
    KERNEL32_NATIVE_SYSTEM_INFO,
    KERNEL32_GLOBAL_MEMORY_STATUS_EX,
    KERNEL32_GLOBAL_MEMORY_STATUS,
    KERNEL32_PHYSICALLY_INSTALLED_SYSTEM_MEMORY,
    KERNEL32_LOGICAL_PROCESSOR_INFORMATION,
    KERNEL32_PROCESSOR_FEATURE_PRESENT,
    KERNEL32_ACTIVE_PROCESSOR_COUNT,
    KERNEL32_ACTIVE_PROCESSOR_GROUP_COUNT,
    KERNEL32_MAXIMUM_PROCESSOR_COUNT,
    KERNEL32_MAXIMUM_PROCESSOR_GROUP_COUNT,
    KERNEL32_SYSTEM_CPU_SET_INFORMATION,
    KERNEL32_SYSTEM_EXPORT_COUNT,
};

enum {
    KERNELBASE_SYSTEM_INFO,
    KERNELBASE_NATIVE_SYSTEM_INFO,
    KERNELBASE_GLOBAL_MEMORY_STATUS_EX,
    KERNELBASE_GLOBAL_MEMORY_STATUS,
    KERNELBASE_PHYSICALLY_INSTALLED_SYSTEM_MEMORY,
    KERNELBASE_LOGICAL_PROCESSOR_INFORMATION,
    KERNELBASE_LOGICAL_PROCESSOR_INFORMATION_EX,
    KERNELBASE_PROCESSOR_FEATURE_PRESENT,
    KERNELBASE_ACTIVE_PROCESSOR_COUNT,
    KERNELBASE_ACTIVE_PROCESSOR_GROUP_COUNT,
    KERNELBASE_MAXIMUM_PROCESSOR_COUNT,
    KERNELBASE_MAXIMUM_PROCESSOR_GROUP_COUNT,
    KERNELBASE_SYSTEM_CPU_SET_INFORMATION,
    KERNELBASE_SYSTEM_EXPORT_COUNT,
};

enum {
    SYSTEM_PFX_INITIALIZE,
    SYSTEM_ETW_EVENT_REGISTER,
    SYSTEM_ETW_EVENT_UNREGISTER,
    SYSTEM_NTDLL_EXPORT_COUNT,
};

static api_export_define_t kernel32_exports[KERNEL32_SYSTEM_EXPORT_COUNT];
static api_export_define_t kernelbase_exports[KERNELBASE_SYSTEM_EXPORT_COUNT];
static api_export_define_t ntdll_exports[SYSTEM_NTDLL_EXPORT_COUNT];

enum { ETW_REGISTRATION_LIMIT = 1024 };
static SRWLOCK etw_registration_lock = SRWLOCK_INIT;
static REGHANDLE etw_registrations[ETW_REGISTRATION_LIMIT];
static REGHANDLE etw_registration_sequence;

/* Combine the selected architecture and native address limits with the processor profile. */
static void system_win32_info(LPSYSTEM_INFO info, WORD architecture, const char *name)
{
    SYSTEM_INFO local = {0};
    local.wProcessorArchitecture = architecture;
    local.dwPageSize = g_page_size;
    local.lpMinimumApplicationAddress = (PVOID)system_application_bounds.minimum;
    local.lpMaximumApplicationAddress = (PVOID)system_application_bounds.maximum;
    local.dwActiveProcessorMask = (DWORD_PTR)hardware_processor_mask();
    local.dwNumberOfProcessors = hardware_logical_processors();
    local.dwProcessorType = architecture == PROCESSOR_ARCHITECTURE_AMD64
        ? PROCESSOR_AMD_X8664 : PROCESSOR_INTEL_PENTIUM;
    local.dwAllocationGranularity = g_allocation_granularity;
    local.wProcessorLevel = (WORD)hardware_signature_family();
    local.wProcessorRevision = (WORD)((hardware_signature_model() << 8) | (g_hardware_profile.cpu_signature & 15));
    *info = local;
    trace_log("%s 画像生成：processors=%lu", name, local.dwNumberOfProcessors);
}

/* Combine the process architecture and actual address boundaries with the fixed CPU profile. */
static VOID WINAPI system_get_info(LPSYSTEM_INFO info)
{
    system_win32_info(info, system_platform.architecture, "GetSystemInfo");
}

/* Use the native architecture with the process address boundaries and fixed CPU profile. */
static VOID WINAPI system_get_native_info(LPSYSTEM_INFO info)
{
    system_win32_info(info, system_platform.native_architecture, "GetNativeSystemInfo");
}

/* Replace the three physical memory fields after a successful extended query. */
static void system_memory_status_ex(LPMEMORYSTATUSEX status)
{
    status->dwMemoryLoad = memory_load(g_hardware_profile.memory_bytes, g_hardware_profile.available_memory_bytes);
    status->ullTotalPhys = g_hardware_profile.memory_bytes;
    status->ullAvailPhys = g_hardware_profile.available_memory_bytes;
    trace_log("GlobalMemoryStatusEx 画像生成：physical=%llu", status->ullTotalPhys);
}

/* Fill the legacy SIZE_T fields after Windows returns, including PE32 saturation. */
static void system_memory_status(LPMEMORYSTATUS status)
{
    status->dwMemoryLoad = memory_load(g_hardware_profile.memory_bytes, g_hardware_profile.available_memory_bytes);
    status->dwTotalPhys = g_hardware_profile.memory_bytes > SIZE_MAX ? SIZE_MAX : (SIZE_T)g_hardware_profile.memory_bytes;
    status->dwAvailPhys = g_hardware_profile.available_memory_bytes > SIZE_MAX ? SIZE_MAX : (SIZE_T)g_hardware_profile.available_memory_bytes;
    trace_log("GlobalMemoryStatus 画像生成：physical=%llu", (uint64_t)status->dwTotalPhys);
}

/* kernel32: Use the original BOOL to decide whether to replace the extended physical memory fields. */
static BOOL WINAPI hook_kernel32_global_memory_status_ex(LPMEMORYSTATUSEX status)
{
    BOOL result = ((__typeof__(&GlobalMemoryStatusEx))
        kernel32_exports[KERNEL32_GLOBAL_MEMORY_STATUS_EX].function->target)(status);
    if (result) system_memory_status_ex(status);
    return result;
}

/* kernel32: Generate the legacy physical memory fields after the original call returns. */
static VOID WINAPI hook_kernel32_global_memory_status(LPMEMORYSTATUS status)
{
    ((__typeof__(&GlobalMemoryStatus))
        kernel32_exports[KERNEL32_GLOBAL_MEMORY_STATUS].function->target)(status);
    system_memory_status(status);
}

/* kernel32: Return the configured physical memory in kilobytes. */
static BOOL WINAPI hook_kernel32_get_physically_installed_system_memory(PULONGLONG kilobytes)
{
    *kilobytes = g_hardware_profile.memory_bytes / 1024;
    trace_log("GetPhysicallyInstalledSystemMemory 画像生成：KB=%llu", *kilobytes);
    return TRUE;
}

/* kernel32: Write the fixed topology using legacy record sizes. */
static BOOL WINAPI hook_kernel32_get_logical_processor_information(PSYSTEM_LOGICAL_PROCESSOR_INFORMATION buffer, PDWORD length)
{
    return topo_win32(false, RelationAll, buffer, length);
}

/* kernel32: Answer feature presence from the CPU profile used by the runtime. */
static BOOL WINAPI hook_kernel32_is_processor_feature_present(DWORD feature)
{
    BOOL result = hardware_processor_feature(feature);
    trace_log("IsProcessorFeaturePresent 画像生成：feature=%lu，present=%d", feature, result);
    return result;
}
/* Group zero and the all-groups request both use the single-group profile. */
static DWORD system_processor_count(__typeof__(&GetActiveProcessorCount) original, WORD group)
{
    if (group != 0 && group != ALL_PROCESSOR_GROUPS)
        return original(group);
    trace_log("处理器数量画像生成：count=%u", hardware_logical_processors());
    return hardware_logical_processors();
}

/* kernel32: Use the fixed active count for group zero or all groups. */
static DWORD WINAPI hook_kernel32_get_active_processor_count(WORD group)
{
    return system_processor_count((__typeof__(&GetActiveProcessorCount))
        kernel32_exports[KERNEL32_ACTIVE_PROCESSOR_COUNT].function->target, group);
}

/* kernel32: Return the active group count of the single-group profile. */
static WORD WINAPI hook_kernel32_get_active_processor_group_count(void)
{
    trace_log("处理器组画像生成：count=1");
    return 1;
}

/* kernel32: Use the fixed maximum count for group zero or all groups. */
static DWORD WINAPI hook_kernel32_get_maximum_processor_count(WORD group)
{
    return system_processor_count((__typeof__(&GetMaximumProcessorCount))
        kernel32_exports[KERNEL32_MAXIMUM_PROCESSOR_COUNT].function->target, group);
}

/* kernel32: Return the maximum group count of the single-group profile. */
static WORD WINAPI hook_kernel32_get_maximum_processor_group_count(void)
{
    trace_log("处理器组画像生成：count=1");
    return 1;
}

/* Return the required byte count and deliver the fixed CPU sets when the buffer fits. */
static BOOL WINAPI system_cpu_set_information(SYSTEM_CPU_SET_INFORMATION *information,
    ULONG length, PULONG returned, HANDLE process, ULONG flags)
{
    ULONG required = hardware_logical_processors() * sizeof(*information);
    *returned = required;
    if (length < required) {
        SetLastError(ERROR_INSUFFICIENT_BUFFER);
        return FALSE;
    }
    hardware_cpu_set_write(information);
    trace_log("GetSystemCpuSetInformation 画像生成：bytes=%lu", required);
    return TRUE;
}

/* kernelbase: Use the original BOOL to decide whether to replace the extended physical memory fields. */
static BOOL WINAPI hook_kernelbase_global_memory_status_ex(LPMEMORYSTATUSEX status)
{
    BOOL result = ((__typeof__(&GlobalMemoryStatusEx))
        kernelbase_exports[KERNELBASE_GLOBAL_MEMORY_STATUS_EX].function->target)(status);
    if (result) system_memory_status_ex(status);
    return result;
}

/* kernelbase: Generate the legacy physical memory fields after the original call returns. */
static VOID WINAPI hook_kernelbase_global_memory_status(LPMEMORYSTATUS status)
{
    ((__typeof__(&GlobalMemoryStatus))
        kernelbase_exports[KERNELBASE_GLOBAL_MEMORY_STATUS].function->target)(status);
    system_memory_status(status);
}

/* kernelbase: Return the configured physical memory in kilobytes. */
static BOOL WINAPI hook_kernelbase_get_physically_installed_system_memory(PULONGLONG kilobytes)
{
    *kilobytes = g_hardware_profile.memory_bytes / 1024;
    trace_log("GetPhysicallyInstalledSystemMemory 画像生成：KB=%llu", *kilobytes);
    return TRUE;
}

/* kernelbase: Write the fixed topology using legacy record sizes. */
static BOOL WINAPI hook_kernelbase_get_logical_processor_information(PSYSTEM_LOGICAL_PROCESSOR_INFORMATION buffer, PDWORD length)
{
    return topo_win32(false, RelationAll, buffer, length);
}

/* kernelbase: Generate known topology relations and pass other relations to Windows. */
static BOOL WINAPI hook_kernelbase_get_logical_processor_information_ex(LOGICAL_PROCESSOR_RELATIONSHIP relation, PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX buffer, PDWORD length)
{
    if (!hardware_relation_known(relation))
        return ((__typeof__(&GetLogicalProcessorInformationEx))
            kernelbase_exports[KERNELBASE_LOGICAL_PROCESSOR_INFORMATION_EX].function->target)(
            relation, buffer, length);
    return topo_win32(true, relation, buffer, length);
}

/* kernelbase: Answer feature presence from the CPU profile used by the runtime. */
static BOOL WINAPI hook_kernelbase_is_processor_feature_present(DWORD feature)
{
    BOOL result = hardware_processor_feature(feature);
    trace_log("IsProcessorFeaturePresent 画像生成：feature=%lu，present=%d", feature, result);
    return result;
}

/* kernelbase: Use the fixed active count for group zero or all groups. */
static DWORD WINAPI hook_kernelbase_get_active_processor_count(WORD group)
{
    return system_processor_count((__typeof__(&GetActiveProcessorCount))
        kernelbase_exports[KERNELBASE_ACTIVE_PROCESSOR_COUNT].function->target, group);
}

/* kernelbase: Return the active group count of the single-group profile. */
static WORD WINAPI hook_kernelbase_get_active_processor_group_count(void)
{
    trace_log("处理器组画像生成：count=1");
    return 1;
}

/* kernelbase: Use the fixed maximum count for group zero or all groups. */
static DWORD WINAPI hook_kernelbase_get_maximum_processor_count(WORD group)
{
    return system_processor_count((__typeof__(&GetMaximumProcessorCount))
        kernelbase_exports[KERNELBASE_MAXIMUM_PROCESSOR_COUNT].function->target, group);
}

/* kernelbase: Return the maximum group count of the single-group profile. */
static WORD WINAPI hook_kernelbase_get_maximum_processor_group_count(void)
{
    trace_log("处理器组画像生成：count=1");
    return 1;
}

/* Supply real application address limits to the fixed basic information branch. */
static NTSTATUS system_query_basic_information(PVOID info, ULONG length, PULONG returned)
{
    return system_write_basic(system_application_bounds.minimum, system_application_bounds.maximum,
        info, length, returned);
}

/* ntdll: Initialize the Wine prefix table layout and delegate to ntdll on Windows. */
static VOID NTAPI hook_ntdll_pfx_initialize(prefix_table_t *table)
{
    if (!g_platform_wine) {
        ((__typeof__(&PfxInitialize))ntdll_exports[SYSTEM_PFX_INITIALIZE].function->target)(table);
        return;
    }

    table->node_type_code = 0x0200;
    table->name_length = 0;
    table->next_prefix_tree = (struct prefix_table_entry *)table;
}

/* ntdll: Allocate a Wine registration handle and use the original ETW registration on Windows. */
static ULONG NTAPI hook_ntdll_etw_event_register(LPCGUID provider, PENABLECALLBACK callback,
    PVOID context, PREGHANDLE handle)
{
    if (!g_platform_wine)
        return ((__typeof__(&EtwEventRegister))ntdll_exports[SYSTEM_ETW_EVENT_REGISTER].function->target)(
            provider, callback, context, handle);

    if (!callback && context)
        return ERROR_INVALID_PARAMETER;
    if (!provider || !handle) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return ERROR_INVALID_PARAMETER;
    }

    *handle = 0;
    REGHANDLE registration = 0;
    AcquireSRWLockExclusive(&etw_registration_lock);
    for (size_t slot = 0; slot < ETW_REGISTRATION_LIMIT; ++slot) {
        if (etw_registrations[slot] == 0) {
            registration = ++etw_registration_sequence;
            etw_registrations[slot] = registration;
            break;
        }
    }
    ReleaseSRWLockExclusive(&etw_registration_lock);

    if (registration == 0) {
        SetLastError(ERROR_OUTOFMEMORY);
        return ERROR_OUTOFMEMORY;
    }
    *handle = registration;
    return ERROR_SUCCESS;
}

/* ntdll: Release a Wine registration slot and use the original ETW release on Windows. */
static ULONG NTAPI hook_ntdll_etw_event_unregister(REGHANDLE handle)
{
    if (!g_platform_wine)
        return ((__typeof__(&EtwEventUnregister))ntdll_exports[SYSTEM_ETW_EVENT_UNREGISTER].function->target)(handle);

    bool removed = false;
    if (handle != 0) {
        AcquireSRWLockExclusive(&etw_registration_lock);
        for (size_t slot = 0; slot < ETW_REGISTRATION_LIMIT; ++slot) {
            if (etw_registrations[slot] == handle) {
                etw_registrations[slot] = 0;
                removed = true;
                break;
            }
        }
        ReleaseSRWLockExclusive(&etw_registration_lock);
    }
    if (!removed) {
        SetLastError(ERROR_INVALID_HANDLE);
        return ERROR_INVALID_HANDLE;
    }
    return ERROR_SUCCESS;
}

static api_export_define_t kernel32_exports[KERNEL32_SYSTEM_EXPORT_COUNT] = {
    [KERNEL32_SYSTEM_INFO] = API_EXPORT(GetSystemInfo, system_get_info),
    [KERNEL32_NATIVE_SYSTEM_INFO] = API_EXPORT(GetNativeSystemInfo, system_get_native_info),
    [KERNEL32_GLOBAL_MEMORY_STATUS_EX] = API_EXPORT(GlobalMemoryStatusEx, hook_kernel32_global_memory_status_ex),
    [KERNEL32_GLOBAL_MEMORY_STATUS] = API_EXPORT(GlobalMemoryStatus, hook_kernel32_global_memory_status),
    [KERNEL32_PHYSICALLY_INSTALLED_SYSTEM_MEMORY] = API_EXPORT(GetPhysicallyInstalledSystemMemory, hook_kernel32_get_physically_installed_system_memory),
    [KERNEL32_LOGICAL_PROCESSOR_INFORMATION] = API_EXPORT(GetLogicalProcessorInformation, hook_kernel32_get_logical_processor_information),
    [KERNEL32_PROCESSOR_FEATURE_PRESENT] = API_EXPORT(IsProcessorFeaturePresent, hook_kernel32_is_processor_feature_present),
    [KERNEL32_ACTIVE_PROCESSOR_COUNT] = API_EXPORT(GetActiveProcessorCount, hook_kernel32_get_active_processor_count),
    [KERNEL32_ACTIVE_PROCESSOR_GROUP_COUNT] = API_EXPORT(GetActiveProcessorGroupCount, hook_kernel32_get_active_processor_group_count),
    [KERNEL32_MAXIMUM_PROCESSOR_COUNT] = API_EXPORT(GetMaximumProcessorCount, hook_kernel32_get_maximum_processor_count),
    [KERNEL32_MAXIMUM_PROCESSOR_GROUP_COUNT] = API_EXPORT(GetMaximumProcessorGroupCount, hook_kernel32_get_maximum_processor_group_count),
    [KERNEL32_SYSTEM_CPU_SET_INFORMATION] = API_EXPORT(GetSystemCpuSetInformation, system_cpu_set_information),
};
API_EXPORT_MODULE(L"kernel32.dll", kernel32_exports);

static api_export_define_t kernelbase_exports[KERNELBASE_SYSTEM_EXPORT_COUNT] = {
    [KERNELBASE_SYSTEM_INFO] = API_EXPORT(GetSystemInfo, system_get_info),
    [KERNELBASE_NATIVE_SYSTEM_INFO] = API_EXPORT(GetNativeSystemInfo, system_get_native_info),
    [KERNELBASE_GLOBAL_MEMORY_STATUS_EX] = API_EXPORT(GlobalMemoryStatusEx, hook_kernelbase_global_memory_status_ex),
    [KERNELBASE_GLOBAL_MEMORY_STATUS] = API_EXPORT(GlobalMemoryStatus, hook_kernelbase_global_memory_status),
    [KERNELBASE_PHYSICALLY_INSTALLED_SYSTEM_MEMORY] = API_EXPORT(GetPhysicallyInstalledSystemMemory, hook_kernelbase_get_physically_installed_system_memory),
    [KERNELBASE_LOGICAL_PROCESSOR_INFORMATION] = API_EXPORT(GetLogicalProcessorInformation, hook_kernelbase_get_logical_processor_information),
    [KERNELBASE_LOGICAL_PROCESSOR_INFORMATION_EX] = API_EXPORT(GetLogicalProcessorInformationEx, hook_kernelbase_get_logical_processor_information_ex),
    [KERNELBASE_PROCESSOR_FEATURE_PRESENT] = API_EXPORT(IsProcessorFeaturePresent, hook_kernelbase_is_processor_feature_present),
    [KERNELBASE_ACTIVE_PROCESSOR_COUNT] = API_EXPORT(GetActiveProcessorCount, hook_kernelbase_get_active_processor_count),
    [KERNELBASE_ACTIVE_PROCESSOR_GROUP_COUNT] = API_EXPORT(GetActiveProcessorGroupCount, hook_kernelbase_get_active_processor_group_count),
    [KERNELBASE_MAXIMUM_PROCESSOR_COUNT] = API_EXPORT(GetMaximumProcessorCount, hook_kernelbase_get_maximum_processor_count),
    [KERNELBASE_MAXIMUM_PROCESSOR_GROUP_COUNT] = API_EXPORT(GetMaximumProcessorGroupCount, hook_kernelbase_get_maximum_processor_group_count),
    [KERNELBASE_SYSTEM_CPU_SET_INFORMATION] = API_EXPORT(GetSystemCpuSetInformation, system_cpu_set_information),
};
API_EXPORT_MODULE(L"kernelbase.dll", kernelbase_exports);

static api_export_define_t ntdll_exports[SYSTEM_NTDLL_EXPORT_COUNT] = {
    [SYSTEM_PFX_INITIALIZE] = API_EXPORT(PfxInitialize, hook_ntdll_pfx_initialize),
    [SYSTEM_ETW_EVENT_REGISTER] = {"EtwEventRegister",
        (uintptr_t)_Generic(hook_ntdll_etw_event_register, __typeof__(&EtwEventRegister): hook_ntdll_etw_event_register),
        &API_SIGNATURE(EventRegister), NULL},
    [SYSTEM_ETW_EVENT_UNREGISTER] = {"EtwEventUnregister",
        (uintptr_t)_Generic(hook_ntdll_etw_event_unregister, __typeof__(&EtwEventUnregister): hook_ntdll_etw_event_unregister),
        &API_SIGNATURE(EventUnregister), NULL},
};
API_EXPORT_MODULE(L"ntdll.dll", ntdll_exports);
