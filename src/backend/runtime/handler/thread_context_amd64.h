#ifndef WINUC_THREAD_CONTEXT_AMD64_H
#define WINUC_THREAD_CONTEXT_AMD64_H
#include "backend/runtime/context/context.h"
#include <string.h>

#if defined(WINUC_WOW64_NATIVE)
#include "backend/runtime/wow64/native.h"
#else
struct _CONTEXT_EX;
NTSYSAPI DWORD64 NTAPI RtlGetExtendedFeaturesMask(struct _CONTEXT_EX *context);
NTSYSAPI void * NTAPI RtlLocateExtendedFeature(struct _CONTEXT_EX *context,
    ULONG feature, PULONG length);
#endif

typedef NTSTATUS (NTAPI *thread_copy_context_t)(PCONTEXT, ULONG, PCONTEXT);

static inline NTSTATUS thread_context_flags_amd64(const CONTEXT *context, DWORD *flags)
{
    __try {
        *flags = *(const volatile DWORD *)&context->ContextFlags;
    } __except (GetExceptionCode() == (DWORD)0xc0000005u
        || GetExceptionCode() == (DWORD)0xc0000006u
        ? EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH) {
        return (NTSTATUS)0xc0000005u;
    }
    return 0;
}

static inline NTSTATUS thread_context_copy_amd64(thread_copy_context_t copy_context,
    CONTEXT *destination, CONTEXT *source, DWORD flags, const uint64_t *debug,
    const runtime_cpu_state_t *output)
{
    __try {
        /* Get overlays only the debug registers virtualized by Uc. */
        if (debug) flags &= ~(CONTEXT_DEBUG_REGISTERS & ~CONTEXT_AMD64);
        bool copy_avx = output && (flags & CONTEXT_XSTATE) == CONTEXT_XSTATE;
        if (output) flags &= ~(CONTEXT_XSTATE & ~CONTEXT_AMD64);
        NTSTATUS status = copy_context(destination, flags, source);
        if (status < 0) return status;
        /* The system copy can cover FltSave without the top-level MxCsr. */
        if ((flags & CONTEXT_FLOATING_POINT) == CONTEXT_FLOATING_POINT)
            destination->MxCsr = source->MxCsr;
        if (debug) {
            destination->Dr0 = debug[0];
            destination->Dr1 = debug[1];
            destination->Dr2 = debug[2];
            destination->Dr3 = debug[3];
            destination->Dr6 = debug[4];
            destination->Dr7 = debug[5];
        }
        if (copy_avx) {
            /* Overlay the live component without replacing the system's XSTATE header. */
#if defined(WINUC_WOW64_NATIVE)
            void *avx = wow64_context_active_avx(destination);
#else
            struct _CONTEXT_EX *extended = (void *)(destination + 1);
            void *avx = RtlGetExtendedFeaturesMask(extended) & XSTATE_MASK_AVX
                ? RtlLocateExtendedFeature(extended, XSTATE_AVX, NULL) : NULL;
#endif
            if (avx) memcpy(avx, output->ymmh, sizeof(output->ymmh));
        }
        return status;
    } __except (GetExceptionCode() == (DWORD)0xc0000005u
        || GetExceptionCode() == (DWORD)0xc0000006u
        ? EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH) {
        return (NTSTATUS)0xc0000005u;
    }
}

#endif
