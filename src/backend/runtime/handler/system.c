#include "qemu/osdep.h"
#include "uc_priv.h"
#include "../runtime.h"
#include "backend/runtime/handler/hardware/hardware.h"
#include "sigdb_exports.h"
#include <wchar.h>
#include <limits.h>
WINBASEAPI BOOL WINAPI GetSystemCpuSetInformation(PSYSTEM_CPU_SET_INFORMATION, ULONG, PULONG, HANDLE, ULONG);
NTSYSAPI NTSTATUS NTAPI NtQuerySystemInformationEx(SYSTEM_INFORMATION_CLASS, PVOID, ULONG, PVOID, ULONG, PULONG);

typedef struct system_platform { gaddr_t minimum_address, maximum_address; WORD architecture, native_architecture; } system_platform_t;
#if !defined(WINUC_WOW64_NATIVE)
static system_platform_t system_platform;
#endif
enum { SYSTEM_CLASS_BASIC_INFORMATION = 0x00, SYSTEM_CLASS_KERNEL_DEBUGGER_INFORMATION = 0x23, SYSTEM_CLASS_LOGICAL_PROCESSOR_INFORMATION = 0x49, SYSTEM_CLASS_LOGICAL_PROCESSOR_AND_GROUP_INFORMATION = 0x6B };
typedef struct system_basic_information {
    ULONG reserved, timer_resolution, page_size, physical_pages, lowest_page, highest_page, allocation_granularity;
    ULONG_PTR minimum_address, maximum_address;
    KAFFINITY active_mask;
    CCHAR processors;
} system_basic_information_t;
typedef struct system_kernel_debugger_information { BOOLEAN enabled, not_present; } system_kernel_debugger_information_t;
#if !defined(WINUC_WOW64_NATIVE)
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
#endif
static NTSTATUS topo_nt(bool ex, LOGICAL_PROCESSOR_RELATIONSHIP relation, PVOID info, ULONG length, PULONG returned)
{
    ULONG required = (ULONG)hardware_topology_write(ex, relation, NULL);
    if (returned) *returned = required;
    if (length < required) return (NTSTATUS)0xc0000004;
    hardware_topology_write(ex, relation, info);
    trace_log("处理器拓扑画像生成：bytes=%lu", required);
    return 0;
}
#if !defined(WINUC_WOW64_NATIVE)
static api_export_define_t kernel32_exports[12];

static api_export_define_t kernelbase_exports[13];

static api_export_define_t ntdll_exports[2];

static VOID WINAPI hook_kernel32_get_system_info(LPSYSTEM_INFO info)
{
    SYSTEM_INFO local = {0};
    local.wProcessorArchitecture = system_platform.architecture;
    local.dwPageSize = g_page_size;
    local.lpMinimumApplicationAddress = (PVOID)(uintptr_t)system_platform.minimum_address;
    local.lpMaximumApplicationAddress = (PVOID)(uintptr_t)system_platform.maximum_address;
    local.dwActiveProcessorMask = (DWORD_PTR)hardware_processor_mask();
    local.dwNumberOfProcessors = hardware_logical_processors();
    local.dwProcessorType = local.wProcessorArchitecture == PROCESSOR_ARCHITECTURE_AMD64 ? PROCESSOR_AMD_X8664 : PROCESSOR_INTEL_PENTIUM;
    local.dwAllocationGranularity = g_allocation_granularity;
    local.wProcessorLevel = (WORD)hardware_signature_family();
    local.wProcessorRevision = (WORD)((hardware_signature_model() << 8) | (g_hardware_profile.cpu_signature & 15));
    *info = local;
    trace_log("GetSystemInfo 画像生成：processors=%lu", local.dwNumberOfProcessors);
}

static VOID WINAPI hook_kernel32_get_native_system_info(LPSYSTEM_INFO info)
{
    SYSTEM_INFO local = {0};
    local.wProcessorArchitecture = system_platform.native_architecture;
    local.dwPageSize = g_page_size;
    local.lpMinimumApplicationAddress = (PVOID)(uintptr_t)system_platform.minimum_address;
    local.lpMaximumApplicationAddress = (PVOID)(uintptr_t)system_platform.maximum_address;
    local.dwActiveProcessorMask = (DWORD_PTR)hardware_processor_mask();
    local.dwNumberOfProcessors = hardware_logical_processors();
    local.dwProcessorType = local.wProcessorArchitecture == PROCESSOR_ARCHITECTURE_AMD64 ? PROCESSOR_AMD_X8664 : PROCESSOR_INTEL_PENTIUM;
    local.dwAllocationGranularity = g_allocation_granularity;
    local.wProcessorLevel = (WORD)hardware_signature_family();
    local.wProcessorRevision = (WORD)((hardware_signature_model() << 8) | (g_hardware_profile.cpu_signature & 15));
    *info = local;
    trace_log("GetNativeSystemInfo 画像生成：processors=%lu", local.dwNumberOfProcessors);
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

static BOOL WINAPI hook_kernel32_get_system_cpu_set_information(PSYSTEM_CPU_SET_INFORMATION information, ULONG length, PULONG returned, HANDLE process, ULONG flags)
{
    ULONG required = hardware_logical_processors() * sizeof(SYSTEM_CPU_SET_INFORMATION);
    *returned = required;
    if (length < required) { SetLastError(ERROR_INSUFFICIENT_BUFFER); return FALSE; }
    for (unsigned i = 0; i < hardware_logical_processors(); ++i) {
        SYSTEM_CPU_SET_INFORMATION local = {0};
        local.Size = sizeof(local); local.Type = CpuSetInformation;
        local.CpuSet.Id = 0x100 + i; local.CpuSet.Group = 0;
        local.CpuSet.LogicalProcessorIndex = (BYTE)i;
        local.CpuSet.CoreIndex = (BYTE)(i < 16 ? i / 2 : i - 8);
        local.CpuSet.LastLevelCacheIndex = 0; local.CpuSet.NumaNodeIndex = 0;
        local.CpuSet.EfficiencyClass = i < 16 ? 1 : 0;
        information[i] = local;
    }
    trace_log("GetSystemCpuSetInformation 画像生成：bytes=%lu", required);
    return TRUE;
}

static VOID WINAPI hook_kernelbase_get_system_info(LPSYSTEM_INFO info)
{
    SYSTEM_INFO local = {0};
    local.wProcessorArchitecture = system_platform.architecture;
    local.dwPageSize = g_page_size;
    local.lpMinimumApplicationAddress = (PVOID)(uintptr_t)system_platform.minimum_address;
    local.lpMaximumApplicationAddress = (PVOID)(uintptr_t)system_platform.maximum_address;
    local.dwActiveProcessorMask = (DWORD_PTR)hardware_processor_mask();
    local.dwNumberOfProcessors = hardware_logical_processors();
    local.dwProcessorType = local.wProcessorArchitecture == PROCESSOR_ARCHITECTURE_AMD64 ? PROCESSOR_AMD_X8664 : PROCESSOR_INTEL_PENTIUM;
    local.dwAllocationGranularity = g_allocation_granularity;
    local.wProcessorLevel = (WORD)hardware_signature_family();
    local.wProcessorRevision = (WORD)((hardware_signature_model() << 8) | (g_hardware_profile.cpu_signature & 15));
    *info = local;
    trace_log("GetSystemInfo 画像生成：processors=%lu", local.dwNumberOfProcessors);
}

static VOID WINAPI hook_kernelbase_get_native_system_info(LPSYSTEM_INFO info)
{
    SYSTEM_INFO local = {0};
    local.wProcessorArchitecture = system_platform.native_architecture;
    local.dwPageSize = g_page_size;
    local.lpMinimumApplicationAddress = (PVOID)(uintptr_t)system_platform.minimum_address;
    local.lpMaximumApplicationAddress = (PVOID)(uintptr_t)system_platform.maximum_address;
    local.dwActiveProcessorMask = (DWORD_PTR)hardware_processor_mask();
    local.dwNumberOfProcessors = hardware_logical_processors();
    local.dwProcessorType = local.wProcessorArchitecture == PROCESSOR_ARCHITECTURE_AMD64 ? PROCESSOR_AMD_X8664 : PROCESSOR_INTEL_PENTIUM;
    local.dwAllocationGranularity = g_allocation_granularity;
    local.wProcessorLevel = (WORD)hardware_signature_family();
    local.wProcessorRevision = (WORD)((hardware_signature_model() << 8) | (g_hardware_profile.cpu_signature & 15));
    *info = local;
    trace_log("GetNativeSystemInfo 画像生成：processors=%lu", local.dwNumberOfProcessors);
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

static BOOL WINAPI hook_kernelbase_get_system_cpu_set_information(PSYSTEM_CPU_SET_INFORMATION information, ULONG length, PULONG returned, HANDLE process, ULONG flags)
{
    ULONG required = hardware_logical_processors() * sizeof(SYSTEM_CPU_SET_INFORMATION);
    *returned = required;
    if (length < required) { SetLastError(ERROR_INSUFFICIENT_BUFFER); return FALSE; }
    for (unsigned i = 0; i < hardware_logical_processors(); ++i) {
        SYSTEM_CPU_SET_INFORMATION local = {0};
        local.Size = sizeof(local); local.Type = CpuSetInformation;
        local.CpuSet.Id = 0x100 + i; local.CpuSet.Group = 0;
        local.CpuSet.LogicalProcessorIndex = (BYTE)i;
        local.CpuSet.CoreIndex = (BYTE)(i < 16 ? i / 2 : i - 8);
        local.CpuSet.LastLevelCacheIndex = 0; local.CpuSet.NumaNodeIndex = 0;
        local.CpuSet.EfficiencyClass = i < 16 ? 1 : 0;
        information[i] = local;
    }
    trace_log("GetSystemCpuSetInformation 画像生成：bytes=%lu", required);
    return TRUE;
}
#endif
HANDLER_LOCAL NTSTATUS WINAPI hook_ntdll_nt_query_system_information(SYSTEM_INFORMATION_CLASS info_class, PVOID info, ULONG length, PULONG returned)
{
    if ((ULONG)info_class == SYSTEM_CLASS_LOGICAL_PROCESSOR_INFORMATION) return topo_nt(false, RelationAll, info, length, returned);
    union { system_basic_information_t basic; system_kernel_debugger_information_t debugger; } local = {0};
    ULONG required = 0;
    if ((ULONG)info_class == SYSTEM_CLASS_BASIC_INFORMATION) {
        local.basic.timer_resolution = 156250; local.basic.page_size = g_page_size;
        local.basic.physical_pages = (ULONG)(g_hardware_profile.memory_bytes / g_page_size);
        local.basic.highest_page = local.basic.physical_pages - 1;
        local.basic.allocation_granularity = g_allocation_granularity;
#if defined(WINUC_WOW64_NATIVE)
        system_basic_information_t actual = {0};
        NTSTATUS status = NtQuerySystemInformation(info_class, &actual, sizeof(actual), NULL);
        if (status < 0) common_failure_fatal("runtime_failure operation=NtQuerySystemInformation(platform) status=0x%08x", (unsigned)status);
        local.basic.minimum_address = actual.minimum_address;
        local.basic.maximum_address = actual.maximum_address;
#else
        local.basic.minimum_address = (ULONG_PTR)system_platform.minimum_address;
        local.basic.maximum_address = (ULONG_PTR)system_platform.maximum_address;
#endif
        local.basic.active_mask = (KAFFINITY)hardware_processor_mask(); local.basic.processors = (CCHAR)hardware_logical_processors();
        required = sizeof(local.basic);
    } else if ((ULONG)info_class == SYSTEM_CLASS_KERNEL_DEBUGGER_INFORMATION) { local.debugger.not_present = TRUE; required = sizeof(local.debugger); }
    else return ((__typeof__(&NtQuerySystemInformation))(uintptr_t)HANDLER_ORIGINAL(NtQuerySystemInformation, ntdll_exports[0]))(info_class, info, length, returned);
    if (returned) *returned = required;
    if (length < required) return (NTSTATUS)0xc0000004;
    memcpy(info, &local, required);
    trace_log("NtQuerySystemInformation 画像生成：class=%lu，bytes=%lu", (ULONG)info_class, required);
    return 0;
}
HANDLER_LOCAL NTSTATUS WINAPI hook_ntdll_nt_query_system_information_ex(SYSTEM_INFORMATION_CLASS info_class, PVOID input, ULONG input_length, PVOID info, ULONG length, PULONG returned)
{
    if ((ULONG)info_class != SYSTEM_CLASS_LOGICAL_PROCESSOR_AND_GROUP_INFORMATION) return ((__typeof__(&NtQuerySystemInformationEx))(uintptr_t)HANDLER_ORIGINAL(NtQuerySystemInformationEx, ntdll_exports[1]))(info_class, input, input_length, info, length, returned);
    LOGICAL_PROCESSOR_RELATIONSHIP relation = *(LOGICAL_PROCESSOR_RELATIONSHIP *)input;
    if (!hardware_relation_known(relation)) return ((__typeof__(&NtQuerySystemInformationEx))(uintptr_t)HANDLER_ORIGINAL(NtQuerySystemInformationEx, ntdll_exports[1]))(info_class, input, input_length, info, length, returned);
    return topo_nt(true, relation, info, length, returned);
}

HANDLER_INSTRUCTION_ENTRY(system_nt_query_system_information_instruction,
    hook_ntdll_nt_query_system_information, (SYSTEM_INFORMATION_CLASS info_class, PVOID info, ULONG length, PULONG returned), 4, 0)
HANDLER_INSTRUCTION_ENTRY(system_nt_query_system_information_ex_instruction,
    hook_ntdll_nt_query_system_information_ex, (SYSTEM_INFORMATION_CLASS info_class, PVOID input, ULONG input_length, PVOID info, ULONG length, PULONG returned), 6, 2)

#if !defined(WINUC_WOW64_NATIVE)
static api_export_define_t ntdll_syscalls[] = {
API_SYSCALL(NtQuerySystemInformation, system_nt_query_system_information_instruction),
API_SYSCALL(NtQuerySystemInformationEx, system_nt_query_system_information_ex_instruction) };

API_SYSCALL_MODULE(L"ntdll.dll", ntdll_syscalls);

static api_export_define_t kernel32_exports[12] = {
    API_EXPORT(GetSystemInfo, hook_kernel32_get_system_info),
    API_EXPORT(GetNativeSystemInfo, hook_kernel32_get_native_system_info),
    API_EXPORT(GlobalMemoryStatusEx, hook_kernel32_global_memory_status_ex),
    API_EXPORT(GlobalMemoryStatus, hook_kernel32_global_memory_status),
    API_EXPORT(GetPhysicallyInstalledSystemMemory, hook_kernel32_get_physically_installed_system_memory),
    API_EXPORT(GetLogicalProcessorInformation, hook_kernel32_get_logical_processor_information),
    API_EXPORT(IsProcessorFeaturePresent, hook_kernel32_is_processor_feature_present),
    API_EXPORT(GetActiveProcessorCount, hook_kernel32_get_active_processor_count),
    API_EXPORT(GetActiveProcessorGroupCount, hook_kernel32_get_active_processor_group_count),
    API_EXPORT(GetMaximumProcessorCount, hook_kernel32_get_maximum_processor_count),
    API_EXPORT(GetMaximumProcessorGroupCount, hook_kernel32_get_maximum_processor_group_count),
    API_EXPORT(GetSystemCpuSetInformation, hook_kernel32_get_system_cpu_set_information),
};

API_EXPORT_MODULE(L"kernel32.dll", kernel32_exports);

static api_export_define_t kernelbase_exports[13] = {
    API_EXPORT(GetSystemInfo, hook_kernelbase_get_system_info),
    API_EXPORT(GetNativeSystemInfo, hook_kernelbase_get_native_system_info),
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
    API_EXPORT(GetSystemCpuSetInformation, hook_kernelbase_get_system_cpu_set_information),
};

API_EXPORT_MODULE(L"kernelbase.dll", kernelbase_exports);

static api_export_define_t ntdll_exports[2] = {
    API_EXPORT(NtQuerySystemInformation, hook_ntdll_nt_query_system_information),
    API_EXPORT(NtQuerySystemInformationEx, hook_ntdll_nt_query_system_information_ex),
};

API_EXPORT_MODULE(L"ntdll.dll", ntdll_exports);
#endif
