#include <stdatomic.h>

#if defined(WINUC_WOW64_NATIVE)
#include "backend/runtime/wow64/native.h"
void wow64_x86_low_add(gaddr_t, uint64_t, region_execute_t);
void wow64_x86_low_allocate(gaddr_t, uint64_t, DWORD, region_execute_t);
void wow64_x86_low_protect(gaddr_t, uint64_t, region_execute_t);
void wow64_x86_low_track(gaddr_t, uint64_t, region_execute_t, bool);
void wow64_x86_low_remove(gaddr_t, uint64_t);
region_info_t * wow64_x86_low_snapshot(bool, uint64_t, uint64_t *);

#define common_alloc wow64_native_alloc
#define common_free wow64_native_free
#define AcquireSRWLockExclusive wow64_rtl_acquire_lock
#define ReleaseSRWLockExclusive wow64_rtl_release_lock
#define region_add wow64_x86_low_add
#define region_allocate wow64_x86_low_allocate
#define region_protect wow64_x86_low_protect
#define region_track wow64_x86_low_track
#define region_remove wow64_x86_low_remove
#define region_table_snapshot wow64_x86_low_snapshot

#define wow64_region_init wow64_native_region_init
#define wow64_region_add wow64_native_region_add
#define wow64_region_allocate wow64_native_region_allocate
#define wow64_region_protect wow64_native_region_protect
#define wow64_region_track wow64_native_region_track
#define wow64_region_remove wow64_native_region_remove
#define wow64_region_lookup wow64_native_region_lookup
#define wow64_region_lookup_span wow64_native_region_lookup_span
#define wow64_region_access_segment wow64_native_region_access_segment
#define wow64_region_snapshot wow64_native_region_snapshot
#endif
#include "region.h"

#include "backend/runtime/memory/region_table.h"

void wow64_region_init(void)
{
    table_initial_publish(table_alloc(0));
}

void wow64_region_add(gaddr_t p, uint64_t n, region_execute_t x)
{
    uint64_t low = region_low_size(p, n);
    if (low) region_add(p, low, x);
    if (low < n) region_update(p + low, n - low, REGION_EDIT_ADD, x, false);
}

void wow64_region_allocate(gaddr_t p, uint64_t n, DWORD type, region_execute_t x)
{
    uint64_t low = region_low_size(p, n);
    if (low) region_allocate(p, low, type, x);
    if (low < n) table_allocate_range(p + low, n - low, type, x);
}

void wow64_region_protect(gaddr_t p, uint64_t n, region_execute_t x)
{
    uint64_t low = region_low_size(p, n);
    if (low) region_protect(p, low, x);
    if (low < n) region_update(p + low, n - low, REGION_EDIT_PROTECT, x, false);
}

void wow64_region_track(gaddr_t p, uint64_t n, region_execute_t x, bool host_x)
{
    uint64_t low = region_low_size(p, n);
    if (low) region_track(p, low, x, host_x);
    if (low < n) region_update(p + low, n - low, REGION_EDIT_TRACK, x, host_x);
}

void wow64_region_remove(gaddr_t p, uint64_t n)
{
    uint64_t low = region_low_size(p, n);
    if (low) region_remove(p, low);
    if (low < n) region_update(p + low, n - low, REGION_EDIT_REMOVE, REGION_EXECUTE_NONE, false);
}

#if defined(WINUC_WOW64_NATIVE)
static bool wow64_low_lookup_span(gaddr_t address, gaddr_t limit, region_info_t * out, gaddr_t * stop)
{
    const region_index_t * index = region_low_borrow();
    bool found = region_index_lookup_span(index, address, limit, out, stop);
    region_low_release();
    return found;
}
#else
#define wow64_low_lookup_span region_lookup_span
#endif

bool wow64_region_lookup(gaddr_t p, region_info_t * out)
{
    gaddr_t stop = 0;
    return wow64_region_lookup_span(p, p + 1, out, &stop);
}

bool wow64_region_lookup_span(gaddr_t address, gaddr_t limit, region_info_t * out, gaddr_t * stop)
{
    if (address < REGION_LOW_LIMIT)
        return wow64_low_lookup_span(address, address + region_low_size(address, limit - address), out, stop);
    return table_lookup_span(address, limit, out, stop);
}

uint64_t wow64_region_access_segment(gaddr_t address, uint64_t size,
    bool * managed, region_execute_t * current_x)
{
#if !defined(WINUC_WOW64_NATIVE)
    if (address < REGION_LOW_LIMIT)
        return region_access_segment(address, region_low_size(address, size), managed, current_x);
#endif
    return table_access_segment(address, size, managed, current_x);
}

region_info_t * wow64_region_snapshot(bool include_high, uint64_t * count)
{
    if (!include_high) return region_table_snapshot(false, 0, count);

    const region_index_t * high = region_table_borrow();
    region_info_t * copy = region_table_snapshot(false, high->count, count);
    for (uint64_t i = 0; i < high->count; ++i)
        copy[*count + i] = high->blocks[i];
    *count += high->count;
    region_table_release();
    return copy;
}
