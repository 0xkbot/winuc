#include "../runtime_int.h"
#include <string.h>

runtime_access_result_t runtime_access_result(uc_engine * uc, uint64_t address,
    uc_mem_type access, uc_err * error)
{
    (void)uc;
    region_info_t region = {0};
    if (access == UC_MEM_FETCH && !region_lookup(address, &region)) return RUNTIME_ACCESS_NATIVE;
    MEMORY_BASIC_INFORMATION info = {0};
    if (!VirtualQuery((const void *)(uintptr_t)address, &info, sizeof(info)))
        common_failure_fatal("runtime_failure operation=VirtualQuery(access) error=%u", (unsigned)GetLastError());
    if (info.State != MEM_COMMIT || (info.Protect & (PAGE_GUARD | PAGE_NOACCESS)))
        return RUNTIME_ACCESS_WINDOWS;
    if (access == UC_MEM_FETCH) {
        if (region.current_x) return RUNTIME_ACCESS_RETRY;
        *error = UC_ERR_FETCH_PROT;
        return RUNTIME_ACCESS_FAULT;
    }
    DWORD allowed = access == UC_MEM_WRITE
        ? PAGE_READWRITE | PAGE_WRITECOPY | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY
        : PAGE_READONLY | PAGE_READWRITE | PAGE_WRITECOPY | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY;
    return (info.Protect & allowed) ? RUNTIME_ACCESS_RETRY : RUNTIME_ACCESS_WINDOWS;
}

__declspec(noreturn) void runtime_access_guest(uintptr_t actual, unsigned size, bool write, uint64_t value,
    uint64_t * result)
{
    if (write) memcpy((void *)actual, &value, size);
    else memcpy(result, (const void *)actual, size);
    runtime_host_tls_t * tls = common_thread_tls();
    context_transfer(tls->record, false, tls->context.host_context);
    __builtin_unreachable();
}

static uint64_t access_guest_call(uc_engine * uc, uint64_t address, unsigned size,
    bool write, uint64_t value)
{
    runtime_host_tls_t * tls = common_thread_tls();
    runtime_cpu_state_t cpu = {0};
    uc_win_x86_state_get(uc, &cpu);
    DWORD length = (DWORD)g_context_size;
    BYTE * storage = __builtin_alloca(length);
    CONTEXT * next = NULL;
    if (!InitializeContext2(storage, g_context_flags, &next, &length, g_context_xstate))
        common_failure_fatal("runtime_failure operation=InitializeContext2(memory access) error=%u", (unsigned)GetLastError());
    context_cpu_write(&cpu, next);
    next->EFlags &= ~(0x100u | 0x400u);
    uint64_t result = 0;
#if defined(_WIN64)
    uintptr_t arguments[] = {(uintptr_t)address, size, write, (uintptr_t)value,
        (uintptr_t)&result};
    next->Rip = (uintptr_t)context_access_call;
    next->Rsp = cpu.gpr[4] - 8;
    next->Rcx = (uintptr_t)arguments; next->Rdx = cpu.pc;
#else
    uintptr_t arguments[] = {(uintptr_t)address, size, write, (uintptr_t)value,
        (uintptr_t)(value >> 32), (uintptr_t)&result};
    next->Eip = (DWORD)(uintptr_t)context_access_call;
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
    return result;
}

uint64_t runtime_access_read(uc_engine * uc, uint64_t address, unsigned size)
{ return access_guest_call(uc, address, size, false, 0); }
void runtime_access_write(uc_engine * uc, uint64_t address, unsigned size, uint64_t value)
{ access_guest_call(uc, address, size, true, value); }
