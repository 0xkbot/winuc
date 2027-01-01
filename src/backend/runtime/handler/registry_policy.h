#pragma once

#include "registry.h"
#include "hardware/hardware.h"
#include <string.h>
#include "backend/common/common.h"
#include "backend/common/trace.h"
#include "backend/runtime/api/registration.h"
#include "backend/runtime/wow64/common.h"

#if !defined(_WIN64)
#include "backend/runtime/thread.h"
#endif

#if defined(WINUC_WOW64_NATIVE)
#include "backend/runtime/wow64/handler/policy.h"
#define REGISTRY_ALLOC wow64_call_x86_alloc
#define REGISTRY_FREE wow64_call_x86_free
#define REGISTRY_VALUE wow64_call_x86_registry_value
#define REGISTRY_TRACE wow64_amd64_trace
static const hardware_registry_directory_t *registry_nt_directory(HANDLE key);
#define REGISTRY_DIRECTORY(key) registry_nt_directory(key)
#else
#define REGISTRY_ALLOC common_alloc
#define REGISTRY_FREE common_free
#define REGISTRY_VALUE hardware_registry_value
#define REGISTRY_TRACE trace_log
static const hardware_registry_directory_t *registry_directory(HKEY key, const wchar_t *subkey);
#define REGISTRY_DIRECTORY(key) registry_directory(key, NULL)
#endif


#define REGISTRY_NT_HANDLERS(X) \
    X(QUERY_VALUE_KEY, NtQueryValueKey, hook_ntdll_nt_query_value_key, \
      (HANDLE key, PUNICODE_STRING name, ULONG info_class, PVOID output, \
       ULONG length, PULONG returned), 6, 2)

API_NT_HANDLERS(REGISTRY_NT_HANDLERS);
#undef REGISTRY_NT_HANDLERS

/**
 * @brief 按请求的 NT 键值信息布局输出画像值，容量有限时保留接口规定的部分结果。
 * @param name 带 UTF-16 字节长度的查询值名。
 * @param name_bytes 值名的实际字节数。
 * @param info_class 选择 NT 键值信息输出布局。
 * @param value 提供类型、数据长度和字节的画像值。
 * @param[out] output 接收 NT 布局结果的缓冲区。
 * @param length 输出缓冲区的字节容量。
 * @param[out] returned 可选，接收结果所需字节数。
 * @return 成功、缓冲区过小或部分输出对应的 NTSTATUS。
 */
static NTSTATUS registry_write_nt_value(PUNICODE_STRING name, USHORT name_bytes, ULONG info_class,
    const hardware_value_t *value, PVOID output, ULONG length, PULONG returned)
{
    ULONG header[5] = {0};
    ULONG base = 0, data_offset = 0;
    bool full = info_class == 1 || info_class == 3;
    if (full) {
        ULONG padding = info_class == 3 ? 7 : 3;
        base = sizeof(header);
        data_offset = (base + name_bytes + padding) & ~padding;
        header[1] = value->type;
        header[2] = data_offset;
        header[3] = value->length;
        header[4] = name_bytes;
    } else if (info_class == 2) {
        base = data_offset = 12;
        header[1] = value->type;
        header[2] = value->length;
    } else {
        base = data_offset = 8;
        header[0] = value->type;
        header[1] = value->length;
    }

    ULONG required = data_offset + value->length;
    if (returned)
        *returned = required;
    if (length < base)
        return (NTSTATUS)0xc0000023u;
    ULONG copied = length < required ? length : required;
    memset(output, 0, copied);
    memcpy(output, header, base);
    if (full && copied > base)
        memcpy((BYTE *)output + base, name->Buffer, copied - base < name_bytes ? copied - base : name_bytes);
    if (copied > data_offset)
        memcpy((BYTE *)output + data_offset, value->bytes, copied - data_offset);
    REGISTRY_TRACE("NtQueryValueKey 画像生成：class=%lu，bytes=%lu", info_class, copied);
    return length < required ? (NTSTATUS)0x80000005u : 0;
}

/**
 * @brief 由画像处理覆盖的键和信息类，其余请求转交原 NtQueryValueKey。
 * @details `hook_ntdll_nt_query_value_key_instruction` 是直接系统调用入口，
 * 按实际指令 ABI 将下列实参交给本处理体，并把其返回状态交给系统调用续行。
 * `hook_ntdll_nt_query_value_key_original` 为零参数取址函数，
 * 返回本次调用借用的普通 NtQueryValueKey 入口。
 * @param key Windows NT 注册表键句柄。
 * @param name 带 UTF-16 字节长度的查询值名。
 * @param info_class 选择 NT 键值信息输出布局。
 * @param[out] output 接收 NT 布局结果的缓冲区。
 * @param length 输出缓冲区的字节容量。
 * @param[out] returned 可选，接收结果所需字节数。
 * @return 原 API 或画像查找和输出的 NTSTATUS。
 */
static NTSTATUS NTAPI hook_ntdll_nt_query_value_key(HANDLE key, PUNICODE_STRING name,
    ULONG info_class, PVOID output, ULONG length, PULONG returned)
{
    __typeof__(&NtQueryValueKey) original = hook_ntdll_nt_query_value_key_original();
    const hardware_registry_directory_t *directory = info_class >= 1 && info_class <= 4
        ? REGISTRY_DIRECTORY(key) : NULL;
    if (!directory)
        return original(key, name, info_class, output, length, returned);

    USHORT name_bytes = name->Length;
    wchar_t *text = REGISTRY_ALLOC((uint64_t)name_bytes + sizeof(wchar_t));
    memcpy(text, name->Buffer, name_bytes);
    text[name_bytes / sizeof(wchar_t)] = 0;
    hardware_value_t value = {0};
    bool matched = REGISTRY_VALUE(directory, text, &value);
    REGISTRY_FREE(text);
    if (!matched)
        return (NTSTATUS)0xc0000034u;

    return registry_write_nt_value(name, name_bytes, info_class, &value, output, length, returned);
}

#undef REGISTRY_ALLOC
#undef REGISTRY_FREE
#undef REGISTRY_VALUE
#undef REGISTRY_TRACE
#undef REGISTRY_DIRECTORY
