/* system：通用 API 入口与输出处理，专项画像由 hardware 提供；契约见 docs/handlers.md#系统与设备查询。 */
#include "system.h"
#include "system_int.h"
#include "backend/handlers/hardware/hardware.h"
#include "backend/trace/trace.h"
#include "backend/dispatch/call.h"
#include "backend/common/common_abi_int.h"

#if defined(UC_WIN_NATIVE64)
#define UC_SYSTEM_VIEW 1
#else
#define UC_SYSTEM_VIEW 0
#endif
#define SYSTEM_STATUS_INFO_LENGTH_MISMATCH ((NTSTATUS)0xC0000004L)
enum {
    SYSTEM_CLASS_BASIC_INFORMATION = 0x00,
    SYSTEM_CLASS_KERNEL_DEBUGGER_INFORMATION = 0x23,
    SYSTEM_CLASS_LOGICAL_PROCESSOR_INFORMATION = 0x49,
    SYSTEM_CLASS_LOGICAL_PROCESSOR_AND_GROUP_INFORMATION = 0x6B,
};
typedef struct system_basic_information {
    ULONG reserved, timer_resolution, page_size, physical_pages, lowest_page, highest_page, allocation_granularity;
    ULONG_PTR minimum_address, maximum_address;
    KAFFINITY active_mask;
    CCHAR processors;
} system_basic_information_t;
typedef struct system_kernel_debugger_information {
    BOOLEAN enabled, not_present;
} system_kernel_debugger_information_t;

/* 非画像地址空间元数据由初始化写一次；查询只读，不保存宿主硬件值。 */
typedef struct system_platform {
    gaddr_t minimum_address[2], maximum_address[2];
    WORD architecture, native_architecture;
} system_platform_t;
#if defined(UC_WIN_NATIVE64)
extern system_platform_t system_platform;
#else
system_platform_t system_platform;
#endif

#if !defined(UC_WIN_NATIVE64)
void system_init(void)
{
    common_errors_t saved = common_errors_save();
    SYSTEM_INFO current = {0}, native = {0};
    GetSystemInfo(&current);
    GetNativeSystemInfo(&native);
    system_platform = (system_platform_t){.minimum_address = {(uintptr_t)current.lpMinimumApplicationAddress, 0},
                                     .maximum_address = {(uintptr_t)current.lpMaximumApplicationAddress, 0},
                                     .architecture = current.wProcessorArchitecture,
                                     .native_architecture = native.wProcessorArchitecture};
#if !defined(_WIN64)
    struct { uint32_t fixed[7], padding; uint64_t minimum, maximum, mask; int8_t processors; } basic = {0};
    gaddr_t query = 0;
    if (!pe_export_lookup(common_ntdll(true), "NtQuerySystemInformation", &query))
        common_failure_fatal(&(common_failure_t){.operation = "GetProcAddress", .status = 0, .reason = "NtQuerySystemInformation"});
    const uint64_t args[] = {0, (uintptr_t)&basic, sizeof(basic), 0};
    common_native_call_frame_t bridge = {0};
    NTSTATUS status = (NTSTATUS)common_native_call64(query, args, 4, &bridge);
    if (status != 0)
        common_failure_fatal(&(common_failure_t){.operation = "NtQuerySystemInformation", .status = (uint32_t)status});
    system_platform.minimum_address[1] = basic.minimum;
    system_platform.maximum_address[1] = basic.maximum;
#endif
    common_errors_restore(saved);
}

static BOOL topo_win32(const api_binding_t *b, bool ex, LOGICAL_PROCESSOR_RELATIONSHIP relation, void *buffer,
                       PDWORD length)
{
    DWORD need = (DWORD)hardware_topology_write(ex, relation, NULL);
    DWORD given = *length;
    *length = need;
    BOOL result = given >= need;
    if (result)
        hardware_topology_write(ex, relation, buffer);
    else
        SetLastError(ERROR_INSUFFICIENT_BUFFER);
    call_log_result("%s 画像拓扑：Relationship=0x%x，长度=%lu，返回=%d", api_binding_name(b), (unsigned)relation, need, result);
    return result;
}

#endif

static NTSTATUS topo_nt(const api_binding_t *b, bool ex, LOGICAL_PROCESSOR_RELATIONSHIP relation, PVOID info,
                        ULONG length, PULONG returned)
{
    ULONG need = (ULONG)hardware_topology_write(ex, relation, NULL);
    NTSTATUS result = length >= need ? 0 : SYSTEM_STATUS_INFO_LENGTH_MISMATCH;
    if (result == 0)
        hardware_topology_write(ex, relation, info);
    if (returned)
        *returned = need;
    call_log_result("%s 画像拓扑：Relationship=0x%x，长度=%lu，返回=0x%lx", api_binding_name(b), (unsigned)relation, need,
                     (ULONG)result);
    return result;
}

#if !defined(UC_WIN_NATIVE64)
static DWORD memory_load(uint64_t total, uint64_t available)
{
    return (DWORD)((total - available) * 100 / total);
}

#endif

NTSTATUS system_nt_query_system_information(const api_binding_t *b, SYSTEM_INFORMATION_CLASS info_class, PVOID info,
                                              ULONG length, PULONG returned)
{
    ULONG needed = 0;
    union {
        system_basic_information_t basic;
        system_kernel_debugger_information_t debugger;
    } local = {0};
    switch ((ULONG)info_class) {
    case SYSTEM_CLASS_BASIC_INFORMATION:
        local.basic.timer_resolution = 156250;
        local.basic.page_size = g_page_size;
        local.basic.physical_pages = (ULONG)(g_hardware_profile.memory_bytes / g_page_size);
        local.basic.highest_page = local.basic.physical_pages - 1;
        local.basic.allocation_granularity = (DWORD)g_allocation_granularity;
        local.basic.minimum_address = system_platform.minimum_address[UC_SYSTEM_VIEW];
        local.basic.maximum_address = system_platform.maximum_address[UC_SYSTEM_VIEW];
        local.basic.active_mask = hardware_processor_mask();
        local.basic.processors = (CCHAR)hardware_logical_processors();
        needed = sizeof(local.basic);
        break;
    case SYSTEM_CLASS_KERNEL_DEBUGGER_INFORMATION:
        local.debugger.not_present = TRUE;
        needed = sizeof(local.debugger);
        break;
    case SYSTEM_CLASS_LOGICAL_PROCESSOR_INFORMATION:
        return topo_nt(b, false, RelationAll, info, length, returned);
    }
    if (!needed)
        return API_ORIGINAL(b, NTSTATUS(NTAPI *)(SYSTEM_INFORMATION_CLASS, PVOID, ULONG, PULONG))(info_class, info,
                                                                                                  length, returned);
    if (returned)
        *returned = needed;
    NTSTATUS result = length >= needed ? 0 : SYSTEM_STATUS_INFO_LENGTH_MISMATCH;
    if (result == 0)
        memcpy(info, &local, needed);
    call_log_result("%s 系统画像：class=0x%x，长度=%lu，返回=0x%lx", api_binding_name(b), (unsigned)info_class, needed,
                     (ULONG)result);
    return result;
}

NTSTATUS system_nt_query_system_information_ex(const api_binding_t *b, SYSTEM_INFORMATION_CLASS info_class,
                                                 PVOID input, ULONG input_length, PVOID info, ULONG length,
                                                 PULONG returned)
{
    if ((ULONG)info_class == SYSTEM_CLASS_LOGICAL_PROCESSOR_AND_GROUP_INFORMATION) {
        LOGICAL_PROCESSOR_RELATIONSHIP relation = *(LOGICAL_PROCESSOR_RELATIONSHIP *)input;
        if (hardware_relation_known(relation))
            return topo_nt(b, true, relation, info, length, returned);
    }
    return API_ORIGINAL(b, NTSTATUS(NTAPI *)(SYSTEM_INFORMATION_CLASS, PVOID, ULONG, PVOID, ULONG, PULONG))(
        info_class, input, input_length, info, length, returned);
}

#if !defined(UC_WIN_NATIVE64)
VOID system_get_system_info(const api_binding_t *b, LPSYSTEM_INFO info)
{
    *info = (SYSTEM_INFO){0};
    info->wProcessorArchitecture =
        !strcmp(api_binding_name(b), "GetNativeSystemInfo") ? system_platform.native_architecture : system_platform.architecture;
    info->dwPageSize = (DWORD)g_page_size;
    info->lpMinimumApplicationAddress = (void *)system_platform.minimum_address[UC_SYSTEM_VIEW];
    info->lpMaximumApplicationAddress = (void *)system_platform.maximum_address[UC_SYSTEM_VIEW];
    info->dwAllocationGranularity = (DWORD)g_allocation_granularity;
    info->dwNumberOfProcessors = hardware_logical_processors();
    info->dwActiveProcessorMask = hardware_processor_mask();
    info->dwProcessorType =
        info->wProcessorArchitecture == PROCESSOR_ARCHITECTURE_AMD64 ? PROCESSOR_AMD_X8664 : PROCESSOR_INTEL_PENTIUM;
    info->wProcessorLevel = (WORD)hardware_signature_family();
    info->wProcessorRevision = (WORD)(hardware_signature_model() << 8 | (g_hardware_profile.cpu_signature & 15));
    trace_log("%s 系统画像：processors=%lu，mask=0x%zx", api_binding_name(b), info->dwNumberOfProcessors,
              (size_t)info->dwActiveProcessorMask);
}

DWORD system_get_processor_count(const api_binding_t *b, WORD group)
{
    DWORD count = group == 0 || group == ALL_PROCESSOR_GROUPS ? hardware_logical_processors() : 0;
    call_log_result("%s 画像处理器数：group=%u，返回=%lu", api_binding_name(b), group, count);
    return count;
}

WORD system_get_processor_group_count(const api_binding_t *b)
{
    call_log_result("%s 画像处理器组：返回=1", api_binding_name(b));
    return 1;
}

BOOL system_get_system_cpu_set_information(const api_binding_t *b, PSYSTEM_CPU_SET_INFORMATION information,
                                             ULONG length, PULONG returned, HANDLE process, ULONG flags)
{
    BOOL result = FALSE;
    ULONG count = hardware_logical_processors();
    *returned = count * sizeof(*information);
    if (length < *returned) {
        SetLastError(ERROR_INSUFFICIENT_BUFFER);
        result = FALSE;
    } else {
        unsigned performance = g_hardware_profile.performance_cores * g_hardware_profile.performance_threads;
        for (unsigned i = 0; i < count; ++i) {
            SYSTEM_CPU_SET_INFORMATION item = {0};
            item.Size = sizeof(item);
            item.Type = CpuSetInformation;
            item.CpuSet.Id = 0x100 + i;
            item.CpuSet.LogicalProcessorIndex = (BYTE)i;
            item.CpuSet.CoreIndex =
                (BYTE)(i < performance ? i / g_hardware_profile.performance_threads
                                       : g_hardware_profile.performance_cores +
                                             (i - performance) / g_hardware_profile.efficiency_threads);
            item.CpuSet.EfficiencyClass = (BYTE)(i < performance);
            information[i] = item;
        }
        result = TRUE;
    }
    call_log_result("%s 画像CPU集合：长度=%lu，返回=%d", api_binding_name(b), *returned, result);
    return result;
}

VOID system_global_memory_status(const api_binding_t *b, LPMEMORYSTATUS status)
{
    API_ORIGINAL(b, VOID(WINAPI *)(LPMEMORYSTATUS))(status);
    uint64_t total = g_hardware_profile.memory_bytes;
    uint64_t available = g_hardware_profile.available_memory_bytes;
    status->dwMemoryLoad = memory_load(total, available);
    status->dwTotalPhys = total > SIZE_MAX ? SIZE_MAX : (SIZE_T)total;
    status->dwAvailPhys = available > SIZE_MAX ? SIZE_MAX : (SIZE_T)available;
    trace_log("%s 内存画像：total=%zu，available=%zu", api_binding_name(b), (size_t)status->dwTotalPhys,
              (size_t)status->dwAvailPhys);
}

BOOL system_global_memory_status_ex(const api_binding_t *b, LPMEMORYSTATUSEX status)
{
    BOOL result = API_ORIGINAL(b, BOOL(WINAPI *)(LPMEMORYSTATUSEX))(status);
    if (result) {
        uint64_t total = g_hardware_profile.memory_bytes;
        uint64_t available = g_hardware_profile.available_memory_bytes;
        status->dwMemoryLoad = memory_load(total, available);
        status->ullTotalPhys = total;
        status->ullAvailPhys = available;
        call_log_result("%s 内存画像：total=%llu，available=%llu，返回=%d", api_binding_name(b), total, available, result);
    }
    return result;
}

BOOL system_get_physically_installed_system_memory(const api_binding_t *b, PULONGLONG kilobytes)
{
    *kilobytes = g_hardware_profile.memory_bytes / 1024;
    call_log_result("%s 内存画像：kilobytes=%llu，返回=1", api_binding_name(b), *kilobytes);
    return TRUE;
}

BOOL system_get_logical_processor_information(const api_binding_t *b, PSYSTEM_LOGICAL_PROCESSOR_INFORMATION buffer,
                                                PDWORD length)
{
    return topo_win32(b, false, RelationAll, buffer, length);
}

BOOL system_get_logical_processor_information_ex(const api_binding_t *b, LOGICAL_PROCESSOR_RELATIONSHIP relation,
                                                   PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX buffer, PDWORD length)
{
    if (!hardware_relation_known(relation))
        return API_ORIGINAL(b, BOOL(WINAPI *)(LOGICAL_PROCESSOR_RELATIONSHIP, PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX,
                                              PDWORD))(relation, buffer, length);
    return topo_win32(b, true, relation, buffer, length);
}

BOOL system_is_processor_feature_present(const api_binding_t *b, DWORD feature)
{
    BOOL result = hardware_processor_feature(feature);
    call_log_result("%s 模拟返回：%d（feature=%lu）", api_binding_name(b), result, feature);
    return result;
}


#endif

/* NT原型入口与syscall参数封装共用上面的策略实现。 */
#if defined(UC_WIN_NATIVE64)
NTSTATUS NTAPI system_query_information_entry(SYSTEM_INFORMATION_CLASS info_class, PVOID info, ULONG length, PULONG returned)
{
    return system_nt_query_system_information(&system_native_bindings[0].binding, info_class, info, length, returned);
}
NTSTATUS NTAPI system_query_information_ex_entry(SYSTEM_INFORMATION_CLASS info_class, PVOID input, ULONG input_length, PVOID info, ULONG length, PULONG returned)
{
    return system_nt_query_system_information_ex(&system_native_bindings[1].binding, info_class, input, input_length, info, length, returned);
}
NTSTATUS NTAPI system_query_information_entry_syscall(SYSCALL_PARAMETERS)
{
    return system_query_information_entry(SYSCALL_ARG(SYSTEM_INFORMATION_CLASS, 0), SYSCALL_ARG(PVOID, 1), SYSCALL_ARG(ULONG, 2), SYSCALL_ARG(PULONG, 3));
}
NTSTATUS NTAPI system_query_information_ex_entry_syscall(SYSCALL_PARAMETERS)
{
    return system_query_information_ex_entry(SYSCALL_ARG(SYSTEM_INFORMATION_CLASS, 0), SYSCALL_ARG(PVOID, 1), SYSCALL_ARG(ULONG, 2), SYSCALL_ARG(PVOID, 3), SYSCALL_ARG(ULONG, 4), SYSCALL_ARG(PULONG, 5));
}
#elif !defined(_WIN64)
/* 共享指针和入口在注册时写入，静态存储只做零初始化。 */
#define SYSTEM_NATIVE_EXPORTS(X) \
    X(0, "NtQuerySystemInformation", system_query_information_entry, system_query_information_entry_syscall_abi64) \
    X(1, "NtQuerySystemInformationEx", system_query_information_ex_entry, system_query_information_ex_entry_syscall_abi64)
api_export_t system_native_bindings[2] = {0};
void system_register_native(void)
{
#define EXPORT_BINDING(index, symbol, entry, syscall_entry) \
    system_native_bindings[index].module = "ntdll.dll"; \
    system_native_bindings[index].binding.name = symbol; \
    system_native_bindings[index].binding.hook = (uintptr_t)entry##_abi64; \
    system_native_bindings[index].binding.syscall_hook = (uintptr_t)syscall_entry;
    SYSTEM_NATIVE_EXPORTS(EXPORT_BINDING)
#undef EXPORT_BINDING
    api_register_exports(system_native_bindings, sizeof(system_native_bindings) / sizeof(system_native_bindings[0]), true);
}
#undef SYSTEM_NATIVE_EXPORTS
#endif
