#ifndef WINUC_REGION_TABLE_H
#define WINUC_REGION_TABLE_H
#include "backend/common/common.h"
#include "backend/runtime/memory/region.h"

/* 表所有者共享不可变区间索引的读写算法，持有各自的发布根和回收链。 */
#define REGION_LOW_LIMIT (UINT64_C(1) << 32)

#if !defined(WINUC_WOW64_NATIVE)
#define REGION_TABLE_ALLOC common_alloc
#define REGION_TABLE_FREE common_free
#define REGION_TABLE_LOCK AcquireSRWLockExclusive
#define REGION_TABLE_UNLOCK ReleaseSRWLockExclusive
#endif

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
/** @brief 在登记读者后借用已发布低表，可在 VEH 中使用。
 * @return 有效至配对的 region_low_release 调用的只读索引。
 */
static inline const region_index_t * region_low_borrow(void)
{
    atomic_fetch_add(&region_low_publication.readers, 1);
    return (const void *)(uintptr_t)atomic_load(&region_low_publication.address);
}

/** @brief 结束一次低表借用以允许写方回收已退役索引。 */
static inline void region_low_release(void)
{
    atomic_fetch_sub(&region_low_publication.readers, 1);
}
#endif

#if defined(REGION_LOW_OWNER)
region_low_publication_t region_low_publication;
#define REGION_TABLE_BORROW region_low_borrow
#define REGION_TABLE_RELEASE region_low_release
#define REGION_TABLE_READERS region_low_publication.readers

/** @brief 发布本表所有者初次构造的索引。
 * @param table 初始表，发布后由表所有者管理。
 */
static void table_initial_publish(region_table_t * table)
{
    atomic_store(&region_low_publication.address, (uint32_t)(uintptr_t)&table->index);
}

/** @brief 当已借用索引仍为当前索引时发布新表。
 * @param old 本次编辑依据的只读旧索引。
 * @param fresh 待发布的新表，成功时移交给表所有者。
 * @return 成功换入 fresh 时为 true。
 */
static bool table_publish(const region_index_t * old, region_table_t * fresh)
{
    uint32_t expected = (uint32_t)(uintptr_t)old;
    return atomic_compare_exchange_strong(&region_low_publication.address, &expected,
        (uint32_t)(uintptr_t)&fresh->index);
}
#else
static _Atomic(const region_index_t *) region_current_index;
static _Atomic(uint64_t) region_readers;
#define REGION_TABLE_READERS region_readers
#define REGION_TABLE_BORROW region_table_borrow
#define REGION_TABLE_RELEASE region_table_release

/** @brief 登记读者并借用本表当前发布的索引。
 * @return 有效至配对的 REGION_TABLE_RELEASE 调用的只读索引。
 */
static inline const region_index_t * region_table_borrow(void)
{
    atomic_fetch_add(&REGION_TABLE_READERS, 1);
    return atomic_load(&region_current_index);
}

/** @brief 归还本表的读者引用，允许写方随后回收。 */
static inline void region_table_release(void)
{
    atomic_fetch_sub(&REGION_TABLE_READERS, 1);
}

/** @brief 发布本表所有者初次构造的索引。
 * @param table 初始表，发布后由表所有者管理。
 */
static void table_initial_publish(region_table_t * table)
{
    atomic_store(&region_current_index, &table->index);
}

/** @brief 当已借用索引仍为当前索引时发布新表。
 * @param old 本次编辑依据的只读旧索引。
 * @param fresh 待发布的新表，成功时移交给表所有者。
 * @return 成功换入 fresh 时为 true。
 */
static bool table_publish(const region_index_t * old, region_table_t * fresh)
{
    return atomic_compare_exchange_strong(&region_current_index, &old, &fresh->index);
}
#endif

static SRWLOCK region_lock = SRWLOCK_INIT;
static region_table_t * retired;

/** @brief 裁出请求范围落在 4 GiB 以下的部分。
 * @param address 范围起始地址。
 * @param size 原范围的字节数。
 * @return 低表负责的字节数，起始地址位于高表时为零。
 */
static inline uint64_t region_low_size(gaddr_t address, uint64_t size)
{
    if (address >= REGION_LOW_LIMIT) return 0;
    uint64_t remaining = REGION_LOW_LIMIT - address;
    return size < remaining ? size : remaining;
}

/* 拓扑写调用直接传入实际动作 edit、范围及 executable/host_x。edit 只选择同一范围算法的分支，
 * executable/host_x 只决定本次交集或缺口的输出，不构造额外请求对象，也不进入长期表。 */
typedef enum region_edit {
    REGION_EDIT_ADD,        /* 将请求范围覆盖为新登记块，包括已有交集与缺口。 */
    REGION_EDIT_PROTECT,    /* 既有交集块的 current_x */
    REGION_EDIT_COMMIT_X,   /* 仅提交且带 X，在本表同一版本中更新交集并登记缺口。 */
    REGION_EDIT_TRACK,      /* 缺口登记为带 X 块；既有交集保留原状态 */
    REGION_EDIT_REMOVE,     /* 删除交集 */
} region_edit_t;

/** @brief 二分定位覆盖查询地址或位于其后的首块。
 * @param index 调用方在本次查找中借用的只读表。
 * @param address 待定位地址。
 * @return 块的下标，无后续块时等于表项数。
 */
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

/** @brief 在已借用的索引内求当前块或缺口边界。
 * @param index 当前只读索引。
 * @param address 要查询的起始地址。
 * @param limit 调用方允许的排他上界。
 * @param out 命中时接收块的值副本。
 * @param stop 接收截短后的区间排他边界。
 * @return address 在已登记块内时为 true。
 */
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

/** @brief 在一次借用期间完成本表的区间归属查询。
 * @param address 起始地址。
 * @param limit 排他上界。
 * @param out 命中时接收块的值副本。
 * @param stop 接收当前块或缺口的排他边界。
 * @return 命中受管块时为 true。
 */
static bool table_lookup_span(gaddr_t address, gaddr_t limit, region_info_t * out, gaddr_t * stop)
{
    const region_index_t * index = REGION_TABLE_BORROW();
    bool managed = region_index_lookup_span(index, address, limit, out, stop);
    REGION_TABLE_RELEASE();
    return managed;
}

/** @brief 为构造下一版本 region 表取得零初始化存储。
 * @param capacity 待分配的块容量。
 * @return 由构造者持有的表，发布成功时移交。
 */
static region_table_t * table_alloc(uint64_t capacity)
{
    return REGION_TABLE_ALLOC(sizeof(region_table_t) + capacity * sizeof(region_info_t));
}

/** @brief 将按地址推进的区块追加到新表，并合并属性完全一致的相邻块。
 * @param table 尚未发布的可写索引。
 * @param block 本次完成的区间与执行属性。
 */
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

/** @brief 按编辑可能产生的区间分割取得所需块容量上界。
 * @param count 编辑前表中的块数。
 * @param edit 影响分割和填充缺口方式的编辑类型。
 * @return 可容纳构造结果的块数。
 */
static uint64_t table_capacity(uint64_t count, region_edit_t edit)
{
    switch (edit) {
    case REGION_EDIT_ADD: case REGION_EDIT_PROTECT: return count + 2;
    case REGION_EDIT_COMMIT_X: case REGION_EDIT_TRACK: return count * 2 + 1;
    case REGION_EDIT_REMOVE: return count + 1;
    }
    __builtin_unreachable();
}

/** @brief 从已借用的只读索引构造应用指定编辑后的新索引。
 * @param fresh 未发布的可写索引。
 * @param old 本轮编辑读取的旧索引。
 * @param address 编辑起始地址。
 * @param end 编辑排他终点。
 * @param edit 指定如何处理交集与缺口。
 * @param executable 本次写入的样本执行分类。
 * @param host_x 新登记块是否保留真实 X。
 */
static void table_apply(region_index_t * fresh, const region_index_t * old,
    gaddr_t address, gaddr_t end, region_edit_t edit, region_execute_t executable, bool host_x)
{
    gaddr_t cursor = address;
    bool fill_gaps = edit == REGION_EDIT_ADD || edit == REGION_EDIT_COMMIT_X || edit == REGION_EDIT_TRACK;
    for (uint64_t i = 0; i < old->count; ++i) {
        region_info_t block = old->blocks[i];
        gaddr_t finish = block.base + block.size;
        if (finish <= address) { table_append(fresh, block); continue; }
        if (block.base >= end) {
            if (cursor < end && fill_gaps)
                table_append(fresh, (region_info_t){cursor, end - cursor, executable, executable, host_x});
            cursor = end;
            table_append(fresh, block);
            continue;
        }
        if (block.base < address)
            table_append(fresh, (region_info_t){block.base, address - block.base,
                block.current_x, block.allocation_x, block.host_x});
        gaddr_t begin = block.base > address ? block.base : address;
        gaddr_t stop = finish < end ? finish : end;
        if (cursor < begin && fill_gaps)
            table_append(fresh, (region_info_t){cursor, begin - cursor, executable, executable, host_x});
        region_info_t intersection = {begin, stop - begin,
            block.current_x, block.allocation_x, block.host_x};
        switch (edit) {
        case REGION_EDIT_ADD:
            intersection.current_x = executable; intersection.allocation_x = executable;
            intersection.host_x = host_x;
            table_append(fresh, intersection);
            break;
        case REGION_EDIT_PROTECT:
        case REGION_EDIT_COMMIT_X:
            intersection.current_x = executable;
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
        table_append(fresh, (region_info_t){cursor, end - cursor, executable, executable, host_x});
}

/** @brief 构造并发布完成指定范围编辑的新版本，回收已无借用的旧版本。
 * @param address 编辑起始地址。
 * @param size 编辑范围的字节数。
 * @param edit 要执行的区间编辑。
 * @param executable 供该编辑使用的执行分类。
 * @param host_x 供新增块使用的真实 X 保留属性。
 */
static void region_update(gaddr_t address, uint64_t size, region_edit_t edit, region_execute_t executable, bool host_x)
{
    while (true) {
        const region_index_t * old = REGION_TABLE_BORROW();
        region_table_t * fresh = table_alloc(table_capacity(old->count, edit));
        table_apply(&fresh->index, old, address, address + size, edit, executable, host_x);
        REGION_TABLE_LOCK(&region_lock);
        bool published = table_publish(old, fresh);
        if (published) {
            region_table_t * table = (region_table_t *)((const BYTE *)old - offsetof(region_table_t, index));
            table->retired_next = retired;
            retired = table;
        }
        REGION_TABLE_RELEASE();
        region_table_t * reclaim = NULL;
        if (atomic_load(&REGION_TABLE_READERS) == 0) { reclaim = retired; retired = NULL; }
        REGION_TABLE_UNLOCK(&region_lock);
        while (reclaim) {
            region_table_t * next = reclaim->retired_next;
            REGION_TABLE_FREE(reclaim); reclaim = next;
        }
        if (published) return;
        REGION_TABLE_FREE(fresh);
    }
}

/** @brief 将 Windows 保留或提交事实转换为本表的编辑动作。
 * @param address 实际分配范围起始地址。
 * @param size 实际分配的字节数。
 * @param type Windows 分配标志，MEM_RESERVE 决定是否重建归属。
 * @param executable 申请分配时的执行分类。
 */
static void table_allocate_range(gaddr_t address, uint64_t size, DWORD type, region_execute_t executable)
{
    region_edit_t edit = type & MEM_RESERVE ? REGION_EDIT_ADD
        : executable != REGION_EXECUTE_NONE ? REGION_EDIT_COMMIT_X : REGION_EDIT_PROTECT;
    region_update(address, size, edit, executable, false);
}

/** @brief 按相邻块的当前执行分类确定可在同一访存视图中消费的长度。
 * @param address 查询起始地址。
 * @param size 调用方允许的最大字节数。
 * @param managed 接收起始地址的受管归属。
 * @param current_x 接收起点的执行分类，缺口为 REGION_EXECUTE_NONE。
 * @return 同一受管归属和执行分类的连续字节数。
 */
static uint64_t table_access_segment(gaddr_t address, uint64_t size,
    bool * managed, region_execute_t * current_x)
{
    const region_index_t * table = REGION_TABLE_BORROW();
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
    REGION_TABLE_RELEASE();
    return length;
}

#endif
