#pragma once

#include "backend/common/common.h"
#include "backend/common/trace.h"
#include "backend/runtime/api/registration.h"
#include "backend/runtime/wow64/common.h"
#include "backend/runtime/wow64/ntdll.h"

#if !defined(_WIN64)
#include "backend/runtime/thread.h"
#endif

#if defined(WINUC_WOW64_NATIVE)
#define PROCESS_TRACE wow64_amd64_trace
#else
#define PROCESS_TRACE trace_log
#endif

NTSYSAPI NTSTATUS NTAPI NtCompareObjects(HANDLE first, HANDLE second);

enum {
    PROCESS_INFO_DEBUG_PORT = 7,
    PROCESS_INFO_DEBUG_OBJECT_HANDLE = 0x1e,
    PROCESS_INFO_DEBUG_FLAGS = 0x1f
};

#define PROCESS_STATUS_PORT_NOT_SET ((NTSTATUS)0xc0000353u)

#define PROCESS_NT_HANDLERS(X) \
    X(QUERY_INFORMATION_PROCESS, NtQueryInformationProcess, hook_ntdll_nt_query_information_process, \
      (HANDLE process, PROCESSINFOCLASS info_class, PVOID info, ULONG length, PULONG returned), 5, 1)

API_NT_HANDLERS(PROCESS_NT_HANDLERS);
#undef PROCESS_NT_HANDLERS

/**
 * @brief 在本进程真实查询结束后应用已覆盖的调试信息输出规则。
 * @param info_class 选择 NT 进程信息类。
 * @param[in,out] info 原查询使用的输出缓冲区，命中时改写相应字段。
 * @param[in,out] returned 可选的结果字节数，调试对象句柄分支将其设为句柄宽度。
 * @param result 原 NT 查询状态。
 * @return 调试对象查询使用 PORT_NOT_SET，其余返回传入状态。
 */
static NTSTATUS process_write_debug_information(PROCESSINFOCLASS info_class, PVOID info,
    PULONG returned, NTSTATUS result)
{
    switch ((ULONG)info_class) {
    case PROCESS_INFO_DEBUG_PORT:
        *(ULONG_PTR *)info = 0;
        break;
    case PROCESS_INFO_DEBUG_FLAGS:
        *(ULONG *)info = 1;
        break;
    case PROCESS_INFO_DEBUG_OBJECT_HANDLE:
        *(HANDLE *)info = NULL;
        if (returned)
            *returned = sizeof(HANDLE);
        result = PROCESS_STATUS_PORT_NOT_SET;
        break;
    default:
        return result;
    }
    PROCESS_TRACE("NtQueryInformationProcess 反调试改写：class=%u", (unsigned)info_class);
    return result;
}

/**
 * @brief 完成原 NT 查询后，仅对当前进程和已覆盖的信息类应用调试输出规则。
 * @details `hook_ntdll_nt_query_information_process_instruction` 是直接系统调用入口，
 * 按实际指令 ABI 将下列实参交给本处理体，并把其返回状态交给系统调用续行。
 * `hook_ntdll_nt_query_information_process_original` 为零参数取址函数，
 * 返回本次调用借用的普通 NtQueryInformationProcess 入口。
 * @param process 要查询的进程句柄。
 * @param info_class 选择 NT 进程信息类。
 * @param[in,out] info 原查询使用的输出缓冲区，命中时改写相应字段。
 * @param length 输出缓冲区的字节容量。
 * @param[in,out] returned 可选的结果字节数，调试对象句柄分支将其设为句柄宽度。
 * @return 原 NT 状态或受干预的调试对象查询状态。
 */
static NTSTATUS NTAPI hook_ntdll_nt_query_information_process(HANDLE process,
    PROCESSINFOCLASS info_class, PVOID info, ULONG length, PULONG returned)
{
    NTSTATUS result = hook_ntdll_nt_query_information_process_original()(process, info_class, info, length, returned);
    if (!NT_SUCCESS(result) && !((ULONG)info_class == PROCESS_INFO_DEBUG_OBJECT_HANDLE && result == PROCESS_STATUS_PORT_NOT_SET))
        return result;

#if defined(WINUC_WOW64_NATIVE)
    __typeof__(&NtCompareObjects) compare = wow64_amd64_ntdll_export("NtCompareObjects");
    if (compare(process, WOW64_CURRENT_PROCESS) != 0)
        return result;
#else
    if (NtCompareObjects(process, GetCurrentProcess()) != 0)
        return result;
#endif

    return process_write_debug_information(info_class, info, returned, result);
}

#undef PROCESS_STATUS_PORT_NOT_SET
#undef PROCESS_TRACE
