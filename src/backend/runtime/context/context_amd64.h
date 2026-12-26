#ifndef WINUC_CONTEXT_AMD64_H
#define WINUC_CONTEXT_AMD64_H
#include <string.h>
#include "backend/runtime/context/state.h"

/**
 * @brief 读取 AMD64 段选择子的属性及界限，并使用本次实际线性基址。
 * @param[out] segment 接收段选择子、基址、界限和属性。
 * @param selector 系统现场的段选择子。
 * @param base 调用者已确定的实际线性基址。
 */
static inline void context_amd64_segment_read(runtime_cpu_segment_t *segment, WORD selector, gaddr_t base)
{
    unsigned attributes = 0, limit = 0;
    if (selector) {
        __asm__ volatile("lar %2, %0\n\tlsl %2, %1"
            : "=&r"(attributes), "=r"(limit) : "r"((unsigned)selector) : "cc");
    }
    *segment = (runtime_cpu_segment_t){base, limit, attributes, selector};
}

/**
 * @brief 将 AMD64 系统现场的有效控制、整数、段和浮点组并入 GUEST CPU。
 * @param[in,out] cpu 接收实际有效组，保持其余逻辑寄存器。
 * @param source 系统交付的 AMD64 CONTEXT。
 * @param flags 本次实际有效组。
 * @param fs_base 当前实际 FS 线性基址。
 * @param gs_base 当前实际 GS 线性基址。
 */
static inline void context_amd64_read(runtime_cpu_state_t *cpu, const CONTEXT *source,
    DWORD flags, gaddr_t fs_base, gaddr_t gs_base)
{
    if ((flags & CONTEXT_INTEGER) == CONTEXT_INTEGER) {
        memcpy(cpu->gpr, &source->Rax, 4 * sizeof(uint64_t));
        memcpy(cpu->gpr + 5, &source->Rbp, 11 * sizeof(uint64_t));
    }
    if ((flags & CONTEXT_CONTROL) == CONTEXT_CONTROL) {
        cpu->pc = source->Rip;
        cpu->gpr[4] = source->Rsp;
        cpu->eflags = source->EFlags;
        context_amd64_segment_read(&cpu->segment[1], source->SegCs, 0);
        context_amd64_segment_read(&cpu->segment[2], source->SegSs, 0);
    }
    if ((flags & CONTEXT_SEGMENTS) == CONTEXT_SEGMENTS) {
        context_amd64_segment_read(&cpu->segment[0], source->SegEs, 0);
        context_amd64_segment_read(&cpu->segment[3], source->SegDs, 0);
        context_amd64_segment_read(&cpu->segment[4], source->SegFs, fs_base);
        context_amd64_segment_read(&cpu->segment[5], source->SegGs, gs_base);
    }
    if ((flags & CONTEXT_FLOATING_POINT) == CONTEXT_FLOATING_POINT) {
        memcpy(cpu->fx, &source->FltSave, sizeof(cpu->fx));
        memcpy(cpu->fx + 24, &source->MxCsr, sizeof(source->MxCsr));
    }
}

/**
 * @brief 将 GUEST CPU 的控制、整数、段和浮点组写入 AMD64 系统现场。
 * @param cpu 借用的 GUEST 数值现场。
 * @param[in,out] target 目标 CONTEXT，由 ContextFlags 指定写入组。
 */
static inline void context_amd64_write(const runtime_cpu_state_t *cpu, CONTEXT *target)
{
    DWORD flags = target->ContextFlags;
    if ((flags & CONTEXT_INTEGER) == CONTEXT_INTEGER) {
        memcpy(&target->Rax, cpu->gpr, 4 * sizeof(uint64_t));
        memcpy(&target->Rbp, cpu->gpr + 5, 11 * sizeof(uint64_t));
    }
    if ((flags & CONTEXT_CONTROL) == CONTEXT_CONTROL) {
        target->Rsp = cpu->gpr[4];
        target->Rip = cpu->pc;
        target->EFlags = cpu->eflags;
        target->SegCs = cpu->segment[1].selector;
        target->SegSs = cpu->segment[2].selector;
    }
    if ((flags & CONTEXT_SEGMENTS) == CONTEXT_SEGMENTS) {
        target->SegEs = cpu->segment[0].selector;
        target->SegDs = cpu->segment[3].selector;
        target->SegFs = cpu->segment[4].selector;
        target->SegGs = cpu->segment[5].selector;
    }
    if ((flags & CONTEXT_FLOATING_POINT) == CONTEXT_FLOATING_POINT) {
        memcpy(&target->FltSave, cpu->fx, sizeof(cpu->fx));
        memcpy(&target->MxCsr, cpu->fx + 24, sizeof(target->MxCsr));
    }
}

#endif
