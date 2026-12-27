#include "exception.h"
#include "backend/runtime/context/environment.h"
#include "backend/runtime/context/state.h"
#include "backend/runtime/wow64/context/native.h"
#include "backend/runtime/wow64/ntdll.h"

typedef struct wow64_exception_call {
    EXCEPTION_RECORD record;
    CONTEXT *fault;
    BOOLEAN first;
} wow64_exception_call_t;

static NTSTATUS (NTAPI * raise_exception)(EXCEPTION_RECORD *, CONTEXT *, BOOLEAN);
static void (NTAPI * raise_status)(NTSTATUS);

void wow64_amd64_exception_entry(void);

/** @brief 在 AMD64 ntdll 可用后绑定系统异常投递及状态抛出入口。 */
void wow64_amd64_exception_init(void)
{
    raise_exception = wow64_amd64_ntdll_export("NtRaiseException");
    raise_status = wow64_amd64_ntdll_export("RtlRaiseStatus");
}

/**
 * @brief 在独立 GUEST 环境中向 Windows 投递已转换的 AMD64 仿真故障。
 * @param cpu GUEST 故障现场及 NX 回写目标。
 * @param views 当前线程的 TEB 保存值。
 * @param environment AMD64 配对环境槽。
 * @param record 转换后的异常种类、原地址和参数。
 * @param first 是否按首次机会投递。
 * @param work 本次跨 ABI 帧借出的 WoW64 工作寄存器值。
 */
void wow64_amd64_exception_deliver(runtime_cpu_state_t *cpu, context_teb_views_t *views,
    gaddr_t *environment, const EXCEPTION_RECORD64 *record, bool first, const uint64_t *work)
{
    ULONG length = wow64_amd64_context_length();
    DWORD flags = wow64_amd64_context_flags();
    void *fault_storage = __builtin_alloca(length);
    void *target_storage = __builtin_alloca(length);
    CONTEXT *fault = wow64_amd64_context_initialize_storage(fault_storage, flags);
    CONTEXT *target = wow64_amd64_context_initialize_storage(target_storage, flags);
    wow64_amd64_context_guest_export(cpu, fault);
    wow64_amd64_context_guest_export(cpu, target);

    wow64_exception_call_t call = {0};
    call.record = (EXCEPTION_RECORD){
        .ExceptionCode = record->ExceptionCode,
        .ExceptionFlags = record->ExceptionFlags,
        .ExceptionAddress = (void *)(uintptr_t)record->ExceptionAddress,
        .NumberParameters = record->NumberParameters,
    };
    for (DWORD i = 0; i < record->NumberParameters; ++i)
        call.record.ExceptionInformation[i] = record->ExceptionInformation[i];
    call.fault = fault;
    call.first = first;

    target->Rip = (uintptr_t)wow64_amd64_exception_entry;
    target->Rsp -= sizeof(uintptr_t);
    target->Rcx = (uintptr_t)&call;
    target->Rdx = fault->Rip;
    target->EFlags &= ~(0x100u | 0x400u);
    wow64_amd64_context_run_guest(cpu, views, environment, work, target);
}

/**
 * @brief 在 AMD64 GUEST 真实调用帧调用系统异常分派。
 * @param call HOST 帧借出的异常记录、故障 CONTEXT 及首次机会标记。
 */
__declspec(noreturn) void wow64_amd64_exception_raise(wow64_exception_call_t * call)
{
    NTSTATUS status = raise_exception(&call->record, call->fault, call->first);
    raise_status(status);
    __builtin_unreachable();
}
