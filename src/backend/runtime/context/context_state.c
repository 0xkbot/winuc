/* CPU/Windows CONTEXT 转换算法，按本次 ABI 共源编译；不访问 Unicorn 对象。 */
#include "backend/common/common.h"
#include "context_native.h"
#include <string.h>
#include "backend/common/common_abi_int.h"
#if defined(_WIN64)
#define CONTEXT_AMD64_COPY memcpy
#include "context_amd64_int.h"
#undef CONTEXT_AMD64_COPY
#endif

runtime_cpu_segment_t context_segment(uint16_t selector, uint64_t base)
{
    uint32_t attributes = 0, limit = 0;
    if ((selector & ~3u) != 0)
        __asm__ volatile("lar %w2,%0\n\tlsl %w2,%1"
            : "=r"(attributes), "=r"(limit) : "r"(selector) : "cc");
    return (runtime_cpu_segment_t){.selector = selector, .base = base,
        .limit = limit, .flags = attributes};
}

static BYTE *context_avx(CONTEXT *context, DWORD *length)
{
#if defined(UC_WIN_NATIVE64)
    typedef void *(NTAPI *locate_t)(void *, DWORD, DWORD *);
    const runtime_native_config_t *config = context_native_configuration();
    return ((locate_t)(uintptr_t)config->locate_xstate)(context + 1, XSTATE_AVX, length);
#else
    return LocateXStateFeature(context, XSTATE_AVX, length);
#endif
}

static DWORD64 context_xstate_mask(CONTEXT *context)
{
#if defined(UC_WIN_NATIVE64)
    typedef DWORD64 (NTAPI *mask_t)(void *);
    return ((mask_t)(uintptr_t)context_native_configuration()->get_xstate_mask)(context + 1);
#else
    DWORD64 mask = 0;
    if (!GetXStateFeaturesMask(context, &mask))
        common_failure_fatal(&(common_failure_t){.operation = "GetXStateFeaturesMask", .status = GetLastError()});
    return mask;
#endif
}

static void context_xstate_enable(CONTEXT *context)
{
#if defined(UC_WIN_NATIVE64)
    typedef void (NTAPI *mask_t)(void *, DWORD64);
    const runtime_native_config_t *config = context_native_configuration();
    ((mask_t)(uintptr_t)config->set_xstate_mask)(context + 1, g_context_xstate);
#else
    if (!SetXStateFeaturesMask(context, g_context_xstate))
        common_failure_fatal(&(common_failure_t){.operation = "SetXStateFeaturesMask", .status = GetLastError()});
#endif
}

static void context_state_export_range(const runtime_cpu_state_t *state, CONTEXT *context, unsigned gpr_count)
{
    common_errors_t saved = common_errors_save();
#if !defined(UC_WIN_NATIVE64)
    context->ContextFlags = g_context_flags;
#endif
#if defined(_WIN64)
    context_amd64_export_base(state, context, gpr_count);
#else
    context->SegEs = state->segment[0].selector;
    context->SegCs = state->segment[1].selector;
    context->SegSs = state->segment[2].selector;
    context->SegDs = state->segment[3].selector;
    context->SegFs = state->segment[4].selector;
    context->SegGs = state->segment[5].selector;
    context->Eip = (DWORD)state->pc;
    context->EFlags = state->eflags;
    context->Eax = (DWORD)state->gpr[0];
    context->Ecx = (DWORD)state->gpr[1];
    context->Edx = (DWORD)state->gpr[2];
    context->Ebx = (DWORD)state->gpr[3];
    context->Esp = (DWORD)state->gpr[4];
    context->Ebp = (DWORD)state->gpr[5];
    context->Esi = (DWORD)state->gpr[6];
    context->Edi = (DWORD)state->gpr[7];
    memcpy(context->ExtendedRegisters, state->fx, sizeof(state->fx));
#endif
    if ((g_context_xstate & XSTATE_MASK_AVX) != 0) {
        DWORD length = 0;
        BYTE *avx = context_avx(context, &length);
        memcpy(avx, state->ymmh, length);
        context_xstate_enable(context);
    }
    common_errors_restore(saved);
}

void context_state_export(const runtime_cpu_state_t *state, CONTEXT *context)
{
    context_state_export_range(state, context, 16);
}
#if defined(UC_WIN_NATIVE64)
/* The target already holds the matching GUEST Windows exit fields. */
void context_state_export_compatibility(const runtime_cpu_state_t *state, CONTEXT *context)
{
    context_state_export_range(state, context, 12);
}
#endif

void context_state_import(runtime_cpu_state_t *state, const CONTEXT *context)
{
    common_errors_t saved = common_errors_save();
#if defined(_WIN64)
    context_amd64_import_base(state, context);
#else
    if ((context->ContextFlags & CONTEXT_INTEGER) == CONTEXT_INTEGER) {
        state->gpr[0] = context->Eax;
        state->gpr[1] = context->Ecx;
        state->gpr[2] = context->Edx;
        state->gpr[3] = context->Ebx;
        state->gpr[6] = context->Esi;
        state->gpr[7] = context->Edi;
    }
    if ((context->ContextFlags & CONTEXT_CONTROL) == CONTEXT_CONTROL) {
        state->pc = context->Eip;
        state->eflags = context->EFlags;
        state->gpr[4] = context->Esp;
        state->gpr[5] = context->Ebp;
        state->segment[1].selector = (uint16_t)context->SegCs;
        state->segment[2].selector = (uint16_t)context->SegSs;
    }
    if ((context->ContextFlags & CONTEXT_SEGMENTS) == CONTEXT_SEGMENTS) {
        state->segment[0].selector = (uint16_t)context->SegEs;
        state->segment[3].selector = (uint16_t)context->SegDs;
        state->segment[4].selector = (uint16_t)context->SegFs;
        state->segment[5].selector = (uint16_t)context->SegGs;
    }
    if ((context->ContextFlags & CONTEXT_EXTENDED_REGISTERS) == CONTEXT_EXTENDED_REGISTERS)
        memcpy(state->fx, context->ExtendedRegisters, 288);
#endif
    if ((g_context_xstate & XSTATE_MASK_AVX) != 0 &&
        (context->ContextFlags & CONTEXT_XSTATE) == CONTEXT_XSTATE) {
        DWORD64 mask = context_xstate_mask((CONTEXT *)context);
        if ((mask & XSTATE_MASK_AVX) != 0) {
            DWORD length = 0;
            BYTE *avx = context_avx((CONTEXT *)context, &length);
#if defined(_WIN64)
            memcpy(state->ymmh, avx, length);
#else
            /* CONTEXT32 does not represent YMM8-YMM15. */
            memcpy(state->ymmh, avx, 128);
#endif
        } else {
#if defined(_WIN64)
            memset(state->ymmh, 0, sizeof(state->ymmh));
#else
            memset(state->ymmh, 0, 128);
#endif
        }
    }
    common_errors_restore(saved);
}

void context_state_capture(runtime_cpu_state_t *state, const CONTEXT *context)
{
    common_errors_t saved = common_errors_save();
    runtime_cpu_state_t captured;
    memset(&captured, 0, sizeof(captured));
    memcpy(captured.segment, state->segment, sizeof(captured.segment));
#if !defined(_WIN64)
    memcpy(captured.gpr + 8, state->gpr + 8, 8 * sizeof(uint64_t));
    memcpy(captured.fx + 288, state->fx + 288, 128);
    memcpy(captured.ymmh + 128, state->ymmh + 128, 128);
#endif
    const uint16_t control = 0x037f;
    const uint32_t mxcsr = 0x1f80;
    memcpy(captured.fx, &control, sizeof(control));
    memcpy(captured.fx + 24, &mxcsr, sizeof(mxcsr));
    context_state_import(&captured, context);
    if ((context->ContextFlags & CONTEXT_CONTROL) == CONTEXT_CONTROL) {
        captured.segment[1] = context_segment((uint16_t)context->SegCs, 0);
        captured.segment[2] = context_segment((uint16_t)context->SegSs, 0);
    }
    if ((context->ContextFlags & CONTEXT_SEGMENTS) == CONTEXT_SEGMENTS) {
        uint64_t teb32 = 0, teb64 = context_teb64();
#if defined(UC_WIN_NATIVE64)
        BYTE *teb = (BYTE *)(uintptr_t)teb64;
        teb32 = (uintptr_t)(teb + *(volatile int32_t *)(teb + 0x180c));
#elif !defined(_WIN64)
        teb32 = (uintptr_t)NtCurrentTeb();
#endif
        captured.segment[0] = context_segment((uint16_t)context->SegEs, 0);
        captured.segment[3] = context_segment((uint16_t)context->SegDs, 0);
        captured.segment[4] = context_segment((uint16_t)context->SegFs, teb32);
        captured.segment[5] = context_segment((uint16_t)context->SegGs, teb64);
    }
    memcpy(state, &captured, sizeof(captured));
    common_errors_restore(saved);
}
