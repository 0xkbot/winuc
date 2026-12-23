#include "../runtime.h"

#if !defined(WINUC_WOW64)
uint64_t g_context_size = 0;
DWORD g_context_flags = 0;
uint64_t g_context_xstate = 0;
#endif

#if defined(WINUC_WOW64)
uint16_t context_host_cs = 0, context_host_ss = 0;
#endif

#if defined(WINUC_WOW64_NATIVE)
/* These are the real native SDK layout routines; context_ex remains opaque. */
NTSYSAPI NTSTATUS NTAPI RtlInitializeExtendedContext2(void *storage, DWORD flags,
    void **context_ex, uint64_t compaction_mask);
NTSYSAPI CONTEXT *NTAPI RtlLocateLegacyContext(void *context_ex, DWORD *length);
NTSTATUS context_system_prepare(void *storage, DWORD flags, uint64_t xstate, void *target)
{
    void *context_ex = NULL;
    NTSTATUS status = RtlInitializeExtendedContext2(storage, flags, &context_ex, xstate);
    if (status < 0) return status;
    DWORD length = 0;
    CONTEXT *context = RtlLocateLegacyContext(context_ex, &length);
    uint32_t address = (uint32_t)(uintptr_t)context;
    memcpy(target, &address, sizeof(address));
    return status;
}
#endif

static void segment_read(runtime_cpu_segment_t * segment, WORD selector, unsigned index)
{
    segment->selector = selector;
    segment->base = 0;
    segment->limit = 0;
    segment->flags = 0;
    if (selector) {
        unsigned attributes = 0, limit = 0;
        __asm__ volatile("lar %2, %0\n\tlsl %2, %1" : "=r"(attributes), "=r"(limit) : "r"((unsigned)selector) : "cc");
        segment->limit = limit;
        segment->flags = attributes;
#if !defined(_WIN64)
        LDT_ENTRY entry = {0};
        if (!GetThreadSelectorEntry(GetCurrentThread(), selector, &entry))
            common_failure_fatal("runtime_failure operation=GetThreadSelectorEntry error=%u", (unsigned)GetLastError());
        segment->base = entry.BaseLow | ((uint32_t)entry.HighWord.Bytes.BaseMid << 16)
            | ((uint32_t)entry.HighWord.Bytes.BaseHi << 24);
#endif
    }
#if defined(_WIN64)
    if (index == 5) segment->base = (uintptr_t)NtCurrentTeb();
#else
    if (index == 4) segment->base = (uintptr_t)NtCurrentTeb();
#endif
}

#if defined(WINUC_WOW64_NATIVE)
void runtime_x86_platform_native(runtime_x86_platform_t *out)
{
    WORD cs = 0;
    __asm__ volatile("movw %%cs, %0" : "=r"(cs));
    segment_read(&out->amd64_cs_segment, cs, 1);
    out->teb64 = (uintptr_t)NtCurrentTeb();
}
#endif

void runtime_x86_platform(runtime_x86_platform_t * out)
{
    WORD selectors[6] = {0};
    __asm__ volatile("movw %%es, %0" : "=r"(selectors[0]));
    __asm__ volatile("movw %%cs, %0" : "=r"(selectors[1]));
    __asm__ volatile("movw %%ss, %0" : "=r"(selectors[2]));
    __asm__ volatile("movw %%ds, %0" : "=r"(selectors[3]));
    __asm__ volatile("movw %%fs, %0" : "=r"(selectors[4]));
    __asm__ volatile("movw %%gs, %0" : "=r"(selectors[5]));
    out->teb = (uintptr_t)NtCurrentTeb();
    for (unsigned i = 0; i < 6; ++i) segment_read(&out->segment[i], selectors[i], i);
#if defined(WINUC_WOW64)
    extern void wow64_x86_platform_native(runtime_x86_platform_t *);
    wow64_x86_platform_native(out);
#elif defined(_WIN64)
    out->amd64_cs_segment = out->segment[1];
    out->teb64 = out->teb;
#endif
}

#if !defined(_WIN64) || defined(WINUC_WOW64_NATIVE)
void context_fx_to_fnsave(const uint8_t * fx, context_floating_save_t * floating)
{
    uint16_t control = 0, status = 0, opcode = 0, cs = 0, ds = 0;
    uint32_t ip = 0, dp = 0;
    memcpy(&control, fx, 2); memcpy(&status, fx + 2, 2);
    memcpy(&opcode, fx + 6, 2); memcpy(&ip, fx + 8, 4);
    memcpy(&cs, fx + 12, 2); memcpy(&dp, fx + 16, 4); memcpy(&ds, fx + 20, 2);
    unsigned top = (status >> 11) & 7;
    uint16_t tags = 0;
    for (unsigned physical = 0; physical < 8; ++physical) {
        unsigned logical = (physical + 8 - top) & 7;
        unsigned tag = 3;
        if (fx[4] & (1u << physical)) {
            uint64_t significand = 0;
            uint16_t exponent = 0;
            memcpy(&significand, fx + 32 + logical * 16, 8);
            memcpy(&exponent, fx + 40 + logical * 16, 2);
            exponent &= 0x7fff;
            if (!exponent && !significand) tag = 1;
            else if (!exponent || exponent == 0x7fff || !(significand >> 63)) tag = 2;
            else tag = 0;
        }
        tags |= (uint16_t)(tag << (physical * 2));
    }
    floating->ControlWord = control;
    floating->StatusWord = status;
    floating->TagWord = tags;
    floating->ErrorOffset = ip;
    floating->ErrorSelector = (DWORD)cs | ((DWORD)opcode << 16);
    floating->DataOffset = dp;
    floating->DataSelector = ds;
    for (unsigned i = 0; i < 8; ++i) memcpy(floating->RegisterArea + i * 10, fx + 32 + i * 16, 10);
    floating->Cr0NpxState = 0;
}

void context_fnsave_to_fx(uint8_t * fx, const context_floating_save_t * floating)
{
    uint16_t control = (uint16_t)floating->ControlWord;
    uint16_t status = (uint16_t)floating->StatusWord;
    uint16_t opcode = (uint16_t)(floating->ErrorSelector >> 16);
    uint16_t cs = (uint16_t)floating->ErrorSelector, ds = (uint16_t)floating->DataSelector;
    memcpy(fx, &control, 2); memcpy(fx + 2, &status, 2);
    fx[4] = 0;
    for (unsigned i = 0; i < 8; ++i) {
        if (((floating->TagWord >> (i * 2)) & 3) != 3) fx[4] |= (uint8_t)(1u << i);
        memcpy(fx + 32 + i * 16, floating->RegisterArea + i * 10, 10);
    }
    memcpy(fx + 6, &opcode, 2); memcpy(fx + 8, &floating->ErrorOffset, 4);
    memcpy(fx + 12, &cs, 2); memcpy(fx + 16, &floating->DataOffset, 4); memcpy(fx + 20, &ds, 2);
}
#endif

#if !defined(WINUC_WOW64)
void context_guest_export(uc_engine *uc, void *out)
{
    uc_win_x86_context_get(uc, out);
}

void context_guest_save(const void *source, DWORD flags, uint64_t xstate)
{
#if defined(WINUC_WOW64_NATIVE)
    const BYTE *teb64 = (const BYTE *)NtCurrentTeb();
    int32_t displacement = 0;
    memcpy(&displacement, teb64 + 0x180c, sizeof(displacement));
    uint32_t root = 0, block = 0, address = 0;
    memcpy(&root, teb64 + displacement + 0x2c, 4);
    memcpy(&block, (const BYTE *)(uintptr_t)root + common_tls_module_index * 4, 4);
    memcpy(&address, (const BYTE *)(uintptr_t)(block + runtime_tls_block_offset) + runtime_tls_context_offset, 4);
    context_thread_env_t *env = (context_thread_env_t *)(uintptr_t)address;
#else
    runtime_host_tls_t *tls = common_host_tls_slot ? common_thread_tls() : &runtime_host_tls_block;
    context_thread_env_t *env = tls->context;
#endif
#if defined(WINUC_WOW64_NATIVE)
    CONTEXT *target = env->guest_context;
    DWORD native_flags = CONTEXT_AMD64 | (flags & 0x5f);
    if (flags & 0x20) native_flags = (native_flags & ~0x20u) | 8;
    target->ContextFlags = g_context_flags | CONTEXT_FLOATING_POINT | CONTEXT_DEBUG_REGISTERS;
    if (flags & WOW64_CONTEXT_i386) {
        const WOW64_CONTEXT *input = source;
        if (flags & 2) {
            target->Rax = input->Eax; target->Rcx = input->Ecx; target->Rdx = input->Edx;
            target->Rbx = input->Ebx; target->Rsi = input->Esi; target->Rdi = input->Edi;
        }
        if (flags & 1) {
            target->Rip = input->Eip; target->Rsp = input->Esp; target->Rbp = input->Ebp;
            target->SegCs = input->SegCs; target->SegSs = input->SegSs; target->EFlags = input->EFlags;
        }
        if (flags & 4) {
            target->SegEs = input->SegEs; target->SegDs = input->SegDs;
            target->SegFs = input->SegFs; target->SegGs = input->SegGs;
        }
        if (flags & 0x20) {
            memcpy(&target->FltSave, input->ExtendedRegisters, 288);
            target->MxCsr = target->FltSave.MxCsr;
        } else if (flags & 8) context_fnsave_to_fx((BYTE *)&target->FltSave, &input->FloatSave);
        if (flags & 0x40) {
            __declspec(dllimport) void *NTAPI RtlLocateExtendedFeature(void *, DWORD, DWORD *);
            DWORD length = 0;
            void *from = RtlLocateExtendedFeature((void *)(input + 1), XSTATE_AVX, &length);
            void *to = RtlLocateExtendedFeature(target + 1, XSTATE_AVX, &length);
            if (from) {
                if (xstate & XSTATE_MASK_AVX) memcpy(to, from, 128);
                else memset(to, 0, 128);
            }
        }
    } else {
        __declspec(dllimport) NTSTATUS NTAPI RtlCopyContext(CONTEXT *, DWORD, const CONTEXT *);
        NTSTATUS status = RtlCopyContext(target, native_flags, source);
        if (status < 0) common_failure_fatal("runtime_failure operation=RtlCopyContext(NX) status=0x%08x", (unsigned)status);
    }
#else
    env->guest_context->ContextFlags = g_context_flags | CONTEXT_FLOATING_POINT | CONTEXT_DEBUG_REGISTERS;
    if (g_context_xstate && !SetXStateFeaturesMask(env->guest_context, g_context_xstate))
        common_failure_fatal("runtime_failure operation=SetXStateFeaturesMask(NX) error=%u", (unsigned)GetLastError());
    if (!CopyContext(env->guest_context, flags, (CONTEXT *)source))
        common_failure_fatal("runtime_failure operation=CopyContext(NX) error=%u", (unsigned)GetLastError());
#endif
    env->guest_source_flags = flags;
    env->guest_source_xstate = xstate;
}

void context_guest_import(uc_engine *uc)
{
    runtime_host_tls_t *tls = common_thread_tls();
#if defined(WINUC_WOW64_NATIVE)
    uint32_t address = 0;
    memcpy(&address, (const BYTE *)tls + runtime_tls_context_offset, sizeof(address));
    context_thread_env_t *env = (context_thread_env_t *)(uintptr_t)address;
#else
    context_thread_env_t *env = tls->context;
#endif
    uc_win_x86_context_set(uc, env->guest_context, env->guest_source_flags & ~0x10u, env->guest_source_xstate);
}

#endif

#if defined(WINUC_WOW64_NATIVE)
NTSYSAPI NTSTATUS NTAPI RtlGetExtendedContextLength2(DWORD, DWORD *, uint64_t);
NTSYSAPI uint64_t NTAPI RtlGetEnabledExtendedFeatures(uint64_t);
#define CONTEXT_NATIVE_IMPORTS(X) \
    X(RtlCreateUserStack) X(NtCompareObjects) X(NtDuplicateObject) X(NtClose) X(NtContinue) X(NtRaiseException) X(NtGetContextThread) X(NtSetContextThread) \
    X(NtQueryInformationThread) X(NtQueryVirtualMemory) \
    X(RtlInitializeExtendedContext2) X(RtlLocateLegacyContext) \
    X(RtlGetExtendedContextLength2) X(RtlGetEnabledExtendedFeatures) \
    X(RtlCopyContext) X(RtlLocateExtendedFeature) \
    X(RtlGetExtendedFeaturesMask) X(RtlSetExtendedFeaturesMask) \
    X(RtlAddVectoredExceptionHandler) X(RtlRemoveVectoredExceptionHandler) \
    X(RtlAddFunctionTable) X(__C_specific_handler)
#define DECLARE_IMPORT(name) void *__imp_##name;
CONTEXT_NATIVE_IMPORTS(DECLARE_IMPORT)
#undef DECLARE_IMPORT
extern const BYTE runtime_functions_begin[], runtime_functions_end[];
extern const IMAGE_DOS_HEADER __ImageBase;
void context_init(gaddr_t ntdll)
{
    gaddr_t address = 0;
#define BIND_IMPORT(name) \
    if (!pe_export_lookup(ntdll, #name, &address)) \
        common_failure_fatal("runtime_failure operation=context_init export=%s", #name); \
    __imp_##name = (void *)(uintptr_t)address;
    CONTEXT_NATIVE_IMPORTS(BIND_IMPORT)
#undef BIND_IMPORT
    if (!RtlAddFunctionTable((RUNTIME_FUNCTION *)runtime_functions_begin,
        (DWORD)((runtime_functions_end - runtime_functions_begin) / sizeof(RUNTIME_FUNCTION)),
        (DWORD64)(uintptr_t)&__ImageBase))
        common_failure_fatal("runtime_failure operation=RtlAddFunctionTable");

    g_context_xstate = RtlGetEnabledExtendedFeatures(XSTATE_MASK_LEGACY | XSTATE_MASK_AVX);
    g_context_flags = CONTEXT_CONTROL | CONTEXT_INTEGER | CONTEXT_SEGMENTS | CONTEXT_FLOATING_POINT;
    if (g_context_xstate & XSTATE_MASK_AVX) g_context_flags |= CONTEXT_XSTATE;
    DWORD length = 0;
    NTSTATUS status = RtlGetExtendedContextLength2(g_context_flags | CONTEXT_DEBUG_REGISTERS, &length, g_context_xstate);
    if (status < 0) common_failure_fatal("runtime_failure operation=RtlGetExtendedContextLength2 status=0x%08x", (unsigned)status);
    g_context_size = length;

}
#elif defined(WINUC_WOW64)
void context_init(void)
{
    extern void wow64_context_init(gaddr_t ntdll);
    extern gaddr_t wow64_ntdll_base(void);
    extern unsigned long _tls_index;
    BYTE **root = NULL;
    memcpy(&root, (const BYTE *)NtCurrentTeb() + 0x2c, sizeof(root));
    runtime_tls_block_offset = (uint32_t)((BYTE *)&runtime_host_tls_block - root[_tls_index]);
    __asm__ volatile("movw %%cs, %0" : "=r"(context_host_cs));
    __asm__ volatile("movw %%ss, %0" : "=r"(context_host_ss));
    wow64_context_init(wow64_ntdll_base());
    context_env_prepare();
    context_env_open(CONTEXT_ENV_ORIGIN_HOST);
    extern bool wow64_context_veh_register(void);
    if (!wow64_context_veh_register())
        common_failure_fatal("runtime_failure operation=RtlAddVectoredExceptionHandler");
    if (!context_veh_register())
        common_failure_fatal("runtime_failure operation=AddVectoredExceptionHandler error=%u", (unsigned)GetLastError());
}
#else
void context_init(void)
{
#if !defined(_WIN64)
    extern unsigned long _tls_index;
    BYTE **root = NULL;
    memcpy(&root, (const BYTE *)NtCurrentTeb() + 0x2c, sizeof(root));
    runtime_tls_block_offset = (uint32_t)((BYTE *)&runtime_host_tls_block - root[_tls_index]);
#endif
    g_context_xstate = GetEnabledXStateFeatures() & (XSTATE_MASK_LEGACY | XSTATE_MASK_AVX);
    g_context_flags = CONTEXT_CONTROL | CONTEXT_INTEGER | CONTEXT_SEGMENTS;
#if defined(_WIN64)
    g_context_flags |= CONTEXT_FLOATING_POINT;
#else
    g_context_flags |= CONTEXT_EXTENDED_REGISTERS;
#endif
    if (g_context_xstate & XSTATE_MASK_AVX) g_context_flags |= CONTEXT_XSTATE;
    DWORD length = 0;
    CONTEXT * context = NULL;
    BOOL result = InitializeContext2(NULL, g_context_flags | CONTEXT_FLOATING_POINT | CONTEXT_DEBUG_REGISTERS,
        &context, &length, g_context_xstate);
    DWORD error = GetLastError();
    if (!result && error != ERROR_INSUFFICIENT_BUFFER)
        common_failure_fatal("runtime_failure operation=InitializeContext2 error=%u", (unsigned)error);
    g_context_size = length;
    context_env_prepare();
    context_env_open(CONTEXT_ENV_ORIGIN_HOST);
    if (!context_veh_register())
        common_failure_fatal("runtime_failure operation=AddVectoredExceptionHandler error=%u", (unsigned)GetLastError());
}

#endif
