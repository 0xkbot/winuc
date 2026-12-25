#pragma once

#include "registry.h"
#include "hardware/hardware.h"
#include <string.h>

#if defined(WINUC_WOW64_NATIVE)
#include "backend/runtime/wow64/native.h"
#include "backend/runtime/wow64/handler/policy.h"
#define registry_alloc wow64_x86_alloc
#define registry_free wow64_x86_free
#define registry_value wow64_x86_registry_value
#define registry_trace wow64_native_trace
#else
#define registry_alloc common_alloc
#define registry_free common_free
#define registry_value hardware_registry_value
#define registry_trace trace_log
#endif

static const hardware_registry_directory_t *registry_nt_directory(HANDLE key);

#define REGISTRY_NT_HANDLERS(X) \
    X(QUERY_VALUE_KEY, NtQueryValueKey, hook_ntdll_nt_query_value_key, \
      (HANDLE key, PUNICODE_STRING name, ULONG info_class, PVOID output, \
       ULONG length, PULONG returned), 6, 2)

API_NT_HANDLERS(REGISTRY_NT_HANDLERS);
#undef REGISTRY_NT_HANDLERS

/* Deliver the selected NT value layout, including partial output and required byte count. */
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
    registry_trace("NtQueryValueKey 画像生成：class=%lu，bytes=%lu", info_class, copied);
    return length < required ? (NTSTATUS)0x80000005u : 0;
}

/* Answer covered keys and information classes from the profile. The system handles other queries. */
static NTSTATUS NTAPI hook_ntdll_nt_query_value_key(HANDLE key, PUNICODE_STRING name,
    ULONG info_class, PVOID output, ULONG length, PULONG returned)
{
    __typeof__(&NtQueryValueKey) original = hook_ntdll_nt_query_value_key_original();
    const hardware_registry_directory_t *directory = info_class >= 1 && info_class <= 4
        ? registry_nt_directory(key) : NULL;
    if (!directory)
        return original(key, name, info_class, output, length, returned);

    USHORT name_bytes = name->Length;
    wchar_t *text = registry_alloc((uint64_t)name_bytes + sizeof(wchar_t));
    memcpy(text, name->Buffer, name_bytes);
    text[name_bytes / sizeof(wchar_t)] = 0;
    hardware_value_t value = {0};
    bool matched = registry_value(directory, text, &value);
    registry_free(text);
    if (!matched)
        return (NTSTATUS)0xc0000034u;

    return registry_write_nt_value(name, name_bytes, info_class, &value, output, length, returned);
}

#undef registry_alloc
#undef registry_free
#undef registry_value
#undef registry_trace
