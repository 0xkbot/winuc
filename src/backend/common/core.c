#include "pe_exports.h"

DWORD g_page_size = 0;
DWORD g_allocation_granularity = 0;
bool g_platform_wine = false;
__declspec(thread) void * common_host_tls_slot = NULL;

static HANDLE g_private_heap = NULL;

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
    g_private_heap = heap;
}

void common_platform_init(void)
{
    const BYTE *ntdll = (const void *)GetModuleHandleW(L"ntdll.dll");
    pe_exports_t exports = pe_exports_open(ntdll);
    g_platform_wine = pe_export_find_direct(&exports, "wine_get_version") != NULL;
#if !defined(_WIN64)
    SetProcessDEPPolicy(PROCESS_DEP_ENABLE | PROCESS_DEP_DISABLE_ATL_THUNK_EMULATION);
#endif
}

void * common_alloc(uint64_t size)
{
    void * allocation = HeapAlloc(g_private_heap, HEAP_ZERO_MEMORY, (SIZE_T)size);
    if (allocation == NULL) {
        common_failure_fatal("runtime_failure operation=HeapAlloc status=0x%08x",
            (unsigned)0xc0000017);
    }
    return allocation;
}

void common_free(void * p)
{
    HeapFree(g_private_heap, 0, p);
}

void * common_thread_tls(void)
{
    return common_host_tls_slot;
}

