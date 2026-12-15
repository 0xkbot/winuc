/* registry：通用 API 入口与输出处理，专项画像由 hardware 提供；契约见 docs/handlers/registry.md。 */
#include "registry.h"
#include "registry_int.h"
#include "backend/handlers/hardware/hardware.h"
#include "backend/trace/trace.h"
#include "backend/dispatch/call.h"
#include "backend/common_abi_int.h"


#if !defined(UC_WIN_NATIVE64)
static wchar_t *key_path(HKEY key, const wchar_t *subkey)
{
    typedef NTSTATUS(NTAPI * query_key_t)(HANDLE, ULONG, PVOID, ULONG, PULONG);
    query_key_t query = (query_key_t)GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtQueryKey");
    wchar_t *path = NULL;
    if (key == HKEY_LOCAL_MACHINE) {
        path = common_alloc((18 + (subkey ? wcslen(subkey) : 0) + 2) * sizeof(wchar_t));
        wcscpy(path, L"\\REGISTRY\\MACHINE");
    } else if ((ULONG_PTR)key >> 16 == ((ULONG_PTR)HKEY_CURRENT_USER >> 16)) {
        path = common_alloc(sizeof(wchar_t));
    } else {
        ULONG length = 0;
        NTSTATUS status = query(key, 3, NULL, 0, &length);
        if (status != (NTSTATUS)0xC0000023L && status != (NTSTATUS)0x80000005L)
            return NULL;
        BYTE *record = common_alloc(length);
        status = query(key, 3, record, length, &length);
        if (status < 0) {
            common_free(record);
            return NULL;
        }
        ULONG bytes = *(ULONG *)record;
        path = common_alloc(bytes + (subkey ? wcslen(subkey) * sizeof(wchar_t) : 0) + 2 * sizeof(wchar_t));
        memcpy(path, record + sizeof(ULONG), bytes);
        common_free(record);
    }
    if (subkey && *subkey) {
        wcscat(path, L"\\");
        wcscat(path, subkey);
    }
    return path;
}

static const hardware_registry_directory_t *registry_directory(HKEY key, const wchar_t *subkey)
{
    common_errors_t saved = common_errors_save();
    wchar_t *path = key_path(key, subkey);
    const hardware_registry_directory_t *directory = NULL;
    if (path != NULL) {
        directory = hardware_registry_find(path);
        common_free(path);
    }
    common_errors_restore(saved);
    return directory;
}

static LSTATUS registry_output(const api_binding_t *b, hardware_value_t *value, LPDWORD type, PVOID output,
                               LPDWORD length, LSTATUS result)
{
    DWORD capacity = output ? *length : 0;
    if (type)
        *type = value->type;
    if (length)
        *length = value->length;
    if (output) {
        if (capacity < value->length)
            result = ERROR_MORE_DATA;
        else
            memcpy(output, value->bytes, value->length);
    }
    call_log_result("%s 画像注册表：长度=%lu，返回=%ld", api_binding_name(b), value->length, result);
    return result;
}

LSTATUS registry_query_value_ex_w(const api_binding_t *b, HKEY key, LPCWSTR name, LPDWORD reserved, LPDWORD type,
                                      LPBYTE output, LPDWORD length)
{
    const hardware_registry_directory_t *directory = registry_directory(key, NULL);
    if (!directory)
        return API_ORIGINAL(b, LSTATUS(WINAPI *)(HKEY, LPCWSTR, LPDWORD, LPDWORD, LPBYTE, LPDWORD))(
            key, name, reserved, type, output, length);
    hardware_value_t value = {0};
    if (!hardware_registry_value(directory, name, &value))
        return ERROR_FILE_NOT_FOUND;
    return registry_output(b, &value, type, output, length, ERROR_SUCCESS);
}

LSTATUS registry_query_value_ex_a(const api_binding_t *b, HKEY key, LPCSTR name, LPDWORD reserved, LPDWORD type,
                                      LPBYTE output, LPDWORD length)
{
    const hardware_registry_directory_t *directory = registry_directory(key, NULL);
    if (!directory)
        return API_ORIGINAL(b, LSTATUS(WINAPI *)(HKEY, LPCSTR, LPDWORD, LPDWORD, LPBYTE, LPDWORD))(
            key, name, reserved, type, output, length);
    common_errors_t saved = common_errors_save();
    wchar_t wide[512] = {0};
    if (name)
        MultiByteToWideChar(CP_ACP, 0, name, -1, wide, 512);
    hardware_value_t value = {0};
    bool matched = hardware_registry_value(directory, wide, &value);
    if (matched)
        hardware_value_ansi(&value);
    common_errors_restore(saved);
    return matched ? registry_output(b, &value, type, output, length, ERROR_SUCCESS) : ERROR_FILE_NOT_FOUND;
}

static LSTATUS get_value_directory(HKEY key, LPCWSTR subkey, DWORD flags,
                                  const hardware_registry_directory_t **directory)
{
    DWORD view = flags & (RRF_SUBKEY_WOW6432KEY | RRF_SUBKEY_WOW6464KEY);
    if (view == 0 || subkey == NULL || *subkey == L'\0') {
        *directory = registry_directory(key, subkey);
        return ERROR_SUCCESS;
    }
    HKEY opened = NULL;
    REGSAM access = KEY_QUERY_VALUE | (view == RRF_SUBKEY_WOW6432KEY ? KEY_WOW64_32KEY : KEY_WOW64_64KEY);
    LSTATUS result = RegOpenKeyExW(key, subkey, 0, access, &opened);
    if (result != ERROR_SUCCESS)
        return result;
    *directory = registry_directory(opened, NULL);
    RegCloseKey(opened);
    return ERROR_SUCCESS;
}

/* Combinations rejected by the real API retain its parameter handling. */
static bool get_value_uses_original(DWORD flags, PVOID output, LPDWORD length)
{
    DWORD views = RRF_SUBKEY_WOW6432KEY | RRF_SUBKEY_WOW6464KEY;
    return (output != NULL && length == NULL) || (flags & views) == views ||
           ((flags & RRF_RT_REG_EXPAND_SZ) && !(flags & RRF_NOEXPAND) &&
            (flags & RRF_RT_ANY) != RRF_RT_ANY);
}

static LSTATUS get_value_type(DWORD flags, const hardware_value_t *value)
{
    DWORD accepted = flags & RRF_RT_ANY;
    if (accepted == 0 || accepted == RRF_RT_ANY)
        return ERROR_SUCCESS;
    DWORD mask = 0;
    switch (value->type) {
    case REG_SZ: mask = RRF_RT_REG_SZ; break;
    case REG_MULTI_SZ: mask = RRF_RT_REG_MULTI_SZ; break;
    case REG_BINARY: mask = RRF_RT_REG_BINARY; break;
    case REG_DWORD: mask = RRF_RT_REG_DWORD; break;
    case REG_QWORD: mask = RRF_RT_REG_QWORD; break;
    }
    if (!(accepted & mask))
        return ERROR_UNSUPPORTED_TYPE;
    if (value->type == REG_BINARY &&
        ((accepted == RRF_RT_DWORD && value->length != sizeof(DWORD)) ||
         (accepted == RRF_RT_QWORD && value->length != sizeof(uint64_t))))
        return ERROR_DATATYPE_MISMATCH;
    return ERROR_SUCCESS;
}

static LSTATUS get_value_output(const api_binding_t *b, const hardware_value_t *value, bool matched,
                                DWORD flags, LPDWORD type, PVOID output, LPDWORD length)
{
    DWORD capacity = output != NULL ? *length : 0;
    LSTATUS result = ERROR_FILE_NOT_FOUND;
    if (matched) {
        result = get_value_type(flags, value);
        if (result == ERROR_SUCCESS && output != NULL) {
            if (capacity < value->length)
                result = ERROR_MORE_DATA;
            else
                memcpy(output, value->bytes, value->length);
        }
        if (type != NULL)
            *type = value->type;
        if (length != NULL)
            *length = value->length;
    }
    if (result != ERROR_SUCCESS && output != NULL && (flags & RRF_ZEROONFAILURE))
        memset(output, 0, capacity);
    if (matched)
        call_log_result("%s 画像注册表：长度=%lu，返回=%ld", api_binding_name(b), value->length, result);
    return result;
}

LSTATUS registry_get_value_w(const api_binding_t *b, HKEY key, LPCWSTR subkey, LPCWSTR name, DWORD flags,
                            LPDWORD type, PVOID output, LPDWORD length)
{
    typedef LSTATUS(WINAPI *get_value_t)(HKEY, LPCWSTR, LPCWSTR, DWORD, LPDWORD, PVOID, LPDWORD);
    if (get_value_uses_original(flags, output, length))
        return API_ORIGINAL(b, get_value_t)(key, subkey, name, flags, type, output, length);
    const hardware_registry_directory_t *directory = NULL;
    LSTATUS result = get_value_directory(key, subkey, flags, &directory);
    if (result != ERROR_SUCCESS)
        return result;
    if (directory == NULL)
        return API_ORIGINAL(b, get_value_t)(key, subkey, name, flags, type, output, length);
    hardware_value_t value = {0};
    bool matched = hardware_registry_value(directory, name, &value);
    return get_value_output(b, &value, matched, flags, type, output, length);
}

LSTATUS registry_get_value_a(const api_binding_t *b, HKEY key, LPCSTR subkey, LPCSTR name, DWORD flags,
                            LPDWORD type, PVOID output, LPDWORD length)
{
    typedef LSTATUS(WINAPI *get_value_t)(HKEY, LPCSTR, LPCSTR, DWORD, LPDWORD, PVOID, LPDWORD);
    if (get_value_uses_original(flags, output, length))
        return API_ORIGINAL(b, get_value_t)(key, subkey, name, flags, type, output, length);
    common_errors_t saved = common_errors_save();
    wchar_t wide_subkey[512] = {0}, wide_name[512] = {0};
    if (subkey)
        MultiByteToWideChar(CP_ACP, 0, subkey, -1, wide_subkey, 512);
    if (name)
        MultiByteToWideChar(CP_ACP, 0, name, -1, wide_name, 512);
    const hardware_registry_directory_t *directory = NULL;
    LSTATUS result = get_value_directory(key, subkey ? wide_subkey : NULL, flags, &directory);
    hardware_value_t value = {0};
    bool matched = directory != NULL && hardware_registry_value(directory, wide_name, &value);
    if (matched)
        hardware_value_ansi(&value);
    common_errors_restore(saved);
    if (result != ERROR_SUCCESS)
        return result;
    if (directory == NULL)
        return API_ORIGINAL(b, get_value_t)(key, subkey, name, flags, type, output, length);
    return get_value_output(b, &value, matched, flags, type, output, length);
}

LSTATUS registry_enum_value_w(const api_binding_t *b, HKEY key, DWORD index, LPWSTR name, LPDWORD name_length,
                                  LPDWORD reserved, LPDWORD type, LPBYTE output, LPDWORD length)
{
    const hardware_registry_directory_t *directory = registry_directory(key, NULL);
    if (!directory)
        return API_ORIGINAL(b, LSTATUS(WINAPI *)(HKEY, DWORD, LPWSTR, LPDWORD, LPDWORD, LPDWORD, LPBYTE, LPDWORD))(
            key, index, name, name_length, reserved, type, output, length);
    if (index >= hardware_registry_count(directory))
        return ERROR_NO_MORE_ITEMS;
    const wchar_t *field_name = NULL;
    hardware_value_t value = {0};
    hardware_registry_at(directory, index, &field_name, &value);
    DWORD name_capacity = *name_length, required = (DWORD)wcslen(field_name);
    *name_length = required;
    if (name_capacity > required)
        memcpy(name, field_name, (required + 1) * sizeof(wchar_t));
    return registry_output(b, &value, type, output, length, name_capacity <= required ? ERROR_MORE_DATA : ERROR_SUCCESS);
}

LSTATUS registry_enum_value_a(const api_binding_t *b, HKEY key, DWORD index, LPSTR name, LPDWORD name_length,
                                  LPDWORD reserved, LPDWORD type, LPBYTE output, LPDWORD length)
{
    const hardware_registry_directory_t *directory = registry_directory(key, NULL);
    if (!directory)
        return API_ORIGINAL(b, LSTATUS(WINAPI *)(HKEY, DWORD, LPSTR, LPDWORD, LPDWORD, LPDWORD, LPBYTE, LPDWORD))(
            key, index, name, name_length, reserved, type, output, length);
    if (index >= hardware_registry_count(directory))
        return ERROR_NO_MORE_ITEMS;
    const wchar_t *field_name = NULL;
    hardware_value_t value = {0};
    hardware_registry_at(directory, index, &field_name, &value);
    DWORD name_capacity = *name_length;
    common_errors_t saved = common_errors_save();
    DWORD required = (DWORD)WideCharToMultiByte(CP_ACP, 0, field_name, -1, NULL, 0, NULL, NULL) - 1;
    *name_length = required;
    if (name_capacity > required)
        WideCharToMultiByte(CP_ACP, 0, field_name, -1, name, (int)name_capacity, NULL, NULL);
    hardware_value_ansi(&value);
    common_errors_restore(saved);
    return registry_output(b, &value, type, output, length, name_capacity <= required ? ERROR_MORE_DATA : ERROR_SUCCESS);
}

#endif

static NTSTATUS key_query_name(HANDLE key, void *output, ULONG length, ULONG *returned)
{
#if defined(UC_WIN_NATIVE64)
    typedef NTSTATUS (NTAPI *query_t)(HANDLE, ULONG, void *, ULONG, ULONG *);
    return ((query_t)(uintptr_t)g_native_nt.query_key)(key, 3, output, length, returned);
#else
    const uint64_t args[17] = {(uint64_t)(intptr_t)key, 3, (uintptr_t)output, length, (uintptr_t)returned};
    return (NTSTATUS)common_native_call64(g_native_nt.query_key, args);
#endif
}

static const hardware_registry_directory_t *nt_directory(HANDLE key)
{
    common_errors_t saved = common_errors_save();
    ULONG length = 0;
    NTSTATUS status = key_query_name(key, NULL, 0, &length);
    if (status != (NTSTATUS)0xc0000023L && status != (NTSTATUS)0x80000005L) {
        common_errors_restore(saved);
        return NULL;
    }
    BYTE *record = __builtin_alloca((size_t)length + sizeof(wchar_t));
    status = key_query_name(key, record, length, &length);
    const hardware_registry_directory_t *directory = NULL;
    if (status >= 0) {
        ULONG bytes = *(ULONG *)record;
        record[sizeof(ULONG) + bytes] = 0;
        record[sizeof(ULONG) + bytes + 1] = 0;
        directory = hardware_registry_find((const wchar_t *)(record + sizeof(ULONG)));
    }
    common_errors_restore(saved);
    return directory;
}

NTSTATUS registry_nt_query_value_key(const api_binding_t *b, HANDLE key, PUNICODE_STRING name, ULONG info_class,
                                     PVOID output, ULONG length, PULONG returned)
{
    if (info_class != 1 && info_class != 2 && info_class != 3 && info_class != 4)
        goto original;
    const hardware_registry_directory_t *directory = nt_directory(key);
    if (!directory)
        goto original;
    common_errors_t saved = common_errors_save();
    wchar_t *value_name = __builtin_alloca(name->Length + sizeof(wchar_t));
    memset(value_name, 0, name->Length + sizeof(wchar_t));
    memcpy(value_name, name->Buffer, name->Length);
    hardware_value_t value;
    memset(&value, 0, sizeof(value));
    bool matched = hardware_registry_value(directory, value_name, &value);
    common_errors_restore(saved);
    if (!matched)
        return (NTSTATUS)0xC0000034L;
    ULONG header = info_class == 2 ? 12 : info_class == 4 ? 8 : 20;
    ULONG offset = header;
    if (info_class == 1 || info_class == 3)
        offset = (header + name->Length + (info_class == 3 ? 7 : 3)) & ~(info_class == 3 ? 7u : 3u);
    ULONG required = offset + value.length;
    *returned = required;
    if (length < header)
        return (NTSTATUS)0xC0000023L;
    ULONG *fields = output;
    if (info_class == 4) {
        fields[0] = value.type;
        fields[1] = value.length;
    } else if (info_class == 2) {
        fields[0] = 0;
        fields[1] = value.type;
        fields[2] = value.length;
    } else {
        fields[0] = 0;
        fields[1] = value.type;
        fields[2] = offset;
        fields[3] = value.length;
        fields[4] = name->Length;
        if (length >= header + name->Length)
            memcpy((BYTE *)output + header, name->Buffer, name->Length);
    }
    NTSTATUS result = length < required ? (NTSTATUS)0x80000005L : 0;
    if (!result)
        memcpy((BYTE *)output + offset, value.bytes, value.length);
    call_log_result("%s 画像注册表：长度=%lu，返回=0x%lx", api_binding_name(b), required, (ULONG)result);
    return result;

original:
    return API_ORIGINAL(b, NTSTATUS(NTAPI *)(HANDLE, PUNICODE_STRING, ULONG, PVOID, ULONG, PULONG))(
        key, name, info_class, output, length, returned);
}


/* NT原型入口与syscall参数封装共用上面的策略实现。 */
#if defined(UC_WIN_NATIVE64)
NTSTATUS NTAPI registry_query_value_entry(HANDLE key, PUNICODE_STRING name, ULONG info_class, PVOID output, ULONG length, PULONG returned)
{
    return registry_nt_query_value_key(&registry_native_bindings[0], key, name, info_class, output, length, returned);
}
NTSTATUS NTAPI registry_query_value_entry_syscall(SYSCALL_PARAMETERS)
{
    return registry_query_value_entry(SYSCALL_ARG(HANDLE, 0), SYSCALL_ARG(PUNICODE_STRING, 1), SYSCALL_ARG(ULONG, 2), SYSCALL_ARG(PVOID, 3), SYSCALL_ARG(ULONG, 4), SYSCALL_ARG(PULONG, 5));
}
#elif !defined(_WIN64)
/* 共享指针和入口在注册时写入，静态存储只做零初始化。 */
#define REGISTRY_NATIVE_METHODS(X) \
    X(0, "NtQueryValueKey", registry_query_value_entry, registry_query_value_entry_syscall_abi64)
api_binding_t registry_native_bindings[1] = {0};
void registry_register_native(void)
{
#define METHOD_BINDING(index, symbol, entry, syscall_entry) \
    registry_native_bindings[index].name = symbol; \
    registry_native_bindings[index].hook = (uintptr_t)entry##_abi64; \
    registry_native_bindings[index].syscall_hook = (uintptr_t)syscall_entry;
    REGISTRY_NATIVE_METHODS(METHOD_BINDING)
#undef METHOD_BINDING
    api_register_native(registry_native_bindings, sizeof(registry_native_bindings) / sizeof(registry_native_bindings[0]));
}
#undef REGISTRY_NATIVE_METHODS
#endif
