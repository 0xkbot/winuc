#include "backend/runtime/wow64/native.h"
#include "nx.h"
#include "backend/runtime/context/context_teb.h"

typedef struct wow64_context_ex wow64_context_ex_t;

typedef struct wow64_thread_context {
    const WOW64_CONTEXT *x86_host;
    const uint64_t *work;
    context_teb_views_t *views;
    runtime_cpu_state_t * cpu; /* Borrows the active HOST frame through the NX return. */
} wow64_thread_context_t;

static NTSTATUS (NTAPI * continue_thread)(CONTEXT *, BOOLEAN);
void (NTAPI *wow64_rtl_raise_status)(NTSTATUS);
static NTSTATUS (NTAPI *get_thread_context)(HANDLE, CONTEXT *);
static NTSTATUS (NTAPI *set_thread_context)(HANDLE, CONTEXT *);
NTSTATUS (NTAPI *wow64_rtl_copy_context)(PCONTEXT, ULONG, PCONTEXT);
static NTSTATUS (NTAPI * context_length)(DWORD, PULONG, DWORD64);
static NTSTATUS (NTAPI * context_initialize)(void *, DWORD, wow64_context_ex_t **, DWORD64);
static CONTEXT * (NTAPI * locate_legacy)(wow64_context_ex_t *, PULONG);
static void * (NTAPI * locate_extended)(wow64_context_ex_t *, DWORD, PULONG);
static DWORD64 (NTAPI * get_extended_mask)(wow64_context_ex_t *);
static void (NTAPI * set_extended_mask)(wow64_context_ex_t *, DWORD64);
static DWORD guest_flags;
static DWORD64 guest_xstate;
static ULONG guest_length;
static uint32_t tls_slot_offset, tls_nx_offset;
WORD wow64_native_cs;

extern unsigned long _tls_index;
void *_AddressOfReturnAddress(void);
void wow64_context_capture(CONTEXT * context) __attribute__((returns_twice));
static __declspec(noreturn) void wow64_native_context_landing(wow64_thread_context_t *env);
static __declspec(noreturn) void wow64_native_context_first_landing(const BYTE *block);
void wow64_host_landing_x86(void);
context_teb_views_t *wow64_x86_first_thread_open(const runtime_cpu_state_t *cpu, DWORD flags, const uint64_t *work);
__declspec(noreturn) void wow64_x86_first_thread_entry(void);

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

static BYTE *teb64_from_teb32(BYTE *teb32)
{
    LONG offset = 0;
    memcpy(&offset, teb32 + 0xfdc, sizeof(offset));
    return teb32 + offset;
}

static const BYTE *tls_module(const BYTE *teb32)
{
    uint32_t root = 0;
    memcpy(&root, teb32 + 0x2c, sizeof(root));
    if (!root) return NULL; /* PE32 loader has not published this thread's TLS. */
    const uint32_t *table = (const void *)(uintptr_t)root;
    return (const BYTE *)(uintptr_t)table[_tls_index];
}

const BYTE *wow64_native_tls_module(void)
{
    return tls_module(teb32_address(teb64_address()));
}

static gaddr_t *context_location(const BYTE *block)
{
    return (void *)(block + tls_slot_offset);
}

/* An AMD64 GUEST handler lends the actual WoW64 work registers to its
 * PE32 ABI callee. Its AMD64 caller's nonvolatile registers live in the bridge frame. */
const uint64_t *wow64_native_bridge_registers(void)
{
    const BYTE *block = wow64_native_tls_module();
    const wow64_thread_context_t *env = block ? (const void *)*context_location(block) : NULL;
    return env ? env->work : NULL;
}

static wow64_nx_input_t *nx_input(const BYTE *block)
{
    return (void *)(block + tls_nx_offset);
}

static inline __attribute__((always_inline)) void transfer_teb64(
    wow64_thread_context_t *env, bool to_guest, BYTE *teb64,
    bool save_stack, bool install_stack)
{
    context_teb_views_t *views = env->views;
    context_teb_values_t *from = to_guest ? &views->host_teb64 : &views->guest_teb64;
    const context_teb_values_t *to = to_guest ? &views->guest_teb64 : &views->host_teb64;
    if (save_stack) {
        context_teb_save(from, teb64, true);
    } else {
        __builtin_memcpy(&from->last_error, teb64 + 0x68, sizeof(DWORD));
        __builtin_memcpy(&from->last_status, teb64 + 0x1250, sizeof(DWORD));
    }
    if (install_stack) {
        context_teb_install(to, teb64, true);
    } else {
        __builtin_memcpy(teb64 + 0x68, &to->last_error, sizeof(DWORD));
        __builtin_memcpy(teb64 + 0x1250, &to->last_status, sizeof(DWORD));
    }
}

static inline __attribute__((always_inline)) void transfer_teb32(
    wow64_thread_context_t *env, bool to_guest, BYTE *teb32)
{
    context_teb_view_save(env->views, !to_guest, teb32, false);
    context_teb_view_install(env->views, to_guest, teb32, false);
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

static void read_cpu(runtime_cpu_state_t *cpu, const CONTEXT *source,
    const BYTE *teb64, const BYTE *teb32)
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

void wow64_context_cpu_read(runtime_cpu_state_t *cpu, const CONTEXT *source)
{
    BYTE *teb64 = teb64_address();
    read_cpu(cpu, source, teb64, teb32_address(teb64));
}

static DWORD read_first_nx(runtime_cpu_state_t *cpu, wow64_nx_input_t *input,
    const BYTE *teb64, const BYTE *teb32)
{
    DWORD flags = input->cpu.ContextFlags & ~(CONTEXT_XSTATE & ~CONTEXT_AMD64);
    input->cpu.ContextFlags = flags;
    read_cpu(cpu, &input->cpu, teb64, teb32);
    if (input->xstate & XSTATE_MASK_AVX) {
        memcpy(cpu->ymmh, input->ymm_high, sizeof(cpu->ymmh));
        flags |= CONTEXT_XSTATE;
    }
    input->cpu.ContextFlags = 0;
    input->xstate = 0;
    return flags;
}

static void save_first_nx(wow64_nx_input_t *input, const CONTEXT *source)
{
    memcpy(&input->cpu, source, sizeof(*source));
    input->xstate = 0;
    if ((source->ContextFlags & CONTEXT_XSTATE) == CONTEXT_XSTATE) {
        wow64_context_ex_t *ext = (void *)(source + 1);
        input->xstate = get_extended_mask(ext);
        if (input->xstate & XSTATE_MASK_AVX) {
            ULONG length = 0;
            const void *avx = locate_extended(ext, XSTATE_AVX, &length);
            memcpy(input->ymm_high, avx, sizeof(input->ymm_high));
        }
    }
}

void wow64_context_guest_export(const runtime_cpu_state_t *cpu, CONTEXT *target)
{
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

void wow64_context_capture_nx(CONTEXT *source, const BYTE *block)
{
    wow64_thread_context_t *env = (void *)*context_location(block);
    if (env && env->cpu) {
        wow64_context_cpu_read(env->cpu, source);
        source->Rcx = (uintptr_t)env;
        source->Rip = (uintptr_t)wow64_native_context_landing;
    } else {
        save_first_nx(nx_input(block), source);
        source->Rcx = (uintptr_t)block;
        source->Rip = (uintptr_t)wow64_native_context_first_landing;
    }
    /* Enter the selected C function with a return slot and AMD64 shadow space. */
    source->Rsp = (source->Rsp & ~UINT64_C(15)) - 0x28;
}

void wow64_native_context_initialize(uint32_t slot_offset, uint32_t nx_offset,
    uint64_t xstate, runtime_cpu_segment_t *amd64_code)
{
    WORD selector = 0;
    __asm__ volatile("movw %%cs, %0" : "=r"(selector));
    segment_read(amd64_code, selector, 0);
    tls_slot_offset = slot_offset;
    tls_nx_offset = nx_offset;
    wow64_native_cs = selector;
    guest_xstate = xstate;
    guest_flags = CONTEXT_CONTROL | CONTEXT_INTEGER | CONTEXT_SEGMENTS | CONTEXT_FLOATING_POINT;
    if (xstate & XSTATE_MASK_AVX) guest_flags |= CONTEXT_XSTATE;
    continue_thread = wow64_ntdll_export("NtContinue");
    wow64_rtl_raise_status = wow64_ntdll_export("RtlRaiseStatus");
    get_thread_context = wow64_ntdll_export("NtGetContextThread");
    set_thread_context = wow64_ntdll_export("NtSetContextThread");
    wow64_rtl_copy_context = wow64_ntdll_export("RtlCopyContext");
    context_length = wow64_ntdll_export("RtlGetExtendedContextLength2");
    context_initialize = wow64_ntdll_export("RtlInitializeExtendedContext2");
    locate_legacy = wow64_ntdll_export("RtlLocateLegacyContext");
    locate_extended = wow64_ntdll_export("RtlLocateExtendedFeature");
    get_extended_mask = wow64_ntdll_export("RtlGetExtendedFeaturesMask");
    set_extended_mask = wow64_ntdll_export("RtlSetExtendedFeaturesMask");
    NTSTATUS status = context_length(guest_flags | CONTEXT_DEBUG_REGISTERS, &guest_length, guest_xstate);
    if (status < 0) wow64_native_failure_status("RtlGetExtendedContextLength2(AMD64 GUEST)", status);
    if (!wow64_context_veh_register())
        wow64_native_failure_status("RtlAddVectoredExceptionHandler(AMD64)", (NTSTATUS)0xc0000001u);
}

ULONG wow64_context_length(void)
{
    return guest_length;
}

DWORD wow64_context_flags(void)
{
    return guest_flags;
}

CONTEXT *wow64_context_initialize_storage(void *storage, DWORD flags)
{
    wow64_context_ex_t * ext = NULL;
    NTSTATUS status = context_initialize(storage, flags, &ext, guest_xstate);
    if (status < 0) wow64_native_failure_status("RtlInitializeExtendedContext2(AMD64 GUEST)", status);
    ULONG length = 0;
    return locate_legacy(ext, &length);
}

static wow64_thread_context_t * context_get(context_teb_views_t *views, gaddr_t *environment,
    const BYTE *teb64)
{
    if (*environment) return (void *)*environment;
    void * allocation = NULL;
    SIZE_T size = sizeof(wow64_thread_context_t) + (SIZE_T)guest_length;
    NTSTATUS status = wow64_nt_allocate_vm(WOW64_CURRENT_PROCESS, &allocation, 0,
        &size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (status < 0) wow64_native_failure_status("NtAllocateVirtualMemory(AMD64 context)", status);
    wow64_thread_context_t * env = allocation;
    CONTEXT *host = wow64_context_initialize_storage(env + 1, guest_flags | CONTEXT_DEBUG_REGISTERS);
    host->ContextFlags = 0;
    views->host_cpu64 = (uintptr_t)host;
    views->guest_teb64_stack_installed = false;
    env->views = views;
    context_teb_save(&views->host_teb64, teb64, true);
    views->guest_teb64 = views->host_teb64;
    views->guest_teb64.last_error = 0;
    views->guest_teb64.last_status = 0;
    *environment = (uintptr_t)env;
    return env;
}

static BYTE * context_guest_teb_byte(context_teb_views_t * views, gaddr_t * environment, unsigned offset)
{
    int saved = context_teb_saved_offset(offset, true);
    if (saved < 0) return teb64_address() + offset;
    context_get(views, environment, teb64_address());
    return (BYTE *)&views->guest_teb64 + saved;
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
    wow64_thread_context_t *env = (void *)environment;
    context_teb_views_t *views = env->views;
    PVOID allocation = env;
    SIZE_T size = 0;
    NTSTATUS status = wow64_nt_free_vm(WOW64_CURRENT_PROCESS, &allocation, &size, MEM_RELEASE);
    if (status < 0) wow64_native_failure_status("NtFreeVirtualMemory(AMD64 context)", status);
    views->host_cpu64 = 0;
}

/* Suspended targets stay suspended. A running HOST returns here on its saved
 * continuation after GUEST execution. */
static void wow64_context_switch(wow64_thread_context_t *env, HANDLE suspended_thread,
    BYTE *teb32, CONTEXT *guest_cpu, CONTEXT *host_cpu)
{
    bool to_guest = guest_cpu != NULL;
    CONTEXT *next = to_guest ? guest_cpu : host_cpu;
    if (suspended_thread) {
        BYTE *teb64 = teb64_from_teb32(teb32);
        bool guest_stack = env->views->guest_teb64_stack_installed;
        transfer_teb64(env, to_guest, teb64, to_guest || guest_stack, !to_guest || guest_stack);
        transfer_teb32(env, to_guest, teb32);
        NTSTATUS status = set_thread_context(suspended_thread, next);
        if (status < 0)
            wow64_native_failure_status(to_guest ? "NtSetContextThread(AMD64 GUEST)"
                : "NtSetContextThread(AMD64 HOST)", status);
        return;
    }

    volatile bool resumed = false;
    if (to_guest) {
        CONTEXT *host = (CONTEXT *)(uintptr_t)env->views->host_cpu64;
        wow64_context_capture(host);
        if (resumed) {
            host->ContextFlags = 0;
            env->work = NULL;
            env->cpu = NULL;
            return;
        }
        resumed = true;
    }
    BYTE *teb64 = teb64_address();
    teb32 = teb32_address(teb64);
    transfer_teb32(env, to_guest, teb32);
    transfer_teb64(env, to_guest, teb64, true, true);
    NTSTATUS status = continue_thread(next, FALSE);
    transfer_teb32(env, !to_guest, teb32);
    transfer_teb64(env, !to_guest, teb64, true, true);
    if (to_guest) wow64_native_failure_status("NtContinue(AMD64 GUEST)", status);
    wow64_rtl_raise_status(status);
    __builtin_unreachable();
}

void wow64_context_run_guest(runtime_cpu_state_t *cpu, context_teb_views_t *views,
    gaddr_t *environment, const uint64_t *work, CONTEXT *target)
{
    wow64_thread_context_t *env = context_get(views, environment, teb64_address());
    env->cpu = cpu;
    env->work = work;
    env->x86_host = NULL;
    wow64_context_switch(env, NULL, NULL, target, NULL);
}

void wow64_native_context_run_amd64(runtime_cpu_state_t *cpu, context_teb_views_t *views,
    gaddr_t *environment, const uint64_t *work)
{
    void *storage = __builtin_alloca(guest_length);
    CONTEXT *guest = wow64_context_initialize_storage(storage, guest_flags);
    wow64_context_guest_export(cpu, guest);
    wow64_context_run_guest(cpu, views, environment, work, guest);
}

void wow64_native_context_start_x86(runtime_cpu_state_t *cpu, context_teb_views_t *views,
    gaddr_t *environment, const WOW64_CONTEXT *host, const uint64_t *work)
{
    BYTE *teb64 = teb64_address();
    wow64_thread_context_t *env = context_get(views, environment, teb64);
    env->cpu = cpu;
    env->x86_host = host;
    CONTEXT *host64 = (CONTEXT *)(uintptr_t)views->host_cpu64;
    wow64_context_capture(host64);
    host64->R13 = work[0];
    host64->R14 = work[1];
    host64->R15 = work[2];
    transfer_teb64(env, true, teb64, false, false);
}

const WOW64_CONTEXT *wow64_native_context_prepare_x86_resume(gaddr_t environment,
    const WOW64_CONTEXT *frame32, WOW64_CONTEXT *target32)
{
    wow64_thread_context_t *env = (void *)environment;
    if (!env->cpu) return frame32;

    const WOW64_CONTEXT *next = frame32;
    BYTE *teb64 = teb64_address();
    bool save_guest_stack = env->x86_host == NULL;
    CONTEXT *source64 = (CONTEXT *)(uintptr_t)env->views->host_cpu64;
    if (save_guest_stack) {
        *target32 = *frame32;
        if ((source64->ContextFlags & CONTEXT_FLOATING_POINT) == CONTEXT_FLOATING_POINT &&
            (frame32->ContextFlags & WOW64_CONTEXT_EXTENDED_REGISTERS) == WOW64_CONTEXT_EXTENDED_REGISTERS) {
            const DWORD mxcsr_offset = 24;
            const DWORD mxcsr_status = 0x3f;
            DWORD mxcsr = 0;
            memcpy(&mxcsr, frame32->ExtendedRegisters + mxcsr_offset, sizeof(mxcsr));
            mxcsr = (mxcsr & mxcsr_status) | (source64->MxCsr & ~mxcsr_status);
            memcpy(target32->ExtendedRegisters + mxcsr_offset, &mxcsr, sizeof(mxcsr));
        }
        next = target32;
    }
    transfer_teb64(env, false, teb64, save_guest_stack, false);
    source64->ContextFlags = 0;
    env->x86_host = NULL;
    env->work = NULL;
    env->cpu = NULL;
    return next;
}

runtime_cpu_state_t *wow64_native_context_cpu(gaddr_t environment)
{
    const wow64_thread_context_t *env = (const void *)environment;
    return env->cpu;
}

static void wow64_native_context_x86_to_amd64(const WOW64_CONTEXT *source32,
    const CONTEXT *saved64, gaddr_t landing, CONTEXT *target64)
{
    DWORD flags = saved64->ContextFlags;
    if ((flags & CONTEXT_XSTATE) == CONTEXT_XSTATE) {
        NTSTATUS status = wow64_rtl_copy_context(target64, flags, (CONTEXT *)saved64);
        if (status < 0) wow64_native_failure_status("RtlCopyContext(AMD64 HOST)", status);
    } else {
        *target64 = *saved64;
    }
    target64->Rip = landing;
    target64->Rsp = source32->Esp;
    target64->Rcx = source32->Esp;
    target64->Rdx = source32->Eip;
    target64->Rax = source32->Eax;
    target64->Rbx = source32->Ebx;
    target64->Rbp = source32->Ebp;
    target64->Rsi = source32->Esi;
    target64->Rdi = source32->Edi;
    target64->EFlags = source32->EFlags;
    if ((flags & CONTEXT_FLOATING_POINT) == CONTEXT_FLOATING_POINT &&
        (source32->ContextFlags & WOW64_CONTEXT_EXTENDED_REGISTERS) == WOW64_CONTEXT_EXTENDED_REGISTERS) {
        memcpy(&target64->FltSave, source32->ExtendedRegisters, 160 + 8 * 16);
        memcpy(&target64->MxCsr, source32->ExtendedRegisters + 24, sizeof(target64->MxCsr));
    }
}

static __declspec(noreturn) void wow64_native_context_landing(wow64_thread_context_t *env)
{
    /* The system entered this frame directly after exception dispatch. */
    *(uintptr_t *)_AddressOfReturnAddress() = 0;
    CONTEXT *host = (CONTEXT *)(uintptr_t)env->views->host_cpu64;
    if (env->x86_host) {
        void *storage = __builtin_alloca(guest_length);
        CONTEXT *target = wow64_context_initialize_storage(storage, host->ContextFlags);
        wow64_native_context_x86_to_amd64(env->x86_host, host,
            (uintptr_t)wow64_host_landing_x86, target);
        env->x86_host = NULL;
        env->work = NULL;
        env->cpu = NULL;
        host->ContextFlags = 0;
        host = target;
    }
    wow64_context_switch(env, NULL, NULL, NULL, host);
    __builtin_unreachable();
}

static __declspec(noreturn) void wow64_native_context_first_landing(const BYTE *block)
{
    *(uintptr_t *)_AddressOfReturnAddress() = 0;
    BYTE *teb64 = teb64_address();
    const BYTE *teb32 = teb32_address(teb64);
    gaddr_t *environment = context_location(block);
    runtime_cpu_state_t cpu = {0};
    DWORD flags = read_first_nx(&cpu, nx_input(block), teb64, teb32);
    context_teb_views_t *views = wow64_x86_first_thread_open(&cpu, flags, cpu.gpr + 13);
    wow64_thread_context_t *env = context_get(views, environment, teb64);
    views->host_teb64 = views->host;
    CONTEXT target = {0};
    wow64_context_capture(&target);
    target.R13 = cpu.gpr[13];
    target.R14 = cpu.gpr[14];
    target.R15 = cpu.gpr[15];
    target.Rip = (uintptr_t)wow64_x86_first_thread_entry;
    target.Rsp = (views->host.stack_base & ~UINT64_C(15)) - 0x28;
    *(gaddr_t *)(uintptr_t)target.Rsp = 0;
    wow64_context_switch(env, NULL, NULL, NULL, &target);
    __builtin_unreachable();
}

bool wow64_native_context_suspend(HANDLE thread, context_teb_views_t *views,
    gaddr_t *environment, BYTE *teb32, bool amd64_guest,
    const runtime_cpu_state_t *cpu, const uint64_t *debug)
{
    BYTE *teb64 = teb64_from_teb32(teb32);
    wow64_thread_context_t *env = context_get(views, environment, teb64);
    CONTEXT *host = (CONTEXT *)(uintptr_t)views->host_cpu64;
    host->ContextFlags = guest_flags | CONTEXT_DEBUG_REGISTERS;
    if (guest_xstate) set_extended_mask((void *)(host + 1), guest_xstate);
    NTSTATUS status = get_thread_context(thread, host);
    if (status < 0) wow64_native_failure_status("NtGetContextThread(AMD64 HOST)", status);
    bool amd64_host = host->SegCs == wow64_native_cs;
    /* Preserve the native SDK control record whenever either side uses AMD64,
     * including the compatibility CS of an x86 HOST. */
    if (!amd64_host && !amd64_guest) {
        host->ContextFlags = 0;
        transfer_teb64(env, true, teb64, false, false);
        return false;
    }
    views->guest_teb64_stack_installed = amd64_guest;
    void *storage = __builtin_alloca(guest_length);
    CONTEXT *guest = wow64_context_initialize_storage(storage, guest_flags | CONTEXT_DEBUG_REGISTERS);
    wow64_context_guest_export(cpu, guest);
    guest->Dr0 = debug[0];
    guest->Dr1 = debug[1];
    guest->Dr2 = debug[2];
    guest->Dr3 = debug[3];
    guest->Dr6 = debug[4];
    guest->Dr7 = debug[5];
    wow64_context_switch(env, thread, teb32, guest, NULL);
    return true;
}

bool wow64_native_context_resume(HANDLE thread, gaddr_t environment, BYTE *teb32)
{
    wow64_thread_context_t *env = (void *)environment;
    context_teb_views_t *views = env->views;
    CONTEXT *host = (CONTEXT *)(uintptr_t)views->host_cpu64;
    bool native_sdk = host->ContextFlags != 0;
    if (native_sdk) {
        wow64_context_switch(env, thread, teb32, NULL, host);
        host->ContextFlags = 0;
        views->guest_teb64_stack_installed = false;
    } else {
        transfer_teb64(env, false, teb64_from_teb32(teb32), false, false);
    }
    return native_sdk;
}
