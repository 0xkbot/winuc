#pragma once

#include "time.h"
#include "backend/common/trace.h"
#include "backend/runtime/api/registration.h"
#include "backend/runtime/time.h"
#include "backend/runtime/wow64/common.h"

#if !defined(_WIN64)
#include "backend/runtime/thread.h"
#endif

#if defined(WINUC_WOW64_NATIVE)
#include "backend/runtime/wow64/handler/policy.h"
#define TIME_ELAPSED wow64_amd64_time_elapsed
#define TIME_ADVANCE wow64_amd64_time_advance
#define TIME_WALL wow64_amd64_time_wall
#define TIME_QPC wow64_amd64_time_qpc
#define TIME_TRACE wow64_amd64_trace
#else
#define TIME_ELAPSED runtime_time_elapsed
#define TIME_ADVANCE runtime_time_advance
#define TIME_WALL runtime_time_wall
#define TIME_QPC runtime_time_qpc
#define TIME_TRACE trace_log
#endif

enum { TIME_DELAY_MS = 50, TIME_DELAY_100NS = TIME_DELAY_MS * TIME_UNITS_PER_MS };

#define TIME_NT_HANDLERS(X) \
    X(DELAY_EXECUTION, NtDelayExecution, hook_ntdll_nt_delay_execution, \
      (BOOLEAN alertable, PLARGE_INTEGER interval), 2, 0) \
    X(QUERY_SYSTEM_TIME, NtQuerySystemTime, hook_ntdll_nt_query_system_time, \
      (PLARGE_INTEGER system_time), 1, 0) \
    X(QUERY_PERFORMANCE_COUNTER, NtQueryPerformanceCounter, hook_ntdll_nt_query_performance_counter, \
      (PLARGE_INTEGER counter, PLARGE_INTEGER frequency), 2, 0)

API_NT_HANDLERS(TIME_NT_HANDLERS);
#undef TIME_NT_HANDLERS

/**
 * @brief 缩短满足条件的非可警告相对延时，原调用成功后推进共享时间。
 * @details `hook_ntdll_nt_delay_execution_instruction` 是直接系统调用入口，
 * 按实际指令 ABI 将下列实参交给本处理体，并把其返回状态交给系统调用续行。
 * `hook_ntdll_nt_delay_execution_original` 为零参数取址函数，
 * 返回本次调用借用的普通 NtDelayExecution 入口。
 * @param alertable 是否允许可警告等待和 APC 通知。
 * @param interval 指向 NT 延时间隔，单位为 100 纳秒，负值表示相对时长。
 * @return 原生调用状态。
 */
static NTSTATUS NTAPI hook_ntdll_nt_delay_execution(BOOLEAN alertable, PLARGE_INTEGER interval)
{
    __typeof__(&NtDelayExecution) original = hook_ntdll_nt_delay_execution_original();
    if (alertable || !interval)
        return original(alertable, interval);

    LONGLONG requested = 0;
    memcpy(&requested, interval, sizeof(requested));
    if (requested >= -TIME_DELAY_100NS || requested == INT64_MIN)
        return original(alertable, interval);

    uint64_t target = TIME_ELAPSED() + (uint64_t)-requested;
    LARGE_INTEGER replacement = {.QuadPart = -TIME_DELAY_100NS};
    NTSTATUS result = original(alertable, &replacement);
    if (result == 0)
        TIME_ADVANCE(target);
    TIME_TRACE("NtDelayExecution 延时改写：%lld 改为 %ld", requested, -(long)TIME_DELAY_100NS);
    return result;
}

/**
 * @brief 原 NT 系统时间查询成功后改用统一墙钟。
 * @details `hook_ntdll_nt_query_system_time_instruction` 是直接系统调用入口，
 * 按实际指令 ABI 将下列实参交给本处理体，并把其返回状态交给系统调用续行。
 * `hook_ntdll_nt_query_system_time_original` 为零参数取址函数，
 * 返回本次调用借用的普通 NtQuerySystemTime 入口。
 * @param[out] system_time 接收 UTC 墙钟，自 1601-01-01 起以 100 纳秒计。
 * @return 原生调用状态。
 */
static NTSTATUS NTAPI hook_ntdll_nt_query_system_time(PLARGE_INTEGER system_time)
{
    NTSTATUS result = hook_ntdll_nt_query_system_time_original()(system_time);
    if (NT_SUCCESS(result)) {
        system_time->QuadPart = (LONGLONG)TIME_WALL();
        TIME_TRACE("NtQuerySystemTime 时间改写：time=%lld", system_time->QuadPart);
    }
    return result;
}

/**
 * @brief 原 NT 计数查询成功后替换计数值，频率继续由系统提供。
 * @details `hook_ntdll_nt_query_performance_counter_instruction` 是直接系统调用入口，
 * 按实际指令 ABI 将下列实参交给本处理体，并把其返回状态交给系统调用续行。
 * `hook_ntdll_nt_query_performance_counter_original` 为零参数取址函数，
 * 返回本次调用借用的普通 NtQueryPerformanceCounter 入口。
 * @param[out] counter 接收高精度计数，原查询成功后替换为运行时计数。
 * @param[out] frequency 可选，接收原 NT API 提供的每秒计数频率。
 * @return 原生调用状态。
 */
static NTSTATUS NTAPI hook_ntdll_nt_query_performance_counter(PLARGE_INTEGER counter, PLARGE_INTEGER frequency)
{
    NTSTATUS result = hook_ntdll_nt_query_performance_counter_original()(counter, frequency);
    if (NT_SUCCESS(result)) {
        counter->QuadPart = (LONGLONG)TIME_QPC();
        TIME_TRACE("NtQueryPerformanceCounter 时间改写：counter=%lld", counter->QuadPart);
    }
    return result;
}

#undef TIME_ELAPSED
#undef TIME_ADVANCE
#undef TIME_WALL
#undef TIME_QPC
#undef TIME_TRACE
