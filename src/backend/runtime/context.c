/* HOST/GUEST field conversion and real Windows context installation. See docs/runtime.md. */
#include "runtime_int.h"
#include "backend/memory/region.h"
#include "backend/memory/memory.h"
#include "backend/handlers/h_time.h"
#include "syscall.h"
#include <string.h>
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Weverything"
#include "uc_priv.h"
#include "unicorn/x86.h"
#pragma clang diagnostic pop
#if defined(_WIN64)
#define CONTEXT_AMD64_COPY memcpy
#include "context_amd64_int.h"
#undef CONTEXT_AMD64_COPY
#endif

static void state_from_context(runtime_cpu_state_t *state, const CONTEXT *context);
void context_state_export(const runtime_cpu_state_t *state, CONTEXT *context);

#if defined(_WIN64)
extern const uint8_t context_close_frame[];
__declspec(noreturn) void context_close_complete(void);
static __declspec(noreturn) void context_close_unwind(void *target, void *continuation)
{
    CONTEXT context = {0};
    RtlUnwindEx(target, continuation, NULL, NULL, &context, NULL);
    __builtin_unreachable();
}

gaddr_t context_close_target(const runtime_cpu_state_t *cpu, bool call)
{
    CONTEXT *caller = common_context_init(__builtin_alloca(g_context_size));
    context_state_export(cpu, caller);
    if (call) {
        common_copy_from_guest_required(&caller->Rip, cpu->gpr[4], sizeof(caller->Rip));
        caller->Rsp += sizeof(uint64_t);
    }
    DWORD64 base = 0, target = caller->Rsp;
    PRUNTIME_FUNCTION function = RtlLookupFunctionEntry(caller->Rip, &base, NULL);
    if (function != NULL) {
        PVOID data = NULL;
        RtlVirtualUnwind(UNW_FLAG_NHANDLER, base, caller->Rip, function, caller, &data, &target, NULL);
    }
    return target;
}

void context_close_prepare(runtime_cpu_state_t *cpu, gaddr_t target)
{
    uint64_t sp = (cpu->gpr[4] - 0x48) & ~UINT64_C(0xf);
    uint64_t machine[10] = {(uintptr_t)context_close_frame + 1, 0, 0, 0, 0,
        cpu->pc, cpu->segment[1].selector, cpu->eflags, cpu->gpr[4], cpu->segment[2].selector};
    common_copy_to_guest_required(sp - 8, machine, sizeof(machine));
    cpu->pc = (uintptr_t)context_close_unwind;
    cpu->gpr[4] = sp - 8;
    cpu->gpr[1] = target;
    cpu->gpr[2] = (uintptr_t)context_close_complete;
    cpu->eflags &= ~0x100u;
}

gaddr_t context_close_boundary(bool code64)
{
    (void)code64;
    return (uintptr_t)context_close_complete;
}
#endif

static PVOID runtime_veh_handle;
static SRWLOCK runtime_veh_lock = SRWLOCK_INIT;

#if !defined(_WIN64)
void context_native_syscall_return(void);
#endif

gaddr_t context_syscall_return(bool code64)
{
#if defined(_WIN64)
    (void)code64;
    return (gaddr_t)(uintptr_t)syscall_gate_return;
#else
    return code64 ? (gaddr_t)(uintptr_t)context_native_syscall_return
                  : (gaddr_t)(uintptr_t)syscall_gate_return;
#endif
}

#if !defined(_WIN64)
typedef struct native_identity {
    uint64_t teb;
    uint16_t cs, ss;
} native_identity_t;
void context_native_identity(native_identity_t *identity);
typedef struct native_hidden_output {
    uint32_t gpr, xmm, ymmh, avx;
    uint16_t cs64, cs32;
} native_hidden_output_t;
void context_native_hidden(const native_hidden_output_t *output);
#endif

static runtime_cpu_segment_t platform_segment(uint16_t selector, uint64_t base)
{
    uint32_t attributes = 0, limit = 0;
    if ((selector & ~3u) != 0) {
        __asm__ volatile("lar %w2,%0\n\tlsl %w2,%1"
            : "=r"(attributes), "=r"(limit) : "r"(selector) : "cc");
    }
    return (runtime_cpu_segment_t){.selector = selector, .base = base,
        .limit = limit, .flags = attributes};
}

void runtime_x86_platform(runtime_x86_platform_t *out)
{
    uint16_t es = 0, cs = 0, ss = 0, ds = 0, fs = 0, gs = 0;
    __asm__ volatile("mov %%es,%0\n\tmov %%cs,%1\n\tmov %%ss,%2\n\tmov %%ds,%3\n\tmov %%fs,%4\n\tmov %%gs,%5"
        : "=m"(es), "=m"(cs), "=m"(ss), "=m"(ds), "=m"(fs), "=m"(gs));
    *out = (runtime_x86_platform_t){0};
#if defined(_WIN64)
    out->teb64 = (uint64_t)(uintptr_t)NtCurrentTeb();
    out->code64 = platform_segment(cs, 0);
#else
    native_identity_t native = {0};
    context_native_identity(&native);
    out->teb32 = (uint64_t)(uintptr_t)NtCurrentTeb();
    out->teb64 = native.teb;
    out->code64 = platform_segment(native.cs, 0);
#endif
    out->segment[0] = platform_segment(es, 0);
    out->segment[1] = platform_segment(cs, 0);
    out->segment[2] = platform_segment(ss, 0);
    out->segment[3] = platform_segment(ds, 0);
    out->segment[4] = platform_segment(fs, out->teb32);
    out->segment[5] = platform_segment(gs, out->teb64);
}

#if defined(_WIN64)
enum {
    TEB_STACK_BASE = 0x8, TEB_STACK_LIMIT = 0x10, TEB_LAST_ERROR = 0x68,
    TEB_LAST_STATUS = 0x1250, TEB_DEALLOCATION = 0x1478, TEB_GUARANTEED = 0x1748,
};
#else
enum {
    TEB_EXCEPTION_LIST = 0x0, TEB_STACK_BASE = 0x4, TEB_STACK_LIMIT = 0x8, TEB_LAST_ERROR = 0x34,
    TEB_LAST_STATUS = 0xBF4, TEB_DEALLOCATION = 0xE0C, TEB_GUARANTEED = 0xF78,
};
#endif
#define TEB_FIELD(type, offset) (*(type volatile *)((BYTE *)NtCurrentTeb() + (offset)))

void context_fields_read(runtime_fields_t *fields)
{
#if !defined(_WIN64)
    fields->exception_list = TEB_FIELD(uintptr_t, TEB_EXCEPTION_LIST);
#endif
    fields->stack_base = TEB_FIELD(uintptr_t, TEB_STACK_BASE);
    fields->stack_limit = TEB_FIELD(uintptr_t, TEB_STACK_LIMIT);
    fields->deallocation = TEB_FIELD(uintptr_t, TEB_DEALLOCATION);
    fields->guaranteed_stack_bytes = TEB_FIELD(ULONG, TEB_GUARANTEED);
    fields->last_error = TEB_FIELD(DWORD, TEB_LAST_ERROR);
    fields->last_status = TEB_FIELD(NTSTATUS, TEB_LAST_STATUS);
}

void context_fields_write(const runtime_fields_t *fields)
{
#if !defined(_WIN64)
    TEB_FIELD(uintptr_t, TEB_EXCEPTION_LIST) = fields->exception_list;
#endif
    TEB_FIELD(uintptr_t, TEB_STACK_BASE) = fields->stack_base;
    TEB_FIELD(uintptr_t, TEB_STACK_LIMIT) = fields->stack_limit;
    TEB_FIELD(uintptr_t, TEB_DEALLOCATION) = fields->deallocation;
    TEB_FIELD(ULONG, TEB_GUARANTEED) = fields->guaranteed_stack_bytes;
    TEB_FIELD(DWORD, TEB_LAST_ERROR) = fields->last_error;
    TEB_FIELD(NTSTATUS, TEB_LAST_STATUS) = fields->last_status;
}

runtime_thread_t *runtime_current_thread(void)
{
    DWORD saved = GetLastError();
    runtime_thread_t *thread = TlsGetValue(runtime_thread_tls);
    SetLastError(saved);
    return thread;
}

static __declspec(noreturn) void restore_host(runtime_thread_t *thread)
{
    runtime_frame_t *frame = thread->resume;
    runtime_fields_t source = {0};
    context_fields_read(&source);
#if defined(_WIN64)
    frame->host_context->Rax = TRUE;
#else
    frame->host_context->Eax = TRUE;
#endif
    context_fields_write(&frame->host_env);
    NTSTATUS status = g_nt.continue_context(frame->host_context, FALSE);
    context_fields_write(&source);
    common_failure_fatal(&(common_failure_t){.operation = "context_install", .status = (uint32_t)status});
}

static void stack_query(uintptr_t address, MEMORY_BASIC_INFORMATION *info)
{
    ZeroMemory(info, sizeof(*info));
    NTSTATUS status = common_query_memory((const void *)address, info);
    if (status != 0)
        common_failure_fatal(&(common_failure_t){.operation = "NtQueryVirtualMemory", .status = (uint32_t)status});
}

static void stack_cover(runtime_fields_t *view, uintptr_t sp)
{
    if (sp >= view->deallocation && sp < view->stack_base) {
        view->stack_limit = view->deallocation;
        return;
    }
    MEMORY_BASIC_INFORMATION info = {0};
    stack_query(sp, &info);
    uintptr_t end = (uintptr_t)info.BaseAddress + info.RegionSize;
    uintptr_t start = (uintptr_t)info.BaseAddress;
    uintptr_t deallocation = start;
    if (info.State != MEM_FREE) {
        deallocation = (uintptr_t)info.AllocationBase;
        uintptr_t next = deallocation;
        for (;;) {
            stack_query(next, &info);
            next = (uintptr_t)info.BaseAddress + info.RegionSize;
            if (next > sp)
                break;
        }
        start = (uintptr_t)info.BaseAddress;
    }
    view->stack_base = end;
    view->stack_limit = start;
    view->deallocation = deallocation;
}

void context_enter_guest(runtime_frame_t *frame, const CONTEXT *guest, const EXCEPTION_RECORD *record, bool second_chance)
{
    runtime_fields_t *sample = &frame->uc->win->sample;
    runtime_fields_t installed = *sample;
    uintptr_t stack_base = sample->stack_base;
    uintptr_t stack_limit = sample->stack_limit;
    uintptr_t deallocation = sample->deallocation;
#if defined(_WIN64)
    uintptr_t sp = (uintptr_t)guest->Rsp;
#else
    uintptr_t sp = (uintptr_t)guest->Esp;
#endif
    bool cover = sp < stack_limit || sp >= stack_base;
    if (cover)
        stack_cover(&installed, sp);
    if (!context_capture_host(frame->host_context)) {
        context_fields_read(&frame->host_env);
        context_fields_write(&installed);
        NTSTATUS status = record != NULL
            ? g_nt.raise_exception((EXCEPTION_RECORD *)record, (CONTEXT *)guest, !second_chance)
            : g_nt.continue_context((CONTEXT *)guest, FALSE);
        context_fields_write(&frame->host_env);
        common_failure_fatal(&(common_failure_t){.operation = "context_install", .status = (uint32_t)status});
    }
    /* GUEST exit has already replaced the sole view with the actual TEB fields. */
    if (cover && sample->stack_base == installed.stack_base &&
        sample->stack_limit == installed.stack_limit && sample->deallocation == installed.deallocation) {
        sample->stack_base = stack_base;
        sample->stack_limit = stack_limit;
        sample->deallocation = deallocation;
    }
}

static LONG handoff(CONTEXT *context)
{
    runtime_nx_input_t *input = runtime_input();
    state_from_context(&input->cpu, context);
    runtime_thread_t *thread = runtime_current_thread();
    runtime_fields_t *sample = thread != NULL && thread->resume != NULL
        ? &thread->resume->uc->win->sample : &input->sample;
    context_fields_read(sample);
#if defined(_WIN64)
    context->Rip = (DWORD64)context_landing;
    context->Rcx = (DWORD64)input;
#else
    context->Eip = (DWORD)context_landing;
    context->Ecx = (DWORD)input;
#endif
    context->EFlags &= ~0x100u;
    context->ContextFlags &= ~0x10u;
    return EXCEPTION_CONTINUE_EXECUTION;
}

static LONG CALLBACK runtime_veh(EXCEPTION_POINTERS *info)
{
    EXCEPTION_RECORD *record = info->ExceptionRecord;
    CONTEXT *context = info->ContextRecord;
#if defined(_WIN64)
    gaddr_t pc = (gaddr_t)context->Rip;
#else
    gaddr_t pc = (gaddr_t)context->Eip;
#endif
    runtime_thread_t *thread = runtime_current_thread();
    if (thread != NULL && thread->probe != NULL && record->ExceptionAddress == (PVOID)thread->probe->instruction) {
        runtime_memory_exception_t *out = &thread->probe->exception;
        out->code = record->ExceptionCode;
        out->flags = record->ExceptionFlags;
        out->address = (gaddr_t)(uintptr_t)record->ExceptionAddress;
        out->nparams = record->NumberParameters;
        for (DWORD i = 0; i < record->NumberParameters; i++)
            out->information[i] = record->ExceptionInformation[i];
#if defined(_WIN64)
        context->Rip = (DWORD64)context_probe_return;
#else
        context->Eip = (DWORD)context_probe_return;
#endif
        return EXCEPTION_CONTINUE_EXECUTION;
    }
    if (record->ExceptionCode != STATUS_ACCESS_VIOLATION || record->NumberParameters < 2 ||
        record->ExceptionInformation[0] != 8 || (gaddr_t)record->ExceptionInformation[1] != pc)
        return EXCEPTION_CONTINUE_SEARCH;
    region_info_t region = {0};
    if (!region_lookup(pc, &region) || !region.current_x)
        return EXCEPTION_CONTINUE_SEARCH;
    MEMORY_BASIC_INFORMATION memory = {0};
    if (common_query_memory((const void *)pc, &memory) != 0 || memory.State != MEM_COMMIT ||
        (memory.Protect & PAGE_GUARD) || memory_has_x(memory.Protect))
        return EXCEPTION_CONTINUE_SEARCH;
    return handoff(context);
}

void runtime_thread_init(void)
{
    runtime_thread_tls = TlsAlloc();
    if (runtime_thread_tls == TLS_OUT_OF_INDEXES)
        common_failure_fatal(&(common_failure_t){.operation = "TlsAlloc", .status = GetLastError()});
    runtime_veh_handle = AddVectoredExceptionHandler(1, runtime_veh);
    if (runtime_veh_handle == NULL)
        common_failure_fatal(&(common_failure_t){.operation = "AddVectoredExceptionHandler", .status = 0});
    context_native_init();
}

void runtime_veh_rehead(void)
{
    common_errors_t saved = common_errors_save();
    AcquireSRWLockExclusive(&runtime_veh_lock);
    PVOID fresh = AddVectoredExceptionHandler(1, runtime_veh);
    if (fresh == NULL)
        common_failure_fatal(&(common_failure_t){.operation = "AddVectoredExceptionHandler", .status = 0});
    ULONG removed = RemoveVectoredExceptionHandler(runtime_veh_handle);
    if (removed == 0)
        common_failure_fatal(&(common_failure_t){.operation = "RemoveVectoredExceptionHandler", .status = removed});
    runtime_veh_handle = fresh;
    ReleaseSRWLockExclusive(&runtime_veh_lock);
    common_errors_restore(saved);
}


void context_capture_finish(CONTEXT *context, const BYTE *state)
{
    common_errors_t saved = common_errors_save();
#if defined(_WIN64)
    memcpy(&context->FltSave, state, 512);
    memcpy(&context->MxCsr, state + 24, sizeof(context->MxCsr));
#else
    memcpy(context->ExtendedRegisters, state, 512);
#endif
    context->ContextFlags = g_context_flags;
    if (g_context_xstate != 0) {
        DWORD length = 0;
        BYTE *avx = LocateXStateFeature(context, XSTATE_AVX, &length);
        if ((g_context_xstate & XSTATE_MASK_AVX) != 0) {
            if ((*(const DWORD64 *)(state + 512) & XSTATE_MASK_AVX) != 0) {
#if defined(_WIN64)
                memcpy(avx, state + 576, length);
#else
                memcpy(avx, state + 576, 128);
                ZeroMemory(avx + 128, length - 128);
#endif
            } else {
                ZeroMemory(avx, length);
            }
        }
        if (!SetXStateFeaturesMask(context, g_context_xstate))
            common_failure_fatal(&(common_failure_t){.operation = "SetXStateFeaturesMask", .status = GetLastError()});
    }
    common_errors_restore(saved);
}

__declspec(noreturn) void context_public_return(CONTEXT *context)
{
    runtime_thread_t *thread = runtime_current_thread();
#if !defined(_WIN64)
    native_identity_t native = {0};
    context_native_identity(&native);
    runtime_cpu_state_t *cpu = &thread->nx_input->cpu;
    native_hidden_output_t output = {
        .gpr = (uint32_t)(uintptr_t)(cpu->gpr + 8),
        .xmm = (uint32_t)(uintptr_t)(cpu->fx + 288),
        .ymmh = (uint32_t)(uintptr_t)(cpu->ymmh + 128),
        .avx = (uint32_t)g_context_xstate, .cs64 = native.cs,
    };
    __asm__ volatile("mov %%cs,%0" : "=m"(output.cs32));
    context_native_hidden(&output);
#endif
    state_from_context(&thread->nx_input->cpu, context);
    context_fields_read(&thread->resume->uc->win->sample);
    restore_host(thread);
}

__declspec(noreturn) void context_probe_complete(void)
{
    runtime_thread_t *thread = runtime_current_thread();
    context_fields_read(&thread->resume->uc->win->sample);
    restore_host(thread);
}

typedef struct first_input {
    runtime_nx_input_t *nx;
    INITIAL_TEB stack;
    gaddr_t host_native_allocation;
    native_fields64_t host64;
} first_input_t;

__declspec(noreturn) void context_landing_c(runtime_nx_input_t *input)
{
#if !defined(_WIN64)
    if (input->native_frame != 0)
        context_native_resume32(input);
#endif
    runtime_thread_t *thread = runtime_current_thread();
    if (thread == NULL || thread->resume == NULL) {
        first_input_t first = {.nx = input};
        NTSTATUS status = RtlCreateUserStack(0, 0, 0, g_page_size, 0x10000, &first.stack);
        if (status != 0)
            common_failure_fatal(&(common_failure_t){.operation = "RtlCreateUserStack", .status = (uint32_t)status});
        CONTEXT entry = {0};
        RtlCaptureContext(&entry);
#if defined(_WIN64)
        entry.Rip = (DWORD64)context_first_entry;
        entry.Rsp = (DWORD64)first.stack.StackBase - 16;
        entry.Rcx = (DWORD64)&first;
#else
        entry.Eip = (DWORD)context_first_entry;
        entry.Esp = (DWORD)first.stack.StackBase - 16;
        entry.Ecx = (DWORD)&first;
#endif
        runtime_fields_t host = input->sample;
        host.stack_base = (uintptr_t)first.stack.StackBase;
        host.stack_limit = (uintptr_t)first.stack.StackLimit;
        host.deallocation = (uintptr_t)first.stack.StackAllocationBase;
        host.guaranteed_stack_bytes = 0;
#if !defined(_WIN64)
        host.exception_list = (uintptr_t)-1;
#endif
        context_fields_write(&host);
        status = g_nt.continue_context(&entry, FALSE);
        context_fields_write(&input->sample);
        common_failure_fatal(&(common_failure_t){.operation = "context_install", .status = (uint32_t)status});
    }
    restore_host(thread);
}

static uc_engine *create_root_uc(void)
{
    uc_engine *uc = NULL;
#if defined(_WIN64)
    uc_err error = uc_open(UC_ARCH_X86, UC_MODE_64, &uc);
#else
    uc_err error = uc_open(UC_ARCH_X86, UC_MODE_32, &uc);
#endif
    if (error != UC_ERR_OK)
        common_failure_fatal(&(common_failure_t){.operation = "uc_open", .status = (uint32_t)error});
    uint64_t zero = 0;
    uc_reg_write(uc, UC_X86_REG_EAX, &zero);
    uc->win = common_alloc(sizeof(runtime_instance_t));
    uc->win->calls = call_state_create();
    uc_win_x86_attach(uc, (uint64_t)(uintptr_t)NtCurrentTeb());
    return uc;
}

__declspec(noreturn) void context_first_landing(void *argument)
{
    first_input_t first = *(first_input_t *)argument;
    common_errors_restore((common_errors_t){.last_error = first.nx->sample.last_error,
        .last_status = first.nx->sample.last_status});
    runtime_thread_t *thread = runtime_thread_register();
    uc_engine *uc = create_root_uc();
    CONTEXT host_context = {0};
    runtime_frame_t frame = {.thread = thread, .uc = uc,
        .host_context = &host_context,
        .calls = call_scope_begin(uc->win->calls, false)};
    AcquireSRWLockExclusive(&threads_lock);
    thread->root = &frame;
    thread->resume = &frame;
    thread->host_stack = first.stack;
    thread->host_native_allocation = first.host_native_allocation;
    ReleaseSRWLockExclusive(&threads_lock);
    runtime_cpu_enter(&frame);
    uc_win_x86_state_set(uc, &first.nx->cpu);
    uint64_t pc = first.nx->cpu.pc;
    uc->win->sample = first.nx->sample;
#if !defined(_WIN64)
    uc->win->sample64 = first.nx->sample64;
    first.nx->sample64_target = (uintptr_t)&uc->win->sample64;
#endif
    uc_err error = uc_emu_start(uc, pc, UINT64_MAX, 0, 0);
    call_scope_discard(&frame.calls);
    if (error != UC_ERR_OK)
        common_failure_fatal(&(common_failure_t){.operation = "uc_emu_start", .status = (uint32_t)error, .reason = "thread_root"});
    /* A root normally remains inside Windows calls until its real thread exits. */
    runtime_cpu_state_t guest = {0};
    uc_win_x86_state_get(uc, &guest);
    context_enter_guest_cpu(&frame, &guest, NULL);
    __builtin_unreachable();
}


#if defined(_WIN64)
EXCEPTION_DISPOSITION NTAPI context_term_handler(EXCEPTION_RECORD *record, void *frame,
    CONTEXT *context, void *dispatcher)
{
    (void)context;
    if (record->ExceptionFlags & (EXCEPTION_UNWINDING | EXCEPTION_EXIT_UNWIND))
        return ExceptionContinueSearch;
    DISPATCHER_CONTEXT *dispatch = dispatcher;
    RtlUnwindEx(frame, (PVOID)context_exception_boundary, record, NULL,
        dispatch->ContextRecord, dispatch->HistoryTable);
    common_failure_fatal(&(common_failure_t){.operation = "RtlUnwindEx", .status = 0});
}
#endif

/* CPU conversion and real-address probes. */
void context_state_export(const runtime_cpu_state_t *state, CONTEXT *c)
{
    common_errors_t saved = common_errors_save();
#if defined(_WIN64)
    c->ContextFlags = g_context_flags;
    context_amd64_export_base(state, c);
#else
    c->SegEs = state->segment[0].selector;
    c->SegCs = state->segment[1].selector;
    c->SegSs = state->segment[2].selector;
    c->SegDs = state->segment[3].selector;
    c->SegFs = state->segment[4].selector;
    c->SegGs = state->segment[5].selector;
    /* x86 浮点以 FXSAVE 布局为权威，只带 CONTEXT_EXTENDED_REGISTERS 组（docs/common.md#context-访问）。 */
    c->ContextFlags = g_context_flags;
    c->Eip = (DWORD)state->pc;
    c->EFlags = state->eflags;
    c->Eax = (DWORD)state->gpr[0];
    c->Ecx = (DWORD)state->gpr[1];
    c->Edx = (DWORD)state->gpr[2];
    c->Ebx = (DWORD)state->gpr[3];
    c->Esp = (DWORD)state->gpr[4];
    c->Ebp = (DWORD)state->gpr[5];
    c->Esi = (DWORD)state->gpr[6];
    c->Edi = (DWORD)state->gpr[7];
    memcpy(c->ExtendedRegisters, state->fx, sizeof(state->fx));
#endif
    if ((g_context_xstate & XSTATE_MASK_AVX) != 0) {
        DWORD length = 0;
        BYTE *avx = LocateXStateFeature(c, XSTATE_AVX, &length);
        memcpy(avx, state->ymmh, length);
        if (!SetXStateFeaturesMask(c, g_context_xstate))
            common_failure_fatal(&(common_failure_t){.operation = "SetXStateFeaturesMask", .status = GetLastError()});
    }
    common_errors_restore(saved);
}

static void state_from_context(runtime_cpu_state_t *state, const CONTEXT *c)
{
    common_errors_t saved = common_errors_save();
    runtime_cpu_state_t s = {0};
    memcpy(s.segment, state->segment, sizeof(s.segment));
    runtime_x86_platform_t platform = {0};
    runtime_x86_platform(&platform);
    if ((c->ContextFlags & CONTEXT_CONTROL) == CONTEXT_CONTROL) {
        s.segment[1] = platform_segment(c->SegCs, 0);
        s.segment[2] = platform_segment(c->SegSs, 0);
    }
    if ((c->ContextFlags & CONTEXT_SEGMENTS) == CONTEXT_SEGMENTS) {
        s.segment[0] = platform_segment(c->SegEs, 0);
        s.segment[3] = platform_segment(c->SegDs, 0);
        s.segment[4] = platform_segment(c->SegFs, platform.teb32);
        s.segment[5] = platform_segment(c->SegGs, platform.teb64);
    }
#if !defined(_WIN64)
    memcpy(s.gpr + 8, state->gpr + 8, 8 * sizeof(s.gpr[0]));
    memcpy(s.fx + 288, state->fx + 288, 128);
    memcpy(s.ymmh + 128, state->ymmh + 128, 128);
#endif
    const uint16_t control = 0x037f;
    const uint32_t mxcsr = 0x1f80;
    memcpy(s.fx, &control, sizeof(control));
    memcpy(s.fx + 24, &mxcsr, sizeof(mxcsr));
#if defined(_WIN64)
    context_amd64_import_base(&s, c);
#else
    if ((c->ContextFlags & CONTEXT_INTEGER) == CONTEXT_INTEGER) {
        s.gpr[0] = c->Eax;
        s.gpr[1] = c->Ecx;
        s.gpr[2] = c->Edx;
        s.gpr[3] = c->Ebx;
        s.gpr[6] = c->Esi;
        s.gpr[7] = c->Edi;
    }
    if ((c->ContextFlags & CONTEXT_CONTROL) == CONTEXT_CONTROL) {
        s.pc = c->Eip;
        s.eflags = c->EFlags;
        s.gpr[4] = c->Esp;
        s.gpr[5] = c->Ebp;
    }
    if ((c->ContextFlags & CONTEXT_EXTENDED_REGISTERS) == CONTEXT_EXTENDED_REGISTERS)
        memcpy(s.fx, c->ExtendedRegisters, 288); /* XMM8-15 are not part of CONTEXT32. */
#endif
    if ((g_context_xstate & XSTATE_MASK_AVX) != 0 &&
        (c->ContextFlags & CONTEXT_XSTATE) == CONTEXT_XSTATE) {
        DWORD64 mask = 0;
        if (!GetXStateFeaturesMask((CONTEXT *)c, &mask))
            common_failure_fatal(&(common_failure_t){.operation = "GetXStateFeaturesMask", .status = GetLastError()});
        if ((mask & XSTATE_MASK_AVX) != 0) {
            DWORD length = 0;
            BYTE *avx = LocateXStateFeature((CONTEXT *)c, XSTATE_AVX, &length);
#if defined(_WIN64)
            memcpy(s.ymmh, avx, length);
#else
            memcpy(s.ymmh, avx, 128);
#endif
        }
    }
    *state = s;
    common_errors_restore(saved);
}


/* Only the helper's integer operands, execution ABI, SP and flags are installed.
 * The requested address is already linear; real platform selectors address it once. */
static void probe_context(CONTEXT *guest, const runtime_probe_cpu_t *cpu)
{
    guest->ContextFlags = CONTEXT_CONTROL | CONTEXT_INTEGER | CONTEXT_SEGMENTS;
    uint16_t es = 0, cs = 0, ss = 0, ds = 0, fs = 0, gs = 0;
    __asm__ volatile("mov %%es,%0\n\tmov %%cs,%1\n\tmov %%ss,%2\n\tmov %%ds,%3\n\tmov %%fs,%4\n\tmov %%gs,%5"
        : "=m"(es), "=m"(cs), "=m"(ss), "=m"(ds), "=m"(fs), "=m"(gs));
    guest->SegEs = es;
    guest->SegCs = cs;
    guest->SegSs = ss;
    guest->SegDs = ds;
    guest->SegFs = fs;
    guest->SegGs = gs;
    guest->EFlags = cpu->eflags & ~0x100u;
#if defined(_WIN64)
    guest->Rsp = cpu->sp;
#else
    guest->Esp = (DWORD)cpu->sp;
#endif
}

bool runtime_probe(gaddr_t address, bool write, runtime_memory_exception_t *out)
{
    runtime_thread_t *t = runtime_current_thread();
    runtime_frame_t *frame = t->active;
    runtime_probe_cpu_t cpu = {0};
    uc_win_x86_probe_cpu(frame->uc, &cpu);
#if !defined(_WIN64)
    if (cpu.code64)
        return context_native_permission_probe(&cpu, address, write, out);
#endif
    CONTEXT context = {0};
    CONTEXT *guest = &context;
    probe_context(guest, &cpu);
    runtime_probe_t probe = {0};
    probe.address = (uintptr_t)address;
    probe.write = write;
    probe.exception.code = STATUS_PENDING;
    probe.instruction = write ? context_probe_write_insn : context_probe_read_insn;
#if defined(_WIN64)
    guest->Rip = (DWORD64)context_probe_routine;
    guest->Rcx = (DWORD64)&probe;
#else
    guest->Eip = (DWORD)context_probe_routine;
    guest->Ecx = (DWORD)&probe;
#endif
    t->probe = &probe;
    context_enter_guest(frame, guest, NULL, false);
    t->probe = NULL;
    if (probe.exception.code == 0)
        return true;
    *out = probe.exception;
    return false;
}

static const uint8_t *atomic_instruction(unsigned size)
{
    switch (size) {
    case 1: return context_atomic_cas_1;
    case 2: return context_atomic_cas_2;
    case 4: return context_atomic_cas_4;
    case 8: return context_atomic_cas_8;
#if defined(_WIN64)
    case 16: return context_atomic_cas_16;
#endif
    }
    __builtin_unreachable(); /* 由emu给出本架构实际指令宽度。 */
}

bool runtime_atomic_cmpxchg_probe(uint64_t address, unsigned size,
    const runtime_atomic_value_t *compare, const runtime_atomic_value_t *value,
    runtime_atomic_value_t *observed, runtime_memory_fault_t *fault)
{
    runtime_thread_t *thread = runtime_current_thread();
    runtime_frame_t *frame = thread->active;
    runtime_probe_cpu_t cpu = {0};
    uc_win_x86_probe_cpu(frame->uc, &cpu);
#if !defined(_WIN64)
    if (cpu.code64)
        return context_native_atomic_probe(&cpu, address, size, compare, value, observed, fault);
#endif
    CONTEXT context = {0};
    CONTEXT *guest = &context;
    probe_context(guest, &cpu);
    runtime_probe_t probe = {0};
    probe.address = address;
    probe.write = true;
    probe.instruction = atomic_instruction(size);
#if defined(_WIN64)
    guest->Rip = (DWORD64)probe.instruction;
    guest->Rdi = address;
    guest->Rsi = (DWORD64)observed;
    guest->Rax = compare->lo;
    guest->Rdx = size == 16 ? compare->hi : 0;
    guest->Rbx = value->lo;
    guest->Rcx = size == 16 ? value->hi : 0;
#else
    guest->Eip = (DWORD)(uintptr_t)probe.instruction;
    guest->Edi = (DWORD)address;
    guest->Esi = (DWORD)(uintptr_t)observed;
    guest->Eax = (DWORD)compare->lo;
    guest->Edx = (DWORD)(compare->lo >> 32);
    guest->Ebx = (DWORD)value->lo;
    guest->Ecx = (DWORD)(value->lo >> 32);
#endif
    thread->probe = &probe;
    context_enter_guest(frame, guest, NULL, false);
    thread->probe = NULL;
    if (probe.exception.code != 0) {
        fault->exception = probe.exception;
        fault->error = UC_ERR_EXCEPTION;
        bool memory_fault = probe.exception.code == STATUS_ACCESS_VIOLATION ||
            probe.exception.code == STATUS_GUARD_PAGE_VIOLATION || probe.exception.code == STATUS_STACK_OVERFLOW;
        /* x86 #GP的真实记录为读地址全1，不是一次数据页写故障。 */
        bool general_protection = probe.exception.code == STATUS_ACCESS_VIOLATION && probe.exception.nparams == 2 &&
            probe.exception.information[0] == 0 && probe.exception.information[1] == ~(ULONG_PTR)0;
        if (memory_fault && !general_protection) {
            MEMORY_BASIC_INFORMATION info = {0};
            bool committed = common_query_memory((const void *)probe.exception.information[1], &info) == 0 &&
                info.State == MEM_COMMIT;
            fault->error = committed ? UC_ERR_WRITE_PROT : UC_ERR_WRITE_UNMAPPED;
        }
        return false;
    }
#if defined(_WIN64)
    if (size != 16)
        observed->hi = 0;
#else
    if (size != 8)
        observed->lo &= UINT32_MAX;
    observed->hi = 0;
#endif
    if (size < 8)
        observed->lo &= (UINT64_C(1) << (8 * size)) - 1;
    return true;
}

typedef struct teb_field {
    size_t offset, size;
    size_t sample_offset;
} teb_field_t;

static const teb_field_t teb_fields[] = {
#if !defined(_WIN64)
    {TEB_EXCEPTION_LIST, sizeof(uintptr_t), offsetof(runtime_fields_t, exception_list)},
#endif
    {TEB_STACK_BASE, sizeof(uintptr_t), offsetof(runtime_fields_t, stack_base)},
    {TEB_STACK_LIMIT, sizeof(uintptr_t), offsetof(runtime_fields_t, stack_limit)},
    {TEB_LAST_ERROR, sizeof(DWORD), offsetof(runtime_fields_t, last_error)},
    {TEB_LAST_STATUS, sizeof(NTSTATUS), offsetof(runtime_fields_t, last_status)},
    {TEB_DEALLOCATION, sizeof(uintptr_t), offsetof(runtime_fields_t, deallocation)},
    {TEB_GUARANTEED, sizeof(ULONG), offsetof(runtime_fields_t, guaranteed_stack_bytes)},
};

#if !defined(_WIN64)
static const teb_field_t teb_fields64[] = {
    {0x8, 8, offsetof(native_fields64_t, stack_base)},
    {0x10, 8, offsetof(native_fields64_t, stack_limit)},
    {0x68, 4, offsetof(native_fields64_t, last_error)},
    {0x1250, 4, offsetof(native_fields64_t, last_status)},
    {0x1478, 8, offsetof(native_fields64_t, deallocation)},
    {0x1748, 4, offsetof(native_fields64_t, guaranteed_stack_bytes)},
};
#endif

bool runtime_teb_page(gaddr_t page)
{
    uintptr_t teb = (uintptr_t)NtCurrentTeb();
    for (size_t i = 0; i < sizeof(teb_fields) / sizeof(teb_fields[0]); i++)
        if (((teb + teb_fields[i].offset) & ~(uintptr_t)0xFFF) == page)
            return true;
#if !defined(_WIN64)
    runtime_x86_platform_t platform = {0};
    runtime_x86_platform(&platform);
    for (size_t i = 0; i < sizeof(teb_fields64) / sizeof(teb_fields64[0]); i++)
        if (((platform.teb64 + teb_fields64[i].offset) & ~UINT64_C(0xFFF)) == page)
            return true;
#endif
    return false;
}

/* 本线程 TEB 中 address 处的字节：落在环境字段内时返回 sample 中对应字节的地址，否则返回真实地址。 */
static BYTE *teb_byte(gaddr_t address, const runtime_x86_platform_t *platform)
{
    uintptr_t teb = (uintptr_t)NtCurrentTeb();
    runtime_thread_t *t = runtime_current_thread();
    for (size_t i = 0; i < sizeof(teb_fields) / sizeof(teb_fields[0]); i++) {
        uintptr_t field = teb + teb_fields[i].offset;
        if (address >= field && address < field + teb_fields[i].size)
            return (BYTE *)&t->resume->uc->win->sample + teb_fields[i].sample_offset + (address - field);
    }
#if !defined(_WIN64)
    for (size_t i = 0; i < sizeof(teb_fields64) / sizeof(teb_fields64[0]); i++) {
        gaddr_t field = platform->teb64 + teb_fields64[i].offset;
        if (address >= field && address < field + teb_fields64[i].size)
            return (BYTE *)&t->resume->uc->win->sample64 + teb_fields64[i].sample_offset + (size_t)(address - field);
    }
#else
    (void)platform;
#endif
    return (BYTE *)(uintptr_t)address;
}

uint64_t runtime_redirect_read(uint64_t address, unsigned size)
{
    if ((address & ~(uint64_t)0xFFF) == TIME_SHARED_PAGE)
        return time_shared_read(address - TIME_SHARED_PAGE, size); /* guest 读 KUSER_SHARED_DATA 的唯一入口 */
    runtime_x86_platform_t platform = {0};
#if !defined(_WIN64)
    runtime_x86_platform(&platform);
#endif
    uint64_t value = 0;
    for (unsigned i = 0; i < size; i++)
        value |= (uint64_t)*teb_byte(address + i, &platform) << (8 * i);
    return value;
}

void runtime_redirect_write(uint64_t address, unsigned size, uint64_t value)
{
    runtime_x86_platform_t platform = {0};
#if !defined(_WIN64)
    runtime_x86_platform(&platform);
#endif
    for (unsigned i = 0; i < size; i++)
        *teb_byte(address + i, &platform) = (BYTE)(value >> (8 * i));
}

void context_cpu_export(uc_engine *uc, CONTEXT *context)
{
    runtime_cpu_state_t state = {0};
    uc_win_x86_state_get(uc, &state);
    context_state_export(&state, context);
}
void context_cpu_import(uc_engine *uc, const CONTEXT *context)
{
    runtime_cpu_state_t state = {0};
    uc_win_x86_state_get(uc, &state);
    state_from_context(&state, context);
    uc_win_x86_state_set(uc, &state);
}
