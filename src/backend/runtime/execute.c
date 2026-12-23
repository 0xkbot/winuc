#include "qemu/osdep.h"
#if !defined(WINUC_NATIVE_ABI)
#include "uc_priv.h"
#endif
#include "runtime.h"
#include <stdio.h>
#if !defined(_WIN64)
#include "wow64/wow64.h"
void wow64_memory_read(gaddr_t address, void *bytes, uint64_t size);
extern const uint8_t winuc_amd64_context_exception_call[];
#endif
NTSYSAPI NTSTATUS NTAPI NtRaiseException(EXCEPTION_RECORD * record, CONTEXT * context, BOOLEAN first);

__declspec(noreturn) void runtime_exception_raise(EXCEPTION_RECORD * record, CONTEXT * fault, BOOLEAN first)
{
    NTSTATUS status = NtRaiseException(record, fault, first);
    common_failure_fatal("runtime_failure operation=NtRaiseException status=0x%08x", (unsigned)status);
}

#if !defined(WINUC_NATIVE_ABI)
static void *environment_pointer(context_thread_env_t *env, uint32_t offset)
{
    uint64_t pointer = 0;
    memcpy(&pointer, (char *)env + offset, 8);
    return (void *)(uintptr_t)pointer;
}
static void system_value(void *target, uint32_t offset, uint64_t value)
{
    memcpy((char *)target + offset, &value, 8);
}
static void system_flags(void *target, DWORD flags)
{
    memcpy((char *)target + context_system_flags_offset, &flags, 4);
}
static uint64_t cpu_register(uc_engine *uc, int id)
{
    uint64_t value = 0;
    uc_reg_read(uc, id, &value);
    return value;
}


uc_err runtime_init(uc_engine * uc)
{
    if (!runtime_host_tls_block.context) context_env_prepare();
    if (!common_host_tls_slot) context_env_open(CONTEXT_ENV_ORIGIN_HOST);
    INITIAL_TEB stack = {0};
    NTSTATUS status = RtlCreateUserStack(0, 0, 0, g_page_size, g_allocation_granularity, &stack);
    if (status < 0) return UC_ERR_NOMEM;
    runtime_host_tls_t * tls = common_thread_tls();
    uc->win_stack_allocation_base = (uintptr_t)stack.StackAllocationBase;
    uintptr_t base = (uintptr_t)stack.StackBase, limit = (uintptr_t)stack.StackLimit;
    uintptr_t allocation = (uintptr_t)stack.StackAllocationBase;
    memcpy((char *)tls->context + context_guest_stack_base_offset, &base, sizeof(base));
    memcpy((char *)tls->context + context_guest_stack_limit_offset, &limit, sizeof(limit));
    memcpy((char *)tls->context + context_guest_stack_allocation_offset, &allocation, sizeof(allocation));
#if defined(WINUC_WOW64)
    /* Both modes execute on this one actual GUEST allocation. */
    uint64_t base64 = (uintptr_t)stack.StackBase;
    uint64_t limit64 = (uintptr_t)stack.StackLimit;
    uint64_t allocation64 = (uintptr_t)stack.StackAllocationBase;
    memcpy((BYTE *)tls->context + context_guest_teb64_stack_base_offset, &base64, 8);
    memcpy((BYTE *)tls->context + context_guest_teb64_stack_limit_offset, &limit64, 8);
    memcpy((BYTE *)tls->context + context_guest_teb64_stack_allocation_offset, &allocation64, 8);
#endif
    uc->win = true;
    runtime_thread_register(uc);
    runtime_thread_open();
    return UC_ERR_OK;
}

void runtime_cpu_init(uc_engine * uc)
{
    runtime_host_tls_t * tls = common_thread_tls();
    uintptr_t base = 0;
    memcpy(&base, (char *)tls->context + context_guest_stack_base_offset, sizeof(base));
    uc_win_x86_attach(uc, base - 0x100);
    runtime_cache_attach(uc);
}

void runtime_exit_request(uc_engine * uc)
{
    uc->exit_request = true;
    cpu_exit(uc->cpu);
}
void runtime_cpu_exception(uc_engine * uc, const runtime_exception_facts_t * facts)
{
    uc->win_exit.cpu_fault = *facts;
    uc->win_exit.kind = RUNTIME_EXIT_CPU_FAULT;
    runtime_exit_request(uc);
}
void runtime_memory_fault(uc_engine * uc, const EXCEPTION_RECORD64 * record)
{
    uc->win_exit.memory_fault = *record;
    uc->win_exit.kind = RUNTIME_EXIT_MEMORY_FAULT;
    runtime_exit_request(uc);
}

void runtime_execute(uc_engine * uc)
{
    runtime_host_tls_t * tls = common_thread_tls();
    void *next = environment_pointer(tls->context, context_guest_pointer_offset);
    void *host = environment_pointer(tls->context, context_host_pointer_offset);
    BYTE *fault_storage = __builtin_alloca((size_t)g_context_size);
    void *fault = NULL;
#if !defined(_WIN64)
    CONTEXT *fault32 = NULL;
    DWORD flags32 = CONTEXT_CONTROL | CONTEXT_INTEGER | CONTEXT_SEGMENTS | CONTEXT_EXTENDED_REGISTERS;
    if (g_context_xstate & XSTATE_MASK_AVX) flags32 |= CONTEXT_XSTATE;
    DWORD length32 = 0;
    InitializeContext2(NULL, flags32, &fault32, &length32, g_context_xstate);
    BYTE *storage32 = __builtin_alloca(length32);
    if (!InitializeContext2(storage32, flags32, &fault32, &length32, g_context_xstate))
        common_failure_fatal("runtime_failure operation=InitializeContext2(x86 fault) error=%u", (unsigned)GetLastError());
#endif
#if defined(_WIN64)
    DWORD length = (DWORD)g_context_size;
    if (!InitializeContext2(fault_storage, g_context_flags, (CONTEXT **)&fault, &length, g_context_xstate))
        common_failure_fatal("runtime_failure operation=InitializeContext2(fault) error=%u", (unsigned)GetLastError());
#else
    NTSTATUS prepare_status = wow64_context_prepare(fault_storage, g_context_flags, g_context_xstate, &fault);
    if (prepare_status < 0) common_failure_fatal("runtime_failure operation=context_system_prepare(fault) status=0x%08x", (unsigned)prepare_status);
#endif
    for (;;) {
        runtime_cache_sync(uc);
        runtime_tls_prepare();
        uc->cpu->halted = 0;
        uc->vm_start(uc);
        if (uc->stop_request || uc->invalid_error != UC_ERR_OK) break;
        gaddr_t pc = cpu_register(uc, UC_X86_REG_RIP);
        gaddr_t sp = cpu_register(uc, UC_X86_REG_RSP);
        bool amd64 = uc_win_x86_is_amd64(uc);
        runtime_exit_kind_t kind = uc->win_exit.kind;
        region_info_t region = {0};
        if (kind == RUNTIME_EXIT_NONE && region_lookup(pc, &region)) continue;
        EXCEPTION_RECORD64 record = {0};
        bool first = true;
        switch (kind) {
        case RUNTIME_EXIT_NONE: {
            const api_export_t * function = api_match(pc);
            gaddr_t return_pc = 0;
            if (function) {
#if defined(_WIN64)
                memcpy(&return_pc, (const void *)(uintptr_t)sp, amd64 ? 8 : 4);
#else
                wow64_memory_read(sp, &return_pc, amd64 ? 8 : 4);
#endif
            }
            gaddr_t stack = sp + (amd64 ? 0x28 : 4);
            call_prepare(&tls->call, uc, function, stack, false, return_pc);
            break;
        }
        case RUNTIME_EXIT_SYSCALL: {
            const api_export_t * function = api_match_syscall((uint32_t)cpu_register(uc, UC_X86_REG_RAX), amd64);
            gaddr_t stack = 0;
            switch (uc->win_exit.syscall.gate) {
            case RUNTIME_GATE_SYSCALL:
                stack = sp + 0x28;
                break;
            case RUNTIME_GATE_SYSENTER:
                stack = cpu_register(uc, UC_X86_REG_RDX) + 8;
                break;
            case RUNTIME_GATE_INT2E:
                stack = cpu_register(uc, UC_X86_REG_RDX);
                break;
            }
            call_prepare(&tls->call, uc, function, stack, true, uc->win_exit.syscall.next_pc);
            break;
        }
        case RUNTIME_EXIT_CPU_FAULT:
            first = runtime_exception_convert(uc, &uc->win_exit.cpu_fault, &record);
            break;
        case RUNTIME_EXIT_MEMORY_FAULT:
            record = uc->win_exit.memory_fault;
            break;
        case RUNTIME_EXIT_UNHANDLED:
            __builtin_unreachable(); /* GUEST notification returns via the captured HOST continuation. */
        }
        uint64_t raise_arguments[] = {(uintptr_t)&record, (uintptr_t)fault, first};
#if !defined(_WIN64)
        EXCEPTION_RECORD x86_record = {0};
        uintptr_t x86_arguments[] = {(uintptr_t)&x86_record, (uintptr_t)fault32, first};
#endif
        system_flags(next, g_context_flags);
        context_guest_export(uc, next);
        if (kind == RUNTIME_EXIT_CPU_FAULT || kind == RUNTIME_EXIT_MEMORY_FAULT) {
            system_flags(fault, g_context_flags);
            context_guest_export(uc, fault);
#if defined(_WIN64)
            system_value(next, context_system_pc_offset, (uintptr_t)context_exception_call);
#else
            if (!amd64) {
                fault32->ContextFlags = flags32;
                uc_win_x86_context_get(uc, fault32);
                x86_record.ExceptionCode = record.ExceptionCode;
                x86_record.ExceptionFlags = record.ExceptionFlags;
                x86_record.ExceptionAddress = (void *)(uintptr_t)record.ExceptionAddress;
                x86_record.NumberParameters = record.NumberParameters;
                for (DWORD i = 0; i < record.NumberParameters; ++i) x86_record.ExceptionInformation[i] = (ULONG_PTR)record.ExceptionInformation[i];
                system_value(next, context_system_pc_offset, (uintptr_t)context_exception_call);
            } else system_value(next, context_system_pc_offset, (uintptr_t)winuc_amd64_context_exception_call);
#endif
            system_value(next, context_system_sp_offset, sp - (amd64 ? 8 : 4));
#if !defined(_WIN64)
            system_value(next, context_system_cx_offset, (uintptr_t)(amd64 ? (void *)raise_arguments : (void *)x86_arguments));
#else
            system_value(next, context_system_cx_offset, (uintptr_t)raise_arguments);
#endif
            system_value(next, context_system_dx_offset, cpu_register(uc, UC_X86_REG_RIP));
            DWORD flags = 0;
            memcpy(&flags, (char *)next + context_system_eflags_offset, sizeof(flags));
            flags &= ~(0x100u | 0x400u);
            memcpy((char *)next + context_system_eflags_offset, &flags, sizeof(flags));
        }
        uc->win_exit.kind = RUNTIME_EXIT_NONE;
        volatile bool resumed = false;
        context_host_capture(host);
        if (!resumed) {
            resumed = true;
            context_transfer(tls->record, true, next);
            __builtin_unreachable();
        }
        system_flags(host, 0);
        if (uc->emulation_done) break;
        context_guest_import(uc);
        if (uc->win_exit.kind == RUNTIME_EXIT_UNHANDLED) {
            const EXCEPTION_RECORD64 * notification = &uc->win_exit.memory_fault;
            char parameters[EXCEPTION_MAXIMUM_PARAMETERS * 24 + 3] = {0};
            size_t used = 0;
            for (DWORD i = 0; i < notification->NumberParameters; ++i)
                used += (size_t)snprintf(parameters + used, sizeof(parameters) - used, "%s0x%llx",
                    i ? ", " : "", (unsigned long long)notification->ExceptionInformation[i]);
            trace_log("未处理异常：ExceptionCode=0x%08x，ExceptionAddress=0x%llx，NumberParameters=%u，ExceptionInformation=[%s]",
                (unsigned)notification->ExceptionCode, (unsigned long long)notification->ExceptionAddress,
                (unsigned)notification->NumberParameters, parameters);
            uc->win_exit.kind = RUNTIME_EXIT_NONE;
            uc->invalid_error = UC_ERR_EXCEPTION;
            break;
        }
        call_return(&tls->call, uc);
    }
    system_flags(host, 0);
}

uc_err runtime_close(uc_engine * uc)
{
    runtime_host_tls_t * tls = common_thread_tls();
    if (uc->init_done) runtime_cache_detach();
    runtime_thread_unregister();
    for (uint64_t i = 0; i < tls->call.pending_count; ++i) {
        common_free(tls->call.pending[i].name);
        if (tls->call.pending[i].arguments) common_free(tls->call.pending[i].arguments);
    }
    if (tls->call.pending) common_free(tls->call.pending);
    memset(&tls->call, 0, sizeof(tls->call));
    memory_script_close(uc);
    if (uc->win_stack_allocation_base) {
        RtlFreeUserStack((void *)(uintptr_t)uc->win_stack_allocation_base);
        uc->win_stack_allocation_base = 0;
    }
    uc->win = false;
    return UC_ERR_OK;
}

#endif
