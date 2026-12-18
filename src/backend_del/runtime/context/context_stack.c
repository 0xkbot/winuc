/* Actual stack section query, shared by the carrier and embedded AMD64 ABI. */
#include "context_native.h"

NTSTATUS context_stack_query(gaddr_t sp, uint64_t *base,
    uint64_t *limit, uint64_t *deallocation)
{
    MEMORY_BASIC_INFORMATION info = {0};
    NTSTATUS status = common_query_memory((const void *)(uintptr_t)sp, &info);
    if (status != 0)
        return status;
    *base = (uintptr_t)info.BaseAddress + info.RegionSize;
    *limit = (uintptr_t)info.BaseAddress;
    *deallocation = (uintptr_t)info.BaseAddress;
    if (info.State != MEM_FREE) {
        *deallocation = (uintptr_t)info.AllocationBase;
        uint64_t next = *deallocation;
        do {
            status = common_query_memory((const void *)(uintptr_t)next, &info);
            if (status != 0)
                return status;
            next = (uintptr_t)info.BaseAddress + info.RegionSize;
        } while (next <= sp);
        *limit = (uintptr_t)info.BaseAddress;
    }
    return 0;
}
