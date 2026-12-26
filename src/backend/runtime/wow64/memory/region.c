#include <stdatomic.h>
#include "backend/common/common.h"
#include "backend/runtime/memory/region.h"
#include "backend/runtime/wow64/common.h"

#if defined(WINUC_WOW64_NATIVE)
void wow64_call_x86_low_add(gaddr_t, uint64_t, region_execute_t);
void wow64_call_x86_low_allocate(gaddr_t, uint64_t, DWORD, region_execute_t);
void wow64_call_x86_low_protect(gaddr_t, uint64_t, region_execute_t);
void wow64_call_x86_low_track(gaddr_t, uint64_t, region_execute_t, bool);
void wow64_call_x86_low_remove(gaddr_t, uint64_t);
region_info_t * wow64_call_x86_low_snapshot(bool, uint64_t, uint64_t *);

#define REGION_TABLE_ALLOC wow64_amd64_alloc
#define REGION_TABLE_FREE wow64_amd64_free
#define REGION_TABLE_LOCK wow64_amd64_rtl_acquire_lock
#define REGION_TABLE_UNLOCK wow64_amd64_rtl_release_lock
#define REGION_LOW_ADD wow64_call_x86_low_add
#define REGION_LOW_ALLOCATE wow64_call_x86_low_allocate
#define REGION_LOW_PROTECT wow64_call_x86_low_protect
#define REGION_LOW_TRACK wow64_call_x86_low_track
#define REGION_LOW_REMOVE wow64_call_x86_low_remove
#define REGION_LOW_SNAPSHOT wow64_call_x86_low_snapshot
#else
#define REGION_LOW_ADD region_add
#define REGION_LOW_ALLOCATE region_allocate
#define REGION_LOW_PROTECT region_protect
#define REGION_LOW_TRACK region_track
#define REGION_LOW_REMOVE region_remove
#define REGION_LOW_SNAPSHOT region_table_snapshot
#endif
#include "region.h"

#include "backend/runtime/memory/region_table.h"

/** @brief 建立本构建高表的初始版本。 */
void wow64_amd64_region_init(void)
{
    table_initial_publish(table_alloc(0));
}

/**
 * @brief 登记实际生效的受管范围。
 * @param address 起始地址。
 * @param size 范围字节数。
 * @param executable 当前及分配时的执行属性。
 */
void wow64_amd64_region_add(gaddr_t address, uint64_t size, region_execute_t executable)
{
    uint64_t low = region_low_size(address, size);
    if (low) REGION_LOW_ADD(address, low, executable);
    if (low < size) region_update(address + low, size - low, REGION_EDIT_ADD, executable, false);
}

/**
 * @brief 按 Windows 实际分配范围更新保留或提交的登记。
 * @param address 实际分配起址。
 * @param size 实际分配字节数。
 * @param type 系统 MEM_RESERVE 和 MEM_COMMIT 等分配类型。
 * @param executable 请求的执行属性。
 */
void wow64_amd64_region_allocate(gaddr_t address, uint64_t size, DWORD type, region_execute_t executable)
{
    uint64_t low = region_low_size(address, size);
    if (low) REGION_LOW_ALLOCATE(address, low, type, executable);
    if (low < size) table_allocate_range(address + low, size - low, type, executable);
}

/**
 * @brief 更新范围内受管块当前执行属性。
 * @param address 实际改权起址。
 * @param size 实际改权字节数。
 * @param executable 更新的当前执行属性。
 */
void wow64_amd64_region_protect(gaddr_t address, uint64_t size, region_execute_t executable)
{
    uint64_t low = region_low_size(address, size);
    if (low) REGION_LOW_PROTECT(address, low, executable);
    if (low < size) region_update(address + low, size - low, REGION_EDIT_PROTECT, executable, false);
}

/**
 * @brief 在给定范围内登记需跟踪的可执行缺口。
 * @param address 实际范围起址。
 * @param size 范围字节数。
 * @param executable 用于登记的 GUEST 执行属性。
 * @param host_x Windows 页面是否仍有原生执行权限。
 */
void wow64_amd64_region_track(gaddr_t address, uint64_t size, region_execute_t executable, bool host_x)
{
    uint64_t low = region_low_size(address, size);
    if (low) REGION_LOW_TRACK(address, low, executable, host_x);
    if (low < size) region_update(address + low, size - low, REGION_EDIT_TRACK, executable, host_x);
}

/**
 * @brief 撤销实际释放或取消映射范围的受管登记。
 * @param address 实际移除起址。
 * @param size 实际移除字节数。
 */
void wow64_amd64_region_remove(gaddr_t address, uint64_t size)
{
    uint64_t low = region_low_size(address, size);
    if (low) REGION_LOW_REMOVE(address, low);
    if (low < size) region_update(address + low, size - low, REGION_EDIT_REMOVE, REGION_EXECUTE_NONE, false);
}

#if defined(WINUC_WOW64_NATIVE)
/**
 * @brief 借用 PE32 发布的低表版本完成一次 AMD64 范围查询。
 * @param address 低表查询起址。
 * @param limit 已限制于低表的尾后地址上界。
 * @param out 命中时按值交付块属性。
 * @param stop 接收本次连续段的尾后地址。
 * @return 起址命中受管块时为真。
 */
static bool wow64_low_lookup_span(gaddr_t address, gaddr_t limit, region_info_t * out, gaddr_t * stop)
{
    const region_index_t * index = region_low_borrow();
    bool found = region_index_lookup_span(index, address, limit, out, stop);
    region_low_release();
    return found;
}
#define REGION_LOW_LOOKUP_SPAN wow64_low_lookup_span
#else
#define REGION_LOW_LOOKUP_SPAN region_lookup_span
#endif

/**
 * @brief 按起址查询对应受管表。
 * @param address 要查询的实际地址。
 * @param out 命中时接收独立的块属性。
 * @return 地址属于受管块时为真。
 */
bool wow64_amd64_region_lookup(gaddr_t address, region_info_t * out)
{
    gaddr_t stop = 0;
    return wow64_amd64_region_lookup_span(address, address + 1, out, &stop);
}

/**
 * @brief 按起址选表，查找区域块或相邻缺口。PE32 从此入口查询高地址。
 * @param address 查询起址。
 * @param limit 调用者给出的尾后地址上界。
 * @param out 命中时接收块属性。
 * @param stop 接收命中段或缺口的尾后地址，止于表界或 limit。
 * @return 起址属于受管块时为真。
 */
bool wow64_amd64_region_lookup_span(gaddr_t address, gaddr_t limit, region_info_t * out, gaddr_t * stop)
{
    if (address < REGION_LOW_LIMIT)
        return REGION_LOW_LOOKUP_SPAN(address, address + region_low_size(address, limit - address), out, stop);
    return table_lookup_span(address, limit, out, stop);
}

/**
 * @brief 取得系统页查询范围内 region 归属和执行属性连续的长度。
 * @param address 所选系统范围中的起址。
 * @param size 该起址至系统范围末端的最大字节数。
 * @param managed 接收起址是否受管。
 * @param current_x 接收当前执行属性，未命中时为 REGION_EXECUTE_NONE。
 * @return 连续区间的字节数，缺口也返回其连续长度。
 */
uint64_t wow64_amd64_region_access_segment(gaddr_t address, uint64_t size,
    bool * managed, region_execute_t * current_x)
{
#if !defined(WINUC_WOW64_NATIVE)
    if (address < REGION_LOW_LIMIT)
        return region_access_segment(address, region_low_size(address, size), managed, current_x);
#endif
    return table_access_segment(address, size, managed, current_x);
}

/**
 * @brief 复制低表，按需要追加高表并按地址返回。
 * @param include_high 是否纳入高表范围。
 * @param count 接收有效记录数。
 * @return PE32 所有者或独立构建分配的数组，由调用方使用 common_free 释放。
 */
region_info_t * wow64_amd64_region_snapshot(bool include_high, uint64_t * count)
{
    if (!include_high) return REGION_LOW_SNAPSHOT(false, 0, count);

    const region_index_t * high = REGION_TABLE_BORROW();
    region_info_t * copy = REGION_LOW_SNAPSHOT(false, high->count, count);
    for (uint64_t i = 0; i < high->count; ++i)
        copy[*count + i] = high->blocks[i];
    *count += high->count;
    REGION_TABLE_RELEASE();
    return copy;
}
