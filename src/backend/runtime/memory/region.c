#include "memory.h"
#include "../wow64/wow64_region.h"
#include <stdatomic.h>
#include <string.h>

typedef struct region_table {
    uint64_t count; /* 构造写入有效块数；lookup与snapshot按此范围读取。 */
    struct region_table * retired_next; /* 被替换后由写者链接待回收链；读者归零时锁内摘链、锁外释放，否则留给后续写者。 */
    region_info_t blocks[]; /* region 写者构造并发布的有序不可变块；读者借用期内读取，旧表无人借用后释放。 */
} region_table_t;
typedef region_info_t region_block_t;

#if !defined(_WIN64)
#define region_current_table region_low_current_table
#define region_readers region_low_readers
#define REGION_PUBLIC
const uint32_t region_low_blocks_offset = offsetof(region_table_t, blocks);
#else
#define REGION_PUBLIC static
#endif
/* region.c唯一定义；顺序一致的读者登记必须先于加载根，保证仍可读old的读者先计数。
 * 新根发布后，待回收表只在读者归零时释放；VEH读者不等待写者。 */
REGION_PUBLIC _Atomic(region_table_t *) region_current_table = NULL;
REGION_PUBLIC _Atomic(uint64_t) region_readers = 0;
static SRWLOCK region_lock = SRWLOCK_INIT;
static region_table_t * retired = NULL;

#include "region_table.h"

#if !defined(_WIN64)
#define REGION_LOCAL(name) region_low_##name
#else
#define REGION_LOCAL(name) region_##name
#endif

void region_init(void) { atomic_store(&region_current_table, table_alloc(0)); }
void REGION_LOCAL(protect)(gaddr_t p, uint64_t n, bool x)
{ region_update(p, n, REGION_EDIT_PROTECT, x, false); }
void REGION_LOCAL(add)(gaddr_t p, uint64_t n, bool x)
{ region_update(p, n, REGION_EDIT_ADD, x, false); }
void REGION_LOCAL(track)(gaddr_t p, uint64_t n, bool host_x)
{ region_update(p, n, REGION_EDIT_TRACK, true, host_x); }
void REGION_LOCAL(remove)(gaddr_t p, uint64_t n)
{ region_update(p, n, REGION_EDIT_REMOVE, false, false); }
void REGION_LOCAL(allocate)(gaddr_t p, uint64_t n, DWORD type, bool x)
{
    if (type & MEM_RESERVE) REGION_LOCAL(add)(p, n, x);
    else if (x) region_update(p, n, REGION_EDIT_COMMIT_X, true, false);
    else REGION_LOCAL(protect)(p, n, false);
}

bool REGION_LOCAL(lookup)(gaddr_t p, region_info_t * out)
{
    const region_table_t * table = region_table_borrow();
    uint64_t index = region_lower_bound(table, p);
    bool found = index < table->count && p >= table->blocks[index].base;
    if (found) *out = table->blocks[index];
    region_table_release();
    return found;
}

uint64_t REGION_LOCAL(access_segment)(gaddr_t address, uint64_t size,
    bool * managed, bool * current_x)
{
    return table_access_segment(address, size, managed, current_x);
}

region_info_t * region_table_snapshot(bool amd64, uint64_t tail_count, uint64_t * count)
{
    const region_table_t * table = region_table_borrow();
    uint64_t whole = amd64 ? table->count : region_lower_bound(table, REGION_LOW_LIMIT);
    bool partial = whole < table->count && table->blocks[whole].base < REGION_LOW_LIMIT;
    *count = whole + partial;
    region_info_t * copy = common_alloc((*count + tail_count) * sizeof(*copy));
    memcpy(copy, table->blocks, (size_t)(*count * sizeof(*copy)));
    region_table_release();
    if (partial) copy[whole].size = REGION_LOW_LIMIT - copy[whole].base;
    return copy;
}

#if !defined(_WIN64)
static bool region_reaches_high(gaddr_t p, uint64_t n)
{
    return p >= REGION_LOW_LIMIT || n > REGION_LOW_LIMIT - p;
}

void region_add(gaddr_t p, uint64_t n, bool x)
{
    if (region_reaches_high(p, n)) wow64_region_add(p, n, x);
    else region_low_add(p, n, x);
}

void region_allocate(gaddr_t p, uint64_t n, DWORD type, bool x)
{
    if (region_reaches_high(p, n)) wow64_region_allocate(p, n, type, x);
    else region_low_allocate(p, n, type, x);
}

void region_protect(gaddr_t p, uint64_t n, bool x)
{
    if (region_reaches_high(p, n)) wow64_region_protect(p, n, x);
    else region_low_protect(p, n, x);
}

void region_track(gaddr_t p, uint64_t n, bool host_x)
{
    if (region_reaches_high(p, n)) wow64_region_track(p, n, host_x);
    else region_low_track(p, n, host_x);
}

void region_remove(gaddr_t p, uint64_t n)
{
    if (region_reaches_high(p, n)) wow64_region_remove(p, n);
    else region_low_remove(p, n);
}

bool region_lookup(gaddr_t p, region_info_t * out)
{
    return p >= REGION_LOW_LIMIT ? wow64_region_lookup(p, out) : region_low_lookup(p, out);
}

uint64_t region_access_segment(gaddr_t address, uint64_t size, bool * managed, bool * current_x)
{
    if (address >= REGION_LOW_LIMIT)
        return wow64_region_access_segment(address, size, managed, current_x);
    uint64_t remaining = REGION_LOW_LIMIT - address;
    return region_low_access_segment(address, size < remaining ? size : remaining, managed, current_x);
}

#endif

region_info_t * region_snapshot(bool amd64, uint64_t * count)
{
#if !defined(_WIN64)
    if (amd64) return wow64_region_snapshot(true, count);
#endif
    return region_table_snapshot(amd64, 0, count);
}
