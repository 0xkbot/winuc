#include "qemu/osdep.h"
#include "uc_priv.h"
#include "../runtime.h"
#if defined(_WIN64)
#include "context_amd64.h"
#else
#include "backend/runtime/wow64/runtime.h"
extern unsigned long _tls_index;
static runtime_cpu_segment_t amd64_code;
#endif

enum { X86_FXSAVE_BYTES = 160 + 8 * 16, X86_YMM_HIGH_BYTES = 8 * 16 };

uint64_t g_context_size = 0;
DWORD g_context_flags = 0;
uint64_t g_context_xstate = 0;

static void segment_read(runtime_cpu_segment_t * segment, WORD selector, unsigned index)
{
#if defined(_WIN64)
    context_amd64_segment_read(segment, selector, index == 5 ? (uintptr_t)NtCurrentTeb() : 0);
#else
    segment->selector = selector;
    segment->base = 0;
    segment->limit = 0;
    segment->flags = 0;
    if (selector) {
        unsigned attributes = 0, limit = 0;
        __asm__ volatile("lar %2, %0\n\tlsl %2, %1" : "=&r"(attributes), "=r"(limit) : "r"((unsigned)selector) : "cc");
        segment->limit = limit;
        segment->flags = attributes;
        LDT_ENTRY entry = {0};
        if (!GetThreadSelectorEntry(GetCurrentThread(), selector, &entry))
            common_failure_fatal("runtime_failure operation=GetThreadSelectorEntry error=%u", (unsigned)GetLastError());
        segment->base = entry.BaseLow | ((uint32_t)entry.HighWord.Bytes.BaseMid << 16)
            | ((uint32_t)entry.HighWord.Bytes.BaseHi << 24);
    }
    if (index == 4) segment->base = (uintptr_t)NtCurrentTeb();
#endif
}

void context_current_code_segment(runtime_cpu_segment_t * out)
{
    WORD selector = 0;
    __asm__ volatile("movw %%cs, %0" : "=r"(selector));
    segment_read(out, selector, 1);
}

void runtime_platform(runtime_platform_t * out)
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
#if !defined(_WIN64)
    out->segment[5].base = wow64_teb64_address(out->teb);
    out->amd64_code = amd64_code;
#endif
}

#if !defined(_WIN64)
void context_fx_to_fnsave(const uint8_t * fx, FLOATING_SAVE_AREA * floating)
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
    *floating = (FLOATING_SAVE_AREA){0};
    floating->ControlWord = control;
    floating->StatusWord = status;
    floating->TagWord = tags;
    floating->ErrorOffset = ip;
    floating->ErrorSelector = (DWORD)cs | ((DWORD)opcode << 16);
    floating->DataOffset = dp;
    floating->DataSelector = ds;
    for (unsigned i = 0; i < 8; ++i) memcpy(floating->RegisterArea + i * 10, fx + 32 + i * 16, 10);
}

void context_fnsave_to_fx(uint8_t * fx, const FLOATING_SAVE_AREA * floating)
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

DWORD context_cpu_read(runtime_cpu_state_t * cpu, const CONTEXT * source, DWORD flags, uint64_t xstate)
{
#if defined(_WIN64)
    context_amd64_read(cpu, source, flags, 0, (uintptr_t)NtCurrentTeb());
#else
    if ((flags & CONTEXT_INTEGER) == CONTEXT_INTEGER) {
        memcpy(&cpu->gpr[0], &source->Eax, sizeof(source->Eax));
        memcpy(&cpu->gpr[1], &source->Ecx, sizeof(source->Ecx));
        memcpy(&cpu->gpr[2], &source->Edx, sizeof(source->Edx));
        memcpy(&cpu->gpr[3], &source->Ebx, sizeof(source->Ebx));
        memcpy(&cpu->gpr[6], &source->Esi, sizeof(source->Esi));
        memcpy(&cpu->gpr[7], &source->Edi, sizeof(source->Edi));
    }
    if ((flags & CONTEXT_CONTROL) == CONTEXT_CONTROL) {
        cpu->pc = source->Eip;
        memcpy(&cpu->gpr[4], &source->Esp, sizeof(source->Esp));
        memcpy(&cpu->gpr[5], &source->Ebp, sizeof(source->Ebp));
        cpu->eflags = source->EFlags;
        segment_read(&cpu->segment[1], (WORD)source->SegCs, 1);
        segment_read(&cpu->segment[2], (WORD)source->SegSs, 2);
    }
    if ((flags & CONTEXT_SEGMENTS) == CONTEXT_SEGMENTS) {
        segment_read(&cpu->segment[0], (WORD)source->SegEs, 0);
        segment_read(&cpu->segment[3], (WORD)source->SegDs, 3);
        segment_read(&cpu->segment[4], (WORD)source->SegFs, 4);
        segment_read(&cpu->segment[5], (WORD)source->SegGs, 5);
    }
    if ((flags & CONTEXT_EXTENDED_REGISTERS) == CONTEXT_EXTENDED_REGISTERS)
        memcpy(cpu->fx, source->ExtendedRegisters, X86_FXSAVE_BYTES);
    else if ((flags & CONTEXT_FLOATING_POINT) == CONTEXT_FLOATING_POINT)
        context_fnsave_to_fx(cpu->fx, &source->FloatSave);
#endif
    if ((flags & CONTEXT_XSTATE) == CONTEXT_XSTATE) {
        DWORD length = 0;
        const void * avx = LocateXStateFeature((CONTEXT *)source, XSTATE_AVX, &length);
        /* A component not represented by this system CONTEXT does not overwrite Uc. */
        if (avx) {
            size_t bytes = sizeof(cpu->ymmh);
#if !defined(_WIN64)
            bytes = X86_YMM_HIGH_BYTES;
#endif
            if (xstate & XSTATE_MASK_AVX) memcpy(cpu->ymmh, avx, bytes);
            else memset(cpu->ymmh, 0, bytes);
        } else {
            flags &= ~(WOW64_CONTEXT_XSTATE & ~WOW64_CONTEXT_i386);
        }
    }
    return flags;
}

void context_cpu_write(const runtime_cpu_state_t * cpu, CONTEXT * target)
{
    DWORD flags = target->ContextFlags;
#if defined(_WIN64)
    context_amd64_write(cpu, target);
#else
    if ((flags & CONTEXT_INTEGER) == CONTEXT_INTEGER) {
        target->Eax = (DWORD)cpu->gpr[0]; target->Ecx = (DWORD)cpu->gpr[1];
        target->Edx = (DWORD)cpu->gpr[2]; target->Ebx = (DWORD)cpu->gpr[3];
        target->Edi = (DWORD)cpu->gpr[7]; target->Esi = (DWORD)cpu->gpr[6];
    }
    if ((flags & CONTEXT_CONTROL) == CONTEXT_CONTROL) {
        target->Eip = (DWORD)cpu->pc; target->Esp = (DWORD)cpu->gpr[4]; target->Ebp = (DWORD)cpu->gpr[5];
        target->EFlags = cpu->eflags;
        target->SegCs = cpu->segment[1].selector; target->SegSs = cpu->segment[2].selector;
    }
    if ((flags & CONTEXT_SEGMENTS) == CONTEXT_SEGMENTS) {
        target->SegEs = cpu->segment[0].selector; target->SegDs = cpu->segment[3].selector;
        target->SegFs = cpu->segment[4].selector; target->SegGs = cpu->segment[5].selector;
    }
    if ((flags & CONTEXT_EXTENDED_REGISTERS) == CONTEXT_EXTENDED_REGISTERS) {
        memcpy(target->ExtendedRegisters, cpu->fx, X86_FXSAVE_BYTES);
        memset(target->ExtendedRegisters + X86_FXSAVE_BYTES, 0,
            sizeof(target->ExtendedRegisters) - X86_FXSAVE_BYTES);
    }
    if ((flags & CONTEXT_FLOATING_POINT) == CONTEXT_FLOATING_POINT)
        context_fx_to_fnsave(cpu->fx, &target->FloatSave);
#endif
    if ((flags & CONTEXT_XSTATE) == CONTEXT_XSTATE && (g_context_xstate & XSTATE_MASK_AVX)) {
        DWORD length = 0;
        void * avx = LocateXStateFeature(target, XSTATE_AVX, &length);
#if defined(_WIN64)
        memcpy(avx, cpu->ymmh, sizeof(cpu->ymmh));
#else
        memcpy(avx, cpu->ymmh, X86_YMM_HIGH_BYTES);
#endif
    }
}

void context_guest_export(uc_engine * uc, CONTEXT * out)
{
    runtime_cpu_state_t cpu = {0};
    uc_win_cpu_state_get(uc, &cpu);
    context_cpu_write(&cpu, out);
}

static void context_merge_nx(context_thread_env_t * env, runtime_cpu_state_t * cpu)
{
    const runtime_cpu_state_t * source = &env->context_nx_cpu;
    DWORD flags = env->context_nx_flags;
    bool amd64 = !(flags & WOW64_CONTEXT_i386);

    if (flags & (WOW64_CONTEXT_INTEGER & ~WOW64_CONTEXT_i386)) {
        if (amd64) {
            memcpy(cpu->gpr, source->gpr, 4 * sizeof(uint64_t));
            memcpy(cpu->gpr + 5, source->gpr + 5, 11 * sizeof(uint64_t));
        } else {
            for (unsigned i = 0; i < 4; ++i) memcpy(&cpu->gpr[i], &source->gpr[i], sizeof(DWORD));
            memcpy(&cpu->gpr[6], &source->gpr[6], sizeof(DWORD));
            memcpy(&cpu->gpr[7], &source->gpr[7], sizeof(DWORD));
        }
    }
    if (flags & (WOW64_CONTEXT_CONTROL & ~WOW64_CONTEXT_i386)) {
        if (amd64) cpu->gpr[4] = source->gpr[4];
        else {
            memcpy(&cpu->gpr[4], &source->gpr[4], sizeof(DWORD));
            memcpy(&cpu->gpr[5], &source->gpr[5], sizeof(DWORD));
        }
        cpu->pc = source->pc;
        cpu->eflags = source->eflags;
        cpu->segment[1] = source->segment[1];
        cpu->segment[2] = source->segment[2];
    }
    if (flags & (WOW64_CONTEXT_SEGMENTS & ~WOW64_CONTEXT_i386)) {
        cpu->segment[0] = source->segment[0];
        memcpy(cpu->segment + 3, source->segment + 3, 3 * sizeof(cpu->segment[0]));
    }
    if (amd64) {
        if (flags & (WOW64_CONTEXT_FLOATING_POINT & ~WOW64_CONTEXT_i386))
            memcpy(cpu->fx, source->fx, sizeof(cpu->fx));
    } else if (flags & (WOW64_CONTEXT_EXTENDED_REGISTERS & ~WOW64_CONTEXT_i386)) {
        memcpy(cpu->fx, source->fx, X86_FXSAVE_BYTES);
    } else if (flags & (WOW64_CONTEXT_FLOATING_POINT & ~WOW64_CONTEXT_i386)) {
        memcpy(cpu->fx, source->fx, 24);
        memcpy(cpu->fx + 32, source->fx + 32, 8 * 16);
    }
    if (flags & (WOW64_CONTEXT_XSTATE & ~WOW64_CONTEXT_i386))
        memcpy(cpu->ymmh, source->ymmh, amd64 ? sizeof(cpu->ymmh) : X86_YMM_HIGH_BYTES);

    env->context_nx_flags = 0;
}

void context_guest_import_nx(uc_engine * uc, context_thread_env_t * env)
{
    runtime_cpu_state_t cpu = {0};
    uc_win_cpu_state_get(uc, &cpu);
    context_merge_nx(env, &cpu);
    uc_win_cpu_state_set(uc, &cpu);
}

#if !defined(_WIN64)
static void context_preserve_wow64_gs(runtime_cpu_state_t * cpu, const runtime_cpu_segment_t * gs)
{
    /* The x86 system format supplies the selector but no native GS base. */
    if (gs->selector == cpu->segment[5].selector
        && gs->base == wow64_teb64_address((uintptr_t)NtCurrentTeb()))
        cpu->segment[5].base = gs->base;
}

void context_resume_x86_nx(context_thread_env_t * env, runtime_cpu_state_t * cpu)
{
    if (!env->context_nx_flags) return;
    const runtime_cpu_segment_t gs = cpu->segment[5];
    context_merge_nx(env, cpu);
    context_preserve_wow64_gs(cpu, &gs);
}

void context_read_wow64_x86(runtime_cpu_state_t * cpu, const CONTEXT * source, DWORD flags, uint64_t xstate)
{
    const runtime_cpu_segment_t gs = cpu->segment[5];
    context_cpu_read(cpu, source, flags, xstate);
    context_preserve_wow64_gs(cpu, &gs);
}
#endif

void context_init(void)
{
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
    context_env_open(CONTEXT_ENV_ORIGIN_HOST);
    if (!context_veh_register())
        common_failure_fatal("runtime_failure operation=AddVectoredExceptionHandler error=%u", (unsigned)GetLastError());
}

#if !defined(_WIN64)
static const int wow64_debug_ids[] = {UC_X86_REG_DR0, UC_X86_REG_DR1, UC_X86_REG_DR2,
    UC_X86_REG_DR3, UC_X86_REG_DR6, UC_X86_REG_DR7};

void context_wow64_debug_read(uc_engine *uc, uint64_t *debug)
{
    for (unsigned i = 0; i < ARRAYSIZE(wow64_debug_ids); ++i) {
        size_t size = sizeof(debug[i]);
        uc_err error = uc->reg_read(uc->cpu->env_ptr, UC_MODE_64, wow64_debug_ids[i], &debug[i], &size);
        if (error != UC_ERR_OK)
            common_failure_fatal("runtime_failure operation=reg_read(AMD64 debug) error=%u", (unsigned)error);
    }
}

void context_wow64_debug_write(uc_engine *uc, const uint64_t *debug)
{
    for (unsigned i = 0; i < ARRAYSIZE(wow64_debug_ids); ++i) {
        size_t size = sizeof(debug[i]);
        int set_pc = 0;
        uc_err error = uc->reg_write(uc->cpu->env_ptr, UC_MODE_64, wow64_debug_ids[i], &debug[i], &size, &set_pc);
        if (error != UC_ERR_OK)
            common_failure_fatal("runtime_failure operation=reg_write(AMD64 debug) error=%u", (unsigned)error);
    }
}

void context_wow64_init(void)
{
    BYTE ** root = NULL;
    memcpy(&root, (const BYTE *)NtCurrentTeb() + 0x2c, sizeof(root));
    const BYTE * block = root[_tls_index];
    uint32_t context_offset = (uint32_t)((BYTE *)&runtime_host_tls_block.context.wow64 - block);
    uint32_t nx_cpu_offset = (uint32_t)((BYTE *)&runtime_host_tls_block.context.context_nx_cpu - block);
    uint32_t nx_flags_offset = (uint32_t)((BYTE *)&runtime_host_tls_block.context.context_nx_flags - block);
    uint64_t failed_operation = 0;
    NTSTATUS status = wow64_init(context_offset, nx_cpu_offset, nx_flags_offset,
        g_context_xstate, &amd64_code, &failed_operation);
    if (status < 0)
        common_failure_fatal("runtime_failure operation=%s status=0x%08x",
            (const char *)(uintptr_t)failed_operation, (unsigned)status);
}
#endif
