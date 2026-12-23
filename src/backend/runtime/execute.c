#include "qemu/osdep.h"
#include "uc_priv.h"
#include "runtime.h"
#if !defined(_WIN64)
#include "wow64/wow64.h"
#endif
#include <stdio.h>

NTSYSAPI NTSTATUS NTAPI NtRaiseException(EXCEPTION_RECORD * record, CONTEXT * context, BOOLEAN first);

__declspec(noreturn) void runtime_exception_raise(EXCEPTION_RECORD * record, CONTEXT * fault, BOOLEAN first)
{
    NTSTATUS status = NtRaiseException(record, fault, first);
    common_failure_fatal("runtime_failure operation=NtRaiseException status=0x%08x", (unsigned)status);
}

uc_err runtime_init(uc_engine * uc)
{
    if (!common_host_tls_slot) context_env_open(CONTEXT_ENV_ORIGIN_HOST);
    INITIAL_TEB stack = {0};
    NTSTATUS status = RtlCreateUserStack(0, 0, 0, g_page_size, g_allocation_granularity, &stack);
    if (status < 0) return UC_ERR_NOMEM;
    runtime_host_tls_t * tls = common_thread_tls();
    uc->win_stack_allocation_base = (uintptr_t)stack.StackAllocationBase;
    tls->context.views.guest.stack_base = (uintptr_t)stack.StackBase;
    tls->context.views.guest.stack_limit = (uintptr_t)stack.StackLimit;
    tls->context.views.guest.deallocation_stack = (uintptr_t)stack.StackAllocationBase;
    uc->win = true;
    runtime_thread_register(uc);
    runtime_thread_open();
    return UC_ERR_OK;
}

void runtime_cpu_init(uc_engine * uc)
{
    uc_win_x86_attach(uc);
    runtime_host_tls_t * tls = common_thread_tls();
    runtime_cpu_state_t cpu = {0};
    uc_win_x86_state_get(uc, &cpu);
    cpu.gpr[4] = tls->context.views.guest.stack_base - 0x100;
    uc_win_x86_state_set(uc, &cpu);
    runtime_cache_attach(uc);
}

void runtime_reg_read(uc_engine * uc, int id, void * out)
{
    uc_err error = uc_reg_read(uc, id, out);
    if (error != UC_ERR_OK)
        common_failure_fatal("runtime_failure operation=uc_reg_read register=%d error=%u", id, (unsigned)error);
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
    DWORD length = (DWORD)g_context_size;
    BYTE * next_storage = __builtin_alloca(length);
    BYTE * fault_storage = __builtin_alloca(length);
    CONTEXT * next = NULL, * fault = NULL;
    if (!InitializeContext2(next_storage, g_context_flags, &next, &length, g_context_xstate))
        common_failure_fatal("runtime_failure operation=InitializeContext2(execute) error=%u", (unsigned)GetLastError());
    length = (DWORD)g_context_size;
    if (!InitializeContext2(fault_storage, g_context_flags, &fault, &length, g_context_xstate))
        common_failure_fatal("runtime_failure operation=InitializeContext2(fault) error=%u", (unsigned)GetLastError());
    for (;;) {
        runtime_cache_sync(uc);
        runtime_tls_prepare();
        uc->cpu->halted = 0;
        uc->vm_start(uc);
        if (uc->stop_request || uc->invalid_error != UC_ERR_OK) break;
        runtime_exit_kind_t kind = uc->win_exit.kind;
        EXCEPTION_RECORD64 record = {0};
        EXCEPTION_RECORD native_record = {0};
        bool first = true;
        switch (kind) {
        case RUNTIME_EXIT_NONE: {
            region_info_t region = {0};
            if (region_lookup(uc->get_pc(uc), &region)) continue;
            break;
        }
        case RUNTIME_EXIT_SYSCALL:
            break;
        case RUNTIME_EXIT_CPU_FAULT:
            first = runtime_exception_convert(uc, &uc->win_exit.cpu_fault, &record);
            break;
        case RUNTIME_EXIT_MEMORY_FAULT:
            record = uc->win_exit.memory_fault;
            break;
        case RUNTIME_EXIT_UNHANDLED:
            __builtin_unreachable(); /* GUEST notification returns via the captured HOST continuation. */
        }
        runtime_cpu_state_t cpu = {0};
        uc_win_x86_state_get(uc, &cpu);
#if !defined(_WIN64)
        if (uc_win_x86_is_amd64(uc) && kind != RUNTIME_EXIT_SYSCALL) {
            uc->win_exit.kind = RUNTIME_EXIT_NONE;
            if (kind == RUNTIME_EXIT_NONE) {
                call_prepare_wow64(&tls->call, &cpu);
                wow64_context_run(&cpu, &tls->context.views, &tls->context.wow64);
            } else {
                wow64_context_raise(&cpu, &tls->context.views, &tls->context.wow64, &record, first);
            }
        } else
#endif
        {
            if (kind == RUNTIME_EXIT_NONE) {
                const api_export_t * function = api_match(cpu.pc);
                uintptr_t return_pc = 0;
                if (function) memcpy(&return_pc, (const void *)(uintptr_t)cpu.gpr[4], sizeof(return_pc));
#if defined(_WIN64)
                gaddr_t stack = cpu.gpr[4] + 0x28;
#else
                gaddr_t stack = cpu.gpr[4] + 4;
#endif
                call_prepare(&tls->call, uc, &cpu.pc, function, stack, false, return_pc);
            } else if (kind == RUNTIME_EXIT_SYSCALL) {
                const api_export_t * function = api_match_syscall((uint32_t)cpu.gpr[0]);
                gaddr_t stack = 0;
                switch (uc->win_exit.syscall.gate) {
                case RUNTIME_GATE_SYSCALL:
                    stack = cpu.gpr[4] + 0x28;
                    break;
                case RUNTIME_GATE_SYSENTER:
                    stack = cpu.gpr[2] + 8;
                    break;
                case RUNTIME_GATE_INT2E:
                    stack = cpu.gpr[2];
                    break;
                }
                call_prepare(&tls->call, uc, &cpu.pc, function, stack, true, uc->win_exit.syscall.next_pc);
            }
            uintptr_t raise_arguments[] = {(uintptr_t)&native_record, (uintptr_t)fault, first};
            next->ContextFlags = g_context_flags;
            context_cpu_write(&cpu, next);
            if (kind == RUNTIME_EXIT_CPU_FAULT || kind == RUNTIME_EXIT_MEMORY_FAULT) {
                fault->ContextFlags = g_context_flags;
                context_cpu_write(&cpu, fault);
                native_record.ExceptionCode = record.ExceptionCode;
                native_record.ExceptionFlags = record.ExceptionFlags;
                native_record.ExceptionAddress = (void *)(uintptr_t)record.ExceptionAddress;
                native_record.NumberParameters = record.NumberParameters;
                for (DWORD i = 0; i < record.NumberParameters; ++i)
                    native_record.ExceptionInformation[i] = (ULONG_PTR)record.ExceptionInformation[i];
#if defined(_WIN64)
                next->Rip = (uintptr_t)context_exception_call;
                next->Rsp = cpu.gpr[4] - 8;
                next->Rcx = (uintptr_t)raise_arguments;
                next->Rdx = cpu.pc;
#else
                next->Eip = (DWORD)(uintptr_t)context_exception_call;
                next->Esp = (DWORD)(cpu.gpr[4] - 4);
                next->Ecx = (DWORD)(uintptr_t)raise_arguments;
                next->Edx = (DWORD)cpu.pc;
#endif
                next->EFlags &= ~(0x100u | 0x400u);
            }
            uc->win_exit.kind = RUNTIME_EXIT_NONE;
#if !defined(_WIN64)
            wow64_context_run_x86(&cpu, &tls->context.views, &tls->context.wow64, next);
#else
            volatile bool resumed = false;
            context_host_capture(tls->context.host_context);
            if (!resumed) {
                resumed = true;
                context_transfer(tls->record, true, next);
                __builtin_unreachable();
            }
            tls->context.host_context->ContextFlags = 0;
#endif
        }
        if (uc->emulation_done) break;
#if !defined(_WIN64)
        uc_win_x86_state_set(uc, &cpu);
#else
        context_guest_import_nx(uc, &tls->context);
#endif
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
    tls->context.host_context->ContextFlags = 0;
}

uc_err runtime_close(uc_engine * uc)
{
    runtime_host_tls_t * tls = common_thread_tls();
    if (uc->init_done) runtime_cache_detach();
    runtime_thread_unregister();
    call_close(&tls->call);
    memory_script_close(uc);
    if (uc->win_stack_allocation_base) {
        RtlFreeUserStack((void *)(uintptr_t)uc->win_stack_allocation_base);
        uc->win_stack_allocation_base = 0;
    }
    uc->win = false;
    return UC_ERR_OK;
}
