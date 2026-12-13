/* 固定画像 SELECT 的解析、投影和实例条件求值；发布前由发起线程解析一次。 */
#include "wbem_query.h"
#include "wbem.h"
#include <wchar.h>
#include <stdlib.h>

typedef enum query_token {
    TOKEN_END,
    TOKEN_NAME,
    TOKEN_STRING,
    TOKEN_NUMBER,
    TOKEN_STAR,
    TOKEN_COMMA,
    TOKEN_LEFT,
    TOKEN_RIGHT,
    TOKEN_EQ,
    TOKEN_NE,
    TOKEN_LT,
    TOKEN_LE,
    TOKEN_GT,
    TOKEN_GE,
} query_token_t;
typedef enum query_node_kind {
    NODE_PROPERTY,
    NODE_STRING,
    NODE_NUMBER,
    NODE_BOOLEAN,
    NODE_NULL,
    NODE_AND,
    NODE_OR,
    NODE_NOT,
    NODE_EQ,
    NODE_NE,
    NODE_LT,
    NODE_LE,
    NODE_GT,
    NODE_GE,
    NODE_LIKE,
    NODE_IS_NULL,
    NODE_IS_NOT_NULL,
} query_node_kind_t;
typedef struct query_node {
    query_node_kind_t kind;
    struct query_node *left, *right, *allocated_next;
    wchar_t *text;
    long double number;
    bool boolean;
} query_node_t;
typedef enum query_value_kind { VALUE_NULL, VALUE_STRING, VALUE_NUMBER, VALUE_BOOLEAN } query_value_kind_t;
typedef struct query_value {
    query_value_kind_t kind;
    VARIANT owned; /* 属性Get的实际VARIANT；字符串借用此VARIANT或只读树 */
    const wchar_t *string;
    long double number;
    bool boolean;
} query_value_t;
struct wbem_query {
    volatile LONG refs;
    const wbem_class_t *klass; /* caller 选择或 lexer 匹配的静态类定义，发布后只读 */
    query_node_t *condition, *allocated;
    VARIANT processor_id; /* CPU计划在原caller捕获一次；所有投影视图只读共享，最后release清理 */
    CIMTYPE processor_id_type;
    wchar_t **projection;
    size_t projection_count;
};
typedef struct query_parser {
    const wchar_t *cursor, *begin;
    wbem_query_t *query;
    bool failed;
    size_t length;
    query_token_t token;
} query_parser_t;

/* 不区分大小写比较 WQL 名称，供属性与关键字匹配使用。 */
static bool equal(const wchar_t *a, const wchar_t *b) { return CompareStringOrdinal(a, -1, b, -1, TRUE) == CSTR_EQUAL; }
/* 复制给定长度的查询片段到私有堆并补 NUL；所有者负责 common_free。 */
static wchar_t *copy_text(const wchar_t *text, size_t length)
{
    wchar_t *copy = common_alloc((length + 1) * sizeof(*copy));
    memcpy(copy, text, length * sizeof(*copy));
    copy[length] = 0;
    return copy;
}
/* 从当前名称 token 提取去掉限定前缀的属性名；返回计划持有的私有堆字符串。 */
static wchar_t *identifier(const query_parser_t *p)
{
    const wchar_t *name = p->begin;
    size_t length = p->length;
    for (size_t i = 0; i < p->length; i++)
        if (p->begin[i] == L'.')
            name = p->begin + i + 1, length = p->length - i - 1;
    return copy_text(name, length);
}
/* 判断当前 token 是否为指定 WQL 关键字，不推动词法游标。 */
static bool word(const query_parser_t *p, const wchar_t *text)
{
    size_t length = wcslen(text);
    return p->token == TOKEN_NAME && p->length == length &&
           CompareStringOrdinal(p->begin, (int)length, text, (int)length, TRUE) == CSTR_EQUAL;
}
/* 画像表达式超出当前执行语义时，经 common 结束本次不可恢复调用。 */
static __declspec(noreturn) void unsupported(void)
{
    common_failure_fatal(&(common_failure_t){.operation = "WQL image SELECT",
                                             .reason = "query exceeds the image SELECT expression contract",
                                             .status = (uint32_t)WBEM_E_NOT_SUPPORTED});
}
/* 识别 WQL 名称 token 所含字符，供 lexer 定位边界。 */
static bool name_char(wchar_t c)
{
    return c == L'_' || c == L'.' || (c >= L'a' && c <= L'z') || (c >= L'A' && c <= L'Z') || (c >= L'0' && c <= L'9');
}
/* 将数字文本转换为内部数值，并可输出解析结束位置，供常量及比较求值使用。 */
static long double number(const wchar_t *text, const wchar_t **end)
{
    const wchar_t *p = text;
    bool negative = *p == L'-';
    if (*p == L'+' || *p == L'-')
        p++;
    long double value = 0;
    if (p[0] == L'0' && (p[1] == L'x' || p[1] == L'X')) {
        p += 2;
        for (;;) {
            unsigned digit = *p >= L'0' && *p <= L'9'   ? (unsigned)(*p - L'0')
                             : *p >= L'a' && *p <= L'f' ? (unsigned)(*p - L'a' + 10)
                             : *p >= L'A' && *p <= L'F' ? (unsigned)(*p - L'A' + 10)
                                                        : 16;
            if (digit == 16)
                break;
            value = value * 16 + digit;
            p++;
        }
    } else {
        while (*p >= L'0' && *p <= L'9')
            value = value * 10 + (*p++ - L'0');
        if (*p == L'.') {
            p++;
            long double scale = 1;
            while (*p >= L'0' && *p <= L'9')
                scale /= 10, value += (*p++ - L'0') * scale;
        }
        if (*p == L'e' || *p == L'E') {
            p++;
            bool divide = *p == L'-';
            if (*p == L'+' || *p == L'-')
                p++;
            unsigned exponent = 0;
            while (*p >= L'0' && *p <= L'9')
                exponent = exponent * 10 + (unsigned)(*p++ - L'0');
            long double scale = divide ? 0.1L : 10;
            while (exponent != 0) {
                if (exponent & 1)
                    value *= scale;
                scale *= scale;
                exponent >>= 1;
            }
        }
    }
    if (end != NULL)
        *end = p;
    return negative ? -value : value;
}
/* 标记本次完整解析失败并结束 token 流，供调用方决定原请求或接受后失败路径。 */
static void parse_failed(query_parser_t *p)
{
    p->failed = true;
    p->token = TOKEN_END;
}
/* 识别数字 token 的十进制字符。 */
static bool digit(wchar_t c) { return c >= L'0' && c <= L'9'; }
/* 识别十六进制数字字符，供数字 token 定位使用。 */
static bool hexadecimal(wchar_t c) { return digit(c) || (c >= L'a' && c <= L'f') || (c >= L'A' && c <= L'F'); }
/* 定位完整数字 token 的结束位置，识别符号、进制、小数及指数部分。 */
static const wchar_t *number_end(const wchar_t *s)
{
    const wchar_t *p = s;
    if (*p == L'+' || *p == L'-')
        p++;
    if (p[0] == L'0' && (p[1] == L'x' || p[1] == L'X')) {
        p += 2;
        const wchar_t *first = p;
        while (hexadecimal(*p))
            p++;
        return p == first ? NULL : p;
    }
    const wchar_t *first = p;
    while (digit(*p))
        p++;
    bool digits = p != first;
    if (*p == L'.') {
        p++;
        first = p;
        while (digit(*p))
            p++;
        digits |= p != first;
    }
    if (!digits)
        return NULL;
    if (*p == L'e' || *p == L'E') {
        p++;
        if (*p == L'+' || *p == L'-')
            p++;
        first = p;
        while (digit(*p))
            p++;
        if (p == first)
            return NULL;
    }
    return p;
}
/* 从查询原文读取下一个 token，更新解析器位置、类型和片段长度。 */
static void next(query_parser_t *p)
{
    if (p->failed)
        return;
    const wchar_t *s = p->cursor;
    while (*s == L' ' || *s == L'\t' || *s == L'\r' || *s == L'\n')
        s++;
    p->begin = s;
    p->length = 1;
    switch (*s) {
    case 0:
        p->token = TOKEN_END;
        p->length = 0;
        break;
    case L'*':
        p->token = TOKEN_STAR;
        s++;
        break;
    case L',':
        p->token = TOKEN_COMMA;
        s++;
        break;
    case L'(':
        p->token = TOKEN_LEFT;
        s++;
        break;
    case L')':
        p->token = TOKEN_RIGHT;
        s++;
        break;
    case L'=':
        p->token = TOKEN_EQ;
        s++;
        break;
    case L'!':
        s++;
        if (*s != L'=') {
            parse_failed(p);
            return;
        }
        s++, p->token = TOKEN_NE;
        break;
    case L'<':
        s++;
        if (*s == L'=')
            s++, p->token = TOKEN_LE;
        else if (*s == L'>')
            s++, p->token = TOKEN_NE;
        else
            p->token = TOKEN_LT;
        break;
    case L'>':
        s++;
        if (*s == L'=')
            s++, p->token = TOKEN_GE;
        else
            p->token = TOKEN_GT;
        break;
    case L'\'':
    case L'"': {
        wchar_t quote = *s++;
        p->token = TOKEN_STRING;
        p->begin = s;
        while (*s != 0 && *s != quote) {
            if (*s == L'\\') {
                s++;
                if (*s == 0) {
                    parse_failed(p);
                    return;
                }
            }
            s++;
        }
        if (*s == 0) {
            parse_failed(p);
            return;
        }
        p->length = (size_t)(s - p->begin);
        s++;
        break;
    }
    default:
        if (digit(*s) || *s == L'+' || *s == L'-' || *s == L'.') {
            const wchar_t *end = number_end(s);
            if (end == NULL) {
                parse_failed(p);
                return;
            }
            p->token = TOKEN_NUMBER;
            s = end;
        } else if (name_char(*s)) {
            p->token = TOKEN_NAME;
            bool segment_start = true;
            while (name_char(*s)) {
                if (*s == L'.') {
                    if (segment_start) {
                        parse_failed(p);
                        return;
                    }
                    segment_start = true;
                } else {
                    if (segment_start && digit(*s)) {
                        parse_failed(p);
                        return;
                    }
                    segment_start = false;
                }
                s++;
            }
            if (segment_start) {
                parse_failed(p);
                return;
            }
        } else {
            parse_failed(p);
            return;
        }
        p->length = (size_t)(s - p->begin);
        break;
    }
    p->cursor = s;
}
/* 分配一个条件树节点并挂到计划的释放链；节点生命周期随查询计划。 */
static query_node_t *node(query_parser_t *p, query_node_kind_t kind, query_node_t *left, query_node_t *right)
{
    query_node_t *n = common_alloc(sizeof(*n));
    *n = (query_node_t){.kind = kind, .left = left, .right = right, .allocated_next = p->query->allocated};
    p->query->allocated = n;
    return n;
}
/* 从当前 token 创建字符串、数值、布尔或 NULL 常量节点。 */
static wchar_t *literal(const query_parser_t *p)
{
    wchar_t *text = common_alloc((p->length + 1) * sizeof(*text));
    size_t out = 0;
    for (size_t i = 0; i < p->length; i++) {
        if (p->begin[i] == L'\\')
            i++;
        text[out++] = p->begin[i];
    }
    text[out] = 0;
    return text;
}
static query_node_t *disjunction(query_parser_t *p);
/* 解析属性或常量操作数，直接供固定实例条件求值。 */
static query_node_t *operand(query_parser_t *p)
{
    query_node_t *n = NULL;
    if (p->token == TOKEN_STRING) {
        n = node(p, NODE_STRING, NULL, NULL);
        n->text = literal(p);
    } else if (p->token == TOKEN_NUMBER) {
        n = node(p, NODE_NUMBER, NULL, NULL);
        n->number = number(p->begin, NULL);
    } else if (word(p, L"TRUE") || word(p, L"FALSE")) {
        n = node(p, NODE_BOOLEAN, NULL, NULL);
        n->boolean = word(p, L"TRUE");
    } else if (word(p, L"NULL")) {
        n = node(p, NODE_NULL, NULL, NULL);
    } else if (p->token == TOKEN_NAME) {
        n = node(p, NODE_PROPERTY, NULL, NULL);
        n->text = identifier(p);
    } else {
        parse_failed(p);
        return NULL;
    }
    next(p);
    return n;
}
/* 解析括号、NOT、比较、LIKE 及 NULL 判定，生成单个谓词子树。 */
static query_node_t *predicate(query_parser_t *p)
{
    if (word(p, L"NOT")) {
        next(p);
        query_node_t *child = predicate(p);
        return p->failed ? NULL : node(p, NODE_NOT, child, NULL);
    }
    if (p->token == TOKEN_LEFT) {
        next(p);
        query_node_t *n = disjunction(p);
        if (p->failed)
            return NULL;
        if (p->token != TOKEN_RIGHT) {
            parse_failed(p);
            return NULL;
        }
        next(p);
        return n;
    }
    query_node_t *left = operand(p);
    if (p->failed)
        return NULL;
    query_node_kind_t kind = NODE_EQ;
    if (word(p, L"IS")) {
        next(p);
        bool negate = word(p, L"NOT");
        if (negate)
            next(p);
        if (!word(p, L"NULL")) {
            parse_failed(p);
            return NULL;
        }
        next(p);
        return node(p, negate ? NODE_IS_NOT_NULL : NODE_IS_NULL, left, NULL);
    }
    if (word(p, L"LIKE")) {
        kind = NODE_LIKE;
    } else {
        switch (p->token) {
        case TOKEN_EQ:
            kind = NODE_EQ;
            break;
        case TOKEN_NE:
            kind = NODE_NE;
            break;
        case TOKEN_LT:
            kind = NODE_LT;
            break;
        case TOKEN_LE:
            kind = NODE_LE;
            break;
        case TOKEN_GT:
            kind = NODE_GT;
            break;
        case TOKEN_GE:
            kind = NODE_GE;
            break;
        case TOKEN_END:
        case TOKEN_NAME:
        case TOKEN_STRING:
        case TOKEN_NUMBER:
        case TOKEN_STAR:
        case TOKEN_COMMA:
        case TOKEN_LEFT:
        case TOKEN_RIGHT:
            parse_failed(p);
            return NULL;
        }
    }
    next(p);
    query_node_t *right = operand(p);
    return p->failed ? NULL : node(p, kind, left, right);
}
/* 按优先级组合 AND 谓词，生成合取子树。 */
static query_node_t *conjunction(query_parser_t *p)
{
    query_node_t *n = predicate(p);
    while (!p->failed && word(p, L"AND")) {
        next(p);
        query_node_t *right = predicate(p);
        if (p->failed)
            return NULL;
        n = node(p, NODE_AND, n, right);
    }
    return n;
}
/* 按优先级组合 OR 子树，生成完整条件表达式。 */
static query_node_t *disjunction(query_parser_t *p)
{
    query_node_t *n = conjunction(p);
    while (!p->failed && word(p, L"OR")) {
        next(p);
        query_node_t *right = conjunction(p);
        if (p->failed)
            return NULL;
        n = node(p, NODE_OR, n, right);
    }
    return n;
}
/* 入口仅取得语法token中的FROM类头；字符串token不会成为类名来源。
 * 表外类直接交原服务；画像类随后在发起线程完成解析。 */
static const wbem_class_t *parse_head(const wchar_t *text, const wchar_t **after_class)
{
    query_parser_t p = {.cursor = text};
    next(&p);
    if (!word(&p, L"SELECT"))
        return NULL;
    next(&p);
    while (!p.failed && p.token != TOKEN_END) {
        if (word(&p, L"FROM")) {
            next(&p);
            if (!p.failed && p.token == TOKEN_NAME) {
                wchar_t *name = identifier(&p);
                const wbem_class_t *klass = wbem_class_find(name, wcslen(name));
                common_free(name);
                *after_class = p.cursor;
                return klass;
            }
            return NULL;
        }
        next(&p);
    }
    return NULL;
}

/* 发布前完整解析查询投影及 WHERE；完成后的条件树和投影只读共享。 */
static bool parse(wbem_query_t *q, const wchar_t *text, size_t length, const wchar_t *after_class)
{
    query_parser_t p = {.cursor = text, .query = q};
    next(&p);
    if (!word(&p, L"SELECT"))
        return false;
    next(&p);
    if (p.token == TOKEN_STAR) {
        next(&p);
    } else {
        for (;;) {
            if (p.failed || p.token != TOKEN_NAME)
                return false;
            wchar_t **names = common_alloc((q->projection_count + 1) * sizeof(*names));
            memcpy(names, q->projection, q->projection_count * sizeof(*names));
            common_free(q->projection);
            q->projection = names;
            q->projection[q->projection_count++] = identifier(&p);
            next(&p);
            if (p.token != TOKEN_COMMA)
                break;
            next(&p);
        }
    }
    if (!word(&p, L"FROM"))
        return false;
    p.cursor = after_class;
    next(&p);
    if (word(&p, L"WHERE")) {
        next(&p);
        q->condition = disjunction(&p);
    }
    return !p.failed && p.token == TOKEN_END && p.cursor == text + length;
}
/* 创建引用归 caller；类定义静态借用，构建期文本不进入计划。 */
static wbem_query_t *query_create(const wbem_class_t *klass)
{
    wbem_query_t *q = common_alloc(sizeof(*q));
    q->refs = 1;
    q->klass = klass;
    return q;
}
/* 两条构建路径在发布前从原 caller 当前层捕获一次。 */
static void capture_processor_id(wbem_query_t *q)
{
    if (equal(q->klass->name, L"Win32_Processor"))
        wbem_profile_value(q->klass, 0, L"ProcessorId", &q->processor_id, &q->processor_id_type);
}
/* 先沿原类头规则分派；仅画像类完整解析。原文副本只活到本次构造返回。 */
wbem_query_t *wbem_query_create_wql(BSTR text)
{
    common_errors_t saved = common_errors_save();
    size_t length = SysStringLen(text);
    wchar_t *source = copy_text(text, length);
    const wchar_t *after_class = NULL;
    const wbem_class_t *klass = parse_head(source, &after_class);
    wbem_query_t *q = NULL;
    if (klass != NULL) {
        q = query_create(klass);
        if (!parse(q, source, length, after_class))
            unsupported();
        capture_processor_id(q);
    }
    common_free(source);
    common_errors_restore(saved);
    return q;
}
/* caller 已选择静态画像类；全属性、无条件计划不经过 WQL 文本。 */
wbem_query_t *wbem_query_create_class(const wbem_class_t *klass)
{
    common_errors_t saved = common_errors_save();
    wbem_query_t *q = query_create(klass);
    capture_processor_id(q);
    common_errors_restore(saved);
    return q;
}
/* 增加查询计划内部引用，供序列与结果视图共享只读解析结果。 */
void wbem_query_add_ref(wbem_query_t *q) { InterlockedIncrement(&q->refs); }
/* 最后一次引用释放投影、树与捕获的 ProcessorId。 */
void wbem_query_release(wbem_query_t *q)
{
    if (InterlockedDecrement(&q->refs) == 0) {
        common_errors_t saved = common_errors_save();
        query_node_t *n = q->allocated;
        while (n != NULL) {
            query_node_t *next = n->allocated_next;
            common_free(n->text);
            common_free(n);
            n = next;
        }
        VariantClear(&q->processor_id);
        for (size_t i = 0; i < q->projection_count; i++)
            common_free(q->projection[i]);
        common_free(q->projection);
        common_free(q);
        common_errors_restore(saved);
    }
}
/* 消费 LIKE 的一个字符集合或范围，并返回目标字符是否匹配。 */
static bool like_set(const wchar_t **pattern, wchar_t value)
{
    const wchar_t *p = *pattern;
    bool negate = *p == L'^', found = false;
    if (negate)
        p++;
    if (*p == L']' && p[1] == L']') {
        found = value == L']';
        p++;
    }
    while (*p != L']') {
        if (*p == 0)
            return false;
        wchar_t first = *p++, last = first;
        if (*p == L'-' && p[1] != L']')
            p++, last = *p++;
        found |= CompareStringOrdinal(&value, 1, &first, 1, TRUE) >= CSTR_EQUAL &&
                 CompareStringOrdinal(&value, 1, &last, 1, TRUE) <= CSTR_EQUAL;
    }
    *pattern = p + 1;
    return found != negate;
}
/* 求值 WQL LIKE 通配符及字符集合，供固定实例过滤和画像原子计算共用。 */
static bool like(const wchar_t *value, const wchar_t *pattern)
{
    while (*pattern != 0) {
        if (*pattern == L'%') {
            do {
                pattern++;
            } while (*pattern == L'%');
            if (*pattern == 0)
                return true;
            for (;;) {
                if (like(value, pattern))
                    return true;
                if (*value == 0)
                    return false;
                value++;
            }
        }
        if (*value == 0)
            return false;
        if (*pattern == L'[') {
            pattern++;
            if (!like_set(&pattern, *value++))
                return false;
        } else {
            if (*pattern != L'_' && CompareStringOrdinal(value, 1, pattern, 1, TRUE) != CSTR_EQUAL)
                return false;
            value++, pattern++;
        }
    }
    return *value == 0;
}
static query_value_t evaluate(const query_node_t *n, wbem_query_t *q, ULONG instance_index);
/* 将真、假或未知构造为内部三值逻辑值。 */
static query_value_t boolean_value(int value)
{
    return (query_value_t){.kind = value < 0 ? VALUE_NULL : VALUE_BOOLEAN, .boolean = value > 0};
}
/* 从内部值取得真、假或 NULL 对应的未知逻辑结果。 */
static int truth(query_value_t value) { return value.kind == VALUE_NULL ? -1 : value.boolean ? 1 : 0; }
/* 按 CIMTYPE 把已持有的 VARIANT 转为内部比较值；字符串借用原 VARIANT。 */
static void value_from_variant(query_value_t *v, CIMTYPE type)
{
    switch (V_VT(&v->owned)) {
    case VT_NULL:
    case VT_EMPTY:
        break;
    case VT_BOOL:
        v->kind = VALUE_BOOLEAN;
        v->boolean = V_BOOL(&v->owned) != VARIANT_FALSE;
        break;
    case VT_BSTR:
        if (type == CIM_UINT64 || type == CIM_SINT64) {
            v->kind = VALUE_NUMBER;
            v->number = number(V_BSTR(&v->owned), NULL);
        } else {
            v->kind = VALUE_STRING;
            v->string = V_BSTR(&v->owned);
        }
        break;
    case VT_I4:
        v->kind = VALUE_NUMBER;
        v->number = type == CIM_UINT32 ? (long double)(ULONG)V_I4(&v->owned) : (long double)V_I4(&v->owned);
        break;
    case VT_UI4:
        v->kind = VALUE_NUMBER;
        v->number = V_UI4(&v->owned);
        break;
    case VT_I2:
        v->kind = VALUE_NUMBER;
        v->number = V_I2(&v->owned);
        break;
    case VT_UI2:
        v->kind = VALUE_NUMBER;
        v->number = V_UI2(&v->owned);
        break;
    case VT_UI1:
        v->kind = VALUE_NUMBER;
        v->number = V_UI1(&v->owned);
        break;
    case VT_R4:
        v->kind = VALUE_NUMBER;
        v->number = V_R4(&v->owned);
        break;
    case VT_R8:
        v->kind = VALUE_NUMBER;
        v->number = V_R8(&v->owned);
        break;
    default:
        unsupported();
    }
}
/* 按固定实例索引读取画像属性并转换为求值类型，不创建 COM 结果对象。 */
static query_value_t property_value(const query_node_t *n, wbem_query_t *q, ULONG instance_index)
{
    query_value_t v = {0};
    CIMTYPE type = 0;
    if (wbem_query_value(q, instance_index, n->text, &v.owned, &type))
        value_from_variant(&v, type);
    return v;
}
/* 比较固定属性或常量的两个求值结果。 */
static int compare(query_value_t a, query_value_t b)
{
    if (a.kind == VALUE_NUMBER && b.kind == VALUE_STRING)
        b.kind = VALUE_NUMBER, b.number = number(b.string, NULL);
    if (b.kind == VALUE_NUMBER && a.kind == VALUE_STRING)
        a.kind = VALUE_NUMBER, a.number = number(a.string, NULL);
    if (a.kind == VALUE_STRING && b.kind == VALUE_STRING) {
        int order = CompareStringOrdinal(a.string, -1, b.string, -1, TRUE);
        return order == CSTR_EQUAL ? 0 : order == CSTR_LESS_THAN ? -1 : 1;
    }
    if (a.kind == VALUE_BOOLEAN && b.kind == VALUE_STRING)
        b.kind = VALUE_BOOLEAN, b.boolean = equal(b.string, L"TRUE");
    if (b.kind == VALUE_BOOLEAN && a.kind == VALUE_STRING)
        a.kind = VALUE_BOOLEAN, a.boolean = equal(a.string, L"TRUE");
    if (a.kind == VALUE_BOOLEAN && b.kind == VALUE_BOOLEAN)
        return (int)a.boolean - (int)b.boolean;
    if (a.kind != VALUE_NUMBER || b.kind != VALUE_NUMBER)
        unsupported();
    return a.number < b.number ? -1 : a.number > b.number ? 1 : 0;
}
/* 递归求值固定实例的 WHERE 条件，按 NULL 三值逻辑组合比较结果。 */
static query_value_t evaluate(const query_node_t *n, wbem_query_t *q, ULONG instance_index)
{
    switch (n->kind) {
    case NODE_PROPERTY:
        return property_value(n, q, instance_index);
    case NODE_STRING:
        return (query_value_t){.kind = VALUE_STRING, .string = n->text};
    case NODE_NUMBER:
        return (query_value_t){.kind = VALUE_NUMBER, .number = n->number};
    case NODE_BOOLEAN:
        return boolean_value(n->boolean);
    case NODE_NULL:
        return boolean_value(-1);
    case NODE_AND:
    case NODE_OR:
    case NODE_NOT:
    case NODE_EQ:
    case NODE_NE:
    case NODE_LT:
    case NODE_LE:
    case NODE_GT:
    case NODE_GE:
    case NODE_LIKE:
    case NODE_IS_NULL:
    case NODE_IS_NOT_NULL:
        break;
    }
    query_value_t a = evaluate(n->left, q, instance_index), b = {0};
    if (n->right != NULL)
        b = evaluate(n->right, q, instance_index);
    int result = -1;
    switch (n->kind) {
    case NODE_AND:
        result = truth(a) == 0 || truth(b) == 0 ? 0 : truth(a) < 0 || truth(b) < 0 ? -1 : 1;
        break;
    case NODE_OR:
        result = truth(a) > 0 || truth(b) > 0 ? 1 : truth(a) < 0 || truth(b) < 0 ? -1 : 0;
        break;
    case NODE_NOT:
        result = truth(a) < 0 ? -1 : !truth(a);
        break;
    case NODE_IS_NULL:
        result = a.kind == VALUE_NULL;
        break;
    case NODE_IS_NOT_NULL:
        result = a.kind != VALUE_NULL;
        break;
    case NODE_EQ:
    case NODE_NE:
    case NODE_LT:
    case NODE_LE:
    case NODE_GT:
    case NODE_GE:
    case NODE_LIKE:
        if (a.kind != VALUE_NULL && b.kind != VALUE_NULL) {
            if (n->kind == NODE_LIKE) {
                if (a.kind != VALUE_STRING || b.kind != VALUE_STRING)
                    unsupported();
                result = like(a.string, b.string);
            } else {
                int order = compare(a, b);
                result = n->kind == NODE_EQ   ? order == 0
                         : n->kind == NODE_NE ? order != 0
                         : n->kind == NODE_LT ? order < 0
                         : n->kind == NODE_LE ? order <= 0
                         : n->kind == NODE_GT ? order > 0
                                              : order >= 0;
            }
        }
        break;
    case NODE_PROPERTY:
    case NODE_STRING:
    case NODE_NUMBER:
    case NODE_BOOLEAN:
    case NODE_NULL:
        break;
    }
    VariantClear(&a.owned);
    VariantClear(&b.owned);
    return boolean_value(result);
}
/* 借用只读类定义，不带服务或 CPU 指针。 */
/* 返回类头已识别的静态画像类定义，不触发 WHERE 完整解析。 */
const wbem_class_t *wbem_query_class(wbem_query_t *q) { return q->klass; }
/* 从共享画像生成属性值；ProcessorId 复制原调用线程捕获值，返回 VARIANT 由调用方清理。 */
bool wbem_query_value(wbem_query_t *q, ULONG instance_index, LPCWSTR property, VARIANT *value, CIMTYPE *type)
{
    common_errors_t saved = common_errors_save();
    bool found = false;
    if (equal(q->klass->name, L"Win32_Processor") && equal(property, L"ProcessorId")) {
        VariantInit(value);
        HRESULT status = VariantCopy(value, &q->processor_id);
        if (FAILED(status))
            common_failure_fatal(&(common_failure_t){
                .operation = "VariantCopy", .status = (uint32_t)status, .reason = "WQL plan ProcessorId"});
        *type = q->processor_id_type;
        found = true;
    } else {
        found = wbem_profile_value(q->klass, instance_index, property, value, type);
    }
    common_errors_restore(saved);
    return found;
}
/* 对原始固定实例索引求值 WHERE；消费已完成计划，不分配 COM 对象。 */
bool wbem_query_matches(wbem_query_t *q, ULONG instance_index)
{
    common_errors_t saved = common_errors_save();
    bool result = q->condition == NULL || truth(evaluate(q->condition, q, instance_index)) > 0;
    common_errors_restore(saved);
    return result;
}
/* 只读判断属性是否在投影内；系统属性可见，允许在结果对象叶锁内调用。 */
bool wbem_query_selected(wbem_query_t *q, LPCWSTR property)
{
    common_errors_t saved = common_errors_save();
    bool selected = q->projection_count == 0 || (property[0] == L'_' && property[1] == L'_');
    for (size_t i = 0; i < q->projection_count && !selected; i++)
        selected = equal(property, q->projection[i]);
    common_errors_restore(saved);
    return selected;
}
