/* SystemFunction033：Windows保留原函数；Wine复用真实SystemFunction032。 */
#include "crypto.h"
#include "backend/dispatch/call.h"

typedef NTSTATUS (WINAPI *system_function_t)(crypto_ustring_t *, const crypto_ustring_t *);

/* 模块借自Windows，不增加引用。解析仅本次消费，不缓存或转移所有权。 */
static system_function_t wine_system_function032(const api_binding_t *b)
{
    common_errors_t saved = common_errors_save();
    gaddr_t target = atomic_load_explicit(&b->target, memory_order_acquire);
    HMODULE module = NULL;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                           GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           (LPCWSTR)(uintptr_t)target, &module)) {
        DWORD error = GetLastError();
        common_errors_restore(saved);
        common_failure_fatal(&(common_failure_t){.operation = "GetModuleHandleExW", .status = error});
    }
    FARPROC function = GetProcAddress(module, "SystemFunction032");
    if (!function) {
        DWORD error = GetLastError();
        common_errors_restore(saved);
        common_failure_fatal(&(common_failure_t){.operation = "GetProcAddress", .status = error,
                                                .reason = "SystemFunction032"});
    }
    common_errors_restore(saved);
    return (system_function_t)function;
}

NTSTATUS crypto_system_function033(const api_binding_t *b, crypto_ustring_t *data,
                                  const crypto_ustring_t *key)
{
    if (!g_platform_wine)
        return API_ORIGINAL(b, system_function_t)(data, key);
    system_function_t function = wine_system_function032(b);
    NTSTATUS status = function(data, key);
    char result_text[] = "0x00000000";
    for (unsigned i = 0; i < 8; ++i)
        result_text[9 - i] = "0123456789abcdef"[((uint32_t)status >> (i * 4)) & 0xf];
    call_log_result("%s 复用 SystemFunction032：返回=%s", api_binding_name(b), result_text);
    return status;
}
