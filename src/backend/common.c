/* common：见 common.h 与 docs/common.md。 */
#include "common.h"
#include "backend/trace/trace.h"

size_t g_page_size;
size_t g_allocation_granularity;
DWORD g_context_size;
DWORD g_context_flags;
DWORD64 g_context_xstate;
HANDLE g_private_heap;
common_nt_t g_nt;

/* ---------------------------------------------------------------- 错误值 */

/* 当前 TEB（WoW64 x86 为 TEB32）中两个错误值的偏移，与 runtime.md 真实地址访存模型的偏移表一致。 */
#if defined(_WIN64)
enum { TEB_LAST_ERROR = 0x68, TEB_LAST_STATUS = 0x1250 };
#else
enum { TEB_LAST_ERROR = 0x34, TEB_LAST_STATUS = 0xBF4 };
#endif

common_errors_t common_errors_save(void)
{
    BYTE *teb = (BYTE *)NtCurrentTeb();
    common_errors_t saved = {
        .last_error = *(volatile DWORD *)(teb + TEB_LAST_ERROR),
        .last_status = *(volatile NTSTATUS *)(teb + TEB_LAST_STATUS),
    };
    return saved;
}

void common_errors_restore(common_errors_t saved)
{
    BYTE *teb = (BYTE *)NtCurrentTeb();
    *(volatile DWORD *)(teb + TEB_LAST_ERROR) = saved.last_error;
    *(volatile NTSTATUS *)(teb + TEB_LAST_STATUS) = saved.last_status;
}

/* ---------------------------------------------------------------- 致命终止 */

/* 固定单行构造：局部缓冲，逐位写入，不用 CRT / 堆。行长上界：静态名与 reason 各按 96 字节截断。 */
typedef struct fault_line {
    char text[512];
    size_t length;
} fault_line_t;

static void fault_text(fault_line_t *line, const char *text)
{
    for (size_t i = 0; text[i] != '\0' && i < 96; i++)
        line->text[line->length++] = text[i];
}

static void fault_hex(fault_line_t *line, uint64_t value)
{
    static const char digits[] = "0123456789abcdef";
    line->text[line->length++] = '0';
    line->text[line->length++] = 'x';
    for (int shift = 60; shift >= 0; shift -= 4)
        line->text[line->length++] = digits[(value >> shift) & 0xF];
}

static void fault_field(fault_line_t *line, const char *name, uint64_t value)
{
    fault_text(line, name);
    fault_hex(line, value);
}

void common_failure_record(const common_failure_t *failure)
{
    common_errors_t saved = common_errors_save();
    fault_line_t line;
    line.length = 0;
    fault_text(&line, "runtime_failure operation=");
    fault_text(&line, failure->operation);
    fault_field(&line, " status=", (uint32_t)failure->status);
    if (failure->reason != NULL) {
        fault_text(&line, " reason=");
        fault_text(&line, failure->reason);
    }
    if (failure->present & COMMON_FAILURE_PC)
        fault_field(&line, " pc=", failure->pc);
    if (failure->present & COMMON_FAILURE_SP)
        fault_field(&line, " sp=", failure->sp);
    if (failure->present & COMMON_FAILURE_ADDRESS)
        fault_field(&line, " address=", failure->address);
    if (failure->present & COMMON_FAILURE_SIZE)
        fault_field(&line, " size=", failure->size);
    if (failure->present & COMMON_FAILURE_TRANSFERRED)
        fault_field(&line, " transferred=", failure->transferred);
    line.text[line.length++] = '\n';
    trace_runtime_fault(line.text, line.length);
    common_errors_restore(saved);
}

__declspec(noreturn) void common_failure_fatal(const common_failure_t *failure)
{
    common_failure_record(failure);
    g_nt.terminate_process((HANDLE)-1, (NTSTATUS)0xC0000001L); /* 诊断状态不作为进程退出状态。 */
    __fastfail(FAST_FAIL_FATAL_APP_EXIT); /* NtTerminateProcess(-1) 不返回；此行只为满足 noreturn。 */
}

/* ---------------------------------------------------------------- 私有堆 */

void *common_alloc(size_t size)
{
    common_errors_t saved = common_errors_save();
    void *p = HeapAlloc(g_private_heap, HEAP_ZERO_MEMORY, size);
    if (p == NULL)
        common_failure_fatal(&(common_failure_t){.operation = "HeapAlloc", .status = (uint32_t)STATUS_NO_MEMORY});
    common_errors_restore(saved);
    return p;
}

void common_free(void *p)
{
    common_errors_t saved = common_errors_save();
    HeapFree(g_private_heap, 0, p);
    common_errors_restore(saved);
}

/* ---------------------------------------------------------------- 私有 NT 入口 */

/* 每个私有存根复制 ntdll 导出入口起的固定字节数。各平台存根只含绝对引用与存根内短跳转
 * （Windows x64：mov r10,rcx / mov eax,imm / test [7FFE0308] / jne / syscall / ret / int 2e / ret；
 * WoW64 x86 与 Wine 11 新 WoW64：mov eax,imm / mov edx,imm32 / call edx / ret n；Wine x64 见 docs/syscall.md），
 * 复制后在私有页原样执行。超出存根本体的尾部字节不会被执行。 */
enum { NT_STUB_BYTES = 64 };

static void *nt_stub(BYTE *page, unsigned index, HMODULE ntdll, const char *name)
{
    BYTE *source = (BYTE *)GetProcAddress(ntdll, name);
    if (source == NULL)
        __fastfail(FAST_FAIL_FATAL_APP_EXIT);
    BYTE *stub = page + index * NT_STUB_BYTES;
    for (unsigned i = 0; i < NT_STUB_BYTES; i++)
        stub[i] = source[i];
    return stub;
}

static void nt_init(void)
{
    HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
    BYTE *page = VirtualAlloc(NULL, g_page_size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (page == NULL)
        __fastfail(FAST_FAIL_FATAL_APP_EXIT); /* 终止存根尚未建立：第 1 步没有记录目的地与私有终止路径。 */
    /* 全部存根写入完成并授予执行权限后，私有终止入口才可用。 */
    g_nt.terminate_process = nt_stub(page, 0, ntdll, "NtTerminateProcess");
    g_nt.query_virtual_memory = nt_stub(page, 1, ntdll, "NtQueryVirtualMemory");
    g_nt.continue_context = nt_stub(page, 2, ntdll, "NtContinue");
    g_nt.raise_exception = nt_stub(page, 3, ntdll, "NtRaiseException");
    g_nt.compare_objects = nt_stub(page, 4, ntdll, "NtCompareObjects");
    g_nt.protect_virtual_memory = nt_stub(page, 5, ntdll, "NtProtectVirtualMemory");
    g_nt.write_file = nt_stub(page, 6, ntdll, "NtWriteFile");
    DWORD old = 0;
    if (!VirtualProtect(page, g_page_size, PAGE_EXECUTE_READ, &old))
        __fastfail(FAST_FAIL_FATAL_APP_EXIT);
}

/* ---------------------------------------------------------------- CONTEXT 布局 */

/* 只记录系统 API 给出的完整容量；不解释 CONTEXT_EX 或压缩 XSTATE 的内部布局。 */
static void context_layout_init(void)
{
    common_errors_t saved = common_errors_save();
    g_context_xstate = GetEnabledXStateFeatures() & (XSTATE_MASK_LEGACY | XSTATE_MASK_AVX);
    g_context_flags = CONTEXT_CONTROL | CONTEXT_INTEGER | CONTEXT_SEGMENTS | CONTEXT_XSTATE;
#if defined(_WIN64)
    g_context_flags |= CONTEXT_FLOATING_POINT;
#else
    g_context_flags |= CONTEXT_EXTENDED_REGISTERS;
#endif
    DWORD length = 0;
    if (!InitializeContext2(NULL, g_context_flags | CONTEXT_FLOATING_POINT | CONTEXT_DEBUG_REGISTERS,
                            NULL, &length, g_context_xstate) && GetLastError() != ERROR_INSUFFICIENT_BUFFER) {
        g_nt.terminate_process((HANDLE)-1, (NTSTATUS)GetLastError());
        __fastfail(FAST_FAIL_FATAL_APP_EXIT);
    }
    g_context_size = length;
    common_errors_restore(saved);
}

CONTEXT *common_context_init(void *storage)
{
    common_errors_t saved = common_errors_save();
    DWORD length = g_context_size;
    CONTEXT *context = NULL;
    if (!InitializeContext2(storage, g_context_flags | CONTEXT_FLOATING_POINT | CONTEXT_DEBUG_REGISTERS,
                            &context, &length, g_context_xstate))
        common_failure_fatal(&(common_failure_t){.operation = "InitializeContext2", .status = GetLastError()});
    common_errors_restore(saved);
    return context;
}

/* ---------------------------------------------------------------- 访存与对象 */

NTSTATUS common_query_memory(const void *address, MEMORY_BASIC_INFORMATION *info)
{
    SIZE_T returned = 0;
    return g_nt.query_virtual_memory((HANDLE)-1, (PVOID)address, MemoryBasicInformation, info,
                                     sizeof(*info), &returned);
}

static bool page_readable(const MEMORY_BASIC_INFORMATION *info)
{
    if (info->State != MEM_COMMIT || (info->Protect & (PAGE_GUARD | PAGE_NOACCESS)) != 0)
        return false;
    DWORD access = info->Protect & 0xFF;
    return access == PAGE_READONLY || access == PAGE_READWRITE || access == PAGE_WRITECOPY ||
           access == PAGE_EXECUTE_READ || access == PAGE_EXECUTE_READWRITE || access == PAGE_EXECUTE_WRITECOPY;
}

bool common_observe_read(void *destination, const void *source, size_t size)
{
    common_errors_t saved = common_errors_save();
    /* 页面查询只用于不消费 guard 的观察语义；实际读取是本进程拷贝。 */
    uintptr_t page = (uintptr_t)source & ~(uintptr_t)(g_page_size - 1);
    uintptr_t end = (uintptr_t)source + size;
    while (page < end) {
        MEMORY_BASIC_INFORMATION info;
        if (common_query_memory((const void *)page, &info) != 0 || !page_readable(&info)) {
            common_errors_restore(saved);
            return false;
        }
        uintptr_t region_end = (uintptr_t)info.BaseAddress + info.RegionSize;
        page = region_end;
    }
    __try {
        memcpy(destination, source, size);
    } __except (GetExceptionCode() == EXCEPTION_ACCESS_VIOLATION || GetExceptionCode() == EXCEPTION_IN_PAGE_ERROR
                    ? EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH) {
        common_errors_restore(saved);
        return false;
    }
    common_errors_restore(saved);
    return true;
}

/* Only a failed copy needed for our own handoff/effect reaches this filter. */
static LONG required_memory_fault(EXCEPTION_POINTERS *exception, size_t size)
{
    const EXCEPTION_RECORD *record = exception->ExceptionRecord;
    if (record->ExceptionCode != EXCEPTION_ACCESS_VIOLATION &&
        record->ExceptionCode != EXCEPTION_IN_PAGE_ERROR &&
        record->ExceptionCode != STATUS_GUARD_PAGE_VIOLATION)
        return EXCEPTION_CONTINUE_SEARCH;
    common_failure_fatal(&(common_failure_t){.operation = "memory_copy", .status = record->ExceptionCode,
        .present = COMMON_FAILURE_ADDRESS | COMMON_FAILURE_SIZE,
        .address = (gaddr_t)record->ExceptionInformation[1], .size = size});
}

void common_copy_required(void *destination, const void *source, size_t size)
{
    __try {
        memcpy(destination, source, size);
    } __except (required_memory_fault(GetExceptionInformation(), size)) {
        __builtin_unreachable(); /* The recognized memory fault terminates in the filter. */
    }
}

bool common_same_object(HANDLE first, HANDLE second)
{
    return g_nt.compare_objects(first, second) == 0;
}

/* ---------------------------------------------------------------- 平台策略（第 3 步） */

void common_platform_init(void)
{
#if !defined(_WIN64)
    /* x86：启用 DEP、关闭 ATL thunk 仿真，不判定结果。本项目提供的非 NX 兼容宿主上设置后执行标志为 0x3D；
     * Windows 与 Wine 11 新 WoW64 的实际平台前提见 docs/exception.md#平台约束。 */
    SetProcessDEPPolicy(PROCESS_DEP_ENABLE | PROCESS_DEP_DISABLE_ATL_THUNK_EMULATION);
#endif
    PROCESS_MITIGATION_USER_SHADOW_STACK_POLICY shadow;
    ZeroMemory(&shadow, sizeof(shadow));
    if (!GetProcessMitigationPolicy(GetCurrentProcess(), ProcessUserShadowStackPolicy, &shadow, sizeof(shadow)))
        common_failure_fatal(&(common_failure_t){.operation = "GetProcessMitigationPolicy", .status = GetLastError()});
    if (shadow.EnableUserShadowStack)
        common_failure_fatal(&(common_failure_t){.operation = "GetProcessMitigationPolicy", .status = 1, .reason = "user_shadow_stack_enabled"});
}

/* ---------------------------------------------------------------- 初始化 */

/* 基础资源先于 trace；平台策略由 runtime 在 trace 初始化后调用。 */
void common_init(void)
{
    /* 1 common */
    SYSTEM_INFO system;
    ZeroMemory(&system, sizeof(system));
    GetSystemInfo(&system);
    g_page_size = system.dwPageSize;
    g_allocation_granularity = system.dwAllocationGranularity;
    nt_init();
    g_private_heap = HeapCreate(0, 0, 0);
    if (g_private_heap == NULL) {
        g_nt.terminate_process((HANDLE)-1, (NTSTATUS)GetLastError());
        __fastfail(FAST_FAIL_FATAL_APP_EXIT);
    }
    context_layout_init();
}
