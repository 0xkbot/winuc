/* CPU/AMD64 CONTEXT base-field mapping shared by both backend carriers.
 * Include after Windows and runtime types; CONTEXT_AMD64_COPY is the carrier's
 * actual byte-copy implementation. Callers own layout, groups and XSTATE. */
#ifndef UC_WIN_CONTEXT_AMD64_INT_H
#define UC_WIN_CONTEXT_AMD64_INT_H

/* Actual GUEST close frame only: the return slot is a real system-unwind input.
 * Caller zeroes its local base CONTEXT; no CPU/FP/XSTATE snapshot is needed. */
static inline void context_amd64_close_context(const runtime_native_entry_t *entry, CONTEXT *caller)
{
    caller->ContextFlags = CONTEXT_CONTROL | CONTEXT_INTEGER;
    caller->Rsp = entry->sp;
    caller->Rip = entry->amd64.fault_pc;
    caller->Rbx = entry->amd64.rbx;
    caller->Rbp = entry->amd64.rbp;
    caller->Rsi = entry->amd64.rsi;
    caller->Rdi = entry->amd64.rdi;
    caller->R12 = entry->amd64.r12;
    caller->R13 = entry->amd64.r13;
    caller->R14 = entry->amd64.r14;
    caller->R15 = entry->amd64.r15;
    if (entry->call) {
        caller->Rip = *(const volatile uint64_t *)(uintptr_t)entry->sp;
        caller->Rsp += sizeof(uint64_t);
    }
}

static inline void context_amd64_export_base(const runtime_cpu_state_t *cpu, CONTEXT *context, unsigned gpr_count)
{
    context->SegEs = cpu->segment[0].selector;
    context->SegCs = cpu->segment[1].selector;
    context->SegSs = cpu->segment[2].selector;
    context->SegDs = cpu->segment[3].selector;
    context->SegFs = cpu->segment[4].selector;
    context->SegGs = cpu->segment[5].selector;
    context->Rip = cpu->pc;
    context->EFlags = cpu->eflags;
    CONTEXT_AMD64_COPY(&context->Rax, cpu->gpr, gpr_count * sizeof(uint64_t));
    CONTEXT_AMD64_COPY(&context->FltSave, cpu->fx, sizeof(cpu->fx));
    CONTEXT_AMD64_COPY(&context->MxCsr, cpu->fx + 24, sizeof(context->MxCsr));
}

/* Merge only valid source groups. RSP belongs to CONTROL, not INTEGER. */
static inline void context_amd64_import_base(runtime_cpu_state_t *cpu, const CONTEXT *context)
{
    if ((context->ContextFlags & CONTEXT_INTEGER) == CONTEXT_INTEGER) {
        CONTEXT_AMD64_COPY(cpu->gpr, &context->Rax, 4 * sizeof(uint64_t));
        CONTEXT_AMD64_COPY(cpu->gpr + 5, &context->Rbp, 11 * sizeof(uint64_t));
    }
    if ((context->ContextFlags & CONTEXT_CONTROL) == CONTEXT_CONTROL) {
        cpu->pc = context->Rip;
        cpu->eflags = context->EFlags;
        cpu->gpr[4] = context->Rsp;
        cpu->segment[1].selector = context->SegCs;
        cpu->segment[2].selector = context->SegSs;
    }
    if ((context->ContextFlags & CONTEXT_SEGMENTS) == CONTEXT_SEGMENTS) {
        cpu->segment[0].selector = context->SegEs;
        cpu->segment[3].selector = context->SegDs;
        cpu->segment[4].selector = context->SegFs;
        cpu->segment[5].selector = context->SegGs;
    }
    if ((context->ContextFlags & CONTEXT_FLOATING_POINT) == CONTEXT_FLOATING_POINT) {
        CONTEXT_AMD64_COPY(cpu->fx, &context->FltSave, sizeof(cpu->fx));
        CONTEXT_AMD64_COPY(cpu->fx + 24, &context->MxCsr, sizeof(context->MxCsr));
    }
}

#endif
