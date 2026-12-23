#include "qemu/osdep.h"
#include "uc_priv.h"
#include "../runtime.h"
#include "backend/runtime/handler/hardware/hardware.h"
#include "sigdb_exports.h"
#include <wchar.h>
#include <limits.h>
NTSYSAPI NTSTATUS NTAPI NtQueryKey(HANDLE, ULONG, PVOID, ULONG, PULONG);
NTSYSAPI NTSTATUS NTAPI NtQueryValueKey(HANDLE, PUNICODE_STRING, ULONG, PVOID, ULONG, PULONG);

static wchar_t *key_path(HKEY key, const wchar_t *subkey)
{
    wchar_t *path = NULL;
    if (key == HKEY_LOCAL_MACHINE) {
        const wchar_t *root = L"\\REGISTRY\\MACHINE";
        size_t count = wcslen(root) + 1 + (subkey ? wcslen(subkey) + 1 : 0);
        path = common_alloc(count * sizeof(wchar_t)); wcscpy(path, root);
    } else {
        if ((uintptr_t)key >= (uintptr_t)HKEY_CLASSES_ROOT && (uintptr_t)key <= (uintptr_t)HKEY_DYN_DATA) return NULL;
        ULONG needed = 0;
        NTSTATUS result = NtQueryKey(key, 3, NULL, 0, &needed);
        if (result != (NTSTATUS)0xc0000023 && result != (NTSTATUS)0x80000005) return NULL;
        BYTE *buffer = common_alloc(needed);
        result = NtQueryKey(key, 3, buffer, needed, &needed);
        if (result < 0) { common_free(buffer); return NULL; }
        ULONG bytes = *(ULONG *)buffer;
        size_t count = bytes / sizeof(wchar_t) + 1 + (subkey ? wcslen(subkey) + 1 : 0);
        path = common_alloc(count * sizeof(wchar_t));
        memcpy(path, buffer + sizeof(ULONG), bytes); path[bytes / sizeof(wchar_t)] = 0;
        common_free(buffer);
    }
    if (subkey && *subkey) { wcscat(path, L"\\"); wcscat(path, subkey); }
    return path;
}
static const hardware_registry_directory_t *registry_directory(HKEY key, const wchar_t *subkey)
{
    wchar_t *path = key_path(key, subkey);
    if (!path) return NULL;
    const hardware_registry_directory_t *directory = hardware_registry_find(path);
    common_free(path); return directory;
}
static const hardware_registry_directory_t *nt_directory(HANDLE key) { return registry_directory(key, NULL); }
#if !defined(WINUC_WOW64_NATIVE)
static const hardware_registry_directory_t *get_value_directory(HKEY key, LPCWSTR subkey, DWORD flags)
{
    DWORD view = flags & (RRF_SUBKEY_WOW6464KEY | RRF_SUBKEY_WOW6432KEY);
    if (!view) return registry_directory(key, subkey);
    HKEY opened = NULL;
    REGSAM access = KEY_QUERY_VALUE | (view == RRF_SUBKEY_WOW6464KEY ? KEY_WOW64_64KEY : KEY_WOW64_32KEY);
    if (RegOpenKeyExW(key, subkey, 0, access, &opened) != ERROR_SUCCESS) return NULL;
    const hardware_registry_directory_t *directory = registry_directory(opened, NULL);
    LSTATUS closed = RegCloseKey(opened);
    if (closed) common_failure_fatal("RegCloseKey status=0x%lx", closed);
    return directory;
}

static LSTATUS registry_output(hardware_value_t *value, LPDWORD type, PVOID output, LPDWORD length, LSTATUS result)
{
    DWORD capacity = length ? *length : 0;
    if (type) *type = value->type;
    if (length) *length = value->length;
    if (output) {
        if (capacity < value->length) return ERROR_MORE_DATA;
        memcpy(output, value->bytes, value->length);
    }
    trace_log("注册表画像生成：type=%lu，bytes=%lu", value->type, value->length);
    return result;
}

static bool get_value_uses_original(DWORD flags, PVOID output, LPDWORD length)
{
    return (flags & ~(RRF_RT_ANY | RRF_NOEXPAND | RRF_ZEROONFAILURE | RRF_SUBKEY_WOW6464KEY | RRF_SUBKEY_WOW6432KEY)) ||
        ((flags & RRF_SUBKEY_WOW6464KEY) && (flags & RRF_SUBKEY_WOW6432KEY)) || (output && !length);
}

static LSTATUS get_value_type(DWORD flags, const hardware_value_t *value)
{
    DWORD mask = flags & RRF_RT_ANY;
    if (!mask || mask == RRF_RT_ANY) return ERROR_SUCCESS;
    if (value->type == REG_BINARY && ((mask == RRF_RT_DWORD && value->length != sizeof(DWORD)) ||
        (mask == RRF_RT_QWORD && value->length != sizeof(ULONGLONG)))) return ERROR_DATATYPE_MISMATCH;
    DWORD bit = value->type <= REG_DWORD ? 1u << value->type : value->type == REG_MULTI_SZ ? RRF_RT_REG_MULTI_SZ : value->type == REG_QWORD ? RRF_RT_REG_QWORD : 0;
    return mask & bit ? ERROR_SUCCESS : ERROR_UNSUPPORTED_TYPE;
}

static LSTATUS get_value_output(const hardware_value_t *value, bool matched, DWORD flags, LPDWORD type, PVOID output, LPDWORD length)
{
    DWORD capacity = length ? *length : 0;
    LSTATUS result = matched ? get_value_type(flags, value) : ERROR_FILE_NOT_FOUND;
    if (matched) {
        if (type) *type = value->type;
        if (length) *length = value->length;
        if (!result && output) {
            if (capacity < value->length) result = ERROR_MORE_DATA;
            else memcpy(output, value->bytes, value->length);
        }
        trace_log("RegGetValue 画像生成：type=%lu，bytes=%lu", value->type, value->length);
    }
    if (result && output && (flags & RRF_ZEROONFAILURE)) memset(output, 0, capacity);
    return result;
}

static api_export_define_t advapi32_exports[6];

static api_export_define_t kernelbase_exports[6];

static api_export_define_t ntdll_exports[1];

static LSTATUS WINAPI hook_advapi32_reg_query_value_ex_w(HKEY key, LPCWSTR name, LPDWORD reserved, LPDWORD type, LPBYTE output, LPDWORD length)
{
    const hardware_registry_directory_t *directory = registry_directory(key, NULL);
    if (!directory) return ((__typeof__(&RegQueryValueExW))(uintptr_t)advapi32_exports[0].function->target)(key, name, reserved, type, output, length);
    const wchar_t *wide_name = name ? name : L"";
    hardware_value_t value = {0};
    bool matched = hardware_registry_value(directory, wide_name, &value);
    if (!matched) return ERROR_FILE_NOT_FOUND;
    return registry_output(&value, type, output, length, ERROR_SUCCESS);
}

static LSTATUS WINAPI hook_advapi32_reg_get_value_w(HKEY key, LPCWSTR subkey, LPCWSTR name, DWORD flags, LPDWORD type, PVOID output, LPDWORD length)
{
    if (get_value_uses_original(flags, output, length)) return ((__typeof__(&RegGetValueW))(uintptr_t)advapi32_exports[1].function->target)(key, subkey, name, flags, type, output, length);
    const wchar_t *wide_subkey = subkey;
    const hardware_registry_directory_t *directory = get_value_directory(key, wide_subkey, flags);
    if (!directory) return ((__typeof__(&RegGetValueW))(uintptr_t)advapi32_exports[1].function->target)(key, subkey, name, flags, type, output, length);
    const wchar_t *wide_name = name ? name : L"";
    hardware_value_t value = {0};
    bool matched = hardware_registry_value(directory, wide_name, &value);
    return get_value_output(&value, matched, flags, type, output, length);
}

static LSTATUS WINAPI hook_advapi32_reg_enum_value_w(HKEY key, DWORD index, LPWSTR name, LPDWORD name_length, LPDWORD reserved, LPDWORD type, LPBYTE output, LPDWORD length)
{
    const hardware_registry_directory_t *directory = registry_directory(key, NULL);
    if (!directory) return ((__typeof__(&RegEnumValueW))(uintptr_t)advapi32_exports[2].function->target)(key, index, name, name_length, reserved, type, output, length);
    if (index >= hardware_registry_count(directory)) return ERROR_NO_MORE_ITEMS;
    const wchar_t *wide_name = NULL; hardware_value_t value = {0};
    hardware_registry_at(directory, index, &wide_name, &value);
    DWORD chars = (DWORD)wcslen(wide_name);
    DWORD capacity = *name_length;
    if (capacity > chars) memcpy(name, wide_name, (chars + 1) * sizeof(wchar_t));
    *name_length = chars;
    LSTATUS result = registry_output(&value, type, output, length, ERROR_SUCCESS);
    return capacity <= chars ? ERROR_MORE_DATA : result;
}

static LSTATUS WINAPI hook_advapi32_reg_query_value_ex_a(HKEY key, LPCSTR name, LPDWORD reserved, LPDWORD type, LPBYTE output, LPDWORD length)
{
    const hardware_registry_directory_t *directory = registry_directory(key, NULL);
    if (!directory) return ((__typeof__(&RegQueryValueExA))(uintptr_t)advapi32_exports[3].function->target)(key, name, reserved, type, output, length);
    int count = name ? MultiByteToWideChar(CP_ACP, 0, name, -1, NULL, 0) : 1;
    wchar_t *wide_name = common_alloc((uint64_t)count * sizeof(wchar_t));
    if (name) MultiByteToWideChar(CP_ACP, 0, name, -1, wide_name, count);
    hardware_value_t value = {0};
    bool matched = hardware_registry_value(directory, wide_name, &value);
    common_free(wide_name);
    if (!matched) return ERROR_FILE_NOT_FOUND;
    hardware_value_ansi(&value);
    return registry_output(&value, type, output, length, ERROR_SUCCESS);
}

static LSTATUS WINAPI hook_advapi32_reg_get_value_a(HKEY key, LPCSTR subkey, LPCSTR name, DWORD flags, LPDWORD type, PVOID output, LPDWORD length)
{
    if (get_value_uses_original(flags, output, length)) return ((__typeof__(&RegGetValueA))(uintptr_t)advapi32_exports[4].function->target)(key, subkey, name, flags, type, output, length);
    int sub_count = subkey ? MultiByteToWideChar(CP_ACP, 0, subkey, -1, NULL, 0) : 1;
    wchar_t *wide_subkey = common_alloc((uint64_t)sub_count * sizeof(wchar_t));
    if (subkey) MultiByteToWideChar(CP_ACP, 0, subkey, -1, wide_subkey, sub_count);
    const hardware_registry_directory_t *directory = get_value_directory(key, wide_subkey, flags);
    common_free(wide_subkey);
    if (!directory) return ((__typeof__(&RegGetValueA))(uintptr_t)advapi32_exports[4].function->target)(key, subkey, name, flags, type, output, length);
    int count = name ? MultiByteToWideChar(CP_ACP, 0, name, -1, NULL, 0) : 1;
    wchar_t *wide_name = common_alloc((uint64_t)count * sizeof(wchar_t));
    if (name) MultiByteToWideChar(CP_ACP, 0, name, -1, wide_name, count);
    hardware_value_t value = {0};
    bool matched = hardware_registry_value(directory, wide_name, &value);
    common_free(wide_name);
    if (matched) hardware_value_ansi(&value);
    return get_value_output(&value, matched, flags, type, output, length);
}

static LSTATUS WINAPI hook_advapi32_reg_enum_value_a(HKEY key, DWORD index, LPSTR name, LPDWORD name_length, LPDWORD reserved, LPDWORD type, LPBYTE output, LPDWORD length)
{
    const hardware_registry_directory_t *directory = registry_directory(key, NULL);
    if (!directory) return ((__typeof__(&RegEnumValueA))(uintptr_t)advapi32_exports[5].function->target)(key, index, name, name_length, reserved, type, output, length);
    if (index >= hardware_registry_count(directory)) return ERROR_NO_MORE_ITEMS;
    const wchar_t *wide_name = NULL; hardware_value_t value = {0};
    hardware_registry_at(directory, index, &wide_name, &value);
    hardware_value_ansi(&value);
    int bytes = WideCharToMultiByte(CP_ACP, 0, wide_name, -1, NULL, 0, NULL, NULL);
    DWORD chars = (DWORD)bytes - 1;
    DWORD capacity = *name_length;
    if (capacity > chars) WideCharToMultiByte(CP_ACP, 0, wide_name, -1, name, bytes, NULL, NULL);
    *name_length = chars;
    LSTATUS result = registry_output(&value, type, output, length, ERROR_SUCCESS);
    return capacity <= chars ? ERROR_MORE_DATA : result;
}

static LSTATUS WINAPI hook_kernelbase_reg_query_value_ex_w(HKEY key, LPCWSTR name, LPDWORD reserved, LPDWORD type, LPBYTE output, LPDWORD length)
{
    const hardware_registry_directory_t *directory = registry_directory(key, NULL);
    if (!directory) return ((__typeof__(&RegQueryValueExW))(uintptr_t)kernelbase_exports[0].function->target)(key, name, reserved, type, output, length);
    const wchar_t *wide_name = name ? name : L"";
    hardware_value_t value = {0};
    bool matched = hardware_registry_value(directory, wide_name, &value);
    if (!matched) return ERROR_FILE_NOT_FOUND;
    return registry_output(&value, type, output, length, ERROR_SUCCESS);
}

static LSTATUS WINAPI hook_kernelbase_reg_get_value_w(HKEY key, LPCWSTR subkey, LPCWSTR name, DWORD flags, LPDWORD type, PVOID output, LPDWORD length)
{
    if (get_value_uses_original(flags, output, length)) return ((__typeof__(&RegGetValueW))(uintptr_t)kernelbase_exports[1].function->target)(key, subkey, name, flags, type, output, length);
    const wchar_t *wide_subkey = subkey;
    const hardware_registry_directory_t *directory = get_value_directory(key, wide_subkey, flags);
    if (!directory) return ((__typeof__(&RegGetValueW))(uintptr_t)kernelbase_exports[1].function->target)(key, subkey, name, flags, type, output, length);
    const wchar_t *wide_name = name ? name : L"";
    hardware_value_t value = {0};
    bool matched = hardware_registry_value(directory, wide_name, &value);
    return get_value_output(&value, matched, flags, type, output, length);
}

static LSTATUS WINAPI hook_kernelbase_reg_enum_value_w(HKEY key, DWORD index, LPWSTR name, LPDWORD name_length, LPDWORD reserved, LPDWORD type, LPBYTE output, LPDWORD length)
{
    const hardware_registry_directory_t *directory = registry_directory(key, NULL);
    if (!directory) return ((__typeof__(&RegEnumValueW))(uintptr_t)kernelbase_exports[2].function->target)(key, index, name, name_length, reserved, type, output, length);
    if (index >= hardware_registry_count(directory)) return ERROR_NO_MORE_ITEMS;
    const wchar_t *wide_name = NULL; hardware_value_t value = {0};
    hardware_registry_at(directory, index, &wide_name, &value);
    DWORD chars = (DWORD)wcslen(wide_name);
    DWORD capacity = *name_length;
    if (capacity > chars) memcpy(name, wide_name, (chars + 1) * sizeof(wchar_t));
    *name_length = chars;
    LSTATUS result = registry_output(&value, type, output, length, ERROR_SUCCESS);
    return capacity <= chars ? ERROR_MORE_DATA : result;
}

static LSTATUS WINAPI hook_kernelbase_reg_query_value_ex_a(HKEY key, LPCSTR name, LPDWORD reserved, LPDWORD type, LPBYTE output, LPDWORD length)
{
    const hardware_registry_directory_t *directory = registry_directory(key, NULL);
    if (!directory) return ((__typeof__(&RegQueryValueExA))(uintptr_t)kernelbase_exports[3].function->target)(key, name, reserved, type, output, length);
    int count = name ? MultiByteToWideChar(CP_ACP, 0, name, -1, NULL, 0) : 1;
    wchar_t *wide_name = common_alloc((uint64_t)count * sizeof(wchar_t));
    if (name) MultiByteToWideChar(CP_ACP, 0, name, -1, wide_name, count);
    hardware_value_t value = {0};
    bool matched = hardware_registry_value(directory, wide_name, &value);
    common_free(wide_name);
    if (!matched) return ERROR_FILE_NOT_FOUND;
    hardware_value_ansi(&value);
    return registry_output(&value, type, output, length, ERROR_SUCCESS);
}

static LSTATUS WINAPI hook_kernelbase_reg_get_value_a(HKEY key, LPCSTR subkey, LPCSTR name, DWORD flags, LPDWORD type, PVOID output, LPDWORD length)
{
    if (get_value_uses_original(flags, output, length)) return ((__typeof__(&RegGetValueA))(uintptr_t)kernelbase_exports[4].function->target)(key, subkey, name, flags, type, output, length);
    int sub_count = subkey ? MultiByteToWideChar(CP_ACP, 0, subkey, -1, NULL, 0) : 1;
    wchar_t *wide_subkey = common_alloc((uint64_t)sub_count * sizeof(wchar_t));
    if (subkey) MultiByteToWideChar(CP_ACP, 0, subkey, -1, wide_subkey, sub_count);
    const hardware_registry_directory_t *directory = get_value_directory(key, wide_subkey, flags);
    common_free(wide_subkey);
    if (!directory) return ((__typeof__(&RegGetValueA))(uintptr_t)kernelbase_exports[4].function->target)(key, subkey, name, flags, type, output, length);
    int count = name ? MultiByteToWideChar(CP_ACP, 0, name, -1, NULL, 0) : 1;
    wchar_t *wide_name = common_alloc((uint64_t)count * sizeof(wchar_t));
    if (name) MultiByteToWideChar(CP_ACP, 0, name, -1, wide_name, count);
    hardware_value_t value = {0};
    bool matched = hardware_registry_value(directory, wide_name, &value);
    common_free(wide_name);
    if (matched) hardware_value_ansi(&value);
    return get_value_output(&value, matched, flags, type, output, length);
}

static LSTATUS WINAPI hook_kernelbase_reg_enum_value_a(HKEY key, DWORD index, LPSTR name, LPDWORD name_length, LPDWORD reserved, LPDWORD type, LPBYTE output, LPDWORD length)
{
    const hardware_registry_directory_t *directory = registry_directory(key, NULL);
    if (!directory) return ((__typeof__(&RegEnumValueA))(uintptr_t)kernelbase_exports[5].function->target)(key, index, name, name_length, reserved, type, output, length);
    if (index >= hardware_registry_count(directory)) return ERROR_NO_MORE_ITEMS;
    const wchar_t *wide_name = NULL; hardware_value_t value = {0};
    hardware_registry_at(directory, index, &wide_name, &value);
    hardware_value_ansi(&value);
    int bytes = WideCharToMultiByte(CP_ACP, 0, wide_name, -1, NULL, 0, NULL, NULL);
    DWORD chars = (DWORD)bytes - 1;
    DWORD capacity = *name_length;
    if (capacity > chars) WideCharToMultiByte(CP_ACP, 0, wide_name, -1, name, bytes, NULL, NULL);
    *name_length = chars;
    LSTATUS result = registry_output(&value, type, output, length, ERROR_SUCCESS);
    return capacity <= chars ? ERROR_MORE_DATA : result;
}
#endif
HANDLER_LOCAL NTSTATUS WINAPI hook_ntdll_nt_query_value_key(HANDLE key, PUNICODE_STRING name, ULONG info_class, PVOID output, ULONG length, PULONG returned)
{
    if (info_class < 1 || info_class > 4) return ((__typeof__(&NtQueryValueKey))(uintptr_t)HANDLER_ORIGINAL(NtQueryValueKey, ntdll_exports[0]))(key, name, info_class, output, length, returned);
    const hardware_registry_directory_t *directory = nt_directory(key);
    if (!directory) return ((__typeof__(&NtQueryValueKey))(uintptr_t)HANDLER_ORIGINAL(NtQueryValueKey, ntdll_exports[0]))(key, name, info_class, output, length, returned);
    wchar_t *text = common_alloc((uint64_t)name->Length + sizeof(wchar_t));
    memcpy(text, name->Buffer, name->Length); text[name->Length / sizeof(wchar_t)] = 0;
    hardware_value_t value = {0}; bool matched = hardware_registry_value(directory, text, &value);
    common_free(text);
    if (!matched) return (NTSTATUS)0xc0000034;
    ULONG header[5] = {0}, base = 0, data_offset = 0;
    bool full = info_class == 1 || info_class == 3;
    if (full) {
        base = sizeof(header); data_offset = (base + name->Length + (info_class == 3 ? 7 : 3)) & ~(info_class == 3 ? 7u : 3u);
        header[1] = value.type; header[2] = data_offset; header[3] = value.length; header[4] = name->Length;
    } else if (info_class == 2) { base = data_offset = 12; header[1] = value.type; header[2] = value.length; }
    else { base = data_offset = 8; header[0] = value.type; header[1] = value.length; }
    ULONG required = data_offset + value.length;
    if (returned) *returned = required;
    if (length < base) return (NTSTATUS)0xc0000023;
    ULONG copied = length < required ? length : required;
    memset(output, 0, copied); memcpy(output, header, base);
    if (full && copied > base) memcpy((BYTE *)output + base, name->Buffer, copied - base < name->Length ? copied - base : name->Length);
    if (copied > data_offset) memcpy((BYTE *)output + data_offset, value.bytes, copied - data_offset);
    trace_log("NtQueryValueKey 画像生成：class=%lu，bytes=%lu", info_class, copied);
    return length < required ? (NTSTATUS)0x80000005 : 0;
}

HANDLER_INSTRUCTION_ENTRY(registry_nt_query_value_key_instruction,
    hook_ntdll_nt_query_value_key, (HANDLE key, PUNICODE_STRING name, ULONG info_class, PVOID output, ULONG length, PULONG returned), 6, 2)

#if !defined(WINUC_WOW64_NATIVE)
static api_export_define_t ntdll_syscalls[] = { API_SYSCALL(NtQueryValueKey, registry_nt_query_value_key_instruction) };

API_SYSCALL_MODULE(L"ntdll.dll", ntdll_syscalls);

static api_export_define_t advapi32_exports[6] = {
    API_EXPORT(RegQueryValueExW, hook_advapi32_reg_query_value_ex_w),
    API_EXPORT(RegGetValueW, hook_advapi32_reg_get_value_w),
    API_EXPORT(RegEnumValueW, hook_advapi32_reg_enum_value_w),
    API_EXPORT(RegQueryValueExA, hook_advapi32_reg_query_value_ex_a),
    API_EXPORT(RegGetValueA, hook_advapi32_reg_get_value_a),
    API_EXPORT(RegEnumValueA, hook_advapi32_reg_enum_value_a),
};

API_EXPORT_MODULE(L"advapi32.dll", advapi32_exports);

static api_export_define_t kernelbase_exports[6] = {
    API_EXPORT(RegQueryValueExW, hook_kernelbase_reg_query_value_ex_w),
    API_EXPORT(RegGetValueW, hook_kernelbase_reg_get_value_w),
    API_EXPORT(RegEnumValueW, hook_kernelbase_reg_enum_value_w),
    API_EXPORT(RegQueryValueExA, hook_kernelbase_reg_query_value_ex_a),
    API_EXPORT(RegGetValueA, hook_kernelbase_reg_get_value_a),
    API_EXPORT(RegEnumValueA, hook_kernelbase_reg_enum_value_a),
};

API_EXPORT_MODULE(L"kernelbase.dll", kernelbase_exports);

static api_export_define_t ntdll_exports[1] = {
    API_EXPORT(NtQueryValueKey, hook_ntdll_nt_query_value_key),
};

API_EXPORT_MODULE(L"ntdll.dll", ntdll_exports);
#endif
