#include "qemu/osdep.h"
#include "uc_priv.h"
#include "../runtime.h"
#include "backend/runtime/handler/hardware/hardware.h"
#include <wchar.h>
#include <psapi.h>
#include "sigdb_exports.h"
#include "process_policy.h"

/* Consume the current PEB identity; the loader owns its replacement and lifetime. */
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

/* Format the selected module path with the ordinary or Ex truncation result. */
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

/* Write the runtime path in UTF-16 directly from its current storage. */
static DWORD put_name_w(LPWSTR name, DWORD size, bool ex)
{
    return put_name(name, sizeof(wchar_t), runtime_image_path, wcslen(runtime_image_path), size, ex);
}

/* Convert the path for the ANSI caller and free the temporary text in this frame. */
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

enum {
    PROCESS_GET_MODULE_FILE_NAME_A,
    PROCESS_GET_MODULE_FILE_NAME_EX_A,
    PROCESS_GET_MODULE_FILE_NAME_W,
    PROCESS_GET_MODULE_FILE_NAME_EX_W,
    PROCESS_IS_DEBUGGER_PRESENT,
    PROCESS_CHECK_REMOTE_DEBUGGER_PRESENT,
    PROCESS_GET_AFFINITY_MASK,
};

enum {
    PROCESS_PSAPI_GET_MODULE_FILE_NAME_EX_A,
    PROCESS_PSAPI_GET_MODULE_FILE_NAME_EX_W,
};

static api_export_define_t kernel32_exports[] = {
    [PROCESS_GET_MODULE_FILE_NAME_A] = API_EXPORT(GetModuleFileNameA, hook_kernel32_get_module_file_name_a),
    [PROCESS_GET_MODULE_FILE_NAME_EX_A] = API_EXPORT(K32GetModuleFileNameExA, hook_kernel32_k32_get_module_file_name_ex_a),
    [PROCESS_GET_MODULE_FILE_NAME_W] = API_EXPORT(GetModuleFileNameW, hook_kernel32_get_module_file_name_w),
    [PROCESS_GET_MODULE_FILE_NAME_EX_W] = API_EXPORT(K32GetModuleFileNameExW, hook_kernel32_k32_get_module_file_name_ex_w),
    [PROCESS_IS_DEBUGGER_PRESENT] = API_EXPORT(IsDebuggerPresent, hook_kernel32_is_debugger_present),
    [PROCESS_CHECK_REMOTE_DEBUGGER_PRESENT] = API_EXPORT(CheckRemoteDebuggerPresent, hook_kernel32_check_remote_debugger_present),
    [PROCESS_GET_AFFINITY_MASK] = API_EXPORT(GetProcessAffinityMask, hook_kernel32_get_process_affinity_mask),
};
API_EXPORT_MODULE(L"kernel32.dll", kernel32_exports);
static api_export_define_t kernelbase_exports[] = {
    [PROCESS_GET_MODULE_FILE_NAME_A] = API_EXPORT(GetModuleFileNameA, hook_kernelbase_get_module_file_name_a),
    [PROCESS_GET_MODULE_FILE_NAME_EX_A] = API_EXPORT(K32GetModuleFileNameExA, hook_kernelbase_k32_get_module_file_name_ex_a),
    [PROCESS_GET_MODULE_FILE_NAME_W] = API_EXPORT(GetModuleFileNameW, hook_kernelbase_get_module_file_name_w),
    [PROCESS_GET_MODULE_FILE_NAME_EX_W] = API_EXPORT(K32GetModuleFileNameExW, hook_kernelbase_k32_get_module_file_name_ex_w),
    [PROCESS_IS_DEBUGGER_PRESENT] = API_EXPORT(IsDebuggerPresent, hook_kernelbase_is_debugger_present),
    [PROCESS_CHECK_REMOTE_DEBUGGER_PRESENT] = API_EXPORT(CheckRemoteDebuggerPresent, hook_kernelbase_check_remote_debugger_present),
    [PROCESS_GET_AFFINITY_MASK] = API_EXPORT(GetProcessAffinityMask, hook_kernelbase_get_process_affinity_mask),
};
API_EXPORT_MODULE(L"kernelbase.dll", kernelbase_exports);
static api_export_define_t psapi_exports[] = {
    [PROCESS_PSAPI_GET_MODULE_FILE_NAME_EX_A] = API_EXPORT(GetModuleFileNameExA, hook_psapi_get_module_file_name_ex_a),
    [PROCESS_PSAPI_GET_MODULE_FILE_NAME_EX_W] = API_EXPORT(GetModuleFileNameExW, hook_psapi_get_module_file_name_ex_w),
};
API_EXPORT_MODULE(L"psapi.dll", psapi_exports);

/* kernel32: Return the original sample path in ANSI for the selected module. */
static DWORD WINAPI hook_kernel32_get_module_file_name_a(HMODULE module, LPSTR name, DWORD size)
{
    if (sample_module((uintptr_t)module)) {
        trace_log("GetModuleFileNameA 样本原路径");
        return put_name_a(name, size, false);
    }
    __typeof__(&GetModuleFileNameA) original =
        (__typeof__(&GetModuleFileNameA))kernel32_exports[PROCESS_GET_MODULE_FILE_NAME_A].function->target;
    return original(module, name, size);
}

/* kernel32: Replace the ANSI path only for the sample module of the current process. */
static DWORD WINAPI hook_kernel32_k32_get_module_file_name_ex_a(HANDLE process, HMODULE module, LPSTR name,
                                                                DWORD size)
{
    if (NtCompareObjects(process, GetCurrentProcess()) == 0 && sample_module((uintptr_t)module)) {
        trace_log("K32GetModuleFileNameExA 样本原路径");
        return put_name_a(name, size, true);
    }
    __typeof__(&K32GetModuleFileNameExA) original =
        (__typeof__(&K32GetModuleFileNameExA))kernel32_exports[PROCESS_GET_MODULE_FILE_NAME_EX_A].function->target;
    return original(process, module, name, size);
}

/* kernel32: Return the original sample path in UTF-16 for the selected module. */
static DWORD WINAPI hook_kernel32_get_module_file_name_w(HMODULE module, LPWSTR name, DWORD size)
{
    if (sample_module((uintptr_t)module)) {
        trace_log("GetModuleFileNameW 样本原路径");
        return put_name_w(name, size, false);
    }
    __typeof__(&GetModuleFileNameW) original =
        (__typeof__(&GetModuleFileNameW))kernel32_exports[PROCESS_GET_MODULE_FILE_NAME_W].function->target;
    return original(module, name, size);
}

/* kernel32: Replace the UTF-16 path only for the sample module of the current process. */
static DWORD WINAPI hook_kernel32_k32_get_module_file_name_ex_w(HANDLE process, HMODULE module, LPWSTR name,
                                                                DWORD size)
{
    if (NtCompareObjects(process, GetCurrentProcess()) == 0 && sample_module((uintptr_t)module)) {
        trace_log("K32GetModuleFileNameExW 样本原路径");
        return put_name_w(name, size, true);
    }
    __typeof__(&K32GetModuleFileNameExW) original =
        (__typeof__(&K32GetModuleFileNameExW))kernel32_exports[PROCESS_GET_MODULE_FILE_NAME_EX_W].function->target;
    return original(process, module, name, size);
}

/* kernelbase: Return the original sample path in ANSI for the selected module. */
static DWORD WINAPI hook_kernelbase_get_module_file_name_a(HMODULE module, LPSTR name, DWORD size)
{
    if (sample_module((uintptr_t)module)) {
        trace_log("GetModuleFileNameA 样本原路径");
        return put_name_a(name, size, false);
    }
    __typeof__(&GetModuleFileNameA) original =
        (__typeof__(&GetModuleFileNameA))kernelbase_exports[PROCESS_GET_MODULE_FILE_NAME_A].function->target;
    return original(module, name, size);
}

/* kernelbase: Replace the ANSI path only for the sample module of the current process. */
static DWORD WINAPI hook_kernelbase_k32_get_module_file_name_ex_a(HANDLE process, HMODULE module, LPSTR name,
                                                                  DWORD size)
{
    if (NtCompareObjects(process, GetCurrentProcess()) == 0 && sample_module((uintptr_t)module)) {
        trace_log("K32GetModuleFileNameExA 样本原路径");
        return put_name_a(name, size, true);
    }
    __typeof__(&K32GetModuleFileNameExA) original =
        (__typeof__(&K32GetModuleFileNameExA))kernelbase_exports[PROCESS_GET_MODULE_FILE_NAME_EX_A].function->target;
    return original(process, module, name, size);
}

/* kernelbase: Return the original sample path in UTF-16 for the selected module. */
static DWORD WINAPI hook_kernelbase_get_module_file_name_w(HMODULE module, LPWSTR name, DWORD size)
{
    if (sample_module((uintptr_t)module)) {
        trace_log("GetModuleFileNameW 样本原路径");
        return put_name_w(name, size, false);
    }
    __typeof__(&GetModuleFileNameW) original =
        (__typeof__(&GetModuleFileNameW))kernelbase_exports[PROCESS_GET_MODULE_FILE_NAME_W].function->target;
    return original(module, name, size);
}

/* kernelbase: Replace the UTF-16 path only for the sample module of the current process. */
static DWORD WINAPI hook_kernelbase_k32_get_module_file_name_ex_w(HANDLE process, HMODULE module, LPWSTR name,
                                                                  DWORD size)
{
    if (NtCompareObjects(process, GetCurrentProcess()) == 0 && sample_module((uintptr_t)module)) {
        trace_log("K32GetModuleFileNameExW 样本原路径");
        return put_name_w(name, size, true);
    }
    __typeof__(&K32GetModuleFileNameExW) original =
        (__typeof__(&K32GetModuleFileNameExW))kernelbase_exports[PROCESS_GET_MODULE_FILE_NAME_EX_W].function->target;
    return original(process, module, name, size);
}

/* psapi: Replace the ANSI path only for the sample module of the current process. */
static DWORD WINAPI hook_psapi_get_module_file_name_ex_a(HANDLE process, HMODULE module, LPSTR name,
                                                         DWORD size)
{
    if (NtCompareObjects(process, GetCurrentProcess()) == 0 && sample_module((uintptr_t)module)) {
        trace_log("GetModuleFileNameExA 样本原路径");
        return put_name_a(name, size, true);
    }
    __typeof__(&GetModuleFileNameExA) original =
        (__typeof__(&GetModuleFileNameExA))psapi_exports[PROCESS_PSAPI_GET_MODULE_FILE_NAME_EX_A].function->target;
    return original(process, module, name, size);
}

/* psapi: Replace the UTF-16 path only for the sample module of the current process. */
static DWORD WINAPI hook_psapi_get_module_file_name_ex_w(HANDLE process, HMODULE module, LPWSTR name,
                                                         DWORD size)
{
    if (NtCompareObjects(process, GetCurrentProcess()) == 0 && sample_module((uintptr_t)module)) {
        trace_log("GetModuleFileNameExW 样本原路径");
        return put_name_w(name, size, true);
    }
    __typeof__(&GetModuleFileNameExW) original =
        (__typeof__(&GetModuleFileNameExW))psapi_exports[PROCESS_PSAPI_GET_MODULE_FILE_NAME_EX_W].function->target;
    return original(process, module, name, size);
}

/* kernel32: Report the configured debugger state for the current process. */
static BOOL WINAPI hook_kernel32_is_debugger_present(void)
{
    trace_log("IsDebuggerPresent 反调试改写");
    return FALSE;
}

/* kernel32: Apply the configured debugger state to self queries and delegate other handles. */
static BOOL WINAPI hook_kernel32_check_remote_debugger_present(HANDLE process, PBOOL present)
{
    if (NtCompareObjects(process, GetCurrentProcess()) == 0) {
        *present = FALSE;
        trace_log("CheckRemoteDebuggerPresent 反调试改写");
        return TRUE;
    }
    __typeof__(&CheckRemoteDebuggerPresent) original =
        (__typeof__(&CheckRemoteDebuggerPresent))kernel32_exports[PROCESS_CHECK_REMOTE_DEBUGGER_PRESENT].function->target;
    return original(process, present);
}

/* kernel32: Keep the original BOOL and process mask, and apply the profile to the self system mask. */
static BOOL WINAPI hook_kernel32_get_process_affinity_mask(HANDLE process, PDWORD_PTR process_mask,
                                                           PDWORD_PTR system_mask)
{
    __typeof__(&GetProcessAffinityMask) original =
        (__typeof__(&GetProcessAffinityMask))kernel32_exports[PROCESS_GET_AFFINITY_MASK].function->target;
    BOOL result = original(process, process_mask, system_mask);
    if (NtCompareObjects(process, GetCurrentProcess()) == 0) {
        *system_mask = (DWORD_PTR)hardware_processor_mask();
        trace_log("GetProcessAffinityMask 系统掩码画像");
    }
    return result;
}

/* kernelbase: Report the configured debugger state for the current process. */
static BOOL WINAPI hook_kernelbase_is_debugger_present(void)
{
    trace_log("IsDebuggerPresent 反调试改写");
    return FALSE;
}

/* kernelbase: Apply the configured debugger state to self queries and delegate other handles. */
static BOOL WINAPI hook_kernelbase_check_remote_debugger_present(HANDLE process, PBOOL present)
{
    if (NtCompareObjects(process, GetCurrentProcess()) == 0) {
        *present = FALSE;
        trace_log("CheckRemoteDebuggerPresent 反调试改写");
        return TRUE;
    }
    __typeof__(&CheckRemoteDebuggerPresent) original =
        (__typeof__(&CheckRemoteDebuggerPresent))kernelbase_exports[PROCESS_CHECK_REMOTE_DEBUGGER_PRESENT].function->target;
    return original(process, present);
}

/* kernelbase: Keep the original BOOL and process mask, and apply the profile to the self system mask. */
static BOOL WINAPI hook_kernelbase_get_process_affinity_mask(HANDLE process, PDWORD_PTR process_mask,
                                                             PDWORD_PTR system_mask)
{
    __typeof__(&GetProcessAffinityMask) original =
        (__typeof__(&GetProcessAffinityMask))kernelbase_exports[PROCESS_GET_AFFINITY_MASK].function->target;
    BOOL result = original(process, process_mask, system_mask);
    if (NtCompareObjects(process, GetCurrentProcess()) == 0) {
        *system_mask = (DWORD_PTR)hardware_processor_mask();
        trace_log("GetProcessAffinityMask 系统掩码画像");
    }
    return result;
}
