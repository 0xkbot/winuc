/* Included by the owning Unicorn target, and compiled separately for the
 * native SDK ABI. CPU types below supply constants only in the native unit. */
#ifndef WINUC_UC_CONTEXT_EMBEDDED
#include "qemu/osdep.h"
#include "cpu.h"
#include "backend/runtime/context/context.h"
#include "backend/runtime/uc_context.h"
#endif
#include "win_fp.h"
#if defined(WINUC_WOW64_NATIVE)
NTSYSAPI void *NTAPI RtlLocateExtendedFeature(void *, DWORD, DWORD *);
#define LocateXStateFeature(context, feature, length) \
    RtlLocateExtendedFeature((CONTEXT *)(context) + 1, feature, length)
#endif
#ifdef WINUC_UC_CONTEXT_NATIVE
#include "win_cc.h"
#endif

static uint64_t cpu_value(const void *p, uint32_t offset, unsigned size)
{
    uint64_t value = 0;
    memcpy(&value, (const char *)p + offset, size);
    return value;
}
static void cpu_assign(void *p, uint32_t offset, unsigned size, uint64_t value)
{
    memcpy((char *)p + offset, &value, size);
}
static void *cpu_environment(uc_engine *uc)
{
    const uc_win_cpu_layout_t *l = &uc_win_cpu_layout;
    uintptr_t cpu = (uintptr_t)cpu_value(uc, l->cpu, l->pointer_size);
    return (void *)(uintptr_t)cpu_value((void *)cpu, l->env, l->pointer_size);
}
#define GET(f, n) cpu_value(env, l->f, n)
#define SET(f, n, v) cpu_assign(env, l->f, n, v)

static uint32_t context_eflags(void *env)
{
    const uc_win_cpu_layout_t *l = &uc_win_cpu_layout;
#ifdef WINUC_UC_CONTEXT_NATIVE
    uint32_t cc = win_cc_compute_all(GET(cc_dst, 8), GET(cc_src, 8), GET(cc_src2, 8), GET(cc_op, 4));
#else
    uint32_t cc = cpu_cc_compute_all((CPUX86State *)env, GET(cc_op, 4));
#endif
    return (GET(eflags, 4) & ~(CC_O | CC_S | CC_Z | CC_A | CC_P | CC_C | DF_MASK)) | cc | (GET(df, 4) & DF_MASK);
}
static void context_flags_set(void *env, uint32_t flags)
{
    const uc_win_cpu_layout_t *l = &uc_win_cpu_layout;
    SET(cc_src, 8, flags & (CC_O | CC_S | CC_Z | CC_A | CC_P | CC_C));
    SET(cc_op, 4, CC_OP_EFLAGS);
    SET(df, 4, 1 - 2 * ((flags >> 10) & 1));
    SET(eflags, 4, flags | 2);
}

static void context_fp_get(void *env, uint8_t fx[512], unsigned count, bool amd64)
{
    const uc_win_cpu_layout_t *l = &uc_win_cpu_layout;
    uint16_t cw = GET(fpuc, 2), sw = (GET(fpus, 2) & ~0x3800) | ((GET(fpstt, 4) & 7) << 11);
    uint16_t op = GET(fpop, 2); uint32_t mxcsr = GET(mxcsr, 4), mask = 0xffff;
    memset(fx, 0, 512);
    memcpy(fx, &cw, 2); memcpy(fx + 2, &sw, 2); memcpy(fx + 6, &op, 2);
    for (unsigned i = 0; i < 8; ++i) fx[4] |= (cpu_value(env, l->tags[i], 1) ^ 1) << i;
    uint64_t ip = GET(fpip, 8), dp = GET(fpdp, 8);
    memcpy(fx + 8, &ip, amd64 ? 8 : 4); memcpy(fx + 16, &dp, amd64 ? 8 : 4);
    if (!amd64) {
        uint16_t cs = GET(fpcs, 2), ds = GET(fpds, 2);
        memcpy(fx + 12, &cs, 2); memcpy(fx + 20, &ds, 2);
    }
    memcpy(fx + 24, &mxcsr, 4); memcpy(fx + 28, &mask, 4);
    for (unsigned i = 0; i < 8; ++i) {
        unsigned st = (GET(fpstt, 4) + i) & 7;
        memcpy(fx + 32 + 16 * i, (char *)env + l->st_low[st], 8);
        memcpy(fx + 40 + 16 * i, (char *)env + l->st_high[st], 2);
    }
    for (unsigned i = 0; i < count; ++i) for (unsigned q = 0; q < 2; ++q)
        memcpy(fx + 160 + 16 * i + 8 * q, (char *)env + l->xmm[i][q], 8);
}
static void context_fp_set(void *env, const uint8_t fx[512], unsigned count, bool amd64, bool sse)
{
    const uc_win_cpu_layout_t *l = &uc_win_cpu_layout;
    uint16_t cw = 0, sw = 0; memcpy(&cw, fx, 2); memcpy(&sw, fx + 2, 2);
    SET(fpuc, 2, cw); SET(fpus, 2, sw & ~0x3800); SET(fpstt, 4, (sw >> 11) & 7);
    memcpy((char *)env + l->fpop, fx + 6, 2);
    memcpy((char *)env + l->fpip, fx + 8, amd64 ? 8 : 4);
    memcpy((char *)env + l->fpdp, fx + 16, amd64 ? 8 : 4);
    if (!amd64) {
        memcpy((char *)env + l->fpcs, fx + 12, 2); memcpy((char *)env + l->fpds, fx + 20, 2);
    }
    for (unsigned i = 0; i < 8; ++i) {
        unsigned st = ((sw >> 11) + i) & 7;
        cpu_assign(env, l->tags[i], 1, ((fx[4] >> i) & 1) ^ 1);
        memcpy((char *)env + l->st_low[st], fx + 32 + 16 * i, 8);
        memcpy((char *)env + l->st_high[st], fx + 40 + 16 * i, 2);
    }
    win_update_fp_status(cw, (float_status *)((char *)env + l->fp_status));
    if (sse) {
        uint32_t mxcsr = 0; memcpy(&mxcsr, fx + 24, 4); SET(mxcsr, 4, mxcsr);
        win_update_mxcsr_status(mxcsr, (float_status *)((char *)env + l->fp_status),
            (float_status *)((char *)env + l->sse_status), true);
        for (unsigned i = 0; i < count; ++i) for (unsigned q = 0; q < 2; ++q)
            memcpy((char *)env + l->xmm[i][q], fx + 160 + 16 * i + 8 * q, 8);
    }
}

/* A system context provides selectors, not a second logical segment cache.
 * Descriptor attributes come from the actual thread's architecture; FS/GS bases
 * already belong to this Uc's TEB view and survive Get/SetContext. */
static void context_segment_cache_set(void *env, unsigned index, uint16_t selector, uint64_t base, uint32_t limit, uint32_t flags)
{
    const uc_win_cpu_layout_t *l = &uc_win_cpu_layout;
    cpu_assign(env, l->segment[index][1], 8, base);
    cpu_assign(env, l->segment[index][0], 4, selector);
    cpu_assign(env, l->segment[index][2], 4, limit);
    cpu_assign(env, l->segment[index][3], 4, flags);
    if (index == R_CS) {
        uint32_t hf = GET(hflags, 4);
        hf &= ~(HF_CS32_MASK | HF_CS64_MASK);
        if ((hf & HF_LMA_MASK) && (flags & DESC_L_MASK)) hf |= HF_CS32_MASK | HF_CS64_MASK;
        else hf |= (flags & DESC_B_MASK) >> (DESC_B_SHIFT - HF_CS32_SHIFT);
        SET(hflags, 4, hf);
    }
    uint32_t hf = GET(hflags, 4);
    if (index == R_SS) hf = (hf & ~HF_CPL_MASK) | ((flags >> DESC_DPL_SHIFT) & 3);
    uint32_t next = (cpu_value(env,l->segment[R_SS][3],4) & DESC_B_MASK) >> (DESC_B_SHIFT-HF_SS32_SHIFT);
    if (!(hf & HF_CS64_MASK)) {
        if (!(GET(cr0,8) & CR0_PE_MASK) || (GET(eflags,4) & VM_MASK) || !(hf & HF_CS32_MASK)) next |= HF_ADDSEG_MASK;
        else next |= ((cpu_value(env,l->segment[R_DS][1],8) | cpu_value(env,l->segment[R_ES][1],8) | cpu_value(env,l->segment[R_SS][1],8)) != 0) << HF_ADDSEG_SHIFT;
    }
    SET(hflags,4,(hf & ~(HF_SS32_MASK | HF_ADDSEG_MASK)) | next);
}

static void context_segment_set(void *env, unsigned index, uint16_t selector)
{
    const uc_win_cpu_layout_t *l = &uc_win_cpu_layout;
    uint32_t flags = 0, limit = 0;
    if (selector) __asm__ volatile("lar %2, %0\n\tlsl %2, %1" : "=r"(flags), "=r"(limit) : "r"((unsigned)selector) : "cc");
    context_segment_cache_set(env,index,selector,cpu_value(env,l->segment[index][1],8),limit,flags);
}
uc_err uc_win_x86_segment_write(void *env, unsigned index, unsigned selector, uint64_t table_base, uint32_t table_limit)
{
    const uc_win_cpu_layout_t *l = &uc_win_cpu_layout;
    uint32_t cpl = GET(hflags,4) & HF_CPL_MASK;
    if ((selector & 0xfffc) == 0) {
        if (index == R_CS || index == R_SS) {
            return UC_ERR_EXCEPTION;
        }
        context_segment_cache_set(env, index, selector, 0, 0, 0);
        return UC_ERR_OK;
    }
    uint32_t offset = selector & ~7u;
    if (offset + 7 > table_limit) return UC_ERR_EXCEPTION;
    uint32_t descriptor[2] = {0};
    __try {
        memcpy(descriptor, (const void *)(uintptr_t)(table_base + offset), sizeof(descriptor));
    } __except(EXCEPTION_EXECUTE_HANDLER) {
        return UC_ERR_EXCEPTION;
    }
    uint32_t high = descriptor[1];
    uint32_t rpl = selector & 3, dpl = (high >> DESC_DPL_SHIFT) & 3;
    if (!(high & DESC_S_MASK) || !(high & DESC_P_MASK)) {
        return UC_ERR_EXCEPTION;
    }
    if (index == R_CS) {
        if (!(high & DESC_CS_MASK) || rpl != cpl ||
            ((high & DESC_C_MASK) ? dpl > cpl : dpl != cpl) ||
            ((high & (DESC_L_MASK | DESC_B_MASK)) == (DESC_L_MASK | DESC_B_MASK))) {
            return UC_ERR_EXCEPTION;
        }
    } else if (index == R_SS) {
        if ((high & DESC_CS_MASK) || !(high & DESC_W_MASK) || rpl != cpl || dpl != cpl) {
            return UC_ERR_EXCEPTION;
        }
    } else if (((high & (DESC_CS_MASK | DESC_R_MASK)) == DESC_CS_MASK) ||
               ((!(high & DESC_CS_MASK) || !(high & DESC_C_MASK)) && (dpl < cpl || dpl < rpl))) {
        return UC_ERR_EXCEPTION;
    }
    uint32_t limit = (descriptor[0] & 0xffffu) | (high & 0x000f0000u);
    if (high & DESC_G_MASK) {
        limit = (limit << 12) | 0xfffu;
    }
    uint64_t base = (descriptor[0] >> 16) | ((high & 0xffu) << 16) | (high & 0xff000000u);
    context_segment_cache_set(env, index, selector, base, limit, high);
    return UC_ERR_OK;
}

void uc_win_x86_context_get(uc_engine *uc, CONTEXT *out)
{
    void *env = cpu_environment(uc); const uc_win_cpu_layout_t *l = &uc_win_cpu_layout;
    DWORD flags = out->ContextFlags;
#if defined(_WIN64)
    unsigned count = 16; bool amd64 = true;
    if ((flags & CONTEXT_INTEGER) == CONTEXT_INTEGER) {
        uint64_t *gpr = &out->Rax;
        for (unsigned i = 0; i < 16; ++i) if (i != 4) gpr[i] = cpu_value(env, l->regs[i], 8);
    }
    if ((flags & CONTEXT_CONTROL) == CONTEXT_CONTROL) { out->Rip = GET(eip, 8); out->Rsp = cpu_value(env, l->regs[4], 8); }
#else
    unsigned count = 8; bool amd64 = false;
    if ((flags & CONTEXT_INTEGER) == CONTEXT_INTEGER) {
        out->Eax = cpu_value(env,l->regs[0],4); out->Ecx = cpu_value(env,l->regs[1],4);
        out->Edx = cpu_value(env,l->regs[2],4); out->Ebx = cpu_value(env,l->regs[3],4);
        out->Esi = cpu_value(env,l->regs[6],4); out->Edi = cpu_value(env,l->regs[7],4);
    }
    if ((flags & CONTEXT_CONTROL) == CONTEXT_CONTROL) { out->Eip = GET(eip, 8); out->Esp = cpu_value(env,l->regs[4],4); out->Ebp = cpu_value(env,l->regs[5],4); }
#endif
    if ((flags & CONTEXT_CONTROL) == CONTEXT_CONTROL) {
        out->EFlags = context_eflags(env); out->SegCs = cpu_value(env,l->segment[R_CS][0],4); out->SegSs = cpu_value(env,l->segment[R_SS][0],4);
    }
    if ((flags & CONTEXT_SEGMENTS) == CONTEXT_SEGMENTS) {
        out->SegEs = cpu_value(env,l->segment[R_ES][0],4); out->SegDs = cpu_value(env,l->segment[R_DS][0],4);
        out->SegFs = cpu_value(env,l->segment[R_FS][0],4); out->SegGs = cpu_value(env,l->segment[R_GS][0],4);
    }
    uint8_t fx[512];
#if defined(_WIN64)
    if ((flags & CONTEXT_FLOATING_POINT) == CONTEXT_FLOATING_POINT) {
        context_fp_get(env, fx, count, amd64); memcpy(&out->FltSave,fx,512); out->MxCsr = GET(mxcsr,4);
    }
#else
    if ((flags & CONTEXT_EXTENDED_REGISTERS) == CONTEXT_EXTENDED_REGISTERS || (flags & CONTEXT_FLOATING_POINT) == CONTEXT_FLOATING_POINT) {
        context_fp_get(env, fx, count, amd64);
        if ((flags & CONTEXT_EXTENDED_REGISTERS) == CONTEXT_EXTENDED_REGISTERS) memcpy(out->ExtendedRegisters,fx,512);
        if ((flags & CONTEXT_FLOATING_POINT) == CONTEXT_FLOATING_POINT) context_fx_to_fnsave(fx,&out->FloatSave);
    }
#endif
    if ((flags & CONTEXT_DEBUG_REGISTERS) == CONTEXT_DEBUG_REGISTERS) {
        out->Dr0=cpu_value(env,l->debug[0],8); out->Dr1=cpu_value(env,l->debug[1],8); out->Dr2=cpu_value(env,l->debug[2],8); out->Dr3=cpu_value(env,l->debug[3],8); out->Dr6=cpu_value(env,l->debug[6],8); out->Dr7=cpu_value(env,l->debug[7],8);
    }
    if ((flags & CONTEXT_XSTATE) == CONTEXT_XSTATE) {
        DWORD length=0; uint8_t *avx=LocateXStateFeature(out,XSTATE_AVX,&length);
        if (avx) for (unsigned i=0;i<count;++i) for(unsigned q=0;q<2;++q) memcpy(avx+16*i+8*q,(char*)env+l->xmm[i][q+2],8);
    }
}

void uc_win_x86_context_set(uc_engine *uc, const CONTEXT *source, DWORD flags, uint64_t xstate)
{
    void *env=cpu_environment(uc); const uc_win_cpu_layout_t *l=&uc_win_cpu_layout;
#if defined(_WIN64)
    /* Normalized x86 input retains its source architecture flag. */
    bool amd64 = (flags & CONTEXT_AMD64) != 0; unsigned count=amd64?16:8, width=amd64?8:4;
    bool sse = amd64 || (flags & 0x20);
    DWORD groups=flags & 0xffff;
    if (!amd64 && (groups & 0x20)) groups |= 0x8;
    flags=groups | CONTEXT_AMD64;
    if ((flags & CONTEXT_INTEGER)==CONTEXT_INTEGER) { const uint64_t *gpr=&source->Rax; for(unsigned i=0;i<count;++i) if(i!=4 && (amd64 || i!=5)) cpu_assign(env,l->regs[i],width,gpr[i]); }
    if ((flags & CONTEXT_CONTROL)==CONTEXT_CONTROL) { SET(eip,8,source->Rip); cpu_assign(env,l->regs[4],width,source->Rsp); if (!amd64) cpu_assign(env,l->regs[5],4,source->Rbp); }
#else
    bool amd64=false; unsigned count=8, width=4;
    if ((flags & CONTEXT_INTEGER)==CONTEXT_INTEGER) {
        cpu_assign(env,l->regs[0],4,source->Eax); cpu_assign(env,l->regs[1],4,source->Ecx); cpu_assign(env,l->regs[2],4,source->Edx); cpu_assign(env,l->regs[3],4,source->Ebx); cpu_assign(env,l->regs[6],4,source->Esi); cpu_assign(env,l->regs[7],4,source->Edi);
    }
    if ((flags & CONTEXT_CONTROL)==CONTEXT_CONTROL) { SET(eip,8,source->Eip); cpu_assign(env,l->regs[4],4,source->Esp); cpu_assign(env,l->regs[5],4,source->Ebp); }
#endif
    if ((flags & CONTEXT_CONTROL)==CONTEXT_CONTROL) { context_flags_set(env,source->EFlags); context_segment_set(env,R_CS,source->SegCs); context_segment_set(env,R_SS,source->SegSs); }
    if ((flags & CONTEXT_SEGMENTS)==CONTEXT_SEGMENTS) { context_segment_set(env,R_ES,source->SegEs); context_segment_set(env,R_DS,source->SegDs); context_segment_set(env,R_FS,source->SegFs); context_segment_set(env,R_GS,source->SegGs); }
    uint8_t fx[512];
#if defined(_WIN64)
    if ((flags & CONTEXT_FLOATING_POINT)==CONTEXT_FLOATING_POINT) { memcpy(fx,&source->FltSave,512); memcpy(fx+24,&source->MxCsr,4); context_fp_set(env,fx,count,amd64,sse); }
#else
    if ((flags & CONTEXT_EXTENDED_REGISTERS)==CONTEXT_EXTENDED_REGISTERS) context_fp_set(env,source->ExtendedRegisters,count,amd64,true);
    else if ((flags & CONTEXT_FLOATING_POINT)==CONTEXT_FLOATING_POINT) { context_fp_get(env,fx,count,amd64); context_fnsave_to_fx(fx,&source->FloatSave); context_fp_set(env,fx,count,amd64,false); }
#endif
    if ((flags & CONTEXT_DEBUG_REGISTERS)==CONTEXT_DEBUG_REGISTERS) {
        cpu_assign(env,l->debug[0],width,source->Dr0); cpu_assign(env,l->debug[1],width,source->Dr1); cpu_assign(env,l->debug[2],width,source->Dr2); cpu_assign(env,l->debug[3],width,source->Dr3); cpu_assign(env,l->debug[6],width,source->Dr6); cpu_assign(env,l->debug[7],width,source->Dr7);
    }
    if ((flags & CONTEXT_XSTATE)==CONTEXT_XSTATE) {
        DWORD length=0; const uint8_t *avx=LocateXStateFeature((CONTEXT*)source,XSTATE_AVX,&length);
        if(avx) for(unsigned i=0;i<count;++i) for(unsigned q=0;q<2;++q) { uint64_t value=0; if(xstate & XSTATE_MASK_AVX) memcpy(&value,avx+16*i+8*q,8); cpu_assign(env,l->xmm[i][q+2],8,value); }
    }
}
#undef GET
#undef SET
