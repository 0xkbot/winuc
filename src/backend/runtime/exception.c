#include "qemu/osdep.h"
#include "uc_priv.h"
#include "runtime.h"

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
    return first;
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
    previous_unhandled_filter = (uintptr_t)SetUnhandledExceptionFilter(runtime_unhandled_exception);
}
