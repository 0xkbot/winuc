#include "wbem_text.h"
#include <stdio.h>
#include <string.h>
#include <wchar.h>

typedef struct text_buffer {
    wchar_t *data;
    size_t length, capacity;
} text_buffer_t;

/* 表内序列化类型不完整是后端错误，不能交付伪造成功。 */
static __declspec(noreturn) void format_failure(void)
{
    common_failure_fatal(&(common_failure_t){.operation = "wbem_text_create",
                                             .status = (uint32_t)WBEM_E_NOT_SUPPORTED,
                                             .reason = "unsupported image property type"});
}

/* 扩容并追加本次生成的 MOF 文本；顶层函数释放缓冲。 */
static void append(text_buffer_t *out, const wchar_t *text, size_t length)
{
    size_t needed = out->length + length;
    if (needed > out->capacity) {
        size_t capacity = out->capacity * 2 + length;
        wchar_t *data = common_alloc(capacity * sizeof(*data));
        memcpy(data, out->data, out->length * sizeof(*data));
        common_free(out->data);
        out->data = data;
        out->capacity = capacity;
    }
    memcpy(out->data + out->length, text, length * sizeof(*text));
    out->length += length;
}

/* 向 MOF 输出缓冲追加以 NUL 结尾的文字。 */
static void literal(text_buffer_t *out, const wchar_t *text)
{
    append(out, text, wcslen(text));
}

/* 把 BSTR 转义为带引号的 MOF 字符串字面量。 */
static void string_value(text_buffer_t *out, BSTR value)
{
    literal(out, L"\"");
    for (UINT i = 0; i < SysStringLen(value); ++i) {
        switch (value[i]) {
        case L'"':
            literal(out, L"\\\"");
            break;
        case L'\\':
            literal(out, L"\\\\");
            break;
        case L'\n':
            literal(out, L"\\n");
            break;
        case L'\r':
            literal(out, L"\\r");
            break;
        case L'\t':
            literal(out, L"\\t");
            break;
        case L'\b':
            literal(out, L"\\b");
            break;
        case L'\f':
            literal(out, L"\\f");
            break;
        default:
            append(out, value + i, 1);
            break;
        }
    }
    literal(out, L"\"");
}

/* 按 CIMTYPE 将画像 VARIANT 序列化为 MOF 属性值，并保留约定的整数引号形态。 */
static void property_value(text_buffer_t *out, const wbem_text_property_t *property, bool quoted_number)
{
    wchar_t number[32];
    switch (property->type) {
    case CIM_STRING:
        string_value(out, V_BSTR(&property->value));
        return;
    case CIM_UINT64:
        if (quoted_number)
            literal(out, L"\"");
        append(out, V_BSTR(&property->value), SysStringLen(V_BSTR(&property->value)));
        if (quoted_number)
            literal(out, L"\"");
        return;
    case CIM_UINT32:
    case CIM_UINT16:
        swprintf(number, 32, L"%lu", (ULONG)V_I4(&property->value));
        literal(out, number);
        return;
    case CIM_SINT32:
        swprintf(number, 32, L"%ld", V_I4(&property->value));
        literal(out, number);
        return;
    case CIM_BOOLEAN:
        literal(out, V_BOOL(&property->value) ? L"TRUE" : L"FALSE");
        return;
    }
    format_failure();
}

/* 类声明直接使用同一属性定义的 CIMTYPE。 */
static LPCWSTR type_name(CIMTYPE type)
{
    switch (type) {
    case CIM_STRING: return L"string";
    case CIM_UINT64: return L"uint64";
    case CIM_UINT32: return L"uint32";
    case CIM_UINT16: return L"uint16";
    case CIM_SINT32: return L"sint32";
    case CIM_BOOLEAN: return L"boolean";
    }
    format_failure();
}

/* 同一已交付对象的选中属性直接生成 MOF，不保留宿主原文或替换扫描。 */
BSTR wbem_text_create(LPCWSTR klass, wbem_object_kind_t kind,
    const wbem_text_property_t *properties, size_t count)
{
    common_errors_t saved = common_errors_save();
    text_buffer_t out = {0};
    literal(&out, kind == WBEM_OBJECT_CLASS ? L"class " : L"instance of ");
    literal(&out, klass);
    literal(&out, L"\r\n{\r\n");
    for (size_t i = 0; i < count; i++) {
        literal(&out, L"\t");
        if (kind == WBEM_OBJECT_CLASS) {
            literal(&out, type_name(properties[i].type));
            literal(&out, L" ");
        }
        literal(&out, properties[i].name);
        literal(&out, L" = ");
        property_value(&out, &properties[i], true);
        literal(&out, L";\r\n");
    }
    literal(&out, L"};\r\n");
    BSTR result = SysAllocStringLen(out.data, (UINT)out.length);
    if (!result)
        common_failure_fatal(&(common_failure_t){.operation = "SysAllocStringLen", .status = (uint32_t)E_OUTOFMEMORY});
    common_free(out.data);
    common_errors_restore(saved);
    return result;
}
