/* 普通已提交R/W对齐页上的真实主机CAS。 */
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunused-function"
#include "runtime.h"
#pragma clang diagnostic pop
#include <intrin.h>

#if defined(_WIN64)
/* clang 的128位intrinsic需此局部目标特性，否则生成未提供的libatomic调用。 */
__attribute__((target("cx16")))
#endif
void runtime_atomic_cmpxchg_direct(uint64_t address, unsigned size,
    const runtime_atomic_value_t *compare, const runtime_atomic_value_t *value, runtime_atomic_value_t *observed)
{
    *observed = (runtime_atomic_value_t){0};
    switch (size) {
    case 1:
        observed->lo = (uint8_t)_InterlockedCompareExchange8((volatile char *)(uintptr_t)address,
            (char)value->lo, (char)compare->lo);
        return;
    case 2:
        observed->lo = (uint16_t)_InterlockedCompareExchange16((volatile short *)(uintptr_t)address,
            (short)value->lo, (short)compare->lo);
        return;
    case 4:
        observed->lo = (uint32_t)_InterlockedCompareExchange((volatile long *)(uintptr_t)address,
            (long)value->lo, (long)compare->lo);
        return;
    case 8:
        observed->lo = (uint64_t)_InterlockedCompareExchange64((volatile __int64 *)(uintptr_t)address,
            (__int64)value->lo, (__int64)compare->lo);
        return;
#if defined(_WIN64)
    case 16: {
        _Alignas(16) __int64 expected[2] = {(__int64)compare->lo, (__int64)compare->hi};
        _InterlockedCompareExchange128((volatile __int64 *)(uintptr_t)address,
            (__int64)value->hi, (__int64)value->lo, expected);
        observed->lo = (uint64_t)expected[0];
        observed->hi = (uint64_t)expected[1];
        return;
    }
#endif
    }
    __builtin_unreachable(); /* cputlb只传本架构实际CAS宽度。 */
}
