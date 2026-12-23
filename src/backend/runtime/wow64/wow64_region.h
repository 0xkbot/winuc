#ifndef WINUC_WOW64_REGION_H
#define WINUC_WOW64_REGION_H
#include "../memory/memory.h"

/* Initialize after the low table. Range edits split at 4 GiB and update
 * metadata only. Call from HOST without a project lock. */
void wow64_region_init(void);
void wow64_region_add(gaddr_t p, uint64_t n, bool x);
void wow64_region_allocate(gaddr_t p, uint64_t n, DWORD type, bool x);
void wow64_region_protect(gaddr_t p, uint64_t n, bool x);
void wow64_region_track(gaddr_t p, uint64_t n, bool host_x);
void wow64_region_remove(gaddr_t p, uint64_t n);
/* 显式查询按地址选表，命中时按值复制。连续长度含缺口，均止于本表边界。 */
bool wow64_region_lookup(gaddr_t p, region_info_t * out);
uint64_t wow64_region_access_segment(gaddr_t address, uint64_t size,
    bool * managed, bool * current_x);
/* amd64 只控制是否追加高表。返回独立的有序副本，调用方用 common_free 释放。 */
region_info_t * wow64_region_snapshot(bool amd64, uint64_t * count);
/* The table owner copies its visible ranges and leaves tail_count slots for
 * the caller to append while it holds the other table's version. */
region_info_t * region_table_snapshot(bool amd64, uint64_t tail_count, uint64_t * count);

#endif
