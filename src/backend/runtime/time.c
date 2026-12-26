#include <stdatomic.h>
#include "backend/common/trace.h"
#include "backend/runtime/time.h"
#include "backend/runtime/wow64/common.h"
#if defined(WINUC_WOW64_NATIVE)
#include "backend/runtime/wow64/handler/policy.h"
#define RUNTIME_TIME_FN(name) wow64_amd64_time_##name
#else
#include "backend/runtime/handler/hardware/hardware.h"
#define RUNTIME_TIME_FN(name) runtime_time_##name
#endif

/* runtime_time_init 取得真实基准；offset/floor 由两种 ABI 的查询及延时完成点共同访问。 */
typedef struct time_state {
    uint64_t qpc_base;      /* 真实 QPC 起点；elapsed 和 QPC 输出据此换算。 */
    uint64_t qpc_frequency; /* QueryPerformanceFrequency 的真实频率，不因缩短延时改写。 */
    uint64_t wall_base;     /* 初始 FILETIME，单位 100ns；墙钟视图加共享经过时间。 */
    uint64_t uptime_base;   /* 初始启动经过时间，单位 100ns；uptime、TSC 及共享页消费。 */
    _Alignas(8) _Atomic(uint64_t) offset; /* runtime_time_advance 在缩短延时正常完成后 CAS 补足的 100ns 偏移。 */
    _Alignas(8) _Atomic(uint64_t) floor; /* 全部视图以 CAS 推进的经过时间下限（100ns），并发查询不能将它写小。 */
} time_state_t;

#if defined(WINUC_WOW64_NATIVE)
extern time_state_t runtime_time_state;
#elif defined(_WIN64)
static time_state_t runtime_time_state = {0};
#else
time_state_t runtime_time_state = {0};
#endif

#if !defined(WINUC_WOW64_NATIVE)
enum {
    KUSER_TICK_MULTIPLIER = 0x4, KUSER_INTERRUPT_TIME = 0x8,
    KUSER_SYSTEM_TIME = 0x14, KUSER_PROCESSOR_FEATURES = 0x274,
    KUSER_PHYSICAL_PAGES = 0x2e8, KUSER_TICK_COUNT = 0x320,
    KUSER_ACTIVE_PROCESSORS = 0x3c0, KSYSTEM_TIME_SIZE = 12,
};

/**
 * @brief 从真实 KUSER_SHARED_DATA 读取稳定的 KSYSTEM_TIME 高低位。
 * @param offset 字段相对于共享页首的字节偏移。
 * @return 按字段原单位组合的 64 位计数。
 */
static uint64_t ksystem_time(uint64_t offset)
{
    const volatile ULONG * fields = (const volatile ULONG *)(uintptr_t)(TIME_SHARED_PAGE + offset);
    ULONG low = 0, high = 0, last = 0;
    do { high = fields[1]; low = fields[0]; last = fields[2]; } while (high != last);
    return ((uint64_t)high << 32) | low;
}
#endif

/**
 * @brief 将真实 QPC 频率的时长换算为 100 ns 时间视图单位。
 * @param ticks 从起点起算的 QPC 计数差。
 * @return 换算后的 100 ns 数值。
 */
static inline uint64_t ticks_to_units(uint64_t ticks)
{
    return ticks / runtime_time_state.qpc_frequency * TIME_UNITS_PER_SECOND
        + ticks % runtime_time_state.qpc_frequency * TIME_UNITS_PER_SECOND / runtime_time_state.qpc_frequency;
}
/**
 * @brief 用真实 QPC 频率把共享时间视图时长换算为计数。
 * @param units 从时间基准起算的 100 ns 数值。
 * @return 对应的 QPC 计数差。
 */
static inline uint64_t units_to_ticks(uint64_t units)
{
    return units / TIME_UNITS_PER_SECOND * runtime_time_state.qpc_frequency
        + units % TIME_UNITS_PER_SECOND * runtime_time_state.qpc_frequency / TIME_UNITS_PER_SECOND;
}
/**
 * @brief 用本 ABI 的真实 QPC 入口采样，计算自时间基准以来的真实经过时间。
 * @return 未套用共享视图偏移的经过时间，单位为 100 ns。
 */
static inline uint64_t raw_elapsed(void)
{
    LARGE_INTEGER counter = {0};
#if defined(WINUC_WOW64_NATIVE)
    if (!wow64_amd64_rtl_query_performance_counter(&counter))
        wow64_amd64_failure("runtime_failure operation=RtlQueryPerformanceCounter returned FALSE");
#else
    if (!QueryPerformanceCounter(&counter))
        trace_failure_fatal("runtime_failure operation=QueryPerformanceCounter error=%u", (unsigned)GetLastError());
#endif
    return ticks_to_units((uint64_t)counter.QuadPart - runtime_time_state.qpc_base);
}
/**
 * @brief 叠加虚拟偏移并以原子操作推进共享时间的单调下限。
 * @param raw 本次真实 QPC 采样换算的经过时间，单位为 100 ns。
 * @return 本次共享时间视图的经过时间，单位为 100 ns。
 */
static inline uint64_t view_from_raw(uint64_t raw)
{
    uint64_t view = raw + atomic_load(&runtime_time_state.offset);
    uint64_t floor = atomic_load(&runtime_time_state.floor);
    while (floor < view && !atomic_compare_exchange_weak(&runtime_time_state.floor, &floor, view)) {}
    return floor > view ? floor : view;
}

#if !defined(WINUC_WOW64_NATIVE)

/** @brief 采集真实 QPC、FILETIME 和开机经过时间作为进程共用时间基准。 */
void runtime_time_init(void)
{
    LARGE_INTEGER counter = {0}, frequency = {0};
    FILETIME wall = {0};
    if (!QueryPerformanceFrequency(&frequency))
        trace_failure_fatal("runtime_failure operation=QueryPerformanceFrequency error=%u", (unsigned)GetLastError());
    if (!QueryPerformanceCounter(&counter))
        trace_failure_fatal("runtime_failure operation=QueryPerformanceCounter(init) error=%u", (unsigned)GetLastError());
    GetSystemTimeAsFileTime(&wall);
    runtime_time_state.qpc_base = (uint64_t)counter.QuadPart;
    runtime_time_state.qpc_frequency = (uint64_t)frequency.QuadPart;
    memcpy(&runtime_time_state.wall_base, &wall, sizeof(wall));
    runtime_time_state.uptime_base = ksystem_time(KUSER_INTERRUPT_TIME);
}
#endif

/**
 * @brief 以一次 QPC 采样推进并读取共享经过时间。
 * @return 进程时间基准后的共享经过时间，单位为 100 ns。
 */
uint64_t RUNTIME_TIME_FN(elapsed)(void) { return view_from_raw(raw_elapsed()); }

/**
 * @brief 只补足共享经过时间尚缺的时段，并发布新的时间下限。
 * @param target 原延时实际完成后应到达的共享经过时间，单位为 100 ns。
 */
void RUNTIME_TIME_FN(advance)(uint64_t target)
{
    uint64_t offset = atomic_load(&runtime_time_state.offset);
    while (true) {
        uint64_t raw = raw_elapsed();
        uint64_t current = raw + offset;
        uint64_t floor = atomic_load(&runtime_time_state.floor);
        if (floor > current) current = floor;
        if (current >= target) break;
        uint64_t next = target - raw;
        if (atomic_compare_exchange_weak(&runtime_time_state.offset, &offset, next)) break;
    }
    RUNTIME_TIME_FN(elapsed)();
}

/**
 * @brief 把虚拟经过时间加到进程初始 FILETIME。
 * @return FILETIME 单位的墙钟时间。
 */
uint64_t RUNTIME_TIME_FN(wall)(void) { return runtime_time_state.wall_base + RUNTIME_TIME_FN(elapsed)(); }

/**
 * @brief 把虚拟经过时间按真实频率换算为 QPC 计数。
 * @return 加上进程基准后的虚拟 QPC 计数。
 */
uint64_t RUNTIME_TIME_FN(qpc)(void) { return runtime_time_state.qpc_base + units_to_ticks(RUNTIME_TIME_FN(elapsed)()); }

#if !defined(WINUC_WOW64_NATIVE)

/**
 * @brief 把虚拟经过时间加到进程启动时采集的系统 uptime。
 * @return 虚拟开机经过时间，单位为 100 ns。
 */
uint64_t runtime_time_uptime(void) { return runtime_time_state.uptime_base + RUNTIME_TIME_FN(elapsed)(); }

/**
 * @brief 从同一次计时采样计算 CRT clock 应补的时间。
 * @return 共享时间相对真实时间超前的毫秒数。
 */
uint64_t runtime_time_clock_offset(void)
{
    uint64_t raw = raw_elapsed();
    return (view_from_raw(raw) - raw) / TIME_UNITS_PER_MS;
}

/**
 * @brief 按虚拟开机时间和硬件画像的处理器频率计算仿真 TSC。
 * @return 本次 RDTSC 或 RDTSCP 取得的计数。
 */
uint64_t runtime_time_tsc(void) { return runtime_time_uptime() * hardware_profile.cpu_mhz / 10; }

/**
 * @brief 读取真实共享页，并用一次采样得出的时间和硬件画像覆盖相交字段。
 * @param offset 相对共享页首的字节偏移。
 * @param size 读取的字节数，取 1、2、4 或 8，且不跨页。
 * @return 小端排列的标量。
 */
uint64_t runtime_time_shared_read(uint64_t offset, unsigned size)
{
    uint64_t result = 0;
    memcpy(&result, (const void *)(uintptr_t)(TIME_SHARED_PAGE + offset), size);
    uint64_t elapsed = RUNTIME_TIME_FN(elapsed)();
    uint64_t uptime = runtime_time_state.uptime_base + elapsed;
    uint64_t wall = runtime_time_state.wall_base + elapsed;
    ULONG multiplier = 0;
    memcpy(&multiplier, (const void *)(uintptr_t)(TIME_SHARED_PAGE + KUSER_TICK_MULTIPLIER), sizeof(multiplier));
    uint64_t tick = ((uptime / TIME_UNITS_PER_MS) << 24) / multiplier;
    const unsigned fields[] = {KUSER_INTERRUPT_TIME, KUSER_SYSTEM_TIME, KUSER_TICK_COUNT,
        KUSER_PHYSICAL_PAGES, KUSER_ACTIVE_PROCESSORS};
    const unsigned widths[] = {KSYSTEM_TIME_SIZE, KSYSTEM_TIME_SIZE, KSYSTEM_TIME_SIZE, 4, 4};
    const uint64_t values[] = {uptime, wall, tick, hardware_profile.memory_bytes / 4096,
        hardware_logical_processors()};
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
