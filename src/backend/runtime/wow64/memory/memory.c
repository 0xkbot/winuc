#include "backend/runtime/wow64/native.h"
#include <string.h>
#include <intrin.h>

NTSTATUS wow64_native_query_memory(gaddr_t address, MEMORY_BASIC_INFORMATION64 * information)
{
    MEMORY_BASIC_INFORMATION result = {0};
    NTSTATUS status = wow64_nt_query_vm(WOW64_CURRENT_PROCESS, (void *)address,
        0, &result, sizeof(result), NULL);
    if (status >= 0) {
        *information = (MEMORY_BASIC_INFORMATION64){
            .BaseAddress = (uintptr_t)result.BaseAddress,
            .AllocationBase = (uintptr_t)result.AllocationBase,
            .AllocationProtect = result.AllocationProtect,
            .RegionSize = result.RegionSize,
            .State = result.State, .Protect = result.Protect, .Type = result.Type,
        };
    }
    return status;
}

NTSTATUS wow64_native_query_memory_segment(gaddr_t address, MEMORY_BASIC_INFORMATION64 * information,
    uint64_t * size, bool * managed, region_execute_t * current_x)
{
    NTSTATUS status = wow64_native_query_memory(address, information);
    if (status >= 0) {
        uint64_t length = information->RegionSize - (address - information->BaseAddress);
        *size = wow64_native_region_access_segment(address, length, managed, current_x);
    }
    return status;
}

NTSTATUS wow64_native_allocate_memory(gaddr_t * base, uint64_t * size, DWORD type, DWORD protection)
{
    PVOID allocation = (void *)*base;
    NTSTATUS status = wow64_nt_allocate_vm(WOW64_CURRENT_PROCESS, &allocation, 0,
        size, type, protection);
    if (status >= 0) *base = (uintptr_t)allocation;
    return status;
}

NTSTATUS wow64_native_protect_memory(gaddr_t * base, uint64_t * size, DWORD protection, DWORD * old)
{
    PVOID allocation = (void *)*base;
    NTSTATUS status = wow64_nt_protect_vm(WOW64_CURRENT_PROCESS, &allocation, size,
        protection, old);
    if (status >= 0) *base = (uintptr_t)allocation;
    return status;
}

NTSTATUS wow64_native_free_memory(gaddr_t * base, uint64_t * size, DWORD type)
{
    PVOID allocation = (void *)*base;
    NTSTATUS status = wow64_nt_free_vm(WOW64_CURRENT_PROCESS, &allocation, size, type);
    if (status >= 0) *base = (uintptr_t)allocation;
    return status;
}

NTSTATUS wow64_native_flush_instruction_cache(gaddr_t address, uint64_t size)
{
    return wow64_nt_flush_icache(WOW64_CURRENT_PROCESS, (void *)address, size);
}

void wow64_native_memory_read(gaddr_t address, void * bytes, uint64_t size)
{
    memcpy(bytes, (const void *)address, size);
}

void wow64_native_memory_write(gaddr_t address, const void * bytes, uint64_t size)
{
    memcpy((void *)address, bytes, size);
}

memory_copy_result_t wow64_native_memory_copy(gaddr_t address, void * bytes, uint64_t size,
    bool write, DWORD temporary)
{
    gaddr_t protection_base = address;
    uint64_t protection_size = size;
    DWORD old = 0;
    if (temporary && wow64_native_protect_memory(&protection_base, &protection_size,
        temporary, &old) < 0) return MEMORY_COPY_UNAVAILABLE;

    memory_copy_result_t result = MEMORY_COPY_FAULT;
    __try {
        __try {
            if (write) memcpy((void *)address, bytes, size);
            else memcpy(bytes, (const void *)address, size);
            result = MEMORY_COPY_COMPLETE;
        } __except(EXCEPTION_EXECUTE_HANDLER) {
            result = MEMORY_COPY_FAULT;
        }
    } __finally {
        if (temporary) {
            DWORD ignored = 0;
            NTSTATUS status = wow64_native_protect_memory(&protection_base,
                &protection_size, old | ((old & 0xf0) ? PAGE_TARGETS_NO_UPDATE : 0), &ignored);
            if (status < 0) wow64_native_failure_status("NtProtectVirtualMemory(mem restore)", status);
        }
    }
    return result;
}

void wow64_native_atomic_cmpxchg(gaddr_t address, unsigned size,
    const runtime_atomic_value_t * compare, const runtime_atomic_value_t * value,
    runtime_atomic_value_t * observed)
{
    *observed = (runtime_atomic_value_t){0};
    switch (size) {
    case 1:
        observed->lo = (uint8_t)_InterlockedCompareExchange8((char *)address,
            (char)value->lo, (char)compare->lo);
        return;
    case 2:
        observed->lo = (uint16_t)_InterlockedCompareExchange16((short *)address,
            (short)value->lo, (short)compare->lo);
        return;
    case 4:
        observed->lo = (uint32_t)_InterlockedCompareExchange((long *)address,
            (long)value->lo, (long)compare->lo);
        return;
    case 8:
        observed->lo = _InterlockedCompareExchange64((long long *)address,
            (long long)value->lo, (long long)compare->lo);
        return;
    case 16: {
        uint64_t lo = compare->lo, hi = compare->hi;
        __asm__ volatile ("lock cmpxchg16b %0"
            : "+m"(*(volatile runtime_atomic_value_t *)address), "+a"(lo), "+d"(hi)
            : "b"(value->lo), "c"(value->hi) : "cc", "memory");
        *observed = (runtime_atomic_value_t){lo, hi};
        return;
    }
    }
    __builtin_unreachable();
}
