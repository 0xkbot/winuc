/* Native AMD64 half of time: local system calls, the same process-wide view. */
#include "h_time.h"
#include "backend/runtime/context_native.h"

#define TIME_UNITS_PER_SECOND UINT64_C(10000000)

uint64_t time_counter64(void)
{
    common_native_errors_t saved;
    common_native_errors_save(&saved);
    typedef BOOL (NTAPI *counter_t)(LARGE_INTEGER *);
    LARGE_INTEGER counter = {0};
    const runtime_native_config_t *config = context_native_configuration();
    ((counter_t)(uintptr_t)config->query_performance_counter)(&counter);
    common_native_errors_restore(&saved);
    return (uint64_t)counter.QuadPart;
}

static uint64_t time_counter_local(void)
{
    return time_counter64();
}

#include "time_view_int.h"

uint64_t time_elapsed64(void) { return view_elapsed(); }
uint64_t time_wall64(void) { return wall_view(); }
uint64_t time_qpc64(void) { return qpc_view(); }

void time_delay_completed64(int64_t requested, uint64_t start, int32_t status)
{
    if (status == 0)
        advance_to(start + (uint64_t)-requested);
}
