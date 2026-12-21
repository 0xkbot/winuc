#include "../runtime_int.h"

uint32_t syscall_number(gaddr_t target)
{
    const BYTE * entry = (const BYTE *)(uintptr_t)target;
    uint32_t number = 0;
#if defined(_WIN64)
    /* Both the Windows stub and this project's Wine PE stub load EAX here. */
    if (entry[0] != 0x4c || entry[1] != 0x8b || entry[2] != 0xd1 || entry[3] != 0xb8)
        common_failure_fatal("runtime_failure operation=syscall_number target=0x%llx", (unsigned long long)target);
    memcpy(&number, entry + 4, 4);
#else
    /* PE x86 uses MOV EAX, imm32. Wine's PIC template obtains the dispatcher
     * with CALL/POP before the same MOV; its bytes come from wine/asm.h. */
    if (entry[0] == 0xb8) memcpy(&number, entry + 1, 4);
    else if (g_platform_wine && entry[0] == 0xe8 && entry[5] == 0x58
        && entry[6] == 0x8b && entry[7] == 0x90 && entry[12] == 0xb8)
        memcpy(&number, entry + 13, 4);
    else common_failure_fatal("runtime_failure operation=syscall_number target=0x%llx", (unsigned long long)target);
#endif
    return number;
}

const api_export_t * syscall_prepare(runtime_cpu_state_t * cpu,
    runtime_syscall_gate_t gate, gaddr_t * arguments)
{
    runtime_host_tls_t * tls = common_thread_tls();
    runtime_syscall_gate_stack_t * stack = &tls->syscall_gates;
    if (stack->count == stack->capacity) {
        uint64_t capacity = stack->capacity ? stack->capacity * 2 : 16;
        runtime_syscall_gate_frame_t * frames = common_alloc(capacity * sizeof(*frames));
        if (stack->count) memcpy(frames, stack->frames, (size_t)(stack->count * sizeof(*frames)));
        if (stack->frames) common_free(stack->frames);
        stack->frames = frames;
        stack->capacity = capacity;
    }
    stack->frames[stack->count++] = (runtime_syscall_gate_frame_t){cpu->gpr[4], cpu->pc};
    const api_export_t * function = api_match_syscall((uint32_t)cpu->gpr[0]);
#if defined(_WIN64)
    (void)gate;
    *arguments = cpu->gpr[4] + 0x28;
    cpu->pc = function && function->hook ? function->hook : (uintptr_t)context_syscall_gate_syscall;
#else
    /* The selected service/handler is independent of the instruction. Only the
     * native entry and the raw argument anchor belong to the gate convention. */
    switch (gate) {
    case RUNTIME_GATE_SYSENTER:
        *arguments = cpu->gpr[2] + 8;
        cpu->pc = function && function->hook ? function->hook : (uintptr_t)context_syscall_gate_sysenter;
        break;
    case RUNTIME_GATE_INT2E:
        *arguments = cpu->gpr[2];
        cpu->pc = function && function->hook ? function->hook + 5 : (uintptr_t)context_syscall_gate_int2e;
        break;
    case RUNTIME_GATE_SYSCALL:
        __builtin_unreachable();
    }
#endif
    return function;
}

void call_log_syscall(syscall_state_t * state, const runtime_cpu_state_t * cpu,
    const char * name, const api_signature_t * signature, gaddr_t arguments, gaddr_t continuation)
{
    if (state->pending_count == state->pending_capacity) {
        uint64_t capacity = state->pending_capacity ? state->pending_capacity * 2 : 16;
        syscall_pending_t * pending = common_alloc(capacity * sizeof(*pending));
        if (state->pending_count) memcpy(pending, state->pending,
            (size_t)(state->pending_count * sizeof(*pending)));
        if (state->pending) common_free(state->pending);
        state->pending = pending;
        state->pending_capacity = capacity;
    }
    state->pending[state->pending_count++] = (syscall_pending_t){name, signature,
        signature ? call_capture_arguments(cpu, arguments, true, signature) : NULL, continuation};
}

void syscall_return(syscall_state_t * state, const runtime_cpu_state_t * returned)
{
    for (uint64_t i = state->pending_count; i != 0; --i) {
        syscall_pending_t * record = &state->pending[i - 1];
        if (record->return_pc != returned->pc) continue;
        for (uint64_t j = state->pending_count; j > i; --j)
            if (state->pending[j - 1].arguments) common_free(state->pending[j - 1].arguments);
        state->pending_count = i - 1;
        call_log_complete(record->name, record->signature, record->arguments, 0, returned);
        if (record->arguments) common_free(record->arguments);
        return;
    }
}
