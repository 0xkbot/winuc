#ifndef WINUC_SYSTEM_API_H
#define WINUC_SYSTEM_API_H

#include <windows.h>
#include <winternl.h>
#include <evntprov.h>

typedef struct prefix_table {
    SHORT node_type_code;
    SHORT name_length;
    struct prefix_table_entry *next_prefix_tree;
} prefix_table_t;

#if defined(_INC__MINGW_H)
/**
 * @brief 查询 Windows CPU Set 记录。
 * @details 参数依次为记录缓冲区、缓冲区字节容量、返回长度地址、目标进程句柄和保留标志。
 * @return Windows CPU Set 查询的 BOOL 结果。
 */
WINBASEAPI BOOL WINAPI GetSystemCpuSetInformation(PSYSTEM_CPU_SET_INFORMATION, ULONG, PULONG, HANDLE, ULONG);
#endif
/**
 * @brief 调用扩展 NT 系统信息查询。
 * @details 参数依次为信息类别、类别相关的输入缓冲区、输入长度、输出缓冲区、输出容量及可选的返回长度地址。长度与容量以字节计。
 * @return 真实 NT 查询状态。
 */
NTSYSAPI NTSTATUS NTAPI NtQuerySystemInformationEx(SYSTEM_INFORMATION_CLASS, PVOID, ULONG, PVOID, ULONG, PULONG);
/**
 * @brief 调用 ntdll 前缀表初始化。
 * @param table 待初始化的前缀表头。
 */
NTSYSAPI VOID NTAPI PfxInitialize(prefix_table_t *table);
/**
 * @brief 向 ntdll 注册 ETW 提供者。
 * @param provider 提供者 GUID。
 * @param callback 可选的提供者启用回调。
 * @param context 回调使用的调用者数据。
 * @param handle 接收注册句柄。
 * @return 实际 ETW 注册的 Win32 结果码。
 */
NTSYSAPI ULONG NTAPI EtwEventRegister(LPCGUID provider, PENABLECALLBACK callback,
    PVOID context, PREGHANDLE handle);
/**
 * @brief 从 ntdll 注销 ETW 提供者。
 * @param handle 已注册提供者的句柄。
 * @return 实际 ETW 注销的 Win32 结果码。
 */
NTSYSAPI ULONG NTAPI EtwEventUnregister(REGHANDLE handle);

#endif
