#include "../runtime.h"
#include "backend/runtime/wow64/runtime.h"

void runtime_atomic_cmpxchg_direct(uint64_t address, unsigned size,
    const runtime_atomic_value_t * compare, const runtime_atomic_value_t * value,
    runtime_atomic_value_t * observed)
{
#if !defined(_WIN64)
    if (size == 16 || memory_range_exceeds_pe32(address, size)) {
        wow64_atomic_cmpxchg(address, size, compare, value, observed);
        return;
    }
#endif
    const uint8_t * target = NULL;
    switch (size) {
    case 1: target = context_atomic_cas_1; break;
    case 2: target = context_atomic_cas_2; break;
    case 4: target = context_atomic_cas_4; break;
    case 8: target = context_atomic_cas_8; break;
#if defined(_WIN64)
    case 16: target = context_atomic_cas_16; break;
#endif
    }
    void (*operation)(uintptr_t, const runtime_atomic_value_t *,
        const runtime_atomic_value_t *, runtime_atomic_value_t *) = (void *)target;
    operation((uintptr_t)address, compare, value, observed);
}

__declspec(noreturn) void runtime_atomic_guest(uintptr_t address, unsigned size,
    const runtime_atomic_value_t * compare, const runtime_atomic_value_t * value,
    runtime_atomic_value_t * observed)
{
    runtime_atomic_cmpxchg_direct(address, size, compare, value, observed);
    runtime_host_tls_t * tls = common_thread_tls();
    context_switch(&tls->record, NULL);
    __builtin_unreachable();
}

void runtime_atomic_cmpxchg_probe(uint64_t address, unsigned size,
    const runtime_atomic_value_t * compare, const runtime_atomic_value_t * value,
    runtime_atomic_value_t * observed)
{
    runtime_host_tls_t * tls = common_thread_tls();
    runtime_cpu_state_t cpu = {0};
    uc_win_cpu_state_get(tls->record.runtime_thread_uc, &cpu);
    cpu.eflags &= ~(0x100u | 0x400u);
#if !defined(_WIN64)
    if (cpu.segment[1].flags & CONTEXT_LONG_CODE) {
        cpu.gpr[4] -= sizeof(uint64_t);
        cpu.gpr[1] = address;
        cpu.gpr[2] = size;
        cpu.gpr[8] = (uintptr_t)compare;
        cpu.gpr[9] = (uintptr_t)value;
        cpu.gpr[10] = (uintptr_t)observed;
        cpu.gpr[11] = cpu.pc;
        cpu.pc = (uintptr_t)wow64_guest_cmpxchg;
        context_switch(&tls->record, &cpu);
        return;
    }
#endif
    uintptr_t arguments[] = {(uintptr_t)address, size, (uintptr_t)compare,
        (uintptr_t)value, (uintptr_t)observed};
    cpu.gpr[4] -= sizeof(uintptr_t);
    cpu.gpr[1] = (uintptr_t)arguments;
    cpu.gpr[2] = cpu.pc;
    cpu.pc = (uintptr_t)context_atomic_call;
    context_switch(&tls->record, &cpu);
}
