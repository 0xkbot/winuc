#include "wow64_x64.h"
#include "wow64_exception.h"
#include "../context/context_teb.h"

typedef struct wow64_context_ex wow64_context_ex_t;

typedef struct wow64_thread_context {
    CONTEXT host;
    CONTEXT * guest;
    context_teb_values_t host_teb, guest_teb;
    context_teb_views_t * teb32;
    runtime_cpu_state_t * cpu; /* Borrows the active HOST frame through the NX return. */
} wow64_thread_context_t;

static NTSTATUS (NTAPI * continue_thread)(CONTEXT *, BOOLEAN);
static void (NTAPI * raise_status)(NTSTATUS);
static NTSTATUS (NTAPI * context_length)(DWORD, PULONG, DWORD64);
static NTSTATUS (NTAPI * context_initialize)(void *, DWORD, wow64_context_ex_t **, DWORD64);
static CONTEXT * (NTAPI * locate_legacy)(wow64_context_ex_t *, PULONG);
static void * (NTAPI * locate_extended)(wow64_context_ex_t *, DWORD, PULONG);
static DWORD64 (NTAPI * get_extended_mask)(wow64_context_ex_t *);
static void (NTAPI * set_extended_mask)(wow64_context_ex_t *, DWORD64);
static DWORD guest_flags;
static DWORD64 guest_xstate;
static ULONG guest_length;
static uint32_t tls_slot_offset;

extern unsigned long _tls_index;
void wow64_context_capture(CONTEXT * context) __attribute__((returns_twice));
void wow64_context_landing(void);
/* The native caller borrows the x86 SDK input; only the real x86 entry interprets it. */
NTSTATUS wow64_x86_continue(const void * target);

static BYTE * teb64_address(void)
{
    return (BYTE *)__readgsqword(0x30);
}

static BYTE * teb32_address(const BYTE * teb64)
{
    LONG offset = 0;
    memcpy(&offset, teb64 + 0x180c, sizeof(offset)); /* TEB64.WowTebOffset */
    return (BYTE *)teb64 + offset;
}

static wow64_thread_context_t * current_context(const BYTE * teb32)
{
    uint32_t root = 0;
    memcpy(&root, teb32 + 0x2c, sizeof(root));
    if (!root) return NULL; /* A native thread can start before the PE32 loader publishes TLS. */
    const uint32_t * table = (const void *)(uintptr_t)root;
    const BYTE * block = (const void *)(uintptr_t)table[_tls_index];
    gaddr_t environment = 0;
    memcpy(&environment, block + tls_slot_offset, sizeof(environment));
    return (void *)environment;
}

static inline __attribute__((always_inline)) void transfer_environment(
    wow64_thread_context_t * env, bool to_guest, BYTE * teb64)
{
    BYTE * teb32 = teb32_address(teb64);
    context_teb_values_t * from32 = to_guest ? &env->teb32->host : &env->teb32->guest;
    context_teb_values_t * from64 = to_guest ? &env->host_teb : &env->guest_teb;
    const context_teb_values_t * to32 = to_guest ? &env->teb32->guest : &env->teb32->host;
    const context_teb_values_t * to64 = to_guest ? &env->guest_teb : &env->host_teb;
    gaddr_t * previous_chain = to_guest ? &env->teb32->host_exception_list : &env->teb32->guest_exception_list;
    gaddr_t next_chain = to_guest ? env->teb32->guest_exception_list : env->teb32->host_exception_list;
    context_teb_save(from32, teb32, false);
    *previous_chain = 0;
    __builtin_memcpy(previous_chain, teb32, sizeof(uint32_t));
    context_teb_install(to32, teb32, false);
    __builtin_memcpy(teb32, &next_chain, sizeof(uint32_t));
    if (env->guest->ContextFlags) {
        context_teb_save(from64, teb64, true);
        context_teb_install(to64, teb64, true);
    } else {
        /* The x86 system transition still owns the native work stack. */
        __builtin_memcpy(&from64->last_error, teb64 + 0x68, sizeof(DWORD));
        __builtin_memcpy(&from64->last_status, teb64 + 0x1250, sizeof(DWORD));
        __builtin_memcpy(teb64 + 0x68, &to64->last_error, sizeof(DWORD));
        __builtin_memcpy(teb64 + 0x1250, &to64->last_status, sizeof(DWORD));
    }
}

static void segment_read(runtime_cpu_segment_t * segment, WORD selector, gaddr_t base)
{
    unsigned attributes = 0, limit = 0;
    if (selector) {
        __asm__ volatile("lar %2, %0\n\tlsl %2, %1"
            : "=r"(attributes), "=r"(limit) : "r"((unsigned)selector) : "cc");
    }
    *segment = (runtime_cpu_segment_t){base, limit, attributes, selector};
}

static void save_nx(runtime_cpu_state_t * cpu, const CONTEXT * source,
    const BYTE * teb64, const BYTE * teb32)
{
    DWORD flags = source->ContextFlags;
    if ((flags & CONTEXT_INTEGER) == CONTEXT_INTEGER) {
        memcpy(cpu->gpr, &source->Rax, 4 * sizeof(uint64_t));
        memcpy(cpu->gpr + 5, &source->Rbp, 11 * sizeof(uint64_t));
    }
    if ((flags & CONTEXT_CONTROL) == CONTEXT_CONTROL) {
        cpu->pc = source->Rip;
        cpu->gpr[4] = source->Rsp;
        cpu->eflags = source->EFlags;
        segment_read(&cpu->segment[1], source->SegCs, 0);
        segment_read(&cpu->segment[2], source->SegSs, 0);
    }
    if ((flags & CONTEXT_SEGMENTS) == CONTEXT_SEGMENTS) {
        segment_read(&cpu->segment[0], source->SegEs, 0);
        segment_read(&cpu->segment[3], source->SegDs, 0);
        segment_read(&cpu->segment[4], source->SegFs, (uintptr_t)teb32);
        segment_read(&cpu->segment[5], source->SegGs, (uintptr_t)teb64);
    }
    if ((flags & CONTEXT_FLOATING_POINT) == CONTEXT_FLOATING_POINT) {
        memcpy(cpu->fx, &source->FltSave, sizeof(cpu->fx));
        memcpy(cpu->fx + 24, &source->MxCsr, sizeof(source->MxCsr));
    }
    if ((flags & CONTEXT_XSTATE) == CONTEXT_XSTATE) {
        wow64_context_ex_t * ext = (void *)(source + 1);
        ULONG length = 0;
        const void * avx = locate_extended(ext, XSTATE_AVX, &length);
        if (avx) {
            if (get_extended_mask(ext) & XSTATE_MASK_AVX) memcpy(cpu->ymmh, avx, sizeof(cpu->ymmh));
            else memset(cpu->ymmh, 0, sizeof(cpu->ymmh));
        }
    }
}

static void prepare_guest(CONTEXT * target, const runtime_cpu_state_t * cpu)
{
    target->ContextFlags = guest_flags;
    memcpy(&target->Rax, cpu->gpr, 4 * sizeof(uint64_t));
    memcpy(&target->Rbp, cpu->gpr + 5, 11 * sizeof(uint64_t));
    target->Rsp = cpu->gpr[4];
    target->Rip = cpu->pc;
    target->EFlags = cpu->eflags;
    target->SegEs = cpu->segment[0].selector;
    target->SegCs = cpu->segment[1].selector;
    target->SegSs = cpu->segment[2].selector;
    target->SegDs = cpu->segment[3].selector;
    target->SegFs = cpu->segment[4].selector;
    target->SegGs = cpu->segment[5].selector;
    memcpy(&target->FltSave, cpu->fx, sizeof(cpu->fx));
    memcpy(&target->MxCsr, cpu->fx + 24, sizeof(target->MxCsr));
    if (guest_xstate & XSTATE_MASK_AVX) {
        wow64_context_ex_t * ext = (void *)(target + 1);
        ULONG length = 0;
        set_extended_mask(ext, guest_xstate);
        void * avx = locate_extended(ext, XSTATE_AVX, &length);
        memcpy(avx, cpu->ymmh, sizeof(cpu->ymmh));
    }
}

static LONG CALLBACK context_veh(EXCEPTION_POINTERS * information)
{
    const EXCEPTION_RECORD * record = information->ExceptionRecord;
    CONTEXT * source = information->ContextRecord;
    if (record->ExceptionCode != EXCEPTION_ACCESS_VIOLATION
        || record->NumberParameters < 2 || record->ExceptionInformation[0] != 8
        || record->ExceptionInformation[1] != source->Rip)
        return EXCEPTION_CONTINUE_SEARCH;
    region_info_t region = {0};
    if (!wow64_native_region_lookup(source->Rip, &region) || !region.current_x || region.host_x)
        return EXCEPTION_CONTINUE_SEARCH;
    BYTE * teb64 = teb64_address();
    const BYTE * teb32 = teb32_address(teb64);
    wow64_thread_context_t * env = current_context(teb32);
    if (!env || !env->host.ContextFlags) return EXCEPTION_CONTINUE_SEARCH;
    MEMORY_BASIC_INFORMATION memory = {0};
    NTSTATUS status = wow64_nt_query_vm(WOW64_CURRENT_PROCESS, (void *)source->Rip,
        0, &memory, sizeof(memory), NULL);
    if (status < 0) {
        raise_status(status);
        __builtin_unreachable();
    }
    if (memory.State != MEM_COMMIT || (memory.Protect & (PAGE_GUARD | 0xf0)))
        return EXCEPTION_CONTINUE_SEARCH;
    save_nx(env->cpu, source, teb64, teb32);
    source->Rip = (uintptr_t)wow64_context_landing;
    source->EFlags &= ~(0x100u | 0x400u);
    return EXCEPTION_CONTINUE_EXECUTION;
}

void wow64_native_context_initialize(uint32_t slot_offset, uint64_t xstate, runtime_cpu_segment_t * amd64_code)
{
    WORD selector = 0;
    __asm__ volatile("movw %%cs, %0" : "=r"(selector));
    segment_read(amd64_code, selector, 0);
    tls_slot_offset = slot_offset;
    guest_xstate = xstate;
    guest_flags = CONTEXT_CONTROL | CONTEXT_INTEGER | CONTEXT_SEGMENTS | CONTEXT_FLOATING_POINT;
    if (xstate & XSTATE_MASK_AVX) guest_flags |= CONTEXT_XSTATE;
    continue_thread = wow64_ntdll_export("NtContinue");
    raise_status = wow64_ntdll_export("RtlRaiseStatus");
    context_length = wow64_ntdll_export("RtlGetExtendedContextLength2");
    context_initialize = wow64_ntdll_export("RtlInitializeExtendedContext2");
    locate_legacy = wow64_ntdll_export("RtlLocateLegacyContext");
    locate_extended = wow64_ntdll_export("RtlLocateExtendedFeature");
    get_extended_mask = wow64_ntdll_export("RtlGetExtendedFeaturesMask");
    set_extended_mask = wow64_ntdll_export("RtlSetExtendedFeaturesMask");
    NTSTATUS status = context_length(guest_flags, &guest_length, guest_xstate);
    if (status < 0) wow64_x86_failure("RtlGetExtendedContextLength2(AMD64 GUEST)", status);
    wow64_exception_init();
    PVOID (NTAPI * add_veh)(ULONG, PVECTORED_EXCEPTION_HANDLER) =
        wow64_ntdll_export("RtlAddVectoredExceptionHandler");
    if (!add_veh(1, context_veh))
        wow64_x86_failure("RtlAddVectoredExceptionHandler(AMD64)", (NTSTATUS)0xc0000001u);
}

static CONTEXT * context_guest_initialize(void * storage)
{
    wow64_context_ex_t * ext = NULL;
    NTSTATUS status = context_initialize(storage, guest_flags, &ext, guest_xstate);
    if (status < 0) wow64_x86_failure("RtlInitializeExtendedContext2(AMD64 GUEST)", status);
    ULONG length = 0;
    return locate_legacy(ext, &length);
}

static wow64_thread_context_t * context_get(context_teb_views_t * views, gaddr_t * environment)
{
    if (*environment) return (void *)*environment;
    void * allocation = NULL;
    SIZE_T size = sizeof(wow64_thread_context_t) + guest_length;
    NTSTATUS status = wow64_nt_allocate_vm(WOW64_CURRENT_PROCESS, &allocation, 0,
        &size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (status < 0) wow64_x86_failure("NtAllocateVirtualMemory(AMD64 context)", status);
    wow64_thread_context_t * env = allocation;
    env->guest = context_guest_initialize(env + 1);
    env->teb32 = views;
    context_teb_save(&env->guest_teb, teb64_address(), true);
    env->guest_teb.last_error = 0;
    env->guest_teb.last_status = 0;
    *environment = (uintptr_t)env;
    return env;
}

static BYTE * context_guest_teb_byte(context_teb_views_t * views, gaddr_t * environment, unsigned offset)
{
    int saved = context_teb_saved_offset(offset, true);
    if (saved < 0) return teb64_address() + offset;
    wow64_thread_context_t * env = context_get(views, environment);
    return (BYTE *)&env->guest_teb + saved;
}

uint64_t wow64_native_context_teb_read(context_teb_views_t * views, gaddr_t * environment,
    unsigned offset, unsigned size)
{
    uint64_t value = 0;
    for (unsigned i = 0; i < size; ++i)
        value |= (uint64_t)*context_guest_teb_byte(views, environment, offset + i) << (i * 8);
    return value;
}

void wow64_native_context_teb_write(context_teb_views_t * views, gaddr_t * environment,
    unsigned offset, unsigned size, uint64_t value)
{
    for (unsigned i = 0; i < size; ++i)
        *context_guest_teb_byte(views, environment, offset + i) = (BYTE)(value >> (i * 8));
}

void wow64_native_context_close(gaddr_t environment)
{
    PVOID allocation = (void *)environment;
    SIZE_T size = 0;
    NTSTATUS status = wow64_nt_free_vm(WOW64_CURRENT_PROCESS, &allocation, &size, MEM_RELEASE);
    if (status < 0) wow64_x86_failure("NtFreeVirtualMemory(AMD64 context)", status);
}

static void context_run(wow64_thread_context_t * env, runtime_cpu_state_t * cpu, const void * target_x86)
{
    env->cpu = cpu;
    BYTE * teb64 = teb64_address();
    volatile bool resumed = false;
    wow64_context_capture(&env->host);
    if (!resumed) {
        resumed = true;
        transfer_environment(env, true, teb64);
        NTSTATUS status = target_x86 ? wow64_x86_continue(target_x86) : continue_thread(env->guest, FALSE);
        transfer_environment(env, false, teb64);
        wow64_x86_failure(target_x86 ? "NtContinue(x86 GUEST)" : "NtContinue(AMD64 GUEST)", status);
    }
    env->host.ContextFlags = 0;
    env->cpu = NULL;
}

void wow64_native_context_run(runtime_cpu_state_t * cpu, context_teb_views_t * views,
    gaddr_t * environment)
{
    wow64_thread_context_t * env = context_get(views, environment);
    prepare_guest(env->guest, cpu);
    context_run(env, cpu, NULL);
}

void wow64_native_context_run_x86(runtime_cpu_state_t * cpu, context_teb_views_t * views,
    gaddr_t * environment, const void * target)
{
    wow64_thread_context_t * env = context_get(views, environment);
    env->guest->ContextFlags = 0;
    context_run(env, cpu, target);
}

runtime_cpu_state_t * wow64_native_context_cpu(gaddr_t environment)
{
    wow64_thread_context_t * env = (void *)environment;
    return env->host.ContextFlags ? env->cpu : NULL;
}

void wow64_native_context_raise(runtime_cpu_state_t * cpu, context_teb_views_t * views,
    gaddr_t * environment, const EXCEPTION_RECORD64 * record, bool first)
{
    wow64_thread_context_t * env = context_get(views, environment);
    void * storage = wow64_x86_alloc(guest_length);
    CONTEXT * fault = context_guest_initialize(storage);
    wow64_exception_call_t call = {0};
    prepare_guest(fault, cpu);
    prepare_guest(env->guest, cpu);
    wow64_exception_prepare(&call, env->guest, fault, record, first);
    context_run(env, cpu, NULL);
    wow64_x86_free(storage);
}

__declspec(noreturn) void wow64_native_context_landing(void)
{
    BYTE * teb64 = teb64_address();
    wow64_thread_context_t * env = current_context(teb32_address(teb64));
    transfer_environment(env, false, teb64);
    NTSTATUS status = continue_thread(&env->host, FALSE);
    transfer_environment(env, true, teb64);
    raise_status(status);
    __builtin_unreachable();
}
