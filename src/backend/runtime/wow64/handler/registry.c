#include "backend/runtime/wow64/native.h"
#include "backend/runtime/api/api.h"
#include "backend/runtime/handler/registry_policy.h"
#include "sigdb_exports.h"
#include <string.h>

enum policy_export {
    POLICY_QUERY_VALUE,
    POLICY_EXPORT_COUNT,
};
static api_export_define_t policy_ordinary[POLICY_EXPORT_COUNT];

#define POLICY_ORIGINAL(slot, name) ((__typeof__(&name))policy_ordinary[slot].function->target)

typedef struct policy_key_name {
    ULONG bytes;
    wchar_t name[];
} policy_key_name_t;

static const hardware_registry_directory_t *registry_nt_directory(HANDLE key)
{
    if (key == HKEY_LOCAL_MACHINE)
        return wow64_x86_registry_find(L"\\REGISTRY\\MACHINE");
    if ((ULONG_PTR)key >= (ULONG_PTR)HKEY_CLASSES_ROOT && (ULONG_PTR)key <= (ULONG_PTR)HKEY_DYN_DATA)
        return NULL;

    __typeof__(&NtQueryKey) query = wow64_ntdll_export("NtQueryKey");
    ULONG needed = 0;
    NTSTATUS result = query(key, 3, NULL, 0, &needed);
    if (result != (NTSTATUS)0xc0000023u && result != (NTSTATUS)0x80000005u)
        return NULL;
    policy_key_name_t *path = wow64_x86_alloc((uint64_t)needed + sizeof(wchar_t));
    result = query(key, 3, path, needed, &needed);
    const hardware_registry_directory_t *directory = NULL;
    if (NT_SUCCESS(result)) {
        path->name[path->bytes / sizeof(wchar_t)] = 0;
        directory = wow64_x86_registry_find(path->name);
    }
    wow64_x86_free(path);
    return directory;
}

static NTSTATUS NTAPI policy_query_value(HANDLE key, PUNICODE_STRING name, ULONG info_class,
    PVOID output, ULONG length, PULONG returned)
{
    return registry_nt_query_value(POLICY_ORIGINAL(POLICY_QUERY_VALUE, NtQueryValueKey),
        key, name, info_class, output, length, returned);
}

HANDLER_INSTRUCTION_ENTRY(policy_query_value_instruction, policy_query_value,
    (HANDLE key, PUNICODE_STRING name, ULONG info_class, PVOID output, ULONG length, PULONG returned), 6, 2)

static api_export_define_t policy_ordinary[POLICY_EXPORT_COUNT] = {
    [POLICY_QUERY_VALUE] = API_EXPORT(NtQueryValueKey, policy_query_value),
};
API_EXPORT_MODULE(L"ntdll.dll", policy_ordinary);

static api_export_define_t policy_syscalls[] = {
    API_SYSCALL(NtQueryValueKey, policy_query_value_instruction),
};
API_SYSCALL_MODULE(L"ntdll.dll", policy_syscalls);
