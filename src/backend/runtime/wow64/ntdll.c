#include "native.h"
#include "backend/runtime/wow64/api/api.h"
#include "exception.h"
#include <stddef.h>

NTSTATUS (NTAPI *wow64_nt_query_vm)(HANDLE, PVOID, ULONG, PVOID, SIZE_T, PSIZE_T);
NTSTATUS (NTAPI *wow64_nt_allocate_vm)(HANDLE, PVOID *, ULONG_PTR, PSIZE_T, ULONG, ULONG);
NTSTATUS (NTAPI *wow64_nt_protect_vm)(HANDLE, PVOID *, PSIZE_T, ULONG, PULONG);
NTSTATUS (NTAPI *wow64_nt_free_vm)(HANDLE, PVOID *, PSIZE_T, ULONG);
NTSTATUS (NTAPI *wow64_nt_flush_icache)(HANDLE, PVOID, SIZE_T);
NTSTATUS (NTAPI *wow64_nt_write_file)(HANDLE, HANDLE, PIO_APC_ROUTINE, PVOID,
    PIO_STATUS_BLOCK, PVOID, ULONG, PLARGE_INTEGER, PULONG);
NTSTATUS (NTAPI *wow64_nt_terminate_process)(HANDLE, NTSTATUS);
BOOL (NTAPI *wow64_rtl_query_performance_counter)(LARGE_INTEGER *);
void (NTAPI *wow64_rtl_acquire_lock)(SRWLOCK *);
void (NTAPI *wow64_rtl_release_lock)(SRWLOCK *);
void * wow64_c_specific_handler;
void * wow64_chkstk;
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
    return NULL;
}

static void * ntdll_find_export(const char *name)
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
    return NULL;
}

void * wow64_ntdll_export(const char * name)
{
    void *address = ntdll_find_export(name);
    if (!address) wow64_native_failure_status(name, (NTSTATUS)0xc0000139u);
    return address;
}

/* These entries let later failures write and terminate on the AMD64 frame. */
static const char * ntdll_bind_diagnostics(void)
{
    const char *operation = "__chkstk";
    wow64_chkstk = ntdll_find_export(operation);
    if (!wow64_chkstk) return operation;
    operation = "NtWriteFile";
    wow64_nt_write_file = ntdll_find_export(operation);
    if (!wow64_nt_write_file) return operation;
    operation = "NtTerminateProcess";
    wow64_nt_terminate_process = ntdll_find_export(operation);
    return wow64_nt_terminate_process ? NULL : operation;
}

static void ntdll_init(void)
{
    wow64_nt_query_vm = wow64_ntdll_export("NtQueryVirtualMemory");
    wow64_nt_allocate_vm = wow64_ntdll_export("NtAllocateVirtualMemory");
    wow64_nt_protect_vm = wow64_ntdll_export("NtProtectVirtualMemory");
    wow64_nt_free_vm = wow64_ntdll_export("NtFreeVirtualMemory");
    wow64_nt_flush_icache = wow64_ntdll_export("NtFlushInstructionCache");
    wow64_rtl_acquire_lock = wow64_ntdll_export("RtlAcquireSRWLockExclusive");
    wow64_rtl_release_lock = wow64_ntdll_export("RtlReleaseSRWLockExclusive");
    wow64_rtl_query_performance_counter = wow64_ntdll_export("RtlQueryPerformanceCounter");
    wow64_c_specific_handler = wow64_ntdll_export("__C_specific_handler");
    BOOLEAN (NTAPI * add_table)(PRUNTIME_FUNCTION, DWORD, DWORD64) =
        wow64_ntdll_export("RtlAddFunctionTable");
    DWORD count = (DWORD)(((uintptr_t)wow64_functions_end - (uintptr_t)wow64_functions_begin)
        / sizeof(RUNTIME_FUNCTION));
    if (!add_table(wow64_functions_begin, count, (uintptr_t)&__ImageBase))
        wow64_native_failure_status("RtlAddFunctionTable", (NTSTATUS)0xc0000001u);
}

NTSTATUS wow64_native_init(uint32_t context_offset, uint32_t nx_cpu_offset, uint32_t nx_flags_offset,
    uint64_t xstate, runtime_cpu_segment_t * amd64_code, uint64_t *failed_operation)
{
    native_ntdll = ntdll_base();
    if (!native_ntdll) {
        *failed_operation = (uintptr_t)"locate x64 ntdll";
        return (NTSTATUS)0xc0000135u;
    }
    const char *operation = ntdll_bind_diagnostics();
    if (operation) {
        *failed_operation = (uintptr_t)operation;
        return (NTSTATUS)0xc0000139u;
    }
    ntdll_init();
    wow64_native_region_init();
    wow64_exception_init();
    wow64_native_context_initialize(context_offset, nx_cpu_offset, nx_flags_offset, xstate, amd64_code);
    wow64_native_memory_handler_init();
    wow64_native_api_initialize();
    return 0;
}
