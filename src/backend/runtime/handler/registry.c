#include "qemu/osdep.h"
#include "uc_priv.h"
#include "sigdb_exports.h"
#include "registry_policy.h"
#include <wchar.h>
#include <limits.h>
#include "backend/common/common.h"
#include "backend/common/trace.h"
#include "backend/runtime/api/registration.h"
/**
 * @brief 取得实际 NT 键路径，并按请求附加相对子键。
 * @param key 要查询的注册表键句柄或预定义根键。
 * @param subkey 可选的相对子键路径。
 * @return 调用方用 common_free 释放的路径，无法解析时为 NULL。
 */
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

/**
 * @brief 解析键路径并匹配固定画像目录。
 * @param key 要查询的注册表键句柄或预定义根键。
 * @param subkey 可选的相对子键路径。
 * @return 借用的固定目录，未匹配时为 NULL。
 */
static const hardware_registry_directory_t *registry_directory(HKEY key, const wchar_t *subkey)
{
    wchar_t *path = key_path(key, subkey);
    if (!path) return NULL;
    const hardware_registry_directory_t *directory = hardware_registry_find(path);
    common_free(path); return directory;
}

/**
 * @brief 按实际 NT 键定位供画像查询使用的目录。
 * @param key 要查询的注册表键句柄或预定义根键。
 * @return 借用的固定目录，未匹配时为 NULL。
 */
static const hardware_registry_directory_t *registry_nt_directory(HANDLE key) { return registry_directory(key, NULL); }

/**
 * @brief 有显式 WoW64 视图标志时按该视图打开子键，再定位固定目录。
 * @param key 要查询的注册表键句柄或预定义根键。
 * @param subkey 可选的相对子键路径。
 * @param flags RegGetValue 标志，使用其中的 WoW64 视图选择位。
 * @return 借用的固定目录，实际打开失败或未匹配时为 NULL。
 */
static const hardware_registry_directory_t *get_value_directory(HKEY key, LPCWSTR subkey, DWORD flags)
{
    DWORD view = flags & (RRF_SUBKEY_WOW6464KEY | RRF_SUBKEY_WOW6432KEY);
    if (!view) return registry_directory(key, subkey);
    HKEY opened = NULL;
    REGSAM access = KEY_QUERY_VALUE | (view == RRF_SUBKEY_WOW6464KEY ? KEY_WOW64_64KEY : KEY_WOW64_32KEY);
    if (RegOpenKeyExW(key, subkey, 0, access, &opened) != ERROR_SUCCESS) return NULL;
    const hardware_registry_directory_t *directory = registry_directory(opened, NULL);
    LSTATUS closed = RegCloseKey(opened);
    if (closed) trace_failure_fatal("RegCloseKey status=0x%lx", closed);
    return directory;
}

/**
 * @brief 把画像值写入共用的 Win32 类型、长度和数据输出。
 * @param value 画像值的类型、字节长度及数据。
 * @param[out] type 可选，接收 REG_* 值类型。
 * @param[out] output 可选，接收值的数据。
 * @param[in,out] length 提供数据缓冲区的容量并接收所需字节数。
 * @param result 完成输出时要返回的状态。
 * @return 缓冲区不足时为 ERROR_MORE_DATA，否则为传入状态。
 */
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

/**
 * @brief 选择需要交由原 RegGetValue 处理的标志和输出组合。
 * @param flags RegGetValue 的类型、视图和输出行为标志。
 * @param output 调用方请求的可选数据输出缓冲区。
 * @param length 调用方提供的可选长度指针。
 * @return 原 API 承接该请求时为真。
 */
static bool get_value_uses_original(DWORD flags, PVOID output, LPDWORD length)
{
    DWORD types = flags & RRF_RT_ANY;
    return (flags & ~(RRF_RT_ANY | RRF_NOEXPAND | RRF_ZEROONFAILURE | RRF_SUBKEY_WOW6464KEY | RRF_SUBKEY_WOW6432KEY))
        || ((types & RRF_RT_REG_EXPAND_SZ) && types != RRF_RT_ANY && !(flags & RRF_NOEXPAND))
        || ((flags & RRF_SUBKEY_WOW6464KEY) && (flags & RRF_SUBKEY_WOW6432KEY))
        || (output && !length);
}

/**
 * @brief 按 RegGetValue 类型掩码检查画像值可否返回。
 * @param flags RegGetValue 的类型、视图和输出行为标志。
 * @param value 待返回的画像值，二进制值按请求标量宽度判断。
 * @return 匹配时为 ERROR_SUCCESS，否则为类型错误。
 */
static LSTATUS get_value_type(DWORD flags, const hardware_value_t *value)
{
    DWORD mask = flags & RRF_RT_ANY;
    if (!mask || mask == RRF_RT_ANY) return ERROR_SUCCESS;
    if (value->type == REG_BINARY && ((mask == RRF_RT_DWORD && value->length != sizeof(DWORD)) ||
        (mask == RRF_RT_QWORD && value->length != sizeof(ULONGLONG)))) return ERROR_DATATYPE_MISMATCH;
    DWORD bit = value->type <= REG_DWORD ? 1u << value->type : value->type == REG_MULTI_SZ ? RRF_RT_REG_MULTI_SZ : value->type == REG_QWORD ? RRF_RT_REG_QWORD : 0;
    return mask & bit ? ERROR_SUCCESS : ERROR_UNSUPPORTED_TYPE;
}

/**
 * @brief 按 RegGetValue 的类型、缓冲区大小及失败清零要求提供画像值。
 * @param value 查找到的画像值，只有 matched 为真时使用。
 * @param matched 是否找到了目标值。
 * @param flags RegGetValue 的类型、视图和输出行为标志。
 * @param[out] type 可选，接收 REG_* 值类型。
 * @param[out] output 可选，接收值的数据。
 * @param[in,out] length 提供数据缓冲区的容量并接收所需字节数。
 * @return 查找、类型筛选或输出处理后的 Win32 状态。
 */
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

/**
 * @brief 按 ANSI 名称查找画像值并将命中的值转换为系统代码页。
 * @param directory 借用的固定目录。
 * @param name ANSI 值名，NULL 查默认值。
 * @param[out] value 命中时接收 ANSI 表示的画像值。
 * @return 命中时为真。
 */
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

/**
 * @brief 在命中的画像目录按 UTF-16 值名查询，其余键交原接口。
 * @param original 对应模块绑定的原 Win32 入口。
 * @param key 要查询的注册表键句柄或预定义根键。
 * @param name UTF-16 值名，NULL 查询默认值。
 * @param reserved 保留参数，转交原 Win32 接口。
 * @param[out] type 可选，接收 REG_* 值类型。
 * @param[out] output 可选，接收值的数据。
 * @param[in,out] length 提供数据缓冲区的容量并接收所需字节数。
 * @return 本次查询或原接口返回的 Win32 状态。
 */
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

/**
 * @brief 按 UTF-16 子键和值名选择实际视图，再应用 RegGetValue 的画像输出规则。
 * @param original 对应模块绑定的原 Win32 入口。
 * @param key 要查询的注册表键句柄或预定义根键。
 * @param subkey 可选的 UTF-16 相对子键路径。
 * @param name UTF-16 值名，NULL 查询默认值。
 * @param flags RegGetValue 的类型、视图和输出行为标志。
 * @param[out] type 可选，接收 REG_* 值类型。
 * @param[out] output 可选，接收值的数据。
 * @param[in,out] length 提供数据缓冲区的容量并接收所需字节数。
 * @return 本次查询或原接口返回的 Win32 状态。
 */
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

/**
 * @brief 按画像目录顺序枚举值，并以 UTF-16 写入名称。
 * @param original 对应模块绑定的原 Win32 入口。
 * @param key 要查询的注册表键句柄或预定义根键。
 * @param index 当前键的值序号，从 0 开始。
 * @param[out] name 接收 UTF-16 值名称。
 * @param[in,out] name_length 输入名称容量，输出不含终止符的长度，单位为UTF-16 代码单元。
 * @param reserved 保留参数，转交原 Win32 接口。
 * @param[out] type 可选，接收 REG_* 值类型。
 * @param[out] output 可选，接收值的数据。
 * @param[in,out] length 提供数据缓冲区的容量并接收所需字节数。
 * @return 本次查询或原接口返回的 Win32 状态。
 */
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

/**
 * @brief 在命中的画像目录按 ANSI 值名查询，其余键交原接口。
 * @param original 对应模块绑定的原 Win32 入口。
 * @param key 要查询的注册表键句柄或预定义根键。
 * @param name ANSI 值名，NULL 查询默认值。
 * @param reserved 保留参数，转交原 Win32 接口。
 * @param[out] type 可选，接收 REG_* 值类型。
 * @param[out] output 可选，接收值的数据。
 * @param[in,out] length 提供数据缓冲区的容量并接收所需字节数。
 * @return 本次查询或原接口返回的 Win32 状态。
 */
static LSTATUS registry_query_value_ex_a(__typeof__(&RegQueryValueExA) original, HKEY key, LPCSTR name, LPDWORD reserved, LPDWORD type, LPBYTE output, LPDWORD length)
{
    const hardware_registry_directory_t *directory = registry_directory(key, NULL);
    if (!directory) return original(key, name, reserved, type, output, length);
    hardware_value_t value = {0};
    if (!registry_find_ansi_value(directory, name, &value)) return ERROR_FILE_NOT_FOUND;
    return registry_output(&value, type, output, length, ERROR_SUCCESS);
}

/**
 * @brief 按 ANSI 子键和值名选择实际视图，再应用 RegGetValue 的画像输出规则。
 * @param original 对应模块绑定的原 Win32 入口。
 * @param key 要查询的注册表键句柄或预定义根键。
 * @param subkey 可选的 ANSI 相对子键路径。
 * @param name ANSI 值名，NULL 查询默认值。
 * @param flags RegGetValue 的类型、视图和输出行为标志。
 * @param[out] type 可选，接收 REG_* 值类型。
 * @param[out] output 可选，接收值的数据。
 * @param[in,out] length 提供数据缓冲区的容量并接收所需字节数。
 * @return 本次查询或原接口返回的 Win32 状态。
 */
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

/**
 * @brief 按画像目录顺序枚举值，并以 ANSI 写入名称。
 * @param original 对应模块绑定的原 Win32 入口。
 * @param key 要查询的注册表键句柄或预定义根键。
 * @param index 当前键的值序号，从 0 开始。
 * @param[out] name 接收 ANSI 值名称。
 * @param[in,out] name_length 输入名称容量，输出不含终止符的长度，单位为字节。
 * @param reserved 保留参数，转交原 Win32 接口。
 * @param[out] type 可选，接收 REG_* 值类型。
 * @param[out] output 可选，接收值的数据。
 * @param[in,out] length 提供数据缓冲区的容量并接收所需字节数。
 * @return 本次查询或原接口返回的 Win32 状态。
 */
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

/**
 * @brief advapi32 入口，在命中的画像目录按 UTF-16 值名查询，其余键交原接口。
 * @param key 要查询的注册表键句柄或预定义根键。
 * @param name UTF-16 值名，NULL 查询默认值。
 * @param reserved 保留参数，转交原 Win32 接口。
 * @param[out] type 可选，接收 REG_* 值类型。
 * @param[out] output 可选，接收值的数据。
 * @param[in,out] length 提供数据缓冲区的容量并接收所需字节数。
 * @return 本次查询或原接口返回的 Win32 状态。
 */
static LSTATUS WINAPI hook_advapi32_reg_query_value_ex_w(HKEY key, LPCWSTR name, LPDWORD reserved, LPDWORD type, LPBYTE output, LPDWORD length)
{
    return registry_query_value_ex_w((__typeof__(&RegQueryValueExW))advapi32_exports[REGISTRY_QUERY_VALUE_EX_W].function->target,
        key, name, reserved, type, output, length);
}

/**
 * @brief kernelbase 入口，在命中的画像目录按 UTF-16 值名查询，其余键交原接口。
 * @param key 要查询的注册表键句柄或预定义根键。
 * @param name UTF-16 值名，NULL 查询默认值。
 * @param reserved 保留参数，转交原 Win32 接口。
 * @param[out] type 可选，接收 REG_* 值类型。
 * @param[out] output 可选，接收值的数据。
 * @param[in,out] length 提供数据缓冲区的容量并接收所需字节数。
 * @return 本次查询或原接口返回的 Win32 状态。
 */
static LSTATUS WINAPI hook_kernelbase_reg_query_value_ex_w(HKEY key, LPCWSTR name, LPDWORD reserved, LPDWORD type, LPBYTE output, LPDWORD length)
{
    return registry_query_value_ex_w((__typeof__(&RegQueryValueExW))kernelbase_exports[REGISTRY_QUERY_VALUE_EX_W].function->target,
        key, name, reserved, type, output, length);
}

/**
 * @brief advapi32 入口，按 UTF-16 子键和值名选择实际视图，再应用 RegGetValue 的画像输出规则。
 * @param key 要查询的注册表键句柄或预定义根键。
 * @param subkey 可选的 UTF-16 相对子键路径。
 * @param name UTF-16 值名，NULL 查询默认值。
 * @param flags RegGetValue 的类型、视图和输出行为标志。
 * @param[out] type 可选，接收 REG_* 值类型。
 * @param[out] output 可选，接收值的数据。
 * @param[in,out] length 提供数据缓冲区的容量并接收所需字节数。
 * @return 本次查询或原接口返回的 Win32 状态。
 */
static LSTATUS WINAPI hook_advapi32_reg_get_value_w(HKEY key, LPCWSTR subkey, LPCWSTR name, DWORD flags, LPDWORD type, PVOID output, LPDWORD length)
{
    return registry_get_value_w((__typeof__(&RegGetValueW))advapi32_exports[REGISTRY_GET_VALUE_W].function->target,
        key, subkey, name, flags, type, output, length);
}

/**
 * @brief kernelbase 入口，按 UTF-16 子键和值名选择实际视图，再应用 RegGetValue 的画像输出规则。
 * @param key 要查询的注册表键句柄或预定义根键。
 * @param subkey 可选的 UTF-16 相对子键路径。
 * @param name UTF-16 值名，NULL 查询默认值。
 * @param flags RegGetValue 的类型、视图和输出行为标志。
 * @param[out] type 可选，接收 REG_* 值类型。
 * @param[out] output 可选，接收值的数据。
 * @param[in,out] length 提供数据缓冲区的容量并接收所需字节数。
 * @return 本次查询或原接口返回的 Win32 状态。
 */
static LSTATUS WINAPI hook_kernelbase_reg_get_value_w(HKEY key, LPCWSTR subkey, LPCWSTR name, DWORD flags, LPDWORD type, PVOID output, LPDWORD length)
{
    return registry_get_value_w((__typeof__(&RegGetValueW))kernelbase_exports[REGISTRY_GET_VALUE_W].function->target,
        key, subkey, name, flags, type, output, length);
}

/**
 * @brief advapi32 入口，按画像目录顺序枚举值，并以 UTF-16 写入名称。
 * @param key 要查询的注册表键句柄或预定义根键。
 * @param index 当前键的值序号，从 0 开始。
 * @param[out] name 接收 UTF-16 值名称。
 * @param[in,out] name_length 输入名称容量，输出不含终止符的长度，单位为UTF-16 代码单元。
 * @param reserved 保留参数，转交原 Win32 接口。
 * @param[out] type 可选，接收 REG_* 值类型。
 * @param[out] output 可选，接收值的数据。
 * @param[in,out] length 提供数据缓冲区的容量并接收所需字节数。
 * @return 本次查询或原接口返回的 Win32 状态。
 */
static LSTATUS WINAPI hook_advapi32_reg_enum_value_w(HKEY key, DWORD index, LPWSTR name, LPDWORD name_length, LPDWORD reserved, LPDWORD type, LPBYTE output, LPDWORD length)
{
    return registry_enum_value_w((__typeof__(&RegEnumValueW))advapi32_exports[REGISTRY_ENUM_VALUE_W].function->target,
        key, index, name, name_length, reserved, type, output, length);
}

/**
 * @brief kernelbase 入口，按画像目录顺序枚举值，并以 UTF-16 写入名称。
 * @param key 要查询的注册表键句柄或预定义根键。
 * @param index 当前键的值序号，从 0 开始。
 * @param[out] name 接收 UTF-16 值名称。
 * @param[in,out] name_length 输入名称容量，输出不含终止符的长度，单位为UTF-16 代码单元。
 * @param reserved 保留参数，转交原 Win32 接口。
 * @param[out] type 可选，接收 REG_* 值类型。
 * @param[out] output 可选，接收值的数据。
 * @param[in,out] length 提供数据缓冲区的容量并接收所需字节数。
 * @return 本次查询或原接口返回的 Win32 状态。
 */
static LSTATUS WINAPI hook_kernelbase_reg_enum_value_w(HKEY key, DWORD index, LPWSTR name, LPDWORD name_length, LPDWORD reserved, LPDWORD type, LPBYTE output, LPDWORD length)
{
    return registry_enum_value_w((__typeof__(&RegEnumValueW))kernelbase_exports[REGISTRY_ENUM_VALUE_W].function->target,
        key, index, name, name_length, reserved, type, output, length);
}

/**
 * @brief advapi32 入口，在命中的画像目录按 ANSI 值名查询，其余键交原接口。
 * @param key 要查询的注册表键句柄或预定义根键。
 * @param name ANSI 值名，NULL 查询默认值。
 * @param reserved 保留参数，转交原 Win32 接口。
 * @param[out] type 可选，接收 REG_* 值类型。
 * @param[out] output 可选，接收值的数据。
 * @param[in,out] length 提供数据缓冲区的容量并接收所需字节数。
 * @return 本次查询或原接口返回的 Win32 状态。
 */
static LSTATUS WINAPI hook_advapi32_reg_query_value_ex_a(HKEY key, LPCSTR name, LPDWORD reserved, LPDWORD type, LPBYTE output, LPDWORD length)
{
    return registry_query_value_ex_a((__typeof__(&RegQueryValueExA))advapi32_exports[REGISTRY_QUERY_VALUE_EX_A].function->target,
        key, name, reserved, type, output, length);
}

/**
 * @brief kernelbase 入口，在命中的画像目录按 ANSI 值名查询，其余键交原接口。
 * @param key 要查询的注册表键句柄或预定义根键。
 * @param name ANSI 值名，NULL 查询默认值。
 * @param reserved 保留参数，转交原 Win32 接口。
 * @param[out] type 可选，接收 REG_* 值类型。
 * @param[out] output 可选，接收值的数据。
 * @param[in,out] length 提供数据缓冲区的容量并接收所需字节数。
 * @return 本次查询或原接口返回的 Win32 状态。
 */
static LSTATUS WINAPI hook_kernelbase_reg_query_value_ex_a(HKEY key, LPCSTR name, LPDWORD reserved, LPDWORD type, LPBYTE output, LPDWORD length)
{
    return registry_query_value_ex_a((__typeof__(&RegQueryValueExA))kernelbase_exports[REGISTRY_QUERY_VALUE_EX_A].function->target,
        key, name, reserved, type, output, length);
}

/**
 * @brief advapi32 入口，按 ANSI 子键和值名选择实际视图，再应用 RegGetValue 的画像输出规则。
 * @param key 要查询的注册表键句柄或预定义根键。
 * @param subkey 可选的 ANSI 相对子键路径。
 * @param name ANSI 值名，NULL 查询默认值。
 * @param flags RegGetValue 的类型、视图和输出行为标志。
 * @param[out] type 可选，接收 REG_* 值类型。
 * @param[out] output 可选，接收值的数据。
 * @param[in,out] length 提供数据缓冲区的容量并接收所需字节数。
 * @return 本次查询或原接口返回的 Win32 状态。
 */
static LSTATUS WINAPI hook_advapi32_reg_get_value_a(HKEY key, LPCSTR subkey, LPCSTR name, DWORD flags, LPDWORD type, PVOID output, LPDWORD length)
{
    return registry_get_value_a((__typeof__(&RegGetValueA))advapi32_exports[REGISTRY_GET_VALUE_A].function->target,
        key, subkey, name, flags, type, output, length);
}

/**
 * @brief kernelbase 入口，按 ANSI 子键和值名选择实际视图，再应用 RegGetValue 的画像输出规则。
 * @param key 要查询的注册表键句柄或预定义根键。
 * @param subkey 可选的 ANSI 相对子键路径。
 * @param name ANSI 值名，NULL 查询默认值。
 * @param flags RegGetValue 的类型、视图和输出行为标志。
 * @param[out] type 可选，接收 REG_* 值类型。
 * @param[out] output 可选，接收值的数据。
 * @param[in,out] length 提供数据缓冲区的容量并接收所需字节数。
 * @return 本次查询或原接口返回的 Win32 状态。
 */
static LSTATUS WINAPI hook_kernelbase_reg_get_value_a(HKEY key, LPCSTR subkey, LPCSTR name, DWORD flags, LPDWORD type, PVOID output, LPDWORD length)
{
    return registry_get_value_a((__typeof__(&RegGetValueA))kernelbase_exports[REGISTRY_GET_VALUE_A].function->target,
        key, subkey, name, flags, type, output, length);
}

/**
 * @brief advapi32 入口，按画像目录顺序枚举值，并以 ANSI 写入名称。
 * @param key 要查询的注册表键句柄或预定义根键。
 * @param index 当前键的值序号，从 0 开始。
 * @param[out] name 接收 ANSI 值名称。
 * @param[in,out] name_length 输入名称容量，输出不含终止符的长度，单位为字节。
 * @param reserved 保留参数，转交原 Win32 接口。
 * @param[out] type 可选，接收 REG_* 值类型。
 * @param[out] output 可选，接收值的数据。
 * @param[in,out] length 提供数据缓冲区的容量并接收所需字节数。
 * @return 本次查询或原接口返回的 Win32 状态。
 */
static LSTATUS WINAPI hook_advapi32_reg_enum_value_a(HKEY key, DWORD index, LPSTR name, LPDWORD name_length, LPDWORD reserved, LPDWORD type, LPBYTE output, LPDWORD length)
{
    return registry_enum_value_a((__typeof__(&RegEnumValueA))advapi32_exports[REGISTRY_ENUM_VALUE_A].function->target,
        key, index, name, name_length, reserved, type, output, length);
}

/**
 * @brief kernelbase 入口，按画像目录顺序枚举值，并以 ANSI 写入名称。
 * @param key 要查询的注册表键句柄或预定义根键。
 * @param index 当前键的值序号，从 0 开始。
 * @param[out] name 接收 ANSI 值名称。
 * @param[in,out] name_length 输入名称容量，输出不含终止符的长度，单位为字节。
 * @param reserved 保留参数，转交原 Win32 接口。
 * @param[out] type 可选，接收 REG_* 值类型。
 * @param[out] output 可选，接收值的数据。
 * @param[in,out] length 提供数据缓冲区的容量并接收所需字节数。
 * @return 本次查询或原接口返回的 Win32 状态。
 */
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
