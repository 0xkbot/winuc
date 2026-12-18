/* HOST/GUEST field conversion and real Windows context installation. See docs/design/runtime/runtime.md. */
#include "backend/runtime/runtime_int.h"
#include "backend/memory/region.h"
#include "backend/memory/memory.h"
#include "backend/handlers/time/h_time.h"
#include "backend/loader/loader.h"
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


void runtime_x86_platform(runtime_x86_platform_t *out)
{
    uint16_t es = 0, cs = 0, ss = 0, ds = 0, fs = 0, gs = 0;
    __asm__ volatile("mov %%es,%0\n\tmov %%cs,%1\n\tmov %%ss,%2\n\tmov %%ds,%3\n\tmov %%fs,%4\n\tmov %%gs,%5"
        : "=m"(es), "=m"(cs), "=m"(ss), "=m"(ds), "=m"(fs), "=m"(gs));
    *out = (runtime_x86_platform_t){0};
#if defined(_WIN64)
    out->teb64 = (uint64_t)(uintptr_t)NtCurrentTeb();
    out->code64 = context_segment(cs, 0);
#else
    native_identity_t native = {0};
    context_native_identity(&native);
    out->teb32 = (uint64_t)(uintptr_t)NtCurrentTeb();
    out->teb64 = native.teb;
    out->code64 = context_segment(native.cs, 0);
#endif
    out->segment[0] = context_segment(es, 0);
    out->segment[1] = context_segment(cs, 0);
    out->segment[2] = context_segment(ss, 0);
    out->segment[3] = context_segment(ds, 0);
    out->segment[4] = context_segment(fs, out->teb32);
    out->segment[5] = context_segment(gs, out->teb64);
}

#if defined(_WIN64)
enum {
    TEB_TLS_POINTER = 0x58, TEB_STACK_BASE = 0x8, TEB_STACK_LIMIT = 0x10, TEB_LAST_ERROR = 0x68,
    TEB_LAST_STATUS = 0x1250, TEB_DEALLOCATION = 0x1478, TEB_GUARANTEED = 0x1748,
};
#else
enum {
    TEB_TLS_POINTER = 0x2c, TEB_EXCEPTION_LIST = 0x0, TEB_STACK_BASE = 0x4, TEB_STACK_LIMIT = 0x8, TEB_LAST_ERROR = 0x34,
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

static __declspec(noreturn) void install_environment(const runtime_environment_t *source,
    const runtime_environment_t *target, const CONTEXT *next)
{
    context_fields_write(&target->teb);
    NTSTATUS status = g_nt.continue_context((CONTEXT *)next, FALSE);
    context_fields_write(&source->teb);
    common_failure_fatal(&(common_failure_t){.operation = "context_install", .status = (uint32_t)status});
}

__declspec(noreturn) void context_transfer(runtime_environment_t *source,
    const runtime_environment_t *target, const CONTEXT *next)
{
    context_fields_read(&source->teb);
    install_environment(source, target, next);
}

void context_control_restore(const CONTEXT *context)
{
#if !defined(_WIN64)
    __asm__ volatile("fldcw %0\n\tldmxcsr %1" : : "m"(context->FloatSave.ControlWord),
        "m"(*(const DWORD *)(const void *)(context->ExtendedRegisters + 24)));
#else
    (void)context;
#endif
}

/* Ordinary HOST ABI call. This entry has no task state and never returns to its
 * synthetic caller; the GUEST caller owns continuation until NtContinue. */
__declspec(noreturn) void context_host_invoke(uint64_t target, uint64_t arguments, uint64_t continuation)
{
    ((void (*)(uint64_t))(uintptr_t)target)(arguments);
    context_host_return_c(continuation);
}

__declspec(noreturn) void context_install_host(uint64_t address)
{
    CONTEXT context = {0};
    common_copy_from_guest_required(&context, address, sizeof(context));
    context_control_restore(&context);
    NTSTATUS status = g_nt.continue_context(&context, FALSE);
    common_failure_fatal(&(common_failure_t){.operation = "context_install", .status = (uint32_t)status});
}

__declspec(noreturn) void context_host_return_c(uint64_t address)
{
    context_guest_return_t continuation = {0};
    common_copy_from_guest_required(&continuation, address, sizeof(continuation));
    runtime_execution_t *execution = runtime_current_execution;
#if !defined(_WIN64)
    if (continuation.code64 != 0)
        context_enter_native(execution, continuation.context);
#endif
    CONTEXT *guest = (CONTEXT *)(uintptr_t)continuation.context;
    context_control_restore(guest);
    context_transfer(&execution->host.environment, execution->guest, guest);
}

void context_call_host(uint64_t target, uint64_t arguments)
{
    runtime_execution_t *execution = runtime_current_execution;
#if !defined(_WIN64)
    if (execution->bridge != NULL) {
        extern void context_call_host_abi64(uint64_t, uint64_t);
        const uint64_t native_arguments[] = {target, arguments};
        common_native_call64((uintptr_t)context_call_host_abi64, native_arguments, 2);
        return;
    }
#endif
    CONTEXT resume = {0};
    context_guest_return_t continuation = {.context = (uintptr_t)&resume,
#if defined(_WIN64)
        .code64 = 1,
#endif
    };
    if (!context_capture_host(&resume)) {
        CONTEXT host = *(const CONTEXT *)(uintptr_t)execution->host.context;
#if defined(_WIN64)
        resume.Rax = TRUE;
        host.Rsp -= 8;
        *(uint64_t *)(uintptr_t)host.Rsp = host.Rip;
        host.Rip = (uintptr_t)context_host_invoke;
        host.Rcx = target;
        host.Rdx = arguments;
        host.R8 = (uintptr_t)&continuation;
#else
        resume.Eax = TRUE;
        host.Eax = (uint32_t)target;
        host.Edx = (uint32_t)arguments;
        host.Ecx = (uint32_t)(arguments >> 32);
        host.Esi = (uintptr_t)&continuation;
        host.Edi = 0;
        host.Eip = (uintptr_t)context_host_invoke_entry;
#endif
        context_control_restore(&host);
        context_transfer(execution->guest, &execution->host.environment, &host);
    }
    context_control_restore(&resume);
}

static void stack_cover(runtime_fields_t *view, uintptr_t sp)
{
    if (sp >= view->deallocation && sp < view->stack_base) {
        view->stack_limit = view->deallocation;
        return;
    }
    NTSTATUS status = context_stack_query(sp, &view->stack_base,
        &view->stack_limit, &view->deallocation);
    if (status != 0)
        common_failure_fatal(&(common_failure_t){.operation = "NtQueryVirtualMemory", .status = (uint32_t)status});
}

void context_enter_guest(runtime_execution_t *execution, const CONTEXT *guest)
{
    runtime_environment_t *sample = execution->guest;
#if defined(_WIN64)
    uintptr_t sp = (uintptr_t)guest->Rsp;
#else
    uintptr_t sp = guest->Esp;
#endif
    if (sp < sample->teb.stack_limit || sp >= sample->teb.stack_base)
        stack_cover(&sample->teb, sp);
    CONTEXT *host = (CONTEXT *)(uintptr_t)execution->host.context;
    if (!context_capture_host(host))
        context_transfer(&execution->host.environment, sample, guest);
    context_control_restore(host);
}

__declspec(noreturn) void context_return_host(void)
{
    runtime_execution_t *execution = runtime_current_execution;
#if !defined(_WIN64)
    if (execution->bridge != NULL) {
        extern void context_native_return_host_abi64(uint64_t);
        const uint64_t arguments[] = {execution->host.context};
        common_native_jump64((uintptr_t)context_native_return_host_abi64, arguments, 1);
    }
#endif
    CONTEXT *host = (CONTEXT *)(uintptr_t)execution->host.context;
#if defined(_WIN64)
    host->Rax = TRUE;
#else
    host->Eax = TRUE;
#endif
    context_transfer(execution->guest, &execution->host.environment, host);
}

static LONG handoff(CONTEXT *context)
{
    runtime_nx_input_t *input = &runtime_nx_input;
    context_state_capture(&input->cpu, context);
    runtime_execution_t *execution = runtime_current_execution;
    if (execution == NULL)
        context_fields_read(&input->guest.teb);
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

LONG NTAPI context_veh(EXCEPTION_POINTERS *info)
{
    EXCEPTION_RECORD *record = info->ExceptionRecord;
    CONTEXT *context = info->ContextRecord;
#if defined(_WIN64)
    gaddr_t pc = (gaddr_t)context->Rip;
#else
    gaddr_t pc = (gaddr_t)context->Eip;
#endif
    runtime_execution_t *execution = runtime_current_execution;
    const runtime_instruction_origin_t *origin =
        execution != NULL ? (const runtime_instruction_origin_t *)(uintptr_t)execution->instruction_origin : NULL;
    if (origin != NULL && pc == origin->native_pc &&
        (gaddr_t)(uintptr_t)record->ExceptionAddress == origin->native_pc) {
        record->ExceptionAddress = (PVOID)(uintptr_t)origin->guest_pc;
#if defined(_WIN64)
        context->Rip = origin->guest_pc;
#else
        context->Eip = (DWORD)origin->guest_pc;
#endif
        return EXCEPTION_CONTINUE_SEARCH;
    }
    if (execution != NULL && execution->probe != 0 && record->ExceptionAddress == (PVOID)((runtime_probe_t *)(uintptr_t)execution->probe)->instruction) {
        runtime_memory_exception_t *out = &((runtime_probe_t *)(uintptr_t)execution->probe)->exception;
        out->code = record->ExceptionCode;
        out->flags = record->ExceptionFlags;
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

void context_init(void)
{
    if (!context_veh_register())
        common_failure_fatal(&(common_failure_t){.operation = "AddVectoredExceptionHandler", .status = 0});
#if !defined(_WIN64)
    context_native_init();
#endif
}

/* Public producers already own the actual raw CPU result; no Windows layout round trip. */
__declspec(noreturn) void context_public_return(CONTEXT *context, const BYTE *raw,
    const runtime_hidden_state_t *hidden)
{
    runtime_cpu_state_t *cpu = &runtime_nx_input.cpu;
    context_state_capture(cpu, context);
    memcpy(cpu->fx, raw, sizeof(cpu->fx));
#if defined(_WIN64)
    const size_t avx_size = sizeof(cpu->ymmh);
#else
    const size_t avx_size = 128;
#endif
    if ((g_context_xstate & XSTATE_MASK_AVX) != 0 &&
        (*(const DWORD64 *)(const void *)(raw + 512) & XSTATE_MASK_AVX) != 0)
        memcpy(cpu->ymmh, raw + 576, avx_size);
    else
        ZeroMemory(cpu->ymmh, avx_size);
#if !defined(_WIN64)
    memcpy(cpu->gpr + 8, hidden->gpr, sizeof(hidden->gpr));
    memcpy(cpu->fx + 288, hidden->xmm, sizeof(hidden->xmm));
    if ((g_context_xstate & XSTATE_MASK_AVX) != 0)
        memcpy(cpu->ymmh + 128, hidden->ymmh, sizeof(hidden->ymmh));
    else
        ZeroMemory(cpu->ymmh + 128, sizeof(hidden->ymmh));
#else
    (void)hidden;
#endif
    context_return_host();
}

__declspec(noreturn) void context_probe_complete(void)
{
    context_return_host();
}

__declspec(noreturn) void context_landing_c(runtime_nx_input_t *input)
{
    runtime_execution_t *execution = runtime_current_execution;
    if (execution == NULL) {
        INITIAL_TEB stack = {0};
        NTSTATUS status = RtlCreateUserStack(0, 0, 0, g_page_size, 0x10000, &stack);
        if (status != 0)
            common_failure_fatal(&(common_failure_t){.operation = "RtlCreateUserStack", .status = (uint32_t)status});
        runtime_first_input_t first = {.input = (uintptr_t)input,
            .host_stack_base = (uintptr_t)stack.StackBase,
            .host_allocation = (uintptr_t)stack.StackAllocationBase};
        CONTEXT entry = {0};
        RtlCaptureContext(&entry);
#if defined(_WIN64)
        entry.Rip = (DWORD64)context_first_entry;
        entry.Rsp = (DWORD64)stack.StackBase - 16;
        entry.Rcx = (DWORD64)&first;
#else
        entry.Eip = (DWORD)(uintptr_t)context_first_entry;
        entry.Esp = (DWORD)(uintptr_t)stack.StackBase - 16;
        entry.Ecx = (DWORD)(uintptr_t)&first;
#endif
        runtime_environment_t host = {.teb = input->guest.teb};
        host.teb.stack_base = (uintptr_t)stack.StackBase;
        host.teb.stack_limit = (uintptr_t)stack.StackLimit;
        host.teb.deallocation = (uintptr_t)stack.StackAllocationBase;
        host.teb.guaranteed_stack_bytes = 0;
#if !defined(_WIN64)
        host.teb.exception_list = UINT32_MAX;
#endif
        install_environment(&input->guest, &host, &entry);
    }
    context_return_host();
}

__declspec(noreturn) void context_close_finish(void)
{
    runtime_nx_input_t *input = &runtime_nx_input;
    input->cpu.pc = context_close_boundary(false);
    context_landing_c(input);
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
    uc_win_x86_attach(uc);
    return uc;
}

__declspec(noreturn) void context_first_landing(const runtime_first_input_t *first)
{
    runtime_nx_input_t *input = (runtime_nx_input_t *)(uintptr_t)first->input;
    runtime_thread_open();
    runtime_thread_t *thread = &runtime_thread;
    uc_engine *uc = create_root_uc();
    thread->root_uc = uc;
    thread->host_allocation = first->host_allocation;
    thread->host_native_allocation = first->host_native_allocation;
    uc_win_x86_state_set(uc, &input->cpu);
    uint64_t pc = input->cpu.pc;
    uc->win->guest = input->guest;
    uc_err error = uc_emu_start(uc, pc, UINT64_MAX, 0, 0);
    common_failure_fatal(&(common_failure_t){.operation = "uc_emu_start", .status = (uint32_t)error,
        .reason = "thread_root_return"});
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
    runtime_execution_t *frame = runtime_current_execution;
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
    probe.instruction = write ? context_probe_write_insn : context_probe_read_insn;
#if defined(_WIN64)
    guest->Rip = (DWORD64)context_probe_routine;
    guest->Rcx = (DWORD64)&probe;
#else
    guest->Eip = (DWORD)context_probe_routine;
    guest->Ecx = (DWORD)&probe;
#endif
    frame->probe = (uintptr_t)&probe;
    context_enter_guest(frame, guest);
    frame->probe = 0;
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
    runtime_execution_t *frame = runtime_current_execution;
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
    frame->probe = (uintptr_t)&probe;
    context_enter_guest(frame, guest);
    frame->probe = 0;
    if (probe.exception.code != 0) {
        fault->exception = probe.exception;
        runtime_memory_fault_classify(fault, RUNTIME_ACCESS_WRITE, address, true);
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
    uint64_t teb64 = context_teb64();
    for (size_t i = 0; i < sizeof(teb_fields64) / sizeof(teb_fields64[0]); i++)
        if (((teb64 + teb_fields64[i].offset) & ~UINT64_C(0xFFF)) == page)
            return true;
#endif
    return false;
}

/* 本线程 TEB 中 address 处的字节：落在环境字段内时返回 sample 中对应字节的地址，否则返回真实地址。 */
static BYTE *teb_byte(gaddr_t address, runtime_instance_t *win, uint64_t teb64)
{
    uintptr_t teb = (uintptr_t)NtCurrentTeb();
    uintptr_t tls = teb + TEB_TLS_POINTER;
    if (win->image_kind != RUNTIME_IMAGE_BINARY && loader_tls_index_address() != 0 &&
        address >= tls && address < tls + sizeof(uintptr_t))
        return (BYTE *)&runtime_thread.tls_view.root + (address - tls);
    for (size_t i = 0; i < sizeof(teb_fields) / sizeof(teb_fields[0]); i++) {
        uintptr_t field = teb + teb_fields[i].offset;
        if (address >= field && address < field + teb_fields[i].size)
            return (BYTE *)&win->guest.teb + teb_fields[i].sample_offset + (address - field);
    }
#if !defined(_WIN64)
    for (size_t i = 0; i < sizeof(teb_fields64) / sizeof(teb_fields64[0]); i++) {
        gaddr_t field = teb64 + teb_fields64[i].offset;
        if (address >= field && address < field + teb_fields64[i].size)
            return (BYTE *)&win->guest.teb64 + teb_fields64[i].sample_offset + (size_t)(address - field);
    }
#else
    (void)teb64;
#endif
    return (BYTE *)(uintptr_t)address;
}

uint64_t runtime_redirect_read(uint64_t address, unsigned size)
{
    if ((address & ~(uint64_t)0xFFF) == TIME_SHARED_PAGE)
        return time_shared_read(address - TIME_SHARED_PAGE, size); /* guest 读 KUSER_SHARED_DATA 的唯一入口 */
    runtime_instance_t *win = runtime_current_execution->uc->win;
    uint64_t teb64 = 0;
#if !defined(_WIN64)
    teb64 = context_teb64();
#endif
    uint64_t value = 0;
    for (unsigned i = 0; i < size; i++)
        value |= (uint64_t)*teb_byte(address + i, win, teb64) << (8 * i);
    return value;
}

void runtime_redirect_write(uint64_t address, unsigned size, uint64_t value)
{
    runtime_instance_t *win = runtime_current_execution->uc->win;
    uint64_t teb64 = 0;
#if !defined(_WIN64)
    teb64 = context_teb64();
#endif
    for (unsigned i = 0; i < size; i++)
        *teb_byte(address + i, win, teb64) = (BYTE)(value >> (8 * i));
}

void context_cpu_export(uc_engine *uc, CONTEXT *context)
{
    runtime_cpu_state_t state = {0};
    uc_win_x86_state_get(uc, &state);
    context_state_export(&state, context);
}
