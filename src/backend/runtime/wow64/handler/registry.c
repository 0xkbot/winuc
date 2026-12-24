#include "backend/runtime/wow64/native.h"
#include "backend/runtime/api/api.h"
#include "backend/runtime/wow64/handler/policy.h"
#include "sigdb_exports.h"
#include <string.h>

NTSYSAPI NTSTATUS NTAPI NtQueryKey(HANDLE, ULONG, PVOID, ULONG, PULONG);
NTSYSAPI NTSTATUS NTAPI NtQueryValueKey(HANDLE, PUNICODE_STRING, ULONG, PVOID, ULONG, PULONG);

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

static const hardware_registry_directory_t *policy_key_directory(HANDLE key)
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
    const hardware_registry_directory_t *directory = info_class >= 1 && info_class <= 4
        ? policy_key_directory(key) : NULL;
    if (!directory)
        return POLICY_ORIGINAL(POLICY_QUERY_VALUE, NtQueryValueKey)(key, name, info_class, output, length, returned);

    USHORT name_bytes = name->Length;
    wchar_t *text = wow64_x86_alloc((uint64_t)name_bytes + sizeof(wchar_t));
    memcpy(text, name->Buffer, name_bytes);
    text[name_bytes / sizeof(wchar_t)] = 0;
    hardware_value_t value = {0};
    bool matched = wow64_x86_registry_value(directory, text, &value);
    wow64_x86_free(text);
    if (!matched) return (NTSTATUS)0xc0000034u;

    ULONG header[5] = {0};
    ULONG base = 0, data_offset = 0;
    bool full = info_class == 1 || info_class == 3;
    if (full) {
        ULONG padding = info_class == 3 ? 7 : 3;
        base = sizeof(header);
        data_offset = (base + name_bytes + padding) & ~padding;
        header[1] = value.type;
        header[2] = data_offset;
        header[3] = value.length;
        header[4] = name_bytes;
    } else if (info_class == 2) {
        base = data_offset = 12;
        header[1] = value.type;
        header[2] = value.length;
    } else {
        base = data_offset = 8;
        header[0] = value.type;
        header[1] = value.length;
    }

    ULONG required = data_offset + value.length;
    if (returned) *returned = required;
    if (length < base) return (NTSTATUS)0xc0000023u;
    ULONG copied = length < required ? length : required;
    memset(output, 0, copied);
    memcpy(output, header, base);
    if (full && copied > base)
        memcpy((BYTE *)output + base, name->Buffer, copied - base < name_bytes ? copied - base : name_bytes);
    if (copied > data_offset)
        memcpy((BYTE *)output + data_offset, value.bytes, copied - data_offset);
    wow64_native_trace("NtQueryValueKey 画像生成：class=%lu，bytes=%lu", info_class, copied);
    return length < required ? (NTSTATUS)0x80000005u : 0;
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
