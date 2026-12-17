/* time：时间视图、TSC、KUSER_SHARED_DATA 读取与同原型时间 HOOK。契约见 docs/handlers.md#时间视图与纯延时。 */
#include "h_time.h"
#include "time_int.h"
#if defined(UC_WIN_NATIVE64)
#include "backend/runtime/context/context_native.h"
#endif
#include "backend/handlers/hardware/hardware.h"
#include "backend/trace/trace.h"
#include "backend/dispatch/call.h"
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunused-function"
#include "backend/runtime/runtime.h"
#pragma clang diagnostic pop
#include "backend/common/common_abi_int.h"

enum {
    TIME_UNITS_PER_SECOND = 10000000, /* 100ns 单位 */
    TIME_UNITS_PER_MS = 10000,
    TIME_DELAY_MS = 50,               /* 纯延时缩短后的实际时长与改写门槛 */
};
#define TIME_UNIX_EPOCH 116444736000000000ull /* 1601-01-01 至 1970-01-01 的 100ns 数 */
#define TIME_NT_INFINITE INT64_MIN            /* NtDelayExecution 的无限等待（kernelbase 对 INFINITE 传入的值） */
#define TIME_STATUS_SUCCESS ((NTSTATUS)0x00000000L)

typedef NTSTATUS(NTAPI *nt_delay_t)(BOOLEAN, PLARGE_INTEGER);

#if !defined(UC_WIN_NATIVE64)
time_state_t g_time_state;

/* KUSER_SHARED_DATA 字段偏移（docs/handlers.md#时间与共享页）。 */
enum {
    KUSER_TICK_MULTIPLIER = 0x4,
    KUSER_INTERRUPT_TIME = 0x8,
    KUSER_SYSTEM_TIME = 0x14,
    KUSER_PROCESSOR_FEATURES = 0x274,
    KUSER_PHYSICAL_PAGES = 0x2E8,
    KUSER_TICK_COUNT = 0x320,
    KUSER_ACTIVE_PROCESSORS = 0x3C0,
    KSYSTEM_TIME_SIZE = 12,
};

static const volatile BYTE *const kuser = (const volatile BYTE *)(uintptr_t)TIME_SHARED_PAGE;

/* KSYSTEM_TIME 的一致读取：High1Time 与 High2Time 相同时 LowPart 属于同一值。 */
static uint64_t ksystem_time(size_t offset)
{
    const volatile ULONG *p = (const volatile ULONG *)(kuser + offset);
    ULONG high = 0, low = 0;
    do {
        high = p[1];
        low = p[0];
    } while (high != p[2]);
    return ((uint64_t)high << 32) | low;
}

void time_init(void)
{
    common_errors_t saved = common_errors_save();
    LARGE_INTEGER frequency = {0}, counter = {0};
    QueryPerformanceFrequency(&frequency);
    QueryPerformanceCounter(&counter);
    g_time_state.qpc_frequency = (uint64_t)frequency.QuadPart;
    g_time_state.qpc_base = (uint64_t)counter.QuadPart;
    FILETIME wall;
    ZeroMemory(&wall, sizeof(wall));
    GetSystemTimePreciseAsFileTime(&wall);
    g_time_state.wall_base = ((uint64_t)wall.dwHighDateTime << 32) | wall.dwLowDateTime;
    g_time_state.uptime_base = ksystem_time(KUSER_INTERRUPT_TIME);
    common_errors_restore(saved);
}

#endif

/* ---------------------------------------------------------------- 时间视图 */

uint64_t time_counter(void)
{
    common_errors_t saved = common_errors_save();
    LARGE_INTEGER counter = {0};
#if defined(UC_WIN_NATIVE64)
    typedef BOOL (NTAPI *counter_t)(LARGE_INTEGER *);
    const runtime_native_config_t *config = context_native_configuration();
    ((counter_t)(uintptr_t)config->query_performance_counter)(&counter);
#else
    QueryPerformanceCounter(&counter);
#endif
    common_errors_restore(saved);
    return (uint64_t)counter.QuadPart;
}

static uint64_t time_counter_local(void) { return time_counter(); }

static inline uint64_t ticks_to_units(uint64_t ticks)
{
    uint64_t frequency = g_time_state.qpc_frequency;
    return ticks / frequency * TIME_UNITS_PER_SECOND +
        ticks % frequency * TIME_UNITS_PER_SECOND / frequency;
}

static inline uint64_t units_to_ticks(uint64_t units)
{
    uint64_t frequency = g_time_state.qpc_frequency;
    return units / TIME_UNITS_PER_SECOND * frequency +
        units % TIME_UNITS_PER_SECOND * frequency / TIME_UNITS_PER_SECOND;
}

static inline uint64_t raw_elapsed(void)
{
    return ticks_to_units(time_counter_local() - g_time_state.qpc_base);
}

static inline uint64_t view_from_raw(uint64_t raw)
{
    uint64_t view = raw + atomic_load_explicit(&g_time_state.offset, memory_order_acquire);
    uint64_t floor = atomic_load_explicit(&g_time_state.floor, memory_order_acquire);
    while (view > floor)
        if (atomic_compare_exchange_weak_explicit(&g_time_state.floor, &floor, view,
                memory_order_acq_rel, memory_order_acquire))
            return view;
    return floor;
}

static inline uint64_t view_elapsed(void)
{
    return view_from_raw(raw_elapsed());
}

static inline void advance_to(uint64_t target)
{
    uint64_t offset = atomic_load_explicit(&g_time_state.offset, memory_order_acquire);
    for (;;) {
        uint64_t current = raw_elapsed() + offset;
        if (current >= target)
            return;
        if (atomic_compare_exchange_weak_explicit(&g_time_state.offset, &offset,
                offset + target - current, memory_order_acq_rel, memory_order_acquire))
            return;
    }
}

static inline uint64_t wall_view(void)
{
    return g_time_state.wall_base + view_elapsed();
}

static inline uint64_t qpc_view(void)
{
    return g_time_state.qpc_base + units_to_ticks(view_elapsed());
}

#if !defined(UC_WIN_NATIVE64)
static inline uint64_t uptime_view(void)
{
    return g_time_state.uptime_base + view_elapsed();
}

uint64_t time_tsc(void)
{
    return uptime_view() * (g_hardware_profile.cpu_mhz / 10);
}

/* ---------------------------------------------------------------- KUSER_SHARED_DATA */

typedef struct shared_field {
    size_t offset, size;
    BYTE bytes[KSYSTEM_TIME_SIZE];
} shared_field_t;

static shared_field_t ksystem_field(size_t offset, uint64_t value)
{
    shared_field_t f = {offset, KSYSTEM_TIME_SIZE, {0}};
    ULONG parts[3] = {(ULONG)value, (ULONG)(value >> 32), (ULONG)(value >> 32)};
    memcpy(f.bytes, parts, sizeof(parts));
    return f;
}

static shared_field_t ulong_field(size_t offset, ULONG value)
{
    shared_field_t f = {offset, sizeof(ULONG), {0}};
    memcpy(f.bytes, &value, sizeof(value));
    return f;
}

uint64_t time_shared_read(uint64_t offset, unsigned size)
{
    BYTE bytes[8] = {0};
    for (unsigned i = 0; i < size; i++)
        bytes[i] = kuser[offset + i];
    uint64_t elapsed = view_elapsed();
    uint64_t uptime = g_time_state.uptime_base + elapsed;
    ULONG multiplier = *(const volatile ULONG *)(kuser + KUSER_TICK_MULTIPLIER);
    uint64_t ms = uptime / TIME_UNITS_PER_MS;
    const shared_field_t fields[] = {
        ksystem_field(KUSER_INTERRUPT_TIME, uptime),
        ksystem_field(KUSER_SYSTEM_TIME, g_time_state.wall_base + elapsed),
        ksystem_field(KUSER_TICK_COUNT, (ms << 24) / multiplier),
        ulong_field(KUSER_PHYSICAL_PAGES, (ULONG)(g_hardware_profile.memory_bytes / 4096)),
        ulong_field(KUSER_ACTIVE_PROCESSORS, hardware_logical_processors()),
    };
    for (size_t k = 0; k < sizeof(fields) / sizeof(fields[0]); k++)
        for (unsigned i = 0; i < size; i++)
            if (offset + i >= fields[k].offset && offset + i < fields[k].offset + fields[k].size)
                bytes[i] = fields[k].bytes[offset + i - fields[k].offset];
    for (unsigned i = 0; i < size; i++)
        if (offset + i >= KUSER_PROCESSOR_FEATURES && offset + i < KUSER_PROCESSOR_FEATURES + 64)
            bytes[i] = (BYTE)hardware_processor_feature((DWORD)(offset + i - KUSER_PROCESSOR_FEATURES));
    uint64_t value = 0;
    memcpy(&value, bytes, sizeof(value));
    return value;
}

/* ---------------------------------------------------------------- 纯延时 HOOK */

typedef VOID(WINAPI *sleep_t)(DWORD);
typedef DWORD(WINAPI *sleep_ex_t)(DWORD, BOOL);

static bool shortened(DWORD milliseconds)
{
    return milliseconds != INFINITE && milliseconds > TIME_DELAY_MS;
}

VOID time_sleep(const api_binding_t *b, DWORD milliseconds)
{
    if (!shortened(milliseconds)) {
        API_ORIGINAL(b, sleep_t)(milliseconds);
        return;
    }
    uint64_t start = view_elapsed();
    API_ORIGINAL(b, sleep_t)(TIME_DELAY_MS);
    advance_to(start + (uint64_t)milliseconds * TIME_UNITS_PER_MS);
    trace_log("%s 延时改写：%lums 改为 %ums", api_binding_name(b), (unsigned long)milliseconds, (unsigned)TIME_DELAY_MS);
}

DWORD time_sleep_ex(const api_binding_t *b, DWORD milliseconds, BOOL alertable)
{
    if (alertable || !shortened(milliseconds))
        return API_ORIGINAL(b, sleep_ex_t)(milliseconds, alertable);
    uint64_t start = view_elapsed();
    DWORD result = API_ORIGINAL(b, sleep_ex_t)(TIME_DELAY_MS, FALSE);
    if (result == 0)
        advance_to(start + (uint64_t)milliseconds * TIME_UNITS_PER_MS);
    call_log_result("%s 延时改写：%lums 改为 %ums，返回=%lu", api_binding_name(b), (unsigned long)milliseconds,
                     (unsigned)TIME_DELAY_MS, (unsigned long)result);
    return result;
}

#endif

NTSTATUS time_nt_delay_execution(const api_binding_t *b, BOOLEAN alertable, PLARGE_INTEGER interval)
{
    LARGE_INTEGER requested;
    requested.QuadPart = 0;
    /* 只缩短非可警告、大于 50ms 的相对延时；未观察到原 interval 时按原形参调用（Windows 处理该指针）。 */
    if (alertable || !common_observe_read_guest(&requested, (gaddr_t)(uintptr_t)interval, sizeof(requested)) ||
        requested.QuadPart == TIME_NT_INFINITE ||
        requested.QuadPart >= -(LONGLONG)TIME_DELAY_MS * TIME_UNITS_PER_MS)
        return API_ORIGINAL(b, nt_delay_t)(alertable, interval);
    LARGE_INTEGER local;
    local.QuadPart = -(LONGLONG)TIME_DELAY_MS * TIME_UNITS_PER_MS;
    uint64_t start = view_elapsed();
    NTSTATUS status = API_ORIGINAL(b, nt_delay_t)(FALSE, &local);
    if (status == TIME_STATUS_SUCCESS)
        advance_to(start + (uint64_t)(-requested.QuadPart));
    call_log_result("%s 延时改写：%lld 改为 %lld，返回=0x%x", api_binding_name(b), (long long)requested.QuadPart,
                     (long long)local.QuadPart, (unsigned)status);
    return status;
}

/* ---------------------------------------------------------------- 时间查询 HOOK */

typedef BOOL(WINAPI *query_performance_counter_t)(LARGE_INTEGER *);
typedef NTSTATUS(NTAPI *nt_query_system_time_t)(PLARGE_INTEGER);
typedef NTSTATUS(NTAPI *nt_query_performance_counter_t)(PLARGE_INTEGER, PLARGE_INTEGER);
typedef __time32_t(__cdecl *crt_time32_t)(__time32_t *);
typedef __time64_t(__cdecl *crt_time64_t)(__time64_t *);
typedef clock_t(__cdecl *crt_clock_t)(void);

#if !defined(UC_WIN_NATIVE64)
DWORD time_get_tick_count(const api_binding_t *b)
{
    DWORD result = (DWORD)(uptime_view() / TIME_UNITS_PER_MS);
    call_log_result("%s 时间改写：返回=%lu", api_binding_name(b), (unsigned long)result);
    return result;
}

ULONGLONG time_get_tick_count64(const api_binding_t *b)
{
    ULONGLONG result = uptime_view() / TIME_UNITS_PER_MS;
    call_log_result("%s 时间改写：返回=%llu", api_binding_name(b), (unsigned long long)result);
    return result;
}

/* 两种性能计数入口都返回32位结果，成功（非零）时改写输出。 */
#endif

BOOL time_query_performance_counter(const api_binding_t *b, LARGE_INTEGER *counter)
{
    BOOL result = API_ORIGINAL(b, query_performance_counter_t)(counter);
    if (!result)
        return result;
    counter->QuadPart = (LONGLONG)qpc_view();
    call_log_result("%s 时间改写：counter=%lld，返回=%d", api_binding_name(b), (long long)counter->QuadPart, (int)result);
    return result;
}

#if !defined(UC_WIN_NATIVE64)
VOID time_get_system_time_as_file_time(const api_binding_t *b, LPFILETIME file_time)
{
    uint64_t wall = wall_view();
    file_time->dwLowDateTime = (DWORD)wall;
    file_time->dwHighDateTime = (DWORD)(wall >> 32);
    trace_log("%s 时间改写：time=%llu", api_binding_name(b), (unsigned long long)wall);
}

static void log_system_time(const api_binding_t *b, const SYSTEMTIME *t)
{
    trace_log("%s 时间改写：time={wYear=%u, wMonth=%u, wDayOfWeek=%u, wDay=%u, wHour=%u, wMinute=%u, wSecond=%u, "
              "wMilliseconds=%u}",
              api_binding_name(b), (unsigned)t->wYear, (unsigned)t->wMonth, (unsigned)t->wDayOfWeek, (unsigned)t->wDay,
              (unsigned)t->wHour, (unsigned)t->wMinute, (unsigned)t->wSecond, (unsigned)t->wMilliseconds);
}

/* 墙钟视图转 UTC SYSTEMTIME；内部转换在自身边界保留两个当前错误值。 */
static SYSTEMTIME system_time_view(void)
{
    uint64_t wall = wall_view();
    FILETIME file;
    file.dwLowDateTime = (DWORD)wall;
    file.dwHighDateTime = (DWORD)(wall >> 32);
    SYSTEMTIME utc;
    ZeroMemory(&utc, sizeof(utc));
    common_errors_t saved = common_errors_save();
    FileTimeToSystemTime(&file, &utc);
    common_errors_restore(saved);
    return utc;
}

VOID time_get_system_time(const api_binding_t *b, LPSYSTEMTIME system_time)
{
    *system_time = system_time_view();
    log_system_time(b, system_time);
}

VOID time_get_local_time(const api_binding_t *b, LPSYSTEMTIME system_time)
{
    SYSTEMTIME utc = system_time_view();
    SYSTEMTIME local;
    ZeroMemory(&local, sizeof(local));
    common_errors_t saved = common_errors_save();
    SystemTimeToTzSpecificLocalTime(NULL, &utc, &local);
    common_errors_restore(saved);
    *system_time = local;
    log_system_time(b, system_time);
}

#endif

NTSTATUS time_nt_query_system_time(const api_binding_t *b, PLARGE_INTEGER system_time)
{
    NTSTATUS status = API_ORIGINAL(b, nt_query_system_time_t)(system_time);
    if (status != TIME_STATUS_SUCCESS)
        return status;
    system_time->QuadPart = (LONGLONG)wall_view();
    call_log_result("%s 时间改写：time=%lld，返回=0x%x", api_binding_name(b), (long long)system_time->QuadPart, (unsigned)status);
    return status;
}

NTSTATUS time_nt_query_performance_counter(const api_binding_t *b, PLARGE_INTEGER counter, PLARGE_INTEGER frequency)
{
    NTSTATUS status = API_ORIGINAL(b, nt_query_performance_counter_t)(counter, frequency);
    if (status != TIME_STATUS_SUCCESS)
        return status;
    counter->QuadPart = (LONGLONG)qpc_view();
    call_log_result("%s 时间改写：counter=%lld，返回=0x%x", api_binding_name(b), (long long)counter->QuadPart, (unsigned)status);
    return status;
}

#if !defined(UC_WIN_NATIVE64)
/* ---------------------------------------------------------------- CRT 时间 HOOK */

static int64_t unix_seconds_view(void)
{
    return (int64_t)((wall_view() - TIME_UNIX_EPOCH) / TIME_UNITS_PER_SECOND);
}

__time32_t time_crt_time32(const api_binding_t *b, __time32_t *out)
{
    __time32_t result = API_ORIGINAL(b, crt_time32_t)(out);
    if (result == -1)
        return result;
    result = (__time32_t)unix_seconds_view();
    if (out != NULL) /* 原接口语义：NULL 表示不写输出 */
        *out = result;
    call_log_result("%s 时间改写：返回=%ld", api_binding_name(b), (long)result);
    return result;
}

__time64_t time_crt_time64(const api_binding_t *b, __time64_t *out)
{
    __time64_t result = API_ORIGINAL(b, crt_time64_t)(out);
    if (result == -1)
        return result;
    result = (__time64_t)unix_seconds_view();
    if (out != NULL) /* 原接口语义：NULL 表示不写输出 */
        *out = result;
    call_log_result("%s 时间改写：返回=%lld", api_binding_name(b), (long long)result);
    return result;
}

clock_t time_crt_clock(const api_binding_t *b)
{
    clock_t result = API_ORIGINAL(b, crt_clock_t)();
    if (result == -1)
        return result;
    uint64_t raw = raw_elapsed();
    uint64_t lead = view_from_raw(raw) - raw; /* 超前量：视图减同一次读数的未偏移经过时间 */
    result += (clock_t)(lead / (TIME_UNITS_PER_SECOND / CLOCKS_PER_SEC));
    call_log_result("%s 时间改写：返回=%ld", api_binding_name(b), (long)result);
    return result;
}


#endif

/* NT原型入口与syscall参数封装共用上面的策略实现。 */
#if defined(UC_WIN_NATIVE64)
NTSTATUS NTAPI time_delay_entry(BOOLEAN alertable, PLARGE_INTEGER interval)
{
    return time_nt_delay_execution(&time_native_bindings[0].binding, alertable, interval);
}
NTSTATUS NTAPI time_system_time_entry(PLARGE_INTEGER time)
{
    return time_nt_query_system_time(&time_native_bindings[1].binding, time);
}
NTSTATUS NTAPI time_qpc_entry(PLARGE_INTEGER counter, PLARGE_INTEGER frequency)
{
    return time_nt_query_performance_counter(&time_native_bindings[2].binding, counter, frequency);
}
BOOL NTAPI time_rtl_qpc_entry(LARGE_INTEGER *counter)
{
    return time_query_performance_counter(&time_native_bindings[3].binding, counter);
}
NTSTATUS NTAPI time_delay_entry_syscall(SYSCALL_PARAMETERS)
{
    return time_delay_entry(SYSCALL_ARG(BOOLEAN, 0), SYSCALL_ARG(PLARGE_INTEGER, 1));
}
NTSTATUS NTAPI time_system_time_entry_syscall(SYSCALL_PARAMETERS)
{
    return time_system_time_entry(SYSCALL_ARG(PLARGE_INTEGER, 0));
}
NTSTATUS NTAPI time_qpc_entry_syscall(SYSCALL_PARAMETERS)
{
    return time_qpc_entry(SYSCALL_ARG(PLARGE_INTEGER, 0), SYSCALL_ARG(PLARGE_INTEGER, 1));
}
#elif !defined(_WIN64)
/* 共享指针和入口在注册时写入，静态存储只做零初始化。 */
#define TIME_NATIVE_EXPORTS(X) \
    X(0, "NtDelayExecution", time_delay_entry, time_delay_entry_syscall_abi64) \
    X(1, "NtQuerySystemTime", time_system_time_entry, time_system_time_entry_syscall_abi64) \
    X(2, "NtQueryPerformanceCounter", time_qpc_entry, time_qpc_entry_syscall_abi64) \
    X(3, "RtlQueryPerformanceCounter", time_rtl_qpc_entry, 0)
api_export_t time_native_bindings[4] = {0};
void time_register_native(void)
{
#define EXPORT_BINDING(index, symbol, entry, syscall_entry) \
    time_native_bindings[index].module = "ntdll.dll"; \
    time_native_bindings[index].binding.name = symbol; \
    time_native_bindings[index].binding.hook = (uintptr_t)entry##_abi64; \
    time_native_bindings[index].binding.syscall_hook = (uintptr_t)syscall_entry;
    TIME_NATIVE_EXPORTS(EXPORT_BINDING)
#undef EXPORT_BINDING
    api_register_exports(time_native_bindings, sizeof(time_native_bindings) / sizeof(time_native_bindings[0]), true);
}
#undef TIME_NATIVE_EXPORTS
#endif
