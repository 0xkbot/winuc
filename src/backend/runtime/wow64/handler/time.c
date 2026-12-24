#include "backend/runtime/wow64/native.h"
#include "backend/runtime/api/api.h"
#include "backend/runtime/handler/time_policy.h"
#include "sigdb_exports.h"
#include <string.h>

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
    return time_nt_delay(POLICY_ORIGINAL(POLICY_DELAY, NtDelayExecution), alertable, interval);
}

static NTSTATUS NTAPI policy_system_time(PLARGE_INTEGER time)
{
    return time_nt_query_wall(POLICY_ORIGINAL(POLICY_SYSTEM_TIME, NtQuerySystemTime), time);
}

static NTSTATUS NTAPI policy_performance_counter(PLARGE_INTEGER counter, PLARGE_INTEGER frequency)
{
    return time_nt_query_qpc(POLICY_ORIGINAL(POLICY_PERFORMANCE_COUNTER, NtQueryPerformanceCounter),
        counter, frequency);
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
