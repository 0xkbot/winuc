#include "qemu/osdep.h"
#include "uc_priv.h"
#include "../runtime.h"
#include <time.h>
#include <mmsystem.h>
#include "sigdb_exports.h"

NTSYSAPI NTSTATUS NTAPI NtDelayExecution(BOOLEAN, PLARGE_INTEGER);
NTSYSAPI NTSTATUS NTAPI NtQueryPerformanceCounter(PLARGE_INTEGER, PLARGE_INTEGER);
NTSYSAPI BOOL NTAPI RtlQueryPerformanceCounter(PLARGE_INTEGER);
enum { TIME_DELAY_MS = 50 };
#if !defined(WINUC_WOW64_NATIVE)
static VOID WINAPI hook_kernel32_sleep(DWORD milliseconds);

static DWORD WINAPI hook_kernel32_sleep_ex(DWORD milliseconds, BOOL alertable);

static DWORD WINAPI hook_kernel32_get_tick_count(void);

static ULONGLONG WINAPI hook_kernel32_get_tick_count64(void);

static VOID WINAPI hook_kernel32_get_system_time_as_file_time(LPFILETIME file_time);

static VOID WINAPI hook_kernel32_get_system_time_precise_as_file_time(LPFILETIME file_time);

static VOID WINAPI hook_kernel32_get_system_time(LPSYSTEMTIME system_time);

static VOID WINAPI hook_kernel32_get_local_time(LPSYSTEMTIME system_time);

static VOID WINAPI hook_kernelbase_sleep(DWORD milliseconds);

static DWORD WINAPI hook_kernelbase_sleep_ex(DWORD milliseconds, BOOL alertable);

static DWORD WINAPI hook_kernelbase_get_tick_count(void);

static ULONGLONG WINAPI hook_kernelbase_get_tick_count64(void);

static VOID WINAPI hook_kernelbase_get_system_time_as_file_time(LPFILETIME file_time);

static VOID WINAPI hook_kernelbase_get_system_time_precise_as_file_time(LPFILETIME file_time);

static VOID WINAPI hook_kernelbase_get_system_time(LPSYSTEMTIME system_time);

static VOID WINAPI hook_kernelbase_get_local_time(LPSYSTEMTIME system_time);

static DWORD WINAPI hook_kernel32_time_get_time(void);

static DWORD WINAPI hook_winmm_time_get_time(void);

static BOOL WINAPI hook_kernel32_query_performance_counter(LARGE_INTEGER *counter);
#endif
#if !defined(WINUC_WOW64_NATIVE)
HANDLER_LOCAL BOOL NTAPI hook_ntdll_rtl_query_performance_counter(LARGE_INTEGER *counter);
#endif
HANDLER_LOCAL NTSTATUS NTAPI hook_ntdll_nt_delay_execution(BOOLEAN alertable, PLARGE_INTEGER interval);
HANDLER_LOCAL NTSTATUS NTAPI hook_ntdll_nt_query_system_time(PLARGE_INTEGER system_time);
HANDLER_LOCAL NTSTATUS NTAPI hook_ntdll_nt_query_performance_counter(PLARGE_INTEGER counter,
                                                              PLARGE_INTEGER frequency);
#if !defined(WINUC_WOW64_NATIVE)
static __time32_t __cdecl hook_ucrtbase__time32(__time32_t *out);

static __time64_t __cdecl hook_ucrtbase__time64(__time64_t *out);

static clock_t __cdecl hook_ucrtbase_clock(void);

static __time32_t __cdecl hook_msvcrt__time32(__time32_t *out);

static __time64_t __cdecl hook_msvcrt__time64(__time64_t *out);

static clock_t __cdecl hook_msvcrt_clock(void);

static __time64_t __cdecl hook_kernelbase__time64(__time64_t *out);

static time_t __cdecl hook_kernelbase_time(time_t *out);

static api_export_define_t kernel32_exports[] = {
    API_EXPORT(Sleep, hook_kernel32_sleep),
    API_EXPORT(SleepEx, hook_kernel32_sleep_ex),
    API_EXPORT(GetTickCount, hook_kernel32_get_tick_count),
    API_EXPORT(GetTickCount64, hook_kernel32_get_tick_count64),
    API_EXPORT(GetSystemTimeAsFileTime, hook_kernel32_get_system_time_as_file_time),
    API_EXPORT(GetSystemTimePreciseAsFileTime, hook_kernel32_get_system_time_precise_as_file_time),
    API_EXPORT(GetSystemTime, hook_kernel32_get_system_time),
    API_EXPORT(GetLocalTime, hook_kernel32_get_local_time),
    API_EXPORT(timeGetTime, hook_kernel32_time_get_time),
    API_EXPORT(QueryPerformanceCounter, hook_kernel32_query_performance_counter),
};

API_EXPORT_MODULE(L"kernel32.dll", kernel32_exports);

static api_export_define_t kernelbase_exports[] = {
    API_EXPORT(Sleep, hook_kernelbase_sleep),
    API_EXPORT(SleepEx, hook_kernelbase_sleep_ex),
    API_EXPORT(GetTickCount, hook_kernelbase_get_tick_count),
    API_EXPORT(GetTickCount64, hook_kernelbase_get_tick_count64),
    API_EXPORT(GetSystemTimeAsFileTime, hook_kernelbase_get_system_time_as_file_time),
    API_EXPORT(GetSystemTimePreciseAsFileTime, hook_kernelbase_get_system_time_precise_as_file_time),
    API_EXPORT(GetSystemTime, hook_kernelbase_get_system_time),
    API_EXPORT(GetLocalTime, hook_kernelbase_get_local_time),
    API_EXPORT(_time64, hook_kernelbase__time64),
    API_EXPORT(time, hook_kernelbase_time),
};

API_EXPORT_MODULE(L"kernelbase.dll", kernelbase_exports);

static api_export_define_t winmm_exports[] = {
    API_EXPORT(timeGetTime, hook_winmm_time_get_time),
};

API_EXPORT_MODULE(L"winmm.dll", winmm_exports);

static api_export_define_t ntdll_exports[] = {
    API_EXPORT(RtlQueryPerformanceCounter, hook_ntdll_rtl_query_performance_counter),
    API_EXPORT(NtDelayExecution, hook_ntdll_nt_delay_execution),
    API_EXPORT(NtQuerySystemTime, hook_ntdll_nt_query_system_time),
    API_EXPORT(NtQueryPerformanceCounter, hook_ntdll_nt_query_performance_counter),
};

API_EXPORT_MODULE(L"ntdll.dll", ntdll_exports);

static api_export_define_t ucrtbase_exports[] = {
    API_EXPORT(_time32, hook_ucrtbase__time32),
    API_EXPORT(_time64, hook_ucrtbase__time64),
    API_EXPORT(clock, hook_ucrtbase_clock),
};

API_EXPORT_MODULE(L"ucrtbase.dll", ucrtbase_exports);

static api_export_define_t msvcrt_exports[] = {
    API_EXPORT(_time32, hook_msvcrt__time32),
    API_EXPORT(_time64, hook_msvcrt__time64),
    API_EXPORT(clock, hook_msvcrt_clock),
    /* The literal legacy export aliases the actual fixed-width CRT entry. */
#if defined(_WIN64)
    {"time", API_HOOK_ADDRESS(hook_msvcrt__time64), &API_SIGNATURE(_time64), NULL},
#else
    {"time", API_HOOK_ADDRESS(hook_msvcrt__time32), &API_SIGNATURE(_time32), NULL},
#endif
};

API_EXPORT_MODULE(L"msvcrt.dll", msvcrt_exports);

static VOID WINAPI hook_kernel32_sleep(DWORD milliseconds)
{
    bool shortened = milliseconds > TIME_DELAY_MS && milliseconds != INFINITE;
    uint64_t target = shortened ? runtime_time_elapsed() + (uint64_t)milliseconds * TIME_UNITS_PER_MS : 0;
    ((VOID(WINAPI *)(DWORD milliseconds))kernel32_exports[0].function->target)(shortened ? TIME_DELAY_MS
                                                                                         : milliseconds);
    if (shortened) {
        runtime_time_advance(target);
        trace_log("Sleep 延时改写：%ums 改为 50ms", (unsigned)milliseconds);
    }
}

static DWORD WINAPI hook_kernel32_sleep_ex(DWORD milliseconds, BOOL alertable)
{
    bool shortened = !alertable && milliseconds > TIME_DELAY_MS && milliseconds != INFINITE;
    uint64_t target = shortened ? runtime_time_elapsed() + (uint64_t)milliseconds * TIME_UNITS_PER_MS : 0;
    DWORD result =
        ((DWORD(WINAPI *)(DWORD milliseconds, BOOL alertable))kernel32_exports[1].function->target)(
            shortened ? TIME_DELAY_MS : milliseconds, alertable);
    if (shortened) {
        if (!result)
            runtime_time_advance(target);
        trace_log("SleepEx 延时改写：%ums 改为 50ms", (unsigned)milliseconds);
    }
    return result;
}

static DWORD WINAPI hook_kernel32_get_tick_count(void)
{
    trace_log("GetTickCount 时间改写");
    return (DWORD)(runtime_time_uptime() / TIME_UNITS_PER_MS);
}

static ULONGLONG WINAPI hook_kernel32_get_tick_count64(void)
{
    trace_log("GetTickCount64 时间改写");
    return (ULONGLONG)(runtime_time_uptime() / TIME_UNITS_PER_MS);
}

static VOID WINAPI hook_kernel32_get_system_time_as_file_time(LPFILETIME file_time)
{
    uint64_t value = runtime_time_wall();
    memcpy(file_time, &value, sizeof(value));
    trace_log("GetSystemTimeAsFileTime 时间改写：time=%llu", (unsigned long long)value);
}

static VOID WINAPI hook_kernel32_get_system_time_precise_as_file_time(LPFILETIME file_time)
{
    uint64_t value = runtime_time_wall();
    memcpy(file_time, &value, sizeof(value));
    trace_log("GetSystemTimePreciseAsFileTime 时间改写：time=%llu", (unsigned long long)value);
}

static VOID WINAPI hook_kernel32_get_system_time(LPSYSTEMTIME system_time)
{
    uint64_t value = runtime_time_wall();
    FILETIME file = {0};
    SYSTEMTIME utc = {0};
    memcpy(&file, &value, sizeof(file));
    if (!FileTimeToSystemTime(&file, &utc))
        common_failure_fatal("runtime_failure operation=FileTimeToSystemTime error=%u",
                             (unsigned)GetLastError());
    *system_time = utc;
    trace_log("GetSystemTime 时间改写：time=%llu", (unsigned long long)value);
}

static VOID WINAPI hook_kernel32_get_local_time(LPSYSTEMTIME system_time)
{
    uint64_t value = runtime_time_wall();
    FILETIME file = {0};
    SYSTEMTIME utc = {0};
    memcpy(&file, &value, sizeof(file));
    if (!FileTimeToSystemTime(&file, &utc))
        common_failure_fatal("runtime_failure operation=FileTimeToSystemTime error=%u",
                             (unsigned)GetLastError());
    if (!SystemTimeToTzSpecificLocalTime(NULL, &utc, system_time))
        common_failure_fatal("runtime_failure operation=SystemTimeToTzSpecificLocalTime error=%u",
                             (unsigned)GetLastError());
    trace_log("GetLocalTime 时间改写：time=%llu", (unsigned long long)value);
}

static VOID WINAPI hook_kernelbase_sleep(DWORD milliseconds)
{
    bool shortened = milliseconds > TIME_DELAY_MS && milliseconds != INFINITE;
    uint64_t target = shortened ? runtime_time_elapsed() + (uint64_t)milliseconds * TIME_UNITS_PER_MS : 0;
    ((VOID(WINAPI *)(DWORD milliseconds))kernelbase_exports[0].function->target)(shortened ? TIME_DELAY_MS
                                                                                           : milliseconds);
    if (shortened) {
        runtime_time_advance(target);
        trace_log("Sleep 延时改写：%ums 改为 50ms", (unsigned)milliseconds);
    }
}

static DWORD WINAPI hook_kernelbase_sleep_ex(DWORD milliseconds, BOOL alertable)
{
    bool shortened = !alertable && milliseconds > TIME_DELAY_MS && milliseconds != INFINITE;
    uint64_t target = shortened ? runtime_time_elapsed() + (uint64_t)milliseconds * TIME_UNITS_PER_MS : 0;
    DWORD result =
        ((DWORD(WINAPI *)(DWORD milliseconds, BOOL alertable))kernelbase_exports[1].function->target)(
            shortened ? TIME_DELAY_MS : milliseconds, alertable);
    if (shortened) {
        if (!result)
            runtime_time_advance(target);
        trace_log("SleepEx 延时改写：%ums 改为 50ms", (unsigned)milliseconds);
    }
    return result;
}

static DWORD WINAPI hook_kernelbase_get_tick_count(void)
{
    trace_log("GetTickCount 时间改写");
    return (DWORD)(runtime_time_uptime() / TIME_UNITS_PER_MS);
}

static ULONGLONG WINAPI hook_kernelbase_get_tick_count64(void)
{
    trace_log("GetTickCount64 时间改写");
    return (ULONGLONG)(runtime_time_uptime() / TIME_UNITS_PER_MS);
}

static VOID WINAPI hook_kernelbase_get_system_time_as_file_time(LPFILETIME file_time)
{
    uint64_t value = runtime_time_wall();
    memcpy(file_time, &value, sizeof(value));
    trace_log("GetSystemTimeAsFileTime 时间改写：time=%llu", (unsigned long long)value);
}

static VOID WINAPI hook_kernelbase_get_system_time_precise_as_file_time(LPFILETIME file_time)
{
    uint64_t value = runtime_time_wall();
    memcpy(file_time, &value, sizeof(value));
    trace_log("GetSystemTimePreciseAsFileTime 时间改写：time=%llu", (unsigned long long)value);
}

static VOID WINAPI hook_kernelbase_get_system_time(LPSYSTEMTIME system_time)
{
    uint64_t value = runtime_time_wall();
    FILETIME file = {0};
    SYSTEMTIME utc = {0};
    memcpy(&file, &value, sizeof(file));
    if (!FileTimeToSystemTime(&file, &utc))
        common_failure_fatal("runtime_failure operation=FileTimeToSystemTime error=%u",
                             (unsigned)GetLastError());
    *system_time = utc;
    trace_log("GetSystemTime 时间改写：time=%llu", (unsigned long long)value);
}

static VOID WINAPI hook_kernelbase_get_local_time(LPSYSTEMTIME system_time)
{
    uint64_t value = runtime_time_wall();
    FILETIME file = {0};
    SYSTEMTIME utc = {0};
    memcpy(&file, &value, sizeof(file));
    if (!FileTimeToSystemTime(&file, &utc))
        common_failure_fatal("runtime_failure operation=FileTimeToSystemTime error=%u",
                             (unsigned)GetLastError());
    if (!SystemTimeToTzSpecificLocalTime(NULL, &utc, system_time))
        common_failure_fatal("runtime_failure operation=SystemTimeToTzSpecificLocalTime error=%u",
                             (unsigned)GetLastError());
    trace_log("GetLocalTime 时间改写：time=%llu", (unsigned long long)value);
}

static DWORD WINAPI hook_kernel32_time_get_time(void)
{
    trace_log("timeGetTime 时间改写");
    return (DWORD)(runtime_time_uptime() / TIME_UNITS_PER_MS);
}

static DWORD WINAPI hook_winmm_time_get_time(void)
{
    trace_log("timeGetTime 时间改写");
    return (DWORD)(runtime_time_uptime() / TIME_UNITS_PER_MS);
}

static BOOL WINAPI hook_kernel32_query_performance_counter(LARGE_INTEGER *counter)
{
    BOOL result = ((BOOL(WINAPI *)(LARGE_INTEGER * counter)) kernel32_exports[9].function->target)(counter);
    if (result) {
        counter->QuadPart = (LONGLONG)runtime_time_qpc();
        trace_log("QueryPerformanceCounter 时间改写：counter=%lld", counter->QuadPart);
    }
    return result;
}
#endif

#if !defined(WINUC_WOW64_NATIVE)
HANDLER_LOCAL BOOL NTAPI hook_ntdll_rtl_query_performance_counter(LARGE_INTEGER *counter)
{
    BOOL result = ((BOOL(NTAPI *)(LARGE_INTEGER * counter)) HANDLER_ORIGINAL(RtlQueryPerformanceCounter, ntdll_exports[0]))(counter);
    if (result) {
        counter->QuadPart = (LONGLONG)runtime_time_qpc();
        trace_log("RtlQueryPerformanceCounter 时间改写：counter=%lld", counter->QuadPart);
    }
    return result;
}
#endif

HANDLER_LOCAL NTSTATUS NTAPI hook_ntdll_nt_delay_execution(BOOLEAN alertable, PLARGE_INTEGER interval)
{
    LONGLONG requested = 0;
    memcpy(&requested, interval, sizeof(requested));
    bool shortened =
        !alertable && requested < -(LONGLONG)TIME_DELAY_MS * TIME_UNITS_PER_MS && requested != INT64_MIN;
    uint64_t target = shortened ? runtime_time_elapsed() + (uint64_t)-requested : 0;
    LARGE_INTEGER replacement = {0};
    replacement.QuadPart = -(LONGLONG)TIME_DELAY_MS * TIME_UNITS_PER_MS;
    NTSTATUS result =
        ((NTSTATUS(NTAPI *)(BOOLEAN alertable, PLARGE_INTEGER interval))HANDLER_ORIGINAL(NtDelayExecution, ntdll_exports[1]))(
            alertable, shortened ? &replacement : interval);
    if (shortened) {
        if (result == 0)
            runtime_time_advance(target);
        trace_log("NtDelayExecution 延时改写：%lld 改为 -500000", requested);
    }
    return result;
}

HANDLER_LOCAL NTSTATUS NTAPI hook_ntdll_nt_query_system_time(PLARGE_INTEGER system_time)
{
    NTSTATUS result =
        ((NTSTATUS(NTAPI *)(PLARGE_INTEGER system_time))HANDLER_ORIGINAL(NtQuerySystemTime, ntdll_exports[2]))(system_time);
    if (result >= 0) {
        system_time->QuadPart = (LONGLONG)runtime_time_wall();
        trace_log("NtQuerySystemTime 时间改写：time=%lld", system_time->QuadPart);
    }
    return result;
}

HANDLER_LOCAL NTSTATUS NTAPI hook_ntdll_nt_query_performance_counter(PLARGE_INTEGER counter,
                                                              PLARGE_INTEGER frequency)
{
    NTSTATUS result = ((NTSTATUS(NTAPI *)(PLARGE_INTEGER counter, PLARGE_INTEGER frequency))HANDLER_ORIGINAL(NtQueryPerformanceCounter, ntdll_exports[3]))(counter, frequency);
    if (result >= 0) {
        counter->QuadPart = (LONGLONG)runtime_time_qpc();
        trace_log("NtQueryPerformanceCounter 时间改写：counter=%lld", counter->QuadPart);
    }
    return result;
}

#if !defined(WINUC_WOW64_NATIVE)
static __time32_t __cdecl hook_ucrtbase__time32(__time32_t *out)
{
    __time32_t result = ((__time32_t(__cdecl *)(__time32_t * out)) ucrtbase_exports[0].function->target)(out);
    if (result != (__time32_t)-1) {
        result = (__time32_t)((runtime_time_wall() - 116444736000000000ULL) / TIME_UNITS_PER_SECOND);
        if (out)
            *out = result;
        trace_log("_time32 时间改写");
    }
    return result;
}

static __time64_t __cdecl hook_ucrtbase__time64(__time64_t *out)
{
    __time64_t result = ((__time64_t(__cdecl *)(__time64_t * out)) ucrtbase_exports[1].function->target)(out);
    if (result != (__time64_t)-1) {
        result = (__time64_t)((runtime_time_wall() - 116444736000000000ULL) / TIME_UNITS_PER_SECOND);
        if (out)
            *out = result;
        trace_log("_time64 时间改写");
    }
    return result;
}

static clock_t __cdecl hook_ucrtbase_clock(void)
{
    clock_t result = ((clock_t(__cdecl *)(void))ucrtbase_exports[2].function->target)();
    if (result != (clock_t)-1) {
        result = (clock_t)((uint64_t)result + runtime_time_clock_offset());
        trace_log("clock 时间改写");
    }
    return result;
}

static __time32_t __cdecl hook_msvcrt__time32(__time32_t *out)
{
    __time32_t result = ((__time32_t(__cdecl *)(__time32_t * out)) msvcrt_exports[0].function->target)(out);
    if (result != (__time32_t)-1) {
        result = (__time32_t)((runtime_time_wall() - 116444736000000000ULL) / TIME_UNITS_PER_SECOND);
        if (out)
            *out = result;
        trace_log("_time32 时间改写");
    }
    return result;
}

static __time64_t __cdecl hook_msvcrt__time64(__time64_t *out)
{
    __time64_t result = ((__time64_t(__cdecl *)(__time64_t * out)) msvcrt_exports[1].function->target)(out);
    if (result != (__time64_t)-1) {
        result = (__time64_t)((runtime_time_wall() - 116444736000000000ULL) / TIME_UNITS_PER_SECOND);
        if (out)
            *out = result;
        trace_log("_time64 时间改写");
    }
    return result;
}

static clock_t __cdecl hook_msvcrt_clock(void)
{
    clock_t result = ((clock_t(__cdecl *)(void))msvcrt_exports[2].function->target)();
    if (result != (clock_t)-1) {
        result = (clock_t)((uint64_t)result + runtime_time_clock_offset());
        trace_log("clock 时间改写");
    }
    return result;
}

static __time64_t __cdecl hook_kernelbase__time64(__time64_t *out)
{
    __time64_t result =
        ((__time64_t(__cdecl *)(__time64_t * out)) kernelbase_exports[8].function->target)(out);
    if (result != (__time64_t)-1) {
        result = (__time64_t)((runtime_time_wall() - 116444736000000000ULL) / TIME_UNITS_PER_SECOND);
        if (out)
            *out = result;
        trace_log("_time64 时间改写");
    }
    return result;
}

static time_t __cdecl hook_kernelbase_time(time_t *out)
{
    time_t result = ((time_t(__cdecl *)(time_t *out))kernelbase_exports[9].function->target)(out);
    if (result != (time_t)-1) {
        result = (time_t)((runtime_time_wall() - 116444736000000000ULL) / TIME_UNITS_PER_SECOND);
        if (out)
            *out = result;
        trace_log("time 时间改写");
    }
    return result;
}
#endif

HANDLER_INSTRUCTION_ENTRY(time_nt_delay_execution_instruction,
    hook_ntdll_nt_delay_execution, (BOOLEAN alertable, PLARGE_INTEGER interval), 2, 0)
HANDLER_INSTRUCTION_ENTRY(time_nt_query_system_time_instruction,
    hook_ntdll_nt_query_system_time, (PLARGE_INTEGER system_time), 1, 0)
HANDLER_INSTRUCTION_ENTRY(time_nt_query_performance_counter_instruction,
    hook_ntdll_nt_query_performance_counter, (PLARGE_INTEGER counter, PLARGE_INTEGER frequency), 2, 0)

#if !defined(WINUC_WOW64_NATIVE)
static api_export_define_t ntdll_syscalls[] = {
    API_SYSCALL(NtDelayExecution, time_nt_delay_execution_instruction),
    API_SYSCALL(NtQuerySystemTime, time_nt_query_system_time_instruction),
    API_SYSCALL(NtQueryPerformanceCounter, time_nt_query_performance_counter_instruction),
};

API_SYSCALL_MODULE(L"ntdll.dll", ntdll_syscalls);
#endif
