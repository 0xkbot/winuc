/* Native WoW64 half of the actual execution frame. Built as AMD64 code inside
 * the PE32 backend; Windows owns exception dispatch and context restoration. */
#include <windows.h>
#include <winternl.h>
#include <stdint.h>
#include "backend/common/common.h"
#include "context_native.h"
#include "backend/memory/region.h"
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunused-function"
#include "backend/runtime/runtime.h"
#pragma clang diagnostic pop

#include "backend/common/common_abi_int.h"
#define copy_bytes memcpy
#define zero_bytes(destination, size) memset(destination, 0, size)
/* Large aggregate initializers can emit the PE32 CRT memset; use the native
 * byte operation for the Windows structures owned by this ABI. */
static runtime_native_config_t native_config;
const runtime_native_config_t *context_native_configuration(void) { return &native_config; }
uint64_t context_native_chkstk;
uint64_t context_native_c_specific_handler;
static void (NTAPI *native_simulate)(void);
static void (NTAPI *native_pass_exception)(EXCEPTION_POINTERS *);
void context_native_landing(void);
void context_native_first_landing(void);

void context_native_configure(const runtime_native_config_t *config)
{
    copy_bytes(&native_config, config, sizeof(native_config));
    context_native_chkstk = config->chkstk;
    context_native_c_specific_handler = config->c_specific_handler;
    typedef NTSTATUS (NTAPI *module_t)(const WCHAR *, ULONG, UNICODE_STRING *, void **);
    typedef NTSTATUS (NTAPI *procedure_t)(void *, ANSI_STRING *, ULONG, void **);
    WCHAR module_name[] = L"wow64cpu.dll";
    UNICODE_STRING module_string = {sizeof(module_name)-sizeof(WCHAR), sizeof(module_name), module_name};
    void *module = NULL;
    NTSTATUS status = ((module_t)(uintptr_t)config->get_dll_handle)(NULL, 0, &module_string, &module);
    if (status != 0)
        common_failure_fatal(&(common_failure_t){.operation = "LdrGetDllHandle", .status = (uint32_t)status,
            .reason = "wow64cpu.dll"});
    char name[] = "BTCpuSimulate";
    ANSI_STRING procedure = {sizeof(name)-1, sizeof(name), name};
    status = ((procedure_t)(uintptr_t)config->get_procedure)(module, &procedure, 0, (void **)&native_simulate);
    if (status != 0)
        common_failure_fatal(&(common_failure_t){.operation = "LdrGetProcedureAddress", .status = (uint32_t)status,
            .reason = "BTCpuSimulate"});
    WCHAR wow64_name[] = L"wow64.dll";
    UNICODE_STRING wow64_string = {sizeof(wow64_name)-sizeof(WCHAR), sizeof(wow64_name), wow64_name};
    status = ((module_t)(uintptr_t)config->get_dll_handle)(NULL, 0, &wow64_string, &module);
    if (status != 0)
        common_failure_fatal(&(common_failure_t){.operation = "LdrGetDllHandle", .status = (uint32_t)status,
            .reason = "wow64.dll"});
    char pass_name[] = "Wow64PassExceptionToGuest";
    ANSI_STRING pass_procedure = {sizeof(pass_name)-1, sizeof(pass_name), pass_name};
    status = ((procedure_t)(uintptr_t)config->get_procedure)(module, &pass_procedure, 0, (void **)&native_pass_exception);
    if (status != 0)
        common_failure_fatal(&(common_failure_t){.operation = "LdrGetProcedureAddress", .status = (uint32_t)status,
            .reason = "Wow64PassExceptionToGuest"});
}

static BYTE *teb32_current(void)
{
    BYTE *teb = (BYTE *)NtCurrentTeb();
    return teb + *(volatile int32_t *)(teb + 0x180c);
}

static BYTE *native_tls_block(void)
{
    BYTE *teb32 = teb32_current();
    uint32_t tls = *(volatile uint32_t *)(void *)(teb32 + 0x2c);
    uint32_t index = *(volatile uint32_t *)(uintptr_t)native_config.tls_index_address;
    uint32_t module = *(volatile uint32_t *)(uintptr_t)(tls + 4u * index);
    return (BYTE *)(uintptr_t)module;
}

runtime_execution_t *context_native_current_execution(void)
{
    uint32_t address = *(const uint32_t *)(const void *)(native_tls_block() + native_config.execution_offset);
    return (runtime_execution_t *)(uintptr_t)address;
}

runtime_log_target_t context_native_log_target(void)
{
    return *(const runtime_log_target_t *)(const void *)(native_tls_block() + native_config.log_offset);
}

static void fields64_read(native_fields64_t *out)
{
    BYTE *teb = (BYTE *)NtCurrentTeb();
    out->stack_base = *(uint64_t *)(teb + 0x8);
    out->stack_limit = *(uint64_t *)(teb + 0x10);
    out->deallocation = *(uint64_t *)(teb + 0x1478);
    out->guaranteed_stack_bytes = *(uint32_t *)(teb + 0x1748);
    out->last_error = *(uint32_t *)(teb + 0x68);
    out->last_status = *(int32_t *)(teb + 0x1250);
}

static void fields64_write(const native_fields64_t *in)
{
    BYTE *teb = (BYTE *)NtCurrentTeb();
    *(uint64_t *)(teb + 0x8) = in->stack_base;
    *(uint64_t *)(teb + 0x10) = in->stack_limit;
    *(uint64_t *)(teb + 0x1478) = in->deallocation;
    *(uint32_t *)(teb + 0x1748) = in->guaranteed_stack_bytes;
    *(uint32_t *)(teb + 0x68) = in->last_error;
    *(int32_t *)(teb + 0x1250) = in->last_status;
}

static void fields32_read(native_fields32_t *out)
{
    BYTE *teb = teb32_current();
    out->exception_list = *(uint32_t *)(teb + 0x0);
    out->stack_base = *(uint32_t *)(teb + 0x4);
    out->stack_limit = *(uint32_t *)(teb + 0x8);
    out->deallocation = *(uint32_t *)(teb + 0xe0c);
    out->guaranteed_stack_bytes = *(uint32_t *)(teb + 0xf78);
    out->last_error = *(uint32_t *)(teb + 0x34);
    out->last_status = *(int32_t *)(teb + 0xbf4);
}

static void fields32_write(const native_fields32_t *in)
{
    BYTE *teb = teb32_current();
    *(uint32_t *)(teb + 0x0) = (uint32_t)in->exception_list;
    *(uint32_t *)(teb + 0x4) = (uint32_t)in->stack_base;
    *(uint32_t *)(teb + 0x8) = (uint32_t)in->stack_limit;
    *(uint32_t *)(teb + 0xe0c) = (uint32_t)in->deallocation;
    *(uint32_t *)(teb + 0xf78) = in->guaranteed_stack_bytes;
    *(uint32_t *)(teb + 0x34) = in->last_error;
    *(int32_t *)(teb + 0xbf4) = in->last_status;
}

static runtime_environment_t *native_first_guest(void)
{
    return (runtime_environment_t *)(void *)(native_tls_block() + native_config.guest_offset);
}

/* CPU capture belongs to its producer; this boundary only moves environments. */
static __declspec(noreturn) void install_environment(const runtime_environment_t *source,
    const runtime_environment_t *target, const CONTEXT *next)
{
    fields32_write(&target->teb);
    fields64_write(&target->teb64);
    typedef NTSTATUS (NTAPI *continue_t)(CONTEXT *, BOOLEAN);
    NTSTATUS status = ((continue_t)(uintptr_t)g_native_nt.continue_context)((CONTEXT *)next, FALSE);
    fields32_write(&source->teb);
    fields64_write(&source->teb64);
    common_failure_fatal(&(common_failure_t){.operation = "context_install", .status = (uint32_t)status});
}

__declspec(noreturn) void context_transfer_abi64(runtime_environment_t *source,
    const runtime_environment_t *target, const CONTEXT *next)
{
    fields32_read(&source->teb);
    fields64_read(&source->teb64);
    install_environment(source, target, next);
}

static bool native_first_source(void)
{
    return context_native_current_execution() == NULL;
}

LONG NTAPI context_veh(EXCEPTION_POINTERS *exception)
{
    runtime_execution_t *frame = context_native_current_execution();
    EXCEPTION_RECORD *record = exception->ExceptionRecord;
    CONTEXT *context = exception->ContextRecord;
    if (frame != NULL && frame->instruction_origin != 0) {
        const runtime_instruction_origin_t *origin =
            (const runtime_instruction_origin_t *)(uintptr_t)frame->instruction_origin;
        if (context->Rip == origin->native_pc &&
            (uintptr_t)record->ExceptionAddress == origin->native_pc) {
            context->Rip = origin->guest_pc;
            record->ExceptionAddress = (void *)(uintptr_t)origin->guest_pc;
            return EXCEPTION_CONTINUE_SEARCH;
        }
    }
    if (frame != NULL && frame->bridge != NULL && frame->probe != 0) {
        native_probe_t *probe = (native_probe_t *)(uintptr_t)frame->probe;
        if ((uintptr_t)record->ExceptionAddress == probe->instruction) {
            probe->exception.code = record->ExceptionCode;
            probe->exception.flags = record->ExceptionFlags;
            probe->exception.nparams = record->NumberParameters;
            for (DWORD i = 0; i < record->NumberParameters; i++)
                probe->exception.information[i] = record->ExceptionInformation[i];
            context->Rip = (uintptr_t)context_native_landing;
            context->Rcx = frame->host.context;
            context->EFlags &= ~0x100u;
            context->ContextFlags &= ~0x10u;
            return EXCEPTION_CONTINUE_EXECUTION;
        }
    }
    region_info_t region;
    zero_bytes(&region, sizeof(region));
    if (record->ExceptionCode != EXCEPTION_ACCESS_VIOLATION ||
        record->NumberParameters < 2 || record->ExceptionInformation[0] != 8 ||
        (!region_lookup(record->ExceptionInformation[1], &region) || !region.current_x))
        return EXCEPTION_CONTINUE_SEARCH;
    typedef NTSTATUS (NTAPI *query_t)(HANDLE, void *, ULONG, void *, SIZE_T, SIZE_T *);
    MEMORY_BASIC_INFORMATION info;
    zero_bytes(&info, sizeof(info));
    SIZE_T returned = 0;
    NTSTATUS status = ((query_t)(uintptr_t)g_native_nt.query)((HANDLE)-1,
        (void *)(uintptr_t)record->ExceptionInformation[1], 0, &info, sizeof(info), &returned);
    DWORD protection = info.Protect & 0xff;
    bool executable = protection == PAGE_EXECUTE || protection == PAGE_EXECUTE_READ ||
        protection == PAGE_EXECUTE_READWRITE || protection == PAGE_EXECUTE_WRITECOPY;
    if (status != 0 || info.State != MEM_COMMIT || (info.Protect & PAGE_GUARD) || executable)
        return EXCEPTION_CONTINUE_SEARCH;
    if (record->ExceptionInformation[1] != context->Rip) {
        /* Windows will provide visible CS32 state to its C32 exception chain.
         * Only the first crossing has no Uc input for the hardware hidden groups. */
        if ((uintptr_t)record->ExceptionAddress == record->ExceptionInformation[1] && native_first_source()) {
            runtime_cpu_state_t *cpu = (runtime_cpu_state_t *)(void *)(native_tls_block() + native_config.cpu_offset);
            context_state_capture(cpu, context);
        }
        return EXCEPTION_CONTINUE_SEARCH;
    }
    if (frame == NULL) {
        BYTE *tls = native_tls_block();
        context_state_capture((runtime_cpu_state_t *)(void *)(tls + native_config.cpu_offset), context);
        runtime_first_input_t *first = (runtime_first_input_t *)(void *)(tls + native_config.first_offset);
        first->input = (uintptr_t)(tls + native_config.input_offset);
        context->Rip = (uintptr_t)context_native_first_landing;
        context->Rcx = (uintptr_t)first;
        context->EFlags &= ~0x100u;
        context->ContextFlags &= ~0x10u;
        return EXCEPTION_CONTINUE_EXECUTION;
    }
    context_state_capture((runtime_cpu_state_t *)(void *)(native_tls_block() + native_config.cpu_offset), context);
    context->Rip = (uintptr_t)context_native_landing;
    context->Rcx = frame->host.context;
    context->EFlags &= ~0x100u;
    context->ContextFlags &= ~0x10u;
    return EXCEPTION_CONTINUE_EXECUTION;
}

__declspec(noreturn) void context_native_return_host_abi64(uint64_t target32)
{
    runtime_execution_t *execution = context_native_current_execution();
    context_bridge_t *bridge = execution->bridge;
    bridge->target32 = target32;
    CONTEXT *host = (CONTEXT *)(uintptr_t)bridge->context;
    host->Rax = 1;
    context_transfer_abi64(execution->guest, &execution->host.environment, host);
}

__declspec(noreturn) void context_native_public_return(CONTEXT *context, const BYTE *state)
{
    runtime_execution_t *frame = context_native_current_execution();
    runtime_cpu_state_t *cpu = (runtime_cpu_state_t *)(void *)(native_tls_block() + native_config.cpu_offset);
    context_state_capture(cpu, context);
    copy_bytes(cpu->fx, state, sizeof(cpu->fx));
    if ((native_config.xstate_mask & 4) != 0 && (*(const uint64_t *)(const void *)(state + 512) & 4) != 0)
        copy_bytes(cpu->ymmh, state + 576, sizeof(cpu->ymmh));
    else
        zero_bytes(cpu->ymmh, sizeof(cpu->ymmh));
    context_native_return_host_abi64(frame->host.context);
}

bool context_native_capture_host(CONTEXT *context, uint64_t capture) __attribute__((returns_twice));

uint32_t context_native_context_init(void *storage, CONTEXT **context)
{
    typedef NTSTATUS (NTAPI *initialize_t)(void *, ULONG, void **, ULONG64);
    typedef void *(NTAPI *legacy_t)(void *, ULONG *);
    void *extended = NULL;
    NTSTATUS status = ((initialize_t)(uintptr_t)native_config.initialize_context)(
        storage, native_config.context_flags | CONTEXT_DEBUG_REGISTERS,
        &extended, native_config.xstate_mask);
    if (status != 0)
        return (uint32_t)status;
    ULONG length = 0;
    *context = ((legacy_t)(uintptr_t)native_config.locate_legacy)(extended, &length);
    return 0;
}

__declspec(noreturn) void context_native_close_complete(void)
{
    runtime_execution_t *frame = context_native_current_execution();
    runtime_cpu_state_t *cpu = (runtime_cpu_state_t *)(void *)(native_tls_block() + native_config.cpu_offset);
    cpu->pc = (uintptr_t)context_native_close_complete;
    context_native_return_host_abi64(frame->host.context);
}

/* Integer-only helpers consume linear addresses and the actual AMD64 ABI. */
static void native_probe_context(const native_probe_t *probe, CONTEXT *guest)
{
    guest->ContextFlags = CONTEXT_CONTROL | CONTEXT_INTEGER | CONTEXT_SEGMENTS;
    guest->Rip = probe->entry;
    guest->Rsp = probe->cpu.sp;
    guest->EFlags = probe->cpu.eflags & ~0x100u;
    guest->Rcx = (uintptr_t)probe;
    guest->Rdx = probe->address;
    guest->R8 = probe->r8;
    guest->R9 = probe->r9;
    guest->R10 = probe->r10;
    guest->R11 = probe->r11;
    __asm__ volatile("mov %%cs,%0\n\tmov %%ss,%1\n\tmov %%ds,%2\n\tmov %%es,%3\n\tmov %%fs,%4\n\tmov %%gs,%5"
        : "=m"(guest->SegCs), "=m"(guest->SegSs), "=m"(guest->SegDs),
          "=m"(guest->SegEs), "=m"(guest->SegFs), "=m"(guest->SegGs));
}

typedef struct native_raise_packet {
    uint64_t record, context, function;
    uint32_t first_chance;
} native_raise_packet_t;
void context_native_raise_thin(void);

__declspec(noreturn) void context_native_raise_returned(uint32_t status)
{
    common_failure_fatal(&(common_failure_t){.operation = "NtRaiseException", .status = status});
}

/* C32 borrows this compile-time size only while its exception call owns storage. */
typedef struct native_raise_storage {
    CONTEXT entry;
    EXCEPTION_RECORD record;
    native_raise_packet_t packet;
} native_raise_storage_t;
const uint32_t context_native_raise_size = sizeof(native_raise_storage_t);

static void native_stack_prepare(runtime_environment_t *environment, uint64_t sp)
{
    uint64_t *base = &environment->teb64.stack_base;
    uint64_t *limit = &environment->teb64.stack_limit;
    uint64_t *allocation = &environment->teb64.deallocation;
    if (sp >= *limit && sp < *base)
        return;
    if (sp >= *allocation && sp < *base) {
        *limit = *allocation;
        return;
    }
    NTSTATUS status = context_stack_query(sp, base, limit, allocation);
    if (status != 0)
        common_failure_fatal(&(common_failure_t){.operation = "NtQueryVirtualMemory", .status = (uint32_t)status,
            .present = COMMON_FAILURE_SP, .sp = sp});
}

uint64_t context_native_prepare_cpu(const runtime_cpu_state_t *cpu, void *storage,
    runtime_environment_t *environment)
{
    CONTEXT *context = NULL;
    uint32_t status = context_native_context_init(storage, &context);
    if (status != 0)
        common_failure_fatal(&(common_failure_t){.operation = "RtlInitializeExtendedContext2", .status = status});
    context_state_export(cpu, context);
    context->ContextFlags = native_config.context_flags;
    native_stack_prepare(environment, context->Rsp);
    return (uintptr_t)context;
}

uint64_t context_native_prepare_raise(const CONTEXT *fault,
    const runtime_memory_exception_t *exception, void *storage)
{
    native_raise_storage_t *raise = storage;
    CONTEXT *entry = &raise->entry;
    EXCEPTION_RECORD *record = &raise->record;
    native_raise_packet_t *packet = &raise->packet;
    zero_bytes(entry, sizeof(*entry));
    /* The original full fault context remains a separate Windows argument. */
    copy_bytes(&entry->Rax, &fault->Rax, 16 * sizeof(uint64_t));
    entry->SegCs = fault->SegCs;
    entry->SegSs = fault->SegSs;
    entry->SegDs = fault->SegDs;
    entry->SegEs = fault->SegEs;
    entry->SegFs = fault->SegFs;
    entry->SegGs = fault->SegGs;
    zero_bytes(record, sizeof(*record));
    record->ExceptionCode = exception->code;
    record->ExceptionFlags = exception->flags;
    record->ExceptionAddress = (void *)(uintptr_t)exception->address;
    record->NumberParameters = exception->nparams;
    for (DWORD i = 0; i < exception->nparams; i++)
        record->ExceptionInformation[i] = exception->information[i];
    *packet = (native_raise_packet_t){.record = (uintptr_t)record, .context = (uintptr_t)fault,
        .function = g_native_nt.raise_exception, .first_chance = !exception->second_chance};
    entry->Rip = (uintptr_t)context_native_raise_thin;
    entry->Rcx = (uintptr_t)packet;
    entry->EFlags = fault->EFlags & ~0x100u;
    entry->ContextFlags = CONTEXT_CONTROL | CONTEXT_INTEGER | CONTEXT_SEGMENTS;
    return (uintptr_t)entry;
}

uint64_t context_native_prepare_probe(const native_probe_t *probe, CONTEXT *storage, runtime_environment_t *environment)
{
    native_stack_prepare(environment, probe->cpu.sp);
    zero_bytes(storage, sizeof(*storage));
    native_probe_context(probe, storage);
    return (uintptr_t)storage;
}

/* The normal HOST64 ABI return carries only a target CONTEXT32. */
uint64_t context_native_enter(context_bridge_t *bridge, uint64_t next)
{
    runtime_execution_t *execution = context_native_current_execution();
    CONTEXT host;
    zero_bytes(&host, sizeof(host));
    bridge->context = (uintptr_t)&host;
    if (context_native_capture_host(&host, native_config.capture_context))
        return bridge->target32;
    context_transfer_abi64(&execution->host.environment, execution->guest,
        (const CONTEXT *)(uintptr_t)next);
}

void context_call_host_abi64(uint64_t target, uint64_t arguments)
{
    runtime_execution_t *execution = context_native_current_execution();
    CONTEXT resume;
    zero_bytes(&resume, sizeof(resume));
    context_guest_return_t continuation = {.context = (uintptr_t)&resume, .code64 = 1};
    if (!context_native_capture_host(&resume, native_config.capture_context)) {
        resume.Rax = 1;
        WOW64_CONTEXT host;
        common_copy_required(&host, (const void *)(uintptr_t)execution->host.context, sizeof(host));
        host.Eax = (uint32_t)target;
        host.Edx = (uint32_t)arguments;
        host.Ecx = (uint32_t)(arguments >> 32);
        host.Esi = (uint32_t)(uintptr_t)&continuation;
        host.Edi = (uint32_t)((uintptr_t)&continuation >> 32);
        host.Eip = (uint32_t)native_config.host_invoke32;
        context_native_return_host_abi64((uintptr_t)&host);
    }
}

typedef struct native_initial_teb { void *old_base, *old_limit, *base, *limit, *allocation; } native_initial_teb_t;
static void native_create_stack(native_initial_teb_t *stack, ULONG zero_bits)
{
    typedef NTSTATUS (NTAPI *create_t)(SIZE_T, SIZE_T, ULONG, SIZE_T, SIZE_T, native_initial_teb_t *);
    NTSTATUS status = ((create_t)(uintptr_t)native_config.create_user_stack)(
        0x10000, 0x100000, zero_bits, 0x1000, 0x10000, stack);
    if (status != 0)
        common_failure_fatal(&(common_failure_t){.operation = "RtlCreateUserStack", .status = (uint32_t)status});
}
static __declspec(noreturn) void context_native_first_host64(runtime_first_input_t *first)
{
    WOW64_CONTEXT context;
    zero_bytes(&context, sizeof(context));
    context.ContextFlags = WOW64_CONTEXT_CONTROL | WOW64_CONTEXT_INTEGER |
        WOW64_CONTEXT_SEGMENTS | WOW64_CONTEXT_EXTENDED_REGISTERS;
    context.SegCs = native_config.compatibility_cs;
    context.SegSs = native_config.compatibility_ss;
    context.SegDs = native_config.compatibility_ss;
    context.SegEs = native_config.compatibility_ss;
    context.SegFs = native_config.compatibility_fs;
    context.SegGs = native_config.compatibility_ss;
    context.Eip = (DWORD)native_config.first_entry32;
    context.Esp = (DWORD)first->host_stack_base - 16;
    context.Ecx = (DWORD)(uintptr_t)first;
    context.EFlags = 0x202;
    XMM_SAVE_AREA32 *fx = (XMM_SAVE_AREA32 *)(void *)context.ExtendedRegisters;
    fx->ControlWord = 0x037f;
    fx->MxCsr = 0x1f80;
    typedef NTSTATUS (NTAPI *set_t)(HANDLE, WOW64_CONTEXT *);
    NTSTATUS status = ((set_t)(uintptr_t)native_config.set_wow64_context)((HANDLE)-2, &context);
    if (status != 0)
        common_failure_fatal(&(common_failure_t){.operation = "RtlWow64SetThreadContext", .status = (uint32_t)status});
    for (;;) {
        __try {
            native_simulate();
        } __except ((native_pass_exception(GetExceptionInformation()), EXCEPTION_EXECUTE_HANDLER)) {
            /* The system prepared x86 dispatch and unwound the real native
             * call frame, as in the Windows/Wine CPU wrapper. */
        }
    }
}

__declspec(noreturn) void context_native_first_landing_c(runtime_first_input_t *first)
{
    runtime_environment_t *guest = native_first_guest();
    fields32_read(&guest->teb);
    fields64_read(&guest->teb64);
    native_initial_teb_t host32, host64;
    zero_bytes(&host32, sizeof(host32));
    zero_bytes(&host64, sizeof(host64));
    native_create_stack(&host32, 1);
    native_create_stack(&host64, 0);
    first->host_stack_base = (uintptr_t)host32.base;
    first->host_allocation = (uintptr_t)host32.allocation;
    first->host_native_allocation = (uintptr_t)host64.allocation;
    native_fields64_t host_fields64;
    fields64_read(&host_fields64);
    host_fields64.stack_base = (uintptr_t)host64.base;
    host_fields64.stack_limit = (uintptr_t)host64.limit;
    host_fields64.deallocation = (uintptr_t)host64.allocation;
    host_fields64.guaranteed_stack_bytes = 0;
    native_fields32_t host_fields32;
    fields32_read(&host_fields32);
    host_fields32.exception_list = UINT32_MAX;
    host_fields32.stack_base = (uintptr_t)host32.base;
    host_fields32.stack_limit = (uintptr_t)host32.limit;
    host_fields32.deallocation = (uintptr_t)host32.allocation;
    host_fields32.guaranteed_stack_bytes = 0;
    CONTEXT entry;
    zero_bytes(&entry, sizeof(entry));
    typedef void (NTAPI *capture_t)(CONTEXT *);
    ((capture_t)(uintptr_t)native_config.capture_context)(&entry);
    entry.ContextFlags = CONTEXT_CONTROL | CONTEXT_INTEGER | CONTEXT_SEGMENTS | CONTEXT_FLOATING_POINT;
    entry.Rip = (uintptr_t)context_native_first_host64;
    entry.Rsp = (uintptr_t)host64.base - 0x28;
    entry.Rcx = (uintptr_t)first;
    runtime_environment_t host;
    zero_bytes(&host, sizeof(host));
    copy_bytes(&host.teb, &host_fields32, sizeof(host.teb));
    copy_bytes(&host.teb64, &host_fields64, sizeof(host.teb64));
    install_environment(guest, &host, &entry);
}
__declspec(noreturn) void context_native_probe_complete(native_probe_t *probe, uint64_t low, uint64_t high)
{
    probe->result[0] = low;
    probe->result[1] = high;
    probe->exception.code = 0;
    runtime_execution_t *frame = context_native_current_execution();
    context_native_return_host_abi64(frame->host.context);
}
extern const BYTE context_native_trap_resume[];
NTSTATUS context_native_trap_raise(uint64_t raise, EXCEPTION_RECORD *record, CONTEXT *context, uint64_t capture);
static intptr_t native_breakpoint_delta;
static LONG native_measure_filter(EXCEPTION_POINTERS *exception)
{
    if (exception->ExceptionRecord->ExceptionAddress != context_native_trap_resume)
        return EXCEPTION_CONTINUE_SEARCH;
    native_breakpoint_delta = (intptr_t)(exception->ContextRecord->Rip - (uintptr_t)context_native_trap_resume);
    exception->ContextRecord->Rip = (uintptr_t)context_native_trap_resume;
    exception->ContextRecord->Rax = 0;
    return EXCEPTION_CONTINUE_EXECUTION;
}
intptr_t context_native_measure_breakpoint(void)
{
    EXCEPTION_RECORD record;
    zero_bytes(&record, sizeof(record));
    CONTEXT context;
    zero_bytes(&context, sizeof(context));
    record.ExceptionCode = EXCEPTION_BREAKPOINT;
    record.NumberParameters = 1;
    record.ExceptionAddress = (void *)context_native_trap_resume;
    NTSTATUS status = 0;
    __try {
        status = context_native_trap_raise(g_native_nt.raise_exception, &record, &context, native_config.capture_context);
    } __except (native_measure_filter(GetExceptionInformation())) {
        __builtin_unreachable();
    }
    if (status != 0)
        common_failure_fatal(&(common_failure_t){.operation = "NtRaiseException", .status = (uint32_t)status});
    return native_breakpoint_delta;
}
