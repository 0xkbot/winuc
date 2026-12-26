#include "pe_exports.h"
#include "backend/common/common.h"
#include "backend/common/trace.h"

DWORD common_page_size = 0;
DWORD common_allocation_granularity = 0;
bool common_platform_wine = false;
__declspec(thread) void * common_host_tls_slot = NULL;

static HANDLE g_private_heap = NULL;

/** @brief 读取系统页大小和分配粒度，并创建进程期后端私有堆。 */
void common_init(void)
{
    SYSTEM_INFO info = {0};
    GetSystemInfo(&info);
    common_page_size = info.dwPageSize;
    common_allocation_granularity = info.dwAllocationGranularity;

    HANDLE heap = HeapCreate(0, 0, 0);
    if (heap == NULL) {
        TerminateProcess(GetCurrentProcess(), (UINT)0xc0000001);
        __builtin_unreachable();
    }
    g_private_heap = heap;
}

/** @brief 通过 ntdll 导出识别 Wine，并在 PE32 构建启用 DEP 和关闭 ATL thunk 仿真。 */
void common_platform_init(void)
{
    const BYTE *ntdll = (const void *)GetModuleHandleW(L"ntdll.dll");
    pe_exports_t exports = pe_exports_open(ntdll);
    common_platform_wine = pe_export_find_direct(&exports, "wine_get_version") != NULL;
#if !defined(_WIN64)
    SetProcessDEPPolicy(PROCESS_DEP_ENABLE | PROCESS_DEP_DISABLE_ATL_THUNK_EMULATION);
#endif
}

/**
 * @brief 从后端私有堆取得零初始化的内存，分配失败记录诊断后终止。
 * @param size 请求的字节数。
 * @return 由调用方持有、以 common_free 归还的地址。
 */
void * common_alloc(uint64_t size)
{
    void * allocation = HeapAlloc(g_private_heap, HEAP_ZERO_MEMORY, (SIZE_T)size);
    if (allocation == NULL) {
        trace_failure_fatal("runtime_failure operation=HeapAlloc status=0x%08x",
            (unsigned)0xc0000017);
    }
    return allocation;
}

/**
 * @brief 将调用方持有的内存归还给后端私有堆。
 * @param p 先前从后端私有堆取得的内存地址。
 */
void common_free(void * p)
{
    HeapFree(g_private_heap, 0, p);
}

/**
 * @brief 读取当前真实线程的后端静态 TLS 定位槽。
 * @return 借用到配对环境回收的后端 TLS 块地址，未配对时为 NULL。
 */
void * common_thread_tls(void)
{
    return common_host_tls_slot;
}

