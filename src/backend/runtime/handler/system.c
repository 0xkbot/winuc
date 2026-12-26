#include "qemu/osdep.h"
#include "uc_priv.h"
#include "system_policy.h"
#include <wchar.h>
#include <limits.h>
#include "backend/common/common.h"
#include "backend/common/trace.h"
#include "backend/runtime/api/registration.h"
#include "backend/runtime/handler/system.h"
typedef struct system_platform { WORD architecture, native_architecture; } system_platform_t;
static system_platform_t system_platform;
system_application_bounds_t system_application_bounds;

/** @brief 在 GUEST 执行前读取本进程应用地址边界及承载和原生处理器架构，供系统信息 handler 后续使用。 */
void system_init(void)
{
    SYSTEM_INFO info = {0}, native = {0};
    GetSystemInfo(&info); GetNativeSystemInfo(&native);
    system_application_bounds.minimum = (uintptr_t)info.lpMinimumApplicationAddress;
    system_application_bounds.maximum = (uintptr_t)info.lpMaximumApplicationAddress;
    system_platform.architecture = info.wProcessorArchitecture;
    system_platform.native_architecture = native.wProcessorArchitecture;
}
/**
 * @brief 以整数百分比计算物理内存已用比例。
 * @param total 物理内存总字节数。
 * @param available 可用物理内存字节数。
 * @return 截断小数后的已用百分比。
 */
static DWORD memory_load(uint64_t total, uint64_t available) { return (DWORD)((total - available) * 100 / total); }

/**
 * @brief 交付本 ABI 的处理器拓扑，或公布 Win32 查询所需的字节数。
 * @param ex 选择扩展拓扑布局。
 * @param relation 扩展查询的关系过滤条件。
 * @param buffer 拓扑记录的输出缓冲区。
 * @param length 输入缓冲区字节容量，输出完整记录所需字节数。
 * @return 写入成功返回 TRUE，容量不足返回 FALSE 并设置线程错误值。
 */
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

/**
 * @brief 组合实际应用地址边界、选定架构和处理器画像。
 * @param info 接收 SYSTEM_INFO。
 * @param architecture 用于本次查询的处理器架构。
 * @param name 用于日志的 API 名称。
 */
static void system_win32_info(LPSYSTEM_INFO info, WORD architecture, const char *name)
{
    SYSTEM_INFO local = {0};
    local.wProcessorArchitecture = architecture;
    local.dwPageSize = common_page_size;
    local.lpMinimumApplicationAddress = (PVOID)system_application_bounds.minimum;
    local.lpMaximumApplicationAddress = (PVOID)system_application_bounds.maximum;
    local.dwActiveProcessorMask = (DWORD_PTR)hardware_processor_mask();
    local.dwNumberOfProcessors = hardware_logical_processors();
    local.dwProcessorType = architecture == PROCESSOR_ARCHITECTURE_AMD64
        ? PROCESSOR_AMD_X8664 : PROCESSOR_INTEL_PENTIUM;
    local.dwAllocationGranularity = common_allocation_granularity;
    local.wProcessorLevel = (WORD)hardware_signature_family();
    local.wProcessorRevision = (WORD)((hardware_signature_model() << 8) | (hardware_profile.cpu_signature & 15));
    *info = local;
    trace_log("%s 画像生成：processors=%lu", name, local.dwNumberOfProcessors);
}

/**
 * @brief 交付本进程架构、实际应用地址边界与固定 CPU 画像。
 * @param info 接收 SYSTEM_INFO。
 */
static VOID WINAPI system_get_info(LPSYSTEM_INFO info)
{
    system_win32_info(info, system_platform.architecture, "GetSystemInfo");
}

/**
 * @brief 交付原生处理器架构、本进程应用地址边界与固定 CPU 画像。
 * @param info 接收 SYSTEM_INFO。
 */
static VOID WINAPI system_get_native_info(LPSYSTEM_INFO info)
{
    system_win32_info(info, system_platform.native_architecture, "GetNativeSystemInfo");
}

/**
 * @brief 将成功返回的扩展内存状态中的物理内存字段更新为画像值。
 * @param status 原调用已填充的内存负载和容量结构。
 */
static void system_memory_status_ex(LPMEMORYSTATUSEX status)
{
    status->dwMemoryLoad = memory_load(hardware_profile.memory_bytes, hardware_profile.available_memory_bytes);
    status->ullTotalPhys = hardware_profile.memory_bytes;
    status->ullAvailPhys = hardware_profile.available_memory_bytes;
    trace_log("GlobalMemoryStatusEx 画像生成：physical=%llu", status->ullTotalPhys);
}

/**
 * @brief 将原调用返回的旧式内存状态中的物理内存字段更新为画像值，容量截在本位数 SIZE_T 上限。
 * @param status 原调用已填充的内存状态结构。
 */
static void system_memory_status(LPMEMORYSTATUS status)
{
    status->dwMemoryLoad = memory_load(hardware_profile.memory_bytes, hardware_profile.available_memory_bytes);
    status->dwTotalPhys = hardware_profile.memory_bytes > SIZE_MAX ? SIZE_MAX : (SIZE_T)hardware_profile.memory_bytes;
    status->dwAvailPhys = hardware_profile.available_memory_bytes > SIZE_MAX ? SIZE_MAX : (SIZE_T)hardware_profile.available_memory_bytes;
    trace_log("GlobalMemoryStatus 画像生成：physical=%llu", (uint64_t)status->dwTotalPhys);
}

/**
 * @brief 在 kernel32 扩展内存查询成功后替换物理内存字段。
 * @param status 原 API 的内存状态参数，成功时其物理内存字段写入画像。
 * @return 真实查询返回的 BOOL。
 */
static BOOL WINAPI hook_kernel32_global_memory_status_ex(LPMEMORYSTATUSEX status)
{
    BOOL result = ((__typeof__(&GlobalMemoryStatusEx))
        kernel32_exports[KERNEL32_GLOBAL_MEMORY_STATUS_EX].function->target)(status);
    if (result) system_memory_status_ex(status);
    return result;
}

/**
 * @brief 在 kernel32 旧式内存查询返回后填写画像物理内存字段。
 * @param status 原 API 的内存状态输出。
 */
static VOID WINAPI hook_kernel32_global_memory_status(LPMEMORYSTATUS status)
{
    ((__typeof__(&GlobalMemoryStatus))
        kernel32_exports[KERNEL32_GLOBAL_MEMORY_STATUS].function->target)(status);
    system_memory_status(status);
}

/**
 * @brief 为 kernel32 查询交付画像物理内存容量。
 * @param kilobytes 接收物理内存总量，单位为 KiB。
 * @return 写入后返回 TRUE。
 */
static BOOL WINAPI hook_kernel32_get_physically_installed_system_memory(PULONGLONG kilobytes)
{
    *kilobytes = hardware_profile.memory_bytes / 1024;
    trace_log("GetPhysicallyInstalledSystemMemory 画像生成：KB=%llu", *kilobytes);
    return TRUE;
}

/**
 * @brief 为 kernel32 查询交付固定的旧式处理器拓扑记录。
 * @param buffer 旧式拓扑记录的输出缓冲区。
 * @param length 输入缓冲区字节容量，输出完整记录所需字节数。
 * @return 写入成功返回 TRUE，容量不足返回 FALSE 并设置线程错误值。
 */
static BOOL WINAPI hook_kernel32_get_logical_processor_information(PSYSTEM_LOGICAL_PROCESSOR_INFORMATION buffer, PDWORD length)
{
    return topo_win32(false, RelationAll, buffer, length);
}

/**
 * @brief 以 kernel32 入口查询当前画像可见的处理器特性。
 * @param feature Windows PF_* 特性编号。
 * @return 特性可用时返回 TRUE。
 */
static BOOL WINAPI hook_kernel32_is_processor_feature_present(DWORD feature)
{
    BOOL result = hardware_processor_feature(feature);
    trace_log("IsProcessorFeaturePresent 画像生成：feature=%lu，present=%d", feature, result);
    return result;
}
/**
 * @brief 为组零和所有处理器组请求交付单组画像数量。
 * @param original 其他组编号对应的真实查询入口。
 * @param group 处理器组编号或 ALL_PROCESSOR_GROUPS。
 * @return 画像逻辑处理器数或真实查询结果。
 */
static DWORD system_processor_count(__typeof__(&GetActiveProcessorCount) original, WORD group)
{
    if (group != 0 && group != ALL_PROCESSOR_GROUPS)
        return original(group);
    trace_log("处理器数量画像生成：count=%u", hardware_logical_processors());
    return hardware_logical_processors();
}

/**
 * @brief 为 kernel32 查询交付画像活动逻辑处理器数。
 * @param group 处理器组编号或 ALL_PROCESSOR_GROUPS。
 * @return 组零或所有组返回画像逻辑处理器数，其他组返回原函数结果。
 */
static DWORD WINAPI hook_kernel32_get_active_processor_count(WORD group)
{
    return system_processor_count((__typeof__(&GetActiveProcessorCount))
        kernel32_exports[KERNEL32_ACTIVE_PROCESSOR_COUNT].function->target, group);
}

/**
 * @brief 为 kernel32 查询交付画像活动处理器组数。
 * @return 单组画像固定返回 1。
 */
static WORD WINAPI hook_kernel32_get_active_processor_group_count(void)
{
    trace_log("处理器组画像生成：count=1");
    return 1;
}

/**
 * @brief 为 kernel32 查询交付画像最大逻辑处理器数。
 * @param group 处理器组编号或 ALL_PROCESSOR_GROUPS。
 * @return 组零或所有组返回画像逻辑处理器数，其他组返回原函数结果。
 */
static DWORD WINAPI hook_kernel32_get_maximum_processor_count(WORD group)
{
    return system_processor_count((__typeof__(&GetMaximumProcessorCount))
        kernel32_exports[KERNEL32_MAXIMUM_PROCESSOR_COUNT].function->target, group);
}

/**
 * @brief 为 kernel32 查询交付画像最大处理器组数。
 * @return 单组画像固定返回 1。
 */
static WORD WINAPI hook_kernel32_get_maximum_processor_group_count(void)
{
    trace_log("处理器组画像生成：count=1");
    return 1;
}

/**
 * @brief 发布固定 CPU Set 所需字节数，并在容量足够时生成记录。
 * @param information CPU Set 记录缓冲区。
 * @param length 缓冲区容量，单位为字节。
 * @param returned 接收完整输出所需字节数。
 * @param process 调用者指定的进程句柄，固定画像与该句柄无关。
 * @param flags 原 API 保留的查询标志。
 * @return 写入成功返回 TRUE，容量不足返回 FALSE 并设置线程错误值。
 */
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

/**
 * @brief 在 kernelbase 扩展内存查询成功后替换物理内存字段。
 * @param status 原 API 的内存状态参数，成功时其物理内存字段写入画像。
 * @return 真实查询返回的 BOOL。
 */
static BOOL WINAPI hook_kernelbase_global_memory_status_ex(LPMEMORYSTATUSEX status)
{
    BOOL result = ((__typeof__(&GlobalMemoryStatusEx))
        kernelbase_exports[KERNELBASE_GLOBAL_MEMORY_STATUS_EX].function->target)(status);
    if (result) system_memory_status_ex(status);
    return result;
}

/**
 * @brief 在 kernelbase 旧式内存查询返回后填写画像物理内存字段。
 * @param status 原 API 的内存状态输出。
 */
static VOID WINAPI hook_kernelbase_global_memory_status(LPMEMORYSTATUS status)
{
    ((__typeof__(&GlobalMemoryStatus))
        kernelbase_exports[KERNELBASE_GLOBAL_MEMORY_STATUS].function->target)(status);
    system_memory_status(status);
}

/**
 * @brief 为 kernelbase 查询交付画像物理内存容量。
 * @param kilobytes 接收物理内存总量，单位为 KiB。
 * @return 写入后返回 TRUE。
 */
static BOOL WINAPI hook_kernelbase_get_physically_installed_system_memory(PULONGLONG kilobytes)
{
    *kilobytes = hardware_profile.memory_bytes / 1024;
    trace_log("GetPhysicallyInstalledSystemMemory 画像生成：KB=%llu", *kilobytes);
    return TRUE;
}

/**
 * @brief 为 kernelbase 查询交付固定的旧式处理器拓扑记录。
 * @param buffer 旧式拓扑记录的输出缓冲区。
 * @param length 输入缓冲区字节容量，输出完整记录所需字节数。
 * @return 写入成功返回 TRUE，容量不足返回 FALSE 并设置线程错误值。
 */
static BOOL WINAPI hook_kernelbase_get_logical_processor_information(PSYSTEM_LOGICAL_PROCESSOR_INFORMATION buffer, PDWORD length)
{
    return topo_win32(false, RelationAll, buffer, length);
}

/**
 * @brief 生成已覆盖的扩展拓扑关系，其余关系交给 kernelbase。
 * @param relation 待查询的逻辑处理器关系。
 * @param buffer 扩展拓扑记录的输出缓冲区。
 * @param length 输入缓冲区字节容量，输出完整记录所需字节数。
 * @return 写入成功返回 TRUE，容量不足返回 FALSE，未覆盖关系返回原函数结果。
 */
static BOOL WINAPI hook_kernelbase_get_logical_processor_information_ex(LOGICAL_PROCESSOR_RELATIONSHIP relation, PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX buffer, PDWORD length)
{
    if (!hardware_relation_known(relation))
        return ((__typeof__(&GetLogicalProcessorInformationEx))
            kernelbase_exports[KERNELBASE_LOGICAL_PROCESSOR_INFORMATION_EX].function->target)(
            relation, buffer, length);
    return topo_win32(true, relation, buffer, length);
}

/**
 * @brief 以 kernelbase 入口查询当前画像可见的处理器特性。
 * @param feature Windows PF_* 特性编号。
 * @return 特性可用时返回 TRUE。
 */
static BOOL WINAPI hook_kernelbase_is_processor_feature_present(DWORD feature)
{
    BOOL result = hardware_processor_feature(feature);
    trace_log("IsProcessorFeaturePresent 画像生成：feature=%lu，present=%d", feature, result);
    return result;
}

/**
 * @brief 为 kernelbase 查询交付画像活动逻辑处理器数。
 * @param group 处理器组编号或 ALL_PROCESSOR_GROUPS。
 * @return 组零或所有组返回画像逻辑处理器数，其他组返回原函数结果。
 */
static DWORD WINAPI hook_kernelbase_get_active_processor_count(WORD group)
{
    return system_processor_count((__typeof__(&GetActiveProcessorCount))
        kernelbase_exports[KERNELBASE_ACTIVE_PROCESSOR_COUNT].function->target, group);
}

/**
 * @brief 为 kernelbase 查询交付画像活动处理器组数。
 * @return 单组画像固定返回 1。
 */
static WORD WINAPI hook_kernelbase_get_active_processor_group_count(void)
{
    trace_log("处理器组画像生成：count=1");
    return 1;
}

/**
 * @brief 为 kernelbase 查询交付画像最大逻辑处理器数。
 * @param group 处理器组编号或 ALL_PROCESSOR_GROUPS。
 * @return 组零或所有组返回画像逻辑处理器数，其他组返回原函数结果。
 */
static DWORD WINAPI hook_kernelbase_get_maximum_processor_count(WORD group)
{
    return system_processor_count((__typeof__(&GetMaximumProcessorCount))
        kernelbase_exports[KERNELBASE_MAXIMUM_PROCESSOR_COUNT].function->target, group);
}

/**
 * @brief 为 kernelbase 查询交付画像最大处理器组数。
 * @return 单组画像固定返回 1。
 */
static WORD WINAPI hook_kernelbase_get_maximum_processor_group_count(void)
{
    trace_log("处理器组画像生成：count=1");
    return 1;
}

/**
 * @brief 以本进程的实际应用地址边界生成 NT 基本系统信息。
 * @param info NT 基本信息缓冲区。
 * @param length 缓冲区容量，单位为字节。
 * @param returned 可选，接收完整结构所需字节数。
 * @return 成功返回 STATUS_SUCCESS，容量不足返回 STATUS_INFO_LENGTH_MISMATCH。
 */
static NTSTATUS system_query_basic_information(PVOID info, ULONG length, PULONG returned)
{
    return system_write_basic(system_application_bounds.minimum, system_application_bounds.maximum,
        info, length, returned);
}

/**
 * @brief 在 Wine 上初始化前缀表头，在 Windows 上执行原 ntdll 调用。
 * @param table 待初始化的前缀表头。
 */
static VOID NTAPI hook_ntdll_pfx_initialize(prefix_table_t *table)
{
    if (!common_platform_wine) {
        ((__typeof__(&PfxInitialize))ntdll_exports[SYSTEM_PFX_INITIALIZE].function->target)(table);
        return;
    }

    table->node_type_code = 0x0200;
    table->name_length = 0;
    table->next_prefix_tree = (struct prefix_table_entry *)table;
}

/**
 * @brief 在 Wine 上分配注册句柄，在 Windows 上执行原 ETW 注册。
 * @param provider ETW 提供者 GUID。
 * @param callback 可选的启用回调，传给真实注册。
 * @param context 回调的调用者数据，Wine 分支要求非空数据同时提供回调。
 * @param handle 接收注册句柄。
 * @return 成功返回 ERROR_SUCCESS，失败返回对应 Win32 错误码。
 */
static ULONG NTAPI hook_ntdll_etw_event_register(LPCGUID provider, PENABLECALLBACK callback,
    PVOID context, PREGHANDLE handle)
{
    if (!common_platform_wine)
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

/**
 * @brief 在 Wine 上释放对应注册槽，在 Windows 上执行原 ETW 注销。
 * @param handle 待注销的注册句柄。
 * @return 成功返回 ERROR_SUCCESS，失败返回对应 Win32 错误码。
 */
static ULONG NTAPI hook_ntdll_etw_event_unregister(REGHANDLE handle)
{
    if (!common_platform_wine)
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
