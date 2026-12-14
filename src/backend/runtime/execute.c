#include "backend/handlers/system.h"
#include "backend/handlers/process.h"
#if !defined(_WIN64)
#include "backend/handlers/native_policy.h"
#endif
#include "backend/handlers/hardware/wbem.h"
#include "backend/handlers/hardware/dxgi.h"
/* 真实 CPU 执行循环、接管实例与真实地址访存；见 docs/runtime.md。 */
#include "runtime_int.h"
#include "backend/dispatch/api.h"
#include "backend/dispatch/call.h"
#include "syscall.h"
#include "backend/memory/memory.h"
#include "backend/memory/region.h"
#include "backend/loader/loader.h"
#include "backend/trace/trace.h"
#include "backend/handlers/h_time.h"
#include "backend/handlers/hardware/hardware.h"
#include <string.h>
/* 后端直接编入 Unicorn，使用其内部状态；Unicorn / QEMU 头不按二开告警规则检查。 */
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Weverything"
#include "uc_priv.h"
#include "unicorn/x86.h"
#pragma clang diagnostic pop

static INIT_ONCE runtime_once = INIT_ONCE_STATIC_INIT;

/* region、断点记录形态、TLS 与 VEH；随后建立时间、画像及实际 loader 状态。 */
static BOOL CALLBACK runtime_backend_init(PINIT_ONCE once, PVOID parameter, PVOID *context)
{
    common_init();
    trace_init();
    common_platform_init();
    region_init();
    runtime_exception_init();
    runtime_thread_init();
    time_init(); /* 第 6 步：时间视图基准先于 guest（docs/handlers/time.md#接口） */
    system_init();
    process_init();
    hardware_init(); /* 第 7 步：画像处理器数；调试字段归 process_init（docs/handlers/process.md#反调试） */
    syscall_init(); /* 第 8 步：服务号表（docs/syscall.md#服务号表） */
    call_init();
    wbem_register_methods();
    dxgi_register_methods(); /* 第 9 步：各专项登记静态数组，先于 api 初始化 */
#if !defined(_WIN64)
    memory_native_init();
    native_policy_init();
#endif
    api_init(); /* 第 9 步：登记通知与填表后才允许 guest 执行 */
    return TRUE;
}

/* ---------------------------------------------------------------- 定制接口：实例 */

UNICORN_EXPORT uc_err uc_win_init(uc_mode mode, const wchar_t *path, uint64_t base,
    uc_engine **uc, uc_win_info *info)
{
    InitOnceExecuteOnce(&runtime_once, runtime_backend_init, NULL, NULL);
    uc_err err = uc_open(UC_ARCH_X86, mode, uc);
    if (err != UC_ERR_OK)
        return err;

    common_errors_t saved = common_errors_save();
    runtime_instance_t *win = common_alloc(sizeof(runtime_instance_t));
    INITIAL_TEB guest_stack = {0};
    NTSTATUS status = RtlCreateUserStack(0, 0, 0, g_page_size, 0x10000, &guest_stack);
    if (status != 0) {
        common_errors_restore(saved);
        common_free(win);
        uc_close(*uc);
        return UC_ERR_NOMEM;
    }
    common_errors_restore(saved);

    /* 返回入口位于 .text；栈顶为 ABI 参数、shadow space 与门帧读取保留 0x100 字节。 */
    gaddr_t top = (gaddr_t)guest_stack.StackBase;
#if defined(_WIN64)
    gaddr_t sp = ((top - 0x100) & ~(gaddr_t)0xF) - 8; /* frame.sp ≡ 8 mod 16；返回入口的 RSP 为终结帧 EstablisherFrame */
    *(uint64_t *)sp = (gaddr_t)context_return_boundary;
#else
    /* 终结帧：StackBase-16 为 final 记录副本（Next = -1，处理函数取本线程宿主异常链链尾的 ntdll final 处理函数），
     * StackBase-24 为终结记录（Next 指向副本，处理函数 context_term_handler）；记录末端低于 StackBase（SEHOP）。 */
    const EXCEPTION_REGISTRATION_RECORD *host = ((const NT_TIB *)NtCurrentTeb())->ExceptionList;
    while (host->Next != (EXCEPTION_REGISTRATION_RECORD *)(uintptr_t)-1)
        host = host->Next;
    EXCEPTION_REGISTRATION_RECORD *final = (EXCEPTION_REGISTRATION_RECORD *)(top - 16);
    final->Next = (EXCEPTION_REGISTRATION_RECORD *)(uintptr_t)-1;
    final->Handler = host->Handler;
    EXCEPTION_REGISTRATION_RECORD *term = (EXCEPTION_REGISTRATION_RECORD *)(top - 24);
    term->Next = final;
    term->Handler = (PEXCEPTION_ROUTINE)context_term_handler;
    gaddr_t sp = top - 0x100;
    *(uint32_t *)sp = (uint32_t)(gaddr_t)context_return_boundary;
#endif
    (*uc)->win = win;
    context_fields_read(&win->sample);
#if !defined(_WIN64)
    context_native_fields_read(&win->sample64);
#endif
    win->sample.stack_base = (uintptr_t)guest_stack.StackBase;
    win->sample.stack_limit = (uintptr_t)guest_stack.StackLimit;
    win->sample.deallocation = (uintptr_t)guest_stack.StackAllocationBase;
#if !defined(_WIN64)
    win->sample.exception_list = (gaddr_t)term;
#endif
    win->guest_allocation = guest_stack.StackAllocationBase;
    win->initial_sp = sp;
    *info = (uc_win_info){.sp = sp, .return_address = (gaddr_t)context_return_boundary};
    if (path != NULL) {
        err = loader_image_init(path, base, info);
        if (err != UC_ERR_OK) {
            uc_close(*uc);
            *uc = NULL;
            return err;
        }
        win->loaded_image = true;
    }
    return UC_ERR_OK;
}

void runtime_cpu_init(uc_engine *uc)
{
    runtime_cpu_state_t state = {0};
    uc_win_x86_attach(uc, (uint64_t)(uintptr_t)NtCurrentTeb());
    uc_win_x86_state_get(uc, &state);
    state.gpr[4] = uc->win->initial_sp;
    const uint16_t fcw = 0x027F, fsw = 0;
    const uint32_t mxcsr = 0x1F80;
    memcpy(state.fx, &fcw, sizeof(fcw));
    memcpy(state.fx + 2, &fsw, sizeof(fsw));
    state.fx[4] = 0;
    memcpy(state.fx + 24, &mxcsr, sizeof(mxcsr));
    uc_win_x86_state_set(uc, &state);
}

void runtime_instance_free(struct runtime_instance *win)
{
    memory_script_close(win);
    if (win->loaded_image)
        loader_image_detach();
    if (win->guest_allocation != NULL)
        RtlFreeUserStack(win->guest_allocation);
    for (size_t i = 0; i < win->code_pages.count; i++)
        common_free(win->code_pages.pages[i].copy);
    common_free(win->code_pages.pages);
    runtime_threads_resume(win);
    common_free(win);
}

/* ---------------------------------------------------------------- 非访存 CPU 异常（docs/exception.md#真机重放） */

/* QEMU x86 异常号（target/i386/cpu.h 的 EXCP*）；后端不包含 QEMU 目标头。 */
enum {
    X86_EXCP_DIVZ = 0x00, X86_EXCP_DB = 0x01, X86_EXCP_BOUND = 0x05, X86_EXCP_ILLOP = 0x06, X86_EXCP_TSS = 0x0A,
    X86_EXCP_NOSEG = 0x0B, X86_EXCP_STACK = 0x0C, X86_EXCP_GPF = 0x0D, X86_EXCP_COPR = 0x10, X86_EXCP_XM = 0x13,
};

/* ntstatus.h 的值；winnt.h 未声明。 */
#define RUNTIME_STATUS_NOT_IMPLEMENTED ((NTSTATUS)0xC0000002L)

static intptr_t raise_breakpoint_delta;

intptr_t runtime_raise_breakpoint_delta(void)
{
    return raise_breakpoint_delta;
}

/* 只认领 context_trap_raise 的这次投递：异常码为断点且 ExceptionAddress 为续行标号。 */
static LONG CALLBACK raise_veh(EXCEPTION_POINTERS *info)
{
    EXCEPTION_RECORD *r = info->ExceptionRecord;
    CONTEXT *c = info->ContextRecord;
    if (r->ExceptionCode != STATUS_BREAKPOINT || r->ExceptionAddress != (PVOID)context_trap_raise_resume)
        return EXCEPTION_CONTINUE_SEARCH;
#if defined(_WIN64)
    raise_breakpoint_delta = (intptr_t)(c->Rip - (DWORD64)context_trap_raise_resume);
    c->Rip = (DWORD64)context_trap_raise_resume;
    c->Rax = 0;
#else
    raise_breakpoint_delta = (intptr_t)(c->Eip - (DWORD)context_trap_raise_resume);
    c->Eip = (DWORD)context_trap_raise_resume;
    c->Eax = 0;
#endif
    return EXCEPTION_CONTINUE_EXECUTION;
}

void runtime_exception_init(void)
{
    common_errors_t saved = common_errors_save();
    EXCEPTION_RECORD record;
    ZeroMemory(&record, sizeof(record));
    record.ExceptionCode = (DWORD)STATUS_BREAKPOINT;
    record.ExceptionAddress = (PVOID)context_trap_raise_resume;
    record.NumberParameters = 1;
    CONTEXT context;
    ZeroMemory(&context, sizeof(context));
    PVOID veh = AddVectoredExceptionHandler(1, raise_veh);
    NTSTATUS status = context_trap_raise((void *)g_nt.raise_exception, &record, &context);
    RemoveVectoredExceptionHandler(veh);
    if (status != 0)
        common_failure_fatal(&(common_failure_t){.operation = "NtRaiseException", .status = (uint32_t)status,
                                                 .reason = "raise_breakpoint_measure"});
    common_errors_restore(saved);
}

static uint64_t cpu_pc(uc_engine *uc)
{
    return uc->get_pc(uc);
}

/* CPU is owned by this HOST frame. Windows has already completed the unwind
 * when its target PC arrives; pauses in earlier guest cleanup retain no error. */
static bool execution_complete(runtime_frame_t *frame)
{
    uc_engine *uc = frame->uc;
    gaddr_t pc = (gaddr_t)cpu_pc(uc);
    if (pc == (gaddr_t)context_exception_boundary) {
        call_scope_discard(&frame->calls);
        uc->set_pc(uc, (gaddr_t)context_return_boundary);
        uc->invalid_error = UC_ERR_EXCEPTION;
        return true;
    }
    return pc == (gaddr_t)context_return_boundary;
}

void runtime_current_cpuid(unsigned leaf, unsigned sub, unsigned regs[4])
{
    common_errors_t saved = common_errors_save();
    runtime_thread_t *thread = runtime_current_thread();
    runtime_frame_t *frame = thread->active != NULL ? thread->active : thread->resume;
    bool guest = thread->active == NULL;
    if (guest)
        runtime_cpu_enter(frame);
    uc_win_x86_cpuid(frame->uc, leaf, sub, regs);
    hardware_cpuid(leaf, sub, regs);
    if (guest)
        runtime_cpu_leave(frame);
    common_errors_restore(saved);
}

void runtime_cpu_enter(runtime_frame_t *frame)
{
    AcquireSRWLockExclusive(&threads_lock);
    frame->thread->active = frame;
    ReleaseSRWLockExclusive(&threads_lock);
}

void runtime_cpu_leave(runtime_frame_t *frame)
{
    AcquireSRWLockExclusive(&threads_lock);
    frame->thread->active = NULL;
    ReleaseSRWLockExclusive(&threads_lock);
}

void runtime_exit_request(uc_engine *uc)
{
    if (uc->win->exit == RUNTIME_EXIT_NONE)
        uc->win->exit = RUNTIME_EXIT_REQUEST;
}

static void native_transfer(runtime_frame_t *frame, const runtime_cpu_state_t *guest,
    const runtime_memory_exception_t *record)
{
    runtime_cpu_leave(frame);
    context_enter_guest_cpu(frame, guest, record);
    runtime_cpu_enter(frame);
    uc_engine *uc = frame->uc;
    runtime_thread_t *thread = frame->thread;
    const runtime_cpu_state_t *returned = &thread->nx_input->cpu;
    uc_win_x86_state_set(uc, returned);
    runtime_code_written();
    uc->tcg_flush_tlb(uc);
    /* The terminal unwind has no API result; execution_complete consumes its
     * actual target and discards this scope after the HOST handoff returns. */
    if (returned->pc == (gaddr_t)context_exception_boundary)
        return;
    call_return_t result = {.pc = returned->pc, .sp = returned->gpr[4],
        .code64 = (returned->segment[1].flags & (1u << 21)) != 0};
    memcpy(&result.floating, returned->fx + 160, sizeof(result.floating));
    memcpy(result.x87, returned->fx + 32, sizeof(result.x87));
    result.integer = result.code64 ? returned->gpr[0] :
        (uint32_t)returned->gpr[0] | ((uint64_t)(uint32_t)returned->gpr[2] << 32);
    call_return(&frame->calls, &result);
}

static void execute_loop(uc_engine *uc)
{
    runtime_thread_t *thread = runtime_current_thread();
    runtime_frame_t *frame = thread->active;
    runtime_instance_t *win = uc->win;
    for (;;) {
        if (execution_complete(frame))
            return;
        uint64_t version = atomic_load_explicit(&region_version, memory_order_acquire);
        if (version != win->region_version) {
            uc->tcg_flush_tlb(uc);
            win->region_version = version;
        }
        win->exit = RUNTIME_EXIT_NONE;
        uc->vm_start(uc);
        uc->win_exit = false;
        if (execution_complete(frame))
            return;
        switch (win->exit) {
        case RUNTIME_EXIT_NONE:
            return;
        case RUNTIME_EXIT_NATIVE:
        {
            runtime_cpu_state_t input = {0};
            uc_win_x86_state_get(uc, &input);
            call_prepare(&frame->calls, &input, cpu_pc(uc));
            uc_win_x86_state_set(uc, &input);
            native_transfer(frame, &input, NULL);
            break;
        }
        case RUNTIME_EXIT_SYSCALL:
        {
            runtime_cpu_state_t input = {0};
            uc_win_x86_state_get(uc, &input);
            bool code64 = (input.segment[1].flags & (1u << 21)) != 0;
            if (code64 != (win->syscall_gate == RUNTIME_GATE_SYSCALL))
                common_failure_fatal(&(common_failure_t){.operation = "call_prepare_syscall",
                    .status = (uint32_t)RUNTIME_STATUS_NOT_IMPLEMENTED, .reason = "syscall_gate_not_execution_mode",
                    .present = COMMON_FAILURE_PC, .pc = win->syscall_continuation});
            call_prepare_syscall(&frame->calls, &input, win->syscall_continuation, win->syscall_gate);
            uc_win_x86_state_set(uc, &input);
            native_transfer(frame, &input, NULL);
            break;
        }
        case RUNTIME_EXIT_FAULT: {
            runtime_memory_exception_t fault = win->exception;
            fault.address = cpu_pc(uc);
            runtime_cpu_state_t input = {0};
            uc_win_x86_state_get(uc, &input);
            native_transfer(frame, &input, &fault);
            break;
        }
        case RUNTIME_EXIT_EXCEPTION: {
            runtime_memory_exception_t exception = {0};
            runtime_cpu_state_t cpu = {0};
            context_replay_cpu(frame, &win->cpu_fault, &exception, &cpu);
            native_transfer(frame, &cpu, &exception);
            break;
        }
        case RUNTIME_EXIT_REQUEST:
            break;
        }
    }
}

/* Actual public execution scope, called once by uc_emu_start after its setup.
 * Nested hooks retain the upstream CPU semantics; Windows frames stay on the guest stack. */
bool runtime_execute(uc_engine *uc)
{
    runtime_thread_t *thread = runtime_thread_attach();
    runtime_frame_t *outer_active = thread->active;
    runtime_frame_t *outer_resume = thread->resume;
    runtime_frame_t *previous = outer_active != NULL ? outer_active : outer_resume;
    bool pause_threads = outer_active == NULL &&
        !(thread->root != NULL && previous == thread->root && previous->uc == uc);
    CONTEXT host = {0};
    runtime_fields_t previous_sample = thread->nx_input->sample;
#if !defined(_WIN64)
    native_fields64_t previous_sample64 = thread->nx_input->sample64;
#endif
    runtime_frame_t frame = {.thread = thread, .uc = uc,
        .host_context = &host,
        .calls = call_scope_begin(thread->calls, outer_active != NULL)};
    bool own_environment = previous == NULL || previous->uc != uc;
    if (own_environment) {
        thread->nx_input->sample = uc->win->sample;
#if !defined(_WIN64)
        thread->nx_input->sample64 = uc->win->sample64;
#endif
    }
    thread->resume = &frame;
    runtime_cpu_enter(&frame);
    execute_loop(uc);
    uc->win->sample = thread->nx_input->sample;
#if !defined(_WIN64)
    uc->win->sample64 = thread->nx_input->sample64;
#endif
    if (own_environment) {
        thread->nx_input->sample = previous_sample;
#if !defined(_WIN64)
        thread->nx_input->sample64 = previous_sample64;
#endif
    }
    if (outer_active != NULL)
        call_scope_discard(&frame.calls);
    thread->resume = outer_resume;
    runtime_cpu_leave(&frame);
    if (outer_active != NULL)
        runtime_cpu_enter(outer_active);
    return pause_threads;
}

void runtime_cpu_exception(uc_engine *uc, int index, bool is_int, uint64_t start, uint32_t info)
{
    runtime_instance_t *win = uc->win;
#if !defined(_WIN64)
    if (is_int && index == 0x2E) {
        runtime_cpu_state_t state = {0};
        uc_win_x86_state_get(uc, &state);
        if ((state.segment[1].flags & (1u << 21)) == 0) {
            /* CD 2E 的 x86 门帧只用于实际 compatibility mode。 */
            win->exit = RUNTIME_EXIT_SYSCALL;
            win->syscall_continuation = (gaddr_t)start + 2;
            win->syscall_gate = RUNTIME_GATE_INT2E;
            return;
        }
    }
#endif
    runtime_cpu_fault_t *f = &win->cpu_fault;
    f->start = (gaddr_t)start;
    f->kind = RUNTIME_REPLAY_INSN;
    f->disp_offset = 0;
    f->undefined = false;
    f->index = index;
    if (!is_int) {
        switch (index) {
        case X86_EXCP_DB:
            f->kind = RUNTIME_REPLAY_STEP; /* TF 单步：start 为已执行指令的下一条 */
            break;
        case X86_EXCP_ILLOP:
            f->undefined = true;
            if (info & RUNTIME_INSN_VEX)
                f->kind = RUNTIME_REPLAY_ILLEGAL;
            break;
        case X86_EXCP_DIVZ:
        case X86_EXCP_BOUND:
        case X86_EXCP_TSS:
        case X86_EXCP_NOSEG:
        case X86_EXCP_STACK:
        case X86_EXCP_GPF:
            break;
        case X86_EXCP_COPR:
        case X86_EXCP_XM:
            break;
        default:
            /* NMI、#NM、#DF、#PF、#AC、#MC 等：Unicorn 平坦实模型下的 Windows 用户态执行不会产生。 */
            common_failure_fatal(&(common_failure_t){.operation = "runtime_cpu_exception", .status = (uint32_t)index,
                                                     .reason = "cpu_exception_outside_user_mode",
                                                     .present = COMMON_FAILURE_PC, .pc = (gaddr_t)start});
        }
    }
    /* disp 偏移只属于原指令重放；#DB 单步由不恢复现场的 helper 抛出，info 可能为此前恢复留下的值。 */
    if (f->kind == RUNTIME_REPLAY_INSN)
        f->disp_offset = (uint8_t)(info & RUNTIME_INSN_DISP_MASK);
    win->exit = RUNTIME_EXIT_EXCEPTION;
}

void runtime_syscall_exit(uc_engine *uc, uint64_t next_pc, runtime_syscall_gate_t gate)
{
    uc->win->exit = RUNTIME_EXIT_SYSCALL;
    uc->win->syscall_continuation = (gaddr_t)next_pc;
    uc->win->syscall_gate = gate;
}

/* ---------------------------------------------------------------- 真实地址访存 */

int runtime_tlb_page(struct runtime_instance *win, uint64_t page, bool *code_page, bool *redirect)
{
    *redirect = page == TIME_SHARED_PAGE || runtime_teb_page(page);
#if !defined(_WIN64)
    *redirect = *redirect || page > UINTPTR_MAX;
#endif
    MEMORY_BASIC_INFORMATION64 info;
    ZeroMemory(&info, sizeof(info));
    if (common_query_guest(page, &info) != 0)
        return 0;
    DWORD base = info.Protect & 0xFF;
    if (info.State != MEM_COMMIT || (info.Protect & PAGE_GUARD) || base == PAGE_NOACCESS)
        return 0;
    int prot = 1; /* PAGE_READ */
    if (base == PAGE_READWRITE || base == PAGE_WRITECOPY || base == PAGE_EXECUTE_READWRITE ||
        base == PAGE_EXECUTE_WRITECOPY)
        prot |= 2; /* PAGE_WRITE */
    region_info_t region;
    if (region_lookup((gaddr_t)page, &region) && region.current_x)
        prot |= 4; /* PAGE_EXEC */
    *code_page = runtime_code_page_has(win, page);
    return prot;
}

/* ---------------------------------------------------------------- 代码一致性（docs/runtime.md#代码一致性） */

/* 进程级代次的递增部分：任一实例的 SMC 失效、任一线程的 NX 返回、原接口 uc_mem_write 完成后递增。
 * 当前代次为它与 region_version 之和（两者均单调递增），region 发布版本变化因此同样推进代次。 */
static _Atomic(uint64_t) code_generation;

static uint64_t code_generation_now(void)
{
    return atomic_load_explicit(&code_generation, memory_order_acquire) +
           atomic_load_explicit(&region_version, memory_order_acquire);
}

void runtime_code_written(void)
{
    atomic_fetch_add_explicit(&code_generation, 1, memory_order_acq_rel);
}

static size_t code_page_index(const runtime_code_pages_t *set, gaddr_t page)
{
    size_t lo = 0, hi = set->count;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (set->pages[mid].page < page)
            lo = mid + 1;
        else
            hi = mid;
    }
    return lo;
}

void runtime_code_page_add(struct runtime_instance *win, uint64_t page)
{
    runtime_code_pages_t *set = &win->code_pages;
    size_t i = code_page_index(set, (gaddr_t)page);
    if (i == set->count || set->pages[i].page != (gaddr_t)page) {
        if (set->count == set->capacity) {
            size_t capacity = set->capacity ? set->capacity * 2 : 64;
            runtime_code_page_t *pages = common_alloc(capacity * sizeof(runtime_code_page_t));
            memcpy(pages, set->pages, set->count * sizeof(runtime_code_page_t));
            common_free(set->pages);
            set->pages = pages;
            set->capacity = capacity;
        }
        memmove(set->pages + i + 1, set->pages + i, (set->count - i) * sizeof(runtime_code_page_t));
        set->pages[i].page = (gaddr_t)page;
        set->pages[i].copy = common_alloc(g_page_size);
        set->count++;
    }
    /* 页得到第一个翻译块：副本取此刻真实内容（tb_flush 后重新翻译时已在集合内，同样刷新）。 */
    set->pages[i].checked = code_generation_now();
    common_copy_from_guest_required(set->pages[i].copy, page, g_page_size);
}

void runtime_code_page_remove(struct runtime_instance *win, uint64_t page)
{
    runtime_code_pages_t *set = &win->code_pages;
    size_t i = code_page_index(set, (gaddr_t)page);
    if (i == set->count || set->pages[i].page != (gaddr_t)page)
        return;
    common_free(set->pages[i].copy);
    memmove(set->pages + i, set->pages + i + 1, (set->count - i - 1) * sizeof(runtime_code_page_t));
    set->count--;
}

bool runtime_code_page_has(struct runtime_instance *win, uint64_t page)
{
    const runtime_code_pages_t *set = &win->code_pages;
    size_t i = code_page_index(set, (gaddr_t)page);
    return i < set->count && set->pages[i].page == (gaddr_t)page;
}

bool runtime_code_changed(struct runtime_instance *win, uint64_t page)
{
    runtime_code_page_t *entry = &win->code_pages.pages[code_page_index(&win->code_pages, (gaddr_t)page)];
    uint64_t now = code_generation_now();
    if (entry->checked == now)
        return false;
    bool code_page = false, redirect = false;
    if (!(runtime_tlb_page(win, page, &code_page, &redirect) & UC_PROT_EXEC))
        return true;
#if !defined(_WIN64)
    if (page > UINTPTR_MAX) {
        void *current = __builtin_alloca(g_page_size);
        if (!common_observe_read_guest(current, page, g_page_size) ||
            memcmp(current, entry->copy, g_page_size) != 0)
            return true;
        entry->checked = now;
        return false;
    }
#endif
    /* Existing page/X semantics were consumed above; compare the actual in-process bytes. */
    __try {
        if (memcmp((const void *)(uintptr_t)page, entry->copy, g_page_size) != 0)
            return true;
    } __except (GetExceptionCode() == EXCEPTION_ACCESS_VIOLATION || GetExceptionCode() == EXCEPTION_IN_PAGE_ERROR
                    ? EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH) {
        return true; /* Re-translation consumes the actual fetch result. */
    }
    entry->checked = now;
    return false;
}

/* ---------------------------------------------------------------- 原接口访存（docs/region.md#定制内存接口） */

/* uc_vmem_* 的样本视图核对：[address, address+size) 的每页都满足 prot。 */
static uc_err view_check(uint64_t address, size_t size, uint32_t prot)
{
    for (gaddr_t page = (gaddr_t)address & ~(gaddr_t)(g_page_size - 1); page < (gaddr_t)(address + size);
         page += g_page_size) {
        MEMORY_BASIC_INFORMATION64 info;
        ZeroMemory(&info, sizeof(info));
        bool committed = common_query_guest(page, &info) == 0 && info.State == MEM_COMMIT &&
                         (info.Protect & PAGE_GUARD) == 0 && (info.Protect & 0xFF) != PAGE_NOACCESS;
        DWORD base = info.Protect & 0xFF;
        region_info_t region;
        switch (prot) {
        case UC_PROT_READ:
            if (!committed)
                return UC_ERR_READ_PROT;
            break;
        case UC_PROT_WRITE:
            if (!committed || !(base == PAGE_READWRITE || base == PAGE_WRITECOPY || base == PAGE_EXECUTE_READWRITE ||
                                base == PAGE_EXECUTE_WRITECOPY))
                return UC_ERR_WRITE_PROT;
            break;
        case UC_PROT_EXEC:
            if (!committed || !region_lookup(page, &region) || !region.current_x)
                return UC_ERR_FETCH_PROT;
            break;
        }
    }
    return UC_ERR_OK;
}

uc_err runtime_mem_access(uc_engine *uc, uint64_t address, uint32_t prot, void *bytes, size_t size, bool write)
{
    if (prot != 0) {
        uc_err err = view_check(address, size, prot);
        if (err != UC_ERR_OK)
            return err;
    }
    common_errors_t saved = common_errors_save();
    size_t done = 0;
    NTSTATUS status = write ? common_write_guest(address, bytes, size, &done)
                            : common_read_guest(address, bytes, size, &done);
    common_errors_restore(saved);
    if (write)
        runtime_code_written();
    if (status != 0 || done != size)
        return write ? UC_ERR_WRITE_UNMAPPED : UC_ERR_READ_UNMAPPED;
    return UC_ERR_OK;
}

/* ---------------------------------------------------------------- 定制内存接口（docs/region.md#定制内存接口） */

/* A lazy instance has no TLB yet; active instances consume the actual mutation now. */
static void memory_sync(uc_engine *uc)
{
    uint64_t version = atomic_load_explicit(&region_version, memory_order_acquire);
    if (uc->init_done)
        uc->tcg_flush_tlb(uc);
    uc->win->region_version = version;
}

uc_err runtime_mem_map(uc_engine *uc, uint64_t address, uint64_t size, uint32_t perms)
{
    uc_err error = memory_script_map(uc->win, (gaddr_t)address, size, perms);
    memory_sync(uc);
    return error;
}

uc_err runtime_mem_protect(uc_engine *uc, uint64_t address, uint64_t size, uint32_t perms)
{
    DWORD guest = memory_uc_protection(perms);
    common_errors_t saved = common_errors_save();
    ULONG old = 0;
    gaddr_t requested = address;
    uint64_t length = size;
    NTSTATUS status = common_protect_guest(&requested, &length, guest, &old);
    common_errors_restore(saved);
    if (status != 0)
        return UC_ERR_ARG;
    memory_commit_protection((gaddr_t)address, size, guest);
    memory_sync(uc);
    return UC_ERR_OK;
}

uc_err runtime_mem_unmap(uc_engine *uc, uint64_t address, uint64_t size)
{
    uc_err error = memory_script_unmap((gaddr_t)address, size);
    memory_sync(uc);
    return error;
}

uc_err runtime_mem_regions(uc_engine *uc, uc_mem_region **regions, uint32_t *count)
{
    size_t n = 0;
    region_info_t *blocks = region_snapshot(&n);
    /* Caller releases this array through uc_free, using Unicorn's allocator. */
    size_t capacity = n ? n : 1, used = 0;
    uc_mem_region *out = calloc(capacity, sizeof(*out));
    if (out == NULL) {
        common_free(blocks);
        return UC_ERR_NOMEM;
    }
    for (size_t i = 0; i < n; i++) {
        gaddr_t end = blocks[i].base + blocks[i].size;
        for (gaddr_t p = blocks[i].base; p < end;) {
            MEMORY_BASIC_INFORMATION64 info = {0};
            NTSTATUS status = common_query_guest(p, &info);
            if (status != 0)
                common_failure_fatal(&(common_failure_t){.operation = "NtQueryVirtualMemory",
                    .status = (uint32_t)status, .present = COMMON_FAILURE_ADDRESS, .address = p});
            gaddr_t next = info.BaseAddress + info.RegionSize;
            if (next > end)
                next = end;
            DWORD base = info.Protect & 0xFF;
            uint32_t perms = 0;
            if (info.State == MEM_COMMIT && base != PAGE_NOACCESS) {
                perms |= UC_PROT_READ;
                if (base == PAGE_READWRITE || base == PAGE_WRITECOPY || base == PAGE_EXECUTE_READWRITE ||
                    base == PAGE_EXECUTE_WRITECOPY)
                    perms |= UC_PROT_WRITE;
            }
            if (blocks[i].current_x)
                perms |= UC_PROT_EXEC;
            if (used == capacity) {
                capacity *= 2;
                uc_mem_region *grown = realloc(out, capacity * sizeof(*out));
                if (grown == NULL) {
                    free(out);
                    common_free(blocks);
                    return UC_ERR_NOMEM;
                }
                out = grown;
            }
            out[used++] = (uc_mem_region){.begin = p, .end = next - 1, .perms = perms};
            p = next;
        }
    }
    common_free(blocks);
    *regions = out;
    *count = (uint32_t)used;
    return UC_ERR_OK;
}
