#ifndef UC_WIN_TIME_INT_H
#define UC_WIN_TIME_INT_H
#include <stdint.h>
#include <stdatomic.h>

/* time_init writes the baselines once. Both machine modes update the same
 * aligned atomic view; storage belongs to time for the process lifetime. */
typedef struct time_state {
    uint64_t qpc_base, qpc_frequency, wall_base, uptime_base;
    _Alignas(8) _Atomic(uint64_t) offset;
    _Alignas(8) _Atomic(uint64_t) floor;
} time_state_t;
extern time_state_t g_time_state;
#endif
