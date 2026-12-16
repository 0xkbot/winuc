/* api：导出解析、内置导出绑定、直接匹配与 DLL 通知。契约见 docs/api.md。 */
#include "api_int.h"
#include "backend/runtime/syscall.h"

static api_export_t api_exports[API_EXPORT_COUNT];
/* Unicorn 公开头的 platform.h 定义未使用的 static 函数；只对第三方头屏蔽该告警（同 runtime_int.h）。 */
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunused-function"
#include "backend/runtime/runtime.h"
#pragma clang diagnostic pop
#include "backend/memory/memory.h"
#include "backend/trace/trace.h"
#include <stdlib.h>
#include <psapi.h>
#include "backend/handlers/thread.h"
#include "backend/handlers/process.h"
#include "backend/handlers/h_time.h"
#include "backend/handlers/registry.h"
#include "backend/handlers/device.h"
#include "backend/handlers/volume.h"
#include "backend/handlers/system.h"
#include "backend/handlers/display.h"
#include "backend/handlers/ui.h"
#include "backend/handlers/crypto.h"

/* UI 自动确认入口；行为与原生回调时序见 docs/handlers/ui.md。 */
static int WINAPI hook_user32_message_box_a(HWND owner, LPCSTR text, LPCSTR caption, UINT type)
{
    return ui_message_box_a(&api_exports[API_USER32_MESSAGE_BOX_A].binding, owner, text, caption, type);
}

static int WINAPI hook_user32_message_box_ex_a(HWND owner, LPCSTR text, LPCSTR caption, UINT type, WORD language)
{
    return ui_message_box_ex_a(&api_exports[API_USER32_MESSAGE_BOX_EX_A].binding, owner, text, caption, type, language);
}

static int WINAPI hook_user32_message_box_timeout_a(HWND owner, LPCSTR text, LPCSTR caption, UINT type, WORD language, DWORD timeout)
{
    return ui_message_box_timeout_a(&api_exports[API_USER32_MESSAGE_BOX_TIMEOUT_A].binding, owner, text, caption, type, language, timeout);
}

static int WINAPI hook_user32_message_box_indirect_a(const MSGBOXPARAMSA *parameters)
{
    return ui_message_box_indirect_a(&api_exports[API_USER32_MESSAGE_BOX_INDIRECT_A].binding, parameters);
}

static INT_PTR WINAPI hook_user32_dialog_box_param_a(HINSTANCE instance, LPCSTR template_name, HWND owner, DLGPROC procedure, LPARAM parameter)
{
    return ui_dialog_box_param_a(&api_exports[API_USER32_DIALOG_BOX_PARAM_A].binding, instance, template_name, owner, procedure, parameter);
}

static INT_PTR WINAPI hook_user32_dialog_box_indirect_param_a(HINSTANCE instance, LPCDLGTEMPLATE template_name, HWND owner, DLGPROC procedure, LPARAM parameter)
{
    return ui_dialog_box_indirect_param_a(&api_exports[API_USER32_DIALOG_BOX_INDIRECT_PARAM_A].binding, instance, template_name, owner, procedure, parameter);
}

static int WINAPI hook_user32_message_box_w(HWND owner, LPCWSTR text, LPCWSTR caption, UINT type)
{
    return ui_message_box_w(&api_exports[API_USER32_MESSAGE_BOX_W].binding, owner, text, caption, type);
}

static int WINAPI hook_user32_message_box_ex_w(HWND owner, LPCWSTR text, LPCWSTR caption, UINT type, WORD language)
{
    return ui_message_box_ex_w(&api_exports[API_USER32_MESSAGE_BOX_EX_W].binding, owner, text, caption, type, language);
}

static int WINAPI hook_user32_message_box_timeout_w(HWND owner, LPCWSTR text, LPCWSTR caption, UINT type, WORD language, DWORD timeout)
{
    return ui_message_box_timeout_w(&api_exports[API_USER32_MESSAGE_BOX_TIMEOUT_W].binding, owner, text, caption, type, language, timeout);
}

static int WINAPI hook_user32_message_box_indirect_w(const MSGBOXPARAMSW *parameters)
{
    return ui_message_box_indirect_w(&api_exports[API_USER32_MESSAGE_BOX_INDIRECT_W].binding, parameters);
}

static INT_PTR WINAPI hook_user32_dialog_box_param_w(HINSTANCE instance, LPCWSTR template_name, HWND owner, DLGPROC procedure, LPARAM parameter)
{
    return ui_dialog_box_param_w(&api_exports[API_USER32_DIALOG_BOX_PARAM_W].binding, instance, template_name, owner, procedure, parameter);
}

static INT_PTR WINAPI hook_user32_dialog_box_indirect_param_w(HINSTANCE instance, LPCDLGTEMPLATE template_name, HWND owner, DLGPROC procedure, LPARAM parameter)
{
    return ui_dialog_box_indirect_param_w(&api_exports[API_USER32_DIALOG_BOX_INDIRECT_PARAM_W].binding, instance, template_name, owner, procedure, parameter);
}

static HRESULT WINAPI hook_comctl32_task_dialog(HWND owner, HINSTANCE instance, PCWSTR title, PCWSTR instruction, PCWSTR content, TASKDIALOG_COMMON_BUTTON_FLAGS buttons, PCWSTR icon, int *button)
{
    return ui_task_dialog(&api_exports[API_COMCTL32_TASK_DIALOG].binding, owner, instance, title, instruction, content, buttons, icon, button);
}

static HRESULT WINAPI hook_comctl32_task_dialog_indirect(const TASKDIALOGCONFIG *config, int *button, int *radio, BOOL *verification)
{
    return ui_task_dialog_indirect(&api_exports[API_COMCTL32_TASK_DIALOG_INDIRECT].binding, config, button, radio, verification);
}

/* SystemFunction033沿平台契约复用真实系统加密入口，见docs/handlers/crypto.md。 */
static NTSTATUS WINAPI hook_advapi32_system_function033(crypto_ustring_t *data, const crypto_ustring_t *key)
{
    return crypto_system_function033(&api_exports[API_ADVAPI32_SYSTEM_FUNCTION033].binding, data, key);
}

static NTSTATUS WINAPI hook_cryptsp_system_function033(crypto_ustring_t *data, const crypto_ustring_t *key)
{
    return crypto_system_function033(&api_exports[API_CRYPTSP_SYSTEM_FUNCTION033].binding, data, key);
}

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


static BOOL WINAPI hook_kernel32_write_process_memory(HANDLE process, LPVOID address,
    LPCVOID buffer, SIZE_T size, SIZE_T *written)
{
    return memory_write_process_memory(&api_exports[API_KERNEL32_WRITE_PROCESS_MEMORY].binding,
        process, address, buffer, size, written);
}

static BOOL WINAPI hook_kernelbase_write_process_memory(HANDLE process, LPVOID address,
    LPCVOID buffer, SIZE_T size, SIZE_T *written)
{
    return memory_write_process_memory(&api_exports[API_KERNELBASE_WRITE_PROCESS_MEMORY].binding,
        process, address, buffer, size, written);
}

static NTSTATUS NTAPI hook_ntdll_nt_write_virtual_memory(HANDLE process, PVOID address,
    PVOID buffer, SIZE_T size, PSIZE_T written)
{
    return memory_nt_write_virtual_memory(&api_exports[API_NTDLL_NT_WRITE_VIRTUAL_MEMORY].binding,
        process, address, buffer, size, written);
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

/* 自定义syscall入口仅提取参数，仍调用同一真实原型handler。 */
static NTSTATUS NTAPI hook_ntdll_nt_write_virtual_memory_syscall(SYSCALL_PARAMETERS)
{
    return hook_ntdll_nt_write_virtual_memory(SYSCALL_ARG(HANDLE, 0), SYSCALL_ARG(PVOID, 1),
        SYSCALL_ARG(PVOID, 2), SYSCALL_ARG(SIZE_T, 3), SYSCALL_ARG(PSIZE_T, 4));
}

static NTSTATUS NTAPI hook_ntdll_nt_allocate_virtual_memory_syscall(SYSCALL_PARAMETERS)
{
    return hook_ntdll_nt_allocate_virtual_memory(SYSCALL_ARG(HANDLE, 0), SYSCALL_ARG(PVOID *, 1), SYSCALL_ARG(ULONG_PTR, 2), SYSCALL_ARG(PSIZE_T, 3), SYSCALL_ARG(ULONG, 4), SYSCALL_ARG(ULONG, 5));
}
static NTSTATUS NTAPI hook_ntdll_nt_allocate_virtual_memory_ex_syscall(SYSCALL_PARAMETERS)
{
    return hook_ntdll_nt_allocate_virtual_memory_ex(SYSCALL_ARG(HANDLE, 0), SYSCALL_ARG(PVOID *, 1), SYSCALL_ARG(PSIZE_T, 2), SYSCALL_ARG(ULONG, 3), SYSCALL_ARG(ULONG, 4), SYSCALL_ARG(MEM_EXTENDED_PARAMETER *, 5), SYSCALL_ARG(ULONG, 6));
}
static NTSTATUS NTAPI hook_ntdll_nt_protect_virtual_memory_syscall(SYSCALL_PARAMETERS)
{
    return hook_ntdll_nt_protect_virtual_memory(SYSCALL_ARG(HANDLE, 0), SYSCALL_ARG(PVOID *, 1), SYSCALL_ARG(PSIZE_T, 2), SYSCALL_ARG(ULONG, 3), SYSCALL_ARG(PULONG, 4));
}
static NTSTATUS NTAPI hook_ntdll_nt_free_virtual_memory_syscall(SYSCALL_PARAMETERS)
{
    return hook_ntdll_nt_free_virtual_memory(SYSCALL_ARG(HANDLE, 0), SYSCALL_ARG(PVOID *, 1), SYSCALL_ARG(PSIZE_T, 2), SYSCALL_ARG(ULONG, 3));
}
static NTSTATUS NTAPI hook_ntdll_nt_query_virtual_memory_syscall(SYSCALL_PARAMETERS)
{
    return hook_ntdll_nt_query_virtual_memory(SYSCALL_ARG(HANDLE, 0), SYSCALL_ARG(PVOID, 1), SYSCALL_ARG(MEMORY_INFORMATION_CLASS, 2), SYSCALL_ARG(PVOID, 3), SYSCALL_ARG(SIZE_T, 4), SYSCALL_ARG(PSIZE_T, 5));
}
static NTSTATUS NTAPI hook_ntdll_nt_map_view_of_section_syscall(SYSCALL_PARAMETERS)
{
    return hook_ntdll_nt_map_view_of_section(SYSCALL_ARG(HANDLE, 0), SYSCALL_ARG(HANDLE, 1), SYSCALL_ARG(PVOID *, 2), SYSCALL_ARG(ULONG_PTR, 3), SYSCALL_ARG(SIZE_T, 4), SYSCALL_ARG(PLARGE_INTEGER, 5), SYSCALL_ARG(PSIZE_T, 6), SYSCALL_ARG(ULONG, 7), SYSCALL_ARG(ULONG, 8), SYSCALL_ARG(ULONG, 9));
}
static NTSTATUS NTAPI hook_ntdll_nt_map_view_of_section_ex_syscall(SYSCALL_PARAMETERS)
{
    return hook_ntdll_nt_map_view_of_section_ex(SYSCALL_ARG(HANDLE, 0), SYSCALL_ARG(HANDLE, 1), SYSCALL_ARG(PVOID *, 2), SYSCALL_ARG(PLARGE_INTEGER, 3), SYSCALL_ARG(PSIZE_T, 4), SYSCALL_ARG(ULONG, 5), SYSCALL_ARG(ULONG, 6), SYSCALL_ARG(MEM_EXTENDED_PARAMETER *, 7), SYSCALL_ARG(ULONG, 8));
}
static NTSTATUS NTAPI hook_ntdll_nt_unmap_view_of_section_syscall(SYSCALL_PARAMETERS)
{
    return hook_ntdll_nt_unmap_view_of_section(SYSCALL_ARG(HANDLE, 0), SYSCALL_ARG(PVOID, 1));
}
static NTSTATUS NTAPI hook_ntdll_nt_unmap_view_of_section_ex_syscall(SYSCALL_PARAMETERS)
{
    return hook_ntdll_nt_unmap_view_of_section_ex(SYSCALL_ARG(HANDLE, 0), SYSCALL_ARG(PVOID, 1), SYSCALL_ARG(ULONG, 2));
}
static NTSTATUS NTAPI hook_ntdll_nt_create_thread_ex_syscall(SYSCALL_PARAMETERS)
{
    return hook_ntdll_nt_create_thread_ex(SYSCALL_ARG(PHANDLE, 0), SYSCALL_ARG(ACCESS_MASK, 1), SYSCALL_ARG(POBJECT_ATTRIBUTES, 2), SYSCALL_ARG(HANDLE, 3), SYSCALL_ARG(thread_start_t, 4), SYSCALL_ARG(PVOID, 5), SYSCALL_ARG(ULONG, 6), SYSCALL_ARG(SIZE_T, 7), SYSCALL_ARG(SIZE_T, 8), SYSCALL_ARG(SIZE_T, 9), SYSCALL_ARG(struct _PS_ATTRIBUTE_LIST *, 10));
}
static NTSTATUS NTAPI hook_ntdll_nt_suspend_thread_syscall(SYSCALL_PARAMETERS)
{
    return hook_ntdll_nt_suspend_thread(SYSCALL_ARG(HANDLE, 0), SYSCALL_ARG(PULONG, 1));
}
static NTSTATUS NTAPI hook_ntdll_nt_resume_thread_syscall(SYSCALL_PARAMETERS)
{
    return hook_ntdll_nt_resume_thread(SYSCALL_ARG(HANDLE, 0), SYSCALL_ARG(PULONG, 1));
}
static NTSTATUS NTAPI hook_ntdll_nt_get_context_thread_syscall(SYSCALL_PARAMETERS)
{
    return hook_ntdll_nt_get_context_thread(SYSCALL_ARG(HANDLE, 0), SYSCALL_ARG(PCONTEXT, 1));
}
static NTSTATUS NTAPI hook_ntdll_nt_set_context_thread_syscall(SYSCALL_PARAMETERS)
{
    return hook_ntdll_nt_set_context_thread(SYSCALL_ARG(HANDLE, 0), SYSCALL_ARG(PCONTEXT, 1));
}
static NTSTATUS NTAPI hook_ntdll_nt_delay_execution_syscall(SYSCALL_PARAMETERS)
{
    return hook_ntdll_nt_delay_execution(SYSCALL_ARG(BOOLEAN, 0), SYSCALL_ARG(PLARGE_INTEGER, 1));
}
static NTSTATUS NTAPI hook_ntdll_nt_query_system_time_syscall(SYSCALL_PARAMETERS)
{
    return hook_ntdll_nt_query_system_time(SYSCALL_ARG(PLARGE_INTEGER, 0));
}
static NTSTATUS NTAPI hook_ntdll_nt_query_performance_counter_syscall(SYSCALL_PARAMETERS)
{
    return hook_ntdll_nt_query_performance_counter(SYSCALL_ARG(PLARGE_INTEGER, 0), SYSCALL_ARG(PLARGE_INTEGER, 1));
}
static NTSTATUS NTAPI hook_ntdll_nt_query_information_process_syscall(SYSCALL_PARAMETERS)
{
    return hook_ntdll_nt_query_information_process(SYSCALL_ARG(HANDLE, 0), SYSCALL_ARG(PROCESSINFOCLASS, 1), SYSCALL_ARG(PVOID, 2), SYSCALL_ARG(ULONG, 3), SYSCALL_ARG(PULONG, 4));
}
static NTSTATUS NTAPI hook_ntdll_nt_query_system_information_syscall(SYSCALL_PARAMETERS)
{
    return hook_ntdll_nt_query_system_information(SYSCALL_ARG(SYSTEM_INFORMATION_CLASS, 0), SYSCALL_ARG(PVOID, 1), SYSCALL_ARG(ULONG, 2), SYSCALL_ARG(PULONG, 3));
}
static NTSTATUS NTAPI hook_ntdll_nt_query_system_information_ex_syscall(SYSCALL_PARAMETERS)
{
    return hook_ntdll_nt_query_system_information_ex(SYSCALL_ARG(SYSTEM_INFORMATION_CLASS, 0), SYSCALL_ARG(PVOID, 1), SYSCALL_ARG(ULONG, 2), SYSCALL_ARG(PVOID, 3), SYSCALL_ARG(ULONG, 4), SYSCALL_ARG(PULONG, 5));
}
static NTSTATUS NTAPI hook_ntdll_nt_query_value_key_syscall(SYSCALL_PARAMETERS)
{
    return hook_ntdll_nt_query_value_key(SYSCALL_ARG(HANDLE, 0), SYSCALL_ARG(PUNICODE_STRING, 1), SYSCALL_ARG(ULONG, 2), SYSCALL_ARG(PVOID, 3), SYSCALL_ARG(ULONG, 4), SYSCALL_ARG(PULONG, 5));
}
static NTSTATUS NTAPI hook_ntdll_nt_device_io_control_file_syscall(SYSCALL_PARAMETERS)
{
    return hook_ntdll_nt_device_io_control_file(SYSCALL_ARG(HANDLE, 0), SYSCALL_ARG(HANDLE, 1), SYSCALL_ARG(device_io_apc_t, 2), SYSCALL_ARG(PVOID, 3), SYSCALL_ARG(PIO_STATUS_BLOCK, 4), SYSCALL_ARG(ULONG, 5), SYSCALL_ARG(PVOID, 6), SYSCALL_ARG(ULONG, 7), SYSCALL_ARG(PVOID, 8), SYSCALL_ARG(ULONG, 9));
}
static NTSTATUS NTAPI hook_ntdll_nt_query_volume_information_file_syscall(SYSCALL_PARAMETERS)
{
    return hook_ntdll_nt_query_volume_information_file(SYSCALL_ARG(HANDLE, 0), SYSCALL_ARG(PIO_STATUS_BLOCK, 1), SYSCALL_ARG(PVOID, 2), SYSCALL_ARG(ULONG, 3), SYSCALL_ARG(ULONG, 4));
}

#define API_EXPORT_BINDINGS(X) \
    X(API_KERNEL32_GET_ACTIVE_PROCESSOR_COUNT, "kernel32.dll", "GetActiveProcessorCount", hook_kernel32_get_active_processor_count, 0) \
    X(API_KERNELBASE_GET_ACTIVE_PROCESSOR_COUNT, "kernelbase.dll", "GetActiveProcessorCount", hook_kernelbase_get_active_processor_count, 0) \
    X(API_KERNEL32_GET_MAXIMUM_PROCESSOR_COUNT, "kernel32.dll", "GetMaximumProcessorCount", hook_kernel32_get_maximum_processor_count, 0) \
    X(API_KERNELBASE_GET_MAXIMUM_PROCESSOR_COUNT, "kernelbase.dll", "GetMaximumProcessorCount", hook_kernelbase_get_maximum_processor_count, 0) \
    X(API_KERNEL32_GET_ACTIVE_PROCESSOR_GROUP_COUNT, "kernel32.dll", "GetActiveProcessorGroupCount", hook_kernel32_get_active_processor_group_count, 0) \
    X(API_KERNELBASE_GET_ACTIVE_PROCESSOR_GROUP_COUNT, "kernelbase.dll", "GetActiveProcessorGroupCount", hook_kernelbase_get_active_processor_group_count, 0) \
    X(API_KERNEL32_GET_MAXIMUM_PROCESSOR_GROUP_COUNT, "kernel32.dll", "GetMaximumProcessorGroupCount", hook_kernel32_get_maximum_processor_group_count, 0) \
    X(API_KERNELBASE_GET_MAXIMUM_PROCESSOR_GROUP_COUNT, "kernelbase.dll", "GetMaximumProcessorGroupCount", hook_kernelbase_get_maximum_processor_group_count, 0) \
    X(API_KERNEL32_GET_PROCESS_AFFINITY_MASK, "kernel32.dll", "GetProcessAffinityMask", hook_kernel32_get_process_affinity_mask, 0) \
    X(API_KERNELBASE_GET_PROCESS_AFFINITY_MASK, "kernelbase.dll", "GetProcessAffinityMask", hook_kernelbase_get_process_affinity_mask, 0) \
    X(API_KERNEL32_GET_SYSTEM_CPU_SET_INFORMATION, "kernel32.dll", "GetSystemCpuSetInformation", hook_kernel32_get_system_cpu_set_information, 0) \
    X(API_KERNELBASE_GET_SYSTEM_CPU_SET_INFORMATION, "kernelbase.dll", "GetSystemCpuSetInformation", hook_kernelbase_get_system_cpu_set_information, 0) \
    X(API_KERNEL32_GLOBAL_MEMORY_STATUS, "kernel32.dll", "GlobalMemoryStatus", hook_kernel32_global_memory_status, 0) \
    X(API_KERNELBASE_GLOBAL_MEMORY_STATUS, "kernelbase.dll", "GlobalMemoryStatus", hook_kernelbase_global_memory_status, 0) \
    X(API_SETUPAPI_SETUP_DI_GET_DEVICE_REGISTRY_PROPERTY_W, "setupapi.dll", "SetupDiGetDeviceRegistryPropertyW", hook_setupapi_setup_di_get_device_registry_property_w, 0) \
    X(API_SETUPAPI_SETUP_DI_GET_DEVICE_REGISTRY_PROPERTY_A, "setupapi.dll", "SetupDiGetDeviceRegistryPropertyA", hook_setupapi_setup_di_get_device_registry_property_a, 0) \
    X(API_SETUPAPI_SETUP_DI_GET_DEVICE_PROPERTY_W, "setupapi.dll", "SetupDiGetDevicePropertyW", hook_setupapi_setup_di_get_device_property_w, 0) \
    X(API_SETUPAPI_SETUP_DI_GET_DEVICE_INSTANCE_ID_W, "setupapi.dll", "SetupDiGetDeviceInstanceIdW", hook_setupapi_setup_di_get_device_instance_id_w, 0) \
    X(API_SETUPAPI_SETUP_DI_GET_DEVICE_INSTANCE_ID_A, "setupapi.dll", "SetupDiGetDeviceInstanceIdA", hook_setupapi_setup_di_get_device_instance_id_a, 0) \
    X(API_ADVAPI32_REG_QUERY_VALUE_EX_W, "advapi32.dll", "RegQueryValueExW", hook_advapi32_reg_query_value_ex_w, 0) \
    X(API_KERNELBASE_REG_QUERY_VALUE_EX_W, "kernelbase.dll", "RegQueryValueExW", hook_kernelbase_reg_query_value_ex_w, 0) \
    X(API_ADVAPI32_REG_QUERY_VALUE_EX_A, "advapi32.dll", "RegQueryValueExA", hook_advapi32_reg_query_value_ex_a, 0) \
    X(API_KERNELBASE_REG_QUERY_VALUE_EX_A, "kernelbase.dll", "RegQueryValueExA", hook_kernelbase_reg_query_value_ex_a, 0) \
    X(API_ADVAPI32_REG_GET_VALUE_W, "advapi32.dll", "RegGetValueW", hook_advapi32_reg_get_value_w, 0) \
    X(API_KERNELBASE_REG_GET_VALUE_W, "kernelbase.dll", "RegGetValueW", hook_kernelbase_reg_get_value_w, 0) \
    X(API_ADVAPI32_REG_GET_VALUE_A, "advapi32.dll", "RegGetValueA", hook_advapi32_reg_get_value_a, 0) \
    X(API_KERNELBASE_REG_GET_VALUE_A, "kernelbase.dll", "RegGetValueA", hook_kernelbase_reg_get_value_a, 0) \
    X(API_ADVAPI32_REG_ENUM_VALUE_W, "advapi32.dll", "RegEnumValueW", hook_advapi32_reg_enum_value_w, 0) \
    X(API_KERNELBASE_REG_ENUM_VALUE_W, "kernelbase.dll", "RegEnumValueW", hook_kernelbase_reg_enum_value_w, 0) \
    X(API_ADVAPI32_REG_ENUM_VALUE_A, "advapi32.dll", "RegEnumValueA", hook_advapi32_reg_enum_value_a, 0) \
    X(API_KERNELBASE_REG_ENUM_VALUE_A, "kernelbase.dll", "RegEnumValueA", hook_kernelbase_reg_enum_value_a, 0) \
    X(API_NTDLL_NT_QUERY_VALUE_KEY, "ntdll.dll", "NtQueryValueKey", hook_ntdll_nt_query_value_key, hook_ntdll_nt_query_value_key_syscall) \
    X(API_KERNEL32_DEVICE_IO_CONTROL, "kernel32.dll", "DeviceIoControl", hook_kernel32_device_io_control, 0) \
    X(API_KERNELBASE_DEVICE_IO_CONTROL, "kernelbase.dll", "DeviceIoControl", hook_kernelbase_device_io_control, 0) \
    X(API_NTDLL_NT_DEVICE_IO_CONTROL_FILE, "ntdll.dll", "NtDeviceIoControlFile", hook_ntdll_nt_device_io_control_file, hook_ntdll_nt_device_io_control_file_syscall) \
    X(API_NTDLL_NT_QUERY_VOLUME_INFORMATION_FILE, "ntdll.dll", "NtQueryVolumeInformationFile", hook_ntdll_nt_query_volume_information_file, hook_ntdll_nt_query_volume_information_file_syscall) \
    X(API_KERNEL32_VIRTUAL_ALLOC, "kernel32.dll", "VirtualAlloc", hook_kernel32_virtual_alloc, 0) \
    X(API_KERNEL32_VIRTUAL_ALLOC_EX, "kernel32.dll", "VirtualAllocEx", hook_kernel32_virtual_alloc_ex, 0) \
    X(API_KERNEL32_VIRTUAL_ALLOC_EX_NUMA, "kernel32.dll", "VirtualAllocExNuma", hook_kernel32_virtual_alloc_ex_numa, 0) \
    X(API_KERNEL32_VIRTUAL_PROTECT, "kernel32.dll", "VirtualProtect", hook_kernel32_virtual_protect, 0) \
    X(API_KERNEL32_VIRTUAL_PROTECT_EX, "kernel32.dll", "VirtualProtectEx", hook_kernel32_virtual_protect_ex, 0) \
    X(API_KERNEL32_VIRTUAL_FREE, "kernel32.dll", "VirtualFree", hook_kernel32_virtual_free, 0) \
    X(API_KERNEL32_VIRTUAL_FREE_EX, "kernel32.dll", "VirtualFreeEx", hook_kernel32_virtual_free_ex, 0) \
    X(API_KERNEL32_VIRTUAL_QUERY, "kernel32.dll", "VirtualQuery", hook_kernel32_virtual_query, 0) \
    X(API_KERNEL32_VIRTUAL_QUERY_EX, "kernel32.dll", "VirtualQueryEx", hook_kernel32_virtual_query_ex, 0) \
    X(API_KERNEL32_WRITE_PROCESS_MEMORY, "kernel32.dll", "WriteProcessMemory", hook_kernel32_write_process_memory, 0) \
    X(API_KERNELBASE_VIRTUAL_ALLOC, "kernelbase.dll", "VirtualAlloc", hook_kernelbase_virtual_alloc, 0) \
    X(API_KERNELBASE_VIRTUAL_ALLOC_EX, "kernelbase.dll", "VirtualAllocEx", hook_kernelbase_virtual_alloc_ex, 0) \
    X(API_KERNELBASE_VIRTUAL_ALLOC_EX_NUMA, "kernelbase.dll", "VirtualAllocExNuma", hook_kernelbase_virtual_alloc_ex_numa, 0) \
    X(API_KERNELBASE_VIRTUAL_PROTECT, "kernelbase.dll", "VirtualProtect", hook_kernelbase_virtual_protect, 0) \
    X(API_KERNELBASE_VIRTUAL_PROTECT_EX, "kernelbase.dll", "VirtualProtectEx", hook_kernelbase_virtual_protect_ex, 0) \
    X(API_KERNELBASE_VIRTUAL_FREE, "kernelbase.dll", "VirtualFree", hook_kernelbase_virtual_free, 0) \
    X(API_KERNELBASE_VIRTUAL_FREE_EX, "kernelbase.dll", "VirtualFreeEx", hook_kernelbase_virtual_free_ex, 0) \
    X(API_KERNELBASE_VIRTUAL_QUERY, "kernelbase.dll", "VirtualQuery", hook_kernelbase_virtual_query, 0) \
    X(API_KERNELBASE_VIRTUAL_QUERY_EX, "kernelbase.dll", "VirtualQueryEx", hook_kernelbase_virtual_query_ex, 0) \
    X(API_KERNELBASE_WRITE_PROCESS_MEMORY, "kernelbase.dll", "WriteProcessMemory", hook_kernelbase_write_process_memory, 0) \
    X(API_KERNELBASE_VIRTUAL_ALLOC2, "kernelbase.dll", "VirtualAlloc2", hook_kernelbase_virtual_alloc2, 0) \
    X(API_KERNELBASE_VIRTUAL_ALLOC_FROM_APP, "kernelbase.dll", "VirtualAllocFromApp", hook_kernelbase_virtual_alloc_from_app, 0) \
    X(API_KERNELBASE_VIRTUAL_ALLOC2_FROM_APP, "kernelbase.dll", "VirtualAlloc2FromApp", hook_kernelbase_virtual_alloc2_from_app, 0) \
    X(API_KERNELBASE_VIRTUAL_PROTECT_FROM_APP, "kernelbase.dll", "VirtualProtectFromApp", hook_kernelbase_virtual_protect_from_app, 0) \
    X(API_NTDLL_NT_ALLOCATE_VIRTUAL_MEMORY, "ntdll.dll", "NtAllocateVirtualMemory", hook_ntdll_nt_allocate_virtual_memory, hook_ntdll_nt_allocate_virtual_memory_syscall) \
    X(API_NTDLL_NT_ALLOCATE_VIRTUAL_MEMORY_EX, "ntdll.dll", "NtAllocateVirtualMemoryEx", hook_ntdll_nt_allocate_virtual_memory_ex, hook_ntdll_nt_allocate_virtual_memory_ex_syscall) \
    X(API_NTDLL_NT_PROTECT_VIRTUAL_MEMORY, "ntdll.dll", "NtProtectVirtualMemory", hook_ntdll_nt_protect_virtual_memory, hook_ntdll_nt_protect_virtual_memory_syscall) \
    X(API_NTDLL_NT_FREE_VIRTUAL_MEMORY, "ntdll.dll", "NtFreeVirtualMemory", hook_ntdll_nt_free_virtual_memory, hook_ntdll_nt_free_virtual_memory_syscall) \
    X(API_NTDLL_NT_QUERY_VIRTUAL_MEMORY, "ntdll.dll", "NtQueryVirtualMemory", hook_ntdll_nt_query_virtual_memory, hook_ntdll_nt_query_virtual_memory_syscall) \
    X(API_NTDLL_NT_WRITE_VIRTUAL_MEMORY, "ntdll.dll", "NtWriteVirtualMemory", hook_ntdll_nt_write_virtual_memory, hook_ntdll_nt_write_virtual_memory_syscall) \
    X(API_KERNEL32_MAP_VIEW_OF_FILE, "kernel32.dll", "MapViewOfFile", hook_kernel32_map_view_of_file, 0) \
    X(API_KERNEL32_MAP_VIEW_OF_FILE_EX, "kernel32.dll", "MapViewOfFileEx", hook_kernel32_map_view_of_file_ex, 0) \
    X(API_KERNEL32_MAP_VIEW_OF_FILE_EX_NUMA, "kernel32.dll", "MapViewOfFileExNuma", hook_kernel32_map_view_of_file_ex_numa, 0) \
    X(API_KERNEL32_UNMAP_VIEW_OF_FILE, "kernel32.dll", "UnmapViewOfFile", hook_kernel32_unmap_view_of_file, 0) \
    X(API_KERNELBASE_MAP_VIEW_OF_FILE, "kernelbase.dll", "MapViewOfFile", hook_kernelbase_map_view_of_file, 0) \
    X(API_KERNELBASE_MAP_VIEW_OF_FILE_EX, "kernelbase.dll", "MapViewOfFileEx", hook_kernelbase_map_view_of_file_ex, 0) \
    X(API_KERNELBASE_MAP_VIEW_OF_FILE_EX_NUMA, "kernelbase.dll", "MapViewOfFileExNuma", hook_kernelbase_map_view_of_file_ex_numa, 0) \
    X(API_KERNELBASE_UNMAP_VIEW_OF_FILE, "kernelbase.dll", "UnmapViewOfFile", hook_kernelbase_unmap_view_of_file, 0) \
    X(API_KERNELBASE_MAP_VIEW_OF_FILE3, "kernelbase.dll", "MapViewOfFile3", hook_kernelbase_map_view_of_file3, 0) \
    X(API_KERNELBASE_MAP_VIEW_OF_FILE3_FROM_APP, "kernelbase.dll", "MapViewOfFile3FromApp", hook_kernelbase_map_view_of_file3_from_app, 0) \
    X(API_KERNELBASE_MAP_VIEW_OF_FILE_FROM_APP, "kernelbase.dll", "MapViewOfFileFromApp", hook_kernelbase_map_view_of_file_from_app, 0) \
    X(API_KERNELBASE_MAP_VIEW_OF_FILE_NUMA2, "kernelbase.dll", "MapViewOfFileNuma2", hook_kernelbase_map_view_of_file_numa2, 0) \
    X(API_KERNELBASE_UNMAP_VIEW_OF_FILE2, "kernelbase.dll", "UnmapViewOfFile2", hook_kernelbase_unmap_view_of_file2, 0) \
    X(API_KERNELBASE_UNMAP_VIEW_OF_FILE_EX, "kernelbase.dll", "UnmapViewOfFileEx", hook_kernelbase_unmap_view_of_file_ex, 0) \
    X(API_NTDLL_NT_MAP_VIEW_OF_SECTION, "ntdll.dll", "NtMapViewOfSection", hook_ntdll_nt_map_view_of_section, hook_ntdll_nt_map_view_of_section_syscall) \
    X(API_NTDLL_NT_MAP_VIEW_OF_SECTION_EX, "ntdll.dll", "NtMapViewOfSectionEx", hook_ntdll_nt_map_view_of_section_ex, hook_ntdll_nt_map_view_of_section_ex_syscall) \
    X(API_NTDLL_NT_UNMAP_VIEW_OF_SECTION, "ntdll.dll", "NtUnmapViewOfSection", hook_ntdll_nt_unmap_view_of_section, hook_ntdll_nt_unmap_view_of_section_syscall) \
    X(API_NTDLL_NT_UNMAP_VIEW_OF_SECTION_EX, "ntdll.dll", "NtUnmapViewOfSectionEx", hook_ntdll_nt_unmap_view_of_section_ex, hook_ntdll_nt_unmap_view_of_section_ex_syscall) \
    X(API_NTDLL_RTL_ADD_VEH, "ntdll.dll", "RtlAddVectoredExceptionHandler", hook_ntdll_rtl_add_veh, 0) \
    X(API_KERNEL32_CREATE_THREAD, "kernel32.dll", "CreateThread", hook_kernel32_create_thread, 0) \
    X(API_KERNEL32_CREATE_REMOTE_THREAD, "kernel32.dll", "CreateRemoteThread", hook_kernel32_create_remote_thread, 0) \
    X(API_KERNEL32_CREATE_REMOTE_THREAD_EX, "kernel32.dll", "CreateRemoteThreadEx", hook_kernel32_create_remote_thread_ex, 0) \
    X(API_KERNELBASE_CREATE_THREAD, "kernelbase.dll", "CreateThread", hook_kernelbase_create_thread, 0) \
    X(API_KERNELBASE_CREATE_REMOTE_THREAD, "kernelbase.dll", "CreateRemoteThread", hook_kernelbase_create_remote_thread, 0) \
    X(API_KERNELBASE_CREATE_REMOTE_THREAD_EX, "kernelbase.dll", "CreateRemoteThreadEx", hook_kernelbase_create_remote_thread_ex, 0) \
    X(API_NTDLL_NT_CREATE_THREAD_EX, "ntdll.dll", "NtCreateThreadEx", hook_ntdll_nt_create_thread_ex, hook_ntdll_nt_create_thread_ex_syscall) \
    X(API_UCRTBASE_BEGINTHREADEX, "ucrtbase.dll", "_beginthreadex", hook_ucrtbase_beginthreadex, 0) \
    X(API_MSVCRT_BEGINTHREADEX, "msvcrt.dll", "_beginthreadex", hook_msvcrt_beginthreadex, 0) \
    X(API_KERNEL32_SUSPEND_THREAD, "kernel32.dll", "SuspendThread", hook_kernel32_suspend_thread, 0) \
    X(API_KERNEL32_RESUME_THREAD, "kernel32.dll", "ResumeThread", hook_kernel32_resume_thread, 0) \
    X(API_KERNEL32_GET_THREAD_CONTEXT, "kernel32.dll", "GetThreadContext", hook_kernel32_get_thread_context, 0) \
    X(API_KERNEL32_SET_THREAD_CONTEXT, "kernel32.dll", "SetThreadContext", hook_kernel32_set_thread_context, 0) \
    X(API_KERNELBASE_SUSPEND_THREAD, "kernelbase.dll", "SuspendThread", hook_kernelbase_suspend_thread, 0) \
    X(API_KERNELBASE_RESUME_THREAD, "kernelbase.dll", "ResumeThread", hook_kernelbase_resume_thread, 0) \
    X(API_KERNELBASE_GET_THREAD_CONTEXT, "kernelbase.dll", "GetThreadContext", hook_kernelbase_get_thread_context, 0) \
    X(API_KERNELBASE_SET_THREAD_CONTEXT, "kernelbase.dll", "SetThreadContext", hook_kernelbase_set_thread_context, 0) \
    X(API_NTDLL_NT_SUSPEND_THREAD, "ntdll.dll", "NtSuspendThread", hook_ntdll_nt_suspend_thread, hook_ntdll_nt_suspend_thread_syscall) \
    X(API_NTDLL_NT_RESUME_THREAD, "ntdll.dll", "NtResumeThread", hook_ntdll_nt_resume_thread, hook_ntdll_nt_resume_thread_syscall) \
    X(API_NTDLL_NT_GET_CONTEXT_THREAD, "ntdll.dll", "NtGetContextThread", hook_ntdll_nt_get_context_thread, hook_ntdll_nt_get_context_thread_syscall) \
    X(API_NTDLL_NT_SET_CONTEXT_THREAD, "ntdll.dll", "NtSetContextThread", hook_ntdll_nt_set_context_thread, hook_ntdll_nt_set_context_thread_syscall) \
    X(API_KERNEL32_GET_MODULE_FILE_NAME_A, "kernel32.dll", "GetModuleFileNameA", hook_kernel32_get_module_file_name_a, 0) \
    X(API_KERNEL32_GET_MODULE_FILE_NAME_W, "kernel32.dll", "GetModuleFileNameW", hook_kernel32_get_module_file_name_w, 0) \
    X(API_KERNEL32_K32_GET_MODULE_FILE_NAME_EX_A, "kernel32.dll", "K32GetModuleFileNameExA", hook_kernel32_k32_get_module_file_name_ex_a, 0) \
    X(API_KERNEL32_K32_GET_MODULE_FILE_NAME_EX_W, "kernel32.dll", "K32GetModuleFileNameExW", hook_kernel32_k32_get_module_file_name_ex_w, 0) \
    X(API_KERNELBASE_GET_MODULE_FILE_NAME_A, "kernelbase.dll", "GetModuleFileNameA", hook_kernelbase_get_module_file_name_a, 0) \
    X(API_KERNELBASE_GET_MODULE_FILE_NAME_W, "kernelbase.dll", "GetModuleFileNameW", hook_kernelbase_get_module_file_name_w, 0) \
    X(API_KERNELBASE_K32_GET_MODULE_FILE_NAME_EX_A, "kernelbase.dll", "K32GetModuleFileNameExA", hook_kernelbase_k32_get_module_file_name_ex_a, 0) \
    X(API_KERNELBASE_K32_GET_MODULE_FILE_NAME_EX_W, "kernelbase.dll", "K32GetModuleFileNameExW", hook_kernelbase_k32_get_module_file_name_ex_w, 0) \
    X(API_PSAPI_GET_MODULE_FILE_NAME_EX_A, "psapi.dll", "GetModuleFileNameExA", hook_psapi_get_module_file_name_ex_a, 0) \
    X(API_PSAPI_GET_MODULE_FILE_NAME_EX_W, "psapi.dll", "GetModuleFileNameExW", hook_psapi_get_module_file_name_ex_w, 0) \
    X(API_KERNEL32_SLEEP, "kernel32.dll", "Sleep", hook_kernel32_sleep, 0) \
    X(API_KERNEL32_SLEEP_EX, "kernel32.dll", "SleepEx", hook_kernel32_sleep_ex, 0) \
    X(API_KERNEL32_GET_TICK_COUNT, "kernel32.dll", "GetTickCount", hook_kernel32_get_tick_count, 0) \
    X(API_KERNEL32_GET_TICK_COUNT64, "kernel32.dll", "GetTickCount64", hook_kernel32_get_tick_count64, 0) \
    X(API_KERNEL32_QUERY_PERFORMANCE_COUNTER, "kernel32.dll", "QueryPerformanceCounter", hook_kernel32_query_performance_counter, 0) \
    X(API_KERNEL32_GET_SYSTEM_TIME_AS_FILE_TIME, "kernel32.dll", "GetSystemTimeAsFileTime", hook_kernel32_get_system_time_as_file_time, 0) \
    X(API_KERNEL32_GET_SYSTEM_TIME_PRECISE_AS_FILE_TIME, "kernel32.dll", "GetSystemTimePreciseAsFileTime", hook_kernel32_get_system_time_precise_as_file_time, 0) \
    X(API_KERNEL32_GET_SYSTEM_TIME, "kernel32.dll", "GetSystemTime", hook_kernel32_get_system_time, 0) \
    X(API_KERNEL32_GET_LOCAL_TIME, "kernel32.dll", "GetLocalTime", hook_kernel32_get_local_time, 0) \
    X(API_KERNEL32_TIME_GET_TIME, "kernel32.dll", "timeGetTime", hook_kernel32_time_get_time, 0) \
    X(API_KERNELBASE_SLEEP, "kernelbase.dll", "Sleep", hook_kernelbase_sleep, 0) \
    X(API_KERNELBASE_SLEEP_EX, "kernelbase.dll", "SleepEx", hook_kernelbase_sleep_ex, 0) \
    X(API_KERNELBASE_GET_TICK_COUNT, "kernelbase.dll", "GetTickCount", hook_kernelbase_get_tick_count, 0) \
    X(API_KERNELBASE_GET_TICK_COUNT64, "kernelbase.dll", "GetTickCount64", hook_kernelbase_get_tick_count64, 0) \
    X(API_KERNELBASE_GET_SYSTEM_TIME_AS_FILE_TIME, "kernelbase.dll", "GetSystemTimeAsFileTime", hook_kernelbase_get_system_time_as_file_time, 0) \
    X(API_KERNELBASE_GET_SYSTEM_TIME_PRECISE_AS_FILE_TIME, "kernelbase.dll", "GetSystemTimePreciseAsFileTime", hook_kernelbase_get_system_time_precise_as_file_time, 0) \
    X(API_KERNELBASE_GET_SYSTEM_TIME, "kernelbase.dll", "GetSystemTime", hook_kernelbase_get_system_time, 0) \
    X(API_KERNELBASE_GET_LOCAL_TIME, "kernelbase.dll", "GetLocalTime", hook_kernelbase_get_local_time, 0) \
    X(API_KERNELBASE__TIME64, "kernelbase.dll", "_time64", hook_kernelbase__time64, 0) \
    X(API_KERNELBASE_TIME, "kernelbase.dll", "time", hook_kernelbase_time, 0) \
    X(API_NTDLL_NT_DELAY_EXECUTION, "ntdll.dll", "NtDelayExecution", hook_ntdll_nt_delay_execution, hook_ntdll_nt_delay_execution_syscall) \
    X(API_NTDLL_NT_QUERY_SYSTEM_TIME, "ntdll.dll", "NtQuerySystemTime", hook_ntdll_nt_query_system_time, hook_ntdll_nt_query_system_time_syscall) \
    X(API_NTDLL_NT_QUERY_PERFORMANCE_COUNTER, "ntdll.dll", "NtQueryPerformanceCounter", hook_ntdll_nt_query_performance_counter, hook_ntdll_nt_query_performance_counter_syscall) \
    X(API_NTDLL_RTL_QUERY_PERFORMANCE_COUNTER, "ntdll.dll", "RtlQueryPerformanceCounter", hook_ntdll_rtl_query_performance_counter, 0) \
    X(API_WINMM_TIME_GET_TIME, "winmm.dll", "timeGetTime", hook_winmm_time_get_time, 0) \
    X(API_UCRTBASE__TIME32, "ucrtbase.dll", "_time32", hook_ucrtbase__time32, 0) \
    X(API_UCRTBASE__TIME64, "ucrtbase.dll", "_time64", hook_ucrtbase__time64, 0) \
    X(API_UCRTBASE_CLOCK, "ucrtbase.dll", "clock", hook_ucrtbase_clock, 0) \
    X(API_MSVCRT__TIME32, "msvcrt.dll", "_time32", hook_msvcrt__time32, 0) \
    X(API_MSVCRT__TIME64, "msvcrt.dll", "_time64", hook_msvcrt__time64, 0) \
    X(API_MSVCRT_CLOCK, "msvcrt.dll", "clock", hook_msvcrt_clock, 0) \
    X(API_MSVCRT_TIME, "msvcrt.dll", "time", hook_msvcrt_time, 0) \
    X(API_KERNEL32_IS_DEBUGGER_PRESENT, "kernel32.dll", "IsDebuggerPresent", hook_kernel32_is_debugger_present, 0) \
    X(API_KERNEL32_CHECK_REMOTE_DEBUGGER_PRESENT, "kernel32.dll", "CheckRemoteDebuggerPresent", hook_kernel32_check_remote_debugger_present, 0) \
    X(API_KERNEL32_GET_SYSTEM_INFO, "kernel32.dll", "GetSystemInfo", hook_kernel32_get_system_info, 0) \
    X(API_KERNEL32_GET_NATIVE_SYSTEM_INFO, "kernel32.dll", "GetNativeSystemInfo", hook_kernel32_get_native_system_info, 0) \
    X(API_KERNEL32_GLOBAL_MEMORY_STATUS_EX, "kernel32.dll", "GlobalMemoryStatusEx", hook_kernel32_global_memory_status_ex, 0) \
    X(API_KERNEL32_GET_PHYSICALLY_INSTALLED_SYSTEM_MEMORY, "kernel32.dll", "GetPhysicallyInstalledSystemMemory", hook_kernel32_get_physically_installed_system_memory, 0) \
    X(API_KERNEL32_GET_LOGICAL_PROCESSOR_INFORMATION, "kernel32.dll", "GetLogicalProcessorInformation", hook_kernel32_get_logical_processor_information, 0) \
    X(API_KERNEL32_GET_DISK_FREE_SPACE_EX_W, "kernel32.dll", "GetDiskFreeSpaceExW", hook_kernel32_get_disk_free_space_ex_w, 0) \
    X(API_KERNEL32_GET_DISK_FREE_SPACE_EX_A, "kernel32.dll", "GetDiskFreeSpaceExA", hook_kernel32_get_disk_free_space_ex_a, 0) \
    X(API_KERNEL32_GET_DISK_FREE_SPACE_W, "kernel32.dll", "GetDiskFreeSpaceW", hook_kernel32_get_disk_free_space_w, 0) \
    X(API_KERNEL32_GET_DISK_FREE_SPACE_A, "kernel32.dll", "GetDiskFreeSpaceA", hook_kernel32_get_disk_free_space_a, 0) \
    X(API_KERNEL32_IS_PROCESSOR_FEATURE_PRESENT, "kernel32.dll", "IsProcessorFeaturePresent", hook_kernel32_is_processor_feature_present, 0) \
    X(API_KERNELBASE_IS_DEBUGGER_PRESENT, "kernelbase.dll", "IsDebuggerPresent", hook_kernelbase_is_debugger_present, 0) \
    X(API_KERNELBASE_CHECK_REMOTE_DEBUGGER_PRESENT, "kernelbase.dll", "CheckRemoteDebuggerPresent", hook_kernelbase_check_remote_debugger_present, 0) \
    X(API_KERNELBASE_GET_SYSTEM_INFO, "kernelbase.dll", "GetSystemInfo", hook_kernelbase_get_system_info, 0) \
    X(API_KERNELBASE_GET_NATIVE_SYSTEM_INFO, "kernelbase.dll", "GetNativeSystemInfo", hook_kernelbase_get_native_system_info, 0) \
    X(API_KERNELBASE_GLOBAL_MEMORY_STATUS_EX, "kernelbase.dll", "GlobalMemoryStatusEx", hook_kernelbase_global_memory_status_ex, 0) \
    X(API_KERNELBASE_GET_PHYSICALLY_INSTALLED_SYSTEM_MEMORY, "kernelbase.dll", "GetPhysicallyInstalledSystemMemory", hook_kernelbase_get_physically_installed_system_memory, 0) \
    X(API_KERNELBASE_GET_LOGICAL_PROCESSOR_INFORMATION, "kernelbase.dll", "GetLogicalProcessorInformation", hook_kernelbase_get_logical_processor_information, 0) \
    X(API_KERNELBASE_GET_LOGICAL_PROCESSOR_INFORMATION_EX, "kernelbase.dll", "GetLogicalProcessorInformationEx", hook_kernelbase_get_logical_processor_information_ex, 0) \
    X(API_KERNELBASE_GET_DISK_FREE_SPACE_EX_W, "kernelbase.dll", "GetDiskFreeSpaceExW", hook_kernelbase_get_disk_free_space_ex_w, 0) \
    X(API_KERNELBASE_GET_DISK_FREE_SPACE_EX_A, "kernelbase.dll", "GetDiskFreeSpaceExA", hook_kernelbase_get_disk_free_space_ex_a, 0) \
    X(API_KERNELBASE_GET_DISK_FREE_SPACE_W, "kernelbase.dll", "GetDiskFreeSpaceW", hook_kernelbase_get_disk_free_space_w, 0) \
    X(API_KERNELBASE_GET_DISK_FREE_SPACE_A, "kernelbase.dll", "GetDiskFreeSpaceA", hook_kernelbase_get_disk_free_space_a, 0) \
    X(API_KERNELBASE_IS_PROCESSOR_FEATURE_PRESENT, "kernelbase.dll", "IsProcessorFeaturePresent", hook_kernelbase_is_processor_feature_present, 0) \
    X(API_NTDLL_NT_QUERY_INFORMATION_PROCESS, "ntdll.dll", "NtQueryInformationProcess", hook_ntdll_nt_query_information_process, hook_ntdll_nt_query_information_process_syscall) \
    X(API_NTDLL_NT_QUERY_SYSTEM_INFORMATION, "ntdll.dll", "NtQuerySystemInformation", hook_ntdll_nt_query_system_information, hook_ntdll_nt_query_system_information_syscall) \
    X(API_NTDLL_NT_QUERY_SYSTEM_INFORMATION_EX, "ntdll.dll", "NtQuerySystemInformationEx", hook_ntdll_nt_query_system_information_ex, hook_ntdll_nt_query_system_information_ex_syscall) \
    X(API_USER32_ENUM_DISPLAY_DEVICES_W, "user32.dll", "EnumDisplayDevicesW", hook_user32_enum_display_devices_w, 0) \
    X(API_USER32_ENUM_DISPLAY_DEVICES_A, "user32.dll", "EnumDisplayDevicesA", hook_user32_enum_display_devices_a, 0) \
    X(API_USER32_MESSAGE_BOX_A, "user32.dll", "MessageBoxA", hook_user32_message_box_a, 0) \
    X(API_USER32_MESSAGE_BOX_EX_A, "user32.dll", "MessageBoxExA", hook_user32_message_box_ex_a, 0) \
    X(API_USER32_MESSAGE_BOX_TIMEOUT_A, "user32.dll", "MessageBoxTimeoutA", hook_user32_message_box_timeout_a, 0) \
    X(API_USER32_MESSAGE_BOX_INDIRECT_A, "user32.dll", "MessageBoxIndirectA", hook_user32_message_box_indirect_a, 0) \
    X(API_USER32_DIALOG_BOX_PARAM_A, "user32.dll", "DialogBoxParamA", hook_user32_dialog_box_param_a, 0) \
    X(API_USER32_DIALOG_BOX_INDIRECT_PARAM_A, "user32.dll", "DialogBoxIndirectParamA", hook_user32_dialog_box_indirect_param_a, 0) \
    X(API_USER32_MESSAGE_BOX_W, "user32.dll", "MessageBoxW", hook_user32_message_box_w, 0) \
    X(API_USER32_MESSAGE_BOX_EX_W, "user32.dll", "MessageBoxExW", hook_user32_message_box_ex_w, 0) \
    X(API_USER32_MESSAGE_BOX_TIMEOUT_W, "user32.dll", "MessageBoxTimeoutW", hook_user32_message_box_timeout_w, 0) \
    X(API_USER32_MESSAGE_BOX_INDIRECT_W, "user32.dll", "MessageBoxIndirectW", hook_user32_message_box_indirect_w, 0) \
    X(API_USER32_DIALOG_BOX_PARAM_W, "user32.dll", "DialogBoxParamW", hook_user32_dialog_box_param_w, 0) \
    X(API_USER32_DIALOG_BOX_INDIRECT_PARAM_W, "user32.dll", "DialogBoxIndirectParamW", hook_user32_dialog_box_indirect_param_w, 0) \
    X(API_COMCTL32_TASK_DIALOG, "comctl32.dll", "TaskDialog", hook_comctl32_task_dialog, 0) \
    X(API_COMCTL32_TASK_DIALOG_INDIRECT, "comctl32.dll", "TaskDialogIndirect", hook_comctl32_task_dialog_indirect, 0) \
    X(API_ADVAPI32_SYSTEM_FUNCTION033, "advapi32.dll", "SystemFunction033", hook_advapi32_system_function033, 0) \
    X(API_CRYPTSP_SYSTEM_FUNCTION033, "cryptsp.dll", "SystemFunction033", hook_cryptsp_system_function033, 0)
static api_export_t api_exports[API_EXPORT_COUNT] = {
#define EXPORT_BINDING(index, module, name, hook, syscall_entry) [index] = {module, {0}},
    API_EXPORT_BINDINGS(EXPORT_BINDING)
#undef EXPORT_BINDING
};

/* ---------------------------------------------------------------- 模块范围与符号索引（docs/api.md#注册与填表） */

/* 固定方法的代码位置用于模块重载；对象实例不参与登记。 */
typedef struct api_method_location {
    UNICODE_STRING module;
    DWORD rva;
} api_method_location_t;
static struct {
    api_binding_t *methods;
    api_method_location_t *locations;
    size_t count;
    bool code64;
} api_method_sets[11]; /* WMI、DXGI、memory、context 及七个原生策略模块。 */
static size_t api_method_set_count;

/* 记录和名称进程期稳定；next 只用于所属模块的取得链或卸载后的空记录池。 */
typedef struct api_owned_binding {
    api_binding_t binding;
    struct api_owned_binding *next;
    char name[];
} api_owned_binding_t;
typedef struct api_module {
    gaddr_t base;
    size_t size;
    api_binding_t **symbols;
    size_t count;
    api_owned_binding_t *owned;
} api_module_t;

/* 叶锁只保护索引和空记录池；映像读取、分配、释放及系统调用均在锁外。 */
static SRWLOCK api_index_lock = SRWLOCK_INIT;
static api_module_t **api_modules;
static size_t api_module_count, api_module_capacity;
static api_owned_binding_t *api_unused_bindings;

static size_t module_position(gaddr_t base)
{
    size_t low = 0, high = api_module_count;
    while (low < high) {
        size_t middle = low + (high - low) / 2;
        if (api_modules[middle]->base < base)
            low = middle + 1;
        else
            high = middle;
    }
    return low;
}

/* 调用方持索引锁；返回值只在该次持锁期间有效。 */
static api_module_t *module_find(gaddr_t address)
{
    size_t low = 0, high = api_module_count;
    while (low < high) {
        size_t middle = low + (high - low) / 2;
        if (api_modules[middle]->base <= address)
            low = middle + 1;
        else
            high = middle;
    }
    if (low == 0)
        return NULL;
    api_module_t *module = api_modules[low - 1];
    return address - module->base < module->size ? module : NULL;
}

static gaddr_t binding_target(const api_binding_t *binding)
{
    return atomic_load_explicit(&binding->target, memory_order_acquire);
}

/* 同址查询维持原内置导出、方法模板登记顺序；普通导出在最后。 */
static size_t binding_priority(const api_binding_t *binding)
{
    for (size_t i = 0; i < API_EXPORT_COUNT; i++)
        if (binding == &api_exports[i].binding)
            return i;
    size_t priority = API_EXPORT_COUNT;
    for (size_t s = 0; s < api_method_set_count; s++) {
        for (size_t i = 0; i < api_method_sets[s].count; i++)
            if (binding == &api_method_sets[s].methods[i])
                return priority + i;
        priority += api_method_sets[s].count;
    }
    return SIZE_MAX;
}

static int symbol_compare(const void *left, const void *right)
{
    const api_binding_t *a = *(api_binding_t *const *)left;
    const api_binding_t *b = *(api_binding_t *const *)right;
    gaddr_t x = binding_target(a), y = binding_target(b);
    if (x != y)
        return x < y ? -1 : 1;
    size_t p = binding_priority(a), q = binding_priority(b);
    return p < q ? -1 : p != q;
}

static size_t symbol_position(const api_module_t *module, gaddr_t target)
{
    size_t low = 0, high = module->count;
    while (low < high) {
        size_t middle = low + (high - low) / 2;
        if (binding_target(module->symbols[middle]) < target)
            low = middle + 1;
        else
            high = middle;
    }
    return low;
}

const api_binding_t *api_match(gaddr_t target)
{
    AcquireSRWLockShared(&api_index_lock);
    api_module_t *module = module_find(target);
    const api_binding_t *binding = NULL;
    if (module != NULL) {
        size_t i = symbol_position(module, target);
        if (i < module->count && binding_target(module->symbols[i]) == target)
            binding = module->symbols[i];
    }
    ReleaseSRWLockShared(&api_index_lock);
    return binding;
}

/* 初始化时仍持有真实接口，直接取得方法代码模块及固定 RVA；不持项目锁。 */
static void method_location(api_method_location_t *location, gaddr_t target)
{
    HMODULE module = NULL;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           (const WCHAR *)(uintptr_t)target, &module))
        common_failure_fatal(&(common_failure_t){.operation = "GetModuleHandleExW", .status = GetLastError()});
    WCHAR name[MAX_PATH] = {0};
    DWORD length = K32GetModuleBaseNameW(GetCurrentProcess(), module, name, MAX_PATH);
    if (length == 0)
        common_failure_fatal(&(common_failure_t){.operation = "K32GetModuleBaseNameW", .status = GetLastError()});
    location->module.Length = (USHORT)(length * sizeof(WCHAR));
    location->module.MaximumLength = location->module.Length + sizeof(WCHAR);
    location->module.Buffer = common_alloc(location->module.MaximumLength);
    memcpy(location->module.Buffer, name, location->module.MaximumLength);
    location->rva = (DWORD)(target - (uintptr_t)module);
}

void api_register_methods(api_binding_t *methods, size_t count, bool code64)
{
    for (size_t i = 0; i < count; i++)
        methods[i].signature = sigdb_find(methods[i].name, code64);
    api_method_sets[api_method_set_count].methods = methods;
    api_method_sets[api_method_set_count].locations = common_alloc(count * sizeof(api_method_location_t));
    api_method_sets[api_method_set_count].count = count;
    api_method_sets[api_method_set_count].code64 = code64;
    if (code64 == (sizeof(void *) == 8))
        for (size_t i = 0; i < count; i++) {
            gaddr_t target = binding_target(&methods[i]);
            if (target != 0)
                method_location(&api_method_sets[api_method_set_count].locations[i], target);
        }
    api_method_set_count++;
}

void api_register_native(api_binding_t *bindings, size_t count)
{
    for (size_t i = 0; i < count; i++) {
        gaddr_t target = 0;
        if (pe_export_lookup(common_ntdll(true), api_binding_name(&bindings[i]), &target))
            atomic_store_explicit(&bindings[i].target, target, memory_order_release);
    }
    api_register_methods(bindings, count, true);
}

static api_owned_binding_t *binding_take(const char *name, const api_signature_t *signature)
{
    AcquireSRWLockExclusive(&api_index_lock);
    api_owned_binding_t **link = &api_unused_bindings;
    while (*link != NULL) {
        api_owned_binding_t *item = *link;
        if (item->binding.signature == signature && strcmp(item->binding.name, name) == 0) {
            *link = item->next;
            ReleaseSRWLockExclusive(&api_index_lock);
            item->next = NULL;
            return item;
        }
        link = &item->next;
    }
    ReleaseSRWLockExclusive(&api_index_lock);
    size_t length = strlen(name) + 1;
    api_owned_binding_t *item = common_alloc(sizeof(*item) + length);
    memcpy(item->name, name, length);
    item->binding = (api_binding_t){.name = item->name, .signature = signature};
    return item;
}

/* 调用方持独占锁；只回收自有元数据，不释放稳定记录。 */
static void binding_recycle(api_owned_binding_t *item)
{
    atomic_store_explicit(&item->binding.target, 0, memory_order_release);
    item->next = api_unused_bindings;
    api_unused_bindings = item;
}

/* ---------------------------------------------------------------- 模块装卸登记 */

/* 通知数据布局见 docs/api.md#实际卸载与登记资源。 */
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

/* 仅用于一次模块登记的排序输入；名称在归并后释放。 */
typedef struct api_export_name {
    gaddr_t target;
    char *name;
    const api_signature_t *signature;
    api_binding_t *hook;
    DWORD order;
} api_export_name_t;

static int export_name_compare(const void *left, const void *right)
{
    const api_export_name_t *a = left, *b = right;
    if (a->target != b->target)
        return a->target < b->target ? -1 : 1;
    return a->order < b->order ? -1 : a->order != b->order;
}

static char *export_name(gaddr_t address)
{
    size_t length = 0;
    unsigned char c = 0;
    do {
        export_read(&c, address + length++, 1);
    } while (c != 0);
    char *name = common_alloc(length);
    export_read(name, address, length);
    return name;
}

/* 模块登记阶段取得一次方法归属；后续重载只按固定模块内位置恢复 target。 */
static void module_methods(api_module_t *module, const UNICODE_STRING *name, bool code64)
{
    for (size_t s = 0; s < api_method_set_count; s++) {
        if (api_method_sets[s].code64 != code64)
            continue;
        for (size_t i = 0; i < api_method_sets[s].count; i++) {
            api_binding_t *binding = &api_method_sets[s].methods[i];
            api_method_location_t *location = &api_method_sets[s].locations[i];
            if (location->module.Buffer == NULL) {
                gaddr_t target = binding_target(binding);
                if (target == 0 || target - module->base >= module->size)
                    continue;
                location->module.Length = name->Length;
                location->module.MaximumLength = name->Length + sizeof(WCHAR);
                location->module.Buffer = common_alloc(location->module.MaximumLength);
                memcpy(location->module.Buffer, name->Buffer, name->Length);
                location->rva = (DWORD)(target - module->base);
            }
            if (location->module.Length == name->Length &&
                _wcsnicmp(location->module.Buffer, name->Buffer, name->Length / sizeof(WCHAR)) == 0)
                atomic_store_explicit(&binding->target, module->base + location->rva, memory_order_release);
        }
    }
}

/* 模块尚未发布；所有临时映像读取和分配都在索引锁外。 */
static void module_symbols(api_module_t *module, const UNICODE_STRING *base_name)
{
    LONG nt_offset = 0;
    WORD magic = 0;
    export_read(&nt_offset, module->base + offsetof(IMAGE_DOS_HEADER, e_lfanew), sizeof(nt_offset));
    gaddr_t optional = module->base + (DWORD)nt_offset + offsetof(IMAGE_NT_HEADERS32, OptionalHeader);
    export_read(&magic, optional, sizeof(magic));
    bool code64 = magic == IMAGE_NT_OPTIONAL_HDR64_MAGIC;
    module_methods(module, base_name, code64);
    size_t offset = code64 ? offsetof(IMAGE_OPTIONAL_HEADER64, DataDirectory) :
                             offsetof(IMAGE_OPTIONAL_HEADER32, DataDirectory);
    IMAGE_DATA_DIRECTORY dir = {0};
    IMAGE_EXPORT_DIRECTORY exports = {0};
    export_read(&dir, optional + offset, sizeof(dir));
    if (dir.Size != 0)
        export_read(&exports, module->base + dir.VirtualAddress, sizeof(exports));
    size_t method_count = 0;
    for (size_t s = 0; s < api_method_set_count; s++)
        method_count += api_method_sets[s].count;
    module->symbols = common_alloc(((size_t)exports.NumberOfNames + method_count) * sizeof(*module->symbols));
    api_export_name_t *names = common_alloc((size_t)exports.NumberOfNames * sizeof(*names));
    size_t count = 0;
    for (DWORD i = 0; i < exports.NumberOfNames; i++) {
        WORD ordinal = 0;
        DWORD rva = 0, name_rva = 0;
        export_read(&ordinal, module->base + exports.AddressOfNameOrdinals + i * sizeof(WORD), sizeof(ordinal));
        export_read(&rva, module->base + exports.AddressOfFunctions + ordinal * sizeof(DWORD), sizeof(rva));
        if (rva == 0 || (rva >= dir.VirtualAddress && rva - dir.VirtualAddress < dir.Size))
            continue;
        export_read(&name_rva, module->base + exports.AddressOfNames + i * sizeof(DWORD), sizeof(name_rva));
        char *name = export_name(module->base + name_rva);
        api_binding_t *hook = NULL;
        if (code64 == (sizeof(void *) == 8)) {
            for (size_t k = 0; k < API_EXPORT_COUNT; k++)
                if (module_name_equal(api_exports[k].module, base_name) &&
                    strcmp(api_exports[k].binding.name, name) == 0 &&
                    binding_target(&api_exports[k].binding) == 0) {
                    hook = &api_exports[k].binding;
                    break;
                }
        }
        names[count++] = (api_export_name_t){module->base + rva, name, sigdb_find(name, code64), hook, i};
    }
    qsort(names, count, sizeof(*names), export_name_compare);
    for (size_t first = 0; first < count;) {
        size_t end = first + 1;
        while (end < count && names[end].target == names[first].target)
            end++;
        api_binding_t *binding = NULL;
        const api_signature_t *signature = NULL;
        for (size_t i = first; i < end; i++) {
            if (signature == NULL)
                signature = names[i].signature;
            if (names[i].hook != NULL && (binding == NULL || binding_priority(names[i].hook) < binding_priority(binding)))
                binding = names[i].hook;
        }
        if (binding == NULL) {
            for (size_t s = 0; s < api_method_set_count && binding == NULL; s++)
                for (size_t i = 0; i < api_method_sets[s].count; i++)
                    if (binding_target(&api_method_sets[s].methods[i]) == names[first].target) {
                        binding = &api_method_sets[s].methods[i];
                        break;
                    }
        }
        if (binding == NULL) {
            api_owned_binding_t *item = binding_take(names[first].name, signature);
            item->next = module->owned;
            module->owned = item;
            binding = &item->binding;
        }
        atomic_store_explicit(&binding->target, names[first].target, memory_order_release);
        module->symbols[module->count++] = binding;
        for (size_t i = first; i < end; i++)
            common_free(names[i].name);
        first = end;
    }
    common_free(names);
    /* 本地 WMI 方法及原生 AMD64 NT 模板可在模块登记前已有实际 target。 */
    for (size_t s = 0; s < api_method_set_count; s++)
        for (size_t i = 0; i < api_method_sets[s].count; i++) {
            api_binding_t *binding = &api_method_sets[s].methods[i];
            gaddr_t target = binding_target(binding);
            if (target == 0 || target - module->base >= module->size)
                continue;
            bool present = false;
            for (size_t k = 0; k < module->count; k++)
                present |= module->symbols[k] == binding;
            if (!present)
                module->symbols[module->count++] = binding;
        }
    qsort(module->symbols, module->count, sizeof(*module->symbols), symbol_compare);
}

/* 初始化与装卸通知均在 Windows loader 串行时序内；只有该时序修改模块表。 */
static void module_load(gaddr_t base, size_t size, const UNICODE_STRING *base_name)
{
    api_module_t *module = common_alloc(sizeof(*module));
    module->base = base;
    module->size = size;
    module_symbols(module, base_name);
    api_module_t **storage = NULL;
    size_t capacity = api_module_capacity;
    if (api_module_count == capacity) {
        capacity = (api_module_count + 1) * 2;
        storage = common_alloc(capacity * sizeof(*storage));
    }
    AcquireSRWLockExclusive(&api_index_lock);
    api_module_t **old = NULL;
    if (storage != NULL) {
        if (api_module_count != 0)
            memcpy(storage, api_modules, api_module_count * sizeof(*storage));
        old = api_modules;
        api_modules = storage;
        api_module_capacity = capacity;
    }
    size_t position = module_position(base);
    memmove(api_modules + position + 1, api_modules + position,
            (api_module_count - position) * sizeof(*api_modules));
    api_modules[position] = module;
    api_module_count++;
    ReleaseSRWLockExclusive(&api_index_lock);
    common_free(old);
}

static void module_unload(gaddr_t base)
{
    AcquireSRWLockExclusive(&api_index_lock);
    size_t position = module_position(base);
    api_module_t *module = api_modules[position];
    memmove(api_modules + position, api_modules + position + 1,
            (api_module_count - position - 1) * sizeof(*api_modules));
    api_module_count--;
    for (size_t i = 0; i < module->count; i++)
        atomic_store_explicit(&module->symbols[i]->target, 0, memory_order_release);
    while (module->owned != NULL) {
        api_owned_binding_t *item = module->owned;
        module->owned = item->next;
        binding_recycle(item);
    }
    ReleaseSRWLockExclusive(&api_index_lock);
    common_free(module->symbols);
    common_free(module);
}

static VOID CALLBACK api_dll_notification(ULONG reason, const api_dll_notification_t *data, PVOID context)
{
    common_errors_t saved = common_errors_save();
    switch (reason) {
    case API_DLL_LOADED:
        module_load((uintptr_t)data->base, data->size, data->base_name);
        break;
    case API_DLL_UNLOADED:
        module_unload((uintptr_t)data->base);
        break;
    }
    common_errors_restore(saved);
}

/* 初始模块的 SizeOfImage 从同一映像 PE 头取得；两种 ABI 的字段偏移相同。 */
static void module_initial(gaddr_t base, const UNICODE_STRING *name)
{
    LONG nt_offset = 0;
    DWORD size = 0;
    export_read(&nt_offset, base + offsetof(IMAGE_DOS_HEADER, e_lfanew), sizeof(nt_offset));
    export_read(&size, base + (DWORD)nt_offset + offsetof(IMAGE_NT_HEADERS32, OptionalHeader.SizeOfImage), sizeof(size));
    module_load(base, size, name);
}

typedef NTSTATUS(NTAPI *api_loader_lock_t)(ULONG flags, ULONG *disposition, ULONG_PTR *cookie);
typedef NTSTATUS(NTAPI *api_loader_unlock_t)(ULONG flags, ULONG_PTR cookie);

void api_init(void)
{
#define EXPORT_HOOK(index, module, label, entry, syscall_entry) \
    api_exports[index].binding.name = label; \
    api_exports[index].binding.hook = (uintptr_t)entry; \
    api_exports[index].binding.syscall_hook = (uintptr_t)syscall_entry;
    API_EXPORT_BINDINGS(EXPORT_HOOK)
#undef EXPORT_HOOK
#undef API_EXPORT_BINDINGS
    common_errors_t saved = common_errors_save();
    for (size_t i = 0; i < API_EXPORT_COUNT; i++)
        api_exports[i].binding.signature = sigdb_find(api_exports[i].binding.name, sizeof(void *) == 8);
    HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
    api_loader_lock_t lock = (api_loader_lock_t)(void *)GetProcAddress(ntdll, "LdrLockLoaderLock");
    api_loader_unlock_t unlock = (api_loader_unlock_t)(void *)GetProcAddress(ntdll, "LdrUnlockLoaderLock");
    api_register_notification_t register_notification =
        (api_register_notification_t)(void *)GetProcAddress(ntdll, "LdrRegisterDllNotification");
    ULONG_PTR loader_cookie = 0;
    NTSTATUS status = lock(0, NULL, &loader_cookie);
    if (status != 0)
        common_failure_fatal(&(common_failure_t){.operation = "LdrLockLoaderLock", .status = (uint32_t)status});
    PVOID notification_cookie = NULL;
    status = register_notification(0, api_dll_notification, NULL, &notification_cookie);
    if (status != 0)
        common_failure_fatal(&(common_failure_t){.operation = "LdrRegisterDllNotification", .status = (uint32_t)status});
    LIST_ENTRY *head = &NtCurrentTeb()->ProcessEnvironmentBlock->Ldr->InMemoryOrderModuleList;
    for (LIST_ENTRY *link = head->Flink; link != head; link = link->Flink) {
        const LDR_DATA_TABLE_ENTRY *entry = CONTAINING_RECORD(link, LDR_DATA_TABLE_ENTRY, InMemoryOrderLinks);
        UNICODE_STRING name = entry->FullDllName;
        size_t length = name.Length / sizeof(WCHAR);
        size_t first = length;
        while (first != 0 && name.Buffer[first - 1] != L'\\')
            first--;
        name.Buffer += first;
        name.Length = (USHORT)((length - first) * sizeof(WCHAR));
        name.MaximumLength = name.Length;
        module_initial((uintptr_t)entry->DllBase, &name);
    }
#if !defined(_WIN64)
    /* 原生 AMD64 ntdll 不在 PEB32 模块链；复用已有完整地址。 */
    WCHAR text[] = L"ntdll.dll";
    UNICODE_STRING name = {sizeof(text) - sizeof(WCHAR), sizeof(text), text};
    module_initial(common_ntdll(true), &name);
#endif
    status = unlock(0, loader_cookie);
    if (status != 0)
        common_failure_fatal(&(common_failure_t){.operation = "LdrUnlockLoaderLock", .status = (uint32_t)status});
    common_errors_restore(saved);
}
