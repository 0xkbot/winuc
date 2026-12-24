#include "../runtime.h"
#include <string.h>

__declspec(noreturn) void runtime_access_guest(uintptr_t actual, unsigned size, bool write, uint64_t value,
    uint64_t * result)
{
    if (write) memcpy((void *)actual, &value, size);
    else memcpy(result, (const void *)actual, size);
    runtime_host_tls_t * tls = common_thread_tls();
    context_switch(&tls->record, NULL);
    __builtin_unreachable();
}

static uint64_t access_guest_call(uc_engine * uc, uint64_t address, unsigned size,
    bool write, uint64_t value)
{
    runtime_host_tls_t * tls = common_thread_tls();
    runtime_cpu_state_t cpu = {0};
    uc_win_cpu_state_get(uc, &cpu);
    uint64_t result = 0;
#if defined(_WIN64)
    uintptr_t arguments[] = {(uintptr_t)address, size, write, (uintptr_t)value,
        (uintptr_t)&result};
#else
    uintptr_t arguments[] = {(uintptr_t)address, size, write, (uintptr_t)value,
        (uintptr_t)(value >> 32), (uintptr_t)&result};
    context_guest_use_host_code(&cpu);
#endif
    cpu.eflags &= ~(0x100u | 0x400u);
    cpu.gpr[4] -= sizeof(uintptr_t);
    cpu.gpr[1] = (uintptr_t)arguments;
    cpu.gpr[2] = cpu.pc;
    cpu.pc = (uintptr_t)context_access_call;
    context_switch(&tls->record, &cpu);
    return result;
}

uint64_t runtime_access_read(uc_engine * uc, uint64_t address, unsigned size)
{ return access_guest_call(uc, address, size, false, 0); }
void runtime_access_write(uc_engine * uc, uint64_t address, unsigned size, uint64_t value)
{ access_guest_call(uc, address, size, true, value); }
