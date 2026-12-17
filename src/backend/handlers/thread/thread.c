/* Windows owns Suspend/Resume; Get/Set operate the bound virtual CPU. See docs/handlers.md#线程控制. */
#include "thread.h"
#include "thread_int.h"
#include "backend/runtime/context/context_native.h"
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunused-function"
#include "backend/runtime/runtime.h"
#pragma clang diagnostic pop
#if defined(_WIN64)
#define RUNTIME_CONTEXT_ARCH CONTEXT_AMD64
#else
#define RUNTIME_CONTEXT_ARCH CONTEXT_i386
#endif
#include <string.h>
#include <unicorn/x86.h>
#include "backend/common/common_abi_int.h"

#define THREAD_STATUS_SUCCESS ((NTSTATUS)0x00000000L)
#define THREAD_STATUS_ACCESS_VIOLATION ((NTSTATUS)0xC0000005L)
#define GROUP(flag) ((DWORD)((flag) & ~RUNTIME_CONTEXT_ARCH))
#if defined(_WIN64)
#define THREAD_GROUPS (GROUP(CONTEXT_CONTROL) | GROUP(CONTEXT_INTEGER) | GROUP(CONTEXT_SEGMENTS) | \
    GROUP(CONTEXT_FLOATING_POINT) | GROUP(CONTEXT_DEBUG_REGISTERS) | GROUP(CONTEXT_XSTATE))
#else
#define THREAD_GROUPS (GROUP(CONTEXT_CONTROL) | GROUP(CONTEXT_INTEGER) | GROUP(CONTEXT_SEGMENTS) | \
    GROUP(CONTEXT_FLOATING_POINT) | GROUP(CONTEXT_DEBUG_REGISTERS) | GROUP(CONTEXT_EXTENDED_REGISTERS) | \
    GROUP(CONTEXT_XSTATE))
#endif

typedef NTSTATUS(NTAPI *nt_context_t)(HANDLE, CONTEXT *);

/* 原创建调用拥有参数及返回行为；登记只借用成功取得的真实对象。 */
#if !defined(UC_WIN_NATIVE64)
HANDLE thread_create(const api_binding_t *b, LPSECURITY_ATTRIBUTES security, SIZE_T stack_size,
    LPTHREAD_START_ROUTINE start, LPVOID parameter, DWORD flags, LPDWORD id)
{
    HANDLE handle = API_ORIGINAL(b, HANDLE(WINAPI *)(LPSECURITY_ATTRIBUTES, SIZE_T,
        LPTHREAD_START_ROUTINE, LPVOID, DWORD, LPDWORD))(security, stack_size, start, parameter, flags, id);
    if (handle != NULL)
        runtime_thread_created((uint64_t)(intptr_t)handle);
    return handle;
}

HANDLE thread_create_remote(const api_binding_t *b, HANDLE process, LPSECURITY_ATTRIBUTES security,
    SIZE_T stack_size, LPTHREAD_START_ROUTINE start, LPVOID parameter, DWORD flags, LPDWORD id)
{
    HANDLE handle = API_ORIGINAL(b, HANDLE(WINAPI *)(HANDLE, LPSECURITY_ATTRIBUTES, SIZE_T,
        LPTHREAD_START_ROUTINE, LPVOID, DWORD, LPDWORD))(process, security, stack_size, start, parameter, flags, id);
    if (handle != NULL && common_same_object(process, GetCurrentProcess()))
        runtime_thread_created((uint64_t)(intptr_t)handle);
    return handle;
}

HANDLE thread_create_remote_ex(const api_binding_t *b, HANDLE process, LPSECURITY_ATTRIBUTES security,
    SIZE_T stack_size, LPTHREAD_START_ROUTINE start, LPVOID parameter, DWORD flags,
    LPPROC_THREAD_ATTRIBUTE_LIST attributes, LPDWORD id)
{
    HANDLE handle = API_ORIGINAL(b, HANDLE(WINAPI *)(HANDLE, LPSECURITY_ATTRIBUTES, SIZE_T,
        LPTHREAD_START_ROUTINE, LPVOID, DWORD, LPPROC_THREAD_ATTRIBUTE_LIST, LPDWORD))(
            process, security, stack_size, start, parameter, flags, attributes, id);
    if (handle != NULL && common_same_object(process, GetCurrentProcess()))
        runtime_thread_created((uint64_t)(intptr_t)handle);
    return handle;
}

#endif

NTSTATUS thread_nt_create_ex(const api_binding_t *b, PHANDLE handle, ACCESS_MASK access,
    POBJECT_ATTRIBUTES object_attributes, HANDLE process, thread_start_t start, PVOID parameter,
    ULONG flags, SIZE_T zero_bits, SIZE_T commit, SIZE_T reserve, struct _PS_ATTRIBUTE_LIST *attributes)
{
    NTSTATUS status = API_ORIGINAL(b, NTSTATUS(NTAPI *)(PHANDLE, ACCESS_MASK, POBJECT_ATTRIBUTES,
        HANDLE, thread_start_t, PVOID, ULONG, SIZE_T, SIZE_T, SIZE_T, struct _PS_ATTRIBUTE_LIST *))(
            handle, access, object_attributes, process, start, parameter, flags, zero_bits, commit, reserve, attributes);
    if (status >= 0 && common_same_object64((uint64_t)(intptr_t)process, UINT64_MAX)) {
        HANDLE created = NULL;
        common_copy_required(&created, handle, sizeof(created));
#if defined(UC_WIN_NATIVE64)
        const uint64_t args[] = {(uint64_t)(intptr_t)created};
        context_native_call32((uint32_t)(uintptr_t)runtime_thread_created, args, sizeof(args));
#else
        runtime_thread_created((uint64_t)(intptr_t)created);
#endif
    }
    return status;
}

#if !defined(UC_WIN_NATIVE64)
uintptr_t thread_begin_ex(const api_binding_t *b, void *security, unsigned stack_size,
    unsigned (__stdcall *start)(void *), void *parameter, unsigned flags, unsigned *id)
{
    uintptr_t handle = API_ORIGINAL(b, uintptr_t(__cdecl *)(void *, unsigned,
        unsigned (__stdcall *)(void *), void *, unsigned, unsigned *))(
            security, stack_size, start, parameter, flags, id);
    if (handle != 0)
        runtime_thread_created((uint64_t)(intptr_t)handle);
    return handle;
}

#endif

/* ---------------------------------------------------------------- guest 读写 */

/* Consume the requested groups at the actual local CONTEXT access boundary, without a process-memory API. */
static NTSTATUS guest_context_flags(const CONTEXT *context, DWORD *flags)
{
    __try {
        memcpy(flags, &context->ContextFlags, sizeof(*flags));
    } __except (GetExceptionCode() == EXCEPTION_ACCESS_VIOLATION || GetExceptionCode() == EXCEPTION_IN_PAGE_ERROR
                    ? EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH) {
        return THREAD_STATUS_ACCESS_VIOLATION;
    }
    return THREAD_STATUS_SUCCESS;
}

static bool context_feature_mask(CONTEXT *context, DWORD64 *mask)
{
#if defined(UC_WIN_NATIVE64)
    typedef DWORD64 (NTAPI *get_t)(void *);
    *mask = ((get_t)(uintptr_t)context_native_configuration()->get_xstate_mask)(context + 1);
    return true;
#else
    return GetXStateFeaturesMask(context, mask) != FALSE;
#endif
}
static void *context_feature(CONTEXT *context, DWORD id, DWORD *length)
{
#if defined(UC_WIN_NATIVE64)
    typedef void *(NTAPI *locate_t)(void *, DWORD, DWORD *);
    return ((locate_t)(uintptr_t)context_native_configuration()->locate_xstate)(context + 1, id, length);
#else
    return LocateXStateFeature(context, id, length);
#endif
}
static bool context_feature_set(CONTEXT *context, DWORD64 mask)
{
#if defined(UC_WIN_NATIVE64)
    typedef void (NTAPI *set_t)(void *, DWORD64);
    ((set_t)(uintptr_t)context_native_configuration()->set_xstate_mask)(context + 1, mask);
    return true;
#else
    return SetXStateFeaturesMask(context, mask) != FALSE;
#endif
}
static NTSTATUS context_copy(CONTEXT *destination, DWORD flags, CONTEXT *source)
{
#if defined(UC_WIN_NATIVE64)
    typedef NTSTATUS (NTAPI *copy_t)(CONTEXT *, ULONG, const CONTEXT *);
    return ((copy_t)(uintptr_t)context_native_configuration()->copy_context)(destination, flags, source);
#else
    return CopyContext(destination, flags, source) ? 0 : common_errors_save().last_status;
#endif
}

/* 实际 guest CONTEXT payload 复制的 SEH 边界：系统负责任意扩展布局，实际 AV/分页读失败
 * 沿既有线程 API 返回访问失败；不包围原 Windows 调用，也不消费其它异常。
 * 自有现场的系统操作在此边界外执行，失败仍是后端致命失败。 */
static NTSTATUS guest_context_copy(CONTEXT *guest, CONTEXT *local, DWORD flags, bool output)
{
    DWORD64 local_mask = 0;
    DWORD avx_length = 0;
    const void *avx = NULL;
    bool xstate = (flags & CONTEXT_XSTATE) == CONTEXT_XSTATE;
    if (output && xstate && (g_context_xstate & XSTATE_MASK_AVX) != 0) {
        if (!context_feature_mask(local, &local_mask)) {
            common_failure_t failure;
            memset(&failure, 0, sizeof(failure));
            failure.operation = "GetXStateFeaturesMask";
            failure.status = GetLastError();
            common_failure_fatal(&failure);
        }
        if ((local_mask & XSTATE_MASK_AVX) != 0) {
            avx = context_feature(local, XSTATE_AVX, &avx_length);
        }
    }
    NTSTATUS status = THREAD_STATUS_SUCCESS;
    const char *failed_api = NULL;
    DWORD failed_error = 0;
    __try {
        /* Get 的扩展组件按请求 mask 定位写出，不用 CopyContext 改写 guest 的布局/压缩 mask。 */
        DWORD copy_flags = output ? flags & ~GROUP(CONTEXT_XSTATE) : flags;
        status = context_copy(output ? guest : local, copy_flags, output ? local : guest);
        if (status == THREAD_STATUS_SUCCESS) {
#if defined(_WIN64)
            CONTEXT *source = output ? local : guest;
            CONTEXT *destination = output ? guest : local;
            if ((copy_flags & source->ContextFlags & CONTEXT_FLOATING_POINT) == CONTEXT_FLOATING_POINT)
                destination->MxCsr = source->MxCsr;
#endif
            if (output && xstate && (g_context_xstate & XSTATE_MASK_AVX) != 0) {
                DWORD64 requested = 0;
                if (!context_feature_mask(guest, &requested)) {
                    failed_api = "GetXStateFeaturesMask";
                    failed_error = GetLastError();
                } else if ((requested & XSTATE_MASK_AVX) != 0) {
                    if ((local_mask & XSTATE_MASK_AVX) != 0) {
                        DWORD length = 0;
                        void *destination = context_feature(guest, XSTATE_AVX, &length);
                        memcpy(destination, avx, avx_length);
                    }
                    if (!context_feature_set(guest, (requested & ~XSTATE_MASK_AVX) |
                                                        (local_mask & XSTATE_MASK_AVX))) {
                        failed_api = "SetXStateFeaturesMask";
                        failed_error = GetLastError();
                    }
                }
            }
        }
    } __except (GetExceptionCode() == EXCEPTION_ACCESS_VIOLATION || GetExceptionCode() == EXCEPTION_IN_PAGE_ERROR
                    ? EXCEPTION_EXECUTE_HANDLER
                    : EXCEPTION_CONTINUE_SEARCH) {
        status = THREAD_STATUS_ACCESS_VIOLATION;
    }
    if (failed_api != NULL) {
        common_failure_t failure;
        memset(&failure, 0, sizeof(failure));
        failure.operation = failed_api;
        failure.status = failed_error;
        common_failure_fatal(&failure);
    }
    return status;
}

/* ---------------------------------------------------------------- x86 浮点格式（docs/handlers.md#线程接口） */

#if !defined(_WIN64)
enum { FX_FCW = 0, FX_FSW = 2, FX_FTW = 4, FX_FOP = 6, FX_FIP = 8, FX_FCS = 12, FX_FDP = 16, FX_FDS = 20, FX_ST = 32 };

/* FXSAVE 映像 → FNSAVE 格式：完整标记字由缩写标记与寄存器内容分类得出（0 有效、1 零、2 特殊、3 空）。 */
static void fx_to_fnsave(const BYTE *fx, FLOATING_SAVE_AREA *f)
{
    WORD fsw = *(const WORD *)(fx + FX_FSW);
    unsigned top = (fsw >> 11) & 7;
    DWORD tags = 0;
    for (unsigned physical = 0; physical < 8; physical++) {
        DWORD tag = 3;
        if (fx[FX_FTW] & (1u << physical)) {
            const BYTE *reg = fx + FX_ST + 16 * ((physical - top) & 7);
            uint64_t mantissa = *(const uint64_t *)reg;
            unsigned exponent = *(const WORD *)(reg + 8) & 0x7FFF;
            if (exponent == 0x7FFF)
                tag = 2;
            else if (exponent == 0)
                tag = mantissa == 0 ? 1 : 2;
            else
                tag = (mantissa >> 63) ? 0 : 2;
        }
        tags |= tag << (2 * physical);
    }
    f->ControlWord = *(const WORD *)(fx + FX_FCW);
    f->StatusWord = fsw;
    f->TagWord = tags;
    f->ErrorOffset = *(const DWORD *)(fx + FX_FIP);
    f->ErrorSelector = (DWORD) * (const WORD *)(fx + FX_FCS) | ((DWORD)(*(const WORD *)(fx + FX_FOP) & 0x7FF) << 16);
    f->DataOffset = *(const DWORD *)(fx + FX_FDP);
    f->DataSelector = *(const WORD *)(fx + FX_FDS);
    for (unsigned i = 0; i < 8; i++)
        memcpy(f->RegisterArea + 10 * i, fx + FX_ST + 16 * i, 10);
    f->Spare0 = 0; /* Cr0NpxState */
}

/* FNSAVE 格式的 x87 状态合入 FXSAVE 映像；MXCSR 与 XMM 保持原值。 */
static void fnsave_to_fx(BYTE *fx, const FLOATING_SAVE_AREA *f)
{
    BYTE abridged = 0;
    for (unsigned physical = 0; physical < 8; physical++)
        if (((f->TagWord >> (2 * physical)) & 3) != 3)
            abridged |= (BYTE)(1u << physical);
    *(WORD *)(fx + FX_FCW) = (WORD)f->ControlWord;
    *(WORD *)(fx + FX_FSW) = (WORD)f->StatusWord;
    fx[FX_FTW] = abridged;
    *(WORD *)(fx + FX_FOP) = (WORD)((f->ErrorSelector >> 16) & 0x7FF);
    *(DWORD *)(fx + FX_FIP) = f->ErrorOffset;
    *(WORD *)(fx + FX_FCS) = (WORD)f->ErrorSelector;
    *(DWORD *)(fx + FX_FDP) = f->DataOffset;
    *(WORD *)(fx + FX_FDS) = (WORD)f->DataSelector;
    for (unsigned i = 0; i < 8; i++) {
        memcpy(fx + FX_ST + 16 * i, f->RegisterArea + 10 * i, 10);
        memset(fx + FX_ST + 16 * i + 10, 0, 6);
    }
}
#endif

/* Only the actual Uc read/write runs in its owner ABI. The packet is borrowed for this call. */
static bool cpu_read(HANDLE handle, thread_cpu_packet_t *packet)
{
#if defined(UC_WIN_NATIVE64)
    const uint64_t args[] = {(uint64_t)(intptr_t)handle, (uintptr_t)packet};
    return context_native_call32((uint32_t)(uintptr_t)thread_cpu_read_owner, args, sizeof(args)) != 0;
#else
    return thread_cpu_read_owner((uint64_t)(intptr_t)handle, (uintptr_t)packet);
#endif
}
static void cpu_write(HANDLE handle, const thread_cpu_packet_t *packet, DWORD flags)
{
#if defined(UC_WIN_NATIVE64)
    struct { uint64_t handle, packet; uint32_t flags; } args = {(uint64_t)(intptr_t)handle, (uintptr_t)packet, flags};
    context_native_call32((uint32_t)(uintptr_t)thread_cpu_write_owner, &args, offsetof(typeof(args), flags) + sizeof(args.flags));
#else
    thread_cpu_write_owner((uint64_t)(intptr_t)handle, (uintptr_t)packet, flags);
#endif
}
static void context_debug_export(CONTEXT *context, const thread_cpu_packet_t *packet)
{
    context->Dr0 = (DWORD_PTR)packet->debug[0]; context->Dr1 = (DWORD_PTR)packet->debug[1];
    context->Dr2 = (DWORD_PTR)packet->debug[2]; context->Dr3 = (DWORD_PTR)packet->debug[3];
    context->Dr6 = (DWORD_PTR)packet->debug[4]; context->Dr7 = (DWORD_PTR)packet->debug[5];
}
static void context_debug_import(thread_cpu_packet_t *packet, const CONTEXT *context)
{
    packet->debug[0] = context->Dr0; packet->debug[1] = context->Dr1;
    packet->debug[2] = context->Dr2; packet->debug[3] = context->Dr3;
    packet->debug[4] = context->Dr6; packet->debug[5] = context->Dr7;
}

static bool get_managed(HANDLE handle, CONTEXT *context, NTSTATUS *status)
{
    thread_cpu_packet_t packet;
    memset(&packet, 0, sizeof(packet));
    if (!cpu_read(handle, &packet))
        return false;
    common_errors_t saved = common_errors_save();
    CONTEXT *local = common_context_init(__builtin_alloca(common_context_storage_size()));
    context_state_export(&packet.cpu, local);
    DWORD flags = 0;
    *status = guest_context_flags(context, &flags);
    if (*status == THREAD_STATUS_SUCCESS) {
        if ((flags & GROUP(CONTEXT_DEBUG_REGISTERS)) != 0) {
            context_debug_export(local, &packet);
            local->ContextFlags |= CONTEXT_DEBUG_REGISTERS;
        }
#if !defined(_WIN64)
        if ((flags & GROUP(CONTEXT_FLOATING_POINT)) != 0) {
            fx_to_fnsave(local->ExtendedRegisters, &local->FloatSave);
            local->ContextFlags |= CONTEXT_FLOATING_POINT;
        }
#endif
        *status = guest_context_copy(context, local, RUNTIME_CONTEXT_ARCH | (flags & THREAD_GROUPS), true);
    }
    common_errors_restore(saved);
    return true;
}

static bool set_managed(HANDLE handle, const CONTEXT *context, NTSTATUS *status)
{
    thread_cpu_packet_t packet;
    memset(&packet, 0, sizeof(packet));
    if (!cpu_read(handle, &packet))
        return false;
    common_errors_t saved = common_errors_save();
    CONTEXT *local = common_context_init(__builtin_alloca(common_context_storage_size()));
    context_state_export(&packet.cpu, local);
    context_debug_export(local, &packet);
    local->ContextFlags |= CONTEXT_FLOATING_POINT | CONTEXT_DEBUG_REGISTERS;
    DWORD flags = 0;
    *status = guest_context_flags(context, &flags);
    if (*status == THREAD_STATUS_SUCCESS) {
        DWORD groups = flags & THREAD_GROUPS;
        *status = guest_context_copy((CONTEXT *)context, local, RUNTIME_CONTEXT_ARCH | groups, false);
        if (*status == THREAD_STATUS_SUCCESS) {
#if !defined(_WIN64)
            if ((groups & GROUP(CONTEXT_FLOATING_POINT)) != 0 &&
                (groups & GROUP(CONTEXT_EXTENDED_REGISTERS)) == 0)
                fnsave_to_fx(local->ExtendedRegisters, &local->FloatSave);
#endif
            context_state_import(&packet.cpu, local);
            if ((groups & GROUP(CONTEXT_DEBUG_REGISTERS)) != 0)
                context_debug_import(&packet, local);
            cpu_write(handle, &packet, groups);
        }
    }
    common_errors_restore(saved);
    return true;
}

#if !defined(UC_WIN_NATIVE64)
static void win32_error(NTSTATUS status)
{
    SetLastError(RtlNtStatusToDosError(status));
}

BOOL thread_get_thread_context(const api_binding_t *b, HANDLE thread, CONTEXT *context)
{
    NTSTATUS status = THREAD_STATUS_SUCCESS;
    if (!get_managed(thread, context, &status))
        return API_ORIGINAL(b, BOOL(WINAPI *)(HANDLE, CONTEXT *))(thread, context);
    if (status != THREAD_STATUS_SUCCESS) {
        win32_error(status);
        return FALSE;
    }
    return TRUE;
}

BOOL thread_set_thread_context(const api_binding_t *b, HANDLE thread, const CONTEXT *context)
{
    NTSTATUS status = THREAD_STATUS_SUCCESS;
    if (!set_managed(thread, context, &status))
        return API_ORIGINAL(b, BOOL(WINAPI *)(HANDLE, const CONTEXT *))(thread, context);
    if (status != THREAD_STATUS_SUCCESS) {
        win32_error(status);
        return FALSE;
    }
    return TRUE;
}

#endif

NTSTATUS thread_nt_get_context_thread(const api_binding_t *b, HANDLE thread, CONTEXT *context)
{
    NTSTATUS status = THREAD_STATUS_SUCCESS;
    if (!get_managed(thread, context, &status))
        return API_ORIGINAL(b, nt_context_t)(thread, context);
    return status;
}

NTSTATUS thread_nt_set_context_thread(const api_binding_t *b, HANDLE thread, CONTEXT *context)
{
    NTSTATUS status = THREAD_STATUS_SUCCESS;
    if (!set_managed(thread, context, &status))
        return API_ORIGINAL(b, nt_context_t)(thread, context);
    return status;
}

#if !defined(UC_WIN_NATIVE64)
static const int thread_debug_ids[6] = {UC_X86_REG_DR0, UC_X86_REG_DR1, UC_X86_REG_DR2,
    UC_X86_REG_DR3, UC_X86_REG_DR6, UC_X86_REG_DR7};
bool thread_cpu_read_owner(uint64_t handle, uint64_t output)
{
    common_errors_t saved = common_errors_save();
    uc_engine *uc = runtime_thread_cpu(handle);
    if (uc == NULL) {
        common_errors_restore(saved);
        return false;
    }
    thread_cpu_packet_t packet = {0};
    uc_win_x86_state_get(uc, &packet.cpu);
    for (unsigned i = 0; i < 6; i++) uc_reg_read(uc, thread_debug_ids[i], &packet.debug[i]);
    common_copy_to_guest_required(output, &packet, sizeof(packet));
    common_errors_restore(saved);
    return true;
}
void thread_cpu_write_owner(uint64_t handle, uint64_t input, uint32_t flags)
{
    common_errors_t saved = common_errors_save();
    uc_engine *uc = runtime_thread_cpu(handle);
    thread_cpu_packet_t packet = {0};
    common_copy_from_guest_required(&packet, input, sizeof(packet));
    runtime_cpu_state_t before = {0};
    uc_win_x86_state_get(uc, &before);
    uc_win_x86_state_set(uc, &packet.cpu);
    if ((flags & 0x10) != 0)
        for (unsigned i = 0; i < 6; i++) uc_reg_write(uc, thread_debug_ids[i], &packet.debug[i]);
    if ((flags & 1) != 0) {
        if (before.segment[1].selector != packet.cpu.segment[1].selector)
            uc_reg_write(uc, UC_X86_REG_CS, &packet.cpu.segment[1].selector);
        if (before.segment[2].selector != packet.cpu.segment[2].selector)
            uc_reg_write(uc, UC_X86_REG_SS, &packet.cpu.segment[2].selector);
        uc_reg_write(uc, UC_X86_REG_RIP, &packet.cpu.pc);
    }
    if ((flags & 4) != 0) {
        if (before.segment[3].selector != packet.cpu.segment[3].selector)
            uc_reg_write(uc, UC_X86_REG_DS, &packet.cpu.segment[3].selector);
        if (before.segment[0].selector != packet.cpu.segment[0].selector)
            uc_reg_write(uc, UC_X86_REG_ES, &packet.cpu.segment[0].selector);
        if (before.segment[4].selector != packet.cpu.segment[4].selector)
            uc_reg_write(uc, UC_X86_REG_FS, &packet.cpu.segment[4].selector);
        if (before.segment[5].selector != packet.cpu.segment[5].selector)
            uc_reg_write(uc, UC_X86_REG_GS, &packet.cpu.segment[5].selector);
    }
    common_errors_restore(saved);
}

#endif

/* NT原型入口与syscall参数封装共用上面的策略实现。 */
#if defined(UC_WIN_NATIVE64)
NTSTATUS NTAPI thread_create_entry(PHANDLE handle, ACCESS_MASK access, POBJECT_ATTRIBUTES attributes, HANDLE process, thread_start_t start, PVOID parameter, ULONG flags, SIZE_T zero_bits, SIZE_T commit, SIZE_T reserve, struct _PS_ATTRIBUTE_LIST *parameters)
{
    return thread_nt_create_ex(&thread_native_bindings[0].binding, handle, access, attributes, process, start, parameter, flags, zero_bits, commit, reserve, parameters);
}
NTSTATUS NTAPI thread_get_context_entry(HANDLE handle, CONTEXT *context)
{
    return thread_nt_get_context_thread(&thread_native_bindings[1].binding, handle, context);
}
NTSTATUS NTAPI thread_set_context_entry(HANDLE handle, CONTEXT *context)
{
    return thread_nt_set_context_thread(&thread_native_bindings[2].binding, handle, context);
}
NTSTATUS NTAPI thread_create_entry_syscall(SYSCALL_PARAMETERS)
{
    return thread_create_entry(SYSCALL_ARG(PHANDLE, 0), SYSCALL_ARG(ACCESS_MASK, 1), SYSCALL_ARG(POBJECT_ATTRIBUTES, 2), SYSCALL_ARG(HANDLE, 3), SYSCALL_ARG(thread_start_t, 4), SYSCALL_ARG(PVOID, 5), SYSCALL_ARG(ULONG, 6), SYSCALL_ARG(SIZE_T, 7), SYSCALL_ARG(SIZE_T, 8), SYSCALL_ARG(SIZE_T, 9), SYSCALL_ARG(struct _PS_ATTRIBUTE_LIST *, 10));
}
NTSTATUS NTAPI thread_get_context_entry_syscall(SYSCALL_PARAMETERS)
{
    return thread_get_context_entry(SYSCALL_ARG(HANDLE, 0), SYSCALL_ARG(CONTEXT *, 1));
}
NTSTATUS NTAPI thread_set_context_entry_syscall(SYSCALL_PARAMETERS)
{
    return thread_set_context_entry(SYSCALL_ARG(HANDLE, 0), SYSCALL_ARG(CONTEXT *, 1));
}
#elif !defined(_WIN64)
/* 共享指针和入口在注册时写入，静态存储只做零初始化。 */
#define THREAD_NATIVE_EXPORTS(X) \
    X(0, "NtCreateThreadEx", thread_create_entry, thread_create_entry_syscall_abi64) \
    X(1, "NtGetContextThread", thread_get_context_entry, thread_get_context_entry_syscall_abi64) \
    X(2, "NtSetContextThread", thread_set_context_entry, thread_set_context_entry_syscall_abi64)
api_export_t thread_native_bindings[3] = {0};
void thread_register_native(void)
{
#define EXPORT_BINDING(index, symbol, entry, syscall_entry) \
    thread_native_bindings[index].module = "ntdll.dll"; \
    thread_native_bindings[index].binding.name = symbol; \
    thread_native_bindings[index].binding.hook = (uintptr_t)entry##_abi64; \
    thread_native_bindings[index].binding.syscall_hook = (uintptr_t)syscall_entry;
    THREAD_NATIVE_EXPORTS(EXPORT_BINDING)
#undef EXPORT_BINDING
    api_register_exports(thread_native_bindings, sizeof(thread_native_bindings) / sizeof(thread_native_bindings[0]), true);
}
#undef THREAD_NATIVE_EXPORTS
#endif
