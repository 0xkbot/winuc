#include "qemu/osdep.h"
#include "uc_priv.h"
#include <time.h>
#include <mmsystem.h>
#include "sigdb_exports.h"
#include "time_policy.h"
#include "backend/common/trace.h"
#include "backend/runtime/api/registration.h"
#include "backend/runtime/time.h"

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
static __time32_t __cdecl hook_ucrtbase_time32(__time32_t *out);
static __time64_t __cdecl hook_ucrtbase_time64(__time64_t *out);
static clock_t __cdecl hook_ucrtbase_clock(void);
static __time32_t __cdecl hook_msvcrt_time32(__time32_t *out);
static __time64_t __cdecl hook_msvcrt_time64(__time64_t *out);
static clock_t __cdecl hook_msvcrt_clock(void);
static __time64_t __cdecl hook_kernelbase_time64(__time64_t *out);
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
    [TIME_KERNELBASE_TIME64] = API_EXPORT(_time64, hook_kernelbase_time64),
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
    [TIME_CRT_TIME32] = API_EXPORT(_time32, hook_ucrtbase_time32),
    [TIME_CRT_TIME64] = API_EXPORT(_time64, hook_ucrtbase_time64),
    [TIME_CRT_CLOCK] = API_EXPORT(clock, hook_ucrtbase_clock),
};
API_EXPORT_MODULE(L"ucrtbase.dll", ucrtbase_exports);
static api_export_define_t msvcrt_exports[] = {
    [TIME_CRT_TIME32] = API_EXPORT(_time32, hook_msvcrt_time32),
    [TIME_CRT_TIME64] = API_EXPORT(_time64, hook_msvcrt_time64),
    [TIME_CRT_CLOCK] = API_EXPORT(clock, hook_msvcrt_clock),
    /* The literal legacy export aliases the actual fixed-width CRT entry. */
#if defined(_WIN64)
    [TIME_MSVCRT_TIME] = {"time", (uintptr_t)hook_msvcrt_time64, &API_SIGNATURE(_time64), NULL},
#else
    [TIME_MSVCRT_TIME] = {"time", (uintptr_t)hook_msvcrt_time32, &API_SIGNATURE(_time32), NULL},
#endif
};
API_EXPORT_MODULE(L"msvcrt.dll", msvcrt_exports);

/**
 * @brief 缩短符合条件的纯延时，原调用返回后把共享时间推进到请求的原截止点。
 * @param original 已按模块绑定的 Sleep 原入口。
 * @param milliseconds 原等待时长，单位为毫秒，可为 INFINITE。
 */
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

/**
 * @brief 缩短符合条件的非可警告延时，仅在缩短后的等待完成时推进共享时间。
 * @param original 已按模块绑定的 SleepEx 原入口。
 * @param milliseconds 原等待时长，单位为毫秒，可为 INFINITE。
 * @param alertable 是否允许可警告等待和 APC 通知。
 * @return 原 SleepEx 的完成或中断结果。
 */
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

/**
 * @brief 将运行时 FILETIME 转成 UTC 或当前系统时区的日历字段。
 * @param[out] system_time 接收日历字段。
 * @param local 为真时转换到当前系统时区，否则直接输出 UTC。
 */
static void time_write_calendar(LPSYSTEMTIME system_time, bool local)
{
    uint64_t value = runtime_time_wall();
    FILETIME file = {0};
    SYSTEMTIME utc = {0};
    memcpy(&file, &value, sizeof(file));
    if (!FileTimeToSystemTime(&file, &utc))
        trace_failure_fatal("runtime_failure operation=FileTimeToSystemTime error=%u",
                             (unsigned)GetLastError());
    if (local) {
        if (!SystemTimeToTzSpecificLocalTime(NULL, &utc, system_time))
            trace_failure_fatal("runtime_failure operation=SystemTimeToTzSpecificLocalTime error=%u",
                                 (unsigned)GetLastError());
        trace_log("GetLocalTime 时间改写：time=%llu", (unsigned long long)value);
    } else {
        *system_time = utc;
        trace_log("GetSystemTime 时间改写：time=%llu", (unsigned long long)value);
    }
}

/**
 * @brief kernel32 入口，执行真实 Sleep，并缩短符合条件的纯延时。
 * @param milliseconds 原等待时长，单位为毫秒，可为 INFINITE。
 */
static VOID WINAPI hook_kernel32_sleep(DWORD milliseconds)
{
    sleep_delay((__typeof__(&Sleep))kernel32_exports[TIME_SLEEP].function->target, milliseconds);
}

/**
 * @brief kernel32 入口，转交真实 SleepEx，并缩短符合条件的非可警告纯延时。
 * @param milliseconds 原等待时长，单位为毫秒，可为 INFINITE。
 * @param alertable 是否允许可警告等待和 APC 通知。
 * @return 原 SleepEx 的完成或中断结果。
 */
static DWORD WINAPI hook_kernel32_sleep_ex(DWORD milliseconds, BOOL alertable)
{
    return sleep_ex_delay((__typeof__(&SleepEx))kernel32_exports[TIME_SLEEP_EX].function->target, milliseconds, alertable);
}

/**
 * @brief kernel32 入口，从统一运行时间视图读取低 32 位计数。
 * @return 运行时间的低 32 位，单位为毫秒。
 */
static DWORD WINAPI hook_kernel32_get_tick_count(void)
{
    trace_log("GetTickCount 时间改写");
    return (DWORD)(runtime_time_uptime() / TIME_UNITS_PER_MS);
}

/**
 * @brief kernel32 入口，从统一运行时间视图读取完整计数。
 * @return 64 位运行时间，单位为毫秒。
 */
static ULONGLONG WINAPI hook_kernel32_get_tick_count64(void)
{
    trace_log("GetTickCount64 时间改写");
    return (ULONGLONG)(runtime_time_uptime() / TIME_UNITS_PER_MS);
}

/**
 * @brief kernel32 入口，将运行时统一墙钟写为 FILETIME。
 * @param[out] file_time 接收 UTC 墙钟，自 1601-01-01 起以 100 纳秒计。
 */
static VOID WINAPI hook_kernel32_get_system_time_as_file_time(LPFILETIME file_time)
{
    uint64_t value = runtime_time_wall();
    memcpy(file_time, &value, sizeof(value));
    trace_log("GetSystemTimeAsFileTime 时间改写：time=%llu", (unsigned long long)value);
}

/**
 * @brief kernel32 入口，通过精确时间 API 的原型交付统一墙钟。
 * @param[out] file_time 接收 UTC 墙钟，自 1601-01-01 起以 100 纳秒计。
 */
static VOID WINAPI hook_kernel32_get_system_time_precise_as_file_time(LPFILETIME file_time)
{
    uint64_t value = runtime_time_wall();
    memcpy(file_time, &value, sizeof(value));
    trace_log("GetSystemTimePreciseAsFileTime 时间改写：time=%llu", (unsigned long long)value);
}

/**
 * @brief kernel32 入口，输出运行时墙钟对应的 UTC 日历。
 * @param[out] system_time 接收 UTC 日历字段。
 */
static VOID WINAPI hook_kernel32_get_system_time(LPSYSTEMTIME system_time)
{
    time_write_calendar(system_time, false);
}

/**
 * @brief kernel32 入口，按当前系统时区输出运行时墙钟。
 * @param[out] system_time 接收本地日历字段。
 */
static VOID WINAPI hook_kernel32_get_local_time(LPSYSTEMTIME system_time)
{
    time_write_calendar(system_time, true);
}

/**
 * @brief kernelbase 入口，执行真实 Sleep，并缩短符合条件的纯延时。
 * @param milliseconds 原等待时长，单位为毫秒，可为 INFINITE。
 */
static VOID WINAPI hook_kernelbase_sleep(DWORD milliseconds)
{
    sleep_delay((__typeof__(&Sleep))kernelbase_exports[TIME_SLEEP].function->target, milliseconds);
}

/**
 * @brief kernelbase 入口，转交真实 SleepEx，并缩短符合条件的非可警告纯延时。
 * @param milliseconds 原等待时长，单位为毫秒，可为 INFINITE。
 * @param alertable 是否允许可警告等待和 APC 通知。
 * @return 原 SleepEx 的完成或中断结果。
 */
static DWORD WINAPI hook_kernelbase_sleep_ex(DWORD milliseconds, BOOL alertable)
{
    return sleep_ex_delay((__typeof__(&SleepEx))kernelbase_exports[TIME_SLEEP_EX].function->target, milliseconds, alertable);
}

/**
 * @brief kernelbase 入口，从统一运行时间视图读取低 32 位计数。
 * @return 运行时间的低 32 位，单位为毫秒。
 */
static DWORD WINAPI hook_kernelbase_get_tick_count(void)
{
    trace_log("GetTickCount 时间改写");
    return (DWORD)(runtime_time_uptime() / TIME_UNITS_PER_MS);
}

/**
 * @brief kernelbase 入口，从统一运行时间视图读取完整计数。
 * @return 64 位运行时间，单位为毫秒。
 */
static ULONGLONG WINAPI hook_kernelbase_get_tick_count64(void)
{
    trace_log("GetTickCount64 时间改写");
    return (ULONGLONG)(runtime_time_uptime() / TIME_UNITS_PER_MS);
}

/**
 * @brief kernelbase 入口，将运行时统一墙钟写为 FILETIME。
 * @param[out] file_time 接收 UTC 墙钟，自 1601-01-01 起以 100 纳秒计。
 */
static VOID WINAPI hook_kernelbase_get_system_time_as_file_time(LPFILETIME file_time)
{
    uint64_t value = runtime_time_wall();
    memcpy(file_time, &value, sizeof(value));
    trace_log("GetSystemTimeAsFileTime 时间改写：time=%llu", (unsigned long long)value);
}

/**
 * @brief kernelbase 入口，通过精确时间 API 的原型交付统一墙钟。
 * @param[out] file_time 接收 UTC 墙钟，自 1601-01-01 起以 100 纳秒计。
 */
static VOID WINAPI hook_kernelbase_get_system_time_precise_as_file_time(LPFILETIME file_time)
{
    uint64_t value = runtime_time_wall();
    memcpy(file_time, &value, sizeof(value));
    trace_log("GetSystemTimePreciseAsFileTime 时间改写：time=%llu", (unsigned long long)value);
}

/**
 * @brief kernelbase 入口，输出运行时墙钟对应的 UTC 日历。
 * @param[out] system_time 接收 UTC 日历字段。
 */
static VOID WINAPI hook_kernelbase_get_system_time(LPSYSTEMTIME system_time)
{
    time_write_calendar(system_time, false);
}

/**
 * @brief kernelbase 入口，按当前系统时区输出运行时墙钟。
 * @param[out] system_time 接收本地日历字段。
 */
static VOID WINAPI hook_kernelbase_get_local_time(LPSYSTEMTIME system_time)
{
    time_write_calendar(system_time, true);
}

/**
 * @brief kernel32 入口，为多媒体计时入口提供统一运行时间。
 * @return 运行时间的低 32 位，单位为毫秒。
 */
static DWORD WINAPI hook_kernel32_time_get_time(void)
{
    trace_log("timeGetTime 时间改写");
    return (DWORD)(runtime_time_uptime() / TIME_UNITS_PER_MS);
}

/**
 * @brief winmm 入口，为多媒体计时入口提供统一运行时间。
 * @return 运行时间的低 32 位，单位为毫秒。
 */
static DWORD WINAPI hook_winmm_time_get_time(void)
{
    trace_log("timeGetTime 时间改写");
    return (DWORD)(runtime_time_uptime() / TIME_UNITS_PER_MS);
}

/**
 * @brief kernel32 入口，原查询成功后改用运行时计数。
 * @param[out] counter 接收高精度计数，原查询成功后替换为运行时计数。
 * @return 原 QueryPerformanceCounter 的 BOOL 结果。
 */
static BOOL WINAPI hook_kernel32_query_performance_counter(LARGE_INTEGER *counter)
{
    BOOL result = ((BOOL(WINAPI *)(LARGE_INTEGER * counter)) kernel32_exports[TIME_QUERY_PERFORMANCE_COUNTER].function->target)(counter);
    if (result) {
        counter->QuadPart = (LONGLONG)runtime_time_qpc();
        trace_log("QueryPerformanceCounter 时间改写：counter=%lld", counter->QuadPart);
    }
    return result;
}

/**
 * @brief ntdll 入口，原 RTL 查询成功后改用运行时计数。
 * @param[out] counter 接收高精度计数，原查询成功后替换为运行时计数。
 * @return 原 RtlQueryPerformanceCounter 的 BOOL 结果。
 */
static BOOL NTAPI hook_ntdll_rtl_query_performance_counter(LARGE_INTEGER *counter)
{
    BOOL result = ((BOOL(NTAPI *)(LARGE_INTEGER * counter)) ntdll_exports[TIME_RTL_QUERY_PERFORMANCE_COUNTER].function->target)(counter);
    if (result) {
        counter->QuadPart = (LONGLONG)runtime_time_qpc();
        trace_log("RtlQueryPerformanceCounter 时间改写：counter=%lld", counter->QuadPart);
    }
    return result;
}

/**
 * @brief 将运行时 FILETIME 的墙钟基准转换为 Unix 纪元。
 * @return 自 1970-01-01 UTC 起的整秒数。
 */
static uint64_t unix_time_seconds(void)
{
    return (runtime_time_wall() - 116444736000000000ULL) / TIME_UNITS_PER_SECOND;
}

/**
 * @brief ucrtbase 入口，原 CRT 调用成功后提供32 位的运行时纪元时间。
 * @param[out] out 可选，接收自 Unix 纪元起的秒数。
 * @return 运行时纪元秒数，原 CRT 失败时保留 -1。
 */
static __time32_t __cdecl hook_ucrtbase_time32(__time32_t *out)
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

/**
 * @brief ucrtbase 入口，原 CRT 调用成功后提供64 位的运行时纪元时间。
 * @param[out] out 可选，接收自 Unix 纪元起的秒数。
 * @return 运行时纪元秒数，原 CRT 失败时保留 -1。
 */
static __time64_t __cdecl hook_ucrtbase_time64(__time64_t *out)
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

/**
 * @brief ucrtbase 入口，原 CRT 调用成功后叠加运行时时钟偏移。
 * @return 补入运行时偏移后的 CRT tick，原 CRT 失败时保留 -1。
 */
static clock_t __cdecl hook_ucrtbase_clock(void)
{
    clock_t result = ((clock_t(__cdecl *)(void))ucrtbase_exports[TIME_CRT_CLOCK].function->target)();
    if (result != (clock_t)-1) {
        result = (clock_t)((uint64_t)result + runtime_time_clock_offset());
        trace_log("clock 时间改写");
    }
    return result;
}

/**
 * @brief msvcrt 入口，原 CRT 调用成功后提供32 位的运行时纪元时间。
 * @param[out] out 可选，接收自 Unix 纪元起的秒数。
 * @return 运行时纪元秒数，原 CRT 失败时保留 -1。
 */
static __time32_t __cdecl hook_msvcrt_time32(__time32_t *out)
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

/**
 * @brief msvcrt 入口，原 CRT 调用成功后提供64 位的运行时纪元时间。
 * @param[out] out 可选，接收自 Unix 纪元起的秒数。
 * @return 运行时纪元秒数，原 CRT 失败时保留 -1。
 */
static __time64_t __cdecl hook_msvcrt_time64(__time64_t *out)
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

/**
 * @brief msvcrt 入口，原 CRT 调用成功后叠加运行时时钟偏移。
 * @return 补入运行时偏移后的 CRT tick，原 CRT 失败时保留 -1。
 */
static clock_t __cdecl hook_msvcrt_clock(void)
{
    clock_t result = ((clock_t(__cdecl *)(void))msvcrt_exports[TIME_CRT_CLOCK].function->target)();
    if (result != (clock_t)-1) {
        result = (clock_t)((uint64_t)result + runtime_time_clock_offset());
        trace_log("clock 时间改写");
    }
    return result;
}

/**
 * @brief kernelbase 入口，原 CRT 调用成功后提供64 位的运行时纪元时间。
 * @param[out] out 可选，接收自 Unix 纪元起的秒数。
 * @return 运行时纪元秒数，原 CRT 失败时保留 -1。
 */
static __time64_t __cdecl hook_kernelbase_time64(__time64_t *out)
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

/**
 * @brief kernelbase 入口，原 CRT 调用成功后提供本构建 time_t 宽度的运行时纪元时间。
 * @param[out] out 可选，接收自 Unix 纪元起的秒数。
 * @return 运行时纪元秒数，原 CRT 失败时保留 -1。
 */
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
