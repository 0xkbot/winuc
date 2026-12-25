#include "qemu/osdep.h"
#include "uc_priv.h"
#include "../runtime.h"
#include <time.h>
#include <mmsystem.h>
#include "sigdb_exports.h"
#include "time_policy.h"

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
static BOOL NTAPI hook_ntdll_rtl_query_performance_counter(LARGE_INTEGER *counter);
static __time32_t __cdecl hook_ucrtbase__time32(__time32_t *out);
static __time64_t __cdecl hook_ucrtbase__time64(__time64_t *out);
static clock_t __cdecl hook_ucrtbase_clock(void);
static __time32_t __cdecl hook_msvcrt__time32(__time32_t *out);
static __time64_t __cdecl hook_msvcrt__time64(__time64_t *out);
static clock_t __cdecl hook_msvcrt_clock(void);
static __time64_t __cdecl hook_kernelbase__time64(__time64_t *out);
static time_t __cdecl hook_kernelbase_time(time_t *out);
enum {
    TIME_SLEEP,
    TIME_SLEEP_EX,
    TIME_GET_TICK_COUNT,
    TIME_GET_TICK_COUNT64,
    TIME_GET_SYSTEM_TIME_AS_FILE_TIME,
    TIME_GET_SYSTEM_TIME_PRECISE_AS_FILE_TIME,
    TIME_GET_SYSTEM_TIME,
    TIME_GET_LOCAL_TIME,
    TIME_KERNEL_COMMON_COUNT,
};

enum {
    TIME_KERNEL32_TIME_GET_TIME = TIME_KERNEL_COMMON_COUNT,
    TIME_QUERY_PERFORMANCE_COUNTER,
};

enum {
    TIME_KERNELBASE_TIME64 = TIME_KERNEL_COMMON_COUNT,
    TIME_KERNELBASE_TIME,
};

enum { TIME_RTL_QUERY_PERFORMANCE_COUNTER };

enum {
    TIME_CRT_TIME32,
    TIME_CRT_TIME64,
    TIME_CRT_CLOCK,
    TIME_MSVCRT_TIME,
};

static api_export_define_t kernel32_exports[] = {
    [TIME_SLEEP] = API_EXPORT(Sleep, hook_kernel32_sleep),
    [TIME_SLEEP_EX] = API_EXPORT(SleepEx, hook_kernel32_sleep_ex),
    [TIME_GET_TICK_COUNT] = API_EXPORT(GetTickCount, hook_kernel32_get_tick_count),
    [TIME_GET_TICK_COUNT64] = API_EXPORT(GetTickCount64, hook_kernel32_get_tick_count64),
    [TIME_GET_SYSTEM_TIME_AS_FILE_TIME] = API_EXPORT(GetSystemTimeAsFileTime, hook_kernel32_get_system_time_as_file_time),
    [TIME_GET_SYSTEM_TIME_PRECISE_AS_FILE_TIME] = API_EXPORT(GetSystemTimePreciseAsFileTime, hook_kernel32_get_system_time_precise_as_file_time),
    [TIME_GET_SYSTEM_TIME] = API_EXPORT(GetSystemTime, hook_kernel32_get_system_time),
    [TIME_GET_LOCAL_TIME] = API_EXPORT(GetLocalTime, hook_kernel32_get_local_time),
    [TIME_KERNEL32_TIME_GET_TIME] = API_EXPORT(timeGetTime, hook_kernel32_time_get_time),
    [TIME_QUERY_PERFORMANCE_COUNTER] = API_EXPORT(QueryPerformanceCounter, hook_kernel32_query_performance_counter),
};
API_EXPORT_MODULE(L"kernel32.dll", kernel32_exports);
static api_export_define_t kernelbase_exports[] = {
    [TIME_SLEEP] = API_EXPORT(Sleep, hook_kernelbase_sleep),
    [TIME_SLEEP_EX] = API_EXPORT(SleepEx, hook_kernelbase_sleep_ex),
    [TIME_GET_TICK_COUNT] = API_EXPORT(GetTickCount, hook_kernelbase_get_tick_count),
    [TIME_GET_TICK_COUNT64] = API_EXPORT(GetTickCount64, hook_kernelbase_get_tick_count64),
    [TIME_GET_SYSTEM_TIME_AS_FILE_TIME] = API_EXPORT(GetSystemTimeAsFileTime, hook_kernelbase_get_system_time_as_file_time),
    [TIME_GET_SYSTEM_TIME_PRECISE_AS_FILE_TIME] = API_EXPORT(GetSystemTimePreciseAsFileTime, hook_kernelbase_get_system_time_precise_as_file_time),
    [TIME_GET_SYSTEM_TIME] = API_EXPORT(GetSystemTime, hook_kernelbase_get_system_time),
    [TIME_GET_LOCAL_TIME] = API_EXPORT(GetLocalTime, hook_kernelbase_get_local_time),
    [TIME_KERNELBASE_TIME64] = API_EXPORT(_time64, hook_kernelbase__time64),
    [TIME_KERNELBASE_TIME] = API_EXPORT(time, hook_kernelbase_time),
};
API_EXPORT_MODULE(L"kernelbase.dll", kernelbase_exports);
static api_export_define_t winmm_exports[] = {
    API_EXPORT(timeGetTime, hook_winmm_time_get_time),
};
API_EXPORT_MODULE(L"winmm.dll", winmm_exports);
static api_export_define_t ntdll_exports[] = {
    [TIME_RTL_QUERY_PERFORMANCE_COUNTER] = API_EXPORT(RtlQueryPerformanceCounter, hook_ntdll_rtl_query_performance_counter),
};
API_EXPORT_MODULE(L"ntdll.dll", ntdll_exports);
static api_export_define_t ucrtbase_exports[] = {
    [TIME_CRT_TIME32] = API_EXPORT(_time32, hook_ucrtbase__time32),
    [TIME_CRT_TIME64] = API_EXPORT(_time64, hook_ucrtbase__time64),
    [TIME_CRT_CLOCK] = API_EXPORT(clock, hook_ucrtbase_clock),
};
API_EXPORT_MODULE(L"ucrtbase.dll", ucrtbase_exports);
static api_export_define_t msvcrt_exports[] = {
    [TIME_CRT_TIME32] = API_EXPORT(_time32, hook_msvcrt__time32),
    [TIME_CRT_TIME64] = API_EXPORT(_time64, hook_msvcrt__time64),
    [TIME_CRT_CLOCK] = API_EXPORT(clock, hook_msvcrt_clock),
    /* The literal legacy export aliases the actual fixed-width CRT entry. */
#if defined(_WIN64)
    [TIME_MSVCRT_TIME] = {"time", (uintptr_t)hook_msvcrt__time64, &API_SIGNATURE(_time64), NULL},
#else
    [TIME_MSVCRT_TIME] = {"time", (uintptr_t)hook_msvcrt__time32, &API_SIGNATURE(_time32), NULL},
#endif
};
API_EXPORT_MODULE(L"msvcrt.dll", msvcrt_exports);

/* Shorten a pure delay and move the shared clock to its original deadline after return. */
static void sleep_delay(__typeof__(&Sleep) original, DWORD milliseconds)
{
    bool shortened = milliseconds > TIME_DELAY_MS && milliseconds != INFINITE;
    uint64_t target = shortened ? runtime_time_elapsed() + (uint64_t)milliseconds * TIME_UNITS_PER_MS : 0;
    original(shortened ? TIME_DELAY_MS : milliseconds);
    if (shortened) {
        runtime_time_advance(target);
        trace_log("Sleep 延时改写：%ums 改为 %ums", (unsigned)milliseconds, (unsigned)TIME_DELAY_MS);
    }
}

/* Keep the original result and advance the clock only for a completed shortened delay. */
static DWORD sleep_ex_delay(__typeof__(&SleepEx) original, DWORD milliseconds, BOOL alertable)
{
    bool shortened = !alertable && milliseconds > TIME_DELAY_MS && milliseconds != INFINITE;
    uint64_t target = shortened ? runtime_time_elapsed() + (uint64_t)milliseconds * TIME_UNITS_PER_MS : 0;
    DWORD result = original(shortened ? TIME_DELAY_MS : milliseconds, alertable);
    if (shortened) {
        if (!result)
            runtime_time_advance(target);
        trace_log("SleepEx 延时改写：%ums 改为 %ums", (unsigned)milliseconds, (unsigned)TIME_DELAY_MS);
    }
    return result;
}

/* Convert the wall clock once and apply the system time zone for local output. */
static void time_write_calendar(LPSYSTEMTIME system_time, bool local)
{
    uint64_t value = runtime_time_wall();
    FILETIME file = {0};
    SYSTEMTIME utc = {0};
    memcpy(&file, &value, sizeof(file));
    if (!FileTimeToSystemTime(&file, &utc))
        common_failure_fatal("runtime_failure operation=FileTimeToSystemTime error=%u",
                             (unsigned)GetLastError());
    if (local) {
        if (!SystemTimeToTzSpecificLocalTime(NULL, &utc, system_time))
            common_failure_fatal("runtime_failure operation=SystemTimeToTzSpecificLocalTime error=%u",
                                 (unsigned)GetLastError());
        trace_log("GetLocalTime 时间改写：time=%llu", (unsigned long long)value);
    } else {
        *system_time = utc;
        trace_log("GetSystemTime 时间改写：time=%llu", (unsigned long long)value);
    }
}

/* kernel32: Complete the original sleep or shorten an eligible non-alertable delay. */
static VOID WINAPI hook_kernel32_sleep(DWORD milliseconds)
{
    sleep_delay((__typeof__(&Sleep))kernel32_exports[TIME_SLEEP].function->target, milliseconds);
}

/* kernel32: Keep alertable waits on the actual API and shorten only eligible pure delays. */
static DWORD WINAPI hook_kernel32_sleep_ex(DWORD milliseconds, BOOL alertable)
{
    return sleep_ex_delay((__typeof__(&SleepEx))kernel32_exports[TIME_SLEEP_EX].function->target, milliseconds, alertable);
}

/* kernel32: Return the low 32 bits of the runtime uptime in milliseconds. */
static DWORD WINAPI hook_kernel32_get_tick_count(void)
{
    trace_log("GetTickCount 时间改写");
    return (DWORD)(runtime_time_uptime() / TIME_UNITS_PER_MS);
}

/* kernel32: Return the full runtime uptime in milliseconds. */
static ULONGLONG WINAPI hook_kernel32_get_tick_count64(void)
{
    trace_log("GetTickCount64 时间改写");
    return (ULONGLONG)(runtime_time_uptime() / TIME_UNITS_PER_MS);
}

/* kernel32: Write the runtime wall clock as a FILETIME. */
static VOID WINAPI hook_kernel32_get_system_time_as_file_time(LPFILETIME file_time)
{
    uint64_t value = runtime_time_wall();
    memcpy(file_time, &value, sizeof(value));
    trace_log("GetSystemTimeAsFileTime 时间改写：time=%llu", (unsigned long long)value);
}

/* kernel32: Write the shared wall clock through the precise FILETIME entry. */
static VOID WINAPI hook_kernel32_get_system_time_precise_as_file_time(LPFILETIME file_time)
{
    uint64_t value = runtime_time_wall();
    memcpy(file_time, &value, sizeof(value));
    trace_log("GetSystemTimePreciseAsFileTime 时间改写：time=%llu", (unsigned long long)value);
}

/* kernel32: Convert the runtime wall clock to UTC calendar fields. */
static VOID WINAPI hook_kernel32_get_system_time(LPSYSTEMTIME system_time)
{
    time_write_calendar(system_time, false);
}

/* kernel32: Convert the runtime wall clock through the current system time zone. */
static VOID WINAPI hook_kernel32_get_local_time(LPSYSTEMTIME system_time)
{
    time_write_calendar(system_time, true);
}

/* kernelbase: Complete the original sleep or shorten an eligible non-alertable delay. */
static VOID WINAPI hook_kernelbase_sleep(DWORD milliseconds)
{
    sleep_delay((__typeof__(&Sleep))kernelbase_exports[TIME_SLEEP].function->target, milliseconds);
}

/* kernelbase: Keep alertable waits on the actual API and shorten only eligible pure delays. */
static DWORD WINAPI hook_kernelbase_sleep_ex(DWORD milliseconds, BOOL alertable)
{
    return sleep_ex_delay((__typeof__(&SleepEx))kernelbase_exports[TIME_SLEEP_EX].function->target, milliseconds, alertable);
}

/* kernelbase: Return the low 32 bits of the runtime uptime in milliseconds. */
static DWORD WINAPI hook_kernelbase_get_tick_count(void)
{
    trace_log("GetTickCount 时间改写");
    return (DWORD)(runtime_time_uptime() / TIME_UNITS_PER_MS);
}

/* kernelbase: Return the full runtime uptime in milliseconds. */
static ULONGLONG WINAPI hook_kernelbase_get_tick_count64(void)
{
    trace_log("GetTickCount64 时间改写");
    return (ULONGLONG)(runtime_time_uptime() / TIME_UNITS_PER_MS);
}

/* kernelbase: Write the runtime wall clock as a FILETIME. */
static VOID WINAPI hook_kernelbase_get_system_time_as_file_time(LPFILETIME file_time)
{
    uint64_t value = runtime_time_wall();
    memcpy(file_time, &value, sizeof(value));
    trace_log("GetSystemTimeAsFileTime 时间改写：time=%llu", (unsigned long long)value);
}

/* kernelbase: Write the shared wall clock through the precise FILETIME entry. */
static VOID WINAPI hook_kernelbase_get_system_time_precise_as_file_time(LPFILETIME file_time)
{
    uint64_t value = runtime_time_wall();
    memcpy(file_time, &value, sizeof(value));
    trace_log("GetSystemTimePreciseAsFileTime 时间改写：time=%llu", (unsigned long long)value);
}

/* kernelbase: Convert the runtime wall clock to UTC calendar fields. */
static VOID WINAPI hook_kernelbase_get_system_time(LPSYSTEMTIME system_time)
{
    time_write_calendar(system_time, false);
}

/* kernelbase: Convert the runtime wall clock through the current system time zone. */
static VOID WINAPI hook_kernelbase_get_local_time(LPSYSTEMTIME system_time)
{
    time_write_calendar(system_time, true);
}

/* kernel32: Return the low 32 bits of runtime uptime through the multimedia timer entry. */
static DWORD WINAPI hook_kernel32_time_get_time(void)
{
    trace_log("timeGetTime 时间改写");
    return (DWORD)(runtime_time_uptime() / TIME_UNITS_PER_MS);
}

/* winmm: Return the low 32 bits of runtime uptime through the multimedia timer entry. */
static DWORD WINAPI hook_winmm_time_get_time(void)
{
    trace_log("timeGetTime 时间改写");
    return (DWORD)(runtime_time_uptime() / TIME_UNITS_PER_MS);
}

/* kernel32: Replace a successful counter result with the runtime counter. */
static BOOL WINAPI hook_kernel32_query_performance_counter(LARGE_INTEGER *counter)
{
    BOOL result = ((BOOL(WINAPI *)(LARGE_INTEGER * counter)) kernel32_exports[TIME_QUERY_PERFORMANCE_COUNTER].function->target)(counter);
    if (result) {
        counter->QuadPart = (LONGLONG)runtime_time_qpc();
        trace_log("QueryPerformanceCounter 时间改写：counter=%lld", counter->QuadPart);
    }
    return result;
}

/* ntdll: Replace the successful RTL counter result in its native buffer. */
static BOOL NTAPI hook_ntdll_rtl_query_performance_counter(LARGE_INTEGER *counter)
{
    BOOL result = ((BOOL(NTAPI *)(LARGE_INTEGER * counter)) ntdll_exports[TIME_RTL_QUERY_PERFORMANCE_COUNTER].function->target)(counter);
    if (result) {
        counter->QuadPart = (LONGLONG)runtime_time_qpc();
        trace_log("RtlQueryPerformanceCounter 时间改写：counter=%lld", counter->QuadPart);
    }
    return result;
}

static uint64_t unix_time_seconds(void)
{
    return (runtime_time_wall() - 116444736000000000ULL) / TIME_UNITS_PER_SECOND;
}

/* ucrtbase: Preserve CRT failure and publish the runtime epoch seconds in 32-bit form. */
static __time32_t __cdecl hook_ucrtbase__time32(__time32_t *out)
{
    __time32_t result = ((__time32_t(__cdecl *)(__time32_t * out)) ucrtbase_exports[TIME_CRT_TIME32].function->target)(out);
    if (result != (__time32_t)-1) {
        result = (__time32_t)(unix_time_seconds());
        if (out)
            *out = result;
        trace_log("_time32 时间改写");
    }
    return result;
}

/* ucrtbase: Preserve CRT failure and publish the runtime epoch seconds in 64-bit form. */
static __time64_t __cdecl hook_ucrtbase__time64(__time64_t *out)
{
    __time64_t result = ((__time64_t(__cdecl *)(__time64_t * out)) ucrtbase_exports[TIME_CRT_TIME64].function->target)(out);
    if (result != (__time64_t)-1) {
        result = (__time64_t)(unix_time_seconds());
        if (out)
            *out = result;
        trace_log("_time64 时间改写");
    }
    return result;
}

/* ucrtbase: Apply the runtime clock offset to a successful CRT clock result. */
static clock_t __cdecl hook_ucrtbase_clock(void)
{
    clock_t result = ((clock_t(__cdecl *)(void))ucrtbase_exports[TIME_CRT_CLOCK].function->target)();
    if (result != (clock_t)-1) {
        result = (clock_t)((uint64_t)result + runtime_time_clock_offset());
        trace_log("clock 时间改写");
    }
    return result;
}

/* msvcrt: Preserve CRT failure and publish the runtime epoch seconds in 32-bit form. */
static __time32_t __cdecl hook_msvcrt__time32(__time32_t *out)
{
    __time32_t result = ((__time32_t(__cdecl *)(__time32_t * out)) msvcrt_exports[TIME_CRT_TIME32].function->target)(out);
    if (result != (__time32_t)-1) {
        result = (__time32_t)(unix_time_seconds());
        if (out)
            *out = result;
        trace_log("_time32 时间改写");
    }
    return result;
}

/* msvcrt: Preserve CRT failure and publish the runtime epoch seconds in 64-bit form. */
static __time64_t __cdecl hook_msvcrt__time64(__time64_t *out)
{
    __time64_t result = ((__time64_t(__cdecl *)(__time64_t * out)) msvcrt_exports[TIME_CRT_TIME64].function->target)(out);
    if (result != (__time64_t)-1) {
        result = (__time64_t)(unix_time_seconds());
        if (out)
            *out = result;
        trace_log("_time64 时间改写");
    }
    return result;
}

/* msvcrt: Apply the runtime clock offset to a successful CRT clock result. */
static clock_t __cdecl hook_msvcrt_clock(void)
{
    clock_t result = ((clock_t(__cdecl *)(void))msvcrt_exports[TIME_CRT_CLOCK].function->target)();
    if (result != (clock_t)-1) {
        result = (clock_t)((uint64_t)result + runtime_time_clock_offset());
        trace_log("clock 时间改写");
    }
    return result;
}

/* kernelbase: Preserve CRT failure and publish the runtime epoch seconds in 64-bit form. */
static __time64_t __cdecl hook_kernelbase__time64(__time64_t *out)
{
    __time64_t result =
        ((__time64_t(__cdecl *)(__time64_t * out)) kernelbase_exports[TIME_KERNELBASE_TIME64].function->target)(out);
    if (result != (__time64_t)-1) {
        result = (__time64_t)(unix_time_seconds());
        if (out)
            *out = result;
        trace_log("_time64 时间改写");
    }
    return result;
}

/* kernelbase: Preserve CRT failure and publish the runtime epoch seconds at the native CRT width. */
static time_t __cdecl hook_kernelbase_time(time_t *out)
{
    time_t result = ((time_t(__cdecl *)(time_t *out))kernelbase_exports[TIME_KERNELBASE_TIME].function->target)(out);
    if (result != (time_t)-1) {
        result = (time_t)(unix_time_seconds());
        if (out)
            *out = result;
        trace_log("time 时间改写");
    }
    return result;
}
