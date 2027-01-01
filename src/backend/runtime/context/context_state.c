#include "qemu/osdep.h"
#include "uc_priv.h"
#include "backend/common/trace.h"
#include "backend/runtime/context/context.h"
#include "backend/runtime/context/context_teb.h"
#include "backend/runtime/context/environment.h"
#include "backend/runtime/context/state.h"
#include "backend/runtime/thread.h"
#include "backend/runtime/wow64/context/context.h"
#include "backend/runtime/wow64/ntdll.h"
#if defined(_WIN64)
#include "context_amd64.h"
#else
extern unsigned long _tls_index;
#endif

enum {
    X86_FXSAVE_BYTES = 160 + 8 * 16,
    X86_YMM_HIGH_BYTES = 8 * 16,
    CONTEXT_SELECTOR_LDT = 1u << 2,
    CONTEXT_COMMON_SEGMENT_COUNT = 4,
    CONTEXT_TEMPLATE_SEGMENT_COUNT =
        CONTEXT_COMMON_SEGMENT_COUNT + CONTEXT_INITIAL_SEGMENT_COUNT - CONTEXT_ACTIVE_SEGMENT_COUNT,
};

static runtime_cpu_segment_t guest_segment_template[CONTEXT_TEMPLATE_SEGMENT_COUNT];

uint64_t context_size = 0;
DWORD context_flags = 0;
uint64_t context_xstate = 0;

/**
 * @brief 按当前承载 ABI 解析活动段选择子。
 * @param[out] segment 接收选择子、基址、界限及属性。
 * @param selector 需解析的实际段选择子。
 */
static void segment_read(runtime_cpu_segment_t *segment, WORD selector)
{
#if defined(_WIN64)
    context_amd64_segment_read(segment, selector, 0);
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
            trace_failure_fatal("runtime_failure operation=GetThreadSelectorEntry error=%u", (unsigned)GetLastError());
        segment->base = entry.BaseLow | ((uint32_t)entry.HighWord.Bytes.BaseMid << 16)
            | ((uint32_t)entry.HighWord.Bytes.BaseHi << 24);
    }
#endif
}

/**
 * @brief 读取真实 CS 并解析其实际段描述符，供 HOST 准备 RUN 入口。
 * @param[out] out 接收该段的选择子、基址、界限及属性。
 */
void context_current_code_segment(runtime_cpu_segment_t * out)
{
    WORD selector = 0;
    __asm__ volatile("movw %%cs, %0" : "=r"(selector));
    segment_read(out, selector);
}

static void common_segment_selectors(WORD selectors[CONTEXT_COMMON_SEGMENT_COUNT])
{
    __asm__ volatile("movw %%es, %0" : "=r"(selectors[0]));
    __asm__ volatile("movw %%cs, %0" : "=r"(selectors[1]));
    __asm__ volatile("movw %%ss, %0" : "=r"(selectors[2]));
    __asm__ volatile("movw %%ds, %0" : "=r"(selectors[3]));
}

void context_guest_initial_segments(const BYTE *teb,
    runtime_cpu_segment_t segments[CONTEXT_INITIAL_SEGMENT_COUNT])
{
    WORD selectors[CONTEXT_COMMON_SEGMENT_COUNT] = {0};
    common_segment_selectors(selectors);
    for (unsigned i = 0; i < CONTEXT_COMMON_SEGMENT_COUNT; ++i) {
        WORD selector = selectors[i];
        if (!(selector & CONTEXT_SELECTOR_LDT) && selector == guest_segment_template[i].selector)
            segments[i] = guest_segment_template[i];
        else
            segment_read(&segments[i], selector);
    }
    WORD fs = 0, gs = 0;
    __asm__ volatile("movw %%fs, %0" : "=r"(fs));
    __asm__ volatile("movw %%gs, %0" : "=r"(gs));
    segment_read(&segments[4], fs);
    segment_read(&segments[5], gs);
#if !defined(_WIN64)
    segments[4].base = (uintptr_t)teb;
    segments[5].base = wow64_teb64_address((uintptr_t)teb);
    segments[CONTEXT_ACTIVE_SEGMENT_COUNT] = guest_segment_template[CONTEXT_COMMON_SEGMENT_COUNT];
#else
    segments[5].base = (uintptr_t)teb;
#endif
}

#if !defined(_WIN64)

/**
 * @brief 将 x86 FXSAVE 的 x87 状态展开为 FLOATING_SAVE_AREA，重建物理寄存器的完整 tag。
 * @param fx 含 x87 状态的 FXSAVE 字节映像。
 * @param[out] floating 接收完整 x86 FLOATING_SAVE_AREA。
 */
static void context_fx_to_fnsave(const uint8_t * fx, FLOATING_SAVE_AREA * floating)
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

/**
 * @brief 将 x86 FLOATING_SAVE_AREA 的 x87 值和压缩 tag 写入 FXSAVE 对应字段。
 * @param[in,out] fx 接收 x87 状态的 FXSAVE 字节映像，保留其余字段。
 * @param floating 作为来源的 Windows x86 浮点现场。
 */
static void context_fnsave_to_fx(uint8_t * fx, const FLOATING_SAVE_AREA * floating)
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

/**
 * @brief 从本 ABI 的系统 CONTEXT 读取实际有效组并合入数值现场。
 * @param[in,out] cpu 待更新的数值现场，其余组沿用原值。
 * @param source Windows 提供的本 ABI CONTEXT。
 * @param flags 系统交付的寄存器组。
 * @param xstate 实际系统扩展状态的有效组掩码。
 * @return 可消费的寄存器组标志，源缓冲区未表示 AVX 时省略 XSTATE。
 */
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
        segment_read(&cpu->segment[1], (WORD)source->SegCs);
        segment_read(&cpu->segment[2], (WORD)source->SegSs);
    }
    if ((flags & CONTEXT_SEGMENTS) == CONTEXT_SEGMENTS) {
        segment_read(&cpu->segment[0], (WORD)source->SegEs);
        segment_read(&cpu->segment[3], (WORD)source->SegDs);
        segment_read(&cpu->segment[4], (WORD)source->SegFs);
        cpu->segment[4].base = (uintptr_t)NtCurrentTeb();
        segment_read(&cpu->segment[5], (WORD)source->SegGs);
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

/**
 * @brief 将 GUEST 数值现场按本 ABI 转换为实际安装用 CONTEXT。
 * @param cpu 当前 GUEST 数值现场，借用到返回。
 * @param[in,out] target 已初始化的系统 CONTEXT，按其 ContextFlags 选择写入组。
 */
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
    if ((flags & CONTEXT_XSTATE) == CONTEXT_XSTATE && (context_xstate & XSTATE_MASK_AVX)) {
        DWORD length = 0;
        void * avx = LocateXStateFeature(target, XSTATE_AVX, &length);
#if defined(_WIN64)
        memcpy(avx, cpu->ymmh, sizeof(cpu->ymmh));
#else
        memcpy(avx, cpu->ymmh, X86_YMM_HIGH_BYTES);
#endif
    }
}

/**
 * @brief 从唯一 Uc 读取 GUEST 逻辑 CPU，导出请求的本 ABI 系统现场组。
 * @param uc 本次借用的逻辑 CPU 实例。
 * @param[in,out] out 提供目标系统布局和 ContextFlags，接收所请求的值。
 */
void context_guest_export(uc_engine * uc, CONTEXT * out)
{
    runtime_cpu_state_t cpu = {0};
    uc_win_cpu_state_get(uc, &cpu);
    context_cpu_write(&cpu, out);
}

/**
 * @brief 把 NX 输入按来源模式及有效组并入 GUEST CPU，消费后清除输入组标志。
 * @param[in,out] env 持有本次 NX 数据和有效组的线程配对环境。
 * @param[in,out] cpu 接收 Windows 实际交回的组，其余组保留原值。
 */
static void context_merge_nx(context_thread_env_t * env, runtime_cpu_state_t * cpu)
{
    const runtime_cpu_state_t * source = &env->nx_cpu;
    DWORD flags = env->nx_flags;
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

    env->nx_flags = 0;
}

/**
 * @brief 把系统 NX 接收的有效组写回同一 Uc 的 GUEST 逻辑 CPU。
 * @param uc 应恢复的线程唯一实例。
 * @param[in,out] env 保存本轮 NX 转换数据，合入后清除有效组标志。
 * @param[in,out] cpu 调用帧已取得的 Uc 现场，接收合入值。
 */
void context_guest_import_nx(uc_engine *uc, context_thread_env_t *env, runtime_cpu_state_t *cpu)
{
    context_merge_nx(env, cpu);
    uc_win_cpu_state_set(uc, cpu);
}

#if !defined(_WIN64)
/**
 * @brief x86 系统现场交回后，在 GS 选择子保持且原基址指向本线程 AMD64 TEB 时保留该基址。
 * @param[in,out] cpu 已应用 x86 有效组的 GUEST CPU 现场。
 * @param gs 应用 x86 有效组前的 GS 段缓存。
 */
static void context_preserve_wow64_gs(runtime_cpu_state_t * cpu, const runtime_cpu_segment_t * gs)
{
    /* The x86 system format supplies the selector but no native GS base. */
    if (gs->selector == cpu->segment[5].selector
        && gs->base == wow64_teb64_address((uintptr_t)NtCurrentTeb()))
        cpu->segment[5].base = gs->base;
}

/**
 * @brief 在 PE32 HOST 已恢复时消费待交回的 x86 NX 现场，保留仍有效的 WoW64 GS 基址。
 * @param[in,out] env 提供本轮 NX 数据及有效组。
 * @param[in,out] cpu 接收 NX 有效组的 GUEST 数值现场。
 */
void context_resume_x86_nx(context_thread_env_t * env, runtime_cpu_state_t * cpu)
{
    if (!env->nx_flags) return;
    const runtime_cpu_segment_t gs = cpu->segment[5];
    context_merge_nx(env, cpu);
    context_preserve_wow64_gs(cpu, &gs);
}

/**
 * @brief 将 x86 系统现场合入混合位数 GUEST 数值现场，保留仍指向 AMD64 TEB 的 GS 基址。
 * @param[in,out] cpu 接收系统实际有效组的 GUEST 数值现场。
 * @param source 系统提供的 x86 CONTEXT。
 * @param flags 系统交付的寄存器组。
 * @param xstate 实际系统扩展状态的有效组掩码。
 */
void context_read_wow64_x86(runtime_cpu_state_t * cpu, const CONTEXT * source, DWORD flags, uint64_t xstate)
{
    const runtime_cpu_segment_t gs = cpu->segment[5];
    context_cpu_read(cpu, source, flags, xstate);
    context_preserve_wow64_gs(cpu, &gs);
}
#endif

/** @brief 准备承载 ABI 的现场布局与用户段初值，并登记本 ABI VEH。 */
void context_init(void)
{
    context_xstate = GetEnabledXStateFeatures() & (XSTATE_MASK_LEGACY | XSTATE_MASK_AVX);
    context_flags = CONTEXT_CONTROL | CONTEXT_INTEGER | CONTEXT_SEGMENTS;
#if defined(_WIN64)
    context_flags |= CONTEXT_FLOATING_POINT;
#else
    context_flags |= CONTEXT_EXTENDED_REGISTERS;
#endif
    if (context_xstate & XSTATE_MASK_AVX) context_flags |= CONTEXT_XSTATE;
    DWORD length = 0;
    CONTEXT * context = NULL;
    BOOL result = InitializeContext2(NULL, context_flags | CONTEXT_FLOATING_POINT | CONTEXT_DEBUG_REGISTERS,
        &context, &length, context_xstate);
    DWORD error = GetLastError();
    if (!result && error != ERROR_INSUFFICIENT_BUFFER)
        trace_failure_fatal("runtime_failure operation=InitializeContext2 error=%u", (unsigned)error);
    context_size = length;
    WORD selectors[CONTEXT_COMMON_SEGMENT_COUNT] = {0};
    common_segment_selectors(selectors);
    for (unsigned i = 0; i < CONTEXT_COMMON_SEGMENT_COUNT; ++i)
        segment_read(&guest_segment_template[i], selectors[i]);
    if (!context_veh_register())
        trace_failure_fatal("runtime_failure operation=AddVectoredExceptionHandler error=%u", (unsigned)GetLastError());
}

#if !defined(_WIN64)
/** @brief 把 PE32 模块静态 TLS 中的交接偏移交给 AMD64 侧初始化并采集附加代码段。 */
void context_wow64_init(void)
{
    BYTE ** root = NULL;
    memcpy(&root, (const BYTE *)NtCurrentTeb() + 0x2c, sizeof(root));
    const BYTE * block = root[_tls_index];
    uint32_t context_offset = (uint32_t)((BYTE *)&runtime_host_tls_block.context.wow64 - block);
    uint32_t nx_cpu_offset = (uint32_t)((BYTE *)&runtime_host_tls_block.context.nx_cpu - block);
    uint32_t nx_flags_offset = (uint32_t)((BYTE *)&runtime_host_tls_block.context.nx_flags - block);
    uint64_t failed_operation = 0;
    NTSTATUS status = wow64_call_amd64_init(context_offset, nx_cpu_offset, nx_flags_offset,
        context_xstate, &guest_segment_template[CONTEXT_COMMON_SEGMENT_COUNT], &failed_operation);
    if (status < 0)
        trace_failure_fatal("runtime_failure operation=%s status=0x%08x",
            (const char *)(uintptr_t)failed_operation, (unsigned)status);
}
#endif
