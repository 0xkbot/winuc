#ifndef WINUC_WOW64_REGION_H
#define WINUC_WOW64_REGION_H
#include "backend/runtime/memory/memory.h"

#if defined(WINUC_WOW64_NATIVE)
void wow64_native_region_init(void);
/* AMD64 writes publish the low part through its PE32 owner and the high part locally. */
void wow64_native_region_add(gaddr_t p, uint64_t n, region_execute_t x);
void wow64_native_region_allocate(gaddr_t p, uint64_t n, DWORD type, region_execute_t x);
void wow64_native_region_protect(gaddr_t p, uint64_t n, region_execute_t x);
void wow64_native_region_track(gaddr_t p, uint64_t n, region_execute_t x, bool host_x);
void wow64_native_region_remove(gaddr_t p, uint64_t n);
bool wow64_native_region_lookup(gaddr_t p, region_info_t * out);
/* Selects by address and stops at the table boundary or limit. Copies out
 * only on a hit. The PE32 carrier calls this for high addresses. */
bool wow64_native_region_lookup_span(gaddr_t address, gaddr_t limit, region_info_t * out, gaddr_t * stop);
/* Local AMD64 high-table query within the system range selected for the view. */
uint64_t wow64_native_region_access_segment(gaddr_t address, uint64_t size,
    bool * managed, region_execute_t * current_x);
region_info_t * wow64_native_region_snapshot(bool include_high, uint64_t * count);
#else
/* Standalone AMD64 region target. PE32 initializes its high table through
 * wow64_native_region_init during the AMD64 initialization call. */
#if defined(_WIN64)
void wow64_region_init(void);
#endif
/* PE32 callers deliver the high part. The standalone AMD64 target
 * dispatches both parts locally. Call without a project lock. */
void wow64_region_add(gaddr_t p, uint64_t n, region_execute_t x);
void wow64_region_allocate(gaddr_t p, uint64_t n, DWORD type, region_execute_t x);
void wow64_region_protect(gaddr_t p, uint64_t n, region_execute_t x);
void wow64_region_track(gaddr_t p, uint64_t n, region_execute_t x, bool host_x);
void wow64_region_remove(gaddr_t p, uint64_t n);
/* 命中时按值复制。PE32 查询高表，独立 AMD64 目标按地址选表。 */
bool wow64_region_lookup(gaddr_t p, region_info_t * out);
bool wow64_region_lookup_span(gaddr_t address, gaddr_t limit, region_info_t * out, gaddr_t * stop);
#if defined(_WIN64)
/* 独立 AMD64 双表目标的连续长度，含缺口，止于所选表边界。 */
uint64_t wow64_region_access_segment(gaddr_t address, uint64_t size,
    bool * managed, region_execute_t * current_x);
#endif
/* include_high 决定是否追加高表。返回独立的有序副本，调用方用 common_free 释放。 */
region_info_t * wow64_region_snapshot(bool include_high, uint64_t * count);
/* The table owner copies its visible ranges and leaves tail_count slots for
 * the caller to append while it holds the other table's version. */
region_info_t * region_table_snapshot(bool include_high, uint64_t tail_count, uint64_t * count);
#endif

#endif
