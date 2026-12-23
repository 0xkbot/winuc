#include <stdatomic.h>

#if defined(WINUC_WOW64_NATIVE)
#include "wow64_x64.h"
void wow64_x86_low_add(gaddr_t, uint64_t, bool);
void wow64_x86_low_allocate(gaddr_t, uint64_t, DWORD, bool);
void wow64_x86_low_protect(gaddr_t, uint64_t, bool);
void wow64_x86_low_track(gaddr_t, uint64_t, bool);
void wow64_x86_low_remove(gaddr_t, uint64_t);
uint64_t wow64_x86_low_access_segment(gaddr_t, uint64_t, bool *, bool *);
region_info_t * wow64_x86_low_snapshot(bool, uint64_t, uint64_t *);

#define common_alloc wow64_x86_alloc
#define common_free wow64_x86_free
#define AcquireSRWLockExclusive wow64_rtl_acquire_lock
#define ReleaseSRWLockExclusive wow64_rtl_release_lock
#define region_add wow64_x86_low_add
#define region_allocate wow64_x86_low_allocate
#define region_protect wow64_x86_low_protect
#define region_track wow64_x86_low_track
#define region_remove wow64_x86_low_remove
#define region_access_segment wow64_x86_low_access_segment
#define region_table_snapshot wow64_x86_low_snapshot

#define wow64_region_init wow64_native_region_init
#define wow64_region_add wow64_native_region_add
#define wow64_region_allocate wow64_native_region_allocate
#define wow64_region_protect wow64_native_region_protect
#define wow64_region_track wow64_native_region_track
#define wow64_region_remove wow64_native_region_remove
#define wow64_region_lookup wow64_native_region_lookup
#define wow64_region_access_segment wow64_native_region_access_segment
#define wow64_region_snapshot wow64_native_region_snapshot
#endif
#include "wow64_region.h"

typedef struct wow64_region_table {
    uint64_t count;
    struct wow64_region_table * retired_next;
    region_info_t blocks[];
} wow64_region_table_t;

/* 仅高地址表的发布状态。低表由 region.c 持有和回收。 */
static _Atomic(wow64_region_table_t *) region_current_table = NULL;
static _Atomic(uint64_t) region_readers = 0;
static SRWLOCK region_lock = SRWLOCK_INIT;
static wow64_region_table_t * retired = NULL;

typedef region_info_t region_block_t;
typedef wow64_region_table_t region_table_t;
#include "../memory/region_table.h"

static uint64_t low_size(gaddr_t p, uint64_t n)
{
    if (p >= REGION_LOW_LIMIT) return 0;
    uint64_t remaining = REGION_LOW_LIMIT - p;
    return n < remaining ? n : remaining;
}

void wow64_region_init(void)
{
    atomic_store(&region_current_table, table_alloc(0));
}

void wow64_region_add(gaddr_t p, uint64_t n, bool x)
{
    uint64_t low = low_size(p, n);
    if (low) region_add(p, low, x);
    if (low < n) region_update(p + low, n - low, REGION_EDIT_ADD, x, false);
}

void wow64_region_allocate(gaddr_t p, uint64_t n, DWORD type, bool x)
{
    if (type & MEM_RESERVE) {
        wow64_region_add(p, n, x);
    } else if (x) {
        uint64_t low = low_size(p, n);
        if (low) region_allocate(p, low, type, true);
        if (low < n) region_update(p + low, n - low, REGION_EDIT_COMMIT_X, true, false);
    } else {
        wow64_region_protect(p, n, false);
    }
}

void wow64_region_protect(gaddr_t p, uint64_t n, bool x)
{
    uint64_t low = low_size(p, n);
    if (low) region_protect(p, low, x);
    if (low < n) region_update(p + low, n - low, REGION_EDIT_PROTECT, x, false);
}

void wow64_region_track(gaddr_t p, uint64_t n, bool host_x)
{
    uint64_t low = low_size(p, n);
    if (low) region_track(p, low, host_x);
    if (low < n) region_update(p + low, n - low, REGION_EDIT_TRACK, true, host_x);
}

void wow64_region_remove(gaddr_t p, uint64_t n)
{
    uint64_t low = low_size(p, n);
    if (low) region_remove(p, low);
    if (low < n) region_update(p + low, n - low, REGION_EDIT_REMOVE, false, false);
}

#if defined(WINUC_WOW64_NATIVE)
/* The PE32 owner publishes a 32-bit pointer. VEH may borrow this table from
 * an AMD64 GUEST stack and shares the owner's reader lifetime protocol. */
extern _Atomic(uint32_t) region_low_current_table;
extern _Atomic(uint64_t) region_low_readers;
extern const uint32_t region_low_blocks_offset;

static bool wow64_low_lookup(gaddr_t address, region_info_t * out)
{
    atomic_fetch_add(&region_low_readers, 1);
    const BYTE * table = (const void *)(uintptr_t)atomic_load(&region_low_current_table);
    const region_info_t * blocks = (const void *)(table + region_low_blocks_offset);
    uint64_t count = *(const uint64_t *)table;
    uint64_t index = region_blocks_lower_bound(blocks, count, address);
    bool found = index < count && address >= blocks[index].base;
    if (found) *out = blocks[index];
    atomic_fetch_sub(&region_low_readers, 1);
    return found;
}
#else
#define wow64_low_lookup region_lookup
#endif

bool wow64_region_lookup(gaddr_t p, region_info_t * out)
{
    if (p < REGION_LOW_LIMIT) return wow64_low_lookup(p, out);
    const wow64_region_table_t * table = region_table_borrow();
    uint64_t index = region_lower_bound(table, p);
    bool found = index < table->count && p >= table->blocks[index].base;
    if (found) *out = table->blocks[index];
    region_table_release();
    return found;
}

uint64_t wow64_region_access_segment(gaddr_t address, uint64_t size,
    bool * managed, bool * current_x)
{
    if (address < REGION_LOW_LIMIT)
        return region_access_segment(address, low_size(address, size), managed, current_x);
    return table_access_segment(address, size, managed, current_x);
}

region_info_t * wow64_region_snapshot(bool amd64, uint64_t * count)
{
    if (!amd64) return region_table_snapshot(false, 0, count);

    const wow64_region_table_t * high = region_table_borrow();
    region_info_t * copy = region_table_snapshot(false, high->count, count);
    for (uint64_t i = 0; i < high->count; ++i)
        copy[*count + i] = high->blocks[i];
    *count += high->count;
    region_table_release();
    return copy;
}
