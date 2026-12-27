#include "context_teb.h"
#include "backend/common/common.h"
#include "backend/common/trace.h"
#include "backend/runtime/context/context.h"
#include "backend/runtime/context/environment.h"
#include "backend/runtime/context/state.h"
#include "backend/runtime/thread.h"
#include "backend/runtime/wow64/context/context.h"

#if defined(_WIN64)
/**
 * @brief 捕获 AMD64 HOST 当前调用帧的 ABI 续行，供 GUEST 交回后消费。
 * @param[out] out 接收续行 PC、SP 及 ABI 所需寄存器的系统 CONTEXT。
 * @return 原调用帧恢复后，true 表示经 Wine NX 原地恢复且仍需安装 HOST TEB 环境。
 */
uintptr_t context_host_capture(CONTEXT *out) __attribute__((returns_twice));
#else
/**
 * @brief 捕获 x86 HOST 当前调用帧的 ABI 续行，供 GUEST 交回后消费。
 * @param[out] out 接收续行 PC、SP 及 ABI 所需寄存器的系统 CONTEXT。
 */
void context_host_capture(CONTEXT *out) __attribute__((returns_twice));
#endif

/**
 * @brief 采集来源端 TEB 保存值，为当前线程建立 HOST 现场槽并发布配对。
 * @param origin 标明当前真实现场属于公开构造的 HOST 或首次 NX 的 GUEST。
 */
void context_env_open(context_env_origin_t origin)
{
    runtime_host_tls_t * tls = &runtime_host_tls_block;
    BYTE * teb = (BYTE *)NtCurrentTeb();
    context_thread_env_t * env = &tls->context;
    bool from_guest = origin == CONTEXT_ENV_ORIGIN_GUEST;
    context_teb_capture(&env->views, from_guest, teb, CONTEXT_NATIVE_TEB, true);
#if !defined(_WIN64)
    if (from_guest) env->views.host_exception_list = UINT32_MAX;
    else env->views.guest_exception_list = UINT32_MAX;
#endif
    env->host_allocation = common_alloc(context_size);
    DWORD length = (DWORD)context_size;
    DWORD flags = context_flags | CONTEXT_FLOATING_POINT | CONTEXT_DEBUG_REGISTERS;
    if (!InitializeContext2(env->host_allocation, flags, &env->host_context, &length, context_xstate))
        trace_failure_fatal("runtime_failure operation=InitializeContext2(HOST) error=%u", (unsigned)GetLastError());
    env->host_context->ContextFlags = 0;
    HANDLE identity = NULL;
    if (!DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(),
        &identity, 0, FALSE, DUPLICATE_SAME_ACCESS)) {
        DWORD error = GetLastError();
        common_free(env->host_allocation);
        trace_failure_fatal("runtime_failure operation=DuplicateHandle(thread) error=%u", (unsigned)error);
    }
    common_host_tls_slot = tls;
    runtime_thread_identity_open(&tls->record, identity, teb);
}

/** @brief 撤销当前线程配对和身份登记，回收其 HOST 现场槽及 WoW64 自有环境。 */
void context_env_close(void)
{
    runtime_host_tls_t * tls = common_thread_tls();
    runtime_thread_identity_close(&tls->record);
#if !defined(_WIN64)
    if (tls->context.wow64) {
        wow64_call_amd64_context_close(tls->context.wow64);
        tls->context.wow64 = 0;
    }
#endif
    common_free(tls->context.host_allocation);
    tls->context.host_allocation = NULL;
    tls->context.host_context = NULL;
    common_host_tls_slot = NULL;
}

/**
 * @brief 在当前真实线程保存来源端环境，安装目标端环境并调用 NtContinue 继续执行。
 * 如果 NtContinue 返回，重新安装来源环境后进入后端致命终止。
 * @param[in,out] env 所属线程的配对环境。
 * @param to_guest true 安装 GUEST，false 安装 HOST。
 * @param[in,out] teb 当前线程的真实 TEB。
 * @param next 由目标 ABI 解释的实际系统 CONTEXT。
 */
static inline __attribute__((always_inline, noreturn)) void context_continue(
    context_thread_env_t *env, bool to_guest, BYTE *teb, CONTEXT *next)
{
    context_teb_transfer(&env->views, to_guest, teb, CONTEXT_NATIVE_TEB, true, true);
    NTSTATUS status = NtContinue(next, FALSE);
    context_teb_restore(&env->views, !to_guest, teb, CONTEXT_NATIVE_TEB, true);
    trace_failure_fatal("runtime_failure operation=NtContinue status=0x%08x", (unsigned)status);
}

/**
 * @brief 保存当前 HOST 调用续行，安装本 ABI 的目标 GUEST 现场并在实际交回时恢复 HOST。
 * @param[in,out] guest_cpu PE32 交接期间借用的 GUEST 数值现场，接收实际交回的有效组。
 * @param target 存活的 HOST 帧持有的 GUEST CONTEXT。
 */
void context_run_guest(runtime_cpu_state_t *guest_cpu, CONTEXT *target)
{
    runtime_host_tls_t *tls = common_thread_tls();
    context_thread_env_t *env = &tls->context;
    CONTEXT *host = env->host_context;
    volatile bool resumed = false;
#if defined(_WIN64)
    uintptr_t nx_resume = context_host_capture(host);
#else
    context_host_capture(host);
#endif
    if (resumed) {
#if defined(_WIN64)
        if (nx_resume == true) {
            /* The system has restored the HOST stack. TEB still describes GUEST. */
            BYTE *teb = tls->record.teb;
            context_teb_transfer(&env->views, false, teb, CONTEXT_NATIVE_TEB, true, true);
        }
#endif
        host->ContextFlags = 0;
#if !defined(_WIN64)
        context_resume_x86_nx(env, guest_cpu);
#endif
        return;
    }
    resumed = true;
#if !defined(_WIN64)
    wow64_call_amd64_context_start_x86(guest_cpu, &env->views, &env->wow64, host);
#else
    (void)guest_cpu;
    host->Rax = false;
#endif
    context_continue(env, true, tls->record.teb, target);
}

/**
 * @brief 为当前线程或已暂停目标切换两端现场和环境。
 * @param thread 目标线程的配对记录，定位真实线程身份及环境。
 * @param[in,out] guest_cpu 要安装的 GUEST 现场，PE32 当前线程实参还用于接收交回的有效组。NULL 选择 HOST 续行。
 */
void context_switch(runtime_thread_record_t *thread, runtime_cpu_state_t *guest_cpu)
{
    runtime_host_tls_t *tls = (runtime_host_tls_t *)((BYTE *)thread - offsetof(runtime_host_tls_t, record));
    bool current = tls == common_thread_tls();
    BYTE *teb = thread->teb;
    context_thread_env_t *env = &tls->context;
    CONTEXT *host = env->host_context;
    bool to_guest = guest_cpu != NULL;
    HANDLE handle = thread->identity_handle;
#if !defined(_WIN64)
    bool amd64_guest = to_guest && (guest_cpu->segment[1].flags & CONTEXT_LONG_CODE);
    if (current && amd64_guest) {
        wow64_call_amd64_context_enter_guest(guest_cpu, &env->views, &env->wow64, host);
        context_resume_x86_nx(env, guest_cpu);
        return;
    }
#else
    const bool amd64_guest = true;
#endif

    CONTEXT *next = host;
    if (to_guest) {
        DWORD flags = context_flags;
        uint64_t debug[6] = {0};
        if (!current) {
            flags |= CONTEXT_FLOATING_POINT | CONTEXT_DEBUG_REGISTERS;
            uc_win_debug_read(thread->uc, amd64_guest, debug);
#if !defined(_WIN64)
            if (!amd64_guest) {
                for (unsigned i = 0; i < 8; ++i) guest_cpu->gpr[i] = (uint32_t)guest_cpu->gpr[i];
                guest_cpu->pc = (uint32_t)guest_cpu->pc;
            }
            if (wow64_call_amd64_context_suspend(handle, &env->views, &env->wow64, teb, amd64_guest, guest_cpu, debug))
                return;
#endif
            host->ContextFlags = flags;
            if (context_xstate && !SetXStateFeaturesMask(host, context_xstate))
                trace_failure_fatal("runtime_failure operation=SetXStateFeaturesMask(HOST) error=%u", (unsigned)GetLastError());
            if (!GetThreadContext(handle, host))
                trace_failure_fatal("runtime_failure operation=GetThreadContext(HOST) error=%u", (unsigned)GetLastError());
        }

        DWORD length = (DWORD)context_size;
        BYTE *storage = __builtin_alloca(length);
        if (!InitializeContext2(storage, flags, &next, &length, context_xstate))
            trace_failure_fatal("runtime_failure operation=InitializeContext2(GUEST) error=%u", (unsigned)GetLastError());
        if (!current && context_xstate && !SetXStateFeaturesMask(next, context_xstate))
            trace_failure_fatal("runtime_failure operation=SetXStateFeaturesMask(GUEST) error=%u", (unsigned)GetLastError());
        context_cpu_write(guest_cpu, next);
        if (current) {
            context_run_guest(guest_cpu, next);
            return;
        }
        next->Dr0 = (uintptr_t)debug[0]; next->Dr1 = (uintptr_t)debug[1];
        next->Dr2 = (uintptr_t)debug[2]; next->Dr3 = (uintptr_t)debug[3];
        next->Dr6 = (uintptr_t)debug[4]; next->Dr7 = (uintptr_t)debug[5];
    }

#if !defined(_WIN64)
    CONTEXT target = {0};
    if (current) {
        if (env->wow64)
            next = (CONTEXT *)wow64_call_amd64_context_prepare_x86_resume(env->wow64, host, &target);
    } else if (!to_guest && wow64_call_amd64_context_resume(handle, env->wow64, teb)) {
        return;
    }
#endif
    if (current) context_continue(env, false, teb, next);
    context_teb_transfer(&env->views, to_guest, teb, CONTEXT_NATIVE_TEB, true, true);
    if (!SetThreadContext(handle, next))
        trace_failure_fatal("runtime_failure operation=SetThreadContext(context) error=%u", (unsigned)GetLastError());
    if (!to_guest) host->ContextFlags = 0;
}

#if !defined(_WIN64)

/**
 * @brief 从 AMD64 首次受管 NX 借用原有线程接入流程。
 * @return 当前配对环境中的 TEB 视图，配对期间有效。
 */
context_teb_views_t *context_wow64_first_thread_open(void)
{
    runtime_host_tls_t *tls = runtime_thread_open(CONTEXT_ENV_ORIGIN_GUEST);
    return &tls->context.views;
}

/**
 * @brief 取得 WoW64 原生往返期间当前借用的 GUEST 数值现场。
 * @param env 供读取跨 ABI 配对地址的线程环境。
 * @return 原 HOST 调用帧借用出的现场，没有进行中的借用时为 NULL。
 */
runtime_cpu_state_t * context_wow64_cpu(const context_thread_env_t * env)
{
    return env->wow64 ? wow64_call_amd64_context_cpu(env->wow64) : NULL;
}

#endif

/** @brief 在首次 NX 的 VEH 外建立 HOST 的实际栈帧及现场，经交接恢复到线程入口。 */
__declspec(noreturn) void context_first_landing(void)
{
    runtime_host_tls_t * tls = runtime_thread_open(CONTEXT_ENV_ORIGIN_GUEST);
    CONTEXT * next = tls->context.host_context;
    context_host_capture(next);
#if defined(_WIN64)
    next->ContextFlags = CONTEXT_CONTROL | CONTEXT_INTEGER;
    next->Rip = (uintptr_t)runtime_thread_entry;
    next->Rsp = (tls->context.views.host.stack_base & ~UINT64_C(15)) - 0x28;
    *(uintptr_t *)(uintptr_t)next->Rsp = 0;
#else
    next->ContextFlags = CONTEXT_CONTROL | CONTEXT_INTEGER;
    next->Eip = (DWORD)(uintptr_t)runtime_thread_entry;
    next->Esp = (DWORD)((tls->context.views.host.stack_base & ~UINT64_C(15)) - 4);
    *(uintptr_t *)(uintptr_t)next->Esp = 0;
#endif
    next->EFlags &= ~0x100u;
    context_switch(&tls->record, NULL);
    __builtin_unreachable();
}

/* Assembly consumes compiler-derived offsets into the same native TLS object. */
const uint32_t context_host_offset = offsetof(runtime_host_tls_t, context.host_context);
const uint32_t context_record_offset = offsetof(runtime_host_tls_t, record);

