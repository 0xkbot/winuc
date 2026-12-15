/* Native WoW64 half of the actual execution frame. Built as AMD64 code inside
 * the PE32 backend; Windows owns exception dispatch and context restoration. */
#include <windows.h>
#include <winternl.h>
#include <stdint.h>
#include "backend/common.h"
#include "context_native.h"
#include "backend/memory/region.h"
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunused-function"
#include "runtime.h"
#pragma clang diagnostic pop

static void copy_bytes(void *destination, const void *source, size_t size);
static void zero_bytes(void *destination, size_t size);
#define CONTEXT_AMD64_COPY copy_bytes
#include "context_amd64_int.h"
#undef CONTEXT_AMD64_COPY
static runtime_native_config_t native_config;
const runtime_native_config_t *context_native_configuration(void) { return &native_config; }
uint64_t context_native_chkstk;
uint64_t context_native_c_specific_handler;
static void (NTAPI *native_simulate)(void);
static void (NTAPI *native_pass_exception)(EXCEPTION_POINTERS *);
void context_native_landing(void);
void context_native_first_landing(void);

uint32_t context_native_configure(const runtime_native_config_t *config)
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
        return (uint32_t)status;
    char name[] = "BTCpuSimulate";
    ANSI_STRING procedure = {sizeof(name)-1, sizeof(name), name};
    status = ((procedure_t)(uintptr_t)config->get_procedure)(module, &procedure, 0, (void **)&native_simulate);
    if (status != 0)
        return (uint32_t)status;
    WCHAR wow64_name[] = L"wow64.dll";
    UNICODE_STRING wow64_string = {sizeof(wow64_name)-sizeof(WCHAR), sizeof(wow64_name), wow64_name};
    status = ((module_t)(uintptr_t)config->get_dll_handle)(NULL, 0, &wow64_string, &module);
    if (status != 0)
        return (uint32_t)status;
    char pass_name[] = "Wow64PassExceptionToGuest";
    ANSI_STRING pass_procedure = {sizeof(pass_name)-1, sizeof(pass_name), pass_name};
    status = ((procedure_t)(uintptr_t)config->get_procedure)(module, &pass_procedure, 0, (void **)&native_pass_exception);
    return (uint32_t)status;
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

static void copy_bytes(void *destination, const void *source, size_t size)
{
    volatile BYTE *out = destination;
    const volatile BYTE *in = source;
    for (size_t i = 0; i < size; i++)
        out[i] = in[i];
}

static void zero_bytes(void *destination, size_t size)
{
    volatile BYTE *out = destination;
    for (size_t i = 0; i < size; i++) out[i] = 0;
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
    *(uint32_t *)(teb + 0x0) = in->exception_list;
    *(uint32_t *)(teb + 0x4) = in->stack_base;
    *(uint32_t *)(teb + 0x8) = in->stack_limit;
    *(uint32_t *)(teb + 0xe0c) = in->deallocation;
    *(uint32_t *)(teb + 0xf78) = in->guaranteed_stack_bytes;
    *(uint32_t *)(teb + 0x34) = in->last_error;
    *(int32_t *)(teb + 0xbf4) = in->last_status;
}

static runtime_cpu_segment_t native_segment(WORD selector, uint64_t base)
{
    uint32_t flags = 0, limit = 0;
    if ((selector & ~3u) != 0)
        __asm__ volatile("lar %w2,%0\n\tlsl %w2,%1" : "=r"(flags), "=r"(limit) : "r"(selector) : "cc");
    return (runtime_cpu_segment_t){.base = base, .limit = limit, .flags = flags, .selector = selector};
}

static void native_cpu_capture(runtime_cpu_state_t *out, const CONTEXT *context)
{
    runtime_cpu_state_t captured;
    /* Aggregate zero-init can emit a call to the PE32 CRT memset. */
    zero_bytes(&captured, sizeof(captured));
    copy_bytes(captured.segment, out->segment, sizeof(captured.segment));
    const uint16_t control = 0x037f;
    const uint32_t mxcsr = 0x1f80;
    copy_bytes(captured.fx, &control, sizeof(control));
    copy_bytes(captured.fx + 24, &mxcsr, sizeof(mxcsr));
    context_native_state_import(&captured, context);
    if ((context->ContextFlags & CONTEXT_CONTROL) == CONTEXT_CONTROL) {
        captured.segment[1] = native_segment(context->SegCs, 0);
        captured.segment[2] = native_segment(context->SegSs, 0);
    }
    if ((context->ContextFlags & CONTEXT_SEGMENTS) == CONTEXT_SEGMENTS) {
        captured.segment[0] = native_segment(context->SegEs, 0);
        captured.segment[3] = native_segment(context->SegDs, 0);
        captured.segment[4] = native_segment(context->SegFs, (uintptr_t)teb32_current());
        captured.segment[5] = native_segment(context->SegGs, (uintptr_t)NtCurrentTeb());
    }
    copy_bytes(out, &captured, sizeof(captured));
}

static void native_hidden_capture(runtime_cpu_state_t *out,const CONTEXT *context)
{
    copy_bytes(out->gpr+8,&context->R8,8*sizeof(uint64_t));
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

LONG NTAPI context_native_veh(EXCEPTION_POINTERS *exception)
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
    region_info_t region = {0};
    if (record->ExceptionCode != EXCEPTION_ACCESS_VIOLATION ||
        record->NumberParameters < 2 || record->ExceptionInformation[0] != 8 ||
        (!region_lookup64(record->ExceptionInformation[1], &region) || !region.current_x))
        return EXCEPTION_CONTINUE_SEARCH;
    if (record->ExceptionInformation[1]!=context->Rip) {
        if ((uintptr_t)record->ExceptionAddress==record->ExceptionInformation[1]) {
            BYTE *tls=native_tls_block();
            native_hidden_capture((runtime_cpu_state_t *)(void *)(tls+native_config.cpu_offset),context);
            uint64_t target = *(const uint64_t *)(const void *)(tls + native_config.sample64_target_offset);
            native_fields64_t *sample = target != 0 ? (native_fields64_t *)(uintptr_t)target
                : (native_fields64_t *)(void *)(tls + native_config.sample64_offset);
            fields64_read(sample);
        }
        return EXCEPTION_CONTINUE_SEARCH;
    }
    typedef NTSTATUS (NTAPI *query_t)(HANDLE, void *, ULONG, void *, SIZE_T, SIZE_T *);
    MEMORY_BASIC_INFORMATION info = {0};
    SIZE_T returned = 0;
    NTSTATUS status = ((query_t)(uintptr_t)native_config.query_memory)((HANDLE)-1,
        (void *)(uintptr_t)context->Rip, 0, &info, sizeof(info), &returned);
    DWORD protection = info.Protect & 0xff;
    bool executable = protection == PAGE_EXECUTE || protection == PAGE_EXECUTE_READ ||
        protection == PAGE_EXECUTE_READWRITE || protection == PAGE_EXECUTE_WRITECOPY;
    if (status != 0 || info.State != MEM_COMMIT || (info.Protect & PAGE_GUARD) || executable)
        return EXCEPTION_CONTINUE_SEARCH;
    if (frame == NULL) {
        BYTE *tls = native_tls_block();
        native_cpu_capture((runtime_cpu_state_t *)(void *)(tls + native_config.cpu_offset), context);
        fields32_read((native_fields32_t *)(void *)(tls + native_config.sample32_offset));
        fields64_read((native_fields64_t *)(void *)(tls + native_config.sample64_offset));
        native_first_input_t *first = (native_first_input_t *)(void *)(tls + native_config.first_offset);
        first->input = (uint32_t)(uintptr_t)(tls + native_config.input_offset);
        context->Rip = (uintptr_t)context_native_first_landing;
        context->Rcx = (uintptr_t)first;
        context->EFlags &= ~0x100u;
        context->ContextFlags &= ~0x10u;
        return EXCEPTION_CONTINUE_EXECUTION;
    }
    native_cpu_capture((runtime_cpu_state_t *)(uintptr_t)frame->cpu_output, context);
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
    host->Rax = 1;
    native_fields32_t source32 = {0};
    native_fields64_t source64 = {0};
    fields32_read(&source32);
    fields64_read(&source64);
    fields32_write((const native_fields32_t *)(uintptr_t)frame->host_env32);
    fields64_write(&frame->host_env64);
    NTSTATUS status = ((continue_t)(uintptr_t)native_config.continue_context)(host, FALSE);
    fields32_write(&source32);
    fields64_write(&source64);
    frame->install_status = (uint32_t)status;
    common_failure_fatal64(&(common_failure_t){.operation = "context_install", .status = (uint32_t)status});
}

/* A real Windows x86 callback reached its x86 landing while this same native
 * frame was paused. Its CPU32 input has already been captured by the x86 VEH. */
__declspec(noreturn) void context_native_resume_callback(runtime_native_frame_t *frame)
{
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

void context_native_state_export(const runtime_cpu_state_t *cpu, CONTEXT *context)
{
    context_amd64_export_base(cpu, context);
    if ((native_config.xstate_mask & 4) != 0) {
        typedef void *(NTAPI *locate_t)(void *, DWORD, DWORD *);
        typedef void (NTAPI *mask_t)(void *, DWORD64);
        void *extended = context + 1;
        DWORD avx_length = 0;
        void *avx = ((locate_t)(uintptr_t)native_config.locate_xstate)(extended, 2, &avx_length);
        copy_bytes(avx, cpu->ymmh, sizeof(cpu->ymmh));
        ((mask_t)(uintptr_t)native_config.set_xstate_mask)(extended, native_config.xstate_mask);
    }
}

void context_native_state_import(runtime_cpu_state_t *cpu, const CONTEXT *context)
{
    context_amd64_import_base(cpu, context);
    if ((context->ContextFlags & CONTEXT_XSTATE) == CONTEXT_XSTATE) {
        typedef DWORD64 (NTAPI *mask_t)(void *);
        typedef void *(NTAPI *locate_t)(void *, DWORD, DWORD *);
        void *extended = (void *)(context + 1);
        DWORD64 mask = ((mask_t)(uintptr_t)native_config.get_xstate_mask)(extended);
        if ((mask & 4) != 0) {
            DWORD length = 0;
            void *avx = ((locate_t)(uintptr_t)native_config.locate_xstate)(extended, 2, &length);
            copy_bytes(cpu->ymmh, avx, sizeof(cpu->ymmh));
        } else {
            zero_bytes(cpu->ymmh, sizeof(cpu->ymmh));
        }
    }
}

uint64_t context_native_close_target(const runtime_cpu_state_t *cpu, bool call)
{
    void *storage = __builtin_alloca(native_config.context_size);
    CONTEXT *caller = NULL;
    uint32_t status = context_native_context_init(storage, &caller);
    if (status != 0)
        common_failure_fatal64(&(common_failure_t){.operation = "RtlInitializeExtendedContext2", .status = status});
    context_native_state_export(cpu, caller);
    if (call) {
        copy_bytes(&caller->Rip, (const void *)(uintptr_t)cpu->gpr[4], sizeof(caller->Rip));
        caller->Rsp += sizeof(uint64_t);
    }
    typedef PRUNTIME_FUNCTION (NTAPI *lookup_t)(DWORD64, DWORD64 *, void *);
    typedef PEXCEPTION_ROUTINE (NTAPI *unwind_t)(DWORD, DWORD64, DWORD64, PRUNTIME_FUNCTION,
        CONTEXT *, void **, DWORD64 *, void *);
    DWORD64 base = 0, target = caller->Rsp;
    PRUNTIME_FUNCTION function = ((lookup_t)(uintptr_t)native_config.lookup_function)(caller->Rip, &base, NULL);
    if (function != NULL) {
        void *data = NULL;
        ((unwind_t)(uintptr_t)native_config.virtual_unwind)(UNW_FLAG_NHANDLER, base, caller->Rip,
            function, caller, &data, &target, NULL);
    }
    return target;
}

__declspec(noreturn) void context_native_close_unwind(void *target, void *continuation)
{
    typedef void (NTAPI *unwind_t)(void *, void *, EXCEPTION_RECORD *, void *, CONTEXT *, void *);
    CONTEXT context;
    zero_bytes(&context, sizeof(context));
    ((unwind_t)(uintptr_t)native_config.unwind_ex)(target, continuation, NULL, NULL, &context, NULL);
    __builtin_unreachable();
}

__declspec(noreturn) void context_native_close_complete(void)
{
    runtime_native_frame_t *frame = context_native_current_frame();
    typedef void (NTAPI *capture_t)(CONTEXT *);
    CONTEXT context;
    zero_bytes(&context, sizeof(context));
    ((capture_t)(uintptr_t)native_config.capture_context)(&context);
    runtime_cpu_state_t *cpu = (runtime_cpu_state_t *)(uintptr_t)frame->cpu_output;
    native_cpu_capture(cpu, &context);
    cpu->pc = (uintptr_t)context_native_close_complete;
    fields32_read((native_fields32_t *)(uintptr_t)frame->sample_env32);
    fields64_read((native_fields64_t *)(uintptr_t)frame->sample_env64);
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

/* The basic HOST context and exception record belong to this actual C64 frame. */
bool context_native_execute_c(runtime_native_frame_t *frame)
{
    CONTEXT host;
    zero_bytes(&host, sizeof(host));
    EXCEPTION_RECORD record;
    zero_bytes(&record, sizeof(record));
    CONTEXT probe_context;
    CONTEXT *guest = NULL;
    if (frame->probe != 0) {
        zero_bytes(&probe_context, sizeof(probe_context));
        guest = &probe_context;
        native_probe_context((const native_probe_t *)(uintptr_t)frame->probe, guest);
    } else {
        frame->install_status = context_native_context_init((void *)(uintptr_t)frame->guest_storage, &guest);
        if (frame->install_status != 0)
            return false;
        context_native_state_export((const runtime_cpu_state_t *)(uintptr_t)frame->cpu_output, guest);
        guest->ContextFlags = native_config.context_flags;
    }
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
    const native_fields32_t *sample32 = (const native_fields32_t *)(uintptr_t)frame->sample_env32;
    native_fields64_t original, installed;
    copy_bytes(&original, sample64, sizeof(original));
    copy_bytes(&installed, sample64, sizeof(installed));
    bool covered = guest->Rsp < installed.stack_limit || guest->Rsp >= installed.stack_base;
    if (covered) {
        if (guest->Rsp >= sample32->deallocation && guest->Rsp < sample32->stack_base) {
            installed.stack_base = sample32->stack_base;
            installed.stack_limit = sample32->stack_limit;
            installed.deallocation = sample32->deallocation;
        } else {
            typedef NTSTATUS (NTAPI *query_t)(HANDLE, void *, ULONG, void *, SIZE_T, SIZE_T *);
            MEMORY_BASIC_INFORMATION info = {0};
            SIZE_T returned = 0;
            NTSTATUS queried = ((query_t)(uintptr_t)native_config.query_memory)((HANDLE)-1,
                (void *)(uintptr_t)guest->Rsp, 0, &info, sizeof(info), &returned);
            if (queried != 0) {
                frame->install_status = (uint32_t)queried;
                return false;
            }
            installed.stack_base = (uintptr_t)info.BaseAddress + info.RegionSize;
            installed.stack_limit = (uintptr_t)info.BaseAddress;
            installed.deallocation = (uintptr_t)info.BaseAddress;
            if (info.State != MEM_FREE) {
                installed.deallocation = (uintptr_t)info.AllocationBase;
                uintptr_t next = installed.deallocation;
                do {
                    queried = ((query_t)(uintptr_t)native_config.query_memory)((HANDLE)-1,
                        (void *)next, 0, &info, sizeof(info), &returned);
                    if (queried != 0) {
                        frame->install_status = (uint32_t)queried;
                        return false;
                    }
                    next = (uintptr_t)info.BaseAddress + info.RegionSize;
                } while (next <= guest->Rsp);
                installed.stack_limit = (uintptr_t)info.BaseAddress;
            }
        }
    }
    frame->host_context = (uintptr_t)&host;
    fields64_read(&frame->host_env64);
    if (context_native_capture_host(&host, native_config.capture_context)) {
        if (covered && sample64->stack_base == installed.stack_base &&
            sample64->stack_limit == installed.stack_limit && sample64->deallocation == installed.deallocation) {
            sample64->stack_base = original.stack_base;
            sample64->stack_limit = original.stack_limit;
            sample64->deallocation = original.deallocation;
        }
        return true;
    }
    fields32_write(sample32);
    fields64_write(&installed);
    NTSTATUS status = 0;
    if (frame->exception != 0) {
        typedef NTSTATUS (NTAPI *raise_t)(EXCEPTION_RECORD *, CONTEXT *, BOOLEAN);
        const runtime_memory_exception_t *fact = (const runtime_memory_exception_t *)(uintptr_t)frame->exception;
        status = ((raise_t)(uintptr_t)native_config.raise_exception)(&record, guest, !fact->second_chance);
    } else {
        typedef NTSTATUS (NTAPI *continue_t)(CONTEXT *, BOOLEAN);
        status = ((continue_t)(uintptr_t)native_config.continue_context)(guest, FALSE);
    }
    frame->install_status = (uint32_t)status;
    fields32_write((const native_fields32_t *)(uintptr_t)frame->host_env32);
    fields64_write(&frame->host_env64);
    return false;
}


uint64_t context_native_call32_entry(uint32_t function, const void *arguments,
    uint32_t stack_bytes, runtime_native_frame_t *frame, uint32_t compatibility_cs);

uint64_t context_native_call32(uint32_t function, const void *arguments, uint32_t stack_bytes)
{
    runtime_native_frame_t *frame = context_native_current_frame();
    native_fields32_t guest32 = {0};
    native_fields64_t guest64 = {0};
    fields32_read(&guest32);
    fields64_read(&guest64);
    fields32_write((const native_fields32_t *)(uintptr_t)frame->host_env32);
    fields64_write(&frame->host_env64);
    uint64_t result = context_native_call32_entry(function, arguments, stack_bytes,
        frame, native_config.compatibility_cs);
    fields32_read((native_fields32_t *)(uintptr_t)frame->host_env32);
    fields64_read(&frame->host_env64);
    fields32_write(&guest32);
    fields64_write(&guest64);
    return result;
}

static SRWLOCK native_veh_lock = SRWLOCK_INIT;
static void *native_veh_handle;

bool context_native_veh_register(void)
{
    typedef void *(NTAPI *add_t)(ULONG, PVECTORED_EXCEPTION_HANDLER);
    native_veh_handle = ((add_t)(uintptr_t)native_config.add_veh)(1, context_native_veh);
    return native_veh_handle != NULL;
}

bool context_native_veh_rehead(void)
{
    common_native_errors_t saved = {0};
    common_native_errors_save(&saved);
    typedef void (NTAPI *lock_t)(SRWLOCK *);
    typedef void *(NTAPI *add_t)(ULONG, PVECTORED_EXCEPTION_HANDLER);
    typedef ULONG (NTAPI *remove_t)(void *);
    ((lock_t)(uintptr_t)native_config.acquire_srw)(&native_veh_lock);
    void *fresh = ((add_t)(uintptr_t)native_config.add_veh)(1, context_native_veh);
    bool ok = fresh != NULL;
    if (ok) {
        ok = ((remove_t)(uintptr_t)native_config.remove_veh)(native_veh_handle) != 0;
        native_veh_handle = fresh;
    }
    ((lock_t)(uintptr_t)native_config.release_srw)(&native_veh_lock);
    common_native_errors_restore(&saved);
    return ok;
}

typedef struct native_initial_teb { void *old_base, *old_limit, *base, *limit, *allocation; } native_initial_teb_t;
static void native_create_stack(native_initial_teb_t *stack, ULONG zero_bits)
{
    typedef NTSTATUS (NTAPI *create_t)(SIZE_T, SIZE_T, ULONG, SIZE_T, SIZE_T, native_initial_teb_t *);
    NTSTATUS status = ((create_t)(uintptr_t)native_config.create_user_stack)(
        0x10000, 0x100000, zero_bits, 0x1000, 0x10000, stack);
    if (status != 0)
        common_failure_fatal64(&(common_failure_t){.operation = "RtlCreateUserStack", .status = (uint32_t)status});
}
static __declspec(noreturn) void context_native_first_host64(native_first_input_t *first)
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
    context.Esp = first->stack_base - 16;
    context.Ecx = (DWORD)(uintptr_t)first;
    context.EFlags = 0x202;
    XMM_SAVE_AREA32 *fx = (XMM_SAVE_AREA32 *)(void *)context.ExtendedRegisters;
    fx->ControlWord = 0x037f;
    fx->MxCsr = 0x1f80;
    typedef NTSTATUS (NTAPI *set_t)(HANDLE, WOW64_CONTEXT *);
    NTSTATUS status = ((set_t)(uintptr_t)native_config.set_wow64_context)((HANDLE)-2, &context);
    if (status != 0)
        common_failure_fatal64(&(common_failure_t){.operation = "RtlWow64SetThreadContext", .status = (uint32_t)status});
    for (;;) {
        __try {
            native_simulate();
        } __except ((native_pass_exception(GetExceptionInformation()), EXCEPTION_EXECUTE_HANDLER)) {
            /* The system prepared x86 dispatch and unwound the real native
             * call frame, as in the Windows/Wine CPU wrapper. */
        }
    }
}

__declspec(noreturn) void context_native_first_landing_c(native_first_input_t *first)
{
    native_initial_teb_t host32 = {0}, host64 = {0};
    native_create_stack(&host32, 1);
    native_create_stack(&host64, 0);
    first->old_stack_base = 0;
    first->old_stack_limit = 0;
    first->stack_base = (uint32_t)(uintptr_t)host32.base;
    first->stack_limit = (uint32_t)(uintptr_t)host32.limit;
    first->allocation = (uint32_t)(uintptr_t)host32.allocation;
    first->host_native_allocation = (uintptr_t)host64.allocation;
    fields64_read(&first->host64);
    first->host64.stack_base = (uintptr_t)host64.base;
    first->host64.stack_limit = (uintptr_t)host64.limit;
    first->host64.deallocation = (uintptr_t)host64.allocation;
    first->host64.guaranteed_stack_bytes = 0;
    native_fields32_t host_fields32 = {0};
    fields32_read(&host_fields32);
    host_fields32.exception_list = UINT32_MAX;
    host_fields32.stack_base = first->stack_base;
    host_fields32.stack_limit = first->stack_limit;
    host_fields32.deallocation = first->allocation;
    host_fields32.guaranteed_stack_bytes = 0;
    CONTEXT entry;
    zero_bytes(&entry, sizeof(entry));
    typedef void (NTAPI *capture_t)(CONTEXT *);
    ((capture_t)(uintptr_t)native_config.capture_context)(&entry);
    entry.ContextFlags = CONTEXT_CONTROL | CONTEXT_INTEGER | CONTEXT_SEGMENTS | CONTEXT_FLOATING_POINT;
    entry.Rip = (uintptr_t)context_native_first_host64;
    entry.Rsp = (uintptr_t)host64.base - 8;
    entry.Rcx = (uintptr_t)first;
    native_fields32_t source32 = {0};
    native_fields64_t source64 = {0};
    fields32_read(&source32);
    fields64_read(&source64);
    fields32_write(&host_fields32);
    fields64_write(&first->host64);
    typedef NTSTATUS (NTAPI *continue_t)(CONTEXT *, BOOLEAN);
    NTSTATUS status = ((continue_t)(uintptr_t)native_config.continue_context)(&entry, FALSE);
    fields32_write(&source32);
    fields64_write(&source64);
    common_failure_fatal64(&(common_failure_t){.operation = "context_install", .status = (uint32_t)status});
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
        status = context_native_trap_raise(native_config.raise_exception, &record, &context, native_config.capture_context);
    } __except (native_measure_filter(GetExceptionInformation())) {
        __builtin_unreachable();
    }
    if (status != 0)
        common_failure_fatal64(&(common_failure_t){.operation = "NtRaiseException", .status = (uint32_t)status});
    return native_breakpoint_delta;
}
