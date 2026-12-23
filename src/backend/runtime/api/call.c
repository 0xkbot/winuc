#include "../runtime.h"
#if !defined(_WIN64)
#include "../wow64/wow64_api.h"
#endif
#include <math.h>
#include <stdio.h>

typedef struct abi_source {
    uc_engine * uc;
    gaddr_t stack;
    bool syscall;
} abi_source_t;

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

static double x87_to_double(const BYTE * bytes)
{
    uint64_t significand = 0;
    uint16_t exponent = 0;
    memcpy(&significand, bytes, 8);
    memcpy(&exponent, bytes + 8, 2);
    unsigned magnitude = exponent & 0x7fff;
    double value = 0;
    if (magnitude == 0x7fff) {
        value = (significand & UINT64_C(0x7fffffffffffffff)) ? NAN : INFINITY;
    } else {
        value = ldexp((double)significand, (int)(magnitude ? magnitude : 1) - 16383 - 63);
    }
    return (exponent & 0x8000) ? -value : value;
}

static void value_fetch(const abi_source_t * source, const api_abi_location_t * location,
    uint64_t size, uint8_t * frame)
{
    memset(frame, 0, (size_t)size);
    for (unsigned i = 0; i < location->count; ++i) {
        const api_abi_piece_t * piece = &location->pieces[i];
        uint8_t * output = frame + piece->value_offset;
        switch (piece->space) {
        case API_ABI_GPR: {
            static const int gpr[] = {
                UC_X86_REG_RAX, UC_X86_REG_RCX, UC_X86_REG_RDX, UC_X86_REG_RBX,
                UC_X86_REG_RSP, UC_X86_REG_RBP, UC_X86_REG_RSI, UC_X86_REG_RDI,
                UC_X86_REG_R8, UC_X86_REG_R9, UC_X86_REG_R10, UC_X86_REG_R11,
                UC_X86_REG_R12, UC_X86_REG_R13, UC_X86_REG_R14, UC_X86_REG_R15
            };
            unsigned index = piece->index;
#if defined(_WIN64)
            if (source->syscall && index == 1) index = 10;
#endif
            uint64_t value = 0;
            runtime_reg_read(source->uc, gpr[index], &value);
            memcpy(output, (const uint8_t *)&value + piece->source_offset, (size_t)piece->size);
            break;
        }
        case API_ABI_VECTOR: {
            uint64_t value[4] = {0};
            runtime_reg_read(source->uc, UC_X86_REG_YMM0 + piece->index, value);
            memcpy(output, (const uint8_t *)value + piece->source_offset, (size_t)piece->size);
            break;
        }
        case API_ABI_X87: {
            BYTE st[10] = {0};
            runtime_reg_read(source->uc, UC_X86_REG_ST0 + piece->index, st);
            double value = x87_to_double(st);
            if (piece->size == 4) {
                float narrow = (float)value;
                memcpy(output, &narrow, 4);
            } else memcpy(output, &value, 8);
            break;
        }
        case API_ABI_STACK:
            memcpy(output, (const void *)(uintptr_t)(source->stack + piece->source_offset),
                (size_t)piece->size);
            break;
        }
    }
}

static const char * function_name(gaddr_t address)
{
    const api_export_t * function = api_match(address);
    return function ? function->name : NULL;
}

static wchar_t * ansi_to_wide(const char * text, uint64_t count, uint64_t * length)
{
    int characters = MultiByteToWideChar(CP_ACP, 0, text, (int)count, NULL, 0);
    wchar_t * wide = common_alloc((uint64_t)characters * sizeof(*wide));
    MultiByteToWideChar(CP_ACP, 0, text, (int)count, wide, characters);
    *length = (uint64_t)characters;
    return wide;
}

#include "call_format.h"

char * call_format_wide(const wchar_t * source, uint64_t count)
{
    text_t text = {0};
    put_text(&text, (gaddr_t)(uintptr_t)source, 2, count);
    return text.data;
}

static void record_append(call_state_t * state, call_pending_t record)
{
    if (state->pending_count == state->pending_capacity) {
        uint64_t capacity = state->pending_capacity ? state->pending_capacity * 2 : 16;
        call_pending_t * pending = common_alloc(capacity * sizeof(*pending));
        if (state->pending_count) memcpy(pending, state->pending,
            (size_t)(state->pending_count * sizeof(*pending)));
        if (state->pending) common_free(state->pending);
        state->pending = pending;
        state->pending_capacity = capacity;
    }
    state->pending[state->pending_count++] = record;
}

static void record_call(call_state_t * state, const api_export_t * function,
    const abi_source_t * source, gaddr_t return_pc)
{
    const char * name = function->name;
    char ordinal_name[32] = {0};
    if (!name) {
        snprintf(ordinal_name, sizeof(ordinal_name), "#%u", (unsigned)function->ordinal);
        name = ordinal_name;
    }
    size_t length = strlen(name) + 1;
    char * copy = common_alloc(length);
    memcpy(copy, name, length);
    const api_signature_t * signature = function->signature;
    gaddr_t result_address = 0;
    if (signature && signature->ret.type && signature->ret.location->mode == API_ABI_INDIRECT) {
        uintptr_t pointer = 0;
        value_fetch(source, signature->ret.location, sizeof(pointer), (uint8_t *)&pointer);
        result_address = pointer;
    }
    record_append(state, (call_pending_t){
        .name = copy,
        .signature = signature,
        .arguments = signature ? call_capture_arguments(source, signature) : NULL,
        .return_pc = return_pc,
        .result_address = result_address,
    });
}

void call_prepare(call_state_t * state, uc_engine * uc, gaddr_t * pc,
    const api_export_t * function, gaddr_t stack, bool syscall, gaddr_t return_pc)
{
    if (!function) return;
    abi_source_t source = {uc, stack, syscall};
    record_call(state, function, &source, return_pc);
    if (function->hook) *pc = function->hook;
}

#if !defined(_WIN64)
void call_prepare_wow64(call_state_t * state, const runtime_cpu_state_t * cpu)
{
    wow64_call_observation_t observation = {0};
    wow64_api_capture(cpu, &observation);
    if (!observation.name) return;
    record_append(state, (call_pending_t){
        .name = (char *)(uintptr_t)observation.name,
        .amd64 = true,
        .signature64 = observation.signature,
        .arguments = (uint8_t *)(uintptr_t)observation.arguments,
        .return_pc = observation.return_pc,
        .result_address = observation.result_address,
    });
}
#endif

static void call_log_complete(const call_pending_t * record, uc_engine * uc)
{
    char * line = NULL;
#if !defined(_WIN64)
    if (record->amd64) {
        if (record->signature64) {
            runtime_cpu_state_t cpu = {0};
            uc_win_x86_state_get(uc, &cpu);
            line = wow64_api_format(&cpu, record->signature64, record->arguments, record->result_address);
        }
    } else
#endif
    if (record->signature) {
        abi_source_t source = {uc, 0, false};
        line = format_call(record->signature, record->arguments, record->result_address, &source);
    }
    trace_log("%s", line ? line : record->name);
    if (line) common_free(line);
}

static void record_release(call_pending_t * record)
{
    common_free(record->name);
    if (record->arguments) common_free(record->arguments);
}

void call_return(call_state_t * state, uc_engine * uc)
{
    if (!state->pending_count) return;
    gaddr_t pc = 0;
    runtime_reg_read(uc, UC_X86_REG_RIP, &pc);
    for (uint64_t i = state->pending_count; i != 0; --i) {
        call_pending_t * record = &state->pending[i - 1];
        if (record->return_pc != pc) continue;
        for (uint64_t j = state->pending_count; j > i; --j)
            record_release(&state->pending[j - 1]);
        state->pending_count = i - 1;
        call_log_complete(record, uc);
        record_release(record);
        return;
    }
}

void call_close(call_state_t * state)
{
    for (uint64_t i = 0; i < state->pending_count; ++i)
        record_release(&state->pending[i]);
    if (state->pending) common_free(state->pending);
    *state = (call_state_t){0};
}
