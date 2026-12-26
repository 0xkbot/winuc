#ifndef WINUC_WOW64_REGION_H
#define WINUC_WOW64_REGION_H
#include "backend/runtime/memory/region.h"

#if defined(WINUC_WOW64_NATIVE)
extern void (NTAPI *wow64_amd64_rtl_acquire_lock)(SRWLOCK *);
extern void (NTAPI *wow64_amd64_rtl_release_lock)(SRWLOCK *);
#endif

#if defined(_WIN64)
/** @brief 建立本构建高表的初始版本。 */
void wow64_amd64_region_init(void);
/* 写入前调用者释放项目锁。AMD64 将低段经 PE32 所有者发布，高段直接发布。 */

/**
 * @brief 登记实际生效的受管范围。
 * @param address 起始地址。
 * @param size 范围字节数。
 * @param executable 当前及分配时的执行属性。
 */
void wow64_amd64_region_add(gaddr_t address, uint64_t size, region_execute_t executable);
/**
 * @brief 按 Windows 实际分配范围更新保留或提交的登记。
 * @param address 实际分配起址。
 * @param size 实际分配字节数。
 * @param type 系统 MEM_RESERVE 和 MEM_COMMIT 等分配类型。
 * @param executable 请求的执行属性。
 */
void wow64_amd64_region_allocate(gaddr_t address, uint64_t size, DWORD type, region_execute_t executable);
/**
 * @brief 更新范围内受管块当前执行属性。
 * @param address 实际改权起址。
 * @param size 实际改权字节数。
 * @param executable 更新的当前执行属性。
 */
void wow64_amd64_region_protect(gaddr_t address, uint64_t size, region_execute_t executable);
/**
 * @brief 在给定范围内登记需跟踪的可执行缺口。
 * @param address 实际范围起址。
 * @param size 范围字节数。
 * @param executable 用于登记的 GUEST 执行属性。
 * @param host_x Windows 页面是否仍有原生执行权限。
 */
void wow64_amd64_region_track(gaddr_t address, uint64_t size, region_execute_t executable, bool host_x);
/**
 * @brief 撤销实际释放或取消映射范围的受管登记。
 * @param address 实际移除起址。
 * @param size 实际移除字节数。
 */
void wow64_amd64_region_remove(gaddr_t address, uint64_t size);
/**
 * @brief 按起址查询对应受管表。
 * @param address 要查询的实际地址。
 * @param out 命中时接收独立的块属性。
 * @return 地址属于受管块时为真。
 */
bool wow64_amd64_region_lookup(gaddr_t address, region_info_t * out);
/**
 * @brief 按起址选表，查找区域块或相邻缺口。PE32 从此入口查询高地址。
 * @param address 查询起址。
 * @param limit 调用者给出的尾后地址上界。
 * @param out 命中时接收块属性。
 * @param stop 接收命中段或缺口的尾后地址，止于表界或 limit。
 * @return 起址属于受管块时为真。
 */
bool wow64_amd64_region_lookup_span(gaddr_t address, gaddr_t limit, region_info_t * out, gaddr_t * stop);
/**
 * @brief 取得系统页查询范围内 region 归属和执行属性连续的长度。
 * @param address 所选系统范围中的起址。
 * @param size 该起址至系统范围末端的最大字节数。
 * @param managed 接收起址是否受管。
 * @param current_x 接收当前执行属性，未命中时为 REGION_EXECUTE_NONE。
 * @return 连续区间的字节数，缺口也返回其连续长度。
 */
uint64_t wow64_amd64_region_access_segment(gaddr_t address, uint64_t size,
    bool * managed, region_execute_t * current_x);
/**
 * @brief 复制低表，按需要追加高表并按地址返回。
 * @param include_high 是否纳入高表范围。
 * @param count 接收有效记录数。
 * @return PE32 所有者或独立构建分配的数组，由调用方使用 common_free 释放。
 */
region_info_t * wow64_amd64_region_snapshot(bool include_high, uint64_t * count);
#else
/* 写入前调用者释放项目锁。PE32 调用交付高段，独立 AMD64 目标在两张表间分发。 */

/**
 * @brief 登记实际生效的受管范围。
 * @param address 起始地址。
 * @param size 范围字节数。
 * @param executable 当前及分配时的执行属性。
 */
void wow64_call_amd64_region_add(gaddr_t address, uint64_t size, region_execute_t executable);
/**
 * @brief 按 Windows 实际分配范围更新保留或提交的登记。
 * @param address 实际分配起址。
 * @param size 实际分配字节数。
 * @param type 系统 MEM_RESERVE 和 MEM_COMMIT 等分配类型。
 * @param executable 请求的执行属性。
 */
void wow64_call_amd64_region_allocate(gaddr_t address, uint64_t size, DWORD type, region_execute_t executable);
/**
 * @brief 更新范围内受管块当前执行属性。
 * @param address 实际改权起址。
 * @param size 实际改权字节数。
 * @param executable 更新的当前执行属性。
 */
void wow64_call_amd64_region_protect(gaddr_t address, uint64_t size, region_execute_t executable);
/**
 * @brief 在给定范围内登记需跟踪的可执行缺口。
 * @param address 实际范围起址。
 * @param size 范围字节数。
 * @param executable 用于登记的 GUEST 执行属性。
 * @param host_x Windows 页面是否仍有原生执行权限。
 */
void wow64_call_amd64_region_track(gaddr_t address, uint64_t size, region_execute_t executable, bool host_x);
/**
 * @brief 撤销实际释放或取消映射范围的受管登记。
 * @param address 实际移除起址。
 * @param size 实际移除字节数。
 */
void wow64_call_amd64_region_remove(gaddr_t address, uint64_t size);
/**
 * @brief 按起址查询对应受管表。
 * @param address 要查询的实际地址。
 * @param out 命中时接收独立的块属性。
 * @return 地址属于受管块时为真。
 */
bool wow64_call_amd64_region_lookup(gaddr_t address, region_info_t * out);
/**
 * @brief 按起址选表，查找区域块或相邻缺口。PE32 从此入口查询高地址。
 * @param address 查询起址。
 * @param limit 调用者给出的尾后地址上界。
 * @param out 命中时接收块属性。
 * @param stop 接收命中段或缺口的尾后地址，止于表界或 limit。
 * @return 起址属于受管块时为真。
 */
bool wow64_call_amd64_region_lookup_span(gaddr_t address, gaddr_t limit, region_info_t * out, gaddr_t * stop);
/**
 * @brief 复制低表，按需要追加高表并按地址返回。
 * @param include_high 是否纳入高表范围。
 * @param count 接收有效记录数。
 * @return PE32 所有者或独立构建分配的数组，由调用方使用 common_free 释放。
 */
region_info_t * wow64_call_amd64_region_snapshot(bool include_high, uint64_t * count);
#endif

/**
 * @brief 复制所属表的可见范围并给调用方留出拼接尾部。
 * @param include_high 是否纳入该表的高地址范围。
 * @param tail_count 为调用方借用的另一表版本预留的尾部条目数。
 * @param count 接收已经复制的有效记录数。
 * @return 调用方负责释放的独立数组。
 */
region_info_t * region_table_snapshot(bool include_high, uint64_t tail_count, uint64_t * count);

#endif
