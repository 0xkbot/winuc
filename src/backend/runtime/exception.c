/* CPU fault facts to Windows records; no instruction copying or execution. */
#include "runtime_int.h"
#include <string.h>

#define FLAGS_TF 0x100u
#define FLAGS_RF 0x10000u

static bool platform_wine;

static intptr_t raise_breakpoint_delta;

intptr_t runtime_raise_breakpoint_delta(void)
{
    return raise_breakpoint_delta;
}

/* 只认领 context_trap_raise 的这次投递：异常码为断点且 ExceptionAddress 为续行标号。 */
static LONG raise_filter(EXCEPTION_POINTERS *info)
{
    EXCEPTION_RECORD *r = info->ExceptionRecord;
    CONTEXT *c = info->ContextRecord;
    if (r->ExceptionCode != STATUS_BREAKPOINT || r->ExceptionAddress != (PVOID)context_trap_raise_resume)
        return EXCEPTION_CONTINUE_SEARCH;
#if defined(_WIN64)
    raise_breakpoint_delta = (intptr_t)(c->Rip - (DWORD64)context_trap_raise_resume);
    c->Rip = (DWORD64)context_trap_raise_resume;
    c->Rax = 0;
#else
    raise_breakpoint_delta = (intptr_t)(c->Eip - (DWORD)context_trap_raise_resume);
    c->Eip = (DWORD)context_trap_raise_resume;
    c->Eax = 0;
#endif
    return EXCEPTION_CONTINUE_EXECUTION;
}

void runtime_exception_init(void)
{
    common_errors_t saved = common_errors_save();
    platform_wine = GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "wine_get_version") != NULL;
    EXCEPTION_RECORD record;
    ZeroMemory(&record, sizeof(record));
    record.ExceptionCode = (DWORD)STATUS_BREAKPOINT;
    record.ExceptionAddress = (PVOID)context_trap_raise_resume;
    record.NumberParameters = 1;
    CONTEXT context;
    ZeroMemory(&context, sizeof(context));
    NTSTATUS status = 0;
    __try {
        status = context_trap_raise((void *)g_nt.raise_exception, &record, &context);
    } __except (raise_filter(GetExceptionInformation())) {
        __builtin_unreachable(); /* 识别的测量异常在过滤器内继续执行，不展开此帧。 */
    }
    if (status != 0)
        common_failure_fatal(&(common_failure_t){.operation = "NtRaiseException", .status = (uint32_t)status,
                                                 .reason = "raise_breakpoint_measure"});
    common_errors_restore(saved);
}


static DWORD floating_code(unsigned causes, bool stack_fault)
{
    if (causes & 1u)
        return stack_fault ? EXCEPTION_FLT_STACK_CHECK : EXCEPTION_FLT_INVALID_OPERATION;
    if (causes & 2u)
        return EXCEPTION_FLT_DENORMAL_OPERAND;
    if (causes & 4u)
        return EXCEPTION_FLT_DIVIDE_BY_ZERO;
    if (causes & 8u)
        return EXCEPTION_FLT_OVERFLOW;
    if (causes & 16u)
        return EXCEPTION_FLT_UNDERFLOW;
    if (causes & 32u)
        return EXCEPTION_FLT_INEXACT_RESULT;
    common_failure_fatal(&(common_failure_t){.operation = "runtime_exception_convert",
        .reason = "floating_fault_without_cause", .status = causes});
}

static void access_record(runtime_memory_exception_t *record, bool code64)
{
    record->code = EXCEPTION_ACCESS_VIOLATION;
    record->nparams = 2;
    record->information[1] = code64 ? UINT64_MAX : UINT32_MAX;
}

bool runtime_exception_convert(runtime_frame_t *frame, const runtime_exception_facts_t *facts,
    runtime_memory_exception_t *record, runtime_cpu_state_t *cpu)
{
    uc_win_x86_state_get(frame->uc, cpu);
    cpu->eflags |= 2u; /* Architectural fixed bit, also present in native Windows fault contexts. */
    bool code64 = (cpu->segment[1].flags & (1u << 21)) != 0;
    *record = (runtime_memory_exception_t){.address = facts->pc};
    cpu->pc = facts->pc;
    if (facts->software_interrupt) {
        cpu->eflags &= ~FLAGS_RF;
        switch (facts->vector) {
        case 3:
            record->code = EXCEPTION_BREAKPOINT;
            record->nparams = 1;
            record->address = facts->next_pc - 1;
            cpu->pc = record->address;
            break;
        case 4:
            record->code = EXCEPTION_INT_OVERFLOW;
            if (platform_wine)
                record->address = facts->next_pc;
            cpu->pc = facts->next_pc;
            break;
        case 0x29:
            record->code = 0xC0000409u;
            record->flags = EXCEPTION_NONCONTINUABLE;
            record->nparams = 1;
            record->information[0] = (uint32_t)cpu->gpr[1];
            record->second_chance = true;
            break;
        case 0x2C:
            record->code = 0xC0000420u;
            if (platform_wine)
                cpu->eflags |= FLAGS_RF;
            break;
        case 0x2D:
            if (code64 && (cpu->gpr[0] == 1 || cpu->gpr[0] == 3 ||
                           cpu->gpr[0] == 4 || cpu->gpr[0] == 5)) {
                cpu->pc = facts->next_pc + 1;
                return false;
            }
            if (platform_wine)
                cpu->eflags |= FLAGS_RF;
            record->code = EXCEPTION_BREAKPOINT;
            record->nparams = 1;
            record->information[0] = code64 ? cpu->gpr[0] : (uint32_t)cpu->gpr[0];
            record->address = facts->next_pc + 1;
            cpu->pc = facts->next_pc;
            break;
        default:
            access_record(record, code64);
            cpu->eflags |= FLAGS_RF;
            break;
        }
    } else {
        cpu->eflags |= FLAGS_RF;
        if (!code64)
            cpu->eflags &= ~FLAGS_TF;
        switch (facts->vector) {
        case 0:
            record->code = facts->cause == RUNTIME_EXCEPTION_DIVIDE_OVERFLOW && !platform_wine
                ? EXCEPTION_INT_OVERFLOW : EXCEPTION_INT_DIVIDE_BY_ZERO;
            break;
        case 1:
            record->code = EXCEPTION_SINGLE_STEP;
            cpu->eflags &= ~(FLAGS_TF | FLAGS_RF);
            break;
        case 5:
            record->code = EXCEPTION_ARRAY_BOUNDS_EXCEEDED;
            break;
        case 6:
            record->code = EXCEPTION_ILLEGAL_INSTRUCTION;
            break;
        case 10:
        case 11:
        case 12:
        case 13:
            if (facts->cause == RUNTIME_EXCEPTION_PRIVILEGED)
                record->code = EXCEPTION_PRIV_INSTRUCTION;
            else
                access_record(record, code64);
            break;
        case 16: {
            uint16_t control = 0, status = 0;
            memcpy(&control, cpu->fx, sizeof(control));
            memcpy(&status, cpu->fx + 2, sizeof(status));
            record->code = floating_code((status & ~control) & 0x3fu, (status & 0x40u) != 0);
            record->nparams = platform_wine ? 0 : 1;
            break;
        }
        case 19: {
            uint32_t mxcsr = 0;
            memcpy(&mxcsr, cpu->fx + 24, sizeof(mxcsr));
            record->code = floating_code(facts->simd_cause, false);
            record->nparams = 2;
            record->information[1] = mxcsr;
            break;
        }
        default:
            common_failure_fatal(&(common_failure_t){.operation = "runtime_exception_convert",
                .reason = "cpu_exception_outside_user_mode", .status = (uint32_t)facts->vector,
                .present = COMMON_FAILURE_PC, .pc = facts->pc});
        }
    }
    if (record->code == EXCEPTION_BREAKPOINT) {
        intptr_t delta = runtime_raise_breakpoint_delta();
#if !defined(_WIN64)
        if (code64)
            delta = context_native_breakpoint_delta();
#endif
        cpu->pc -= (uint64_t)delta;
    }
    return true;
}
