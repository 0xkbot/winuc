#include "qemu/osdep.h"
#include "uc_priv.h"
#include "../runtime.h"
#include "memory_api.h"
#include "memory_query_view.h"
#include <stdio.h>
#include <wchar.h>
#include "sigdb_exports.h"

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
static api_export_define_t ntdll_exports[11];

/* Queries belong to the current native ABI; no region metadata supplies size. */
static void allocation_range(gaddr_t address, gaddr_t *base, uint64_t *size)
{
    MEMORY_BASIC_INFORMATION info = {0};
    NTSTATUS status = NtQueryVirtualMemory(GetCurrentProcess(), (void *)(uintptr_t)address,
        MemoryBasicInformation, &info, sizeof(info), NULL);
    if (!NT_SUCCESS(status)) common_failure_fatal("runtime_failure operation=NtQueryVirtualMemory(range) status=0x%x", (unsigned)status);
    *base = (uintptr_t)info.AllocationBase; *size = 0;
    if (info.State == MEM_FREE) return;
    gaddr_t cursor = *base;
    while (true) {
        status = NtQueryVirtualMemory(GetCurrentProcess(), (void *)(uintptr_t)cursor,
            MemoryBasicInformation, &info, sizeof(info), NULL);
        if (!NT_SUCCESS(status)) {
            common_failure_fatal("runtime_failure operation=NtQueryVirtualMemory(range) status=0x%x", (unsigned)status);
        }
        if ((uintptr_t)info.AllocationBase != *base) break;
        cursor = (uintptr_t)info.BaseAddress + info.RegionSize;
        *size = cursor - *base;
    }
}

static void mapping_commit_address(gaddr_t address)
{
    gaddr_t base = 0;
    uint64_t size = 0;
    allocation_range(address, &base, &size);
    memory_commit_mapping(base, size);
}

static void alloc_commit(DWORD type, DWORD protect, gaddr_t base, uint64_t size)
{
    uint64_t span = (size + g_page_size - 1) & ~(uint64_t)(g_page_size - 1);
    if (memory_commit_allocation(base, span, type, protect))
        trace_log("VirtualAlloc 保护改写：请求=0x%x，实际=0x%x", (unsigned)protect,
            (unsigned)memory_nx_protection(protect));
}

static void win32_protection_commit(const char * name, gaddr_t address, uint64_t size, DWORD protect,
    DWORD * previous)
{
    uint64_t mask = (uint64_t)g_page_size - 1;
    gaddr_t base = address & ~mask;
    gaddr_t end = (address + size + mask) & ~mask;
    memory_commit_protection_result(name, base, end - base, protect, previous);
}

static void cache_flush_request(const void *address, SIZE_T size)
{
    if (!address) { runtime_cache_flush(); return; }
    gaddr_t cursor = (uintptr_t)address, end = cursor + size;
    while (cursor < end) {
        MEMORY_BASIC_INFORMATION info = {0};
        if (!VirtualQuery((void *)(uintptr_t)cursor, &info, sizeof(info)))
            common_failure_fatal("runtime_failure operation=VirtualQuery(flush) error=%u", (unsigned)GetLastError());
        if (info.Type == MEM_IMAGE || info.Type == MEM_MAPPED) { runtime_cache_flush(); return; }
        cursor = (uintptr_t)info.BaseAddress + info.RegionSize;
    }
    runtime_cache_invalidate((uintptr_t)address, size);
}

enum { NAME_BYTES = 0x10000, WRITE_CHUNK = 0x10000 };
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
    if (!NT_SUCCESS(status)) common_failure_fatal("runtime_failure operation=NtQueryInformationProcess(archive) status=0x%x", (unsigned)status);
    const UNICODE_STRING *name = name_buffer;
    unsigned length = name->Length / sizeof(wchar_t), begin = length;
    while (begin && name->Buffer[begin - 1] != L'\\' && name->Buffer[begin - 1] != L'/') --begin;
    path = common_alloc(((uint64_t)(length - begin) + 128) * sizeof(wchar_t));
    _snwprintf(path, length - begin + 128, L"dumps\\%.*ls_0x%llx_0x%llx_%ls.bin", (int)(length - begin), name->Buffer + begin,
        (unsigned long long)address, (unsigned long long)size, success ? L"True" : L"False");
    if (!CreateDirectoryW(L"dumps", NULL) && GetLastError() != ERROR_ALREADY_EXISTS)
        common_failure_fatal("runtime_failure operation=CreateDirectoryW(archive) error=%u", (unsigned)GetLastError());
    file = CreateFileW(path, GENERIC_WRITE, FILE_SHARE_READ, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE) common_failure_fatal("runtime_failure operation=CreateFileW(archive) error=%u", (unsigned)GetLastError());
    chunk = common_alloc(WRITE_CHUNK);
    for (uint64_t offset = 0; offset < size;) {
        DWORD request = (DWORD)(size - offset > WRITE_CHUNK ? WRITE_CHUNK : size - offset), written = 0;
        const void *source = (const void *)(uintptr_t)(buffer + offset);
        memcpy(chunk, source, request);
        if (!WriteFile(file, chunk, request, &written, NULL) || written != request)
            common_failure_fatal("runtime_failure operation=WriteFile(archive) error=%u source=0x%llx request=%u written=%u", (unsigned)GetLastError(), (unsigned long long)(buffer + offset), (unsigned)request, (unsigned)written);
        offset += written;
    }
    if (!CloseHandle(file)) common_failure_fatal("runtime_failure operation=CloseHandle(archive) error=%u", (unsigned)GetLastError());
    file = INVALID_HANDLE_VALUE;
    char *utf8 = call_format_wide(path, wcslen(path));
    trace_log("跨进程写入归档：%s", utf8);
    common_free(utf8);
    } __finally {
        if (file != INVALID_HANDLE_VALUE && !CloseHandle(file))
            common_failure_fatal("runtime_failure operation=CloseHandle(archive) error=%u", (unsigned)GetLastError());
        common_free(chunk); common_free(path); common_free(name_buffer);
    }
}

typedef __typeof__(&VirtualAlloc) virtual_alloc_t;

static LPVOID memory_virtual_alloc(virtual_alloc_t original,
    LPVOID address, SIZE_T size, DWORD type, DWORD protect)
{
    LPVOID result = original(address, size, type, protect);
    if (result != 0) alloc_commit(type, protect, (uintptr_t)result, (uint64_t)size + ((address ? (uintptr_t)address : (uintptr_t)result) - (uintptr_t)result));
    return result;
}

static LPVOID WINAPI hook_kernel32_virtual_alloc(LPVOID address, SIZE_T size, DWORD type, DWORD protect)
{
    virtual_alloc_t original = (virtual_alloc_t)(uintptr_t)
        kernel32_exports[MEMORY_VIRTUAL_ALLOC].function->target;
    return memory_virtual_alloc(original, address, size, type, protect);
}

static LPVOID WINAPI hook_kernelbase_virtual_alloc(LPVOID address, SIZE_T size, DWORD type, DWORD protect)
{
    virtual_alloc_t original = (virtual_alloc_t)(uintptr_t)
        kernelbase_exports[KERNELBASE_MEMORY_FIRST + MEMORY_VIRTUAL_ALLOC].function->target;
    return memory_virtual_alloc(original, address, size, type, protect);
}

typedef __typeof__(&VirtualAllocEx) virtual_alloc_ex_t;

static LPVOID memory_virtual_alloc_ex(virtual_alloc_ex_t original,
    HANDLE process, LPVOID address, SIZE_T size, DWORD type, DWORD protect)
{
    LPVOID result = original(process, address, size, type, protect);
    if (result != 0 && (NtCompareObjects(process, GetCurrentProcess()) == 0)) alloc_commit(type, protect, (uintptr_t)result, (uint64_t)size + ((address ? (uintptr_t)address : (uintptr_t)result) - (uintptr_t)result));
    return result;
}

static LPVOID WINAPI hook_kernel32_virtual_alloc_ex(HANDLE process, LPVOID address, SIZE_T size, DWORD type, DWORD protect)
{
    virtual_alloc_ex_t original = (virtual_alloc_ex_t)(uintptr_t)
        kernel32_exports[MEMORY_VIRTUAL_ALLOC_EX].function->target;
    return memory_virtual_alloc_ex(original, process, address, size, type, protect);
}

static LPVOID WINAPI hook_kernelbase_virtual_alloc_ex(HANDLE process, LPVOID address, SIZE_T size, DWORD type, DWORD protect)
{
    virtual_alloc_ex_t original = (virtual_alloc_ex_t)(uintptr_t)
        kernelbase_exports[KERNELBASE_MEMORY_FIRST + MEMORY_VIRTUAL_ALLOC_EX].function->target;
    return memory_virtual_alloc_ex(original, process, address, size, type, protect);
}

typedef __typeof__(&VirtualAllocExNuma) virtual_alloc_ex_numa_t;

static LPVOID memory_virtual_alloc_ex_numa(virtual_alloc_ex_numa_t original,
    HANDLE process, LPVOID address, SIZE_T size, DWORD type, DWORD protect, DWORD node)
{
    LPVOID result = original(process, address, size, type, protect, node);
    if (result != 0 && (NtCompareObjects(process, GetCurrentProcess()) == 0)) alloc_commit(type, protect, (uintptr_t)result, (uint64_t)size + ((address ? (uintptr_t)address : (uintptr_t)result) - (uintptr_t)result));
    return result;
}

static LPVOID WINAPI hook_kernel32_virtual_alloc_ex_numa(HANDLE process, LPVOID address, SIZE_T size, DWORD type, DWORD protect, DWORD node)
{
    virtual_alloc_ex_numa_t original = (virtual_alloc_ex_numa_t)(uintptr_t)
        kernel32_exports[MEMORY_VIRTUAL_ALLOC_EX_NUMA].function->target;
    return memory_virtual_alloc_ex_numa(original, process, address, size, type, protect, node);
}

static LPVOID WINAPI hook_kernelbase_virtual_alloc_ex_numa(HANDLE process, LPVOID address, SIZE_T size, DWORD type, DWORD protect, DWORD node)
{
    virtual_alloc_ex_numa_t original = (virtual_alloc_ex_numa_t)(uintptr_t)
        kernelbase_exports[KERNELBASE_MEMORY_FIRST + MEMORY_VIRTUAL_ALLOC_EX_NUMA].function->target;
    return memory_virtual_alloc_ex_numa(original, process, address, size, type, protect, node);
}

typedef __typeof__(&VirtualProtect) virtual_protect_t;

static BOOL memory_virtual_protect(virtual_protect_t original,
    LPVOID address, SIZE_T size, DWORD protect, PDWORD previous)
{
    BOOL result = original(address, size, protect, previous);
    if (result != 0) win32_protection_commit("VirtualProtect", (uintptr_t)address, size, protect, previous);
    return result;
}

static BOOL WINAPI hook_kernel32_virtual_protect(LPVOID address, SIZE_T size, DWORD protect, PDWORD previous)
{
    virtual_protect_t original = (virtual_protect_t)(uintptr_t)
        kernel32_exports[MEMORY_VIRTUAL_PROTECT].function->target;
    return memory_virtual_protect(original, address, size, protect, previous);
}

static BOOL WINAPI hook_kernelbase_virtual_protect(LPVOID address, SIZE_T size, DWORD protect, PDWORD previous)
{
    virtual_protect_t original = (virtual_protect_t)(uintptr_t)
        kernelbase_exports[KERNELBASE_MEMORY_FIRST + MEMORY_VIRTUAL_PROTECT].function->target;
    return memory_virtual_protect(original, address, size, protect, previous);
}

typedef __typeof__(&VirtualProtectEx) virtual_protect_ex_t;

static BOOL memory_virtual_protect_ex(virtual_protect_ex_t original,
    HANDLE process, LPVOID address, SIZE_T size, DWORD protect, PDWORD previous)
{
    BOOL result = original(process, address, size, protect, previous);
    if (result != 0 && NtCompareObjects(process, GetCurrentProcess()) == 0)
        win32_protection_commit("VirtualProtectEx", (uintptr_t)address, size, protect, previous);
    return result;
}

static BOOL WINAPI hook_kernel32_virtual_protect_ex(HANDLE process, LPVOID address, SIZE_T size, DWORD protect, PDWORD previous)
{
    virtual_protect_ex_t original = (virtual_protect_ex_t)(uintptr_t)
        kernel32_exports[MEMORY_VIRTUAL_PROTECT_EX].function->target;
    return memory_virtual_protect_ex(original, process, address, size, protect, previous);
}

static BOOL WINAPI hook_kernelbase_virtual_protect_ex(HANDLE process, LPVOID address, SIZE_T size, DWORD protect, PDWORD previous)
{
    virtual_protect_ex_t original = (virtual_protect_ex_t)(uintptr_t)
        kernelbase_exports[KERNELBASE_MEMORY_FIRST + MEMORY_VIRTUAL_PROTECT_EX].function->target;
    return memory_virtual_protect_ex(original, process, address, size, protect, previous);
}

typedef __typeof__(&VirtualFree) virtual_free_t;

static BOOL memory_virtual_free(virtual_free_t original,
    LPVOID address, SIZE_T size, DWORD type)
{
    gaddr_t base = 0; uint64_t span = 0;
    if ((type & MEM_RELEASE) && size == 0) allocation_range((uintptr_t)address, &base, &span);
    BOOL result = original(address, size, type);
    if (result != 0) {
        if (size) { base = (uintptr_t)address & ~(uint64_t)(g_page_size - 1); span = (((uintptr_t)address + size + g_page_size - 1) & ~(uint64_t)(g_page_size - 1)) - base; }
        else if (type & MEM_DECOMMIT) allocation_range((uintptr_t)address, &base, &span);
        if (type & MEM_RELEASE) memory_release(base, span); else runtime_cache_invalidate(base, span);
    }
    return result;
}

static BOOL WINAPI hook_kernel32_virtual_free(LPVOID address, SIZE_T size, DWORD type)
{
    virtual_free_t original = (virtual_free_t)(uintptr_t)
        kernel32_exports[MEMORY_VIRTUAL_FREE].function->target;
    return memory_virtual_free(original, address, size, type);
}

static BOOL WINAPI hook_kernelbase_virtual_free(LPVOID address, SIZE_T size, DWORD type)
{
    virtual_free_t original = (virtual_free_t)(uintptr_t)
        kernelbase_exports[KERNELBASE_MEMORY_FIRST + MEMORY_VIRTUAL_FREE].function->target;
    return memory_virtual_free(original, address, size, type);
}

typedef __typeof__(&VirtualFreeEx) virtual_free_ex_t;

static BOOL memory_virtual_free_ex(virtual_free_ex_t original,
    HANDLE process, LPVOID address, SIZE_T size, DWORD type)
{
    gaddr_t base = 0; uint64_t span = 0;
    bool self = NtCompareObjects(process, GetCurrentProcess()) == 0;
    if (self && (type & MEM_RELEASE) && size == 0) allocation_range((uintptr_t)address, &base, &span);
    BOOL result = original(process, address, size, type);
    if (result != 0 && self) {
        if (size) { base = (uintptr_t)address & ~(uint64_t)(g_page_size - 1); span = (((uintptr_t)address + size + g_page_size - 1) & ~(uint64_t)(g_page_size - 1)) - base; }
        else if (type & MEM_DECOMMIT) allocation_range((uintptr_t)address, &base, &span);
        if (type & MEM_RELEASE) memory_release(base, span); else runtime_cache_invalidate(base, span);
    }
    return result;
}

static BOOL WINAPI hook_kernel32_virtual_free_ex(HANDLE process, LPVOID address, SIZE_T size, DWORD type)
{
    virtual_free_ex_t original = (virtual_free_ex_t)(uintptr_t)
        kernel32_exports[MEMORY_VIRTUAL_FREE_EX].function->target;
    return memory_virtual_free_ex(original, process, address, size, type);
}

static BOOL WINAPI hook_kernelbase_virtual_free_ex(HANDLE process, LPVOID address, SIZE_T size, DWORD type)
{
    virtual_free_ex_t original = (virtual_free_ex_t)(uintptr_t)
        kernelbase_exports[KERNELBASE_MEMORY_FIRST + MEMORY_VIRTUAL_FREE_EX].function->target;
    return memory_virtual_free_ex(original, process, address, size, type);
}

typedef __typeof__(&FlushInstructionCache) flush_instruction_cache_t;

static BOOL memory_flush_instruction_cache(flush_instruction_cache_t original,
    HANDLE process, LPCVOID address, SIZE_T size)
{
    BOOL result = original(process, address, size);
    if (result != 0 && (NtCompareObjects(process, GetCurrentProcess()) == 0)) cache_flush_request(address, size);
    return result;
}

static BOOL WINAPI hook_kernel32_flush_instruction_cache(HANDLE process, LPCVOID address, SIZE_T size)
{
    flush_instruction_cache_t original = (flush_instruction_cache_t)(uintptr_t)
        kernel32_exports[MEMORY_FLUSH_INSTRUCTION_CACHE].function->target;
    return memory_flush_instruction_cache(original, process, address, size);
}

static BOOL WINAPI hook_kernelbase_flush_instruction_cache(HANDLE process, LPCVOID address, SIZE_T size)
{
    flush_instruction_cache_t original = (flush_instruction_cache_t)(uintptr_t)
        kernelbase_exports[KERNELBASE_MEMORY_FIRST + MEMORY_FLUSH_INSTRUCTION_CACHE].function->target;
    return memory_flush_instruction_cache(original, process, address, size);
}

typedef __typeof__(&VirtualQuery) virtual_query_t;

static SIZE_T memory_virtual_query(virtual_query_t original,
    LPCVOID address, PMEMORY_BASIC_INFORMATION info, SIZE_T length)
{
    SIZE_T result = original(address, info, length);
    if (result != 0) memory_query_view(info);
    return result;
}

static SIZE_T WINAPI hook_kernel32_virtual_query(LPCVOID address, PMEMORY_BASIC_INFORMATION info, SIZE_T length)
{
    virtual_query_t original = (virtual_query_t)(uintptr_t)
        kernel32_exports[MEMORY_VIRTUAL_QUERY].function->target;
    return memory_virtual_query(original, address, info, length);
}

static SIZE_T WINAPI hook_kernelbase_virtual_query(LPCVOID address, PMEMORY_BASIC_INFORMATION info, SIZE_T length)
{
    virtual_query_t original = (virtual_query_t)(uintptr_t)
        kernelbase_exports[KERNELBASE_MEMORY_FIRST + MEMORY_VIRTUAL_QUERY].function->target;
    return memory_virtual_query(original, address, info, length);
}

typedef __typeof__(&VirtualQueryEx) virtual_query_ex_t;

static SIZE_T memory_virtual_query_ex(virtual_query_ex_t original,
    HANDLE process, LPCVOID address, PMEMORY_BASIC_INFORMATION info, SIZE_T length)
{
    SIZE_T result = original(process, address, info, length);
    if (result != 0 && (NtCompareObjects(process, GetCurrentProcess()) == 0)) memory_query_view(info);
    return result;
}

static SIZE_T WINAPI hook_kernel32_virtual_query_ex(HANDLE process, LPCVOID address, PMEMORY_BASIC_INFORMATION info, SIZE_T length)
{
    virtual_query_ex_t original = (virtual_query_ex_t)(uintptr_t)
        kernel32_exports[MEMORY_VIRTUAL_QUERY_EX].function->target;
    return memory_virtual_query_ex(original, process, address, info, length);
}

static SIZE_T WINAPI hook_kernelbase_virtual_query_ex(HANDLE process, LPCVOID address, PMEMORY_BASIC_INFORMATION info, SIZE_T length)
{
    virtual_query_ex_t original = (virtual_query_ex_t)(uintptr_t)
        kernelbase_exports[KERNELBASE_MEMORY_FIRST + MEMORY_VIRTUAL_QUERY_EX].function->target;
    return memory_virtual_query_ex(original, process, address, info, length);
}

static PVOID WINAPI hook_kernelbase_virtual_alloc2(HANDLE process, PVOID address, SIZE_T size, ULONG type, ULONG protect, MEM_EXTENDED_PARAMETER *parameters, ULONG count)
{
    PVOID result = ((__typeof__(&VirtualAlloc2))(uintptr_t)kernelbase_exports[KERNELBASE_VIRTUAL_ALLOC2].function->target)(process, address, size, type, protect, parameters, count);
    if (result != 0 && (process == NULL || NtCompareObjects(process, GetCurrentProcess()) == 0)) alloc_commit(type, protect, (uintptr_t)result, (uint64_t)size + ((address ? (uintptr_t)address : (uintptr_t)result) - (uintptr_t)result));
    return result;
}

static PVOID WINAPI hook_kernelbase_virtual_alloc_from_app(PVOID address, SIZE_T size, ULONG type, ULONG protect)
{
    PVOID result = ((__typeof__(&VirtualAllocFromApp))(uintptr_t)kernelbase_exports[KERNELBASE_VIRTUAL_ALLOC_FROM_APP].function->target)(address, size, type, protect);
    if (result != 0) alloc_commit(type, protect, (uintptr_t)result, (uint64_t)size + ((address ? (uintptr_t)address : (uintptr_t)result) - (uintptr_t)result));
    return result;
}

static PVOID WINAPI hook_kernelbase_virtual_alloc2_from_app(HANDLE process, PVOID address, SIZE_T size, ULONG type, ULONG protect, MEM_EXTENDED_PARAMETER *parameters, ULONG count)
{
    PVOID result = ((__typeof__(&VirtualAlloc2FromApp))(uintptr_t)kernelbase_exports[KERNELBASE_VIRTUAL_ALLOC2_FROM_APP].function->target)(process, address, size, type, protect, parameters, count);
    if (result != 0 && (process == NULL || NtCompareObjects(process, GetCurrentProcess()) == 0)) alloc_commit(type, protect, (uintptr_t)result, (uint64_t)size + ((address ? (uintptr_t)address : (uintptr_t)result) - (uintptr_t)result));
    return result;
}

static BOOL WINAPI hook_kernelbase_virtual_protect_from_app(PVOID address, SIZE_T size, ULONG protect, PULONG previous)
{
    BOOL result = ((__typeof__(&VirtualProtectFromApp))(uintptr_t)kernelbase_exports[KERNELBASE_VIRTUAL_PROTECT_FROM_APP].function->target)(address, size, protect, previous);
    if (result != 0) win32_protection_commit("VirtualProtectFromApp", (uintptr_t)address, size, protect, previous);
    return result;
}

static NTSTATUS NTAPI hook_ntdll_nt_allocate_virtual_memory(HANDLE process, PVOID *address, ULONG_PTR zero_bits, PSIZE_T size, ULONG type, ULONG protect)
{
    NTSTATUS result = ((__typeof__(&NtAllocateVirtualMemory))(uintptr_t)ntdll_exports[0].function->target)(process, address, zero_bits, size, type, protect);
    if (NT_SUCCESS(result) && (NtCompareObjects(process, GetCurrentProcess()) == 0)) alloc_commit(type, protect, (uintptr_t)*address, (uint64_t)*size);
    return result;
}

static NTSTATUS NTAPI hook_ntdll_nt_allocate_virtual_memory_ex(HANDLE process, PVOID *address, PSIZE_T size, ULONG type, ULONG protect, MEM_EXTENDED_PARAMETER *parameters, ULONG count)
{
    NTSTATUS result = ((__typeof__(&NtAllocateVirtualMemoryEx))(uintptr_t)ntdll_exports[1].function->target)(process, address, size, type, protect, parameters, count);
    if (NT_SUCCESS(result) && (NtCompareObjects(process, GetCurrentProcess()) == 0)) alloc_commit(type, protect, (uintptr_t)*address, (uint64_t)*size);
    return result;
}

static NTSTATUS NTAPI hook_ntdll_nt_protect_virtual_memory(HANDLE process, PVOID *address, PSIZE_T size, ULONG protect, PULONG previous)
{
    NTSTATUS result = ((__typeof__(&NtProtectVirtualMemory))(uintptr_t)ntdll_exports[2].function->target)(process, address, size, protect, previous);
    if (NT_SUCCESS(result) && NtCompareObjects(process, GetCurrentProcess()) == 0)
        memory_commit_protection_result("NtProtectVirtualMemory", (uintptr_t)*address, *size, protect, previous);
    return result;
}

static NTSTATUS NTAPI hook_ntdll_nt_free_virtual_memory(HANDLE process, PVOID *address, PSIZE_T size, ULONG type)
{
    gaddr_t base = 0; uint64_t span = 0;
    bool self = NtCompareObjects(process, GetCurrentProcess()) == 0;
    NTSTATUS result = ((__typeof__(&NtFreeVirtualMemory))(uintptr_t)ntdll_exports[3].function->target)(process, address, size, type);
    if (NT_SUCCESS(result) && self) {
        base = (uintptr_t)*address; span = *size;
        if (type & MEM_RELEASE) memory_release(base, span); else runtime_cache_invalidate(base, span);
    }
    return result;
}

static NTSTATUS NTAPI hook_ntdll_nt_flush_instruction_cache(HANDLE process, PVOID address, SIZE_T size)
{
    NTSTATUS result = ((__typeof__(&NtFlushInstructionCache))(uintptr_t)ntdll_exports[4].function->target)(process, address, size);
    if (NT_SUCCESS(result) && (NtCompareObjects(process, GetCurrentProcess()) == 0)) cache_flush_request(address, size);
    return result;
}

static NTSTATUS NTAPI hook_ntdll_nt_query_virtual_memory(HANDLE process, PVOID address, MEMORY_INFORMATION_CLASS info_class, PVOID info, SIZE_T length, PSIZE_T returned)
{
    NTSTATUS result = ((__typeof__(&NtQueryVirtualMemory))(uintptr_t)ntdll_exports[5].function->target)(process, address, info_class, info, length, returned);
    if (NT_SUCCESS(result) && (NtCompareObjects(process, GetCurrentProcess()) == 0) && info_class == MemoryBasicInformation)
        memory_query_view(info);
    return result;
}

typedef __typeof__(&MapViewOfFile) map_view_of_file_t;

static LPVOID memory_map_view_of_file(map_view_of_file_t original,
    HANDLE mapping, DWORD access, DWORD offset_high, DWORD offset_low, SIZE_T size)
{
    LPVOID result = original(mapping, access, offset_high, offset_low, size);
    if (result != 0) {
        mapping_commit_address((uintptr_t)result);
    }
    return result;
}

static LPVOID WINAPI hook_kernel32_map_view_of_file(HANDLE mapping, DWORD access, DWORD offset_high, DWORD offset_low, SIZE_T size)
{
    map_view_of_file_t original = (map_view_of_file_t)(uintptr_t)
        kernel32_exports[MEMORY_MAP_VIEW_OF_FILE].function->target;
    return memory_map_view_of_file(original, mapping, access, offset_high, offset_low, size);
}

static LPVOID WINAPI hook_kernelbase_map_view_of_file(HANDLE mapping, DWORD access, DWORD offset_high, DWORD offset_low, SIZE_T size)
{
    map_view_of_file_t original = (map_view_of_file_t)(uintptr_t)
        kernelbase_exports[KERNELBASE_MEMORY_FIRST + MEMORY_MAP_VIEW_OF_FILE].function->target;
    return memory_map_view_of_file(original, mapping, access, offset_high, offset_low, size);
}

typedef __typeof__(&MapViewOfFileEx) map_view_of_file_ex_t;

static LPVOID memory_map_view_of_file_ex(map_view_of_file_ex_t original,
    HANDLE mapping, DWORD access, DWORD offset_high, DWORD offset_low, SIZE_T size, LPVOID address)
{
    LPVOID result = original(mapping, access, offset_high, offset_low, size, address);
    if (result != 0) {
        mapping_commit_address((uintptr_t)result);
    }
    return result;
}

static LPVOID WINAPI hook_kernel32_map_view_of_file_ex(HANDLE mapping, DWORD access, DWORD offset_high, DWORD offset_low, SIZE_T size, LPVOID address)
{
    map_view_of_file_ex_t original = (map_view_of_file_ex_t)(uintptr_t)
        kernel32_exports[MEMORY_MAP_VIEW_OF_FILE_EX].function->target;
    return memory_map_view_of_file_ex(original, mapping, access, offset_high, offset_low, size, address);
}

static LPVOID WINAPI hook_kernelbase_map_view_of_file_ex(HANDLE mapping, DWORD access, DWORD offset_high, DWORD offset_low, SIZE_T size, LPVOID address)
{
    map_view_of_file_ex_t original = (map_view_of_file_ex_t)(uintptr_t)
        kernelbase_exports[KERNELBASE_MEMORY_FIRST + MEMORY_MAP_VIEW_OF_FILE_EX].function->target;
    return memory_map_view_of_file_ex(original, mapping, access, offset_high, offset_low, size, address);
}

typedef __typeof__(&MapViewOfFileExNuma) map_view_of_file_ex_numa_t;

static LPVOID memory_map_view_of_file_ex_numa(map_view_of_file_ex_numa_t original,
    HANDLE mapping, DWORD access, DWORD offset_high, DWORD offset_low, SIZE_T size, LPVOID address, DWORD node)
{
    LPVOID result = original(mapping, access, offset_high, offset_low, size, address, node);
    if (result != 0) {
        mapping_commit_address((uintptr_t)result);
    }
    return result;
}

static LPVOID WINAPI hook_kernel32_map_view_of_file_ex_numa(HANDLE mapping, DWORD access, DWORD offset_high, DWORD offset_low, SIZE_T size, LPVOID address, DWORD node)
{
    map_view_of_file_ex_numa_t original = (map_view_of_file_ex_numa_t)(uintptr_t)
        kernel32_exports[MEMORY_MAP_VIEW_OF_FILE_EX_NUMA].function->target;
    return memory_map_view_of_file_ex_numa(original, mapping, access, offset_high, offset_low, size, address, node);
}

static LPVOID WINAPI hook_kernelbase_map_view_of_file_ex_numa(HANDLE mapping, DWORD access, DWORD offset_high, DWORD offset_low, SIZE_T size, LPVOID address, DWORD node)
{
    map_view_of_file_ex_numa_t original = (map_view_of_file_ex_numa_t)(uintptr_t)
        kernelbase_exports[KERNELBASE_MEMORY_FIRST + MEMORY_MAP_VIEW_OF_FILE_EX_NUMA].function->target;
    return memory_map_view_of_file_ex_numa(original, mapping, access, offset_high, offset_low, size, address, node);
}

typedef __typeof__(&UnmapViewOfFile) unmap_view_of_file_t;

static BOOL memory_unmap_view_of_file(unmap_view_of_file_t original,
    LPCVOID address)
{
    gaddr_t base = 0; uint64_t span = 0;
    allocation_range((uintptr_t)address, &base, &span);
    BOOL result = original(address);
    if (result != 0) {
        region_remove(base, span); runtime_cache_invalidate(base, span);
    }
    return result;
}

static BOOL WINAPI hook_kernel32_unmap_view_of_file(LPCVOID address)
{
    unmap_view_of_file_t original = (unmap_view_of_file_t)(uintptr_t)
        kernel32_exports[MEMORY_UNMAP_VIEW_OF_FILE].function->target;
    return memory_unmap_view_of_file(original, address);
}

static BOOL WINAPI hook_kernelbase_unmap_view_of_file(LPCVOID address)
{
    unmap_view_of_file_t original = (unmap_view_of_file_t)(uintptr_t)
        kernelbase_exports[KERNELBASE_MEMORY_FIRST + MEMORY_UNMAP_VIEW_OF_FILE].function->target;
    return memory_unmap_view_of_file(original, address);
}

static PVOID WINAPI hook_kernelbase_map_view_of_file3(HANDLE mapping, HANDLE process, PVOID address, ULONG64 offset, SIZE_T size, ULONG type, ULONG protect, MEM_EXTENDED_PARAMETER *parameters, ULONG count)
{
    PVOID result = ((__typeof__(&MapViewOfFile3))(uintptr_t)kernelbase_exports[KERNELBASE_MAP_VIEW_OF_FILE3].function->target)(mapping, process, address, offset, size, type, protect, parameters, count);
    if (result != 0 && (NtCompareObjects(process, GetCurrentProcess()) == 0)) {
        mapping_commit_address((uintptr_t)result);
    }
    return result;
}

static PVOID WINAPI hook_kernelbase_map_view_of_file3_from_app(HANDLE mapping, HANDLE process, PVOID address, ULONG64 offset, SIZE_T size, ULONG type, ULONG protect, MEM_EXTENDED_PARAMETER *parameters, ULONG count)
{
    PVOID result = ((__typeof__(&MapViewOfFile3FromApp))(uintptr_t)kernelbase_exports[KERNELBASE_MAP_VIEW_OF_FILE3_FROM_APP].function->target)(mapping, process, address, offset, size, type, protect, parameters, count);
    if (result != 0 && (NtCompareObjects(process, GetCurrentProcess()) == 0)) {
        mapping_commit_address((uintptr_t)result);
    }
    return result;
}

static PVOID WINAPI hook_kernelbase_map_view_of_file_from_app(HANDLE mapping, ULONG access, ULONG64 offset, SIZE_T size)
{
    PVOID result = ((__typeof__(&MapViewOfFileFromApp))(uintptr_t)kernelbase_exports[KERNELBASE_MAP_VIEW_OF_FILE_FROM_APP].function->target)(mapping, access, offset, size);
    if (result != 0) {
        mapping_commit_address((uintptr_t)result);
    }
    return result;
}

static PVOID WINAPI hook_kernelbase_map_view_of_file_numa2(HANDLE mapping, HANDLE process, ULONG64 offset, PVOID address, SIZE_T size, ULONG type, ULONG protect, ULONG node)
{
    PVOID result = ((__typeof__(&MapViewOfFileNuma2))(uintptr_t)kernelbase_exports[KERNELBASE_MAP_VIEW_OF_FILE_NUMA2].function->target)(mapping, process, offset, address, size, type, protect, node);
    if (result != 0 && (NtCompareObjects(process, GetCurrentProcess()) == 0)) {
        mapping_commit_address((uintptr_t)result);
    }
    return result;
}

static BOOL WINAPI hook_kernelbase_unmap_view_of_file2(HANDLE process, PVOID address, ULONG flags)
{
    gaddr_t base = 0; uint64_t span = 0;
    bool self = NtCompareObjects(process, GetCurrentProcess()) == 0;
    if (self) allocation_range((uintptr_t)address, &base, &span);
    BOOL result = ((__typeof__(&UnmapViewOfFile2))(uintptr_t)kernelbase_exports[KERNELBASE_UNMAP_VIEW_OF_FILE2].function->target)(process, address, flags);
    if (result != 0 && self) {
        region_remove(base, span); runtime_cache_invalidate(base, span);
    }
    return result;
}

static BOOL WINAPI hook_kernelbase_unmap_view_of_file_ex(PVOID address, ULONG flags)
{
    gaddr_t base = 0; uint64_t span = 0;
    allocation_range((uintptr_t)address, &base, &span);
    BOOL result = ((__typeof__(&UnmapViewOfFileEx))(uintptr_t)kernelbase_exports[KERNELBASE_UNMAP_VIEW_OF_FILE_EX].function->target)(address, flags);
    if (result != 0) {
        region_remove(base, span); runtime_cache_invalidate(base, span);
    }
    return result;
}

static NTSTATUS NTAPI hook_ntdll_nt_map_view_of_section(HANDLE section, HANDLE process, PVOID *address, ULONG_PTR zero_bits, SIZE_T commit_size, PLARGE_INTEGER offset, PSIZE_T view_size, ULONG inherit, ULONG type, ULONG protect)
{
    NTSTATUS result = ((__typeof__(&NtMapViewOfSection))(uintptr_t)ntdll_exports[6].function->target)(section, process, address, zero_bits, commit_size, offset, view_size, inherit, type, protect);
    if (NT_SUCCESS(result) && (NtCompareObjects(process, GetCurrentProcess()) == 0)) {
        memory_commit_mapping((uintptr_t)*address, *view_size);
    }
    return result;
}

static NTSTATUS NTAPI hook_ntdll_nt_map_view_of_section_ex(HANDLE section, HANDLE process, PVOID *address, PLARGE_INTEGER offset, PSIZE_T view_size, ULONG type, ULONG protect, MEM_EXTENDED_PARAMETER *parameters, ULONG count)
{
    NTSTATUS result = ((__typeof__(&NtMapViewOfSectionEx))(uintptr_t)ntdll_exports[7].function->target)(section, process, address, offset, view_size, type, protect, parameters, count);
    if (NT_SUCCESS(result) && (NtCompareObjects(process, GetCurrentProcess()) == 0)) {
        memory_commit_mapping((uintptr_t)*address, *view_size);
    }
    return result;
}

static NTSTATUS NTAPI hook_ntdll_nt_unmap_view_of_section(HANDLE process, PVOID address)
{
    gaddr_t base = 0; uint64_t span = 0;
    bool self = NtCompareObjects(process, GetCurrentProcess()) == 0;
    if (self) allocation_range((uintptr_t)address, &base, &span);
    NTSTATUS result = ((__typeof__(&NtUnmapViewOfSection))(uintptr_t)ntdll_exports[8].function->target)(process, address);
    if (NT_SUCCESS(result) && self) {
        /* Unmap range was captured before the native call. */
        region_remove(base, span); runtime_cache_invalidate(base, span);
    }
    return result;
}

static NTSTATUS NTAPI hook_ntdll_nt_unmap_view_of_section_ex(HANDLE process, PVOID address, ULONG flags)
{
    gaddr_t base = 0; uint64_t span = 0;
    bool self = NtCompareObjects(process, GetCurrentProcess()) == 0;
    if (self) allocation_range((uintptr_t)address, &base, &span);
    NTSTATUS result = ((__typeof__(&NtUnmapViewOfSectionEx))(uintptr_t)ntdll_exports[9].function->target)(process, address, flags);
    if (NT_SUCCESS(result) && self) {
        /* Unmap range was captured before the native call. */
        region_remove(base, span); runtime_cache_invalidate(base, span);
    }
    return result;
}

typedef __typeof__(&WriteProcessMemory) write_process_memory_t;

static BOOL memory_write_process_memory(write_process_memory_t original,
    HANDLE process, LPVOID address, LPCVOID buffer, SIZE_T size, SIZE_T *written)
{
    BOOL result = original(process, address, buffer, size, written);
    if (NtCompareObjects(process, GetCurrentProcess()) == 0) runtime_cache_invalidate((uintptr_t)address, size);
    else if (size > 0x100) memory_archive_write((uintptr_t)process, (uintptr_t)address, (uintptr_t)buffer, size, result != 0);
    return result;
}

static BOOL WINAPI hook_kernel32_write_process_memory(HANDLE process, LPVOID address, LPCVOID buffer, SIZE_T size, SIZE_T *written)
{
    write_process_memory_t original = (write_process_memory_t)(uintptr_t)
        kernel32_exports[MEMORY_WRITE_PROCESS_MEMORY].function->target;
    return memory_write_process_memory(original, process, address, buffer, size, written);
}

static BOOL WINAPI hook_kernelbase_write_process_memory(HANDLE process, LPVOID address, LPCVOID buffer, SIZE_T size, SIZE_T *written)
{
    write_process_memory_t original = (write_process_memory_t)(uintptr_t)
        kernelbase_exports[KERNELBASE_MEMORY_FIRST + MEMORY_WRITE_PROCESS_MEMORY].function->target;
    return memory_write_process_memory(original, process, address, buffer, size, written);
}

static NTSTATUS NTAPI hook_ntdll_nt_write_virtual_memory(HANDLE process, PVOID address, PVOID buffer, SIZE_T size, PSIZE_T written)
{
    NTSTATUS result = ((__typeof__(&NtWriteVirtualMemory))(uintptr_t)ntdll_exports[10].function->target)(process, address, buffer, size, written);
    if (NtCompareObjects(process, GetCurrentProcess()) == 0) runtime_cache_invalidate((uintptr_t)address, size);
    else if (size > 0x100) memory_archive_write((uintptr_t)process, (uintptr_t)address, (uintptr_t)buffer, size, NT_SUCCESS(result));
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

static api_export_define_t ntdll_exports[11] = {
    API_EXPORT(NtAllocateVirtualMemory, hook_ntdll_nt_allocate_virtual_memory),
    API_EXPORT(NtAllocateVirtualMemoryEx, hook_ntdll_nt_allocate_virtual_memory_ex),
    API_EXPORT(NtProtectVirtualMemory, hook_ntdll_nt_protect_virtual_memory),
    API_EXPORT(NtFreeVirtualMemory, hook_ntdll_nt_free_virtual_memory),
    API_EXPORT(NtFlushInstructionCache, hook_ntdll_nt_flush_instruction_cache),
    API_EXPORT(NtQueryVirtualMemory, hook_ntdll_nt_query_virtual_memory),
    API_EXPORT(NtMapViewOfSection, hook_ntdll_nt_map_view_of_section),
    API_EXPORT(NtMapViewOfSectionEx, hook_ntdll_nt_map_view_of_section_ex),
    API_EXPORT(NtUnmapViewOfSection, hook_ntdll_nt_unmap_view_of_section),
    API_EXPORT(NtUnmapViewOfSectionEx, hook_ntdll_nt_unmap_view_of_section_ex),
    API_EXPORT(NtWriteVirtualMemory, hook_ntdll_nt_write_virtual_memory),
};
API_EXPORT_MODULE(L"ntdll.dll", ntdll_exports);

HANDLER_INSTRUCTION_ENTRY(memory_nt_allocate_virtual_memory_instruction,
    hook_ntdll_nt_allocate_virtual_memory, (HANDLE process, PVOID *address, ULONG_PTR zero_bits, PSIZE_T size, ULONG type, ULONG protect), 6, 2)
HANDLER_INSTRUCTION_ENTRY(memory_nt_allocate_virtual_memory_ex_instruction,
    hook_ntdll_nt_allocate_virtual_memory_ex, (HANDLE process, PVOID *address, PSIZE_T size, ULONG type, ULONG protect, MEM_EXTENDED_PARAMETER *parameters, ULONG count), 7, 3)
HANDLER_INSTRUCTION_ENTRY(memory_nt_protect_virtual_memory_instruction,
    hook_ntdll_nt_protect_virtual_memory, (HANDLE process, PVOID *address, PSIZE_T size, ULONG protect, PULONG previous), 5, 1)
HANDLER_INSTRUCTION_ENTRY(memory_nt_free_virtual_memory_instruction,
    hook_ntdll_nt_free_virtual_memory, (HANDLE process, PVOID *address, PSIZE_T size, ULONG type), 4, 0)
HANDLER_INSTRUCTION_ENTRY(memory_nt_flush_instruction_cache_instruction,
    hook_ntdll_nt_flush_instruction_cache, (HANDLE process, PVOID address, SIZE_T size), 3, 0)
HANDLER_INSTRUCTION_ENTRY(memory_nt_query_virtual_memory_instruction,
    hook_ntdll_nt_query_virtual_memory, (HANDLE process, PVOID address, MEMORY_INFORMATION_CLASS info_class, PVOID info, SIZE_T length, PSIZE_T returned), 6, 2)
HANDLER_INSTRUCTION_ENTRY(memory_nt_map_view_of_section_instruction,
    hook_ntdll_nt_map_view_of_section, (HANDLE section, HANDLE process, PVOID *address, ULONG_PTR zero_bits, SIZE_T commit_size, PLARGE_INTEGER offset, PSIZE_T view_size, ULONG inherit, ULONG type, ULONG protect), 10, 6)
HANDLER_INSTRUCTION_ENTRY(memory_nt_map_view_of_section_ex_instruction,
    hook_ntdll_nt_map_view_of_section_ex, (HANDLE section, HANDLE process, PVOID *address, PLARGE_INTEGER offset, PSIZE_T view_size, ULONG type, ULONG protect, MEM_EXTENDED_PARAMETER *parameters, ULONG count), 9, 5)
HANDLER_INSTRUCTION_ENTRY(memory_nt_unmap_view_of_section_instruction,
    hook_ntdll_nt_unmap_view_of_section, (HANDLE process, PVOID address), 2, 0)
HANDLER_INSTRUCTION_ENTRY(memory_nt_unmap_view_of_section_ex_instruction,
    hook_ntdll_nt_unmap_view_of_section_ex, (HANDLE process, PVOID address, ULONG flags), 3, 0)
HANDLER_INSTRUCTION_ENTRY(memory_nt_write_virtual_memory_instruction,
    hook_ntdll_nt_write_virtual_memory, (HANDLE process, PVOID address, PVOID buffer, SIZE_T size, PSIZE_T written), 5, 1)

static api_export_define_t ntdll_syscalls[] = {
    API_SYSCALL(NtAllocateVirtualMemory, memory_nt_allocate_virtual_memory_instruction),
    API_SYSCALL(NtAllocateVirtualMemoryEx, memory_nt_allocate_virtual_memory_ex_instruction),
    API_SYSCALL(NtProtectVirtualMemory, memory_nt_protect_virtual_memory_instruction),
    API_SYSCALL(NtFreeVirtualMemory, memory_nt_free_virtual_memory_instruction),
    API_SYSCALL(NtFlushInstructionCache, memory_nt_flush_instruction_cache_instruction),
    API_SYSCALL(NtQueryVirtualMemory, memory_nt_query_virtual_memory_instruction),
    API_SYSCALL(NtMapViewOfSection, memory_nt_map_view_of_section_instruction),
    API_SYSCALL(NtMapViewOfSectionEx, memory_nt_map_view_of_section_ex_instruction),
    API_SYSCALL(NtUnmapViewOfSection, memory_nt_unmap_view_of_section_instruction),
    API_SYSCALL(NtUnmapViewOfSectionEx, memory_nt_unmap_view_of_section_ex_instruction),
    API_SYSCALL(NtWriteVirtualMemory, memory_nt_write_virtual_memory_instruction),
};
API_SYSCALL_MODULE(L"ntdll.dll", ntdll_syscalls);
