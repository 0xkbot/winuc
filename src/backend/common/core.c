#include "common.h"

DWORD g_page_size = 0;
DWORD g_allocation_granularity = 0;
bool g_platform_wine = false;
__declspec(thread) void * common_host_tls_slot = NULL;

static uint64_t g_private_heap = 0;

void common_init(void)
{
    SYSTEM_INFO info = {0};
    GetSystemInfo(&info);
    g_page_size = info.dwPageSize;
    g_allocation_granularity = info.dwAllocationGranularity;

    HANDLE heap = HeapCreate(0, 0, 0);
    if (heap == NULL) {
        TerminateProcess(GetCurrentProcess(), (UINT)0xc0000001);
        __builtin_unreachable();
    }
    g_private_heap = (uint64_t)(uintptr_t)heap;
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

void * common_thread_tls(void)
{
    return common_host_tls_slot;
}

