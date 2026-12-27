#include "qemu/osdep.h"
#include "uc_priv.h"
#include "memory_api.h"
#include "memory_query_view.h"
#include <stdio.h>
#include <wchar.h>
#include "sigdb_exports.h"
#include "backend/common/common.h"
#include "backend/common/trace.h"
#include "backend/runtime/api/call.h"
#include "backend/runtime/api/registration.h"
#include "backend/runtime/memory/cache.h"
#include "backend/runtime/memory/memory.h"
#include "backend/runtime/memory/region.h"
#include "backend/runtime/thread.h"

NTSYSAPI NTSTATUS NTAPI NtCompareObjects(HANDLE first, HANDLE second);

enum {
    MEMORY_VIRTUAL_ALLOC,
    MEMORY_VIRTUAL_ALLOC_EX,
    MEMORY_VIRTUAL_ALLOC_EX_NUMA,
    MEMORY_VIRTUAL_PROTECT,
    MEMORY_VIRTUAL_PROTECT_EX,
    MEMORY_VIRTUAL_FREE,
    MEMORY_VIRTUAL_FREE_EX,
    MEMORY_FLUSH_INSTRUCTION_CACHE,
    MEMORY_VIRTUAL_QUERY,
    MEMORY_VIRTUAL_QUERY_EX,
    MEMORY_MAP_VIEW_OF_FILE,
    MEMORY_MAP_VIEW_OF_FILE_EX,
    MEMORY_MAP_VIEW_OF_FILE_EX_NUMA,
    MEMORY_UNMAP_VIEW_OF_FILE,
    MEMORY_WRITE_PROCESS_MEMORY,
    MEMORY_SHARED_EXPORTS,
};

enum {
    KERNELBASE_VIRTUAL_ALLOC2,
    KERNELBASE_VIRTUAL_ALLOC_FROM_APP,
    KERNELBASE_VIRTUAL_ALLOC2_FROM_APP,
    KERNELBASE_VIRTUAL_PROTECT_FROM_APP,
    KERNELBASE_MAP_VIEW_OF_FILE3,
    KERNELBASE_MAP_VIEW_OF_FILE3_FROM_APP,
    KERNELBASE_MAP_VIEW_OF_FILE_FROM_APP,
    KERNELBASE_MAP_VIEW_OF_FILE_NUMA2,
    KERNELBASE_UNMAP_VIEW_OF_FILE2,
    KERNELBASE_UNMAP_VIEW_OF_FILE_EX,
    KERNELBASE_MEMORY_FIRST,
};

static api_export_define_t kernel32_exports[MEMORY_SHARED_EXPORTS];
static api_export_define_t kernelbase_exports[KERNELBASE_MEMORY_FIRST + MEMORY_SHARED_EXPORTS];

API_NT_HANDLERS(MEMORY_NT_HANDLERS);

/**
 * @brief 通过当前实际 ABI 的系统查询取得地址所属分配的基址和连续范围。
 * @param address 要查找的当前进程地址。
 * @param[out] base 接收系统报告的分配基址。
 * @param[out] size 接收连续范围字节数，MEM_FREE 时为 0。
 */
static void allocation_range(gaddr_t address, gaddr_t *base, uint64_t *size)
{
    MEMORY_BASIC_INFORMATION info = {0};
    NTSTATUS status = NtQueryVirtualMemory(GetCurrentProcess(), (void *)(uintptr_t)address,
        MemoryBasicInformation, &info, sizeof(info), NULL);
    if (!NT_SUCCESS(status)) trace_failure_fatal("runtime_failure operation=NtQueryVirtualMemory(range) status=0x%x", (unsigned)status);
    *base = (uintptr_t)info.AllocationBase; *size = 0;
    if (info.State == MEM_FREE) return;
    gaddr_t cursor = *base;
    while (true) {
        status = NtQueryVirtualMemory(GetCurrentProcess(), (void *)(uintptr_t)cursor,
            MemoryBasicInformation, &info, sizeof(info), NULL);
        if (!NT_SUCCESS(status)) {
            trace_failure_fatal("runtime_failure operation=NtQueryVirtualMemory(range) status=0x%x", (unsigned)status);
        }
        if ((uintptr_t)info.AllocationBase != *base) break;
        cursor = (uintptr_t)info.BaseAddress + info.RegionSize;
        *size = cursor - *base;
    }
}

/**
 * @brief 取得 Windows 实际完成的本进程映射范围并登记。
 * @param address 原映射接口返回的视图地址。
 */
static void mapping_commit_address(gaddr_t address)
{
    gaddr_t base = 0;
    uint64_t size = 0;
    allocation_range(address, &base, &size);
    memory_commit_mapping(base, size);
}

/**
 * @brief 成功解除映射后移除 region 记录并发布翻译缓存失效。
 * @param base 解除映射前取得的视图基址。
 * @param span 解除映射前记录的实际视图字节数。
 */
static void memory_unmap_commit(gaddr_t base, uint64_t span)
{
    region_remove(base, span);
    runtime_cache_invalidate(base, span);
}

/**
 * @brief 对实际分配范围按页提交 region，并记录真实执行权限改写。
 * @param type Windows 分配类型标志，包括保留、提交等。
 * @param protect 请求的 Windows 页面保护标志。
 * @param base 原分配接口返回的实际基址。
 * @param size 从实际基址开始覆盖的请求字节数。
 */
static void alloc_commit(DWORD type, DWORD protect, gaddr_t base, uint64_t size)
{
    uint64_t span = (size + common_page_size - 1) & ~(uint64_t)(common_page_size - 1);
    if (memory_commit_allocation(base, span, type, protect))
        trace_log("VirtualAlloc 保护改写：请求=0x%x，实际=0x%x", (unsigned)protect,
            (unsigned)memory_nx_protection(protect));
}

/**
 * @brief 将成功的 Win32 改权请求转换为实际页范围，并补齐 GUEST 可见旧保护。
 * @param name 用于保护改写日志的原 API 名称。
 * @param address 请求更改保护的起始地址。
 * @param size 操作范围的字节数。
 * @param protect 请求的 Windows 页面保护标志。
 * @param[in,out] previous Windows 写入的首页旧保护，必要时按 GUEST 视图修正。
 */
static void win32_protection_commit(const char * name, gaddr_t address, uint64_t size, DWORD protect,
    DWORD * previous)
{
    uint64_t mask = (uint64_t)common_page_size - 1;
    gaddr_t base = address & ~mask;
    gaddr_t end = (address + size + mask) & ~mask;
    memory_commit_protection_result(name, base, end - base, protect, previous);
}

/**
 * @brief 整进程请求或实含映像、映射区时发布全量失效，其余按请求范围失效。
 * @param address 请求刷新范围的起点，NULL 表示整个进程。
 * @param size 操作范围的字节数。
 */
static void cache_flush_request(const void *address, SIZE_T size)
{
    if (!address) { runtime_cache_flush(); return; }
    gaddr_t cursor = (uintptr_t)address, end = cursor + size;
    while (cursor < end) {
        MEMORY_BASIC_INFORMATION info = {0};
        if (!VirtualQuery((void *)(uintptr_t)cursor, &info, sizeof(info)))
            trace_failure_fatal("runtime_failure operation=VirtualQuery(flush) error=%u", (unsigned)GetLastError());
        if (info.Type == MEM_IMAGE || info.Type == MEM_MAPPED) { runtime_cache_flush(); return; }
        cursor = (uintptr_t)info.BaseAddress + info.RegionSize;
    }
    runtime_cache_invalidate((uintptr_t)address, size);
}

enum { NAME_BYTES = 0x10000, WRITE_CHUNK = 0x10000 };

/**
 * @brief 跨进程原写入返回后归档请求的源缓冲区，并用真实结果命名文件。
 * @param process 目标进程句柄的完整数值，用于查询映像名。
 * @param address 原请求的目标地址，用于文件名。
 * @param buffer 原请求的源缓冲地址，在 handler 返回前由调用方保持有效。
 * @param size 请求的完整字节数，包括失败或部分写入的情形。
 * @param success 原写入的成功判定，仅用于归档命名。
 */
static void memory_archive_write(uint64_t process, gaddr_t address, gaddr_t buffer,
    uint64_t size, bool success)
{
    void *name_buffer = common_alloc(NAME_BYTES);
    wchar_t *path = NULL;
    void *chunk = NULL;
    HANDLE file = INVALID_HANDLE_VALUE;
    __try {
    NTSTATUS status = NtQueryInformationProcess((HANDLE)(uintptr_t)process, ProcessImageFileName,
        name_buffer, NAME_BYTES, NULL);
    if (!NT_SUCCESS(status)) trace_failure_fatal("runtime_failure operation=NtQueryInformationProcess(archive) status=0x%x", (unsigned)status);
    const UNICODE_STRING *name = name_buffer;
    unsigned length = name->Length / sizeof(wchar_t), begin = length;
    while (begin && name->Buffer[begin - 1] != L'\\' && name->Buffer[begin - 1] != L'/') --begin;
    path = common_alloc(((uint64_t)(length - begin) + 128) * sizeof(wchar_t));
    _snwprintf(path, length - begin + 128, L"dumps\\%.*ls_0x%llx_0x%llx_%ls.bin", (int)(length - begin), name->Buffer + begin,
        (unsigned long long)address, (unsigned long long)size, success ? L"True" : L"False");
    if (!CreateDirectoryW(L"dumps", NULL) && GetLastError() != ERROR_ALREADY_EXISTS)
        trace_failure_fatal("runtime_failure operation=CreateDirectoryW(archive) error=%u", (unsigned)GetLastError());
    file = CreateFileW(path, GENERIC_WRITE, FILE_SHARE_READ, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE) trace_failure_fatal("runtime_failure operation=CreateFileW(archive) error=%u", (unsigned)GetLastError());
    chunk = common_alloc(WRITE_CHUNK);
    for (uint64_t offset = 0; offset < size;) {
        DWORD request = (DWORD)(size - offset > WRITE_CHUNK ? WRITE_CHUNK : size - offset), written = 0;
        const void *source = (const void *)(uintptr_t)(buffer + offset);
        memcpy(chunk, source, request);
        if (!WriteFile(file, chunk, request, &written, NULL) || written != request)
            trace_failure_fatal("runtime_failure operation=WriteFile(archive) error=%u source=0x%llx request=%u written=%u", (unsigned)GetLastError(), (unsigned long long)(buffer + offset), (unsigned)request, (unsigned)written);
        offset += written;
    }
    if (!CloseHandle(file)) trace_failure_fatal("runtime_failure operation=CloseHandle(archive) error=%u", (unsigned)GetLastError());
    file = INVALID_HANDLE_VALUE;
    char *utf8 = call_format_wide(path, wcslen(path));
    trace_log("跨进程写入归档：%s", utf8);
    common_free(utf8);
    } __finally {
        if (file != INVALID_HANDLE_VALUE && !CloseHandle(file))
            trace_failure_fatal("runtime_failure operation=CloseHandle(archive) error=%u", (unsigned)GetLastError());
        common_free(chunk); common_free(path); common_free(name_buffer);
    }
}

typedef __typeof__(&VirtualAlloc) virtual_alloc_t;

/**
 * @brief 原 Windows 分配成功后登记本进程的实际范围及执行保护。
 * @param original 对应模块绑定的原 Win32 入口。
 * @param address 首选分配地址，NULL 由 Windows 选择。
 * @param size 操作范围的字节数。
 * @param type Windows 分配类型标志，包括保留、提交等。
 * @param protect 请求的 Windows 页面保护标志。
 * @return Windows 返回的实际地址，失败时为 NULL。
 */
static LPVOID memory_virtual_alloc(virtual_alloc_t original,
    LPVOID address, SIZE_T size, DWORD type, DWORD protect)
{
    LPVOID result = original(address, size, type, protect);
    if (result != 0) alloc_commit(type, protect, (uintptr_t)result, (uint64_t)size + ((address ? (uintptr_t)address : (uintptr_t)result) - (uintptr_t)result));
    return result;
}

/**
 * @brief kernel32 入口，原 Windows 分配成功后登记本进程的实际范围及执行保护。
 * @param address 首选分配地址，NULL 由 Windows 选择。
 * @param size 操作范围的字节数。
 * @param type Windows 分配类型标志，包括保留、提交等。
 * @param protect 请求的 Windows 页面保护标志。
 * @return Windows 返回的实际地址，失败时为 NULL。
 */
static LPVOID WINAPI hook_kernel32_virtual_alloc(LPVOID address, SIZE_T size, DWORD type, DWORD protect)
{
    virtual_alloc_t original = (virtual_alloc_t)(uintptr_t)
        kernel32_exports[MEMORY_VIRTUAL_ALLOC].function->target;
    return memory_virtual_alloc(original, address, size, type, protect);
}

/**
 * @brief kernelbase 入口，原 Windows 分配成功后登记本进程的实际范围及执行保护。
 * @param address 首选分配地址，NULL 由 Windows 选择。
 * @param size 操作范围的字节数。
 * @param type Windows 分配类型标志，包括保留、提交等。
 * @param protect 请求的 Windows 页面保护标志。
 * @return Windows 返回的实际地址，失败时为 NULL。
 */
static LPVOID WINAPI hook_kernelbase_virtual_alloc(LPVOID address, SIZE_T size, DWORD type, DWORD protect)
{
    virtual_alloc_t original = (virtual_alloc_t)(uintptr_t)
        kernelbase_exports[KERNELBASE_MEMORY_FIRST + MEMORY_VIRTUAL_ALLOC].function->target;
    return memory_virtual_alloc(original, address, size, type, protect);
}

typedef __typeof__(&VirtualAllocEx) virtual_alloc_ex_t;

/**
 * @brief 原 Windows 分配在本进程成功后登记实际范围及执行保护。
 * @param original 对应模块绑定的原 Win32 入口。
 * @param process 操作目标的 Windows 进程句柄。
 * @param address 首选分配地址，NULL 由 Windows 选择。
 * @param size 操作范围的字节数。
 * @param type Windows 分配类型标志，包括保留、提交等。
 * @param protect 请求的 Windows 页面保护标志。
 * @return Windows 返回的实际地址，失败时为 NULL。
 */
static LPVOID memory_virtual_alloc_ex(virtual_alloc_ex_t original,
    HANDLE process, LPVOID address, SIZE_T size, DWORD type, DWORD protect)
{
    LPVOID result = original(process, address, size, type, protect);
    if (result != 0 && (NtCompareObjects(process, GetCurrentProcess()) == 0)) alloc_commit(type, protect, (uintptr_t)result, (uint64_t)size + ((address ? (uintptr_t)address : (uintptr_t)result) - (uintptr_t)result));
    return result;
}

/**
 * @brief kernel32 入口，原 Windows 分配在本进程成功后登记实际范围及执行保护。
 * @param process 操作目标的 Windows 进程句柄。
 * @param address 首选分配地址，NULL 由 Windows 选择。
 * @param size 操作范围的字节数。
 * @param type Windows 分配类型标志，包括保留、提交等。
 * @param protect 请求的 Windows 页面保护标志。
 * @return Windows 返回的实际地址，失败时为 NULL。
 */
static LPVOID WINAPI hook_kernel32_virtual_alloc_ex(HANDLE process, LPVOID address, SIZE_T size, DWORD type, DWORD protect)
{
    virtual_alloc_ex_t original = (virtual_alloc_ex_t)(uintptr_t)
        kernel32_exports[MEMORY_VIRTUAL_ALLOC_EX].function->target;
    return memory_virtual_alloc_ex(original, process, address, size, type, protect);
}

/**
 * @brief kernelbase 入口，原 Windows 分配在本进程成功后登记实际范围及执行保护。
 * @param process 操作目标的 Windows 进程句柄。
 * @param address 首选分配地址，NULL 由 Windows 选择。
 * @param size 操作范围的字节数。
 * @param type Windows 分配类型标志，包括保留、提交等。
 * @param protect 请求的 Windows 页面保护标志。
 * @return Windows 返回的实际地址，失败时为 NULL。
 */
static LPVOID WINAPI hook_kernelbase_virtual_alloc_ex(HANDLE process, LPVOID address, SIZE_T size, DWORD type, DWORD protect)
{
    virtual_alloc_ex_t original = (virtual_alloc_ex_t)(uintptr_t)
        kernelbase_exports[KERNELBASE_MEMORY_FIRST + MEMORY_VIRTUAL_ALLOC_EX].function->target;
    return memory_virtual_alloc_ex(original, process, address, size, type, protect);
}

typedef __typeof__(&VirtualAllocExNuma) virtual_alloc_ex_numa_t;

/**
 * @brief 保留原 NUMA 请求并登记成功的本进程分配范围。
 * @param original 对应模块绑定的原 Win32 入口。
 * @param process 操作目标的 Windows 进程句柄。
 * @param address 首选分配地址，NULL 由 Windows 选择。
 * @param size 操作范围的字节数。
 * @param type Windows 分配类型标志，包括保留、提交等。
 * @param protect 请求的 Windows 页面保护标志。
 * @param node Windows 分配或映射的首选 NUMA 节点。
 * @return Windows 返回的实际地址，失败时为 NULL。
 */
static LPVOID memory_virtual_alloc_ex_numa(virtual_alloc_ex_numa_t original,
    HANDLE process, LPVOID address, SIZE_T size, DWORD type, DWORD protect, DWORD node)
{
    LPVOID result = original(process, address, size, type, protect, node);
    if (result != 0 && (NtCompareObjects(process, GetCurrentProcess()) == 0)) alloc_commit(type, protect, (uintptr_t)result, (uint64_t)size + ((address ? (uintptr_t)address : (uintptr_t)result) - (uintptr_t)result));
    return result;
}

/**
 * @brief kernel32 入口，保留原 NUMA 请求并登记成功的本进程分配范围。
 * @param process 操作目标的 Windows 进程句柄。
 * @param address 首选分配地址，NULL 由 Windows 选择。
 * @param size 操作范围的字节数。
 * @param type Windows 分配类型标志，包括保留、提交等。
 * @param protect 请求的 Windows 页面保护标志。
 * @param node Windows 分配或映射的首选 NUMA 节点。
 * @return Windows 返回的实际地址，失败时为 NULL。
 */
static LPVOID WINAPI hook_kernel32_virtual_alloc_ex_numa(HANDLE process, LPVOID address, SIZE_T size, DWORD type, DWORD protect, DWORD node)
{
    virtual_alloc_ex_numa_t original = (virtual_alloc_ex_numa_t)(uintptr_t)
        kernel32_exports[MEMORY_VIRTUAL_ALLOC_EX_NUMA].function->target;
    return memory_virtual_alloc_ex_numa(original, process, address, size, type, protect, node);
}

/**
 * @brief kernelbase 入口，保留原 NUMA 请求并登记成功的本进程分配范围。
 * @param process 操作目标的 Windows 进程句柄。
 * @param address 首选分配地址，NULL 由 Windows 选择。
 * @param size 操作范围的字节数。
 * @param type Windows 分配类型标志，包括保留、提交等。
 * @param protect 请求的 Windows 页面保护标志。
 * @param node Windows 分配或映射的首选 NUMA 节点。
 * @return Windows 返回的实际地址，失败时为 NULL。
 */
static LPVOID WINAPI hook_kernelbase_virtual_alloc_ex_numa(HANDLE process, LPVOID address, SIZE_T size, DWORD type, DWORD protect, DWORD node)
{
    virtual_alloc_ex_numa_t original = (virtual_alloc_ex_numa_t)(uintptr_t)
        kernelbase_exports[KERNELBASE_MEMORY_FIRST + MEMORY_VIRTUAL_ALLOC_EX_NUMA].function->target;
    return memory_virtual_alloc_ex_numa(original, process, address, size, type, protect, node);
}

typedef __typeof__(&VirtualProtect) virtual_protect_t;

/**
 * @brief 原改权成功后发布页范围，并修正 GUEST 可见的旧保护。
 * @param original 对应模块绑定的原 Win32 入口。
 * @param address 请求更改保护的起始地址。
 * @param size 操作范围的字节数。
 * @param protect 请求的 Windows 页面保护标志。
 * @param[out] previous 接收首页旧保护，必要时由受管视图修正。
 * @return 对应 Windows 调用的 BOOL 结果。
 */
static BOOL memory_virtual_protect(virtual_protect_t original,
    LPVOID address, SIZE_T size, DWORD protect, PDWORD previous)
{
    BOOL result = original(address, size, protect, previous);
    if (result != 0) win32_protection_commit("VirtualProtect", (uintptr_t)address, size, protect, previous);
    return result;
}

/**
 * @brief kernel32 入口，原改权成功后发布页范围，并修正 GUEST 可见的旧保护。
 * @param address 请求更改保护的起始地址。
 * @param size 操作范围的字节数。
 * @param protect 请求的 Windows 页面保护标志。
 * @param[out] previous 接收首页旧保护，必要时由受管视图修正。
 * @return 对应 Windows 调用的 BOOL 结果。
 */
static BOOL WINAPI hook_kernel32_virtual_protect(LPVOID address, SIZE_T size, DWORD protect, PDWORD previous)
{
    virtual_protect_t original = (virtual_protect_t)(uintptr_t)
        kernel32_exports[MEMORY_VIRTUAL_PROTECT].function->target;
    return memory_virtual_protect(original, address, size, protect, previous);
}

/**
 * @brief kernelbase 入口，原改权成功后发布页范围，并修正 GUEST 可见的旧保护。
 * @param address 请求更改保护的起始地址。
 * @param size 操作范围的字节数。
 * @param protect 请求的 Windows 页面保护标志。
 * @param[out] previous 接收首页旧保护，必要时由受管视图修正。
 * @return 对应 Windows 调用的 BOOL 结果。
 */
static BOOL WINAPI hook_kernelbase_virtual_protect(LPVOID address, SIZE_T size, DWORD protect, PDWORD previous)
{
    virtual_protect_t original = (virtual_protect_t)(uintptr_t)
        kernelbase_exports[KERNELBASE_MEMORY_FIRST + MEMORY_VIRTUAL_PROTECT].function->target;
    return memory_virtual_protect(original, address, size, protect, previous);
}

typedef __typeof__(&VirtualProtectEx) virtual_protect_ex_t;

/**
 * @brief 本进程的原改权成功时发布范围并修正 GUEST 可见旧保护。
 * @param original 对应模块绑定的原 Win32 入口。
 * @param process 操作目标的 Windows 进程句柄。
 * @param address 请求更改保护的起始地址。
 * @param size 操作范围的字节数。
 * @param protect 请求的 Windows 页面保护标志。
 * @param[out] previous 接收首页旧保护，必要时由受管视图修正。
 * @return 对应 Windows 调用的 BOOL 结果。
 */
static BOOL memory_virtual_protect_ex(virtual_protect_ex_t original,
    HANDLE process, LPVOID address, SIZE_T size, DWORD protect, PDWORD previous)
{
    BOOL result = original(process, address, size, protect, previous);
    if (result != 0 && NtCompareObjects(process, GetCurrentProcess()) == 0)
        win32_protection_commit("VirtualProtectEx", (uintptr_t)address, size, protect, previous);
    return result;
}

/**
 * @brief kernel32 入口，本进程的原改权成功时发布范围并修正 GUEST 可见旧保护。
 * @param process 操作目标的 Windows 进程句柄。
 * @param address 请求更改保护的起始地址。
 * @param size 操作范围的字节数。
 * @param protect 请求的 Windows 页面保护标志。
 * @param[out] previous 接收首页旧保护，必要时由受管视图修正。
 * @return 对应 Windows 调用的 BOOL 结果。
 */
static BOOL WINAPI hook_kernel32_virtual_protect_ex(HANDLE process, LPVOID address, SIZE_T size, DWORD protect, PDWORD previous)
{
    virtual_protect_ex_t original = (virtual_protect_ex_t)(uintptr_t)
        kernel32_exports[MEMORY_VIRTUAL_PROTECT_EX].function->target;
    return memory_virtual_protect_ex(original, process, address, size, protect, previous);
}

/**
 * @brief kernelbase 入口，本进程的原改权成功时发布范围并修正 GUEST 可见旧保护。
 * @param process 操作目标的 Windows 进程句柄。
 * @param address 请求更改保护的起始地址。
 * @param size 操作范围的字节数。
 * @param protect 请求的 Windows 页面保护标志。
 * @param[out] previous 接收首页旧保护，必要时由受管视图修正。
 * @return 对应 Windows 调用的 BOOL 结果。
 */
static BOOL WINAPI hook_kernelbase_virtual_protect_ex(HANDLE process, LPVOID address, SIZE_T size, DWORD protect, PDWORD previous)
{
    virtual_protect_ex_t original = (virtual_protect_ex_t)(uintptr_t)
        kernelbase_exports[KERNELBASE_MEMORY_FIRST + MEMORY_VIRTUAL_PROTECT_EX].function->target;
    return memory_virtual_protect_ex(original, process, address, size, protect, previous);
}

typedef __typeof__(&VirtualFree) virtual_free_t;

/**
 * @brief 原释放成功后撤销受管范围，取消提交则只发布缓存失效。
 * @param original 对应模块绑定的原 Win32 入口。
 * @param address 要释放或取消提交的区域地址。
 * @param size 请求的字节数，为 0 时按相应操作使用分配范围。
 * @param type 释放方式，包括 MEM_RELEASE 和 MEM_DECOMMIT。
 * @return 对应 Windows 调用的 BOOL 结果。
 */
static BOOL memory_virtual_free(virtual_free_t original,
    LPVOID address, SIZE_T size, DWORD type)
{
    gaddr_t base = 0; uint64_t span = 0;
    if ((type & MEM_RELEASE) && size == 0) allocation_range((uintptr_t)address, &base, &span);
    BOOL result = original(address, size, type);
    if (result != 0) {
        if (size) { base = (uintptr_t)address & ~(uint64_t)(common_page_size - 1); span = (((uintptr_t)address + size + common_page_size - 1) & ~(uint64_t)(common_page_size - 1)) - base; }
        else if (type & MEM_DECOMMIT) allocation_range((uintptr_t)address, &base, &span);
        if (type & MEM_RELEASE) memory_release(base, span); else runtime_cache_invalidate(base, span);
    }
    return result;
}

/**
 * @brief kernel32 入口，原释放成功后撤销受管范围，取消提交则只发布缓存失效。
 * @param address 要释放或取消提交的区域地址。
 * @param size 请求的字节数，为 0 时按相应操作使用分配范围。
 * @param type 释放方式，包括 MEM_RELEASE 和 MEM_DECOMMIT。
 * @return 对应 Windows 调用的 BOOL 结果。
 */
static BOOL WINAPI hook_kernel32_virtual_free(LPVOID address, SIZE_T size, DWORD type)
{
    virtual_free_t original = (virtual_free_t)(uintptr_t)
        kernel32_exports[MEMORY_VIRTUAL_FREE].function->target;
    return memory_virtual_free(original, address, size, type);
}

/**
 * @brief kernelbase 入口，原释放成功后撤销受管范围，取消提交则只发布缓存失效。
 * @param address 要释放或取消提交的区域地址。
 * @param size 请求的字节数，为 0 时按相应操作使用分配范围。
 * @param type 释放方式，包括 MEM_RELEASE 和 MEM_DECOMMIT。
 * @return 对应 Windows 调用的 BOOL 结果。
 */
static BOOL WINAPI hook_kernelbase_virtual_free(LPVOID address, SIZE_T size, DWORD type)
{
    virtual_free_t original = (virtual_free_t)(uintptr_t)
        kernelbase_exports[KERNELBASE_MEMORY_FIRST + MEMORY_VIRTUAL_FREE].function->target;
    return memory_virtual_free(original, address, size, type);
}

typedef __typeof__(&VirtualFreeEx) virtual_free_ex_t;

/**
 * @brief 本进程的原释放成功后撤销受管范围，取消提交只发布缓存失效。
 * @param original 对应模块绑定的原 Win32 入口。
 * @param process 操作目标的 Windows 进程句柄。
 * @param address 要释放或取消提交的区域地址。
 * @param size 请求的字节数，为 0 时按相应操作使用分配范围。
 * @param type 释放方式，包括 MEM_RELEASE 和 MEM_DECOMMIT。
 * @return 对应 Windows 调用的 BOOL 结果。
 */
static BOOL memory_virtual_free_ex(virtual_free_ex_t original,
    HANDLE process, LPVOID address, SIZE_T size, DWORD type)
{
    gaddr_t base = 0; uint64_t span = 0;
    bool self = NtCompareObjects(process, GetCurrentProcess()) == 0;
    if (self && (type & MEM_RELEASE) && size == 0) allocation_range((uintptr_t)address, &base, &span);
    BOOL result = original(process, address, size, type);
    if (result != 0 && self) {
        if (size) { base = (uintptr_t)address & ~(uint64_t)(common_page_size - 1); span = (((uintptr_t)address + size + common_page_size - 1) & ~(uint64_t)(common_page_size - 1)) - base; }
        else if (type & MEM_DECOMMIT) allocation_range((uintptr_t)address, &base, &span);
        if (type & MEM_RELEASE) memory_release(base, span); else runtime_cache_invalidate(base, span);
    }
    return result;
}

/**
 * @brief kernel32 入口，本进程的原释放成功后撤销受管范围，取消提交只发布缓存失效。
 * @param process 操作目标的 Windows 进程句柄。
 * @param address 要释放或取消提交的区域地址。
 * @param size 请求的字节数，为 0 时按相应操作使用分配范围。
 * @param type 释放方式，包括 MEM_RELEASE 和 MEM_DECOMMIT。
 * @return 对应 Windows 调用的 BOOL 结果。
 */
static BOOL WINAPI hook_kernel32_virtual_free_ex(HANDLE process, LPVOID address, SIZE_T size, DWORD type)
{
    virtual_free_ex_t original = (virtual_free_ex_t)(uintptr_t)
        kernel32_exports[MEMORY_VIRTUAL_FREE_EX].function->target;
    return memory_virtual_free_ex(original, process, address, size, type);
}

/**
 * @brief kernelbase 入口，本进程的原释放成功后撤销受管范围，取消提交只发布缓存失效。
 * @param process 操作目标的 Windows 进程句柄。
 * @param address 要释放或取消提交的区域地址。
 * @param size 请求的字节数，为 0 时按相应操作使用分配范围。
 * @param type 释放方式，包括 MEM_RELEASE 和 MEM_DECOMMIT。
 * @return 对应 Windows 调用的 BOOL 结果。
 */
static BOOL WINAPI hook_kernelbase_virtual_free_ex(HANDLE process, LPVOID address, SIZE_T size, DWORD type)
{
    virtual_free_ex_t original = (virtual_free_ex_t)(uintptr_t)
        kernelbase_exports[KERNELBASE_MEMORY_FIRST + MEMORY_VIRTUAL_FREE_EX].function->target;
    return memory_virtual_free_ex(original, process, address, size, type);
}

typedef __typeof__(&FlushInstructionCache) flush_instruction_cache_t;

/**
 * @brief 本进程的原刷新成功后发布相应的翻译缓存失效。
 * @param original 对应模块绑定的原 Win32 入口。
 * @param process 操作目标的 Windows 进程句柄。
 * @param address 请求刷新范围的起点，NULL 表示整个进程。
 * @param size 操作范围的字节数。
 * @return 对应 Windows 调用的 BOOL 结果。
 */
static BOOL memory_flush_instruction_cache(flush_instruction_cache_t original,
    HANDLE process, LPCVOID address, SIZE_T size)
{
    BOOL result = original(process, address, size);
    if (result != 0 && (NtCompareObjects(process, GetCurrentProcess()) == 0)) cache_flush_request(address, size);
    return result;
}

/**
 * @brief kernel32 入口，本进程的原刷新成功后发布相应的翻译缓存失效。
 * @param process 操作目标的 Windows 进程句柄。
 * @param address 请求刷新范围的起点，NULL 表示整个进程。
 * @param size 操作范围的字节数。
 * @return 对应 Windows 调用的 BOOL 结果。
 */
static BOOL WINAPI hook_kernel32_flush_instruction_cache(HANDLE process, LPCVOID address, SIZE_T size)
{
    flush_instruction_cache_t original = (flush_instruction_cache_t)(uintptr_t)
        kernel32_exports[MEMORY_FLUSH_INSTRUCTION_CACHE].function->target;
    return memory_flush_instruction_cache(original, process, address, size);
}

/**
 * @brief kernelbase 入口，本进程的原刷新成功后发布相应的翻译缓存失效。
 * @param process 操作目标的 Windows 进程句柄。
 * @param address 请求刷新范围的起点，NULL 表示整个进程。
 * @param size 操作范围的字节数。
 * @return 对应 Windows 调用的 BOOL 结果。
 */
static BOOL WINAPI hook_kernelbase_flush_instruction_cache(HANDLE process, LPCVOID address, SIZE_T size)
{
    flush_instruction_cache_t original = (flush_instruction_cache_t)(uintptr_t)
        kernelbase_exports[KERNELBASE_MEMORY_FIRST + MEMORY_FLUSH_INSTRUCTION_CACHE].function->target;
    return memory_flush_instruction_cache(original, process, address, size);
}

typedef __typeof__(&VirtualQuery) virtual_query_t;

/**
 * @brief 在 Windows 返回基本内存信息后提供 GUEST 可见的页保护和区段长度。
 * @param original 对应模块绑定的原 Win32 入口。
 * @param address 查询所在页的目标地址。
 * @param[out] info 接收基本内存信息，成功后可能按 GUEST 视图修正。
 * @param length 输出缓冲区的字节容量。
 * @return Windows 实际返回的字节数，失败时为 0。
 */
static SIZE_T memory_virtual_query(virtual_query_t original,
    LPCVOID address, PMEMORY_BASIC_INFORMATION info, SIZE_T length)
{
    SIZE_T result = original(address, info, length);
    if (result != 0) memory_query_view(info);
    return result;
}

/**
 * @brief kernel32 入口，在 Windows 返回基本内存信息后提供 GUEST 可见的页保护和区段长度。
 * @param address 查询所在页的目标地址。
 * @param[out] info 接收基本内存信息，成功后可能按 GUEST 视图修正。
 * @param length 输出缓冲区的字节容量。
 * @return Windows 实际返回的字节数，失败时为 0。
 */
static SIZE_T WINAPI hook_kernel32_virtual_query(LPCVOID address, PMEMORY_BASIC_INFORMATION info, SIZE_T length)
{
    virtual_query_t original = (virtual_query_t)(uintptr_t)
        kernel32_exports[MEMORY_VIRTUAL_QUERY].function->target;
    return memory_virtual_query(original, address, info, length);
}

/**
 * @brief kernelbase 入口，在 Windows 返回基本内存信息后提供 GUEST 可见的页保护和区段长度。
 * @param address 查询所在页的目标地址。
 * @param[out] info 接收基本内存信息，成功后可能按 GUEST 视图修正。
 * @param length 输出缓冲区的字节容量。
 * @return Windows 实际返回的字节数，失败时为 0。
 */
static SIZE_T WINAPI hook_kernelbase_virtual_query(LPCVOID address, PMEMORY_BASIC_INFORMATION info, SIZE_T length)
{
    virtual_query_t original = (virtual_query_t)(uintptr_t)
        kernelbase_exports[KERNELBASE_MEMORY_FIRST + MEMORY_VIRTUAL_QUERY].function->target;
    return memory_virtual_query(original, address, info, length);
}

typedef __typeof__(&VirtualQueryEx) virtual_query_ex_t;

/**
 * @brief 为本进程成功返回的查询提供 GUEST 可见的页保护和区段长度。
 * @param original 对应模块绑定的原 Win32 入口。
 * @param process 操作目标的 Windows 进程句柄。
 * @param address 查询所在页的目标地址。
 * @param[out] info 接收基本内存信息，成功后可能按 GUEST 视图修正。
 * @param length 输出缓冲区的字节容量。
 * @return Windows 实际返回的字节数，失败时为 0。
 */
static SIZE_T memory_virtual_query_ex(virtual_query_ex_t original,
    HANDLE process, LPCVOID address, PMEMORY_BASIC_INFORMATION info, SIZE_T length)
{
    SIZE_T result = original(process, address, info, length);
    if (result != 0 && (NtCompareObjects(process, GetCurrentProcess()) == 0)) memory_query_view(info);
    return result;
}

/**
 * @brief kernel32 入口，为本进程成功返回的查询提供 GUEST 可见的页保护和区段长度。
 * @param process 操作目标的 Windows 进程句柄。
 * @param address 查询所在页的目标地址。
 * @param[out] info 接收基本内存信息，成功后可能按 GUEST 视图修正。
 * @param length 输出缓冲区的字节容量。
 * @return Windows 实际返回的字节数，失败时为 0。
 */
static SIZE_T WINAPI hook_kernel32_virtual_query_ex(HANDLE process, LPCVOID address, PMEMORY_BASIC_INFORMATION info, SIZE_T length)
{
    virtual_query_ex_t original = (virtual_query_ex_t)(uintptr_t)
        kernel32_exports[MEMORY_VIRTUAL_QUERY_EX].function->target;
    return memory_virtual_query_ex(original, process, address, info, length);
}

/**
 * @brief kernelbase 入口，为本进程成功返回的查询提供 GUEST 可见的页保护和区段长度。
 * @param process 操作目标的 Windows 进程句柄。
 * @param address 查询所在页的目标地址。
 * @param[out] info 接收基本内存信息，成功后可能按 GUEST 视图修正。
 * @param length 输出缓冲区的字节容量。
 * @return Windows 实际返回的字节数，失败时为 0。
 */
static SIZE_T WINAPI hook_kernelbase_virtual_query_ex(HANDLE process, LPCVOID address, PMEMORY_BASIC_INFORMATION info, SIZE_T length)
{
    virtual_query_ex_t original = (virtual_query_ex_t)(uintptr_t)
        kernelbase_exports[KERNELBASE_MEMORY_FIRST + MEMORY_VIRTUAL_QUERY_EX].function->target;
    return memory_virtual_query_ex(original, process, address, info, length);
}

/**
 * @brief kernelbase 入口，转交扩展分配参数并登记成功的本进程分配。
 * @param process 目标进程句柄，NULL 表示本进程。
 * @param address 首选分配地址，NULL 由 Windows 选择。
 * @param size 操作范围的字节数。
 * @param type Windows 分配类型标志，包括保留、提交等。
 * @param protect 请求的 Windows 页面保护标志。
 * @param parameters Windows 内存扩展参数数组。
 * @param count 扩展参数的元素个数。
 * @return Windows 返回的实际地址，失败时为 NULL。
 */
static PVOID WINAPI hook_kernelbase_virtual_alloc2(HANDLE process, PVOID address, SIZE_T size, ULONG type, ULONG protect, MEM_EXTENDED_PARAMETER *parameters, ULONG count)
{
    PVOID result = ((__typeof__(&VirtualAlloc2))(uintptr_t)kernelbase_exports[KERNELBASE_VIRTUAL_ALLOC2].function->target)(process, address, size, type, protect, parameters, count);
    if (result != 0 && (process == NULL || NtCompareObjects(process, GetCurrentProcess()) == 0)) alloc_commit(type, protect, (uintptr_t)result, (uint64_t)size + ((address ? (uintptr_t)address : (uintptr_t)result) - (uintptr_t)result));
    return result;
}

/**
 * @brief kernelbase 入口，原应用分配成功后登记本进程的实际范围及执行保护。
 * @param address 首选分配地址，NULL 由 Windows 选择。
 * @param size 操作范围的字节数。
 * @param type Windows 分配类型标志，包括保留、提交等。
 * @param protect 请求的 Windows 页面保护标志。
 * @return Windows 返回的实际地址，失败时为 NULL。
 */
static PVOID WINAPI hook_kernelbase_virtual_alloc_from_app(PVOID address, SIZE_T size, ULONG type, ULONG protect)
{
    PVOID result = ((__typeof__(&VirtualAllocFromApp))(uintptr_t)kernelbase_exports[KERNELBASE_VIRTUAL_ALLOC_FROM_APP].function->target)(address, size, type, protect);
    if (result != 0) alloc_commit(type, protect, (uintptr_t)result, (uint64_t)size + ((address ? (uintptr_t)address : (uintptr_t)result) - (uintptr_t)result));
    return result;
}

/**
 * @brief kernelbase 入口，转交应用分配入口的扩展参数并登记成功的本进程分配。
 * @param process 目标进程句柄，NULL 表示本进程。
 * @param address 首选分配地址，NULL 由 Windows 选择。
 * @param size 操作范围的字节数。
 * @param type Windows 分配类型标志，包括保留、提交等。
 * @param protect 请求的 Windows 页面保护标志。
 * @param parameters Windows 内存扩展参数数组。
 * @param count 扩展参数的元素个数。
 * @return Windows 返回的实际地址，失败时为 NULL。
 */
static PVOID WINAPI hook_kernelbase_virtual_alloc2_from_app(HANDLE process, PVOID address, SIZE_T size, ULONG type, ULONG protect, MEM_EXTENDED_PARAMETER *parameters, ULONG count)
{
    PVOID result = ((__typeof__(&VirtualAlloc2FromApp))(uintptr_t)kernelbase_exports[KERNELBASE_VIRTUAL_ALLOC2_FROM_APP].function->target)(process, address, size, type, protect, parameters, count);
    if (result != 0 && (process == NULL || NtCompareObjects(process, GetCurrentProcess()) == 0)) alloc_commit(type, protect, (uintptr_t)result, (uint64_t)size + ((address ? (uintptr_t)address : (uintptr_t)result) - (uintptr_t)result));
    return result;
}

/**
 * @brief kernelbase 入口，原应用改权成功后提交页范围及 GUEST 可见旧保护。
 * @param address 请求更改保护的起始地址。
 * @param size 操作范围的字节数。
 * @param protect 请求的 Windows 页面保护标志。
 * @param[out] previous 接收首页旧保护，必要时由受管视图修正。
 * @return 对应 Windows 调用的 BOOL 结果。
 */
static BOOL WINAPI hook_kernelbase_virtual_protect_from_app(PVOID address, SIZE_T size, ULONG protect, PULONG previous)
{
    BOOL result = ((__typeof__(&VirtualProtectFromApp))(uintptr_t)kernelbase_exports[KERNELBASE_VIRTUAL_PROTECT_FROM_APP].function->target)(address, size, protect, previous);
    if (result != 0) win32_protection_commit("VirtualProtectFromApp", (uintptr_t)address, size, protect, previous);
    return result;
}

/**
 * @brief 本进程原 NT 分配成功后登记系统回写范围。
 * @details `hook_ntdll_nt_allocate_virtual_memory_instruction` 是直接系统调用入口，
 * 按实际指令 ABI 将下列实参交给本处理体，并把其返回状态交给系统调用续行。
 * `hook_ntdll_nt_allocate_virtual_memory_original` 为零参数取址函数，
 * 返回本次调用借用的普通 NtAllocateVirtualMemory 入口。
 * @param process 操作目标的 Windows 进程句柄。
 * @param[in,out] address 输入首选基址，成功时接收系统分配基址。
 * @param zero_bits 按原 NT 接口交付的基址高位约束。
 * @param[in,out] size 输入请求字节数，成功时接收实际范围的字节数。
 * @param type Windows 分配类型标志，包括保留、提交等。
 * @param protect 请求的 Windows 页面保护标志。
 * @return 原生调用状态。
 */
static NTSTATUS NTAPI hook_ntdll_nt_allocate_virtual_memory(HANDLE process, PVOID *address, ULONG_PTR zero_bits, PSIZE_T size, ULONG type, ULONG protect)
{
    NTSTATUS result = hook_ntdll_nt_allocate_virtual_memory_original()(process, address, zero_bits, size, type, protect);
    if (NT_SUCCESS(result) && (NtCompareObjects(process, GetCurrentProcess()) == 0)) alloc_commit(type, protect, (uintptr_t)*address, (uint64_t)*size);
    return result;
}

/**
 * @brief 本进程原 NT 分配成功后登记系统回写范围。
 * @details `hook_ntdll_nt_allocate_virtual_memory_ex_instruction` 是直接系统调用入口，
 * 按实际指令 ABI 将下列实参交给本处理体，并把其返回状态交给系统调用续行。
 * `hook_ntdll_nt_allocate_virtual_memory_ex_original` 为零参数取址函数，
 * 返回本次调用借用的普通 NtAllocateVirtualMemoryEx 入口。
 * @param process 操作目标的 Windows 进程句柄。
 * @param[in,out] address 输入首选基址，成功时接收系统分配基址。
 * @param[in,out] size 输入请求字节数，成功时接收实际范围的字节数。
 * @param type Windows 分配类型标志，包括保留、提交等。
 * @param protect 请求的 Windows 页面保护标志。
 * @param parameters Windows 内存扩展参数数组。
 * @param count 扩展参数的元素个数。
 * @return 原生调用状态。
 */
static NTSTATUS NTAPI hook_ntdll_nt_allocate_virtual_memory_ex(HANDLE process, PVOID *address, PSIZE_T size, ULONG type, ULONG protect, MEM_EXTENDED_PARAMETER *parameters, ULONG count)
{
    NTSTATUS result = hook_ntdll_nt_allocate_virtual_memory_ex_original()(process, address, size, type, protect, parameters, count);
    if (NT_SUCCESS(result) && (NtCompareObjects(process, GetCurrentProcess()) == 0)) alloc_commit(type, protect, (uintptr_t)*address, (uint64_t)*size);
    return result;
}

/**
 * @brief 用原 NT 改权回写的本进程范围发布保护，并修正 GUEST 可见旧保护。
 * @details `hook_ntdll_nt_protect_virtual_memory_instruction` 是直接系统调用入口，
 * 按实际指令 ABI 将下列实参交给本处理体，并把其返回状态交给系统调用续行。
 * `hook_ntdll_nt_protect_virtual_memory_original` 为零参数取址函数，
 * 返回本次调用借用的普通 NtProtectVirtualMemory 入口。
 * @param process 操作目标的 Windows 进程句柄。
 * @param[in,out] address 输入请求地址，成功时接收实际范围基址。
 * @param[in,out] size 输入请求字节数，成功时接收实际范围的字节数。
 * @param protect 请求的 Windows 页面保护标志。
 * @param[out] previous 接收首页旧保护，必要时由受管视图修正。
 * @return 原生调用状态。
 */
static NTSTATUS NTAPI hook_ntdll_nt_protect_virtual_memory(HANDLE process, PVOID *address, PSIZE_T size, ULONG protect, PULONG previous)
{
    NTSTATUS result = hook_ntdll_nt_protect_virtual_memory_original()(process, address, size, protect, previous);
    if (NT_SUCCESS(result) && NtCompareObjects(process, GetCurrentProcess()) == 0)
        memory_commit_protection_result("NtProtectVirtualMemory", (uintptr_t)*address, *size, protect, previous);
    return result;
}

/**
 * @brief 按成功回写的本进程范围完成释放或取消提交，分别撤销 region 或仅发布缓存失效。
 * @details `hook_ntdll_nt_free_virtual_memory_instruction` 是直接系统调用入口，
 * 按实际指令 ABI 将下列实参交给本处理体，并把其返回状态交给系统调用续行。
 * `hook_ntdll_nt_free_virtual_memory_original` 为零参数取址函数，
 * 返回本次调用借用的普通 NtFreeVirtualMemory 入口。
 * @param process 操作目标的 Windows 进程句柄。
 * @param[in,out] address 输入请求地址，成功时接收实际范围基址。
 * @param[in,out] size 输入请求字节数，成功时接收实际范围的字节数。
 * @param type 释放方式，包括 MEM_RELEASE 和 MEM_DECOMMIT。
 * @return 原生调用状态。
 */
static NTSTATUS NTAPI hook_ntdll_nt_free_virtual_memory(HANDLE process, PVOID *address, PSIZE_T size, ULONG type)
{
    gaddr_t base = 0; uint64_t span = 0;
    bool self = NtCompareObjects(process, GetCurrentProcess()) == 0;
    NTSTATUS result = hook_ntdll_nt_free_virtual_memory_original()(process, address, size, type);
    if (NT_SUCCESS(result) && self) {
        base = (uintptr_t)*address; span = *size;
        if (type & MEM_RELEASE) memory_release(base, span); else runtime_cache_invalidate(base, span);
    }
    return result;
}

/**
 * @brief 本进程原 NT 刷新成功后发布翻译缓存失效。
 * @details `hook_ntdll_nt_flush_instruction_cache_instruction` 是直接系统调用入口，
 * 按实际指令 ABI 将下列实参交给本处理体，并把其返回状态交给系统调用续行。
 * `hook_ntdll_nt_flush_instruction_cache_original` 为零参数取址函数，
 * 返回本次调用借用的普通 NtFlushInstructionCache 入口。
 * @param process 操作目标的 Windows 进程句柄。
 * @param address 请求刷新范围的起点，NULL 表示整个进程。
 * @param size 操作范围的字节数。
 * @return 原生调用状态。
 */
static NTSTATUS NTAPI hook_ntdll_nt_flush_instruction_cache(HANDLE process, PVOID address, SIZE_T size)
{
    NTSTATUS result = hook_ntdll_nt_flush_instruction_cache_original()(process, address, size);
    if (NT_SUCCESS(result) && (NtCompareObjects(process, GetCurrentProcess()) == 0)) cache_flush_request(address, size);
    return result;
}

/**
 * @brief 本进程原 NT 基本信息查询成功后提供 GUEST 保护视图。
 * @details `hook_ntdll_nt_query_virtual_memory_instruction` 是直接系统调用入口，
 * 按实际指令 ABI 将下列实参交给本处理体，并把其返回状态交给系统调用续行。
 * `hook_ntdll_nt_query_virtual_memory_original` 为零参数取址函数，
 * 返回本次调用借用的普通 NtQueryVirtualMemory 入口。
 * @param process 操作目标的 Windows 进程句柄。
 * @param address 查询所在页的目标地址。
 * @param info_class 指定 Windows 输出结构，GUEST 视图只处理 MemoryBasicInformation。
 * @param[out] info 接收所选类别的查询结果。
 * @param length 输出缓冲区的字节容量。
 * @param[out] returned 可选，接收 Windows 报告的字节数。
 * @return 原生调用状态。
 */
static NTSTATUS NTAPI hook_ntdll_nt_query_virtual_memory(HANDLE process, PVOID address, MEMORY_INFORMATION_CLASS info_class, PVOID info, SIZE_T length, PSIZE_T returned)
{
    NTSTATUS result = hook_ntdll_nt_query_virtual_memory_original()(process, address, info_class, info, length, returned);
    if (NT_SUCCESS(result) && (NtCompareObjects(process, GetCurrentProcess()) == 0) && info_class == MemoryBasicInformation)
        memory_query_view(info);
    return result;
}

typedef __typeof__(&MapViewOfFile) map_view_of_file_t;

/**
 * @brief 原映射成功后登记 Windows 在本进程实际建立的视图。
 * @param original 对应模块绑定的原 Win32 入口。
 * @param mapping Windows 文件映射对象句柄。
 * @param access 请求的 FILE_MAP_* 视图访问权。
 * @param offset_high 文件偏移的高 32 位。
 * @param offset_low 文件偏移的低 32 位。
 * @param size 请求映射的字节数，0 表示从偏移处映射到映射对象末尾。
 * @return Windows 返回的实际地址，失败时为 NULL。
 */
static LPVOID memory_map_view_of_file(map_view_of_file_t original,
    HANDLE mapping, DWORD access, DWORD offset_high, DWORD offset_low, SIZE_T size)
{
    LPVOID result = original(mapping, access, offset_high, offset_low, size);
    if (result != 0) {
        mapping_commit_address((uintptr_t)result);
    }
    return result;
}

/**
 * @brief kernel32 入口，原映射成功后登记 Windows 在本进程实际建立的视图。
 * @param mapping Windows 文件映射对象句柄。
 * @param access 请求的 FILE_MAP_* 视图访问权。
 * @param offset_high 文件偏移的高 32 位。
 * @param offset_low 文件偏移的低 32 位。
 * @param size 请求映射的字节数，0 表示从偏移处映射到映射对象末尾。
 * @return Windows 返回的实际地址，失败时为 NULL。
 */
static LPVOID WINAPI hook_kernel32_map_view_of_file(HANDLE mapping, DWORD access, DWORD offset_high, DWORD offset_low, SIZE_T size)
{
    map_view_of_file_t original = (map_view_of_file_t)(uintptr_t)
        kernel32_exports[MEMORY_MAP_VIEW_OF_FILE].function->target;
    return memory_map_view_of_file(original, mapping, access, offset_high, offset_low, size);
}

/**
 * @brief kernelbase 入口，原映射成功后登记 Windows 在本进程实际建立的视图。
 * @param mapping Windows 文件映射对象句柄。
 * @param access 请求的 FILE_MAP_* 视图访问权。
 * @param offset_high 文件偏移的高 32 位。
 * @param offset_low 文件偏移的低 32 位。
 * @param size 请求映射的字节数，0 表示从偏移处映射到映射对象末尾。
 * @return Windows 返回的实际地址，失败时为 NULL。
 */
static LPVOID WINAPI hook_kernelbase_map_view_of_file(HANDLE mapping, DWORD access, DWORD offset_high, DWORD offset_low, SIZE_T size)
{
    map_view_of_file_t original = (map_view_of_file_t)(uintptr_t)
        kernelbase_exports[KERNELBASE_MEMORY_FIRST + MEMORY_MAP_VIEW_OF_FILE].function->target;
    return memory_map_view_of_file(original, mapping, access, offset_high, offset_low, size);
}

typedef __typeof__(&MapViewOfFileEx) map_view_of_file_ex_t;

/**
 * @brief 转交首选基址并登记原调用实际返回的视图。
 * @param original 对应模块绑定的原 Win32 入口。
 * @param mapping Windows 文件映射对象句柄。
 * @param access 请求的 FILE_MAP_* 视图访问权。
 * @param offset_high 文件偏移的高 32 位。
 * @param offset_low 文件偏移的低 32 位。
 * @param size 请求映射的字节数，0 表示从偏移处映射到映射对象末尾。
 * @param address 视图首选基址，NULL 由 Windows 选择。
 * @return Windows 返回的实际地址，失败时为 NULL。
 */
static LPVOID memory_map_view_of_file_ex(map_view_of_file_ex_t original,
    HANDLE mapping, DWORD access, DWORD offset_high, DWORD offset_low, SIZE_T size, LPVOID address)
{
    LPVOID result = original(mapping, access, offset_high, offset_low, size, address);
    if (result != 0) {
        mapping_commit_address((uintptr_t)result);
    }
    return result;
}

/**
 * @brief kernel32 入口，转交首选基址并登记原调用实际返回的视图。
 * @param mapping Windows 文件映射对象句柄。
 * @param access 请求的 FILE_MAP_* 视图访问权。
 * @param offset_high 文件偏移的高 32 位。
 * @param offset_low 文件偏移的低 32 位。
 * @param size 请求映射的字节数，0 表示从偏移处映射到映射对象末尾。
 * @param address 视图首选基址，NULL 由 Windows 选择。
 * @return Windows 返回的实际地址，失败时为 NULL。
 */
static LPVOID WINAPI hook_kernel32_map_view_of_file_ex(HANDLE mapping, DWORD access, DWORD offset_high, DWORD offset_low, SIZE_T size, LPVOID address)
{
    map_view_of_file_ex_t original = (map_view_of_file_ex_t)(uintptr_t)
        kernel32_exports[MEMORY_MAP_VIEW_OF_FILE_EX].function->target;
    return memory_map_view_of_file_ex(original, mapping, access, offset_high, offset_low, size, address);
}

/**
 * @brief kernelbase 入口，转交首选基址并登记原调用实际返回的视图。
 * @param mapping Windows 文件映射对象句柄。
 * @param access 请求的 FILE_MAP_* 视图访问权。
 * @param offset_high 文件偏移的高 32 位。
 * @param offset_low 文件偏移的低 32 位。
 * @param size 请求映射的字节数，0 表示从偏移处映射到映射对象末尾。
 * @param address 视图首选基址，NULL 由 Windows 选择。
 * @return Windows 返回的实际地址，失败时为 NULL。
 */
static LPVOID WINAPI hook_kernelbase_map_view_of_file_ex(HANDLE mapping, DWORD access, DWORD offset_high, DWORD offset_low, SIZE_T size, LPVOID address)
{
    map_view_of_file_ex_t original = (map_view_of_file_ex_t)(uintptr_t)
        kernelbase_exports[KERNELBASE_MEMORY_FIRST + MEMORY_MAP_VIEW_OF_FILE_EX].function->target;
    return memory_map_view_of_file_ex(original, mapping, access, offset_high, offset_low, size, address);
}

typedef __typeof__(&MapViewOfFileExNuma) map_view_of_file_ex_numa_t;

/**
 * @brief 转交首选基址及 NUMA 节点并登记实际返回的视图。
 * @param original 对应模块绑定的原 Win32 入口。
 * @param mapping Windows 文件映射对象句柄。
 * @param access 请求的 FILE_MAP_* 视图访问权。
 * @param offset_high 文件偏移的高 32 位。
 * @param offset_low 文件偏移的低 32 位。
 * @param size 请求映射的字节数，0 表示从偏移处映射到映射对象末尾。
 * @param address 视图首选基址，NULL 由 Windows 选择。
 * @param node Windows 分配或映射的首选 NUMA 节点。
 * @return Windows 返回的实际地址，失败时为 NULL。
 */
static LPVOID memory_map_view_of_file_ex_numa(map_view_of_file_ex_numa_t original,
    HANDLE mapping, DWORD access, DWORD offset_high, DWORD offset_low, SIZE_T size, LPVOID address, DWORD node)
{
    LPVOID result = original(mapping, access, offset_high, offset_low, size, address, node);
    if (result != 0) {
        mapping_commit_address((uintptr_t)result);
    }
    return result;
}

/**
 * @brief kernel32 入口，转交首选基址及 NUMA 节点并登记实际返回的视图。
 * @param mapping Windows 文件映射对象句柄。
 * @param access 请求的 FILE_MAP_* 视图访问权。
 * @param offset_high 文件偏移的高 32 位。
 * @param offset_low 文件偏移的低 32 位。
 * @param size 请求映射的字节数，0 表示从偏移处映射到映射对象末尾。
 * @param address 视图首选基址，NULL 由 Windows 选择。
 * @param node Windows 分配或映射的首选 NUMA 节点。
 * @return Windows 返回的实际地址，失败时为 NULL。
 */
static LPVOID WINAPI hook_kernel32_map_view_of_file_ex_numa(HANDLE mapping, DWORD access, DWORD offset_high, DWORD offset_low, SIZE_T size, LPVOID address, DWORD node)
{
    map_view_of_file_ex_numa_t original = (map_view_of_file_ex_numa_t)(uintptr_t)
        kernel32_exports[MEMORY_MAP_VIEW_OF_FILE_EX_NUMA].function->target;
    return memory_map_view_of_file_ex_numa(original, mapping, access, offset_high, offset_low, size, address, node);
}

/**
 * @brief kernelbase 入口，转交首选基址及 NUMA 节点并登记实际返回的视图。
 * @param mapping Windows 文件映射对象句柄。
 * @param access 请求的 FILE_MAP_* 视图访问权。
 * @param offset_high 文件偏移的高 32 位。
 * @param offset_low 文件偏移的低 32 位。
 * @param size 请求映射的字节数，0 表示从偏移处映射到映射对象末尾。
 * @param address 视图首选基址，NULL 由 Windows 选择。
 * @param node Windows 分配或映射的首选 NUMA 节点。
 * @return Windows 返回的实际地址，失败时为 NULL。
 */
static LPVOID WINAPI hook_kernelbase_map_view_of_file_ex_numa(HANDLE mapping, DWORD access, DWORD offset_high, DWORD offset_low, SIZE_T size, LPVOID address, DWORD node)
{
    map_view_of_file_ex_numa_t original = (map_view_of_file_ex_numa_t)(uintptr_t)
        kernelbase_exports[KERNELBASE_MEMORY_FIRST + MEMORY_MAP_VIEW_OF_FILE_EX_NUMA].function->target;
    return memory_map_view_of_file_ex_numa(original, mapping, access, offset_high, offset_low, size, address, node);
}

typedef __typeof__(&UnmapViewOfFile) unmap_view_of_file_t;

/**
 * @brief 保存原视图范围，Windows 解除映射成功后移除登记并失效翻译。
 * @param original 对应模块绑定的原 Win32 入口。
 * @param address 要解除映射的视图地址。
 * @return 对应 Windows 调用的 BOOL 结果。
 */
static BOOL memory_unmap_view_of_file(unmap_view_of_file_t original,
    LPCVOID address)
{
    gaddr_t base = 0; uint64_t span = 0;
    allocation_range((uintptr_t)address, &base, &span);
    BOOL result = original(address);
    if (result != 0) {
        memory_unmap_commit(base, span);
    }
    return result;
}

/**
 * @brief kernel32 入口，保存原视图范围，Windows 解除映射成功后移除登记并失效翻译。
 * @param address 要解除映射的视图地址。
 * @return 对应 Windows 调用的 BOOL 结果。
 */
static BOOL WINAPI hook_kernel32_unmap_view_of_file(LPCVOID address)
{
    unmap_view_of_file_t original = (unmap_view_of_file_t)(uintptr_t)
        kernel32_exports[MEMORY_UNMAP_VIEW_OF_FILE].function->target;
    return memory_unmap_view_of_file(original, address);
}

/**
 * @brief kernelbase 入口，保存原视图范围，Windows 解除映射成功后移除登记并失效翻译。
 * @param address 要解除映射的视图地址。
 * @return 对应 Windows 调用的 BOOL 结果。
 */
static BOOL WINAPI hook_kernelbase_unmap_view_of_file(LPCVOID address)
{
    unmap_view_of_file_t original = (unmap_view_of_file_t)(uintptr_t)
        kernelbase_exports[KERNELBASE_MEMORY_FIRST + MEMORY_UNMAP_VIEW_OF_FILE].function->target;
    return memory_unmap_view_of_file(original, address);
}

/**
 * @brief kernelbase 入口，转交扩展映射参数，原调用成功后登记本进程视图。
 * @param mapping Windows 文件映射对象句柄。
 * @param process 操作目标的 Windows 进程句柄。
 * @param address 视图首选基址，NULL 由 Windows 选择。
 * @param offset 视图在映射对象内的字节偏移。
 * @param size 请求映射的字节数，0 表示从偏移处映射到映射对象末尾。
 * @param type 系统映射操作的分配标志。
 * @param protect 请求的 Windows 页面保护标志。
 * @param parameters Windows 内存扩展参数数组。
 * @param count 扩展参数的元素个数。
 * @return Windows 返回的实际地址，失败时为 NULL。
 */
static PVOID WINAPI hook_kernelbase_map_view_of_file3(HANDLE mapping, HANDLE process, PVOID address, ULONG64 offset, SIZE_T size, ULONG type, ULONG protect, MEM_EXTENDED_PARAMETER *parameters, ULONG count)
{
    PVOID result = ((__typeof__(&MapViewOfFile3))(uintptr_t)kernelbase_exports[KERNELBASE_MAP_VIEW_OF_FILE3].function->target)(mapping, process, address, offset, size, type, protect, parameters, count);
    if (result != 0 && (NtCompareObjects(process, GetCurrentProcess()) == 0)) {
        mapping_commit_address((uintptr_t)result);
    }
    return result;
}

/**
 * @brief kernelbase 入口，转交应用扩展映射参数，原调用成功后登记本进程视图。
 * @param mapping Windows 文件映射对象句柄。
 * @param process 操作目标的 Windows 进程句柄。
 * @param address 视图首选基址，NULL 由 Windows 选择。
 * @param offset 视图在映射对象内的字节偏移。
 * @param size 请求映射的字节数，0 表示从偏移处映射到映射对象末尾。
 * @param type 系统映射操作的分配标志。
 * @param protect 请求的 Windows 页面保护标志。
 * @param parameters Windows 内存扩展参数数组。
 * @param count 扩展参数的元素个数。
 * @return Windows 返回的实际地址，失败时为 NULL。
 */
static PVOID WINAPI hook_kernelbase_map_view_of_file3_from_app(HANDLE mapping, HANDLE process, PVOID address, ULONG64 offset, SIZE_T size, ULONG type, ULONG protect, MEM_EXTENDED_PARAMETER *parameters, ULONG count)
{
    PVOID result = ((__typeof__(&MapViewOfFile3FromApp))(uintptr_t)kernelbase_exports[KERNELBASE_MAP_VIEW_OF_FILE3_FROM_APP].function->target)(mapping, process, address, offset, size, type, protect, parameters, count);
    if (result != 0 && (NtCompareObjects(process, GetCurrentProcess()) == 0)) {
        mapping_commit_address((uintptr_t)result);
    }
    return result;
}

/**
 * @brief kernelbase 入口，原应用映射成功后登记实际本进程视图。
 * @param mapping Windows 文件映射对象句柄。
 * @param access 请求的 FILE_MAP_* 视图访问权。
 * @param offset 视图在映射对象内的字节偏移。
 * @param size 请求映射的字节数，0 表示从偏移处映射到映射对象末尾。
 * @return Windows 返回的实际地址，失败时为 NULL。
 */
static PVOID WINAPI hook_kernelbase_map_view_of_file_from_app(HANDLE mapping, ULONG access, ULONG64 offset, SIZE_T size)
{
    PVOID result = ((__typeof__(&MapViewOfFileFromApp))(uintptr_t)kernelbase_exports[KERNELBASE_MAP_VIEW_OF_FILE_FROM_APP].function->target)(mapping, access, offset, size);
    if (result != 0) {
        mapping_commit_address((uintptr_t)result);
    }
    return result;
}

/**
 * @brief kernelbase 入口，转交 NUMA 请求，原映射成功后登记本进程的实际视图。
 * @param mapping Windows 文件映射对象句柄。
 * @param process 操作目标的 Windows 进程句柄。
 * @param offset 视图在映射对象内的字节偏移。
 * @param address 视图首选基址，NULL 由 Windows 选择。
 * @param size 请求映射的字节数，0 表示从偏移处映射到映射对象末尾。
 * @param type 系统映射操作的分配标志。
 * @param protect 请求的 Windows 页面保护标志。
 * @param node Windows 分配或映射的首选 NUMA 节点。
 * @return Windows 返回的实际地址，失败时为 NULL。
 */
static PVOID WINAPI hook_kernelbase_map_view_of_file_numa2(HANDLE mapping, HANDLE process, ULONG64 offset, PVOID address, SIZE_T size, ULONG type, ULONG protect, ULONG node)
{
    PVOID result = ((__typeof__(&MapViewOfFileNuma2))(uintptr_t)kernelbase_exports[KERNELBASE_MAP_VIEW_OF_FILE_NUMA2].function->target)(mapping, process, offset, address, size, type, protect, node);
    if (result != 0 && (NtCompareObjects(process, GetCurrentProcess()) == 0)) {
        mapping_commit_address((uintptr_t)result);
    }
    return result;
}

/**
 * @brief kernelbase 入口，保存本进程视图范围，原解除映射成功后移除登记。
 * @param process 操作目标的 Windows 进程句柄。
 * @param address 要解除映射的视图地址。
 * @param flags 转交 Windows 的解除映射标志。
 * @return 对应 Windows 调用的 BOOL 结果。
 */
static BOOL WINAPI hook_kernelbase_unmap_view_of_file2(HANDLE process, PVOID address, ULONG flags)
{
    gaddr_t base = 0; uint64_t span = 0;
    bool self = NtCompareObjects(process, GetCurrentProcess()) == 0;
    if (self) allocation_range((uintptr_t)address, &base, &span);
    BOOL result = ((__typeof__(&UnmapViewOfFile2))(uintptr_t)kernelbase_exports[KERNELBASE_UNMAP_VIEW_OF_FILE2].function->target)(process, address, flags);
    if (result != 0 && self) {
        memory_unmap_commit(base, span);
    }
    return result;
}

/**
 * @brief kernelbase 入口，保存本进程视图范围，原解除映射成功后移除登记。
 * @param address 要解除映射的视图地址。
 * @param flags 转交 Windows 的解除映射标志。
 * @return 对应 Windows 调用的 BOOL 结果。
 */
static BOOL WINAPI hook_kernelbase_unmap_view_of_file_ex(PVOID address, ULONG flags)
{
    gaddr_t base = 0; uint64_t span = 0;
    allocation_range((uintptr_t)address, &base, &span);
    BOOL result = ((__typeof__(&UnmapViewOfFileEx))(uintptr_t)kernelbase_exports[KERNELBASE_UNMAP_VIEW_OF_FILE_EX].function->target)(address, flags);
    if (result != 0) {
        memory_unmap_commit(base, span);
    }
    return result;
}

/**
 * @brief 用原 NT 映射成功回写的基址和大小登记本进程视图。
 * @details `hook_ntdll_nt_map_view_of_section_instruction` 是直接系统调用入口，
 * 按实际指令 ABI 将下列实参交给本处理体，并把其返回状态交给系统调用续行。
 * `hook_ntdll_nt_map_view_of_section_original` 为零参数取址函数，
 * 返回本次调用借用的普通 NtMapViewOfSection 入口。
 * @param section Windows 节对象句柄。
 * @param process 操作目标的 Windows 进程句柄。
 * @param[in,out] address 输入首选基址，成功时接收实际视图基址。
 * @param zero_bits 按原 NT 接口交付的基址高位约束。
 * @param commit_size 请求初始提交的字节数。
 * @param[in,out] offset 可选，提供节内字节偏移并接收系统采用的偏移。
 * @param[in,out] view_size 输入请求字节数，成功时接收实际视图字节数。
 * @param inherit 指定视图在创建子进程时的继承方式。
 * @param type 系统映射操作的分配标志。
 * @param protect 请求的 Windows 页面保护标志。
 * @return 原生调用状态。
 */
static NTSTATUS NTAPI hook_ntdll_nt_map_view_of_section(HANDLE section, HANDLE process, PVOID *address, ULONG_PTR zero_bits, SIZE_T commit_size, PLARGE_INTEGER offset, PSIZE_T view_size, ULONG inherit, ULONG type, ULONG protect)
{
    NTSTATUS result = hook_ntdll_nt_map_view_of_section_original()(section, process, address, zero_bits, commit_size, offset, view_size, inherit, type, protect);
    if (NT_SUCCESS(result) && (NtCompareObjects(process, GetCurrentProcess()) == 0)) {
        memory_commit_mapping((uintptr_t)*address, *view_size);
    }
    return result;
}

/**
 * @brief 保留 NT 扩展参数并登记原映射成功回写的本进程视图。
 * @details `hook_ntdll_nt_map_view_of_section_ex_instruction` 是直接系统调用入口，
 * 按实际指令 ABI 将下列实参交给本处理体，并把其返回状态交给系统调用续行。
 * `hook_ntdll_nt_map_view_of_section_ex_original` 为零参数取址函数，
 * 返回本次调用借用的普通 NtMapViewOfSectionEx 入口。
 * @param section Windows 节对象句柄。
 * @param process 操作目标的 Windows 进程句柄。
 * @param[in,out] address 输入首选基址，成功时接收实际视图基址。
 * @param[in,out] offset 可选，提供节内字节偏移并接收系统采用的偏移。
 * @param[in,out] view_size 输入请求字节数，成功时接收实际视图字节数。
 * @param type 系统映射操作的分配标志。
 * @param protect 请求的 Windows 页面保护标志。
 * @param parameters Windows 内存扩展参数数组。
 * @param count 扩展参数的元素个数。
 * @return 原生调用状态。
 */
static NTSTATUS NTAPI hook_ntdll_nt_map_view_of_section_ex(HANDLE section, HANDLE process, PVOID *address, PLARGE_INTEGER offset, PSIZE_T view_size, ULONG type, ULONG protect, MEM_EXTENDED_PARAMETER *parameters, ULONG count)
{
    NTSTATUS result = hook_ntdll_nt_map_view_of_section_ex_original()(section, process, address, offset, view_size, type, protect, parameters, count);
    if (NT_SUCCESS(result) && (NtCompareObjects(process, GetCurrentProcess()) == 0)) {
        memory_commit_mapping((uintptr_t)*address, *view_size);
    }
    return result;
}

/**
 * @brief 调用前取得本进程视图范围，解除映射成功后移除登记并发布缓存失效。
 * @details `hook_ntdll_nt_unmap_view_of_section_instruction` 是直接系统调用入口，
 * 按实际指令 ABI 将下列实参交给本处理体，并把其返回状态交给系统调用续行。
 * `hook_ntdll_nt_unmap_view_of_section_original` 为零参数取址函数，
 * 返回本次调用借用的普通 NtUnmapViewOfSection 入口。
 * @param process 操作目标的 Windows 进程句柄。
 * @param address 要解除映射的视图地址。
 * @return 原生调用状态。
 */
static NTSTATUS NTAPI hook_ntdll_nt_unmap_view_of_section(HANDLE process, PVOID address)
{
    gaddr_t base = 0; uint64_t span = 0;
    bool self = NtCompareObjects(process, GetCurrentProcess()) == 0;
    if (self) allocation_range((uintptr_t)address, &base, &span);
    NTSTATUS result = hook_ntdll_nt_unmap_view_of_section_original()(process, address);
    if (NT_SUCCESS(result) && self) {
        /* Unmap range was captured before the native call. */
        memory_unmap_commit(base, span);
    }
    return result;
}

/**
 * @brief 调用前取得本进程视图范围，解除映射成功后移除登记并发布缓存失效。
 * @details `hook_ntdll_nt_unmap_view_of_section_ex_instruction` 是直接系统调用入口，
 * 按实际指令 ABI 将下列实参交给本处理体，并把其返回状态交给系统调用续行。
 * `hook_ntdll_nt_unmap_view_of_section_ex_original` 为零参数取址函数，
 * 返回本次调用借用的普通 NtUnmapViewOfSectionEx 入口。
 * @param process 操作目标的 Windows 进程句柄。
 * @param address 要解除映射的视图地址。
 * @param flags 转交 Windows 的解除映射标志。
 * @return 原生调用状态。
 */
static NTSTATUS NTAPI hook_ntdll_nt_unmap_view_of_section_ex(HANDLE process, PVOID address, ULONG flags)
{
    gaddr_t base = 0; uint64_t span = 0;
    bool self = NtCompareObjects(process, GetCurrentProcess()) == 0;
    if (self) allocation_range((uintptr_t)address, &base, &span);
    NTSTATUS result = hook_ntdll_nt_unmap_view_of_section_ex_original()(process, address, flags);
    if (NT_SUCCESS(result) && self) {
        /* Unmap range was captured before the native call. */
        memory_unmap_commit(base, span);
    }
    return result;
}

typedef __typeof__(&WriteProcessMemory) write_process_memory_t;

/**
 * @brief 原写入返回后使本进程请求范围失效，或按策略归档跨进程源数据。
 * @param process 操作目标的 Windows 进程句柄。
 * @param address 目标进程内原请求的写入地址。
 * @param buffer 原写入的数据来源。
 * @param size 原请求的完整字节数，包含原调用失败的情形。
 * @param succeeded 原 Windows 调用的实际成功判定，用于跨进程归档命名。
 */
static void memory_complete_write(HANDLE process, gaddr_t address, gaddr_t buffer,
    uint64_t size, bool succeeded)
{
    if (NtCompareObjects(process, GetCurrentProcess()) == 0)
        runtime_cache_invalidate(address, size);
    else if (size > 0x100)
        memory_archive_write((uintptr_t)process, address, buffer, size, succeeded);
}

/**
 * @brief 执行原 Windows 写入后，按进程身份发布失效或归档。
 * @param original 对应模块绑定的原 Win32 入口。
 * @param process 操作目标的 Windows 进程句柄。
 * @param address 目标进程内原请求的写入地址。
 * @param buffer 原写入的数据来源。
 * @param size 原请求的写入字节数。
 * @param[out] written 可选，由 Windows 写入实际完成的字节数。
 * @return 对应 Windows 调用的 BOOL 结果。
 */
static BOOL memory_write_process_memory(write_process_memory_t original,
    HANDLE process, LPVOID address, LPCVOID buffer, SIZE_T size, SIZE_T *written)
{
    BOOL result = original(process, address, buffer, size, written);
    memory_complete_write(process, (uintptr_t)address, (uintptr_t)buffer, size, result != 0);
    return result;
}

/**
 * @brief kernel32 入口，执行原 Windows 写入后，按进程身份发布失效或归档。
 * @param process 操作目标的 Windows 进程句柄。
 * @param address 目标进程内原请求的写入地址。
 * @param buffer 原写入的数据来源。
 * @param size 原请求的写入字节数。
 * @param[out] written 可选，由 Windows 写入实际完成的字节数。
 * @return 对应 Windows 调用的 BOOL 结果。
 */
static BOOL WINAPI hook_kernel32_write_process_memory(HANDLE process, LPVOID address, LPCVOID buffer, SIZE_T size, SIZE_T *written)
{
    write_process_memory_t original = (write_process_memory_t)(uintptr_t)
        kernel32_exports[MEMORY_WRITE_PROCESS_MEMORY].function->target;
    return memory_write_process_memory(original, process, address, buffer, size, written);
}

/**
 * @brief kernelbase 入口，执行原 Windows 写入后，按进程身份发布失效或归档。
 * @param process 操作目标的 Windows 进程句柄。
 * @param address 目标进程内原请求的写入地址。
 * @param buffer 原写入的数据来源。
 * @param size 原请求的写入字节数。
 * @param[out] written 可选，由 Windows 写入实际完成的字节数。
 * @return 对应 Windows 调用的 BOOL 结果。
 */
static BOOL WINAPI hook_kernelbase_write_process_memory(HANDLE process, LPVOID address, LPCVOID buffer, SIZE_T size, SIZE_T *written)
{
    write_process_memory_t original = (write_process_memory_t)(uintptr_t)
        kernelbase_exports[KERNELBASE_MEMORY_FIRST + MEMORY_WRITE_PROCESS_MEMORY].function->target;
    return memory_write_process_memory(original, process, address, buffer, size, written);
}

/**
 * @brief 执行原 NT 写入后，按进程身份发布失效或归档。
 * @details `hook_ntdll_nt_write_virtual_memory_instruction` 是直接系统调用入口，
 * 按实际指令 ABI 将下列实参交给本处理体，并把其返回状态交给系统调用续行。
 * `hook_ntdll_nt_write_virtual_memory_original` 为零参数取址函数，
 * 返回本次调用借用的普通 NtWriteVirtualMemory 入口。
 * @param process 操作目标的 Windows 进程句柄。
 * @param address 目标进程内原请求的写入地址。
 * @param buffer 原写入的数据来源。
 * @param size 原请求的写入字节数。
 * @param[out] written 可选，由 Windows 写入实际完成的字节数。
 * @return 原生调用状态。
 */
static NTSTATUS NTAPI hook_ntdll_nt_write_virtual_memory(HANDLE process, PVOID address, PVOID buffer, SIZE_T size, PSIZE_T written)
{
    NTSTATUS result = hook_ntdll_nt_write_virtual_memory_original()(process, address, buffer, size, written);
    memory_complete_write(process, (uintptr_t)address, (uintptr_t)buffer, size, NT_SUCCESS(result));
    return result;
}

static api_export_define_t kernel32_exports[MEMORY_SHARED_EXPORTS] = {
    [MEMORY_VIRTUAL_ALLOC] = API_EXPORT(VirtualAlloc, hook_kernel32_virtual_alloc),
    [MEMORY_VIRTUAL_ALLOC_EX] = API_EXPORT(VirtualAllocEx, hook_kernel32_virtual_alloc_ex),
    [MEMORY_VIRTUAL_ALLOC_EX_NUMA] = API_EXPORT(VirtualAllocExNuma, hook_kernel32_virtual_alloc_ex_numa),
    [MEMORY_VIRTUAL_PROTECT] = API_EXPORT(VirtualProtect, hook_kernel32_virtual_protect),
    [MEMORY_VIRTUAL_PROTECT_EX] = API_EXPORT(VirtualProtectEx, hook_kernel32_virtual_protect_ex),
    [MEMORY_VIRTUAL_FREE] = API_EXPORT(VirtualFree, hook_kernel32_virtual_free),
    [MEMORY_VIRTUAL_FREE_EX] = API_EXPORT(VirtualFreeEx, hook_kernel32_virtual_free_ex),
    [MEMORY_FLUSH_INSTRUCTION_CACHE] = API_EXPORT(FlushInstructionCache, hook_kernel32_flush_instruction_cache),
    [MEMORY_VIRTUAL_QUERY] = API_EXPORT(VirtualQuery, hook_kernel32_virtual_query),
    [MEMORY_VIRTUAL_QUERY_EX] = API_EXPORT(VirtualQueryEx, hook_kernel32_virtual_query_ex),
    [MEMORY_MAP_VIEW_OF_FILE] = API_EXPORT(MapViewOfFile, hook_kernel32_map_view_of_file),
    [MEMORY_MAP_VIEW_OF_FILE_EX] = API_EXPORT(MapViewOfFileEx, hook_kernel32_map_view_of_file_ex),
    [MEMORY_MAP_VIEW_OF_FILE_EX_NUMA] = API_EXPORT(MapViewOfFileExNuma, hook_kernel32_map_view_of_file_ex_numa),
    [MEMORY_UNMAP_VIEW_OF_FILE] = API_EXPORT(UnmapViewOfFile, hook_kernel32_unmap_view_of_file),
    [MEMORY_WRITE_PROCESS_MEMORY] = API_EXPORT(WriteProcessMemory, hook_kernel32_write_process_memory),
};
API_EXPORT_MODULE(L"kernel32.dll", kernel32_exports);

static api_export_define_t kernelbase_exports[KERNELBASE_MEMORY_FIRST + MEMORY_SHARED_EXPORTS] = {
    [KERNELBASE_VIRTUAL_ALLOC2] = API_EXPORT(VirtualAlloc2, hook_kernelbase_virtual_alloc2),
    [KERNELBASE_VIRTUAL_ALLOC_FROM_APP] = API_EXPORT(VirtualAllocFromApp, hook_kernelbase_virtual_alloc_from_app),
    [KERNELBASE_VIRTUAL_ALLOC2_FROM_APP] = API_EXPORT(VirtualAlloc2FromApp, hook_kernelbase_virtual_alloc2_from_app),
    [KERNELBASE_VIRTUAL_PROTECT_FROM_APP] = API_EXPORT(VirtualProtectFromApp, hook_kernelbase_virtual_protect_from_app),
    [KERNELBASE_MAP_VIEW_OF_FILE3] = API_EXPORT(MapViewOfFile3, hook_kernelbase_map_view_of_file3),
    [KERNELBASE_MAP_VIEW_OF_FILE3_FROM_APP] = API_EXPORT(MapViewOfFile3FromApp, hook_kernelbase_map_view_of_file3_from_app),
    [KERNELBASE_MAP_VIEW_OF_FILE_FROM_APP] = API_EXPORT(MapViewOfFileFromApp, hook_kernelbase_map_view_of_file_from_app),
    [KERNELBASE_MAP_VIEW_OF_FILE_NUMA2] = API_EXPORT(MapViewOfFileNuma2, hook_kernelbase_map_view_of_file_numa2),
    [KERNELBASE_UNMAP_VIEW_OF_FILE2] = API_EXPORT(UnmapViewOfFile2, hook_kernelbase_unmap_view_of_file2),
    [KERNELBASE_UNMAP_VIEW_OF_FILE_EX] = API_EXPORT(UnmapViewOfFileEx, hook_kernelbase_unmap_view_of_file_ex),
    [KERNELBASE_MEMORY_FIRST + MEMORY_VIRTUAL_ALLOC] =
        API_EXPORT(VirtualAlloc, hook_kernelbase_virtual_alloc),
    [KERNELBASE_MEMORY_FIRST + MEMORY_VIRTUAL_ALLOC_EX] =
        API_EXPORT(VirtualAllocEx, hook_kernelbase_virtual_alloc_ex),
    [KERNELBASE_MEMORY_FIRST + MEMORY_VIRTUAL_ALLOC_EX_NUMA] =
        API_EXPORT(VirtualAllocExNuma, hook_kernelbase_virtual_alloc_ex_numa),
    [KERNELBASE_MEMORY_FIRST + MEMORY_VIRTUAL_PROTECT] =
        API_EXPORT(VirtualProtect, hook_kernelbase_virtual_protect),
    [KERNELBASE_MEMORY_FIRST + MEMORY_VIRTUAL_PROTECT_EX] =
        API_EXPORT(VirtualProtectEx, hook_kernelbase_virtual_protect_ex),
    [KERNELBASE_MEMORY_FIRST + MEMORY_VIRTUAL_FREE] =
        API_EXPORT(VirtualFree, hook_kernelbase_virtual_free),
    [KERNELBASE_MEMORY_FIRST + MEMORY_VIRTUAL_FREE_EX] =
        API_EXPORT(VirtualFreeEx, hook_kernelbase_virtual_free_ex),
    [KERNELBASE_MEMORY_FIRST + MEMORY_FLUSH_INSTRUCTION_CACHE] =
        API_EXPORT(FlushInstructionCache, hook_kernelbase_flush_instruction_cache),
    [KERNELBASE_MEMORY_FIRST + MEMORY_VIRTUAL_QUERY] =
        API_EXPORT(VirtualQuery, hook_kernelbase_virtual_query),
    [KERNELBASE_MEMORY_FIRST + MEMORY_VIRTUAL_QUERY_EX] =
        API_EXPORT(VirtualQueryEx, hook_kernelbase_virtual_query_ex),
    [KERNELBASE_MEMORY_FIRST + MEMORY_MAP_VIEW_OF_FILE] =
        API_EXPORT(MapViewOfFile, hook_kernelbase_map_view_of_file),
    [KERNELBASE_MEMORY_FIRST + MEMORY_MAP_VIEW_OF_FILE_EX] =
        API_EXPORT(MapViewOfFileEx, hook_kernelbase_map_view_of_file_ex),
    [KERNELBASE_MEMORY_FIRST + MEMORY_MAP_VIEW_OF_FILE_EX_NUMA] =
        API_EXPORT(MapViewOfFileExNuma, hook_kernelbase_map_view_of_file_ex_numa),
    [KERNELBASE_MEMORY_FIRST + MEMORY_UNMAP_VIEW_OF_FILE] =
        API_EXPORT(UnmapViewOfFile, hook_kernelbase_unmap_view_of_file),
    [KERNELBASE_MEMORY_FIRST + MEMORY_WRITE_PROCESS_MEMORY] =
        API_EXPORT(WriteProcessMemory, hook_kernelbase_write_process_memory),
};
API_EXPORT_MODULE(L"kernelbase.dll", kernelbase_exports);
