/* registry：通用 API 入口与输出处理，专项画像由 hardware 提供；契约见 docs/handlers/registry.md。 */
#include "registry.h"
#include "backend/handlers/hardware/hardware.h"
#include "backend/trace/trace.h"
#include "backend/dispatch/call.h"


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
            common_failure_fatal(
                &(common_failure_t){.operation = "NtQueryKey(KeyNameInformation)", .status = (uint32_t)status});
        BYTE *record = common_alloc(length);
        status = query(key, 3, record, length, &length);
        if (status < 0)
            common_failure_fatal(
                &(common_failure_t){.operation = "NtQueryKey(KeyNameInformation)", .status = (uint32_t)status});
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
    const hardware_registry_directory_t *directory = hardware_registry_find(path);
    common_free(path);
    common_errors_restore(saved);
    return directory;
}

static LSTATUS registry_output(const api_binding_t *b, hardware_value_t *value, LPDWORD type, PVOID output,
                               LPDWORD length, DWORD capacity)
{
    if (type)
        *type = value->type;
    if (length)
        *length = value->length;
    LSTATUS result = ERROR_SUCCESS;
    if (output) {
        if (capacity < value->length)
            result = ERROR_MORE_DATA;
        else
            memcpy(output, value->bytes, value->length);
    }
    call_log_result("%s 画像注册表：长度=%lu，返回=%ld", b->name, value->length, result);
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
    return registry_output(b, &value, type, output, length, output ? *length : 0);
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
    return matched ? registry_output(b, &value, type, output, length, output ? *length : 0) : ERROR_FILE_NOT_FOUND;
}

LSTATUS registry_get_value_w(const api_binding_t *b, HKEY key, LPCWSTR subkey, LPCWSTR name, DWORD flags,
                                 LPDWORD type, PVOID output, LPDWORD length)
{
    const hardware_registry_directory_t *directory = registry_directory(key, subkey);
    if (!directory)
        return API_ORIGINAL(b, LSTATUS(WINAPI *)(HKEY, LPCWSTR, LPCWSTR, DWORD, LPDWORD, PVOID, LPDWORD))(
            key, subkey, name, flags, type, output, length);
    hardware_value_t value = {0};
    if (!hardware_registry_value(directory, name, &value))
        return ERROR_FILE_NOT_FOUND;
    return registry_output(b, &value, type, output, length, output ? *length : 0);
}

LSTATUS registry_get_value_a(const api_binding_t *b, HKEY key, LPCSTR subkey, LPCSTR name, DWORD flags,
                                 LPDWORD type, PVOID output, LPDWORD length)
{
    common_errors_t saved = common_errors_save();
    wchar_t wide_subkey[512] = {0}, wide_name[512] = {0};
    if (subkey)
        MultiByteToWideChar(CP_ACP, 0, subkey, -1, wide_subkey, 512);
    if (name)
        MultiByteToWideChar(CP_ACP, 0, name, -1, wide_name, 512);
    const hardware_registry_directory_t *directory = registry_directory(key, subkey ? wide_subkey : NULL);
    hardware_value_t value = {0};
    bool matched = directory && hardware_registry_value(directory, wide_name, &value);
    if (matched)
        hardware_value_ansi(&value);
    common_errors_restore(saved);
    if (!directory)
        return API_ORIGINAL(b, LSTATUS(WINAPI *)(HKEY, LPCSTR, LPCSTR, DWORD, LPDWORD, PVOID, LPDWORD))(
            key, subkey, name, flags, type, output, length);
    return matched ? registry_output(b, &value, type, output, length, output ? *length : 0) : ERROR_FILE_NOT_FOUND;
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
    LSTATUS result = registry_output(b, &value, type, output, length, output ? *length : 0);
    return name_capacity <= required ? ERROR_MORE_DATA : result;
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
    LSTATUS result = registry_output(b, &value, type, output, length, output ? *length : 0);
    return name_capacity <= required ? ERROR_MORE_DATA : result;
}

NTSTATUS registry_nt_query_value_key(const api_binding_t *b, HANDLE key, PUNICODE_STRING name, ULONG info_class,
                                     PVOID output, ULONG length, PULONG returned)
{
    if (info_class != 1 && info_class != 2 && info_class != 3 && info_class != 4)
        goto original;
    const hardware_registry_directory_t *directory = registry_directory((HKEY)key, NULL);
    if (!directory)
        goto original;
    common_errors_t saved = common_errors_save();
    wchar_t *value_name = common_alloc(name->Length + sizeof(wchar_t));
    memcpy(value_name, name->Buffer, name->Length);
    hardware_value_t value = {0};
    bool matched = hardware_registry_value(directory, value_name, &value);
    common_free(value_name);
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
    call_log_result("%s 画像注册表：长度=%lu，返回=0x%lx", b->name, required, (ULONG)result);
    return result;

original:
    return API_ORIGINAL(b, NTSTATUS(NTAPI *)(HANDLE, PUNICODE_STRING, ULONG, PVOID, ULONG, PULONG))(
        key, name, info_class, output, length, returned);
}

