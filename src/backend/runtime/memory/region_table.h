#ifndef WINUC_REGION_TABLE_H
#define WINUC_REGION_TABLE_H

/* 表所有者共享不可变区间索引的读写算法，持有各自的发布根和回收链。 */
#define REGION_LOW_LIMIT (UINT64_C(1) << 32)

typedef struct region_index {
    uint64_t count;
    region_info_t blocks[];
} region_index_t;

typedef struct region_table {
    struct region_table * retired_next;
    region_index_t index;
} region_table_t;

#if !defined(_WIN64) || defined(WINUC_WOW64_NATIVE)
typedef struct region_low_publication {
    _Atomic(uint32_t) address;
    _Atomic(uint64_t) readers;
} region_low_publication_t;
extern region_low_publication_t region_low_publication;

/* Register before loading the published address. VEH can borrow without waiting. */
static inline const region_index_t * region_low_borrow(void)
{
    atomic_fetch_add(&region_low_publication.readers, 1);
    return (const void *)(uintptr_t)atomic_load(&region_low_publication.address);
}

static inline void region_low_release(void)
{
    atomic_fetch_sub(&region_low_publication.readers, 1);
}
#endif

#if defined(REGION_LOW_OWNER)
region_low_publication_t region_low_publication;
#define region_table_borrow region_low_borrow
#define region_table_release region_low_release
#define region_readers region_low_publication.readers

static void table_initial_publish(region_table_t * table)
{
    atomic_store(&region_low_publication.address, (uint32_t)(uintptr_t)&table->index);
}

static bool table_publish(const region_index_t * old, region_table_t * fresh)
{
    uint32_t expected = (uint32_t)(uintptr_t)old;
    return atomic_compare_exchange_strong(&region_low_publication.address, &expected,
        (uint32_t)(uintptr_t)&fresh->index);
}
#else
static _Atomic(const region_index_t *) region_current_index;
static _Atomic(uint64_t) region_readers;

static inline const region_index_t * region_table_borrow(void)
{
    atomic_fetch_add(&region_readers, 1);
    return atomic_load(&region_current_index);
}

static inline void region_table_release(void)
{
    atomic_fetch_sub(&region_readers, 1);
}

static void table_initial_publish(region_table_t * table)
{
    atomic_store(&region_current_index, &table->index);
}

static bool table_publish(const region_index_t * old, region_table_t * fresh)
{
    return atomic_compare_exchange_strong(&region_current_index, &old, &fresh->index);
}
#endif

static SRWLOCK region_lock = SRWLOCK_INIT;
static region_table_t * retired;

static inline uint64_t region_low_size(gaddr_t p, uint64_t n)
{
    if (p >= REGION_LOW_LIMIT) return 0;
    uint64_t remaining = REGION_LOW_LIMIT - p;
    return n < remaining ? n : remaining;
}

/* 拓扑写调用直接传入实际动作 edit、范围及 x/host_x。edit 只选择同一范围算法的分支，
 * x/host_x 只决定本次交集或缺口的输出，不构造额外请求对象，也不进入长期表。 */
typedef enum region_edit {
    REGION_EDIT_ADD,        /* 将请求范围覆盖为新登记块，包括已有交集与缺口。 */
    REGION_EDIT_PROTECT,    /* 既有交集块的 current_x */
    REGION_EDIT_COMMIT_X,   /* 仅提交且带 X，在本表同一版本中更新交集并登记缺口。 */
    REGION_EDIT_TRACK,      /* 缺口登记为带 X 块；既有交集保留原状态 */
    REGION_EDIT_REMOVE,     /* 删除交集 */
} region_edit_t;

static uint64_t region_lower_bound(const region_index_t * index, gaddr_t address)
{
    uint64_t low = 0, high = index->count;
    while (low < high) {
        uint64_t mid = low + (high - low) / 2;
        const region_info_t * block = &index->blocks[mid];
        if (address >= block->base && address - block->base >= block->size) low = mid + 1;
        else high = mid;
    }
    return low;
}

static bool region_index_lookup_span(const region_index_t * index,
    gaddr_t address, gaddr_t limit, region_info_t * out, gaddr_t * stop)
{
    uint64_t position = region_lower_bound(index, address);
    bool managed = false;
    gaddr_t boundary = limit;
    if (position < index->count) {
        const region_info_t * block = &index->blocks[position];
        managed = address >= block->base;
        boundary = managed ? block->base + block->size : block->base;
        if (managed) *out = *block;
    }
    *stop = boundary < limit ? boundary : limit;
    return managed;
}

static bool table_lookup_span(gaddr_t address, gaddr_t limit, region_info_t * out, gaddr_t * stop)
{
    const region_index_t * index = region_table_borrow();
    bool managed = region_index_lookup_span(index, address, limit, out, stop);
    region_table_release();
    return managed;
}

static region_table_t * table_alloc(uint64_t capacity)
{
    return common_alloc(sizeof(region_table_t) + capacity * sizeof(region_info_t));
}

static void table_append(region_index_t * table, region_info_t block)
{
    if (!block.size) return;
    if (table->count) {
        region_info_t * last = &table->blocks[table->count - 1];
        if (last->base + last->size == block.base && last->current_x == block.current_x
            && last->allocation_x == block.allocation_x && last->host_x == block.host_x) {
            last->size += block.size;
            return;
        }
    }
    table->blocks[table->count++] = block;
}

static uint64_t table_capacity(uint64_t count, region_edit_t edit)
{
    switch (edit) {
    case REGION_EDIT_ADD: case REGION_EDIT_PROTECT: return count + 2;
    case REGION_EDIT_COMMIT_X: case REGION_EDIT_TRACK: return count * 2 + 1;
    case REGION_EDIT_REMOVE: return count + 1;
    }
    __builtin_unreachable();
}

static void table_apply(region_index_t * fresh, const region_index_t * old,
    gaddr_t p, gaddr_t end, region_edit_t edit, region_execute_t x, bool host_x)
{
    gaddr_t cursor = p;
    bool fill_gaps = edit == REGION_EDIT_ADD || edit == REGION_EDIT_COMMIT_X || edit == REGION_EDIT_TRACK;
    for (uint64_t i = 0; i < old->count; ++i) {
        region_info_t block = old->blocks[i];
        gaddr_t finish = block.base + block.size;
        if (finish <= p) { table_append(fresh, block); continue; }
        if (block.base >= end) {
            if (cursor < end && fill_gaps)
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
        if (cursor < begin && fill_gaps)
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
        case REGION_EDIT_COMMIT_X:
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
    if (cursor < end && fill_gaps)
        table_append(fresh, (region_info_t){cursor, end - cursor, x, x, host_x});
}

static void region_update(gaddr_t p, uint64_t size, region_edit_t edit, region_execute_t x, bool host_x)
{
    while (true) {
        const region_index_t * old = region_table_borrow();
        region_table_t * fresh = table_alloc(table_capacity(old->count, edit));
        table_apply(&fresh->index, old, p, p + size, edit, x, host_x);
        AcquireSRWLockExclusive(&region_lock);
        bool published = table_publish(old, fresh);
        if (published) {
            region_table_t * table = (region_table_t *)((const BYTE *)old - offsetof(region_table_t, index));
            table->retired_next = retired;
            retired = table;
        }
        region_table_release();
        region_table_t * reclaim = NULL;
        if (atomic_load(&region_readers) == 0) { reclaim = retired; retired = NULL; }
        ReleaseSRWLockExclusive(&region_lock);
        while (reclaim) {
            region_table_t * next = reclaim->retired_next;
            common_free(reclaim); reclaim = next;
        }
        if (published) return;
        common_free(fresh);
    }
}

static void table_allocate_range(gaddr_t p, uint64_t size, DWORD type, region_execute_t x)
{
    region_edit_t edit = type & MEM_RESERVE ? REGION_EDIT_ADD
        : x != REGION_EXECUTE_NONE ? REGION_EDIT_COMMIT_X : REGION_EDIT_PROTECT;
    region_update(p, size, edit, x, false);
}

static uint64_t table_access_segment(gaddr_t address, uint64_t size,
    bool * managed, region_execute_t * current_x)
{
    const region_index_t * table = region_table_borrow();
    uint64_t index = region_lower_bound(table, address);
    *managed = index < table->count && address >= table->blocks[index].base;
    *current_x = *managed ? table->blocks[index].current_x : REGION_EXECUTE_NONE;
    uint64_t length = size;
    if (*managed) {
        const region_info_t * block = &table->blocks[index];
        length = block->size - (address - block->base);
        while (length < size && ++index < table->count) {
            block = &table->blocks[index];
            if (block->base != address + length || block->current_x != *current_x) break;
            uint64_t remaining = size - length;
            length += block->size < remaining ? block->size : remaining;
        }
        if (length > size) length = size;
    } else if (index < table->count && table->blocks[index].base - address < length) {
        length = table->blocks[index].base - address;
    }
    region_table_release();
    return length;
}

#endif
