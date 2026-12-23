#include "api.h"
#include <unicorn/x86.h>
#include "../uc_context.h"
bool uc_win_x86_is_amd64(uc_engine *uc);
#include <math.h>
#include <stdio.h>

#define CALL_FORMAT_POINTER_DEPTH 2

typedef struct text {
    char * data;
    uint64_t length, capacity;
} text_t;
typedef struct abi_source {
    uc_engine * uc;
    bool amd64;
    gaddr_t stack;
    bool syscall;
} abi_source_t;
typedef enum value_place_kind { VALUE_PLACE_FRAME, VALUE_PLACE_GUEST } value_place_kind_t;
typedef struct value_place {
    value_place_kind_t kind;
    const uint8_t * bytes;
    gaddr_t address;
} value_place_t;

#if !defined(_WIN64)
void wow64_memory_read(gaddr_t address, void *bytes, uint64_t size);
#endif
static void call_read(gaddr_t address, void *bytes, uint64_t size)
{
#if defined(_WIN64)
    memcpy(bytes, (const void *)(uintptr_t)address, (size_t)size);
#else
    wow64_memory_read(address, bytes, size);
#endif
}
static bool call_amd64(uc_engine *uc)
{
    return uc_win_x86_is_amd64(uc);
}
static int call_pc_register(uc_engine *uc)
{
    return call_amd64(uc) ? UC_X86_REG_RIP : UC_X86_REG_EIP;
}

uint32_t syscall_number(gaddr_t target, bool amd64)
{
    BYTE entry[17] = {0};
    call_read(target, entry, sizeof(entry));
    uint32_t number = 0;
    if (amd64) {
        if (entry[0] != 0x4c || entry[1] != 0x8b || entry[2] != 0xd1 || entry[3] != 0xb8)
            common_failure_fatal("runtime_failure operation=syscall_number target=0x%llx", (unsigned long long)target);
        memcpy(&number, entry + 4, 4);
    } else if (entry[0] == 0xb8) memcpy(&number, entry + 1, 4);
    else if (g_platform_wine && entry[0] == 0xe8 && entry[5] == 0x58
        && entry[6] == 0x8b && entry[7] == 0x90 && entry[12] == 0xb8)
        memcpy(&number, entry + 13, 4);
    else common_failure_fatal("runtime_failure operation=syscall_number target=0x%llx", (unsigned long long)target);
    return number;
}

static void put(text_t * o, const char * s, uint64_t n)
{
    uint64_t needed = o->length + n + 1;
    if (needed > o->capacity) {
        uint64_t capacity = o->capacity ? o->capacity * 2 : 128;
        if (capacity < needed) capacity = needed;
        char * data = common_alloc(capacity);
        if (o->length) memcpy(data, o->data, (size_t)o->length);
        if (o->data) common_free(o->data);
        o->data = data;
        o->capacity = capacity;
    }
    memcpy(o->data + o->length, s, (size_t)n);
    o->length += n;
    o->data[o->length] = 0;
}

static void put_hex(text_t * o, uint64_t value)
{
    char text[32] = {0};
    int length = snprintf(text, sizeof(text), "0x%llx", (unsigned long long)value);
    put(o, text, (uint64_t)length);
}

static void put_signed(text_t * o, int64_t value)
{
    char text[32] = {0};
    int length = snprintf(text, sizeof(text), "%lld", (long long)value);
    put(o, text, (uint64_t)length);
}

static void put_float(text_t * o, double value)
{
    if (isnan(value)) { put(o, "NaN", 3); return; }
    if (isinf(value)) {
        if (signbit(value)) put(o, "-Infinity", 9);
        else put(o, "Infinity", 8);
        return;
    }
    char text[32] = {0};
    int length = snprintf(text, sizeof(text), "%.17g", value);
    put(o, text, (uint64_t)length);
}

static void put_codepoint(text_t * o, uint32_t code)
{
    switch (code) {
    case '"': put(o, "\\\"", 2); return;
    case '\\': put(o, "\\\\", 2); return;
    case '\n': put(o, "\\n", 2); return;
    case '\r': put(o, "\\r", 2); return;
    case '\t': put(o, "\\t", 2); return;
    case '\b': put(o, "\\b", 2); return;
    case '\f': put(o, "\\f", 2); return;
    }
    if (code < 0x20 || (code >= 0xd800 && code <= 0xdfff)) {
        char escaped[7] = {0};
        snprintf(escaped, sizeof(escaped), "\\u%04x", (unsigned)code);
        put(o, escaped, 6);
    } else {
        char encoded[4] = {0};
        unsigned length = 0;
        if (code < 0x80) { encoded[0] = (char)code; length = 1; }
        else if (code < 0x800) {
            encoded[0] = (char)(0xc0 | (code >> 6));
            encoded[1] = (char)(0x80 | (code & 0x3f)); length = 2;
        } else if (code < 0x10000) {
            encoded[0] = (char)(0xe0 | (code >> 12));
            encoded[1] = (char)(0x80 | ((code >> 6) & 0x3f));
            encoded[2] = (char)(0x80 | (code & 0x3f)); length = 3;
        } else {
            encoded[0] = (char)(0xf0 | (code >> 18));
            encoded[1] = (char)(0x80 | ((code >> 12) & 0x3f));
            encoded[2] = (char)(0x80 | ((code >> 6) & 0x3f));
            encoded[3] = (char)(0x80 | (code & 0x3f)); length = 4;
        }
        put(o, encoded, length);
    }
}

static void put_wide(text_t * o, const wchar_t * source, uint64_t count)
{
    for (uint64_t i = 0; i < count; ++i) {
        uint16_t first = 0;
        memcpy(&first, source + i, 2);
        uint32_t code = first;
        if (first >= 0xd800 && first <= 0xdbff && i + 1 < count) {
            uint16_t second = 0;
            memcpy(&second, source + i + 1, 2);
            if (second >= 0xdc00 && second <= 0xdfff) {
                code = 0x10000 + (((uint32_t)first - 0xd800) << 10) + second - 0xdc00;
                ++i;
            }
        }
        put_codepoint(o, code);
    }
}

static void put_text(text_t * o, gaddr_t address, uint64_t unit, uint64_t count)
{
    if (unit == 2) {
        put(o, "L\"", 2);
        wchar_t *wide = common_alloc(count * 2);
        call_read(address, wide, count * 2);
        put_wide(o, wide, count);
        common_free(wide);
    } else {
        put(o, "\"", 1);
        if (count) {
            char *bytes = common_alloc(count);
            call_read(address, bytes, count);
            /* ACP conversion is local to this formatting call; no entry snapshot is retained. */
            int length = MultiByteToWideChar(CP_ACP, 0, bytes,
                (int)count, NULL, 0);
            wchar_t * wide = common_alloc((uint64_t)length * sizeof(wchar_t));
            MultiByteToWideChar(CP_ACP, 0, bytes,
                (int)count, wide, length);
            put_wide(o, wide, (uint64_t)length);
            common_free(wide);
            common_free(bytes);
        }
    }
    put(o, "\"", 1);
}

static void put_string(text_t * o, gaddr_t address, uint64_t unit, uint64_t limit)
{
    uint64_t count = 0;
    while (count < limit) {
        uint16_t value = 0;
        call_read(address + count * unit, &value, unit);
        if (value == 0) break;
        ++count;
    }
    put_text(o, address, unit, count);
}

char * call_format_wide(const wchar_t * source, uint64_t count)
{
    text_t text = {0};
    put_text(&text, (gaddr_t)(uintptr_t)source, 2, count);
    return text.data;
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
            static const int ids64[] = {UC_X86_REG_RAX, UC_X86_REG_RCX, UC_X86_REG_RDX,
                UC_X86_REG_RBX, UC_X86_REG_RSP, UC_X86_REG_RBP, UC_X86_REG_RSI, UC_X86_REG_RDI,
                UC_X86_REG_R8, UC_X86_REG_R9, UC_X86_REG_R10, UC_X86_REG_R11,
                UC_X86_REG_R12, UC_X86_REG_R13, UC_X86_REG_R14, UC_X86_REG_R15};
            static const int ids32[] = {UC_X86_REG_EAX, UC_X86_REG_ECX, UC_X86_REG_EDX,
                UC_X86_REG_EBX, UC_X86_REG_ESP, UC_X86_REG_EBP, UC_X86_REG_ESI, UC_X86_REG_EDI};
            unsigned index = piece->index;
            if (source->amd64 && source->syscall && index == 1) index = 10;
            uint64_t value = 0;
            uc_reg_read(source->uc, source->amd64 ? ids64[index] : ids32[index], &value);
            memcpy(output, (const uint8_t *)&value + piece->source_offset, (size_t)piece->size);
            break;
        }
        case API_ABI_VECTOR: {
            uint8_t vector[32] = {0};
            uc_reg_read(source->uc, UC_X86_REG_YMM0 + piece->index, vector);
            memcpy(output, vector + piece->source_offset, (size_t)piece->size);
            break;
        }
        case API_ABI_X87: {
            uint8_t fp[16] = {0};
            uc_reg_read(source->uc, UC_X86_REG_FP0 + piece->index, fp);
            double value = x87_to_double(fp);
            if (piece->size == 4) {
                float narrow = (float)value;
                memcpy(output, &narrow, 4);
            } else memcpy(output, &value, 8);
            break;
        }
        case API_ABI_STACK:
            call_read(source->stack + piece->source_offset, output, piece->size);
            break;
        }
    }
}

static void place_read(value_place_t place, uint64_t offset, void * out, uint64_t size)
{
    switch (place.kind) {
    case VALUE_PLACE_FRAME: memcpy(out, place.bytes + offset, (size_t)size); break;
    case VALUE_PLACE_GUEST:
        call_read(place.address + offset, out, size); break;
    }
}

static value_place_t place_offset(value_place_t place, uint64_t offset)
{
    switch (place.kind) {
    case VALUE_PLACE_FRAME: place.bytes += offset; break;
    case VALUE_PLACE_GUEST: place.address += offset; break;
    }
    return place;
}

static int64_t sign_extend(uint64_t value, uint64_t bits)
{
    if (bits == 64) return (int64_t)value;
    uint64_t sign = UINT64_C(1) << (bits - 1);
    return (int64_t)((value ^ sign) - sign);
}

static void put_function(text_t * text, gaddr_t address)
{
    if (address == 0) { put(text, "NULL", 4); return; }
    put_hex(text, address);
    const api_export_t * function = api_match(address);
    if (function && function->name) {
        put(text, "(", 1); put(text, function->name, strlen(function->name)); put(text, ")", 1);
    }
}

static void format_value(text_t *, value_place_t, const api_value_type_t *, unsigned);

static void format_record(text_t * text, value_place_t place,
    const api_value_type_t * type, unsigned depth)
{
    put(text, "{", 1);
    bool separated = false;
    uint16_t text_length = 0;
    if (type->kind == API_VALUE_ANSI_STRING || type->kind == API_VALUE_UNICODE_STRING) {
        for (uint64_t i = 0; i < type->count; ++i) {
            const api_value_field_t * field = &type->fields[i];
            if (field->name && strcmp(field->name, "Length") == 0)
                place_read(place, field->bit_offset / 8, &text_length, sizeof(text_length));
        }
    }
    for (uint64_t i = 0; i < type->count; ++i) {
        const api_value_field_t * field = &type->fields[i];
        value_place_t member = place_offset(place, field->bit_offset / 8);
        if (!field->name && field->type->kind == API_VALUE_RECORD) {
            text_t nested = {0};
            format_record(&nested, member, field->type, depth);
            if (nested.length > 2) {
                if (separated) put(text, ", ", 2);
                put(text, nested.data + 1, nested.length - 2);
                separated = true;
            }
            common_free(nested.data);
            continue;
        }
        if (separated) put(text, ", ", 2);
        separated = true;
        if (field->name) {
            put(text, field->name, strlen(field->name)); put(text, "=", 1);
        }
        if ((type->kind == API_VALUE_ANSI_STRING || type->kind == API_VALUE_UNICODE_STRING)
            && field->name && strcmp(field->name, "Buffer") == 0) {
            gaddr_t pointer = 0;
            place_read(member, 0, &pointer, field->type->size);
            if (pointer == 0) put(text, "NULL", 4);
            else {
                uint64_t unit = type->kind == API_VALUE_UNICODE_STRING ? 2 : 1;
                put_text(text, pointer, unit, text_length / unit);
            }
        } else if (field->bit_offset % 8 || field->bit_size != field->type->size * 8) {
            uint64_t value = 0;
            for (uint64_t bit = 0; bit < field->bit_size; ++bit) {
                uint8_t byte = 0;
                uint64_t position = field->bit_offset + bit;
                place_read(place, position / 8, &byte, 1);
                value |= (uint64_t)((byte >> (position % 8)) & 1) << bit;
            }
            if (field->type->kind == API_VALUE_SIGNED)
                put_signed(text, sign_extend(value, field->bit_size));
            else put_hex(text, value);
        } else format_value(text, member, field->type, depth);
    }
    put(text, "}", 1);
}

static void format_value(text_t * text, value_place_t place,
    const api_value_type_t * type, unsigned depth)
{
    uint64_t value = 0;
    switch (type->kind) {
    case API_VALUE_SIGNED:
        place_read(place, 0, &value, type->size);
        put_signed(text, sign_extend(value, type->size * 8)); break;
    case API_VALUE_UNSIGNED:
        place_read(place, 0, &value, type->size); put_hex(text, value); break;
    case API_VALUE_STATUS: {
        uint32_t status = 0;
        char output[11] = {0};
        place_read(place, 0, &status, 4);
        snprintf(output, sizeof(output), "0x%08x", (unsigned)status);
        put(text, output, 10); break;
    }
    case API_VALUE_FLOAT: {
        double number = 0;
        if (type->size == 4) {
            float narrow = 0;
            place_read(place, 0, &narrow, 4); number = narrow;
        } else place_read(place, 0, &number, 8);
        put_float(text, number); break;
    }
    case API_VALUE_POINTER:
        place_read(place, 0, &value, type->size);
        if (!value) put(text, "NULL", 4);
        else if (depth >= CALL_FORMAT_POINTER_DEPTH || !type->element || !type->element->size)
            put_hex(text, value);
        else format_value(text, (value_place_t){VALUE_PLACE_GUEST, NULL, value}, type->element, depth + 1);
        break;
    case API_VALUE_FUNCTION_POINTER:
        place_read(place, 0, &value, type->size); put_function(text, value); break;
    case API_VALUE_ANSI:
    case API_VALUE_UTF16:
        place_read(place, 0, &value, type->size);
        if (!value) put(text, "NULL", 4);
        else if (value < 0x10000) { put(text, "#", 1); put_signed(text, (int64_t)value); }
        else put_string(text, value, type->kind == API_VALUE_UTF16 ? 2 : 1, UINT64_MAX);
        break;
    case API_VALUE_RECORD:
    case API_VALUE_ANSI_STRING:
    case API_VALUE_UNICODE_STRING:
        format_record(text, place, type, depth); break;
    case API_VALUE_ARRAY:
        if (type->element->kind == API_VALUE_ANSI || type->element->kind == API_VALUE_UTF16) {
            uint64_t size = type->count * type->element->size;
            uint8_t * bytes = common_alloc(size);
            place_read(place, 0, bytes, size);
            put_string(text, (gaddr_t)(uintptr_t)bytes, type->element->size, type->count);
            common_free(bytes);
        } else {
            put(text, "[", 1);
            for (uint64_t i = 0; i < type->count; ++i) {
                if (i) put(text, ", ", 2);
                format_value(text, place_offset(place, i * type->element->size), type->element, depth);
            }
            put(text, "]", 1);
        }
        break;
    case API_VALUE_UNKNOWN:
    case API_VALUE_UNION:
        put(text, "[", 1);
        for (uint64_t i = 0; i < type->size; ++i) {
            uint8_t byte = 0;
            char encoded[3] = {0};
            place_read(place, i, &byte, 1);
            snprintf(encoded, sizeof(encoded), "%02x", (unsigned)byte);
            if (i) put(text, " ", 1);
            put(text, encoded, 2);
        }
        put(text, "]", 1); break;
    }
}

static uint8_t * call_capture_arguments(uc_engine * uc, gaddr_t stack,
    bool syscall, const api_signature_t * signature)
{
    uint64_t size = 0;
    for (unsigned i = 0; i < signature->count; ++i) size += signature->args[i].value.type->size;
    if (!size) return NULL;
    uint8_t * arguments = common_alloc(size);
    abi_source_t source = {uc, call_amd64(uc), stack, syscall};
    uint64_t offset = 0;
    for (unsigned i = 0; i < signature->count; ++i) {
        const api_value_spec_t * value = &signature->args[i].value;
        if (value->location->mode == API_ABI_INDIRECT) {
            gaddr_t address = 0;
            value_fetch(&source, value->location, source.amd64 ? 8 : 4, (uint8_t *)&address);
            call_read(address, arguments + offset, value->type->size);
        } else value_fetch(&source, value->location, value->type->size, arguments + offset);
        offset += value->type->size;
    }
    return arguments;
}

static void format_argument(text_t * line, const uint8_t * arguments,
    const api_signature_t * signature, unsigned index)
{
    uint64_t offset = 0;
    for (unsigned i = 0; i < index; ++i) offset += signature->args[i].value.type->size;
    const api_parameter_t * parameter = &signature->args[index];
    const api_value_type_t * type = parameter->value.type;
    if (parameter->text_extent && (type->kind == API_VALUE_ANSI || type->kind == API_VALUE_UTF16)) {
        unsigned reference = (unsigned)(parameter->text_extent < 0 ? -parameter->text_extent : parameter->text_extent) - 1;
        uint64_t reference_offset = 0;
        for (unsigned i = 0; i < reference; ++i) reference_offset += signature->args[i].value.type->size;
        uint64_t count = 0, address = 0;
        memcpy(&count, arguments + reference_offset, (size_t)signature->args[reference].value.type->size);
        memcpy(&address, arguments + offset, (size_t)type->size);
        uint64_t unit = type->kind == API_VALUE_UTF16 ? 2 : 1;
        if (parameter->text_extent < 0) count /= unit;
        if (address >= 0x10000) { put_text(line, address, unit, count); return; }
    }
    format_value(line, (value_place_t){VALUE_PLACE_FRAME, arguments ? arguments + offset : NULL, 0}, type, 0);
}

static void call_log_complete(const char * name, const api_signature_t * signature,
    const uint8_t * arguments, gaddr_t result_address, uc_engine * returned)
{
    if (!signature) { trace_log("%s", name); return; }
    text_t line = {0};
    put(&line, signature->name, strlen(signature->name));
    put(&line, "(", 1);
    for (unsigned i = 0; i < signature->count; ++i) {
        if (i) put(&line, ", ", 2);
        format_argument(&line, arguments, signature, i);
    }
    put(&line, ")", 1);
    const api_value_spec_t * result = &signature->ret;
    if (result->type) {
        put(&line, " 返回=", sizeof(" 返回=") - 1);
        if (result->location->mode == API_ABI_INDIRECT) {
            format_value(&line, (value_place_t){VALUE_PLACE_GUEST, NULL, result_address}, result->type, 0);
        } else {
            uint8_t * bytes = common_alloc(result->type->size);
            abi_source_t source = {returned, call_amd64(returned), 0, false};
            value_fetch(&source, result->location, result->type->size, bytes);
            format_value(&line, (value_place_t){VALUE_PLACE_FRAME, bytes, 0}, result->type, 0);
            common_free(bytes);
        }
    }
    trace_log("%s", line.data);
    common_free(line.data);
}

static void record_call(call_state_t * state, const api_export_t * function,
    const abi_source_t * source, gaddr_t return_pc)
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
        gaddr_t pointer = 0;
        value_fetch(source, signature->ret.location, source->amd64 ? 8 : 4, (uint8_t *)&pointer);
        result_address = pointer;
    }
    state->pending[state->pending_count++] = (call_pending_t){copy, signature,
        signature ? call_capture_arguments(source->uc, source->stack, source->syscall, signature) : NULL,
        return_pc, result_address};
}

void call_prepare(call_state_t * state, uc_engine * uc,
    const api_export_t * function, gaddr_t stack, bool syscall, gaddr_t return_pc)
{
    if (!function) return;
    abi_source_t source = {uc, call_amd64(uc), stack, syscall};
    record_call(state, function, &source, return_pc);
    if (function->hook) uc_reg_write(uc, call_pc_register(uc), &function->hook);
}

void call_return(call_state_t * state, uc_engine * returned)
{
    gaddr_t pc = 0;
    uc_reg_read(returned, call_pc_register(returned), &pc);
    for (uint64_t i = state->pending_count; i != 0; --i) {
        call_pending_t * record = &state->pending[i - 1];
        if (record->return_pc != pc) continue;
        for (uint64_t j = state->pending_count; j > i; --j) {
            common_free(state->pending[j - 1].name);
            if (state->pending[j - 1].arguments) common_free(state->pending[j - 1].arguments);
        }
        state->pending_count = i - 1;
        call_log_complete(record->name, record->signature, record->arguments, record->result_address, returned);
        common_free(record->name);
        if (record->arguments) common_free(record->arguments);
        return;
    }
}
