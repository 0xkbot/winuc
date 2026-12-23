#include "../runtime.h"
#include "../wow64/wow64.h"

void runtime_atomic_cmpxchg_direct(uint64_t address, unsigned size,
    const runtime_atomic_value_t * compare, const runtime_atomic_value_t * value,
    runtime_atomic_value_t * observed)
{
#if !defined(_WIN64)
    if (size == 16 || memory_uses_amd64(address, size)) {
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
    context_transfer(tls->record, false, tls->context.host_context);
    __builtin_unreachable();
}

void runtime_atomic_cmpxchg_probe(uint64_t address, unsigned size,
    const runtime_atomic_value_t * compare, const runtime_atomic_value_t * value,
    runtime_atomic_value_t * observed)
{
    runtime_host_tls_t * tls = common_thread_tls();
    runtime_cpu_state_t cpu = {0};
    uc_win_x86_state_get(tls->record->runtime_thread_uc, &cpu);
    DWORD length = (DWORD)g_context_size;
    BYTE * storage = __builtin_alloca(length);
    CONTEXT * next = NULL;
    if (!InitializeContext2(storage, g_context_flags, &next, &length, g_context_xstate))
        common_failure_fatal("runtime_failure operation=InitializeContext2(CAS) error=%u", (unsigned)GetLastError());
    context_cpu_write(&cpu, next);
    next->EFlags &= ~(0x100u | 0x400u);
    uintptr_t arguments[] = {(uintptr_t)address, size, (uintptr_t)compare,
        (uintptr_t)value, (uintptr_t)observed};
#if defined(_WIN64)
    next->Rip = (uintptr_t)context_atomic_call;
    next->Rsp = cpu.gpr[4] - 8;
    next->Rcx = (uintptr_t)arguments; next->Rdx = cpu.pc;
#else
    next->Eip = (DWORD)(uintptr_t)context_atomic_call;
    next->Esp = (DWORD)(cpu.gpr[4] - 4);
    next->Ecx = (DWORD)(uintptr_t)arguments; next->Edx = (DWORD)cpu.pc;
#endif
    volatile bool resumed = false;
    context_host_capture(tls->context.host_context);
    if (!resumed) {
        resumed = true;
        context_transfer(tls->record, true, next);
        __builtin_unreachable();
    }
    tls->context.host_context->ContextFlags = 0;
}
