/* True-CPU replay uses the same instruction algorithm in either Windows ABI. */
#include "runtime_int.h"

void context_replay_cpu(runtime_frame_t *frame, const runtime_cpu_fault_t *fault,
    runtime_memory_exception_t *exception, runtime_cpu_state_t *cpu)
{
    runtime_thread_t *thread = frame->thread;
    runtime_cpu_state_t source = {0};
    uc_win_x86_state_get(frame->uc, &source);
    bool code64 = (source.segment[1].flags & (1u << 21)) != 0;
    gaddr_t pages = thread->identity.replay_slot;
    bool temporary = code64 && fault->kind == RUNTIME_REPLAY_INSN && fault->disp_offset != 0;
    int32_t displacement = 0;
    if (temporary) {
        /* Allocate around the effective RIP-relative target, preserving disp32. */
        common_copy_from_guest_required(&displacement, fault->start + fault->disp_offset, sizeof(displacement));
        common_errors_t saved = common_errors_save();
        pages = runtime_replay_pages(fault->start + (gaddr_t)(int64_t)displacement);
        common_errors_restore(saved);
    }
    gaddr_t edge = pages + g_page_size;
    runtime_replay_kind_t kind = fault->kind;
    size_t count = 1;
    for (;;) {
        gaddr_t copy = edge;
        BYTE bytes[15] = {0};
        size_t length = 0;
        switch (kind) {
        case RUNTIME_REPLAY_INSN:
            length = count;
            copy = edge - length;
            common_copy_from_guest_required(bytes, fault->start, length);
            if (temporary && length >= (size_t)fault->disp_offset + sizeof(displacement)) {
                int32_t moved = (int32_t)((int64_t)displacement + (int64_t)(fault->start - copy));
                memcpy(bytes + fault->disp_offset, &moved, sizeof(moved));
            }
            break;
        case RUNTIME_REPLAY_STEP:
            length = 1;
            copy = edge - length;
            bytes[0] = 0x90;
            break;
        case RUNTIME_REPLAY_ILLEGAL:
            length = 2;
            copy = edge - length;
            bytes[0] = 0x0f;
            bytes[1] = 0x0b;
            break;
        }
        common_copy_to_guest_required(copy, bytes, length);
        runtime_cpu_state_t attempt = source;
        attempt.pc = copy;
        if (kind == RUNTIME_REPLAY_STEP)
            attempt.eflags |= 0x100;
#if !defined(_WIN64)
        if (code64) {
            context_native_enter_replay(frame, &attempt, pages, exception);
        } else
#endif
        {
            thread->replay_active = pages;
            context_enter_guest_cpu(frame, &attempt, NULL);
            thread->replay_active = 0;
            const EXCEPTION_RECORD *record = &thread->nx_input->record;
            exception->code = record->ExceptionCode;
            exception->flags = record->ExceptionFlags;
            exception->address = (gaddr_t)(uintptr_t)record->ExceptionAddress;
            exception->nparams = record->NumberParameters;
            for (DWORD i = 0; i < record->NumberParameters; i++)
                exception->information[i] = record->ExceptionInformation[i];
        }
        bool edge_fetch = exception->code == (DWORD)STATUS_ACCESS_VIOLATION && exception->nparams >= 2 &&
            exception->information[0] == 8 && exception->information[1] == edge;
        if (edge_fetch && kind == RUNTIME_REPLAY_INSN && exception->address == copy) {
            count++;
            continue;
        }
        if (edge_fetch && exception->address == edge) {
            if (fault->undefined && kind == RUNTIME_REPLAY_INSN) {
                kind = RUNTIME_REPLAY_ILLEGAL;
                continue;
            }
            common_failure_fatal(&(common_failure_t){.operation = "runtime_replay", .status = (uint32_t)fault->index,
                .reason = "emulated_fault_completes_natively", .present = COMMON_FAILURE_PC, .pc = fault->start});
        }
        *cpu = thread->nx_input->cpu;
        gaddr_t base = kind == RUNTIME_REPLAY_STEP ? edge : copy;
        gaddr_t hi = pages + 2 * g_page_size;
        if (exception->address >= pages && exception->address < hi)
            exception->address = exception->address - base + fault->start;
        if (cpu->pc >= pages && cpu->pc < hi)
            cpu->pc = cpu->pc - base + fault->start;
        if (exception->code == (DWORD)STATUS_BREAKPOINT) {
            intptr_t delta = runtime_raise_breakpoint_delta();
#if !defined(_WIN64)
            if ((cpu->segment[1].flags & (1u << 21)) != 0)
                delta = context_native_breakpoint_delta();
#endif
            cpu->pc -= (uint64_t)delta;
        }
        break;
    }
    if (temporary) {
        uint64_t size = 0;
        NTSTATUS status = common_free_guest(&pages, &size, MEM_RELEASE);
        if (status != 0)
            common_failure_fatal(&(common_failure_t){.operation = "NtFreeVirtualMemory", .status = (uint32_t)status,
                .reason = "replay_slot"});
    }
}
