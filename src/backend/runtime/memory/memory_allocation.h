#ifndef WINUC_MEMORY_ALLOCATION_H
#define WINUC_MEMORY_ALLOCATION_H

typedef struct allocation_range {
    NTSTATUS status;
    gaddr_t base;
    uint64_t size;
} allocation_range_t;

/* 使用本编译单元的 NtQueryVirtualMemory，交付当前进程内同一分配的连续区段及查询结果。 */
static allocation_range_t memory_allocation_range(gaddr_t address)
{
    HANDLE process = MEMORY_ALLOCATION_PROCESS;
    MEMORY_BASIC_INFORMATION info = {0};
    allocation_range_t range = {
        .status = MEMORY_ALLOCATION_QUERY(process, (void *)(uintptr_t)address,
            MemoryBasicInformation, &info, sizeof(info), NULL),
    };
    if (!NT_SUCCESS(range.status) || info.State == MEM_FREE) return range;

    range.base = (uintptr_t)info.AllocationBase;
    gaddr_t cursor = range.base;
    if ((uintptr_t)info.BaseAddress != cursor)
        range.status = MEMORY_ALLOCATION_QUERY(process, (void *)(uintptr_t)cursor,
            MemoryBasicInformation, &info, sizeof(info), NULL);
    while (NT_SUCCESS(range.status) && (uintptr_t)info.AllocationBase == range.base) {
        cursor = (uintptr_t)info.BaseAddress + info.RegionSize;
        range.size = cursor - range.base;
        range.status = MEMORY_ALLOCATION_QUERY(process, (void *)(uintptr_t)cursor,
            MemoryBasicInformation, &info, sizeof(info), NULL);
    }
    return range;
}

#undef MEMORY_ALLOCATION_PROCESS
#undef MEMORY_ALLOCATION_QUERY
#endif
