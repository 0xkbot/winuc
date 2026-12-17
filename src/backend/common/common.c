/* common：见 common.h 与 docs/design/common.md。 */
#include "common.h"
#include "backend/trace/trace.h"
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunused-function"
#include "backend/runtime/runtime.h"
#pragma clang diagnostic pop
#include "backend/dispatch/api.h"
#include "common_int.h"

bool g_platform_wine;
DWORD g_page_size;
DWORD g_allocation_granularity;
DWORD g_context_size;
DWORD g_context_flags;
DWORD64 g_context_xstate;
HANDLE g_private_heap;
common_nt_t g_nt;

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
 * WoW64 x86 与项目固定 Wine 新 WoW64：mov eax,imm / mov edx,imm32 / call edx / ret n；Wine x64 见 docs/design/syscall.md），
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
    unsigned next = 0;
    g_nt.terminate_process = nt_stub(page, next++, ntdll, "NtTerminateProcess");
    g_nt.query_virtual_memory = nt_stub(page, next++, ntdll, "NtQueryVirtualMemory");
#if defined(_WIN64)
    g_nt.continue_context = nt_stub(page, next++, ntdll, "NtContinue");
#endif
    g_nt.raise_exception = nt_stub(page, next++, ntdll, "NtRaiseException");
    g_nt.write_file = nt_stub(page, next++, ntdll, "NtWriteFile");
    DWORD old = 0;
    if (!VirtualProtect(page, g_page_size, PAGE_EXECUTE_READ, &old))
        __fastfail(FAST_FAIL_FATAL_APP_EXIT);
}

/* ---------------------------------------------------------------- 完整地址与原生 NT 辅助调用 */

static gaddr_t ntdll32_base, ntdll64_base;
common_native_nt_t g_native_nt;
#if !defined(_WIN64)
typedef NTSTATUS (NTAPI *read_memory64_t)(HANDLE, uint64_t, void *, uint64_t, uint64_t *);
typedef NTSTATUS (NTAPI *query_process64_t)(HANDLE, ULONG, void *, ULONG, ULONG *);
static read_memory64_t read_memory64;
static HANDLE bootstrap_process;
uint16_t common_native_code_selector;
#endif

gaddr_t common_ntdll(bool code64)
{
    return code64 ? ntdll64_base : ntdll32_base;
}

/* 第 1 步尚未建立故障通道。 */
static void native_initial_read(void *destination, gaddr_t source, size_t size)
{
#if defined(_WIN64)
    common_copy_fault_t fault = {0};
    if (common_copy_guest((uintptr_t)destination, source, size, &fault))
        return;
    NTSTATUS status = fault.status;
#else
    NTSTATUS status = read_memory64(bootstrap_process, source, destination, size, NULL);
    if (status == 0)
        return;
#endif
    g_nt.terminate_process((HANDLE)-1, status);
    __fastfail(FAST_FAIL_FATAL_APP_EXIT);
}

#if !defined(_WIN64)
void common_bootstrap_read(void *destination, gaddr_t source, size_t size)
{
    common_errors_t saved = common_errors_save();
    NTSTATUS status = read_memory64(bootstrap_process, source, destination, size, NULL);
    common_errors_restore(saved);
    if (status != 0)
        common_failure_fatal(&(common_failure_t){.operation = "pe_export_read", .status = (uint32_t)status,
            .present = COMMON_FAILURE_ADDRESS | COMMON_FAILURE_SIZE, .address = source, .size = size});
}

void common_bootstrap_read_close(void)
{
    if (!CloseHandle(bootstrap_process))
        common_failure_fatal(&(common_failure_t){.operation = "CloseHandle", .status = GetLastError(),
            .reason = "bootstrap_process"});
}

static gaddr_t native_ntdll_base(HMODULE ntdll)
{
    query_process64_t query = (query_process64_t)GetProcAddress(ntdll, "NtWow64QueryInformationProcess64");
    if (query == NULL)
        __fastfail(FAST_FAIL_FATAL_APP_EXIT);
    uint64_t basic[6] = {0};
    NTSTATUS status = query((HANDLE)-1, 0, basic, sizeof(basic), NULL);
    if (status != 0) {
        g_nt.terminate_process((HANDLE)-1, status);
        __fastfail(FAST_FAIL_FATAL_APP_EXIT);
    }
    /* Windows11 23H2 22631及Wine11的PEB64/LDR布局；链表及映像仍归Windows所有。 */
    uint64_t loader = 0, current = 0;
    native_initial_read(&loader, basic[1] + 0x18, sizeof(loader));
    uint64_t head = loader + 0x10;
    native_initial_read(&current, head, sizeof(current));
    while (current != head) {
        uint8_t entry[0x68] = {0};
        native_initial_read(entry, current, sizeof(entry));
        uint16_t name_length = 0;
        uint64_t name_address = 0, base = 0;
        memcpy(&name_length, entry + 0x58, sizeof(name_length));
        memcpy(&name_address, entry + 0x60, sizeof(name_address));
        memcpy(&base, entry + 0x30, sizeof(base));
        if (name_length == 9 * sizeof(wchar_t)) {
            wchar_t name[10] = {0};
            native_initial_read(name, name_address, name_length);
            if (_wcsicmp(name, L"ntdll.dll") == 0)
                return base;
        }
        memcpy(&current, entry, sizeof(current));
    }
    __fastfail(FAST_FAIL_FATAL_APP_EXIT);
}
#endif

static void native_nt_init(void)
{
    HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
#if defined(_WIN64)
    ntdll64_base = (gaddr_t)(uintptr_t)ntdll;
#else
    ntdll32_base = (gaddr_t)(uintptr_t)ntdll;
    read_memory64 = (read_memory64_t)GetProcAddress(ntdll, "NtWow64ReadVirtualMemory64");
    if (read_memory64 == NULL)
        __fastfail(FAST_FAIL_FATAL_APP_EXIT);
    if (!DuplicateHandle(GetCurrentProcess(), GetCurrentProcess(), GetCurrentProcess(),
        &bootstrap_process, PROCESS_VM_READ, FALSE, 0)) {
        g_nt.terminate_process((HANDLE)-1, (NTSTATUS)GetLastError());
        __fastfail(FAST_FAIL_FATAL_APP_EXIT);
    }
    runtime_x86_platform_t platform = {0};
    runtime_x86_platform(&platform);
    common_native_code_selector = platform.code64.selector;
    ntdll64_base = native_ntdll_base(ntdll);
#endif
    BYTE *page = VirtualAlloc(NULL, g_page_size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (page == NULL)
        __fastfail(FAST_FAIL_FATAL_APP_EXIT);
    static const char *const names[] = {"NtQueryVirtualMemory", "NtAllocateVirtualMemory",
        "NtFreeVirtualMemory", "NtProtectVirtualMemory",
        "NtFlushInstructionCache", "NtCompareObjects", "NtWriteFile", "NtTerminateProcess", "NtQueryKey",
#if !defined(_WIN64)
        "NtContinue", "NtRaiseException",
#endif
    };
    gaddr_t *slots[] = {&g_native_nt.query, &g_native_nt.allocate, &g_native_nt.release,
        &g_native_nt.protect, &g_native_nt.flush,
        &g_native_nt.compare_objects, &g_native_nt.write_file, &g_native_nt.terminate_process,
        &g_native_nt.query_key,
#if !defined(_WIN64)
        &g_native_nt.continue_context, &g_native_nt.raise_exception,
#endif
    };
    for (unsigned i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
        gaddr_t source = 0;
        if (!pe_export_lookup_with_reader(ntdll64_base, names[i], &source, native_initial_read))
            __fastfail(FAST_FAIL_FATAL_APP_EXIT);
        BYTE *target = page + i * NT_STUB_BYTES;
        native_initial_read(target, source, NT_STUB_BYTES);
        *slots[i] = (gaddr_t)(uintptr_t)target;
    }
    DWORD previous = 0;
    if (!VirtualProtect(page, g_page_size, PAGE_EXECUTE_READ, &previous))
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

/* ---------------------------------------------------------------- 平台策略（第 3 步） */

void common_platform_init(void)
{
    common_errors_t saved = common_errors_save();
    g_platform_wine = GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "wine_get_version") != NULL;
    common_errors_restore(saved);
#if !defined(_WIN64)
    /* x86：启用 DEP、关闭 ATL thunk 仿真，不判定结果；使用项目提供的非 NX 兼容宿主。
     * Windows 与修补版 Wine 新 WoW64 的平台前提见 docs/design/exception.md#平台约束。 */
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
    native_nt_init();
    context_layout_init();
}
