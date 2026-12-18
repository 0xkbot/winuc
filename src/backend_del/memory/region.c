/* region：见 region.h 与 docs/design/memory/memory.md。
 * 当前表为按 base 升序、互不重叠的块数组；写者在 region_lock 下复制、拆分并合并相邻等价块、原子发布新表，
 * 锁外读者先登记借用再读取；旧表进入待回收链，写者在借用归零后于锁外释放。 */
#include "region.h"
#include "backend/runtime/context/context_native.h"

typedef struct region_arguments {
    gaddr_t base;
    uint64_t size;
    uint32_t executable;
    uint32_t type;
} region_arguments_t;

#if !defined(UC_WIN_NATIVE64)
#include "region_int.h"

SRWLOCK region_lock = SRWLOCK_INIT;
static region_table_t *retired_tables;
_Alignas(8) _Atomic(region_owner_word_t) region_current_table;
_Atomic(uint64_t) region_version;
/* 借用登记、根发布及回收观测采用同一顺序一致原子序列；VEH 不等待写者。 */
_Alignas(8) _Atomic(region_owner_word_t) region_readers;

static region_table_t *table_alloc(size_t capacity)
{
    region_table_t *table = common_alloc(sizeof(region_table_t) + capacity * sizeof(region_info_t));
    return table;
}

void region_init(void)
{
    atomic_store_explicit(&region_current_table, (region_owner_word_t)(uintptr_t)table_alloc(0), memory_order_seq_cst);
}

/* 一次拓扑更新的种类；闭集，按种类决定交集块的新状态。 */
typedef enum region_edit {
    REGION_EDIT_ADD,        /* 覆盖为新登记块（补缺口） */
    REGION_EDIT_PROTECT,    /* 既有交集块的 current_x */
    REGION_EDIT_TRACK,      /* 缺口登记为带 X 块；既有交集保留原状态 */
    REGION_EDIT_REMOVE,     /* 删除交集 */
} region_edit_t;

typedef struct region_change {
    region_edit_t edit;
    bool x;
    bool host_x;
} region_change_t;

/* 只保留三种 X 事实决定的边界，不保留拆片历史。 */
static void table_append(region_table_t *table, region_info_t block)
{
    if (table->count != 0) {
        region_info_t *previous = &table->blocks[table->count - 1];
        if (previous->base + previous->size == block.base &&
            previous->current_x == block.current_x && previous->allocation_x == block.allocation_x &&
            previous->host_x == block.host_x) {
            previous->size += block.size;
            return;
        }
    }
    table->blocks[table->count++] = block;
}

/* 把 old 复制到 fresh，按 change 改写连续的 [p, end) 交集。 */
static void table_apply(region_table_t *fresh, const region_table_t *old, gaddr_t p, gaddr_t end,
                        region_change_t change)
{
    fresh->count = 0;
    gaddr_t cursor = p; /* ADD / TRACK：下一个尚未覆盖的缺口起点 */
    bool fills = change.edit == REGION_EDIT_ADD || change.edit == REGION_EDIT_TRACK;
    for (size_t i = 0; i < old->count; i++) {
        region_info_t block = old->blocks[i];
        gaddr_t block_end = block.base + block.size;
        if (block_end <= p || block.base >= end) {
            if (fills && block.base >= end && cursor < end) {
                table_append(fresh, (region_info_t){cursor, end - cursor, change.x, change.x, change.host_x});
                cursor = end;
            }
            table_append(fresh, block);
            continue;
        }
        /* 交集前段保留原状态。 */
        if (block.base < p) {
            region_info_t head = block;
            head.size = p - block.base;
            table_append(fresh, head);
        }
        gaddr_t inner_base = block.base > p ? block.base : p;
        gaddr_t inner_end = block_end < end ? block_end : end;
        if (fills && cursor < inner_base) {
            table_append(fresh, (region_info_t){cursor, inner_base - cursor, change.x, change.x, change.host_x});
        }
        region_info_t inner = block;
        inner.base = inner_base;
        inner.size = inner_end - inner_base;
        bool keep = true;
        switch (change.edit) {
        case REGION_EDIT_ADD:
            inner.current_x = change.x;
            inner.allocation_x = change.x;
            inner.host_x = false;
            break;
        case REGION_EDIT_PROTECT:
            inner.current_x = change.x;
            break;
        case REGION_EDIT_TRACK:
            /* track_code 按缺口提交；既有交集仍保持原状态。 */
            break;
        case REGION_EDIT_REMOVE:
            keep = false;
            break;
        }
        if (keep)
            table_append(fresh, inner);
        cursor = inner_end;
        /* 交集后段保留原状态。 */
        if (block_end > end) {
            region_info_t tail = block;
            tail.base = end;
            tail.size = block_end - end;
            table_append(fresh, tail);
        }
    }
    if (fills && cursor < end)
        table_append(fresh, (region_info_t){cursor, end - cursor, change.x, change.x, change.host_x});
}

static size_t table_capacity(size_t count, region_edit_t edit)
{
    switch (edit) {
    case REGION_EDIT_ADD:
    case REGION_EDIT_PROTECT:
        return count + 2; /* 连续范围只有两端可以切开旧块。 */
    case REGION_EDIT_REMOVE:
        return count + 1;
    case REGION_EDIT_TRACK:
        return count * 2 + 1; /* N 个旧块之间及两端至多 N+1 个缺口。 */
    }
    __builtin_unreachable();
}

/* 容量在锁外分配；锁内发现当前表已增长到超过估计时释放锁、重新分配。 */
static void region_update(gaddr_t p, uint64_t size, region_change_t change)
{
    gaddr_t end = p + size;
    for (;;) {
        region_table_t *current = region_table_borrow();
        size_t capacity = table_capacity((size_t)current->count, change.edit);
        region_table_release();
        region_table_t *fresh = table_alloc(capacity);
        AcquireSRWLockExclusive(&region_lock);
        region_table_t *old = (region_table_t *)(uintptr_t)atomic_load_explicit(&region_current_table, memory_order_relaxed);
        if (table_capacity((size_t)old->count, change.edit) > capacity) {
            ReleaseSRWLockExclusive(&region_lock);
            common_free(fresh);
            continue;
        }
        table_apply(fresh, old, p, end, change);
        atomic_store_explicit(&region_current_table, (region_owner_word_t)(uintptr_t)fresh, memory_order_seq_cst);
        atomic_fetch_add_explicit(&region_version, 1, memory_order_release);
        old->retired_next = (region_owner_word_t)(uintptr_t)retired_tables;
        retired_tables = old;
        region_table_t *released = NULL;
        if (atomic_load_explicit(&region_readers, memory_order_seq_cst) == 0) {
            released = retired_tables;
            retired_tables = NULL;
        }
        ReleaseSRWLockExclusive(&region_lock);
        while (released != NULL) {
            region_table_t *next = (region_table_t *)(uintptr_t)released->retired_next;
            common_free(released);
            released = next;
        }
        return;
    }
}

void region_add(gaddr_t p, uint64_t n, bool x)
{
    region_update(p, n, (region_change_t){REGION_EDIT_ADD, x, false});
}

void region_protect(gaddr_t p, uint64_t n, bool x)
{
    region_update(p, n, (region_change_t){REGION_EDIT_PROTECT, x, false});
}

void region_remove(gaddr_t p, uint64_t n)
{
    region_update(p, n, (region_change_t){REGION_EDIT_REMOVE, false, false});
}

void region_decommit(void)
{
    atomic_fetch_add_explicit(&region_version, 1, memory_order_release);
}


region_info_t *region_snapshot(size_t *count)
{
    /* 写者锁内复制，保证与当前表一致；分配在锁外按估计容量，不足时重试。 */
    for (;;) {
        region_table_t *current = region_table_borrow();
        size_t capacity = (size_t)current->count + 1;
        region_table_release();
        region_info_t *out = common_alloc(capacity * sizeof(region_info_t));
        AcquireSRWLockShared(&region_lock);
        region_table_t *table = (region_table_t *)(uintptr_t)atomic_load_explicit(&region_current_table, memory_order_relaxed);
        if (table->count > capacity) {
            ReleaseSRWLockShared(&region_lock);
            common_free(out);
            continue;
        }
        for (size_t i = 0; i < table->count; i++)
            out[i] = table->blocks[i];
        *count = (size_t)table->count;
        ReleaseSRWLockShared(&region_lock);
        return out;
    }
}

void region_track(gaddr_t p, uint64_t n, bool host_x)
{
    region_update(p, n, (region_change_t){REGION_EDIT_TRACK, true, host_x});
}

#endif

#if defined(UC_WIN_NATIVE64)
extern void region_allocate_owner(uint64_t arguments);
#else
void region_allocate_owner(uint64_t arguments)
{
    region_arguments_t local = {0};
    common_copy_from_guest_required(&local, arguments, sizeof(local));
    bool x = local.executable != 0;
    if ((local.type & MEM_RESERVE) != 0) {
        region_add(local.base, local.size, x);
        runtime_cache_invalidate(local.base, local.size);
        return;
    }
    gaddr_t end = local.base + local.size;
    region_protect(local.base, local.size, x);
    for (gaddr_t p = local.base; p < end;) {
        region_info_t block = {0};
        if (region_lookup(p, &block)) {
            gaddr_t next = block.base + block.size;
            p = next < end ? next : end;
        } else {
            gaddr_t next = p + g_page_size;
            while (next < end && !region_lookup(next, &block))
                next += g_page_size;
            if (next > end)
                next = end;
            region_add(p, next - p, x);
            p = next;
        }
    }
    runtime_cache_invalidate(local.base, local.size);
}
#endif

void region_allocate_guest(gaddr_t base, uint64_t size, DWORD type, bool executable)
{
    region_arguments_t arguments = {.base = base, .size = size, .executable = executable, .type = type};
    context_call_host((uintptr_t)region_allocate_owner, (uintptr_t)&arguments);
}

#if defined(UC_WIN_NATIVE64)
extern void region_remove_owner(uint64_t arguments);
#else
void region_remove_owner(uint64_t arguments)
{
    region_arguments_t local = {0};
    common_copy_from_guest_required(&local, arguments, sizeof(local));
    region_remove(local.base, local.size);
}
#endif

void region_remove_guest(gaddr_t base, uint64_t size)
{
    region_arguments_t arguments = {.base = base, .size = size};
    context_call_host((uintptr_t)region_remove_owner, (uintptr_t)&arguments);
}

#if defined(UC_WIN_NATIVE64)
extern void region_decommit_owner(uint64_t arguments);
#else
void region_decommit_owner(uint64_t arguments)
{
    (void)arguments;
    region_decommit();
}
#endif

void region_decommit_guest(void)
{
    context_call_host((uintptr_t)region_decommit_owner, 0);
}
