#include "qemu/osdep.h"
#include "uc_priv.h"
#include "../runtime.h"
#include "system_policy.h"
#include "sigdb_exports.h"
#include <wchar.h>
#include <limits.h>
typedef struct system_platform { gaddr_t minimum_address, maximum_address; WORD architecture, native_architecture; } system_platform_t;
static system_platform_t system_platform;
void system_init(void)
{
    SYSTEM_INFO info = {0}, native = {0};
    GetSystemInfo(&info); GetNativeSystemInfo(&native);
    system_platform.minimum_address = (uintptr_t)info.lpMinimumApplicationAddress;
    system_platform.maximum_address = (uintptr_t)info.lpMaximumApplicationAddress;
    system_platform.architecture = info.wProcessorArchitecture;
    system_platform.native_architecture = native.wProcessorArchitecture;
}
static DWORD memory_load(uint64_t total, uint64_t available) { return (DWORD)((total - available) * 100 / total); }
static BOOL topo_win32(bool ex, LOGICAL_PROCESSOR_RELATIONSHIP relation, void *buffer, PDWORD length)
{
    DWORD required = (DWORD)hardware_topology_write(ex, relation, NULL), capacity = *length;
    *length = required;
    if (capacity < required) { SetLastError(ERROR_INSUFFICIENT_BUFFER); return FALSE; }
    hardware_topology_write(ex, relation, buffer);
    trace_log("处理器拓扑画像生成：bytes=%lu", required);
    return TRUE;
}
static api_export_define_t kernel32_exports[12];
static api_export_define_t kernelbase_exports[13];
static api_export_define_t ntdll_exports[5];

enum { ETW_REGISTRATION_LIMIT = 1024 };
static SRWLOCK etw_registration_lock = SRWLOCK_INIT;
static REGHANDLE etw_registrations[ETW_REGISTRATION_LIMIT];
static REGHANDLE etw_registration_sequence;

static void system_win32_info(LPSYSTEM_INFO info, WORD architecture, const char *name)
{
    SYSTEM_INFO local = {0};
    local.wProcessorArchitecture = architecture;
    local.dwPageSize = g_page_size;
    local.lpMinimumApplicationAddress = (PVOID)(uintptr_t)system_platform.minimum_address;
    local.lpMaximumApplicationAddress = (PVOID)(uintptr_t)system_platform.maximum_address;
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

static VOID WINAPI system_get_info(LPSYSTEM_INFO info)
{
    system_win32_info(info, system_platform.architecture, "GetSystemInfo");
}

static VOID WINAPI system_get_native_info(LPSYSTEM_INFO info)
{
    system_win32_info(info, system_platform.native_architecture, "GetNativeSystemInfo");
}

static BOOL WINAPI hook_kernel32_global_memory_status_ex(LPMEMORYSTATUSEX status)
{
    BOOL result = ((__typeof__(&GlobalMemoryStatusEx))(uintptr_t)kernel32_exports[2].function->target)(status);
    if (result) { status->dwMemoryLoad = memory_load(g_hardware_profile.memory_bytes, g_hardware_profile.available_memory_bytes);
        status->ullTotalPhys = g_hardware_profile.memory_bytes; status->ullAvailPhys = g_hardware_profile.available_memory_bytes;
        trace_log("GlobalMemoryStatusEx 画像生成：physical=%llu", status->ullTotalPhys); }
    return result;
}
static VOID WINAPI hook_kernel32_global_memory_status(LPMEMORYSTATUS status)
{
    ((__typeof__(&GlobalMemoryStatus))(uintptr_t)kernel32_exports[3].function->target)(status);
    status->dwMemoryLoad = memory_load(g_hardware_profile.memory_bytes, g_hardware_profile.available_memory_bytes);
    status->dwTotalPhys = g_hardware_profile.memory_bytes > SIZE_MAX ? SIZE_MAX : (SIZE_T)g_hardware_profile.memory_bytes;
    status->dwAvailPhys = g_hardware_profile.available_memory_bytes > SIZE_MAX ? SIZE_MAX : (SIZE_T)g_hardware_profile.available_memory_bytes;
    trace_log("GlobalMemoryStatus 画像生成：physical=%llu", (uint64_t)status->dwTotalPhys);
}
static BOOL WINAPI hook_kernel32_get_physically_installed_system_memory(PULONGLONG kilobytes)
{
    *kilobytes = g_hardware_profile.memory_bytes / 1024;
    trace_log("GetPhysicallyInstalledSystemMemory 画像生成：KB=%llu", *kilobytes);
    return TRUE;
}
static BOOL WINAPI hook_kernel32_get_logical_processor_information(PSYSTEM_LOGICAL_PROCESSOR_INFORMATION buffer, PDWORD length)
{
    return topo_win32(false, RelationAll, buffer, length);
}
static BOOL WINAPI hook_kernel32_is_processor_feature_present(DWORD feature)
{
    BOOL result = hardware_processor_feature(feature);
    trace_log("IsProcessorFeaturePresent 画像生成：feature=%lu，present=%d", feature, result);
    return result;
}
static DWORD WINAPI hook_kernel32_get_active_processor_count(WORD group)
{
    if (group != 0 && group != ALL_PROCESSOR_GROUPS) return ((__typeof__(&GetActiveProcessorCount))(uintptr_t)kernel32_exports[7].function->target)(group);
    trace_log("处理器数量画像生成：count=%u", hardware_logical_processors());
    return hardware_logical_processors();
}
static WORD WINAPI hook_kernel32_get_active_processor_group_count(void)
{
    trace_log("处理器组画像生成：count=1");
    return 1;
}
static DWORD WINAPI hook_kernel32_get_maximum_processor_count(WORD group)
{
    if (group != 0 && group != ALL_PROCESSOR_GROUPS) return ((__typeof__(&GetMaximumProcessorCount))(uintptr_t)kernel32_exports[9].function->target)(group);
    trace_log("处理器数量画像生成：count=%u", hardware_logical_processors());
    return hardware_logical_processors();
}
static WORD WINAPI hook_kernel32_get_maximum_processor_group_count(void)
{
    trace_log("处理器组画像生成：count=1");
    return 1;
}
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

static BOOL WINAPI hook_kernelbase_global_memory_status_ex(LPMEMORYSTATUSEX status)
{
    BOOL result = ((__typeof__(&GlobalMemoryStatusEx))(uintptr_t)kernelbase_exports[2].function->target)(status);
    if (result) { status->dwMemoryLoad = memory_load(g_hardware_profile.memory_bytes, g_hardware_profile.available_memory_bytes);
        status->ullTotalPhys = g_hardware_profile.memory_bytes; status->ullAvailPhys = g_hardware_profile.available_memory_bytes;
        trace_log("GlobalMemoryStatusEx 画像生成：physical=%llu", status->ullTotalPhys); }
    return result;
}
static VOID WINAPI hook_kernelbase_global_memory_status(LPMEMORYSTATUS status)
{
    ((__typeof__(&GlobalMemoryStatus))(uintptr_t)kernelbase_exports[3].function->target)(status);
    status->dwMemoryLoad = memory_load(g_hardware_profile.memory_bytes, g_hardware_profile.available_memory_bytes);
    status->dwTotalPhys = g_hardware_profile.memory_bytes > SIZE_MAX ? SIZE_MAX : (SIZE_T)g_hardware_profile.memory_bytes;
    status->dwAvailPhys = g_hardware_profile.available_memory_bytes > SIZE_MAX ? SIZE_MAX : (SIZE_T)g_hardware_profile.available_memory_bytes;
    trace_log("GlobalMemoryStatus 画像生成：physical=%llu", (uint64_t)status->dwTotalPhys);
}
static BOOL WINAPI hook_kernelbase_get_physically_installed_system_memory(PULONGLONG kilobytes)
{
    *kilobytes = g_hardware_profile.memory_bytes / 1024;
    trace_log("GetPhysicallyInstalledSystemMemory 画像生成：KB=%llu", *kilobytes);
    return TRUE;
}
static BOOL WINAPI hook_kernelbase_get_logical_processor_information(PSYSTEM_LOGICAL_PROCESSOR_INFORMATION buffer, PDWORD length)
{
    return topo_win32(false, RelationAll, buffer, length);
}
static BOOL WINAPI hook_kernelbase_get_logical_processor_information_ex(LOGICAL_PROCESSOR_RELATIONSHIP relation, PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX buffer, PDWORD length)
{
    if (!hardware_relation_known(relation)) return ((__typeof__(&GetLogicalProcessorInformationEx))(uintptr_t)kernelbase_exports[6].function->target)(relation, buffer, length);
    return topo_win32(true, relation, buffer, length);
}
static BOOL WINAPI hook_kernelbase_is_processor_feature_present(DWORD feature)
{
    BOOL result = hardware_processor_feature(feature);
    trace_log("IsProcessorFeaturePresent 画像生成：feature=%lu，present=%d", feature, result);
    return result;
}
static DWORD WINAPI hook_kernelbase_get_active_processor_count(WORD group)
{
    if (group != 0 && group != ALL_PROCESSOR_GROUPS) return ((__typeof__(&GetActiveProcessorCount))(uintptr_t)kernelbase_exports[8].function->target)(group);
    trace_log("处理器数量画像生成：count=%u", hardware_logical_processors());
    return hardware_logical_processors();
}
static WORD WINAPI hook_kernelbase_get_active_processor_group_count(void)
{
    trace_log("处理器组画像生成：count=1");
    return 1;
}
static DWORD WINAPI hook_kernelbase_get_maximum_processor_count(WORD group)
{
    if (group != 0 && group != ALL_PROCESSOR_GROUPS) return ((__typeof__(&GetMaximumProcessorCount))(uintptr_t)kernelbase_exports[10].function->target)(group);
    trace_log("处理器数量画像生成：count=%u", hardware_logical_processors());
    return hardware_logical_processors();
}
static WORD WINAPI hook_kernelbase_get_maximum_processor_group_count(void)
{
    trace_log("处理器组画像生成：count=1");
    return 1;
}

static NTSTATUS WINAPI hook_ntdll_nt_query_system_information(SYSTEM_INFORMATION_CLASS info_class, PVOID info, ULONG length, PULONG returned)
{
    switch ((ULONG)info_class) {
    case SYSTEM_CLASS_BASIC_INFORMATION:
        return system_write_basic((ULONG_PTR)system_platform.minimum_address,
            (ULONG_PTR)system_platform.maximum_address, info, length, returned);
    case SYSTEM_CLASS_KERNEL_DEBUGGER_INFORMATION:
        return system_write_debugger(info, length, returned);
    case SYSTEM_CLASS_LOGICAL_PROCESSOR_INFORMATION:
        return system_nt_topology(false, RelationAll, info, length, returned);
    default:
        return ((__typeof__(&NtQuerySystemInformation))ntdll_exports[0].function->target)(
            info_class, info, length, returned);
    }
}

static NTSTATUS WINAPI hook_ntdll_nt_query_system_information_ex(SYSTEM_INFORMATION_CLASS info_class,
    PVOID input, ULONG input_length, PVOID info, ULONG length, PULONG returned)
{
    return system_nt_query_information_ex((__typeof__(&NtQuerySystemInformationEx))ntdll_exports[1].function->target,
        info_class, input, input_length, info, length, returned);
}

static VOID NTAPI hook_ntdll_pfx_initialize(prefix_table_t *table)
{
    if (!g_platform_wine) {
        ((__typeof__(&PfxInitialize))ntdll_exports[2].function->target)(table);
        return;
    }

    table->node_type_code = 0x0200;
    table->name_length = 0;
    table->next_prefix_tree = (struct prefix_table_entry *)table;
}

static ULONG NTAPI hook_ntdll_etw_event_register(LPCGUID provider, PENABLECALLBACK callback,
    PVOID context, PREGHANDLE handle)
{
    if (!g_platform_wine)
        return ((__typeof__(&EtwEventRegister))ntdll_exports[3].function->target)(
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

static ULONG NTAPI hook_ntdll_etw_event_unregister(REGHANDLE handle)
{
    if (!g_platform_wine)
        return ((__typeof__(&EtwEventUnregister))ntdll_exports[4].function->target)(handle);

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

HANDLER_INSTRUCTION_ENTRY(system_nt_query_system_information_instruction,
    hook_ntdll_nt_query_system_information, (SYSTEM_INFORMATION_CLASS info_class, PVOID info, ULONG length, PULONG returned), 4, 0)
HANDLER_INSTRUCTION_ENTRY(system_nt_query_system_information_ex_instruction,
    hook_ntdll_nt_query_system_information_ex, (SYSTEM_INFORMATION_CLASS info_class, PVOID input, ULONG input_length, PVOID info, ULONG length, PULONG returned), 6, 2)

static api_export_define_t ntdll_syscalls[] = {
API_SYSCALL(NtQuerySystemInformation, system_nt_query_system_information_instruction),
API_SYSCALL(NtQuerySystemInformationEx, system_nt_query_system_information_ex_instruction) };
API_SYSCALL_MODULE(L"ntdll.dll", ntdll_syscalls);

static api_export_define_t kernel32_exports[12] = {
    API_EXPORT(GetSystemInfo, system_get_info),
    API_EXPORT(GetNativeSystemInfo, system_get_native_info),
    API_EXPORT(GlobalMemoryStatusEx, hook_kernel32_global_memory_status_ex),
    API_EXPORT(GlobalMemoryStatus, hook_kernel32_global_memory_status),
    API_EXPORT(GetPhysicallyInstalledSystemMemory, hook_kernel32_get_physically_installed_system_memory),
    API_EXPORT(GetLogicalProcessorInformation, hook_kernel32_get_logical_processor_information),
    API_EXPORT(IsProcessorFeaturePresent, hook_kernel32_is_processor_feature_present),
    API_EXPORT(GetActiveProcessorCount, hook_kernel32_get_active_processor_count),
    API_EXPORT(GetActiveProcessorGroupCount, hook_kernel32_get_active_processor_group_count),
    API_EXPORT(GetMaximumProcessorCount, hook_kernel32_get_maximum_processor_count),
    API_EXPORT(GetMaximumProcessorGroupCount, hook_kernel32_get_maximum_processor_group_count),
    API_EXPORT(GetSystemCpuSetInformation, system_cpu_set_information),
};
API_EXPORT_MODULE(L"kernel32.dll", kernel32_exports);

static api_export_define_t kernelbase_exports[13] = {
    API_EXPORT(GetSystemInfo, system_get_info),
    API_EXPORT(GetNativeSystemInfo, system_get_native_info),
    API_EXPORT(GlobalMemoryStatusEx, hook_kernelbase_global_memory_status_ex),
    API_EXPORT(GlobalMemoryStatus, hook_kernelbase_global_memory_status),
    API_EXPORT(GetPhysicallyInstalledSystemMemory, hook_kernelbase_get_physically_installed_system_memory),
    API_EXPORT(GetLogicalProcessorInformation, hook_kernelbase_get_logical_processor_information),
    API_EXPORT(GetLogicalProcessorInformationEx, hook_kernelbase_get_logical_processor_information_ex),
    API_EXPORT(IsProcessorFeaturePresent, hook_kernelbase_is_processor_feature_present),
    API_EXPORT(GetActiveProcessorCount, hook_kernelbase_get_active_processor_count),
    API_EXPORT(GetActiveProcessorGroupCount, hook_kernelbase_get_active_processor_group_count),
    API_EXPORT(GetMaximumProcessorCount, hook_kernelbase_get_maximum_processor_count),
    API_EXPORT(GetMaximumProcessorGroupCount, hook_kernelbase_get_maximum_processor_group_count),
    API_EXPORT(GetSystemCpuSetInformation, system_cpu_set_information),
};
API_EXPORT_MODULE(L"kernelbase.dll", kernelbase_exports);

static api_export_define_t ntdll_exports[5] = {
    API_EXPORT(NtQuerySystemInformation, hook_ntdll_nt_query_system_information),
    API_EXPORT(NtQuerySystemInformationEx, hook_ntdll_nt_query_system_information_ex),
    API_EXPORT(PfxInitialize, hook_ntdll_pfx_initialize),
    {"EtwEventRegister",
        (uintptr_t)_Generic(hook_ntdll_etw_event_register, __typeof__(&EtwEventRegister): hook_ntdll_etw_event_register),
        &API_SIGNATURE(EventRegister), NULL},
    {"EtwEventUnregister",
        (uintptr_t)_Generic(hook_ntdll_etw_event_unregister, __typeof__(&EtwEventUnregister): hook_ntdll_etw_event_unregister),
        &API_SIGNATURE(EventUnregister), NULL},
};
API_EXPORT_MODULE(L"ntdll.dll", ntdll_exports);
