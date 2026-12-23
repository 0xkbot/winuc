#include "wow64_x64.h"
#include <stddef.h>

NTSTATUS (NTAPI *wow64_nt_query_vm)(HANDLE, PVOID, ULONG, PVOID, SIZE_T, PSIZE_T);
NTSTATUS (NTAPI *wow64_nt_allocate_vm)(HANDLE, PVOID *, ULONG_PTR, PSIZE_T, ULONG, ULONG);
NTSTATUS (NTAPI *wow64_nt_protect_vm)(HANDLE, PVOID *, PSIZE_T, ULONG, PULONG);
NTSTATUS (NTAPI *wow64_nt_free_vm)(HANDLE, PVOID *, PSIZE_T, ULONG);
NTSTATUS (NTAPI *wow64_nt_flush_icache)(HANDLE, PVOID, SIZE_T);
void (NTAPI *wow64_rtl_acquire_lock)(SRWLOCK *);
void (NTAPI *wow64_rtl_release_lock)(SRWLOCK *);
void * wow64_c_specific_handler;
static const BYTE * native_ntdll;

const BYTE * wow64_ntdll_image(void)
{
    return native_ntdll;
}

extern const char __ImageBase;
extern RUNTIME_FUNCTION wow64_functions_begin[];
extern RUNTIME_FUNCTION wow64_functions_end[];

static const BYTE * ntdll_base(void)
{
    PPEB peb = (PPEB)__readgsqword(0x60);
    LIST_ENTRY * head = &peb->Ldr->InMemoryOrderModuleList;
    static const WCHAR name[] = L"\\ntdll.dll";
    for (LIST_ENTRY * link = head->Flink; link != head; link = link->Flink) {
        LDR_DATA_TABLE_ENTRY * entry = CONTAINING_RECORD(link, LDR_DATA_TABLE_ENTRY, InMemoryOrderLinks);
        const UNICODE_STRING * path = &entry->FullDllName;
        size_t length = path->Length / sizeof(WCHAR);
        size_t suffix = ARRAYSIZE(name) - 1;
        if (length < suffix) continue;
        size_t pos = 0;
        while (pos < suffix) {
            WCHAR ch = path->Buffer[length - suffix + pos];
            if (ch >= L'A' && ch <= L'Z') ch += L'a' - L'A';
            if (ch != name[pos]) break;
            ++pos;
        }
        if (pos == suffix) return entry->DllBase;
    }
    wow64_x86_failure("locate x64 ntdll", (NTSTATUS)0xc0000135u);
}

void * wow64_ntdll_export(const char * name)
{
    const BYTE * base = native_ntdll;
    const IMAGE_DOS_HEADER * dos = (const void *)base;
    const IMAGE_NT_HEADERS64 * nt = (const void *)(base + dos->e_lfanew);
    const IMAGE_EXPORT_DIRECTORY * export = (const void *)(base +
        nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT].VirtualAddress);
    const DWORD * names = (const void *)(base + export->AddressOfNames);
    const DWORD * functions = (const void *)(base + export->AddressOfFunctions);
    const WORD * ordinals = (const void *)(base + export->AddressOfNameOrdinals);
    for (DWORD i = 0; i < export->NumberOfNames; ++i) {
        const char * candidate = (const char *)(base + names[i]);
        size_t j = 0;
        while (candidate[j] && candidate[j] == name[j]) ++j;
        if (candidate[j] == name[j]) return (void *)(base + functions[ordinals[i]]);
    }
    wow64_x86_failure(name, (NTSTATUS)0xc0000139u);
}

void wow64_native_ntdll_init(void)
{
    native_ntdll = ntdll_base();
    wow64_nt_query_vm = wow64_ntdll_export("NtQueryVirtualMemory");
    wow64_nt_allocate_vm = wow64_ntdll_export("NtAllocateVirtualMemory");
    wow64_nt_protect_vm = wow64_ntdll_export("NtProtectVirtualMemory");
    wow64_nt_free_vm = wow64_ntdll_export("NtFreeVirtualMemory");
    wow64_nt_flush_icache = wow64_ntdll_export("NtFlushInstructionCache");
    wow64_rtl_acquire_lock = wow64_ntdll_export("RtlAcquireSRWLockExclusive");
    wow64_rtl_release_lock = wow64_ntdll_export("RtlReleaseSRWLockExclusive");
    wow64_c_specific_handler = wow64_ntdll_export("__C_specific_handler");
    BOOLEAN (NTAPI * add_table)(PRUNTIME_FUNCTION, DWORD, DWORD64) =
        wow64_ntdll_export("RtlAddFunctionTable");
    DWORD count = (DWORD)(((uintptr_t)wow64_functions_end - (uintptr_t)wow64_functions_begin)
        / sizeof(RUNTIME_FUNCTION));
    if (!add_table(wow64_functions_begin, count, (uintptr_t)&__ImageBase))
        wow64_x86_failure("RtlAddFunctionTable", (NTSTATUS)0xc0000001u);
}
