/* PE32 owner of each actual native execution frame. */
#include "backend/runtime/runtime_int.h"
#include "backend/dispatch/api.h"
#include "backend/memory/region.h"
#include "backend/trace/trace.h"
#include <string.h>
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Weverything"
#include "uc_priv.h"
#pragma clang diagnostic pop
#if !defined(_WIN64)
extern DWORD _tls_index;
extern const BYTE __ImageBase;
bool context_veh_register_abi64(void);
intptr_t context_native_measure_breakpoint(void);
uint64_t context_native_enter(context_bridge_t *bridge, uint64_t context);
__declspec(noreturn) void context_native_first_landing_c(runtime_first_input_t *first);
#pragma section(".hgpda$A", read)
#pragma section(".hgpda$Z", read)
__declspec(allocate(".hgpda$A")) const DWORD context_native_functions_begin = 0;
__declspec(allocate(".hgpda$Z")) const DWORD context_native_functions_end = 0;
static DWORD native_context_size;
static intptr_t native_delta64;
static gaddr_t native_bootstrap_export(const char *name)
{
    gaddr_t address = 0;
    if (!pe_export_lookup_with_reader(common_ntdll(true), name, &address, common_bootstrap_read))
        common_failure_fatal(&(common_failure_t){.operation="native_export",.status=0,.reason=name});
    return address;
}
static void native_status(const char *operation, const uint64_t *arguments, size_t count, gaddr_t target)
{
    NTSTATUS status = (NTSTATUS)common_native_call64(target, arguments, count);
    if (status != 0)
        common_failure_fatal(&(common_failure_t){.operation=operation,.status=(uint32_t)status});
}
void context_native_init(void)
{
    DWORD native_context_flags = 0x10000fu;
    if ((g_context_xstate & XSTATE_MASK_AVX) != 0) native_context_flags |= 0x40;
    gaddr_t native_context_length = native_bootstrap_export("RtlGetExtendedContextLength2");
    uint64_t length_args[] = {native_context_flags | 0x10u,(uintptr_t)&native_context_size,g_context_xstate};
    native_status("RtlGetExtendedContextLength2",length_args,3,native_context_length);
    runtime_nx_input_t *input = &runtime_nx_input;
    BYTE **tls = *(BYTE ***)((BYTE *)NtCurrentTeb()+0x2c);
    runtime_native_config_t config = {
        .tls_index_address=(uintptr_t)&_tls_index,
        .execution_offset=(uint32_t)((BYTE *)&runtime_current_execution-tls[_tls_index]),
        .log_offset=(uint32_t)((BYTE *)&runtime_thread_log-tls[_tls_index]),
        .host_invoke32=(uintptr_t)context_host_invoke_entry,
        .capture_context=native_bootstrap_export("RtlCaptureContext"),
        .locate_xstate=native_bootstrap_export("RtlLocateExtendedFeature"),
        .get_xstate_mask=native_bootstrap_export("RtlGetExtendedFeaturesMask"),
        .initialize_context=native_bootstrap_export("RtlInitializeExtendedContext2"),
        .locate_legacy=native_bootstrap_export("RtlLocateLegacyContext"),
        .set_xstate_mask=native_bootstrap_export("RtlSetExtendedFeaturesMask"),
        .xstate_mask=g_context_xstate, .context_flags=native_context_flags,
        .add_veh=native_bootstrap_export("RtlAddVectoredExceptionHandler"),
        .remove_veh=native_bootstrap_export("RtlRemoveVectoredExceptionHandler"),
        .acquire_srw=native_bootstrap_export("RtlAcquireSRWLockExclusive"),
        .release_srw=native_bootstrap_export("RtlReleaseSRWLockExclusive"),
        .chkstk=native_bootstrap_export("__chkstk"),
        .c_specific_handler=native_bootstrap_export("__C_specific_handler"),
        .input_offset=(uint32_t)((BYTE *)input-tls[_tls_index]),
        .cpu_offset=(uint32_t)((BYTE *)&input->cpu-tls[_tls_index]),
        .guest_offset=(uint32_t)((BYTE *)&input->guest-tls[_tls_index]),
        .first_offset=(uint32_t)((BYTE *)&input->first-tls[_tls_index]),
        .create_user_stack=native_bootstrap_export("RtlCreateUserStack"),
        .set_wow64_context=native_bootstrap_export("RtlWow64SetThreadContext"),
        .get_dll_handle=native_bootstrap_export("LdrGetDllHandle"),
        .get_procedure=native_bootstrap_export("LdrGetProcedureAddress"),
        .first_entry32=(uintptr_t)context_first_entry,
        .fault_file=(uintptr_t)trace_runtime_fault_handle(),
        .copy_context=native_bootstrap_export("RtlCopyContext"),
        .context_size=native_context_size,
        .unicode_to_multibyte=native_bootstrap_export("RtlUnicodeToMultiByteN"),
        .multibyte_to_unicode=native_bootstrap_export("RtlMultiByteToUnicodeN"),
        .query_performance_counter=native_bootstrap_export("RtlQueryPerformanceCounter"),
        .lookup_function=native_bootstrap_export("RtlLookupFunctionEntry"),
        .virtual_unwind=native_bootstrap_export("RtlVirtualUnwind"),
        .unwind_ex=native_bootstrap_export("RtlUnwindEx"),
    };
    __asm__ volatile("mov %%cs,%0" : "=m"(config.compatibility_cs));
    __asm__ volatile("mov %%ss,%0" : "=m"(config.compatibility_ss));
    __asm__ volatile("mov %%fs,%0" : "=m"(config.compatibility_fs));
    uintptr_t begin=(uintptr_t)&context_native_functions_begin+4;
    uintptr_t end=(uintptr_t)&context_native_functions_end;
    uint64_t functions[]={begin,(end-begin)/12,(uintptr_t)&__ImageBase};
    if (!(uint32_t)common_native_call64(native_bootstrap_export("RtlAddFunctionTable"),functions,3))
        common_failure_fatal(&(common_failure_t){.operation="RtlAddFunctionTable",.status=0});
    uint64_t configure[]={(uintptr_t)&config};
    common_native_call64((uintptr_t)context_native_configure,configure,1);
    common_bootstrap_read_close();
    if (!(uint8_t)common_native_call64((uintptr_t)context_veh_register_abi64,NULL,0))
        common_failure_fatal(&(common_failure_t){.operation="RtlAddVectoredExceptionHandler",.status=0});
    native_delta64=(intptr_t)common_native_call64((uintptr_t)context_native_measure_breakpoint,NULL,0);
}
static void context_native_fields_read(native_fields64_t *fields)
{
    uint64_t teb64=context_teb64();
    common_copy_from_guest_required(&fields->stack_base,teb64+0x8,8);
    common_copy_from_guest_required(&fields->stack_limit,teb64+0x10,8);
    common_copy_from_guest_required(&fields->deallocation,teb64+0x1478,8);
    common_copy_from_guest_required(&fields->guaranteed_stack_bytes,teb64+0x1748,4);
    common_copy_from_guest_required(&fields->last_error,teb64+0x68,4);
    common_copy_from_guest_required(&fields->last_status,teb64+0x1250,4);
}
#endif
void context_environment_initialize(runtime_environment_t *environment)
{
    context_fields_read(&environment->teb);
#if !defined(_WIN64)
    context_native_fields_read(&environment->teb64);
#endif
}
#if !defined(_WIN64)
uint64_t context_native_prepare_cpu(const runtime_cpu_state_t *cpu, void *storage,
    runtime_environment_t *guest);
uint64_t context_native_prepare_probe(const native_probe_t *probe, void *storage, runtime_environment_t *guest);
uint64_t context_native_prepare_raise(const CONTEXT *fault,
    const runtime_memory_exception_t *exception, void *storage);
extern const uint32_t context_native_raise_size;

__declspec(noreturn) void context_enter_native(runtime_execution_t *execution, uint64_t context)
{
    context_bridge_t bridge = {.target32 = execution->host.context};
    execution->bridge = &bridge;
    const uint64_t arguments[] = {(uintptr_t)&bridge, context};
    uint64_t target32 = common_native_call64((uintptr_t)context_native_enter, arguments, 2);
    execution->bridge = NULL;
    context_install_host(target32);
}

static uint64_t native_prepare_cpu(runtime_execution_t *frame,
    const runtime_cpu_state_t *guest, void *storage)
{
    runtime_nx_input.cpu = *guest;
    const uint64_t arguments[] = {(uintptr_t)guest, (uintptr_t)storage,
        (uint64_t)frame->guest};
    return common_native_call64((uintptr_t)context_native_prepare_cpu, arguments, 3);
}

static void native_enter_cpu(runtime_execution_t *execution, const runtime_cpu_state_t *guest)
{
    void *storage = __builtin_alloca(native_context_size);
    uint64_t target = native_prepare_cpu(execution, guest, storage);
    CONTEXT *host = (CONTEXT *)(uintptr_t)execution->host.context;
    if (!context_capture_host(host))
        context_enter_native(execution, target);
    context_control_restore(host);
}

static void native_raise_guest(runtime_execution_t *execution, const runtime_cpu_state_t *guest,
    const runtime_memory_exception_t *exception)
{
    void *storage = __builtin_alloca(native_context_size);
    void *raise_storage = __builtin_alloca(context_native_raise_size);
    uint64_t fault = native_prepare_cpu(execution, guest, storage);
    const uint64_t arguments[] = {fault, (uintptr_t)exception, (uintptr_t)raise_storage};
    uint64_t target = common_native_call64((uintptr_t)context_native_prepare_raise, arguments, 3);
    CONTEXT *host = (CONTEXT *)(uintptr_t)execution->host.context;
    if (!context_capture_host(host))
        context_enter_native(execution, target);
    context_control_restore(host);
}

void context_native_enter_probe(runtime_execution_t *execution, native_probe_t *probe)
{
    void *storage = __builtin_alloca(native_context_size);
    uint64_t arguments[] = {(uintptr_t)probe, (uintptr_t)storage, (uint64_t)execution->guest};
    uint64_t target = common_native_call64((uintptr_t)context_native_prepare_probe, arguments, 3);
    CONTEXT *host = (CONTEXT *)(uintptr_t)execution->host.context;
    execution->probe = (uintptr_t)probe;
    if (!context_capture_host(host))
        context_enter_native(execution, target);
    execution->probe = 0;
    context_control_restore(host);
}

#endif

void context_enter_guest_cpu(runtime_execution_t *frame, const runtime_cpu_state_t *guest)
{
#if !defined(_WIN64)
    if ((guest->segment[1].flags & (1u << 21)) != 0) {
        native_enter_cpu(frame, guest);
        return;
    }
#endif
    CONTEXT *context = common_context_init(__builtin_alloca(g_context_size));
    runtime_nx_input.cpu = *guest;
    context_state_export(guest, context);
    context_enter_guest(frame, context);
}

typedef struct context_raise_input {
    EXCEPTION_RECORD *record;
    CONTEXT *fault;
    void *function;
    uint64_t first_chance;
} context_raise_input_t;
void context_raise_entry(void);
__declspec(noreturn) void context_raise_failure(uint32_t status)
{
    common_failure_fatal(&(common_failure_t){.operation = "NtRaiseException", .status = status});
}
void context_raise_guest(runtime_execution_t *frame, const runtime_cpu_state_t *guest,
    const runtime_memory_exception_t *exception)
{
#if !defined(_WIN64)
    if ((guest->segment[1].flags & (1u << 21)) != 0) {
        native_raise_guest(frame, guest, exception);
        return;
    }
#endif
    CONTEXT *fault = common_context_init(__builtin_alloca(g_context_size));
    context_state_export(guest, fault);
    runtime_nx_input.cpu = *guest;
    EXCEPTION_RECORD record = {0};
    record.ExceptionCode = exception->code;
    record.ExceptionFlags = exception->flags;
    record.ExceptionAddress = (void *)(uintptr_t)exception->address;
    record.NumberParameters = exception->nparams;
    for (uint32_t i = 0; i < exception->nparams; i++)
        record.ExceptionInformation[i] = (ULONG_PTR)exception->information[i];
    context_raise_input_t input = {&record, fault, g_nt.raise_exception, !exception->second_chance};
    CONTEXT entry = *fault;
    entry.ContextFlags = CONTEXT_CONTROL | CONTEXT_INTEGER | CONTEXT_SEGMENTS;
#if defined(_WIN64)
    entry.Rip = (uintptr_t)context_raise_entry;
    entry.Rcx = (uintptr_t)&input;
#else
    entry.Eip = (uintptr_t)context_raise_entry;
    entry.Ecx = (uintptr_t)&input;
#endif
    entry.EFlags &= ~0x100u;
    context_enter_guest(frame, &entry);
}
void context_native_stack_free(gaddr_t allocation)
{
#if !defined(_WIN64)
    uint64_t arguments[]={allocation};
    gaddr_t target = 0;
    if (!pe_export_lookup(common_ntdll(true), "RtlFreeUserStack", &target))
        common_failure_fatal(&(common_failure_t){.operation = "native_export", .reason = "RtlFreeUserStack"});
    common_native_call64(target,arguments,1);
#else
    RtlFreeUserStack((void *)(uintptr_t)allocation);
#endif
}

#if defined(_WIN64)
extern const uint8_t context_close_frame[];
__declspec(noreturn) void context_close_complete(void);
#else
extern const uint8_t context_native_close_frame[];
void context_unwind_abi64(void);
void context_native_close_complete(void);
__declspec(noreturn) void context_close_unwind(void *target, void *continuation);
__declspec(noreturn) void context_close_complete(void);
#endif

gaddr_t context_close_boundary(bool code64)
{
#if defined(_WIN64)
    (void)code64;
    return (uintptr_t)context_close_complete;
#else
    return code64 ? (uintptr_t)context_native_close_complete : (uintptr_t)context_close_complete;
#endif
}

void context_close_prepare(runtime_cpu_state_t *cpu, const runtime_native_entry_t *entry)
{
#if !defined(_WIN64)
    if ((cpu->segment[1].flags & (1u << 21)) == 0) {
        uint32_t sp = ((uint32_t)cpu->gpr[4] - 16) & ~UINT32_C(0xf);
        uint32_t arguments[3] = {(uintptr_t)context_close_complete, entry->seh,
            (uintptr_t)context_close_complete};
        common_copy_to_guest_required(sp - 4, arguments, sizeof(arguments));
        cpu->pc = (uintptr_t)context_close_unwind;
        cpu->gpr[4] = sp - 4;
        cpu->eflags &= ~0x100u;
        return;
    }
    gaddr_t frame = (uintptr_t)context_native_close_frame;
    gaddr_t unwind = (uintptr_t)context_unwind_abi64;
#else
    gaddr_t frame = (uintptr_t)context_close_frame;
    gaddr_t unwind = (uintptr_t)context_unwind;
#endif
    uint64_t sp = (cpu->gpr[4] - 0x48) & ~UINT64_C(0xf);
    uint64_t machine[10] = {frame + 1, 0, 0, 0, 0,
        cpu->pc, cpu->segment[1].selector, cpu->eflags, cpu->gpr[4], cpu->segment[2].selector};
    common_copy_to_guest_required(sp - 8, machine, sizeof(machine));
    cpu->pc = unwind;
    cpu->gpr[4] = sp - 8;
    cpu->gpr[1] = (uintptr_t)entry;
    cpu->gpr[2] = context_close_boundary(true);
    cpu->eflags &= ~0x100u;
}

intptr_t context_native_breakpoint_delta(void)
{
#if !defined(_WIN64)
    return native_delta64;
#else
    return runtime_raise_breakpoint_delta();
#endif
}
