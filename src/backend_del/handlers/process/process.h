/* process：主模块身份与进程查询。契约见 docs/handlers/process/process.md#进程与反调试。
 * 调用方为 api.c 的同原型入口：本承载线程、样本环境与原调用帧，无项目锁，非 VEH。
 * 样本模块使用 loader 原路径；进程查询按固定反调试策略和真实对象事实处理。 */
#ifndef UC_WIN_PROCESS_H
#define UC_WIN_PROCESS_H

#include "backend/dispatch/api.h"

DWORD process_get_module_file_name_w(const api_binding_t *b, HMODULE module, LPWSTR name, DWORD size);
DWORD process_get_module_file_name_a(const api_binding_t *b, HMODULE module, LPSTR name, DWORD size);
DWORD process_get_module_file_name_ex_w(const api_binding_t *b, HANDLE process, HMODULE module, LPWSTR name, DWORD size);
DWORD process_get_module_file_name_ex_a(const api_binding_t *b, HANDLE process, HMODULE module, LPSTR name, DWORD size);

void process_init(void) UC_ABI(process_init);
BOOL process_is_debugger_present(const api_binding_t *b);
BOOL process_check_remote_debugger_present(const api_binding_t *b, HANDLE process, PBOOL present);
NTSTATUS process_nt_query_information_process(const api_binding_t *b, HANDLE process, PROCESSINFOCLASS info_class,
                                               PVOID info, ULONG length, PULONG returned) UC_ABI(process_nt_query_information_process);
BOOL process_get_process_affinity_mask(const api_binding_t *b, HANDLE process, PDWORD_PTR process_mask,
                                        PDWORD_PTR system_mask);
#if !defined(_WIN64)
void process_register_native(void);
#endif

#endif
