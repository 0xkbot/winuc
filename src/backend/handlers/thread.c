/* Windows owns Suspend/Resume; Get/Set operate the bound virtual CPU. See docs/handlers/thread.md. */
#include "thread.h"
#include "native_thread_int.h"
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

NTSTATUS thread_nt_create_ex(const api_binding_t *b, PHANDLE handle, ACCESS_MASK access,
    POBJECT_ATTRIBUTES object_attributes, HANDLE process, thread_start_t start, PVOID parameter,
    ULONG flags, SIZE_T zero_bits, SIZE_T commit, SIZE_T reserve, struct _PS_ATTRIBUTE_LIST *attributes)
{
    NTSTATUS status = API_ORIGINAL(b, NTSTATUS(NTAPI *)(PHANDLE, ACCESS_MASK, POBJECT_ATTRIBUTES,
        HANDLE, thread_start_t, PVOID, ULONG, SIZE_T, SIZE_T, SIZE_T, struct _PS_ATTRIBUTE_LIST *))(
            handle, access, object_attributes, process, start, parameter, flags, zero_bits, commit, reserve, attributes);
    if (status >= 0 && common_same_object(process, GetCurrentProcess())) {
        HANDLE created = NULL;
        common_copy_required(&created, handle, sizeof(created));
        runtime_thread_created((uint64_t)(intptr_t)created);
    }
    return status;
}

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
        if (!GetXStateFeaturesMask(local, &local_mask))
            common_failure_fatal(&(common_failure_t){.operation = "GetXStateFeaturesMask", .status = GetLastError()});
        if ((local_mask & XSTATE_MASK_AVX) != 0) {
            avx = LocateXStateFeature(local, XSTATE_AVX, &avx_length);
        }
    }
    NTSTATUS status = THREAD_STATUS_SUCCESS;
    const char *failed_api = NULL;
    DWORD failed_error = 0;
    __try {
        /* Get 的扩展组件按请求 mask 定位写出，不用 CopyContext 改写 guest 的布局/压缩 mask。 */
        DWORD copy_flags = output ? flags & ~GROUP(CONTEXT_XSTATE) : flags;
        if (!CopyContext(output ? guest : local, copy_flags, output ? local : guest)) {
            /* 本机 Windows KernelBase 失败经 RtlSetLastWin32ErrorAndNtStatusFromNtStatus；
             * Wine 经 RtlNtStatusToDosError，二者都保留 RtlCopyContext 的原 NT 状态。 */
            status = common_errors_save().last_status;
        } else {
#if defined(_WIN64)
            CONTEXT *source = output ? local : guest;
            CONTEXT *destination = output ? guest : local;
            if ((copy_flags & source->ContextFlags & CONTEXT_FLOATING_POINT) == CONTEXT_FLOATING_POINT)
                destination->MxCsr = source->MxCsr;
#endif
            if (output && xstate && (g_context_xstate & XSTATE_MASK_AVX) != 0) {
                DWORD64 requested = 0;
                if (!GetXStateFeaturesMask(guest, &requested)) {
                    failed_api = "GetXStateFeaturesMask";
                    failed_error = GetLastError();
                } else if ((requested & XSTATE_MASK_AVX) != 0) {
                    if ((local_mask & XSTATE_MASK_AVX) != 0) {
                        DWORD length = 0;
                        void *destination = LocateXStateFeature(guest, XSTATE_AVX, &length);
                        memcpy(destination, avx, avx_length);
                    }
                    if (!SetXStateFeaturesMask(guest, (requested & ~XSTATE_MASK_AVX) |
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
    if (failed_api != NULL)
        common_failure_fatal(&(common_failure_t){.operation = failed_api, .status = failed_error});
    return status;
}

/* ---------------------------------------------------------------- x86 浮点格式（docs/handlers/thread.md#接口） */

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

/* Only the object lookup and actual Uc binding are shared metadata. */

static bool get_managed(HANDLE handle, CONTEXT *context, NTSTATUS *status)
{
    uc_engine *uc = runtime_thread_cpu((uint64_t)(intptr_t)handle);
    if (uc == NULL)
        return false;
    common_errors_t saved = common_errors_save();
    CONTEXT *local = common_context_init(__builtin_alloca(g_context_size));
    context_cpu_export(uc, local);
    DWORD flags = 0;
    *status = guest_context_flags(context, &flags);
    if (*status == THREAD_STATUS_SUCCESS) {
        if ((flags & GROUP(CONTEXT_DEBUG_REGISTERS)) != 0) {
            uc_reg_read(uc, UC_X86_REG_DR0, &local->Dr0);
            uc_reg_read(uc, UC_X86_REG_DR1, &local->Dr1);
            uc_reg_read(uc, UC_X86_REG_DR2, &local->Dr2);
            uc_reg_read(uc, UC_X86_REG_DR3, &local->Dr3);
            uc_reg_read(uc, UC_X86_REG_DR6, &local->Dr6);
            uc_reg_read(uc, UC_X86_REG_DR7, &local->Dr7);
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
    uc_engine *uc = runtime_thread_cpu((uint64_t)(intptr_t)handle);
    if (uc == NULL)
        return false;
    common_errors_t saved = common_errors_save();
    CONTEXT *local = common_context_init(__builtin_alloca(g_context_size));
    context_cpu_export(uc, local);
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
            context_cpu_import(uc, local);
            if ((groups & GROUP(CONTEXT_DEBUG_REGISTERS)) != 0) {
                uc_reg_write(uc, UC_X86_REG_DR0, &local->Dr0);
                uc_reg_write(uc, UC_X86_REG_DR1, &local->Dr1);
                uc_reg_write(uc, UC_X86_REG_DR2, &local->Dr2);
                uc_reg_write(uc, UC_X86_REG_DR3, &local->Dr3);
                uc_reg_write(uc, UC_X86_REG_DR6, &local->Dr6);
                uc_reg_write(uc, UC_X86_REG_DR7, &local->Dr7);
            }
            /* Existing Unicorn PC-write semantics end the current translation; no pending Set state. */
            if ((groups & GROUP(CONTEXT_CONTROL)) != 0) {
#if defined(_WIN64)
                uc_reg_write(uc, UC_X86_REG_RIP, &local->Rip);
#else
                uc_reg_write(uc, UC_X86_REG_EIP, &local->Eip);
#endif
            }
        }
    }
    common_errors_restore(saved);
    return true;
}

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

#if !defined(_WIN64)
static const int native_debug_ids[6] = {UC_X86_REG_DR0, UC_X86_REG_DR1, UC_X86_REG_DR2,
    UC_X86_REG_DR3, UC_X86_REG_DR6, UC_X86_REG_DR7};
void thread_native_cpu_read(uint64_t handle, uint64_t output)
{
    common_errors_t saved = common_errors_save();
    uc_engine *uc = runtime_thread_cpu(handle);
    native_thread_packet_t packet = {0};
    uc_win_x86_state_get(uc, &packet.cpu);
    for (unsigned i = 0; i < 6; i++) uc_reg_read(uc, native_debug_ids[i], &packet.debug[i]);
    common_copy_to_guest_required(output, &packet, sizeof(packet));
    common_errors_restore(saved);
}
void thread_native_cpu_write(uint64_t handle, uint64_t input, uint32_t flags)
{
    common_errors_t saved = common_errors_save();
    uc_engine *uc = runtime_thread_cpu(handle);
    native_thread_packet_t packet = {0};
    common_copy_from_guest_required(&packet, input, sizeof(packet));
    runtime_cpu_state_t before = {0};
    uc_win_x86_state_get(uc, &before);
    uc_win_x86_state_set(uc, &packet.cpu);
    if ((flags & 0x10) != 0)
        for (unsigned i = 0; i < 6; i++) uc_reg_write(uc, native_debug_ids[i], &packet.debug[i]);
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
