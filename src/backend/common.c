/* common：见 common.h 与 docs/common.md。 */
#include "common.h"
#include "backend/trace/trace.h"
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunused-function"
#include "backend/runtime/runtime.h"
#pragma clang diagnostic pop
#include "backend/dispatch/api.h"
#include "common_int.h"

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

void common_failure_record(const common_failure_t *failure)
{
    common_errors_t saved = common_errors_save();
    common_fault_line_t line = {0};
    common_failure_format(&line, failure);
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

/* ---------------------------------------------------------------- 完整地址与原生 NT 辅助调用 */

static gaddr_t ntdll32_base, ntdll64_base;
#if defined(_WIN64)
typedef NTSTATUS (NTAPI *native_read_t)(HANDLE, const void *, void *, SIZE_T, SIZE_T *);
static native_read_t native_read;
#endif
common_native_nt_t g_native_nt;
#if !defined(_WIN64)
typedef NTSTATUS (NTAPI *read_memory64_t)(HANDLE, uint64_t, void *, uint64_t, uint64_t *);
typedef NTSTATUS (NTAPI *query_process64_t)(HANDLE, ULONG, void *, ULONG, ULONG *);
static read_memory64_t read_memory64;
static HANDLE read_process;
static uint16_t native_code_selector;
typedef struct native_call {
    uint64_t target, arguments[17];
    uint16_t selector;
} native_call_t;
uint64_t common_native_call64_asm(const native_call_t *call);
#endif

uint64_t common_native_call64(gaddr_t target, const uint64_t arguments[17])
{
#if defined(_WIN64)
    typedef uint64_t (*native_call_t)(uint64_t, uint64_t, uint64_t, uint64_t,
        uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
        uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t);
    native_call_t call = (native_call_t)(uintptr_t)target;
    return call(arguments[0], arguments[1], arguments[2], arguments[3], arguments[4],
        arguments[5], arguments[6], arguments[7], arguments[8], arguments[9],
        arguments[10], arguments[11], arguments[12], arguments[13], arguments[14],
        arguments[15], arguments[16]);
#else
    native_call_t call = {.target = target, .selector = native_code_selector};
    memcpy(call.arguments, arguments, sizeof(call.arguments));
    return common_native_call64_asm(&call);
#endif
}

gaddr_t common_ntdll(bool code64)
{
    return code64 ? ntdll64_base : ntdll32_base;
}

#if !defined(_WIN64)
/* 第1步尚未建立故障通道。这里只消费本次系统读取的真实状态。 */
static void native_initial_read(void *destination, gaddr_t source, size_t size)
{
    uint64_t done = 0;
    NTSTATUS status = read_memory64(read_process, source, destination, size, &done);
    if (status != 0 || done != size) {
        g_nt.terminate_process((HANDLE)-1, status != 0 ? status : (NTSTATUS)0x8000000dL);
        __fastfail(FAST_FAIL_FATAL_APP_EXIT);
    }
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
    native_read = (native_read_t)GetProcAddress(ntdll, "NtReadVirtualMemory");
    if (native_read == NULL)
        __fastfail(FAST_FAIL_FATAL_APP_EXIT);
#else
    ntdll32_base = (gaddr_t)(uintptr_t)ntdll;
    read_memory64 = (read_memory64_t)GetProcAddress(ntdll, "NtWow64ReadVirtualMemory64");
    if (read_memory64 == NULL)
        __fastfail(FAST_FAIL_FATAL_APP_EXIT);
    if (!DuplicateHandle(GetCurrentProcess(), GetCurrentProcess(), GetCurrentProcess(),
        &read_process, PROCESS_VM_READ, FALSE, 0)) {
        g_nt.terminate_process((HANDLE)-1, (NTSTATUS)GetLastError());
        __fastfail(FAST_FAIL_FATAL_APP_EXIT);
    }
    runtime_x86_platform_t platform = {0};
    runtime_x86_platform(&platform);
    native_code_selector = platform.code64.selector;
    ntdll64_base = native_ntdll_base(ntdll);
#endif
    BYTE *page = VirtualAlloc(NULL, g_page_size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (page == NULL)
        __fastfail(FAST_FAIL_FATAL_APP_EXIT);
    static const char *const names[] = {"NtQueryVirtualMemory", "NtAllocateVirtualMemory",
        "NtFreeVirtualMemory", "NtProtectVirtualMemory", "NtReadVirtualMemory", "NtWriteVirtualMemory",
        "NtFlushInstructionCache", "NtCompareObjects", "NtWriteFile", "NtTerminateProcess", "NtQueryKey"};
    gaddr_t *slots[] = {&g_native_nt.query, &g_native_nt.allocate, &g_native_nt.release,
        &g_native_nt.protect, &g_native_nt.read, &g_native_nt.write, &g_native_nt.flush,
        &g_native_nt.compare_objects, &g_native_nt.write_file, &g_native_nt.terminate_process,
        &g_native_nt.query_key};
    for (unsigned i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
        gaddr_t source = 0;
        if (!pe_export_lookup(ntdll64_base, names[i], &source))
            __fastfail(FAST_FAIL_FATAL_APP_EXIT);
        BYTE *target = page + i * NT_STUB_BYTES;
#if defined(_WIN64)
        memcpy(target, (const void *)(uintptr_t)source, NT_STUB_BYTES);
#else
        native_initial_read(target, source, NT_STUB_BYTES);
#endif
        *slots[i] = (gaddr_t)(uintptr_t)target;
    }
#if !defined(_WIN64)
    /* 后端观察读取不经guest可修改的原NtWow64入口。与g_nt使用相同的私有存根契约。 */
    read_memory64 = (read_memory64_t)nt_stub(page, sizeof(names) / sizeof(names[0]), ntdll, "NtWow64ReadVirtualMemory64");
#endif
    DWORD previous = 0;
    if (!VirtualProtect(page, g_page_size, PAGE_EXECUTE_READ, &previous))
        __fastfail(FAST_FAIL_FATAL_APP_EXIT);
#if defined(_WIN64)
    native_read = (native_read_t)(uintptr_t)g_native_nt.read;
#endif
}

NTSTATUS common_query_guest(gaddr_t address, MEMORY_BASIC_INFORMATION64 *info)
{
    common_errors_t saved = common_errors_save();
    uint64_t returned = 0;
    const uint64_t arguments[17] = {UINT64_MAX, address, MemoryBasicInformation,
        (uintptr_t)info, sizeof(*info), (uintptr_t)&returned};
    NTSTATUS status = (NTSTATUS)common_native_call64(g_native_nt.query, arguments);
    common_errors_restore(saved);
    return status;
}

NTSTATUS common_allocate_guest(gaddr_t *address, uint64_t *size, ULONG type, ULONG protection)
{
    common_errors_t saved = common_errors_save();
    const uint64_t arguments[17] = {UINT64_MAX, (uintptr_t)address, 0, (uintptr_t)size, type, protection};
    NTSTATUS status = (NTSTATUS)common_native_call64(g_native_nt.allocate, arguments);
    common_errors_restore(saved);
    return status;
}

NTSTATUS common_free_guest(gaddr_t *address, uint64_t *size, ULONG type)
{
    common_errors_t saved = common_errors_save();
    const uint64_t arguments[17] = {UINT64_MAX, (uintptr_t)address, (uintptr_t)size, type};
    NTSTATUS status = (NTSTATUS)common_native_call64(g_native_nt.release, arguments);
    common_errors_restore(saved);
    return status;
}

NTSTATUS common_protect_guest(gaddr_t *address, uint64_t *size, ULONG protection, ULONG *previous)
{
    common_errors_t saved = common_errors_save();
    const uint64_t arguments[17] = {UINT64_MAX, (uintptr_t)address, (uintptr_t)size,
        protection, (uintptr_t)previous};
    NTSTATUS status = (NTSTATUS)common_native_call64(g_native_nt.protect, arguments);
    common_errors_restore(saved);
    return status;
}

NTSTATUS common_read_guest(gaddr_t address, void *bytes, size_t size, size_t *done)
{
    common_errors_t saved = common_errors_save();
    uint64_t completed = 0;
#if defined(_WIN64)
    SIZE_T copied = 0;
    NTSTATUS status = native_read((HANDLE)-1, (const void *)(uintptr_t)address, bytes, size, &copied);
    completed = copied;
#else
    NTSTATUS status = read_memory64(read_process, address, bytes, size, &completed);
#endif
    *done = (size_t)completed;
    common_errors_restore(saved);
    return status;
}

#if !defined(_WIN64)
/* Wine11 kernelbase!WriteProcessMemory使用的NtProtectVirtualMemory修饰位，SDK未公开该名称。 */
enum { NATIVE_PAGE_ENCLAVE_NO_CHANGE = 0x20000000u };

/* 完整地址的WPM转换。查询决定执行页所需的权限转换，不先尝试失败再改变行为。 */
static NTSTATUS native_write_guest(gaddr_t address, const void *bytes, size_t size, uint64_t *done)
{
    MEMORY_BASIC_INFORMATION64 info = {0};
    NTSTATUS status = common_query_guest(address, &info);
    if (status != 0)
        return status;
    DWORD protection = info.Protect & ~(PAGE_GUARD | PAGE_NOCACHE);
    bool temporary = protection == PAGE_EXECUTE || protection == PAGE_EXECUTE_READ;
    gaddr_t base = address & ~(gaddr_t)(g_page_size - 1);
    uint64_t length = (address - base + size + g_page_size - 1) & ~(uint64_t)(g_page_size - 1);
    ULONG previous = 0;
    if (temporary) {
        uint64_t available = info.BaseAddress + info.RegionSize - base;
        if (length > available)
            length = available;
        ULONG writable = (info.Type == MEM_PRIVATE ? PAGE_EXECUTE_READWRITE : PAGE_EXECUTE_WRITECOPY) |
            PAGE_TARGETS_NO_UPDATE | NATIVE_PAGE_ENCLAVE_NO_CHANGE;
        status = common_protect_guest(&base, &length, writable, &previous);
        if (status != 0)
            return status;
    }
    const uint64_t arguments[17] = {UINT64_MAX, address, (uintptr_t)bytes, size, (uintptr_t)done};
    status = (NTSTATUS)common_native_call64(g_native_nt.write, arguments);
    if (status == 0) {
        const uint64_t flush[17] = {UINT64_MAX, address, size};
        common_native_call64(g_native_nt.flush, flush);
    }
    if (temporary) {
        ULONG ignored = 0;
        NTSTATUS restored = common_protect_guest(&base, &length,
            previous | PAGE_TARGETS_NO_UPDATE | NATIVE_PAGE_ENCLAVE_NO_CHANGE, &ignored);
        if (restored != 0)
            common_failure_fatal(&(common_failure_t){.operation = "NtProtectVirtualMemory",
                .status = (uint32_t)restored, .reason = "write_process_memory_restore",
                .present = COMMON_FAILURE_ADDRESS | COMMON_FAILURE_SIZE,
                .address = base, .size = length});
    }
    return status;
}
#endif

NTSTATUS common_write_guest(gaddr_t address, const void *bytes, size_t size, size_t *done)
{
    common_errors_t saved = common_errors_save();
    uint64_t completed = 0;
    NTSTATUS status = 0;
#if defined(_WIN64)
    {
        SIZE_T copied = 0;
        BOOL success = WriteProcessMemory(GetCurrentProcess(), (void *)(uintptr_t)address, bytes, size, &copied);
        completed = copied;
        status = success ? 0 : common_errors_save().last_status;
    }
#else
    if (address <= UINT32_MAX && size <= UINT32_MAX - address + 1) {
        SIZE_T copied = 0;
        BOOL success = WriteProcessMemory(GetCurrentProcess(), (void *)(uintptr_t)address, bytes, size, &copied);
        completed = copied;
        status = success ? 0 : common_errors_save().last_status;
    } else {
        status = native_write_guest(address, bytes, size, &completed);
    }
#endif
    *done = (size_t)completed;
    common_errors_restore(saved);
    return status;
}

bool common_observe_read_guest(void *destination, uint64_t source, size_t size)
{
    common_errors_t saved = common_errors_save();
    gaddr_t current = source;
    uint64_t remaining = size;
    while (remaining != 0) {
        MEMORY_BASIC_INFORMATION64 info = {0};
        if (common_query_guest(current, &info) != 0 || info.State != MEM_COMMIT ||
            (info.Protect & (PAGE_GUARD | PAGE_NOACCESS)) != 0) {
            common_errors_restore(saved);
            return false;
        }
        uint64_t available = info.BaseAddress + info.RegionSize - current;
        uint64_t step = remaining < available ? remaining : available;
        current += step;
        remaining -= step;
    }
    size_t done = 0;
    bool success = common_read_guest(source, destination, size, &done) == 0 && done == size;
    common_errors_restore(saved);
    return success;
}

void common_copy_from_guest_required(void *destination, gaddr_t source, size_t size)
{
    size_t done = 0;
    NTSTATUS status = common_read_guest(source, destination, size, &done);
    if (status != 0 || done != size)
        common_failure_fatal(&(common_failure_t){.operation = "memory_copy", .status = (uint32_t)status,
            .present = COMMON_FAILURE_ADDRESS | COMMON_FAILURE_SIZE | COMMON_FAILURE_TRANSFERRED,
            .address = source, .size = size, .transferred = done});
}

void common_copy_to_guest_required(gaddr_t destination, const void *source, size_t size)
{
    size_t done = 0;
    NTSTATUS status = common_write_guest(destination, source, size, &done);
    if (status != 0 || done != size)
        common_failure_fatal(&(common_failure_t){.operation = "memory_copy", .status = (uint32_t)status,
            .present = COMMON_FAILURE_ADDRESS | COMMON_FAILURE_SIZE | COMMON_FAILURE_TRANSFERRED,
            .address = destination, .size = size, .transferred = done});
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

bool common_same_object64(uint64_t first, uint64_t second)
{
    common_errors_t saved = common_errors_save();
    const uint64_t args[17] = {first, second};
    bool same = (NTSTATUS)common_native_call64(g_native_nt.compare_objects, args) == 0;
    common_errors_restore(saved);
    return same;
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
    native_nt_init();
    context_layout_init();
}
