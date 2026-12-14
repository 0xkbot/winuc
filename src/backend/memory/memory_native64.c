/* Typed native NT entry points carried by the PE32 backend. Each original call
 * remains in this real AMD64 frame; only shared policy crosses to HOST C32. */
#include <windows.h>
#include <winternl.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include "memory_int.h"
#include "region.h"
#include "backend/runtime/context_native.h"

#define LOW(v) ((uint32_t)(uint64_t)(uintptr_t)(v))
#define HIGH(v) ((uint32_t)((uint64_t)(uintptr_t)(v) >> 32))
#define WIDE(v) LOW(v), HIGH(v)
#define CALL32(function, ...) context_native_call32((uint32_t)(uintptr_t)(function), \
    (uint32_t[]){__VA_ARGS__}, sizeof((uint32_t[]){__VA_ARGS__}))

static uint64_t original(memory_native_api_t index)
{
    const _Atomic(uint64_t) *target = (const _Atomic(uint64_t) *)(uintptr_t)
        memory_native_bindings[index].target_address;
    return atomic_load_explicit(target, memory_order_acquire);
}

static uint32_t binding(memory_native_api_t index)
{
    return memory_native_bindings[index].binding_address;
}

static bool self(HANDLE process)
{
    return common_same_object_native((uint64_t)(uintptr_t)process, UINT64_MAX);
}

NTSTATUS NTAPI memory_native_allocate64(HANDLE process, PVOID *address, ULONG_PTR zero_bits,
    PSIZE_T size, ULONG type, ULONG protect)
{
    typedef NTSTATUS (NTAPI *function_t)(HANDLE, PVOID *, ULONG_PTR, PSIZE_T, ULONG, ULONG);
    function_t target = (function_t)(uintptr_t)original(MEMORY_NATIVE_ALLOCATE);
    if (!self(process))
        return target(process, address, zero_bits, size, type, protect);
    ULONG call = (ULONG)CALL32(memory_native_allocate_protection, type, protect);
    NTSTATUS status = target(process, address, zero_bits, size, type, call);
    if (status == 0)
        CALL32(memory_native_allocate_committed, binding(MEMORY_NATIVE_ALLOCATE), type,
            protect, call, WIDE(*address), WIDE(*size));
    return status;
}

NTSTATUS NTAPI memory_native_allocate_ex64(HANDLE process, PVOID *address, PSIZE_T size,
    ULONG type, ULONG protect, MEM_EXTENDED_PARAMETER *parameters, ULONG count)
{
    typedef NTSTATUS (NTAPI *function_t)(HANDLE, PVOID *, PSIZE_T, ULONG, ULONG, MEM_EXTENDED_PARAMETER *, ULONG);
    function_t target = (function_t)(uintptr_t)original(MEMORY_NATIVE_ALLOCATE_EX);
    if (!self(process))
        return target(process, address, size, type, protect, parameters, count);
    ULONG call = (ULONG)CALL32(memory_native_allocate_protection, type, protect);
    NTSTATUS status = target(process, address, size, type, call, parameters, count);
    if (status == 0)
        CALL32(memory_native_allocate_committed, binding(MEMORY_NATIVE_ALLOCATE_EX), type,
            protect, call, WIDE(*address), WIDE(*size));
    return status;
}

NTSTATUS NTAPI memory_native_protect64(HANDLE process, PVOID *address, PSIZE_T size,
    ULONG protect, PULONG previous)
{
    typedef NTSTATUS (NTAPI *function_t)(HANDLE, PVOID *, PSIZE_T, ULONG, PULONG);
    function_t target = (function_t)(uintptr_t)original(MEMORY_NATIVE_PROTECT);
    if (!self(process))
        return target(process, address, size, protect, previous);
    uint32_t first = (uint32_t)CALL32(memory_native_protect_prepare, WIDE(address));
    NTSTATUS status = target(process, address, size, protect, previous);
    if (status == 0)
        *previous = (ULONG)CALL32(memory_native_protect_committed, binding(MEMORY_NATIVE_PROTECT),
            first, WIDE(*address), WIDE(*size), protect, *previous);
    return status;
}

NTSTATUS NTAPI memory_native_free64(HANDLE process, PVOID *address, PSIZE_T size, ULONG type)
{
    typedef NTSTATUS (NTAPI *function_t)(HANDLE, PVOID *, PSIZE_T, ULONG);
    function_t target = (function_t)(uintptr_t)original(MEMORY_NATIVE_FREE);
    if (!self(process))
        return target(process, address, size, type);
    uint64_t range[2] = {0};
    if ((type & MEM_RELEASE) != 0)
        CALL32(memory_native_free_range, WIDE(address), WIDE(range));
    NTSTATUS status = target(process, address, size, type);
    if (status == 0)
        CALL32(memory_native_release_committed, WIDE(range[0]), WIDE(range[1]), type);
    return status;
}

NTSTATUS NTAPI memory_native_query64(HANDLE process, PVOID address, ULONG info_class,
    PVOID info, SIZE_T length, PSIZE_T returned)
{
    typedef NTSTATUS (NTAPI *function_t)(HANDLE, PVOID, ULONG, PVOID, SIZE_T, PSIZE_T);
    function_t target = (function_t)(uintptr_t)original(MEMORY_NATIVE_QUERY);
    NTSTATUS status = target(process, address, info_class, info, length, returned);
    if (status == 0 && info_class == 0 && self(process)) {
        MEMORY_BASIC_INFORMATION local = *(MEMORY_BASIC_INFORMATION *)info;
        CALL32(memory_native_query_committed, WIDE(&local));
        *(MEMORY_BASIC_INFORMATION *)info = local;
    }
    return status;
}

NTSTATUS NTAPI memory_native_map64(HANDLE section, HANDLE process, PVOID *address,
    ULONG_PTR zero_bits, SIZE_T commit_size, PLARGE_INTEGER offset, PSIZE_T view_size,
    ULONG inherit, ULONG type, ULONG protect)
{
    typedef NTSTATUS (NTAPI *function_t)(HANDLE, HANDLE, PVOID *, ULONG_PTR, SIZE_T,
        PLARGE_INTEGER, PSIZE_T, ULONG, ULONG, ULONG);
    function_t target = (function_t)(uintptr_t)original(MEMORY_NATIVE_MAP);
    NTSTATUS status = target(section, process, address, zero_bits, commit_size, offset,
        view_size, inherit, type, protect);
    if (status >= 0 && self(process))
        CALL32(memory_native_map_committed, binding(MEMORY_NATIVE_MAP), WIDE(*address), WIDE(*view_size), status);
    return status;
}

NTSTATUS NTAPI memory_native_map_ex64(HANDLE section, HANDLE process, PVOID *address,
    PLARGE_INTEGER offset, PSIZE_T view_size, ULONG type, ULONG protect,
    MEM_EXTENDED_PARAMETER *parameters, ULONG count)
{
    typedef NTSTATUS (NTAPI *function_t)(HANDLE, HANDLE, PVOID *, PLARGE_INTEGER,
        PSIZE_T, ULONG, ULONG, MEM_EXTENDED_PARAMETER *, ULONG);
    function_t target = (function_t)(uintptr_t)original(MEMORY_NATIVE_MAP_EX);
    NTSTATUS status = target(section, process, address, offset, view_size, type, protect, parameters, count);
    if (status >= 0 && self(process))
        CALL32(memory_native_map_committed, binding(MEMORY_NATIVE_MAP_EX), WIDE(*address), WIDE(*view_size), status);
    return status;
}

NTSTATUS NTAPI memory_native_unmap64(HANDLE process, PVOID address)
{
    typedef NTSTATUS (NTAPI *function_t)(HANDLE, PVOID);
    function_t target = (function_t)(uintptr_t)original(MEMORY_NATIVE_UNMAP);
    if (!self(process))
        return target(process, address);
    uint64_t range[2] = {0};
    CALL32(memory_native_allocation_range, WIDE(address), WIDE(range));
    NTSTATUS status = target(process, address);
    if (status >= 0)
        CALL32(region_remove, WIDE(range[0]), WIDE(range[1]));
    return status;
}

NTSTATUS NTAPI memory_native_unmap_ex64(HANDLE process, PVOID address, ULONG flags)
{
    typedef NTSTATUS (NTAPI *function_t)(HANDLE, PVOID, ULONG);
    function_t target = (function_t)(uintptr_t)original(MEMORY_NATIVE_UNMAP_EX);
    if (!self(process))
        return target(process, address, flags);
    uint64_t range[2] = {0};
    CALL32(memory_native_allocation_range, WIDE(address), WIDE(range));
    NTSTATUS status = target(process, address, flags);
    if (status >= 0)
        CALL32(region_remove, WIDE(range[0]), WIDE(range[1]));
    return status;
}

NTSTATUS NTAPI memory_native_write64(HANDLE process, PVOID address, PVOID buffer,
    SIZE_T size, PSIZE_T transferred)
{
    typedef NTSTATUS (NTAPI *function_t)(HANDLE, PVOID, PVOID, SIZE_T, PSIZE_T);
    function_t target = (function_t)(uintptr_t)original(MEMORY_NATIVE_WRITE);
    if (!self(process))
        return target(process, address, buffer, size, transferred);
    SIZE_T done = UINT64_MAX;
    NTSTATUS status = target(process, address, buffer, size, &done);
    if (done != UINT64_MAX) {
        if (transferred != NULL)
            *transferred = done;
        CALL32(memory_native_written, WIDE(address), WIDE(done));
    }
    return status;
}
