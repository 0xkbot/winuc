#ifndef WINUC_MEMORY_QUERY_VIEW_H
#define WINUC_MEMORY_QUERY_VIEW_H

#if defined(WINUC_WOW64_NATIVE)
#include "backend/runtime/wow64/memory/region.h"
#define MEMORY_LOOKUP_SPAN wow64_native_region_lookup_span
#else
#include "backend/runtime/memory/memory.h"
#define MEMORY_LOOKUP_SPAN region_lookup_span
#endif

static DWORD memory_host_protection(DWORD protection)
{
    DWORD base = protection & 0xff;
    return (base & 0xf0 ? base >> 4 : base) |
        (protection & ~0xffu & ~PAGE_TARGETS_NO_UPDATE);
}

static DWORD memory_guest_protection(DWORD protection, bool executable)
{
    DWORD base = memory_host_protection(protection) & 0xff;
    return (executable ? base << 4 : base) | (protection & ~0xffu);
}

static void memory_query_view(MEMORY_BASIC_INFORMATION *info)
{
    if (info->State == MEM_FREE) return;
    DWORD protect = info->Protect;
    DWORD allocation = info->AllocationProtect;
    gaddr_t start = (uintptr_t)info->BaseAddress;
    gaddr_t end = start + info->RegionSize;
    uint64_t page_mask = (uint64_t)g_page_size - 1;
    region_info_t first = {0};
    gaddr_t stop = 0;
    bool owned = MEMORY_LOOKUP_SPAN(start, end, &first, &stop);
    DWORD visible = owned ? memory_guest_protection(protect, first.current_x) : protect;
    DWORD allocated = owned ? memory_guest_protection(memory_host_protection(allocation), first.allocation_x) : allocation;
    info->Protect = visible;
    info->AllocationProtect = allocated;

    for (gaddr_t cursor = (stop + page_mask) & ~page_mask; cursor < end;
        cursor = (stop + page_mask) & ~page_mask) {
        region_info_t item = {0};
        bool managed = MEMORY_LOOKUP_SPAN(cursor, end, &item, &stop);
        DWORD current = managed ? memory_guest_protection(protect, item.current_x) : protect;
        DWORD original = managed ? memory_guest_protection(memory_host_protection(allocation), item.allocation_x) : allocation;
        if (managed != owned || current != visible || original != allocated) {
            info->RegionSize = (SIZE_T)(cursor - start);
            break;
        }
    }
}

#undef MEMORY_LOOKUP_SPAN
#endif
