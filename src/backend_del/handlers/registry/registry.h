/* registry：通用 API handler；本承载线程、样本环境、原调用帧，无项目锁、非 VEH。
 * b 借用本次绑定；原调用按准确原型，内部辅助操作属于本次 API 处理。 */
#ifndef UC_WIN_REGISTRY_H
#define UC_WIN_REGISTRY_H
#include "backend/dispatch/api.h"
LSTATUS registry_query_value_ex_w(const api_binding_t *b, HKEY key, LPCWSTR name, LPDWORD reserved, LPDWORD type,
                                      LPBYTE output, LPDWORD length);

LSTATUS registry_query_value_ex_a(const api_binding_t *b, HKEY key, LPCSTR name, LPDWORD reserved, LPDWORD type,
                                      LPBYTE output, LPDWORD length);

LSTATUS registry_get_value_w(const api_binding_t *b, HKEY key, LPCWSTR subkey, LPCWSTR name, DWORD flags,
                                 LPDWORD type, PVOID output, LPDWORD length);

LSTATUS registry_get_value_a(const api_binding_t *b, HKEY key, LPCSTR subkey, LPCSTR name, DWORD flags,
                                 LPDWORD type, PVOID output, LPDWORD length);

LSTATUS registry_enum_value_w(const api_binding_t *b, HKEY key, DWORD index, LPWSTR name, LPDWORD name_length,
                                  LPDWORD reserved, LPDWORD type, LPBYTE output, LPDWORD length);

LSTATUS registry_enum_value_a(const api_binding_t *b, HKEY key, DWORD index, LPSTR name, LPDWORD name_length,
                                  LPDWORD reserved, LPDWORD type, LPBYTE output, LPDWORD length);

NTSTATUS registry_nt_query_value_key(const api_binding_t *b, HANDLE key, PUNICODE_STRING name, ULONG info_class,
                                     PVOID output, ULONG length, PULONG returned) UC_ABI(registry_nt_query_value_key);

#if !defined(_WIN64)
void registry_register_native(void);
#endif

#endif
