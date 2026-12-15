/* api：导出解析、内置导出绑定、直接匹配与 DLL 通知。契约见 docs/api.md。 */
#include "api_int.h"

static api_export_t api_exports[API_EXPORT_COUNT];
/* Unicorn 公开头的 platform.h 定义未使用的 static 函数；只对第三方头屏蔽该告警（同 runtime_int.h）。 */
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunused-function"
#include "backend/runtime/runtime.h"
#pragma clang diagnostic pop
#include "backend/memory/memory.h"
#include "call.h"
#include "backend/handlers/thread.h"
#include "backend/handlers/process.h"
#include "backend/handlers/h_time.h"
#include "backend/handlers/registry.h"
#include "backend/handlers/device.h"
#include "backend/handlers/volume.h"
#include "backend/handlers/system.h"
#include "backend/handlers/display.h"
#include "backend/handlers/d3d11.h"
#include "backend/handlers/hardware/wbem.h"
#include "backend/handlers/hardware/dxgi.h"

/* ---------------------------------------------------------------- 导出解析 */

static void export_read(void *destination, gaddr_t source, size_t size)
{
    common_copy_fault_t fault = {0};
    if (!common_copy_guest((uintptr_t)destination, source, size, &fault))
        common_failure_fatal(&(common_failure_t){.operation = "pe_export_read", .status = (uint32_t)fault.status,
            .present = COMMON_FAILURE_ADDRESS | COMMON_FAILURE_SIZE,
            .address = fault.address, .size = size});
}

static int export_compare(gaddr_t address, const char *name, pe_export_read_t read)
{
    for (size_t i = 0;; i++) {
        unsigned char value = 0;
        read(&value, address + i, 1);
        unsigned char expected = (unsigned char)name[i];
        if (value != expected)
            return (int)value - (int)expected;
        if (value == 0)
            return 0;
    }
}

bool pe_export_lookup_with_reader(gaddr_t base, const char *name, gaddr_t *out, pe_export_read_t read)
{
    LONG nt_offset = 0;
    WORD magic = 0;
    read(&nt_offset, base + offsetof(IMAGE_DOS_HEADER, e_lfanew), sizeof(nt_offset));
    read(&magic, base + (DWORD)nt_offset + offsetof(IMAGE_NT_HEADERS32, OptionalHeader), sizeof(magic));
    size_t directory_offset = magic == IMAGE_NT_OPTIONAL_HDR64_MAGIC
        ? offsetof(IMAGE_NT_HEADERS64, OptionalHeader.DataDirectory)
        : offsetof(IMAGE_NT_HEADERS32, OptionalHeader.DataDirectory);
    IMAGE_DATA_DIRECTORY dir = {0};
    IMAGE_EXPORT_DIRECTORY exports = {0};
    read(&dir, base + (DWORD)nt_offset + directory_offset, sizeof(dir));
    read(&exports, base + dir.VirtualAddress, sizeof(exports));
    size_t low = 0, high = exports.NumberOfNames;
    while (low < high) {
        size_t mid = low + (high - low) / 2;
        DWORD name_rva = 0;
        read(&name_rva, base + exports.AddressOfNames + mid * sizeof(DWORD), sizeof(name_rva));
        int order = export_compare(base + name_rva, name, read);
        if (order < 0) {
            low = mid + 1;
        } else if (order > 0) {
            high = mid;
        } else {
            WORD ordinal = 0;
            DWORD rva = 0;
            read(&ordinal, base + exports.AddressOfNameOrdinals + mid * sizeof(WORD), sizeof(ordinal));
            read(&rva, base + exports.AddressOfFunctions + ordinal * sizeof(DWORD), sizeof(rva));
            if (rva == 0 || (rva >= dir.VirtualAddress && rva - dir.VirtualAddress < dir.Size))
                return false; /* 空槽没有入口，forwarder 不跟随。 */
            *out = (gaddr_t)(base + rva);
            return true;
        }
    }
    return false;
}

bool pe_export_lookup(gaddr_t base, const char *name, gaddr_t *out)
{
    return pe_export_lookup_with_reader(base, name, out, export_read);
}

/* 本次借用原 Factory 绑定组；专项模块不读取 api 的内部导出索引。 */


/* ---------------------------------------------------------------- 内置导出绑定（docs/api.md#内置登记） */

/* 薄包装：保持目标真实原型，以所属绑定调用共享实现。 */
static LPVOID WINAPI hook_kernel32_virtual_alloc(LPVOID address, SIZE_T size, DWORD type, DWORD protect)
{
    return memory_virtual_alloc(&api_exports[API_KERNEL32_VIRTUAL_ALLOC].binding, address, size, type, protect);
}

static LPVOID WINAPI hook_kernel32_virtual_alloc_ex(HANDLE process, LPVOID address, SIZE_T size, DWORD type, DWORD protect)
{
    return memory_virtual_alloc_ex(&api_exports[API_KERNEL32_VIRTUAL_ALLOC_EX].binding, process, address, size, type, protect);
}

static LPVOID WINAPI hook_kernel32_virtual_alloc_ex_numa(HANDLE process, LPVOID address, SIZE_T size, DWORD type, DWORD protect, DWORD node)
{
    return memory_virtual_alloc_ex_numa(&api_exports[API_KERNEL32_VIRTUAL_ALLOC_EX_NUMA].binding, process, address, size, type, protect, node);
}

static BOOL WINAPI hook_kernel32_virtual_protect(LPVOID address, SIZE_T size, DWORD protect, PDWORD previous)
{
    return memory_virtual_protect(&api_exports[API_KERNEL32_VIRTUAL_PROTECT].binding, address, size, protect, previous);
}

static BOOL WINAPI hook_kernel32_virtual_protect_ex(HANDLE process, LPVOID address, SIZE_T size, DWORD protect, PDWORD previous)
{
    return memory_virtual_protect_ex(&api_exports[API_KERNEL32_VIRTUAL_PROTECT_EX].binding, process, address, size, protect, previous);
}

static BOOL WINAPI hook_kernel32_virtual_free(LPVOID address, SIZE_T size, DWORD type)
{
    return memory_virtual_free(&api_exports[API_KERNEL32_VIRTUAL_FREE].binding, address, size, type);
}

static BOOL WINAPI hook_kernel32_virtual_free_ex(HANDLE process, LPVOID address, SIZE_T size, DWORD type)
{
    return memory_virtual_free_ex(&api_exports[API_KERNEL32_VIRTUAL_FREE_EX].binding, process, address, size, type);
}

static SIZE_T WINAPI hook_kernel32_virtual_query(LPCVOID address, PMEMORY_BASIC_INFORMATION info, SIZE_T length)
{
    return memory_virtual_query(&api_exports[API_KERNEL32_VIRTUAL_QUERY].binding, address, info, length);
}

static SIZE_T WINAPI hook_kernel32_virtual_query_ex(HANDLE process, LPCVOID address, PMEMORY_BASIC_INFORMATION info, SIZE_T length)
{
    return memory_virtual_query_ex(&api_exports[API_KERNEL32_VIRTUAL_QUERY_EX].binding, process, address, info, length);
}

static LPVOID WINAPI hook_kernelbase_virtual_alloc(LPVOID address, SIZE_T size, DWORD type, DWORD protect)
{
    return memory_virtual_alloc(&api_exports[API_KERNELBASE_VIRTUAL_ALLOC].binding, address, size, type, protect);
}

static LPVOID WINAPI hook_kernelbase_virtual_alloc_ex(HANDLE process, LPVOID address, SIZE_T size, DWORD type, DWORD protect)
{
    return memory_virtual_alloc_ex(&api_exports[API_KERNELBASE_VIRTUAL_ALLOC_EX].binding, process, address, size, type, protect);
}

static LPVOID WINAPI hook_kernelbase_virtual_alloc_ex_numa(HANDLE process, LPVOID address, SIZE_T size, DWORD type, DWORD protect, DWORD node)
{
    return memory_virtual_alloc_ex_numa(&api_exports[API_KERNELBASE_VIRTUAL_ALLOC_EX_NUMA].binding, process, address, size, type, protect, node);
}

static BOOL WINAPI hook_kernelbase_virtual_protect(LPVOID address, SIZE_T size, DWORD protect, PDWORD previous)
{
    return memory_virtual_protect(&api_exports[API_KERNELBASE_VIRTUAL_PROTECT].binding, address, size, protect, previous);
}

static BOOL WINAPI hook_kernelbase_virtual_protect_ex(HANDLE process, LPVOID address, SIZE_T size, DWORD protect, PDWORD previous)
{
    return memory_virtual_protect_ex(&api_exports[API_KERNELBASE_VIRTUAL_PROTECT_EX].binding, process, address, size, protect, previous);
}

static BOOL WINAPI hook_kernelbase_virtual_free(LPVOID address, SIZE_T size, DWORD type)
{
    return memory_virtual_free(&api_exports[API_KERNELBASE_VIRTUAL_FREE].binding, address, size, type);
}

static BOOL WINAPI hook_kernelbase_virtual_free_ex(HANDLE process, LPVOID address, SIZE_T size, DWORD type)
{
    return memory_virtual_free_ex(&api_exports[API_KERNELBASE_VIRTUAL_FREE_EX].binding, process, address, size, type);
}

static SIZE_T WINAPI hook_kernelbase_virtual_query(LPCVOID address, PMEMORY_BASIC_INFORMATION info, SIZE_T length)
{
    return memory_virtual_query(&api_exports[API_KERNELBASE_VIRTUAL_QUERY].binding, address, info, length);
}

static SIZE_T WINAPI hook_kernelbase_virtual_query_ex(HANDLE process, LPCVOID address, PMEMORY_BASIC_INFORMATION info, SIZE_T length)
{
    return memory_virtual_query_ex(&api_exports[API_KERNELBASE_VIRTUAL_QUERY_EX].binding, process, address, info, length);
}

static PVOID WINAPI hook_kernelbase_virtual_alloc2(HANDLE process, PVOID address, SIZE_T size, ULONG type, ULONG protect, MEM_EXTENDED_PARAMETER *parameters, ULONG count)
{
    return memory_virtual_alloc2(&api_exports[API_KERNELBASE_VIRTUAL_ALLOC2].binding, process, address, size, type, protect, parameters, count);
}

static PVOID WINAPI hook_kernelbase_virtual_alloc_from_app(PVOID address, SIZE_T size, ULONG type, ULONG protect)
{
    return memory_virtual_alloc_from_app(&api_exports[API_KERNELBASE_VIRTUAL_ALLOC_FROM_APP].binding, address, size, type, protect);
}

static PVOID WINAPI hook_kernelbase_virtual_alloc2_from_app(HANDLE process, PVOID address, SIZE_T size, ULONG type, ULONG protect, MEM_EXTENDED_PARAMETER *parameters, ULONG count)
{
    return memory_virtual_alloc2(&api_exports[API_KERNELBASE_VIRTUAL_ALLOC2_FROM_APP].binding, process, address, size, type, protect, parameters, count);
}

static BOOL WINAPI hook_kernelbase_virtual_protect_from_app(PVOID address, SIZE_T size, ULONG protect, PULONG previous)
{
    return memory_virtual_protect_from_app(&api_exports[API_KERNELBASE_VIRTUAL_PROTECT_FROM_APP].binding, address, size, protect, previous);
}

static NTSTATUS NTAPI hook_ntdll_nt_allocate_virtual_memory(HANDLE process, PVOID *address, ULONG_PTR zero_bits, PSIZE_T size, ULONG type, ULONG protect)
{
    return memory_nt_allocate_virtual_memory(&api_exports[API_NTDLL_NT_ALLOCATE_VIRTUAL_MEMORY].binding, process, address, zero_bits, size, type, protect);
}

static NTSTATUS NTAPI hook_ntdll_nt_allocate_virtual_memory_ex(HANDLE process, PVOID *address, PSIZE_T size, ULONG type, ULONG protect, MEM_EXTENDED_PARAMETER *parameters, ULONG count)
{
    return memory_nt_allocate_virtual_memory_ex(&api_exports[API_NTDLL_NT_ALLOCATE_VIRTUAL_MEMORY_EX].binding, process, address, size, type, protect, parameters, count);
}

static NTSTATUS NTAPI hook_ntdll_nt_protect_virtual_memory(HANDLE process, PVOID *address, PSIZE_T size, ULONG protect, PULONG previous)
{
    return memory_nt_protect_virtual_memory(&api_exports[API_NTDLL_NT_PROTECT_VIRTUAL_MEMORY].binding, process, address, size, protect, previous);
}

static NTSTATUS NTAPI hook_ntdll_nt_free_virtual_memory(HANDLE process, PVOID *address, PSIZE_T size, ULONG type)
{
    return memory_nt_free_virtual_memory(&api_exports[API_NTDLL_NT_FREE_VIRTUAL_MEMORY].binding, process, address, size, type);
}

static NTSTATUS NTAPI hook_ntdll_nt_query_virtual_memory(HANDLE process, PVOID address, MEMORY_INFORMATION_CLASS info_class, PVOID info, SIZE_T length, PSIZE_T returned)
{
    return memory_nt_query_virtual_memory(&api_exports[API_NTDLL_NT_QUERY_VIRTUAL_MEMORY].binding, process, address, info_class, info, length, returned);
}

static LPVOID WINAPI hook_kernel32_map_view_of_file(HANDLE mapping, DWORD access, DWORD offset_high, DWORD offset_low, SIZE_T size)
{
    return memory_map_view_of_file(&api_exports[API_KERNEL32_MAP_VIEW_OF_FILE].binding, mapping, access, offset_high, offset_low, size);
}

static LPVOID WINAPI hook_kernel32_map_view_of_file_ex(HANDLE mapping, DWORD access, DWORD offset_high, DWORD offset_low, SIZE_T size, LPVOID address)
{
    return memory_map_view_of_file_ex(&api_exports[API_KERNEL32_MAP_VIEW_OF_FILE_EX].binding, mapping, access, offset_high, offset_low, size, address);
}

static LPVOID WINAPI hook_kernel32_map_view_of_file_ex_numa(HANDLE mapping, DWORD access, DWORD offset_high, DWORD offset_low, SIZE_T size, LPVOID address, DWORD node)
{
    return memory_map_view_of_file_ex_numa(&api_exports[API_KERNEL32_MAP_VIEW_OF_FILE_EX_NUMA].binding, mapping, access, offset_high, offset_low, size, address, node);
}

static BOOL WINAPI hook_kernel32_unmap_view_of_file(LPCVOID address)
{
    return memory_unmap_view_of_file(&api_exports[API_KERNEL32_UNMAP_VIEW_OF_FILE].binding, address);
}


static LPVOID WINAPI hook_kernelbase_map_view_of_file(HANDLE mapping, DWORD access, DWORD offset_high, DWORD offset_low, SIZE_T size)
{
    return memory_map_view_of_file(&api_exports[API_KERNELBASE_MAP_VIEW_OF_FILE].binding, mapping, access, offset_high, offset_low, size);
}

static LPVOID WINAPI hook_kernelbase_map_view_of_file_ex(HANDLE mapping, DWORD access, DWORD offset_high, DWORD offset_low, SIZE_T size, LPVOID address)
{
    return memory_map_view_of_file_ex(&api_exports[API_KERNELBASE_MAP_VIEW_OF_FILE_EX].binding, mapping, access, offset_high, offset_low, size, address);
}

static LPVOID WINAPI hook_kernelbase_map_view_of_file_ex_numa(HANDLE mapping, DWORD access, DWORD offset_high, DWORD offset_low, SIZE_T size, LPVOID address, DWORD node)
{
    return memory_map_view_of_file_ex_numa(&api_exports[API_KERNELBASE_MAP_VIEW_OF_FILE_EX_NUMA].binding, mapping, access, offset_high, offset_low, size, address, node);
}

static BOOL WINAPI hook_kernelbase_unmap_view_of_file(LPCVOID address)
{
    return memory_unmap_view_of_file(&api_exports[API_KERNELBASE_UNMAP_VIEW_OF_FILE].binding, address);
}


static PVOID WINAPI hook_kernelbase_map_view_of_file3(HANDLE mapping, HANDLE process, PVOID address, ULONG64 offset, SIZE_T size, ULONG type, ULONG protect, MEM_EXTENDED_PARAMETER *parameters, ULONG count)
{
    return memory_map_view_of_file3(&api_exports[API_KERNELBASE_MAP_VIEW_OF_FILE3].binding, mapping, process, address, offset, size, type, protect, parameters, count);
}

static PVOID WINAPI hook_kernelbase_map_view_of_file3_from_app(HANDLE mapping, HANDLE process, PVOID address, ULONG64 offset, SIZE_T size, ULONG type, ULONG protect, MEM_EXTENDED_PARAMETER *parameters, ULONG count)
{
    return memory_map_view_of_file3(&api_exports[API_KERNELBASE_MAP_VIEW_OF_FILE3_FROM_APP].binding, mapping, process, address, offset, size, type, protect, parameters, count);
}

static PVOID WINAPI hook_kernelbase_map_view_of_file_from_app(HANDLE mapping, ULONG access, ULONG64 offset, SIZE_T size)
{
    return memory_map_view_of_file_from_app(&api_exports[API_KERNELBASE_MAP_VIEW_OF_FILE_FROM_APP].binding, mapping, access, offset, size);
}

static PVOID WINAPI hook_kernelbase_map_view_of_file_numa2(HANDLE mapping, HANDLE process, ULONG64 offset, PVOID address, SIZE_T size, ULONG type, ULONG protect, ULONG node)
{
    return memory_map_view_of_file_numa2(&api_exports[API_KERNELBASE_MAP_VIEW_OF_FILE_NUMA2].binding, mapping, process, offset, address, size, type, protect, node);
}

static BOOL WINAPI hook_kernelbase_unmap_view_of_file2(HANDLE process, PVOID address, ULONG flags)
{
    return memory_unmap_view_of_file2(&api_exports[API_KERNELBASE_UNMAP_VIEW_OF_FILE2].binding, process, address, flags);
}

static BOOL WINAPI hook_kernelbase_unmap_view_of_file_ex(PVOID address, ULONG flags)
{
    return memory_unmap_view_of_file_ex(&api_exports[API_KERNELBASE_UNMAP_VIEW_OF_FILE_EX].binding, address, flags);
}

static NTSTATUS NTAPI hook_ntdll_nt_map_view_of_section(HANDLE section, HANDLE process, PVOID *address, ULONG_PTR zero_bits, SIZE_T commit_size, PLARGE_INTEGER offset, PSIZE_T view_size, ULONG inherit, ULONG type, ULONG protect)
{
    return memory_nt_map_view_of_section(&api_exports[API_NTDLL_NT_MAP_VIEW_OF_SECTION].binding, section, process, address, zero_bits, commit_size, offset, view_size, inherit, type, protect);
}

static NTSTATUS NTAPI hook_ntdll_nt_map_view_of_section_ex(HANDLE section, HANDLE process, PVOID *address, PLARGE_INTEGER offset, PSIZE_T view_size, ULONG type, ULONG protect, MEM_EXTENDED_PARAMETER *parameters, ULONG count)
{
    return memory_nt_map_view_of_section_ex(&api_exports[API_NTDLL_NT_MAP_VIEW_OF_SECTION_EX].binding, section, process, address, offset, view_size, type, protect, parameters, count);
}

static NTSTATUS NTAPI hook_ntdll_nt_unmap_view_of_section(HANDLE process, PVOID address)
{
    return memory_nt_unmap_view_of_section(&api_exports[API_NTDLL_NT_UNMAP_VIEW_OF_SECTION].binding, process, address);
}

static NTSTATUS NTAPI hook_ntdll_nt_unmap_view_of_section_ex(HANDLE process, PVOID address, ULONG flags)
{
    return memory_nt_unmap_view_of_section_ex(&api_exports[API_NTDLL_NT_UNMAP_VIEW_OF_SECTION_EX].binding, process, address, flags);
}


static PVOID NTAPI hook_ntdll_rtl_add_veh(ULONG first, PVECTORED_EXCEPTION_HANDLER handler)
{
    PVOID result = API_ORIGINAL(&api_exports[API_NTDLL_RTL_ADD_VEH].binding,
        PVOID(NTAPI *)(ULONG, PVECTORED_EXCEPTION_HANDLER))(first, handler);
    runtime_veh_rehead();
    return result;
}


/* thread 创建与控制（docs/handlers/thread.md#接口）。 */
static HANDLE WINAPI hook_kernel32_create_thread(LPSECURITY_ATTRIBUTES security, SIZE_T stack_size,
    LPTHREAD_START_ROUTINE start, LPVOID parameter, DWORD flags, LPDWORD id)
{
    return thread_create(&api_exports[API_KERNEL32_CREATE_THREAD].binding, security, stack_size, start, parameter, flags, id);
}

static HANDLE WINAPI hook_kernel32_create_remote_thread(HANDLE process, LPSECURITY_ATTRIBUTES security,
    SIZE_T stack_size, LPTHREAD_START_ROUTINE start, LPVOID parameter, DWORD flags, LPDWORD id)
{
    return thread_create_remote(&api_exports[API_KERNEL32_CREATE_REMOTE_THREAD].binding,
        process, security, stack_size, start, parameter, flags, id);
}

static HANDLE WINAPI hook_kernel32_create_remote_thread_ex(HANDLE process, LPSECURITY_ATTRIBUTES security,
    SIZE_T stack_size, LPTHREAD_START_ROUTINE start, LPVOID parameter, DWORD flags,
    LPPROC_THREAD_ATTRIBUTE_LIST attributes, LPDWORD id)
{
    return thread_create_remote_ex(&api_exports[API_KERNEL32_CREATE_REMOTE_THREAD_EX].binding,
        process, security, stack_size, start, parameter, flags, attributes, id);
}

static HANDLE WINAPI hook_kernelbase_create_thread(LPSECURITY_ATTRIBUTES security, SIZE_T stack_size,
    LPTHREAD_START_ROUTINE start, LPVOID parameter, DWORD flags, LPDWORD id)
{
    return thread_create(&api_exports[API_KERNELBASE_CREATE_THREAD].binding, security, stack_size, start, parameter, flags, id);
}

static HANDLE WINAPI hook_kernelbase_create_remote_thread(HANDLE process, LPSECURITY_ATTRIBUTES security,
    SIZE_T stack_size, LPTHREAD_START_ROUTINE start, LPVOID parameter, DWORD flags, LPDWORD id)
{
    return thread_create_remote(&api_exports[API_KERNELBASE_CREATE_REMOTE_THREAD].binding,
        process, security, stack_size, start, parameter, flags, id);
}

static HANDLE WINAPI hook_kernelbase_create_remote_thread_ex(HANDLE process, LPSECURITY_ATTRIBUTES security,
    SIZE_T stack_size, LPTHREAD_START_ROUTINE start, LPVOID parameter, DWORD flags,
    LPPROC_THREAD_ATTRIBUTE_LIST attributes, LPDWORD id)
{
    return thread_create_remote_ex(&api_exports[API_KERNELBASE_CREATE_REMOTE_THREAD_EX].binding,
        process, security, stack_size, start, parameter, flags, attributes, id);
}

static NTSTATUS NTAPI hook_ntdll_nt_create_thread_ex(PHANDLE handle, ACCESS_MASK access,
    POBJECT_ATTRIBUTES object_attributes, HANDLE process, thread_start_t start, PVOID parameter,
    ULONG flags, SIZE_T zero_bits, SIZE_T commit, SIZE_T reserve, struct _PS_ATTRIBUTE_LIST *attributes)
{
    return thread_nt_create_ex(&api_exports[API_NTDLL_NT_CREATE_THREAD_EX].binding,
        handle, access, object_attributes, process, start, parameter, flags, zero_bits, commit, reserve, attributes);
}

static uintptr_t __cdecl hook_ucrtbase_beginthreadex(void *security, unsigned stack_size,
    unsigned (__stdcall *start)(void *), void *parameter, unsigned flags, unsigned *id)
{
    return thread_begin_ex(&api_exports[API_UCRTBASE_BEGINTHREADEX].binding,
        security, stack_size, start, parameter, flags, id);
}

static uintptr_t __cdecl hook_msvcrt_beginthreadex(void *security, unsigned stack_size,
    unsigned (__stdcall *start)(void *), void *parameter, unsigned flags, unsigned *id)
{
    return thread_begin_ex(&api_exports[API_MSVCRT_BEGINTHREADEX].binding,
        security, stack_size, start, parameter, flags, id);
}

static DWORD WINAPI hook_kernel32_suspend_thread(HANDLE thread)
{
    return API_ORIGINAL(&api_exports[API_KERNEL32_SUSPEND_THREAD].binding, DWORD(WINAPI *)(HANDLE))(thread);
}

static DWORD WINAPI hook_kernel32_resume_thread(HANDLE thread)
{
    return API_ORIGINAL(&api_exports[API_KERNEL32_RESUME_THREAD].binding, DWORD(WINAPI *)(HANDLE))(thread);
}

static BOOL WINAPI hook_kernel32_get_thread_context(HANDLE thread, LPCONTEXT context)
{
    return thread_get_thread_context(&api_exports[API_KERNEL32_GET_THREAD_CONTEXT].binding, thread, context);
}

static BOOL WINAPI hook_kernel32_set_thread_context(HANDLE thread, const CONTEXT *context)
{
    return thread_set_thread_context(&api_exports[API_KERNEL32_SET_THREAD_CONTEXT].binding, thread, context);
}

static DWORD WINAPI hook_kernelbase_suspend_thread(HANDLE thread)
{
    return API_ORIGINAL(&api_exports[API_KERNELBASE_SUSPEND_THREAD].binding, DWORD(WINAPI *)(HANDLE))(thread);
}

static DWORD WINAPI hook_kernelbase_resume_thread(HANDLE thread)
{
    return API_ORIGINAL(&api_exports[API_KERNELBASE_RESUME_THREAD].binding, DWORD(WINAPI *)(HANDLE))(thread);
}

static BOOL WINAPI hook_kernelbase_get_thread_context(HANDLE thread, LPCONTEXT context)
{
    return thread_get_thread_context(&api_exports[API_KERNELBASE_GET_THREAD_CONTEXT].binding, thread, context);
}

static BOOL WINAPI hook_kernelbase_set_thread_context(HANDLE thread, const CONTEXT *context)
{
    return thread_set_thread_context(&api_exports[API_KERNELBASE_SET_THREAD_CONTEXT].binding, thread, context);
}

static NTSTATUS NTAPI hook_ntdll_nt_suspend_thread(HANDLE thread, PULONG previous_count)
{
    return API_ORIGINAL(&api_exports[API_NTDLL_NT_SUSPEND_THREAD].binding, NTSTATUS(NTAPI *)(HANDLE, PULONG))(thread, previous_count);
}

static NTSTATUS NTAPI hook_ntdll_nt_resume_thread(HANDLE thread, PULONG previous_count)
{
    return API_ORIGINAL(&api_exports[API_NTDLL_NT_RESUME_THREAD].binding, NTSTATUS(NTAPI *)(HANDLE, PULONG))(thread, previous_count);
}

static NTSTATUS NTAPI hook_ntdll_nt_get_context_thread(HANDLE thread, PCONTEXT context)
{
    return thread_nt_get_context_thread(&api_exports[API_NTDLL_NT_GET_CONTEXT_THREAD].binding, thread, context);
}

static NTSTATUS NTAPI hook_ntdll_nt_set_context_thread(HANDLE thread, PCONTEXT context)
{
    return thread_nt_set_context_thread(&api_exports[API_NTDLL_NT_SET_CONTEXT_THREAD].binding, thread, context);
}

/* process 主模块身份（docs/handlers/process.md）。 */
static DWORD WINAPI hook_kernel32_get_module_file_name_a(HMODULE module, LPSTR name, DWORD size)
{
    return process_get_module_file_name_a(&api_exports[API_KERNEL32_GET_MODULE_FILE_NAME_A].binding, module, name, size);
}

static DWORD WINAPI hook_kernel32_get_module_file_name_w(HMODULE module, LPWSTR name, DWORD size)
{
    return process_get_module_file_name_w(&api_exports[API_KERNEL32_GET_MODULE_FILE_NAME_W].binding, module, name, size);
}

static DWORD WINAPI hook_kernel32_k32_get_module_file_name_ex_a(HANDLE process, HMODULE module, LPSTR name, DWORD size)
{
    return process_get_module_file_name_ex_a(&api_exports[API_KERNEL32_K32_GET_MODULE_FILE_NAME_EX_A].binding, process, module, name, size);
}

static DWORD WINAPI hook_kernel32_k32_get_module_file_name_ex_w(HANDLE process, HMODULE module, LPWSTR name, DWORD size)
{
    return process_get_module_file_name_ex_w(&api_exports[API_KERNEL32_K32_GET_MODULE_FILE_NAME_EX_W].binding, process, module, name, size);
}

static DWORD WINAPI hook_kernelbase_get_module_file_name_a(HMODULE module, LPSTR name, DWORD size)
{
    return process_get_module_file_name_a(&api_exports[API_KERNELBASE_GET_MODULE_FILE_NAME_A].binding, module, name, size);
}

static DWORD WINAPI hook_kernelbase_get_module_file_name_w(HMODULE module, LPWSTR name, DWORD size)
{
    return process_get_module_file_name_w(&api_exports[API_KERNELBASE_GET_MODULE_FILE_NAME_W].binding, module, name, size);
}

static DWORD WINAPI hook_kernelbase_k32_get_module_file_name_ex_a(HANDLE process, HMODULE module, LPSTR name, DWORD size)
{
    return process_get_module_file_name_ex_a(&api_exports[API_KERNELBASE_K32_GET_MODULE_FILE_NAME_EX_A].binding, process, module, name, size);
}

static DWORD WINAPI hook_kernelbase_k32_get_module_file_name_ex_w(HANDLE process, HMODULE module, LPWSTR name, DWORD size)
{
    return process_get_module_file_name_ex_w(&api_exports[API_KERNELBASE_K32_GET_MODULE_FILE_NAME_EX_W].binding, process, module, name, size);
}

static DWORD WINAPI hook_psapi_get_module_file_name_ex_a(HANDLE process, HMODULE module, LPSTR name, DWORD size)
{
    return process_get_module_file_name_ex_a(&api_exports[API_PSAPI_GET_MODULE_FILE_NAME_EX_A].binding, process, module, name, size);
}

static DWORD WINAPI hook_psapi_get_module_file_name_ex_w(HANDLE process, HMODULE module, LPWSTR name, DWORD size)
{
    return process_get_module_file_name_ex_w(&api_exports[API_PSAPI_GET_MODULE_FILE_NAME_EX_W].binding, process, module, name, size);
}

static VOID WINAPI hook_kernel32_sleep(DWORD milliseconds)
{
    time_sleep(&api_exports[API_KERNEL32_SLEEP].binding, milliseconds);
}

static DWORD WINAPI hook_kernel32_sleep_ex(DWORD milliseconds, BOOL alertable)
{
    return time_sleep_ex(&api_exports[API_KERNEL32_SLEEP_EX].binding, milliseconds, alertable);
}

static DWORD WINAPI hook_kernel32_get_tick_count(void)
{
    return time_get_tick_count(&api_exports[API_KERNEL32_GET_TICK_COUNT].binding);
}

static ULONGLONG WINAPI hook_kernel32_get_tick_count64(void)
{
    return time_get_tick_count64(&api_exports[API_KERNEL32_GET_TICK_COUNT64].binding);
}

static BOOL WINAPI hook_kernel32_query_performance_counter(LARGE_INTEGER *counter)
{
    return time_query_performance_counter(&api_exports[API_KERNEL32_QUERY_PERFORMANCE_COUNTER].binding, counter);
}

static VOID WINAPI hook_kernel32_get_system_time_as_file_time(LPFILETIME file_time)
{
    time_get_system_time_as_file_time(&api_exports[API_KERNEL32_GET_SYSTEM_TIME_AS_FILE_TIME].binding, file_time);
}

static VOID WINAPI hook_kernel32_get_system_time_precise_as_file_time(LPFILETIME file_time)
{
    time_get_system_time_as_file_time(&api_exports[API_KERNEL32_GET_SYSTEM_TIME_PRECISE_AS_FILE_TIME].binding, file_time);
}

static VOID WINAPI hook_kernel32_get_system_time(LPSYSTEMTIME system_time)
{
    time_get_system_time(&api_exports[API_KERNEL32_GET_SYSTEM_TIME].binding, system_time);
}

static VOID WINAPI hook_kernel32_get_local_time(LPSYSTEMTIME system_time)
{
    time_get_local_time(&api_exports[API_KERNEL32_GET_LOCAL_TIME].binding, system_time);
}

static DWORD WINAPI hook_kernel32_time_get_time(void)
{
    return time_get_tick_count(&api_exports[API_KERNEL32_TIME_GET_TIME].binding);
}

static VOID WINAPI hook_kernelbase_sleep(DWORD milliseconds)
{
    time_sleep(&api_exports[API_KERNELBASE_SLEEP].binding, milliseconds);
}

static DWORD WINAPI hook_kernelbase_sleep_ex(DWORD milliseconds, BOOL alertable)
{
    return time_sleep_ex(&api_exports[API_KERNELBASE_SLEEP_EX].binding, milliseconds, alertable);
}

static DWORD WINAPI hook_kernelbase_get_tick_count(void)
{
    return time_get_tick_count(&api_exports[API_KERNELBASE_GET_TICK_COUNT].binding);
}

static ULONGLONG WINAPI hook_kernelbase_get_tick_count64(void)
{
    return time_get_tick_count64(&api_exports[API_KERNELBASE_GET_TICK_COUNT64].binding);
}

static VOID WINAPI hook_kernelbase_get_system_time_as_file_time(LPFILETIME file_time)
{
    time_get_system_time_as_file_time(&api_exports[API_KERNELBASE_GET_SYSTEM_TIME_AS_FILE_TIME].binding, file_time);
}

static VOID WINAPI hook_kernelbase_get_system_time_precise_as_file_time(LPFILETIME file_time)
{
    time_get_system_time_as_file_time(&api_exports[API_KERNELBASE_GET_SYSTEM_TIME_PRECISE_AS_FILE_TIME].binding, file_time);
}

static VOID WINAPI hook_kernelbase_get_system_time(LPSYSTEMTIME system_time)
{
    time_get_system_time(&api_exports[API_KERNELBASE_GET_SYSTEM_TIME].binding, system_time);
}

static VOID WINAPI hook_kernelbase_get_local_time(LPSYSTEMTIME system_time)
{
    time_get_local_time(&api_exports[API_KERNELBASE_GET_LOCAL_TIME].binding, system_time);
}

static __time64_t __cdecl hook_kernelbase__time64(__time64_t *out)
{
    return time_crt_time64(&api_exports[API_KERNELBASE__TIME64].binding, out);
}

#if defined(_WIN64)
static __time64_t __cdecl hook_kernelbase_time(__time64_t *out) /* x64：time 与 _time64 同原型 */
{
    return time_crt_time64(&api_exports[API_KERNELBASE_TIME].binding, out);
}
#else
static __time32_t __cdecl hook_kernelbase_time(__time32_t *out) /* x86：time 与 _time32 同原型 */
{
    return time_crt_time32(&api_exports[API_KERNELBASE_TIME].binding, out);
}
#endif

static NTSTATUS NTAPI hook_ntdll_nt_delay_execution(BOOLEAN alertable, PLARGE_INTEGER interval)
{
    return time_nt_delay_execution(&api_exports[API_NTDLL_NT_DELAY_EXECUTION].binding, alertable, interval);
}

static NTSTATUS NTAPI hook_ntdll_nt_query_system_time(PLARGE_INTEGER system_time)
{
    return time_nt_query_system_time(&api_exports[API_NTDLL_NT_QUERY_SYSTEM_TIME].binding, system_time);
}

static NTSTATUS NTAPI hook_ntdll_nt_query_performance_counter(PLARGE_INTEGER counter, PLARGE_INTEGER frequency)
{
    return time_nt_query_performance_counter(&api_exports[API_NTDLL_NT_QUERY_PERFORMANCE_COUNTER].binding, counter, frequency);
}

static BOOLEAN NTAPI hook_ntdll_rtl_query_performance_counter(PLARGE_INTEGER counter)
{
    return (BOOLEAN)time_query_performance_counter(&api_exports[API_NTDLL_RTL_QUERY_PERFORMANCE_COUNTER].binding, counter);
}

static DWORD WINAPI hook_winmm_time_get_time(void)
{
    return time_get_tick_count(&api_exports[API_WINMM_TIME_GET_TIME].binding);
}

static __time32_t __cdecl hook_ucrtbase__time32(__time32_t *out)
{
    return time_crt_time32(&api_exports[API_UCRTBASE__TIME32].binding, out);
}

static __time64_t __cdecl hook_ucrtbase__time64(__time64_t *out)
{
    return time_crt_time64(&api_exports[API_UCRTBASE__TIME64].binding, out);
}

static clock_t __cdecl hook_ucrtbase_clock(void)
{
    return time_crt_clock(&api_exports[API_UCRTBASE_CLOCK].binding);
}

static __time32_t __cdecl hook_msvcrt__time32(__time32_t *out)
{
    return time_crt_time32(&api_exports[API_MSVCRT__TIME32].binding, out);
}

static __time64_t __cdecl hook_msvcrt__time64(__time64_t *out)
{
    return time_crt_time64(&api_exports[API_MSVCRT__TIME64].binding, out);
}

static clock_t __cdecl hook_msvcrt_clock(void)
{
    return time_crt_clock(&api_exports[API_MSVCRT_CLOCK].binding);
}

#if defined(_WIN64)
static __time64_t __cdecl hook_msvcrt_time(__time64_t *out) /* x64：time 与 _time64 同原型 */
{
    return time_crt_time64(&api_exports[API_MSVCRT_TIME].binding, out);
}
#else
static __time32_t __cdecl hook_msvcrt_time(__time32_t *out) /* x86：time 与 _time32 同原型 */
{
    return time_crt_time32(&api_exports[API_MSVCRT_TIME].binding, out);
}
#endif

/* IsDebuggerPresent 的同原型导出入口：固定画像直接生成，表外查询或实际资源操作交所属共享实现。 */
static BOOL WINAPI hook_kernel32_is_debugger_present(void)
{
    return process_is_debugger_present(&api_exports[API_KERNEL32_IS_DEBUGGER_PRESENT].binding);
}

/* CheckRemoteDebuggerPresent 的同原型导出入口：固定画像直接生成，表外查询或实际资源操作交所属共享实现。 */
static BOOL WINAPI hook_kernel32_check_remote_debugger_present(HANDLE process, PBOOL present)
{
    return process_check_remote_debugger_present(&api_exports[API_KERNEL32_CHECK_REMOTE_DEBUGGER_PRESENT].binding, process, present);
}

/* GetSystemInfo 的同原型导出入口：真实系统信息调用后覆盖处理器数量、级别、修订号及活动掩码；以本导出绑定调用共享实现。 */
static VOID WINAPI hook_kernel32_get_system_info(LPSYSTEM_INFO info)
{
    system_get_system_info(&api_exports[API_KERNEL32_GET_SYSTEM_INFO].binding, info);
}

/* GetNativeSystemInfo 的同原型导出入口：真实系统信息调用后覆盖处理器数量、级别、修订号及活动掩码；以本导出绑定调用共享实现。 */
static VOID WINAPI hook_kernel32_get_native_system_info(LPSYSTEM_INFO info)
{
    system_get_system_info(&api_exports[API_KERNEL32_GET_NATIVE_SYSTEM_INFO].binding, info);
}

/* GlobalMemoryStatusEx 的同原型导出入口：固定画像直接生成，表外查询或实际资源操作交所属共享实现。 */
static BOOL WINAPI hook_kernel32_global_memory_status_ex(LPMEMORYSTATUSEX status)
{
    return system_global_memory_status_ex(&api_exports[API_KERNEL32_GLOBAL_MEMORY_STATUS_EX].binding, status);
}

/* GetPhysicallyInstalledSystemMemory 的同原型导出入口：固定画像直接生成，表外查询或实际资源操作交所属共享实现。 */
static BOOL WINAPI hook_kernel32_get_physically_installed_system_memory(PULONGLONG kilobytes)
{
    return system_get_physically_installed_system_memory(&api_exports[API_KERNEL32_GET_PHYSICALLY_INSTALLED_SYSTEM_MEMORY].binding, kilobytes);
}

/* GetLogicalProcessorInformation 的同原型导出入口：固定画像直接生成，表外查询或实际资源操作交所属共享实现。 */
static BOOL WINAPI hook_kernel32_get_logical_processor_information(PSYSTEM_LOGICAL_PROCESSOR_INFORMATION buffer, PDWORD length)
{
    return system_get_logical_processor_information(&api_exports[API_KERNEL32_GET_LOGICAL_PROCESSOR_INFORMATION].binding, buffer, length);
}

/* GetDiskFreeSpaceExW 的同原型导出入口：固定画像直接生成，表外查询或实际资源操作交所属共享实现。 */
static BOOL WINAPI hook_kernel32_get_disk_free_space_ex_w(LPCWSTR directory, PULARGE_INTEGER available, PULARGE_INTEGER total, PULARGE_INTEGER free)
{
    return volume_get_disk_free_space_ex_w(&api_exports[API_KERNEL32_GET_DISK_FREE_SPACE_EX_W].binding, directory, available, total, free);
}

/* GetDiskFreeSpaceExA 的同原型导出入口：固定画像直接生成，表外查询或实际资源操作交所属共享实现。 */
static BOOL WINAPI hook_kernel32_get_disk_free_space_ex_a(LPCSTR directory, PULARGE_INTEGER available, PULARGE_INTEGER total, PULARGE_INTEGER free)
{
    return volume_get_disk_free_space_ex_a(&api_exports[API_KERNEL32_GET_DISK_FREE_SPACE_EX_A].binding, directory, available, total, free);
}

/* GetDiskFreeSpaceW 的同原型导出入口：固定画像直接生成，表外查询或实际资源操作交所属共享实现。 */
static BOOL WINAPI hook_kernel32_get_disk_free_space_w(LPCWSTR root, LPDWORD sectors_per_cluster, LPDWORD bytes_per_sector, LPDWORD free_clusters, LPDWORD total_clusters)
{
    return volume_get_disk_free_space_w(&api_exports[API_KERNEL32_GET_DISK_FREE_SPACE_W].binding, root, sectors_per_cluster, bytes_per_sector, free_clusters, total_clusters);
}

/* GetDiskFreeSpaceA 的同原型导出入口：固定画像直接生成，表外查询或实际资源操作交所属共享实现。 */
static BOOL WINAPI hook_kernel32_get_disk_free_space_a(LPCSTR root, LPDWORD sectors_per_cluster, LPDWORD bytes_per_sector, LPDWORD free_clusters, LPDWORD total_clusters)
{
    return volume_get_disk_free_space_a(&api_exports[API_KERNEL32_GET_DISK_FREE_SPACE_A].binding, root, sectors_per_cluster, bytes_per_sector, free_clusters, total_clusters);
}

/* IsProcessorFeaturePresent 的同原型导出入口：固定画像直接生成，表外查询或实际资源操作交所属共享实现。 */
static BOOL WINAPI hook_kernel32_is_processor_feature_present(DWORD feature)
{
    return system_is_processor_feature_present(&api_exports[API_KERNEL32_IS_PROCESSOR_FEATURE_PRESENT].binding, feature);
}

/* IsDebuggerPresent 的同原型导出入口：固定画像直接生成，表外查询或实际资源操作交所属共享实现。 */
static BOOL WINAPI hook_kernelbase_is_debugger_present(void)
{
    return process_is_debugger_present(&api_exports[API_KERNELBASE_IS_DEBUGGER_PRESENT].binding);
}

/* CheckRemoteDebuggerPresent 的同原型导出入口：固定画像直接生成，表外查询或实际资源操作交所属共享实现。 */
static BOOL WINAPI hook_kernelbase_check_remote_debugger_present(HANDLE process, PBOOL present)
{
    return process_check_remote_debugger_present(&api_exports[API_KERNELBASE_CHECK_REMOTE_DEBUGGER_PRESENT].binding, process, present);
}

/* GetSystemInfo 的同原型导出入口：真实系统信息调用后覆盖处理器数量、级别、修订号及活动掩码；以本导出绑定调用共享实现。 */
static VOID WINAPI hook_kernelbase_get_system_info(LPSYSTEM_INFO info)
{
    system_get_system_info(&api_exports[API_KERNELBASE_GET_SYSTEM_INFO].binding, info);
}

/* GetNativeSystemInfo 的同原型导出入口：真实系统信息调用后覆盖处理器数量、级别、修订号及活动掩码；以本导出绑定调用共享实现。 */
static VOID WINAPI hook_kernelbase_get_native_system_info(LPSYSTEM_INFO info)
{
    system_get_system_info(&api_exports[API_KERNELBASE_GET_NATIVE_SYSTEM_INFO].binding, info);
}

/* GlobalMemoryStatusEx 的同原型导出入口：固定画像直接生成，表外查询或实际资源操作交所属共享实现。 */
static BOOL WINAPI hook_kernelbase_global_memory_status_ex(LPMEMORYSTATUSEX status)
{
    return system_global_memory_status_ex(&api_exports[API_KERNELBASE_GLOBAL_MEMORY_STATUS_EX].binding, status);
}

/* GetPhysicallyInstalledSystemMemory 的同原型导出入口：固定画像直接生成，表外查询或实际资源操作交所属共享实现。 */
static BOOL WINAPI hook_kernelbase_get_physically_installed_system_memory(PULONGLONG kilobytes)
{
    return system_get_physically_installed_system_memory(&api_exports[API_KERNELBASE_GET_PHYSICALLY_INSTALLED_SYSTEM_MEMORY].binding, kilobytes);
}

/* GetLogicalProcessorInformation 的同原型导出入口：固定画像直接生成，表外查询或实际资源操作交所属共享实现。 */
static BOOL WINAPI hook_kernelbase_get_logical_processor_information(PSYSTEM_LOGICAL_PROCESSOR_INFORMATION buffer, PDWORD length)
{
    return system_get_logical_processor_information(&api_exports[API_KERNELBASE_GET_LOGICAL_PROCESSOR_INFORMATION].binding, buffer, length);
}

/* GetLogicalProcessorInformationEx 的同原型导出入口：固定画像直接生成，表外查询或实际资源操作交所属共享实现。 */
static BOOL WINAPI hook_kernelbase_get_logical_processor_information_ex(LOGICAL_PROCESSOR_RELATIONSHIP relation, PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX buffer, PDWORD length)
{
    return system_get_logical_processor_information_ex(&api_exports[API_KERNELBASE_GET_LOGICAL_PROCESSOR_INFORMATION_EX].binding, relation, buffer, length);
}

/* GetDiskFreeSpaceExW 的同原型导出入口：固定画像直接生成，表外查询或实际资源操作交所属共享实现。 */
static BOOL WINAPI hook_kernelbase_get_disk_free_space_ex_w(LPCWSTR directory, PULARGE_INTEGER available, PULARGE_INTEGER total, PULARGE_INTEGER free)
{
    return volume_get_disk_free_space_ex_w(&api_exports[API_KERNELBASE_GET_DISK_FREE_SPACE_EX_W].binding, directory, available, total, free);
}

/* GetDiskFreeSpaceExA 的同原型导出入口：固定画像直接生成，表外查询或实际资源操作交所属共享实现。 */
static BOOL WINAPI hook_kernelbase_get_disk_free_space_ex_a(LPCSTR directory, PULARGE_INTEGER available, PULARGE_INTEGER total, PULARGE_INTEGER free)
{
    return volume_get_disk_free_space_ex_a(&api_exports[API_KERNELBASE_GET_DISK_FREE_SPACE_EX_A].binding, directory, available, total, free);
}

/* GetDiskFreeSpaceW 的同原型导出入口：固定画像直接生成，表外查询或实际资源操作交所属共享实现。 */
static BOOL WINAPI hook_kernelbase_get_disk_free_space_w(LPCWSTR root, LPDWORD sectors_per_cluster, LPDWORD bytes_per_sector, LPDWORD free_clusters, LPDWORD total_clusters)
{
    return volume_get_disk_free_space_w(&api_exports[API_KERNELBASE_GET_DISK_FREE_SPACE_W].binding, root, sectors_per_cluster, bytes_per_sector, free_clusters, total_clusters);
}

/* GetDiskFreeSpaceA 的同原型导出入口：固定画像直接生成，表外查询或实际资源操作交所属共享实现。 */
static BOOL WINAPI hook_kernelbase_get_disk_free_space_a(LPCSTR root, LPDWORD sectors_per_cluster, LPDWORD bytes_per_sector, LPDWORD free_clusters, LPDWORD total_clusters)
{
    return volume_get_disk_free_space_a(&api_exports[API_KERNELBASE_GET_DISK_FREE_SPACE_A].binding, root, sectors_per_cluster, bytes_per_sector, free_clusters, total_clusters);
}

/* IsProcessorFeaturePresent 的同原型导出入口：固定画像直接生成，表外查询或实际资源操作交所属共享实现。 */
static BOOL WINAPI hook_kernelbase_is_processor_feature_present(DWORD feature)
{
    return system_is_processor_feature_present(&api_exports[API_KERNELBASE_IS_PROCESSOR_FEATURE_PRESENT].binding, feature);
}

/* NtQueryInformationProcess 的同原型导出入口：固定画像直接生成，表外查询或实际资源操作交所属共享实现。 */
static NTSTATUS NTAPI hook_ntdll_nt_query_information_process(HANDLE process, PROCESSINFOCLASS info_class, PVOID info, ULONG length, PULONG returned)
{
    return process_nt_query_information_process(&api_exports[API_NTDLL_NT_QUERY_INFORMATION_PROCESS].binding, process, info_class, info, length, returned);
}

/* NtQuerySystemInformation 的同原型导出入口：固定画像直接生成，表外查询或实际资源操作交所属共享实现。 */
static NTSTATUS NTAPI hook_ntdll_nt_query_system_information(SYSTEM_INFORMATION_CLASS info_class, PVOID info, ULONG length, PULONG returned)
{
    return system_nt_query_system_information(&api_exports[API_NTDLL_NT_QUERY_SYSTEM_INFORMATION].binding, info_class, info, length, returned);
}

/* NtQuerySystemInformationEx 的同原型导出入口：固定画像直接生成，表外查询或实际资源操作交所属共享实现。 */
static NTSTATUS NTAPI hook_ntdll_nt_query_system_information_ex(SYSTEM_INFORMATION_CLASS info_class, PVOID input, ULONG input_length, PVOID info, ULONG length, PULONG returned)
{
    return system_nt_query_system_information_ex(&api_exports[API_NTDLL_NT_QUERY_SYSTEM_INFORMATION_EX].binding, info_class, input, input_length, info, length, returned);
}

/* EnumDisplayDevicesW 的同原型导出入口：固定画像直接生成，表外查询或实际资源操作交所属共享实现。 */
static BOOL WINAPI hook_user32_enum_display_devices_w(LPCWSTR device, DWORD index, PDISPLAY_DEVICEW output, DWORD flags)
{
    return display_enum_display_devices_w(&api_exports[API_USER32_ENUM_DISPLAY_DEVICES_W].binding, device, index, output, flags);
}

/* EnumDisplayDevicesA 的同原型导出入口：固定画像直接生成，表外查询或实际资源操作交所属共享实现。 */
static BOOL WINAPI hook_user32_enum_display_devices_a(LPCSTR device, DWORD index, PDISPLAY_DEVICEA output, DWORD flags)
{
    return display_enum_display_devices_a(&api_exports[API_USER32_ENUM_DISPLAY_DEVICES_A].binding, device, index, output, flags);
}

/* CoCreateInstance 的同原型导出入口：先执行真实 COM 创建；以本导出绑定调用共享实现。 */
static HRESULT WINAPI hook_combase_co_create_instance(REFCLSID clsid, LPUNKNOWN outer, DWORD context, REFIID iid, LPVOID *out)
{
    HRESULT result = API_ORIGINAL(&api_exports[API_COMBASE_CO_CREATE_INSTANCE].binding, HRESULT(WINAPI *)(REFCLSID, LPUNKNOWN, DWORD, REFIID, LPVOID *))(clsid, outer, context, iid, out);
    if (SUCCEEDED(result) && IsEqualCLSID(clsid, &CLSID_WbemLocator))
        wbem_bind_created(iid, (IUnknown *)*out);
    return result;
}

/* CoCreateInstanceEx 的同原型导出入口：先执行真实批量接口 COM 创建；以本导出绑定调用共享实现。 */
static HRESULT WINAPI hook_combase_co_create_instance_ex(REFCLSID clsid, LPUNKNOWN outer, DWORD context, COSERVERINFO *server, DWORD count, MULTI_QI *results)
{
    HRESULT result = API_ORIGINAL(&api_exports[API_COMBASE_CO_CREATE_INSTANCE_EX].binding, HRESULT(WINAPI *)(REFCLSID, LPUNKNOWN, DWORD, COSERVERINFO *, DWORD, MULTI_QI *))(clsid, outer, context, server, count, results);
    if (SUCCEEDED(result) && IsEqualCLSID(clsid, &CLSID_WbemLocator)) {
        for (DWORD i = 0; i < count; i++)
            if (SUCCEEDED(results[i].hr))
                wbem_bind_created(results[i].pIID, results[i].pItf);
    }
    return result;
}

/* CreateDXGIFactory 的同原型导出入口：先执行真实 CreateDXGIFactory/1；以本导出绑定调用共享实现。 */
static HRESULT WINAPI hook_dxgi_create_dxgi_factory(REFIID iid, void **factory)
{
    return dxgi_create_factory(&api_exports[API_DXGI_CREATE_DXGI_FACTORY].binding, iid, factory);
}

/* CreateDXGIFactory1 的同原型导出入口：先执行真实 CreateDXGIFactory/1；以本导出绑定调用共享实现。 */
static HRESULT WINAPI hook_dxgi_create_dxgi_factory1(REFIID iid, void **factory)
{
    return dxgi_create_factory(&api_exports[API_DXGI_CREATE_DXGI_FACTORY1].binding, iid, factory);
}

/* CreateDXGIFactory2 的同原型导出入口：先执行真实 CreateDXGIFactory2；以本导出绑定调用共享实现。 */
static HRESULT WINAPI hook_dxgi_create_dxgi_factory2(UINT flags, REFIID iid, void **factory)
{
    return dxgi_create_factory2(&api_exports[API_DXGI_CREATE_DXGI_FACTORY2].binding, flags, iid, factory);
}

/* GetActiveProcessorCount 的同原型导出入口：固定画像直接生成，表外查询或实际资源操作交所属共享实现。 */
static DWORD WINAPI hook_kernel32_get_active_processor_count(WORD group)
{
    return system_get_processor_count(&api_exports[API_KERNEL32_GET_ACTIVE_PROCESSOR_COUNT].binding, group);
}

/* GetActiveProcessorCount 的同原型导出入口：固定画像直接生成，表外查询或实际资源操作交所属共享实现。 */
static DWORD WINAPI hook_kernelbase_get_active_processor_count(WORD group)
{
    return system_get_processor_count(&api_exports[API_KERNELBASE_GET_ACTIVE_PROCESSOR_COUNT].binding, group);
}

/* GetMaximumProcessorCount 的同原型导出入口：固定画像直接生成，表外查询或实际资源操作交所属共享实现。 */
static DWORD WINAPI hook_kernel32_get_maximum_processor_count(WORD group)
{
    return system_get_processor_count(&api_exports[API_KERNEL32_GET_MAXIMUM_PROCESSOR_COUNT].binding, group);
}

/* GetMaximumProcessorCount 的同原型导出入口：固定画像直接生成，表外查询或实际资源操作交所属共享实现。 */
static DWORD WINAPI hook_kernelbase_get_maximum_processor_count(WORD group)
{
    return system_get_processor_count(&api_exports[API_KERNELBASE_GET_MAXIMUM_PROCESSOR_COUNT].binding, group);
}

/* GetActiveProcessorGroupCount 的同原型导出入口：固定画像直接生成，表外查询或实际资源操作交所属共享实现。 */
static WORD WINAPI hook_kernel32_get_active_processor_group_count(void)
{
    return system_get_processor_group_count(&api_exports[API_KERNEL32_GET_ACTIVE_PROCESSOR_GROUP_COUNT].binding);
}

/* GetActiveProcessorGroupCount 的同原型导出入口：固定画像直接生成，表外查询或实际资源操作交所属共享实现。 */
static WORD WINAPI hook_kernelbase_get_active_processor_group_count(void)
{
    return system_get_processor_group_count(&api_exports[API_KERNELBASE_GET_ACTIVE_PROCESSOR_GROUP_COUNT].binding);
}

/* GetMaximumProcessorGroupCount 的同原型导出入口：固定画像直接生成，表外查询或实际资源操作交所属共享实现。 */
static WORD WINAPI hook_kernel32_get_maximum_processor_group_count(void)
{
    return system_get_processor_group_count(&api_exports[API_KERNEL32_GET_MAXIMUM_PROCESSOR_GROUP_COUNT].binding);
}

/* GetMaximumProcessorGroupCount 的同原型导出入口：固定画像直接生成，表外查询或实际资源操作交所属共享实现。 */
static WORD WINAPI hook_kernelbase_get_maximum_processor_group_count(void)
{
    return system_get_processor_group_count(&api_exports[API_KERNELBASE_GET_MAXIMUM_PROCESSOR_GROUP_COUNT].binding);
}

/* GetProcessAffinityMask 的同原型导出入口：固定画像直接生成，表外查询或实际资源操作交所属共享实现。 */
static BOOL WINAPI hook_kernel32_get_process_affinity_mask(HANDLE process, PDWORD_PTR process_mask,
                                       PDWORD_PTR system_mask)
{
    return process_get_process_affinity_mask(&api_exports[API_KERNEL32_GET_PROCESS_AFFINITY_MASK].binding, process, process_mask, system_mask);
}

/* GetProcessAffinityMask 的同原型导出入口：固定画像直接生成，表外查询或实际资源操作交所属共享实现。 */
static BOOL WINAPI hook_kernelbase_get_process_affinity_mask(HANDLE process, PDWORD_PTR process_mask,
                                       PDWORD_PTR system_mask)
{
    return process_get_process_affinity_mask(&api_exports[API_KERNELBASE_GET_PROCESS_AFFINITY_MASK].binding, process, process_mask, system_mask);
}

/* GetSystemCpuSetInformation 的同原型导出入口：固定画像直接生成，表外查询或实际资源操作交所属共享实现。 */
static BOOL WINAPI hook_kernel32_get_system_cpu_set_information(PSYSTEM_CPU_SET_INFORMATION information,
                                            ULONG length, PULONG returned, HANDLE process, ULONG flags)
{
    return system_get_system_cpu_set_information(&api_exports[API_KERNEL32_GET_SYSTEM_CPU_SET_INFORMATION].binding, information, length, returned, process, flags);
}

/* GetSystemCpuSetInformation 的同原型导出入口：固定画像直接生成，表外查询或实际资源操作交所属共享实现。 */
static BOOL WINAPI hook_kernelbase_get_system_cpu_set_information(PSYSTEM_CPU_SET_INFORMATION information,
                                            ULONG length, PULONG returned, HANDLE process, ULONG flags)
{
    return system_get_system_cpu_set_information(&api_exports[API_KERNELBASE_GET_SYSTEM_CPU_SET_INFORMATION].binding, information, length, returned, process, flags);
}

/* GlobalMemoryStatus 的同原型导出入口：在真实旧版内存状态上覆盖画像物理容量、可用量及负载；以本导出绑定调用共享实现。 */
static VOID WINAPI hook_kernel32_global_memory_status(LPMEMORYSTATUS status)
{
    system_global_memory_status(&api_exports[API_KERNEL32_GLOBAL_MEMORY_STATUS].binding, status);
}

/* GlobalMemoryStatus 的同原型导出入口：在真实旧版内存状态上覆盖画像物理容量、可用量及负载；以本导出绑定调用共享实现。 */
static VOID WINAPI hook_kernelbase_global_memory_status(LPMEMORYSTATUS status)
{
    system_global_memory_status(&api_exports[API_KERNELBASE_GLOBAL_MEMORY_STATUS].binding, status);
}

/* SetupDiGetDeviceRegistryPropertyW 的同原型导出入口：固定画像直接生成，表外查询或实际资源操作交所属共享实现。 */
static BOOL WINAPI hook_setupapi_setup_di_get_device_registry_property_w(HDEVINFO devices,
    PSP_DEVINFO_DATA device, DWORD property, PDWORD type, PBYTE output, DWORD length, PDWORD returned)
{
    return device_setup_di_get_device_registry_property_w(&api_exports[API_SETUPAPI_SETUP_DI_GET_DEVICE_REGISTRY_PROPERTY_W].binding, devices, device, property, type, output, length, returned);
}

/* SetupDiGetDeviceRegistryPropertyA 的同原型导出入口：固定画像直接生成，表外查询或实际资源操作交所属共享实现。 */
static BOOL WINAPI hook_setupapi_setup_di_get_device_registry_property_a(HDEVINFO devices,
    PSP_DEVINFO_DATA device, DWORD property, PDWORD type, PBYTE output, DWORD length, PDWORD returned)
{
    return device_setup_di_get_device_registry_property_a(&api_exports[API_SETUPAPI_SETUP_DI_GET_DEVICE_REGISTRY_PROPERTY_A].binding, devices, device, property, type, output, length, returned);
}

/* SetupDiGetDevicePropertyW 的同原型导出入口：固定画像直接生成，表外查询或实际资源操作交所属共享实现。 */
static BOOL WINAPI hook_setupapi_setup_di_get_device_property_w(HDEVINFO devices,
    PSP_DEVINFO_DATA device, const DEVPROPKEY *property, DEVPROPTYPE *type, PBYTE output, DWORD length,
    PDWORD returned, DWORD flags)
{
    return device_setup_di_get_device_property_w(&api_exports[API_SETUPAPI_SETUP_DI_GET_DEVICE_PROPERTY_W].binding, devices, device, property, type, output, length, returned, flags);
}

/* SetupDiGetDeviceInstanceIdW 的同原型导出入口：固定画像直接生成，表外查询或实际资源操作交所属共享实现。 */
static BOOL WINAPI hook_setupapi_setup_di_get_device_instance_id_w(HDEVINFO devices,
    PSP_DEVINFO_DATA device, PWSTR output, DWORD length, PDWORD returned)
{
    return device_setup_di_get_device_instance_id_w(&api_exports[API_SETUPAPI_SETUP_DI_GET_DEVICE_INSTANCE_ID_W].binding, devices, device, output, length, returned);
}

/* SetupDiGetDeviceInstanceIdA 的同原型导出入口：固定画像直接生成，表外查询或实际资源操作交所属共享实现。 */
static BOOL WINAPI hook_setupapi_setup_di_get_device_instance_id_a(HDEVINFO devices,
    PSP_DEVINFO_DATA device, PSTR output, DWORD length, PDWORD returned)
{
    return device_setup_di_get_device_instance_id_a(&api_exports[API_SETUPAPI_SETUP_DI_GET_DEVICE_INSTANCE_ID_A].binding, devices, device, output, length, returned);
}

/* RegQueryValueExW 的同原型导出入口：固定画像直接生成，表外查询或实际资源操作交所属共享实现。 */
static LSTATUS WINAPI hook_advapi32_reg_query_value_ex_w(HKEY key, LPCWSTR name, LPDWORD reserved,
    LPDWORD type, LPBYTE output, LPDWORD length)
{
    return registry_query_value_ex_w(&api_exports[API_ADVAPI32_REG_QUERY_VALUE_EX_W].binding, key, name, reserved, type, output, length);
}

/* RegQueryValueExW 的同原型导出入口：固定画像直接生成，表外查询或实际资源操作交所属共享实现。 */
static LSTATUS WINAPI hook_kernelbase_reg_query_value_ex_w(HKEY key, LPCWSTR name, LPDWORD reserved,
    LPDWORD type, LPBYTE output, LPDWORD length)
{
    return registry_query_value_ex_w(&api_exports[API_KERNELBASE_REG_QUERY_VALUE_EX_W].binding, key, name, reserved, type, output, length);
}

/* RegQueryValueExA 的同原型导出入口：固定画像直接生成，表外查询或实际资源操作交所属共享实现。 */
static LSTATUS WINAPI hook_advapi32_reg_query_value_ex_a(HKEY key, LPCSTR name, LPDWORD reserved,
    LPDWORD type, LPBYTE output, LPDWORD length)
{
    return registry_query_value_ex_a(&api_exports[API_ADVAPI32_REG_QUERY_VALUE_EX_A].binding, key, name, reserved, type, output, length);
}

/* RegQueryValueExA 的同原型导出入口：固定画像直接生成，表外查询或实际资源操作交所属共享实现。 */
static LSTATUS WINAPI hook_kernelbase_reg_query_value_ex_a(HKEY key, LPCSTR name, LPDWORD reserved,
    LPDWORD type, LPBYTE output, LPDWORD length)
{
    return registry_query_value_ex_a(&api_exports[API_KERNELBASE_REG_QUERY_VALUE_EX_A].binding, key, name, reserved, type, output, length);
}

/* RegGetValueW 的同原型导出入口：固定画像直接生成，表外查询或实际资源操作交所属共享实现。 */
static LSTATUS WINAPI hook_advapi32_reg_get_value_w(HKEY key, LPCWSTR subkey, LPCWSTR name,
    DWORD flags, LPDWORD type, PVOID output, LPDWORD length)
{
    return registry_get_value_w(&api_exports[API_ADVAPI32_REG_GET_VALUE_W].binding, key, subkey, name, flags, type, output, length);
}

/* RegGetValueW 的同原型导出入口：固定画像直接生成，表外查询或实际资源操作交所属共享实现。 */
static LSTATUS WINAPI hook_kernelbase_reg_get_value_w(HKEY key, LPCWSTR subkey, LPCWSTR name,
    DWORD flags, LPDWORD type, PVOID output, LPDWORD length)
{
    return registry_get_value_w(&api_exports[API_KERNELBASE_REG_GET_VALUE_W].binding, key, subkey, name, flags, type, output, length);
}

/* RegGetValueA 的同原型导出入口：固定画像直接生成，表外查询或实际资源操作交所属共享实现。 */
static LSTATUS WINAPI hook_advapi32_reg_get_value_a(HKEY key, LPCSTR subkey, LPCSTR name,
    DWORD flags, LPDWORD type, PVOID output, LPDWORD length)
{
    return registry_get_value_a(&api_exports[API_ADVAPI32_REG_GET_VALUE_A].binding, key, subkey, name, flags, type, output, length);
}

/* RegGetValueA 的同原型导出入口：固定画像直接生成，表外查询或实际资源操作交所属共享实现。 */
static LSTATUS WINAPI hook_kernelbase_reg_get_value_a(HKEY key, LPCSTR subkey, LPCSTR name,
    DWORD flags, LPDWORD type, PVOID output, LPDWORD length)
{
    return registry_get_value_a(&api_exports[API_KERNELBASE_REG_GET_VALUE_A].binding, key, subkey, name, flags, type, output, length);
}

/* RegEnumValueW 的同原型导出入口：固定画像直接生成，表外查询或实际资源操作交所属共享实现。 */
static LSTATUS WINAPI hook_advapi32_reg_enum_value_w(HKEY key, DWORD index, LPWSTR name,
    LPDWORD name_length, LPDWORD reserved, LPDWORD type, LPBYTE output, LPDWORD length)
{
    return registry_enum_value_w(&api_exports[API_ADVAPI32_REG_ENUM_VALUE_W].binding, key, index, name, name_length, reserved, type, output, length);
}

/* RegEnumValueW 的同原型导出入口：固定画像直接生成，表外查询或实际资源操作交所属共享实现。 */
static LSTATUS WINAPI hook_kernelbase_reg_enum_value_w(HKEY key, DWORD index, LPWSTR name,
    LPDWORD name_length, LPDWORD reserved, LPDWORD type, LPBYTE output, LPDWORD length)
{
    return registry_enum_value_w(&api_exports[API_KERNELBASE_REG_ENUM_VALUE_W].binding, key, index, name, name_length, reserved, type, output, length);
}

/* RegEnumValueA 的同原型导出入口：固定画像直接生成，表外查询或实际资源操作交所属共享实现。 */
static LSTATUS WINAPI hook_advapi32_reg_enum_value_a(HKEY key, DWORD index, LPSTR name,
    LPDWORD name_length, LPDWORD reserved, LPDWORD type, LPBYTE output, LPDWORD length)
{
    return registry_enum_value_a(&api_exports[API_ADVAPI32_REG_ENUM_VALUE_A].binding, key, index, name, name_length, reserved, type, output, length);
}

/* RegEnumValueA 的同原型导出入口：固定画像直接生成，表外查询或实际资源操作交所属共享实现。 */
static LSTATUS WINAPI hook_kernelbase_reg_enum_value_a(HKEY key, DWORD index, LPSTR name,
    LPDWORD name_length, LPDWORD reserved, LPDWORD type, LPBYTE output, LPDWORD length)
{
    return registry_enum_value_a(&api_exports[API_KERNELBASE_REG_ENUM_VALUE_A].binding, key, index, name, name_length, reserved, type, output, length);
}

/* NtQueryValueKey 的同原型导出入口：固定画像直接生成，表外查询或实际资源操作交所属共享实现。 */
static NTSTATUS NTAPI hook_ntdll_nt_query_value_key(HANDLE key, PUNICODE_STRING name,
    ULONG info_class, PVOID output, ULONG length, PULONG returned)
{
    return registry_nt_query_value_key(&api_exports[API_NTDLL_NT_QUERY_VALUE_KEY].binding, key, name, info_class, output, length, returned);
}

/* DeviceIoControl 的同原型导出入口：固定画像直接生成，表外查询或实际资源操作交所属共享实现。 */
static BOOL WINAPI hook_kernel32_device_io_control(HANDLE file, DWORD control, PVOID input,
    DWORD input_length, PVOID output, DWORD output_length, LPDWORD returned, LPOVERLAPPED overlapped)
{
    return device_io_control(&api_exports[API_KERNEL32_DEVICE_IO_CONTROL].binding, file, control, input, input_length, output, output_length, returned, overlapped);
}

/* DeviceIoControl 的同原型导出入口：固定画像直接生成，表外查询或实际资源操作交所属共享实现。 */
static BOOL WINAPI hook_kernelbase_device_io_control(HANDLE file, DWORD control, PVOID input,
    DWORD input_length, PVOID output, DWORD output_length, LPDWORD returned, LPOVERLAPPED overlapped)
{
    return device_io_control(&api_exports[API_KERNELBASE_DEVICE_IO_CONTROL].binding, file, control, input, input_length, output, output_length, returned, overlapped);
}

/* NtDeviceIoControlFile 的同原型导出入口：固定画像直接生成，表外查询或实际资源操作交所属共享实现。 */
static NTSTATUS NTAPI hook_ntdll_nt_device_io_control_file(HANDLE file, HANDLE event,
    device_io_apc_t apc, PVOID context, PIO_STATUS_BLOCK status, ULONG control, PVOID input,
    ULONG input_length, PVOID output, ULONG output_length)
{
    return device_nt_io_control_file(&api_exports[API_NTDLL_NT_DEVICE_IO_CONTROL_FILE].binding, file, event, apc, context, status, control, input, input_length, output, output_length);
}

/* NtQueryVolumeInformationFile 的同原型导出入口：固定画像直接生成，表外查询或实际资源操作交所属共享实现。 */
static NTSTATUS NTAPI hook_ntdll_nt_query_volume_information_file(HANDLE file,
    PIO_STATUS_BLOCK status, PVOID output, ULONG length, ULONG info_class)
{
    return volume_nt_query_volume_information_file(&api_exports[API_NTDLL_NT_QUERY_VOLUME_INFORMATION_FILE].binding, file, status, output, length, info_class);
}

/* CoGetClassObject 的同原型导出入口：先执行真实类工厂取得；以本导出绑定调用共享实现。 */
static HRESULT WINAPI hook_ole32_co_get_class_object(REFCLSID clsid, DWORD context, LPVOID reserved, REFIID iid, LPVOID *out)
{
    HRESULT result = API_ORIGINAL(&api_exports[API_OLE32_CO_GET_CLASS_OBJECT].binding, HRESULT(WINAPI *)(REFCLSID, DWORD, LPVOID, REFIID, LPVOID *))(clsid, context, reserved, iid, out);
    if (SUCCEEDED(result) && IsEqualCLSID(clsid, &CLSID_WbemLocator))
        wbem_bind_factory(iid, (IUnknown *)*out);
    return result;
}

/* CoGetClassObject 的同原型导出入口：先执行真实类工厂取得；以本导出绑定调用共享实现。 */
static HRESULT WINAPI hook_combase_co_get_class_object(REFCLSID clsid, DWORD context, LPVOID reserved, REFIID iid, LPVOID *out)
{
    HRESULT result = API_ORIGINAL(&api_exports[API_COMBASE_CO_GET_CLASS_OBJECT].binding, HRESULT(WINAPI *)(REFCLSID, DWORD, LPVOID, REFIID, LPVOID *))(clsid, context, reserved, iid, out);
    if (SUCCEEDED(result) && IsEqualCLSID(clsid, &CLSID_WbemLocator))
        wbem_bind_factory(iid, (IUnknown *)*out);
    return result;
}

/* D3D11CreateDevice 的同原型导出入口：先执行真实 D3D11 设备创建；以本导出绑定调用共享实现。 */
static HRESULT WINAPI hook_d3d11_d3d11_create_device(IDXGIAdapter *adapter, D3D_DRIVER_TYPE driver_type, HMODULE software, UINT flags, const D3D_FEATURE_LEVEL *feature_levels, UINT feature_level_count, UINT sdk_version, ID3D11Device **device, D3D_FEATURE_LEVEL *feature_level, ID3D11DeviceContext **immediate_context)
{
    return d3d11_create_device(&api_exports[API_D3D11_D3D11_CREATE_DEVICE].binding, adapter, driver_type, software, flags, feature_levels, feature_level_count, sdk_version, device, feature_level, immediate_context);
}

/* D3D11CreateDeviceAndSwapChain 的同原型导出入口：先执行真实 D3D11 设备及交换链创建；以本导出绑定调用共享实现。 */
static HRESULT WINAPI hook_d3d11_d3d11_create_device_and_swap_chain(IDXGIAdapter *adapter, D3D_DRIVER_TYPE driver_type, HMODULE software, UINT flags, const D3D_FEATURE_LEVEL *feature_levels, UINT feature_level_count, UINT sdk_version, const DXGI_SWAP_CHAIN_DESC *swap_chain_desc, IDXGISwapChain **swap_chain, ID3D11Device **device, D3D_FEATURE_LEVEL *feature_level, ID3D11DeviceContext **immediate_context)
{
    return d3d11_create_device_and_swap_chain(&api_exports[API_D3D11_D3D11_CREATE_DEVICE_AND_SWAP_CHAIN].binding, adapter, driver_type, software, flags, feature_levels, feature_level_count, sdk_version, swap_chain_desc, swap_chain, device, feature_level, immediate_context);
}


static api_export_t api_exports[API_EXPORT_COUNT] = {
    [API_KERNEL32_GET_ACTIVE_PROCESSOR_COUNT] = {"kernel32.dll", {"GetActiveProcessorCount", (uintptr_t)hook_kernel32_get_active_processor_count, 0}},
    [API_KERNELBASE_GET_ACTIVE_PROCESSOR_COUNT] = {"kernelbase.dll", {"GetActiveProcessorCount", (uintptr_t)hook_kernelbase_get_active_processor_count, 0}},
    [API_KERNEL32_GET_MAXIMUM_PROCESSOR_COUNT] = {"kernel32.dll", {"GetMaximumProcessorCount", (uintptr_t)hook_kernel32_get_maximum_processor_count, 0}},
    [API_KERNELBASE_GET_MAXIMUM_PROCESSOR_COUNT] = {"kernelbase.dll", {"GetMaximumProcessorCount", (uintptr_t)hook_kernelbase_get_maximum_processor_count, 0}},
    [API_KERNEL32_GET_ACTIVE_PROCESSOR_GROUP_COUNT] = {"kernel32.dll", {"GetActiveProcessorGroupCount", (uintptr_t)hook_kernel32_get_active_processor_group_count, 0}},
    [API_KERNELBASE_GET_ACTIVE_PROCESSOR_GROUP_COUNT] = {"kernelbase.dll", {"GetActiveProcessorGroupCount", (uintptr_t)hook_kernelbase_get_active_processor_group_count, 0}},
    [API_KERNEL32_GET_MAXIMUM_PROCESSOR_GROUP_COUNT] = {"kernel32.dll", {"GetMaximumProcessorGroupCount", (uintptr_t)hook_kernel32_get_maximum_processor_group_count, 0}},
    [API_KERNELBASE_GET_MAXIMUM_PROCESSOR_GROUP_COUNT] = {"kernelbase.dll", {"GetMaximumProcessorGroupCount", (uintptr_t)hook_kernelbase_get_maximum_processor_group_count, 0}},
    [API_KERNEL32_GET_PROCESS_AFFINITY_MASK] = {"kernel32.dll", {"GetProcessAffinityMask", (uintptr_t)hook_kernel32_get_process_affinity_mask, 0}},
    [API_KERNELBASE_GET_PROCESS_AFFINITY_MASK] = {"kernelbase.dll", {"GetProcessAffinityMask", (uintptr_t)hook_kernelbase_get_process_affinity_mask, 0}},
    [API_KERNEL32_GET_SYSTEM_CPU_SET_INFORMATION] = {"kernel32.dll", {"GetSystemCpuSetInformation", (uintptr_t)hook_kernel32_get_system_cpu_set_information, 0}},
    [API_KERNELBASE_GET_SYSTEM_CPU_SET_INFORMATION] = {"kernelbase.dll", {"GetSystemCpuSetInformation", (uintptr_t)hook_kernelbase_get_system_cpu_set_information, 0}},
    [API_KERNEL32_GLOBAL_MEMORY_STATUS] = {"kernel32.dll", {"GlobalMemoryStatus", (uintptr_t)hook_kernel32_global_memory_status, 0}},
    [API_KERNELBASE_GLOBAL_MEMORY_STATUS] = {"kernelbase.dll", {"GlobalMemoryStatus", (uintptr_t)hook_kernelbase_global_memory_status, 0}},
    [API_SETUPAPI_SETUP_DI_GET_DEVICE_REGISTRY_PROPERTY_W] = {"setupapi.dll", {"SetupDiGetDeviceRegistryPropertyW", (uintptr_t)hook_setupapi_setup_di_get_device_registry_property_w, 0}},
    [API_SETUPAPI_SETUP_DI_GET_DEVICE_REGISTRY_PROPERTY_A] = {"setupapi.dll", {"SetupDiGetDeviceRegistryPropertyA", (uintptr_t)hook_setupapi_setup_di_get_device_registry_property_a, 0}},
    [API_SETUPAPI_SETUP_DI_GET_DEVICE_PROPERTY_W] = {"setupapi.dll", {"SetupDiGetDevicePropertyW", (uintptr_t)hook_setupapi_setup_di_get_device_property_w, 0}},
    [API_SETUPAPI_SETUP_DI_GET_DEVICE_INSTANCE_ID_W] = {"setupapi.dll", {"SetupDiGetDeviceInstanceIdW", (uintptr_t)hook_setupapi_setup_di_get_device_instance_id_w, 0}},
    [API_SETUPAPI_SETUP_DI_GET_DEVICE_INSTANCE_ID_A] = {"setupapi.dll", {"SetupDiGetDeviceInstanceIdA", (uintptr_t)hook_setupapi_setup_di_get_device_instance_id_a, 0}},
    [API_ADVAPI32_REG_QUERY_VALUE_EX_W] = {"advapi32.dll", {"RegQueryValueExW", (uintptr_t)hook_advapi32_reg_query_value_ex_w, 0}},
    [API_KERNELBASE_REG_QUERY_VALUE_EX_W] = {"kernelbase.dll", {"RegQueryValueExW", (uintptr_t)hook_kernelbase_reg_query_value_ex_w, 0}},
    [API_ADVAPI32_REG_QUERY_VALUE_EX_A] = {"advapi32.dll", {"RegQueryValueExA", (uintptr_t)hook_advapi32_reg_query_value_ex_a, 0}},
    [API_KERNELBASE_REG_QUERY_VALUE_EX_A] = {"kernelbase.dll", {"RegQueryValueExA", (uintptr_t)hook_kernelbase_reg_query_value_ex_a, 0}},
    [API_ADVAPI32_REG_GET_VALUE_W] = {"advapi32.dll", {"RegGetValueW", (uintptr_t)hook_advapi32_reg_get_value_w, 0}},
    [API_KERNELBASE_REG_GET_VALUE_W] = {"kernelbase.dll", {"RegGetValueW", (uintptr_t)hook_kernelbase_reg_get_value_w, 0}},
    [API_ADVAPI32_REG_GET_VALUE_A] = {"advapi32.dll", {"RegGetValueA", (uintptr_t)hook_advapi32_reg_get_value_a, 0}},
    [API_KERNELBASE_REG_GET_VALUE_A] = {"kernelbase.dll", {"RegGetValueA", (uintptr_t)hook_kernelbase_reg_get_value_a, 0}},
    [API_ADVAPI32_REG_ENUM_VALUE_W] = {"advapi32.dll", {"RegEnumValueW", (uintptr_t)hook_advapi32_reg_enum_value_w, 0}},
    [API_KERNELBASE_REG_ENUM_VALUE_W] = {"kernelbase.dll", {"RegEnumValueW", (uintptr_t)hook_kernelbase_reg_enum_value_w, 0}},
    [API_ADVAPI32_REG_ENUM_VALUE_A] = {"advapi32.dll", {"RegEnumValueA", (uintptr_t)hook_advapi32_reg_enum_value_a, 0}},
    [API_KERNELBASE_REG_ENUM_VALUE_A] = {"kernelbase.dll", {"RegEnumValueA", (uintptr_t)hook_kernelbase_reg_enum_value_a, 0}},
    [API_NTDLL_NT_QUERY_VALUE_KEY] = {"ntdll.dll", {"NtQueryValueKey", (uintptr_t)hook_ntdll_nt_query_value_key, 0}},
    [API_KERNEL32_DEVICE_IO_CONTROL] = {"kernel32.dll", {"DeviceIoControl", (uintptr_t)hook_kernel32_device_io_control, 0}},
    [API_KERNELBASE_DEVICE_IO_CONTROL] = {"kernelbase.dll", {"DeviceIoControl", (uintptr_t)hook_kernelbase_device_io_control, 0}},
    [API_NTDLL_NT_DEVICE_IO_CONTROL_FILE] = {"ntdll.dll", {"NtDeviceIoControlFile", (uintptr_t)hook_ntdll_nt_device_io_control_file, 0}},
    [API_NTDLL_NT_QUERY_VOLUME_INFORMATION_FILE] = {"ntdll.dll", {"NtQueryVolumeInformationFile", (uintptr_t)hook_ntdll_nt_query_volume_information_file, 0}},
    [API_OLE32_CO_GET_CLASS_OBJECT] = {"ole32.dll", {"CoGetClassObject", (uintptr_t)hook_ole32_co_get_class_object, 0}},
    [API_COMBASE_CO_GET_CLASS_OBJECT] = {"combase.dll", {"CoGetClassObject", (uintptr_t)hook_combase_co_get_class_object, 0}},
    [API_D3D11_D3D11_CREATE_DEVICE] = {"d3d11.dll", {"D3D11CreateDevice", (uintptr_t)hook_d3d11_d3d11_create_device, 0}},
    [API_D3D11_D3D11_CREATE_DEVICE_AND_SWAP_CHAIN] = {"d3d11.dll", {"D3D11CreateDeviceAndSwapChain", (uintptr_t)hook_d3d11_d3d11_create_device_and_swap_chain, 0}},
    [API_KERNEL32_VIRTUAL_ALLOC] = {"kernel32.dll", {"VirtualAlloc", (uintptr_t)hook_kernel32_virtual_alloc, 0}},
    [API_KERNEL32_VIRTUAL_ALLOC_EX] = {"kernel32.dll", {"VirtualAllocEx", (uintptr_t)hook_kernel32_virtual_alloc_ex, 0}},
    [API_KERNEL32_VIRTUAL_ALLOC_EX_NUMA] = {"kernel32.dll", {"VirtualAllocExNuma", (uintptr_t)hook_kernel32_virtual_alloc_ex_numa, 0}},
    [API_KERNEL32_VIRTUAL_PROTECT] = {"kernel32.dll", {"VirtualProtect", (uintptr_t)hook_kernel32_virtual_protect, 0}},
    [API_KERNEL32_VIRTUAL_PROTECT_EX] = {"kernel32.dll", {"VirtualProtectEx", (uintptr_t)hook_kernel32_virtual_protect_ex, 0}},
    [API_KERNEL32_VIRTUAL_FREE] = {"kernel32.dll", {"VirtualFree", (uintptr_t)hook_kernel32_virtual_free, 0}},
    [API_KERNEL32_VIRTUAL_FREE_EX] = {"kernel32.dll", {"VirtualFreeEx", (uintptr_t)hook_kernel32_virtual_free_ex, 0}},
    [API_KERNEL32_VIRTUAL_QUERY] = {"kernel32.dll", {"VirtualQuery", (uintptr_t)hook_kernel32_virtual_query, 0}},
    [API_KERNEL32_VIRTUAL_QUERY_EX] = {"kernel32.dll", {"VirtualQueryEx", (uintptr_t)hook_kernel32_virtual_query_ex, 0}},
    [API_KERNELBASE_VIRTUAL_ALLOC] = {"kernelbase.dll", {"VirtualAlloc", (uintptr_t)hook_kernelbase_virtual_alloc, 0}},
    [API_KERNELBASE_VIRTUAL_ALLOC_EX] = {"kernelbase.dll", {"VirtualAllocEx", (uintptr_t)hook_kernelbase_virtual_alloc_ex, 0}},
    [API_KERNELBASE_VIRTUAL_ALLOC_EX_NUMA] = {"kernelbase.dll", {"VirtualAllocExNuma", (uintptr_t)hook_kernelbase_virtual_alloc_ex_numa, 0}},
    [API_KERNELBASE_VIRTUAL_PROTECT] = {"kernelbase.dll", {"VirtualProtect", (uintptr_t)hook_kernelbase_virtual_protect, 0}},
    [API_KERNELBASE_VIRTUAL_PROTECT_EX] = {"kernelbase.dll", {"VirtualProtectEx", (uintptr_t)hook_kernelbase_virtual_protect_ex, 0}},
    [API_KERNELBASE_VIRTUAL_FREE] = {"kernelbase.dll", {"VirtualFree", (uintptr_t)hook_kernelbase_virtual_free, 0}},
    [API_KERNELBASE_VIRTUAL_FREE_EX] = {"kernelbase.dll", {"VirtualFreeEx", (uintptr_t)hook_kernelbase_virtual_free_ex, 0}},
    [API_KERNELBASE_VIRTUAL_QUERY] = {"kernelbase.dll", {"VirtualQuery", (uintptr_t)hook_kernelbase_virtual_query, 0}},
    [API_KERNELBASE_VIRTUAL_QUERY_EX] = {"kernelbase.dll", {"VirtualQueryEx", (uintptr_t)hook_kernelbase_virtual_query_ex, 0}},
    [API_KERNELBASE_VIRTUAL_ALLOC2] = {"kernelbase.dll", {"VirtualAlloc2", (uintptr_t)hook_kernelbase_virtual_alloc2, 0}},
    [API_KERNELBASE_VIRTUAL_ALLOC_FROM_APP] = {"kernelbase.dll", {"VirtualAllocFromApp", (uintptr_t)hook_kernelbase_virtual_alloc_from_app, 0}},
    [API_KERNELBASE_VIRTUAL_ALLOC2_FROM_APP] = {"kernelbase.dll", {"VirtualAlloc2FromApp", (uintptr_t)hook_kernelbase_virtual_alloc2_from_app, 0}},
    [API_KERNELBASE_VIRTUAL_PROTECT_FROM_APP] = {"kernelbase.dll", {"VirtualProtectFromApp", (uintptr_t)hook_kernelbase_virtual_protect_from_app, 0}},
    [API_NTDLL_NT_ALLOCATE_VIRTUAL_MEMORY] = {"ntdll.dll", {"NtAllocateVirtualMemory", (uintptr_t)hook_ntdll_nt_allocate_virtual_memory, 0}},
    [API_NTDLL_NT_ALLOCATE_VIRTUAL_MEMORY_EX] = {"ntdll.dll", {"NtAllocateVirtualMemoryEx", (uintptr_t)hook_ntdll_nt_allocate_virtual_memory_ex, 0}},
    [API_NTDLL_NT_PROTECT_VIRTUAL_MEMORY] = {"ntdll.dll", {"NtProtectVirtualMemory", (uintptr_t)hook_ntdll_nt_protect_virtual_memory, 0}},
    [API_NTDLL_NT_FREE_VIRTUAL_MEMORY] = {"ntdll.dll", {"NtFreeVirtualMemory", (uintptr_t)hook_ntdll_nt_free_virtual_memory, 0}},
    [API_NTDLL_NT_QUERY_VIRTUAL_MEMORY] = {"ntdll.dll", {"NtQueryVirtualMemory", (uintptr_t)hook_ntdll_nt_query_virtual_memory, 0}},
    [API_KERNEL32_MAP_VIEW_OF_FILE] = {"kernel32.dll", {"MapViewOfFile", (uintptr_t)hook_kernel32_map_view_of_file, 0}},
    [API_KERNEL32_MAP_VIEW_OF_FILE_EX] = {"kernel32.dll", {"MapViewOfFileEx", (uintptr_t)hook_kernel32_map_view_of_file_ex, 0}},
    [API_KERNEL32_MAP_VIEW_OF_FILE_EX_NUMA] = {"kernel32.dll", {"MapViewOfFileExNuma", (uintptr_t)hook_kernel32_map_view_of_file_ex_numa, 0}},
    [API_KERNEL32_UNMAP_VIEW_OF_FILE] = {"kernel32.dll", {"UnmapViewOfFile", (uintptr_t)hook_kernel32_unmap_view_of_file, 0}},
    [API_KERNELBASE_MAP_VIEW_OF_FILE] = {"kernelbase.dll", {"MapViewOfFile", (uintptr_t)hook_kernelbase_map_view_of_file, 0}},
    [API_KERNELBASE_MAP_VIEW_OF_FILE_EX] = {"kernelbase.dll", {"MapViewOfFileEx", (uintptr_t)hook_kernelbase_map_view_of_file_ex, 0}},
    [API_KERNELBASE_MAP_VIEW_OF_FILE_EX_NUMA] = {"kernelbase.dll", {"MapViewOfFileExNuma", (uintptr_t)hook_kernelbase_map_view_of_file_ex_numa, 0}},
    [API_KERNELBASE_UNMAP_VIEW_OF_FILE] = {"kernelbase.dll", {"UnmapViewOfFile", (uintptr_t)hook_kernelbase_unmap_view_of_file, 0}},
    [API_KERNELBASE_MAP_VIEW_OF_FILE3] = {"kernelbase.dll", {"MapViewOfFile3", (uintptr_t)hook_kernelbase_map_view_of_file3, 0}},
    [API_KERNELBASE_MAP_VIEW_OF_FILE3_FROM_APP] = {"kernelbase.dll", {"MapViewOfFile3FromApp", (uintptr_t)hook_kernelbase_map_view_of_file3_from_app, 0}},
    [API_KERNELBASE_MAP_VIEW_OF_FILE_FROM_APP] = {"kernelbase.dll", {"MapViewOfFileFromApp", (uintptr_t)hook_kernelbase_map_view_of_file_from_app, 0}},
    [API_KERNELBASE_MAP_VIEW_OF_FILE_NUMA2] = {"kernelbase.dll", {"MapViewOfFileNuma2", (uintptr_t)hook_kernelbase_map_view_of_file_numa2, 0}},
    [API_KERNELBASE_UNMAP_VIEW_OF_FILE2] = {"kernelbase.dll", {"UnmapViewOfFile2", (uintptr_t)hook_kernelbase_unmap_view_of_file2, 0}},
    [API_KERNELBASE_UNMAP_VIEW_OF_FILE_EX] = {"kernelbase.dll", {"UnmapViewOfFileEx", (uintptr_t)hook_kernelbase_unmap_view_of_file_ex, 0}},
    [API_NTDLL_NT_MAP_VIEW_OF_SECTION] = {"ntdll.dll", {"NtMapViewOfSection", (uintptr_t)hook_ntdll_nt_map_view_of_section, 0}},
    [API_NTDLL_NT_MAP_VIEW_OF_SECTION_EX] = {"ntdll.dll", {"NtMapViewOfSectionEx", (uintptr_t)hook_ntdll_nt_map_view_of_section_ex, 0}},
    [API_NTDLL_NT_UNMAP_VIEW_OF_SECTION] = {"ntdll.dll", {"NtUnmapViewOfSection", (uintptr_t)hook_ntdll_nt_unmap_view_of_section, 0}},
    [API_NTDLL_NT_UNMAP_VIEW_OF_SECTION_EX] = {"ntdll.dll", {"NtUnmapViewOfSectionEx", (uintptr_t)hook_ntdll_nt_unmap_view_of_section_ex, 0}},
    [API_NTDLL_RTL_ADD_VEH] = {"ntdll.dll", {"RtlAddVectoredExceptionHandler", (uintptr_t)hook_ntdll_rtl_add_veh, 0}},
    [API_KERNEL32_CREATE_THREAD] = {"kernel32.dll", {"CreateThread", (uintptr_t)hook_kernel32_create_thread, 0}},
    [API_KERNEL32_CREATE_REMOTE_THREAD] = {"kernel32.dll", {"CreateRemoteThread", (uintptr_t)hook_kernel32_create_remote_thread, 0}},
    [API_KERNEL32_CREATE_REMOTE_THREAD_EX] = {"kernel32.dll", {"CreateRemoteThreadEx", (uintptr_t)hook_kernel32_create_remote_thread_ex, 0}},
    [API_KERNELBASE_CREATE_THREAD] = {"kernelbase.dll", {"CreateThread", (uintptr_t)hook_kernelbase_create_thread, 0}},
    [API_KERNELBASE_CREATE_REMOTE_THREAD] = {"kernelbase.dll", {"CreateRemoteThread", (uintptr_t)hook_kernelbase_create_remote_thread, 0}},
    [API_KERNELBASE_CREATE_REMOTE_THREAD_EX] = {"kernelbase.dll", {"CreateRemoteThreadEx", (uintptr_t)hook_kernelbase_create_remote_thread_ex, 0}},
    [API_NTDLL_NT_CREATE_THREAD_EX] = {"ntdll.dll", {"NtCreateThreadEx", (uintptr_t)hook_ntdll_nt_create_thread_ex, 0}},
    [API_UCRTBASE_BEGINTHREADEX] = {"ucrtbase.dll", {"_beginthreadex", (uintptr_t)hook_ucrtbase_beginthreadex, 0}},
    [API_MSVCRT_BEGINTHREADEX] = {"msvcrt.dll", {"_beginthreadex", (uintptr_t)hook_msvcrt_beginthreadex, 0}},
    [API_KERNEL32_SUSPEND_THREAD] = {"kernel32.dll", {"SuspendThread", (uintptr_t)hook_kernel32_suspend_thread, 0}},
    [API_KERNEL32_RESUME_THREAD] = {"kernel32.dll", {"ResumeThread", (uintptr_t)hook_kernel32_resume_thread, 0}},
    [API_KERNEL32_GET_THREAD_CONTEXT] = {"kernel32.dll", {"GetThreadContext", (uintptr_t)hook_kernel32_get_thread_context, 0}},
    [API_KERNEL32_SET_THREAD_CONTEXT] = {"kernel32.dll", {"SetThreadContext", (uintptr_t)hook_kernel32_set_thread_context, 0}},
    [API_KERNELBASE_SUSPEND_THREAD] = {"kernelbase.dll", {"SuspendThread", (uintptr_t)hook_kernelbase_suspend_thread, 0}},
    [API_KERNELBASE_RESUME_THREAD] = {"kernelbase.dll", {"ResumeThread", (uintptr_t)hook_kernelbase_resume_thread, 0}},
    [API_KERNELBASE_GET_THREAD_CONTEXT] = {"kernelbase.dll", {"GetThreadContext", (uintptr_t)hook_kernelbase_get_thread_context, 0}},
    [API_KERNELBASE_SET_THREAD_CONTEXT] = {"kernelbase.dll", {"SetThreadContext", (uintptr_t)hook_kernelbase_set_thread_context, 0}},
    [API_NTDLL_NT_SUSPEND_THREAD] = {"ntdll.dll", {"NtSuspendThread", (uintptr_t)hook_ntdll_nt_suspend_thread, 0}},
    [API_NTDLL_NT_RESUME_THREAD] = {"ntdll.dll", {"NtResumeThread", (uintptr_t)hook_ntdll_nt_resume_thread, 0}},
    [API_NTDLL_NT_GET_CONTEXT_THREAD] = {"ntdll.dll", {"NtGetContextThread", (uintptr_t)hook_ntdll_nt_get_context_thread, 0}},
    [API_NTDLL_NT_SET_CONTEXT_THREAD] = {"ntdll.dll", {"NtSetContextThread", (uintptr_t)hook_ntdll_nt_set_context_thread, 0}},
    [API_KERNEL32_GET_MODULE_FILE_NAME_A] = {"kernel32.dll", {"GetModuleFileNameA", (uintptr_t)hook_kernel32_get_module_file_name_a, 0}},
    [API_KERNEL32_GET_MODULE_FILE_NAME_W] = {"kernel32.dll", {"GetModuleFileNameW", (uintptr_t)hook_kernel32_get_module_file_name_w, 0}},
    [API_KERNEL32_K32_GET_MODULE_FILE_NAME_EX_A] = {"kernel32.dll", {"K32GetModuleFileNameExA", (uintptr_t)hook_kernel32_k32_get_module_file_name_ex_a, 0}},
    [API_KERNEL32_K32_GET_MODULE_FILE_NAME_EX_W] = {"kernel32.dll", {"K32GetModuleFileNameExW", (uintptr_t)hook_kernel32_k32_get_module_file_name_ex_w, 0}},
    [API_KERNELBASE_GET_MODULE_FILE_NAME_A] = {"kernelbase.dll", {"GetModuleFileNameA", (uintptr_t)hook_kernelbase_get_module_file_name_a, 0}},
    [API_KERNELBASE_GET_MODULE_FILE_NAME_W] = {"kernelbase.dll", {"GetModuleFileNameW", (uintptr_t)hook_kernelbase_get_module_file_name_w, 0}},
    [API_KERNELBASE_K32_GET_MODULE_FILE_NAME_EX_A] = {"kernelbase.dll", {"K32GetModuleFileNameExA", (uintptr_t)hook_kernelbase_k32_get_module_file_name_ex_a, 0}},
    [API_KERNELBASE_K32_GET_MODULE_FILE_NAME_EX_W] = {"kernelbase.dll", {"K32GetModuleFileNameExW", (uintptr_t)hook_kernelbase_k32_get_module_file_name_ex_w, 0}},
    [API_PSAPI_GET_MODULE_FILE_NAME_EX_A] = {"psapi.dll", {"GetModuleFileNameExA", (uintptr_t)hook_psapi_get_module_file_name_ex_a, 0}},
    [API_PSAPI_GET_MODULE_FILE_NAME_EX_W] = {"psapi.dll", {"GetModuleFileNameExW", (uintptr_t)hook_psapi_get_module_file_name_ex_w, 0}},
    [API_KERNEL32_SLEEP] = {"kernel32.dll", {"Sleep", (uintptr_t)hook_kernel32_sleep, 0}},
    [API_KERNEL32_SLEEP_EX] = {"kernel32.dll", {"SleepEx", (uintptr_t)hook_kernel32_sleep_ex, 0}},
    [API_KERNEL32_GET_TICK_COUNT] = {"kernel32.dll", {"GetTickCount", (uintptr_t)hook_kernel32_get_tick_count, 0}},
    [API_KERNEL32_GET_TICK_COUNT64] = {"kernel32.dll", {"GetTickCount64", (uintptr_t)hook_kernel32_get_tick_count64, 0}},
    [API_KERNEL32_QUERY_PERFORMANCE_COUNTER] = {"kernel32.dll", {"QueryPerformanceCounter", (uintptr_t)hook_kernel32_query_performance_counter, 0}},
    [API_KERNEL32_GET_SYSTEM_TIME_AS_FILE_TIME] = {"kernel32.dll", {"GetSystemTimeAsFileTime", (uintptr_t)hook_kernel32_get_system_time_as_file_time, 0}},
    [API_KERNEL32_GET_SYSTEM_TIME_PRECISE_AS_FILE_TIME] = {"kernel32.dll", {"GetSystemTimePreciseAsFileTime", (uintptr_t)hook_kernel32_get_system_time_precise_as_file_time, 0}},
    [API_KERNEL32_GET_SYSTEM_TIME] = {"kernel32.dll", {"GetSystemTime", (uintptr_t)hook_kernel32_get_system_time, 0}},
    [API_KERNEL32_GET_LOCAL_TIME] = {"kernel32.dll", {"GetLocalTime", (uintptr_t)hook_kernel32_get_local_time, 0}},
    [API_KERNEL32_TIME_GET_TIME] = {"kernel32.dll", {"timeGetTime", (uintptr_t)hook_kernel32_time_get_time, 0}},
    [API_KERNELBASE_SLEEP] = {"kernelbase.dll", {"Sleep", (uintptr_t)hook_kernelbase_sleep, 0}},
    [API_KERNELBASE_SLEEP_EX] = {"kernelbase.dll", {"SleepEx", (uintptr_t)hook_kernelbase_sleep_ex, 0}},
    [API_KERNELBASE_GET_TICK_COUNT] = {"kernelbase.dll", {"GetTickCount", (uintptr_t)hook_kernelbase_get_tick_count, 0}},
    [API_KERNELBASE_GET_TICK_COUNT64] = {"kernelbase.dll", {"GetTickCount64", (uintptr_t)hook_kernelbase_get_tick_count64, 0}},
    [API_KERNELBASE_GET_SYSTEM_TIME_AS_FILE_TIME] = {"kernelbase.dll", {"GetSystemTimeAsFileTime", (uintptr_t)hook_kernelbase_get_system_time_as_file_time, 0}},
    [API_KERNELBASE_GET_SYSTEM_TIME_PRECISE_AS_FILE_TIME] = {"kernelbase.dll", {"GetSystemTimePreciseAsFileTime", (uintptr_t)hook_kernelbase_get_system_time_precise_as_file_time, 0}},
    [API_KERNELBASE_GET_SYSTEM_TIME] = {"kernelbase.dll", {"GetSystemTime", (uintptr_t)hook_kernelbase_get_system_time, 0}},
    [API_KERNELBASE_GET_LOCAL_TIME] = {"kernelbase.dll", {"GetLocalTime", (uintptr_t)hook_kernelbase_get_local_time, 0}},
    [API_KERNELBASE__TIME64] = {"kernelbase.dll", {"_time64", (uintptr_t)hook_kernelbase__time64, 0}},
    [API_KERNELBASE_TIME] = {"kernelbase.dll", {"time", (uintptr_t)hook_kernelbase_time, 0}},
    [API_NTDLL_NT_DELAY_EXECUTION] = {"ntdll.dll", {"NtDelayExecution", (uintptr_t)hook_ntdll_nt_delay_execution, 0}},
    [API_NTDLL_NT_QUERY_SYSTEM_TIME] = {"ntdll.dll", {"NtQuerySystemTime", (uintptr_t)hook_ntdll_nt_query_system_time, 0}},
    [API_NTDLL_NT_QUERY_PERFORMANCE_COUNTER] = {"ntdll.dll", {"NtQueryPerformanceCounter", (uintptr_t)hook_ntdll_nt_query_performance_counter, 0}},
    [API_NTDLL_RTL_QUERY_PERFORMANCE_COUNTER] = {"ntdll.dll", {"RtlQueryPerformanceCounter", (uintptr_t)hook_ntdll_rtl_query_performance_counter, 0}},
    [API_WINMM_TIME_GET_TIME] = {"winmm.dll", {"timeGetTime", (uintptr_t)hook_winmm_time_get_time, 0}},
    [API_UCRTBASE__TIME32] = {"ucrtbase.dll", {"_time32", (uintptr_t)hook_ucrtbase__time32, 0}},
    [API_UCRTBASE__TIME64] = {"ucrtbase.dll", {"_time64", (uintptr_t)hook_ucrtbase__time64, 0}},
    [API_UCRTBASE_CLOCK] = {"ucrtbase.dll", {"clock", (uintptr_t)hook_ucrtbase_clock, 0}},
    [API_MSVCRT__TIME32] = {"msvcrt.dll", {"_time32", (uintptr_t)hook_msvcrt__time32, 0}},
    [API_MSVCRT__TIME64] = {"msvcrt.dll", {"_time64", (uintptr_t)hook_msvcrt__time64, 0}},
    [API_MSVCRT_CLOCK] = {"msvcrt.dll", {"clock", (uintptr_t)hook_msvcrt_clock, 0}},
    [API_MSVCRT_TIME] = {"msvcrt.dll", {"time", (uintptr_t)hook_msvcrt_time, 0}},
    [API_KERNEL32_IS_DEBUGGER_PRESENT] = {"kernel32.dll", {"IsDebuggerPresent", (uintptr_t)hook_kernel32_is_debugger_present, 0}},
    [API_KERNEL32_CHECK_REMOTE_DEBUGGER_PRESENT] = {"kernel32.dll", {"CheckRemoteDebuggerPresent", (uintptr_t)hook_kernel32_check_remote_debugger_present, 0}},
    [API_KERNEL32_GET_SYSTEM_INFO] = {"kernel32.dll", {"GetSystemInfo", (uintptr_t)hook_kernel32_get_system_info, 0}},
    [API_KERNEL32_GET_NATIVE_SYSTEM_INFO] = {"kernel32.dll", {"GetNativeSystemInfo", (uintptr_t)hook_kernel32_get_native_system_info, 0}},
    [API_KERNEL32_GLOBAL_MEMORY_STATUS_EX] = {"kernel32.dll", {"GlobalMemoryStatusEx", (uintptr_t)hook_kernel32_global_memory_status_ex, 0}},
    [API_KERNEL32_GET_PHYSICALLY_INSTALLED_SYSTEM_MEMORY] = {"kernel32.dll", {"GetPhysicallyInstalledSystemMemory", (uintptr_t)hook_kernel32_get_physically_installed_system_memory, 0}},
    [API_KERNEL32_GET_LOGICAL_PROCESSOR_INFORMATION] = {"kernel32.dll", {"GetLogicalProcessorInformation", (uintptr_t)hook_kernel32_get_logical_processor_information, 0}},
    [API_KERNEL32_GET_DISK_FREE_SPACE_EX_W] = {"kernel32.dll", {"GetDiskFreeSpaceExW", (uintptr_t)hook_kernel32_get_disk_free_space_ex_w, 0}},
    [API_KERNEL32_GET_DISK_FREE_SPACE_EX_A] = {"kernel32.dll", {"GetDiskFreeSpaceExA", (uintptr_t)hook_kernel32_get_disk_free_space_ex_a, 0}},
    [API_KERNEL32_GET_DISK_FREE_SPACE_W] = {"kernel32.dll", {"GetDiskFreeSpaceW", (uintptr_t)hook_kernel32_get_disk_free_space_w, 0}},
    [API_KERNEL32_GET_DISK_FREE_SPACE_A] = {"kernel32.dll", {"GetDiskFreeSpaceA", (uintptr_t)hook_kernel32_get_disk_free_space_a, 0}},
    [API_KERNEL32_IS_PROCESSOR_FEATURE_PRESENT] = {"kernel32.dll", {"IsProcessorFeaturePresent", (uintptr_t)hook_kernel32_is_processor_feature_present, 0}},
    [API_KERNELBASE_IS_DEBUGGER_PRESENT] = {"kernelbase.dll", {"IsDebuggerPresent", (uintptr_t)hook_kernelbase_is_debugger_present, 0}},
    [API_KERNELBASE_CHECK_REMOTE_DEBUGGER_PRESENT] = {"kernelbase.dll", {"CheckRemoteDebuggerPresent", (uintptr_t)hook_kernelbase_check_remote_debugger_present, 0}},
    [API_KERNELBASE_GET_SYSTEM_INFO] = {"kernelbase.dll", {"GetSystemInfo", (uintptr_t)hook_kernelbase_get_system_info, 0}},
    [API_KERNELBASE_GET_NATIVE_SYSTEM_INFO] = {"kernelbase.dll", {"GetNativeSystemInfo", (uintptr_t)hook_kernelbase_get_native_system_info, 0}},
    [API_KERNELBASE_GLOBAL_MEMORY_STATUS_EX] = {"kernelbase.dll", {"GlobalMemoryStatusEx", (uintptr_t)hook_kernelbase_global_memory_status_ex, 0}},
    [API_KERNELBASE_GET_PHYSICALLY_INSTALLED_SYSTEM_MEMORY] = {"kernelbase.dll", {"GetPhysicallyInstalledSystemMemory", (uintptr_t)hook_kernelbase_get_physically_installed_system_memory, 0}},
    [API_KERNELBASE_GET_LOGICAL_PROCESSOR_INFORMATION] = {"kernelbase.dll", {"GetLogicalProcessorInformation", (uintptr_t)hook_kernelbase_get_logical_processor_information, 0}},
    [API_KERNELBASE_GET_LOGICAL_PROCESSOR_INFORMATION_EX] = {"kernelbase.dll", {"GetLogicalProcessorInformationEx", (uintptr_t)hook_kernelbase_get_logical_processor_information_ex, 0}},
    [API_KERNELBASE_GET_DISK_FREE_SPACE_EX_W] = {"kernelbase.dll", {"GetDiskFreeSpaceExW", (uintptr_t)hook_kernelbase_get_disk_free_space_ex_w, 0}},
    [API_KERNELBASE_GET_DISK_FREE_SPACE_EX_A] = {"kernelbase.dll", {"GetDiskFreeSpaceExA", (uintptr_t)hook_kernelbase_get_disk_free_space_ex_a, 0}},
    [API_KERNELBASE_GET_DISK_FREE_SPACE_W] = {"kernelbase.dll", {"GetDiskFreeSpaceW", (uintptr_t)hook_kernelbase_get_disk_free_space_w, 0}},
    [API_KERNELBASE_GET_DISK_FREE_SPACE_A] = {"kernelbase.dll", {"GetDiskFreeSpaceA", (uintptr_t)hook_kernelbase_get_disk_free_space_a, 0}},
    [API_KERNELBASE_IS_PROCESSOR_FEATURE_PRESENT] = {"kernelbase.dll", {"IsProcessorFeaturePresent", (uintptr_t)hook_kernelbase_is_processor_feature_present, 0}},
    [API_NTDLL_NT_QUERY_INFORMATION_PROCESS] = {"ntdll.dll", {"NtQueryInformationProcess", (uintptr_t)hook_ntdll_nt_query_information_process, 0}},
    [API_NTDLL_NT_QUERY_SYSTEM_INFORMATION] = {"ntdll.dll", {"NtQuerySystemInformation", (uintptr_t)hook_ntdll_nt_query_system_information, 0}},
    [API_NTDLL_NT_QUERY_SYSTEM_INFORMATION_EX] = {"ntdll.dll", {"NtQuerySystemInformationEx", (uintptr_t)hook_ntdll_nt_query_system_information_ex, 0}},
    [API_USER32_ENUM_DISPLAY_DEVICES_W] = {"user32.dll", {"EnumDisplayDevicesW", (uintptr_t)hook_user32_enum_display_devices_w, 0}},
    [API_USER32_ENUM_DISPLAY_DEVICES_A] = {"user32.dll", {"EnumDisplayDevicesA", (uintptr_t)hook_user32_enum_display_devices_a, 0}},
    [API_COMBASE_CO_CREATE_INSTANCE] = {"combase.dll", {"CoCreateInstance", (uintptr_t)hook_combase_co_create_instance, 0}},
    [API_COMBASE_CO_CREATE_INSTANCE_EX] = {"combase.dll", {"CoCreateInstanceEx", (uintptr_t)hook_combase_co_create_instance_ex, 0}},
    [API_DXGI_CREATE_DXGI_FACTORY] = {"dxgi.dll", {"CreateDXGIFactory", (uintptr_t)hook_dxgi_create_dxgi_factory, 0}},
    [API_DXGI_CREATE_DXGI_FACTORY1] = {"dxgi.dll", {"CreateDXGIFactory1", (uintptr_t)hook_dxgi_create_dxgi_factory1, 0}},
    [API_DXGI_CREATE_DXGI_FACTORY2] = {"dxgi.dll", {"CreateDXGIFactory2", (uintptr_t)hook_dxgi_create_dxgi_factory2, 0}},
};

/* ---------------------------------------------------------------- 静态方法登记与直接匹配（docs/api.md#方法绑定与地址查询） */

/* 静态方法数组由所属模块拥有；初始化登记，匹配与卸载通知借用至进程结束。 */
static struct { api_binding_t *methods; size_t count; } api_method_sets[4]; /* WMI、DXGI、WoW64 memory、WoW64 handlers。 */
static size_t api_method_set_count;

/* 初始化登记，仅借用数组，不复制绑定或建立第二份地址索引。 */
void api_register_methods(api_binding_t *methods, size_t count)
{
    api_method_sets[api_method_set_count].methods = methods;
    api_method_sets[api_method_set_count].count = count;
    api_method_set_count++;
}

typedef struct api_method_alias {
    api_binding_t binding;
    struct api_method_alias *next; /* 发布后不变；存储进程期有效。 */
} api_method_alias_t;
static _Atomic(api_method_alias_t *) api_method_aliases;

/* 只串行化方法元数据写者；锁内没有系统调用、分配或 guest 访问。 */
static atomic_flag api_method_write_lock = ATOMIC_FLAG_INIT;
static void method_write_acquire(void)
{
    while (atomic_flag_test_and_set_explicit(&api_method_write_lock, memory_order_acquire))
        YieldProcessor();
}
static void method_write_release(void)
{
    atomic_flag_clear_explicit(&api_method_write_lock, memory_order_release);
}

void api_bind_method(api_binding_t *method, gaddr_t target)
{
    api_method_alias_t *created = NULL;
    for (;;) {
        method_write_acquire();
        gaddr_t bound = atomic_load_explicit(&method->target, memory_order_relaxed);
        api_method_alias_t *head = atomic_load_explicit(&api_method_aliases, memory_order_relaxed);
        api_method_alias_t *available = NULL;
        bool found = bound == target;
        for (api_method_alias_t *item = head; item != NULL; item = item->next) {
            if (item->binding.hook != method->hook || item->binding.name != method->name)
                continue;
            gaddr_t address = atomic_load_explicit(&item->binding.target, memory_order_relaxed);
            found |= address == target;
            if (address == 0)
                available = item;
        }
        if (!found && bound == 0) {
            atomic_store_explicit(&method->target, target, memory_order_release);
            found = true;
        }
        if (!found && available != NULL) {
            atomic_store_explicit(&available->binding.target, target, memory_order_release);
            found = true;
        }
        if (found) {
            method_write_release();
            if (created != NULL)
                common_free(created);
            return;
        }
        if (created != NULL) {
            created->next = head;
            atomic_store_explicit(&api_method_aliases, created, memory_order_release);
            method_write_release();
            return;
        }
        method_write_release();
        created = common_alloc(sizeof(*created));
        created->binding = (api_binding_t){method->name, method->hook, target};
    }
}

const api_binding_t *api_match(gaddr_t target)
{
    for (size_t i = 0; i < API_EXPORT_COUNT; i++) {
        gaddr_t bound = atomic_load_explicit(&api_exports[i].binding.target, memory_order_acquire);
        if (bound != 0 && bound == target)
            return &api_exports[i].binding;
    }
    for (size_t s = 0; s < api_method_set_count; s++)
        for (size_t i = 0; i < api_method_sets[s].count; i++) {
            gaddr_t bound = atomic_load_explicit(&api_method_sets[s].methods[i].target, memory_order_acquire);
            if (bound != 0 && bound == target)
                return &api_method_sets[s].methods[i];
        }
    for (api_method_alias_t *item = atomic_load_explicit(&api_method_aliases, memory_order_acquire);
         item != NULL; item = item->next) {
        gaddr_t bound = atomic_load_explicit(&item->binding.target, memory_order_acquire);
        if (bound != 0 && bound == target)
            return &item->binding;
    }
    return NULL;
}

/* ---------------------------------------------------------------- DLL 通知（docs/api.md#实际卸载与登记资源） */

/* LdrRegisterDllNotification 的数据布局（https://learn.microsoft.com/en-us/windows/win32/devnotes/ldrdllnotification）。 */
typedef struct api_dll_notification {
    ULONG flags;
    const UNICODE_STRING *full_name;
    const UNICODE_STRING *base_name;
    PVOID base;
    ULONG size;
} api_dll_notification_t;

enum { API_DLL_LOADED = 1, API_DLL_UNLOADED = 2 };

typedef VOID(CALLBACK *api_dll_callback_t)(ULONG reason, const api_dll_notification_t *data, PVOID context);
typedef NTSTATUS(NTAPI *api_register_notification_t)(ULONG flags, api_dll_callback_t callback, PVOID context,
                                                    PVOID *cookie);

/* 模块名比较：注册名为小写 ASCII，通知名为 UTF-16，按 ASCII 忽略大小写。 */
static bool module_name_equal(const char *name, const UNICODE_STRING *base_name)
{
    size_t length = base_name->Length / sizeof(WCHAR);
    for (size_t i = 0; i < length; i++) {
        WCHAR c = base_name->Buffer[i];
        if (c >= L'A' && c <= L'Z')
            c = (WCHAR)(c - L'A' + L'a');
        if (name[i] == '\0' || (WCHAR)(unsigned char)name[i] != c)
            return false;
    }
    return name[length] == '\0';
}

/* 实际导出目录决定本次入口；静态清单只决定哪些名字有内置 HOOK。 */
static void module_bind(const char *module, uintptr_t base)
{
    for (size_t i = 0; i < API_EXPORT_COUNT; i++) {
        if (strcmp(api_exports[i].module, module) != 0 ||
            atomic_load_explicit(&api_exports[i].binding.target, memory_order_acquire) != 0)
            continue;
        gaddr_t target = 0;
        if (pe_export_lookup(base, api_exports[i].binding.name, &target))
            atomic_store_explicit(&api_exports[i].binding.target, target, memory_order_release);
    }
}

static void unbind_range(api_binding_t *b, gaddr_t base, size_t size)
{
    gaddr_t target = atomic_load_explicit(&b->target, memory_order_relaxed);
    if (target - base < size)
        atomic_store_explicit(&b->target, 0, memory_order_release);
}

static VOID CALLBACK api_dll_notification(ULONG reason, const api_dll_notification_t *data, PVOID context)
{
    switch (reason) {
    case API_DLL_LOADED:
        for (size_t i = 0; i < API_EXPORT_COUNT; i++) {
            if (module_name_equal(api_exports[i].module, data->base_name)) {
                module_bind(api_exports[i].module, (uintptr_t)data->base);
                break;
            }
        }
        return;
    case API_DLL_UNLOADED:
        for (size_t i = 0; i < API_EXPORT_COUNT; i++)
            unbind_range(&api_exports[i].binding, (gaddr_t)data->base, data->size);
        method_write_acquire();
        for (size_t s = 0; s < api_method_set_count; s++)
            for (size_t i = 0; i < api_method_sets[s].count; i++)
                unbind_range(&api_method_sets[s].methods[i], (gaddr_t)data->base, data->size);
        for (api_method_alias_t *item = atomic_load_explicit(&api_method_aliases, memory_order_acquire);
             item != NULL; item = item->next)
            unbind_range(&item->binding, (gaddr_t)data->base, data->size);
        method_write_release();
        call_forget((gaddr_t)data->base, data->size);
        return;
    }
}

void api_init(void)
{
    common_errors_t saved = common_errors_save();
    /* 先登记通知再遍历：两者之间装载的模块由通知填表。cookie 无消费者，登记进程期有效、不撤销。 */
    api_register_notification_t register_notification =
        (api_register_notification_t)(void *)GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "LdrRegisterDllNotification");
    PVOID cookie = NULL;
    NTSTATUS status = register_notification(0, api_dll_notification, NULL, &cookie);
    if (status != 0)
        common_failure_fatal(&(common_failure_t){.operation = "LdrRegisterDllNotification", .status = (uint32_t)status});
    for (size_t i = 0; i < API_EXPORT_COUNT; i++) {
        HMODULE module = GetModuleHandleA(api_exports[i].module);
        if (module != NULL) /* 未装载：由装载通知填表 */
            module_bind(api_exports[i].module, (uintptr_t)module);
    }
    common_errors_restore(saved);
}
