#include "../runtime.h"

#if !defined(_WIN64)
#include "backend/runtime/wow64/runtime.h"
#endif

/* These entries encode the physical access width. Their only data inputs
 * are the target and a scalar belonging to the still-live HOST frame. */
#define ACCESS_ENTRIES(name) \
    extern const BYTE name##_1[], name##_2[], name##_4[], name##_8[]; \
    static const BYTE *const name[] = {name##_1, name##_2, name##_4, name##_8}

ACCESS_ENTRIES(context_guest_read);
ACCESS_ENTRIES(context_guest_write);
#if !defined(_WIN64)
ACCESS_ENTRIES(wow64_guest_read);
ACCESS_ENTRIES(wow64_guest_write);
#endif
#undef ACCESS_ENTRIES

static void native_access(uc_engine *uc, gaddr_t address, unsigned size, bool write, uint64_t *value)
{
    runtime_host_tls_t *tls = common_thread_tls();
    runtime_cpu_state_t cpu = {0};
    uc_win_cpu_state_get(uc, &cpu);
    cpu.eflags &= ~(0x100u | 0x400u);
    unsigned width = __builtin_ctz(size);
    const BYTE *entry = (write ? context_guest_write : context_guest_read)[width];
#if !defined(_WIN64)
    bool amd64 = (cpu.segment[1].flags & CONTEXT_LONG_CODE) != 0;
    if (amd64)
        entry = (write ? wow64_guest_write : wow64_guest_read)[width];
#else
    const bool amd64 = true;
#endif

    if (amd64) {
        cpu.gpr[4] -= sizeof(uint64_t);
        cpu.gpr[1] = address;
        cpu.gpr[2] = (uintptr_t)value;
        cpu.gpr[11] = cpu.pc;
    } else {
        cpu.gpr[4] -= sizeof(uint32_t);
        cpu.gpr[0] = address;
        cpu.gpr[1] = cpu.pc;
        cpu.gpr[2] = (uintptr_t)value;
    }
    cpu.pc = (uintptr_t)entry;
    context_switch(&tls->record, &cpu);
}

uint64_t runtime_access_read(uc_engine *uc, gaddr_t address, unsigned size)
{
    uint64_t value = 0;
    native_access(uc, address, size, false, &value);
    return value;
}

void runtime_access_write(uc_engine *uc, gaddr_t address, unsigned size, uint64_t value)
{
    native_access(uc, address, size, true, &value);
}
