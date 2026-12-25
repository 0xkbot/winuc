#include "qemu/osdep.h"
#include "uc_priv.h"
#include "runtime.h"
#include <stdio.h>
#if !defined(_WIN64)
#include "backend/runtime/wow64/runtime.h"
#endif

static gaddr_t previous_unhandled_filter = 0;

NTSYSAPI NTSTATUS NTAPI NtRaiseException(EXCEPTION_RECORD *record, CONTEXT *context, BOOLEAN first);
__declspec(noreturn) void __fastcall runtime_exception_entry(const uintptr_t *arguments, uintptr_t origin_pc);

__declspec(noreturn) void runtime_exception_raise(EXCEPTION_RECORD *record, CONTEXT *fault, BOOLEAN first)
{
    NTSTATUS status = NtRaiseException(record, fault, first);
    common_failure_fatal("runtime_failure operation=NtRaiseException status=0x%08x", (unsigned)status);
}

void runtime_exception_deliver(runtime_cpu_state_t *cpu, const EXCEPTION_RECORD64 *fault, bool first)
{
#if !defined(_WIN64)
    if (cpu->segment[1].flags & CONTEXT_LONG_CODE) {
        runtime_host_tls_t *tls = common_thread_tls();
        context_thread_env_t *env = &tls->context;
        wow64_exception_deliver_amd64(cpu, &env->views, &env->wow64, fault, first, env->host_context);
        context_resume_x86_nx(env, cpu);
        return;
    }
#endif
    DWORD target_size = (DWORD)g_context_size;
    DWORD fault_size = target_size;
    void *target_storage = __builtin_alloca(target_size);
    void *fault_storage = __builtin_alloca(fault_size);
    CONTEXT *target = NULL;
    CONTEXT *fault_cpu = NULL;
    if (!InitializeContext2(target_storage, g_context_flags, &target, &target_size, g_context_xstate))
        common_failure_fatal("runtime_failure operation=InitializeContext2(GUEST) error=%u", (unsigned)GetLastError());
    if (!InitializeContext2(fault_storage, g_context_flags, &fault_cpu, &fault_size, g_context_xstate))
        common_failure_fatal("runtime_failure operation=InitializeContext2(fault) error=%u", (unsigned)GetLastError());
    context_cpu_write(cpu, target);
    context_cpu_write(cpu, fault_cpu);

    EXCEPTION_RECORD record = {
        .ExceptionCode = fault->ExceptionCode,
        .ExceptionFlags = fault->ExceptionFlags,
        .ExceptionAddress = (void *)(uintptr_t)fault->ExceptionAddress,
        .NumberParameters = fault->NumberParameters,
    };
    for (DWORD i = 0; i < fault->NumberParameters; ++i)
        record.ExceptionInformation[i] = (ULONG_PTR)fault->ExceptionInformation[i];
    uintptr_t arguments[] = {(uintptr_t)&record, (uintptr_t)fault_cpu, first};
#if defined(_WIN64)
    target->Rip = (uintptr_t)runtime_exception_entry;
    target->Rsp -= sizeof(uintptr_t);
    target->Rcx = (uintptr_t)arguments;
    target->Rdx = fault_cpu->Rip;
#else
    target->Eip = (DWORD)(uintptr_t)runtime_exception_entry;
    target->Esp -= sizeof(uintptr_t);
    target->Ecx = (DWORD)(uintptr_t)arguments;
    target->Edx = fault_cpu->Eip;
#endif
    target->EFlags &= ~(0x100u | 0x400u);
    context_run_guest(cpu, target);
}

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
    EXCEPTION_RECORD64 * exception)
{
    memset(exception, 0, sizeof(*exception));
    exception->ExceptionAddress = fault->pc;
    bool amd64 = uc_win_guest_is_amd64(uc);
    gaddr_t invalid_address = amd64 ? UINT64_MAX : UINT32_MAX;
    gaddr_t pc = fault->pc;
    bool first = true;
    if (fault->software_interrupt) {
        pc = fault->next_pc;
        switch (fault->vector) {
        case 3:
            exception->ExceptionCode = EXCEPTION_BREAKPOINT;
            exception->NumberParameters = 1;
            break;
        case 4: exception->ExceptionCode = EXCEPTION_INT_OVERFLOW; break;
        case 0x29: {
            uint32_t code = 0;
            runtime_reg_read(uc, UC_X86_REG_ECX, &code);
            exception->ExceptionCode = 0xc0000409u;
            exception->ExceptionFlags = EXCEPTION_NONCONTINUABLE;
            exception->NumberParameters = 1;
            exception->ExceptionInformation[0] = code;
            first = false;
            break;
        }
        case 0x2c: exception->ExceptionCode = 0xc0000420u; break;
        case 0x2d: {
            uint64_t accumulator = 0;
            runtime_reg_read(uc, UC_X86_REG_RAX, &accumulator);
            exception->ExceptionCode = EXCEPTION_BREAKPOINT;
            exception->NumberParameters = 1;
            exception->ExceptionInformation[0] = amd64 ? accumulator : (uint32_t)accumulator;
            exception->ExceptionAddress = fault->next_pc;
            break;
        }
        default:
            exception->ExceptionCode = EXCEPTION_ACCESS_VIOLATION;
            exception->NumberParameters = 2;
            exception->ExceptionInformation[1] = invalid_address;
            pc = fault->pc;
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
            uint64_t address = 0;
            runtime_reg_read(uc, UC_X86_REG_FPCW, &control);
            runtime_reg_read(uc, UC_X86_REG_FPSW, &status);
            runtime_reg_read(uc, UC_X86_REG_FIP, &address);
            exception->ExceptionCode = floating_code((unsigned)(status & ~control & 0x3f), (status & 0x40) != 0);
            exception->ExceptionAddress = amd64 ? address : (uint32_t)address;
            break;
        }
        case 17: exception->ExceptionCode = EXCEPTION_DATATYPE_MISALIGNMENT; break;
        case 19:
            exception->ExceptionCode = floating_code(fault->simd_cause, false);
            break;
        default:
            exception->ExceptionCode = EXCEPTION_ACCESS_VIOLATION;
            exception->NumberParameters = 2;
            exception->ExceptionInformation[1] = invalid_address;
            break;
        }
    }
    uc->set_pc(uc, pc);
    return first;
}

void runtime_exception_log_unhandled(const EXCEPTION_RECORD64 * record)
{
    char parameters[EXCEPTION_MAXIMUM_PARAMETERS * 24 + 3] = {0};
    size_t used = 0;
    for (DWORD i = 0; i < record->NumberParameters; ++i)
        used += (size_t)snprintf(parameters + used, sizeof(parameters) - used, "%s0x%llx",
            i ? ", " : "", (unsigned long long)record->ExceptionInformation[i]);
    trace_log("未处理异常：ExceptionCode=0x%08x，ExceptionAddress=0x%llx，NumberParameters=%u，ExceptionInformation=[%s]",
        (unsigned)record->ExceptionCode, (unsigned long long)record->ExceptionAddress,
        (unsigned)record->NumberParameters, parameters);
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
    if (!tls) return result;
    context_thread_env_t * env = &tls->context;
#if !defined(_WIN64)
    runtime_cpu_state_t * cpu = context_wow64_cpu(env);
    if (!cpu && !env->host_context->ContextFlags) return result;
#else
    if (!env->host_context->ContextFlags) return result;
#endif
    uc_engine * uc = tls->record.runtime_thread_uc;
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
    DWORD flags = info->ContextRecord->ContextFlags;
    uint64_t xstate = 0;
    if ((flags & CONTEXT_XSTATE) == CONTEXT_XSTATE
        && !GetXStateFeaturesMask(info->ContextRecord, &xstate))
        common_failure_fatal("runtime_failure operation=GetXStateFeaturesMask(unhandled) error=%u", (unsigned)GetLastError());
#if !defined(_WIN64)
    if (cpu) {
        context_read_wow64_x86(cpu, info->ContextRecord, flags, xstate);
    } else
#endif
    {
        env->context_nx_flags = context_cpu_read(&env->context_nx_cpu, info->ContextRecord, flags, xstate);
    }
    context_switch(&tls->record, NULL);
    __builtin_unreachable();
}

void runtime_exception_init(void)
{
    previous_unhandled_filter = (uintptr_t)SetUnhandledExceptionFilter(runtime_unhandled_exception);
}
