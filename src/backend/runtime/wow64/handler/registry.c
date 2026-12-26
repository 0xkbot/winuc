#include "backend/runtime/api/api.h"
#include "sigdb_exports.h"
#include "backend/runtime/wow64/common.h"
#include "backend/runtime/wow64/ntdll.h"
/**
 * @brief 以 AMD64 原型编译共享 NT 处理体和对应的 syscall 入口。
 * NtQueryValueKey 的指令入口交付注册表键句柄、值名、信息类、输出缓冲及长度，其零参数原入口访问器借用实际 AMD64 ntdll 导出。
 */
#include "backend/runtime/handler/registry_policy.h"

typedef struct policy_key_name {
    ULONG bytes;
    wchar_t name[];
} policy_key_name_t;

/**
 * @brief 以真实 NT 注册表键路径匹配 PE32 硬件画像中的目录。
 * @param key 当前请求的预定义根键或真实键句柄。
 * @return 画像借出的目录，键无对应目录时为空。
 */
static const hardware_registry_directory_t *registry_nt_directory(HANDLE key)
{
    if (key == HKEY_LOCAL_MACHINE)
        return wow64_call_x86_registry_find(L"\\REGISTRY\\MACHINE");
    if ((ULONG_PTR)key >= (ULONG_PTR)HKEY_CLASSES_ROOT && (ULONG_PTR)key <= (ULONG_PTR)HKEY_DYN_DATA)
        return NULL;

    __typeof__(&NtQueryKey) query = wow64_amd64_ntdll_export("NtQueryKey");
    ULONG needed = 0;
    NTSTATUS result = query(key, 3, NULL, 0, &needed);
    if (result != (NTSTATUS)0xc0000023u && result != (NTSTATUS)0x80000005u)
        return NULL;
    policy_key_name_t *path = wow64_call_x86_alloc((uint64_t)needed + sizeof(wchar_t));
    result = query(key, 3, path, needed, &needed);
    const hardware_registry_directory_t *directory = NULL;
    if (NT_SUCCESS(result)) {
        path->name[path->bytes / sizeof(wchar_t)] = 0;
        directory = wow64_call_x86_registry_find(path->name);
    }
    wow64_call_x86_free(path);
    return directory;
}
