#ifndef WINUC_THREAD_CONTEXT_AMD64_H
#define WINUC_THREAD_CONTEXT_AMD64_H
#include <string.h>
#include "backend/runtime/context/state.h"
#include "backend/runtime/wow64/context/native.h"

#if defined(WINUC_WOW64_NATIVE)
#else
struct _CONTEXT_EX;
NTSYSAPI DWORD64 NTAPI RtlGetExtendedFeaturesMask(struct _CONTEXT_EX *context);
NTSYSAPI void * NTAPI RtlLocateExtendedFeature(struct _CONTEXT_EX *context,
    ULONG feature, PULONG length);
#endif

typedef NTSTATUS (NTAPI *thread_copy_context_t)(PCONTEXT, ULONG, PCONTEXT);

/**
 * @brief 在调用方缓冲区的异常边界内读取 AMD64 CONTEXT 的现场组标记。
 * @param context 调用方传入的 AMD64 现场。
 * @param[out] flags 可读时接收 ContextFlags。
 * @return 成功时为 0，访问故障返回 STATUS_ACCESS_VIOLATION。
 */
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

/**
 * @brief 复制选定的 AMD64 现场组，并填入 Uc 负责的调试寄存器和调用方已有 AVX 组件。
 * @param copy_context 当前实际 ABI 的 RtlCopyContext 入口。
 * @param[in,out] destination 接收所选现场组的 CONTEXT。
 * @param source 提供系统复制所需的 CONTEXT。
 * @param flags 请求复制的 Windows CONTEXT 组掩码。
 * @param debug 可选六元素数组，按 DR0、DR1、DR2、DR3、DR6、DR7 的顺序补入 Uc 数据。
 * @param output 可选 Uc 现场，提供请求且已启用的 AVX 组高半部。
 * @return 系统复制状态，调用方缓冲区访问故障转换为 STATUS_ACCESS_VIOLATION。
 */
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
            void *avx = wow64_amd64_context_active_avx(destination);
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
