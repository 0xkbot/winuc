#include "backend/runtime/wow64/native.h"
#include "backend/runtime/api/api.h"
#include "backend/runtime/wow64/api/api.h"
#include "backend/runtime/wow64/memory/region.h"
#include "sigdb_exports.h"
#include <string.h>

NTSYSAPI NTSTATUS NTAPI NtAllocateVirtualMemory(HANDLE process, PVOID *address, ULONG_PTR zero_bits, PSIZE_T size, ULONG type, ULONG protect);
NTSYSAPI NTSTATUS NTAPI NtAllocateVirtualMemoryEx(HANDLE process, PVOID *address, PSIZE_T size, ULONG type, ULONG protect, MEM_EXTENDED_PARAMETER *parameters, ULONG count);
NTSYSAPI NTSTATUS NTAPI NtProtectVirtualMemory(HANDLE process, PVOID *address, PSIZE_T size, ULONG protect, PULONG previous);
NTSYSAPI NTSTATUS NTAPI NtFreeVirtualMemory(HANDLE process, PVOID *address, PSIZE_T size, ULONG type);
NTSYSAPI NTSTATUS NTAPI NtFlushInstructionCache(HANDLE process, PVOID address, SIZE_T size);
NTSYSAPI NTSTATUS NTAPI NtQueryVirtualMemory(HANDLE process, PVOID address, MEMORY_INFORMATION_CLASS info_class, PVOID info, SIZE_T length, PSIZE_T returned);
NTSYSAPI NTSTATUS NTAPI NtMapViewOfSection(HANDLE section, HANDLE process, PVOID *address, ULONG_PTR zero_bits, SIZE_T commit_size, PLARGE_INTEGER offset, PSIZE_T view_size, ULONG inherit, ULONG type, ULONG protect);
NTSYSAPI NTSTATUS NTAPI NtMapViewOfSectionEx(HANDLE section, HANDLE process, PVOID *address, PLARGE_INTEGER offset, PSIZE_T view_size, ULONG type, ULONG protect, MEM_EXTENDED_PARAMETER *parameters, ULONG count);
NTSYSAPI NTSTATUS NTAPI NtUnmapViewOfSection(HANDLE process, PVOID address);
NTSYSAPI NTSTATUS NTAPI NtUnmapViewOfSectionEx(HANDLE process, PVOID address, ULONG flags);
NTSYSAPI NTSTATUS NTAPI NtWriteVirtualMemory(HANDLE process, PVOID address, PVOID buffer, SIZE_T size, PSIZE_T written);

static api_export_define_t memory_exports[11];

static NTSTATUS (NTAPI *nt_compare_objects)(HANDLE, HANDLE);
static NTSTATUS (NTAPI *nt_query_process)(HANDLE, PROCESSINFOCLASS, PVOID, ULONG, PULONG);
static NTSTATUS (NTAPI *rtl_dos_path_to_nt)(PCWSTR, PUNICODE_STRING, PWSTR *, PVOID);
static VOID (NTAPI *rtl_free_unicode_string)(PUNICODE_STRING);
static NTSTATUS (NTAPI *nt_create_file)(PHANDLE, ACCESS_MASK, POBJECT_ATTRIBUTES,
    PIO_STATUS_BLOCK, PLARGE_INTEGER, ULONG, ULONG, ULONG, ULONG, PVOID, ULONG);
static NTSTATUS (NTAPI *nt_close)(HANDLE);
static int (__cdecl *format_wide)(wchar_t *, size_t, const wchar_t *, ...);

void wow64_native_memory_handler_init(void)
{
    nt_compare_objects = wow64_ntdll_export("NtCompareObjects");
    nt_query_process = wow64_ntdll_export("NtQueryInformationProcess");
    rtl_dos_path_to_nt = wow64_ntdll_export("RtlDosPathNameToNtPathName_U_WithStatus");
    rtl_free_unicode_string = wow64_ntdll_export("RtlFreeUnicodeString");
    nt_create_file = wow64_ntdll_export("NtCreateFile");
    nt_close = wow64_ntdll_export("NtClose");
    format_wide = wow64_ntdll_export("_snwprintf");
}

static bool memory_is_current_process(HANDLE process)
{
    return nt_compare_objects(process, WOW64_CURRENT_PROCESS) == 0;
}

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

static void memory_query(gaddr_t address, MEMORY_BASIC_INFORMATION *info)
{
    NTSTATUS status = wow64_nt_query_vm(WOW64_CURRENT_PROCESS, (void *)address,
        MemoryBasicInformation, info, sizeof(*info), NULL);
    if (!NT_SUCCESS(status))
        wow64_native_failure("runtime_failure operation=NtQueryVirtualMemory(AMD64 handler) status=0x%x address=0x%llx",
            (unsigned)status, (unsigned long long)address);
}

static void memory_remove_x(gaddr_t address, uint64_t size, DWORD protection)
{
    PVOID base = (void *)address;
    SIZE_T span = size;
    ULONG old = 0;
    NTSTATUS status = wow64_nt_protect_vm(WOW64_CURRENT_PROCESS, &base, &span, protection, &old);
    if (!NT_SUCCESS(status))
        wow64_native_failure("runtime_failure operation=NtProtectVirtualMemory(AMD64 handler NX) status=0x%x address=0x%llx size=0x%llx",
            (unsigned)status, (unsigned long long)address, (unsigned long long)size);
}

static NTSTATUS memory_allocation_range(gaddr_t address, gaddr_t *base, uint64_t *size)
{
    MEMORY_BASIC_INFORMATION info = {0};
    NTSTATUS status = wow64_nt_query_vm(WOW64_CURRENT_PROCESS, (void *)address,
        MemoryBasicInformation, &info, sizeof(info), NULL);
    if (!NT_SUCCESS(status) || info.State == MEM_FREE) return status;
    *base = (uintptr_t)info.AllocationBase;
    for (gaddr_t cursor = *base;;) {
        status = wow64_nt_query_vm(WOW64_CURRENT_PROCESS, (void *)cursor,
            MemoryBasicInformation, &info, sizeof(info), NULL);
        if (!NT_SUCCESS(status) || (uintptr_t)info.AllocationBase != *base) return status;
        cursor = (uintptr_t)info.BaseAddress + info.RegionSize;
        *size = cursor - *base;
    }
}

static void memory_unmap_commit(gaddr_t base, uint64_t size, NTSTATUS range_status)
{
    if (!NT_SUCCESS(range_status))
        wow64_native_failure("runtime_failure operation=NtQueryVirtualMemory(AMD64 unmap range) status=0x%x", (unsigned)range_status);
    wow64_native_region_remove(base, size);
    wow64_x86_cache_invalidate(base, size);
}

static void memory_allocation_commit(gaddr_t base, uint64_t size, DWORD type, DWORD protection)
{
    if (!(type & (MEM_COMMIT | MEM_RESERVE))) return;
    bool executable = (protection & 0xf0) != 0;
    if ((type & MEM_COMMIT) && executable) {
        DWORD actual = memory_host_protection(protection);
        memory_remove_x(base, size, actual);
        wow64_native_trace("VirtualAlloc 保护改写：请求=0x%x，实际=0x%x", (unsigned)protection, (unsigned)actual);
    }
    wow64_native_region_allocate(base, size, type, executable);
    wow64_x86_cache_invalidate(base, size);
}

static bool memory_protection_commit(gaddr_t base, uint64_t size, DWORD protection)
{
    bool executable = (protection & 0xf0) != 0;
    bool removed = false;
    wow64_native_region_protect(base, size, executable);
    for (gaddr_t page = base, end = base + size; executable && page < end;) {
        MEMORY_BASIC_INFORMATION info = {0};
        memory_query(page, &info);
        gaddr_t limit = (uintptr_t)info.BaseAddress + info.RegionSize;
        if (limit > end) limit = end;
        DWORD actual = info.State == MEM_COMMIT ? info.Protect : PAGE_NOACCESS;
        bool actual_x = (actual & 0xf0) != 0;
        region_info_t region = {0};
        bool managed = wow64_native_region_lookup(page, &region);
        if (managed) {
            gaddr_t region_end = region.base + region.size;
            if (region_end < limit) limit = region_end;
        } else {
            gaddr_t gap = page + g_page_size;
            while (gap < limit && !wow64_native_region_lookup(gap, &region))
                gap += g_page_size;
            limit = gap;
        }
        bool host_x = managed ? region.host_x : info.Type == MEM_IMAGE;
        if (actual_x && !host_x) {
            DWORD plain = memory_host_protection(actual);
            if ((actual & 0xff) == PAGE_EXECUTE) plain = (plain & ~0xffu) | PAGE_READONLY;
            memory_remove_x(page, limit - page, plain);
            removed = true;
        }
        if (actual_x && !managed) wow64_native_region_track(page, limit - page, host_x);
        page = limit;
    }
    wow64_x86_cache_invalidate(base, size);
    return removed;
}

static void memory_query_view(MEMORY_BASIC_INFORMATION *info)
{
    if (info->State == MEM_FREE) return;
    DWORD protect = info->Protect;
    DWORD allocation = info->AllocationProtect;
    gaddr_t start = (uintptr_t)info->BaseAddress;
    gaddr_t end = start + info->RegionSize;
    region_info_t first = {0};
    bool owned = wow64_native_region_lookup(start, &first);
    DWORD visible = owned ? memory_guest_protection(protect, first.current_x) : protect;
    DWORD allocated = owned ? memory_guest_protection(memory_host_protection(allocation), first.allocation_x) : allocation;
    info->Protect = visible;
    info->AllocationProtect = allocated;
    for (gaddr_t cursor = start + g_page_size; cursor < end;) {
        region_info_t item = {0};
        bool managed = wow64_native_region_lookup(cursor, &item);
        DWORD current = managed ? memory_guest_protection(protect, item.current_x) : protect;
        DWORD original = managed ? memory_guest_protection(memory_host_protection(allocation), item.allocation_x) : allocation;
        if (managed != owned || current != visible || original != allocated) {
            info->RegionSize = cursor - start;
            break;
        }
        cursor = managed ? item.base + item.size : cursor + g_page_size;
    }
}

static void memory_flush_request(gaddr_t address, uint64_t size)
{
    if (!address) {
        wow64_x86_cache_flush();
        return;
    }
    for (gaddr_t page = address, end = address + size; page < end;) {
        MEMORY_BASIC_INFORMATION info = {0};
        memory_query(page, &info);
        if (info.Type == MEM_IMAGE || info.Type == MEM_MAPPED) {
            wow64_x86_cache_flush();
            return;
        }
        page = (uintptr_t)info.BaseAddress + info.RegionSize;
    }
    wow64_x86_cache_invalidate(address, size);
}

static void memory_mapping_commit(gaddr_t base, uint64_t size)
{
    MEMORY_BASIC_INFORMATION info = {0};
    memory_query(base, &info);
    if (info.Type == MEM_IMAGE) {
        const IMAGE_DOS_HEADER *dos = (void *)base;
        const IMAGE_NT_HEADERS64 *headers = (void *)(base + dos->e_lfanew);
        size = headers->OptionalHeader.SizeOfImage;
    }
    for (gaddr_t page = base, end = base + size; page < end;) {
        memory_query(page, &info);
        gaddr_t limit = (uintptr_t)info.BaseAddress + info.RegionSize;
        if (limit > end) limit = end;
        DWORD protection = info.State == MEM_COMMIT ? info.Protect : PAGE_NOACCESS;
        bool executable = (protection & 0xf0) != 0;
        if (executable) {
            DWORD plain = memory_host_protection(protection);
            if ((protection & 0xff) == PAGE_EXECUTE) plain = (plain & ~0xffu) | PAGE_READONLY;
            memory_remove_x(page, limit - page, plain);
        }
        wow64_native_region_add(page, limit - page, executable);
        wow64_x86_cache_invalidate(page, limit - page);
        page = limit;
    }
}

enum { ARCHIVE_NAME_BYTES = 0x10000, ARCHIVE_WRITE_CHUNK = 0x10000 };

static void memory_archive_close(HANDLE file)
{
    NTSTATUS status = nt_close(file);
    if (!NT_SUCCESS(status)) wow64_native_failure("runtime_failure operation=NtClose(AMD64 archive) status=0x%x", (unsigned)status);
}

static NTSTATUS memory_archive_open(const wchar_t *path, HANDLE *file, ACCESS_MASK access,
    ULONG disposition, ULONG options)
{
    UNICODE_STRING name = {0};
    NTSTATUS status = rtl_dos_path_to_nt(path, &name, NULL, NULL);
    if (!NT_SUCCESS(status)) wow64_native_failure("runtime_failure operation=RtlDosPathNameToNtPathName_U_WithStatus(AMD64 archive) status=0x%x", (unsigned)status);
    OBJECT_ATTRIBUTES attributes = {0};
    InitializeObjectAttributes(&attributes, &name, OBJ_CASE_INSENSITIVE, NULL, NULL);
    IO_STATUS_BLOCK io = {0};
    status = nt_create_file(file, access | SYNCHRONIZE, &attributes, &io, NULL,
        FILE_ATTRIBUTE_NORMAL, FILE_SHARE_READ, disposition,
        options | FILE_SYNCHRONOUS_IO_NONALERT, NULL, 0);
    rtl_free_unicode_string(&name);
    return status;
}

static void memory_archive_write(HANDLE process, gaddr_t address, const void *buffer,
    uint64_t size, bool success)
{
    void *name_buffer = wow64_native_alloc(ARCHIVE_NAME_BYTES);
    wchar_t *path = NULL;
    void *chunk = NULL;
    HANDLE file = NULL;
    __try {
        NTSTATUS status = nt_query_process(process, ProcessImageFileName, name_buffer,
            ARCHIVE_NAME_BYTES, NULL);
        if (!NT_SUCCESS(status)) wow64_native_failure("runtime_failure operation=NtQueryInformationProcess(AMD64 archive) status=0x%x", (unsigned)status);
        const UNICODE_STRING *name = name_buffer;
        unsigned length = name->Length / sizeof(wchar_t);
        unsigned begin = length;
        while (begin && name->Buffer[begin - 1] != L'\\' && name->Buffer[begin - 1] != L'/')
            --begin;
        size_t capacity = length - begin + 128u;
        path = wow64_native_alloc(capacity * sizeof(*path));
        int path_length = format_wide(path, capacity, L"dumps\\%.*ls_0x%llx_0x%llx_%ls.bin",
            (int)(length - begin), name->Buffer + begin, (unsigned long long)address,
            (unsigned long long)size, success ? L"True" : L"False");

        HANDLE directory = NULL;
        status = memory_archive_open(L"dumps", &directory, GENERIC_READ, FILE_CREATE,
            FILE_DIRECTORY_FILE | FILE_OPEN_REPARSE_POINT);
        if (NT_SUCCESS(status))
            memory_archive_close(directory);
        else if (status != (NTSTATUS)0xc0000035u)
            wow64_native_failure("runtime_failure operation=NtCreateFile(AMD64 archive directory) status=0x%x", (unsigned)status);

        HANDLE opened = NULL;
        status = memory_archive_open(path, &opened, GENERIC_WRITE, FILE_OVERWRITE_IF,
            FILE_NON_DIRECTORY_FILE);
        if (!NT_SUCCESS(status)) wow64_native_failure("runtime_failure operation=NtCreateFile(AMD64 archive) status=0x%x", (unsigned)status);
        file = opened;
        chunk = wow64_native_alloc(ARCHIVE_WRITE_CHUNK);
        for (uint64_t offset = 0; offset < size;) {
            ULONG request = (ULONG)(size - offset > ARCHIVE_WRITE_CHUNK ? ARCHIVE_WRITE_CHUNK : size - offset);
            const uint8_t *source = (const uint8_t *)buffer + offset;
            memcpy(chunk, source, request);
            IO_STATUS_BLOCK io = {0};
            status = wow64_nt_write_file(file, NULL, NULL, NULL, &io, chunk, request, NULL, NULL);
            if (!NT_SUCCESS(status) || io.Information != request)
                wow64_native_failure("runtime_failure operation=NtWriteFile(AMD64 archive) status=0x%x source=0x%llx request=%u written=%llu",
                    (unsigned)status, (unsigned long long)(uintptr_t)source,
                    (unsigned)request, (unsigned long long)io.Information);
            offset += request;
        }
        memory_archive_close(file);
        file = NULL;
        char *utf8 = wow64_native_format_wide(path, (uint64_t)path_length);
        wow64_native_trace("跨进程写入归档：%s", utf8);
        wow64_native_free(utf8);
    } __finally {
        if (file) memory_archive_close(file);
        if (chunk) wow64_native_free(chunk);
        if (path) wow64_native_free(path);
        wow64_native_free(name_buffer);
    }
}

static NTSTATUS NTAPI hook_ntdll_nt_allocate_virtual_memory(HANDLE process, PVOID *address,
    ULONG_PTR zero_bits, PSIZE_T size, ULONG type, ULONG protect)
{
    __typeof__(&NtAllocateVirtualMemory) original = (void *)memory_exports[0].function->target;
    NTSTATUS result = original(process, address, zero_bits, size, type, protect);
    if (NT_SUCCESS(result) && memory_is_current_process(process))
        memory_allocation_commit((uintptr_t)*address, *size, type, protect);
    return result;
}

static NTSTATUS NTAPI hook_ntdll_nt_allocate_virtual_memory_ex(HANDLE process, PVOID *address,
    PSIZE_T size, ULONG type, ULONG protect, MEM_EXTENDED_PARAMETER *parameters, ULONG count)
{
    __typeof__(&NtAllocateVirtualMemoryEx) original = (void *)memory_exports[1].function->target;
    NTSTATUS result = original(process, address, size, type, protect, parameters, count);
    if (NT_SUCCESS(result) && memory_is_current_process(process))
        memory_allocation_commit((uintptr_t)*address, *size, type, protect);
    return result;
}

static NTSTATUS NTAPI hook_ntdll_nt_protect_virtual_memory(HANDLE process, PVOID *address,
    PSIZE_T size, ULONG protect, PULONG previous)
{
    __typeof__(&NtProtectVirtualMemory) original = (void *)memory_exports[2].function->target;
    NTSTATUS result = original(process, address, size, protect, previous);
    if (NT_SUCCESS(result) && memory_is_current_process(process)) {
        gaddr_t base = (uintptr_t)*address;
        region_info_t before = {0};
        bool fix = wow64_native_region_lookup(base, &before) && !before.host_x;
        bool removed = memory_protection_commit(base, *size, protect);
        DWORD original_previous = *previous;
        DWORD visible_previous = fix ? memory_guest_protection(original_previous, before.current_x) : original_previous;
        if (fix) *previous = visible_previous;
        if (removed || visible_previous != original_previous) {
            DWORD actual = removed ? memory_host_protection(protect) : protect;
            wow64_native_trace("NtProtectVirtualMemory 保护改写：请求=0x%x，实际=0x%x，可见旧保护=0x%x",
                (unsigned)protect, (unsigned)actual, (unsigned)visible_previous);
        }
    }
    return result;
}

static NTSTATUS NTAPI hook_ntdll_nt_free_virtual_memory(HANDLE process, PVOID *address,
    PSIZE_T size, ULONG type)
{
    __typeof__(&NtFreeVirtualMemory) original = (void *)memory_exports[3].function->target;
    NTSTATUS result = original(process, address, size, type);
    if (NT_SUCCESS(result) && memory_is_current_process(process)) {
        if (type & MEM_RELEASE) wow64_x86_memory_release((uintptr_t)*address, *size);
        else wow64_x86_cache_invalidate((uintptr_t)*address, *size);
    }
    return result;
}

static NTSTATUS NTAPI hook_ntdll_nt_flush_instruction_cache(HANDLE process, PVOID address,
    SIZE_T size)
{
    __typeof__(&NtFlushInstructionCache) original = (void *)memory_exports[4].function->target;
    NTSTATUS result = original(process, address, size);
    if (NT_SUCCESS(result) && memory_is_current_process(process))
        memory_flush_request((uintptr_t)address, size);
    return result;
}

static NTSTATUS NTAPI hook_ntdll_nt_query_virtual_memory(HANDLE process, PVOID address,
    MEMORY_INFORMATION_CLASS info_class, PVOID info, SIZE_T length, PSIZE_T returned)
{
    __typeof__(&NtQueryVirtualMemory) original = (void *)memory_exports[5].function->target;
    NTSTATUS result = original(process, address, info_class, info, length, returned);
    if (NT_SUCCESS(result) && info_class == MemoryBasicInformation && memory_is_current_process(process))
        memory_query_view(info);
    return result;
}

static NTSTATUS NTAPI hook_ntdll_nt_map_view_of_section(HANDLE section, HANDLE process, PVOID *address,
    ULONG_PTR zero_bits, SIZE_T commit_size, PLARGE_INTEGER offset, PSIZE_T view_size,
    ULONG inherit, ULONG type, ULONG protect)
{
    __typeof__(&NtMapViewOfSection) original = (void *)memory_exports[6].function->target;
    NTSTATUS result = original(section, process, address, zero_bits, commit_size, offset,
        view_size, inherit, type, protect);
    if (NT_SUCCESS(result) && memory_is_current_process(process))
        memory_mapping_commit((uintptr_t)*address, *view_size);
    return result;
}

static NTSTATUS NTAPI hook_ntdll_nt_map_view_of_section_ex(HANDLE section, HANDLE process,
    PVOID *address, PLARGE_INTEGER offset, PSIZE_T view_size, ULONG type, ULONG protect,
    MEM_EXTENDED_PARAMETER *parameters, ULONG count)
{
    __typeof__(&NtMapViewOfSectionEx) original = (void *)memory_exports[7].function->target;
    NTSTATUS result = original(section, process, address, offset, view_size, type, protect,
        parameters, count);
    if (NT_SUCCESS(result) && memory_is_current_process(process))
        memory_mapping_commit((uintptr_t)*address, *view_size);
    return result;
}

static NTSTATUS NTAPI hook_ntdll_nt_unmap_view_of_section(HANDLE process, PVOID address)
{
    gaddr_t base = 0;
    uint64_t size = 0;
    bool self = memory_is_current_process(process);
    NTSTATUS range_status = self ? memory_allocation_range((uintptr_t)address, &base, &size) : 0;
    __typeof__(&NtUnmapViewOfSection) original = (void *)memory_exports[8].function->target;
    NTSTATUS result = original(process, address);
    if (NT_SUCCESS(result) && self) memory_unmap_commit(base, size, range_status);
    return result;
}

static NTSTATUS NTAPI hook_ntdll_nt_unmap_view_of_section_ex(HANDLE process, PVOID address, ULONG flags)
{
    gaddr_t base = 0;
    uint64_t size = 0;
    bool self = memory_is_current_process(process);
    NTSTATUS range_status = self ? memory_allocation_range((uintptr_t)address, &base, &size) : 0;
    __typeof__(&NtUnmapViewOfSectionEx) original = (void *)memory_exports[9].function->target;
    NTSTATUS result = original(process, address, flags);
    if (NT_SUCCESS(result) && self) memory_unmap_commit(base, size, range_status);
    return result;
}

static NTSTATUS NTAPI hook_ntdll_nt_write_virtual_memory(HANDLE process, PVOID address, PVOID buffer,
    SIZE_T size, PSIZE_T written)
{
    __typeof__(&NtWriteVirtualMemory) original = (void *)memory_exports[10].function->target;
    NTSTATUS result = original(process, address, buffer, size, written);
    if (memory_is_current_process(process))
        wow64_x86_cache_invalidate((uintptr_t)address, size);
    else if (size > 0x100)
        memory_archive_write(process, (uintptr_t)address, buffer, size, NT_SUCCESS(result));
    return result;
}

static api_export_define_t memory_exports[11] = {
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
API_EXPORT_MODULE(L"ntdll.dll", memory_exports);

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

static api_export_define_t memory_syscalls[] = {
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
API_SYSCALL_MODULE(L"ntdll.dll", memory_syscalls);
