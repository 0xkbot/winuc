#include "wow64_exception.h"

static NTSTATUS (NTAPI * raise_exception)(EXCEPTION_RECORD *, CONTEXT *, BOOLEAN);
static void (NTAPI * raise_status)(NTSTATUS);

void wow64_exception_entry(void);

void wow64_exception_init(void)
{
    raise_exception = wow64_ntdll_export("NtRaiseException");
    raise_status = wow64_ntdll_export("RtlRaiseStatus");
}

void wow64_exception_prepare(wow64_exception_call_t * call, CONTEXT * target,
    CONTEXT * fault, const EXCEPTION_RECORD64 * record, bool first)
{
    call->record = (EXCEPTION_RECORD){
        .ExceptionCode = record->ExceptionCode,
        .ExceptionFlags = record->ExceptionFlags,
        .ExceptionAddress = (void *)(uintptr_t)record->ExceptionAddress,
        .NumberParameters = record->NumberParameters,
    };
    for (DWORD i = 0; i < record->NumberParameters; ++i)
        call->record.ExceptionInformation[i] = record->ExceptionInformation[i];
    call->fault = fault;
    call->first = first;

    target->Rip = (uintptr_t)wow64_exception_entry;
    target->Rsp -= sizeof(uintptr_t);
    target->Rcx = (uintptr_t)call;
    target->Rdx = fault->Rip;
    target->EFlags &= ~(0x100u | 0x400u);
}

__declspec(noreturn) void wow64_exception_raise(wow64_exception_call_t * call)
{
    NTSTATUS status = raise_exception(&call->record, call->fault, call->first);
    raise_status(status);
    __builtin_unreachable();
}
