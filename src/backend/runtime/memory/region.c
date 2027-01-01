#include "backend/runtime/wow64/memory/region.h"
#include <stdatomic.h>
#include <string.h>
#include "backend/common/common.h"
#include "backend/runtime/memory/region.h"

#if !defined(_WIN64)
#define REGION_LOW_OWNER
#endif
#include "region_table.h"

#if !defined(_WIN64)
#define REGION_LOCAL(name) region_low_##name
#else
#define REGION_LOCAL(name) region_##name
#endif

/** @brief 分配空表并发布初始 region 索引。 */
void region_init(void) { table_initial_publish(table_alloc(0)); }
/** @brief 在当前编译单元持有的表内更新已有块的当前执行分类。
 * @param address 受影响范围起始地址。
 * @param size 字节数。
 * @param executable 新的当前执行分类。
 */
void REGION_LOCAL(protect)(gaddr_t address, uint64_t size, region_execute_t executable)
{ region_update(address, size, REGION_EDIT_PROTECT, executable, false); }
/** @brief 在当前表内覆盖登记指定范围。
 * @param address 受影响范围起始地址。
 * @param size 字节数。
 * @param executable 新块的当前和分配执行分类。
 */
void REGION_LOCAL(add)(gaddr_t address, uint64_t size, region_execute_t executable)
{ region_update(address, size, REGION_EDIT_ADD, executable, false); }
/** @brief 在当前表内登记范围的原有缺口。
 * @param address 受影响范围起始地址。
 * @param size 字节数。
 * @param executable 新块的执行分类。
 * @param host_x 是否保留真实页的执行权限。
 */
void REGION_LOCAL(track)(gaddr_t address, uint64_t size, region_execute_t executable, bool host_x)
{ region_update(address, size, REGION_EDIT_TRACK, executable, host_x); }
/** @brief 在当前表内删除指定范围的已登记部分。
 * @param address 受影响范围起始地址。
 * @param size 字节数。
 */
void REGION_LOCAL(remove)(gaddr_t address, uint64_t size)
{ region_update(address, size, REGION_EDIT_REMOVE, REGION_EXECUTE_NONE, false); }
/** @brief 在当前表内完成实际保留或提交的登记。
 * @param address 实际分配范围起始地址。
 * @param size 实际分配的字节数。
 * @param type Windows 分配类型。
 * @param executable 请求的样本执行分类。
 */
void REGION_LOCAL(allocate)(gaddr_t address, uint64_t size, DWORD type, region_execute_t executable)
{
    table_allocate_range(address, size, type, executable);
}

/** @brief 在当前表内查找单个地址的 region。
 * @param address 待查询地址。
 * @param out 命中时接收值副本。
 * @return 地址位于受管块时为 true。
 */
#if !defined(_WIN64)
static
#endif
bool REGION_LOCAL(lookup)(gaddr_t address, region_info_t * out)
{
    gaddr_t stop = 0;
    return table_lookup_span(address, address + 1, out, &stop);
}

/** @brief 查询同一当前执行分类的访存区间，PE32 路径截短在低表边界。
 * @param address 查询起始地址。
 * @param size 可消费的最大字节数。
 * @param managed 接收首址是否落在已登记区段。
 * @param current_x 接收首址对应的当前执行分类。
 * @return 本轮连续视图的字节长度。
 */
uint64_t region_access_segment(gaddr_t address, uint64_t size,
    bool * managed, region_execute_t * current_x)
{
#if !defined(_WIN64)
    size = region_low_size(address, size);
#endif
    return table_access_segment(address, size, managed, current_x);
}

#if defined(_WIN64)
/** @brief 在 PE32+ 的单表内定位当前受管块或缺口的可消费区间。
 * @param address 本次查询起始地址。
 * @param limit 调用方指定的排他上界。
 * @param out 命中时接收当前块副本。
 * @param stop 接收区间的排他终点。
 * @return 命中已登记块时为 true。
 */
bool region_lookup_span(gaddr_t address, gaddr_t limit, region_info_t * out, gaddr_t * stop)
{
    return table_lookup_span(address, limit, out, stop);
}
#endif

/** @brief 在表借用期间复制可见区段，并为调用方预留拼接空间。
 * @param include_high 是否复制 4 GiB 及以上区间。
 * @param tail_count 复制结果之后预留的额外块数。
 * @param count 接收已复制的块数，不含尾部容量。
 * @return 调用方持有、使用 common_free 释放的数组。
 */
region_info_t * region_table_snapshot(bool include_high, uint64_t tail_count, uint64_t * count)
{
    const region_index_t * table = REGION_TABLE_BORROW();
    uint64_t whole = include_high ? table->count : region_lower_bound(table, REGION_LOW_LIMIT);
    bool partial = whole < table->count && table->blocks[whole].base < REGION_LOW_LIMIT;
    *count = whole + partial;
    region_info_t * copy = common_alloc((*count + tail_count) * sizeof(*copy));
    memcpy(copy, table->blocks, (size_t)(*count * sizeof(*copy)));
    REGION_TABLE_RELEASE();
    if (partial) copy[whole].size = REGION_LOW_LIMIT - copy[whole].base;
    return copy;
}

#if !defined(_WIN64)
/** @brief 在 PE32 中按 4 GiB 边界将新范围分别登记到低表和高表。
 * @param address 新范围起始地址。
 * @param size 需要登记的字节数。
 * @param executable 新块的当前与分配执行分类。
 */
void region_add(gaddr_t address, uint64_t size, region_execute_t executable)
{
    uint64_t low = region_low_size(address, size);
    if (address < REGION_LOW_LIMIT) region_low_add(address, low, executable);
    if (low < size) wow64_call_amd64_region_add(address + low, size - low, executable);
}

/** @brief 在 PE32 中将实际保留或提交交给所跨越的 region 表。
 * @param address 实际分配范围起始地址。
 * @param size 实际分配的字节数。
 * @param type Windows 分配类型。
 * @param executable 本次请求的样本执行分类。
 */
void region_allocate(gaddr_t address, uint64_t size, DWORD type, region_execute_t executable)
{
    uint64_t low = region_low_size(address, size);
    if (address < REGION_LOW_LIMIT) region_low_allocate(address, low, type, executable);
    if (low < size) wow64_call_amd64_region_allocate(address + low, size - low, type, executable);
}

/** @brief 在 PE32 中把改权覆盖到的低表和高表交集分别更新。
 * @param address 系统实际改权首址。
 * @param size 改权范围的字节数。
 * @param executable 新的当前执行分类。
 */
void region_protect(gaddr_t address, uint64_t size, region_execute_t executable)
{
    uint64_t low = region_low_size(address, size);
    if (address < REGION_LOW_LIMIT) region_low_protect(address, low, executable);
    if (low < size) wow64_call_amd64_region_protect(address + low, size - low, executable);
}

/** @brief 在 PE32 中将范围内低表和高表的缺口分别登记。
 * @param address 要跟踪的起始地址。
 * @param size 要跟踪的字节数。
 * @param executable 新登记块的当前与分配执行分类。
 * @param host_x 新登记块是否保留真实 X。
 */
void region_track(gaddr_t address, uint64_t size, region_execute_t executable, bool host_x)
{
    uint64_t low = region_low_size(address, size);
    if (address < REGION_LOW_LIMIT) region_low_track(address, low, executable, host_x);
    if (low < size) wow64_call_amd64_region_track(address + low, size - low, executable, host_x);
}

/** @brief 在 PE32 中从释放范围跨越的各表移除现有重叠块。
 * @param address 移除范围起始地址。
 * @param size 要移除的字节数。
 */
void region_remove(gaddr_t address, uint64_t size)
{
    uint64_t low = region_low_size(address, size);
    if (address < REGION_LOW_LIMIT) region_low_remove(address, low);
    if (low < size) wow64_call_amd64_region_remove(address + low, size - low);
}

/** @brief 在 PE32 中按地址所属的高低表取得受管信息。
 * @param address 待查询的真实地址。
 * @param out 命中时接收块的值副本。
 * @return 找到包含 address 的块时为 true。
 */
bool region_lookup(gaddr_t address, region_info_t * out)
{
    return address >= REGION_LOW_LIMIT ? wow64_call_amd64_region_lookup(address, out) : region_low_lookup(address, out);
}

/** @brief 定位当前块或缺口的可消费区间，PE32 路径按首址选择高低表。
 * @param address 本次查询起始地址。
 * @param limit 调用方指定的排他上界。
 * @param out 命中时接收当前块副本。
 * @param stop 接收区间的排他终点。
 * @return 命中已登记块时为 true。
 */
bool region_lookup_span(gaddr_t address, gaddr_t limit, region_info_t * out, gaddr_t * stop)
{
    if (address >= REGION_LOW_LIMIT) return wow64_call_amd64_region_lookup_span(address, limit, out, stop);
    return table_lookup_span(address, address + region_low_size(address, limit - address), out, stop);
}

#endif

/** @brief 按当前 GUEST 枚举范围取得地址顺序的 region 副本。
 * @param include_high 是否包含超出低表边界的部分。
 * @param count 接收复制的块数。
 * @return 由调用方用 common_free 释放的副本数组。
 */
region_info_t * region_snapshot(bool include_high, uint64_t * count)
{
#if !defined(_WIN64)
    if (include_high) return wow64_call_amd64_region_snapshot(count);
#endif
    return region_table_snapshot(include_high, 0, count);
}
