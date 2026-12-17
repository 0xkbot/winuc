/* process：主模块身份与进程查询（docs/handlers.md#进程与反调试）。 */
#include "process.h"
#include "process_int.h"
#include "backend/trace/trace.h"
#include "backend/dispatch/call.h"
#include "backend/handlers/hardware/hardware.h"
#include <intrin.h>
#include "backend/loader/loader.h"
#include "backend/common/common_abi_int.h"

/* ---------------------------------------------------------------- 主模块身份（docs/handlers.md#初始化样本的主模块身份） */

#if defined(_WIN64)
#define CURRENT_IMAGE_BASE() (*(HMODULE *)((BYTE *)__readgsqword(0x60) + 0x10))
#else
#define CURRENT_IMAGE_BASE() (*(HMODULE *)((BYTE *)__readfsdword(0x30) + 0x08))
#endif

/* 模块参数是否指样本模块：NULL 视同当前 PEB.ImageBaseAddress（EXE 初始化后为样本基址）。 */
#if !defined(UC_WIN_NATIVE64)
static bool sample_module(HMODULE module)
{
    HMODULE sample = loader_module();
    return sample != NULL && (module == NULL ? CURRENT_IMAGE_BASE() : module) == sample;
}

/* 原 API 的输出规则（本机实测，见文档表）：ex 为 K32GetModuleFileNameExA/W，否则为 GetModuleFileNameA/W。
 * text 为 len 个 unit 字节宽的字符（不含 NUL）。 */
static DWORD put_name(void *out, size_t unit, const void *text, size_t len, DWORD size, bool ex)
{
    if (size > len) {
        memcpy(out, text, len * unit);
        memset((BYTE *)out + len * unit, 0, unit);
        if (!ex)
            SetLastError(ERROR_SUCCESS);
        return (DWORD)len;
    }
    if (size == 0) {
        SetLastError(ERROR_INSUFFICIENT_BUFFER);
        return 0;
    }
    memcpy(out, text, (size - 1) * unit);
    memset((BYTE *)out + (size - 1) * unit, 0, unit);
    if (ex)
        return size - 1;
    SetLastError(ERROR_INSUFFICIENT_BUFFER);
    return size;
}

static DWORD put_name_w(LPWSTR name, DWORD size, bool ex)
{
    const wchar_t *path = loader_path();
    return put_name(name, sizeof(wchar_t), path, wcslen(path), size, ex);
}

/* A 版本：路径先以 CP_ACP 整体转换，再按字节截断。转换是内部辅助操作，在自身边界保留两个当前错误值。 */
static DWORD put_name_a(LPSTR name, DWORD size, bool ex)
{
    const wchar_t *path = loader_path();
    common_errors_t saved = common_errors_save();
    int bytes = WideCharToMultiByte(CP_ACP, 0, path, -1, NULL, 0, NULL, NULL);
    if (bytes == 0)
        common_failure_fatal(&(common_failure_t){.operation = "WideCharToMultiByte", .status = GetLastError()});
    char *text = common_alloc((size_t)bytes);
    if (WideCharToMultiByte(CP_ACP, 0, path, -1, text, bytes, NULL, NULL) == 0)
        common_failure_fatal(&(common_failure_t){.operation = "WideCharToMultiByte", .status = GetLastError()});
    common_errors_restore(saved);
    DWORD result = put_name(name, 1, text, (size_t)bytes - 1, size, ex);
    common_free(text);
    return result;
}

DWORD process_get_module_file_name_w(const api_binding_t *b, HMODULE module, LPWSTR name, DWORD size)
{
    if (sample_module(module))
        return put_name_w(name, size, false);
    return API_ORIGINAL(b, DWORD(WINAPI *)(HMODULE, LPWSTR, DWORD))(module, name, size);
}

DWORD process_get_module_file_name_a(const api_binding_t *b, HMODULE module, LPSTR name, DWORD size)
{
    if (sample_module(module))
        return put_name_a(name, size, false);
    return API_ORIGINAL(b, DWORD(WINAPI *)(HMODULE, LPSTR, DWORD))(module, name, size);
}

DWORD process_get_module_file_name_ex_w(const api_binding_t *b, HANDLE process, HMODULE module, LPWSTR name, DWORD size)
{
    if (common_same_object(process, GetCurrentProcess()) && sample_module(module))
        return put_name_w(name, size, true);
    return API_ORIGINAL(b, DWORD(WINAPI *)(HANDLE, HMODULE, LPWSTR, DWORD))(process, module, name, size);
}

DWORD process_get_module_file_name_ex_a(const api_binding_t *b, HANDLE process, HMODULE module, LPSTR name, DWORD size)
{
    if (common_same_object(process, GetCurrentProcess()) && sample_module(module))
        return put_name_a(name, size, true);
    return API_ORIGINAL(b, DWORD(WINAPI *)(HANDLE, HMODULE, LPSTR, DWORD))(process, module, name, size);
}

#endif

#define PROCESS_STATUS_PORT_NOT_SET ((NTSTATUS)0xC0000353L)
enum { PROCESS_INFO_DEBUG_PORT = 7, PROCESS_INFO_DEBUG_OBJECT_HANDLE = 0x1E, PROCESS_INFO_DEBUG_FLAGS = 0x1F };

void process_init(void)
{
#if defined(_WIN64)
    BYTE *peb = (BYTE *)__readgsqword(0x60);
    *(ULONG *)(peb + 0xBC) = 0;
#else
    BYTE *peb = (BYTE *)__readfsdword(0x30);
    *(ULONG *)(peb + 0x68) = 0;
#endif
    peb[2] = 0;
#if defined(UC_WIN_NATIVE64)
    *(ULONG *)(peb + 0xb8) = hardware_logical_processors();
#endif
}

static bool is_self(HANDLE process) { return common_same_object64((uint64_t)(intptr_t)process, UINT64_MAX); }

#if !defined(UC_WIN_NATIVE64)
BOOL process_is_debugger_present(const api_binding_t *b)
{
    call_log_result("%s 模拟返回：0", api_binding_name(b));
    return FALSE;
}

BOOL process_check_remote_debugger_present(const api_binding_t *b, HANDLE process, PBOOL present)
{
    if (!is_self(process))
        return API_ORIGINAL(b, BOOL(WINAPI *)(HANDLE, PBOOL))(process, present);
    *present = FALSE;
    call_log_result("%s 模拟返回：present=0，返回=1", api_binding_name(b));
    return TRUE;
}

#endif

NTSTATUS process_nt_query_information_process(const api_binding_t *b, HANDLE process, PROCESSINFOCLASS info_class,
                                               PVOID info, ULONG length, PULONG returned)
{
    typedef NTSTATUS(NTAPI * original_t)(HANDLE, PROCESSINFOCLASS, PVOID, ULONG, PULONG);
    if (((ULONG)info_class != PROCESS_INFO_DEBUG_PORT && (ULONG)info_class != PROCESS_INFO_DEBUG_OBJECT_HANDLE &&
         (ULONG)info_class != PROCESS_INFO_DEBUG_FLAGS) ||
        !is_self(process))
        return API_ORIGINAL(b, original_t)(process, info_class, info, length, returned);
    NTSTATUS result = 0;
    ULONG size = 0;
    switch ((ULONG)info_class) {
    case PROCESS_INFO_DEBUG_PORT:
        *(ULONG_PTR *)info = 0;
        size = sizeof(ULONG_PTR);
        break;
    case PROCESS_INFO_DEBUG_OBJECT_HANDLE:
        *(HANDLE *)info = NULL;
        size = sizeof(HANDLE);
        result = PROCESS_STATUS_PORT_NOT_SET;
        break;
    case PROCESS_INFO_DEBUG_FLAGS:
        *(ULONG *)info = 1;
        size = sizeof(ULONG);
        break;
    }
    if (returned)
        *returned = size;
    call_log_result("%s 反调试画像：class=0x%x，返回=0x%lx", api_binding_name(b), (unsigned)info_class, (ULONG)result);
    return result;
}

#if !defined(UC_WIN_NATIVE64)
BOOL process_get_process_affinity_mask(const api_binding_t *b, HANDLE process, PDWORD_PTR process_mask,
                                        PDWORD_PTR system_mask)
{
    BOOL result = API_ORIGINAL(b, BOOL(WINAPI *)(HANDLE, PDWORD_PTR, PDWORD_PTR))(process, process_mask, system_mask);
    if (is_self(process)) {
        *system_mask = hardware_processor_mask();
        call_log_result("%s 系统画像：mask=0x%zx，返回=%d", api_binding_name(b), (size_t)hardware_processor_mask(), result);
    }
    return result;
}

#endif

/* NT原型入口与syscall参数封装共用上面的策略实现。 */
#if defined(UC_WIN_NATIVE64)
NTSTATUS NTAPI process_query_information_entry(HANDLE process, PROCESSINFOCLASS info_class, PVOID info, ULONG length, PULONG returned)
{
    return process_nt_query_information_process(&process_native_bindings[0].binding, process, info_class, info, length, returned);
}
NTSTATUS NTAPI process_query_information_entry_syscall(SYSCALL_PARAMETERS)
{
    return process_query_information_entry(SYSCALL_ARG(HANDLE, 0), SYSCALL_ARG(PROCESSINFOCLASS, 1), SYSCALL_ARG(PVOID, 2), SYSCALL_ARG(ULONG, 3), SYSCALL_ARG(PULONG, 4));
}
#elif !defined(_WIN64)
/* 共享指针和入口在注册时写入，静态存储只做零初始化。 */
#define PROCESS_NATIVE_EXPORTS(X) \
    X(0, "NtQueryInformationProcess", process_query_information_entry, process_query_information_entry_syscall_abi64)
api_export_t process_native_bindings[1] = {0};
void process_register_native(void)
{
    common_native_call_frame_t bridge = {0};
    common_native_call64((uintptr_t)process_init_abi64, NULL, 0, &bridge);
#define EXPORT_BINDING(index, symbol, entry, syscall_entry) \
    process_native_bindings[index].module = "ntdll.dll"; \
    process_native_bindings[index].binding.name = symbol; \
    process_native_bindings[index].binding.hook = (uintptr_t)entry##_abi64; \
    process_native_bindings[index].binding.syscall_hook = (uintptr_t)syscall_entry;
    PROCESS_NATIVE_EXPORTS(EXPORT_BINDING)
#undef EXPORT_BINDING
    api_register_exports(process_native_bindings, sizeof(process_native_bindings) / sizeof(process_native_bindings[0]), true);
}
#undef PROCESS_NATIVE_EXPORTS
#endif
