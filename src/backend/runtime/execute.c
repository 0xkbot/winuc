#include "qemu/osdep.h"
#include "uc_priv.h"
#include "backend/common/common.h"
#include "backend/runtime/api/call.h"
#include "backend/runtime/context/context.h"
#include "backend/runtime/context/state.h"
#include "backend/runtime/exception.h"
#include "backend/runtime/execute.h"
#include "backend/runtime/memory/cache.h"
#include "backend/runtime/memory/memory.h"
#include "backend/runtime/memory/region.h"
#include "backend/runtime/thread.h"

/**
 * @brief 执行 Unicorn 内层、原生调用和故障投递往返，直至本轮实际退出。
 * @param uc 本线程唯一的 WinUc 实例，持有本轮逻辑 CPU 和退出输入。
 */
void runtime_execute(uc_engine * uc)
{
    runtime_host_tls_t * tls = common_thread_tls();
    runtime_exit_input_t * input = &uc->win_exit;
    runtime_tls_prepare();
    while (true) {
        runtime_cache_sync(uc);
        uc->cpu->halted = 0;
        uc->vm_start(uc);
        runtime_exit_kind_t kind = input->kind;
        input->kind = RUNTIME_EXIT_NONE;
        if (uc->stop_request || uc->invalid_error != UC_ERR_OK) break;

        runtime_cpu_state_t cpu = {0};
        EXCEPTION_RECORD64 record = {0};
        const EXCEPTION_RECORD64 * fault = NULL;
        bool first = false;
        switch (kind) {
        case RUNTIME_EXIT_NONE: {
            region_info_t region = {0};
            if (region_lookup(uc->get_pc(uc), &region)) continue;
            uc_win_cpu_state_get(uc, &cpu);
            call_prepare_ordinary(&tls->call, uc, &cpu);
            break;
        }
        case RUNTIME_EXIT_SYSCALL:
            uc_win_cpu_state_get(uc, &cpu);
            call_prepare_syscall(&tls->call, uc, &cpu);
            break;
        case RUNTIME_EXIT_CPU_FAULT:
            uc_win_cpu_state_get(uc, &cpu);
            first = runtime_exception_convert(uc, &input->cpu_fault, &cpu, &record);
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
        if (fault)
            runtime_exception_deliver(&cpu, fault, first);
        else
            context_switch(&tls->record, &cpu);

        if (uc->emulation_done) break;
#if !defined(_WIN64)
        uc_win_cpu_state_set(uc, &cpu);
#else
        uc_win_cpu_state_get(uc, &cpu);
        context_guest_import_nx(uc, &tls->context, &cpu);
#endif
        if (input->kind == RUNTIME_EXIT_UNHANDLED) {
            runtime_exception_log_unhandled(&input->memory_fault);
            input->kind = RUNTIME_EXIT_NONE;
            uc->invalid_error = UC_ERR_EXCEPTION;
            break;
        }
        call_return(&tls->call, &cpu);
    }
}

/**
 * @brief 撤销实例登记并回收待返回日志、脚本分配及自有的 GUEST 栈。
 * @param uc 本次结束 Windows 接管的 Uc，随后由调用者销毁。
 */
void runtime_close(uc_engine * uc)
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
}
