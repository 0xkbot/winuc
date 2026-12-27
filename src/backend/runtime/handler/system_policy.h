#pragma once

#include "system.h"
#include "system_api.h"
#include "hardware/hardware.h"
#include "sigdb_exports.h"
#include <string.h>
#include "backend/common/common.h"
#include "backend/common/trace.h"
#include "backend/runtime/api/registration.h"
#include "backend/runtime/wow64/common.h"

#if !defined(_WIN64)
#include "backend/runtime/thread.h"
#endif

#if defined(WINUC_WOW64_NATIVE)
#include "backend/runtime/wow64/handler/policy.h"
#define SYSTEM_TOPOLOGY_WRITE wow64_amd64_hardware_topology_write
#define SYSTEM_RELATION_KNOWN wow64_amd64_hardware_relation_known
#define SYSTEM_PROCESSOR_MASK wow64_amd64_hardware_processor_mask
#define SYSTEM_TRACE wow64_amd64_trace
#else
#define SYSTEM_TOPOLOGY_WRITE hardware_topology_write
#define SYSTEM_RELATION_KNOWN hardware_relation_known
#define SYSTEM_PROCESSOR_MASK hardware_processor_mask
#define SYSTEM_TRACE trace_log
#endif

enum {
    SYSTEM_CLASS_KERNEL_DEBUGGER_INFORMATION = 0x23,
    SYSTEM_CLASS_LOGICAL_PROCESSOR_INFORMATION = 0x49,
    SYSTEM_CLASS_LOGICAL_PROCESSOR_AND_GROUP_INFORMATION = 0x6b
};

typedef struct system_kernel_debugger_information {
    BOOLEAN enabled, not_present;
} system_kernel_debugger_information_t;

/**
 * @brief 按 NT 系统信息查询的容量和返回长度约定交付固定内容。
 * @param info_class 用于日志的系统信息类别。
 * @param value 待交付的内容。
 * @param required 完整内容所占字节数。
 * @param info 系统信息缓冲区。
 * @param length 缓冲区容量，单位为字节。
 * @param returned 可选，接收所需字节数。
 * @return 写入成功返回 STATUS_SUCCESS，容量不足返回 STATUS_INFO_LENGTH_MISMATCH。
 */
static NTSTATUS system_write_information(ULONG info_class, const void *value, ULONG required,
    PVOID info, ULONG length, PULONG returned)
{
    if (returned)
        *returned = required;
    if (length < required)
        return (NTSTATUS)0xc0000004u;
    memcpy(info, value, required);
    SYSTEM_TRACE("NtQuerySystemInformation 画像生成：class=%lu，bytes=%lu", info_class, required);
    return 0;
}

/**
 * @brief 将实际应用地址边界和画像处理器、内存字段合成为本 ABI 的基本信息。
 * @param minimum_address 应用可使用的最低地址。
 * @param maximum_address 应用可使用的最高地址。
 * @param info 基本系统信息缓冲区。
 * @param length 缓冲区容量，单位为字节。
 * @param returned 可选，接收所需字节数。
 * @return 写入成功返回 STATUS_SUCCESS，容量不足返回 STATUS_INFO_LENGTH_MISMATCH。
 */
static NTSTATUS system_write_basic(ULONG_PTR minimum_address, ULONG_PTR maximum_address,
    PVOID info, ULONG length, PULONG returned)
{
    system_basic_information_t value = {0};
    value.timer_resolution = 156250;
    value.page_size = common_page_size;
    value.physical_pages = (ULONG)(hardware_profile.memory_bytes / common_page_size);
    value.highest_page = value.physical_pages - 1;
    value.allocation_granularity = common_allocation_granularity;
    value.minimum_address = minimum_address;
    value.maximum_address = maximum_address;
    value.active_mask = (KAFFINITY)SYSTEM_PROCESSOR_MASK();
    value.processors = (CCHAR)hardware_logical_processors();
    return system_write_information(SYSTEM_CLASS_BASIC_INFORMATION, &value, sizeof(value),
        info, length, returned);
}

/**
 * @brief 按 NT 基本容量约定交付固定的内核调试器状态。
 * @param info 内核调试器状态缓冲区。
 * @param length 缓冲区容量，单位为字节。
 * @param returned 可选，接收所需字节数。
 * @return 写入成功返回 STATUS_SUCCESS，容量不足返回 STATUS_INFO_LENGTH_MISMATCH。
 */
static NTSTATUS system_write_debugger(PVOID info, ULONG length, PULONG returned)
{
    system_kernel_debugger_information_t value = {.not_present = TRUE};
    return system_write_information(SYSTEM_CLASS_KERNEL_DEBUGGER_INFORMATION, &value, sizeof(value),
        info, length, returned);
}

/**
 * @brief 按 NT 查询约定交付处理器拓扑记录和所需字节数。
 * @param extended 选择扩展拓扑布局。
 * @param relation 扩展查询的关系过滤条件。
 * @param info 拓扑记录缓冲区。
 * @param length 缓冲区容量，单位为字节。
 * @param returned 可选，接收所需字节数。
 * @return 写入成功返回 STATUS_SUCCESS，容量不足返回 STATUS_INFO_LENGTH_MISMATCH。
 */
static NTSTATUS system_nt_topology(bool extended, LOGICAL_PROCESSOR_RELATIONSHIP relation,
    PVOID info, ULONG length, PULONG returned)
{
    ULONG required = (ULONG)SYSTEM_TOPOLOGY_WRITE(extended, relation, NULL);
    if (returned)
        *returned = required;
    if (length < required)
        return (NTSTATUS)0xc0000004u;
    SYSTEM_TOPOLOGY_WRITE(extended, relation, info);
    SYSTEM_TRACE("处理器拓扑画像生成：bytes=%lu", required);
    return 0;
}

/**
 * @brief 提供两个 NT 系统信息查询的普通登记及指令入口形参。
 * @param X 对各 NT 入口的导出、原型或指令 ABI 展开操作。
 * @details 两个生成的 _original 函数均无参，分别返回各自实际 ABI 的
 * 普通导出入口。各 _instruction 按各自的下方原型取四项或六项系统
 * 调用参数，再进入对应的系统信息 handler。
 */
#define SYSTEM_NT_HANDLERS(X) \
    X(QUERY_SYSTEM_INFORMATION, NtQuerySystemInformation, hook_ntdll_nt_query_system_information, \
        (SYSTEM_INFORMATION_CLASS info_class, PVOID info, ULONG length, PULONG returned), 4, 0) \
    X(QUERY_SYSTEM_INFORMATION_EX, NtQuerySystemInformationEx, hook_ntdll_nt_query_system_information_ex, \
        (SYSTEM_INFORMATION_CLASS info_class, PVOID input, ULONG input_length, PVOID info, \
         ULONG length, PULONG returned), 6, 2)
API_NT_HANDLERS(SYSTEM_NT_HANDLERS);
#undef SYSTEM_NT_HANDLERS

static NTSTATUS system_query_basic_information(PVOID info, ULONG length, PULONG returned);

/**
 * @brief 按类别生成基本系统信息、内核调试状态或旧式拓扑。
 * @param info_class 请求的系统信息类别，其他类别交给原入口。
 * @param info 系统信息缓冲区。
 * @param length 缓冲区容量，单位为字节。
 * @param returned 可选，接收所需或返回字节数。
 * @return 画像应答的 NTSTATUS 或原调用结果。
 */
static NTSTATUS NTAPI hook_ntdll_nt_query_system_information(SYSTEM_INFORMATION_CLASS info_class,
    PVOID info, ULONG length, PULONG returned)
{
    switch ((ULONG)info_class) {
    case SYSTEM_CLASS_BASIC_INFORMATION:
        return system_query_basic_information(info, length, returned);
    case SYSTEM_CLASS_KERNEL_DEBUGGER_INFORMATION:
        return system_write_debugger(info, length, returned);
    case SYSTEM_CLASS_LOGICAL_PROCESSOR_INFORMATION:
        return system_nt_topology(false, RelationAll, info, length, returned);
    default:
        return hook_ntdll_nt_query_system_information_original()(info_class, info, length, returned);
    }
}

/**
 * @brief 为已覆盖的处理器关系交付固定扩展拓扑，其余查询沿原 NT 入口执行。
 * @param info_class 请求的系统信息类别。
 * @param input 扩展查询输入，拓扑查询从中读取关系。
 * @param input_length 传给真实入口的输入字节数。
 * @param info 系统信息缓冲区。
 * @param length 缓冲区容量，单位为字节。
 * @param returned 可选，接收所需或返回字节数。
 * @return 画像应答的 NTSTATUS 或原调用结果。
 */
static NTSTATUS NTAPI hook_ntdll_nt_query_system_information_ex(SYSTEM_INFORMATION_CLASS info_class,
    PVOID input, ULONG input_length, PVOID info,
    ULONG length, PULONG returned)
{
    if ((ULONG)info_class == SYSTEM_CLASS_LOGICAL_PROCESSOR_AND_GROUP_INFORMATION) {
        LOGICAL_PROCESSOR_RELATIONSHIP relation = *(const LOGICAL_PROCESSOR_RELATIONSHIP *)input;
        if (SYSTEM_RELATION_KNOWN(relation))
            return system_nt_topology(true, relation, info, length, returned);
    }
    return hook_ntdll_nt_query_system_information_ex_original()(
        info_class, input, input_length, info, length, returned);
}

#undef SYSTEM_TOPOLOGY_WRITE
#undef SYSTEM_RELATION_KNOWN
#undef SYSTEM_PROCESSOR_MASK
#undef SYSTEM_TRACE
