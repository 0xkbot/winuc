/* 调用准备与格式化日志。只修改交接输入；现场安装归context。见docs/design/dispatch.md。 */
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

static bool context_code64(const runtime_cpu_state_t *c)
{
    return (c->segment[1].flags & (1u << 21)) != 0;
}

static gaddr_t context_sp(const runtime_cpu_state_t *c)
{
    return context_code64(c) ? c->gpr[4] : (uint32_t)c->gpr[4];
}

/* 入口与返回只借用 runtime 已有现场；stack 为原始栈参数区锚点。 */
typedef struct abi_source {
    const runtime_cpu_state_t *cpu;
    gaddr_t stack;
    bool syscall;
} abi_source_t;

typedef enum value_source_kind {
    VALUE_SOURCE_GUEST,
    VALUE_SOURCE_ABI,
} value_source_kind_t;

typedef struct value_source {
    value_source_kind_t kind;
    size_t offset;
    union {
        gaddr_t guest;
        struct {
            const abi_source_t *source;
            const api_abi_location_t *location;
        } abi;
    };
} value_source_t;

static void format_value(text_t *o, value_source_t source, const api_value_type_t *type, const chain_t *chain);

static value_source_t value_at(value_source_t source, size_t offset)
{
    source.offset += offset;
    return source;
}

/* x87 80 位扩展精度（FXSAVE 映像中 ST0 的 10 字节）转 double。 */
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

/* 生成的位置已确定逻辑覆盖范围；这里只读取本次成员与片段的交集。 */
static bool read_piece(const abi_source_t *source, const api_abi_piece_t *piece,
                       size_t offset, void *out, size_t size)
{
    const runtime_cpu_state_t *cpu = source->cpu;
    size_t at = piece->source_offset + offset;
    switch (piece->space) {
    case API_ABI_GPR: {
        unsigned index = source->syscall && piece->index == 1 ? 10u : piece->index;
        memcpy(out, (const uint8_t *)&cpu->gpr[index] + at, size);
        return true;
    }
    case API_ABI_VECTOR: {
        uint8_t *bytes = out;
        if (at < 16) {
            size_t low = size < 16 - at ? size : 16 - at;
            memcpy(bytes, cpu->fx + 160 + 16 * piece->index + at, low);
            bytes += low;
            size -= low;
            at += low;
        }
        if (size != 0)
            memcpy(bytes, cpu->ymmh + 16 * piece->index + at - 16, size);
        return true;
    }
    case API_ABI_X87: {
        double value = x87_to_double(cpu->fx + 32);
        if (piece->size == 4) {
            float small = (float)value;
            memcpy(out, (const uint8_t *)&small + at, size);
        } else {
            memcpy(out, (const uint8_t *)&value + at, size);
        }
        return true;
    }
    case API_ABI_STACK: {
        gaddr_t address = source->stack + at;
        if (!context_code64(cpu))
            address = (uint32_t)address;
        return common_observe_read_guest(out, address, size);
    }
    }
    __builtin_unreachable();
}

static bool source_read(value_source_t source, void *out, size_t size)
{
    switch (source.kind) {
    case VALUE_SOURCE_GUEST:
        return common_observe_read_guest(out, source.guest + source.offset, size);
    case VALUE_SOURCE_ABI:
        for (unsigned i = 0; i < source.abi.location->count; i++) {
            const api_abi_piece_t *piece = &source.abi.location->pieces[i];
            size_t first = source.offset > piece->value_offset ? source.offset : piece->value_offset;
            size_t last = source.offset + size < piece->value_offset + piece->size ?
                source.offset + size : piece->value_offset + piece->size;
            if (first < last && !read_piece(source.abi.source, piece, first - piece->value_offset,
                    (uint8_t *)out + first - source.offset, last - first))
                return false;
        }
        return true;
    }
    __builtin_unreachable();
}

static bool read_value(text_t *o, value_source_t source, void *out, size_t size)
{
    if (source_read(source, out, size))
        return true;
    put_str(o, "<unreadable>");
    return false;
}

/* INDIRECT 的片段是指针本身，解析后改为对象的内存视图，不拷贝对象。 */
static bool value_source_bind(const abi_source_t *source, const api_value_spec_t *value,
                            value_source_t *out)
{
    *out = (value_source_t){.kind = VALUE_SOURCE_ABI,
        .abi = {.source = source, .location = value->location}};
    switch (value->location->mode) {
    case API_ABI_DIRECT:
        return true;
    case API_ABI_INDIRECT: {
        gaddr_t address = 0;
        if (!source_read(*out, &address, context_code64(source->cpu) ? 8 : 4))
            return false;
        *out = (value_source_t){.kind = VALUE_SOURCE_GUEST, .guest = address};
        return true;
    }
    }
    __builtin_unreachable();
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
    format_value(o, (value_source_t){.kind = VALUE_SOURCE_GUEST, .guest = address}, type, &link);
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

/* ---------------------------------------------------------------- 参数与返回值取值（docs/design/trace.md#调用时记录） */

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
static void format_argument(text_t *line, const abi_source_t *source, const api_signature_t *signature,
                            unsigned index)
{
    const api_parameter_t *parameter = &signature->args[index];
    const api_value_type_t *type = parameter->value.type;
    value_source_t value = {0};
    if (!value_source_bind(source, &parameter->value, &value)) {
        put_str(line, "<unreadable>");
        return;
    }
    int extent = parameter->text_extent;
    if (extent == 0) {
        format_value(line, value, type, NULL);
        return;
    }
    gaddr_t address = 0;
    if (!read_value(line, value, &address, type->size))
        return;
    unsigned length_index = (unsigned)(extent < 0 ? -extent : extent) - 1;
    const api_value_spec_t *length_spec = &signature->args[length_index].value;
    const api_value_type_t *length_type = length_spec->type;
    value_source_t length_source = {0};
    uint64_t length = 0;
    if (!value_source_bind(source, length_spec, &length_source) ||
        !source_read(length_source, &length, length_type->size)) {
        put_hex(line, address);
        return;
    }
    if (length_type->kind == API_VALUE_SIGNED && sign_extend(length, length_type->size * 8) < 0) {
        put_hex(line, address);
        return;
    }
    bool wide = type->kind == API_VALUE_UTF16;
    if (extent < 0 && wide)
        length /= sizeof(uint16_t);
    put_string_pointer(line, address, wide, length > SIZE_MAX ? SIZE_MAX : (size_t)length);
}

static void log_call(call_scope_t *scope, const api_binding_t *b, const abi_source_t *source, gaddr_t return_pc)
{
    const runtime_cpu_state_t *c = source->cpu;
    call_state_t *t = call_scope_state(scope);
    common_errors_t saved = common_errors_save();
    const api_signature_t *s = b != NULL ? api_binding_signature(b) : NULL;
    gaddr_t result_address = 0;
    bool result_address_read = false;
    if (s != NULL && s->ret.type != NULL) {
        switch (s->ret.location->mode) {
        case API_ABI_DIRECT:
            break;
        case API_ABI_INDIRECT: {
            value_source_t value = {0};
            result_address_read = value_source_bind(source, &s->ret, &value);
            if (result_address_read)
                result_address = value.guest;
            break;
        }
        }
    }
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
    } else if (b != NULL) {
        trace_log("%s", api_binding_name(b));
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
        call->result_address = result_address;
        call->result_address_read = result_address_read;
        call->direct_syscall = source->syscall && b->syscall_hook == 0;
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
        abi_source_t source = {.cpu = context,
            .stack = context_code64(context) ? context_sp(context) + 0x28 : (uint32_t)(context_sp(context) + 4)};
        log_call(scope, binding, &source, return_pc);
    }
    set_pc(context, binding != NULL && binding->hook != 0 ? binding->hook : target);
}
void call_log_syscall(call_scope_t *scope, const runtime_cpu_state_t *context,
                     const api_binding_t *binding, gaddr_t arguments, gaddr_t continuation)
{
    if (g_log_calls) {
        abi_source_t source = {.cpu = context, .stack = arguments, .syscall = true};
        log_call(scope, binding, &source, continuation);
    }
}

void call_return(call_scope_t *scope, const runtime_cpu_state_t *returned)
{
    if (!g_log_calls)
        return;
    call_state_t *thread = call_scope_state(scope);
    gaddr_t sp = context_sp(returned), pc = returned->pc;
    bool code64 = context_code64(returned);
    abi_source_t source = {.cpu = returned};
    while (thread->pending_count > scope->base) {
        const call_pending_t *top = &call_state_pending(thread)[thread->pending_count - 1];
        if (top->code64 != code64 || top->entry_sp > sp ||
            (top->entry_sp == sp && !(top->direct_syscall && pc == top->return_pc)))
            break;
        thread->pending_count--;
        const api_signature_t *signature = (const api_signature_t *)(uintptr_t)top->signature_address;
        if (pc != top->return_pc || top->reported || signature == NULL || signature->ret.type == NULL)
            continue;
        common_errors_t saved = common_errors_save();
        value_source_t value = {0};
        bool readable = false;
        switch (signature->ret.location->mode) {
        case API_ABI_DIRECT:
            readable = value_source_bind(&source, &signature->ret, &value);
            break;
        case API_ABI_INDIRECT:
            readable = top->result_address_read;
            value = (value_source_t){.kind = VALUE_SOURCE_GUEST, .guest = top->result_address};
            break;
        }
        text_t line = {0};
        if (readable)
            format_value(&line, value, signature->ret.type, NULL);
        else
            put_str(&line, "<unreadable>");
        trace_log("%s 返回=%s", signature->name, line.data);
        common_free(line.data);
        common_errors_restore(saved);
    }
}
