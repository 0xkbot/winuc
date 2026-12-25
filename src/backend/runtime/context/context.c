#include "../runtime.h"
#include "context_teb.h"
#if !defined(_WIN64)
#include "backend/runtime/wow64/runtime.h"
#endif

#if defined(_WIN64)
uintptr_t context_host_capture(CONTEXT *out) __attribute__((returns_twice));
#else
void context_host_capture(CONTEXT *out) __attribute__((returns_twice));
#endif

/* Only field moves may run between environment installation and NtContinue. */
static inline __attribute__((always_inline)) void environment_save(context_thread_env_t * env, bool guest, const BYTE * teb)
{
#if defined(_WIN64)
    context_teb_view_save(&env->views, guest, teb, true);
#else
    context_teb_view_save(&env->views, guest, teb, false);
#endif
}

static inline __attribute__((always_inline)) void environment_install(const context_thread_env_t * env, bool guest, BYTE * teb)
{
#if defined(_WIN64)
    context_teb_view_install(&env->views, guest, teb, true);
#else
    context_teb_view_install(&env->views, guest, teb, false);
#endif
}

void context_env_open(context_env_origin_t origin)
{
    runtime_host_tls_t * tls = &runtime_host_tls_block;
    BYTE * teb = (BYTE *)NtCurrentTeb();
    switch (origin) {
    case CONTEXT_ENV_ORIGIN_HOST:
        environment_save(&tls->context, false, teb);
#if !defined(_WIN64)
        tls->context.views.guest_exception_list = UINT32_MAX;
#endif
        break;
    case CONTEXT_ENV_ORIGIN_GUEST:
        environment_save(&tls->context, true, teb);
#if !defined(_WIN64)
        tls->context.views.host_exception_list = UINT32_MAX;
#endif
        break;
    }
    context_thread_env_t * env = &tls->context;
    env->host_allocation = common_alloc(g_context_size);
    DWORD length = (DWORD)g_context_size;
    DWORD flags = g_context_flags | CONTEXT_FLOATING_POINT | CONTEXT_DEBUG_REGISTERS;
    if (!InitializeContext2(env->host_allocation, flags, &env->host_context, &length, g_context_xstate))
        common_failure_fatal("runtime_failure operation=InitializeContext2(HOST) error=%u", (unsigned)GetLastError());
    env->host_context->ContextFlags = 0;
    HANDLE identity = NULL;
    if (!DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(),
        &identity, 0, FALSE, DUPLICATE_SAME_ACCESS)) {
        DWORD error = GetLastError();
        common_free(env->host_allocation);
        common_failure_fatal("runtime_failure operation=DuplicateHandle(thread) error=%u", (unsigned)error);
    }
    common_host_tls_slot = tls;
    runtime_thread_identity_open(&tls->record, identity, teb);
}

void context_env_close(void)
{
    runtime_host_tls_t * tls = common_thread_tls();
    runtime_thread_identity_close(&tls->record);
#if !defined(_WIN64)
    if (tls->context.wow64) {
        wow64_context_close(tls->context.wow64);
        tls->context.wow64 = 0;
    }
#endif
    common_free(tls->context.host_allocation);
    tls->context.host_allocation = NULL;
    tls->context.host_context = NULL;
    common_host_tls_slot = NULL;
}

static inline __attribute__((always_inline, noreturn)) void context_continue(
    context_thread_env_t *env, bool to_guest, BYTE *teb, CONTEXT *next)
{
    environment_save(env, !to_guest, teb);
    environment_install(env, to_guest, teb);
    NTSTATUS status = NtContinue(next, FALSE);
    environment_install(env, !to_guest, teb);
    common_failure_fatal("runtime_failure operation=NtContinue status=0x%08x", (unsigned)status);
}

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
            environment_save(env, true, teb);
            environment_install(env, false, teb);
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
    wow64_context_start_x86(guest_cpu, &env->views, &env->wow64, host);
#else
    (void)guest_cpu;
    host->Rax = false;
#endif
    context_continue(env, true, tls->record.teb, target);
}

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
        wow64_context_run_amd64(guest_cpu, &env->views, &env->wow64, host);
        context_resume_x86_nx(env, guest_cpu);
        return;
    }
#endif

    CONTEXT *next = host;
    if (to_guest) {
        DWORD flags = g_context_flags;
        uint64_t debug[6] = {0};
        if (!current) {
            flags |= CONTEXT_FLOATING_POINT | CONTEXT_DEBUG_REGISTERS;
#if !defined(_WIN64)
            if (amd64_guest)
                context_wow64_debug_read(thread->runtime_thread_uc, debug);
            else
#endif
            {
                const int ids[] = {UC_X86_REG_DR0, UC_X86_REG_DR1, UC_X86_REG_DR2,
                    UC_X86_REG_DR3, UC_X86_REG_DR6, UC_X86_REG_DR7};
                for (unsigned i = 0; i < 6; ++i) runtime_reg_read(thread->runtime_thread_uc, ids[i], &debug[i]);
            }
#if !defined(_WIN64)
            if (!amd64_guest) {
                for (unsigned i = 0; i < 8; ++i) guest_cpu->gpr[i] = (uint32_t)guest_cpu->gpr[i];
                guest_cpu->pc = (uint32_t)guest_cpu->pc;
            }
            if (wow64_context_suspend(handle, &env->views, &env->wow64, teb, amd64_guest, guest_cpu, debug))
                return;
#endif
            host->ContextFlags = flags;
            if (g_context_xstate && !SetXStateFeaturesMask(host, g_context_xstate))
                common_failure_fatal("runtime_failure operation=SetXStateFeaturesMask(HOST) error=%u", (unsigned)GetLastError());
            if (!GetThreadContext(handle, host))
                common_failure_fatal("runtime_failure operation=GetThreadContext(HOST) error=%u", (unsigned)GetLastError());
        }

        DWORD length = (DWORD)g_context_size;
        BYTE *storage = __builtin_alloca(length);
        if (!InitializeContext2(storage, flags, &next, &length, g_context_xstate))
            common_failure_fatal("runtime_failure operation=InitializeContext2(GUEST) error=%u", (unsigned)GetLastError());
        if (!current && g_context_xstate && !SetXStateFeaturesMask(next, g_context_xstate))
            common_failure_fatal("runtime_failure operation=SetXStateFeaturesMask(GUEST) error=%u", (unsigned)GetLastError());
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
            next = (CONTEXT *)wow64_context_prepare_x86_resume(env->wow64, host, &target);
    } else if (!to_guest && wow64_context_resume(handle, env->wow64, teb)) {
        return;
    }
#endif
    if (current) context_continue(env, false, teb, next);
    environment_save(env, !to_guest, teb);
    environment_install(env, to_guest, teb);
    if (!SetThreadContext(handle, next))
        common_failure_fatal("runtime_failure operation=SetThreadContext(context) error=%u", (unsigned)GetLastError());
    if (!to_guest) host->ContextFlags = 0;
}

#if !defined(_WIN64)
context_teb_views_t *context_wow64_first_thread_open(void)
{
    runtime_thread_open();
    runtime_host_tls_t *tls = common_thread_tls();
    return &tls->context.views;
}

runtime_cpu_state_t * context_wow64_cpu(const context_thread_env_t * env)
{
    return env->wow64 ? wow64_context_cpu(env->wow64) : NULL;
}

#endif

__declspec(noreturn) void context_first_landing(void)
{
    runtime_host_tls_t * tls = &runtime_host_tls_block;
    if (!common_host_tls_slot || !tls->record.runtime_thread_uc) runtime_thread_open();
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

