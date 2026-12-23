#include "../runtime.h"

#if defined(WINUC_WOW64)
#define CONTEXT_TLS_BLOCK() (&runtime_host_tls_block)
#define CONTEXT_RECORD_IDENTITY(record) ((record)->identity_handle)
extern void wow64_context_env_prepare(void);
extern void wow64_context_env_open(context_env_origin_t origin);
extern void wow64_context_env_close(void);
#else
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

#if defined(WINUC_WOW64_NATIVE)
__declspec(dllimport) NTSTATUS NTAPI NtQueryInformationThread(HANDLE, THREADINFOCLASS, void *, ULONG, ULONG *);
static runtime_host_tls_t *context_tls_block(void)
{
    const BYTE *teb64 = (const BYTE *)NtCurrentTeb();
    int32_t displacement = 0;
    memcpy(&displacement, teb64 + 0x180c, sizeof(displacement));
    const BYTE *teb32 = teb64 + displacement;
    uint32_t root = 0, block = 0;
    memcpy(&root, teb32 + 0x2c, sizeof(root));
    memcpy(&block, (const BYTE *)(uintptr_t)root + common_tls_module_index * 4, sizeof(block));
    return (runtime_host_tls_t *)(uintptr_t)(block + runtime_tls_block_offset);
}
static context_thread_env_t *context_tls_env(const runtime_host_tls_t *tls)
{
    uint32_t address = 0;
    memcpy(&address, (const BYTE *)tls + runtime_tls_context_offset, sizeof(address));
    return (context_thread_env_t *)(uintptr_t)address;
}
static runtime_thread_record_t *context_tls_record(const runtime_host_tls_t *tls)
{
    uint32_t address = 0;
    memcpy(&address, (const BYTE *)tls + runtime_tls_record_offset, sizeof(address));
    return (runtime_thread_record_t *)(uintptr_t)address;
}
static uint64_t context_record_identity(const runtime_thread_record_t *record)
{
    uint64_t value = 0;
    memcpy(&value, (const BYTE *)record + runtime_record_identity_offset, sizeof(value));
    return value;
}
static uc_engine *context_record_uc(const runtime_thread_record_t *record)
{
    uint32_t address = 0;
    memcpy(&address, (const BYTE *)record + runtime_record_uc_offset, sizeof(address));
    return (uc_engine *)(uintptr_t)address;
}
#define CONTEXT_TLS_BLOCK() context_tls_block()
#define CONTEXT_TLS_ENV(tls) context_tls_env(tls)
#define CONTEXT_TLS_RECORD(tls) context_tls_record(tls)
#define CONTEXT_RECORD_IDENTITY(record) context_record_identity(record)
#define CONTEXT_RECORD_UC(record) context_record_uc(record)
#else
#define CONTEXT_TLS_BLOCK() (&runtime_host_tls_block)
#define CONTEXT_TLS_ENV(tls) ((tls)->context)
#define CONTEXT_TLS_RECORD(tls) ((tls)->record)
#define CONTEXT_RECORD_IDENTITY(record) ((record)->identity_handle)
#define CONTEXT_RECORD_UC(record) ((record)->runtime_thread_uc)
#endif

/* Only field moves may run between environment installation and NtContinue. */
static inline __attribute__((always_inline)) void environment_save(context_thread_env_t * env, bool guest, const BYTE * teb)
{
#if defined(WINUC_WOW64_NATIVE)
    context_teb64_values_t *v64 = guest ? &env->guest_teb64 : &env->host_teb64;
    context_teb32_values_t *v32 = guest ? &env->guest_teb32 : &env->host_teb32;
    int32_t displacement = 0;
    memcpy(&displacement, teb + 0x180c, sizeof(displacement));
    const BYTE *teb32 = teb + displacement;
    memcpy(&v64->stack_base, teb + 0x08, 8);
    memcpy(&v64->stack_limit, teb + 0x10, 8);
    memcpy(&v64->deallocation_stack, teb + 0x1478, 8);
    memcpy(&v64->guaranteed_stack, teb + 0x1748, 4);
    memcpy(&v64->last_error, teb + 0x68, 4);
    memcpy(&v64->last_status, teb + 0x1250, 4);
    memcpy(&v32->stack_base, teb32 + 0x04, 4);
    memcpy(&v32->stack_limit, teb32 + 0x08, 4);
    memcpy(&v32->deallocation_stack, teb32 + 0xe0c, 4);
    memcpy(&v32->guaranteed_stack, teb32 + 0xf78, 4);
    memcpy(&v32->last_error, teb32 + 0x34, 4);
    memcpy(&v32->last_status, teb32 + 0xbf4, 4);
    memcpy(&v32->exception_list, teb32, 4);
#else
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
#endif
}

static inline __attribute__((always_inline)) void environment_install(const context_thread_env_t * env, bool guest, BYTE * teb)
{
#if defined(WINUC_WOW64_NATIVE)
    const context_teb64_values_t *v64 = guest ? &env->guest_teb64 : &env->host_teb64;
    const context_teb32_values_t *v32 = guest ? &env->guest_teb32 : &env->host_teb32;
    int32_t displacement = 0;
    memcpy(&displacement, teb + 0x180c, sizeof(displacement));
    BYTE *teb32 = teb + displacement;
    memcpy(teb + 0x08, &v64->stack_base, 8);
    memcpy(teb + 0x10, &v64->stack_limit, 8);
    memcpy(teb + 0x1478, &v64->deallocation_stack, 8);
    memcpy(teb + 0x1748, &v64->guaranteed_stack, 4);
    memcpy(teb + 0x68, &v64->last_error, 4);
    memcpy(teb + 0x1250, &v64->last_status, 4);
    memcpy(teb32 + 0x04, &v32->stack_base, 4);
    memcpy(teb32 + 0x08, &v32->stack_limit, 4);
    memcpy(teb32 + 0xe0c, &v32->deallocation_stack, 4);
    memcpy(teb32 + 0xf78, &v32->guaranteed_stack, 4);
    memcpy(teb32 + 0x34, &v32->last_error, 4);
    memcpy(teb32 + 0xbf4, &v32->last_status, 4);
    memcpy(teb32, &v32->exception_list, 4);
#else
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
#endif
}

#endif

void context_env_prepare(void)
{
#if defined(WINUC_WOW64)
    wow64_context_env_prepare();
#else
    runtime_host_tls_t *tls = CONTEXT_TLS_BLOCK();
#if defined(WINUC_WOW64_NATIVE)
    if (CONTEXT_TLS_ENV(tls)) return;
#else
    if (tls->context) return;
#endif
    context_thread_env_t *env = common_shared_alloc(sizeof(*env));
#if defined(WINUC_WOW64_NATIVE)
    uint32_t env_address = (uint32_t)(uintptr_t)env;
    memcpy((BYTE *)tls + runtime_tls_context_offset, &env_address, sizeof(env_address));
#else
    tls->context = env;
#endif
#if defined(WINUC_WOW64_NATIVE)
    __declspec(dllimport) NTSTATUS NTAPI RtlInitializeExtendedContext2(void *, DWORD, void **, uint64_t);
    __declspec(dllimport) CONTEXT *NTAPI RtlLocateLegacyContext(void *, DWORD *);
    DWORD flags = g_context_flags | CONTEXT_FLOATING_POINT | CONTEXT_DEBUG_REGISTERS;
    void *extended = NULL;
    DWORD length = 0;
    env->host_allocation = common_shared_alloc(g_context_size);
    NTSTATUS status = RtlInitializeExtendedContext2(env->host_allocation, flags, &extended, g_context_xstate);
    if (status < 0) common_failure_fatal("runtime_failure operation=RtlInitializeExtendedContext2(HOST) status=0x%08x", (unsigned)status);
    env->host_context = RtlLocateLegacyContext(extended, &length);
    env->host_context->ContextFlags = 0;
    env->guest_allocation = common_shared_alloc(g_context_size);
    status = RtlInitializeExtendedContext2(env->guest_allocation, flags, &extended, g_context_xstate);
    if (status < 0) common_failure_fatal("runtime_failure operation=RtlInitializeExtendedContext2(GUEST) status=0x%08x", (unsigned)status);
    env->guest_context = RtlLocateLegacyContext(extended, &length);
#else
    env->host_allocation = common_shared_alloc(g_context_size);
    DWORD length = (DWORD)g_context_size;
    DWORD flags = g_context_flags | CONTEXT_FLOATING_POINT | CONTEXT_DEBUG_REGISTERS;
    if (!InitializeContext2(env->host_allocation, flags, &env->host_context, &length, g_context_xstate))
        common_failure_fatal("runtime_failure operation=InitializeContext2(HOST) error=%u", (unsigned)GetLastError());
    env->host_context->ContextFlags = 0;
    env->guest_allocation = common_shared_alloc(g_context_size);
    length = (DWORD)g_context_size;
    if (!InitializeContext2(env->guest_allocation, flags, &env->guest_context, &length, g_context_xstate))
        common_failure_fatal("runtime_failure operation=InitializeContext2(GUEST) error=%u", (unsigned)GetLastError());
#endif
#endif
}

void context_env_open(context_env_origin_t origin)
{
#if !defined(WINUC_WOW64)
    runtime_host_tls_t * tls = CONTEXT_TLS_BLOCK();
#endif
#if defined(WINUC_WOW64)
    wow64_context_env_open(origin);
#else
    switch (origin) {
    case CONTEXT_ENV_ORIGIN_HOST:
        environment_save(CONTEXT_TLS_ENV(tls), false, (const BYTE *)NtCurrentTeb());
#if defined(WINUC_WOW64_NATIVE)
        CONTEXT_TLS_ENV(tls)->guest_teb32.exception_list = UINT32_MAX;
#elif !defined(_WIN64)
        tls->context->guest_exception_list = UINT32_MAX;
#endif
        break;
    case CONTEXT_ENV_ORIGIN_GUEST:
        environment_save(CONTEXT_TLS_ENV(tls), true, (const BYTE *)NtCurrentTeb());
#if defined(WINUC_WOW64_NATIVE)
        CONTEXT_TLS_ENV(tls)->host_teb32.exception_list = UINT32_MAX;
#elif !defined(_WIN64)
        tls->context->host_exception_list = UINT32_MAX;
#endif
        break;
    }
#endif
#if defined(WINUC_WOW64_NATIVE)
    __declspec(dllimport) NTSTATUS NTAPI NtDuplicateObject(HANDLE, HANDLE, HANDLE, HANDLE *, ACCESS_MASK, ULONG, ULONG);
    runtime_thread_record_t *record = common_shared_alloc(runtime_record_size);
    HANDLE identity = NULL;
    NTSTATUS status = NtDuplicateObject((HANDLE)(intptr_t)-1, (HANDLE)(intptr_t)-2,
        (HANDLE)(intptr_t)-1, &identity, 0, 0, DUPLICATE_SAME_ACCESS);
    if (status < 0) {
        common_shared_free(record);
        common_failure_fatal("runtime_failure operation=NtDuplicateObject(thread) status=0x%08x", (unsigned)status);
    }
    uint64_t identity_value = (uintptr_t)identity;
    memcpy((BYTE *)record + runtime_record_identity_offset, &identity_value, 8);
    uint32_t record_address = (uint32_t)(uintptr_t)record;
    memcpy((BYTE *)tls + runtime_tls_record_offset, &record_address, 4);
    uint32_t tls_address = (uint32_t)(uintptr_t)tls;
    memcpy((BYTE *)tls + (ptrdiff_t)common_tls_slot_offset - runtime_tls_block_offset, &tls_address, 4);
    common_leaf_acquire(&thread_index_lock);
    uint32_t head = 0;
    memcpy(&head, &thread_record_head, 4);
    memcpy((BYTE *)record + runtime_record_next_offset, &head, 4);
    memcpy(&thread_record_head, &record_address, 4);
    common_leaf_release(&thread_index_lock);
#elif !defined(WINUC_WOW64)
    runtime_thread_record_t * record = common_shared_alloc(sizeof(*record));
    HANDLE identity = NULL;
    if (!DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(),
        &identity, 0, FALSE, DUPLICATE_SAME_ACCESS)) {
        DWORD error = GetLastError();
        common_shared_free(record);
        common_failure_fatal("runtime_failure operation=DuplicateHandle(thread) error=%u", (unsigned)error);
    }
    record->identity_handle = (uintptr_t)identity;
    tls->record = record;
    common_host_tls_slot = tls;
    common_leaf_acquire(&thread_index_lock);
    record->next = thread_record_head;
    thread_record_head = record;
    common_leaf_release(&thread_index_lock);
#endif
}

void context_env_close(void)
{
#if !defined(WINUC_WOW64)
    runtime_host_tls_t * tls = CONTEXT_TLS_BLOCK();
#endif
#if defined(WINUC_WOW64_NATIVE)
    __declspec(dllimport) NTSTATUS NTAPI NtClose(HANDLE);
    runtime_thread_record_t *record = CONTEXT_TLS_RECORD(tls);
    uint32_t address = (uint32_t)(uintptr_t)record;
    common_leaf_acquire(&thread_index_lock);
    BYTE *link = (BYTE *)&thread_record_head;
    uint32_t candidate = 0;
    memcpy(&candidate, link, 4);
    while (candidate != address) {
        link = (BYTE *)(uintptr_t)candidate + runtime_record_next_offset;
        memcpy(&candidate, link, 4);
    }
    uint32_t next = 0;
    memcpy(&next, (BYTE *)record + runtime_record_next_offset, 4);
    memcpy(link, &next, 4);
    common_leaf_release(&thread_index_lock);
    NTSTATUS status = NtClose((HANDLE)(uintptr_t)CONTEXT_RECORD_IDENTITY(record));
    if (status < 0) common_failure_fatal("runtime_failure operation=NtClose(thread) status=0x%08x", (unsigned)status);
    common_shared_free(record);
    uint32_t clear = 0;
    memcpy((BYTE *)tls + runtime_tls_record_offset, &clear, 4);
    memcpy((BYTE *)tls + (ptrdiff_t)common_tls_slot_offset - runtime_tls_block_offset, &clear, 4);
#elif !defined(WINUC_WOW64)
    runtime_thread_record_t * record = tls->record;
    common_leaf_acquire(&thread_index_lock);
    runtime_thread_record_t ** link = &thread_record_head;
    while (*link != record) link = &(*link)->next;
    *link = record->next;
    common_leaf_release(&thread_index_lock);
    if (!CloseHandle((HANDLE)(uintptr_t)CONTEXT_RECORD_IDENTITY(record)))
        common_failure_fatal("runtime_failure operation=CloseHandle(thread) error=%u", (unsigned)GetLastError());
    common_shared_free(record);
    tls->record = NULL;
    common_host_tls_slot = NULL;
#endif
#if defined(WINUC_WOW64)
    wow64_context_env_close();
#else
    context_thread_env_t *env = CONTEXT_TLS_ENV(tls);
    common_shared_free(env->host_allocation);
    common_shared_free(env->guest_allocation);
    common_shared_free(env);
#if defined(WINUC_WOW64_NATIVE)
    memcpy((BYTE *)tls + runtime_tls_context_offset, &clear, sizeof(clear));
#else
    tls->context = NULL;
#endif
#endif
}

#if !defined(WINUC_WOW64)
/* ThreadBasicInformation and TLS pointers use this build's native layout. */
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
    NTSTATUS status = NtQueryInformationThread((HANDLE)(uintptr_t)CONTEXT_RECORD_IDENTITY(record),
        ThreadBasicInformation, &information, sizeof(information), NULL);
    if (status < 0) common_failure_fatal("runtime_failure operation=NtQueryInformationThread(context) status=0x%08x", (unsigned)status);
    *teb = information.teb;
#if defined(WINUC_WOW64_NATIVE)
    int32_t displacement = 0;
    memcpy(&displacement, *teb + 0x180c, sizeof(displacement));
    const BYTE *teb32 = *teb + displacement;
    uint32_t root = 0, block = 0;
    memcpy(&root, teb32 + 0x2c, sizeof(root));
    memcpy(&block, (const BYTE *)(uintptr_t)root + common_tls_module_index * 4, sizeof(block));
    return (runtime_host_tls_t *)(uintptr_t)(block + runtime_tls_block_offset);
#else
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
#endif
}

void context_transfer(runtime_thread_record_t * thread, bool to_guest, const void * next)
{
    runtime_host_tls_t * caller = common_thread_tls();
    bool current = thread == CONTEXT_TLS_RECORD(caller);
    BYTE * teb = (BYTE *)NtCurrentTeb();
    runtime_host_tls_t * tls = current ? caller : context_thread_target(thread, &teb);
    context_thread_env_t * env = CONTEXT_TLS_ENV(tls);
    environment_save(env, !to_guest, teb);
    environment_install(env, to_guest, teb);
    if (current) {
        NTSTATUS status = NtContinue((CONTEXT *)next, FALSE);
        environment_install(env, !to_guest, teb);
        common_failure_fatal("runtime_failure operation=NtContinue status=0x%08x", (unsigned)status);
    }
#if defined(WINUC_WOW64_NATIVE)
    __declspec(dllimport) NTSTATUS NTAPI NtSetContextThread(HANDLE, const CONTEXT *);
    NTSTATUS status = NtSetContextThread((HANDLE)(uintptr_t)CONTEXT_RECORD_IDENTITY(thread), next);
    if (status < 0) common_failure_fatal("runtime_failure operation=NtSetContextThread(context) status=0x%08x", (unsigned)status);
#else
    if (!SetThreadContext((HANDLE)(uintptr_t)CONTEXT_RECORD_IDENTITY(thread), next))
        common_failure_fatal("runtime_failure operation=SetThreadContext(context) error=%u", (unsigned)GetLastError());
#endif
    if (!to_guest) env->host_context->ContextFlags = 0;
}

__declspec(noreturn) void context_first_landing(void)
{
    runtime_host_tls_t * tls = CONTEXT_TLS_BLOCK();
    if (!common_thread_tls() || !CONTEXT_RECORD_UC(CONTEXT_TLS_RECORD(tls))) runtime_thread_open();
    CONTEXT * next = CONTEXT_TLS_ENV(tls)->host_context;
    context_host_capture(next);
#if defined(WINUC_WOW64_NATIVE)
    extern const uint32_t runtime_thread_entry_address;
    extern uint16_t context_host_cs, context_host_ss;
    next->ContextFlags = CONTEXT_CONTROL | CONTEXT_INTEGER | CONTEXT_SEGMENTS | CONTEXT_FLOATING_POINT;
    next->Rip = runtime_thread_entry_address;
    next->Rsp = (CONTEXT_TLS_ENV(tls)->host_teb32.stack_base & ~UINT64_C(15)) - 4;
    next->SegCs = context_host_cs;
    next->SegSs = context_host_ss;
    *(uint32_t *)(uintptr_t)next->Rsp = 0;
#else
#if defined(_WIN64)
    next->ContextFlags = CONTEXT_CONTROL | CONTEXT_INTEGER;
    next->Rip = (uintptr_t)runtime_thread_entry;
    next->Rsp = (CONTEXT_TLS_ENV(tls)->host_stack_base & ~UINT64_C(15)) - 0x28;
    *(uintptr_t *)(uintptr_t)next->Rsp = 0;
#else
    next->ContextFlags = CONTEXT_CONTROL | CONTEXT_INTEGER;
    next->Eip = (DWORD)(uintptr_t)runtime_thread_entry;
    next->Esp = (DWORD)((CONTEXT_TLS_ENV(tls)->host_stack_base & ~UINT64_C(15)) - 4);
    *(uintptr_t *)(uintptr_t)next->Esp = 0;
#endif
#endif
    next->EFlags &= ~0x100u;
    context_transfer(CONTEXT_TLS_RECORD(tls), false, next);
    __builtin_unreachable();
}

/* Assembly consumes compiler-derived offsets into the same native TLS object. */
#if defined(WINUC_WOW64_NATIVE)
/* Native assembly reads these shared PE32 field offsets instead. */
#else
const uint32_t context_env_offset = offsetof(runtime_host_tls_t, context);
#endif
const uint32_t context_host_offset = offsetof(context_thread_env_t, host_context);
#if !defined(WINUC_WOW64_NATIVE)
const uint32_t context_record_offset = offsetof(runtime_host_tls_t, record);
#endif
const uint32_t context_system_flags_offset = offsetof(CONTEXT, ContextFlags);
const uint32_t context_system_eflags_offset = offsetof(CONTEXT, EFlags);
#if defined(_WIN64)
const uint32_t context_system_pc_offset = offsetof(CONTEXT, Rip);
const uint32_t context_system_sp_offset = offsetof(CONTEXT, Rsp);
const uint32_t context_system_cx_offset = offsetof(CONTEXT, Rcx);
const uint32_t context_system_dx_offset = offsetof(CONTEXT, Rdx);
#else
const uint32_t context_system_pc_offset = offsetof(CONTEXT, Eip);
const uint32_t context_system_sp_offset = offsetof(CONTEXT, Esp);
const uint32_t context_system_cx_offset = offsetof(CONTEXT, Ecx);
const uint32_t context_system_dx_offset = offsetof(CONTEXT, Edx);
#endif
const uint32_t context_host_pointer_offset = offsetof(context_thread_env_t, host_context);
const uint32_t context_guest_pointer_offset = offsetof(context_thread_env_t, guest_context);
#if defined(WINUC_WOW64_NATIVE)
const uint32_t context_guest_teb64_stack_base_offset = offsetof(context_thread_env_t, guest_teb64.stack_base);
const uint32_t context_guest_teb64_stack_limit_offset = offsetof(context_thread_env_t, guest_teb64.stack_limit);
const uint32_t context_guest_teb64_stack_allocation_offset = offsetof(context_thread_env_t, guest_teb64.deallocation_stack);
const uint32_t context_host_stack_base_offset = offsetof(context_thread_env_t, host_teb32.stack_base);
const uint32_t context_host_stack_limit_offset = offsetof(context_thread_env_t, host_teb32.stack_limit);
const uint32_t context_host_stack_allocation_offset = offsetof(context_thread_env_t, host_teb32.deallocation_stack);
const uint32_t context_guest_stack_base_offset = offsetof(context_thread_env_t, guest_teb32.stack_base);
const uint32_t context_guest_stack_limit_offset = offsetof(context_thread_env_t, guest_teb32.stack_limit);
const uint32_t context_guest_stack_allocation_offset = offsetof(context_thread_env_t, guest_teb32.deallocation_stack);
#else
const uint32_t context_host_stack_base_offset = offsetof(context_thread_env_t, host_stack_base);
const uint32_t context_host_stack_limit_offset = offsetof(context_thread_env_t, host_stack_limit);
const uint32_t context_host_stack_allocation_offset = offsetof(context_thread_env_t, host_deallocation_stack);
const uint32_t context_guest_stack_base_offset = offsetof(context_thread_env_t, guest_stack_base);
const uint32_t context_guest_stack_limit_offset = offsetof(context_thread_env_t, guest_stack_limit);
const uint32_t context_guest_stack_allocation_offset = offsetof(context_thread_env_t, guest_deallocation_stack);

#endif

#if defined(WINUC_WOW64_NATIVE)
const uint32_t context_guest_teb32_fields[7] = {
    offsetof(context_thread_env_t, guest_teb32.stack_base), offsetof(context_thread_env_t, guest_teb32.stack_limit),
    offsetof(context_thread_env_t, guest_teb32.last_error), offsetof(context_thread_env_t, guest_teb32.last_status),
    offsetof(context_thread_env_t, guest_teb32.deallocation_stack), offsetof(context_thread_env_t, guest_teb32.guaranteed_stack),
    offsetof(context_thread_env_t, guest_teb32.exception_list)};
const uint32_t context_guest_teb64_fields[6] = {
    offsetof(context_thread_env_t, guest_teb64.stack_base), offsetof(context_thread_env_t, guest_teb64.stack_limit),
    offsetof(context_thread_env_t, guest_teb64.last_error), offsetof(context_thread_env_t, guest_teb64.last_status),
    offsetof(context_thread_env_t, guest_teb64.deallocation_stack), offsetof(context_thread_env_t, guest_teb64.guaranteed_stack)};
#elif defined(_WIN64)
const uint32_t context_guest_teb64_fields[6] = {
    offsetof(context_thread_env_t, guest_stack_base), offsetof(context_thread_env_t, guest_stack_limit),
    offsetof(context_thread_env_t, guest_last_error), offsetof(context_thread_env_t, guest_last_status),
    offsetof(context_thread_env_t, guest_deallocation_stack), offsetof(context_thread_env_t, guest_guaranteed_stack)};
#else
const uint32_t context_guest_teb32_fields[7] = {
    offsetof(context_thread_env_t, guest_stack_base), offsetof(context_thread_env_t, guest_stack_limit),
    offsetof(context_thread_env_t, guest_last_error), offsetof(context_thread_env_t, guest_last_status),
    offsetof(context_thread_env_t, guest_deallocation_stack), offsetof(context_thread_env_t, guest_guaranteed_stack),
    offsetof(context_thread_env_t, guest_exception_list)};
#endif

/* The caller has already suspended this target through the original Windows API. */
void context_thread_suspend(runtime_thread_record_t * record)
{
    BYTE * teb = NULL;
    runtime_host_tls_t * tls = context_thread_target(record, &teb);
    CONTEXT * host = CONTEXT_TLS_ENV(tls)->host_context;
    DWORD flags = g_context_flags | CONTEXT_FLOATING_POINT | CONTEXT_DEBUG_REGISTERS;
    host->ContextFlags = flags;
#if defined(WINUC_WOW64_NATIVE)
    __declspec(dllimport) void NTAPI RtlSetExtendedFeaturesMask(void *, uint64_t);
    __declspec(dllimport) NTSTATUS NTAPI NtGetContextThread(HANDLE, CONTEXT *);
    RtlSetExtendedFeaturesMask(host + 1, g_context_xstate);
    NTSTATUS status = NtGetContextThread((HANDLE)(uintptr_t)CONTEXT_RECORD_IDENTITY(record), host);
    if (status < 0) common_failure_fatal("runtime_failure operation=NtGetContextThread(HOST) status=0x%08x", (unsigned)status);
#else
    if (g_context_xstate && !SetXStateFeaturesMask(host, g_context_xstate))
        common_failure_fatal("runtime_failure operation=SetXStateFeaturesMask(HOST) error=%u", (unsigned)GetLastError());
    if (!GetThreadContext((HANDLE)(uintptr_t)CONTEXT_RECORD_IDENTITY(record), host))
        common_failure_fatal("runtime_failure operation=GetThreadContext(HOST) error=%u", (unsigned)GetLastError());
#endif
    CONTEXT * next = CONTEXT_TLS_ENV(tls)->guest_context;
    next->ContextFlags = flags;
#if defined(WINUC_WOW64_NATIVE)
    RtlSetExtendedFeaturesMask(next + 1, g_context_xstate);
#else
    if (g_context_xstate && !SetXStateFeaturesMask(next, g_context_xstate))
        common_failure_fatal("runtime_failure operation=SetXStateFeaturesMask(GUEST) error=%u", (unsigned)GetLastError());
#endif
    context_guest_export(CONTEXT_RECORD_UC(record), next);
    context_transfer(record, true, next);
}

void context_thread_resume(runtime_thread_record_t * record)
{
    BYTE * teb = NULL;
    runtime_host_tls_t * tls = context_thread_target(record, &teb);
    context_transfer(record, false, CONTEXT_TLS_ENV(tls)->host_context);
}

#endif
