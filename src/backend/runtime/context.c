/* HOST/GUEST field conversion and real Windows context installation. See docs/runtime.md. */
#include "runtime_int.h"
#include "backend/memory/region.h"
#include "backend/memory/memory.h"
#include "backend/handlers/h_time.h"
#include <string.h>
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Weverything"
#include "uc_priv.h"
#include "unicorn/x86.h"
#pragma clang diagnostic pop

static void state_from_context(runtime_cpu_state_t *state, const CONTEXT *context);
static void state_to_context(const runtime_cpu_state_t *state, CONTEXT *context);

static PVOID runtime_veh_handle;
static SRWLOCK runtime_veh_lock = SRWLOCK_INIT;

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
#if defined(_WIN64)
    frame->host_context->Rax = TRUE;
#else
    frame->host_context->Eax = TRUE;
#endif
    context_fields_write(&frame->host_env);
    NTSTATUS status = g_nt.continue_context(frame->host_context, FALSE);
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
    if (info.State != MEM_FREE) {
        uintptr_t next = (uintptr_t)info.AllocationBase;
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
    view->deallocation = start;
}

void context_enter_guest(runtime_frame_t *frame, const CONTEXT *guest, const EXCEPTION_RECORD *record)
{
    runtime_thread_t *thread = frame->thread;
    runtime_fields_t *sample = &thread->nx_input->sample;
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
    runtime_frame_t *outer_resume = thread->resume;
    thread->resume = frame;
    if (!context_capture_host(frame->host_context)) {
        context_fields_read(&frame->host_env);
        context_fields_write(&installed);
        NTSTATUS status = record != NULL
            ? g_nt.raise_exception((EXCEPTION_RECORD *)record, (CONTEXT *)guest, TRUE)
            : g_nt.continue_context((CONTEXT *)guest, FALSE);
        common_failure_fatal(&(common_failure_t){.operation = "context_install", .status = (uint32_t)status});
    }
    thread->resume = outer_resume;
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
    context_fields_read(&input->sample);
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
    if (thread != NULL && thread->replay_active != NULL) {
        uintptr_t lo = (uintptr_t)thread->replay_active, hi = lo + 2 * g_page_size;
        uintptr_t address = (uintptr_t)record->ExceptionAddress;
        uintptr_t target = record->NumberParameters > 1 ? (uintptr_t)record->ExceptionInformation[1] : 0;
        if ((address >= lo && address < hi) || (pc >= lo && pc < hi) ||
            (record->ExceptionCode == STATUS_ACCESS_VIOLATION && target >= lo && target <= hi)) {
            thread->nx_input->record = *record;
            return handoff(context);
        }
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
    state_from_context(&thread->nx_input->cpu, context);
    context_fields_read(&thread->nx_input->sample);
    restore_host(thread);
}

__declspec(noreturn) void context_probe_complete(void)
{
    runtime_thread_t *thread = runtime_current_thread();
    context_fields_read(&thread->nx_input->sample);
    restore_host(thread);
}

typedef struct first_input {
    runtime_nx_input_t *nx;
    INITIAL_TEB stack;
} first_input_t;

__declspec(noreturn) void context_landing_c(runtime_nx_input_t *input)
{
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
    uc_win_x86_attach(uc, (uint64_t)(uintptr_t)NtCurrentTeb());
    return uc;
}

__declspec(noreturn) void context_first_landing(void *argument)
{
    first_input_t first = *(first_input_t *)argument;
    common_errors_restore((common_errors_t){.last_error = first.nx->sample.last_error,
        .last_status = first.nx->sample.last_status});
    runtime_thread_t *thread = runtime_thread_register(first.nx);
    CONTEXT host_context = {0};
    runtime_frame_t frame = {.thread = thread, .uc = create_root_uc(),
        .host_context = &host_context, .public_call = false,
        .calls = call_scope_begin(thread->calls, true)};
    AcquireSRWLockExclusive(&threads_lock);
    thread->root = &frame;
    thread->resume = &frame;
    thread->host_stack = first.stack;
    ReleaseSRWLockExclusive(&threads_lock);
    runtime_cpu_enter(&frame);
    uc_engine *uc = frame.uc;
    uc_win_x86_state_set(uc, &first.nx->cpu);
    uint64_t pc = first.nx->cpu.pc;
    uc->win->sample = first.nx->sample;
    uc_err error = uc_emu_start(uc, pc, UINT64_MAX, 0, 0);
    call_scope_discard(&frame.calls);
    if (error != UC_ERR_OK)
        common_failure_fatal(&(common_failure_t){.operation = "uc_emu_start", .status = (uint32_t)error, .reason = "thread_root"});
    /* A root normally remains inside Windows calls until its real thread exits. */
    CONTEXT *guest = common_context_init(__builtin_alloca(g_context_size));
    context_cpu_export(uc, guest);
    context_enter_guest(&frame, guest, NULL);
    __builtin_unreachable();
}


#if defined(_WIN64)
static
#endif
void context_term_exception(void)
{
    runtime_frame_t *frame = runtime_current_thread()->resume;
    runtime_cpu_enter(frame);
    frame->uc->invalid_error = UC_ERR_EXCEPTION;
    runtime_cpu_leave(frame);
}

#if defined(_WIN64)
EXCEPTION_DISPOSITION NTAPI context_term_handler(EXCEPTION_RECORD *record, void *frame,
    CONTEXT *context, void *dispatcher)
{
    (void)context;
    if (record->ExceptionFlags & (EXCEPTION_UNWINDING | EXCEPTION_EXIT_UNWIND))
        return ExceptionContinueSearch;
    context_term_exception();
    DISPATCHER_CONTEXT *dispatch = dispatcher;
    RtlUnwindEx(frame, (PVOID)context_return_boundary, record, NULL,
        dispatch->ContextRecord, dispatch->HistoryTable);
    common_failure_fatal(&(common_failure_t){.operation = "RtlUnwindEx", .status = 0});
}
#endif

/* CPU conversion, synchronous replay and real-address probes. */
static void host_segments(CONTEXT *c)
{
    WORD cs = 0, ss = 0, ds = 0, es = 0, fs = 0, gs = 0;
    __asm__ volatile("mov %%cs, %0\n\tmov %%ss, %1\n\tmov %%ds, %2\n\tmov %%es, %3\n\tmov %%fs, %4\n\tmov %%gs, %5"
                     : "=m"(cs), "=m"(ss), "=m"(ds), "=m"(es), "=m"(fs), "=m"(gs));
    c->SegCs = cs;
    c->SegSs = ss;
    c->SegDs = ds;
    c->SegEs = es;
    c->SegFs = fs;
    c->SegGs = gs;
}

static void state_to_context(const runtime_cpu_state_t *state, CONTEXT *c)
{
    common_errors_t saved = common_errors_save();
    host_segments(c);
#if defined(_WIN64)
    c->ContextFlags = g_context_flags;
    c->Rip = state->pc;
    c->EFlags = state->eflags;
    memcpy(&c->Rax, state->gpr, sizeof(state->gpr)); /* CONTEXT 中 Rax..R15 连续且与 QEMU 寄存器序相同 */
    memcpy(&c->FltSave, state->fx, sizeof(state->fx));
    memcpy(&c->MxCsr, state->fx + 24, sizeof(c->MxCsr));
#else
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
    const uint16_t control = 0x037f;
    const uint32_t mxcsr = 0x1f80;
    memcpy(s.fx, &control, sizeof(control));
    memcpy(s.fx + 24, &mxcsr, sizeof(mxcsr));
#if defined(_WIN64)
    if ((c->ContextFlags & CONTEXT_INTEGER) == CONTEXT_INTEGER)
        memcpy(s.gpr, &c->Rax, sizeof(s.gpr));
    /* RSP belongs to CONTROL even though it lies inside CONTEXT's contiguous GPR range. */
    s.gpr[4] = 0;
    if ((c->ContextFlags & CONTEXT_CONTROL) == CONTEXT_CONTROL) {
        s.pc = c->Rip;
        s.eflags = c->EFlags;
        s.gpr[4] = c->Rsp;
    }
    if ((c->ContextFlags & CONTEXT_FLOATING_POINT) == CONTEXT_FLOATING_POINT) {
        memcpy(s.fx, &c->FltSave, sizeof(s.fx));
        memcpy(s.fx + 24, &c->MxCsr, sizeof(c->MxCsr));
    }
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
        memcpy(s.fx, c->ExtendedRegisters, sizeof(s.fx));
#endif
    if ((g_context_xstate & XSTATE_MASK_AVX) != 0 &&
        (c->ContextFlags & CONTEXT_XSTATE) == CONTEXT_XSTATE) {
        DWORD64 mask = 0;
        if (!GetXStateFeaturesMask((CONTEXT *)c, &mask))
            common_failure_fatal(&(common_failure_t){.operation = "GetXStateFeaturesMask", .status = GetLastError()});
        if ((mask & XSTATE_MASK_AVX) != 0) {
            DWORD length = 0;
            BYTE *avx = LocateXStateFeature((CONTEXT *)c, XSTATE_AVX, &length);
            memcpy(s.ymmh, avx, length);
        }
    }
    *state = s;
    common_errors_restore(saved);
}


static gaddr_t context_pc(const CONTEXT *c)
{
#if defined(_WIN64)
    return (gaddr_t)c->Rip;
#else
    return (gaddr_t)c->Eip;
#endif
}

static void context_set_pc(CONTEXT *c, gaddr_t pc)
{
#if defined(_WIN64)
    c->Rip = (DWORD64)pc;
#else
    c->Eip = (DWORD)pc;
#endif
}

void context_replay(runtime_frame_t *frame, const runtime_cpu_fault_t *fault, EXCEPTION_RECORD *record, CONTEXT *context)
{
    runtime_thread_t *t = frame->thread;
    uint8_t *pages = t->identity.replay_slot;
    bool temporary = false;
#if defined(_WIN64)
    int32_t disp = 0;
    if (fault->disp_offset != 0) {
        /* RIP 相对操作数：在目标地址 ±2GB 内取临时两页，使改写后的 disp32 仍可表示。 */
        common_copy_required(&disp, (const void *)(fault->start + fault->disp_offset), sizeof(disp));
        common_errors_t saved = common_errors_save();
        pages = runtime_replay_pages(fault->start + (gaddr_t)(intptr_t)disp);
        common_errors_restore(saved);
        temporary = true;
    }
#endif
    uint8_t *edge = pages + g_page_size;
    runtime_replay_kind_t kind = fault->kind;
    size_t k = 1;
    const runtime_nx_input_t *in = t->nx_input;
    CONTEXT *attempt = common_context_init(__builtin_alloca(g_context_size));
    for (;;) {
        uint8_t *copy = edge;
        switch (kind) {
        case RUNTIME_REPLAY_INSN:
            copy = edge - k;
            common_copy_required(copy, (const void *)fault->start, k);
#if defined(_WIN64)
            if (temporary && k >= (size_t)fault->disp_offset + sizeof(disp)) {
                int32_t moved = (int32_t)((intptr_t)disp + (intptr_t)(fault->start - (gaddr_t)copy));
                memcpy(copy + fault->disp_offset, &moved, sizeof(moved));
            }
#endif
            break;
        case RUNTIME_REPLAY_STEP:
            copy = edge - 1;
            copy[0] = 0x90; /* nop */
            break;
        case RUNTIME_REPLAY_ILLEGAL:
            copy = edge - 2;
            copy[0] = 0x0F; /* ud2 */
            copy[1] = 0x0B;
            break;
        }
        context_cpu_export(frame->uc, attempt);
        context_set_pc(attempt, (gaddr_t)copy);
        if (kind == RUNTIME_REPLAY_STEP)
            attempt->EFlags |= 0x100;
        t->replay_active = pages;
        context_enter_guest(frame, attempt, NULL);
        t->replay_active = NULL;

        const EXCEPTION_RECORD *r = &in->record;
        bool edge_fetch = r->ExceptionCode == STATUS_ACCESS_VIOLATION && r->NumberParameters >= 2 &&
                          r->ExceptionInformation[0] == 8 && r->ExceptionInformation[1] == (ULONG_PTR)edge;
        if (edge_fetch && kind == RUNTIME_REPLAY_INSN && r->ExceptionAddress == (PVOID)copy) {
            k++; /* 取指不完整：指令尚未执行 */
            continue;
        }
        if (edge_fetch && r->ExceptionAddress == (PVOID)edge) {
            /* 真机完成：#UD 按画像改投非法指令；其余是 Unicorn 报出了真机不产生的异常。 */
            if (fault->undefined && kind == RUNTIME_REPLAY_INSN) {
                kind = RUNTIME_REPLAY_ILLEGAL;
                continue;
            }
            common_failure_fatal(&(common_failure_t){.operation = "runtime_replay", .status = (uint32_t)fault->index,
                                                     .reason = "emulated_fault_completes_natively",
                                                     .present = COMMON_FAILURE_PC, .pc = fault->start});
        }
        /* 真实异常：ExceptionAddress 与 PC 落在两页内时平移回 guest 地址。 */
        gaddr_t base = kind == RUNTIME_REPLAY_STEP ? (gaddr_t)edge : (gaddr_t)copy;
        gaddr_t lo = (gaddr_t)pages, hi = lo + 2 * g_page_size;
        *record = *r;
        /* 只取布局寄存器组（与 context_cpu_export 相同）：VEH 现场另带调试组与 CONTEXT_EXCEPTION_* 等状态位，
         * 原样作为投递现场时本机 WoW64 的 NtRaiseException 失败为 STATUS_INVALID_PARAMETER（runtime_test 7 实测）。 */
        state_to_context(&in->cpu, context);
        gaddr_t address = (gaddr_t)record->ExceptionAddress, pc = context_pc(context);
        if (address >= lo && address < hi)
            record->ExceptionAddress = (PVOID)(address - base + fault->start);
        if (pc >= lo && pc < hi)
            context_set_pc(context, pc - base + fault->start);
        break;
    }
    if (temporary) {
        common_errors_t saved = common_errors_save();
        if (!VirtualFree(pages, 0, MEM_RELEASE))
            common_failure_fatal(&(common_failure_t){.operation = "VirtualFree", .status = GetLastError(),
                                                     .reason = "replay_slot"});
        common_errors_restore(saved);
    }
}


bool runtime_probe(gaddr_t address, bool write, runtime_memory_exception_t *out)
{
    runtime_thread_t *t = runtime_current_thread();
    runtime_frame_t *frame = t->active;
    CONTEXT *guest = common_context_init(__builtin_alloca(g_context_size));
    runtime_probe_t probe = {0};
    probe.address = (uintptr_t)address;
    probe.write = write;
    probe.exception.code = STATUS_PENDING;
    probe.instruction = write ? context_probe_write_insn : context_probe_read_insn;
    context_cpu_export(frame->uc, guest);
#if defined(_WIN64)
    guest->Rip = (DWORD64)context_probe_routine;
    guest->Rcx = (DWORD64)&probe;
#else
    guest->Eip = (DWORD)context_probe_routine;
    guest->Ecx = (DWORD)&probe;
#endif
    t->probe = &probe;
    context_enter_guest(frame, guest, NULL);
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

bool runtime_atomic_cmpxchg_probe(uintptr_t address, unsigned size,
    const runtime_atomic_value_t *compare, const runtime_atomic_value_t *value,
    runtime_atomic_value_t *observed, runtime_memory_fault_t *fault)
{
    runtime_thread_t *thread = runtime_current_thread();
    runtime_frame_t *frame = thread->active;
    CONTEXT *guest = common_context_init(__builtin_alloca(g_context_size));
    runtime_probe_t probe = {0};
    probe.address = address;
    probe.write = true;
    probe.instruction = atomic_instruction(size);
    context_cpu_export(frame->uc, guest);
    /* 本次探测不退休guest指令，不能消费其TF。CPU中的原TF不变。 */
    guest->EFlags &= ~0x100u;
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
    context_enter_guest(frame, guest, NULL);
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

bool runtime_teb_page(uintptr_t page)
{
    uintptr_t teb = (uintptr_t)NtCurrentTeb();
    for (size_t i = 0; i < sizeof(teb_fields) / sizeof(teb_fields[0]); i++)
        if (((teb + teb_fields[i].offset) & ~(uintptr_t)0xFFF) == page)
            return true;
    return false;
}

/* 本线程 TEB 中 address 处的字节：落在环境字段内时返回 sample 中对应字节的地址，否则返回真实地址。 */
static BYTE *teb_byte(uintptr_t address)
{
    uintptr_t teb = (uintptr_t)NtCurrentTeb();
    runtime_thread_t *t = runtime_current_thread();
    for (size_t i = 0; i < sizeof(teb_fields) / sizeof(teb_fields[0]); i++) {
        uintptr_t field = teb + teb_fields[i].offset;
        if (address >= field && address < field + teb_fields[i].size)
            return (BYTE *)&t->nx_input->sample + teb_fields[i].sample_offset + (address - field);
    }
    return (BYTE *)address;
}

uint64_t runtime_redirect_read(uint64_t address, unsigned size)
{
    if ((address & ~(uint64_t)0xFFF) == TIME_SHARED_PAGE)
        return time_shared_read(address - TIME_SHARED_PAGE, size); /* guest 读 KUSER_SHARED_DATA 的唯一入口 */
    uint64_t value = 0;
    for (unsigned i = 0; i < size; i++)
        value |= (uint64_t)*teb_byte((uintptr_t)address + i) << (8 * i);
    return value;
}

void runtime_redirect_write(uint64_t address, unsigned size, uint64_t value)
{
    for (unsigned i = 0; i < size; i++)
        *teb_byte((uintptr_t)address + i) = (BYTE)(value >> (8 * i));
}

void context_cpu_export(uc_engine *uc, CONTEXT *context)
{
    runtime_cpu_state_t state = {0};
    uc_win_x86_state_get(uc, &state);
    state_to_context(&state, context);
}
void context_cpu_import(uc_engine *uc, const CONTEXT *context)
{
    runtime_cpu_state_t state = {0};
    state_from_context(&state, context);
    uc_win_x86_state_set(uc, &state);
}
