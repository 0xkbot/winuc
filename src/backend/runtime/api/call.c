#include <winsock2.h>
#include <ws2tcpip.h>
#include "qemu/osdep.h"
#include "uc_priv.h"
#include "../runtime.h"
#include "../handler/system.h"
#if !defined(_WIN64)
#include "backend/runtime/wow64/api/api.h"
#endif
#include <math.h>
#include <stdio.h>
#include "syscall_entry.h"

typedef struct abi_source {
    uc_engine * uc;
    gaddr_t stack;
    bool syscall;
} abi_source_t;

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
    api_export_t function = {0};
    return api_match(address, &function) ? function.name : NULL;
}

static wchar_t * ansi_to_wide(const char * text, uint64_t count, uint64_t * length)
{
    int characters = MultiByteToWideChar(CP_ACP, 0, text, (int)count, NULL, 0);
    wchar_t * wide = common_alloc((uint64_t)characters * sizeof(*wide));
    MultiByteToWideChar(CP_ACP, 0, text, (int)count, wide, characters);
    *length = (uint64_t)characters;
    return wide;
}

static bool format_query_memory(gaddr_t address, MEMORY_BASIC_INFORMATION * info)
{
    if (address < system_application_bounds.minimum || address > system_application_bounds.maximum)
        return false;
    return VirtualQuery((const void *)(uintptr_t)address, info, sizeof(*info)) != 0;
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
    const api_signature_t * signature = function->signature;
    gaddr_t result_address = 0;
    if (signature && signature->ret.type && signature->ret.location->mode == API_ABI_INDIRECT) {
        uintptr_t pointer = 0;
        value_fetch(source, signature->ret.location, sizeof(pointer), (uint8_t *)&pointer);
        result_address = pointer;
    }
    uint8_t * arguments = NULL;
    char * copy = call_capture_data(name, source, signature, common_alloc, &arguments);
    record_append(state, (call_pending_t){
        .name = copy,
        .signature = signature,
        .arguments = arguments,
        .return_pc = return_pc,
        .result_address = result_address,
    });
}

static void call_prepare(call_state_t * state, uc_engine * uc, gaddr_t * pc,
    const api_export_t * function, gaddr_t stack, bool syscall, gaddr_t return_pc)
{
    abi_source_t source = {uc, stack, syscall};
    record_call(state, function, &source, return_pc);
    if (function->hook) *pc = function->hook;
}

#if !defined(_WIN64)
static void call_prepare_wow64(call_state_t *state, runtime_cpu_state_t *cpu,
    gaddr_t target, bool syscall, gaddr_t return_pc)
{
    wow64_call_observation_t observation = {0};
    gaddr_t hook = wow64_api_capture(cpu, target, syscall, return_pc, &observation);
    if (observation.name) {
        record_append(state, (call_pending_t){
            .name = (char *)(uintptr_t)observation.name,
            .format_via_wow64 = true,
            .wow64_signature_address = observation.signature,
            .arguments = (uint8_t *)(uintptr_t)observation.arguments,
            .return_pc = observation.return_pc,
            .result_address = observation.result_address,
        });
    }
    if (hook) cpu->pc = hook;
}

#endif

void call_prepare_native(call_state_t *state, uc_engine *uc, runtime_cpu_state_t *cpu)
{
#if !defined(_WIN64)
    if (uc_win_guest_is_amd64(uc)) {
        call_prepare_wow64(state, cpu, cpu->pc, false, 0);
        return;
    }
#endif
    api_export_t function = {0};
    if (!api_match(cpu->pc, &function)) return;
    uintptr_t return_pc = 0;
    memcpy(&return_pc, (const void *)(uintptr_t)cpu->gpr[4], sizeof(return_pc));
#if defined(_WIN64)
    gaddr_t stack = cpu->gpr[4] + 0x28;
#else
    gaddr_t stack = cpu->gpr[4] + 4;
#endif
    call_prepare(state, uc, &cpu->pc, &function, stack, false, return_pc);
}

void call_prepare_syscall(call_state_t *state, uc_engine *uc, runtime_cpu_state_t *cpu)
{
    gaddr_t pc = cpu->pc;
    gaddr_t next_pc = uc->win_exit.syscall.next_pc;
    uint32_t number = (uint32_t)cpu->gpr[0];
#if defined(_WIN64)
    bool amd64 = true;
    api_export_t function = {0};
    if (api_match_syscall(number, &function))
        call_prepare(state, uc, &cpu->pc, &function, cpu->gpr[4] + 0x28, true, next_pc);
#else
    runtime_syscall_gate_t gate = uc->win_exit.syscall.gate;
    bool amd64 = gate == RUNTIME_GATE_SYSCALL;
    if (amd64) {
        call_prepare_wow64(state, cpu, number, true, next_pc);
    } else {
        gaddr_t stack = (uint32_t)(cpu->gpr[2] + (gate == RUNTIME_GATE_SYSENTER ? 8 : 0));
        api_export_t function = {0};
        if (api_match_syscall(number, &function))
            call_prepare(state, uc, &cpu->pc, &function, stack, true, next_pc);
    }
#endif
    if (cpu->pc != pc) {
        /* SYSCALL supplies its continuation in RCX, separate from the R10 argument. */
        if (amd64) cpu->gpr[1] = next_pc;
        return;
    }
    region_info_t region = {0};
    if (!region_lookup(pc, &region) || !region.current_x || region.host_x) return;
    cpu->pc = syscall_entry_emit(pc, next_pc, amd64);
}

static void call_log_complete(const call_pending_t * record, uc_engine * uc)
{
    char * line = NULL;
#if !defined(_WIN64)
    if (record->format_via_wow64) {
        if (record->wow64_signature_address) {
            runtime_cpu_state_t cpu = {0};
            uc_win_cpu_state_get(uc, &cpu);
            line = wow64_api_format(&cpu, record->wow64_signature_address,
                record->arguments, record->result_address);
        }
    } else
#endif
    if (record->signature) {
        abi_source_t source = {uc, 0, false};
        line = format_call(record->signature, record->arguments, record->result_address, &source).data;
    }
    trace_log("%s", line ? line : record->name);
    if (line) common_free(line);
}

static void record_release(call_pending_t * record)
{
    common_free(record->name);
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
