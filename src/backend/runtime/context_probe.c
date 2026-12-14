/* Actual-width GUEST accesses. Auxiliary contexts never become Uc CPU state. */
#include "runtime_int.h"

#if !defined(_WIN64)
#define PROBE_WIDTHS(X) X(1) X(2) X(4) X(8)
#define DECLARE_VALUE(n) \
    extern const uint8_t context_native_probe_read_##n[], context_native_probe_write_##n[];
PROBE_WIDTHS(DECLARE_VALUE)
#undef DECLARE_VALUE
#define DECLARE_CAS(n) \
    extern const uint8_t context_native_probe_cas_##n[], context_native_probe_cas_##n##_insn[];
PROBE_WIDTHS(DECLARE_CAS)
DECLARE_CAS(16)
#undef DECLARE_CAS
extern const uint8_t context_native_probe_touch_read[], context_native_probe_touch_write[];

static void native_cpu(runtime_cpu_state_t *cpu, native_probe_t *probe,
    uint64_t entry, uint64_t address)
{
    runtime_x86_platform_t platform = {0};
    runtime_x86_platform(&platform);
    cpu->segment[1] = platform.code64;
    cpu->segment[2] = platform.segment[2];
    cpu->pc = entry;
    cpu->eflags &= ~0x100u;
    cpu->gpr[1] = (uintptr_t)probe;
    cpu->gpr[2] = address;
}

static const uint8_t *native_value_instruction(unsigned size, bool write)
{
    switch (size) {
#define SELECT_VALUE(n) case n: return write ? context_native_probe_write_##n : context_native_probe_read_##n;
    PROBE_WIDTHS(SELECT_VALUE)
#undef SELECT_VALUE
    }
    __builtin_unreachable(); /* TCG loads/stores are 1,2,4,8 bytes. */
}

static bool native_value_access(uint64_t address, unsigned size, bool write,
    uint64_t *value, runtime_memory_exception_t *exception)
{
    runtime_thread_t *thread = runtime_current_thread();
    const uint8_t *instruction = native_value_instruction(size, write);
    native_probe_t probe = {.instruction = (uintptr_t)instruction};
    runtime_cpu_state_t cpu = {0};
    uc_win_x86_state_get(thread->active->uc, &cpu);
    native_cpu(&cpu, &probe, (uintptr_t)instruction, address);
    cpu.gpr[8] = write ? *value : 0;
    context_native_enter_probe(thread->active, &cpu, &probe);
    if (probe.exception.code != 0) {
        *exception = probe.exception;
        return false;
    }
    if (!write)
        *value = probe.result[0];
    return true;
}

bool context_native_permission_probe(const runtime_cpu_state_t *source, uint64_t address,
    bool write, runtime_memory_exception_t *out)
{
    runtime_thread_t *thread = runtime_current_thread();
    uint64_t instruction = (uintptr_t)(write ? context_native_probe_touch_write : context_native_probe_touch_read);
    native_probe_t probe = {.instruction = instruction};
    runtime_cpu_state_t cpu = *source;
    native_cpu(&cpu, &probe, instruction, address);
    context_native_enter_probe(thread->active, &cpu, &probe);
    if (probe.exception.code != 0) {
        *out = probe.exception;
        return false;
    }
    return true;
}

bool context_native_atomic_probe(const runtime_cpu_state_t *source, uint64_t address, unsigned size,
    const runtime_atomic_value_t *compare, const runtime_atomic_value_t *value,
    runtime_atomic_value_t *observed, runtime_memory_fault_t *fault)
{
    const uint8_t *entry = NULL, *instruction = NULL;
    switch (size) {
#define SELECT_CAS(n) case n: entry = context_native_probe_cas_##n; instruction = context_native_probe_cas_##n##_insn; break;
    PROBE_WIDTHS(SELECT_CAS)
    SELECT_CAS(16)
#undef SELECT_CAS
    }
    native_probe_t probe = {.instruction = (uintptr_t)instruction};
    runtime_cpu_state_t cpu = *source;
    native_cpu(&cpu, &probe, (uintptr_t)entry, address);
    cpu.gpr[8] = compare->lo;
    cpu.gpr[9] = compare->hi;
    cpu.gpr[10] = value->lo;
    cpu.gpr[11] = value->hi;
    context_native_enter_probe(runtime_current_thread()->active, &cpu, &probe);
    if (probe.exception.code != 0) {
        fault->exception = probe.exception;
        fault->error = UC_ERR_EXCEPTION;
        bool memory_fault = probe.exception.code == STATUS_ACCESS_VIOLATION ||
            probe.exception.code == STATUS_GUARD_PAGE_VIOLATION || probe.exception.code == STATUS_STACK_OVERFLOW;
        bool general_protection = probe.exception.code == STATUS_ACCESS_VIOLATION &&
            probe.exception.nparams == 2 && probe.exception.information[0] == 0 &&
            probe.exception.information[1] == UINT64_MAX;
        if (memory_fault && !general_protection) {
            MEMORY_BASIC_INFORMATION64 info = {0};
            bool committed = common_query_guest(probe.exception.information[1], &info) == 0 && info.State == MEM_COMMIT;
            fault->error = committed ? UC_ERR_WRITE_PROT : UC_ERR_WRITE_UNMAPPED;
        }
        return false;
    }
    observed->lo = probe.result[0];
    observed->hi = size == 16 ? probe.result[1] : 0;
    return true;
}
#else
#define DECLARE_VALUE(n) extern const uint8_t context_value_read_##n[], context_value_write_##n[];
DECLARE_VALUE(1) DECLARE_VALUE(2) DECLARE_VALUE(4) DECLARE_VALUE(8)
#undef DECLARE_VALUE
static bool native_value_access(uint64_t address, unsigned size, bool write,
    uint64_t *value, runtime_memory_exception_t *exception)
{
    const uint8_t *instruction = NULL;
    switch (size) {
#define SELECT_VALUE(n) case n: instruction = write ? context_value_write_##n : context_value_read_##n; break;
    SELECT_VALUE(1) SELECT_VALUE(2) SELECT_VALUE(4) SELECT_VALUE(8)
#undef SELECT_VALUE
    }
    runtime_thread_t *thread = runtime_current_thread();
    runtime_frame_t *frame = thread->active;
    runtime_probe_t probe = {.address = (uintptr_t)address, .write = write,
        .exception.code = STATUS_PENDING, .instruction = instruction, .value = write ? *value : 0};
    CONTEXT *guest = common_context_init(__builtin_alloca(g_context_size));
    context_cpu_export(frame->uc, guest);
    guest->EFlags &= ~0x100u;
    guest->Rip = (uintptr_t)instruction;
    guest->Rcx = (uintptr_t)&probe;
    guest->Rdx = address;
    guest->R8 = probe.value;
    thread->probe = &probe;
    context_enter_guest(frame, guest, NULL);
    thread->probe = NULL;
    if (probe.exception.code != 0) {
        *exception = probe.exception;
        return false;
    }
    if (!write)
        *value = probe.value;
    return true;
}
#endif

bool runtime_probe_read(uint64_t address, unsigned size, uint64_t *value,
    runtime_memory_exception_t *exception)
{
    return native_value_access(address, size, false, value, exception);
}

bool runtime_probe_write(uint64_t address, unsigned size, uint64_t value,
    runtime_memory_exception_t *exception)
{
    return native_value_access(address, size, true, &value, exception);
}
