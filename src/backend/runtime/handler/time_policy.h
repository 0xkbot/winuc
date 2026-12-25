#pragma once

#include "time.h"
#include "../runtime.h"

#if defined(WINUC_WOW64_NATIVE)
#include "backend/runtime/wow64/native.h"
#include "backend/runtime/wow64/handler/policy.h"
#define time_elapsed wow64_native_time_elapsed
#define time_advance wow64_native_time_advance
#define time_wall wow64_native_time_wall
#define time_qpc wow64_native_time_qpc
#define time_trace wow64_native_trace
#else
#define time_elapsed runtime_time_elapsed
#define time_advance runtime_time_advance
#define time_wall runtime_time_wall
#define time_qpc runtime_time_qpc
#define time_trace trace_log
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

/* Shorten eligible relative delays and advance the runtime clock after successful completion. */
static NTSTATUS NTAPI hook_ntdll_nt_delay_execution(BOOLEAN alertable, PLARGE_INTEGER interval)
{
    __typeof__(&NtDelayExecution) original = hook_ntdll_nt_delay_execution_original();
    if (alertable || !interval)
        return original(alertable, interval);

    LONGLONG requested = 0;
    memcpy(&requested, interval, sizeof(requested));
    if (requested >= -TIME_DELAY_100NS || requested == INT64_MIN)
        return original(alertable, interval);

    uint64_t target = time_elapsed() + (uint64_t)-requested;
    LARGE_INTEGER replacement = {.QuadPart = -TIME_DELAY_100NS};
    NTSTATUS result = original(alertable, &replacement);
    if (result == 0)
        time_advance(target);
    time_trace("NtDelayExecution 延时改写：%lld 改为 %ld", requested, -(long)TIME_DELAY_100NS);
    return result;
}

/* Replace a successful NT time query with the runtime wall clock. */
static NTSTATUS NTAPI hook_ntdll_nt_query_system_time(PLARGE_INTEGER system_time)
{
    NTSTATUS result = hook_ntdll_nt_query_system_time_original()(system_time);
    if (NT_SUCCESS(result)) {
        system_time->QuadPart = (LONGLONG)time_wall();
        time_trace("NtQuerySystemTime 时间改写：time=%lld", system_time->QuadPart);
    }
    return result;
}

/* Replace a successful NT counter value and preserve the system frequency. */
static NTSTATUS NTAPI hook_ntdll_nt_query_performance_counter(PLARGE_INTEGER counter, PLARGE_INTEGER frequency)
{
    NTSTATUS result = hook_ntdll_nt_query_performance_counter_original()(counter, frequency);
    if (NT_SUCCESS(result)) {
        counter->QuadPart = (LONGLONG)time_qpc();
        time_trace("NtQueryPerformanceCounter 时间改写：counter=%lld", counter->QuadPart);
    }
    return result;
}

#undef time_elapsed
#undef time_advance
#undef time_wall
#undef time_qpc
#undef time_trace
