#include "../api/api.h"
#include <string.h>

typedef struct crypto_ustring {
    DWORD length, maximum_length;
    BYTE *buffer;
} crypto_ustring_t;
typedef NTSTATUS(WINAPI *system_function_t)(crypto_ustring_t *, const crypto_ustring_t *);
static NTSTATUS WINAPI hook_advapi32_system_function033(crypto_ustring_t *, const crypto_ustring_t *);
static NTSTATUS WINAPI hook_cryptsp_system_function033(crypto_ustring_t *, const crypto_ustring_t *);
enum {
    CRYPTO_SYSTEM_FUNCTION033,
    CRYPTO_EXPORT_COUNT,
};
static api_export_define_t advapi32_exports[CRYPTO_EXPORT_COUNT] = {
    [CRYPTO_SYSTEM_FUNCTION033] = API_EXPORT_UNSIGNED(SystemFunction033, hook_advapi32_system_function033),
};
static api_export_define_t cryptsp_exports[CRYPTO_EXPORT_COUNT] = {
    [CRYPTO_SYSTEM_FUNCTION033] = API_EXPORT_UNSIGNED(SystemFunction033, hook_cryptsp_system_function033),
};
API_EXPORT_MODULE(L"advapi32.dll", advapi32_exports);
API_EXPORT_MODULE(L"cryptsp.dll", cryptsp_exports);

/* The module and entry are borrowed for this real call only. */
static system_function_t wine_system_function032(const api_export_t *function)
{
    HMODULE module = NULL;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                                GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            (LPCWSTR)function->target, &module))
        common_failure_fatal("runtime_failure operation=GetModuleHandleExW(SystemFunction032) error=%u",
                             (unsigned)GetLastError());
    FARPROC entry = GetProcAddress(module, "SystemFunction032");
    if (!entry)
        common_failure_fatal("runtime_failure operation=GetProcAddress(SystemFunction032) error=%u",
                             (unsigned)GetLastError());
    return (system_function_t)(uintptr_t)entry;
}

/* advapi32: Use this DLL's ordinary binding on Windows and the existing Wine platform adapter. */
static NTSTATUS WINAPI hook_advapi32_system_function033(crypto_ustring_t *data, const crypto_ustring_t *key)
{
    const api_export_t *function = advapi32_exports[CRYPTO_SYSTEM_FUNCTION033].function;
    if (!g_platform_wine)
        return ((system_function_t)function->target)(data, key);
    NTSTATUS result = wine_system_function032(function)(data, key);
    trace_log("SystemFunction033 复用 SystemFunction032");
    return result;
}

/* cryptsp: Use this DLL's ordinary binding on Windows and the existing Wine platform adapter. */
static NTSTATUS WINAPI hook_cryptsp_system_function033(crypto_ustring_t *data, const crypto_ustring_t *key)
{
    const api_export_t *function = cryptsp_exports[CRYPTO_SYSTEM_FUNCTION033].function;
    if (!g_platform_wine)
        return ((system_function_t)function->target)(data, key);
    NTSTATUS result = wine_system_function032(function)(data, key);
    trace_log("SystemFunction033 复用 SystemFunction032");
    return result;
}
