#include "qemu/osdep.h"
#include "uc_priv.h"
#include "../runtime.h"
#include <stdio.h>
#include <wchar.h>
#include "sigdb_exports.h"

NTSYSAPI NTSTATUS NTAPI NtCompareObjects(HANDLE first, HANDLE second);
WINBASEAPI PVOID WINAPI VirtualAlloc2(HANDLE process, PVOID address, SIZE_T size, ULONG type, ULONG protect, MEM_EXTENDED_PARAMETER *parameters, ULONG count);
WINBASEAPI PVOID WINAPI VirtualAllocFromApp(PVOID address, SIZE_T size, ULONG type, ULONG protect);
WINBASEAPI PVOID WINAPI VirtualAlloc2FromApp(HANDLE process, PVOID address, SIZE_T size, ULONG type, ULONG protect, MEM_EXTENDED_PARAMETER *parameters, ULONG count);
WINBASEAPI BOOL WINAPI VirtualProtectFromApp(PVOID address, SIZE_T size, ULONG protect, PULONG previous);
NTSYSAPI NTSTATUS NTAPI NtAllocateVirtualMemory(HANDLE process, PVOID *address, ULONG_PTR zero_bits, PSIZE_T size, ULONG type, ULONG protect);
NTSYSAPI NTSTATUS NTAPI NtAllocateVirtualMemoryEx(HANDLE process, PVOID *address, PSIZE_T size, ULONG type, ULONG protect, MEM_EXTENDED_PARAMETER *parameters, ULONG count);
NTSYSAPI NTSTATUS NTAPI NtProtectVirtualMemory(HANDLE process, PVOID *address, PSIZE_T size, ULONG protect, PULONG previous);
NTSYSAPI NTSTATUS NTAPI NtFreeVirtualMemory(HANDLE process, PVOID *address, PSIZE_T size, ULONG type);
NTSYSAPI NTSTATUS NTAPI NtFlushInstructionCache(HANDLE process, PVOID address, SIZE_T size);
NTSYSAPI NTSTATUS NTAPI NtQueryVirtualMemory(HANDLE process, PVOID address, MEMORY_INFORMATION_CLASS info_class, PVOID info, SIZE_T length, PSIZE_T returned);
WINBASEAPI PVOID WINAPI MapViewOfFile3(HANDLE mapping, HANDLE process, PVOID address, ULONG64 offset, SIZE_T size, ULONG type, ULONG protect, MEM_EXTENDED_PARAMETER *parameters, ULONG count);
WINBASEAPI PVOID WINAPI MapViewOfFile3FromApp(HANDLE mapping, HANDLE process, PVOID address, ULONG64 offset, SIZE_T size, ULONG type, ULONG protect, MEM_EXTENDED_PARAMETER *parameters, ULONG count);
WINBASEAPI PVOID WINAPI MapViewOfFileFromApp(HANDLE mapping, ULONG access, ULONG64 offset, SIZE_T size);
WINBASEAPI PVOID WINAPI MapViewOfFileNuma2(HANDLE mapping, HANDLE process, ULONG64 offset, PVOID address, SIZE_T size, ULONG type, ULONG protect, ULONG node);
WINBASEAPI BOOL WINAPI UnmapViewOfFile2(HANDLE process, PVOID address, ULONG flags);
WINBASEAPI BOOL WINAPI UnmapViewOfFileEx(PVOID address, ULONG flags);
NTSYSAPI NTSTATUS NTAPI NtMapViewOfSection(HANDLE section, HANDLE process, PVOID *address, ULONG_PTR zero_bits, SIZE_T commit_size, PLARGE_INTEGER offset, PSIZE_T view_size, ULONG inherit, ULONG type, ULONG protect);
NTSYSAPI NTSTATUS NTAPI NtMapViewOfSectionEx(HANDLE section, HANDLE process, PVOID *address, PLARGE_INTEGER offset, PSIZE_T view_size, ULONG type, ULONG protect, MEM_EXTENDED_PARAMETER *parameters, ULONG count);
NTSYSAPI NTSTATUS NTAPI NtUnmapViewOfSection(HANDLE process, PVOID address);
NTSYSAPI NTSTATUS NTAPI NtUnmapViewOfSectionEx(HANDLE process, PVOID address, ULONG flags);
NTSYSAPI NTSTATUS NTAPI NtWriteVirtualMemory(HANDLE process, PVOID address, PVOID buffer, SIZE_T size, PSIZE_T written);

#if !defined(WINUC_WOW64_NATIVE)
static api_export_define_t kernel32_exports[15];

static api_export_define_t kernelbase_exports[25];

static api_export_define_t ntdll_exports[11];
#endif

#if defined(WINUC_WOW64_NATIVE)
#define HANDLER_PROCESS() ((HANDLE)(LONG_PTR)-1)
#else
#define HANDLER_PROCESS() GetCurrentProcess()
#endif
/* These scalar transformations describe only the backend's execution shadow. */
static DWORD memory_host_protection(DWORD protection)
{
    DWORD base = protection & 0xff;
    return (base & 0xf0 ? base >> 4 : base) |
        (protection & ~0xffu & ~PAGE_TARGETS_NO_UPDATE);
}

static DWORD memory_guest_protection(DWORD protection, bool executable)
{
    DWORD base = memory_host_protection(protection) & 0xff;
    return (executable ? base << 4 : base) | (protection & ~0xffu);
}

/* Queries belong to the current native ABI; no region metadata supplies size. */
static void allocation_range(gaddr_t address, gaddr_t *base, uint64_t *size)
{
    MEMORY_BASIC_INFORMATION info = {0};
    NTSTATUS status = NtQueryVirtualMemory(HANDLER_PROCESS(), (void *)(uintptr_t)address,
        MemoryBasicInformation, &info, sizeof(info), NULL);
    if (!NT_SUCCESS(status)) common_failure_fatal("runtime_failure operation=NtQueryVirtualMemory(range) status=0x%x", (unsigned)status);
    *base = (uintptr_t)info.AllocationBase; *size = 0;
    if (info.State == MEM_FREE) return;
    gaddr_t cursor = *base;
    for (;;) {
        status = NtQueryVirtualMemory(HANDLER_PROCESS(), (void *)(uintptr_t)cursor,
            MemoryBasicInformation, &info, sizeof(info), NULL);
        if (!NT_SUCCESS(status)) {
            common_failure_fatal("runtime_failure operation=NtQueryVirtualMemory(range) status=0x%x", (unsigned)status);
        }
        if ((uintptr_t)info.AllocationBase != *base) break;
        cursor = (uintptr_t)info.BaseAddress + info.RegionSize;
        *size = cursor - *base;
    }
}

static bool alloc_commit(DWORD type, DWORD protect, gaddr_t base, uint64_t size)
{
    if (!(type & (MEM_COMMIT | MEM_RESERVE))) return false;
    uint64_t span = (size + g_page_size - 1) & ~(uint64_t)(g_page_size - 1);
    bool removed = false;
    if ((type & MEM_COMMIT) && (protect & 0xf0)) {
        DWORD old = 0;
        NTSTATUS status = NtProtectVirtualMemory(HANDLER_PROCESS(), &(void *){(void *)(uintptr_t)base},
            &(SIZE_T){(SIZE_T)span}, memory_host_protection(protect), &old);
        if (!NT_SUCCESS(status)) common_failure_fatal("runtime_failure operation=NtProtectVirtualMemory status=0x%x address=0x%llx size=0x%llx", (unsigned)status, (unsigned long long)base, (unsigned long long)span);
        removed = true;
        trace_log("VirtualAlloc 保护改写：请求=0x%x，实际=0x%x", (unsigned)protect, (unsigned)memory_host_protection(protect));
    }
    region_allocate(base, span, type, (protect & 0xf0) != 0);
    runtime_cache_invalidate(base, span);
    return removed;
}

static void query_view(MEMORY_BASIC_INFORMATION64 *info)
{
    if (info->State == MEM_FREE) return;
    DWORD protect = info->Protect, allocation = info->AllocationProtect;
    gaddr_t start = info->BaseAddress, end = start + info->RegionSize;
    region_info_t first = {0};
    bool owned = region_lookup(start, &first);
    DWORD visible = owned ? memory_guest_protection(protect, first.current_x) : protect;
    DWORD allocated = owned ? memory_guest_protection(memory_host_protection(allocation), first.allocation_x) : allocation;
    info->Protect = visible; info->AllocationProtect = allocated;
    gaddr_t cursor = start + g_page_size;
    while (cursor < end) {
        region_info_t item = {0};
        bool managed = region_lookup(cursor, &item);
        DWORD current = managed ? memory_guest_protection(protect, item.current_x) : protect;
        DWORD original = managed ? memory_guest_protection(memory_host_protection(allocation), item.allocation_x) : allocation;
        if (managed != owned || current != visible || original != allocated) {
            info->RegionSize = cursor - start; break;
        }
        cursor = managed ? (item.base + item.size + g_page_size - 1) & ~(uint64_t)(g_page_size - 1) : cursor + g_page_size;
    }
}

static void cache_flush_request(const void *address, SIZE_T size)
{
    if (!address) { runtime_cache_flush(); return; }
    gaddr_t cursor = (uintptr_t)address, end = cursor + size;
    while (cursor < end) {
        MEMORY_BASIC_INFORMATION info = {0};
        NTSTATUS status = NtQueryVirtualMemory(HANDLER_PROCESS(), (void *)(uintptr_t)cursor,
            MemoryBasicInformation, &info, sizeof(info), NULL);
        if (status < 0) common_failure_fatal("runtime_failure operation=NtQueryVirtualMemory(flush) status=0x%08x", (unsigned)status);
        if (info.Type == MEM_IMAGE || info.Type == MEM_MAPPED) { runtime_cache_flush(); return; }
        cursor = (uintptr_t)info.BaseAddress + info.RegionSize;
    }
    runtime_cache_invalidate((uintptr_t)address, size);
}

#if defined(WINUC_WOW64_NATIVE)
NTSYSAPI NTSTATUS NTAPI RtlDosPathNameToNtPathName_U_WithStatus(PCWSTR, PUNICODE_STRING, PWSTR *, PVOID);
VOID NTAPI RtlFreeUnicodeString(PUNICODE_STRING);
NTSTATUS NTAPI NtCreateFile(PHANDLE, ACCESS_MASK, POBJECT_ATTRIBUTES, PIO_STATUS_BLOCK,
    PLARGE_INTEGER, ULONG, ULONG, ULONG, ULONG, PVOID, ULONG);
NTSYSAPI NTSTATUS NTAPI NtWriteFile(HANDLE, HANDLE, PIO_APC_ROUTINE, PVOID, PIO_STATUS_BLOCK,
    PVOID, ULONG, PLARGE_INTEGER, PULONG);
static HANDLE archive_open(const wchar_t *path, bool directory)
{
    UNICODE_STRING name = {0};
    NTSTATUS status = RtlDosPathNameToNtPathName_U_WithStatus(path, &name, NULL, NULL);
    if (status < 0) common_failure_fatal("runtime_failure operation=RtlDosPathNameToNtPathName_U_WithStatus(archive) status=0x%08x", (unsigned)status);
    OBJECT_ATTRIBUTES attributes = {0};
    attributes.Length = sizeof(attributes);
    attributes.ObjectName = &name;
    attributes.Attributes = 0x40;
    IO_STATUS_BLOCK io = {0};
    HANDLE file = NULL;
    status = NtCreateFile(&file, directory ? FILE_LIST_DIRECTORY | SYNCHRONIZE : GENERIC_WRITE | SYNCHRONIZE,
        &attributes, &io, NULL, FILE_ATTRIBUTE_NORMAL, FILE_SHARE_READ,
        directory ? 3 : 5, 0x20 | (directory ? 1 : 0x40), NULL, 0);
    RtlFreeUnicodeString(&name);
    if (status < 0) common_failure_fatal("runtime_failure operation=NtCreateFile(archive) status=0x%08x", (unsigned)status);
    return file;
}
static void archive_close(HANDLE file)
{
    NTSTATUS status = NtClose(file);
    if (status < 0) common_failure_fatal("runtime_failure operation=NtClose(archive) status=0x%08x", (unsigned)status);
}
#endif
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
#if defined(WINUC_WOW64_NATIVE)
    archive_close(archive_open(L"dumps", true));
    file = archive_open(path, false);
#else
    if (!CreateDirectoryW(L"dumps", NULL) && GetLastError() != ERROR_ALREADY_EXISTS)
        common_failure_fatal("runtime_failure operation=CreateDirectoryW(archive) error=%u", (unsigned)GetLastError());
    file = CreateFileW(path, GENERIC_WRITE, FILE_SHARE_READ, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE) common_failure_fatal("runtime_failure operation=CreateFileW(archive) error=%u", (unsigned)GetLastError());
#endif
    chunk = common_alloc(WRITE_CHUNK);
    for (uint64_t offset = 0; offset < size;) {
        DWORD request = (DWORD)(size - offset > WRITE_CHUNK ? WRITE_CHUNK : size - offset), written = 0;
        const void *source = (const void *)(uintptr_t)(buffer + offset);
        memcpy(chunk, source, request);
#if defined(WINUC_WOW64_NATIVE)
        IO_STATUS_BLOCK io = {0};
        NTSTATUS write_status = NtWriteFile(file, NULL, NULL, NULL, &io, chunk, request, NULL, NULL);
        if (write_status < 0) common_failure_fatal("runtime_failure operation=NtWriteFile(archive) status=0x%08x", (unsigned)write_status);
        written = (DWORD)io.Information;
#else
        if (!WriteFile(file, chunk, request, &written, NULL) || written != request)
            common_failure_fatal("runtime_failure operation=WriteFile(archive) error=%u source=0x%llx request=%u written=%u", (unsigned)GetLastError(), (unsigned long long)(buffer + offset), (unsigned)request, (unsigned)written);
#endif
        offset += written;
    }
#if defined(WINUC_WOW64_NATIVE)
    archive_close(file);
#else
    if (!CloseHandle(file)) common_failure_fatal("runtime_failure operation=CloseHandle(archive) error=%u", (unsigned)GetLastError());
#endif
    file = INVALID_HANDLE_VALUE;
    trace_log("跨进程写入归档：%ls", path);
    } __finally {
#if defined(WINUC_WOW64_NATIVE)
        if (file != INVALID_HANDLE_VALUE) archive_close(file);
#else
        if (file != INVALID_HANDLE_VALUE && !CloseHandle(file))
            common_failure_fatal("runtime_failure operation=CloseHandle(archive) error=%u", (unsigned)GetLastError());
#endif
        common_free(chunk); common_free(path); common_free(name_buffer);
    }
}

#if !defined(WINUC_WOW64_NATIVE)
static LPVOID WINAPI hook_kernel32_virtual_alloc(LPVOID address, SIZE_T size, DWORD type, DWORD protect)
{
    LPVOID result = ((__typeof__(&VirtualAlloc))(uintptr_t)kernel32_exports[0].function->target)(address, size, type, protect);
    if (result != 0) alloc_commit(type, protect, (uintptr_t)result, (uint64_t)size + ((address ? (uintptr_t)address : (uintptr_t)result) - (uintptr_t)result));
    return result;
}

static LPVOID WINAPI hook_kernel32_virtual_alloc_ex(HANDLE process, LPVOID address, SIZE_T size, DWORD type, DWORD protect)
{
    LPVOID result = ((__typeof__(&VirtualAllocEx))(uintptr_t)kernel32_exports[1].function->target)(process, address, size, type, protect);
    if (result != 0 && (NtCompareObjects(process, HANDLER_PROCESS()) == 0)) alloc_commit(type, protect, (uintptr_t)result, (uint64_t)size + ((address ? (uintptr_t)address : (uintptr_t)result) - (uintptr_t)result));
    return result;
}

static LPVOID WINAPI hook_kernel32_virtual_alloc_ex_numa(HANDLE process, LPVOID address, SIZE_T size, DWORD type, DWORD protect, DWORD node)
{
    LPVOID result = ((__typeof__(&VirtualAllocExNuma))(uintptr_t)kernel32_exports[2].function->target)(process, address, size, type, protect, node);
    if (result != 0 && (NtCompareObjects(process, HANDLER_PROCESS()) == 0)) alloc_commit(type, protect, (uintptr_t)result, (uint64_t)size + ((address ? (uintptr_t)address : (uintptr_t)result) - (uintptr_t)result));
    return result;
}

static BOOL WINAPI hook_kernel32_virtual_protect(LPVOID address, SIZE_T size, DWORD protect, PDWORD previous)
{
    region_info_t before = {0};
    bool fix = region_lookup((uintptr_t)address, &before) && !before.host_x;
    BOOL result = ((__typeof__(&VirtualProtect))(uintptr_t)kernel32_exports[3].function->target)(address, size, protect, previous);
    if (result != 0) {
        gaddr_t base = (uintptr_t)address & ~(uint64_t)(g_page_size - 1);
        uint64_t span = (((uintptr_t)address + size + g_page_size - 1) & ~(uint64_t)(g_page_size - 1)) - base;
        bool removed = memory_commit_protection(base, span, protect);
        DWORD original_previous = *previous;
        DWORD visible_previous = fix ? memory_guest_protection(original_previous, before.current_x) : original_previous;
        bool corrected = visible_previous != original_previous;
        if (fix) *previous = visible_previous;
        DWORD host_protection = removed ? memory_host_protection(protect) : protect;
        if (removed || corrected) trace_log("VirtualProtect 保护改写：请求=0x%x，实际=0x%x，可见旧保护=0x%x", (unsigned)protect, (unsigned)host_protection, (unsigned)visible_previous);
    }
    return result;
}

static BOOL WINAPI hook_kernel32_virtual_protect_ex(HANDLE process, LPVOID address, SIZE_T size, DWORD protect, PDWORD previous)
{
    bool self = NtCompareObjects(process, HANDLER_PROCESS()) == 0;
    region_info_t before = {0};
    bool fix = self && region_lookup((uintptr_t)address, &before) && !before.host_x;
    BOOL result = ((__typeof__(&VirtualProtectEx))(uintptr_t)kernel32_exports[4].function->target)(process, address, size, protect, previous);
    if (result != 0 && self) {
        gaddr_t base = (uintptr_t)address & ~(uint64_t)(g_page_size - 1);
        uint64_t span = (((uintptr_t)address + size + g_page_size - 1) & ~(uint64_t)(g_page_size - 1)) - base;
        bool removed = memory_commit_protection(base, span, protect);
        DWORD original_previous = *previous;
        DWORD visible_previous = fix ? memory_guest_protection(original_previous, before.current_x) : original_previous;
        bool corrected = visible_previous != original_previous;
        if (fix) *previous = visible_previous;
        DWORD host_protection = removed ? memory_host_protection(protect) : protect;
        if (removed || corrected) trace_log("VirtualProtectEx 保护改写：请求=0x%x，实际=0x%x，可见旧保护=0x%x", (unsigned)protect, (unsigned)host_protection, (unsigned)visible_previous);
    }
    return result;
}

static BOOL WINAPI hook_kernel32_virtual_free(LPVOID address, SIZE_T size, DWORD type)
{
    gaddr_t base = 0; uint64_t span = 0;
    if ((type & MEM_RELEASE) && size == 0) allocation_range((uintptr_t)address, &base, &span);
    BOOL result = ((__typeof__(&VirtualFree))(uintptr_t)kernel32_exports[5].function->target)(address, size, type);
    if (result != 0) {
        if (size) { base = (uintptr_t)address & ~(uint64_t)(g_page_size - 1); span = (((uintptr_t)address + size + g_page_size - 1) & ~(uint64_t)(g_page_size - 1)) - base; }
        else if (type & MEM_DECOMMIT) allocation_range((uintptr_t)address, &base, &span);
        if (type & MEM_RELEASE) memory_release(base, span); else runtime_cache_invalidate(base, span);
    }
    return result;
}

static BOOL WINAPI hook_kernel32_virtual_free_ex(HANDLE process, LPVOID address, SIZE_T size, DWORD type)
{
    gaddr_t base = 0; uint64_t span = 0;
    bool self = NtCompareObjects(process, HANDLER_PROCESS()) == 0;
    if (self && (type & MEM_RELEASE) && size == 0) allocation_range((uintptr_t)address, &base, &span);
    BOOL result = ((__typeof__(&VirtualFreeEx))(uintptr_t)kernel32_exports[6].function->target)(process, address, size, type);
    if (result != 0 && self) {
        if (size) { base = (uintptr_t)address & ~(uint64_t)(g_page_size - 1); span = (((uintptr_t)address + size + g_page_size - 1) & ~(uint64_t)(g_page_size - 1)) - base; }
        else if (type & MEM_DECOMMIT) allocation_range((uintptr_t)address, &base, &span);
        if (type & MEM_RELEASE) memory_release(base, span); else runtime_cache_invalidate(base, span);
    }
    return result;
}

static BOOL WINAPI hook_kernel32_flush_instruction_cache(HANDLE process, LPCVOID address, SIZE_T size)
{
    BOOL result = ((__typeof__(&FlushInstructionCache))(uintptr_t)kernel32_exports[7].function->target)(process, address, size);
    if (result != 0 && (NtCompareObjects(process, HANDLER_PROCESS()) == 0)) cache_flush_request(address, size);
    return result;
}

static SIZE_T WINAPI hook_kernel32_virtual_query(LPCVOID address, PMEMORY_BASIC_INFORMATION info, SIZE_T length)
{
    SIZE_T result = ((__typeof__(&VirtualQuery))(uintptr_t)kernel32_exports[8].function->target)(address, info, length);
    if (result != 0) {
        MEMORY_BASIC_INFORMATION *native = info;
        MEMORY_BASIC_INFORMATION64 view = {0};
        view.BaseAddress = (uintptr_t)native->BaseAddress; view.AllocationBase = (uintptr_t)native->AllocationBase;
        view.RegionSize = native->RegionSize; view.Protect = native->Protect; view.AllocationProtect = native->AllocationProtect; view.State = native->State;
        query_view(&view);
        native->RegionSize = (SIZE_T)view.RegionSize; native->Protect = view.Protect; native->AllocationProtect = view.AllocationProtect;
    }
    return result;
}

static SIZE_T WINAPI hook_kernel32_virtual_query_ex(HANDLE process, LPCVOID address, PMEMORY_BASIC_INFORMATION info, SIZE_T length)
{
    SIZE_T result = ((__typeof__(&VirtualQueryEx))(uintptr_t)kernel32_exports[9].function->target)(process, address, info, length);
    if (result != 0 && (NtCompareObjects(process, HANDLER_PROCESS()) == 0)) {
        MEMORY_BASIC_INFORMATION *native = info;
        MEMORY_BASIC_INFORMATION64 view = {0};
        view.BaseAddress = (uintptr_t)native->BaseAddress; view.AllocationBase = (uintptr_t)native->AllocationBase;
        view.RegionSize = native->RegionSize; view.Protect = native->Protect; view.AllocationProtect = native->AllocationProtect; view.State = native->State;
        query_view(&view);
        native->RegionSize = (SIZE_T)view.RegionSize; native->Protect = view.Protect; native->AllocationProtect = view.AllocationProtect;
    }
    return result;
}

static PVOID WINAPI hook_kernelbase_virtual_alloc2(HANDLE process, PVOID address, SIZE_T size, ULONG type, ULONG protect, MEM_EXTENDED_PARAMETER *parameters, ULONG count)
{
    PVOID result = ((__typeof__(&VirtualAlloc2))(uintptr_t)kernelbase_exports[0].function->target)(process, address, size, type, protect, parameters, count);
    if (result != 0 && (process == NULL || NtCompareObjects(process, HANDLER_PROCESS()) == 0)) alloc_commit(type, protect, (uintptr_t)result, (uint64_t)size + ((address ? (uintptr_t)address : (uintptr_t)result) - (uintptr_t)result));
    return result;
}

static PVOID WINAPI hook_kernelbase_virtual_alloc_from_app(PVOID address, SIZE_T size, ULONG type, ULONG protect)
{
    PVOID result = ((__typeof__(&VirtualAllocFromApp))(uintptr_t)kernelbase_exports[1].function->target)(address, size, type, protect);
    if (result != 0) alloc_commit(type, protect, (uintptr_t)result, (uint64_t)size + ((address ? (uintptr_t)address : (uintptr_t)result) - (uintptr_t)result));
    return result;
}

static PVOID WINAPI hook_kernelbase_virtual_alloc2_from_app(HANDLE process, PVOID address, SIZE_T size, ULONG type, ULONG protect, MEM_EXTENDED_PARAMETER *parameters, ULONG count)
{
    PVOID result = ((__typeof__(&VirtualAlloc2FromApp))(uintptr_t)kernelbase_exports[2].function->target)(process, address, size, type, protect, parameters, count);
    if (result != 0 && (process == NULL || NtCompareObjects(process, HANDLER_PROCESS()) == 0)) alloc_commit(type, protect, (uintptr_t)result, (uint64_t)size + ((address ? (uintptr_t)address : (uintptr_t)result) - (uintptr_t)result));
    return result;
}

static BOOL WINAPI hook_kernelbase_virtual_protect_from_app(PVOID address, SIZE_T size, ULONG protect, PULONG previous)
{
    region_info_t before = {0};
    bool fix = region_lookup((uintptr_t)address, &before) && !before.host_x;
    BOOL result = ((__typeof__(&VirtualProtectFromApp))(uintptr_t)kernelbase_exports[3].function->target)(address, size, protect, previous);
    if (result != 0) {
        gaddr_t base = (uintptr_t)address & ~(uint64_t)(g_page_size - 1);
        uint64_t span = (((uintptr_t)address + size + g_page_size - 1) & ~(uint64_t)(g_page_size - 1)) - base;
        bool removed = memory_commit_protection(base, span, protect);
        DWORD original_previous = *previous;
        DWORD visible_previous = fix ? memory_guest_protection(original_previous, before.current_x) : original_previous;
        bool corrected = visible_previous != original_previous;
        if (fix) *previous = visible_previous;
        DWORD host_protection = removed ? memory_host_protection(protect) : protect;
        if (removed || corrected) trace_log("VirtualProtectFromApp 保护改写：请求=0x%x，实际=0x%x，可见旧保护=0x%x", (unsigned)protect, (unsigned)host_protection, (unsigned)visible_previous);
    }
    return result;
}
#endif

HANDLER_LOCAL NTSTATUS NTAPI hook_ntdll_nt_allocate_virtual_memory(HANDLE process, PVOID *address, ULONG_PTR zero_bits, PSIZE_T size, ULONG type, ULONG protect)
{
    NTSTATUS result = ((__typeof__(&NtAllocateVirtualMemory))(uintptr_t)HANDLER_ORIGINAL(NtAllocateVirtualMemory, ntdll_exports[0]))(process, address, zero_bits, size, type, protect);
    if (NT_SUCCESS(result) && (NtCompareObjects(process, HANDLER_PROCESS()) == 0)) alloc_commit(type, protect, (uintptr_t)*address, (uint64_t)*size);
    return result;
}

HANDLER_LOCAL NTSTATUS NTAPI hook_ntdll_nt_allocate_virtual_memory_ex(HANDLE process, PVOID *address, PSIZE_T size, ULONG type, ULONG protect, MEM_EXTENDED_PARAMETER *parameters, ULONG count)
{
    NTSTATUS result = ((__typeof__(&NtAllocateVirtualMemoryEx))(uintptr_t)HANDLER_ORIGINAL(NtAllocateVirtualMemoryEx, ntdll_exports[1]))(process, address, size, type, protect, parameters, count);
    if (NT_SUCCESS(result) && (NtCompareObjects(process, HANDLER_PROCESS()) == 0)) alloc_commit(type, protect, (uintptr_t)*address, (uint64_t)*size);
    return result;
}

HANDLER_LOCAL NTSTATUS NTAPI hook_ntdll_nt_protect_virtual_memory(HANDLE process, PVOID *address, PSIZE_T size, ULONG protect, PULONG previous)
{
    bool self = NtCompareObjects(process, HANDLER_PROCESS()) == 0;
    region_info_t before = {0};
    bool fix = self && region_lookup((uintptr_t)*address, &before) && !before.host_x;
    NTSTATUS result = ((__typeof__(&NtProtectVirtualMemory))(uintptr_t)HANDLER_ORIGINAL(NtProtectVirtualMemory, ntdll_exports[2]))(process, address, size, protect, previous);
    if (NT_SUCCESS(result) && self) {
        gaddr_t base = (uintptr_t)*address & ~(uint64_t)(g_page_size - 1);
        uint64_t span = (((uintptr_t)*address + *size + g_page_size - 1) & ~(uint64_t)(g_page_size - 1)) - base;
        bool removed = memory_commit_protection(base, span, protect);
        DWORD original_previous = *previous;
        DWORD visible_previous = fix ? memory_guest_protection(original_previous, before.current_x) : original_previous;
        bool corrected = visible_previous != original_previous;
        if (fix) *previous = visible_previous;
        DWORD host_protection = removed ? memory_host_protection(protect) : protect;
        if (removed || corrected) trace_log("NtProtectVirtualMemory 保护改写：请求=0x%x，实际=0x%x，可见旧保护=0x%x", (unsigned)protect, (unsigned)host_protection, (unsigned)visible_previous);
    }
    return result;
}

HANDLER_LOCAL NTSTATUS NTAPI hook_ntdll_nt_free_virtual_memory(HANDLE process, PVOID *address, PSIZE_T size, ULONG type)
{
    gaddr_t base = 0; uint64_t span = 0;
    bool self = NtCompareObjects(process, HANDLER_PROCESS()) == 0;
    NTSTATUS result = ((__typeof__(&NtFreeVirtualMemory))(uintptr_t)HANDLER_ORIGINAL(NtFreeVirtualMemory, ntdll_exports[3]))(process, address, size, type);
    if (NT_SUCCESS(result) && self) {
        base = (uintptr_t)*address; span = *size;
        if (type & MEM_RELEASE) memory_release(base, span); else runtime_cache_invalidate(base, span);
    }
    return result;
}

HANDLER_LOCAL NTSTATUS NTAPI hook_ntdll_nt_flush_instruction_cache(HANDLE process, PVOID address, SIZE_T size)
{
    NTSTATUS result = ((__typeof__(&NtFlushInstructionCache))(uintptr_t)HANDLER_ORIGINAL(NtFlushInstructionCache, ntdll_exports[4]))(process, address, size);
    if (NT_SUCCESS(result) && (NtCompareObjects(process, HANDLER_PROCESS()) == 0)) cache_flush_request(address, size);
    return result;
}

HANDLER_LOCAL NTSTATUS NTAPI hook_ntdll_nt_query_virtual_memory(HANDLE process, PVOID address, MEMORY_INFORMATION_CLASS info_class, PVOID info, SIZE_T length, PSIZE_T returned)
{
    NTSTATUS result = ((__typeof__(&NtQueryVirtualMemory))(uintptr_t)HANDLER_ORIGINAL(NtQueryVirtualMemory, ntdll_exports[5]))(process, address, info_class, info, length, returned);
    if (NT_SUCCESS(result) && (NtCompareObjects(process, HANDLER_PROCESS()) == 0) && info_class == MemoryBasicInformation) {
        MEMORY_BASIC_INFORMATION *native = info;
        MEMORY_BASIC_INFORMATION64 view = {0};
        view.BaseAddress = (uintptr_t)native->BaseAddress; view.AllocationBase = (uintptr_t)native->AllocationBase;
        view.RegionSize = native->RegionSize; view.Protect = native->Protect; view.AllocationProtect = native->AllocationProtect; view.State = native->State;
        query_view(&view);
        native->RegionSize = (SIZE_T)view.RegionSize; native->Protect = view.Protect; native->AllocationProtect = view.AllocationProtect;
    }
    return result;
}

#if !defined(WINUC_WOW64_NATIVE)
static LPVOID WINAPI hook_kernel32_map_view_of_file(HANDLE mapping, DWORD access, DWORD offset_high, DWORD offset_low, SIZE_T size)
{
    LPVOID result = ((__typeof__(&MapViewOfFile))(uintptr_t)kernel32_exports[10].function->target)(mapping, access, offset_high, offset_low, size);
    if (result != 0) {
        gaddr_t base = 0; uint64_t span = 0; allocation_range((uintptr_t)result, &base, &span);
        MEMORY_BASIC_INFORMATION info = {0};
        #if defined(WINUC_WOW64_NATIVE)
        NTSTATUS query_status = NtQueryVirtualMemory(HANDLER_PROCESS(), (void *)(uintptr_t)base,
            MemoryBasicInformation, &info, sizeof(info), NULL);
        if (query_status < 0) common_failure_fatal("runtime_failure operation=NtQueryVirtualMemory(map) status=0x%08x", (unsigned)query_status);
#else
        if (!VirtualQuery((void *)(uintptr_t)base, &info, sizeof(info))) common_failure_fatal("runtime_failure operation=VirtualQuery(map) error=%u", (unsigned)GetLastError());
#endif
        if (info.Type == MEM_IMAGE) {
            const IMAGE_DOS_HEADER *dos = (void *)(uintptr_t)base;
            const IMAGE_NT_HEADERS *headers = (void *)(uintptr_t)(base + dos->e_lfanew);
            span = headers->OptionalHeader.SizeOfImage;
        }
        memory_mapping_publish(memory_mapping_prepare(base, span));
    }
    return result;
}

static LPVOID WINAPI hook_kernel32_map_view_of_file_ex(HANDLE mapping, DWORD access, DWORD offset_high, DWORD offset_low, SIZE_T size, LPVOID address)
{
    LPVOID result = ((__typeof__(&MapViewOfFileEx))(uintptr_t)kernel32_exports[11].function->target)(mapping, access, offset_high, offset_low, size, address);
    if (result != 0) {
        gaddr_t base = 0; uint64_t span = 0; allocation_range((uintptr_t)result, &base, &span);
        MEMORY_BASIC_INFORMATION info = {0};
        #if defined(WINUC_WOW64_NATIVE)
        NTSTATUS query_status = NtQueryVirtualMemory(HANDLER_PROCESS(), (void *)(uintptr_t)base,
            MemoryBasicInformation, &info, sizeof(info), NULL);
        if (query_status < 0) common_failure_fatal("runtime_failure operation=NtQueryVirtualMemory(map) status=0x%08x", (unsigned)query_status);
#else
        if (!VirtualQuery((void *)(uintptr_t)base, &info, sizeof(info))) common_failure_fatal("runtime_failure operation=VirtualQuery(map) error=%u", (unsigned)GetLastError());
#endif
        if (info.Type == MEM_IMAGE) {
            const IMAGE_DOS_HEADER *dos = (void *)(uintptr_t)base;
            const IMAGE_NT_HEADERS *headers = (void *)(uintptr_t)(base + dos->e_lfanew);
            span = headers->OptionalHeader.SizeOfImage;
        }
        memory_mapping_publish(memory_mapping_prepare(base, span));
    }
    return result;
}

static LPVOID WINAPI hook_kernel32_map_view_of_file_ex_numa(HANDLE mapping, DWORD access, DWORD offset_high, DWORD offset_low, SIZE_T size, LPVOID address, DWORD node)
{
    LPVOID result = ((__typeof__(&MapViewOfFileExNuma))(uintptr_t)kernel32_exports[12].function->target)(mapping, access, offset_high, offset_low, size, address, node);
    if (result != 0) {
        gaddr_t base = 0; uint64_t span = 0; allocation_range((uintptr_t)result, &base, &span);
        MEMORY_BASIC_INFORMATION info = {0};
        #if defined(WINUC_WOW64_NATIVE)
        NTSTATUS query_status = NtQueryVirtualMemory(HANDLER_PROCESS(), (void *)(uintptr_t)base,
            MemoryBasicInformation, &info, sizeof(info), NULL);
        if (query_status < 0) common_failure_fatal("runtime_failure operation=NtQueryVirtualMemory(map) status=0x%08x", (unsigned)query_status);
#else
        if (!VirtualQuery((void *)(uintptr_t)base, &info, sizeof(info))) common_failure_fatal("runtime_failure operation=VirtualQuery(map) error=%u", (unsigned)GetLastError());
#endif
        if (info.Type == MEM_IMAGE) {
            const IMAGE_DOS_HEADER *dos = (void *)(uintptr_t)base;
            const IMAGE_NT_HEADERS *headers = (void *)(uintptr_t)(base + dos->e_lfanew);
            span = headers->OptionalHeader.SizeOfImage;
        }
        memory_mapping_publish(memory_mapping_prepare(base, span));
    }
    return result;
}

static BOOL WINAPI hook_kernel32_unmap_view_of_file(LPCVOID address)
{
    gaddr_t base = 0; uint64_t span = 0;
    allocation_range((uintptr_t)address, &base, &span);
    BOOL result = ((__typeof__(&UnmapViewOfFile))(uintptr_t)kernel32_exports[13].function->target)(address);
    if (result != 0) {
        region_remove(base, span); runtime_cache_invalidate(base, span);
    }
    return result;
}

static PVOID WINAPI hook_kernelbase_map_view_of_file3(HANDLE mapping, HANDLE process, PVOID address, ULONG64 offset, SIZE_T size, ULONG type, ULONG protect, MEM_EXTENDED_PARAMETER *parameters, ULONG count)
{
    PVOID result = ((__typeof__(&MapViewOfFile3))(uintptr_t)kernelbase_exports[4].function->target)(mapping, process, address, offset, size, type, protect, parameters, count);
    if (result != 0 && (NtCompareObjects(process, HANDLER_PROCESS()) == 0)) {
        gaddr_t base = 0; uint64_t span = 0; allocation_range((uintptr_t)result, &base, &span);
        MEMORY_BASIC_INFORMATION info = {0};
        #if defined(WINUC_WOW64_NATIVE)
        NTSTATUS query_status = NtQueryVirtualMemory(HANDLER_PROCESS(), (void *)(uintptr_t)base,
            MemoryBasicInformation, &info, sizeof(info), NULL);
        if (query_status < 0) common_failure_fatal("runtime_failure operation=NtQueryVirtualMemory(map) status=0x%08x", (unsigned)query_status);
#else
        if (!VirtualQuery((void *)(uintptr_t)base, &info, sizeof(info))) common_failure_fatal("runtime_failure operation=VirtualQuery(map) error=%u", (unsigned)GetLastError());
#endif
        if (info.Type == MEM_IMAGE) {
            const IMAGE_DOS_HEADER *dos = (void *)(uintptr_t)base;
            const IMAGE_NT_HEADERS *headers = (void *)(uintptr_t)(base + dos->e_lfanew);
            span = headers->OptionalHeader.SizeOfImage;
        }
        memory_mapping_publish(memory_mapping_prepare(base, span));
    }
    return result;
}

static PVOID WINAPI hook_kernelbase_map_view_of_file3_from_app(HANDLE mapping, HANDLE process, PVOID address, ULONG64 offset, SIZE_T size, ULONG type, ULONG protect, MEM_EXTENDED_PARAMETER *parameters, ULONG count)
{
    PVOID result = ((__typeof__(&MapViewOfFile3FromApp))(uintptr_t)kernelbase_exports[5].function->target)(mapping, process, address, offset, size, type, protect, parameters, count);
    if (result != 0 && (NtCompareObjects(process, HANDLER_PROCESS()) == 0)) {
        gaddr_t base = 0; uint64_t span = 0; allocation_range((uintptr_t)result, &base, &span);
        MEMORY_BASIC_INFORMATION info = {0};
        #if defined(WINUC_WOW64_NATIVE)
        NTSTATUS query_status = NtQueryVirtualMemory(HANDLER_PROCESS(), (void *)(uintptr_t)base,
            MemoryBasicInformation, &info, sizeof(info), NULL);
        if (query_status < 0) common_failure_fatal("runtime_failure operation=NtQueryVirtualMemory(map) status=0x%08x", (unsigned)query_status);
#else
        if (!VirtualQuery((void *)(uintptr_t)base, &info, sizeof(info))) common_failure_fatal("runtime_failure operation=VirtualQuery(map) error=%u", (unsigned)GetLastError());
#endif
        if (info.Type == MEM_IMAGE) {
            const IMAGE_DOS_HEADER *dos = (void *)(uintptr_t)base;
            const IMAGE_NT_HEADERS *headers = (void *)(uintptr_t)(base + dos->e_lfanew);
            span = headers->OptionalHeader.SizeOfImage;
        }
        memory_mapping_publish(memory_mapping_prepare(base, span));
    }
    return result;
}

static PVOID WINAPI hook_kernelbase_map_view_of_file_from_app(HANDLE mapping, ULONG access, ULONG64 offset, SIZE_T size)
{
    PVOID result = ((__typeof__(&MapViewOfFileFromApp))(uintptr_t)kernelbase_exports[6].function->target)(mapping, access, offset, size);
    if (result != 0) {
        gaddr_t base = 0; uint64_t span = 0; allocation_range((uintptr_t)result, &base, &span);
        MEMORY_BASIC_INFORMATION info = {0};
        #if defined(WINUC_WOW64_NATIVE)
        NTSTATUS query_status = NtQueryVirtualMemory(HANDLER_PROCESS(), (void *)(uintptr_t)base,
            MemoryBasicInformation, &info, sizeof(info), NULL);
        if (query_status < 0) common_failure_fatal("runtime_failure operation=NtQueryVirtualMemory(map) status=0x%08x", (unsigned)query_status);
#else
        if (!VirtualQuery((void *)(uintptr_t)base, &info, sizeof(info))) common_failure_fatal("runtime_failure operation=VirtualQuery(map) error=%u", (unsigned)GetLastError());
#endif
        if (info.Type == MEM_IMAGE) {
            const IMAGE_DOS_HEADER *dos = (void *)(uintptr_t)base;
            const IMAGE_NT_HEADERS *headers = (void *)(uintptr_t)(base + dos->e_lfanew);
            span = headers->OptionalHeader.SizeOfImage;
        }
        memory_mapping_publish(memory_mapping_prepare(base, span));
    }
    return result;
}

static PVOID WINAPI hook_kernelbase_map_view_of_file_numa2(HANDLE mapping, HANDLE process, ULONG64 offset, PVOID address, SIZE_T size, ULONG type, ULONG protect, ULONG node)
{
    PVOID result = ((__typeof__(&MapViewOfFileNuma2))(uintptr_t)kernelbase_exports[7].function->target)(mapping, process, offset, address, size, type, protect, node);
    if (result != 0 && (NtCompareObjects(process, HANDLER_PROCESS()) == 0)) {
        gaddr_t base = 0; uint64_t span = 0; allocation_range((uintptr_t)result, &base, &span);
        MEMORY_BASIC_INFORMATION info = {0};
        #if defined(WINUC_WOW64_NATIVE)
        NTSTATUS query_status = NtQueryVirtualMemory(HANDLER_PROCESS(), (void *)(uintptr_t)base,
            MemoryBasicInformation, &info, sizeof(info), NULL);
        if (query_status < 0) common_failure_fatal("runtime_failure operation=NtQueryVirtualMemory(map) status=0x%08x", (unsigned)query_status);
#else
        if (!VirtualQuery((void *)(uintptr_t)base, &info, sizeof(info))) common_failure_fatal("runtime_failure operation=VirtualQuery(map) error=%u", (unsigned)GetLastError());
#endif
        if (info.Type == MEM_IMAGE) {
            const IMAGE_DOS_HEADER *dos = (void *)(uintptr_t)base;
            const IMAGE_NT_HEADERS *headers = (void *)(uintptr_t)(base + dos->e_lfanew);
            span = headers->OptionalHeader.SizeOfImage;
        }
        memory_mapping_publish(memory_mapping_prepare(base, span));
    }
    return result;
}

static BOOL WINAPI hook_kernelbase_unmap_view_of_file2(HANDLE process, PVOID address, ULONG flags)
{
    gaddr_t base = 0; uint64_t span = 0;
    bool self = NtCompareObjects(process, HANDLER_PROCESS()) == 0;
    if (self) allocation_range((uintptr_t)address, &base, &span);
    BOOL result = ((__typeof__(&UnmapViewOfFile2))(uintptr_t)kernelbase_exports[8].function->target)(process, address, flags);
    if (result != 0 && self) {
        region_remove(base, span); runtime_cache_invalidate(base, span);
    }
    return result;
}

static BOOL WINAPI hook_kernelbase_unmap_view_of_file_ex(PVOID address, ULONG flags)
{
    gaddr_t base = 0; uint64_t span = 0;
    allocation_range((uintptr_t)address, &base, &span);
    BOOL result = ((__typeof__(&UnmapViewOfFileEx))(uintptr_t)kernelbase_exports[9].function->target)(address, flags);
    if (result != 0) {
        region_remove(base, span); runtime_cache_invalidate(base, span);
    }
    return result;
}
#endif

HANDLER_LOCAL NTSTATUS NTAPI hook_ntdll_nt_map_view_of_section(HANDLE section, HANDLE process, PVOID *address, ULONG_PTR zero_bits, SIZE_T commit_size, PLARGE_INTEGER offset, PSIZE_T view_size, ULONG inherit, ULONG type, ULONG protect)
{
    NTSTATUS result = ((__typeof__(&NtMapViewOfSection))(uintptr_t)HANDLER_ORIGINAL(NtMapViewOfSection, ntdll_exports[6]))(section, process, address, zero_bits, commit_size, offset, view_size, inherit, type, protect);
    if (NT_SUCCESS(result) && (NtCompareObjects(process, HANDLER_PROCESS()) == 0)) {
        gaddr_t base = (uintptr_t)*address; uint64_t span = *view_size;
        MEMORY_BASIC_INFORMATION info = {0};
        #if defined(WINUC_WOW64_NATIVE)
        NTSTATUS query_status = NtQueryVirtualMemory(HANDLER_PROCESS(), (void *)(uintptr_t)base,
            MemoryBasicInformation, &info, sizeof(info), NULL);
        if (query_status < 0) common_failure_fatal("runtime_failure operation=NtQueryVirtualMemory(map) status=0x%08x", (unsigned)query_status);
#else
        if (!VirtualQuery((void *)(uintptr_t)base, &info, sizeof(info))) common_failure_fatal("runtime_failure operation=VirtualQuery(map) error=%u", (unsigned)GetLastError());
#endif
        if (info.Type == MEM_IMAGE) {
            const IMAGE_DOS_HEADER *dos = (void *)(uintptr_t)base;
            const IMAGE_NT_HEADERS *headers = (void *)(uintptr_t)(base + dos->e_lfanew);
            span = headers->OptionalHeader.SizeOfImage;
        }
        memory_mapping_publish(memory_mapping_prepare(base, span));
    }
    return result;
}

HANDLER_LOCAL NTSTATUS NTAPI hook_ntdll_nt_map_view_of_section_ex(HANDLE section, HANDLE process, PVOID *address, PLARGE_INTEGER offset, PSIZE_T view_size, ULONG type, ULONG protect, MEM_EXTENDED_PARAMETER *parameters, ULONG count)
{
    NTSTATUS result = ((__typeof__(&NtMapViewOfSectionEx))(uintptr_t)HANDLER_ORIGINAL(NtMapViewOfSectionEx, ntdll_exports[7]))(section, process, address, offset, view_size, type, protect, parameters, count);
    if (NT_SUCCESS(result) && (NtCompareObjects(process, HANDLER_PROCESS()) == 0)) {
        gaddr_t base = (uintptr_t)*address; uint64_t span = *view_size;
        MEMORY_BASIC_INFORMATION info = {0};
        #if defined(WINUC_WOW64_NATIVE)
        NTSTATUS query_status = NtQueryVirtualMemory(HANDLER_PROCESS(), (void *)(uintptr_t)base,
            MemoryBasicInformation, &info, sizeof(info), NULL);
        if (query_status < 0) common_failure_fatal("runtime_failure operation=NtQueryVirtualMemory(map) status=0x%08x", (unsigned)query_status);
#else
        if (!VirtualQuery((void *)(uintptr_t)base, &info, sizeof(info))) common_failure_fatal("runtime_failure operation=VirtualQuery(map) error=%u", (unsigned)GetLastError());
#endif
        if (info.Type == MEM_IMAGE) {
            const IMAGE_DOS_HEADER *dos = (void *)(uintptr_t)base;
            const IMAGE_NT_HEADERS *headers = (void *)(uintptr_t)(base + dos->e_lfanew);
            span = headers->OptionalHeader.SizeOfImage;
        }
        memory_mapping_publish(memory_mapping_prepare(base, span));
    }
    return result;
}

HANDLER_LOCAL NTSTATUS NTAPI hook_ntdll_nt_unmap_view_of_section(HANDLE process, PVOID address)
{
    gaddr_t base = 0; uint64_t span = 0;
    bool self = NtCompareObjects(process, HANDLER_PROCESS()) == 0;
    if (self) allocation_range((uintptr_t)address, &base, &span);
    NTSTATUS result = ((__typeof__(&NtUnmapViewOfSection))(uintptr_t)HANDLER_ORIGINAL(NtUnmapViewOfSection, ntdll_exports[8]))(process, address);
    if (NT_SUCCESS(result) && self) {
        /* Unmap range was captured before the native call. */
        region_remove(base, span); runtime_cache_invalidate(base, span);
    }
    return result;
}

HANDLER_LOCAL NTSTATUS NTAPI hook_ntdll_nt_unmap_view_of_section_ex(HANDLE process, PVOID address, ULONG flags)
{
    gaddr_t base = 0; uint64_t span = 0;
    bool self = NtCompareObjects(process, HANDLER_PROCESS()) == 0;
    if (self) allocation_range((uintptr_t)address, &base, &span);
    NTSTATUS result = ((__typeof__(&NtUnmapViewOfSectionEx))(uintptr_t)HANDLER_ORIGINAL(NtUnmapViewOfSectionEx, ntdll_exports[9]))(process, address, flags);
    if (NT_SUCCESS(result) && self) {
        /* Unmap range was captured before the native call. */
        region_remove(base, span); runtime_cache_invalidate(base, span);
    }
    return result;
}

#if !defined(WINUC_WOW64_NATIVE)
static BOOL WINAPI hook_kernel32_write_process_memory(HANDLE process, LPVOID address, LPCVOID buffer, SIZE_T size, SIZE_T *written)
{
    BOOL result = ((__typeof__(&WriteProcessMemory))(uintptr_t)kernel32_exports[14].function->target)(process, address, buffer, size, written);
    if (NtCompareObjects(process, HANDLER_PROCESS()) == 0) runtime_cache_invalidate((uintptr_t)address, size);
    else if (size > 0x100) memory_archive_write((uintptr_t)process, (uintptr_t)address, (uintptr_t)buffer, size, result != 0);
    return result;
}
#endif

HANDLER_LOCAL NTSTATUS NTAPI hook_ntdll_nt_write_virtual_memory(HANDLE process, PVOID address, PVOID buffer, SIZE_T size, PSIZE_T written)
{
    NTSTATUS result = ((__typeof__(&NtWriteVirtualMemory))(uintptr_t)HANDLER_ORIGINAL(NtWriteVirtualMemory, ntdll_exports[10]))(process, address, buffer, size, written);
    if (NtCompareObjects(process, HANDLER_PROCESS()) == 0) runtime_cache_invalidate((uintptr_t)address, size);
    else if (size > 0x100) memory_archive_write((uintptr_t)process, (uintptr_t)address, (uintptr_t)buffer, size, NT_SUCCESS(result));
    return result;
}

#if !defined(WINUC_WOW64_NATIVE)
static api_export_define_t kernel32_exports[15] = {
    API_EXPORT(VirtualAlloc, hook_kernel32_virtual_alloc),
    API_EXPORT(VirtualAllocEx, hook_kernel32_virtual_alloc_ex),
    API_EXPORT(VirtualAllocExNuma, hook_kernel32_virtual_alloc_ex_numa),
    API_EXPORT(VirtualProtect, hook_kernel32_virtual_protect),
    API_EXPORT(VirtualProtectEx, hook_kernel32_virtual_protect_ex),
    API_EXPORT(VirtualFree, hook_kernel32_virtual_free),
    API_EXPORT(VirtualFreeEx, hook_kernel32_virtual_free_ex),
    API_EXPORT(FlushInstructionCache, hook_kernel32_flush_instruction_cache),
    API_EXPORT(VirtualQuery, hook_kernel32_virtual_query),
    API_EXPORT(VirtualQueryEx, hook_kernel32_virtual_query_ex),
    API_EXPORT(MapViewOfFile, hook_kernel32_map_view_of_file),
    API_EXPORT(MapViewOfFileEx, hook_kernel32_map_view_of_file_ex),
    API_EXPORT(MapViewOfFileExNuma, hook_kernel32_map_view_of_file_ex_numa),
    API_EXPORT(UnmapViewOfFile, hook_kernel32_unmap_view_of_file),
    API_EXPORT(WriteProcessMemory, hook_kernel32_write_process_memory),
};

API_EXPORT_MODULE(L"kernel32.dll", kernel32_exports);

static api_export_define_t kernelbase_exports[25] = {
    API_EXPORT(VirtualAlloc2, hook_kernelbase_virtual_alloc2),
    API_EXPORT(VirtualAllocFromApp, hook_kernelbase_virtual_alloc_from_app),
    API_EXPORT(VirtualAlloc2FromApp, hook_kernelbase_virtual_alloc2_from_app),
    API_EXPORT(VirtualProtectFromApp, hook_kernelbase_virtual_protect_from_app),
    API_EXPORT(MapViewOfFile3, hook_kernelbase_map_view_of_file3),
    API_EXPORT(MapViewOfFile3FromApp, hook_kernelbase_map_view_of_file3_from_app),
    API_EXPORT(MapViewOfFileFromApp, hook_kernelbase_map_view_of_file_from_app),
    API_EXPORT(MapViewOfFileNuma2, hook_kernelbase_map_view_of_file_numa2),
    API_EXPORT(UnmapViewOfFile2, hook_kernelbase_unmap_view_of_file2),
    API_EXPORT(UnmapViewOfFileEx, hook_kernelbase_unmap_view_of_file_ex),
    API_EXPORT(VirtualAlloc, hook_kernel32_virtual_alloc),
    API_EXPORT(VirtualAllocEx, hook_kernel32_virtual_alloc_ex),
    API_EXPORT(VirtualAllocExNuma, hook_kernel32_virtual_alloc_ex_numa),
    API_EXPORT(VirtualProtect, hook_kernel32_virtual_protect),
    API_EXPORT(VirtualProtectEx, hook_kernel32_virtual_protect_ex),
    API_EXPORT(VirtualFree, hook_kernel32_virtual_free),
    API_EXPORT(VirtualFreeEx, hook_kernel32_virtual_free_ex),
    API_EXPORT(FlushInstructionCache, hook_kernel32_flush_instruction_cache),
    API_EXPORT(VirtualQuery, hook_kernel32_virtual_query),
    API_EXPORT(VirtualQueryEx, hook_kernel32_virtual_query_ex),
    API_EXPORT(MapViewOfFile, hook_kernel32_map_view_of_file),
    API_EXPORT(MapViewOfFileEx, hook_kernel32_map_view_of_file_ex),
    API_EXPORT(MapViewOfFileExNuma, hook_kernel32_map_view_of_file_ex_numa),
    API_EXPORT(UnmapViewOfFile, hook_kernel32_unmap_view_of_file),
    API_EXPORT(WriteProcessMemory, hook_kernel32_write_process_memory),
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
#endif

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

#if !defined(WINUC_WOW64_NATIVE)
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
#endif
