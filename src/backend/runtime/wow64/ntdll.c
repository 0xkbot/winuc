#include "backend/common/pe_exports.h"
#include "backend/runtime/wow64/api/api.h"
#include "exception.h"
#include <stddef.h>
#include "backend/runtime/context/state.h"
#include "backend/runtime/wow64/common.h"
#include "backend/runtime/wow64/context/native.h"
#include "backend/runtime/wow64/memory/memory.h"
#include "backend/runtime/wow64/memory/region.h"
#include "backend/runtime/wow64/ntdll.h"

NTSTATUS (NTAPI *wow64_amd64_nt_query_vm)(HANDLE, PVOID, ULONG, PVOID, SIZE_T, PSIZE_T);
NTSTATUS (NTAPI *wow64_amd64_nt_allocate_vm)(HANDLE, PVOID *, ULONG_PTR, PSIZE_T, ULONG, ULONG);
NTSTATUS (NTAPI *wow64_amd64_nt_protect_vm)(HANDLE, PVOID *, PSIZE_T, ULONG, PULONG);
NTSTATUS (NTAPI *wow64_amd64_nt_free_vm)(HANDLE, PVOID *, PSIZE_T, ULONG);
NTSTATUS (NTAPI *wow64_amd64_nt_flush_icache)(HANDLE, PVOID, SIZE_T);
NTSTATUS (NTAPI *wow64_amd64_nt_write_file)(HANDLE, HANDLE, PIO_APC_ROUTINE, PVOID,
    PIO_STATUS_BLOCK, PVOID, ULONG, PLARGE_INTEGER, PULONG);
NTSTATUS (NTAPI *wow64_amd64_nt_terminate_process)(HANDLE, NTSTATUS);
void (NTAPI *wow64_amd64_rtl_raise_status)(NTSTATUS);
BOOL (NTAPI *wow64_amd64_rtl_query_performance_counter)(LARGE_INTEGER *);
void (NTAPI *wow64_amd64_rtl_acquire_lock)(SRWLOCK *);
void (NTAPI *wow64_amd64_rtl_release_lock)(SRWLOCK *);
void * wow64_amd64_c_specific_handler;
void * wow64_amd64_chkstk;
static const BYTE * native_ntdll;

/**
 * @brief 取得已绑定的 AMD64 ntdll 映像基址。
 * @return 系统装载器持有的进程期映像地址。
 */
const BYTE * wow64_amd64_ntdll_image(void)
{
    return native_ntdll;
}

extern const char __ImageBase;
extern RUNTIME_FUNCTION wow64_functions_begin[];
extern RUNTIME_FUNCTION wow64_functions_end[];

/**
 * @brief 从 AMD64 PEB 的已装载模块链定位本进程 ntdll。
 * @return 系统持有的映像基址，链中未找到时为空。
 */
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

/**
 * @brief 在已绑定的 AMD64 ntdll 映像中查询直接导出。
 * @param name 导出名称。
 * @return 借用的导出地址，未命中时为空。
 */
static void * ntdll_find_export(const char *name)
{
    pe_exports_t exports = pe_exports_open(native_ntdll);
    return (void *)pe_export_find_direct(&exports, name);
}

/**
 * @brief 借用已绑定的本进程 AMD64 ntdll 直接导出，缺失时按后端致命失败处理。
 * @param name 导出名称。
 * @return 进程期有效的导出地址。
 */
void * wow64_amd64_ntdll_export(const char * name)
{
    void *address = ntdll_find_export(name);
    if (!address) wow64_amd64_failure_status(name, (NTSTATUS)0xc0000139u);
    return address;
}

/**
 * @brief 优先绑定 AMD64 栈探测、诊断写入及进程终止入口。
 * @return 首个绑定失败的入口名称，全部成功时为空。
 */
static const char * ntdll_bind_diagnostics(void)
{
    const char *operation = "__chkstk";
    wow64_amd64_chkstk = ntdll_find_export(operation);
    if (!wow64_amd64_chkstk) return operation;
    operation = "NtWriteFile";
    wow64_amd64_nt_write_file = ntdll_find_export(operation);
    if (!wow64_amd64_nt_write_file) return operation;
    operation = "NtTerminateProcess";
    wow64_amd64_nt_terminate_process = ntdll_find_export(operation);
    return wow64_amd64_nt_terminate_process ? NULL : operation;
}

/** @brief 绑定 AMD64 系统资源入口并登记承载对象中的本机展开表。 */
static void ntdll_init(void)
{
    wow64_amd64_nt_query_vm = wow64_amd64_ntdll_export("NtQueryVirtualMemory");
    wow64_amd64_nt_allocate_vm = wow64_amd64_ntdll_export("NtAllocateVirtualMemory");
    wow64_amd64_nt_protect_vm = wow64_amd64_ntdll_export("NtProtectVirtualMemory");
    wow64_amd64_nt_free_vm = wow64_amd64_ntdll_export("NtFreeVirtualMemory");
    wow64_amd64_nt_flush_icache = wow64_amd64_ntdll_export("NtFlushInstructionCache");
    wow64_amd64_rtl_acquire_lock = wow64_amd64_ntdll_export("RtlAcquireSRWLockExclusive");
    wow64_amd64_rtl_release_lock = wow64_amd64_ntdll_export("RtlReleaseSRWLockExclusive");
    wow64_amd64_rtl_query_performance_counter = wow64_amd64_ntdll_export("RtlQueryPerformanceCounter");
    wow64_amd64_c_specific_handler = wow64_amd64_ntdll_export("__C_specific_handler");
    BOOLEAN (NTAPI * add_table)(PRUNTIME_FUNCTION, DWORD, DWORD64) =
        wow64_amd64_ntdll_export("RtlAddFunctionTable");
    DWORD count = (DWORD)(((uintptr_t)wow64_functions_end - (uintptr_t)wow64_functions_begin)
        / sizeof(RUNTIME_FUNCTION));
    if (!add_table(wow64_functions_begin, count, (uintptr_t)&__ImageBase))
        wow64_amd64_failure_status("RtlAddFunctionTable", (NTSTATUS)0xc0000001u);
    wow64_amd64_rtl_raise_status = wow64_amd64_ntdll_export("RtlRaiseStatus");
}

/**
 * @brief 绑定已装载的 AMD64 ntdll，登记展开表并初始化原生模块。
 * @param context_offset PE32 模块 TLS 中 AMD64 配对环境槽的字节偏移。
 * @param nx_cpu_offset TLS 中首次 NX 的 CPU 现场字节偏移。
 * @param nx_flags_offset TLS 中首次 NX 的有效组字节偏移。
 * @param xstate GUEST 扩展 CPU 状态掩码。
 * @param amd64_code 接收实际 AMD64 代码段描述。
 * @param failed_operation 早期失败时接收静态诊断文本地址。
 * @return AMD64 初始化状态。
 */
NTSTATUS wow64_amd64_init(uint32_t context_offset, uint32_t nx_cpu_offset, uint32_t nx_flags_offset,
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
    wow64_amd64_region_init();
    wow64_amd64_exception_init();
    wow64_amd64_context_init(context_offset, nx_cpu_offset, nx_flags_offset, xstate, amd64_code);
    wow64_amd64_memory_handler_init();
    wow64_amd64_api_init();
    return 0;
}
