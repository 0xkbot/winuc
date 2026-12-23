#include "../runtime.h"
#include "platform.h"
#if defined(WINUC_WOW64)
extern const uint8_t winuc_amd64_context_access_call[], winuc_amd64_context_atomic_call[];
#endif
extern bool uc_win_x86_is_amd64(uc_engine *uc);

void runtime_atomic_cmpxchg_direct(uint64_t address, unsigned size,
    const runtime_atomic_value_t * compare, const runtime_atomic_value_t * value,
    runtime_atomic_value_t * observed)
{
#if defined(WINUC_WOW64)
    wow64_atomic_cmpxchg(address, size, compare, value, observed);
#else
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
#endif
}

__declspec(noreturn) void runtime_atomic_guest(uintptr_t address, unsigned size,
    const runtime_atomic_value_t * compare, const runtime_atomic_value_t * value,
    runtime_atomic_value_t * observed)
{
    runtime_atomic_cmpxchg_direct(address, size, compare, value, observed);
    runtime_host_tls_t * tls = common_thread_tls();
#if defined(WINUC_WOW64_NATIVE)
    uint32_t record_address = 0, env_address = 0;
    memcpy(&record_address, (const BYTE *)tls + runtime_tls_record_offset, 4);
    memcpy(&env_address, (const BYTE *)tls + runtime_tls_context_offset, 4);
    context_thread_env_t *env = (context_thread_env_t *)(uintptr_t)env_address;
    runtime_thread_record_t *record = (runtime_thread_record_t *)(uintptr_t)record_address;
#elif defined(WINUC_WOW64)
    context_thread_env_t *env = tls->context;
    runtime_thread_record_t *record = tls->record;
#else
    context_transfer(tls->record, false, tls->context->host_context);
    __builtin_unreachable();
#endif
#if defined(WINUC_WOW64_NATIVE) || defined(WINUC_WOW64)
    uint64_t host = 0;
    memcpy(&host, (const BYTE *)env + context_host_pointer_offset, 8);
    context_transfer(record, false, (const void *)(uintptr_t)host);
#endif
    __builtin_unreachable();
}

#if !defined(WINUC_WOW64_NATIVE)
void runtime_atomic_cmpxchg_probe(uint64_t address, unsigned size,
    const runtime_atomic_value_t * compare, const runtime_atomic_value_t * value,
    runtime_atomic_value_t * observed)
{
    runtime_host_tls_t *tls = common_thread_tls();
    runtime_thread_record_t *record = tls->record;
    context_thread_env_t *env = tls->context;
    uc_engine *target_uc = record->runtime_thread_uc;
    uint64_t host_address = 0, guest_address = 0;
#if defined(WINUC_WOW64) || defined(WINUC_WOW64_NATIVE)
    memcpy(&host_address, (const BYTE *)env + context_host_pointer_offset, 8);
    memcpy(&guest_address, (const BYTE *)env + context_guest_pointer_offset, 8);
#else
    host_address = (uintptr_t)env->host_context; guest_address = (uintptr_t)env->guest_context;
#endif
    void *next = (void *)(uintptr_t)guest_address;
    memcpy((BYTE *)next + context_system_flags_offset, &g_context_flags, 4);
    context_guest_export(target_uc, next);
    uint64_t pc = 0, sp = 0;
    bool amd64 = uc_win_x86_is_amd64(target_uc);
    if (amd64) {
        uc_reg_read(target_uc, UC_X86_REG_RIP, &pc);
        uc_reg_read(target_uc, UC_X86_REG_RSP, &sp);
    } else {
        uint32_t eip = 0, esp = 0;
        uc_reg_read(target_uc, UC_X86_REG_EIP, &eip);
        uc_reg_read(target_uc, UC_X86_REG_ESP, &esp);
        pc = eip; sp = esp;
    }
    DWORD flags = 0;
    memcpy(&flags, (const BYTE *)next + context_system_eflags_offset, 4);
    flags &= ~(0x100u | 0x400u);
    memcpy((BYTE *)next + context_system_eflags_offset, &flags, 4);
    uint64_t arguments64[] = {address, size, (uintptr_t)compare, (uintptr_t)value, (uintptr_t)observed};
    uint32_t arguments32[] = {(uint32_t)address, size, (uint32_t)(uintptr_t)compare,
        (uint32_t)(uintptr_t)value, (uint32_t)(uintptr_t)observed};
    uint64_t entry = (uintptr_t)context_atomic_call;
#if defined(WINUC_WOW64)
    if (amd64) entry = (uintptr_t)winuc_amd64_context_atomic_call;
#endif
    uint64_t arguments = amd64 ? (uintptr_t)arguments64 : (uintptr_t)arguments32;
    sp -= amd64 ? 8 : 4;
#if defined(_WIN64) || defined(WINUC_WOW64)
    memcpy((BYTE *)next + context_system_pc_offset, &entry, 8);
    memcpy((BYTE *)next + context_system_sp_offset, &sp, 8);
    memcpy((BYTE *)next + context_system_cx_offset, &arguments, 8);
    memcpy((BYTE *)next + context_system_dx_offset, &pc, 8);
#else
    DWORD eip = (DWORD)entry, esp = (DWORD)sp, ecx = (DWORD)arguments, edx = (DWORD)pc;
    memcpy((BYTE *)next + context_system_pc_offset, &eip, 4);
    memcpy((BYTE *)next + context_system_sp_offset, &esp, 4);
    memcpy((BYTE *)next + context_system_cx_offset, &ecx, 4);
    memcpy((BYTE *)next + context_system_dx_offset, &edx, 4);
#endif
    volatile bool resumed = false;
    context_host_capture((void *)(uintptr_t)host_address);
    if (!resumed) {
        resumed = true;
        context_transfer(record, true, next);
        __builtin_unreachable();
    }
    DWORD clear = 0;
    memcpy((BYTE *)(uintptr_t)host_address + context_system_flags_offset, &clear, 4);

}

#endif
