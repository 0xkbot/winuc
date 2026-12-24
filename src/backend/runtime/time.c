#include "runtime.h"
#include <stdatomic.h>
#if defined(WINUC_WOW64_NATIVE)
#include "backend/runtime/wow64/native.h"
#include "backend/runtime/wow64/handler/policy.h"
#define runtime_time_elapsed wow64_native_time_elapsed
#define runtime_time_advance wow64_native_time_advance
#define runtime_time_wall wow64_native_time_wall
#define runtime_time_qpc wow64_native_time_qpc
#else
#include "backend/runtime/handler/hardware/hardware.h"
#endif

/* time_init 取得真实基准；offset/floor 由两种 ABI 的查询及延时完成点共同访问。 */
typedef struct time_state {
    uint64_t qpc_base;      /* 真实 QPC 起点；elapsed 和 QPC 输出据此换算。 */
    uint64_t qpc_frequency; /* QueryPerformanceFrequency 的真实频率，不因缩短延时改写。 */
    uint64_t wall_base;     /* 初始 FILETIME，单位 100ns；墙钟视图加共享经过时间。 */
    uint64_t uptime_base;   /* 初始启动经过时间，单位 100ns；uptime、TSC 及共享页消费。 */
    _Alignas(8) _Atomic(uint64_t) offset; /* runtime_time_advance 在缩短延时正常完成后 CAS 补足的 100ns 偏移。 */
    _Alignas(8) _Atomic(uint64_t) floor; /* 全部视图以 CAS 推进的经过时间下限（100ns），并发查询不能将它写小。 */
} time_state_t;

#if defined(WINUC_WOW64_NATIVE)
extern time_state_t g_time_state;
#elif defined(_WIN64)
static time_state_t g_time_state = {0};
#else
time_state_t g_time_state = {0};
#endif

#if !defined(WINUC_WOW64_NATIVE)
enum {
    KUSER_TICK_MULTIPLIER = 0x4, KUSER_INTERRUPT_TIME = 0x8,
    KUSER_SYSTEM_TIME = 0x14, KUSER_PROCESSOR_FEATURES = 0x274,
    KUSER_PHYSICAL_PAGES = 0x2e8, KUSER_TICK_COUNT = 0x320,
    KUSER_ACTIVE_PROCESSORS = 0x3c0, KSYSTEM_TIME_SIZE = 12,
};

static uint64_t ksystem_time(uint64_t offset)
{
    const volatile ULONG * fields = (const volatile ULONG *)(uintptr_t)(TIME_SHARED_PAGE + offset);
    ULONG low = 0, high = 0, last = 0;
    do { high = fields[1]; low = fields[0]; last = fields[2]; } while (high != last);
    return ((uint64_t)high << 32) | low;
}
#endif

static inline uint64_t ticks_to_units(uint64_t ticks)
{
    return ticks / g_time_state.qpc_frequency * TIME_UNITS_PER_SECOND
        + ticks % g_time_state.qpc_frequency * TIME_UNITS_PER_SECOND / g_time_state.qpc_frequency;
}
static inline uint64_t units_to_ticks(uint64_t units)
{
    return units / TIME_UNITS_PER_SECOND * g_time_state.qpc_frequency
        + units % TIME_UNITS_PER_SECOND * g_time_state.qpc_frequency / TIME_UNITS_PER_SECOND;
}
static inline uint64_t raw_elapsed(void)
{
    LARGE_INTEGER counter = {0};
#if defined(WINUC_WOW64_NATIVE)
    if (!wow64_rtl_query_performance_counter(&counter))
        wow64_native_failure("runtime_failure operation=RtlQueryPerformanceCounter returned FALSE");
#else
    if (!QueryPerformanceCounter(&counter))
        common_failure_fatal("runtime_failure operation=QueryPerformanceCounter error=%u", (unsigned)GetLastError());
#endif
    return ticks_to_units((uint64_t)counter.QuadPart - g_time_state.qpc_base);
}
static inline uint64_t view_from_raw(uint64_t raw)
{
    uint64_t view = raw + atomic_load(&g_time_state.offset);
    uint64_t floor = atomic_load(&g_time_state.floor);
    while (floor < view && !atomic_compare_exchange_weak(&g_time_state.floor, &floor, view)) {}
    return floor > view ? floor : view;
}

#if !defined(WINUC_WOW64_NATIVE)
void time_init(void)
{
    LARGE_INTEGER counter = {0}, frequency = {0};
    FILETIME wall = {0};
    if (!QueryPerformanceFrequency(&frequency))
        common_failure_fatal("runtime_failure operation=QueryPerformanceFrequency error=%u", (unsigned)GetLastError());
    if (!QueryPerformanceCounter(&counter))
        common_failure_fatal("runtime_failure operation=QueryPerformanceCounter(init) error=%u", (unsigned)GetLastError());
    GetSystemTimeAsFileTime(&wall);
    g_time_state.qpc_base = (uint64_t)counter.QuadPart;
    g_time_state.qpc_frequency = (uint64_t)frequency.QuadPart;
    memcpy(&g_time_state.wall_base, &wall, sizeof(wall));
    g_time_state.uptime_base = ksystem_time(KUSER_INTERRUPT_TIME);
}
#endif

uint64_t runtime_time_elapsed(void) { return view_from_raw(raw_elapsed()); }
void runtime_time_advance(uint64_t target)
{
    uint64_t offset = atomic_load(&g_time_state.offset);
    while (true) {
        uint64_t raw = raw_elapsed();
        uint64_t current = raw + offset;
        uint64_t floor = atomic_load(&g_time_state.floor);
        if (floor > current) current = floor;
        if (current >= target) break;
        uint64_t next = target - raw;
        if (atomic_compare_exchange_weak(&g_time_state.offset, &offset, next)) break;
    }
    runtime_time_elapsed();
}
uint64_t runtime_time_wall(void) { return g_time_state.wall_base + runtime_time_elapsed(); }
uint64_t runtime_time_qpc(void) { return g_time_state.qpc_base + units_to_ticks(runtime_time_elapsed()); }

#if !defined(WINUC_WOW64_NATIVE)
uint64_t runtime_time_uptime(void) { return g_time_state.uptime_base + runtime_time_elapsed(); }
uint64_t runtime_time_clock_offset(void)
{
    uint64_t raw = raw_elapsed();
    return (view_from_raw(raw) - raw) / TIME_UNITS_PER_MS;
}
uint64_t time_tsc(void) { return runtime_time_uptime() * g_hardware_profile.cpu_mhz / 10; }

uint64_t time_shared_read(uint64_t offset, unsigned size)
{
    uint64_t result = 0;
    memcpy(&result, (const void *)(uintptr_t)(TIME_SHARED_PAGE + offset), size);
    uint64_t elapsed = runtime_time_elapsed();
    uint64_t uptime = g_time_state.uptime_base + elapsed;
    uint64_t wall = g_time_state.wall_base + elapsed;
    ULONG multiplier = 0;
    memcpy(&multiplier, (const void *)(uintptr_t)(TIME_SHARED_PAGE + KUSER_TICK_MULTIPLIER), sizeof(multiplier));
    uint64_t tick = ((uptime / TIME_UNITS_PER_MS) << 24) / multiplier;
    const unsigned fields[] = {KUSER_INTERRUPT_TIME, KUSER_SYSTEM_TIME, KUSER_TICK_COUNT,
        KUSER_PHYSICAL_PAGES, KUSER_ACTIVE_PROCESSORS};
    const unsigned widths[] = {KSYSTEM_TIME_SIZE, KSYSTEM_TIME_SIZE, KSYSTEM_TIME_SIZE, 4, 4};
    const uint64_t values[] = {uptime, wall, tick, g_hardware_profile.memory_bytes / 4096,
        g_hardware_profile.performance_cores * g_hardware_profile.performance_threads
            + g_hardware_profile.efficiency_cores * g_hardware_profile.efficiency_threads};
    for (unsigned i = 0; i < size; ++i) {
        uint64_t at = offset + i;
        BYTE value = ((BYTE *)&result)[i];
        for (unsigned j = 0; j < sizeof(fields) / sizeof(fields[0]); ++j)
            if (at >= fields[j] && at - fields[j] < widths[j]) {
                unsigned byte = (unsigned)(at - fields[j]);
                if (byte >= 8) byte -= 4;
                value = (BYTE)(values[j] >> (byte * 8));
            }
        if (at >= KUSER_PROCESSOR_FEATURES && at - KUSER_PROCESSOR_FEATURES < 64)
            value = (BYTE)hardware_processor_feature((DWORD)(at - KUSER_PROCESSOR_FEATURES));
        ((BYTE *)&result)[i] = value;
    }
    return result;
}
#endif
