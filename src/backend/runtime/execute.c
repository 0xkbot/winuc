#include "qemu/osdep.h"
#include "uc_priv.h"
#include "runtime.h"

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
    uc_win_cpu_attach(uc);
    runtime_host_tls_t * tls = common_thread_tls();
    runtime_cpu_state_t cpu = {0};
    uc_win_cpu_state_get(uc, &cpu);
    cpu.gpr[4] = tls->context.views.guest.stack_base - 0x100;
    uc_win_cpu_state_set(uc, &cpu);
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

static void prepare_native_call(call_state_t * state, uc_engine * uc, runtime_cpu_state_t * cpu)
{
#if !defined(_WIN64)
    if (uc_win_guest_is_amd64(uc)) {
        gaddr_t hook = call_prepare_wow64(state, cpu, cpu->pc, false, 0);
        if (hook) cpu->pc = hook;
        return;
    }
#endif
    const api_export_t * function = api_match(cpu->pc);
    uintptr_t return_pc = 0;
    if (function) memcpy(&return_pc, (const void *)(uintptr_t)cpu->gpr[4], sizeof(return_pc));
#if defined(_WIN64)
    gaddr_t stack = cpu->gpr[4] + 0x28;
#else
    gaddr_t stack = cpu->gpr[4] + 4;
#endif
    call_prepare(state, uc, &cpu->pc, function, stack, false, return_pc);
}

void runtime_execute(uc_engine * uc)
{
    runtime_host_tls_t * tls = common_thread_tls();
    runtime_exit_input_t * input = &uc->win_exit;
    runtime_tls_prepare();
    while (true) {
        runtime_cache_sync(uc);
        uc->cpu->halted = 0;
        uc->vm_start(uc);
        if (uc->stop_request || uc->invalid_error != UC_ERR_OK) break;

        runtime_cpu_state_t cpu = {0};
        EXCEPTION_RECORD64 record = {0};
        const EXCEPTION_RECORD64 * fault = NULL;
        bool first = false;
        switch (input->kind) {
        case RUNTIME_EXIT_NONE: {
            region_info_t region = {0};
            if (region_lookup(uc->get_pc(uc), &region)) continue;
            uc_win_cpu_state_get(uc, &cpu);
            prepare_native_call(&tls->call, uc, &cpu);
            break;
        }
        case RUNTIME_EXIT_SYSCALL:
            uc_win_cpu_state_get(uc, &cpu);
            call_prepare_syscall(&tls->call, uc, &cpu);
            break;
        case RUNTIME_EXIT_CPU_FAULT:
            first = runtime_exception_convert(uc, &input->cpu_fault, &record);
            uc_win_cpu_state_get(uc, &cpu);
            fault = &record;
            break;
        case RUNTIME_EXIT_MEMORY_FAULT:
            record = input->memory_fault;
            uc_win_cpu_state_get(uc, &cpu);
            fault = &record;
            first = true;
            break;
        case RUNTIME_EXIT_UNHANDLED:
            __builtin_unreachable(); /* GUEST notification returns via the captured HOST continuation. */
        }
        input->kind = RUNTIME_EXIT_NONE;
        if (fault)
            runtime_exception_deliver(&cpu, fault, first);
        else
            context_switch(&tls->record, &cpu);

        if (uc->emulation_done) break;
#if !defined(_WIN64)
        uc_win_cpu_state_set(uc, &cpu);
#else
        context_guest_import_nx(uc, &tls->context);
#endif
        if (input->kind == RUNTIME_EXIT_UNHANDLED) {
            runtime_exception_log_unhandled(&input->memory_fault);
            input->kind = RUNTIME_EXIT_NONE;
            uc->invalid_error = UC_ERR_EXCEPTION;
            break;
        }
        call_return(&tls->call, uc);
    }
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
