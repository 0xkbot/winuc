/* 调用准备与格式化日志。只修改交接输入；现场安装归context。见docs/dispatch.md。 */
#include "call.h"
#include "call_int.h"
#include "api.h"
#include "backend/trace/trace.h"
#include <math.h>
#include <stdarg.h>

/* ---------------------------------------------------------------- 文本缓冲（单次格式化局部，私有堆） */

typedef struct text {
    char *data;
    size_t length, capacity;
} text_t;

static void put(text_t *o, const char *s, size_t n)
{
    if (o->length + n + 1 > o->capacity) {
        size_t capacity = o->capacity == 0 ? 256 : o->capacity * 2;
        while (capacity < o->length + n + 1)
            capacity *= 2;
        char *data = common_alloc(capacity);
        if (o->data != NULL) {
            memcpy(data, o->data, o->length);
            common_free(o->data);
        }
        o->data = data;
        o->capacity = capacity;
    }
    memcpy(o->data + o->length, s, n);
    o->length += n;
    o->data[o->length] = 0;
}

static void put_str(text_t *o, const char *s)
{
    put(o, s, strlen(s));
}

static void put_digits(text_t *o, uint64_t value, unsigned base, unsigned minimum)
{
    char digits[24];
    unsigned n = 0;
    do {
        digits[sizeof(digits) - 1 - n++] = "0123456789abcdef"[value % base];
        value /= base;
    } while (value != 0 || n < minimum);
    put(o, digits + sizeof(digits) - n, n);
}

static void put_hex(text_t *o, uint64_t value)
{
    put(o, "0x", 2);
    put_digits(o, value, 16, 1);
}

static void put_signed(text_t *o, int64_t value)
{
    if (value < 0) {
        put(o, "-", 1);
        put_digits(o, 0 - (uint64_t)value, 10, 1);
    } else {
        put_digits(o, (uint64_t)value, 10, 1);
    }
}

/* 实际浮点数值：[1e-4, 1e15) 以定点、其余以科学计数输出，至多 6 位小数，去掉末尾 0。 */
static void put_fraction(text_t *o, double v)
{
    uint64_t whole = (uint64_t)v;
    uint64_t fraction = (uint64_t)((v - (double)whole) * 1e6 + 0.5);
    if (fraction >= 1000000) {
        whole++;
        fraction -= 1000000;
    }
    put_digits(o, whole, 10, 1);
    if (fraction != 0) {
        unsigned digits = 6;
        while (fraction % 10 == 0) {
            fraction /= 10;
            digits--;
        }
        put(o, ".", 1);
        put_digits(o, fraction, 10, digits);
    }
}

static void put_float(text_t *o, double v)
{
    if (isnan(v)) {
        put_str(o, "NaN");
        return;
    }
    if (isinf(v)) {
        put_str(o, v < 0 ? "-Infinity" : "Infinity");
        return;
    }
    if (v < 0) {
        put(o, "-", 1);
        v = -v;
    }
    if (v == 0 || (v >= 1e-4 && v < 1e15)) {
        put_fraction(o, v);
        return;
    }
    int exponent = (int)floor(log10(v));
    double mantissa = v / pow(10, exponent);
    if (mantissa >= 10) {
        mantissa /= 10;
        exponent++;
    }
    put_fraction(o, mantissa);
    put(o, "e", 1);
    put_signed(o, exponent);
}

/* ---------------------------------------------------------------- 字符串内容 */

/* UTF-16 代码单元转 UTF-8 并转义：引号、反斜杠与控制字符；孤立代理项保留为 \uXXXX。 */
static void put_utf16(text_t *o, const uint16_t *s, size_t count)
{
    for (size_t i = 0; i < count; i++) {
        uint32_t c = s[i];
        if (c >= 0xD800 && c <= 0xDBFF && i + 1 < count && s[i + 1] >= 0xDC00 && s[i + 1] <= 0xDFFF) {
            c = 0x10000 + ((c - 0xD800) << 10) + (s[i + 1] - 0xDC00);
            i++;
        } else if (c >= 0xD800 && c <= 0xDFFF) {
            put(o, "\\u", 2);
            put_digits(o, c, 16, 4);
            continue;
        }
        char b[4];
        switch (c) {
        case '"':
            put(o, "\\\"", 2);
            continue;
        case '\\':
            put(o, "\\\\", 2);
            continue;
        case '\n':
            put(o, "\\n", 2);
            continue;
        case '\r':
            put(o, "\\r", 2);
            continue;
        case '\t':
            put(o, "\\t", 2);
            continue;
        }
        if (c < 0x20 || c == 0x7F) {
            put(o, "\\u", 2);
            put_digits(o, c, 16, 4);
        } else if (c < 0x80) {
            b[0] = (char)c;
            put(o, b, 1);
        } else if (c < 0x800) {
            b[0] = (char)(0xC0 | (c >> 6));
            b[1] = (char)(0x80 | (c & 0x3F));
            put(o, b, 2);
        } else if (c < 0x10000) {
            b[0] = (char)(0xE0 | (c >> 12));
            b[1] = (char)(0x80 | ((c >> 6) & 0x3F));
            b[2] = (char)(0x80 | (c & 0x3F));
            put(o, b, 3);
        } else {
            b[0] = (char)(0xF0 | (c >> 18));
            b[1] = (char)(0x80 | ((c >> 12) & 0x3F));
            b[2] = (char)(0x80 | ((c >> 6) & 0x3F));
            b[3] = (char)(0x80 | (c & 0x3F));
            put(o, b, 4);
        }
    }
}

/* ANSI 内容经 Windows ACP 转 UTF-16 后按同一规则输出；转码失败打印 <encoding_error=实际错误码>。 */
static void put_ansi(text_t *o, const char *s, size_t count)
{
    if (count == 0) {
        put(o, "\"\"", 2);
        return;
    }
    int wide = MultiByteToWideChar(CP_ACP, MB_ERR_INVALID_CHARS, s, (int)count, NULL, 0);
    if (wide == 0) {
        put_str(o, "<encoding_error=");
        put_digits(o, GetLastError(), 10, 1);
        put(o, ">", 1);
        return;
    }
    uint16_t *w = common_alloc((size_t)wide * sizeof(uint16_t));
    MultiByteToWideChar(CP_ACP, MB_ERR_INVALID_CHARS, s, (int)count, (LPWSTR)w, wide);
    put(o, "\"", 1);
    put_utf16(o, w, (size_t)wide);
    put(o, "\"", 1);
    common_free(w);
}

static void put_wide(text_t *o, const uint16_t *s, size_t count)
{
    put(o, "L\"", 2);
    put_utf16(o, s, count);
    put(o, "\"", 1);
}

char *call_format_wide(const wchar_t *text, size_t count)
{
    text_t result = {0};
    put_wide(&result, (const uint16_t *)text, count);
    return result.data;
}

/* 按字符读取到第一个 NUL；成功时把不含终止符的私有堆内容交给调用方。 */
static bool read_terminated(gaddr_t address, size_t unit, size_t limit, uint8_t **bytes, size_t *length)
{
    text_t raw = {0};
    for (; limit != 0; address += unit, limit--) {
        uint8_t character[2] = {0};
        if (!common_observe_read_guest(character, address, unit)) {
            if (raw.data != NULL)
                common_free(raw.data);
            return false;
        }
        if (character[0] == 0 && character[1] == 0)
            break;
        put(&raw, (const char *)character, unit);
    }
    if (raw.data == NULL)
        raw.data = common_alloc(unit);
    *bytes = (uint8_t *)raw.data;
    *length = raw.length;
    return true;
}

/* 字符串指针：NULL、#n（非零且小于 0x10000，不解引用）、内容或 <unreadable>。 */
static void put_string_pointer(text_t *o, gaddr_t address, bool wide, size_t limit)
{
    if (address == 0) {
        put_str(o, "NULL");
        return;
    }
    if (address < 0x10000) {
        put(o, "#", 1);
        put_digits(o, address, 10, 1);
        return;
    }
    uint8_t *bytes = NULL;
    size_t length = 0;
    if (!read_terminated(address, wide ? 2 : 1, limit, &bytes, &length)) {
        put_str(o, "<unreadable>");
        return;
    }
    if (wide)
        put_wide(o, (const uint16_t *)bytes, length / 2);
    else
        put_ansi(o, (const char *)bytes, length);
    if (bytes != NULL)
        common_free(bytes);
}

/* ---------------------------------------------------------------- 值格式化 */

/* 当前参数格式化期间的展开链：指回链中同一地址、同一布局时打印 <ref>。 */
typedef struct chain {
    gaddr_t address;
    const api_value_type_t *type;
    const struct chain *next;
} chain_t;

/* 参数槽和返回值借用本地字节。指针目标只传递地址，按布局读到具体成员。 */
typedef struct value_source {
    const uint8_t *local;
    gaddr_t guest;
} value_source_t;

static void format_value(text_t *o, value_source_t source, const api_value_type_t *type, const chain_t *chain);

static value_source_t value_at(value_source_t source, size_t offset)
{
    if (source.local != NULL)
        source.local += offset;
    else
        source.guest += offset;
    return source;
}

static bool read_value(text_t *o, value_source_t source, void *out, size_t size)
{
    if (source.local != NULL) {
        memcpy(out, source.local, size);
        return true;
    }
    if (common_observe_read_guest(out, source.guest, size))
        return true;
    put_str(o, "<unreadable>");
    return false;
}

static int64_t sign_extend(uint64_t v, size_t bits)
{
    return bits >= 64 ? (int64_t)v : (int64_t)(v << (64 - bits)) >> (64 - bits);
}

static void put_function(text_t *o, gaddr_t address)
{
    put_hex(o, address);
    const api_binding_t *b = api_match(address);
    if (b != NULL) {
        put(o, "(", 1);
        put_str(o, api_binding_name(b));
        put(o, ")", 1);
    }
}

static void format_pointee(text_t *o, gaddr_t address, const api_value_type_t *type, const chain_t *chain)
{
    for (const chain_t *c = chain; c != NULL; c = c->next)
        if (c->address == address && c->type == type) {
            put_str(o, "<ref>");
            return;
        }
    chain_t link = {address, type, chain};
    format_value(o, (value_source_t){.guest = address}, type, &link);
}

/* ANSI_STRING / UNICODE_STRING：只有 Buffer 内容依赖 Length。 */
static void format_counted(text_t *o, value_source_t source, const api_value_type_t *type)
{
    const api_value_field_t *f = type->fields;
    uint64_t length = 0, maximum = 0;
    gaddr_t buffer = 0;
    put_str(o, "{Length=");
    bool have_length = read_value(o, value_at(source, f[0].bit_offset / 8), &length, f[0].type->size);
    if (have_length)
        put_hex(o, length);
    put_str(o, ", MaximumLength=");
    if (read_value(o, value_at(source, f[1].bit_offset / 8), &maximum, f[1].type->size))
        put_hex(o, maximum);
    put_str(o, ", Buffer=");
    if (!read_value(o, value_at(source, f[2].bit_offset / 8), &buffer, f[2].type->size)) {
        put(o, "}", 1);
        return;
    }
    if (buffer == 0) {
        put_str(o, "NULL");
    } else if (!have_length) {
        put_str(o, "<unreadable>");
    } else {
        uint8_t *content = common_alloc(length == 0 ? 1 : (size_t)length);
        if (!common_observe_read_guest(content, buffer, (size_t)length))
            put_str(o, "<unreadable>");
        else if (type->kind == API_VALUE_UNICODE_STRING)
            put_wide(o, (const uint16_t *)content, (size_t)length / 2);
        else
            put_ansi(o, (const char *)content, (size_t)length);
        common_free(content);
    }
    put(o, "}", 1);
}

/* 结构体 / 联合体成员；匿名成员直接展开其子成员。 */
static void format_fields(text_t *o, value_source_t source, const api_value_type_t *type, const chain_t *chain, bool *first)
{
    for (size_t i = 0; i < type->count; i++) {
        const api_value_field_t *f = &type->fields[i];
        value_source_t at = value_at(source, f->bit_offset / 8);
        if (f->name == NULL && f->type->kind == API_VALUE_RECORD) {
            format_fields(o, at, f->type, chain, first);
            continue;
        }
        if (!*first)
            put(o, ", ", 2);
        *first = false;
        if (f->name != NULL) {
            put_str(o, f->name);
            put(o, "=", 1);
        }
        if (f->bit_size != f->type->size * 8 || f->bit_offset % 8 != 0) {
            size_t shift = f->bit_offset % 8;
            uint64_t v = 0;
            if (!read_value(o, at, &v, (shift + f->bit_size + 7) / 8))
                continue;
            v = (v >> shift) & (f->bit_size >= 64 ? ~0ull : (1ull << f->bit_size) - 1);
            if (f->type->kind == API_VALUE_SIGNED)
                put_signed(o, sign_extend(v, f->bit_size));
            else
                put_hex(o, v);
            continue;
        }
        format_value(o, at, f->type, chain);
    }
}

static void format_value(text_t *o, value_source_t source, const api_value_type_t *type, const chain_t *chain)
{
    uint64_t value = 0;
    if (type->kind != API_VALUE_RECORD && type->kind != API_VALUE_ARRAY &&
        type->kind != API_VALUE_ANSI_STRING && type->kind != API_VALUE_UNICODE_STRING) {
        size_t size = type->size < sizeof(value) ? type->size : sizeof(value);
        if (!read_value(o, source, &value, size))
            return;
    }
    switch (type->kind) {
    case API_VALUE_UNKNOWN:
    case API_VALUE_UNSIGNED:
        put_hex(o, value);
        break;
    case API_VALUE_SIGNED:
        put_signed(o, sign_extend(value, type->size * 8));
        break;
    case API_VALUE_STATUS:
        put(o, "0x", 2);
        put_digits(o, (uint32_t)value, 16, 8);
        break;
    case API_VALUE_FLOAT:
        if (type->size == 4) {
            float f = 0;
            memcpy(&f, &value, 4);
            put_float(o, f);
        } else {
            double d = 0;
            memcpy(&d, &value, 8);
            put_float(o, d);
        }
        break;
    case API_VALUE_POINTER: {
        gaddr_t address = (gaddr_t)value;
        if (address == 0)
            put_str(o, "NULL");
        else if (type->element->kind == API_VALUE_UNKNOWN)
            put_hex(o, address);
        else
            format_pointee(o, address, type->element, chain);
        break;
    }
    case API_VALUE_FUNCTION_POINTER: {
        gaddr_t address = (gaddr_t)value;
        if (address == 0)
            put_str(o, "NULL");
        else
            put_function(o, address);
        break;
    }
    case API_VALUE_ANSI:
    case API_VALUE_UTF16:
        put_string_pointer(o, (gaddr_t)value, type->kind == API_VALUE_UTF16, SIZE_MAX);
        break;
    case API_VALUE_ANSI_STRING:
    case API_VALUE_UNICODE_STRING:
        format_counted(o, source, type);
        break;
    case API_VALUE_RECORD: {
        bool first = true;
        put(o, "{", 1);
        format_fields(o, source, type, chain, &first);
        put(o, "}", 1);
        break;
    }
    case API_VALUE_ARRAY: {
        const api_value_type_t *e = type->element;
        if ((e->kind == API_VALUE_ANSI && e->size == 1) || (e->kind == API_VALUE_UTF16 && e->size == 2)) {
            uint8_t *bytes = common_alloc(type->size);
            if (read_value(o, source, bytes, type->size)) {
                size_t n = 0;
                if (e->size == 1) {
                    while (n < type->count && bytes[n] != 0)
                        n++;
                    put_ansi(o, (const char *)bytes, n);
                } else {
                    const uint16_t *wide = (const uint16_t *)bytes;
                    while (n < type->count && wide[n] != 0)
                        n++;
                    put_wide(o, wide, n);
                }
            }
            common_free(bytes);
            break;
        }
        put(o, "[", 1);
        for (size_t i = 0; i < type->count; i++) {
            if (i != 0)
                put(o, ", ", 2);
            format_value(o, value_at(source, i * e->size), e, chain);
        }
        put(o, "]", 1);
        break;
    }
    }
}

/* ---------------------------------------------------------------- 参数与返回值取值（docs/trace/format.md#调用时记录） */

static bool context_code64(const runtime_cpu_state_t *c)
{
    return (c->segment[1].flags & (1u << 21)) != 0;
}

static gaddr_t context_sp(const runtime_cpu_state_t *c)
{
    return context_code64(c) ? c->gpr[4] : (uint32_t)c->gpr[4];
}

/* 只在本次格式化借用；stack是第一个栈参数，不复制参数或CPU。 */
typedef struct argument_source {
    const runtime_cpu_state_t *cpu;
    gaddr_t stack;
    bool syscall;
} argument_source_t;

static bool argument(const argument_source_t *source, const api_signature_t *s,
                     unsigned i, uint8_t value[8])
{
    const runtime_cpu_state_t *c = source->cpu;
    memset(value, 0, 8);
    if (context_code64(c)) {
        if (i < 4) {
            if (!source->syscall && s->args[i]->kind == API_VALUE_FLOAT)
                memcpy(value, c->fx + 160 + 16 * i, 8);
            else {
                const unsigned registers[4] = {source->syscall ? 10u : 1u, 2, 8, 9};
                memcpy(value, &c->gpr[registers[i]], 8);
            }
            return true;
        }
        return common_observe_read_guest(value, source->stack + 8 * (uint64_t)(i - 4), 8);
    }
    size_t offset = 0;
    for (unsigned k = 0; k < i; k++)
        offset += (s->args[k]->size + 3) & ~(size_t)3;
    return common_observe_read_guest(value, (uint32_t)(source->stack + offset), s->args[i]->size);
}

/* x87 80 位扩展精度（FSAVE 映像中 ST0 的 10 字节）转 double。 */
static double x87_to_double(const BYTE *r)
{
    uint64_t mantissa = 0;
    memcpy(&mantissa, r, 8);
    unsigned exponent = (unsigned)(r[8] | (r[9] << 8)) & 0x7FFF;
    bool negative = (r[9] & 0x80) != 0;
    double v;
    if (exponent == 0x7FFF)
        v = (mantissa << 1) == 0 ? INFINITY : NAN;
    else
        v = ldexp((double)mantissa, (int)exponent - 16383 - 63);
    return negative ? -v : v;
}

/* 返回值：x64 整数 / 指针 / STATUS 取 RAX，FLOAT 取 XMM0；x86 取 EAX，8 字节整数取 EDX:EAX，FLOAT 取 ST0。 */


/* ---------------------------------------------------------------- 参数行与待返回记录 */

/* return_pc：普通调用为入口栈顶返回地址（实际未读取时为 0），syscall 门为门续行 PC。 */


static void set_pc(runtime_cpu_state_t *c, gaddr_t pc)
{
    c->pc = pc;
}

call_state_t *call_state_create(void)
{
    if (!g_log_calls)
        return NULL;
    call_state_t *state = common_alloc(sizeof(*state));
    state->pending_capacity = 16;
    state->pending_address = (uintptr_t)common_alloc((size_t)state->pending_capacity * sizeof(call_pending_t));
    return state;
}
void call_state_destroy(call_state_t *state)
{
    if (!g_log_calls)
        return;
    common_free(call_state_pending(state));
    common_free(state);
}
call_scope_t call_scope_begin(call_state_t *state, bool nested)
{
    return (call_scope_t){.state_address = (uintptr_t)state, .base = g_log_calls && nested ? state->pending_count : 0};
}
void call_scope_discard(call_scope_t *scope)
{
    if (g_log_calls)
        call_scope_state(scope)->pending_count = scope->base;
}
static void format_argument(text_t *line, const argument_source_t *source, const api_signature_t *signature,
                            unsigned index)
{
    uint8_t value[8];
    if (!argument(source, signature, index, value)) {
        put_str(line, "<unreadable>");
        return;
    }
    const api_value_type_t *type = signature->args[index];
    int extent = signature->text_extents == NULL ? 0 : signature->text_extents[index];
    if (extent == 0) {
        format_value(line, (value_source_t){.local = value}, type, NULL);
        return;
    }
    uint64_t address = 0;
    memcpy(&address, value, type->size);
    unsigned length_index = (unsigned)(extent < 0 ? -extent : extent) - 1;
    uint8_t raw_length[8];
    if (!argument(source, signature, length_index, raw_length)) {
        put_hex(line, address);
        return;
    }
    const api_value_type_t *length_type = signature->args[length_index];
    uint64_t length = 0;
    memcpy(&length, raw_length, length_type->size);
    if (length_type->kind == API_VALUE_SIGNED && sign_extend(length, length_type->size * 8) < 0) {
        put_hex(line, address);
        return;
    }
    bool wide = type->kind == API_VALUE_UTF16;
    if (extent < 0 && wide)
        length /= sizeof(uint16_t);
    put_string_pointer(line, address, wide, length > SIZE_MAX ? SIZE_MAX : (size_t)length);
}

static void log_call(call_scope_t *scope, const api_binding_t *b, const argument_source_t *source, gaddr_t return_pc)
{
    const runtime_cpu_state_t *c = source->cpu;
    call_state_t *t = call_scope_state(scope);
    common_errors_t saved = common_errors_save();
    const api_signature_t *s = b != NULL ? api_binding_signature(b) : NULL;
    if (s != NULL) {
        text_t line = {0};
        put_str(&line, s->name);
        put(&line, "(", 1);
        for (unsigned i = 0; i < s->count; i++) {
            if (i != 0)
                put(&line, ", ", 2);
            format_argument(&line, source, s, i);
        }
        put(&line, ")", 1);
        trace_log("%s", line.data);
        common_free(line.data);
    }
    if (s != NULL || (b != NULL && b->hook != 0)) {
        if (t->pending_count == t->pending_capacity) {
            uint64_t capacity = t->pending_capacity * 2;
            call_pending_t *calls = common_alloc((size_t)capacity * sizeof(call_pending_t));
            memcpy(calls, call_state_pending(t), (size_t)t->pending_count * sizeof(call_pending_t));
            common_free(call_state_pending(t));
            t->pending_address = (uintptr_t)calls;
            t->pending_capacity = capacity;
        }
        call_pending_t *call = &call_state_pending(t)[t->pending_count++];
        call->signature_address = (uintptr_t)s;
        call->entry_sp = context_sp(c);
        call->return_pc = return_pc;
        call->reported = false;
        call->code64 = context_code64(c);
    }
    common_errors_restore(saved);
}
void call_prepare(call_scope_t *scope, runtime_cpu_state_t *context, gaddr_t target)
{
    const api_binding_t *binding = api_match(target);
    if (g_log_calls) {
        gaddr_t return_pc = 0;
        if (!common_observe_read_guest(&return_pc, context_sp(context), context_code64(context) ? 8 : 4))
            return_pc = 0;
        argument_source_t source = {.cpu = context,
            .stack = context_code64(context) ? context_sp(context) + 0x28 : (uint32_t)(context_sp(context) + 4)};
        log_call(scope, binding, &source, return_pc);
    }
    set_pc(context, binding != NULL && binding->hook != 0 ? binding->hook : target);
}
void call_log_syscall(call_scope_t *scope, const runtime_cpu_state_t *context,
                     const api_binding_t *binding, gaddr_t arguments, gaddr_t continuation)
{
    if (g_log_calls) {
        argument_source_t source = {.cpu = context, .stack = arguments, .syscall = true};
        log_call(scope, binding, &source, continuation);
    }
}

static void return_value(const call_return_t *result, const api_signature_t *signature, uint8_t value[8])
{
    const api_value_type_t *type = signature->ret;
    memset(value, 0, 8);
    if (result->code64) {
        memcpy(value, type->kind == API_VALUE_FLOAT ? &result->floating : &result->integer, 8);
    } else if (type->kind == API_VALUE_FLOAT) {
        double d = x87_to_double(result->x87);
        if (type->size == 4) {
            float f = (float)d;
            memcpy(value, &f, 4);
        } else {
            memcpy(value, &d, 8);
        }
    } else {
        memcpy(value, &result->integer, 8);
    }
}

void call_return(call_scope_t *scope, const call_return_t *result)
{
    if (!g_log_calls)
        return;
    call_state_t *thread = call_scope_state(scope);
    gaddr_t sp = result->sp, pc = result->pc;
    while (thread->pending_count > scope->base) {
        const call_pending_t *top = &call_state_pending(thread)[thread->pending_count - 1];
        if (top->code64 != result->code64 || top->entry_sp >= sp)
            break;
        thread->pending_count--;
        const api_signature_t *signature = (const api_signature_t *)(uintptr_t)top->signature_address;
        if (pc != top->return_pc || top->reported || signature == NULL || signature->ret == NULL)
            continue;
        common_errors_t saved = common_errors_save();
        uint8_t value[8];
        return_value(result, signature, value);
        text_t line = {0};
        format_value(&line, (value_source_t){.local = value}, signature->ret, NULL);
        trace_log("%s 返回=%s", signature->name, line.data);
        common_free(line.data);
        common_errors_restore(saved);
    }
}

