#ifndef WINUC_MEMORY_PLATFORM_H
#define WINUC_MEMORY_PLATFORM_H
/* 同源业务实现的实际 AMD64 系统入口；绑定及失败语义归 memory.c。 */
#if defined(WINUC_WOW64_NATIVE)
void *memory_native_allocate(void *, SIZE_T, DWORD, DWORD);
BOOL memory_native_protect(void *, SIZE_T, DWORD, DWORD *);
BOOL memory_native_free(void *, SIZE_T, DWORD);
BOOL memory_native_flush(HANDLE, const void *, SIZE_T);
#define VirtualAlloc memory_native_allocate
#define VirtualProtect memory_native_protect
#define VirtualFree memory_native_free
#define FlushInstructionCache memory_native_flush
#define GetCurrentProcess() ((HANDLE)(intptr_t)-1)
#define GetLastError() (*(const DWORD *)((const BYTE *)NtCurrentTeb() + 0x68))
#endif
#if !defined(_WIN64)
#include "../wow64/wow64.h"
#endif
#if defined(WINUC_WOW64_NATIVE)
NTSTATUS memory_query_system(gaddr_t, MEMORY_BASIC_INFORMATION64 *);
#endif
static inline bool memory_query_information(gaddr_t address, MEMORY_BASIC_INFORMATION64 *information)
{
#if !defined(_WIN64)
    NTSTATUS status = wow64_query_memory(address, information);
    if (status < 0) { SetLastError(RtlNtStatusToDosError(status)); return false; }
    return true;
#elif defined(WINUC_WOW64_NATIVE)
    return memory_query_system(address, information) >= 0;
#else
    MEMORY_BASIC_INFORMATION native = {0};
    if (!VirtualQuery((const void *)(uintptr_t)address, &native, sizeof(native))) return false;
    *information = (MEMORY_BASIC_INFORMATION64){0};
    information->BaseAddress = (uintptr_t)native.BaseAddress;
    information->AllocationBase = (uintptr_t)native.AllocationBase;
    information->AllocationProtect = native.AllocationProtect;
    information->RegionSize = native.RegionSize;
    information->State = native.State;
    information->Protect = native.Protect;
    information->Type = native.Type;
    return true;
#endif
}
static inline gaddr_t memory_allocate_address(gaddr_t address, uint64_t size,
    DWORD type, DWORD protection)
{
#if !defined(_WIN64)
    NTSTATUS status = wow64_allocate_memory(&address, &size, type, protection);
    if (status < 0) { SetLastError(RtlNtStatusToDosError(status)); return 0; }
    return address;
#else
    return (uintptr_t)VirtualAlloc((void *)(uintptr_t)address, (SIZE_T)size, type, protection);
#endif
}
static inline bool memory_protect_address(gaddr_t address, uint64_t size,
    DWORD protection, DWORD *old)
{
#if !defined(_WIN64)
    NTSTATUS status = wow64_protect_memory(&address, &size, protection, old);
    if (status < 0) { SetLastError(RtlNtStatusToDosError(status)); return false; }
    return true;
#else
    return VirtualProtect((void *)(uintptr_t)address, (SIZE_T)size, protection, old) != FALSE;
#endif
}
static inline bool memory_free_address(gaddr_t address, uint64_t size, DWORD type)
{
#if !defined(_WIN64)
    NTSTATUS status = wow64_free_memory(&address, &size, type);
    if (status < 0) { SetLastError(RtlNtStatusToDosError(status)); return false; }
    return true;
#else
    return VirtualFree((void *)(uintptr_t)address, (SIZE_T)size, type) != FALSE;
#endif
}
#endif
