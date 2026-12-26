#include "backend/runtime/wow64/api/api.h"
#include "backend/runtime/wow64/memory/region.h"
#include "backend/runtime/handler/memory_api.h"
#include "backend/runtime/handler/memory_query_view.h"
#include "sigdb_exports.h"
#include <string.h>
#include "backend/runtime/api/registration.h"
#include "backend/runtime/memory/memory.h"
#include "backend/runtime/wow64/common.h"
#include "backend/runtime/wow64/memory/memory.h"
#include "backend/runtime/wow64/ntdll.h"

API_NT_HANDLERS(MEMORY_NT_HANDLERS);

static NTSTATUS (NTAPI *nt_compare_objects)(HANDLE, HANDLE);
static NTSTATUS (NTAPI *nt_query_process)(HANDLE, PROCESSINFOCLASS, PVOID, ULONG, PULONG);
static NTSTATUS (NTAPI *rtl_dos_path_to_nt)(PCWSTR, PUNICODE_STRING, PWSTR *, PVOID);
static VOID (NTAPI *rtl_free_unicode_string)(PUNICODE_STRING);
static NTSTATUS (NTAPI *nt_create_file)(PHANDLE, ACCESS_MASK, POBJECT_ATTRIBUTES,
    PIO_STATUS_BLOCK, PLARGE_INTEGER, ULONG, ULONG, ULONG, ULONG, PVOID, ULONG);
static NTSTATUS (NTAPI *nt_close)(HANDLE);
static int (__cdecl *format_wide)(wchar_t *, size_t, const wchar_t *, ...);

/** @brief 为 AMD64 内存干预和归档绑定本机系统入口。 */
void wow64_amd64_memory_handler_init(void)
{
    nt_compare_objects = wow64_amd64_ntdll_export("NtCompareObjects");
    nt_query_process = wow64_amd64_ntdll_export("NtQueryInformationProcess");
    rtl_dos_path_to_nt = wow64_amd64_ntdll_export("RtlDosPathNameToNtPathName_U_WithStatus");
    rtl_free_unicode_string = wow64_amd64_ntdll_export("RtlFreeUnicodeString");
    nt_create_file = wow64_amd64_ntdll_export("NtCreateFile");
    nt_close = wow64_amd64_ntdll_export("NtClose");
    format_wide = wow64_amd64_ntdll_export("_snwprintf");
}

/**
 * @brief 按 Windows 对象身份选择本进程的内存元数据路径。
 * @param process 样本交给原系统入口的进程句柄。
 * @return 句柄指向当前进程对象时为真。
 */
static bool memory_is_current_process(HANDLE process)
{
    return nt_compare_objects(process, WOW64_CURRENT_PROCESS) == 0;
}

/**
 * @brief 读取 AMD64 handler 完成阶段所需的实际页面状态。
 * @param address 真实查询地址。
 * @param info 接收系统 MEMORY_BASIC_INFORMATION。
 */
static void memory_query(gaddr_t address, MEMORY_BASIC_INFORMATION *info)
{
    NTSTATUS status = wow64_amd64_nt_query_vm(WOW64_CURRENT_PROCESS, (void *)address,
        MemoryBasicInformation, info, sizeof(*info), NULL);
    if (!NT_SUCCESS(status))
        wow64_amd64_failure("runtime_failure operation=NtQueryVirtualMemory(AMD64 handler) status=0x%x address=0x%llx",
            (unsigned)status, (unsigned long long)address);
}

/**
 * @brief 为受管执行交接安装已去掉 X 的真实页保护。
 * @param address 实际页范围起址。
 * @param size 改权范围的字节数。
 * @param protection 已按策略去 X 的 PAGE_* 保护。
 */
static void memory_remove_x(gaddr_t address, uint64_t size, DWORD protection)
{
    PVOID base = (void *)address;
    SIZE_T span = size;
    ULONG old = 0;
    NTSTATUS status = wow64_amd64_nt_protect_vm(WOW64_CURRENT_PROCESS, &base, &span, protection, &old);
    if (!NT_SUCCESS(status))
        wow64_amd64_failure("runtime_failure operation=NtProtectVirtualMemory(AMD64 handler NX) status=0x%x address=0x%llx size=0x%llx",
            (unsigned)status, (unsigned long long)address, (unsigned long long)size);
}

typedef MEMORY_BASIC_INFORMATION memory_commit_info_t;
#define MEMORY_COMMIT_LINKAGE static
#define MEMORY_COMMIT_FN(name) memory_commit_native_##name
#define MEMORY_COMMIT_REGION(name) wow64_amd64_region_##name
#define MEMORY_COMMIT_QUERY memory_query
#define MEMORY_COMMIT_INVALIDATE wow64_call_x86_cache_invalidate
#define MEMORY_COMMIT_TRACE wow64_amd64_trace
/* 此处按 AMD64 布局编译共用完成函数，读取系统实际范围并经 x86 所有者发布缓存失效。 */
#include "backend/runtime/memory/memory_commit.h"

/**
 * @brief 按实际 AMD64 页面查询的分配基址取得完整映射范围。
 * @param address 待解除映射视图中的地址。
 * @param base 接收实际分配基址。
 * @param size 接收具有同一 AllocationBase 的字节范围。
 * @return 遍历结束时的 NT 查询状态。
 */
static NTSTATUS memory_allocation_range(gaddr_t address, gaddr_t *base, uint64_t *size)
{
    MEMORY_BASIC_INFORMATION info = {0};
    NTSTATUS status = wow64_amd64_nt_query_vm(WOW64_CURRENT_PROCESS, (void *)address,
        MemoryBasicInformation, &info, sizeof(info), NULL);
    if (!NT_SUCCESS(status) || info.State == MEM_FREE) return status;
    *base = (uintptr_t)info.AllocationBase;
    for (gaddr_t cursor = *base;;) {
        status = wow64_amd64_nt_query_vm(WOW64_CURRENT_PROCESS, (void *)cursor,
            MemoryBasicInformation, &info, sizeof(info), NULL);
        if (!NT_SUCCESS(status) || (uintptr_t)info.AllocationBase != *base) return status;
        cursor = (uintptr_t)info.BaseAddress + info.RegionSize;
        *size = cursor - *base;
    }
}

/**
 * @brief 在本次原生取消映射成功后移除 region 并发布缓存失效。
 * @param base 取消映射前取得的视图基址。
 * @param size 取消映射前取得的长度，单位为字节。
 * @param range_status 捕获该视图范围时的系统查询状态。
 */
static void memory_unmap_commit(gaddr_t base, uint64_t size, NTSTATUS range_status)
{
    if (!NT_SUCCESS(range_status))
        wow64_amd64_failure("runtime_failure operation=NtQueryVirtualMemory(AMD64 unmap range) status=0x%x", (unsigned)range_status);
    wow64_amd64_region_remove(base, size);
    wow64_call_x86_cache_invalidate(base, size);
}

/**
 * @brief 消费原生分配的实际结果并记录去 X 的保护改写。
 * @param base 系统返回的分配基址。
 * @param size 系统返回的分配字节数。
 * @param type 原请求的 MEM_* 标志。
 * @param protection 原请求的 PAGE_* 保护。
 */
static void memory_allocation_commit(gaddr_t base, uint64_t size, DWORD type, DWORD protection)
{
    if (memory_commit_native_allocation(base, size, type, protection))
        wow64_amd64_trace("VirtualAlloc 保护改写：请求=0x%x，实际=0x%x", (unsigned)protection,
            (unsigned)memory_nx_protection(protection));
}

/**
 * @brief 将已完成的系统刷新转换成对应 PE32 缓存失效范围。
 * @param address 刷新起址，零表示全量失效。
 * @param size 请求涉及的字节数。
 */
static void memory_flush_request(gaddr_t address, uint64_t size)
{
    if (!address) {
        wow64_call_x86_cache_flush();
        return;
    }
    for (gaddr_t page = address, end = address + size; page < end;) {
        MEMORY_BASIC_INFORMATION info = {0};
        memory_query(page, &info);
        if (info.Type == MEM_IMAGE || info.Type == MEM_MAPPED) {
            wow64_call_x86_cache_flush();
            return;
        }
        page = (uintptr_t)info.BaseAddress + info.RegionSize;
    }
    wow64_call_x86_cache_invalidate(address, size);
}

enum { ARCHIVE_NAME_BYTES = 0x10000, ARCHIVE_WRITE_CHUNK = 0x10000 };

/**
 * @brief 在 AMD64 调用栈关闭归档阶段取得的文件或目录句柄。
 * @param file 归档阶段持有的系统句柄。
 */
static void memory_archive_close(HANDLE file)
{
    NTSTATUS status = nt_close(file);
    if (!NT_SUCCESS(status)) wow64_amd64_failure("runtime_failure operation=NtClose(AMD64 archive) status=0x%x", (unsigned)status);
}

/**
 * @brief 转换 DOS 路径并经 AMD64 NT 入口取得同步归档对象。
 * @param path 以零结尾的 UTF-16 文件或目录路径。
 * @param file 接收新打开的文件或目录句柄。
 * @param access 实际请求的访问权限。
 * @param disposition 系统打开或创建方式。
 * @param options 系统文件或目录打开选项。
 * @return 原 NtCreateFile 状态。
 */
static NTSTATUS memory_archive_open(const wchar_t *path, HANDLE *file, ACCESS_MASK access,
    ULONG disposition, ULONG options)
{
    UNICODE_STRING name = {0};
    NTSTATUS status = rtl_dos_path_to_nt(path, &name, NULL, NULL);
    if (!NT_SUCCESS(status)) wow64_amd64_failure("runtime_failure operation=RtlDosPathNameToNtPathName_U_WithStatus(AMD64 archive) status=0x%x", (unsigned)status);
    OBJECT_ATTRIBUTES attributes = {0};
    InitializeObjectAttributes(&attributes, &name, OBJ_CASE_INSENSITIVE, NULL, NULL);
    IO_STATUS_BLOCK io = {0};
    status = nt_create_file(file, access | SYNCHRONIZE, &attributes, &io, NULL,
        FILE_ATTRIBUTE_NORMAL, FILE_SHARE_READ, disposition,
        options | FILE_SYNCHRONOUS_IO_NONALERT, NULL, 0);
    rtl_free_unicode_string(&name);
    return status;
}

/**
 * @brief 在跨进程写入实际返回后归档原请求的源字节及结果。
 * @param process 远端进程句柄，用于取得映像名称。
 * @param address 远端请求写入起址，用于归档命名。
 * @param buffer 原写请求中的源缓冲。
 * @param size 原请求写入字节数。
 * @param success 原系统写入是否成功。
 */
static void memory_archive_write(HANDLE process, gaddr_t address, const void *buffer,
    uint64_t size, bool success)
{
    void *name_buffer = wow64_amd64_alloc(ARCHIVE_NAME_BYTES);
    wchar_t *path = NULL;
    void *chunk = NULL;
    HANDLE file = NULL;
    __try {
        NTSTATUS status = nt_query_process(process, ProcessImageFileName, name_buffer,
            ARCHIVE_NAME_BYTES, NULL);
        if (!NT_SUCCESS(status)) wow64_amd64_failure("runtime_failure operation=NtQueryInformationProcess(AMD64 archive) status=0x%x", (unsigned)status);
        const UNICODE_STRING *name = name_buffer;
        unsigned length = name->Length / sizeof(wchar_t);
        unsigned begin = length;
        while (begin && name->Buffer[begin - 1] != L'\\' && name->Buffer[begin - 1] != L'/')
            --begin;
        size_t capacity = length - begin + 128u;
        path = wow64_amd64_alloc(capacity * sizeof(*path));
        int path_length = format_wide(path, capacity, L"dumps\\%.*ls_0x%llx_0x%llx_%ls.bin",
            (int)(length - begin), name->Buffer + begin, (unsigned long long)address,
            (unsigned long long)size, success ? L"True" : L"False");

        HANDLE directory = NULL;
        status = memory_archive_open(L"dumps", &directory, GENERIC_READ, FILE_CREATE,
            FILE_DIRECTORY_FILE | FILE_OPEN_REPARSE_POINT);
        if (NT_SUCCESS(status))
            memory_archive_close(directory);
        else if (status != (NTSTATUS)0xc0000035u)
            wow64_amd64_failure("runtime_failure operation=NtCreateFile(AMD64 archive directory) status=0x%x", (unsigned)status);

        HANDLE opened = NULL;
        status = memory_archive_open(path, &opened, GENERIC_WRITE, FILE_OVERWRITE_IF,
            FILE_NON_DIRECTORY_FILE);
        if (!NT_SUCCESS(status)) wow64_amd64_failure("runtime_failure operation=NtCreateFile(AMD64 archive) status=0x%x", (unsigned)status);
        file = opened;
        chunk = wow64_amd64_alloc(ARCHIVE_WRITE_CHUNK);
        for (uint64_t offset = 0; offset < size;) {
            ULONG request = (ULONG)(size - offset > ARCHIVE_WRITE_CHUNK ? ARCHIVE_WRITE_CHUNK : size - offset);
            const uint8_t *source = (const uint8_t *)buffer + offset;
            memcpy(chunk, source, request);
            IO_STATUS_BLOCK io = {0};
            status = wow64_amd64_nt_write_file(file, NULL, NULL, NULL, &io, chunk, request, NULL, NULL);
            if (!NT_SUCCESS(status) || io.Information != request)
                wow64_amd64_failure("runtime_failure operation=NtWriteFile(AMD64 archive) status=0x%x source=0x%llx request=%u written=%llu",
                    (unsigned)status, (unsigned long long)(uintptr_t)source,
                    (unsigned)request, (unsigned long long)io.Information);
            offset += request;
        }
        memory_archive_close(file);
        file = NULL;
        char *utf8 = wow64_amd64_api_format_wide(path, (uint64_t)path_length);
        wow64_amd64_trace("跨进程写入归档：%s", utf8);
        wow64_amd64_free(utf8);
    } __finally {
        if (file) memory_archive_close(file);
        if (chunk) wow64_amd64_free(chunk);
        if (path) wow64_amd64_free(path);
        wow64_amd64_free(name_buffer);
    }
}

/**
 * @brief 调用原 AMD64 分配入口，成功时登记当前进程实际分配范围。
 * @details `hook_ntdll_nt_allocate_virtual_memory_instruction` 将 AMD64 syscall 实参转入本处理体，
 * 并将其状态交给系统调用续行。`hook_ntdll_nt_allocate_virtual_memory_original` 为零参数取址函数，
 * 返回本次调用借用的普通 NtAllocateVirtualMemory 入口。
 * @param process 分配的目标进程句柄。
 * @param address 请求起址与系统返回范围基址。
 * @param zero_bits 系统选择起址的高位限制。
 * @param size 请求及系统返回的字节数。
 * @param type 系统分配方式。
 * @param protect 初始页面保护。
 * @return 原系统分配状态。
 */
static NTSTATUS NTAPI hook_ntdll_nt_allocate_virtual_memory(HANDLE process, PVOID *address,
    ULONG_PTR zero_bits, PSIZE_T size, ULONG type, ULONG protect)
{
    NTSTATUS result = hook_ntdll_nt_allocate_virtual_memory_original()(process, address, zero_bits, size, type, protect);
    if (NT_SUCCESS(result) && memory_is_current_process(process))
        memory_allocation_commit((uintptr_t)*address, *size, type, protect);
    return result;
}

/**
 * @brief 保留 AMD64 扩展分配参数并在本进程分配成功后登记。
 * @details `hook_ntdll_nt_allocate_virtual_memory_ex_instruction` 将 AMD64 syscall 实参转入本处理体，
 * 并将其状态交给系统调用续行。`hook_ntdll_nt_allocate_virtual_memory_ex_original` 为零参数取址函数，
 * 返回本次调用借用的普通 NtAllocateVirtualMemoryEx 入口。
 * @param process 目标进程句柄。
 * @param address 输入请求地址并接收实际基址。
 * @param size 输入请求长度并接收实际字节数。
 * @param type 系统分配方式。
 * @param protect 初始页面保护。
 * @param parameters 交系统消费的扩展参数数组。
 * @param count 扩展参数项数。
 * @return 原系统分配状态。
 */
static NTSTATUS NTAPI hook_ntdll_nt_allocate_virtual_memory_ex(HANDLE process, PVOID *address,
    PSIZE_T size, ULONG type, ULONG protect, MEM_EXTENDED_PARAMETER *parameters, ULONG count)
{
    NTSTATUS result = hook_ntdll_nt_allocate_virtual_memory_ex_original()(process, address, size, type, protect, parameters, count);
    if (NT_SUCCESS(result) && memory_is_current_process(process))
        memory_allocation_commit((uintptr_t)*address, *size, type, protect);
    return result;
}

/**
 * @brief 使用原 AMD64 改权成功后的真实范围更新本进程执行归属和原保护输出。
 * @details `hook_ntdll_nt_protect_virtual_memory_instruction` 将 AMD64 syscall 实参转入本处理体，
 * 并将其状态交给系统调用续行。`hook_ntdll_nt_protect_virtual_memory_original` 为零参数取址函数，
 * 返回本次调用借用的普通 NtProtectVirtualMemory 入口。
 * @param process 目标进程句柄。
 * @param address 改权起址，系统可写回对齐基址。
 * @param size 改权字节数，系统可写回对齐长度。
 * @param protect 请求的新保护。
 * @param previous 接收改权前的受管视图保护。
 * @return 原系统改权状态。
 */
static NTSTATUS NTAPI hook_ntdll_nt_protect_virtual_memory(HANDLE process, PVOID *address,
    PSIZE_T size, ULONG protect, PULONG previous)
{
    NTSTATUS result = hook_ntdll_nt_protect_virtual_memory_original()(process, address, size, protect, previous);
    if (NT_SUCCESS(result) && memory_is_current_process(process))
        memory_commit_native_protection_result("NtProtectVirtualMemory", (uintptr_t)*address, *size,
            protect, previous);
    return result;
}

/**
 * @brief 在原 AMD64 释放成功后处理本进程实际释放或取消提交范围。
 * @details `hook_ntdll_nt_free_virtual_memory_instruction` 将 AMD64 syscall 实参转入本处理体，
 * 并将其状态交给系统调用续行。`hook_ntdll_nt_free_virtual_memory_original` 为零参数取址函数，
 * 返回本次调用借用的普通 NtFreeVirtualMemory 入口。
 * @param process 目标进程句柄。
 * @param address 释放请求起址及系统输出。
 * @param size 释放请求字节数及系统输出。
 * @param type MEM_RELEASE 或 MEM_DECOMMIT 等系统标志。
 * @return 原系统释放状态。
 */
static NTSTATUS NTAPI hook_ntdll_nt_free_virtual_memory(HANDLE process, PVOID *address,
    PSIZE_T size, ULONG type)
{
    NTSTATUS result = hook_ntdll_nt_free_virtual_memory_original()(process, address, size, type);
    if (NT_SUCCESS(result) && memory_is_current_process(process)) {
        if (type & MEM_RELEASE) wow64_call_x86_memory_release((uintptr_t)*address, *size);
        else wow64_call_x86_cache_invalidate((uintptr_t)*address, *size);
    }
    return result;
}

/**
 * @brief 使用原系统刷新结果更新当前进程的仿真缓存。
 * @details `hook_ntdll_nt_flush_instruction_cache_instruction` 将 AMD64 syscall 实参转入本处理体，
 * 并将其状态交给系统调用续行。`hook_ntdll_nt_flush_instruction_cache_original` 为零参数取址函数，
 * 返回本次调用借用的普通 NtFlushInstructionCache 入口。
 * @param process 系统刷新的目标进程句柄。
 * @param address 指令缓存刷新起址。
 * @param size 刷新范围的字节数。
 * @return 原系统刷新状态。
 */
static NTSTATUS NTAPI hook_ntdll_nt_flush_instruction_cache(HANDLE process, PVOID address,
    SIZE_T size)
{
    NTSTATUS result = hook_ntdll_nt_flush_instruction_cache_original()(process, address, size);
    if (NT_SUCCESS(result) && memory_is_current_process(process))
        memory_flush_request((uintptr_t)address, size);
    return result;
}

/**
 * @brief 原 AMD64 基本页面查询成功后，将本进程实际结果调整为 GUEST 可见的保护。
 * @details `hook_ntdll_nt_query_virtual_memory_instruction` 将 AMD64 syscall 实参转入本处理体，
 * 并将其状态交给系统调用续行。`hook_ntdll_nt_query_virtual_memory_original` 为零参数取址函数，
 * 返回本次调用借用的普通 NtQueryVirtualMemory 入口。
 * @param process 查询的目标进程句柄。
 * @param address 查询的实际地址。
 * @param info_class 系统请求的信息类。
 * @param info 系统结果缓冲，基本信息的保护字段可改写。
 * @param length 结果容量，单位为字节。
 * @param returned 可选的实际输出字节数。
 * @return 原系统查询状态。
 */
static NTSTATUS NTAPI hook_ntdll_nt_query_virtual_memory(HANDLE process, PVOID address,
    MEMORY_INFORMATION_CLASS info_class, PVOID info, SIZE_T length, PSIZE_T returned)
{
    NTSTATUS result = hook_ntdll_nt_query_virtual_memory_original()(process, address, info_class, info, length, returned);
    if (NT_SUCCESS(result) && info_class == MemoryBasicInformation && memory_is_current_process(process))
        memory_query_view(info);
    return result;
}

/**
 * @brief 普通 AMD64 映射成功后登记当前进程的实际视图。
 * @details `hook_ntdll_nt_map_view_of_section_instruction` 将 AMD64 syscall 实参转入本处理体，
 * 并将其状态交给系统调用续行。`hook_ntdll_nt_map_view_of_section_original` 为零参数取址函数，
 * 返回本次调用借用的普通 NtMapViewOfSection 入口。
 * @param section 要映射的节对象句柄。
 * @param process 映射的目标进程句柄。
 * @param address 请求起址及系统写回的基址。
 * @param zero_bits 系统选择地址时使用的高位限制。
 * @param commit_size 系统要求提交的字节数。
 * @param offset 视图在节中的起始字节偏移。
 * @param view_size 请求及系统返回的视图字节数。
 * @param inherit 子进程中的映射继承方式。
 * @param type 系统映射分配标志。
 * @param protect 视图初始页面保护。
 * @return 原系统映射状态。
 */
static NTSTATUS NTAPI hook_ntdll_nt_map_view_of_section(HANDLE section, HANDLE process, PVOID *address,
    ULONG_PTR zero_bits, SIZE_T commit_size, PLARGE_INTEGER offset, PSIZE_T view_size,
    ULONG inherit, ULONG type, ULONG protect)
{
    NTSTATUS result = hook_ntdll_nt_map_view_of_section_original()(section, process, address, zero_bits, commit_size, offset,
        view_size, inherit, type, protect);
    if (NT_SUCCESS(result) && memory_is_current_process(process))
        memory_commit_native_mapping((uintptr_t)*address, *view_size);
    return result;
}

/**
 * @brief 扩展 AMD64 映射成功后登记当前进程的实际视图。
 * @details `hook_ntdll_nt_map_view_of_section_ex_instruction` 将 AMD64 syscall 实参转入本处理体，
 * 并将其状态交给系统调用续行。`hook_ntdll_nt_map_view_of_section_ex_original` 为零参数取址函数，
 * 返回本次调用借用的普通 NtMapViewOfSectionEx 入口。
 * @param section 要映射的节对象句柄。
 * @param process 映射的目标进程句柄。
 * @param address 请求起址及系统写回的基址。
 * @param offset 视图在节中的字节偏移。
 * @param view_size 请求及系统返回的视图字节数。
 * @param type 系统映射分配标志。
 * @param protect 视图初始页面保护。
 * @param parameters 传给系统的扩展参数数组。
 * @param count 扩展参数项数。
 * @return 原系统映射状态。
 */
static NTSTATUS NTAPI hook_ntdll_nt_map_view_of_section_ex(HANDLE section, HANDLE process,
    PVOID *address, PLARGE_INTEGER offset, PSIZE_T view_size, ULONG type, ULONG protect,
    MEM_EXTENDED_PARAMETER *parameters, ULONG count)
{
    NTSTATUS result = hook_ntdll_nt_map_view_of_section_ex_original()(section, process, address, offset, view_size, type, protect,
        parameters, count);
    if (NT_SUCCESS(result) && memory_is_current_process(process))
        memory_commit_native_mapping((uintptr_t)*address, *view_size);
    return result;
}

/**
 * @brief 取得本进程原视图范围并在原 AMD64 取消映射成功后撤销登记。
 * @details `hook_ntdll_nt_unmap_view_of_section_instruction` 将 AMD64 syscall 实参转入本处理体，
 * 并将其状态交给系统调用续行。`hook_ntdll_nt_unmap_view_of_section_original` 为零参数取址函数，
 * 返回本次调用借用的普通 NtUnmapViewOfSection 入口。
 * @param process 取消映射的目标进程句柄。
 * @param address 待取消映射的视图内地址。
 * @return 原系统取消映射状态。
 */
static NTSTATUS NTAPI hook_ntdll_nt_unmap_view_of_section(HANDLE process, PVOID address)
{
    gaddr_t base = 0;
    uint64_t size = 0;
    bool self = memory_is_current_process(process);
    NTSTATUS range_status = self ? memory_allocation_range((uintptr_t)address, &base, &size) : 0;
    NTSTATUS result = hook_ntdll_nt_unmap_view_of_section_original()(process, address);
    if (NT_SUCCESS(result) && self) memory_unmap_commit(base, size, range_status);
    return result;
}

/**
 * @brief 转交扩展标志，并在本进程取消映射成功后撤销原视图登记。
 * @details `hook_ntdll_nt_unmap_view_of_section_ex_instruction` 将 AMD64 syscall 实参转入本处理体，
 * 并将其状态交给系统调用续行。`hook_ntdll_nt_unmap_view_of_section_ex_original` 为零参数取址函数，
 * 返回本次调用借用的普通 NtUnmapViewOfSectionEx 入口。
 * @param process 取消映射的目标进程句柄。
 * @param address 待取消映射的视图内地址。
 * @param flags 传给系统的扩展取消映射标志。
 * @return 原系统取消映射状态。
 */
static NTSTATUS NTAPI hook_ntdll_nt_unmap_view_of_section_ex(HANDLE process, PVOID address, ULONG flags)
{
    gaddr_t base = 0;
    uint64_t size = 0;
    bool self = memory_is_current_process(process);
    NTSTATUS range_status = self ? memory_allocation_range((uintptr_t)address, &base, &size) : 0;
    NTSTATUS result = hook_ntdll_nt_unmap_view_of_section_ex_original()(process, address, flags);
    if (NT_SUCCESS(result) && self) memory_unmap_commit(base, size, range_status);
    return result;
}

/**
 * @brief 保留原 AMD64 写入结果，并按目标进程发布本地失效或归档跨进程写入。
 * @details `hook_ntdll_nt_write_virtual_memory_instruction` 将 AMD64 syscall 实参转入本处理体，
 * 并将其状态交给系统调用续行。`hook_ntdll_nt_write_virtual_memory_original` 为零参数取址函数，
 * 返回本次调用借用的普通 NtWriteVirtualMemory 入口。
 * @param process 写入目标进程句柄。
 * @param address 目标写入起址。
 * @param buffer 待写字节的源缓冲。
 * @param size 写入请求的字节数。
 * @param written 由系统填写的实际写入字节数。
 * @return 原系统写入状态。
 */
static NTSTATUS NTAPI hook_ntdll_nt_write_virtual_memory(HANDLE process, PVOID address, PVOID buffer,
    SIZE_T size, PSIZE_T written)
{
    NTSTATUS result = hook_ntdll_nt_write_virtual_memory_original()(process, address, buffer, size, written);
    if (memory_is_current_process(process))
        wow64_call_x86_cache_invalidate((uintptr_t)address, size);
    else if (size > 0x100)
        memory_archive_write(process, (uintptr_t)address, buffer, size, NT_SUCCESS(result));
    return result;
}
