/* time：时间视图、TSC、KUSER_SHARED_DATA 读取与同原型时间 HOOK。契约见 docs/handlers/time.md。 */
#include "h_time.h"
#include "backend/handlers/hardware/hardware.h"
#include "backend/trace/trace.h"
#include "backend/dispatch/call.h"
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunused-function"
#include "backend/runtime/runtime.h"
#pragma clang diagnostic pop

enum {
    TIME_UNITS_PER_SECOND = 10000000, /* 100ns 单位 */
    TIME_UNITS_PER_MS = 10000,
    TIME_DELAY_MS = 50,               /* 纯延时缩短后的实际时长与改写门槛 */
};
#define TIME_UNIX_EPOCH 116444736000000000ull /* 1601-01-01 至 1970-01-01 的 100ns 数 */
#define TIME_NT_INFINITE INT64_MIN            /* NtDelayExecution 的无限等待（kernelbase 对 INFINITE 传入的值） */
#define TIME_STATUS_SUCCESS ((NTSTATUS)0x00000000L)

/* 基准组：time_init 写一次（后端初始化第 6 步，单线程），之后只读。 */
static LARGE_INTEGER time_qpc_base, time_qpc_frequency;
static uint64_t time_wall_base;   /* GetSystemTimePreciseAsFileTime，100ns */
static uint64_t time_uptime_base; /* KUSER_SHARED_DATA.InterruptTime，100ns */
/* 共享仅增虚拟偏移（100ns）：纯延时正常完成时以 CAS 补尚缺时长；视图计算读取。 */
static _Atomic uint64_t time_offset;
/* 已发布视图的单调下限（100ns）：每次视图计算以 CAS 推进；所有视图读者读写。 */
static _Atomic uint64_t time_floor;

/* KUSER_SHARED_DATA 字段偏移（docs/handlers/time.md#时间与共享页）。 */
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
    QueryPerformanceFrequency(&time_qpc_frequency);
    QueryPerformanceCounter(&time_qpc_base);
    FILETIME wall;
    ZeroMemory(&wall, sizeof(wall));
    GetSystemTimePreciseAsFileTime(&wall);
    time_wall_base = ((uint64_t)wall.dwHighDateTime << 32) | wall.dwLowDateTime;
    time_uptime_base = ksystem_time(KUSER_INTERRUPT_TIME);
    common_errors_restore(saved);
}

/* ---------------------------------------------------------------- 时间视图 */

static uint64_t ticks_to_units(uint64_t ticks)
{
    uint64_t f = (uint64_t)time_qpc_frequency.QuadPart;
    return ticks / f * TIME_UNITS_PER_SECOND + ticks % f * TIME_UNITS_PER_SECOND / f;
}

static uint64_t units_to_ticks(uint64_t units)
{
    uint64_t f = (uint64_t)time_qpc_frequency.QuadPart;
    return units / TIME_UNITS_PER_SECOND * f + units % TIME_UNITS_PER_SECOND * f / TIME_UNITS_PER_SECOND;
}

/* 真实经过时间（自 time_init，100ns），不含偏移。 */
static uint64_t raw_elapsed(void)
{
    common_errors_t saved = common_errors_save();
    LARGE_INTEGER now;
    now.QuadPart = 0;
    QueryPerformanceCounter(&now);
    common_errors_restore(saved);
    return ticks_to_units((uint64_t)(now.QuadPart - time_qpc_base.QuadPart));
}

/* 视图经过时间：max(raw + 偏移, 下限)，并把下限推进到返回值。 */
static uint64_t view_from_raw(uint64_t raw)
{
    uint64_t view = raw + atomic_load_explicit(&time_offset, memory_order_acquire);
    uint64_t floor = atomic_load_explicit(&time_floor, memory_order_acquire);
    while (view > floor)
        if (atomic_compare_exchange_weak_explicit(&time_floor, &floor, view, memory_order_acq_rel,
                                                  memory_order_acquire))
            return view;
    return floor;
}

static uint64_t view_elapsed(void)
{
    return view_from_raw(raw_elapsed());
}

/* 纯延时正常完成：视图低于 target 时把偏移增加差值；并发重叠的补时只补尚缺部分。 */
static void advance_to(uint64_t target)
{
    uint64_t offset = atomic_load_explicit(&time_offset, memory_order_acquire);
    for (;;) {
        uint64_t current = raw_elapsed() + offset;
        if (current >= target)
            return;
        if (atomic_compare_exchange_weak_explicit(&time_offset, &offset, offset + (target - current),
                                                  memory_order_acq_rel, memory_order_acquire))
            return;
    }
}

static uint64_t uptime_view(void)
{
    return time_uptime_base + view_elapsed();
}

static uint64_t wall_view(void)
{
    return time_wall_base + view_elapsed();
}

static uint64_t qpc_view(void)
{
    return (uint64_t)time_qpc_base.QuadPart + units_to_ticks(view_elapsed());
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
    uint64_t uptime = time_uptime_base + elapsed;
    ULONG multiplier = *(const volatile ULONG *)(kuser + KUSER_TICK_MULTIPLIER);
    uint64_t ms = uptime / TIME_UNITS_PER_MS;
    const shared_field_t fields[] = {
        ksystem_field(KUSER_INTERRUPT_TIME, uptime),
        ksystem_field(KUSER_SYSTEM_TIME, time_wall_base + elapsed),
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
typedef NTSTATUS(NTAPI *nt_delay_t)(BOOLEAN, PLARGE_INTEGER);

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
    trace_log("%s 延时改写：%lums 改为 %ums", b->name, (unsigned long)milliseconds, (unsigned)TIME_DELAY_MS);
}

DWORD time_sleep_ex(const api_binding_t *b, DWORD milliseconds, BOOL alertable)
{
    if (alertable || !shortened(milliseconds))
        return API_ORIGINAL(b, sleep_ex_t)(milliseconds, alertable);
    uint64_t start = view_elapsed();
    DWORD result = API_ORIGINAL(b, sleep_ex_t)(TIME_DELAY_MS, FALSE);
    if (result == 0)
        advance_to(start + (uint64_t)milliseconds * TIME_UNITS_PER_MS);
    call_log_result("%s 延时改写：%lums 改为 %ums，返回=%lu", b->name, (unsigned long)milliseconds,
                     (unsigned)TIME_DELAY_MS, (unsigned long)result);
    return result;
}

NTSTATUS time_nt_delay_execution(const api_binding_t *b, BOOLEAN alertable, PLARGE_INTEGER interval)
{
    LARGE_INTEGER requested;
    requested.QuadPart = 0;
    /* 只缩短非可警告、大于 50ms 的相对延时；未观察到原 interval 时按原形参调用（Windows 处理该指针）。 */
    if (alertable || !common_observe_read(&requested, interval, sizeof(requested)) ||
        requested.QuadPart == TIME_NT_INFINITE ||
        requested.QuadPart >= -(LONGLONG)TIME_DELAY_MS * TIME_UNITS_PER_MS)
        return API_ORIGINAL(b, nt_delay_t)(alertable, interval);
    LARGE_INTEGER local;
    local.QuadPart = -(LONGLONG)TIME_DELAY_MS * TIME_UNITS_PER_MS;
    uint64_t start = view_elapsed();
    NTSTATUS status = API_ORIGINAL(b, nt_delay_t)(FALSE, &local);
    if (status == TIME_STATUS_SUCCESS)
        advance_to(start + (uint64_t)(-requested.QuadPart));
    call_log_result("%s 延时改写：%lld 改为 %lld，返回=0x%x", b->name, (long long)requested.QuadPart,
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

DWORD time_get_tick_count(const api_binding_t *b)
{
    DWORD result = (DWORD)(uptime_view() / TIME_UNITS_PER_MS);
    call_log_result("%s 时间改写：返回=%lu", b->name, (unsigned long)result);
    return result;
}

ULONGLONG time_get_tick_count64(const api_binding_t *b)
{
    ULONGLONG result = uptime_view() / TIME_UNITS_PER_MS;
    call_log_result("%s 时间改写：返回=%llu", b->name, (unsigned long long)result);
    return result;
}

/* QueryPerformanceCounter 与 RtlQueryPerformanceCounter：原调用以真实原型取得 BOOL / BOOLEAN，成功（非零）时改写输出。 */
BOOL time_query_performance_counter(const api_binding_t *b, LARGE_INTEGER *counter)
{
    BOOL result = API_ORIGINAL(b, query_performance_counter_t)(counter);
    if (!result)
        return result;
    counter->QuadPart = (LONGLONG)qpc_view();
    call_log_result("%s 时间改写：counter=%lld，返回=%d", b->name, (long long)counter->QuadPart, (int)result);
    return result;
}

VOID time_get_system_time_as_file_time(const api_binding_t *b, LPFILETIME file_time)
{
    uint64_t wall = wall_view();
    file_time->dwLowDateTime = (DWORD)wall;
    file_time->dwHighDateTime = (DWORD)(wall >> 32);
    trace_log("%s 时间改写：time=%llu", b->name, (unsigned long long)wall);
}

static void log_system_time(const api_binding_t *b, const SYSTEMTIME *t)
{
    trace_log("%s 时间改写：time={wYear=%u, wMonth=%u, wDayOfWeek=%u, wDay=%u, wHour=%u, wMinute=%u, wSecond=%u, "
              "wMilliseconds=%u}",
              b->name, (unsigned)t->wYear, (unsigned)t->wMonth, (unsigned)t->wDayOfWeek, (unsigned)t->wDay,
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

NTSTATUS time_nt_query_system_time(const api_binding_t *b, PLARGE_INTEGER system_time)
{
    NTSTATUS status = API_ORIGINAL(b, nt_query_system_time_t)(system_time);
    if (status != TIME_STATUS_SUCCESS)
        return status;
    system_time->QuadPart = (LONGLONG)wall_view();
    call_log_result("%s 时间改写：time=%lld，返回=0x%x", b->name, (long long)system_time->QuadPart, (unsigned)status);
    return status;
}

NTSTATUS time_nt_query_performance_counter(const api_binding_t *b, PLARGE_INTEGER counter, PLARGE_INTEGER frequency)
{
    NTSTATUS status = API_ORIGINAL(b, nt_query_performance_counter_t)(counter, frequency);
    if (status != TIME_STATUS_SUCCESS)
        return status;
    counter->QuadPart = (LONGLONG)qpc_view();
    call_log_result("%s 时间改写：counter=%lld，返回=0x%x", b->name, (long long)counter->QuadPart, (unsigned)status);
    return status;
}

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
    call_log_result("%s 时间改写：返回=%ld", b->name, (long)result);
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
    call_log_result("%s 时间改写：返回=%lld", b->name, (long long)result);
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
    call_log_result("%s 时间改写：返回=%ld", b->name, (long)result);
    return result;
}
