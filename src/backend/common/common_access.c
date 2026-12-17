/* common 的实际访存、错误保护和 NT 辅助调用，按所需 ABI 共源编译。 */
#include "common.h"
#include "common_int.h"
#include "backend/runtime/context/context_native.h"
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
    uint64_t target, registers[4];
    uint32_t stack, stack_count;
    uint16_t selector;
    uint32_t frame; /* 当前 C32 调用方拥有的公共桥保存区地址。 */
} common_native_call_t;
uint64_t common_native_call64_asm(const common_native_call_t *call);
bool common_copy_guest_abi64(gaddr_t destination, gaddr_t source, size_t size, common_copy_fault_t *fault);

uint64_t common_native_call64(gaddr_t target, const uint64_t *arguments, size_t count,
    common_native_call_frame_t *frame)
{
    common_native_call_t call = {.target = target, .selector = common_native_code_selector,
        .frame = (uintptr_t)frame};
    for (size_t i = 0; i < count && i < 4; i++)
        call.registers[i] = arguments[i];
    if (count > 4) {
        call.stack = (uintptr_t)(arguments + 4);
        call.stack_count = (uint32_t)(count - 4);
    }
    return common_native_call64_asm(&call);
}
#endif

NTSTATUS common_query_guest(gaddr_t address, MEMORY_BASIC_INFORMATION64 *info)
{
    common_errors_t saved = common_errors_save();
    uint64_t returned = 0;
#if defined(_WIN64)
    typedef NTSTATUS (NTAPI *query_t)(HANDLE, PVOID, MEMORY_INFORMATION_CLASS, void *, SIZE_T, PSIZE_T);
    NTSTATUS status = ((query_t)(uintptr_t)g_native_nt.query)((HANDLE)-1, (void *)(uintptr_t)address,
        MemoryBasicInformation, info, sizeof(*info), (PSIZE_T)&returned);
#else
    const uint64_t arguments[] = {UINT64_MAX, address, MemoryBasicInformation,
        (uintptr_t)info, sizeof(*info), (uintptr_t)&returned};
    common_native_call_frame_t frame = {0};
    NTSTATUS status = (NTSTATUS)common_native_call64(g_native_nt.query, arguments, 6, &frame);
#endif
    common_errors_restore(saved);
    return status;
}

NTSTATUS common_allocate_guest(gaddr_t *address, uint64_t *size, ULONG type, ULONG protection)
{
    common_errors_t saved = common_errors_save();
#if defined(_WIN64)
    typedef NTSTATUS (NTAPI *allocate_t)(HANDLE, PVOID *, ULONG_PTR, PSIZE_T, ULONG, ULONG);
    NTSTATUS status = ((allocate_t)(uintptr_t)g_native_nt.allocate)((HANDLE)-1, (PVOID *)address,
        0, (PSIZE_T)size, type, protection);
#else
    const uint64_t arguments[] = {UINT64_MAX, (uintptr_t)address, 0, (uintptr_t)size, type, protection};
    common_native_call_frame_t frame = {0};
    NTSTATUS status = (NTSTATUS)common_native_call64(g_native_nt.allocate, arguments, 6, &frame);
#endif
    common_errors_restore(saved);
    return status;
}

NTSTATUS common_free_guest(gaddr_t *address, uint64_t *size, ULONG type)
{
    common_errors_t saved = common_errors_save();
#if defined(_WIN64)
    typedef NTSTATUS (NTAPI *free_t)(HANDLE, PVOID *, PSIZE_T, ULONG);
    NTSTATUS status = ((free_t)(uintptr_t)g_native_nt.release)((HANDLE)-1, (PVOID *)address, (PSIZE_T)size, type);
#else
    const uint64_t arguments[] = {UINT64_MAX, (uintptr_t)address, (uintptr_t)size, type};
    common_native_call_frame_t frame = {0};
    NTSTATUS status = (NTSTATUS)common_native_call64(g_native_nt.release, arguments, 4, &frame);
#endif
    common_errors_restore(saved);
    return status;
}

NTSTATUS common_protect_guest(gaddr_t *address, uint64_t *size, ULONG protection, ULONG *previous)
{
    common_errors_t saved = common_errors_save();
#if defined(_WIN64)
    typedef NTSTATUS (NTAPI *protect_t)(HANDLE, PVOID *, PSIZE_T, ULONG, PULONG);
    NTSTATUS status = ((protect_t)(uintptr_t)g_native_nt.protect)((HANDLE)-1, (PVOID *)address,
        (PSIZE_T)size, protection, previous);
#else
    const uint64_t arguments[] = {UINT64_MAX, (uintptr_t)address, (uintptr_t)size, protection, (uintptr_t)previous};
    common_native_call_frame_t frame = {0};
    NTSTATUS status = (NTSTATUS)common_native_call64(g_native_nt.protect, arguments, 5, &frame);
#endif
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
        const uint64_t arguments[] = {destination, source, size, (uintptr_t)fault};
        common_native_call_frame_t frame = {0};
        return (uint8_t)common_native_call64((uintptr_t)common_copy_guest_abi64, arguments, 4, &frame) != 0;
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

bool common_observe_read_guest(void *destination, gaddr_t source, size_t size)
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
#if defined(_WIN64)
    typedef NTSTATUS (NTAPI *compare_t)(HANDLE, HANDLE);
    bool same = ((compare_t)(uintptr_t)g_native_nt.compare_objects)(
        (HANDLE)(uintptr_t)first, (HANDLE)(uintptr_t)second) == 0;
#else
    const uint64_t args[] = {first, second};
    common_native_call_frame_t frame = {0};
    bool same = (NTSTATUS)common_native_call64(g_native_nt.compare_objects, args, 2, &frame) == 0;
#endif
    common_errors_restore(saved);
    return same;
}
