#include "../runtime_int.h"

#if defined(_WIN64)
#define TEB_STACK_BASE 0x08
#define TEB_STACK_LIMIT 0x10
#define TEB_LAST_ERROR 0x68
#define TEB_LAST_STATUS 0x1250
#define TEB_DEALLOCATION_STACK 0x1478
#define TEB_GUARANTEED_STACK 0x1748
#else
#define TEB_STACK_BASE 0x04
#define TEB_STACK_LIMIT 0x08
#define TEB_LAST_ERROR 0x34
#define TEB_LAST_STATUS 0xbf4
#define TEB_DEALLOCATION_STACK 0xe0c
#define TEB_GUARANTEED_STACK 0xf78
#endif

/* Only field moves may run between environment installation and NtContinue. */
static inline __attribute__((always_inline)) void environment_save(context_thread_env_t * env, bool guest, const BYTE * teb)
{
    uintptr_t base = 0, limit = 0, allocation = 0;
    DWORD guarantee = 0, error = 0, status = 0;
    memcpy(&base, teb + TEB_STACK_BASE, sizeof(base));
    memcpy(&limit, teb + TEB_STACK_LIMIT, sizeof(limit));
    memcpy(&allocation, teb + TEB_DEALLOCATION_STACK, sizeof(allocation));
    memcpy(&guarantee, teb + TEB_GUARANTEED_STACK, 4);
    memcpy(&error, teb + TEB_LAST_ERROR, 4);
    memcpy(&status, teb + TEB_LAST_STATUS, 4);
    if (guest) {
        env->guest_stack_base = base; env->guest_stack_limit = limit;
        env->guest_deallocation_stack = allocation; env->guest_guaranteed_stack = guarantee;
        env->guest_last_error = error; env->guest_last_status = status;
    } else {
        env->host_stack_base = base; env->host_stack_limit = limit;
        env->host_deallocation_stack = allocation; env->host_guaranteed_stack = guarantee;
        env->host_last_error = error; env->host_last_status = status;
    }
#if !defined(_WIN64)
    uintptr_t exception_list = 0;
    memcpy(&exception_list, teb, sizeof(exception_list));
    if (guest) env->guest_exception_list = exception_list;
    else env->host_exception_list = exception_list;
#endif
}

static inline __attribute__((always_inline)) void environment_install(const context_thread_env_t * env, bool guest, BYTE * teb)
{
    uintptr_t base = (uintptr_t)(guest ? env->guest_stack_base : env->host_stack_base);
    uintptr_t limit = (uintptr_t)(guest ? env->guest_stack_limit : env->host_stack_limit);
    uintptr_t allocation = (uintptr_t)(guest ? env->guest_deallocation_stack : env->host_deallocation_stack);
    DWORD guarantee = guest ? env->guest_guaranteed_stack : env->host_guaranteed_stack;
    DWORD error = guest ? env->guest_last_error : env->host_last_error;
    DWORD status = guest ? env->guest_last_status : env->host_last_status;
    memcpy(teb + TEB_STACK_BASE, &base, sizeof(base));
    memcpy(teb + TEB_STACK_LIMIT, &limit, sizeof(limit));
    memcpy(teb + TEB_DEALLOCATION_STACK, &allocation, sizeof(allocation));
    memcpy(teb + TEB_GUARANTEED_STACK, &guarantee, 4);
    memcpy(teb + TEB_LAST_ERROR, &error, 4);
    memcpy(teb + TEB_LAST_STATUS, &status, 4);
#if !defined(_WIN64)
    uintptr_t exception_list = (uintptr_t)(guest ? env->guest_exception_list : env->host_exception_list);
    memcpy(teb, &exception_list, sizeof(exception_list));
#endif
}

void context_env_open(context_env_origin_t origin)
{
    runtime_host_tls_t * tls = &runtime_host_tls_block;
    switch (origin) {
    case CONTEXT_ENV_ORIGIN_HOST:
        environment_save(&tls->context, false, (const BYTE *)NtCurrentTeb());
#if !defined(_WIN64)
        tls->context.guest_exception_list = UINT32_MAX;
#endif
        break;
    case CONTEXT_ENV_ORIGIN_GUEST:
        environment_save(&tls->context, true, (const BYTE *)NtCurrentTeb());
#if !defined(_WIN64)
        tls->context.host_exception_list = UINT32_MAX;
#endif
        break;
    }
    runtime_thread_record_t * record = common_alloc(sizeof(*record));
    HANDLE identity = NULL;
    if (!DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(),
        &identity, 0, FALSE, DUPLICATE_SAME_ACCESS)) {
        DWORD error = GetLastError();
        common_free(record);
        common_failure_fatal("runtime_failure operation=DuplicateHandle(thread) error=%u", (unsigned)error);
    }
    record->identity_handle = (uintptr_t)identity;
    tls->record = record;
    common_host_tls_slot = tls;
    AcquireSRWLockExclusive(&thread_index_lock);
    record->next = thread_record_head;
    thread_record_head = record;
    ReleaseSRWLockExclusive(&thread_index_lock);
}

void context_env_close(void)
{
    runtime_host_tls_t * tls = common_thread_tls();
    runtime_thread_record_t * record = tls->record;
    AcquireSRWLockExclusive(&thread_index_lock);
    runtime_thread_record_t ** link = &thread_record_head;
    while (*link != record) link = &(*link)->next;
    *link = record->next;
    ReleaseSRWLockExclusive(&thread_index_lock);
    if (record->suspended_host_allocation) common_free(record->suspended_host_allocation);
    if (!CloseHandle((HANDLE)(uintptr_t)record->identity_handle))
        common_failure_fatal("runtime_failure operation=CloseHandle(thread) error=%u", (unsigned)GetLastError());
    common_free(record);
    tls->record = NULL;
    common_host_tls_slot = NULL;
}

__declspec(noreturn) void context_transfer(bool to_guest, const CONTEXT * next)
{
    runtime_host_tls_t * tls = common_thread_tls();
    context_thread_env_t * env = &tls->context;
    environment_save(env, !to_guest, (const BYTE *)NtCurrentTeb());
    environment_install(env, to_guest, (BYTE *)NtCurrentTeb());
    NTSTATUS status = NtContinue((CONTEXT *)next, FALSE);
    environment_install(env, !to_guest, (BYTE *)NtCurrentTeb());
    common_failure_fatal("runtime_failure operation=NtContinue status=0x%08x", (unsigned)status);
}

__declspec(noreturn) void context_first_landing(void)
{
    runtime_host_tls_t * tls = &runtime_host_tls_block;
    if (!common_host_tls_slot || !tls->record->runtime_thread_uc) runtime_thread_open();
    DWORD length = (DWORD)g_context_size;
    BYTE * storage = __builtin_alloca((size_t)length);
    CONTEXT * next = NULL;
    if (!InitializeContext2(storage, CONTEXT_CONTROL | CONTEXT_INTEGER, &next, &length, 0))
        common_failure_fatal("runtime_failure operation=InitializeContext2(first) error=%u", (unsigned)GetLastError());
    context_host_capture(next);
#if defined(_WIN64)
    next->ContextFlags = CONTEXT_CONTROL | CONTEXT_INTEGER;
    next->Rip = (uintptr_t)runtime_thread_entry;
    next->Rsp = (tls->context.host_stack_base & ~UINT64_C(15)) - 0x28;
    *(uintptr_t *)(uintptr_t)next->Rsp = 0;
#else
    next->ContextFlags = CONTEXT_CONTROL | CONTEXT_INTEGER;
    next->Eip = (DWORD)(uintptr_t)runtime_thread_entry;
    next->Esp = (DWORD)((tls->context.host_stack_base & ~UINT64_C(15)) - 4);
    *(uintptr_t *)(uintptr_t)next->Esp = 0;
#endif
    next->EFlags &= ~0x100u;
    context_transfer(false, next);
}

/* Assembly consumes compiler-derived offsets into the same native TLS object. */
const uint32_t context_host_continuation_offset = offsetof(runtime_host_tls_t, context.context_host_continuation);
const uint32_t context_syscall_gates_offset = offsetof(runtime_host_tls_t, syscall_gates);

/* ThreadBasicInformation uses the native layout of this build. */
typedef struct context_thread_basic_information {
    NTSTATUS exit_status;
    PVOID teb;
    HANDLE process_id, thread_id;
    KAFFINITY affinity;
    LONG priority, base_priority;
} context_thread_basic_information_t;
extern unsigned long _tls_index;
static runtime_host_tls_t * context_thread_target(runtime_thread_record_t *record, BYTE **teb)
{
    context_thread_basic_information_t information = {0};
    NTSTATUS status = NtQueryInformationThread((HANDLE)(uintptr_t)record->identity_handle,
        ThreadBasicInformation, &information, sizeof(information), NULL);
    if (status < 0) common_failure_fatal("runtime_failure operation=NtQueryInformationThread(context) status=0x%08x", (unsigned)status);
    *teb = information.teb;
#if defined(_WIN64)
    const unsigned root_offset = 0x58;
#else
    const unsigned root_offset = 0x2c;
#endif
    BYTE **local_root = NULL, **target_root = NULL;
    memcpy(&local_root, (const BYTE *)NtCurrentTeb() + root_offset, sizeof(local_root));
    memcpy(&target_root, *teb + root_offset, sizeof(target_root));
    uintptr_t offset = (uintptr_t)&runtime_host_tls_block - (uintptr_t)local_root[_tls_index];
    return (runtime_host_tls_t *)(target_root[_tls_index] + offset);
}
void context_thread_suspend(runtime_thread_record_t *record)
{
    BYTE *teb = NULL;
    runtime_host_tls_t *tls = context_thread_target(record, &teb);
    DWORD length = (DWORD)g_context_size;
    BYTE *storage = __builtin_alloca(length);
    CONTEXT *current = NULL;
    DWORD flags = g_context_flags | CONTEXT_FLOATING_POINT | CONTEXT_DEBUG_REGISTERS;
    if (!InitializeContext2(storage, flags, &current, &length, g_context_xstate))
        common_failure_fatal("runtime_failure operation=InitializeContext2(suspend) error=%u", (unsigned)GetLastError());
    if (g_context_xstate && !SetXStateFeaturesMask(current, g_context_xstate))
        common_failure_fatal("runtime_failure operation=SetXStateFeaturesMask(suspend) error=%u", (unsigned)GetLastError());
    HANDLE thread = (HANDLE)(uintptr_t)record->identity_handle;
    if (!GetThreadContext(thread, current))
        common_failure_fatal("runtime_failure operation=GetThreadContext(suspend) error=%u", (unsigned)GetLastError());
#if defined(_WIN64)
    uintptr_t sp = (uintptr_t)current->Rsp;
#else
    uintptr_t sp = current->Esp;
#endif
    if (sp < tls->context.host_deallocation_stack || sp >= tls->context.host_stack_base) return;
    if (!record->suspended_host_allocation) record->suspended_host_allocation = common_alloc(g_context_size);
    length = (DWORD)g_context_size;
    if (!InitializeContext2(record->suspended_host_allocation, flags, &record->suspended_host_context,
        &length, g_context_xstate))
        common_failure_fatal("runtime_failure operation=InitializeContext2(saved HOST) error=%u", (unsigned)GetLastError());
    if (g_context_xstate && !SetXStateFeaturesMask(record->suspended_host_context, g_context_xstate))
        common_failure_fatal("runtime_failure operation=SetXStateFeaturesMask(saved HOST) error=%u", (unsigned)GetLastError());
    if (!CopyContext(record->suspended_host_context, flags, current))
        common_failure_fatal("runtime_failure operation=CopyContext(saved HOST) error=%u", (unsigned)GetLastError());
    environment_save(&tls->context, false, teb);
    context_guest_export(record->runtime_thread_uc, current);
    const int ids[] = {UC_X86_REG_DR0, UC_X86_REG_DR1, UC_X86_REG_DR2, UC_X86_REG_DR3, UC_X86_REG_DR6, UC_X86_REG_DR7};
    uint64_t debug[6] = {0};
    for (unsigned i = 0; i < 6; ++i) {
        uc_err error = uc_reg_read(record->runtime_thread_uc, ids[i], &debug[i]);
        if (error != UC_ERR_OK) common_failure_fatal("runtime_failure operation=uc_reg_read(suspend debug) error=%u", (unsigned)error);
    }
    current->Dr0 = (uintptr_t)debug[0]; current->Dr1 = (uintptr_t)debug[1];
    current->Dr2 = (uintptr_t)debug[2]; current->Dr3 = (uintptr_t)debug[3];
    current->Dr6 = (uintptr_t)debug[4]; current->Dr7 = (uintptr_t)debug[5];
    environment_install(&tls->context, true, teb);
    if (!SetThreadContext(thread, current))
        common_failure_fatal("runtime_failure operation=SetThreadContext(suspend GUEST) error=%u", (unsigned)GetLastError());
}
void context_thread_resume(runtime_thread_record_t *record)
{
    if (!record->suspended_host_context || !record->suspended_host_context->ContextFlags) return;
    BYTE *teb = NULL;
    runtime_host_tls_t *tls = context_thread_target(record, &teb);
    environment_install(&tls->context, false, teb);
    if (!SetThreadContext((HANDLE)(uintptr_t)record->identity_handle, record->suspended_host_context))
        common_failure_fatal("runtime_failure operation=SetThreadContext(resume HOST) error=%u", (unsigned)GetLastError());
    record->suspended_host_context->ContextFlags = 0;
}
