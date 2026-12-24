#ifndef WINUC_THREAD_CONTEXT_AMD64_H
#define WINUC_THREAD_CONTEXT_AMD64_H
#include "backend/common/common.h"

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
    CONTEXT *destination, CONTEXT *source, DWORD flags, const uint64_t *debug)
{
    __try {
        /* Get overlays only the debug registers virtualized by Uc. */
        if (debug) flags &= ~(CONTEXT_DEBUG_REGISTERS & ~CONTEXT_AMD64);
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
        return status;
    } __except (GetExceptionCode() == (DWORD)0xc0000005u
        || GetExceptionCode() == (DWORD)0xc0000006u
        ? EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH) {
        return (NTSTATUS)0xc0000005u;
    }
}

#endif
