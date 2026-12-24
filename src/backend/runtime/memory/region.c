#include "memory.h"
#include "backend/runtime/wow64/memory/region.h"
#include <stdatomic.h>
#include <string.h>

#if !defined(_WIN64)
#define REGION_LOW_OWNER
#endif
#include "region_table.h"

#if !defined(_WIN64)
#define REGION_LOCAL(name) region_low_##name
#else
#define REGION_LOCAL(name) region_##name
#endif

void region_init(void) { table_initial_publish(table_alloc(0)); }
void REGION_LOCAL(protect)(gaddr_t p, uint64_t n, region_execute_t x)
{ region_update(p, n, REGION_EDIT_PROTECT, x, false); }
void REGION_LOCAL(add)(gaddr_t p, uint64_t n, region_execute_t x)
{ region_update(p, n, REGION_EDIT_ADD, x, false); }
void REGION_LOCAL(track)(gaddr_t p, uint64_t n, region_execute_t x, bool host_x)
{ region_update(p, n, REGION_EDIT_TRACK, x, host_x); }
void REGION_LOCAL(remove)(gaddr_t p, uint64_t n)
{ region_update(p, n, REGION_EDIT_REMOVE, REGION_EXECUTE_NONE, false); }
void REGION_LOCAL(allocate)(gaddr_t p, uint64_t n, DWORD type, region_execute_t x)
{
    table_allocate_range(p, n, type, x);
}

bool REGION_LOCAL(lookup)(gaddr_t p, region_info_t * out)
{
    gaddr_t stop = 0;
    return table_lookup_span(p, p + 1, out, &stop);
}

uint64_t REGION_LOCAL(access_segment)(gaddr_t address, uint64_t size,
    bool * managed, region_execute_t * current_x)
{
    return table_access_segment(address, size, managed, current_x);
}

#if defined(_WIN64)
bool region_lookup_span(gaddr_t address, gaddr_t limit, region_info_t * out, gaddr_t * stop)
{
    return table_lookup_span(address, limit, out, stop);
}
#endif

region_info_t * region_table_snapshot(bool include_high, uint64_t tail_count, uint64_t * count)
{
    const region_index_t * table = region_table_borrow();
    uint64_t whole = include_high ? table->count : region_lower_bound(table, REGION_LOW_LIMIT);
    bool partial = whole < table->count && table->blocks[whole].base < REGION_LOW_LIMIT;
    *count = whole + partial;
    region_info_t * copy = common_alloc((*count + tail_count) * sizeof(*copy));
    memcpy(copy, table->blocks, (size_t)(*count * sizeof(*copy)));
    region_table_release();
    if (partial) copy[whole].size = REGION_LOW_LIMIT - copy[whole].base;
    return copy;
}

#if !defined(_WIN64)
void region_add(gaddr_t p, uint64_t n, region_execute_t x)
{
    uint64_t low = region_low_size(p, n);
    if (p < REGION_LOW_LIMIT) region_low_add(p, low, x);
    if (low < n) wow64_region_add(p + low, n - low, x);
}

void region_allocate(gaddr_t p, uint64_t n, DWORD type, region_execute_t x)
{
    uint64_t low = region_low_size(p, n);
    if (p < REGION_LOW_LIMIT) region_low_allocate(p, low, type, x);
    if (low < n) wow64_region_allocate(p + low, n - low, type, x);
}

void region_protect(gaddr_t p, uint64_t n, region_execute_t x)
{
    uint64_t low = region_low_size(p, n);
    if (p < REGION_LOW_LIMIT) region_low_protect(p, low, x);
    if (low < n) wow64_region_protect(p + low, n - low, x);
}

void region_track(gaddr_t p, uint64_t n, region_execute_t x, bool host_x)
{
    uint64_t low = region_low_size(p, n);
    if (p < REGION_LOW_LIMIT) region_low_track(p, low, x, host_x);
    if (low < n) wow64_region_track(p + low, n - low, x, host_x);
}

void region_remove(gaddr_t p, uint64_t n)
{
    uint64_t low = region_low_size(p, n);
    if (p < REGION_LOW_LIMIT) region_low_remove(p, low);
    if (low < n) wow64_region_remove(p + low, n - low);
}

bool region_lookup(gaddr_t p, region_info_t * out)
{
    return p >= REGION_LOW_LIMIT ? wow64_region_lookup(p, out) : region_low_lookup(p, out);
}

bool region_lookup_span(gaddr_t address, gaddr_t limit, region_info_t * out, gaddr_t * stop)
{
    if (address >= REGION_LOW_LIMIT) return wow64_region_lookup_span(address, limit, out, stop);
    return table_lookup_span(address, address + region_low_size(address, limit - address), out, stop);
}

uint64_t region_access_segment(gaddr_t address, uint64_t size, bool * managed, region_execute_t * current_x)
{
    if (address >= REGION_LOW_LIMIT)
        return wow64_region_access_segment(address, size, managed, current_x);
    return region_low_access_segment(address, region_low_size(address, size), managed, current_x);
}

#endif

region_info_t * region_snapshot(bool include_high, uint64_t * count)
{
#if !defined(_WIN64)
    if (include_high) return wow64_region_snapshot(true, count);
#endif
    return region_table_snapshot(include_high, 0, count);
}
