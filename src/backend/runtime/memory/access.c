#include "../runtime.h"
#include "platform.h"
#if defined(WINUC_WOW64)
extern const uint8_t winuc_amd64_context_access_call[], winuc_amd64_context_atomic_call[];
#endif
extern bool uc_win_x86_is_amd64(uc_engine *uc);
#include <string.h>

__declspec(noreturn) void runtime_access_guest(uintptr_t actual, unsigned size, bool write, uint64_t value,
    uint64_t * result)
{
    if (write) memcpy((void *)actual, &value, size);
    else memcpy(result, (const void *)actual, size);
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
static uint64_t access_guest_call(uc_engine * uc, uint64_t address, unsigned size,
    bool write, uint64_t value)
{
    runtime_host_tls_t *tls = common_thread_tls();
    runtime_thread_record_t *record = tls->record;
    context_thread_env_t *env = tls->context;
    uc_engine *target_uc = uc;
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
    uint64_t result = 0;
    uint64_t arguments64[] = {address, size, write, value, (uintptr_t)&result};
    uint32_t arguments32[] = {(uint32_t)address, size, write, (uint32_t)value,
        (uint32_t)(value >> 32), (uint32_t)(uintptr_t)&result};
    uint64_t entry = (uintptr_t)context_access_call;
#if defined(WINUC_WOW64)
    if (amd64) entry = (uintptr_t)winuc_amd64_context_access_call;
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
    return result;

}

uint64_t runtime_access_read(uc_engine * uc, uint64_t address, unsigned size)
{ return access_guest_call(uc, address, size, false, 0); }
void runtime_access_write(uc_engine * uc, uint64_t address, unsigned size, uint64_t value)
{ access_guest_call(uc, address, size, true, value); }

#endif
