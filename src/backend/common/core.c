#include "common.h"
#include <string.h>

#if !defined(WINUC_WOW64_NATIVE)
DWORD g_page_size = 0;
DWORD g_allocation_granularity = 0;
gaddr_t common_shared_address_limit = 0;
bool g_platform_wine = false;
__declspec(thread) void * common_host_tls_slot = NULL;
uint32_t common_tls_module_index = 0;
uint32_t common_tls_slot_offset = 0;
extern unsigned long _tls_index;

static uint64_t g_private_heap = 0;
#endif

NTSYSAPI NTSTATUS NTAPI NtAllocateVirtualMemoryEx(HANDLE process,
    PVOID *address, PSIZE_T size, ULONG type, ULONG protection,
    MEM_EXTENDED_PARAMETER *parameters, ULONG count);
NTSYSAPI NTSTATUS NTAPI NtFreeVirtualMemory(HANDLE process,
    PVOID *address, PSIZE_T size, ULONG type);

#if defined(WINUC_WOW64_NATIVE)
static __typeof__(&NtAllocateVirtualMemoryEx) shared_allocate;
static __typeof__(&NtFreeVirtualMemory) shared_release;

NTSTATUS common_bind_ntdll(gaddr_t ntdll)
{
    gaddr_t address = 0;
    if (!pe_export_lookup(ntdll, "NtAllocateVirtualMemoryEx", &address))
        return (NTSTATUS)0xc0000139;
    shared_allocate = (__typeof__(shared_allocate))(uintptr_t)address;
    if (!pe_export_lookup(ntdll, "NtFreeVirtualMemory", &address))
        return (NTSTATUS)0xc0000139;
    shared_release = (__typeof__(shared_release))(uintptr_t)address;
    return 0;
}
#define NtAllocateVirtualMemoryEx shared_allocate
#define NtFreeVirtualMemory shared_release
#endif

void *common_shared_alloc(uint64_t size)
{
    MEM_ADDRESS_REQUIREMENTS requirements = {0};
    requirements.HighestEndingAddress = (void *)(uintptr_t)common_shared_address_limit;
    MEM_EXTENDED_PARAMETER parameter = {0};
    parameter.Type = MemExtendedParameterAddressRequirements;
    parameter.Pointer = &requirements;
    void *allocation = NULL;
    SIZE_T length = size == 0 ? 1 : (SIZE_T)size;
    NTSTATUS status = NtAllocateVirtualMemoryEx((HANDLE)(intptr_t)-1,
        &allocation, &length, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE,
        &parameter, 1);
    if (status < 0)
        common_failure_fatal("runtime_failure operation=NtAllocateVirtualMemoryEx(shared) status=0x%08x",
            (unsigned)status);
    return allocation;
}

void common_shared_free(void *allocation)
{
    SIZE_T length = 0;
    NTSTATUS status = NtFreeVirtualMemory((HANDLE)(intptr_t)-1,
        &allocation, &length, MEM_RELEASE);
    if (status < 0)
        common_failure_fatal("runtime_failure operation=NtFreeVirtualMemory(shared) status=0x%08x",
            (unsigned)status);
}

#if !defined(WINUC_WOW64_NATIVE)
void common_init(void)
{
    SYSTEM_INFO info = {0};
    GetSystemInfo(&info);
    g_page_size = info.dwPageSize;
    g_allocation_granularity = info.dwAllocationGranularity;
    common_shared_address_limit = (uintptr_t)info.lpMaximumApplicationAddress;

    HANDLE heap = HeapCreate(0, 0, 0);
    if (heap == NULL) {
        TerminateProcess(GetCurrentProcess(), (UINT)0xc0000001);
        __builtin_unreachable();
    }
    g_private_heap = (uint64_t)(uintptr_t)heap;
#if !defined(_WIN64)
    common_tls_module_index = _tls_index;
    const uint32_t *root = *(const uint32_t * const *)((const BYTE *)NtCurrentTeb() + 0x2c);
    common_tls_slot_offset = (uint32_t)((uintptr_t)&common_host_tls_slot - root[_tls_index]);
#endif
}

void common_platform_init(void)
{
    gaddr_t version = 0;
    gaddr_t ntdll = (gaddr_t)(uintptr_t)GetModuleHandleW(L"ntdll.dll");
    g_platform_wine = pe_export_lookup(ntdll, "wine_get_version", &version);
    SetProcessDEPPolicy(PROCESS_DEP_ENABLE);
}

void * common_alloc(uint64_t size)
{
    void * allocation = HeapAlloc((HANDLE)(uintptr_t)g_private_heap,
        HEAP_ZERO_MEMORY, (SIZE_T)size);
    if (allocation == NULL) {
        common_failure_fatal("runtime_failure operation=HeapAlloc status=0x%08x",
            (unsigned)0xc0000017);
    }
    return allocation;
}

void common_free(void * p)
{
    HeapFree((HANDLE)(uintptr_t)g_private_heap, 0, p);
}

#else
void *common_alloc(uint64_t size)
{
    void *allocation = NULL;
    SIZE_T length = size == 0 ? 1 : (SIZE_T)size;
    NTSTATUS status = shared_allocate((HANDLE)(intptr_t)-1, &allocation, &length,
        MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE, NULL, 0);
    if (status < 0)
        common_failure_fatal("runtime_failure operation=NtAllocateVirtualMemoryEx(private) status=0x%08x",
            (unsigned)status);
    return allocation;
}
void common_free(void *allocation)
{
    if (allocation == NULL) return;
    SIZE_T length = 0;
    NTSTATUS status = shared_release((HANDLE)(intptr_t)-1, &allocation, &length, MEM_RELEASE);
    if (status < 0)
        common_failure_fatal("runtime_failure operation=NtFreeVirtualMemory(private) status=0x%08x",
            (unsigned)status);
}
#endif

void * common_thread_tls(void)
{
#if defined(WINUC_WOW64_NATIVE)
    const BYTE *teb64 = (const BYTE *)NtCurrentTeb();
    int32_t displacement = 0;
    memcpy(&displacement, teb64 + 0x180c, sizeof(displacement));
    const BYTE *teb32 = teb64 + displacement;
    uint32_t root = 0, block = 0, slot = 0;
    memcpy(&root, teb32 + 0x2c, sizeof(root));
    memcpy(&block, (const BYTE *)(uintptr_t)root + common_tls_module_index * 4, sizeof(block));
    memcpy(&slot, (const BYTE *)(uintptr_t)block + common_tls_slot_offset, sizeof(slot));
    return (void *)(uintptr_t)slot;
#else
    return common_host_tls_slot;
#endif
}

