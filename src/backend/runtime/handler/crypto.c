#include <string.h>
#include "backend/common/common.h"
#include "backend/common/trace.h"
#include "backend/runtime/api/registration.h"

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
    [CRYPTO_SYSTEM_FUNCTION033] = API_EXPORT_NO_SIGNATURE(SystemFunction033, hook_advapi32_system_function033),
};
static api_export_define_t cryptsp_exports[CRYPTO_EXPORT_COUNT] = {
    [CRYPTO_SYSTEM_FUNCTION033] = API_EXPORT_NO_SIGNATURE(SystemFunction033, hook_cryptsp_system_function033),
};
API_EXPORT_MODULE(L"advapi32.dll", advapi32_exports);
API_EXPORT_MODULE(L"cryptsp.dll", cryptsp_exports);

/**
 * @brief 从普通函数绑定所属的 Wine 模块定位现有 SystemFunction032 入口。
 * @param function 当前调用已绑定的 SystemFunction033 导出项。
 * @return 借用的同原型函数地址，只在本次真实调用中使用。
 */
static system_function_t wine_system_function032(const api_export_t *function)
{
    HMODULE module = NULL;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                                GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            (LPCWSTR)function->target, &module))
        trace_failure_fatal("runtime_failure operation=GetModuleHandleExW(SystemFunction032) error=%u",
                             (unsigned)GetLastError());
    FARPROC entry = GetProcAddress(module, "SystemFunction032");
    if (!entry)
        trace_failure_fatal("runtime_failure operation=GetProcAddress(SystemFunction032) error=%u",
                             (unsigned)GetLastError());
    return (system_function_t)(uintptr_t)entry;
}

/**
 * @brief advapi32 入口，按运行平台调用对应的现有系统入口。
 * @param[in,out] data 原接口就地读写的数据缓冲描述。
 * @param key 原接口读取的密钥缓冲描述。
 * @return 系统入口返回的 NTSTATUS。
 */
static NTSTATUS WINAPI hook_advapi32_system_function033(crypto_ustring_t *data, const crypto_ustring_t *key)
{
    const api_export_t *function = advapi32_exports[CRYPTO_SYSTEM_FUNCTION033].function;
    if (!common_platform_wine)
        return ((system_function_t)function->target)(data, key);
    NTSTATUS result = wine_system_function032(function)(data, key);
    trace_log("SystemFunction033 复用 SystemFunction032");
    return result;
}

/**
 * @brief cryptsp 入口，按运行平台调用对应的现有系统入口。
 * @param[in,out] data 原接口就地读写的数据缓冲描述。
 * @param key 原接口读取的密钥缓冲描述。
 * @return 系统入口返回的 NTSTATUS。
 */
static NTSTATUS WINAPI hook_cryptsp_system_function033(crypto_ustring_t *data, const crypto_ustring_t *key)
{
    const api_export_t *function = cryptsp_exports[CRYPTO_SYSTEM_FUNCTION033].function;
    if (!common_platform_wine)
        return ((system_function_t)function->target)(data, key);
    NTSTATUS result = wine_system_function032(function)(data, key);
    trace_log("SystemFunction033 复用 SystemFunction032");
    return result;
}
