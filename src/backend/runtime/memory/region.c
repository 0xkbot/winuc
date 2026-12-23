#include "memory.h"
#include <stdatomic.h>
#include <string.h>

typedef struct region_table {
    uint64_t count; /* 构造写入有效块数；lookup与snapshot按此范围读取。 */
    struct region_table * retired_next; /* 被替换后由写者链接待回收链；读者归零时锁内摘链、锁外释放，否则留给后续写者。 */
    region_info_t blocks[]; /* region 写者构造并发布的有序不可变块；读者借用期内读取，旧表无人借用后释放。 */
} region_table_t;
/* 拓扑写调用直接传入实际动作 edit、范围及 x/host_x。edit 只选择同一范围算法的分支，
 * x/host_x 只决定本次交集或缺口的输出，不构造额外请求对象，也不进入长期表。 */
typedef enum region_edit {
    REGION_EDIT_ADD,        /* 将请求范围覆盖为新登记块，包括已有交集与缺口。 */
    REGION_EDIT_PROTECT,    /* 既有交集块的 current_x */
    REGION_EDIT_TRACK,      /* 缺口登记为带 X 块；既有交集保留原状态 */
    REGION_EDIT_REMOVE,     /* 删除交集 */
} region_edit_t;

/* region.c唯一定义；顺序一致的读者登记必须先于加载根，保证仍可读old的读者先计数。
 * 新根发布后，待回收表只在读者归零时释放；VEH读者不等待写者。 */
#if !defined(WINUC_WOW64_NATIVE)
static _Atomic(region_table_t *) region_current_table = NULL;
static _Atomic(uint64_t) region_readers = 0;
static common_leaf_lock_t region_lock = COMMON_LEAF_LOCK_INIT;
static region_table_t * retired = NULL;
/* 原状态仍由本编译单元持有；原生端只取得实际字段定位及布局。 */
const void * const region_current_table_address = &region_current_table;
const void * const region_readers_address = &region_readers;
const void * const region_lock_address = &region_lock;
const void * const region_retired_address = &retired;
const uint32_t region_table_size = sizeof(region_table_t);
const uint32_t region_table_count_offset = offsetof(region_table_t, count);
const uint32_t region_table_next_offset = offsetof(region_table_t, retired_next);
const uint32_t region_table_blocks_offset = offsetof(region_table_t, blocks);
const uint32_t region_block_size = sizeof(region_info_t);
#define TABLE_COUNT(t) ((t)->count)
#define TABLE_BLOCK(t, i) ((t)->blocks[i])
static region_table_t *table_next(const region_table_t *table) { return table->retired_next; }
static void table_set_next(region_table_t *table, region_table_t *next) { table->retired_next = next; }
static region_table_t *root_load(void) { return atomic_load(&region_current_table); }
static bool root_publish(region_table_t *old, region_table_t *fresh)
{ return atomic_compare_exchange_strong(&region_current_table, &old, fresh); }
static region_table_t *retired_load(void) { return retired; }
static void retired_store(region_table_t *table) { retired = table; }
#else
extern const uint32_t region_current_table_address, region_readers_address;
extern const uint32_t region_lock_address, region_retired_address;
extern const uint32_t region_table_size, region_table_count_offset;
extern const uint32_t region_table_next_offset, region_table_blocks_offset, region_block_size;
#define region_readers (*(_Atomic(uint64_t) *)(uintptr_t)region_readers_address)
#define region_lock (*(common_leaf_lock_t *)(uintptr_t)region_lock_address)
#define TABLE_COUNT(t) (*(uint64_t *)((BYTE *)(t) + region_table_count_offset))
#define TABLE_BLOCK(t, i) (*(region_info_t *)((BYTE *)(t) + region_table_blocks_offset + (i) * region_block_size))
static region_table_t *table_next(const region_table_t *table)
{ return (region_table_t *)(uintptr_t)*(const uint32_t *)((const BYTE *)table + region_table_next_offset); }
static void table_set_next(region_table_t *table, region_table_t *next)
{ *(uint32_t *)((BYTE *)table + region_table_next_offset) = (uint32_t)(uintptr_t)next; }
static region_table_t *root_load(void)
{ return (region_table_t *)(uintptr_t)atomic_load((_Atomic(uint32_t) *)(uintptr_t)region_current_table_address); }
static bool root_publish(region_table_t *old, region_table_t *fresh)
{
    uint32_t expected = (uint32_t)(uintptr_t)old;
    return atomic_compare_exchange_strong((_Atomic(uint32_t) *)(uintptr_t)region_current_table_address,
        &expected, (uint32_t)(uintptr_t)fresh);
}
static region_table_t *retired_load(void)
{ return (region_table_t *)(uintptr_t)*(const uint32_t *)(uintptr_t)region_retired_address; }
static void retired_store(region_table_t *table)
{ *(uint32_t *)(uintptr_t)region_retired_address = (uint32_t)(uintptr_t)table; }
#endif

static region_table_t * table_alloc(uint64_t capacity)
{
    return common_shared_alloc(region_table_size + capacity * region_block_size);
}

static void table_append(region_table_t * table, region_info_t block)
{
    if (!block.size) return;
    if (TABLE_COUNT(table)) {
        region_info_t * last = &TABLE_BLOCK(table, TABLE_COUNT(table) - 1);
        if (last->base + last->size == block.base && last->current_x == block.current_x
            && last->allocation_x == block.allocation_x && last->host_x == block.host_x) {
            last->size += block.size;
            return;
        }
    }
    TABLE_BLOCK(table, TABLE_COUNT(table)++) = block;
}

static uint64_t table_capacity(uint64_t count, region_edit_t edit)
{
    switch (edit) {
    case REGION_EDIT_ADD: case REGION_EDIT_PROTECT: return count + 2;
    case REGION_EDIT_TRACK: return count * 2 + 1;
    case REGION_EDIT_REMOVE: return count + 1;
    }
    __builtin_unreachable();
}

static void table_apply(region_table_t * fresh, const region_table_t * old,
    gaddr_t p, gaddr_t end, region_edit_t edit, bool x, bool host_x)
{
    gaddr_t cursor = p;
    for (uint64_t i = 0; i < TABLE_COUNT(old); ++i) {
        region_info_t block = TABLE_BLOCK(old, i);
        gaddr_t finish = block.base + block.size;
        if (finish <= p) { table_append(fresh, block); continue; }
        if (block.base >= end) {
            if (cursor < end && (edit == REGION_EDIT_ADD || edit == REGION_EDIT_TRACK))
                table_append(fresh, (region_info_t){cursor, end - cursor, x, x, host_x});
            cursor = end;
            table_append(fresh, block);
            continue;
        }
        if (block.base < p)
            table_append(fresh, (region_info_t){block.base, p - block.base,
                block.current_x, block.allocation_x, block.host_x});
        gaddr_t begin = block.base > p ? block.base : p;
        gaddr_t stop = finish < end ? finish : end;
        if (cursor < begin && (edit == REGION_EDIT_ADD || edit == REGION_EDIT_TRACK))
            table_append(fresh, (region_info_t){cursor, begin - cursor, x, x, host_x});
        region_info_t intersection = {begin, stop - begin,
            block.current_x, block.allocation_x, block.host_x};
        switch (edit) {
        case REGION_EDIT_ADD:
            intersection.current_x = x; intersection.allocation_x = x;
            intersection.host_x = host_x;
            table_append(fresh, intersection);
            break;
        case REGION_EDIT_PROTECT:
            intersection.current_x = x;
            table_append(fresh, intersection);
            break;
        case REGION_EDIT_TRACK: table_append(fresh, intersection); break;
        case REGION_EDIT_REMOVE: break;
        }
        cursor = stop;
        if (finish > end)
            table_append(fresh, (region_info_t){end, finish - end,
                block.current_x, block.allocation_x, block.host_x});
    }
    if (cursor < end && (edit == REGION_EDIT_ADD || edit == REGION_EDIT_TRACK))
        table_append(fresh, (region_info_t){cursor, end - cursor, x, x, host_x});
}

static void region_update(gaddr_t p, uint64_t size, region_edit_t edit, bool x, bool host_x)
{
    for (;;) {
        atomic_fetch_add(&region_readers, 1);
        region_table_t * old = root_load();
        region_table_t * fresh = table_alloc(table_capacity(TABLE_COUNT(old), edit));
        table_apply(fresh, old, p, p + size, edit, x, host_x);
        common_leaf_acquire(&region_lock);
        bool published = root_publish(old, fresh);
        if (published) { table_set_next(old, retired_load()); retired_store(old); }
        atomic_fetch_sub(&region_readers, 1);
        region_table_t * reclaim = NULL;
        if (atomic_load(&region_readers) == 0) { reclaim = retired_load(); retired_store(NULL); }
        common_leaf_release(&region_lock);
        while (reclaim) {
            region_table_t * next = table_next(reclaim);
            common_shared_free(reclaim); reclaim = next;
        }
        if (published) return;
        common_shared_free(fresh);
    }
}

#if !defined(WINUC_WOW64_NATIVE)
void region_init(void) { atomic_store(&region_current_table, table_alloc(0)); }
#endif
void region_protect(gaddr_t p, uint64_t n, bool x)
{ region_update(p, n, REGION_EDIT_PROTECT, x, false); }
void region_add(gaddr_t p, uint64_t n, bool x)
{ region_update(p, n, REGION_EDIT_ADD, x, false); }
void region_track(gaddr_t p, uint64_t n, bool host_x)
{ region_update(p, n, REGION_EDIT_TRACK, true, host_x); }
void region_remove(gaddr_t p, uint64_t n)
{ region_update(p, n, REGION_EDIT_REMOVE, false, false); }
void region_allocate(gaddr_t p, uint64_t n, DWORD type, bool x)
{
    if (type & MEM_RESERVE) region_add(p, n, x);
    else { region_protect(p, n, x); if (x) region_track(p, n, false); }
}

static inline region_table_t * region_table_borrow(void)
{
    atomic_fetch_add(&region_readers, 1);
    return root_load();
}
static inline void region_table_release(void) { atomic_fetch_sub(&region_readers, 1); }

static uint64_t region_lower_bound(const region_table_t * table, gaddr_t address)
{
    uint64_t low = 0, high = TABLE_COUNT(table);
    while (low < high) {
        uint64_t mid = low + (high - low) / 2;
        const region_info_t * block = &TABLE_BLOCK(table, mid);
        if (address >= block->base && address - block->base >= block->size) low = mid + 1;
        else high = mid;
    }
    return low;
}

bool region_lookup(gaddr_t p, region_info_t * out)
{
    const region_table_t * table = region_table_borrow();
    uint64_t index = region_lower_bound(table, p);
    bool found = index < TABLE_COUNT(table) && p >= TABLE_BLOCK(table, index).base;
    if (found) *out = TABLE_BLOCK(table, index);
    region_table_release();
    return found;
}

uint64_t region_access_segment(gaddr_t address, uint64_t size,
    bool * managed, bool * current_x)
{
    const region_table_t * table = region_table_borrow();
    uint64_t index = region_lower_bound(table, address);
    *managed = index < TABLE_COUNT(table) && address >= TABLE_BLOCK(table, index).base;
    *current_x = *managed && TABLE_BLOCK(table, index).current_x;
    uint64_t length = size;
    if (*managed) {
        const region_info_t * block = &TABLE_BLOCK(table, index);
        length = block->size - (address - block->base);
        while (length < size && ++index < TABLE_COUNT(table)) {
            block = &TABLE_BLOCK(table, index);
            if (block->base != address + length || block->current_x != *current_x) break;
            uint64_t remaining = size - length;
            length += block->size < remaining ? block->size : remaining;
        }
        if (length > size) length = size;
    } else if (index < TABLE_COUNT(table) && TABLE_BLOCK(table, index).base - address < length) {
        length = TABLE_BLOCK(table, index).base - address;
    }
    region_table_release();
    return length;
}

region_info_t * region_snapshot(uint64_t * count)
{
    const region_table_t * table = region_table_borrow();
    *count = TABLE_COUNT(table);
    region_info_t * copy = common_shared_alloc(TABLE_COUNT(table) * region_block_size);
    memcpy(copy, &TABLE_BLOCK(table, 0), (size_t)(TABLE_COUNT(table) * region_block_size));
    region_table_release();
    return copy;
}
