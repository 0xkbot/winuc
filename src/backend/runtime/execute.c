#include "backend/handlers/system.h"
#include "backend/handlers/process.h"
#include "backend/handlers/thread.h"
#include "backend/handlers/registry.h"
#include "backend/handlers/device.h"
#include "backend/handlers/volume.h"
#include "backend/handlers/hardware/wbem.h"
#include "backend/handlers/hardware/dxgi.h"
/* 真实 CPU 执行循环、接管实例与真实地址访存；见 docs/runtime/README.md。 */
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
    wbem_init();
    dxgi_init(); /* 第 8 步：各专项登记静态数组，先于 api 初始化 */
#if !defined(_WIN64)
    context_register_native();
    memory_register_native();
    process_register_native();
    system_register_native();
    time_register_native();
    thread_register_native();
    registry_register_native();
    device_register_native();
    volume_register_native();
#endif
    api_init(); /* 第 8 步：先完成两种 ABI 的模块与 handler 绑定。 */
    syscall_init(); /* 第 9 步：服务号表借用已经发布的 binding。 */
    return TRUE;
}

typedef enum runtime_startup_stage {
    STARTUP_TLS,
    STARTUP_ENTRY,
    STARTUP_DLL_RETURN,
    STARTUP_AUTO_READY,
    STARTUP_AUTO_RETURN,
    STARTUP_DONE,
} runtime_startup_stage_t;

typedef struct runtime_startup {
    const PIMAGE_TLS_CALLBACK *callbacks; /* Current PE array, advanced after each return. */
    runtime_frame_t *frame; /* Only the actual outer RUN frame consumes startup stages. */
    HMODULE image;
    gaddr_t entry;
    bool dll;
    bool split_automatic; /* This RUN target's timer must end before automatic execution. */
    CONTEXT *context; /* Borrowed from this instance's startup_storage. */
    gaddr_t original_entry; /* Entry before the current DLL call; consumed at its real return. */
    runtime_startup_stage_t stage;
} runtime_startup_t;

/* ---------------------------------------------------------------- 定制接口：实例 */

uc_err runtime_init(uc_engine *instance, const wchar_t *path, uint64_t base, uc_win_info *info)
{
    InitOnceExecuteOnce(&runtime_once, runtime_backend_init, NULL, NULL);
    common_errors_t saved = common_errors_save();
    runtime_instance_t *win = common_alloc(sizeof(runtime_instance_t));
    INITIAL_TEB guest_stack = {0};
    NTSTATUS status = RtlCreateUserStack(0, 0, 0, g_page_size, 0x10000, &guest_stack);
    if (status != 0) {
        common_failure_record(&(common_failure_t){.operation = "RtlCreateUserStack", .status = (uint32_t)status});
        common_errors_restore(saved);
        common_free(win);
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
    instance->win = win;
    win->calls = call_state_create();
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
    uc_win_info result = {.sp = sp, .return_address = (gaddr_t)context_return_boundary};
    if (path != NULL) {
        bool pe = false;
        uc_err err = loader_image_init(win, path, base, &result, &pe);
        if (err != UC_ERR_OK)
            return err;
        win->image_kind = pe ? RUNTIME_IMAGE_PE : RUNTIME_IMAGE_BINARY;
        if (!pe)
            win->binary_base = result.image_base;
    }
    *info = result;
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
    common_free(win->startup);
    common_free(win->startup_storage);
    call_state_destroy(win->calls);
    memory_script_close(win);
    switch (win->image_kind) {
    case RUNTIME_IMAGE_NONE:
    case RUNTIME_IMAGE_BINARY:
        break;
    case RUNTIME_IMAGE_PE:
        loader_image_detach();
        break;
    }
    if (win->guest_allocation != NULL)
        RtlFreeUserStack(win->guest_allocation);
    runtime_threads_resume(win);
    common_free(win);
}

static void native_owner_release(runtime_instance_t *win)
{
    if (win->native_owner != NULL) {
        common_errors_t saved = common_errors_save();
        CloseHandle(win->native_owner);
        win->native_owner = NULL;
        common_errors_restore(saved);
    }
}

static void native_owner_return(runtime_instance_t *win, const runtime_cpu_state_t *cpu)
{
    if (win->native_owner == NULL ||
        (win->native_entry.call ? cpu->gpr[4] <= win->native_entry.sp : cpu->gpr[4] < win->native_entry.sp) ||
        ((cpu->segment[1].flags & (1u << 21)) != 0) != win->native_entry.code64)
        return;
    MEMORY_BASIC_INFORMATION64 memory = {0};
    NTSTATUS status = common_query_guest(cpu->gpr[4] - 1, &memory);
    if (status != 0)
        common_failure_fatal(&(common_failure_t){.operation = "NtQueryVirtualMemory", .status = (uint32_t)status,
            .reason = "native_return_stack"});
    if (memory.AllocationBase == win->native_stack)
        native_owner_release(win);
}

uc_err runtime_close(uc_engine *uc)
{
    runtime_instance_t *win = uc->win;
    if (win->native_owner == NULL)
        return UC_ERR_OK;
    common_errors_t saved = common_errors_save();
    DWORD ended = WaitForSingleObject(win->native_owner, 0);
    if (ended == WAIT_FAILED)
        common_failure_fatal(&(common_failure_t){.operation = "WaitForSingleObject", .status = GetLastError(),
            .reason = "close_owner"});
    if (ended == WAIT_OBJECT_0) {
        native_owner_release(win);
        common_errors_restore(saved);
        return UC_ERR_OK;
    }
    if (!common_same_object64((uint64_t)win->native_owner,
                             (uint64_t)(intptr_t)GetCurrentThread())) {
        common_errors_restore(saved);
        return UC_ERR_RESOURCE;
    }
    runtime_cpu_state_t cpu = {0};
    uc_win_x86_state_get(uc, &cpu);
    bool code64 = (cpu.segment[1].flags & (1u << 21)) != 0;
    if (code64 != win->native_entry.code64) {
        common_errors_restore(saved);
        return UC_ERR_RESOURCE;
    }
    /* Real Windows unwind abandons the interrupted call and its automatic stages. */
    if (win->startup != NULL)
        win->startup->stage = STARTUP_DONE;
    context_close_prepare(&cpu, &win->native_entry);
    uc_win_x86_state_set(uc, &cpu);
    uc_err error = uc_emu_start(uc, cpu.pc, context_close_boundary(code64), 0, 0);
    bool complete = uc->get_pc(uc) == context_close_boundary(code64);
    common_errors_restore(saved);
    return complete ? UC_ERR_OK : error != UC_ERR_OK ? error : UC_ERR_RESOURCE;
}

/* ---------------------------------------------------------------- CPU 故障事实（docs/exception.md#cpu-故障事实与记录转换） */

/* ntstatus.h 的值；winnt.h 未声明。 */
#define RUNTIME_STATUS_NOT_IMPLEMENTED ((NTSTATUS)0xC0000002L)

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
        runtime_cpu_state_t cpu = {0};
        uc_win_x86_state_get(uc, &cpu);
        native_owner_return(uc->win, &cpu);
        call_scope_discard(&frame->calls);
        uc->set_pc(uc, (gaddr_t)context_return_boundary);
        uc->invalid_error = UC_ERR_EXCEPTION;
        return true;
    }
    if (pc == context_close_boundary(false) || pc == context_close_boundary(true)) {
        call_scope_discard(&frame->calls);
        native_owner_release(uc->win);
        return true;
    }
    bool complete = pc == (gaddr_t)context_return_boundary;
    if (complete && uc->win->native_owner != NULL) {
        runtime_cpu_state_t cpu = {0};
        uc_win_x86_state_get(uc, &cpu);
        native_owner_return(uc->win, &cpu);
    }
    return complete;
}

/* Initialization calls use the existing root call frame. The independent DLL
 * CONTEXT describes its startup entry and argument, not a HOST continuation. */
static void startup_call(uc_engine *uc, gaddr_t target, const uintptr_t arguments[3])
{
    runtime_cpu_state_t cpu = {0};
    uc_win_x86_state_get(uc, &cpu);
    cpu.pc = target;
    cpu.gpr[4] = uc->win->initial_sp;
    uintptr_t *stack = (uintptr_t *)(uintptr_t)cpu.gpr[4];
    stack[0] = (uintptr_t)context_return_boundary;
#if defined(_WIN64)
    cpu.gpr[1] = arguments[0];
    cpu.gpr[2] = arguments[1];
    cpu.gpr[8] = arguments[2];
#else
    memcpy(stack + 1, arguments, 3 * sizeof(uintptr_t));
#endif
    uc_win_x86_state_set(uc, &cpu);
}

static void run_target_call(uc_engine *uc, gaddr_t target,
                            const uint64_t *arguments, size_t count);

static runtime_startup_t *startup_prepare(runtime_instance_t *win)
{
    if (win->startup == NULL)
        win->startup = common_alloc(sizeof(runtime_startup_t));
    *win->startup = (runtime_startup_t){.stage = STARTUP_DONE};
    return win->startup;
}

static CONTEXT *dll_context_prepare(uc_engine *uc, runtime_startup_t *startup)
{
    runtime_instance_t *win = uc->win;
    if (win->startup_storage == NULL)
        win->startup_storage = common_alloc(common_context_storage_size());
    CONTEXT *context = common_context_init(win->startup_storage);
    context_cpu_export(uc, context);
#if defined(_WIN64)
    context->Rip = (uintptr_t)context_return_boundary;
    context->Rsp = win->initial_sp;
    context->Rcx = (uintptr_t)context_return_boundary;
    context->Rdx = (uintptr_t)NtCurrentTeb()->ProcessEnvironmentBlock;
#else
    context->Eip = (uintptr_t)context_return_boundary;
    context->Esp = win->initial_sp;
    context->Eax = (uintptr_t)context_return_boundary;
    context->Ebx = (uintptr_t)NtCurrentTeb()->ProcessEnvironmentBlock;
#endif
    startup->context = context;
    startup->original_entry = (uintptr_t)context_return_boundary;
    return context;
}

static bool startup_next(uc_engine *uc, runtime_startup_t *startup)
{
    for (;;) {
        switch (startup->stage) {
        case STARTUP_TLS:
            if (startup->callbacks != NULL && *startup->callbacks != NULL) {
                gaddr_t target = (uintptr_t)*startup->callbacks++;
                const uintptr_t arguments[3] = {(uintptr_t)startup->image, DLL_PROCESS_ATTACH, 0};
                startup_call(uc, target, arguments);
                return true;
            }
            startup->stage = STARTUP_ENTRY;
            break;
        case STARTUP_ENTRY:
            if (startup->dll && startup->entry != 0) {
                CONTEXT *context = dll_context_prepare(uc, startup);
                const uintptr_t arguments[3] = {(uintptr_t)startup->image, DLL_PROCESS_ATTACH,
                    (uintptr_t)context};
                startup->stage = STARTUP_DLL_RETURN;
                startup_call(uc, startup->entry, arguments);
                return true;
            }
            startup->stage = STARTUP_DONE;
            return false;
        case STARTUP_DLL_RETURN: {
            runtime_cpu_state_t cpu = {0};
            uc_win_x86_state_get(uc, &cpu);
            if ((uint32_t)cpu.gpr[0] == 0) {
                uc->invalid_error = UC_ERR_MAP;
                return false;
            }
#if defined(_WIN64)
            gaddr_t entry = startup->context->Rcx;
            const char *field = "RCX";
#else
            gaddr_t entry = startup->context->Eax;
            const char *field = "EAX";
#endif
            if (entry == startup->original_entry) {
                startup->stage = STARTUP_DONE;
                return false;
            }
            trace_log("异常事件：DllMain 改写启动入口，模块=0x%llx，字段=%s，原入口=0x%llx，新入口=0x%llx",
                (unsigned long long)(uintptr_t)startup->image, field,
                (unsigned long long)startup->original_entry, (unsigned long long)entry);
            startup->stage = STARTUP_AUTO_READY;
            if (startup->split_automatic)
                return false;
            break;
        }
        case STARTUP_AUTO_READY: {
#if defined(_WIN64)
            gaddr_t entry = startup->context->Rcx;
            const uint64_t argument = startup->context->Rdx;
#else
            gaddr_t entry = startup->context->Eax;
            const uint64_t argument = startup->context->Ebx;
#endif
            startup->stage = STARTUP_AUTO_RETURN;
            run_target_call(uc, entry, &argument, 1);
            return true;
        }
        case STARTUP_AUTO_RETURN:
            startup->stage = STARTUP_DONE;
            return false;
        case STARTUP_DONE:
            return false;
        }
    }
}

/* These are integer/pointer machine-word slots. Typed aggregate and floating
 * calls remain under the caller's emu_start register/stack control. */
static void run_target_call(uc_engine *uc, gaddr_t target,
                            const uint64_t *arguments, size_t count)
{
    runtime_cpu_state_t cpu = {0};
    uc_win_x86_state_get(uc, &cpu);
    cpu.pc = target;
    if ((cpu.segment[1].flags & (1u << 21)) != 0) {
        size_t stack_count = count > 4 ? count - 4 : 0;
        size_t stack_bytes = (stack_count * sizeof(uint64_t) + 15) & ~(size_t)15;
        cpu.gpr[4] = uc->win->initial_sp - stack_bytes;
        uint64_t *stack = (uint64_t *)(uintptr_t)cpu.gpr[4];
        stack[0] = (uint64_t)(uintptr_t)context_return_boundary;
        const unsigned registers[4] = {1, 2, 8, 9};
        for (size_t index = 0; index < count; ++index) {
            if (index < 4)
                cpu.gpr[registers[index]] = arguments[index];
            else
                stack[index + 1] = arguments[index];
        }
    } else {
        cpu.gpr[4] = uc->win->initial_sp - count * sizeof(uint32_t);
        uint32_t *stack = (uint32_t *)(uintptr_t)cpu.gpr[4];
        stack[0] = (uint32_t)(uintptr_t)context_return_boundary;
        for (size_t index = 0; index < count; ++index)
            stack[index + 1] = (uint32_t)arguments[index];
    }
    uc_win_x86_state_set(uc, &cpu);
}

uc_err runtime_run(uc_engine *uc, uint64_t entry, const uint64_t *arguments,
                   size_t count, bool init, uint64_t until, uint64_t timeout,
                   int *completed)
{
    *completed = 0;
    /* This first public CPU access also completes Unicorn's lazy initialization. */
    uint32_t eax = 0;
    uc_err error = uc_reg_read(uc, UC_X86_REG_EAX, &eax);
    if (error != UC_ERR_OK)
        return error;
    runtime_instance_t *win = uc->win;
    if (win->startup != NULL)
        win->startup->stage = STARTUP_DONE; /* A fresh RUN abandons the old automatic call. */
    HMODULE image = NULL;
    bool dll = false;
    gaddr_t image_base = 0;
    gaddr_t image_entry = 0;
    const PIMAGE_TLS_CALLBACK *callbacks = NULL;
    switch (win->image_kind) {
    case RUNTIME_IMAGE_NONE:
        break;
    case RUNTIME_IMAGE_BINARY:
        image_base = win->binary_base;
        image_entry = image_base;
        break;
    case RUNTIME_IMAGE_PE:
        image = loader_module();
        image_base = (gaddr_t)(uintptr_t)image;
        break;
    }
    if (image != NULL) {
        const BYTE *base = (const BYTE *)image;
        const IMAGE_NT_HEADERS *nt = (const IMAGE_NT_HEADERS *)(base + ((const IMAGE_DOS_HEADER *)base)->e_lfanew);
        dll = (nt->FileHeader.Characteristics & IMAGE_FILE_DLL) != 0;
        if (nt->OptionalHeader.AddressOfEntryPoint != 0)
            image_entry = (gaddr_t)(uintptr_t)image + nt->OptionalHeader.AddressOfEntryPoint;
        const IMAGE_DATA_DIRECTORY *directory = &nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_TLS];
        if (init && directory->Size != 0)
            callbacks = (const PIMAGE_TLS_CALLBACK *)(uintptr_t)
                ((const IMAGE_TLS_DIRECTORY *)(base + directory->VirtualAddress))->AddressOfCallBacks;
    }
    bool use_exits = uc->use_exits;
    uc->use_exits = false; /* Explicit RUN limits belong to its target call. */
    if (init && image != NULL) {
        runtime_startup_t *startup = startup_prepare(win);
        *startup = (runtime_startup_t){.callbacks = callbacks, .image = image,
            .entry = image_entry, .dll = dll, .stage = STARTUP_TLS};
        if (startup_next(uc, startup))
            error = uc_emu_start(uc, cpu_pc(uc), (gaddr_t)context_return_boundary, 0, 0);
        if (error != UC_ERR_OK || startup->stage != STARTUP_DONE) {
            if (error != UC_ERR_OK)
                startup->stage = STARTUP_DONE;
            uc->use_exits = use_exits;
            return error;
        }
    }
    gaddr_t target = entry != 0 ? image_base + entry
                               : init && dll ? 0 : image_entry;
    if (target != 0) {
        uint64_t default_arguments[3] = {0};
        const uint64_t *target_arguments = arguments;
        size_t target_count = count;
        if (arguments == NULL && image != NULL && target == image_entry) {
            target_arguments = default_arguments;
            if (dll) {
                default_arguments[0] = (uint64_t)(uintptr_t)image;
                default_arguments[1] = DLL_PROCESS_ATTACH;
                runtime_startup_t *startup = startup_prepare(win);
                startup->image = image;
                startup->stage = STARTUP_DLL_RETURN;
                startup->split_automatic = true;
                default_arguments[2] = (uint64_t)(uintptr_t)dll_context_prepare(uc, startup);
                target_count = 3;
            } else {
                default_arguments[0] = (uint64_t)(uintptr_t)NtCurrentTeb()->ProcessEnvironmentBlock;
                target_count = 1;
            }
        }
        run_target_call(uc, target, target_arguments, target_count);
        error = uc_emu_start(uc, target, until, timeout, 0);
        runtime_startup_t *startup = win->startup;
        if (startup != NULL) {
            startup->split_automatic = false;
            if (error == UC_ERR_OK && startup->stage == STARTUP_AUTO_READY) {
                startup_next(uc, startup);
                error = uc_emu_start(uc, cpu_pc(uc), (gaddr_t)context_return_boundary, 0, 0);
            }
        }
        if (error != UC_ERR_OK && startup != NULL)
            startup->stage = STARTUP_DONE;
        *completed = error == UC_ERR_OK && cpu_pc(uc) == (gaddr_t)context_return_boundary &&
            (startup == NULL || startup->stage == STARTUP_DONE);
        if (*completed && dll && target == image_entry && arguments != NULL) {
            uint32_t result = 0;
            error = uc_reg_read(uc, UC_X86_REG_EAX, &result);
            if (error == UC_ERR_OK && result == 0)
                error = UC_ERR_MAP;
            if (error != UC_ERR_OK)
                *completed = 0;
        }
    } else {
        *completed = 1;
    }
    uc->use_exits = use_exits;
    return error;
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
    runtime_instance_t *win = frame->uc->win;
    if (win->native_owner == NULL) {
        common_errors_t saved = common_errors_save();
        HANDLE owner = NULL;
        if (!DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(),
                             &owner, 0, FALSE, DUPLICATE_SAME_ACCESS))
            common_failure_fatal(&(common_failure_t){.operation = "DuplicateHandle", .status = GetLastError(),
                .reason = "native_owner"});
        win->native_owner = owner;
        runtime_native_entry_t *entry = &win->native_entry;
        entry->sp = guest->gpr[4];
        entry->code64 = (guest->segment[1].flags & (1u << 21)) != 0;
        entry->call = record == NULL;
        if (entry->code64) {
            entry->amd64.fault_pc = entry->call ? 0 : guest->pc;
            entry->amd64.rbx = guest->gpr[3];
            entry->amd64.rbp = guest->gpr[5];
            entry->amd64.rsi = guest->gpr[6];
            entry->amd64.rdi = guest->gpr[7];
            entry->amd64.r12 = guest->gpr[12];
            entry->amd64.r13 = guest->gpr[13];
            entry->amd64.r14 = guest->gpr[14];
            entry->amd64.r15 = guest->gpr[15];
        }
#if !defined(_WIN64)
        else {
            entry->seh = (uint32_t)win->sample.exception_list;
        }
#endif
        MEMORY_BASIC_INFORMATION64 memory = {0};
        NTSTATUS status = common_query_guest(entry->sp, &memory);
        if (status != 0)
            common_failure_fatal(&(common_failure_t){.operation = "NtQueryVirtualMemory", .status = (uint32_t)status,
                .reason = "native_stack"});
        win->native_stack = memory.AllocationBase;
        common_errors_restore(saved);
    }
    runtime_cpu_leave(frame);
    context_enter_guest_cpu(frame, guest, record);
    runtime_cpu_enter(frame);
    uc_engine *uc = frame->uc;
    runtime_thread_t *thread = frame->thread;
    const runtime_cpu_state_t *returned = &thread->nx_input->cpu;
    if (returned->pc == context_close_boundary(false) || returned->pc == context_close_boundary(true)) {
        uc->set_pc(uc, returned->pc);
        return;
    }
    uc_win_x86_state_set(uc, returned);
    native_owner_return(win, returned);
    uc->tcg_flush_tlb(uc);
    /* The terminal unwind has no API result; execution_complete consumes its
     * actual target and discards this scope after the HOST handoff returns. */
    if (returned->pc == (gaddr_t)context_exception_boundary)
        return;
    call_return(&frame->calls, returned);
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
            native_transfer(frame, &input, NULL);
            break;
        }
        case RUNTIME_EXIT_SYSCALL:
        {
            runtime_cpu_state_t input = {0};
            uc_win_x86_state_get(uc, &input);
            bool code64 = (input.segment[1].flags & (1u << 21)) != 0;
            if (code64 != (win->syscall_gate == RUNTIME_GATE_SYSCALL))
                common_failure_fatal(&(common_failure_t){.operation = "syscall_prepare",
                    .status = (uint32_t)RUNTIME_STATUS_NOT_IMPLEMENTED, .reason = "syscall_gate_not_execution_mode",
                    .present = COMMON_FAILURE_PC, .pc = win->syscall_continuation});
            gaddr_t arguments = 0;
            const api_binding_t *binding = syscall_prepare(
                &input, win->syscall_continuation, win->syscall_gate, &arguments);
            if (binding != NULL)
                call_log_syscall(&frame->calls, &input, binding, arguments, win->syscall_continuation);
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
            if (runtime_exception_convert(frame, &win->cpu_fault, &exception, &cpu))
                native_transfer(frame, &cpu, &exception);
            else
                uc_win_x86_state_set(uc, &cpu);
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
    runtime_frame_t frame = {.thread = thread, .uc = uc,
        .host_context = &host,
        .calls = call_scope_begin(uc->win->calls, previous != NULL && previous->uc == uc)};
    thread->resume = &frame;
#if !defined(_WIN64)
    thread->nx_input->sample64_target = (uintptr_t)&uc->win->sample64;
#endif
    runtime_cpu_enter(&frame);
    runtime_startup_t *startup = uc->win->startup;
    if (startup != NULL && startup->stage != STARTUP_DONE) {
        if (startup->frame == NULL)
            startup->frame = &frame;
        else
            startup = NULL; /* Nested emu_start retains the original low-level contract. */
    } else {
        startup = NULL;
    }
    for (;;) {
        execute_loop(uc);
        if (startup == NULL || uc->invalid_error != UC_ERR_OK)
            break;
        if (cpu_pc(uc) == (gaddr_t)context_return_boundary) {
            /* A stage return must not erase the current public call's stop budget.
             * A later emu_start begins with fresh UC counters and consumes this return. */
            if (uc->timed_out || (uc->emu_count != 0 && uc->emu_counter >= uc->emu_count))
                break;
            if (!startup_next(uc, startup))
                break;
            uc->stop_request = false;
        } else if (uc->stop_request || uc->win->exit != RUNTIME_EXIT_REQUEST) {
            break;
        }
    }
    if (startup != NULL) {
        startup->frame = NULL;
        if (uc->invalid_error != UC_ERR_OK)
            startup->stage = STARTUP_DONE;
    }
    thread->resume = outer_resume;
#if !defined(_WIN64)
    thread->nx_input->sample64_target = outer_resume != NULL
        ? (uintptr_t)&outer_resume->uc->win->sample64 : 0;
#endif
    runtime_cpu_leave(&frame);
    if (outer_active != NULL)
        runtime_cpu_enter(outer_active);
    gaddr_t pc = cpu_pc(uc);
    return pause_threads && pc != context_close_boundary(false) && pc != context_close_boundary(true);
}

void runtime_cpu_exception(uc_engine *uc, const runtime_exception_facts_t *facts)
{
    runtime_instance_t *win = uc->win;
#if !defined(_WIN64)
    if (facts->software_interrupt && facts->vector == 0x2E) {
        runtime_cpu_state_t state = {0};
        uc_win_x86_state_get(uc, &state);
        if ((state.segment[1].flags & (1u << 21)) == 0) {
            win->exit = RUNTIME_EXIT_SYSCALL;
            win->syscall_continuation = facts->next_pc;
            win->syscall_gate = RUNTIME_GATE_INT2E;
            return;
        }
    }
#endif
    win->cpu_fault = *facts;
    win->exit = RUNTIME_EXIT_EXCEPTION;
}

void runtime_syscall_exit(uc_engine *uc, uint64_t next_pc, runtime_syscall_gate_t gate)
{
    uc->win->exit = RUNTIME_EXIT_SYSCALL;
    uc->win->syscall_continuation = (gaddr_t)next_pc;
    uc->win->syscall_gate = gate;
}

/* ---------------------------------------------------------------- 真实地址访存 */

static int page_permissions(uint64_t page)
{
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
    return prot;
}

int runtime_tlb_page(uint64_t page, bool *redirect)
{
    *redirect = page == TIME_SHARED_PAGE || runtime_teb_page(page);
#if !defined(_WIN64)
    *redirect = *redirect || page > UINTPTR_MAX;
#endif
    return page_permissions(page);
}

/* ---------------------------------------------------------------- 代码一致性（docs/runtime/translation.md#代码一致性） */

bool runtime_code_matches(uint64_t pc,
    const uint8_t *source, size_t size)
{
    if (size == 0)
        return true;
    uint64_t page = pc & ~(uint64_t)(g_page_size - 1);
    uint64_t last = (pc + size - 1) & ~(uint64_t)(g_page_size - 1);
    for (;;) {
        if (!(page_permissions(page) & UC_PROT_EXEC))
            return false;
        if (page == last)
            break;
        page += g_page_size;
    }
#if !defined(_WIN64)
    if (pc + size - 1 > UINTPTR_MAX) {
        void *current = __builtin_alloca(size);
        common_copy_fault_t fault = {0};
        return common_copy_guest((uintptr_t)current, pc, size, &fault) &&
               memcmp(current, source, size) == 0;
    }
#endif
    __try {
        return memcmp((const void *)(uintptr_t)pc, source, size) == 0;
    } __except (GetExceptionCode() == EXCEPTION_ACCESS_VIOLATION || GetExceptionCode() == EXCEPTION_IN_PAGE_ERROR
                    ? EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH) {
        return false;
    }
}

/* ---------------------------------------------------------------- 原接口访存（docs/region.md#接管内存接口） */

/* R/W and region X share one accessibility view for public memory APIs. */
static uint32_t view_perms(const MEMORY_BASIC_INFORMATION64 *info, bool executable)
{
    DWORD base = info->Protect & 0xFF;
    if (info->State != MEM_COMMIT || (info->Protect & PAGE_GUARD) || base == PAGE_NOACCESS)
        return 0;
    uint32_t perms = UC_PROT_READ;
    if (base == PAGE_READWRITE || base == PAGE_WRITECOPY ||
        base == PAGE_EXECUTE_READWRITE || base == PAGE_EXECUTE_WRITECOPY)
        perms |= UC_PROT_WRITE;
    if (executable)
        perms |= UC_PROT_EXEC;
    return perms;
}

static uc_err view_check(uint64_t address, size_t size, uint32_t prot)
{
    for (gaddr_t page = address & ~(gaddr_t)(g_page_size - 1); page < address + size; page += g_page_size) {
        MEMORY_BASIC_INFORMATION64 info = {0};
        region_info_t region = {0};
        bool executable = prot == UC_PROT_EXEC && region_lookup(page, &region) && region.current_x;
        uint32_t available = common_query_guest(page, &info) == 0 ? view_perms(&info, executable) : 0;
        if (available & prot)
            continue;
        switch (prot) {
        case UC_PROT_READ: return UC_ERR_READ_PROT;
        case UC_PROT_WRITE: return UC_ERR_WRITE_PROT;
        case UC_PROT_EXEC: return UC_ERR_FETCH_PROT;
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
    NTSTATUS status = 0;
    while (done < size) {
        MEMORY_BASIC_INFORMATION64 info = {0};
        status = common_query_guest(address + done, &info);
        if (status != 0)
            break;
        uint64_t available = info.BaseAddress + info.RegionSize - (address + done);
        size_t part = available < size - done ? (size_t)available : size - done;
        DWORD base = info.Protect & 0xFF;
        bool writable = base == PAGE_READWRITE || base == PAGE_WRITECOPY ||
            base == PAGE_EXECUTE_READWRITE || base == PAGE_EXECUTE_WRITECOPY;
        bool readable = base != PAGE_NOACCESS && base != PAGE_EXECUTE;
        bool changed = (info.Protect & PAGE_GUARD) != 0 || !(write ? writable : readable);
        gaddr_t changed_address = address + done;
        uint64_t changed_size = part;
        ULONG previous = 0;
        if (changed) {
            DWORD allocation = info.AllocationProtect & 0xFF;
            bool copy_on_write = info.Type == MEM_MAPPED && allocation != PAGE_READWRITE &&
                allocation != PAGE_EXECUTE_READWRITE;
            DWORD access = write ? (copy_on_write ? PAGE_WRITECOPY : PAGE_READWRITE) : PAGE_READONLY;
            status = common_protect_guest(&changed_address, &changed_size, access, &previous);
            if (status != 0)
                break;
        }
        gaddr_t guest = address + done;
        gaddr_t buffer = (uintptr_t)((uint8_t *)bytes + done);
        common_copy_fault_t fault = {0};
        __try {
            if (!common_copy_guest(write ? guest : buffer, write ? buffer : guest, part, &fault))
                status = fault.status;
        } __finally {
            if (changed) {
                ULONG discarded = 0;
                ULONG restore = previous;
                if (memory_has_x(restore))
                    restore |= PAGE_TARGETS_NO_UPDATE;
                NTSTATUS restored = common_protect_guest(&changed_address, &changed_size, restore, &discarded);
                if (restored != 0)
                    common_failure_fatal(&(common_failure_t){.operation = "script_restore_protection",
                        .status = (uint32_t)restored, .present = COMMON_FAILURE_ADDRESS | COMMON_FAILURE_SIZE,
                        .address = changed_address, .size = changed_size});
            }
        }
        if (write && status == 0) {
            const uint64_t flush[17] = {UINT64_MAX, address + done, part};
            status = (NTSTATUS)common_native_call64(g_native_nt.flush, flush);
        }
        if (status != 0)
            break;
        done += part;
    }
    common_errors_restore(saved);
    if (status != 0 || done != size)
        return write ? UC_ERR_WRITE_UNMAPPED : UC_ERR_READ_UNMAPPED;
    return UC_ERR_OK;
}

/* ---------------------------------------------------------------- 定制内存接口（docs/region.md#接管内存接口） */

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
            uint32_t perms = view_perms(&info, blocks[i].current_x);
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
