/* Include after time_counter_local, the current machine mode's real QPC read.
 * The algorithms and authoritative state are shared by both compilations. */
#include "time_int.h"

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

static inline uint64_t uptime_view(void)
{
    return g_time_state.uptime_base + view_elapsed();
}

static inline uint64_t wall_view(void)
{
    return g_time_state.wall_base + view_elapsed();
}

static inline uint64_t qpc_view(void)
{
    return g_time_state.qpc_base + units_to_ticks(view_elapsed());
}
