/* PE32 owner of each actual native execution frame. */
#include "runtime_int.h"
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
bool context_native_veh_register(void);
intptr_t context_native_measure_breakpoint(void);
void context_native_resume_callback(void);
bool context_native_execute(runtime_native_frame_t *frame);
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
static void native_status(const char *operation, const uint64_t arguments[17], gaddr_t target)
{
    NTSTATUS status = (NTSTATUS)common_native_call64(target, arguments);
    if (status != 0)
        common_failure_fatal(&(common_failure_t){.operation=operation,.status=(uint32_t)status});
}
void context_native_init(void)
{
    DWORD native_context_flags = 0x10000fu;
    if ((g_context_xstate & XSTATE_MASK_AVX) != 0) native_context_flags |= 0x40;
    gaddr_t native_context_length = native_bootstrap_export("RtlGetExtendedContextLength2");
    uint64_t length_args[17] = {native_context_flags | 0x10u,(uintptr_t)&native_context_size,g_context_xstate};
    native_status("RtlGetExtendedContextLength2",length_args,native_context_length);
    runtime_nx_input_t *input = runtime_input();
    BYTE **tls = *(BYTE ***)((BYTE *)NtCurrentTeb()+0x2c);
    runtime_native_config_t config = {
        .tls_index_address=(uintptr_t)&_tls_index,
        .frame_pointer_offset=(uint32_t)((BYTE *)&input->native_frame-tls[_tls_index]),
        .capture_context=native_bootstrap_export("RtlCaptureContext"),
        .continue_context=native_bootstrap_export("NtContinue"),
        .raise_exception=native_bootstrap_export("NtRaiseException"),
        .query_memory=native_bootstrap_export("NtQueryVirtualMemory"),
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
        .sample32_offset=(uint32_t)((BYTE *)&input->sample-tls[_tls_index]),
        .sample64_offset=(uint32_t)((BYTE *)&input->sample64-tls[_tls_index]),
        .sample64_target_offset=(uint32_t)((BYTE *)&input->sample64_target-tls[_tls_index]),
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
    uint64_t functions[17]={begin,(end-begin)/12,(uintptr_t)&__ImageBase};
    if (!(uint32_t)common_native_call64(native_bootstrap_export("RtlAddFunctionTable"),functions))
        common_failure_fatal(&(common_failure_t){.operation="RtlAddFunctionTable",.status=0});
    uint64_t configure[17]={(uintptr_t)&config};
    native_status("context_native_configure",configure,(uintptr_t)context_native_configure);
    common_bootstrap_read_close();
    uint64_t veh[17]={0};
    if (!(uint8_t)common_native_call64((uintptr_t)context_native_veh_register,veh))
        common_failure_fatal(&(common_failure_t){.operation="RtlAddVectoredExceptionHandler",.status=0});
    native_delta64=(intptr_t)common_native_call64((uintptr_t)context_native_measure_breakpoint,veh);
}
void context_native_fields_read(native_fields64_t *fields)
{
    runtime_x86_platform_t platform={0};runtime_x86_platform(&platform);
    common_copy_from_guest_required(&fields->stack_base,platform.teb64+0x8,8);
    common_copy_from_guest_required(&fields->stack_limit,platform.teb64+0x10,8);
    common_copy_from_guest_required(&fields->deallocation,platform.teb64+0x1478,8);
    common_copy_from_guest_required(&fields->guaranteed_stack_bytes,platform.teb64+0x1748,4);
    common_copy_from_guest_required(&fields->last_error,platform.teb64+0x68,4);
    common_copy_from_guest_required(&fields->last_status,platform.teb64+0x1250,4);
}
#else
void context_native_init(void) {}
#endif
#if !defined(_WIN64)
/* The current actual call owns both native continuation and environment storage. */
static void native_execute(runtime_frame_t *frame, runtime_native_frame_t *native)
{
    runtime_nx_input_t *input = frame->thread->nx_input;
    context_fields_read(&frame->host_env);
    uint64_t outer = input->native_frame;
    input->native_frame = (uintptr_t)native;
    uint64_t arguments[17] = {(uintptr_t)native};
    bool restored = (uint8_t)common_native_call64((uintptr_t)context_native_execute, arguments) != 0;
    input->native_frame = outer;
    if (!restored)
        common_failure_fatal(&(common_failure_t){.operation = "context_install", .status = native->install_status});
}

static void native_enter_cpu(runtime_frame_t *frame, const runtime_cpu_state_t *guest,
    const runtime_memory_exception_t *exception)
{
    runtime_nx_input_t *input = frame->thread->nx_input;
    void *storage = __builtin_alloca(native_context_size);
    input->cpu = *guest;
    runtime_native_frame_t native = {.guest_storage = (uintptr_t)storage,
        .exception = exception != NULL ? (uintptr_t)exception : 0,
        .cpu_output = (uintptr_t)&input->cpu,
        .host_env32 = (uintptr_t)&frame->host_env, .sample_env32 = (uintptr_t)&frame->uc->win->sample,
        .sample_env64 = (uintptr_t)&frame->uc->win->sample64,
        .call_scope = (uintptr_t)&frame->calls,
        .log_file = (uint64_t)(intptr_t)frame->thread->identity.trace_file,
        .log_tid = frame->thread->identity.tid};
    native_execute(frame, &native);
}

void context_native_enter_probe(runtime_frame_t *frame, native_probe_t *probe)
{
    runtime_native_frame_t native = {.probe = (uintptr_t)probe,
        .host_env32 = (uintptr_t)&frame->host_env, .sample_env32 = (uintptr_t)&frame->uc->win->sample,
        .sample_env64 = (uintptr_t)&frame->uc->win->sample64};
    native_execute(frame, &native);
}

#endif
void context_enter_guest_cpu(runtime_frame_t *frame,const runtime_cpu_state_t *guest,
    const runtime_memory_exception_t *exception)
{
#if !defined(_WIN64)
    if ((guest->segment[1].flags & (1u<<21))!=0) {
        native_enter_cpu(frame,guest,exception);
        return;
    }
#endif
    CONTEXT *context=common_context_init(__builtin_alloca(g_context_size));
    frame->thread->nx_input->cpu=*guest;
    context_state_export(guest,context);
    EXCEPTION_RECORD record={0};
    if (exception!=NULL) {
        record.ExceptionCode=exception->code;record.ExceptionFlags=exception->flags;
        record.ExceptionAddress=(void *)(uintptr_t)exception->address;
        record.NumberParameters=exception->nparams;
        for (uint32_t i=0;i<exception->nparams;i++) record.ExceptionInformation[i]=(ULONG_PTR)exception->information[i];
    }
    context_enter_guest(frame,context,exception!=NULL?&record:NULL, exception != NULL && exception->second_chance);
}
#if !defined(_WIN64)
__declspec(noreturn) void context_native_resume32(runtime_nx_input_t *input)
{
    uint64_t arguments[17]={input->native_frame};
    common_native_call64((uintptr_t)context_native_resume_callback,arguments);
    __builtin_unreachable();
}
#endif
void context_native_stack_free(gaddr_t allocation)
{
#if !defined(_WIN64)
    uint64_t arguments[17]={allocation};
    gaddr_t target = 0;
    if (!pe_export_lookup(common_ntdll(true), "RtlFreeUserStack", &target))
        common_failure_fatal(&(common_failure_t){.operation = "native_export", .reason = "RtlFreeUserStack"});
    common_native_call64(target,arguments);
#else
    RtlFreeUserStack((void *)(uintptr_t)allocation);
#endif
}

#if !defined(_WIN64)
extern const uint8_t context_native_close_frame[];
void context_native_close_unwind(void *target, void *continuation);
void context_native_close_complete(void);
uint64_t context_native_close_target(const runtime_cpu_state_t *cpu, bool call);
__declspec(noreturn) void context_close_unwind(void *target, void *continuation);
__declspec(noreturn) void context_close_complete(void);

gaddr_t context_close_boundary(bool code64)
{
    return code64 ? (uintptr_t)context_native_close_complete : (uintptr_t)context_close_complete;
}

gaddr_t context_close_target(const runtime_cpu_state_t *cpu, bool call)
{
    if ((cpu->segment[1].flags & (1u << 21)) != 0) {
        uint64_t arguments[17] = {(uintptr_t)cpu, call};
        return common_native_call64((uintptr_t)context_native_close_target, arguments);
    }
    return runtime_current_thread()->resume->uc->win->sample.exception_list;
}

void context_close_prepare(runtime_cpu_state_t *cpu, gaddr_t target)
{
    bool code64 = (cpu->segment[1].flags & (1u << 21)) != 0;
    if (code64) {
        uint64_t sp = (cpu->gpr[4] - 0x48) & ~UINT64_C(0xf);
        uint64_t machine[10] = {(uintptr_t)context_native_close_frame + 1, 0, 0, 0, 0,
            cpu->pc, cpu->segment[1].selector, cpu->eflags, cpu->gpr[4], cpu->segment[2].selector};
        common_copy_to_guest_required(sp - 8, machine, sizeof(machine));
        cpu->pc = (uintptr_t)context_native_close_unwind;
        cpu->gpr[4] = sp - 8;
        cpu->gpr[1] = target;
        cpu->gpr[2] = context_close_boundary(true);
    } else {
        uint32_t sp = ((uint32_t)cpu->gpr[4] - 16) & ~UINT32_C(0xf);
        uint32_t arguments[3] = {(uintptr_t)context_close_complete, (uint32_t)target,
            (uintptr_t)context_close_complete};
        common_copy_to_guest_required(sp - 4, arguments, sizeof(arguments));
        cpu->pc = (uintptr_t)context_close_unwind;
        cpu->gpr[4] = sp - 4;
    }
    cpu->eflags &= ~0x100u;
}
#endif

intptr_t context_native_breakpoint_delta(void)
{
#if !defined(_WIN64)
    return native_delta64;
#else
    return runtime_raise_breakpoint_delta();
#endif
}
