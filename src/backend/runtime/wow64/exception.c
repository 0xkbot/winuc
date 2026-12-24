#include "exception.h"
#include "native.h"

typedef struct wow64_exception_call {
    EXCEPTION_RECORD record;
    CONTEXT *fault;
    BOOLEAN first;
} wow64_exception_call_t;

static NTSTATUS (NTAPI * raise_exception)(EXCEPTION_RECORD *, CONTEXT *, BOOLEAN);
static void (NTAPI * raise_status)(NTSTATUS);

void wow64_exception_entry(void);

void wow64_exception_init(void)
{
    raise_exception = wow64_ntdll_export("NtRaiseException");
    raise_status = wow64_ntdll_export("RtlRaiseStatus");
}

void wow64_native_exception_deliver_amd64(runtime_cpu_state_t *cpu, context_teb_views_t *views,
    gaddr_t *environment, const EXCEPTION_RECORD64 *record, bool first, const uint64_t *work)
{
    ULONG length = wow64_context_length();
    DWORD flags = wow64_context_flags();
    void *fault_storage = __builtin_alloca(length);
    void *target_storage = __builtin_alloca(length);
    CONTEXT *fault = wow64_context_initialize_storage(fault_storage, flags);
    CONTEXT *target = wow64_context_initialize_storage(target_storage, flags);
    wow64_context_guest_export(cpu, fault);
    wow64_context_guest_export(cpu, target);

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

    target->Rip = (uintptr_t)wow64_exception_entry;
    target->Rsp -= sizeof(uintptr_t);
    target->Rcx = (uintptr_t)&call;
    target->Rdx = fault->Rip;
    target->EFlags &= ~(0x100u | 0x400u);
    wow64_context_run_guest(cpu, views, environment, work, target);
}

__declspec(noreturn) void wow64_exception_raise(wow64_exception_call_t * call)
{
    NTSTATUS status = raise_exception(&call->record, call->fault, call->first);
    raise_status(status);
    __builtin_unreachable();
}
