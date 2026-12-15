/* common 的实际访存、错误保护和 NT 辅助调用，按所需 ABI 共源编译。 */
#include "common.h"
#include "common_int.h"
#include "backend/runtime/context_native.h"
#include <intrin.h>
#include <string.h>
#include "common_abi_int.h"

#if defined(_WIN64)
enum { TEB_LAST_ERROR = 0x68, TEB_LAST_STATUS = 0x1250 };
#else
enum { TEB_LAST_ERROR = 0x34, TEB_LAST_STATUS = 0xbf4 };
#endif

common_errors_t common_errors_save(void)
{
    BYTE *teb = (BYTE *)NtCurrentTeb();
    common_errors_t saved = {
        .last_error = *(volatile DWORD *)(teb + TEB_LAST_ERROR),
        .last_status = *(volatile NTSTATUS *)(teb + TEB_LAST_STATUS),
    };
#if defined(UC_WIN_NATIVE64)
    BYTE *peer = teb + *(volatile int32_t *)(teb + 0x180c);
    saved.peer_last_error = *(volatile DWORD *)(peer + 0x34);
    saved.peer_last_status = *(volatile NTSTATUS *)(peer + 0xbf4);
#endif
    return saved;
}

void common_errors_restore(common_errors_t saved)
{
    BYTE *teb = (BYTE *)NtCurrentTeb();
    *(volatile DWORD *)(teb + TEB_LAST_ERROR) = saved.last_error;
    *(volatile NTSTATUS *)(teb + TEB_LAST_STATUS) = saved.last_status;
#if defined(UC_WIN_NATIVE64)
    BYTE *peer = teb + *(volatile int32_t *)(teb + 0x180c);
    *(volatile DWORD *)(peer + 0x34) = saved.peer_last_error;
    *(volatile NTSTATUS *)(peer + 0xbf4) = saved.peer_last_status;
#endif
}

#if !defined(_WIN64)
typedef struct common_native_call {
    uint64_t target, arguments[17];
    uint16_t selector;
} common_native_call_t;
extern uint16_t common_native_code_selector;
uint64_t common_native_call64_asm(const common_native_call_t *call);
bool common_copy_guest_abi64(gaddr_t destination, gaddr_t source, size_t size, common_copy_fault_t *fault);
#endif

uint64_t common_native_call64(gaddr_t target, const uint64_t arguments[17])
{
#if defined(_WIN64)
    typedef uint64_t (*call_t)(uint64_t, uint64_t, uint64_t, uint64_t,
        uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
        uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t);
    return ((call_t)(uintptr_t)target)(arguments[0], arguments[1], arguments[2], arguments[3],
        arguments[4], arguments[5], arguments[6], arguments[7], arguments[8], arguments[9],
        arguments[10], arguments[11], arguments[12], arguments[13], arguments[14],
        arguments[15], arguments[16]);
#else
    common_native_call_t call = {.target = target, .selector = common_native_code_selector};
    __movsb((BYTE *)call.arguments, (const BYTE *)arguments, sizeof(call.arguments));
    return common_native_call64_asm(&call);
#endif
}

static void clear_arguments(uint64_t arguments[17])
{
    volatile uint64_t *slots = arguments;
    for (unsigned i = 0; i < 17; i++) slots[i] = 0;
}

NTSTATUS common_query_guest(gaddr_t address, MEMORY_BASIC_INFORMATION64 *info)
{
    common_errors_t saved = common_errors_save();
    uint64_t returned = 0;
    uint64_t arguments[17];
    clear_arguments(arguments);
    arguments[0] = UINT64_MAX; arguments[1] = address; arguments[2] = MemoryBasicInformation;
    arguments[3] = (uintptr_t)info; arguments[4] = sizeof(*info); arguments[5] = (uintptr_t)&returned;
    NTSTATUS status = (NTSTATUS)common_native_call64(g_native_nt.query, arguments);
    common_errors_restore(saved);
    return status;
}

NTSTATUS common_allocate_guest(gaddr_t *address, uint64_t *size, ULONG type, ULONG protection)
{
    common_errors_t saved = common_errors_save();
    uint64_t arguments[17];
    clear_arguments(arguments);
    arguments[0] = UINT64_MAX; arguments[1] = (uintptr_t)address;
    arguments[3] = (uintptr_t)size; arguments[4] = type; arguments[5] = protection;
    NTSTATUS status = (NTSTATUS)common_native_call64(g_native_nt.allocate, arguments);
    common_errors_restore(saved);
    return status;
}

NTSTATUS common_free_guest(gaddr_t *address, uint64_t *size, ULONG type)
{
    common_errors_t saved = common_errors_save();
    uint64_t arguments[17];
    clear_arguments(arguments);
    arguments[0] = UINT64_MAX; arguments[1] = (uintptr_t)address;
    arguments[2] = (uintptr_t)size; arguments[3] = type;
    NTSTATUS status = (NTSTATUS)common_native_call64(g_native_nt.release, arguments);
    common_errors_restore(saved);
    return status;
}

NTSTATUS common_protect_guest(gaddr_t *address, uint64_t *size, ULONG protection, ULONG *previous)
{
    common_errors_t saved = common_errors_save();
    uint64_t arguments[17];
    clear_arguments(arguments);
    arguments[0] = UINT64_MAX; arguments[1] = (uintptr_t)address; arguments[2] = (uintptr_t)size;
    arguments[3] = protection; arguments[4] = (uintptr_t)previous;
    NTSTATUS status = (NTSTATUS)common_native_call64(g_native_nt.protect, arguments);
    common_errors_restore(saved);
    return status;
}

/* 实际独立拷贝帧使本次访存异常由调用方局部 SEH 消费，两个编译版本一致。 */
__declspec(noinline) static void copy_bytes(void *destination, const void *source, size_t size)
{
    __movsb(destination, source, size);
}

bool common_copy_guest(gaddr_t destination, gaddr_t source, size_t size, common_copy_fault_t *fault)
{
#if !defined(_WIN64)
    if (destination > UINT32_MAX || source > UINT32_MAX ||
        size > UINT32_MAX - destination + 1 || size > UINT32_MAX - source + 1) {
        const uint64_t arguments[17] = {destination, source, size, (uintptr_t)fault};
        return (uint8_t)common_native_call64((uintptr_t)common_copy_guest_abi64, arguments) != 0;
    }
#endif
    common_errors_t saved = common_errors_save();
    bool success = true;
    __try {
        copy_bytes((void *)(uintptr_t)destination, (const void *)(uintptr_t)source, size);
    } __except (common_copy_filter(GetExceptionInformation(), fault)) {
        success = false;
    }
    common_errors_restore(saved);
    return success;
}

bool common_observe_read_guest(void *destination, uint64_t source, size_t size)
{
    common_errors_t saved = common_errors_save();
    gaddr_t current = source;
    uint64_t remaining = size;
    while (remaining != 0) {
        MEMORY_BASIC_INFORMATION64 info;
        memset(&info, 0, sizeof(info));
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
    common_copy_fault_t fault;
    memset(&fault, 0, sizeof(fault));
    bool success = common_copy_guest((uintptr_t)destination, source, size, &fault);
    common_errors_restore(saved);
    return success;
}

static void copy_guest_required(gaddr_t destination, gaddr_t source, size_t size)
{
    common_copy_fault_t fault;
    memset(&fault, 0, sizeof(fault));
    if (!common_copy_guest(destination, source, size, &fault))
        common_failure_fatal(&(common_failure_t){.operation = "memory_copy", .status = (uint32_t)fault.status,
            .present = COMMON_FAILURE_ADDRESS | COMMON_FAILURE_SIZE,
            .address = fault.address, .size = size});
}

void common_copy_from_guest_required(void *destination, gaddr_t source, size_t size)
{
    copy_guest_required((uintptr_t)destination, source, size);
}

void common_copy_to_guest_required(gaddr_t destination, const void *source, size_t size)
{
    copy_guest_required(destination, (uintptr_t)source, size);
}

size_t common_context_storage_size(void)
{
#if defined(UC_WIN_NATIVE64)
    return context_native_configuration()->context_size;
#else
    return g_context_size;
#endif
}

CONTEXT *common_context_init(void *storage)
{
    common_errors_t saved = common_errors_save();
    CONTEXT *context = NULL;
#if defined(UC_WIN_NATIVE64)
    uint32_t status = context_native_context_init(storage, &context);
    if (status != 0)
        common_failure_fatal(&(common_failure_t){.operation = "RtlInitializeExtendedContext2", .status = status});
#else
    DWORD length = g_context_size;
    if (!InitializeContext2(storage, g_context_flags | CONTEXT_FLOATING_POINT | CONTEXT_DEBUG_REGISTERS,
                            &context, &length, g_context_xstate))
        common_failure_fatal(&(common_failure_t){.operation = "InitializeContext2", .status = GetLastError()});
#endif
    common_errors_restore(saved);
    return context;
}

NTSTATUS common_query_memory(const void *address, MEMORY_BASIC_INFORMATION *info)
{
    SIZE_T returned = 0;
#if defined(UC_WIN_NATIVE64)
    typedef NTSTATUS (NTAPI *query_t)(HANDLE, PVOID, MEMORY_INFORMATION_CLASS, void *, SIZE_T, SIZE_T *);
    query_t query = (query_t)(uintptr_t)g_native_nt.query;
#else
    NTSTATUS (NTAPI *query)(HANDLE, PVOID, MEMORY_INFORMATION_CLASS, void *, SIZE_T, SIZE_T *) = g_nt.query_virtual_memory;
#endif
    return query((HANDLE)-1, (PVOID)address, MemoryBasicInformation, info, sizeof(*info), &returned);
}

static bool page_readable(const MEMORY_BASIC_INFORMATION *info)
{
    if (info->State != MEM_COMMIT || (info->Protect & (PAGE_GUARD | PAGE_NOACCESS)) != 0)
        return false;
    DWORD access = info->Protect & 0xff;
    return access == PAGE_READONLY || access == PAGE_READWRITE || access == PAGE_WRITECOPY ||
           access == PAGE_EXECUTE_READ || access == PAGE_EXECUTE_READWRITE || access == PAGE_EXECUTE_WRITECOPY;
}

bool common_observe_read(void *destination, const void *source, size_t size)
{
    common_errors_t saved = common_errors_save();
    uintptr_t page = (uintptr_t)source & ~(uintptr_t)(g_page_size - 1);
    uintptr_t end = (uintptr_t)source + size;
    while (page < end) {
        MEMORY_BASIC_INFORMATION info;
        memset(&info, 0, sizeof(info));
        if (common_query_memory((const void *)page, &info) != 0 || !page_readable(&info)) {
            common_errors_restore(saved);
            return false;
        }
        page = (uintptr_t)info.BaseAddress + info.RegionSize;
    }
    __try {
        copy_bytes(destination, source, size);
    } __except (GetExceptionCode() == EXCEPTION_ACCESS_VIOLATION || GetExceptionCode() == EXCEPTION_IN_PAGE_ERROR
                    ? EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH) {
        common_errors_restore(saved);
        return false;
    }
    common_errors_restore(saved);
    return true;
}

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
        copy_bytes(destination, source, size);
    } __except (required_memory_fault(GetExceptionInformation(), size)) {
        __builtin_unreachable();
    }
}

bool common_same_object(HANDLE first, HANDLE second)
{
    return common_same_object64((uint64_t)(intptr_t)first, (uint64_t)(intptr_t)second);
}

bool common_same_object64(uint64_t first, uint64_t second)
{
    common_errors_t saved = common_errors_save();
    uint64_t args[17];
    clear_arguments(args);
    args[0] = first; args[1] = second;
    bool same = (NTSTATUS)common_native_call64(g_native_nt.compare_objects, args) == 0;
    common_errors_restore(saved);
    return same;
}
