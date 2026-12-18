# wbem_query.c：handler 实现

本页对应 `src/backend/runtime/handler/wbem/wbem_query.c`，属于 runtime 内同一个 handler 模块；按源文件说明流程和完整声明，不另拆 API handler。公共声明归 `runtime.h`，内部共享声明归 `runtime_int.h`；具体消费者和资源期限见下列契约。

## 画像 SELECT 计划

本页的计划构造只消费已经由服务入口选定的普通画像实例请求。原 flags 明确包含 WBEM_FLAG_PROTOTYPE 时，入口直接调用对应原服务方法，原型对象和结果由系统交付，不进入这里的解析、ProcessorId 捕获、条件求值或本地枚举。

发起线程在一次调用内构造完整的查询计划。`wbem_query_create_wql` 用 SysStringLen 取得完整 BSTR 长度，在原 COM 调用帧内借用其内容完成解析；调用方 BSTR 保持至构造返回。条件节点和投影中需要跨调用保留的文本由计划独立持有，不复制整份查询原文。原文地址、长度及类头后的解析位置均为构建期局部状态。

parse_head 负责识别类头：它先使用同一 lexer 找到 FROM 类名，表外类立即返回 NULL，由服务入口使用原语言、原 BSTR 及其它原形参执行原调用；只有画像类才继续完整解析投影及条件。未知语言由服务入口直接交原方法，不进入构造函数。画像类的表达式语义无法执行时，经 common 终止，不转为表外请求继续转发。

`wbem_query_create_class` 直接消费静态类定义，建立无条件、全属性可见的计划。CreateInstanceEnum / CreateInstanceEnumAsync 先以 `wbem_class_find(filter, SysStringLen(filter))` 识别完整原类参数；只有完整匹配的表内类进入构造，尾随文本、内嵌 NUL 或其它表外名称仍按原 BSTR 交原方法，不改为 WQL 解析。GetObject / GetObjectAsync 按[固定路径规则](wbem.md#固定对象路径)取得 klass、对象种类及实例 index 后，直接用该 klass 构造，并交付本地对象或已完成的 CallResult。

两个构造函数都在原调用线程完成构造，仅处理器类的计划捕获 ProcessorId。完整计划才交给结果构造，引用及清理规则见下方声明。

```mermaid
flowchart TD
    request[查询/枚举服务请求入口] --> prototype{原 flags 明确包含 PROTOTYPE？}
    prototype -->|是| original[原接口与全部原形参调用]
    prototype -->|否：普通实例请求| route{请求种类}
    route -->|ExecQuery / Async| language{语言为 WQL}
    language -->|否| original[原接口与原形参调用]
    language -->|是| head[wbem_query_create_wql：parse_head 识别类]
    head --> known{命中固定类}
    known -->|否：返回 NULL| original
    known -->|是| parse[构建期完整解析投影与条件]
    route -->|CreateInstanceEnum / Async| full[按原 BSTR 全长匹配固定类]
    full --> class_known{完整匹配}
    class_known -->|否| original
    class_known -->|是| direct[wbem_query_create_class：直接使用 klass]
    get[GetObject / Async 已选固定对象] --> direct
    parse --> capture[原调用线程捕获 ProcessorId]
    direct --> capture
    capture --> publish[将查询计划的初始引用交给发起调用]
    publish --> consumers[枚举对象 / view 各持 query 引用；发起调用释放初始引用]
```

SELECT 范围保持单类 FROM、* / 属性投影、括号、AND / OR / NOT、关系比较、LIKE（% / _ / 字符集合与范围）、IS [NOT] NULL、布尔/字符串/整数/浮点常量和属性比较。字符串比较不区分大小写；NULL 使用三值逻辑；未定义属性按 NULL 求值。解析器消费完整 BSTR；无法执行画像表达式语义时经 common 终止，不把查询发送给宿主并等待其接受。

条件求值直接读取完整固定实例，投影只决定已交付对象的可见字段。因此，__PROPERTY_COUNT 在筛选时表示完整属性数，交付后表示投影属性数。Skip 不创建对象。ProcessorId 只从原调用方的当前 Uc 捕获一次，其后跨线程使用时只复制该值；其 CIMTYPE 始终读取静态属性定义，不随查询计划另存。

属性求值只消费固定画像生成的三种 VARIANT 表示：字符串和 uint64 使用 VT_BSTR，布尔使用 VT_BOOL，其余画像整数使用 VT_I4；uint64 的数值解码及 VT_I4 的有无符号解释由同一属性定义的 CIMTYPE 决定。数字常量直接形成内部数值，NULL 常量及未定义属性直接形成内部 NULL，不经属性 VARIANT 解码。

**类型定义位置：** [src/backend/runtime/handler/wbem/wbem_query.c](../../../../../src/backend/runtime/handler/wbem/wbem_query.c)（`struct wbem_query`）。

```c
typedef struct wbem_class wbem_class_t;
typedef struct wbem_query wbem_query_t;
/* 查询计划完整布局：构造者写入后只读，只有 refs 可变。
 * query_node_t 仍拥有各节点字符串，不借用构建期 BSTR。 */
struct wbem_query {
    volatile LONG refs; /* 创建引用为 1；AddRef/Release 原子更新，最后 Release 回收整个计划。 */
    const wbem_class_t * __ptr64 klass; /* 静态定义；构造完成的查询计划始终命中固定类。 */
    query_node_t * __ptr64 condition; /* 唯一条件树根；计划拥有整树，无条件时为空，最后 Release 沿子树释放。 */
    VARIANT processor_id; /* CPU 计划由原调用线程捕获，跨线程求值使用同一值；其它类为空。 */
    wchar_t * __ptr64 * __ptr64 projection; /* 构造者拥有各字段名；全属性计划为空。 */
    uint64_t projection_count; /* 投影字段数，selected/GetNames 消费。 */
};

/* runtime_int.h（查询计划）：原承载线程、样本环境、无项目锁、非 VEH。
 * 调用方已排除明确的系统原型请求；本函数不接收或复制 PROTOTYPE 状态。
 * 返回构造完成的查询计划，初始引用计数为 1；私有操作不持 COM 引用。
 * WQL 表外返回 NULL；画像表达式不支持或内部操作失败经 common 终止。 */
wbem_query_t * __ptr64 wbem_query_create_wql(BSTR text);
/* caller 已取得静态固定类；直接构造全属性、无条件的查询计划；同上构建和失败边界。 */
wbem_query_t * __ptr64 wbem_query_create_class(const wbem_class_t * __ptr64 klass);
/* 持有效引用的线程可原子增加内部计划引用；不取得 COM/provider 对象、不持项目锁。 */
void wbem_query_add_ref(wbem_query_t * __ptr64 query);
/* 发布后可由实际持引用的线程调用；最后引用清理树、投影、VARIANT 及记录。
 * 不持项目锁，不调用 provider/sink；不产生等待结果或转移静态类所有权。 */
void wbem_query_release(wbem_query_t * __ptr64 query);
/* 成功输出的 VARIANT 归 caller VariantClear；发布后的读取不依赖 env 当前层。 */
bool wbem_query_value(wbem_query_t * __ptr64 query, ULONG instance_index, LPCWSTR property, VARIANT * __ptr64 value, CIMTYPE * __ptr64 type);
/* 对完整固定候选求值；返回是否匹配，不受投影影响，不创建 COM 对象。
 * query/节点仅本次借用，内部临时 VARIANT 在求值结束时清理；无项目锁、非 VEH。 */
bool wbem_query_matches(wbem_query_t * __ptr64 query, ULONG instance_index);
/* 只读投影选择，允许对象叶锁内读取。 */
bool wbem_query_selected(wbem_query_t * __ptr64 query, LPCWSTR property);
```

## WQL 解析与求值的内部类型

**类型定义位置：** [src/backend/runtime/handler/wbem/wbem_query.c](../../../../../src/backend/runtime/handler/wbem/wbem_query.c)（`enum query_token`、`enum query_node_kind`、`struct query_node`、`enum query_value_kind`、`struct query_value`、`struct query_parser`）。

```c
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
    query_node_kind_t kind; /* 构造解析器写，evaluate 据此选择运算；发布后只读。 */
    struct query_node * __ptr64 left, * __ptr64 right; /* 节点拥有左右子树；求值借用，最终随根后序释放。 */
    wchar_t * __ptr64 text; /* 解析时复制的属性名/字符串；求值借用，随节点由计划释放。 */
    long double number; /* NUMBER 节点的解析常量；仅 kind 选中时读取。 */
    bool boolean; /* 仅 BOOLEAN 节点使用的解析值。 */
} query_node_t;
typedef enum query_value_kind { VALUE_NULL, VALUE_STRING, VALUE_NUMBER, VALUE_BOOLEAN } query_value_kind_t;
typedef struct query_value {
    query_value_kind_t kind; /* 本次求值产生的类型；比较和 truth 只消费有效成员。 */
    VARIANT owned; /* 属性读取取得的值，evaluate 完成后 VariantClear；string 可借用其中 BSTR。 */
    const wchar_t * __ptr64 string; /* 借用 owned.BSTR 或条件树节点文本，不取得独立字符串所有权。 */
    long double number; /* 属性类型解码或数字节点产生；局部比较使用。 */
    bool boolean; /* 布尔节点或运算结果，truth 消费。 */
} query_value_t;
typedef struct query_parser {
    const wchar_t * __ptr64 cursor, * __ptr64 begin; /* lexer 推进的位置及当前 token 起点；借用构建期文本至 parse 返回。 */
    wbem_query_t * __ptr64 query; /* 本次唯一正在构造的计划，node 将新节点纳入其释放链。 */
    bool failed; /* 词法或语法解析写入，parse 据此结束本次构造。 */
    uint64_t length; /* lexer 写入的当前 token 长度，identifier/literal 借此复制片段。 */
    query_token_t token; /* lexer 写入，递归下降解析消费。 */
} query_parser_t;
```

内部消费者直接读取已持引用 query 的 klass，不设置纯 getter。名称匹配直接调用 _wcsicmp；词法中的 ASCII 十进制、十六进制字符按语法范围直接判断，数值转换直接使用 wcstold 并消费其结束位置。需要保留的文本在实际 identifier/literal 构造处取得存储、以 64 位指针 memcpy 后写入终止符。解析失败事实直接写本次 parser.failed，不通过状态设置包装函数。

条件树的节点只由一个父节点或 condition 根持有，不建立额外分配链；query_create 在构造帧中取得初始引用，完整构造才向服务方法交付。画像表达式无法生成时按已确认边界终止，不发布残缺树。

## 本文件私有声明

解析函数在本次构造帧中建立投影和条件树；求值函数只读取已经发布的计划。发布后不再推进解析器，不调用 provider，也不取得 COM 对象引用。


```c
/* runtime/handler/wbem/wbem_query.c 的文件私有声明。 */
/* 本组只在查询构造帧使用解析器，发布后不再推进 parser。
 * identifier/literal 返回计划拥有的字符串，node 接手左右子树；
 * operand/predicate/conjunction/disjunction 借用同一解析器并返回计划拥有的子树。
 * 字符扫描和数值转换无外部调用等待；实际私有分配失败或表内语法无法生成时，在发现处直接 common_failure_fatal 记录具体操作或语法位置并终止。 */
static wchar_t * __ptr64 identifier(const query_parser_t * __ptr64 p);
static bool word(const query_parser_t * __ptr64 p, const wchar_t * __ptr64 text);
static bool name_char(wchar_t c);
static const wchar_t * __ptr64 number_end(const wchar_t * __ptr64 s);
static void next(query_parser_t * __ptr64 p);
static query_node_t * __ptr64 node(query_parser_t * __ptr64 p, query_node_kind_t kind, query_node_t * __ptr64 left, query_node_t * __ptr64 right);
static wchar_t * __ptr64 literal(const query_parser_t * __ptr64 p);
static query_node_t * __ptr64 operand(query_parser_t * __ptr64 p);
static query_node_t * __ptr64 predicate(query_parser_t * __ptr64 p);
static query_node_t * __ptr64 conjunction(query_parser_t * __ptr64 p);
static query_node_t * __ptr64 disjunction(query_parser_t * __ptr64 p);
static const wbem_class_t * __ptr64 parse_head(const wchar_t * __ptr64 text, const wchar_t * __ptr64 * __ptr64 after_class);
static bool parse(wbem_query_t * __ptr64 q, const wchar_t * __ptr64 text, uint64_t length, const wchar_t * __ptr64 after_class);
/* 创建引用为 1；静态 klass 只借用。capture_processor_id 仅在发布前原 caller 线程取值，
 * 将实际 VARIANT 交计划持有，最后 query_release 清理。 */
static wbem_query_t * __ptr64 query_create(const wbem_class_t * __ptr64 klass);
static void capture_processor_id(wbem_query_t * __ptr64 q);
/* 以下为发布后只读条件求值：输入计划/节点/字符串均借用，不持项目锁或调用 provider。
 * property_value 产生的 owned VARIANT 由本次 evaluate 清理；truth 保留 NULL 三值语义，
 * 比较/LIKE 只消费本地值；返回布尔或局部 query_value，不创建 COM 结果对象。 */
static bool like_set(const wchar_t * __ptr64 * __ptr64 pattern, wchar_t value);
static bool like(const wchar_t * __ptr64 value, const wchar_t * __ptr64 pattern);
static query_value_t boolean_value(int value);
static int truth(query_value_t value);
static void value_from_variant(query_value_t * __ptr64 v, CIMTYPE type);
static query_value_t property_value(const query_node_t * __ptr64 n, wbem_query_t * __ptr64 q, ULONG instance_index);
static int compare(query_value_t a, query_value_t b);
static query_value_t evaluate(const query_node_t * __ptr64 n, wbem_query_t * __ptr64 q, ULONG instance_index);
```
