#include "qemu/osdep.h"
#include "backend/runtime/handler/hardware/hardware.h"
#include "uc_priv.h"
#include "loader.h"
#include "backend/runtime/runtime.h"

static INIT_ONCE loader_once = INIT_ONCE_STATIC_INIT;

static BOOL CALLBACK loader_backend_init(PINIT_ONCE once, PVOID parameter, PVOID * context)
{
    common_init();
    trace_init();
    common_platform_init();
    region_init();
    context_init();
    runtime_exception_init();
    system_init();
    time_init();
    hardware_init();
    process_init();
    api_init();
#if !defined(_WIN64)
    context_wow64_init();
#endif
    return TRUE;
}

uc_err loader_init(uc_engine * uc, const wchar_t * path, uint64_t base, uc_win_info * info,
    const wchar_t *const *modules, size_t module_count)
{
    InitOnceExecuteOnce(&loader_once, loader_backend_init, NULL, NULL);
    uc_err error = runtime_init(uc);
    if (error != UC_ERR_OK) return error;
    api_monitor_modules(modules, module_count);
    uc_win_info loaded = {0};
    if (path) {
        error = loader_image_init(uc, path, base, &loaded, module_count != 0);
        if (error != UC_ERR_OK) return error;
    }
    uc->win_image_base = loaded.image_base;
    uc->win_entry = loaded.entry;
    *info = loaded;
    return UC_ERR_OK;
}

static uintptr_t loader_call(uc_engine *uc, uintptr_t target,
    const uintptr_t *arguments, size_t count)
{
    CONTEXT capture = {0};
    struct {
        XSAVE_AREA state;
        BYTE ymm_high[256];
    } __attribute__((aligned(64))) floating = {0};
    uint32_t avx = (uint32_t)(g_context_xstate & XSTATE_MASK_AVX);
    uintptr_t result = loader_invoke(target, arguments, count, &capture, &floating, avx);

    runtime_cpu_state_t cpu = {0};
    uc_win_cpu_state_get(uc, &cpu);
#if defined(_WIN64)
    memcpy(&capture.FltSave, &floating.state.LegacyState, sizeof(capture.FltSave));
    capture.MxCsr = capture.FltSave.MxCsr;
    const size_t avx_bytes = sizeof(cpu.ymmh);
#else
    memcpy(capture.ExtendedRegisters, &floating.state.LegacyState, sizeof(capture.ExtendedRegisters));
    const size_t avx_bytes = 8 * 16;
#endif
    context_cpu_read(&cpu, &capture, capture.ContextFlags, 0);
    if (avx) {
        if (floating.state.Header.Mask & XSTATE_MASK_AVX)
            memcpy(cpu.ymmh, floating.ymm_high, avx_bytes);
        else
            memset(cpu.ymmh, 0, avx_bytes);
    }
    uc_win_cpu_state_set(uc, &cpu);
    return result;
}

static bool loader_dll_start(uc_engine * uc, uintptr_t entry, bool requested)
{
    DWORD length = (DWORD)g_context_size;
    BYTE * storage = __builtin_alloca(length);
    CONTEXT * startup = NULL;
    if (!InitializeContext2(storage, g_context_flags, &startup, &length, g_context_xstate))
        common_failure_fatal("runtime_failure operation=InitializeContext2(DllMain) error=%u", (unsigned)GetLastError());
    if ((g_context_flags & CONTEXT_XSTATE) == CONTEXT_XSTATE
        && !SetXStateFeaturesMask(startup, g_context_xstate))
        common_failure_fatal("runtime_failure operation=SetXStateFeaturesMask(DllMain) error=%u", (unsigned)GetLastError());
    context_guest_export(uc, startup);
    uintptr_t continuation = (uintptr_t)&&dll_returned;
#if defined(_WIN64)
    startup->Rcx = continuation;
    startup->Rdx = (uintptr_t)NtCurrentTeb()->ProcessEnvironmentBlock;
#else
    startup->Eax = (DWORD)continuation;
    startup->Ebx = (DWORD)(uintptr_t)NtCurrentTeb()->ProcessEnvironmentBlock;
#endif
    uintptr_t arguments[] = {(uintptr_t)uc->win_image_base, DLL_PROCESS_ATTACH, (uintptr_t)startup};
    uintptr_t result = requested ? loader_call(uc, entry, arguments, 3)
        : loader_invoke(entry, arguments, 3, NULL, NULL, 0);
dll_returned:
    if (requested) uc_win_run_target(uc, 0, 0);
    if (!(BOOL)result) return false;
#if defined(_WIN64)
    uintptr_t target = (uintptr_t)startup->Rcx, parameter = (uintptr_t)startup->Rdx;
    const char * field = "RCX";
#else
    uintptr_t target = (uintptr_t)startup->Eax, parameter = (uintptr_t)startup->Ebx;
    const char * field = "EAX";
#endif
    if (target != continuation) {
        trace_log("异常事件：DllMain 改写启动入口，模块=0x%llx，字段=%s，原入口=0x%llx，新入口=0x%llx",
            (unsigned long long)uc->win_image_base, field,
            (unsigned long long)continuation, (unsigned long long)target);
        if (requested) loader_call(uc, target, &parameter, 1);
        else loader_invoke(target, &parameter, 1, NULL, NULL, 0);
    }
    return true;
}

static void loader_guest_start(uc_engine * uc, uintptr_t target,
    const uint64_t * arguments, size_t count, bool init, uint64_t until, uint64_t timeout)
{
    uintptr_t * copied = NULL;
    if (arguments) {
        copied = __builtin_alloca((count + 1) * sizeof(uintptr_t));
        for (size_t i = 0; i < count; ++i) copied[i] = (uintptr_t)arguments[i];
    }
    bool pe = uc->win_image_kind == UC_WIN_IMAGE_PE_EXE || uc->win_image_kind == UC_WIN_IMAGE_PE_DLL;
    bool dll = uc->win_image_kind == UC_WIN_IMAGE_PE_DLL;
    uc_err error = UC_ERR_OK;
    if (pe && init) {
        loader_image_tls_notify((uintptr_t)uc->win_image_base, DLL_PROCESS_ATTACH, NULL);
        if (dll && uc->win_entry && !loader_dll_start(uc, (uintptr_t)uc->win_entry, false))
            error = UC_ERR_MAP;
    }
    if (error == UC_ERR_OK && target) {
        uc_win_run_target(uc, until, timeout);
        if (dll && target == (uintptr_t)uc->win_entry && !copied) {
            if (!loader_dll_start(uc, target, true)) error = UC_ERR_MAP;
        } else {
            if (!copied && uc->win_image_kind == UC_WIN_IMAGE_PE_EXE && target == uc->win_entry) {
                uintptr_t peb = (uintptr_t)NtCurrentTeb()->ProcessEnvironmentBlock;
                loader_call(uc, target, &peb, 1);
            } else {
                loader_call(uc, target, copied, copied ? count : 0);
            }
            uc_win_run_target(uc, 0, 0);
        }
    }
    /* loader_call has already imported the actual ABI return state into Uc. */
    uc->invalid_error = error;
    uc->emulation_done = true;
    runtime_host_tls_t *tls = common_thread_tls();
    context_switch(&tls->record, NULL);
    __builtin_unreachable();
}

static uc_err loader_execute(uc_engine *uc, uintptr_t target, const uint64_t *arguments,
    size_t count, bool init, uint64_t until, uint64_t timeout)
{
    uc_err error = UC_ERR_OK;
    /* 原寄存器入口建立 Unicorn 的延迟 CPU，随后才可直接访问其现场。 */
#if defined(_WIN64)
    uint64_t pc = 0;
    error = uc_reg_read(uc, UC_X86_REG_RIP, &pc);
#else
    uint32_t pc = 0;
    error = uc_reg_read(uc, UC_X86_REG_EIP, &pc);
#endif
    if (error != UC_ERR_OK) return error;
    runtime_host_tls_t * tls = common_thread_tls();
    uintptr_t sp = (uintptr_t)tls->context.views.guest.stack_base - 0x100;
    uc_win_run_code_segment(uc);
    runtime_cpu_state_t cpu = {0};
    uc_win_cpu_state_get(uc, &cpu);
    cpu.pc = (uintptr_t)loader_guest_start;
#if defined(_WIN64)
    sp = (sp & ~(uintptr_t)15) - 0x48;
    uintptr_t * frame = (uintptr_t *)sp;
    memset(frame, 0, 0x48);
    cpu.gpr[1] = (uintptr_t)uc;
    cpu.gpr[2] = target;
    cpu.gpr[8] = (uintptr_t)arguments;
    cpu.gpr[9] = count;
    frame[5] = init;
    frame[6] = (uintptr_t)until;
    frame[7] = (uintptr_t)timeout;
#else
    sp = (sp & ~(uintptr_t)15) - 40;
    uintptr_t * frame = (uintptr_t *)sp;
    frame[0] = 0;
    frame[1] = (uintptr_t)uc;
    frame[2] = target;
    frame[3] = (uintptr_t)arguments;
    frame[4] = (uintptr_t)count;
    frame[5] = init;
    frame[6] = (uintptr_t)until;
    frame[7] = (uintptr_t)(until >> 32);
    frame[8] = (uintptr_t)timeout;
    frame[9] = (uintptr_t)(timeout >> 32);
#endif
    cpu.gpr[4] = sp;
    uc_win_cpu_state_set(uc, &cpu);
    bool use_exits = uc->use_exits;
    uc->use_exits = false;
    uc->win_run = true;
    __try {
        error = uc_emu_start_internal(uc, cpu.pc, 0, 0, 0);
    } __finally {
        uc->win_run = false;
        uc->use_exits = use_exits;
    }
    return error;
}

uc_err loader_call_guest(uc_engine *uc, uintptr_t target, const uint64_t *arguments,
    size_t count, uintptr_t *result)
{
    uc_err error = loader_execute(uc, target, arguments, count, false, 0, 0);
    if (error != UC_ERR_OK) return error;
    runtime_cpu_state_t cpu = {0};
    uc_win_cpu_state_get(uc, &cpu);
    *result = (uintptr_t)cpu.gpr[0];
    return UC_ERR_OK;
}

uc_err loader_run(uc_engine * uc, uint64_t entry, const uint64_t * arguments,
    size_t count, bool init, uint64_t until, uint64_t timeout, int * completed)
{
    *completed = 0;
    uc->win_run_target_ns = 0;
    uintptr_t target = (uintptr_t)(entry ? uc->win_image_base + entry : uc->win_entry);
    bool pe = uc->win_image_kind == UC_WIN_IMAGE_PE_EXE || uc->win_image_kind == UC_WIN_IMAGE_PE_DLL;
    if (!entry && init && uc->win_image_kind == UC_WIN_IMAGE_PE_DLL) target = 0;
    if (target || (init && pe)) {
        uc_err error = loader_execute(uc, target, arguments, count, init, until, timeout);
        if (error != UC_ERR_OK || uc->stop_request) return error;
    }
    uc->timed_out = !runtime_thread_wait(timeout, uc->win_run_target_ns);
    *completed = !uc->timed_out;
    return UC_ERR_OK;
}

void loader_close(uc_engine * uc)
{
    loader_image_detach(uc);
    runtime_close(uc);
}
