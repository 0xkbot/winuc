#include "backend/runtime/wow64/native.h"
#include "backend/runtime/api/api.h"
#include "backend/runtime/wow64/handler/policy.h"
#include "sigdb_exports.h"
#include <string.h>

NTSYSAPI NTSTATUS NTAPI NtDelayExecution(BOOLEAN, PLARGE_INTEGER);
NTSYSAPI NTSTATUS NTAPI NtQueryPerformanceCounter(PLARGE_INTEGER, PLARGE_INTEGER);

enum policy_export {
    POLICY_DELAY,
    POLICY_SYSTEM_TIME,
    POLICY_PERFORMANCE_COUNTER,
    POLICY_EXPORT_COUNT,
};
static api_export_define_t policy_ordinary[POLICY_EXPORT_COUNT];

#define POLICY_ORIGINAL(slot, name) ((__typeof__(&name))policy_ordinary[slot].function->target)

static NTSTATUS NTAPI policy_delay(BOOLEAN alertable, PLARGE_INTEGER interval)
{
    enum { DELAY_LIMIT_100NS = 500000 };
    LONGLONG requested = 0;
    memcpy(&requested, interval, sizeof(requested));
    bool shortened = !alertable && requested < -DELAY_LIMIT_100NS && requested != INT64_MIN;
    uint64_t target = shortened ? wow64_native_time_elapsed() + (uint64_t)-requested : 0;
    LARGE_INTEGER replacement = {.QuadPart = -DELAY_LIMIT_100NS};
    NTSTATUS result = POLICY_ORIGINAL(POLICY_DELAY, NtDelayExecution)(
        alertable, shortened ? &replacement : interval);
    if (shortened) {
        if (result == 0) wow64_native_time_advance(target);
        wow64_native_trace("NtDelayExecution 延时改写：%lld 改为 -500000", (long long)requested);
    }
    return result;
}

static NTSTATUS NTAPI policy_system_time(PLARGE_INTEGER time)
{
    NTSTATUS result = POLICY_ORIGINAL(POLICY_SYSTEM_TIME, NtQuerySystemTime)(time);
    if (NT_SUCCESS(result)) {
        time->QuadPart = (LONGLONG)wow64_native_time_wall();
        wow64_native_trace("NtQuerySystemTime 时间改写：time=%lld", (long long)time->QuadPart);
    }
    return result;
}

static NTSTATUS NTAPI policy_performance_counter(PLARGE_INTEGER counter, PLARGE_INTEGER frequency)
{
    NTSTATUS result = POLICY_ORIGINAL(POLICY_PERFORMANCE_COUNTER, NtQueryPerformanceCounter)(counter, frequency);
    if (NT_SUCCESS(result)) {
        counter->QuadPart = (LONGLONG)wow64_native_time_qpc();
        wow64_native_trace("NtQueryPerformanceCounter 时间改写：counter=%lld", (long long)counter->QuadPart);
    }
    return result;
}

HANDLER_INSTRUCTION_ENTRY(policy_delay_instruction, policy_delay,
    (BOOLEAN alertable, PLARGE_INTEGER interval), 2, 0)
HANDLER_INSTRUCTION_ENTRY(policy_system_time_instruction, policy_system_time, (PLARGE_INTEGER time), 1, 0)
HANDLER_INSTRUCTION_ENTRY(policy_performance_counter_instruction, policy_performance_counter,
    (PLARGE_INTEGER counter, PLARGE_INTEGER frequency), 2, 0)

static api_export_define_t policy_ordinary[POLICY_EXPORT_COUNT] = {
    [POLICY_DELAY] = API_EXPORT(NtDelayExecution, policy_delay),
    [POLICY_SYSTEM_TIME] = API_EXPORT(NtQuerySystemTime, policy_system_time),
    [POLICY_PERFORMANCE_COUNTER] = API_EXPORT(NtQueryPerformanceCounter, policy_performance_counter),
};
API_EXPORT_MODULE(L"ntdll.dll", policy_ordinary);

static api_export_define_t policy_syscalls[] = {
    API_SYSCALL(NtDelayExecution, policy_delay_instruction),
    API_SYSCALL(NtQuerySystemTime, policy_system_time_instruction),
    API_SYSCALL(NtQueryPerformanceCounter, policy_performance_counter_instruction),
};
API_SYSCALL_MODULE(L"ntdll.dll", policy_syscalls);
