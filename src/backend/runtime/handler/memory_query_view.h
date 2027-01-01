#ifndef WINUC_MEMORY_QUERY_VIEW_H
#define WINUC_MEMORY_QUERY_VIEW_H

#include "backend/runtime/memory/memory.h"

#if defined(WINUC_WOW64_NATIVE)
#include "backend/runtime/wow64/memory/region.h"
#define MEMORY_LOOKUP_SPAN wow64_amd64_region_lookup_span
#else
#define MEMORY_LOOKUP_SPAN region_lookup_span
#endif

/**
 * @brief 用 region 元数据还原 GUEST 可见保护，并在归属或可见属性首次变化时收短区段。
 * @param[in,out] info 当前进程成功查询得到的本 ABI 基本内存信息。
 */
static void memory_query_view(MEMORY_BASIC_INFORMATION *info)
{
    if (info->State == MEM_FREE) return;
    DWORD protect = info->Protect;
    DWORD allocation = info->AllocationProtect;
    gaddr_t start = (uintptr_t)info->BaseAddress;
    gaddr_t end = start + info->RegionSize;
    uint64_t page_mask = (uint64_t)common_page_size - 1;
    region_info_t first = {0};
    gaddr_t stop = 0;
    bool owned = MEMORY_LOOKUP_SPAN(start, end, &first, &stop);
    DWORD visible = owned && !(protect & PAGE_NOACCESS)
        ? memory_guest_protection(protect, first.current_x) : protect;
    DWORD allocated = owned ? memory_guest_protection(allocation & ~PAGE_TARGETS_NO_UPDATE, first.allocation_x) : allocation;
    info->Protect = visible;
    info->AllocationProtect = allocated;

    for (gaddr_t cursor = (stop + page_mask) & ~page_mask; cursor < end;
        cursor = (stop + page_mask) & ~page_mask) {
        region_info_t item = {0};
        bool managed = MEMORY_LOOKUP_SPAN(cursor, end, &item, &stop);
        DWORD current = managed && !(protect & PAGE_NOACCESS)
            ? memory_guest_protection(protect, item.current_x) : protect;
        DWORD original = managed ? memory_guest_protection(allocation & ~PAGE_TARGETS_NO_UPDATE, item.allocation_x) : allocation;
        if (managed != owned || current != visible || original != allocated) {
            info->RegionSize = (SIZE_T)(cursor - start);
            break;
        }
    }
}

#undef MEMORY_LOOKUP_SPAN
/* The current ABI supplies the query and handles actual system failures. */
static inline bool memory_flush_entire(gaddr_t address, uint64_t size,
    void (*query)(gaddr_t, MEMORY_BASIC_INFORMATION *))
{
    if (!address) return true;
    for (gaddr_t cursor = address, end = address + size; cursor < end;) {
        MEMORY_BASIC_INFORMATION info = {0};
        query(cursor, &info);
        if (info.Type == MEM_IMAGE || info.Type == MEM_MAPPED) return true;
        cursor = (uintptr_t)info.BaseAddress + info.RegionSize;
    }
    return false;
}

#endif
