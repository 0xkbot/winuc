#include "qemu/osdep.h"
#include "uc_priv.h"
#include "runtime_int.h"

NTSYSAPI NTSTATUS NTAPI NtRaiseException(EXCEPTION_RECORD * record, CONTEXT * context, BOOLEAN first);
int64_t runtime_breakpoint_delta = 0;
static gaddr_t previous_unhandled_filter = 0;

static DWORD floating_code(unsigned causes, bool stack_fault)
{
    if (stack_fault) return EXCEPTION_FLT_STACK_CHECK;
    if (causes & 1) return EXCEPTION_FLT_INVALID_OPERATION;
    if (causes & 2) return EXCEPTION_FLT_DENORMAL_OPERAND;
    if (causes & 4) return EXCEPTION_FLT_DIVIDE_BY_ZERO;
    if (causes & 8) return EXCEPTION_FLT_OVERFLOW;
    if (causes & 16) return EXCEPTION_FLT_UNDERFLOW;
    if (causes & 32) return EXCEPTION_FLT_INEXACT_RESULT;
    common_failure_fatal("runtime_failure operation=floating_code causes=0x%x", causes);
}

bool runtime_exception_convert(uc_engine * uc, const runtime_exception_facts_t * fault,
    EXCEPTION_RECORD64 * exception, runtime_cpu_state_t * cpu)
{
    uc_win_x86_state_get(uc, cpu);
    memset(exception, 0, sizeof(*exception));
    exception->ExceptionAddress = fault->pc;
    cpu->pc = fault->pc;
    bool first = true;
    if (fault->software_interrupt) {
        cpu->pc = fault->next_pc;
        switch (fault->vector) {
        case 3:
            exception->ExceptionCode = EXCEPTION_BREAKPOINT;
            exception->NumberParameters = 1;
            break;
        case 4: exception->ExceptionCode = EXCEPTION_INT_OVERFLOW; break;
        case 0x29:
            exception->ExceptionCode = 0xc0000409u;
            exception->ExceptionFlags = EXCEPTION_NONCONTINUABLE;
            exception->NumberParameters = 1;
            exception->ExceptionInformation[0] = (uint32_t)cpu->gpr[1];
            first = false;
            break;
        case 0x2c: exception->ExceptionCode = 0xc0000420u; break;
        case 0x2d:
            exception->ExceptionCode = EXCEPTION_BREAKPOINT;
            exception->NumberParameters = 1;
            exception->ExceptionInformation[0] = cpu->gpr[0];
            exception->ExceptionAddress = fault->next_pc;
            break;
        default:
            exception->ExceptionCode = EXCEPTION_ACCESS_VIOLATION;
            exception->NumberParameters = 2;
            exception->ExceptionInformation[1] = UINTPTR_MAX;
            cpu->pc = fault->pc;
            break;
        }
    } else if (fault->cause == RUNTIME_EXCEPTION_PRIVILEGED) {
        exception->ExceptionCode = EXCEPTION_PRIV_INSTRUCTION;
    } else {
        switch (fault->vector) {
        case 0:
            exception->ExceptionCode = fault->cause == RUNTIME_EXCEPTION_DIVIDE_OVERFLOW
                ? EXCEPTION_INT_OVERFLOW : EXCEPTION_INT_DIVIDE_BY_ZERO;
            break;
        case 1: exception->ExceptionCode = EXCEPTION_SINGLE_STEP; break;
        case 3: exception->ExceptionCode = EXCEPTION_BREAKPOINT; exception->NumberParameters = 1; break;
        case 4: exception->ExceptionCode = EXCEPTION_INT_OVERFLOW; break;
        case 5: exception->ExceptionCode = EXCEPTION_ARRAY_BOUNDS_EXCEEDED; break;
        case 6: exception->ExceptionCode = EXCEPTION_ILLEGAL_INSTRUCTION; break;
        case 12: exception->ExceptionCode = EXCEPTION_STACK_OVERFLOW; break;
        case 16: {
            WORD control = 0, status = 0;
            memcpy(&control, cpu->fx, 2); memcpy(&status, cpu->fx + 2, 2);
            exception->ExceptionCode = floating_code((unsigned)(status & ~control & 0x3f), (status & 0x40) != 0);
#if defined(_WIN64)
            memcpy(&exception->ExceptionAddress, cpu->fx + 8, 8);
#else
            DWORD address = 0; memcpy(&address, cpu->fx + 8, 4);
            exception->ExceptionAddress = address;
#endif
            break;
        }
        case 17: exception->ExceptionCode = EXCEPTION_DATATYPE_MISALIGNMENT; break;
        case 19:
            exception->ExceptionCode = floating_code(fault->simd_cause, false);
            break;
        default:
            exception->ExceptionCode = EXCEPTION_ACCESS_VIOLATION;
            exception->NumberParameters = 2;
            exception->ExceptionInformation[1] = UINTPTR_MAX;
            break;
        }
    }
    if (exception->ExceptionCode == EXCEPTION_BREAKPOINT)
        cpu->pc -= (uint64_t)runtime_breakpoint_delta;
    return first;
}

static LONG raise_filter(EXCEPTION_POINTERS * info)
{
    if (info->ExceptionRecord->ExceptionCode != EXCEPTION_BREAKPOINT
        || info->ExceptionRecord->ExceptionAddress != (const void *)context_trap_raise_resume)
        return EXCEPTION_CONTINUE_SEARCH;
#if defined(_WIN64)
    runtime_breakpoint_delta = (int64_t)(info->ContextRecord->Rip - (uintptr_t)context_trap_raise_resume);
    info->ContextRecord->Rip = (uintptr_t)context_trap_raise_resume;
    info->ContextRecord->Rax = 0;
#else
    runtime_breakpoint_delta = (int32_t)(info->ContextRecord->Eip - (uintptr_t)context_trap_raise_resume);
    info->ContextRecord->Eip = (DWORD)(uintptr_t)context_trap_raise_resume;
    info->ContextRecord->Eax = 0;
#endif
    return EXCEPTION_CONTINUE_EXECUTION;
}

static void exception_measure(void)
{
    EXCEPTION_RECORD record = {0};
    record.ExceptionCode = EXCEPTION_BREAKPOINT;
    record.ExceptionAddress = (void *)context_trap_raise_resume;
    CONTEXT fault = {0};
    RtlCaptureContext(&fault);
#if defined(_WIN64)
    fault.Rip = (uintptr_t)context_trap_raise_resume;
#else
    fault.Eip = (DWORD)(uintptr_t)context_trap_raise_resume;
#endif
    NTSTATUS status = 0;
    __try { status = context_trap_raise((uintptr_t)NtRaiseException, &record, &fault); }
    __except(raise_filter(GetExceptionInformation())) {}
    if (status != 0)
        common_failure_fatal("runtime_failure operation=NtRaiseException(measure) status=0x%08x", (unsigned)status);
    runtime_host_tls_t * tls = common_thread_tls();
    context_transfer(tls->record, false, tls->context.host_context);
    __builtin_unreachable();
}

static LONG WINAPI runtime_unhandled_exception(EXCEPTION_POINTERS * info)
{
    LONG result = EXCEPTION_CONTINUE_SEARCH;
    if (previous_unhandled_filter) {
        LPTOP_LEVEL_EXCEPTION_FILTER previous = (LPTOP_LEVEL_EXCEPTION_FILTER)(uintptr_t)previous_unhandled_filter;
        result = previous(info);
        if (result == EXCEPTION_CONTINUE_EXECUTION) return result;
    }
    runtime_host_tls_t * tls = common_thread_tls();
    if (!tls || !tls->context.host_context->ContextFlags) return result;
    uc_engine * uc = tls->record->runtime_thread_uc;
    if (!uc) return result;
    const EXCEPTION_RECORD * source = info->ExceptionRecord;
    EXCEPTION_RECORD64 * target = &uc->win_exit.memory_fault;
    memset(target, 0, sizeof(*target));
    target->ExceptionCode = source->ExceptionCode;
    target->ExceptionFlags = source->ExceptionFlags;
    target->ExceptionAddress = (uintptr_t)source->ExceptionAddress;
    target->NumberParameters = source->NumberParameters;
    for (DWORD i = 0; i < source->NumberParameters; ++i)
        target->ExceptionInformation[i] = source->ExceptionInformation[i];
    uc->win_exit.kind = RUNTIME_EXIT_UNHANDLED;
    context_thread_env_t * env = &tls->context;
    env->context_nx_flags = info->ContextRecord->ContextFlags;
    env->context_nx_xstate = 0;
    if ((env->context_nx_flags & CONTEXT_XSTATE) == CONTEXT_XSTATE
        && !GetXStateFeaturesMask(info->ContextRecord, &env->context_nx_xstate))
        common_failure_fatal("runtime_failure operation=GetXStateFeaturesMask(unhandled) error=%u", (unsigned)GetLastError());
    context_cpu_read(&env->context_nx_cpu, info->ContextRecord, env->context_nx_flags, env->context_nx_xstate);
    context_transfer(tls->record, false, env->host_context);
    __builtin_unreachable();
}

void runtime_exception_init(void)
{
    runtime_host_tls_t * tls = common_thread_tls();
    INITIAL_TEB stack = {0};
    NTSTATUS status = RtlCreateUserStack(0, 0, 0, g_page_size, g_allocation_granularity, &stack);
    if (status < 0) common_failure_fatal("runtime_failure operation=RtlCreateUserStack(measure) status=0x%08x", (unsigned)status);
    tls->context.guest_stack_base = (uintptr_t)stack.StackBase;
    tls->context.guest_stack_limit = (uintptr_t)stack.StackLimit;
    tls->context.guest_deallocation_stack = (uintptr_t)stack.StackAllocationBase;
    CONTEXT next = {0};
    context_host_capture(&next);
#if defined(_WIN64)
    next.Rip = (uintptr_t)exception_measure;
    next.Rsp = ((uintptr_t)stack.StackBase & ~(uintptr_t)15) - 0x28;
    *(uintptr_t *)(uintptr_t)next.Rsp = 0;
#else
    next.Eip = (DWORD)(uintptr_t)exception_measure;
    next.Esp = (DWORD)(((uintptr_t)stack.StackBase & ~(uintptr_t)15) - 4);
    *(uintptr_t *)(uintptr_t)next.Esp = 0;
#endif
    volatile bool resumed = false;
    context_host_capture(tls->context.host_context);
    if (!resumed) {
        resumed = true;
        context_transfer(tls->record, true, &next);
        __builtin_unreachable();
    }
    tls->context.host_context->ContextFlags = 0;
    RtlFreeUserStack(stack.StackAllocationBase);
    tls->context.guest_stack_base = 0;
    tls->context.guest_stack_limit = 0;
    tls->context.guest_deallocation_stack = 0;
    previous_unhandled_filter = (uintptr_t)SetUnhandledExceptionFilter(runtime_unhandled_exception);
}
