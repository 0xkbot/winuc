#include "qemu/osdep.h"
#include "uc_priv.h"
#include "../runtime.h"
#include "sigdb_exports.h"
#include "registry_policy.h"
#include <wchar.h>
#include <limits.h>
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

/* Resolve the key path and borrow the corresponding fixed directory. */
static const hardware_registry_directory_t *registry_directory(HKEY key, const wchar_t *subkey)
{
    wchar_t *path = key_path(key, subkey);
    if (!path) return NULL;
    const hardware_registry_directory_t *directory = hardware_registry_find(path);
    common_free(path); return directory;
}

/* Resolve the actual NT key to the directory used by the profile query. */
static const hardware_registry_directory_t *registry_nt_directory(HANDLE key) { return registry_directory(key, NULL); }

/* Open the requested registry view when explicit view flags select one. */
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

/* Deliver a fixed value through the shared Win32 size and data outputs. */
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

/* Keep requests outside the fixed RegGetValue policy on the original API. */
static bool get_value_uses_original(DWORD flags, PVOID output, LPDWORD length)
{
    DWORD types = flags & RRF_RT_ANY;
    return (flags & ~(RRF_RT_ANY | RRF_NOEXPAND | RRF_ZEROONFAILURE | RRF_SUBKEY_WOW6464KEY | RRF_SUBKEY_WOW6432KEY))
        || ((types & RRF_RT_REG_EXPAND_SZ) && types != RRF_RT_ANY && !(flags & RRF_NOEXPAND))
        || ((flags & RRF_SUBKEY_WOW6464KEY) && (flags & RRF_SUBKEY_WOW6432KEY))
        || (output && !length);
}

/* Apply the requested RegGetValue type mask to the chosen fixed value. */
static LSTATUS get_value_type(DWORD flags, const hardware_value_t *value)
{
    DWORD mask = flags & RRF_RT_ANY;
    if (!mask || mask == RRF_RT_ANY) return ERROR_SUCCESS;
    if (value->type == REG_BINARY && ((mask == RRF_RT_DWORD && value->length != sizeof(DWORD)) ||
        (mask == RRF_RT_QWORD && value->length != sizeof(ULONGLONG)))) return ERROR_DATATYPE_MISMATCH;
    DWORD bit = value->type <= REG_DWORD ? 1u << value->type : value->type == REG_MULTI_SZ ? RRF_RT_REG_MULTI_SZ : value->type == REG_QWORD ? RRF_RT_REG_QWORD : 0;
    return mask & bit ? ERROR_SUCCESS : ERROR_UNSUPPORTED_TYPE;
}

/* Apply RegGetValue type restrictions, buffer sizing, and requested failure clearing. */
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

enum {
    REGISTRY_QUERY_VALUE_EX_W,
    REGISTRY_GET_VALUE_W,
    REGISTRY_ENUM_VALUE_W,
    REGISTRY_QUERY_VALUE_EX_A,
    REGISTRY_GET_VALUE_A,
    REGISTRY_ENUM_VALUE_A,
    REGISTRY_EXPORT_COUNT,
};

static api_export_define_t advapi32_exports[REGISTRY_EXPORT_COUNT];
static api_export_define_t kernelbase_exports[REGISTRY_EXPORT_COUNT];

/* Resolve an ANSI value name in the selected directory and convert its result for the caller. */
static bool registry_find_ansi_value(const hardware_registry_directory_t *directory,
    LPCSTR name, hardware_value_t *value)
{
    int count = name ? MultiByteToWideChar(CP_ACP, 0, name, -1, NULL, 0) : 1;
    wchar_t *wide_name = common_alloc((uint64_t)count * sizeof(wchar_t));
    if (name) MultiByteToWideChar(CP_ACP, 0, name, -1, wide_name, count);
    bool matched = hardware_registry_value(directory, wide_name, value);
    common_free(wide_name);
    if (matched) hardware_value_ansi(value);
    return matched;
}

/* Resolve the selected key and finish a fixed named UTF-16 query. */
static LSTATUS registry_query_value_ex_w(__typeof__(&RegQueryValueExW) original, HKEY key, LPCWSTR name, LPDWORD reserved, LPDWORD type, LPBYTE output, LPDWORD length)
{
    const hardware_registry_directory_t *directory = registry_directory(key, NULL);
    if (!directory) return original(key, name, reserved, type, output, length);
    const wchar_t *wide_name = name ? name : L"";
    hardware_value_t value = {0};
    bool matched = hardware_registry_value(directory, wide_name, &value);
    if (!matched) return ERROR_FILE_NOT_FOUND;
    return registry_output(&value, type, output, length, ERROR_SUCCESS);
}

/* Select the actual key view before applying RegGetValue rules. */
static LSTATUS registry_get_value_w(__typeof__(&RegGetValueW) original, HKEY key, LPCWSTR subkey, LPCWSTR name, DWORD flags, LPDWORD type, PVOID output, LPDWORD length)
{
    if (get_value_uses_original(flags, output, length)) return original(key, subkey, name, flags, type, output, length);
    const wchar_t *wide_subkey = subkey;
    const hardware_registry_directory_t *directory = get_value_directory(key, wide_subkey, flags);
    if (!directory) return original(key, subkey, name, flags, type, output, length);
    const wchar_t *wide_name = name ? name : L"";
    hardware_value_t value = {0};
    bool matched = hardware_registry_value(directory, wide_name, &value);
    return get_value_output(&value, matched, flags, type, output, length);
}

/* Deliver the directory slot and apply both UTF-16 name and data capacities. */
static LSTATUS registry_enum_value_w(__typeof__(&RegEnumValueW) original, HKEY key, DWORD index, LPWSTR name, LPDWORD name_length, LPDWORD reserved, LPDWORD type, LPBYTE output, LPDWORD length)
{
    const hardware_registry_directory_t *directory = registry_directory(key, NULL);
    if (!directory) return original(key, index, name, name_length, reserved, type, output, length);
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

/* Resolve the selected key before the ANSI lookup and output. */
static LSTATUS registry_query_value_ex_a(__typeof__(&RegQueryValueExA) original, HKEY key, LPCSTR name, LPDWORD reserved, LPDWORD type, LPBYTE output, LPDWORD length)
{
    const hardware_registry_directory_t *directory = registry_directory(key, NULL);
    if (!directory) return original(key, name, reserved, type, output, length);
    hardware_value_t value = {0};
    if (!registry_find_ansi_value(directory, name, &value)) return ERROR_FILE_NOT_FOUND;
    return registry_output(&value, type, output, length, ERROR_SUCCESS);
}

/* Resolve the ACP subkey view before applying ANSI value and RegGetValue rules. */
static LSTATUS registry_get_value_a(__typeof__(&RegGetValueA) original, HKEY key, LPCSTR subkey, LPCSTR name, DWORD flags, LPDWORD type, PVOID output, LPDWORD length)
{
    if (get_value_uses_original(flags, output, length)) return original(key, subkey, name, flags, type, output, length);
    int sub_count = subkey ? MultiByteToWideChar(CP_ACP, 0, subkey, -1, NULL, 0) : 1;
    wchar_t *wide_subkey = common_alloc((uint64_t)sub_count * sizeof(wchar_t));
    if (subkey) MultiByteToWideChar(CP_ACP, 0, subkey, -1, wide_subkey, sub_count);
    const hardware_registry_directory_t *directory = get_value_directory(key, wide_subkey, flags);
    common_free(wide_subkey);
    if (!directory) return original(key, subkey, name, flags, type, output, length);
    hardware_value_t value = {0};
    bool matched = registry_find_ansi_value(directory, name, &value);
    return get_value_output(&value, matched, flags, type, output, length);
}

/* Deliver the directory slot and apply both ANSI name and data capacities. */
static LSTATUS registry_enum_value_a(__typeof__(&RegEnumValueA) original, HKEY key, DWORD index, LPSTR name, LPDWORD name_length, LPDWORD reserved, LPDWORD type, LPBYTE output, LPDWORD length)
{
    const hardware_registry_directory_t *directory = registry_directory(key, NULL);
    if (!directory) return original(key, index, name, name_length, reserved, type, output, length);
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

/* advapi32: Use the fixed directory for named UTF-16 queries and otherwise call the original export. */
static LSTATUS WINAPI hook_advapi32_reg_query_value_ex_w(HKEY key, LPCWSTR name, LPDWORD reserved, LPDWORD type, LPBYTE output, LPDWORD length)
{
    return registry_query_value_ex_w((__typeof__(&RegQueryValueExW))advapi32_exports[REGISTRY_QUERY_VALUE_EX_W].function->target,
        key, name, reserved, type, output, length);
}

/* kernelbase: Use the fixed directory for named UTF-16 queries and otherwise call the original export. */
static LSTATUS WINAPI hook_kernelbase_reg_query_value_ex_w(HKEY key, LPCWSTR name, LPDWORD reserved, LPDWORD type, LPBYTE output, LPDWORD length)
{
    return registry_query_value_ex_w((__typeof__(&RegQueryValueExW))kernelbase_exports[REGISTRY_QUERY_VALUE_EX_W].function->target,
        key, name, reserved, type, output, length);
}

/* advapi32: Route a UTF-16 subkey and value through the selected registry view and RegGetValue output rules. */
static LSTATUS WINAPI hook_advapi32_reg_get_value_w(HKEY key, LPCWSTR subkey, LPCWSTR name, DWORD flags, LPDWORD type, PVOID output, LPDWORD length)
{
    return registry_get_value_w((__typeof__(&RegGetValueW))advapi32_exports[REGISTRY_GET_VALUE_W].function->target,
        key, subkey, name, flags, type, output, length);
}

/* kernelbase: Route a UTF-16 subkey and value through the selected registry view and RegGetValue output rules. */
static LSTATUS WINAPI hook_kernelbase_reg_get_value_w(HKEY key, LPCWSTR subkey, LPCWSTR name, DWORD flags, LPDWORD type, PVOID output, LPDWORD length)
{
    return registry_get_value_w((__typeof__(&RegGetValueW))kernelbase_exports[REGISTRY_GET_VALUE_W].function->target,
        key, subkey, name, flags, type, output, length);
}

/* advapi32: Enumerate the selected directory in profile order with a UTF-16 name and value. */
static LSTATUS WINAPI hook_advapi32_reg_enum_value_w(HKEY key, DWORD index, LPWSTR name, LPDWORD name_length, LPDWORD reserved, LPDWORD type, LPBYTE output, LPDWORD length)
{
    return registry_enum_value_w((__typeof__(&RegEnumValueW))advapi32_exports[REGISTRY_ENUM_VALUE_W].function->target,
        key, index, name, name_length, reserved, type, output, length);
}

/* kernelbase: Enumerate the selected directory in profile order with a UTF-16 name and value. */
static LSTATUS WINAPI hook_kernelbase_reg_enum_value_w(HKEY key, DWORD index, LPWSTR name, LPDWORD name_length, LPDWORD reserved, LPDWORD type, LPBYTE output, LPDWORD length)
{
    return registry_enum_value_w((__typeof__(&RegEnumValueW))kernelbase_exports[REGISTRY_ENUM_VALUE_W].function->target,
        key, index, name, name_length, reserved, type, output, length);
}

/* advapi32: Use the fixed directory for named ANSI queries and otherwise call the original export. */
static LSTATUS WINAPI hook_advapi32_reg_query_value_ex_a(HKEY key, LPCSTR name, LPDWORD reserved, LPDWORD type, LPBYTE output, LPDWORD length)
{
    return registry_query_value_ex_a((__typeof__(&RegQueryValueExA))advapi32_exports[REGISTRY_QUERY_VALUE_EX_A].function->target,
        key, name, reserved, type, output, length);
}

/* kernelbase: Use the fixed directory for named ANSI queries and otherwise call the original export. */
static LSTATUS WINAPI hook_kernelbase_reg_query_value_ex_a(HKEY key, LPCSTR name, LPDWORD reserved, LPDWORD type, LPBYTE output, LPDWORD length)
{
    return registry_query_value_ex_a((__typeof__(&RegQueryValueExA))kernelbase_exports[REGISTRY_QUERY_VALUE_EX_A].function->target,
        key, name, reserved, type, output, length);
}

/* advapi32: Route an ANSI subkey and value through the selected registry view and RegGetValue output rules. */
static LSTATUS WINAPI hook_advapi32_reg_get_value_a(HKEY key, LPCSTR subkey, LPCSTR name, DWORD flags, LPDWORD type, PVOID output, LPDWORD length)
{
    return registry_get_value_a((__typeof__(&RegGetValueA))advapi32_exports[REGISTRY_GET_VALUE_A].function->target,
        key, subkey, name, flags, type, output, length);
}

/* kernelbase: Route an ANSI subkey and value through the selected registry view and RegGetValue output rules. */
static LSTATUS WINAPI hook_kernelbase_reg_get_value_a(HKEY key, LPCSTR subkey, LPCSTR name, DWORD flags, LPDWORD type, PVOID output, LPDWORD length)
{
    return registry_get_value_a((__typeof__(&RegGetValueA))kernelbase_exports[REGISTRY_GET_VALUE_A].function->target,
        key, subkey, name, flags, type, output, length);
}

/* advapi32: Enumerate the selected directory in profile order with an ANSI name and value. */
static LSTATUS WINAPI hook_advapi32_reg_enum_value_a(HKEY key, DWORD index, LPSTR name, LPDWORD name_length, LPDWORD reserved, LPDWORD type, LPBYTE output, LPDWORD length)
{
    return registry_enum_value_a((__typeof__(&RegEnumValueA))advapi32_exports[REGISTRY_ENUM_VALUE_A].function->target,
        key, index, name, name_length, reserved, type, output, length);
}

/* kernelbase: Enumerate the selected directory in profile order with an ANSI name and value. */
static LSTATUS WINAPI hook_kernelbase_reg_enum_value_a(HKEY key, DWORD index, LPSTR name, LPDWORD name_length, LPDWORD reserved, LPDWORD type, LPBYTE output, LPDWORD length)
{
    return registry_enum_value_a((__typeof__(&RegEnumValueA))kernelbase_exports[REGISTRY_ENUM_VALUE_A].function->target,
        key, index, name, name_length, reserved, type, output, length);
}

static api_export_define_t advapi32_exports[REGISTRY_EXPORT_COUNT] = {
    [REGISTRY_QUERY_VALUE_EX_W] = API_EXPORT(RegQueryValueExW, hook_advapi32_reg_query_value_ex_w),
    [REGISTRY_GET_VALUE_W] = API_EXPORT(RegGetValueW, hook_advapi32_reg_get_value_w),
    [REGISTRY_ENUM_VALUE_W] = API_EXPORT(RegEnumValueW, hook_advapi32_reg_enum_value_w),
    [REGISTRY_QUERY_VALUE_EX_A] = API_EXPORT(RegQueryValueExA, hook_advapi32_reg_query_value_ex_a),
    [REGISTRY_GET_VALUE_A] = API_EXPORT(RegGetValueA, hook_advapi32_reg_get_value_a),
    [REGISTRY_ENUM_VALUE_A] = API_EXPORT(RegEnumValueA, hook_advapi32_reg_enum_value_a),
};
API_EXPORT_MODULE(L"advapi32.dll", advapi32_exports);

static api_export_define_t kernelbase_exports[REGISTRY_EXPORT_COUNT] = {
    [REGISTRY_QUERY_VALUE_EX_W] = API_EXPORT(RegQueryValueExW, hook_kernelbase_reg_query_value_ex_w),
    [REGISTRY_GET_VALUE_W] = API_EXPORT(RegGetValueW, hook_kernelbase_reg_get_value_w),
    [REGISTRY_ENUM_VALUE_W] = API_EXPORT(RegEnumValueW, hook_kernelbase_reg_enum_value_w),
    [REGISTRY_QUERY_VALUE_EX_A] = API_EXPORT(RegQueryValueExA, hook_kernelbase_reg_query_value_ex_a),
    [REGISTRY_GET_VALUE_A] = API_EXPORT(RegGetValueA, hook_kernelbase_reg_get_value_a),
    [REGISTRY_ENUM_VALUE_A] = API_EXPORT(RegEnumValueA, hook_kernelbase_reg_enum_value_a),
};
API_EXPORT_MODULE(L"kernelbase.dll", kernelbase_exports);
