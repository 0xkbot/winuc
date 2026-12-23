#include "qemu/osdep.h"
#include "uc_priv.h"
#include "../runtime.h"
#include "backend/runtime/handler/hardware/hardware.h"
#include <wchar.h>
#include <psapi.h>
#include "sigdb_exports.h"

NTSYSAPI NTSTATUS NTAPI NtCompareObjects(HANDLE, HANDLE);
enum {
    PROCESS_INFO_DEBUG_PORT = 7,
    PROCESS_INFO_DEBUG_OBJECT_HANDLE = 0x1e,
    PROCESS_INFO_DEBUG_FLAGS = 0x1f
};

/* Consume the current PEB identity; the loader owns its replacement and lifetime. */
#if !defined(WINUC_WOW64_NATIVE)
static bool sample_module(gaddr_t module)
{
    if (!module) {
        const BYTE *peb = (const BYTE *)NtCurrentTeb()->ProcessEnvironmentBlock;
        uintptr_t actual = 0;
#if defined(_WIN64)
        memcpy(&actual, peb + 0x10, sizeof(actual));
#else
        memcpy(&actual, peb + 0x08, sizeof(actual));
#endif
        module = actual;
    }
    return runtime_image_module != 0 && module == runtime_image_module;
}

static DWORD put_name(void *out, uint64_t unit, const void *text, uint64_t len, DWORD size, bool ex)
{
    if (!size) {
        SetLastError(ERROR_INSUFFICIENT_BUFFER);
        return 0;
    }
    uint64_t count = len < size ? len : size - 1;
    memcpy(out, text, (size_t)(count * unit));
    memset((BYTE *)out + count * unit, 0, (size_t)unit);
    if (len >= size) {
        if (!ex) {
            SetLastError(ERROR_INSUFFICIENT_BUFFER);
            return size;
        }
        return (DWORD)count;
    }
    return (DWORD)len;
}

static DWORD put_name_w(LPWSTR name, DWORD size, bool ex)
{
    return put_name(name, sizeof(wchar_t), runtime_image_path, wcslen(runtime_image_path), size, ex);
}

static DWORD put_name_a(LPSTR name, DWORD size, bool ex)
{
    int length = WideCharToMultiByte(CP_ACP, 0, runtime_image_path, -1, NULL, 0, NULL, NULL);
    if (!length)
        common_failure_fatal("runtime_failure operation=WideCharToMultiByte(path length) error=%u",
                             (unsigned)GetLastError());
    char *text = common_alloc((uint64_t)length);
    if (!WideCharToMultiByte(CP_ACP, 0, runtime_image_path, -1, text, length, NULL, NULL))
        common_failure_fatal("runtime_failure operation=WideCharToMultiByte(path) error=%u",
                             (unsigned)GetLastError());
    DWORD result = put_name(name, 1, text, (uint64_t)length - 1, size, ex);
    common_free(text);
    return result;
}

void process_init(void)
{
    BYTE *peb = (BYTE *)NtCurrentTeb()->ProcessEnvironmentBlock;
    peb[2] = 0;
    ULONG flags = 0;
#if defined(_WIN64)
    memcpy(&flags, peb + 0xbc, sizeof(flags));
    flags &= ~0x70u;
    memcpy(peb + 0xbc, &flags, sizeof(flags));
#else
    memcpy(&flags, peb + 0x68, sizeof(flags));
    flags &= ~0x70u;
    memcpy(peb + 0x68, &flags, sizeof(flags));
#endif
}

static DWORD WINAPI hook_kernel32_get_module_file_name_a(HMODULE module, LPSTR name, DWORD size);

static DWORD WINAPI hook_kernel32_k32_get_module_file_name_ex_a(HANDLE process, HMODULE module, LPSTR name,
                                                                DWORD size);

static DWORD WINAPI hook_kernel32_get_module_file_name_w(HMODULE module, LPWSTR name, DWORD size);

static DWORD WINAPI hook_kernel32_k32_get_module_file_name_ex_w(HANDLE process, HMODULE module, LPWSTR name,
                                                                DWORD size);

static DWORD WINAPI hook_kernelbase_get_module_file_name_a(HMODULE module, LPSTR name, DWORD size);

static DWORD WINAPI hook_kernelbase_k32_get_module_file_name_ex_a(HANDLE process, HMODULE module, LPSTR name,
                                                                  DWORD size);

static DWORD WINAPI hook_kernelbase_get_module_file_name_w(HMODULE module, LPWSTR name, DWORD size);

static DWORD WINAPI hook_kernelbase_k32_get_module_file_name_ex_w(HANDLE process, HMODULE module, LPWSTR name,
                                                                  DWORD size);

static DWORD WINAPI hook_psapi_get_module_file_name_ex_a(HANDLE process, HMODULE module, LPSTR name,
                                                         DWORD size);

static DWORD WINAPI hook_psapi_get_module_file_name_ex_w(HANDLE process, HMODULE module, LPWSTR name,
                                                         DWORD size);

static BOOL WINAPI hook_kernel32_is_debugger_present(void);

static BOOL WINAPI hook_kernel32_check_remote_debugger_present(HANDLE process, PBOOL present);

static BOOL WINAPI hook_kernel32_get_process_affinity_mask(HANDLE process, PDWORD_PTR process_mask,
                                                           PDWORD_PTR system_mask);

static BOOL WINAPI hook_kernelbase_is_debugger_present(void);

static BOOL WINAPI hook_kernelbase_check_remote_debugger_present(HANDLE process, PBOOL present);

static BOOL WINAPI hook_kernelbase_get_process_affinity_mask(HANDLE process, PDWORD_PTR process_mask,
                                                             PDWORD_PTR system_mask);
#endif
HANDLER_LOCAL NTSTATUS NTAPI hook_ntdll_nt_query_information_process(HANDLE process, PROCESSINFOCLASS info_class,
                                                              PVOID info, ULONG length, PULONG returned);
#if !defined(WINUC_WOW64_NATIVE)
static api_export_define_t kernel32_exports[] = {
    API_EXPORT(GetModuleFileNameA, hook_kernel32_get_module_file_name_a),
    API_EXPORT(K32GetModuleFileNameExA, hook_kernel32_k32_get_module_file_name_ex_a),
    API_EXPORT(GetModuleFileNameW, hook_kernel32_get_module_file_name_w),
    API_EXPORT(K32GetModuleFileNameExW, hook_kernel32_k32_get_module_file_name_ex_w),
    API_EXPORT(IsDebuggerPresent, hook_kernel32_is_debugger_present),
    API_EXPORT(CheckRemoteDebuggerPresent, hook_kernel32_check_remote_debugger_present),
    API_EXPORT(GetProcessAffinityMask, hook_kernel32_get_process_affinity_mask),
};

API_EXPORT_MODULE(L"kernel32.dll", kernel32_exports);

static api_export_define_t kernelbase_exports[] = {
    API_EXPORT(GetModuleFileNameA, hook_kernelbase_get_module_file_name_a),
    API_EXPORT(K32GetModuleFileNameExA, hook_kernelbase_k32_get_module_file_name_ex_a),
    API_EXPORT(GetModuleFileNameW, hook_kernelbase_get_module_file_name_w),
    API_EXPORT(K32GetModuleFileNameExW, hook_kernelbase_k32_get_module_file_name_ex_w),
    API_EXPORT(IsDebuggerPresent, hook_kernelbase_is_debugger_present),
    API_EXPORT(CheckRemoteDebuggerPresent, hook_kernelbase_check_remote_debugger_present),
    API_EXPORT(GetProcessAffinityMask, hook_kernelbase_get_process_affinity_mask),
};

API_EXPORT_MODULE(L"kernelbase.dll", kernelbase_exports);

static api_export_define_t psapi_exports[] = {
    API_EXPORT(GetModuleFileNameExA, hook_psapi_get_module_file_name_ex_a),
    API_EXPORT(GetModuleFileNameExW, hook_psapi_get_module_file_name_ex_w),
};

API_EXPORT_MODULE(L"psapi.dll", psapi_exports);

static api_export_define_t ntdll_exports[] = {
    API_EXPORT(NtQueryInformationProcess, hook_ntdll_nt_query_information_process),
};

API_EXPORT_MODULE(L"ntdll.dll", ntdll_exports);

static DWORD WINAPI hook_kernel32_get_module_file_name_a(HMODULE module, LPSTR name, DWORD size)
{
    if (sample_module((uintptr_t)module)) {
        trace_log("GetModuleFileNameA 样本原路径");
        return put_name_a(name, size, false);
    }
    return ((DWORD(WINAPI *)(HMODULE module, LPSTR name, DWORD size))kernel32_exports[0].function->target)(
        module, name, size);
}

static DWORD WINAPI hook_kernel32_k32_get_module_file_name_ex_a(HANDLE process, HMODULE module, LPSTR name,
                                                                DWORD size)
{
    if (NtCompareObjects(process, ((HANDLE)(LONG_PTR)-1)) == 0 && sample_module((uintptr_t)module)) {
        trace_log("K32GetModuleFileNameExA 样本原路径");
        return put_name_a(name, size, true);
    }
    return ((DWORD(WINAPI *)(HANDLE process, HMODULE module, LPSTR name, DWORD size))kernel32_exports[1]
                .function->target)(process, module, name, size);
}

static DWORD WINAPI hook_kernel32_get_module_file_name_w(HMODULE module, LPWSTR name, DWORD size)
{
    if (sample_module((uintptr_t)module)) {
        trace_log("GetModuleFileNameW 样本原路径");
        return put_name_w(name, size, false);
    }
    return ((DWORD(WINAPI *)(HMODULE module, LPWSTR name, DWORD size))kernel32_exports[2].function->target)(
        module, name, size);
}

static DWORD WINAPI hook_kernel32_k32_get_module_file_name_ex_w(HANDLE process, HMODULE module, LPWSTR name,
                                                                DWORD size)
{
    if (NtCompareObjects(process, ((HANDLE)(LONG_PTR)-1)) == 0 && sample_module((uintptr_t)module)) {
        trace_log("K32GetModuleFileNameExW 样本原路径");
        return put_name_w(name, size, true);
    }
    return ((DWORD(WINAPI *)(HANDLE process, HMODULE module, LPWSTR name, DWORD size))kernel32_exports[3]
                .function->target)(process, module, name, size);
}

static DWORD WINAPI hook_kernelbase_get_module_file_name_a(HMODULE module, LPSTR name, DWORD size)
{
    if (sample_module((uintptr_t)module)) {
        trace_log("GetModuleFileNameA 样本原路径");
        return put_name_a(name, size, false);
    }
    return ((DWORD(WINAPI *)(HMODULE module, LPSTR name, DWORD size))kernelbase_exports[0].function->target)(
        module, name, size);
}

static DWORD WINAPI hook_kernelbase_k32_get_module_file_name_ex_a(HANDLE process, HMODULE module, LPSTR name,
                                                                  DWORD size)
{
    if (NtCompareObjects(process, ((HANDLE)(LONG_PTR)-1)) == 0 && sample_module((uintptr_t)module)) {
        trace_log("K32GetModuleFileNameExA 样本原路径");
        return put_name_a(name, size, true);
    }
    return ((DWORD(WINAPI *)(HANDLE process, HMODULE module, LPSTR name, DWORD size))kernelbase_exports[1]
                .function->target)(process, module, name, size);
}

static DWORD WINAPI hook_kernelbase_get_module_file_name_w(HMODULE module, LPWSTR name, DWORD size)
{
    if (sample_module((uintptr_t)module)) {
        trace_log("GetModuleFileNameW 样本原路径");
        return put_name_w(name, size, false);
    }
    return ((DWORD(WINAPI *)(HMODULE module, LPWSTR name, DWORD size))kernelbase_exports[2].function->target)(
        module, name, size);
}

static DWORD WINAPI hook_kernelbase_k32_get_module_file_name_ex_w(HANDLE process, HMODULE module, LPWSTR name,
                                                                  DWORD size)
{
    if (NtCompareObjects(process, ((HANDLE)(LONG_PTR)-1)) == 0 && sample_module((uintptr_t)module)) {
        trace_log("K32GetModuleFileNameExW 样本原路径");
        return put_name_w(name, size, true);
    }
    return ((DWORD(WINAPI *)(HANDLE process, HMODULE module, LPWSTR name, DWORD size))kernelbase_exports[3]
                .function->target)(process, module, name, size);
}

static DWORD WINAPI hook_psapi_get_module_file_name_ex_a(HANDLE process, HMODULE module, LPSTR name,
                                                         DWORD size)
{
    if (NtCompareObjects(process, ((HANDLE)(LONG_PTR)-1)) == 0 && sample_module((uintptr_t)module)) {
        trace_log("GetModuleFileNameExA 样本原路径");
        return put_name_a(name, size, true);
    }
    return ((DWORD(WINAPI *)(HANDLE process, HMODULE module, LPSTR name, DWORD size))psapi_exports[0]
                .function->target)(process, module, name, size);
}

static DWORD WINAPI hook_psapi_get_module_file_name_ex_w(HANDLE process, HMODULE module, LPWSTR name,
                                                         DWORD size)
{
    if (NtCompareObjects(process, ((HANDLE)(LONG_PTR)-1)) == 0 && sample_module((uintptr_t)module)) {
        trace_log("GetModuleFileNameExW 样本原路径");
        return put_name_w(name, size, true);
    }
    return ((DWORD(WINAPI *)(HANDLE process, HMODULE module, LPWSTR name, DWORD size))psapi_exports[1]
                .function->target)(process, module, name, size);
}

static BOOL WINAPI hook_kernel32_is_debugger_present(void)
{
    trace_log("IsDebuggerPresent 反调试改写");
    return FALSE;
}

static BOOL WINAPI hook_kernel32_check_remote_debugger_present(HANDLE process, PBOOL present)
{
    if (NtCompareObjects(process, ((HANDLE)(LONG_PTR)-1)) == 0) {
        *present = FALSE;
        trace_log("CheckRemoteDebuggerPresent 反调试改写");
        return TRUE;
    }
    return ((BOOL(WINAPI *)(HANDLE process, PBOOL present))kernel32_exports[5].function->target)(process,
                                                                                                 present);
}

static BOOL WINAPI hook_kernel32_get_process_affinity_mask(HANDLE process, PDWORD_PTR process_mask,
                                                           PDWORD_PTR system_mask)
{
    BOOL result =
        ((BOOL(WINAPI *)(HANDLE process, PDWORD_PTR process_mask, PDWORD_PTR system_mask))kernel32_exports[6]
             .function->target)(process, process_mask, system_mask);
    if (NtCompareObjects(process, ((HANDLE)(LONG_PTR)-1)) == 0) {
        *system_mask = (DWORD_PTR)hardware_processor_mask();
        trace_log("GetProcessAffinityMask 系统掩码画像");
    }
    return result;
}

static BOOL WINAPI hook_kernelbase_is_debugger_present(void)
{
    trace_log("IsDebuggerPresent 反调试改写");
    return FALSE;
}

static BOOL WINAPI hook_kernelbase_check_remote_debugger_present(HANDLE process, PBOOL present)
{
    if (NtCompareObjects(process, ((HANDLE)(LONG_PTR)-1)) == 0) {
        *present = FALSE;
        trace_log("CheckRemoteDebuggerPresent 反调试改写");
        return TRUE;
    }
    return ((BOOL(WINAPI *)(HANDLE process, PBOOL present))kernelbase_exports[5].function->target)(process,
                                                                                                   present);
}

static BOOL WINAPI hook_kernelbase_get_process_affinity_mask(HANDLE process, PDWORD_PTR process_mask,
                                                             PDWORD_PTR system_mask)
{
    BOOL result = ((BOOL(WINAPI *)(HANDLE process, PDWORD_PTR process_mask,
                                   PDWORD_PTR system_mask))kernelbase_exports[6]
                       .function->target)(process, process_mask, system_mask);
    if (NtCompareObjects(process, ((HANDLE)(LONG_PTR)-1)) == 0) {
        *system_mask = (DWORD_PTR)hardware_processor_mask();
        trace_log("GetProcessAffinityMask 系统掩码画像");
    }
    return result;
}
#endif

HANDLER_LOCAL NTSTATUS NTAPI hook_ntdll_nt_query_information_process(HANDLE process, PROCESSINFOCLASS info_class,
                                                              PVOID info, ULONG length, PULONG returned)
{
    NTSTATUS result = ((NTSTATUS(NTAPI *)(HANDLE process, PROCESSINFOCLASS info_class, PVOID info,
                                          ULONG length, PULONG returned))HANDLER_ORIGINAL(NtQueryInformationProcess, ntdll_exports[0]))(process, info_class, info, length, returned);
    if (NtCompareObjects(process, ((HANDLE)(LONG_PTR)-1)) != 0)
        return result;
    /* PORT_NOT_SET is the normal result when no debug object exists. Other
     * failures, including parameter and permission errors, belong to Windows. */
    if (result < 0 && !(info_class == PROCESS_INFO_DEBUG_OBJECT_HANDLE && (ULONG)result == 0xc0000353u))
        return result;
    switch ((ULONG)info_class) {
    case PROCESS_INFO_DEBUG_PORT:
        *(ULONG_PTR *)info = 0;
        break;
    case PROCESS_INFO_DEBUG_FLAGS:
        *(ULONG *)info = 1;
        break;
    case PROCESS_INFO_DEBUG_OBJECT_HANDLE:
        *(HANDLE *)info = NULL;
        if (returned)
            *returned = sizeof(HANDLE);
        result = (NTSTATUS)0xc0000353u;
        break;
    default:
        return result;
    }
    trace_log("NtQueryInformationProcess 反调试改写：class=%u", (unsigned)info_class);
    return result;
}

HANDLER_INSTRUCTION_ENTRY(process_nt_query_information_process_instruction,
    hook_ntdll_nt_query_information_process, (HANDLE process, PROCESSINFOCLASS info_class, PVOID info, ULONG length, PULONG returned), 5, 1)

#if !defined(WINUC_WOW64_NATIVE)
static api_export_define_t ntdll_syscalls[] = {
    API_SYSCALL(NtQueryInformationProcess, process_nt_query_information_process_instruction),
};

API_SYSCALL_MODULE(L"ntdll.dll", ntdll_syscalls);
#endif
