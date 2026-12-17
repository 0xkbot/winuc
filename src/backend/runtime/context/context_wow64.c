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

runtime_native_frame_t *context_native_current_frame(void)
{
    return *(runtime_native_frame_t **)(void *)(native_tls_block() + native_config.frame_pointer_offset);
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

/* Each snapshot is the Windows system pause32 area, never a CPU replacement. */
void context_native_wow64_read(native_wow64_state_t *state)
{
    WOW64_CONTEXT *context = (WOW64_CONTEXT *)(void *)state;
    zero_bytes(context, sizeof(*context));
    context->ContextFlags = WOW64_CONTEXT_CONTROL | WOW64_CONTEXT_INTEGER |
        WOW64_CONTEXT_SEGMENTS | WOW64_CONTEXT_EXTENDED_REGISTERS;
    typedef NTSTATUS (NTAPI *get_t)(HANDLE, WOW64_CONTEXT *);
    NTSTATUS status = ((get_t)(uintptr_t)native_config.get_wow64_context)((HANDLE)-2, context);
    if (status != 0)
        common_failure_fatal(&(common_failure_t){.operation = "RtlWow64GetThreadContext", .status = (uint32_t)status});
}
static void native_wow64_install(const native_wow64_state_t *state)
{
    typedef NTSTATUS (NTAPI *set_t)(HANDLE, const WOW64_CONTEXT *);
    NTSTATUS status = ((set_t)(uintptr_t)native_config.set_wow64_context)(
        (HANDLE)-2, (const WOW64_CONTEXT *)(const void *)state);
    if (status != 0)
        common_failure_fatal(&(common_failure_t){.operation = "RtlWow64SetThreadContext", .status = (uint32_t)status});
}

static void native_hidden_capture(runtime_cpu_state_t *out,const CONTEXT *context)
{
    copy_bytes(out->gpr+8,&context->R8,4*sizeof(uint64_t));
    if ((context->ContextFlags & CONTEXT_FLOATING_POINT)==CONTEXT_FLOATING_POINT)
        copy_bytes(out->fx+288,context->FltSave.XmmRegisters+8,128);
    if ((context->ContextFlags & CONTEXT_XSTATE)==CONTEXT_XSTATE) {
        typedef DWORD64 (NTAPI *mask_t)(void *);
        typedef void *(NTAPI *locate_t)(void *,DWORD,DWORD *);
        void *extended=(void *)(context+1);
        DWORD64 mask=((mask_t)(uintptr_t)native_config.get_xstate_mask)(extended);
        if ((mask&4)!=0) {
            DWORD length=0;
            BYTE *avx=((locate_t)(uintptr_t)native_config.locate_xstate)(extended,2,&length);
            copy_bytes(out->ymmh+128,avx+128,128);
        } else for (unsigned i=128;i<256;i++) out->ymmh[i]=0;
    }
}

static void native_cpu_capture(runtime_cpu_state_t *cpu, const CONTEXT *context, bool existing)
{
    uint64_t wow64[4] = {cpu->gpr[12], cpu->gpr[13], cpu->gpr[14], cpu->gpr[15]};
    context_state_capture(cpu, context);
    if (existing && context->SegCs == native_config.compatibility_cs)
        copy_bytes(cpu->gpr + 12, wow64, sizeof(wow64));
}

/* The Windows exit record is authoritative for these GUEST fields. */
static void native_conversion_capture(runtime_native_frame_t *frame, const CONTEXT *context)
{
    uint64_t *conversion = frame != NULL
        ? (uint64_t *)(uintptr_t)frame->guest_conversion
        : (uint64_t *)(void *)(native_tls_block() + native_config.first_conversion_offset);
    copy_bytes(conversion, &context->R12, 4 * sizeof(uint64_t));
}

LONG NTAPI context_veh(EXCEPTION_POINTERS *exception)
{
    runtime_native_frame_t *frame = context_native_current_frame();
    EXCEPTION_RECORD *record = exception->ExceptionRecord;
    CONTEXT *context = exception->ContextRecord;
    if (frame != NULL && frame->probe != 0) {
        native_probe_t *probe = (native_probe_t *)(uintptr_t)frame->probe;
        if ((uintptr_t)record->ExceptionAddress == probe->instruction) {
            probe->exception.code = record->ExceptionCode;
            probe->exception.flags = record->ExceptionFlags;
            probe->exception.address = (uintptr_t)record->ExceptionAddress;
            probe->exception.nparams = record->NumberParameters;
            for (DWORD i = 0; i < record->NumberParameters; i++)
                probe->exception.information[i] = record->ExceptionInformation[i];
            fields32_read((native_fields32_t *)(uintptr_t)frame->sample_env32);
            fields64_read((native_fields64_t *)(uintptr_t)frame->sample_env64);
            context->Rip = (uintptr_t)context_native_landing;
            context->Rcx = (uintptr_t)frame;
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
    if (record->ExceptionInformation[1]!=context->Rip) {
        if ((uintptr_t)record->ExceptionAddress==record->ExceptionInformation[1]) {
            BYTE *tls=native_tls_block();
            runtime_cpu_state_t *cpu = (runtime_cpu_state_t *)(void *)(tls+native_config.cpu_offset);
            native_hidden_capture(cpu, context);
            native_conversion_capture(frame, context);
            if (frame == NULL)
                copy_bytes(cpu->gpr + 12, &context->R12, 4 * sizeof(uint64_t));
            uint64_t target = *(const uint64_t *)(const void *)(tls + native_config.sample64_target_offset);
            native_fields64_t *sample = target != 0 ? (native_fields64_t *)(uintptr_t)target
                : (native_fields64_t *)(void *)(tls + native_config.sample64_offset);
            fields64_read(sample);
        }
        return EXCEPTION_CONTINUE_SEARCH;
    }
    typedef NTSTATUS (NTAPI *query_t)(HANDLE, void *, ULONG, void *, SIZE_T, SIZE_T *);
    MEMORY_BASIC_INFORMATION info;
    zero_bytes(&info, sizeof(info));
    SIZE_T returned = 0;
    NTSTATUS status = ((query_t)(uintptr_t)g_native_nt.query)((HANDLE)-1,
        (void *)(uintptr_t)context->Rip, 0, &info, sizeof(info), &returned);
    DWORD protection = info.Protect & 0xff;
    bool executable = protection == PAGE_EXECUTE || protection == PAGE_EXECUTE_READ ||
        protection == PAGE_EXECUTE_READWRITE || protection == PAGE_EXECUTE_WRITECOPY;
    if (status != 0 || info.State != MEM_COMMIT || (info.Protect & PAGE_GUARD) || executable)
        return EXCEPTION_CONTINUE_SEARCH;
    if (context->SegCs == native_config.compatibility_cs)
        native_conversion_capture(frame, context);
    if (frame == NULL) {
        BYTE *tls = native_tls_block();
        native_cpu_capture((runtime_cpu_state_t *)(void *)(tls + native_config.cpu_offset), context, false);
        fields32_read((native_fields32_t *)(void *)(tls + native_config.sample32_offset));
        fields64_read((native_fields64_t *)(void *)(tls + native_config.sample64_offset));
        runtime_first_input_t *first = (runtime_first_input_t *)(void *)(tls + native_config.first_offset);
        first->input = (uintptr_t)(tls + native_config.input_offset);
        context->Rip = (uintptr_t)context_native_first_landing;
        context->Rcx = (uintptr_t)first;
        context->EFlags &= ~0x100u;
        context->ContextFlags &= ~0x10u;
        return EXCEPTION_CONTINUE_EXECUTION;
    }
    native_cpu_capture((runtime_cpu_state_t *)(uintptr_t)frame->cpu_output, context, true);
    fields32_read((native_fields32_t *)(uintptr_t)frame->sample_env32);
    fields64_read((native_fields64_t *)(uintptr_t)frame->sample_env64);
    context->Rip = (uintptr_t)context_native_landing;
    context->Rcx = (uintptr_t)frame;
    context->EFlags &= ~0x100u;
    context->ContextFlags &= ~0x10u;
    return EXCEPTION_CONTINUE_EXECUTION;
}

__declspec(noreturn) void context_native_landing_c(runtime_native_frame_t *frame)
{
    typedef NTSTATUS (NTAPI *continue_t)(CONTEXT *, BOOLEAN);
    CONTEXT *host = (CONTEXT *)(uintptr_t)frame->host_context;
    if (frame->guest_wow64 != 0) {
        context_native_wow64_read((native_wow64_state_t *)(uintptr_t)frame->guest_wow64);
        native_wow64_install((const native_wow64_state_t *)(uintptr_t)frame->host_wow64_context);
    }
    host->Rax = 1;
    native_fields32_t source32;
    native_fields64_t source64;
    fields32_read(&source32);
    fields64_read(&source64);
    fields32_write((const native_fields32_t *)(uintptr_t)frame->host_env32);
    fields64_write(&frame->host_env64);
    NTSTATUS status = ((continue_t)(uintptr_t)g_native_nt.continue_context)(host, FALSE);
    fields32_write(&source32);
    fields64_write(&source64);
    common_failure_fatal(&(common_failure_t){.operation = "context_install", .status = (uint32_t)status});
}

__declspec(noreturn) void context_native_public_return(CONTEXT *context, const BYTE *state)
{
    runtime_native_frame_t *frame = context_native_current_frame();
    runtime_cpu_state_t *cpu = (runtime_cpu_state_t *)(uintptr_t)frame->cpu_output;
    copy_bytes(&context->FltSave, state, 512);
    copy_bytes(&context->MxCsr, state + 24, sizeof(context->MxCsr));
    native_cpu_capture(cpu, context, true);
    if ((native_config.xstate_mask & 4) != 0 && (*(const uint64_t *)(const void *)(state + 512) & 4) != 0)
        copy_bytes(cpu->ymmh, state + 576, sizeof(cpu->ymmh));
    else
        zero_bytes(cpu->ymmh, sizeof(cpu->ymmh));
    fields32_read((native_fields32_t *)(uintptr_t)frame->sample_env32);
    fields64_read((native_fields64_t *)(uintptr_t)frame->sample_env64);
    context_native_landing_c(frame);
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
    runtime_native_frame_t *frame = context_native_current_frame();
    runtime_cpu_state_t *cpu = (runtime_cpu_state_t *)(uintptr_t)frame->cpu_output;
    cpu->pc = (uintptr_t)context_native_close_complete;
    context_native_landing_c(frame);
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

/* This borrowed CONTEXT32 belongs to an x86 integer helper, not a guest CPU. */
static void native_context32(const WOW64_CONTEXT *source, CONTEXT *guest)
{
    guest->ContextFlags = CONTEXT_CONTROL | CONTEXT_INTEGER | CONTEXT_SEGMENTS;
    guest->Rip = source->Eip;
    guest->Rsp = source->Esp;
    guest->EFlags = source->EFlags;
    guest->Rax = source->Eax;
    guest->Rcx = source->Ecx;
    guest->Rdx = source->Edx;
    guest->Rbx = source->Ebx;
    guest->Rbp = source->Ebp;
    guest->Rsi = source->Esi;
    guest->Rdi = source->Edi;
    guest->SegEs = (WORD)source->SegEs;
    guest->SegCs = (WORD)source->SegCs;
    guest->SegSs = (WORD)source->SegSs;
    guest->SegDs = (WORD)source->SegDs;
    guest->SegFs = (WORD)source->SegFs;
    guest->SegGs = (WORD)source->SegGs;
}

/* The basic HOST context and exception record belong to this actual C64 frame. */
void context_native_execute_c(runtime_native_frame_t *frame)
{
    CONTEXT host;
    zero_bytes(&host, sizeof(host));
    native_wow64_state_t host_wow64;
    if (frame->guest_wow64 != 0) {
        context_native_wow64_read(&host_wow64);
        frame->host_wow64_context = (uintptr_t)&host_wow64;
    }
    EXCEPTION_RECORD record;
    zero_bytes(&record, sizeof(record));
    CONTEXT probe_context;
    CONTEXT *guest = NULL;
    if (frame->probe != 0) {
        zero_bytes(&probe_context, sizeof(probe_context));
        guest = &probe_context;
        native_probe_context((const native_probe_t *)(uintptr_t)frame->probe, guest);
    } else if (frame->guest32 != 0) {
        zero_bytes(&probe_context, sizeof(probe_context));
        guest = &probe_context;
        copy_bytes(&guest->R12, (const void *)(uintptr_t)frame->guest_conversion, 4 * sizeof(uint64_t));
        native_context32((const WOW64_CONTEXT *)(uintptr_t)frame->guest32, guest);
    } else {
        uint32_t status = context_native_context_init((void *)(uintptr_t)frame->guest_storage, &guest);
        if (status != 0)
            common_failure_fatal(&(common_failure_t){.operation = "RtlInitializeExtendedContext2", .status = status});
        const runtime_cpu_state_t *cpu = (const runtime_cpu_state_t *)(uintptr_t)frame->cpu_output;
        if (cpu->segment[1].selector == native_config.compatibility_cs) {
            copy_bytes(&guest->R12, (const void *)(uintptr_t)frame->guest_conversion, 4 * sizeof(uint64_t));
            context_state_export_compatibility(cpu, guest);
        } else {
            context_state_export(cpu, guest);
        }
        guest->ContextFlags = native_config.context_flags;
    }
    bool compatibility = guest->SegCs == native_config.compatibility_cs;
    if (frame->exception != 0) {
        const runtime_memory_exception_t *fact = (const runtime_memory_exception_t *)(uintptr_t)frame->exception;
        record.ExceptionCode = fact->code;
        record.ExceptionFlags = fact->flags;
        record.ExceptionAddress = (void *)(uintptr_t)fact->address;
        record.NumberParameters = fact->nparams;
        for (DWORD i = 0; i < fact->nparams; i++)
            record.ExceptionInformation[i] = fact->information[i];
    }
    native_fields64_t *sample64 = (native_fields64_t *)(uintptr_t)frame->sample_env64;
    native_fields32_t *sample32 = (native_fields32_t *)(uintptr_t)frame->sample_env32;
    native_fields32_t installed32;
    copy_bytes(&installed32, sample32, sizeof(installed32));
    native_fields64_t installed;
    copy_bytes(&installed, sample64, sizeof(installed));
    common_native_call_frame_t *common_frame = (common_native_call_frame_t *)(uintptr_t)frame->common_frame;
    bool covered32 = compatibility &&
        (guest->Rsp < installed32.stack_limit || guest->Rsp >= installed32.stack_base);
    if (covered32) {
        if (guest->Rsp >= installed32.deallocation && guest->Rsp < installed32.stack_base) {
            installed32.stack_limit = installed32.deallocation;
        } else {
            NTSTATUS queried = context_stack_query(guest->Rsp, &installed32.stack_base,
                &installed32.stack_limit, &installed32.deallocation);
            if (queried != 0)
                common_failure_fatal(&(common_failure_t){.operation = "NtQueryVirtualMemory", .status = (uint32_t)queried,
                    .present = COMMON_FAILURE_SP, .sp = guest->Rsp});
        }
    }
    bool covered = !compatibility &&
        (guest->Rsp < installed.stack_limit || guest->Rsp >= installed.stack_base);
    if (covered) {
        if (guest->Rsp >= sample32->deallocation && guest->Rsp < sample32->stack_base) {
            installed.stack_base = sample32->stack_base;
            installed.stack_limit = sample32->stack_limit;
            installed.deallocation = sample32->deallocation;
        } else {
            NTSTATUS queried = context_stack_query(guest->Rsp, &installed.stack_base,
                &installed.stack_limit, &installed.deallocation);
            if (queried != 0) {
                common_failure_fatal(&(common_failure_t){.operation = "NtQueryVirtualMemory", .status = (uint32_t)queried,
                    .present = COMMON_FAILURE_SP, .sp = guest->Rsp});
            }
        }
    }
    frame->host_context = (uintptr_t)&host;
    fields64_read(&frame->host_env64);
    if (context_native_capture_host(&host, native_config.capture_context)) {
        if (compatibility && sample64->deallocation == common_frame->native_stack.deallocation) {
            common_frame->native_stack.stack_base = sample64->stack_base;
            common_frame->native_stack.stack_limit = sample64->stack_limit;
            common_frame->native_stack.deallocation = sample64->deallocation;
            common_frame->native_stack.guaranteed_stack_bytes = sample64->guaranteed_stack_bytes;
        }
        return;
    }
    if (frame->guest_wow64 != 0)
        native_wow64_install((const native_wow64_state_t *)(uintptr_t)frame->guest_wow64);
    fields32_write(&installed32);
    fields64_write(&installed);
    NTSTATUS status = 0;
    if (frame->exception != 0) {
        typedef NTSTATUS (NTAPI *raise_t)(EXCEPTION_RECORD *, CONTEXT *, BOOLEAN);
        const runtime_memory_exception_t *fact = (const runtime_memory_exception_t *)(uintptr_t)frame->exception;
        status = ((raise_t)(uintptr_t)g_native_nt.raise_exception)(&record, guest, !fact->second_chance);
    } else {
        typedef NTSTATUS (NTAPI *continue_t)(CONTEXT *, BOOLEAN);
        status = ((continue_t)(uintptr_t)g_native_nt.continue_context)(guest, FALSE);
    }
    if (frame->guest_wow64 != 0)
        native_wow64_install(&host_wow64);
    fields32_write((const native_fields32_t *)(uintptr_t)frame->host_env32);
    fields64_write(&frame->host_env64);
    common_failure_fatal(&(common_failure_t){.operation = "context_install", .status = (uint32_t)status});
}


/* Called inside the call32 assembly frame after ABI state has been saved.
 * System Set may replace FP state; the assembly epilogue restores its caller. */
void context_native_call32_host_enter(runtime_native_frame_t *frame)
{
    context_native_wow64_read((native_wow64_state_t *)(uintptr_t)frame->guest_wow64);
    native_wow64_install((const native_wow64_state_t *)(uintptr_t)frame->host_wow64_context);
}
void context_native_call32_host_leave(runtime_native_frame_t *frame)
{
    context_native_wow64_read((native_wow64_state_t *)(uintptr_t)frame->host_wow64_context);
    native_wow64_install((const native_wow64_state_t *)(uintptr_t)frame->guest_wow64);
}

uint64_t context_native_call32_entry(uint32_t function, const void *arguments,
    uint32_t stack_bytes, runtime_native_frame_t *frame, uint32_t compatibility_cs,
    common_native_call_frame_t *common_frame, const native_fields64_t *guest64);

uint64_t context_native_call32(uint32_t function, const void *arguments, uint32_t stack_bytes)
{
    runtime_native_frame_t *frame = context_native_current_frame();
    native_fields32_t guest32;
    native_fields64_t guest64;
    fields32_read(&guest32);
    fields64_read(&guest64);
    fields32_write((const native_fields32_t *)(uintptr_t)frame->host_env32);
    BYTE *teb = (BYTE *)NtCurrentTeb();
    *(uint32_t *)(teb + 0x68) = frame->host_env64.last_error;
    *(int32_t *)(teb + 0x1250) = frame->host_env64.last_status;
    uint64_t result = context_native_call32_entry(function, arguments, stack_bytes,
        frame, native_config.compatibility_cs,
        (common_native_call_frame_t *)(uintptr_t)frame->common_frame, &guest64);
    fields32_read((native_fields32_t *)(uintptr_t)frame->host_env32);
    frame->host_env64.last_error = *(uint32_t *)(teb + 0x68);
    frame->host_env64.last_status = *(int32_t *)(teb + 0x1250);
    fields32_write(&guest32);
    *(uint32_t *)(teb + 0x68) = guest64.last_error;
    *(int32_t *)(teb + 0x1250) = guest64.last_status;
    return result;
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
    native_wow64_state_t *first_wow64 = (native_wow64_state_t *)(void *)(
        native_tls_block() + native_config.first_wow64_offset);
    context_native_wow64_read(first_wow64);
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
    entry.Rsp = (uintptr_t)host64.base - 8;
    entry.Rcx = (uintptr_t)first;
    native_fields32_t source32;
    native_fields64_t source64;
    fields32_read(&source32);
    fields64_read(&source64);
    fields32_write(&host_fields32);
    fields64_write(&host_fields64);
    typedef NTSTATUS (NTAPI *continue_t)(CONTEXT *, BOOLEAN);
    NTSTATUS status = ((continue_t)(uintptr_t)g_native_nt.continue_context)(&entry, FALSE);
    fields32_write(&source32);
    fields64_write(&source64);
    common_failure_fatal(&(common_failure_t){.operation = "context_install", .status = (uint32_t)status});
}
__declspec(noreturn) void context_native_probe_complete(native_probe_t *probe, uint64_t low, uint64_t high)
{
    probe->result[0] = low;
    probe->result[1] = high;
    probe->exception.code = 0;
    runtime_native_frame_t *frame = context_native_current_frame();
    fields32_read((native_fields32_t *)(uintptr_t)frame->sample_env32);
    fields64_read((native_fields64_t *)(uintptr_t)frame->sample_env64);
    context_native_landing_c(frame);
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
