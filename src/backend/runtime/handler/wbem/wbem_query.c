/* 固定画像 SELECT 的解析、投影和实例条件求值；发布前由发起线程解析一次。 */
#define COBJMACROS
#include "wbem_int.h"
#include "backend/common/trace.h"
#include <wbemcli.h>
#include <wchar.h>
#include <stdio.h>
#include <wchar.h>
#include <stdlib.h>
#include "backend/common/common.h"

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

/**
 * @brief 提取当前名称 token 中最后一段属性名，去掉限定前缀。
 * @param p 停留在名称 token 上的构造期解析器。
 * @return 由计划接手的私有堆字符串。
 */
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
/**
 * @brief 判定当前 token 是否为指定 WQL 关键字，保持解析位置。
 * @param p 提供当前 token 的解析器。
 * @param text 以 NUL 终止的关键字。
 * @return 类型为名称且内容忽略大小写匹配时为 true。
 */
static bool word(const query_parser_t *p, const wchar_t *text)
{
    uint64_t length = wcslen(text);
    return p->token == TOKEN_NAME && p->length == length &&
           _wcsnicmp(p->begin, text, length) == 0;
}
/**
 * @brief 识别 WQL 名称或限定名中可出现的字符。
 * @param c 待判断的 UTF-16 代码单元。
 * @return 允许的 ASCII 字母、数字、下划线或分隔点返回 true。
 */
static bool name_char(wchar_t c)
{
    return c == L'_' || c == L'.' || (c >= L'a' && c <= L'z') || (c >= L'A' && c <= L'Z') || (c >= L'0' && c <= L'9');
}
/**
 * @brief 扫描数字 token 的符号、进制、小数和指数，定位其结束位置。
 * @param s 从数字 token 起始处到 NUL 终止的查询文本。
 * @return token 的尾后指针，数字语法不完整时为 NULL。
 */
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
/**
 * @brief 读取下一个 token 并更新游标、类型、起点和长度。
 * @param [in,out] p 查询构造期解析器，已进入失败状态时保持原位。
 */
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
/**
 * @brief 创建条件节点并接手左右子树，最终由计划持有根。
 * @param p 本次查询的解析器，本函数无须推进游标。
 * @param kind 新节点的操作或值类型。
 * @param left 移入的左子树，可空。
 * @param right 移入的右子树，可空。
 * @return 由父节点或计划接手的新节点。
 */
static query_node_t *node(query_parser_t *p, query_node_kind_t kind, query_node_t *left, query_node_t *right)
{
    query_node_t *n = common_alloc(sizeof(*n));
    *n = (query_node_t){.kind = kind, .left = left, .right = right};
    return n;
}
/**
 * @brief 复制当前字符串 token 并按 WQL 转义规则去除反斜杠前缀。
 * @param p 提供当前字符串正文起点和长度的解析器。
 * @return 由常量节点接手的私有堆字符串。
 */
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
/**
 * @brief 读取属性、字符串、数值、布尔值或 NULL 作为操作数。
 * @param [in,out] p 从当前 token 开始消费操作数的解析器。
 * @return 可接入条件树的节点，语法失败时返回 NULL。
 */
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
/**
 * @brief 解析一个谓词，包括括号、NOT、比较、LIKE 或 NULL 判定。
 * @param [in,out] p 从谓词首个 token 起步的解析器。
 * @return 可接入条件树的谓词子树，语法失败时返回 NULL。
 */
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
/**
 * @brief 解析 AND 层，将相邻谓词组合为合取子树。
 * @param [in,out] p 从首个谓词开始消费输入的解析器。
 * @return 解析得到的子树，语法失败时返回 NULL。
 */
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
/**
 * @brief 解析 OR 层，将 AND 子树组合为完整条件表达式。
 * @param [in,out] p 从首个子表达式开始消费输入的解析器。
 * @return 解析得到的子树，语法失败时返回 NULL。
 */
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
/**
 * @brief 从 SELECT 的真实名称 token 中定位 FROM 类名，选择固定画像类。
 * @param text 借用的 NUL 终止查询文本。
 * @param [out] after_class 读到类名时写入类名后续位置，借用原文本。
 * @return 借用的固定类定义，无法定位固定画像类时为 NULL。
 */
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

/**
 * @brief 发布前为已选的固定画像类建立投影和 WHERE 条件树。
 * @param [in,out] q 尚未发布且已选类的查询计划。
 * @param text 借用的 NUL 终止查询原文。
 * @param length BSTR 的 UTF-16 代码单元数。
 * @param after_class 借用同一原文中的 FROM 类名尾后位置。
 */
static void parse(wbem_query_t *q, const wchar_t *text, uint64_t length, const wchar_t *after_class)
{
    query_parser_t p = {.cursor = text, .query = q};
    next(&p);
    if (!word(&p, L"SELECT"))
        trace_failure_fatal("operation=WQL parse offset=%llu token=%u", (unsigned long long)(p.begin - text), (unsigned)p.token);
    next(&p);
    if (p.token == TOKEN_STAR) {
        next(&p);
    } else {
        while (true) {
            if (p.failed || p.token != TOKEN_NAME)
                trace_failure_fatal("operation=WQL parse offset=%llu token=%u", (unsigned long long)(p.begin - text), (unsigned)p.token);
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
        trace_failure_fatal("operation=WQL parse offset=%llu token=%u", (unsigned long long)(p.begin - text), (unsigned)p.token);
    p.cursor = after_class;
    next(&p);
    if (word(&p, L"WHERE")) {
        next(&p);
        q->condition = disjunction(&p);
    }
    if (p.failed || p.token != TOKEN_END || p.cursor != text + length)
        trace_failure_fatal("operation=WQL parse offset=%llu token=%u", (unsigned long long)(p.begin - text), (unsigned)p.token);
}
/**
 * @brief 分配尚未发布的空查询计划，借用静态类定义。
 * @param klass 已选定的固定画像类。
 * @return 调用方持有初始引用的计划。
 */
static wbem_query_t *query_create(const wbem_class_t *klass)
{
    wbem_query_t *q = common_alloc(sizeof(*q));
    *q = (wbem_query_t){.refs = 1};
    q->klass = klass;
    return q;
}
/**
 * @brief 发布前从发起线程的当前 Uc 捕获处理器类计划的 ProcessorId。
 * @param [in,out] q 尚未发布的查询计划，处理器类计划接手捕获值。
 */
static void capture_processor_id(wbem_query_t *q)
{
    if ((_wcsicmp(q->klass->name, L"Win32_Processor") == 0)) {
        const wbem_property_t *property = wbem_property_find(q->klass, L"ProcessorId");
        wbem_profile_property_value(q->klass, property, 0, &q->processor_id);
    }
}
/**
 * @brief 在发起线程按 WQL 构造固定类的投影和条件树，并为处理器类捕获 ProcessorId。
 * @param text 构造期间借用的原始 BSTR 查询。
 * @return 计划的初始引用；未识别出画像类时为 NULL。
 */
wbem_query_t *wbem_query_create_wql(BSTR text)
{

    uint64_t length = SysStringLen(text);
    const wchar_t *source = text;
    const wchar_t *after_class = NULL;
    const wbem_class_t *klass = parse_head(source, &after_class);
    wbem_query_t *q = NULL;
    if (klass != NULL) {
        q = query_create(klass);
        parse(q, source, length, after_class);
        capture_processor_id(q);
    }

    return q;
}
/**
 * @brief 创建没有投影或筛选条件的固定类计划，并为处理器类捕获 ProcessorId。
 * @param klass 构造及使用计划时借用的静态类定义。
 * @return 计划的初始引用。
 */
wbem_query_t *wbem_query_create_class(const wbem_class_t *klass)
{

    wbem_query_t *q = query_create(klass);
    capture_processor_id(q);

    return q;
}
/**
 * @brief 为新的本地消费者原子增加计划引用。
 * @param query 调用方已持有有效引用的已发布计划。
 */
void wbem_query_add_ref(wbem_query_t *query) { InterlockedIncrement(&query->refs); }
/**
 * @brief 后序释放条件树及节点持有的文本。
 * @param n 交由本次调用释放的子树根，可空。
 */
static void node_release(query_node_t *n)
{
    if (n == NULL) return;
    node_release(n->left);
    node_release(n->right);
    common_free(n->text);
    common_free(n);
}
/**
 * @brief 归还计划引用，最后释放条件树、投影及已捕获的 ProcessorId。
 * @param query 要归还有效引用的查询计划。
 */
void wbem_query_release(wbem_query_t *query)
{
    if (InterlockedDecrement(&query->refs) == 0) {

        node_release(query->condition);
        VariantClear(&query->processor_id);
        for (uint64_t i = 0; i < query->projection_count; i++)
            common_free(query->projection[i]);
        common_free(query->projection);
        common_free(query);

    }
}
/**
 * @brief 消费 LIKE 的一个字符集合或范围，并匹配给定字符。
 * @param [in,out] pattern 指向左方括号之后；找到右方括号时推进到集合之后。
 * @param value 要匹配的 UTF-16 代码单元。
 * @return 按集合内容及取反标记判定的匹配结果。
 */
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
/**
 * @brief 按 WQL LIKE 通配符、字符集合和忽略大小写的文字比较规则匹配完整字符串。
 * @param value 借用的 NUL 终止待匹配文本。
 * @param pattern 借用的 NUL 终止匹配模式。
 * @return 整个字符串匹配时为 true。
 */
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
/**
 * @brief 将三值逻辑结果构造为条件树求值使用的内部值。
 * @param value 负数表示未知，0 表示假，正数表示真。
 * @return 布尔值或表示未知的内部 NULL。
 */
static query_value_t boolean_value(int value)
{
    return (query_value_t){.kind = value < 0 ? VALUE_NULL : VALUE_BOOLEAN, .boolean = value > 0};
}
/**
 * @brief 读取内部逻辑结果的真、假或未知状态。
 * @param value 本次求值的内部布尔或 NULL 值。
 * @return 真为 1，假为 0，未知为 -1。
 */
static int truth(query_value_t value) { return value.kind == VALUE_NULL ? -1 : value.boolean ? 1 : 0; }
/**
 * @brief 按画像的三种 VARIANT 表示及 CIM 类型解释属性值。
 * @param [in,out] v 持有属性 VARIANT 的求值对象，字符串结果借用该 VARIANT。
 * @param type 属性定义的 CIM 类型，决定整数的符号或十进制字符串解释。
 */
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
/** @brief 按条件节点保留的名称取得候选实例完整定义中的属性或系统字段。 */
static bool query_value_by_name(wbem_query_t *query, ULONG instance_index, LPCWSTR name, VARIANT *value, CIMTYPE *type)
{
    const wbem_class_t *klass = query->klass;
    const wbem_property_t *property = wbem_property_find(klass, name);
    if (property != NULL) {
        wbem_query_property_value(query, instance_index, property, value);
        *type = property->type;
        return true;
    }

    int field = wbem_system_property_find(name);
    if (field < 0)
        return false;
    wbem_system_property_value(klass, instance_index, WBEM_OBJECT_INSTANCE, (ULONG)klass->property_count,
        (wbem_system_property_t)field, value, type);
    return true;
}

/**
 * @brief 从固定实例提取条件节点引用的属性并转换为求值值。
 * @param n 持有属性名的节点。
 * @param q 借用的已发布查询计划。
 * @param instance_index 候选实例的零基索引。
 * @return 未定义属性为内部 NULL，已取得的属性 VARIANT 由求值路径清理。
 */
static query_value_t property_value(const query_node_t *n, wbem_query_t *q, ULONG instance_index)
{
    query_value_t v = {0};
    CIMTYPE type = 0;
    if (query_value_by_name(q, instance_index, n->text, &v.owned, &type))
        value_from_variant(&v, type);
    return v;
}
/**
 * @brief 按两侧的求值类型比较固定属性或常量，字符串比较忽略大小写。
 * @param a 左操作数，借用其中的字符串和值。
 * @param b 右操作数，借用其中的字符串和值。
 * @return 负、零或正分别表示左侧小于、等于或大于右侧。
 */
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
        trace_failure_fatal("operation=WQL compare left=%u right=%u", (unsigned)a.kind, (unsigned)b.kind);
    return a.number < b.number ? -1 : a.number > b.number ? 1 : 0;
}
/**
 * @brief 递归求值条件树节点，按三值逻辑组合关系与比较。
 * @param n 借用的条件节点或子树根。
 * @param q 提供固定类和快照值的查询计划。
 * @param instance_index 本次求值的候选实例零基索引。
 * @return 内部求值结果；属性原子返回的 VARIANT 副本由直接调用方清理。
 */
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
                    trace_failure_fatal("operation=WQL LIKE left=%u right=%u", (unsigned)a.kind, (unsigned)b.kind);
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
/**
 * @brief 按已知普通属性生成值，或复制构造期捕获的处理器 ID。
 * @param query 已发布的查询计划。
 * @param instance_index 固定候选的零基索引。
 * @param property 查询类的普通属性定义。
 * @param [out] value 写入属性值，接收者负责 VariantClear。
 */
void wbem_query_property_value(const wbem_query_t *query, ULONG instance_index,
    const wbem_property_t *property, VARIANT *value)
{
    if (property->kind != WBEM_PROCESSOR_ID) {
        wbem_profile_property_value(query->klass, property, instance_index, value);
        return;
    }

    VariantInit(value);
    HRESULT status = VariantCopy(value, &query->processor_id);
    if (FAILED(status))
        trace_failure_fatal("operation=VariantCopy status=0x%08x", (unsigned)((uint32_t)status));
}
/**
 * @brief 判断完整固定候选是否满足计划中的 WHERE 条件。
 * @param query 已发布的查询计划。
 * @param instance_index 要筛选的固定候选零基索引。
 * @return 没有条件或条件结果为真时为 true。
 */
bool wbem_query_matches(wbem_query_t *query, ULONG instance_index)
{

    bool result = query->condition == NULL || truth(evaluate(query->condition, query, instance_index)) > 0;

    return result;
}
/**
 * @brief 检查字段是否受查询投影选中，系统属性始终可见。
 * @param query 提供只读投影的查询计划，可在结果对象的叶锁内读取。
 * @param property 以 NUL 终止的字段名称。
 * @return 按该计划可见时为 true。
 */
bool wbem_query_selected(wbem_query_t *query, LPCWSTR property)
{

    bool selected = query->projection_count == 0 || (property[0] == L'_' && property[1] == L'_');
    for (uint64_t i = 0; i < query->projection_count && !selected; i++)
        selected = (_wcsicmp(property, query->projection[i]) == 0);

    return selected;
}
