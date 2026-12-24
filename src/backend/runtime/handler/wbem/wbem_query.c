/* 固定画像 SELECT 的解析、投影和实例条件求值；发布前由发起线程解析一次。 */
#define COBJMACROS
#include "wbem_int.h"
#include <wbemcli.h>
#include <wchar.h>
#include <stdio.h>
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
    struct query_node *left, *right;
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
typedef struct query_parser {
    const wchar_t *cursor, *begin;
    wbem_query_t *query;
    bool failed;
    uint64_t length;
    query_token_t token;
} query_parser_t;

/* 从当前名称 token 提取去掉限定前缀的属性名；返回计划持有的私有堆字符串。 */
static wchar_t *identifier(const query_parser_t *p)
{
    const wchar_t *name = p->begin;
    uint64_t length = p->length;
    for (uint64_t i = 0; i < p->length; i++)
        if (p->begin[i] == L'.')
            name = p->begin + i + 1, length = p->length - i - 1;
    wchar_t *copy = common_alloc((length + 1) * sizeof(*copy));
    memcpy(copy, name, length * sizeof(*copy));
    copy[length] = 0;
    return copy;
}
/* 判断当前 token 是否为指定 WQL 关键字，不推动词法游标。 */
static bool word(const query_parser_t *p, const wchar_t *text)
{
    uint64_t length = wcslen(text);
    return p->token == TOKEN_NAME && p->length == length &&
           _wcsnicmp(p->begin, text, length) == 0;
}
/* WQL identifier syntax. */
static bool name_char(wchar_t c)
{
    return c == L'_' || c == L'.' || (c >= L'a' && c <= L'z') || (c >= L'A' && c <= L'Z') || (c >= L'0' && c <= L'9');
}
/* 定位完整数字 token 的结束位置，识别符号、进制、小数及指数部分。 */
static const wchar_t *number_end(const wchar_t *s)
{
    const wchar_t *p = s;
    if (*p == L'+' || *p == L'-')
        p++;
    if (p[0] == L'0' && (p[1] == L'x' || p[1] == L'X')) {
        p += 2;
        const wchar_t *first = p;
        while (((*p >= L'0' && *p <= L'9') || (*p >= L'a' && *p <= L'f') || (*p >= L'A' && *p <= L'F')))
            p++;
        return p == first ? NULL : p;
    }
    const wchar_t *first = p;
    while ((*p >= L'0' && *p <= L'9'))
        p++;
    bool digits = p != first;
    if (*p == L'.') {
        p++;
        first = p;
        while ((*p >= L'0' && *p <= L'9'))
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
        while ((*p >= L'0' && *p <= L'9'))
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
            p->failed = true; p->token = TOKEN_END;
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
                    p->failed = true; p->token = TOKEN_END;
                    return;
                }
            }
            s++;
        }
        if (*s == 0) {
            p->failed = true; p->token = TOKEN_END;
            return;
        }
        p->length = (uint64_t)(s - p->begin);
        s++;
        break;
    }
    default:
        if ((*s >= L'0' && *s <= L'9') || *s == L'+' || *s == L'-' || *s == L'.') {
            const wchar_t *end = number_end(s);
            if (end == NULL) {
                p->failed = true; p->token = TOKEN_END;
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
                        p->failed = true; p->token = TOKEN_END;
                        return;
                    }
                    segment_start = true;
                } else {
                    if (segment_start && (*s >= L'0' && *s <= L'9')) {
                        p->failed = true; p->token = TOKEN_END;
                        return;
                    }
                    segment_start = false;
                }
                s++;
            }
            if (segment_start) {
                p->failed = true; p->token = TOKEN_END;
                return;
            }
        } else {
            p->failed = true; p->token = TOKEN_END;
            return;
        }
        p->length = (uint64_t)(s - p->begin);
        break;
    }
    p->cursor = s;
}
/* 分配条件树节点；父节点接手子树，计划持有最终根。 */
static query_node_t *node(query_parser_t *p, query_node_kind_t kind, query_node_t *left, query_node_t *right)
{
    query_node_t *n = common_alloc(sizeof(*n));
    *n = (query_node_t){.kind = kind, .left = left, .right = right};
    return n;
}
/* 从当前 token 创建字符串、数值、布尔或 NULL 常量节点。 */
static wchar_t *literal(const query_parser_t *p)
{
    wchar_t *text = common_alloc((p->length + 1) * sizeof(*text));
    uint64_t out = 0;
    for (uint64_t i = 0; i < p->length; i++) {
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
        n->number = wcstold(p->begin, NULL);
    } else if (word(p, L"TRUE") || word(p, L"FALSE")) {
        n = node(p, NODE_BOOLEAN, NULL, NULL);
        n->boolean = word(p, L"TRUE");
    } else if (word(p, L"NULL")) {
        n = node(p, NODE_NULL, NULL, NULL);
    } else if (p->token == TOKEN_NAME) {
        n = node(p, NODE_PROPERTY, NULL, NULL);
        n->text = identifier(p);
    } else {
        p->failed = true; p->token = TOKEN_END;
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
            p->failed = true; p->token = TOKEN_END;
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
            p->failed = true; p->token = TOKEN_END;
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
            p->failed = true; p->token = TOKEN_END;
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
static bool parse(wbem_query_t *q, const wchar_t *text, uint64_t length, const wchar_t *after_class)
{
    query_parser_t p = {.cursor = text, .query = q};
    next(&p);
    if (!word(&p, L"SELECT"))
        common_failure_fatal("operation=WQL parse offset=%llu token=%u", (unsigned long long)(p.begin - text), (unsigned)p.token);
    next(&p);
    if (p.token == TOKEN_STAR) {
        next(&p);
    } else {
        while (true) {
            if (p.failed || p.token != TOKEN_NAME)
                common_failure_fatal("operation=WQL parse offset=%llu token=%u", (unsigned long long)(p.begin - text), (unsigned)p.token);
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
        common_failure_fatal("operation=WQL parse offset=%llu token=%u", (unsigned long long)(p.begin - text), (unsigned)p.token);
    p.cursor = after_class;
    next(&p);
    if (word(&p, L"WHERE")) {
        next(&p);
        q->condition = disjunction(&p);
    }
    if (p.failed || p.token != TOKEN_END || p.cursor != text + length)
        common_failure_fatal("operation=WQL parse offset=%llu token=%u", (unsigned long long)(p.begin - text), (unsigned)p.token);
    return true;
}
/* 创建引用归 caller；类定义静态借用，构建期文本不进入计划。 */
static wbem_query_t *query_create(const wbem_class_t *klass)
{
    wbem_query_t *q = common_alloc(sizeof(*q));
    *q = (wbem_query_t){.refs = 1};
    q->klass = klass;
    return q;
}
/* 两条构建路径在发布前从原 caller 当前层捕获一次。 */
static void capture_processor_id(wbem_query_t *q)
{
    if ((_wcsicmp(q->klass->name, L"Win32_Processor") == 0)) {
        CIMTYPE type = 0;
        wbem_profile_value(q->klass, 0, L"ProcessorId", &q->processor_id, &type);
    }
}
/* 先沿原类头规则分派；仅画像类完整解析。原文仅在本次构造中借用。 */
wbem_query_t *wbem_query_create_wql(BSTR text)
{

    uint64_t length = SysStringLen(text);
    const wchar_t *source = text;
    const wchar_t *after_class = NULL;
    const wbem_class_t *klass = parse_head(source, &after_class);
    wbem_query_t *q = NULL;
    if (klass != NULL) {
        q = query_create(klass);
        if (!parse(q, source, length, after_class))
            common_failure_fatal("operation=WQL image SELECT status=0x%08x", (unsigned)WBEM_E_NOT_SUPPORTED);
        capture_processor_id(q);
    }

    return q;
}
/* caller 已选择静态画像类；全属性、无条件计划不经过 WQL 文本。 */
wbem_query_t *wbem_query_create_class(const wbem_class_t *klass)
{

    wbem_query_t *q = query_create(klass);
    capture_processor_id(q);

    return q;
}
/* 增加查询计划内部引用，供序列与结果视图共享只读解析结果。 */
void wbem_query_add_ref(wbem_query_t *q) { InterlockedIncrement(&q->refs); }
/* A node is owned by its parent; the plan owns the root. */
static void node_release(query_node_t *n)
{
    if (n == NULL) return;
    node_release(n->left);
    node_release(n->right);
    common_free(n->text);
    common_free(n);
}
/* 最后一次引用释放投影、树与捕获的 ProcessorId。 */
void wbem_query_release(wbem_query_t *q)
{
    if (InterlockedDecrement(&q->refs) == 0) {

        node_release(q->condition);
        VariantClear(&q->processor_id);
        for (uint64_t i = 0; i < q->projection_count; i++)
            common_free(q->projection[i]);
        common_free(q->projection);
        common_free(q);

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
            while (true) {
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
/* 固定画像只生成 VT_BOOL、VT_BSTR 和 VT_I4；字符串借用原 VARIANT，数值解释取静态 CIMTYPE。 */
static void value_from_variant(query_value_t *v, CIMTYPE type)
{
    if (V_VT(&v->owned) == VT_BOOL) {
        v->kind = VALUE_BOOLEAN;
        v->boolean = V_BOOL(&v->owned) != VARIANT_FALSE;
    } else if (V_VT(&v->owned) == VT_BSTR) {
        if (type == CIM_UINT64) {
            v->kind = VALUE_NUMBER;
            v->number = wcstold(V_BSTR(&v->owned), NULL);
        } else {
            v->kind = VALUE_STRING;
            v->string = V_BSTR(&v->owned);
        }
    } else {
        v->kind = VALUE_NUMBER;
        v->number = type == CIM_UINT32 ? (long double)(ULONG)V_I4(&v->owned) : (long double)V_I4(&v->owned);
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
        b.kind = VALUE_NUMBER, b.number = wcstold(b.string, NULL);
    if (b.kind == VALUE_NUMBER && a.kind == VALUE_STRING)
        a.kind = VALUE_NUMBER, a.number = wcstold(a.string, NULL);
    if (a.kind == VALUE_STRING && b.kind == VALUE_STRING) {
        int order = CompareStringOrdinal(a.string, -1, b.string, -1, TRUE);
        return order == CSTR_EQUAL ? 0 : order == CSTR_LESS_THAN ? -1 : 1;
    }
    if (a.kind == VALUE_BOOLEAN && b.kind == VALUE_STRING)
        b.kind = VALUE_BOOLEAN, b.boolean = (_wcsicmp(b.string, L"TRUE") == 0);
    if (b.kind == VALUE_BOOLEAN && a.kind == VALUE_STRING)
        a.kind = VALUE_BOOLEAN, a.boolean = (_wcsicmp(a.string, L"TRUE") == 0);
    if (a.kind == VALUE_BOOLEAN && b.kind == VALUE_BOOLEAN)
        return (int)a.boolean - (int)b.boolean;
    if (a.kind != VALUE_NUMBER || b.kind != VALUE_NUMBER)
        common_failure_fatal("operation=WQL compare left=%u right=%u", (unsigned)a.kind, (unsigned)b.kind);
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
                    common_failure_fatal("operation=WQL LIKE left=%u right=%u", (unsigned)a.kind, (unsigned)b.kind);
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
/* 从共享画像生成属性值；ProcessorId 复制原调用线程捕获值，返回 VARIANT 由调用方清理。 */
bool wbem_query_value(wbem_query_t *q, ULONG instance_index, LPCWSTR property, VARIANT *value, CIMTYPE *type)
{

    bool found = false;
    if ((_wcsicmp(q->klass->name, L"Win32_Processor") == 0) && (_wcsicmp(property, L"ProcessorId") == 0)) {
        VariantInit(value);
        HRESULT status = VariantCopy(value, &q->processor_id);
        if (FAILED(status))
            common_failure_fatal("operation=VariantCopy status=0x%08x", (unsigned)((uint32_t)status));
        *type = wbem_property_find(q->klass, property)->type;
        found = true;
    } else {
        found = wbem_profile_value(q->klass, instance_index, property, value, type);
    }

    return found;
}
/* 对原始固定实例索引求值 WHERE；消费已完成计划，不分配 COM 对象。 */
bool wbem_query_matches(wbem_query_t *q, ULONG instance_index)
{

    bool result = q->condition == NULL || truth(evaluate(q->condition, q, instance_index)) > 0;

    return result;
}
/* 只读判断属性是否在投影内；系统属性可见，允许在结果对象叶锁内调用。 */
bool wbem_query_selected(wbem_query_t *q, LPCWSTR property)
{

    bool selected = q->projection_count == 0 || (property[0] == L'_' && property[1] == L'_');
    for (uint64_t i = 0; i < q->projection_count && !selected; i++)
        selected = (_wcsicmp(property, q->projection[i]) == 0);

    return selected;
}
