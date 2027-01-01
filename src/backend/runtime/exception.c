#include "qemu/osdep.h"
#include "uc_priv.h"
#include <stdio.h>
#include "backend/common/common.h"
#include "backend/common/trace.h"
#include "backend/runtime/context/context.h"
#include "backend/runtime/context/environment.h"
#include "backend/runtime/context/state.h"
#include "backend/runtime/exception.h"
#include "backend/runtime/execute.h"
#include "backend/runtime/thread.h"
#include "backend/runtime/wow64/exception.h"

static gaddr_t previous_unhandled_filter = 0;

/**
 * @brief 把现有故障记录和对应 CPU 现场提交给 Windows 异常分派。
 * @param record 借用的本 ABI EXCEPTION_RECORD。
 * @param context 指定故障位置和寄存器的系统 CONTEXT。
 * @param first 指定是否从首次异常通知开始。
 * @return 系统无法继续异常分派时返回 NTSTATUS。
 */
NTSYSAPI NTSTATUS NTAPI NtRaiseException(EXCEPTION_RECORD *record, CONTEXT *context, BOOLEAN first);
/**
 * @brief 在已安装的 GUEST 环境建立实际 ABI 帧后，进入 Windows 异常投递。
 * @param arguments 仍存活的 HOST 帧中的三个机器字，依次为异常记录、故障 CONTEXT 及 FirstChance。
 * @param origin_pc 本次故障 PC，用作 GUEST 帧的真实异常展开返回地址。
 */
__declspec(noreturn) void __fastcall runtime_exception_entry(const uintptr_t *arguments, uintptr_t origin_pc);

/**
 * @brief 在 GUEST 的真实调用帧调用 NtRaiseException。系统入口返回时沿 common 终止。
 * @param record Windows 要分派的异常记录。
 * @param fault 要交付给系统处理器的故障 CONTEXT。
 * @param first 直接传给系统的 FirstChance 标志。
 */
__declspec(noreturn) void runtime_exception_raise(EXCEPTION_RECORD *record, CONTEXT *fault, BOOLEAN first)
{
    NTSTATUS status = NtRaiseException(record, fault, first);
    trace_failure_fatal("runtime_failure operation=NtRaiseException status=0x%08x", (unsigned)status);
}

/**
 * @brief 按实际 GUEST 位数准备异常记录及系统现场，经真实 GUEST ABI 投递故障。
 * @param[in,out] cpu 本次故障现场，PE32 路径同时交付交回的有效组。
 * @param fault 仿真故障的 Windows 异常记录。
 * @param first 直接提交给系统的 FirstChance 标志。
 */
void runtime_exception_deliver(runtime_cpu_state_t *cpu, const EXCEPTION_RECORD64 *fault, bool first)
{
#if !defined(_WIN64)
    if (cpu->segment[1].flags & CONTEXT_LONG_CODE) {
        runtime_host_tls_t *tls = common_thread_tls();
        context_thread_env_t *env = &tls->context;
        wow64_call_amd64_exception_deliver(cpu, &env->views, &env->wow64, fault, first, env->host_context);
        context_resume_x86_nx(env, cpu);
        return;
    }
#endif
    DWORD target_size = (DWORD)context_size;
    DWORD fault_size = target_size;
    void *target_storage = __builtin_alloca(target_size);
    void *fault_storage = __builtin_alloca(fault_size);
    CONTEXT *target = NULL;
    CONTEXT *fault_cpu = NULL;
    if (!InitializeContext2(target_storage, context_flags, &target, &target_size, context_xstate))
        trace_failure_fatal("runtime_failure operation=InitializeContext2(GUEST) error=%u", (unsigned)GetLastError());
    if (!InitializeContext2(fault_storage, context_flags, &fault_cpu, &fault_size, context_xstate))
        trace_failure_fatal("runtime_failure operation=InitializeContext2(fault) error=%u", (unsigned)GetLastError());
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

/**
 * @brief 按架构原因优先级选择 Windows 浮点异常码。
 * @param causes 本操作的未屏蔽浮点原因位。
 * @param stack_fault x87 已交付栈故障时为 true。
 * @return 应写入 ExceptionCode 的 Windows 异常码。
 */
static DWORD floating_code(unsigned causes, bool stack_fault)
{
    if (stack_fault) return EXCEPTION_FLT_STACK_CHECK;
    if (causes & 1) return EXCEPTION_FLT_INVALID_OPERATION;
    if (causes & 2) return EXCEPTION_FLT_DENORMAL_OPERAND;
    if (causes & 4) return EXCEPTION_FLT_DIVIDE_BY_ZERO;
    if (causes & 8) return EXCEPTION_FLT_OVERFLOW;
    if (causes & 16) return EXCEPTION_FLT_UNDERFLOW;
    if (causes & 32) return EXCEPTION_FLT_INEXACT_RESULT;
    trace_failure_fatal("runtime_failure operation=floating_code causes=0x%x", causes);
}

/**
 * @brief 根据指令故障事实和 Uc 当前模式生成 Windows 异常，并写入系统分派需要的逻辑 PC。
 * @param uc 持有原故障 CPU 及实际逻辑模式的实例。
 * @param fault 本次退出携带的指令故障事实。
 * @param[in,out] cpu 本次故障交接现场，接收系统分派的 PC。
 * @param[out] exception 接收本次故障的系统记录。
 * @return 本次投递使用首次机会为 true，以 fast-fail 投递为 false。
 */
static bool runtime_exception_convert(uc_engine *uc, const runtime_exception_facts_t *fault,
    runtime_cpu_state_t *cpu, EXCEPTION_RECORD64 *exception)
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
            exception->ExceptionInformation[0] = amd64 ? cpu->gpr[0] : (uint32_t)cpu->gpr[0];
            exception->ExceptionAddress = fault->next_pc;
            break;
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
            memcpy(&control, cpu->fx, sizeof(control));
            memcpy(&status, cpu->fx + 2, sizeof(status));
            memcpy(&address, cpu->fx + 8, amd64 ? sizeof(address) : sizeof(uint32_t));
            exception->ExceptionCode = floating_code((unsigned)(status & ~control & 0x3f), (status & 0x40) != 0);
            exception->ExceptionAddress = address;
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
    cpu->pc = pc;
    uc->set_pc(uc, pc);
    return first;
}

void runtime_exception_deliver_cpu(uc_engine *uc, const runtime_exception_facts_t *fault,
    runtime_cpu_state_t *cpu)
{
    EXCEPTION_RECORD64 record = {0};
    bool first = runtime_exception_convert(uc, fault, cpu, &record);
    runtime_exception_deliver(cpu, &record, first);
}

/**
 * @brief 在 HOST 同步记录系统交付的未处理异常代码、地址与参数。
 * @param record 本次 GUEST 未处理异常通知中的 Windows 记录。
 */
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

/**
 * @brief 在系统未处理异常回调中先消费原过滤器结果，再为满足通知条件的配对交付故障现场。
 * @param info 系统提供的异常记录与故障 CONTEXT，借用至结果返回或交回 HOST。
 * @return 未交回 HOST 时沿用原过滤器结果，缺少原过滤器时继续系统搜索。
 */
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
    uc_engine * uc = tls->record.uc;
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
        trace_failure_fatal("runtime_failure operation=GetXStateFeaturesMask(unhandled) error=%u", (unsigned)GetLastError());
#if !defined(_WIN64)
    if (cpu) {
        context_read_wow64_x86(cpu, info->ContextRecord, flags, xstate);
    } else
#endif
    {
        env->nx_flags = context_cpu_read(&env->nx_cpu, info->ContextRecord, flags, xstate);
    }
    context_switch(&tls->record, NULL);
    __builtin_unreachable();
}

/** @brief 向系统登记本 ABI 的未处理异常回调并保存原过滤器。 */
void runtime_exception_init(void)
{
    previous_unhandled_filter = (uintptr_t)SetUnhandledExceptionFilter(runtime_unhandled_exception);
}
